#include "SpeechTsf.h"

#include <string>
#include <new>

// ── 身份常量 ─────────────────────────────────────────────
extern const GUID CLSID_WISpeechTsf =
    { 0x7a0f2c11, 0x3b7d, 0x4e52, { 0x9a, 0x61, 0x1d, 0x2e, 0x4f, 0x8c, 0x7b, 0x90 } };

extern const GUID GUID_WISpeechProfile =
    { 0x6b1e9a74, 0x2c58, 0x4f03, { 0x8d, 0x6b, 0x3a, 0x9f, 0x5e, 0x7c, 0x1d, 0x42 } };

extern const LANGID WISpeechLangId = 0x0804;

extern const wchar_t* const kWISpeechName = L"WI 语音输入";

extern const wchar_t* const kWISpeechPipeName = L"\\\\.\\pipe\\WI.Speech.Tsf.v2";

namespace {

const wchar_t kMsgClass[] = L"WI.Speech.Tsf.Msg";

// 管道线程与 TSF 线程之间的载荷。
// 生命周期：管道线程 malloc → PostMessage → UI 线程填结果 → SetEvent → 管道线程读结果后 free。
struct InsertRequest {
    std::wstring text;
    HANDLE       done;
    HRESULT      hr;
    HRESULT      hrFocus;
    HRESULT      hrTop;
    HRESULT      hrRequest;
    HRESULT      hrSession;
    bool         hasCaret;
    RECT         caret;
};

bool Utf8ToWide(const std::string& in, std::wstring* out)
{
    if (in.empty()) { out->clear(); return true; }

    const int need = ::MultiByteToWideChar(CP_UTF8, 0, in.data(), (int)in.size(), nullptr, 0);
    if (need <= 0) return false;

    out->resize((size_t)need);
    const int got = ::MultiByteToWideChar(CP_UTF8, 0, in.data(), (int)in.size(), &(*out)[0], need);
    if (got <= 0) return false;

    out->resize((size_t)got);
    return true;
}

// 一次"把文本写进焦点编辑上下文"的编辑会话。
class CInsertEditSession final : public ITfEditSession
{
public:
    CInsertEditSession(ITfContext* context, const std::wstring& text,
                       HRESULT* result, RECT* caret, bool* hasCaret)
        : _ref(1), _context(context), _text(text),
          _result(result), _caret(caret), _hasCaret(hasCaret)
    {
        _context->AddRef();
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_INVALIDARG;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_ITfEditSession) {
            *ppv = static_cast<ITfEditSession*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)::InterlockedIncrement(&_ref); }

    STDMETHODIMP_(ULONG) Release() override
    {
        const ULONG n = (ULONG)::InterlockedDecrement(&_ref);
        if (n == 0) delete this;
        return n;
    }

    STDMETHODIMP DoEditSession(TfEditCookie ec) override
    {
        *_result = E_FAIL;
        *_hasCaret = false;

        TF_SELECTION selection = {};
        ULONG fetched = 0;
        HRESULT hr = _context->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &selection, &fetched);
        if (FAILED(hr) || fetched == 0 || !selection.range) {
            *_result = FAILED(hr) ? hr : E_UNEXPECTED;
            return *_result;
        }

        ITfRange* range = selection.range;

        // SetText 替换的是"当前选区"；没有选区时就是在光标处插入 —— 正是要的语义。
        hr = range->SetText(ec, 0, _text.c_str(), (LONG)_text.size());
        if (SUCCEEDED(hr)) {
            TF_SELECTION next = {};
            next.range = range;
            next.style.ase = TF_AE_NONE;
            next.style.fInterimChar = FALSE;

            range->Collapse(ec, TF_ANCHOR_END);   // 光标移到新文本末尾
            _context->SetSelection(ec, 1, &next);

            ITfContextView* view = nullptr;
            if (SUCCEEDED(_context->GetActiveView(&view)) && view) {
                RECT rc = { 0, 0, 0, 0 };
                BOOL clipped = FALSE;
                if (SUCCEEDED(view->GetTextExt(ec, range, &rc, &clipped))) {
                    *_caret = rc;
                    *_hasCaret = true;
                }
                view->Release();
            }
        }

