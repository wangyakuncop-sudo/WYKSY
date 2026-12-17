// windows.h 的 min/max 宏会破坏 std::min/std::max 和 D2D1:: 的同名函数。
// 必须在任何 Windows 头文件之前禁掉 —— 这也是为什么它出现在文件最顶部，
// 而不是交给 candidate_window.h 去定义。
#ifndef NOMINMAX
#define NOMINMAX
#endif

// WIC 必须在 d2d1.h 之前引入：d2d1.h 里有 IWICBitmap 的前向声明，
// 先包含 wincodec.h 才能拿到完整定义和 GUID_WICPixelFormat32bppPBGRA。
#include <wincodec.h>

#include "ui/candidate_window.h"

#include <dwmapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "windowscodecs.lib")

using Microsoft::WRL::ComPtr;

namespace mo::ui {

namespace {

const wchar_t * const kClass = L"MoCandidateWindow";
bool g_class_registered = false;

std::wstring widen(const std::string & s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

D2D1_COLOR_F argb(unsigned long c) {
    return D2D1::ColorF(((c >> 16) & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f,
                        (c & 0xFF) / 255.0f, ((c >> 24) & 0xFF) / 255.0f);
}

// 窗口数据挂在 GWLP_USERDATA。
// 注意：这个索引是 GWLP_USERDATA（-21），不是 0。
// 之前写成 0 —— SetWindowLongPtrW(h, 0, ptr) 存进了一个无效槽位，
// GetWindowLongPtrW(h, 0) 读回来恒为 0，于是 wnd_proc 里 self 永远空指针，
// WM_PAINT 直接 return，窗口只剩 DWM 画的圆角底框：有框没字。
constexpr int kUserData = GWLP_USERDATA;

}  // namespace

bool register_window_class(HINSTANCE inst) {
    if (g_class_registered) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &CandidateWindow::wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(IDC_ARROW));
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kClass;
    if (!RegisterClassExW(&wc)) return false;
    g_class_registered = true;
    return true;
}

CandidateWindow::CandidateWindow() = default;
CandidateWindow::~CandidateWindow() { destroy(); }

CandidateWindow * CandidateWindow::from_hwnd(HWND h) {
    return reinterpret_cast<CandidateWindow *>(GetWindowLongPtrW(h, kUserData));
}

bool CandidateWindow::ensure_window(HINSTANCE inst) {
    if (hwnd_) return true;
    if (!register_window_class(inst)) return false;
    // 窗口样式。
//
// 这里踩了一个很贵的坑：之前带了 WS_EX_LAYERED。
// 分层窗口的合成不走普通的 HWND surface —— 它要 SetLayeredWindowAttributes
// 或 UpdateLayeredWindow 提供位图。两者都没调时，整窗 alpha 视为 0：
// D2D 画的背景和文字全部被丢弃，屏幕上只剩 DWM 给的圆角阴影框
// （DWMWCP_ROUND 的装饰），看上去就是「有个白框，里面全空」。
//
// 候选窗不需要半透明（主题色 alpha 都是 0xFF），去掉 LAYERED 即可。
hwnd_ = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                        kClass, L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
    if (!hwnd_) return false;
    SetWindowLongPtrW(hwnd_, kUserData, reinterpret_cast<LONG_PTR>(this));
    // 圆角与阴影交给 DWM（Win11 起有效，旧系统忽略）
    const DWM_WINDOW_CORNER_PREFERENCE pref = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));
    if (!create_resources()) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        return false;
    }
    return true;
}

void CandidateWindow::destroy() {
    release_resources();
    if (hwnd_) {
        SetWindowLongPtrW(hwnd_, kUserData, 0);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    visible_ = false;
}

bool CandidateWindow::ensure_factories() {
    // 只准备 D2D/DWrite 工厂与文字格式，不建窗口。
    // 拆出来是为了让 render_to_pixels() 能在无窗口的情况下走同一套绘制代码。
    if (!d2d_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d_))) return false;
    if (!dwrite_ &&
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown **>(&dwrite_))))
        return false;
    if (!font_) {
        const HRESULT hr = dwrite_->CreateTextFormat(
            L"Microsoft YaHei", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, theme_.font_pt * 96.0f / 72.0f, L"zh-CN", &font_);
        if (FAILED(hr)) return false;
    }
    if (!font_dim_) {
        const HRESULT hr2 = dwrite_->CreateTextFormat(
            L"Microsoft YaHei", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, theme_.font_pt * 0.85f * 96.0f / 72.0f, L"zh-CN", &font_dim_);
        if (FAILED(hr2)) return false;
    }
    return true;
}

