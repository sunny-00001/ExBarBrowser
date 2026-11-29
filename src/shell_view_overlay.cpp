// 覆盖窗（原生滚动条 / 列标题）的补挂调度。
//
// 【为什么单独成文件】这两个函数不属于"浏览器生命周期"，而是"DirectUI 子控件
// 什么时候才建出来"的时序问题：DirectUI 在内容加载过程中才创建 ScrollBar 与
// 列头，OnViewCreated 那一刻往往还拿不到。它们只是按固定节奏重试 Install，
// 与深浅色重建（shell_view_theme.cpp）是两件事 —— 混在一起会让人以为改主题
// 就得动这段节奏。
#include "shell_view.h"

#include <shobjidl.h>

#include "shell_chrome.h"
#include "shell_scrollbar.h"
#include "shell_view_helpers.h"

// 原生 shell 滚动条自绘的补挂定时器（见 shell_scrollbar.h）。
//
// 120ms x 12 = 1.44s 覆盖一次慢导航；次数用完就 KillTimer，不常驻 ——
// 下一次导航 / 换肤会重新排。
void ShellView::ScheduleScrollbarPaint() {
    if (!container_) return;
    scrollbarTries_ = 0;
    SetTimer(container_, kScrollbarPaintTimer, 120, nullptr);
}

void ShellView::OnScrollbarPaintTimer() {
    if (!container_) {
        scrollbarTries_ = 0;
        return;
    }
    // 挂到当前视图窗口（SHELLDLL_DefView）上；拿不到就退回容器，覆盖面更大一点。
    HWND root = container_;
    IShellView* v = CurrentView();
    if (v) {
        HWND view = nullptr;
        if (SUCCEEDED(v->GetWindow(&view)) && view) root = view;
    }
    shellscroll::Install(container_, root, &theme_);
    // 列标题覆盖窗也在这一拍补挂：Install 内部会 AddRef 视图，
    // 所以这里可以在 Release 之前把它传进去。
    shellchrome::Install(container_, root, v, &theme_);
    if (v) v->Release();
    if (++scrollbarTries_ >= 12) {
        KillTimer(container_, kScrollbarPaintTimer);
        scrollbarTries_ = 0;
    }
}