        range->Release();
        *_result = hr;
        return hr;
    }

private:
    ~CInsertEditSession() { _context->Release(); }

    LONG           _ref;
    ITfContext*    _context;
    std::wstring   _text;
    HRESULT*       _result;
    RECT*          _caret;
    bool*          _hasCaret;
};

LRESULT CALLBACK MsgWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

} // namespace

// ── TIP 本体 ─────────────────────────────────────────────
class CSpeechTsf final
    : public ITfTextInputProcessorEx
    , public ITfThreadMgrEventSink
    , public ITfKeyEventSink
{
public:
    CSpeechTsf() : _ref(1), _clientId(0), _ptim(nullptr), _hwnd(nullptr),
                   _thread(nullptr), _running(0), _eatRightAlt(0) {}

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_INVALIDARG;
        *ppv = nullptr;

        if (riid == IID_IUnknown || riid == IID_ITfTextInputProcessor ||
            riid == IID_ITfTextInputProcessorEx)
            *ppv = static_cast<ITfTextInputProcessorEx*>(this);
        else if (riid == IID_ITfThreadMgrEventSink)
            *ppv = static_cast<ITfThreadMgrEventSink*>(this);
        else if (riid == IID_ITfKeyEventSink)
            *ppv = static_cast<ITfKeyEventSink*>(this);
        else
            return E_NOINTERFACE;

        AddRef();
        return S_OK;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)::InterlockedIncrement(&_ref); }

    STDMETHODIMP_(ULONG) Release() override
    {
        const ULONG n = (ULONG)::InterlockedDecrement(&_ref);
        if (n == 0) delete this;
        return n;
    }

    // ITfTextInputProcessor
    STDMETHODIMP Activate(ITfThreadMgr* ptim, TfClientId tid) override
    {
        return ActivateEx(ptim, tid, 0);
    }

    STDMETHODIMP Deactivate() override;

    STDMETHODIMP ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD /*dwFlags*/) override;

    // ITfThreadMgrEventSink
    STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr*) override { return S_OK; }
    STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr*) override { return S_OK; }
    STDMETHODIMP OnSetFocus(ITfDocumentMgr*, ITfDocumentMgr*) override { return S_OK; }
    STDMETHODIMP OnPushContext(ITfContext*) override { return S_OK; }
    STDMETHODIMP OnPopContext(ITfContext*) override { return S_OK; }

    // ITfKeyEventSink
    STDMETHODIMP OnSetFocus(BOOL) override { return S_OK; }
    STDMETHODIMP OnTestKeyDown(ITfContext*, WPARAM, LPARAM, BOOL* eaten) override
    {
        if (eaten) *eaten = FALSE;
        return S_OK;
    }
    STDMETHODIMP OnTestKeyUp(ITfContext*, WPARAM, LPARAM, BOOL* eaten) override
    {
        if (eaten) *eaten = FALSE;
        return S_OK;
    }
    STDMETHODIMP OnKeyDown(ITfContext*, WPARAM, LPARAM, BOOL* eaten) override
    {
        if (eaten) *eaten = FALSE;
        return S_OK;
    }
    STDMETHODIMP OnKeyUp(ITfContext*, WPARAM wParam, LPARAM, BOOL* eaten) override
    {
        // 吃掉右 Alt 的抬键：右 Alt 在部分布局里是 AltGr，抬键会打出一个字符。
        // 只在语音会话期间打开（默认关，避免影响用户正常使用 AltGr）。
        if (eaten) *eaten = (_eatRightAlt != 0 && wParam == VK_RMENU) ? TRUE : FALSE;
        return S_OK;
    }
    STDMETHODIMP OnPreservedKey(ITfContext*, REFGUID, BOOL* eaten) override
    {
        if (eaten) *eaten = FALSE;
        return S_OK;
    }

    // 内部
    void OnInsertMessage(InsertRequest* request);

