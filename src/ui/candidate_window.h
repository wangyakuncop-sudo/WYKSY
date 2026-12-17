// 候选窗：Direct2D 渲染的浮动窗口，显示候选词与预编辑。
//
// 只在有候选时创建窗口，输完就销毁——常驻窗口会白占内存，还可能在全屏游戏里出问题。
#pragma once

// windows.h 的 min/max 宏会污染 D2D1:: 的同名函数，必须在它之前禁掉
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <functional>
#include <string>
#include <vector>

#include "engine/cand.h"

namespace mo::ui {

// 主题
struct Theme {
    // 颜色是 ARGB（0xAARRGGBB）
    unsigned long back = 0xFFF8F6FC;          // 底色：浅紫白
    unsigned long border = 0xFFE8D0D8;        // 边框
    unsigned long text = 0xFF7C3AED;          // 文字：紫罗兰
    unsigned long text_dim = 0xFFA89CC0;      // 次要文字（预编辑、页码）
    unsigned long hi_back = 0xFFEDE9FE;       // 高亮底：淡薰衣草
    unsigned long hi_text = 0xFF4C1D95;       // 高亮文字：深紫
    unsigned long label = 0xFFA89CC0;         // 候选序号
    float font_pt = 14.0f;
    float corner = 8.0f;
    float margin_x = 12.0f, margin_y = 10.0f;
    float spacing = 12.0f, cand_spacing = 8.0f;
    bool horizontal = true;
};

class CandidateWindow {
public:
    CandidateWindow();
    ~CandidateWindow();
    CandidateWindow(const CandidateWindow &) = delete;
    CandidateWindow & operator=(const CandidateWindow &) = delete;

    // 创建窗口（首次调用时真正建窗口）。失败返回 false。
    bool ensure_window(HINSTANCE inst);
    void destroy();

    // 显示 / 隐藏
    //
    // preedit_caret：预编辑串里的光标位置（字符下标，含音节间空格）。
    // 传 SIZE_MAX 表示「不画光标」（光标在末尾，或调用方不关心）。
    //
    // 为什么要在候选窗里画：文档里的系统插入点太细，一眼看不见。
    // 用户在拼音串里挪光标改错字时，候选窗那行大字号拼音才是他真正
    // 在盯的地方（截图里 zen|me 那道竖线在文档里几乎看不清）。
    void show(const RECT & caret, const std::string & preedit,
              const std::vector<engine::Candidate> & cands, int page, int page_size, int highlight,
              size_t preedit_caret = SIZE_MAX);
    void hide();
    bool visible() const { return visible_; }

    // 鼠标点击候选（返回选中的页内下标，-1 表示没点中）
    void set_on_click(std::function<void(int)> cb) { on_click_ = std::move(cb); }

    void set_theme(const Theme & t) { theme_ = t; }
    const Theme & theme() const { return theme_; }

    // 窗口尺寸（给定位用）
    int width() const { return width_; }
    int height() const { return height_; }
    // 自测需要直接操作 HWND（PrintWindow 抓内容）
    HWND hwnd() const { return hwnd_; }

    // ---- 离屏自测 ----
    // 不开窗口，把当前状态渲染到内存位图，返回 BGRA 像素。
    // 自测用它验证「候选窗到底画没画出来」，不再靠人眼看截图。
    // 返回 false 表示工厂/渲染目标创建失败。
    bool render_to_pixels(std::vector<unsigned char> & bgra_out, int & w, int & h);
    // 直接喂状态，不需要真窗口（render_to_pixels 用）
    void set_state_for_test(const std::string & preedit,
                            const std::vector<engine::Candidate> & cands, int page, int page_size,
                            int highlight, size_t preedit_caret = SIZE_MAX);

private:
    HWND hwnd_ = nullptr;
    ID2D1Factory * d2d_ = nullptr;
    ID2D1HwndRenderTarget * rt_ = nullptr;
    IDWriteFactory * dwrite_ = nullptr;
    IDWriteTextFormat * font_ = nullptr;
    IDWriteTextFormat * font_dim_ = nullptr;

    Theme theme_;
    std::string preedit_;
    // 预编辑光标位置。SIZE_MAX = 不画。
    size_t preedit_caret_ = SIZE_MAX;
    std::vector<engine::Candidate> cands_;
    int page_ = 0, page_size_ = 9, highlight_ = 0;
    int width_ = 0, height_ = 0;
    bool visible_ = false;
    // 每个候选的点击热区（客户区坐标）
    struct Hot { RECT r; int idx; };
    std::vector<Hot> hots_;
    std::function<void(int)> on_click_;

    bool ensure_factories();
    bool create_resources();
    void release_resources();
    void prepare_layout();
    void layout();
    void draw(ID2D1RenderTarget * rt, float w, float h);
    void paint();
    static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
    static CandidateWindow * from_hwnd(HWND h);
};

// 注册窗口类（进程内一次）
bool register_window_class(HINSTANCE inst);

}  // namespace mo::ui
