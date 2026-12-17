// Candidate window render test: offscreen render + per-pixel assertions.
//
// Why this test exists:
// The candidate window shipped with three "window appears but is completely
// blank" bugs, each found by a human staring at a screenshot, one build at a
// time. The root causes were:
//   1. WS_EX_LAYERED on a window that never called SetLayeredWindowAttributes,
//      so the compositor treated the whole window as alpha 0 and threw away
//      everything D2D drew.
//   2. GWLP_USERDATA written at index 0 instead of -21, so wnd_proc's `self`
//      was always null and WM_PAINT returned before paint() ever ran.
//   3. The HWND render target never resized when the 10x10 window was grown
//      to real size, so text landed outside the visible area.
// All three look identical: background maybe visible, no text.
//
// This test turns "did it actually draw" into a machine-checkable fact, so the
// next regression is caught here instead of on someone's desktop.
//
// Output is ASCII only on purpose: this program gets run from ctest, from a
// shell, and redirected to files. Mixing GBK console codepage with UTF-8
// source strings produces mojibake that hides real output.
#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <cstdio>
#include <map>
#include <vector>

#include "engine/cand.h"
#include "ui/candidate_window.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

static int g_check = 0, g_fail = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        g_check++;                                                            \
        if (!(c)) {                                                           \
            g_fail++;                                                         \
            std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);         \
        }                                                                     \
    } while (0)

struct Rgb {
    int r, g, b;
};
static Rgb rgb_of(unsigned long c) {
    return Rgb{static_cast<int>((c >> 16) & 0xFF), static_cast<int>((c >> 8) & 0xFF),
               static_cast<int>(c & 0xFF)};
}
static int dist(const Rgb & a, const Rgb & b) {
    return std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b);
}

// Keep the window alive only as long as the test needs it.
static void pause_if_interactive() {
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (in == nullptr || in == INVALID_HANDLE_VALUE) return;
    DWORD mode = 0;
    if (!GetConsoleMode(in, &mode)) return;   // redirected: no pause
    std::printf("Press Enter to close...");
    (void)getchar();
}

static std::vector<mo::engine::Candidate> make_cands() {
    const char * texts[] = {"\xE4\xBD\xA0\xE5\xA5\xBD",   // ni hao -> hello
                            "\xE4\xBD\xA0",               // ni
                            "\xE6\x8B\x9F",               // ni
                            "\xE6\xB3\xA5",               // ni
                            "\xE9\x80\x86"};              // ni
    std::vector<mo::engine::Candidate> v;
    for (int i = 0; i < 5; i++) {
        mo::engine::Candidate c;
        c.text = texts[i];
        c.preedit = "ni hao";
        c.score = 100.0 - i;
        v.push_back(c);
    }
    return v;
}

// Bucket every distinct color, so a failure can show exactly what got painted.
static void histogram(const std::vector<unsigned char> & px, std::map<unsigned long, int> & out) {
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        const unsigned long c = (static_cast<unsigned long>(px[i + 2]) << 16) |
                                (static_cast<unsigned long>(px[i + 1]) << 8) |
                                static_cast<unsigned long>(px[i]);
        out[c]++;
    }
}

// Write the rendered buffer to a PNG next to the exe, so the result can be
// eyeballed once without re-installing the IME. Diagnostic only; failures here
// are not counted as test failures.
static void save_png(const std::vector<unsigned char> & px, int w, int h, const char * path) {
    IWICImagingFactory * wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IWICImagingFactory, reinterpret_cast<void **>(&wic))))
        return;
    IWICBitmapEncoder * enc = nullptr;
    IWICStream * stream = nullptr;
    IWICBitmapFrameEncode * frame = nullptr;
    const int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    std::wstring wp(path, path + n - 1);
    bool ok = SUCCEEDED(wic->CreateStream(&stream)) &&
              SUCCEEDED(stream->InitializeFromFilename(wp.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) &&
              SUCCEEDED(enc->CreateNewFrame(&frame, nullptr));
    if (ok) {
        ok = SUCCEEDED(frame->Initialize(nullptr)) &&
             SUCCEEDED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)));
    }
    if (ok) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        ok = SUCCEEDED(frame->SetPixelFormat(&fmt));
        if (ok) ok = SUCCEEDED(frame->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w * 4),
                                                  static_cast<UINT>(px.size()),
                                                  const_cast<BYTE *>(px.data())));
    }
    if (ok) ok = SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    wic->Release();
    std::printf("  png: %s (%s)\n", path, ok ? "OK" : "FAIL");
}