private:
    ~CSpeechTsf() {}

    HRESULT InsertIntoFocus(const std::wstring& text, HRESULT* sessionResult, RECT* caret,
                            bool* hasCaret, HRESULT* hrFocus, HRESULT* hrTop, HRESULT* hrRequest,
                            HRESULT* hrSession);
    static DWORD WINAPI PipeThreadProc(LPVOID param);
    void PipeLoop();
    void DispatchLine(HANDLE pipe, const std::string& line);

    LONG          _ref;
    TfClientId    _clientId;
    ITfThreadMgr* _ptim;
    HWND          _hwnd;
    HANDLE        _thread;
    volatile LONG _running;
    volatile LONG _eatRightAlt;
    DWORD         _sinkCookieThreadMgr = 0;
};

// ── 激活 / 反激活 ────────────────────────────────────────
HRESULT CSpeechTsf::ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD)
{
    if (_ptim) return S_OK;
    if (!ptim) return E_INVALIDARG;

    ::CoAddRefServerProcess();

    _ptim = ptim;
    _ptim->AddRef();
    _clientId = tid;

    // 消息窗口：让管道线程能把"写入"投回 TSF 线程（ITfContext 是线程绑定的对象）。
    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc = { sizeof(WNDCLASSEXW) };
        wc.lpfnWndProc = MsgWndProc;
        wc.hInstance = g_wiInstance;
        wc.lpszClassName = kMsgClass;
        if (!::RegisterClassExW(&wc) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return HRESULT_FROM_WIN32(::GetLastError());
        classRegistered = true;
    }

    _hwnd = ::CreateWindowExW(0, kMsgClass, L"", 0, 0, 0, 0, 0,
                              HWND_MESSAGE, nullptr, g_wiInstance, this);
    if (!_hwnd) return HRESULT_FROM_WIN32(::GetLastError());

    // 关注焦点变化（S1 只记录，不做处理）。AdviseSink 在 ITfSource 上，不在 ITfThreadMgr 上。
    ITfSource* source = nullptr;
    if (SUCCEEDED(_ptim->QueryInterface(IID_ITfSource, (void**)&source)) && source) {
        source->AdviseSink(IID_ITfThreadMgrEventSink,
                           static_cast<ITfThreadMgrEventSink*>(this), &_sinkCookieThreadMgr);
        source->Release();
    }

    // 键事件：用于吞右 Alt 抬键（SpeechSwallowAltGr 开关）
    ITfKeystrokeMgr* keystroke = nullptr;
    if (SUCCEEDED(_ptim->QueryInterface(IID_ITfKeystrokeMgr, (void**)&keystroke)) && keystroke) {
        keystroke->AdviseKeyEventSink(_clientId, static_cast<ITfKeyEventSink*>(this), TRUE);
        keystroke->Release();
    }

    // 我们只在语音窗口内处于激活状态，所以整段时间都吞掉右 Alt 的抬键：
    // 右 Alt 在部分布局里是 AltGr，抬键会打出一个字符（@ € 之类）。
    ::InterlockedExchange(&_eatRightAlt, 1);

    ::InterlockedExchange(&_running, 1);
    _thread = ::CreateThread(nullptr, 0, &CSpeechTsf::PipeThreadProc, this, 0, nullptr);

    return S_OK;
}

HRESULT CSpeechTsf::Deactivate()
{
    ::InterlockedExchange(&_running, 0);
    ::InterlockedExchange(&_eatRightAlt, 0);

    if (_thread) {
        ::WaitForSingleObject(_thread, 3000);
        ::CloseHandle(_thread);
        _thread = nullptr;
    }

    if (_ptim) {
        ITfKeystrokeMgr* keystroke = nullptr;
        if (SUCCEEDED(_ptim->QueryInterface(IID_ITfKeystrokeMgr, (void**)&keystroke)) && keystroke) {
            keystroke->UnadviseKeyEventSink(_clientId);
            keystroke->Release();
        }
        if (_sinkCookieThreadMgr) {
            ITfSource* source = nullptr;
            if (SUCCEEDED(_ptim->QueryInterface(IID_ITfSource, (void**)&source)) && source) {
                source->UnadviseSink(_sinkCookieThreadMgr);
                source->Release();
            }
            _sinkCookieThreadMgr = 0;
        }
        _ptim->Release();
        _ptim = nullptr;
    }

    if (_hwnd) {
        ::DestroyWindow(_hwnd);
        _hwnd = nullptr;
    }

    _clientId = 0;
    ::CoReleaseServerProcess();
    return S_OK;
}

