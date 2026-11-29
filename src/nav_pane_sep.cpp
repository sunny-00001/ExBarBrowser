// 组间分隔线的绘制实现（原理见 nav_pane_sep.h 顶部）。
#include "nav_pane_sep.h"

#include "nav_pane.h"   // NavPane::ComputeSeparatorYs / PaintSeparatorLines 的成员定义
#include "nav_pane_scrollbar.h"   // PaintScrollbar（PaintTreeOverlays 里一并叠绘）
#include "ui_draw.h"

namespace navpane {

void DrawSeparatorLines(HDC dc, const std::vector<int>& ys, int width, int height,
                        COLORREF color) {
    if (!dc || width <= 0 || height <= 0 || ys.empty()) return;
    if (color == CLR_INVALID) return;
    for (const int y : ys) {
        if (y < 0 || y >= height) continue;
        // FillRect 画的是 [left, right) x [top, bottom)，所以 bottom = y+1 正好 1px。
        // 画刷不自己建：实心画刷的唯一入口是 ui::FillRectColor（画刷由它创建并销毁）。
        const RECT r{kSepLeftInset, y, width, y + 1};
        ui::FillRectColor(dc, r, color);
    }
}

}  // namespace navpane

// ---------------------------------------------------------------------------
// 下面两个是 NavPane 的成员（定义放这里纯粹是为了让 nav_pane.cpp 不超行数额度）。
// 它们只依赖 nav_pane.h 里的私有成员，不新增任何跨 TU 契约。
// ---------------------------------------------------------------------------

// 算出组界线在**内部树客户区**里的 y 坐标。
//
// 【坐标系 —— 探针 75 实测，别再猜】
// INameSpaceTreeControl::GetItemRect 给的是**屏幕坐标**：实测三个根的矩形是
// (9,32,307,52) / (9,52,307,52+20) / (9,72,...)，而那个 NSTC 窗口的屏幕原点
// 正好是 (9,32) —— 也就是说矩形是相对**树窗口**的屏幕位置。
// 所以要换算成树客户区坐标，用 ScreenToClient(内部树)。
std::vector<int> navpane::NavPane::ComputeSeparatorYs(HWND tv) {
    std::vector<int> ys;
    if (!tree_ || !tv) return ys;
    RECT cr{};
    if (!GetClientRect(tv, &cr)) return ys;
    for (const SepItem& si : sepItems_) {
        // 用缓存的 item（见 sepItems_ 的说明），不在绘制路径上做 shell 调用。
        IShellItem* item = si.item;
        if (!item) continue;
        RECT r{};
        const HRESULT hr = tree_->GetItemRect(item, &r);
        if (FAILED(hr)) continue;
        POINT tl{r.left, r.top};
        ScreenToClient(tv, &tl);
        // 线的位置 = 新组第一行的**上边界**（= 上一行的下边界）。
        const int y = tl.y - 1;
        if (y < 0 || y >= cr.bottom) continue;   // 滚出可视区就不画
        ys.push_back(y);
    }
    return ys;
}

// 在树的 DC 上补画分隔线。
//
// 【为什么这里可以安全地回 NSTC 取行矩形】此刻树的 WM_PAINT 已经走完
// （DefSubclassProc 返回之后才走到这里），GetItemRect 是一次普通的跨窗口
// 消息，不会重入树的绘制状态。paintingSep_ 是第二道保险：万一 NSTC 内部
// 又触发了一次 WM_PAINT，也不许递归下去。
void navpane::NavPane::PaintSeparatorLines(HWND tv, HDC dc) {
    if (!tv) return;
    if (paintingSep_) return;
    paintingSep_ = true;

    RECT cr{};
    GetClientRect(tv, &cr);
    const int w = cr.right - cr.left;
    const int h = cr.bottom - cr.top;

    HDC target = dc;
    bool owned = false;
    if (!target) {
        target = GetDC(tv);
        owned = true;
    }
    if (target && w > 0 && h > 0) {
        std::vector<int> ys = ComputeSeparatorYs(tv);
        sepYs_ = ys;
        navpane::DrawSeparatorLines(target, ys, w, h, sepColor_);
    }
    if (owned && target) ReleaseDC(tv, target);

    paintingSep_ = false;
}

// 树的全部叠绘：组间分隔线 + 竖直滑块。两条都画在**树的客户区**里，
// 所以必须叠在树自己画完之后 —— 见 TreeSubclassProc 的 WM_PAINT 分支。
void navpane::NavPane::PaintTreeOverlays(HWND tv, HDC dc) {
    if (!tv) return;
    PaintSeparatorLines(tv, dc);
    if (theme_) navpane::PaintScrollbar(tv, dc, *theme_);
}
