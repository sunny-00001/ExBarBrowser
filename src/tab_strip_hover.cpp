// 标签悬停预览的定时器管理：从 tab_strip_input.cpp 拆出，守 500 行硬上限。
//
// 语义：hover 落到某个标签上先"预备"，停够 500ms 才真去枚举目录并弹浮层；
// 换标签/离开/点击都取消。这样鼠标只是掠过标签栏时不会连续弹闪。
#include "tab_strip.h"

#include "tab_hover_preview.h"

void TabStrip::UpdateHoverPreview(HWND h) {
    if (hoverKind_ == kTab && hoverIndex_ >= 0) {
        if (hoverPreviewTab_ == hoverIndex_) return;
        hoverPreviewTab_ = hoverIndex_;
        if (h) {
            KillTimer(h, kHoverPreviewTimer);
            SetTimer(h, kHoverPreviewTimer, kHoverPreviewDelayMs, nullptr);
        }
        return;
    }
    CancelHoverPreview(h);
}

void TabStrip::CancelHoverPreview(HWND h) {
    if (h) KillTimer(h, kHoverPreviewTimer);
    hoverPreviewTab_ = -1;
    hoverPreview_.Hide();
}

int TabStrip::ShowHoverPreview(HWND h) {
    if (h) KillTimer(h, kHoverPreviewTimer);
    if (hoverPreviewTab_ < 0 || hoverPreviewTab_ >= static_cast<int>(items_.size()) ||
        hoverPreviewTab_ >= static_cast<int>(tabRects_.size()) || !theme_ || dragging_)
        return 0;
    const RECT& r = tabRects_[static_cast<size_t>(hoverPreviewTab_)];
    POINT anchor{(r.left + r.right) / 2, r.bottom};
    ClientToScreen(h, &anchor);
    hoverPreview_.Show(h, *theme_, items_[static_cast<size_t>(hoverPreviewTab_)].path, anchor);
    return 0;
}