// ── 写入 ────────────────────────────────────────────────
HRESULT CSpeechTsf::InsertIntoFocus(const std::wstring& text, HRESULT* sessionResult,
                                    RECT* caret, bool* hasCaret, HRESULT* hrFocus, HRESULT* hrTop,
                                    HRESULT* hrRequest, HRESULT* hrSession)
{
    *sessionResult = E_FAIL;
    *hasCaret = false;
    *hrFocus = E_FAIL;
    *hrTop = E_FAIL;
    *hrRequest = E_FAIL;
    *hrSession = E_FAIL;

    if (!_ptim) return E_UNEXPECTED;

    ITfDocumentMgr* doc = nullptr;
    *hrFocus = _ptim->GetFocus(&doc);
    if (FAILED(*hrFocus) || !doc) return *hrFocus;

    ITfContext* context = nullptr;
    *hrTop = doc->GetTop(&context);
    doc->Release();

    if (FAILED(*hrTop) || !context) return *hrTop;

    CInsertEditSession* session = new (std::nothrow) CInsertEditSession(context, text, hrSession, caret, hasCaret);
    if (!session) { context->Release(); return E_OUTOFMEMORY; }

    const HRESULT hr = context->RequestEditSession(
        _clientId, session, TF_ES_SYNC | TF_ES_READWRITE, hrSession);

    *hrRequest = hr;
    session->Release();
    context->Release();

    *sessionResult = *hrSession;
    return hr;
}

void CSpeechTsf::OnInsertMessage(InsertRequest* request)
{
    if (!request) return;

    HRESULT sessionResult = E_FAIL;
    RECT caret = { 0, 0, 0, 0 };
    bool hasCaret = false;

    const HRESULT hr = InsertIntoFocus(request->text, &sessionResult, &caret, &hasCaret,
                                       &request->hrFocus, &request->hrTop, &request->hrRequest,
                                       &request->hrSession);

    if (FAILED(hr)) {
        request->hrSession = hr;
    }

    request->hr = SUCCEEDED(hr) ? sessionResult : hr;
    request->hasCaret = hasCaret;
    request->caret = caret;

    ::SetEvent(request->done);
}

// ── 管道 ────────────────────────────────────────────────
DWORD WINAPI CSpeechTsf::PipeThreadProc(LPVOID param)
{
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static_cast<CSpeechTsf*>(param)->PipeLoop();
    ::CoUninitialize();
    return 0;
}