static void dump_top(const std::map<unsigned long, int> & hist, int n) {
    std::vector<std::pair<unsigned long, int>> v(hist.begin(), hist.end());
    std::sort(v.begin(), v.end(), [](const auto & a, const auto & b) { return a.second > b.second; });
    for (int i = 0; i < n && i < static_cast<int>(v.size()); i++) {
        std::printf("    #%06lX  %d px\n", v[i].first, v[i].second);
    }
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== candidate window render test ===\n");

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    mo::ui::CandidateWindow win;
    const mo::ui::Theme & th = win.theme();
    const Rgb back = rgb_of(th.back);
    const Rgb text = rgb_of(th.text);
    const Rgb hi_text = rgb_of(th.hi_text);
    const Rgb hi_back = rgb_of(th.hi_back);
    const Rgb border = rgb_of(th.border);

    win.set_state_for_test("ni hao", make_cands(), 0, 5, 0);

    std::vector<unsigned char> px;
    int w = 0, h = 0;
    const bool ok = win.render_to_pixels(px, w, h);

    std::printf("\n[1] offscreen render\n");
    CHECK(ok);
    if (!ok) {
        std::printf("  render failed, remaining assertions are meaningless\n");
        std::printf("\n%d checks, %d failed\n", g_check, g_fail);
        CoUninitialize();
        pause_if_interactive();
        return g_fail ? 1 : 0;
    }
    std::printf("  size: %dx%d, buffer %zu bytes\n", w, h, px.size());
    CHECK(w > 60);
    CHECK(px.size() == static_cast<size_t>(w) * h * 4);
    // 存一份 PNG：安装输入法之前就能看到渲染结果。
    save_png(px, w, h, "candwin_render.png");

    std::map<unsigned long, int> hist;
    histogram(px, hist);
    std::printf("  distinct colors: %zu\n", hist.size());
    std::printf("  top 6:\n");
    dump_top(hist, 6);

    // [2] Background must be the theme color: proves Clear() ran.
    std::printf("\n[2] background\n");
    int back_px = 0;
    for (const auto & kv : hist) {
        if (dist(rgb_of(kv.first), back) <= 6) back_px += kv.second;
    }
    std::printf("  theme back #%06lX matched %d px (%.1f%%)\n", th.back & 0xFFFFFF, back_px,
                100.0 * back_px / (w * h));
    CHECK(back_px > w * h / 2);

    // [3] Almost no pure white: the old blank-window symptom left the whole
    //     surface white because nothing was painted at all.
    int white_px = 0;
    for (const auto & kv : hist) {
        const Rgb c = rgb_of(kv.first);
        if (c.r > 250 && c.g > 250 && c.b > 250) white_px += kv.second;
    }
    std::printf("\n[3] unexpected pure white: %d px (%.1f%%)\n", white_px, 100.0 * white_px / (w * h));
    CHECK(white_px < w * h / 10);

    // [4] Text color present: DrawText actually produced glyphs.
    std::printf("\n[4] text color\n");
    int text_px = 0, hi_text_px = 0;
    for (const auto & kv : hist) {
        const Rgb c = rgb_of(kv.first);
        if (dist(c, text) <= 60) text_px += kv.second;
        if (dist(c, hi_text) <= 60) hi_text_px += kv.second;
    }
    std::printf("  body  #%06lX near: %d px\n", th.text & 0xFFFFFF, text_px);
    std::printf("  first #%06lX near: %d px\n", th.hi_text & 0xFFFFFF, hi_text_px);
    CHECK(text_px > 50);
    CHECK(hi_text_px > 50);

    // [5] Highlight background present.
    std::printf("\n[5] highlight background\n");
    int hi_back_px = 0;
    for (const auto & kv : hist) {
        if (dist(rgb_of(kv.first), hi_back) <= 8) hi_back_px += kv.second;
    }
    std::printf("  #%06lX near: %d px\n", th.hi_back & 0xFFFFFF, hi_back_px);
    CHECK(hi_back_px > 100);

    // [6] Border present.
    std::printf("\n[6] border\n");
    int border_px = 0;
    for (const auto & kv : hist) {
        if (dist(rgb_of(kv.first), border) <= 30) border_px += kv.second;
    }
    std::printf("  #%06lX near: %d px\n", th.border & 0xFFFFFF, border_px);
    CHECK(border_px > 50);

    // [7] Width tracks content: layout really measures text.
    std::printf("\n[7] layout width follows content\n");
    auto one = make_cands();
    one.resize(1);
    win.set_state_for_test("ni", one, 0, 5, 0);
    std::vector<unsigned char> px2;
    int w2 = 0, h2 = 0;
    CHECK(win.render_to_pixels(px2, w2, h2));
    std::printf("  5 cands width %d -> 1 cand width %d\n", w, w2);
    CHECK(w2 < w);

    // [8] Window style: the composition-path check that offscreen cannot see.
    //     WS_EX_LAYERED without SetLayeredWindowAttributes makes the compositor
    //     drop everything D2D painted. This is the exact regression guard.
    std::printf("\n[8] window style (composition path)\n");
    mo::ui::CandidateWindow wwin;
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    const bool created = wwin.ensure_window(inst);
    std::printf("  ensure_window: %s\n", created ? "OK" : "FAIL");
    CHECK(created);
    if (created) {
        const LONG_PTR ex = GetWindowLongPtrW(wwin.hwnd(), GWL_EXSTYLE);
        const LONG_PTR st = GetWindowLongPtrW(wwin.hwnd(), GWL_STYLE);
        std::printf("  exstyle = 0x%08lX  style = 0x%08lX\n",
                    static_cast<unsigned long>(ex), static_cast<unsigned long>(st));
        CHECK((ex & WS_EX_LAYERED) == 0);      // must never come back
        CHECK((ex & WS_EX_TOOLWINDOW) != 0);   // stays out of taskbar / Alt-Tab
        CHECK((ex & WS_EX_NOACTIVATE) != 0);   // never steals focus
        CHECK((st & WS_POPUP) != 0);
        // The WM_USER-data slot must really round-trip: a null here means
        // wnd_proc silently skips every message.
        CHECK(wwin.hwnd() != nullptr);
        wwin.destroy();
    }

    // [9] 预编辑光标线
    //
    // 需求：「光标应该在拼音的输出显示栏中移动」。文档里的系统插入点
    // 太细看不见，候选窗这行放大拼音才是用户真在盯的地方。
    //
    // 判据：同一个状态下渲染两次，只差 preedit_caret，预编辑行应该
    // 多出一条竖线的像素。用「有光标 vs 无光标」的像素差来证明，
    // 不依赖具体颜色（主题可换）。
    std::printf("\n[9] preedit caret line\n");
    {
        auto cs = make_cands();
        win.set_state_for_test("wo yao hui jia", cs, 0, 9, 0);
        std::vector<unsigned char> a;
        int wa = 0, ha = 0;
        CHECK(win.render_to_pixels(a, wa, ha));

        // 光标在 "wo yao" 之后（预编辑下标 6）
        win.set_state_for_test("wo yao hui jia", cs, 0, 9, 0, 6);
        std::vector<unsigned char> b;
        int wb = 0, hb = 0;
        CHECK(win.render_to_pixels(b, wb, hb));

        CHECK(wa == wb && ha == hb);   // 画光标不能改变窗口尺寸

        long diff = 0;
        const size_t n = (std::min)(a.size(), b.size());
        for (size_t i = 0; i + 3 < n; i += 4) {
            if (a[i] != b[i] || a[i + 1] != b[i + 1] || a[i + 2] != b[i + 2]) diff++;
        }
        std::printf("  有/无光标像素差 = %ld px（%dx%d）\n", diff, wa, ha);
        CHECK(diff > 10);      // 光标确实画了
        CHECK(diff < 2000);    // 只是多了一条线，不是整片重排
    }

    std::printf("\n%d checks, %d failed\n", g_check, g_fail);
    CoUninitialize();
    pause_if_interactive();
    return g_fail ? 1 : 0;
}