bool CandidateWindow::create_resources() { return ensure_factories(); }

void CandidateWindow::release_resources() {
    if (font_) { font_->Release(); font_ = nullptr; }
    if (font_dim_) { font_dim_->Release(); font_dim_ = nullptr; }
    if (rt_) { rt_->Release(); rt_ = nullptr; }
    if (dwrite_) { dwrite_->Release(); dwrite_ = nullptr; }
    if (d2d_) { d2d_->Release(); d2d_ = nullptr; }
}

void CandidateWindow::show(const RECT & caret, const std::string & preedit,
                           const std::vector<engine::Candidate> & cands, int page, int page_size,
                           int highlight, size_t preedit_caret) {
    preedit_ = preedit;
    preedit_caret_ = preedit_caret;
    cands_ = cands;
    page_ = page;
    page_size_ = page_size > 0 ? page_size : 9;
    highlight_ = highlight;
    if (!hwnd_) return;
    layout();
    // 定位：光标下方；超出屏幕下缘时翻到上方
    HMONITOR mon = MonitorFromRect(&caret, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    int x = caret.left;
    int y = caret.bottom + 4;
    if (y + height_ > mi.rcWork.bottom) y = caret.top - height_ - 4;
    if (x + width_ > mi.rcWork.right) x = mi.rcWork.right - width_;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y < mi.rcWork.top) y = mi.rcWork.top;
    // 先定位、先画出第一帧，再让窗口可见。
    //
    // 原来是 SetWindowPos 带 SWP_SHOWWINDOW，窗口立刻出现在屏幕上，
    // 而第一帧要等 WM_PAINT 才画 —— 中间那一下就是用户看到的「黑块闪」。
    // 窗口类背景刷是 nullptr，DWM 在首帧之前给不出内容，看上去就是黑窗闪一下。
    //
    // 顺序改成：定位（不显示）→ 强制画一帧 → 显示。这样出现时已有内容。
    //
    // 已经可见时不再带 SWP_SHOWWINDOW：每敲一个键都重新 SHOW 会逼 DWM
    // 重新合成一帧，表现为候选窗持续闪。可见之后只需要移动和重绘。
    const bool was_visible = visible_;
    UINT flags = SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE;
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, width_, height_, SWP_NOACTIVATE);
    visible_ = true;
    paint();
    if (!was_visible) flags |= SWP_SHOWWINDOW;
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, width_, height_, flags);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CandidateWindow::hide() {
    if (hwnd_ && visible_) {
        ShowWindow(hwnd_, SW_HIDE);
        visible_ = false;
    }
}

void CandidateWindow::set_state_for_test(const std::string & preedit,
                                         const std::vector<engine::Candidate> & cands, int page,
                                         int page_size, int highlight, size_t preedit_caret) {
    preedit_ = preedit;
    preedit_caret_ = preedit_caret;
    cands_ = cands;
    page_ = page;
    page_size_ = page_size > 0 ? page_size : 9;
    highlight_ = highlight;
    prepare_layout();
}

void CandidateWindow::prepare_layout() {
    // layout() 依赖 dwrite_。窗口路径上它由 create_resources() 建好，
    // 但离屏自测直接调 set_state_for_test 时还没有工厂 —— 不在这里补建就会空指针崩溃。
    if (!ensure_factories()) return;
    layout();
}