void CSpeechTsf::PipeLoop()
{
    std::string pending;

    while (::InterlockedCompareExchange(&_running, 1, 1) == 1) {
        HANDLE pipe = ::CreateFileW(kWISpeechPipeName,
                                    GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                    OPEN_EXISTING, 0, nullptr);

        if (pipe == INVALID_HANDLE_VALUE) {
            ::Sleep(300);
            continue;
        }

        pending.clear();

        // 先自报 PID：一个会话里有多个进程都加载了本 TIP，服务端只应接受
        // 「前台窗口所属进程」的那条连接，否则文字会写进别的应用。
        char hello[64] = { 0 };
        const int helloLen = sprintf_s(hello, sizeof(hello), "HELLO %lu\n",
                                       (unsigned long)::GetCurrentProcessId());
        if (helloLen > 0) ::WriteFile(pipe, hello, (DWORD)helloLen, nullptr, nullptr);

        char buffer[4096];
        DWORD read = 0;

        while (::InterlockedCompareExchange(&_running, 1, 1) == 1 &&
               ::ReadFile(pipe, buffer, (DWORD)sizeof(buffer), &read, nullptr) && read > 0)
        {
            pending.append(buffer, read);

            size_t pos;
            while ((pos = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, pos);
                pending.erase(0, pos + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                DispatchLine(pipe, line);
            }
        }

        ::CloseHandle(pipe);

        if (::InterlockedCompareExchange(&_running, 1, 1) == 1) ::Sleep(200);
    }
}

void CSpeechTsf::DispatchLine(HANDLE pipe, const std::string& line)
{
    std::wstring text;
    char reply[256] = { 0 };

    if (!Utf8ToWide(line, &text) || text.empty()) {
        const DWORD n = (DWORD)sprintf_s(reply, sizeof(reply), "FAIL utf8\n");
        ::WriteFile(pipe, reply, n, nullptr, nullptr);
        return;
    }

    InsertRequest* request = new (std::nothrow) InsertRequest();
    if (!request) {
        const DWORD n = (DWORD)sprintf_s(reply, sizeof(reply), "FAIL oom\n");
        ::WriteFile(pipe, reply, n, nullptr, nullptr);
        return;
    }

    request->text = text;
    request->done = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    request->hr = E_FAIL;
    request->hrFocus = E_FAIL;
    request->hrTop = E_FAIL;
    request->hrRequest = E_FAIL;
    request->hrSession = E_FAIL;
    request->hasCaret = false;

    const ULONGLONG started = ::GetTickCount64();

    if (!::PostMessageW(_hwnd, WM_WI_INSERT, 0, (LPARAM)request)) {
        ::CloseHandle(request->done);
        delete request;
        const DWORD n = (DWORD)sprintf_s(reply, sizeof(reply), "FAIL post\n");
        ::WriteFile(pipe, reply, n, nullptr, nullptr);
        return;
    }

    const DWORD waited = ::WaitForSingleObject(request->done, 3000);
    const ULONGLONG elapsed = ::GetTickCount64() - started;

    if (waited != WAIT_OBJECT_0) {
        const DWORD n = (DWORD)sprintf_s(reply, sizeof(reply), "FAIL timeout\n");
        ::WriteFile(pipe, reply, n, nullptr, nullptr);
    } else if (SUCCEEDED(request->hr)) {
        DWORD n;
        if (request->hasCaret) {
            n = (DWORD)sprintf_s(reply, sizeof(reply), "OK %llu %ld %ld %ld %ld\n", elapsed,
                                 request->caret.left, request->caret.top,
                                 request->caret.right, request->caret.bottom);
        } else {
            n = (DWORD)sprintf_s(reply, sizeof(reply), "OK %llu 0 0 0 0\n", elapsed);
        }
        ::WriteFile(pipe, reply, n, nullptr, nullptr);
    } else {
        const DWORD n = (DWORD)sprintf_s(reply, sizeof(reply),
            "FAIL hr=0x%08lX focus=0x%08lX top=0x%08lX request=0x%08lX session=0x%08lX\n",
            (unsigned long)request->hr, (unsigned long)request->hrFocus,
            (unsigned long)request->hrTop, (unsigned long)request->hrRequest,
            (unsigned long)request->hrSession);
        ::WriteFile(pipe, reply, n, nullptr, nullptr);
    }

    ::CloseHandle(request->done);
    delete request;
}

// ── 消息窗口过程 ─────────────────────────────────────────
namespace {
LRESULT CALLBACK MsgWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    CSpeechTsf* self = reinterpret_cast<CSpeechTsf*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    case WM_WI_INSERT:
        if (self) self->OnInsertMessage(reinterpret_cast<InsertRequest*>(lParam));
        return 0;
    default:
        break;
    }

    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}
} // namespace

// ── 工厂 ────────────────────────────────────────────────
IUnknown* WICreateSpeechTsf()
{
    return static_cast<ITfTextInputProcessorEx*>(new (std::nothrow) CSpeechTsf());
}
