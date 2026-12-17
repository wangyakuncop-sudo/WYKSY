// 语言栏按钮自测：验证 ITfLangBarItemButton 的字段与图标生成。
//
// 为什么需要这个测试：
// 语言栏按钮最容易出的问题是「按钮压根不显示」，而原因通常是
// GetInfo 里的 dwStyle 少了 TF_LBI_STYLE_SHOWNINTRAY、或者图标是空的。
// 这些都能在不装输入法的情况下测出来。
//
// 输出全用 ASCII：这个程序会被 ctest 和重定向调用，混用 GBK 控制台
// 代码页和 UTF-8 源码串会产生乱码，把真实输出掩盖掉。
#include <windows.h>
#include <ctfutb.h>

#include <cstdio>

#include "tsf/lang_bar.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

static int g_check = 0, g_fail = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        g_check++;                                                            \
        if (!(c)) {                                                           \
            g_fail++;                                                         \
            std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);         \
        }                                                                     \
    } while (0)

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== lang bar button test ===\n");

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    mo::tsf::LangBarButton btn;

    // [1] GetInfo 必须给出可显示的按钮样式
    std::printf("\n[1] GetInfo\n");
    TF_LANGBARITEMINFO info{};
    const HRESULT hr = btn.GetInfo(&info);
    CHECK(SUCCEEDED(hr));
    std::printf("  dwStyle = 0x%08lX\n", static_cast<unsigned long>(info.dwStyle));
    // 按钮必须在语言栏可见：不能带 HIDDENBYDEFAULT
    CHECK((info.dwStyle & TF_LBI_STYLE_HIDDENBYDEFAULT) == 0);
    CHECK((info.dwStyle & TF_LBI_STYLE_BTN_BUTTON) != 0);
    CHECK((info.dwStyle & TF_LBI_STYLE_SHOWNINTRAY) != 0);
    CHECK(info.clsidService != GUID_NULL);

    // [2] 图标必须真的画出来
    std::printf("\n[2] GetIcon\n");
    HICON icon = nullptr;
    const HRESULT hr2 = btn.GetIcon(&icon);
    CHECK(SUCCEEDED(hr2));
    std::printf("  icon = %p\n", static_cast<void *>(icon));
    CHECK(icon != nullptr);
    if (icon) {
        ICONINFO ii{};
        CHECK(GetIconInfo(icon, &ii) != FALSE);
        std::printf("  icon bitmap = %p\n", static_cast<void *>(ii.hbmColor));
        CHECK(ii.hbmColor != nullptr);
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        DestroyIcon(icon);
    }

    // [3] 状态切换后图标要变
    std::printf("\n[3] toggle state\n");
    const bool start = btn.is_chinese();
    btn.set_chinese(!start);
    CHECK(btn.is_chinese() != start);
    HICON icon2 = nullptr;
    CHECK(SUCCEEDED(btn.GetIcon(&icon2)));
    CHECK(icon2 != nullptr);
    if (icon2) DestroyIcon(icon2);

    std::printf("\n%d checks, %d failed\n", g_check, g_fail);
    CoUninitialize();
    return g_fail ? 1 : 0;
}