void CandidateWindow::layout() {
    hots_.clear();
    const float mx = theme_.margin_x, my = theme_.margin_y;
    // 量文字宽度
    ComPtr<IDWriteTextLayout> pre_layout;
    const std::wstring pw = widen(preedit_);
    dwrite_->CreateTextLayout(pw.c_str(), static_cast<UINT32>(pw.size()), font_dim_, 10000.0f, 10000.0f,
                              &pre_layout);
    DWRITE_TEXT_METRICS pm{};
    if (pre_layout) pre_layout->GetMetrics(&pm);
    float pre_h = pm.height;

    // 候选行
    float cand_w = 0, cand_h = 0;
    struct Item { std::wstring label, text; float w = 0, h = 0; };
    std::vector<Item> items;
    const int from = page_ * page_size_;
    const int to = std::min(from + page_size_, static_cast<int>(cands_.size()));
    for (int i = from; i < to; i++) {
        Item it;
        it.label = std::to_wstring(i - from + 1) + L" ";
        it.text = widen(cands_[i].text);
        ComPtr<IDWriteTextLayout> tl;
        dwrite_->CreateTextLayout(it.text.c_str(), static_cast<UINT32>(it.text.size()), font_, 10000.0f, 10000.0f,
                                  &tl);
        DWRITE_TEXT_METRICS m{};
        if (tl) tl->GetMetrics(&m);
        it.w = m.width;
        it.h = m.height;
        cand_w += m.width + theme_.cand_spacing + 20.0f;   // 20 是序号的宽度余量
        cand_h = std::max(cand_h, m.height);
        items.push_back(std::move(it));
    }
    const int pages = (static_cast<int>(cands_.size()) + page_size_ - 1) / page_size_;
    std::wstring pg = pages > 1 ? (std::to_wstring(page_ + 1) + L"/" + std::to_wstring(pages)) : L"";
    ComPtr<IDWriteTextLayout> pl;
    dwrite_->CreateTextLayout(pg.c_str(), static_cast<UINT32>(pg.size()), font_dim_, 10000.0f, 10000.0f, &pl);
    DWRITE_TEXT_METRICS pgm{};
    if (pl) pl->GetMetrics(&pgm);

    if (theme_.horizontal) {
        width_ = static_cast<int>(mx * 2 + std::max(cand_w + pgm.width + (pg.empty() ? 0 : 12.0f),
                                                    pre_layout ? pm.width : 0.0f));
        height_ = static_cast<int>(my * 2 + pre_h + (pre_h > 0 ? 4.0f : 0.0f) + cand_h);
    } else {
        width_ = static_cast<int>(mx * 2 + std::max(cand_w, pre_layout ? pm.width : 0.0f));
        height_ = static_cast<int>(my * 2 + pre_h + (pre_h > 0 ? 4.0f : 0.0f) + cand_h * items.size() +
                                   theme_.cand_spacing * (items.size() - 1));
    }
    width_ = std::max(width_, 60);
    height_ = std::max(height_, 30);

    // 记录点击热区
    float x = mx, y = my + pre_h + (pre_h > 0 ? 4.0f : 0.0f);
    for (size_t i = 0; i < items.size(); i++) {
        const float w = items[i].w + 20.0f;
        Hot h{};
        h.r.left = static_cast<LONG>(x);
        h.r.top = static_cast<LONG>(y);
        h.r.right = static_cast<LONG>(x + w);
        h.r.bottom = static_cast<LONG>(y + items[i].h);
        h.idx = from + static_cast<int>(i);
        hots_.push_back(h);
        if (theme_.horizontal) x += w + theme_.cand_spacing;
        else y += items[i].h + theme_.cand_spacing;
    }
}

void CandidateWindow::draw(ID2D1RenderTarget * rt, float w, float h) {
    // 唯一的绘制实现。窗口绘制（paint）与离屏自测（render_to_pixels）都走这里，
    // 保证自测验证的就是真机上跑的那份代码。
    rt->Clear(argb(theme_.back));
    ComPtr<ID2D1SolidColorBrush> b_text, b_dim, b_hi_back, b_hi_text, b_border;
    rt->CreateSolidColorBrush(argb(theme_.text), &b_text);
    rt->CreateSolidColorBrush(argb(theme_.text_dim), &b_dim);
    rt->CreateSolidColorBrush(argb(theme_.hi_back), &b_hi_back);
    rt->CreateSolidColorBrush(argb(theme_.hi_text), &b_hi_text);
    rt->CreateSolidColorBrush(argb(theme_.border), &b_border);

    const float mx = theme_.margin_x, my = theme_.margin_y;
    float y = my;
    // 预编辑
    if (!preedit_.empty()) {
        const std::wstring pw = widen(preedit_);
        ComPtr<IDWriteTextLayout> tl;
        dwrite_->CreateTextLayout(pw.c_str(), static_cast<UINT32>(pw.size()), font_dim_, 10000.0f,
                                  10000.0f, &tl);
        DWRITE_TEXT_METRICS m{};
        if (tl) {
            tl->GetMetrics(&m);
            // 用 Layout 画而不是 DrawText：需要知道光标的确切 x 坐标，
            // 只有 IDWriteTextLayout 的 HitTestTextPosition 能算出来。
            rt->DrawTextLayout(D2D1::Point2F(mx, y), tl.Get(), b_dim.Get());
        } else {
            rt->DrawText(pw.c_str(), static_cast<UINT32>(pw.size()), font_dim_,
                         D2D1::RectF(mx, y, 10000.0f, 10000.0f), b_dim.Get());
        }

        // 光标竖线。
        //
        // 用户改错字时光标要在「候选窗这行大字号拼音」里看得见 —— 文档里
        // 的系统插入点太细（截图 zen|me 那道几乎分辨不出）。这里画一条
        // 2px 的实线，高度取行高，颜色用当前文字色。
        if (tl && preedit_caret_ != SIZE_MAX) {
            const UINT32 idx = static_cast<UINT32>(
                preedit_caret_ > pw.size() ? pw.size() : preedit_caret_);
            // trailing=false：光标贴在第 idx 个字符左边。我们存的下标语义是
            // 「插入点在第 idx 个字符之前」，正好对上。
            FLOAT cx = 0, cy = 0;
            DWRITE_HIT_TEST_METRICS hm{};
            if (SUCCEEDED(tl->HitTestTextPosition(idx, FALSE, &cx, &cy, &hm))) {
                const float top = y + 1.0f;
                const float bottom = y + m.height - 1.0f;
                rt->DrawLine(D2D1::Point2F(mx + cx, top), D2D1::Point2F(mx + cx, bottom),
                             b_dim.Get(), 2.0f);
            }
        }
        y += m.height + 4.0f;
    }
    // 候选
    const int from = page_ * page_size_;
    const int to = std::min(from + page_size_, static_cast<int>(cands_.size()));
    for (int i = from; i < to; i++) {
        // hots_ 由 layout() 填，长度等于当前页候选数。两者理论上一致，
        // 但 layout 失败或 show 被连续调用时可能不同步，越界读会直接崩。
        const size_t hi_idx = static_cast<size_t>(i - from);
        if (hi_idx >= hots_.size()) break;
        const Hot & hot = hots_[hi_idx];
        const bool hi = (i == from + highlight_);
        if (hi) {
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(static_cast<float>(hot.r.left) - 4.0f,
                                                                  static_cast<float>(hot.r.top) - 2.0f,
                                                                  static_cast<float>(hot.r.right),
                                                                  static_cast<float>(hot.r.bottom) + 2.0f),
                                                      4.0f, 4.0f),
                                      b_hi_back.Get());
        }
        const std::wstring label = std::to_wstring(i - from + 1) + L" ";
        rt->DrawText(label.c_str(), static_cast<UINT32>(label.size()), font_dim_,
                     D2D1::RectF(static_cast<float>(hot.r.left), static_cast<float>(hot.r.top), 10000.0f,
                                 10000.0f),
                     b_dim.Get());
        const std::wstring text = widen(cands_[static_cast<size_t>(i)].text);
        rt->DrawText(text.c_str(), static_cast<UINT32>(text.size()), font_,
                     D2D1::RectF(static_cast<float>(hot.r.left) + 20.0f, static_cast<float>(hot.r.top),
                                 10000.0f, 10000.0f),
                     hi ? b_hi_text.Get() : b_text.Get());
    }
    // 边框
    rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f), theme_.corner,
                                              theme_.corner),
                             b_border.Get(), 1.0f);
}

bool CandidateWindow::render_to_pixels(std::vector<unsigned char> & argb_out, int & w, int & h) {
    // 离屏渲染到内存位图：不开窗口、不依赖桌面合成，纯 CPU 验证绘制结果。
    // 这是「候选窗到底画出来没有」的机器化判据——不再靠人眼看截图。
    if (!ensure_factories()) return false;
    if (!d2d_ || !dwrite_ || !font_ || !font_dim_) return false;
    prepare_layout();
    if (width_ <= 0 || height_ <= 0) return false;
    const int cw = std::max(width_, 60);
    const int ch = std::max(height_, 30);
    w = cw;
    h = ch;

    ComPtr<IWICImagingFactory> wic;
    // ComPtr 不能直接 reinterpret_cast 成 void**，要先取地址再转。
    // 用 .GetAddressOf() 拿 IWICImagingFactory** 才是正确写法。
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IWICImagingFactory, reinterpret_cast<void **>(wic.GetAddressOf()))))
        return false;
    ComPtr<IWICBitmap> bmp;
    if (FAILED(wic->CreateBitmap(static_cast<UINT>(cw), static_cast<UINT>(ch), GUID_WICPixelFormat32bppPBGRA,
                                 WICBitmapCacheOnLoad, &bmp)))
        return false;

    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ComPtr<ID2D1RenderTarget> rt;
    if (FAILED(d2d_->CreateWicBitmapRenderTarget(bmp.Get(), props, &rt))) return false;

    rt->BeginDraw();
    draw(rt.Get(), static_cast<float>(cw), static_cast<float>(ch));
    if (FAILED(rt->EndDraw())) return false;

    argb_out.resize(static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4);
    const WICRect rc{0, 0, cw, ch};
    if (FAILED(bmp->CopyPixels(&rc, static_cast<UINT>(cw * 4), static_cast<UINT>(argb_out.size()),
                               argb_out.data())))
        return false;
    return true;
}

void CandidateWindow::paint() {
    if (!hwnd_ || !d2d_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const UINT w = static_cast<UINT>(rc.right - rc.left);
    const UINT h = static_cast<UINT>(rc.bottom - rc.top);
    if (w == 0 || h == 0) return;
    if (!rt_) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
        D2D1_HWND_RENDER_TARGET_PROPERTIES hprops =
            D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(w, h));
        if (FAILED(d2d_->CreateHwndRenderTarget(props, hprops, &rt_))) return;
    } else {
        // 窗口先用 10x10 建出来，show() 再 SetWindowPos 拉到真实尺寸。
        // render target 不会跟着变 —— 不 Resize 的话绘制区还是 10x10，
        // 文字全画在可视区外，表现同样是「有背景没文字」。
        const D2D1_SIZE_U px = rt_->GetPixelSize();
        if (px.width != w || px.height != h) {
            rt_->Resize(D2D1::SizeU(w, h));
        }
    }
    rt_->BeginDraw();
    draw(rt_, static_cast<float>(w), static_cast<float>(h));
    if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) {
        rt_->Release();
        rt_ = nullptr;
    }
}

LRESULT CALLBACK CandidateWindow::wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    CandidateWindow * self = from_hwnd(h);
    switch (msg) {
        case WM_PAINT:
            if (self) self->paint();
            return 0;
        case WM_LBUTTONDOWN: {
            if (self && self->on_click_) {
                const int x = static_cast<short>(LOWORD(lp));
                const int y = static_cast<short>(HIWORD(lp));
                for (const auto & hot : self->hots_) {
                    if (x >= hot.r.left && x < hot.r.right && y >= hot.r.top && y < hot.r.bottom) {
                        self->on_click_(hot.idx);
                        break;
                    }
                }
            }
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        default:
            return DefWindowProcW(h, msg, wp, lp);
    }
}

}  // namespace mo::ui
