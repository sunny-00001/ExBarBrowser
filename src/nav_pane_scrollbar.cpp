// 导航树竖直滚动条的自绘实现（原理与取舍见 nav_pane_scrollbar.h 顶部）。
#include "nav_pane_scrollbar.h"

#include "theme.h"
#include "ui_draw.h"

#include <commctrl.h>

#include <algorithm>

namespace navpane {
namespace {

// 与文件列表滚动条同一组令牌（custom_file_list_paint.cpp:20），观感才一致。
constexpr int kScrollW96 = 12;
constexpr int kThumbMin96 = 20;

// 拖拽中。捕获是**全局独占**的（同一时刻只有一个窗口能持有），所以单个
// 静态量对"双栏两个导航树"也是安全的；写坏的话症状是"拖一边动两边"，不会更糟。
bool g_dragging = false;

struct Geom {
    RECT bar{};        // 客户区右侧那一条（客户区坐标）
    int thumbY = 0;
    int thumbH = 0;
    int total = 0;
    int vis = 0;
    int pos = 0;
    int maxScroll = 0;
};

// 滚动条占的那一条。宽度取文件列表同款逻辑宽（12dp），不取 SM_CXVSCROLL（17px）——
// 系统那条原生条已经没有像素可画了（非客户区宽 0），这里只是"我们打算画多宽"。
bool BarRect(HWND tv, const Theme& t, RECT* out) {
    RECT cr{};
    if (!GetClientRect(tv, &cr)) return false;
    const int w = std::max(1, t.S(kScrollW96));
    // 树本身太窄时不画：否则一条 12px 的滑块会盖掉大半个树。
    if (cr.right - cr.left < w * 4) return false;
    out->left = cr.right - w;
    out->top = cr.top;
    out->right = cr.right;
    out->bottom = cr.bottom;
    return true;
}

// 读滚动状态。
//
// `GetScrollInfo` 是主路径：TreeView 在需要滚动时会自己维护 nPos/nPage/nMax
// （`WS_VSCROLL` 样式位保留着，所以这套状态一直是活的）。
//
// 兜底路径（`GetScrollInfo` 失败或 nPage==0）：用 `TVM_GETCOUNT` + 行高现算。
// 这条只在控件还没维护滚动信息（刚建树那一帧）时才该走到。
bool ReadScroll(HWND tv, const RECT& bar, Geom* g) {
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL;
    if (GetScrollInfo(tv, SB_VERT, &si)) {
        g->total = si.nMax - si.nMin + 1;
        g->vis = static_cast<int>(si.nPage);
        g->pos = static_cast<int>(si.nPos);
        if (g->vis > 0 && g->total > g->vis) {
            g->maxScroll = g->total - g->vis;
            return true;
        }
    }
    // 兜底：条目数 × 行高。
    const int count = static_cast<int>(SendMessageW(tv, TVM_GETCOUNT, 0, 0));
    const HTREEITEM first =
        reinterpret_cast<HTREEITEM>(SendMessageW(tv, TVM_GETNEXTITEM, TVGN_FIRSTVISIBLE, 0));
    if (count <= 0 || !first) return false;
    RECT ir{};
    if (!SendMessageW(tv, TVM_GETITEMRECT, reinterpret_cast<WPARAM>(first),
                      reinterpret_cast<LPARAM>(&ir)))
        return false;
    const int rowH = std::max(1, static_cast<int>(ir.bottom - ir.top));
    g->total = count;
    g->vis = std::max(1, static_cast<int>(bar.bottom - bar.top) / rowH);
    if (g->total <= g->vis) return false;
    g->maxScroll = g->total - g->vis;
    g->pos = 0;   // 兜底路径拿不到位置，滑块画在顶上（下一帧 GetScrollInfo 就好了）
    return true;
}

bool ComputeGeom(HWND tv, const Theme& t, Geom* g) {
    if (!tv || !g) return false;
    if (!BarRect(tv, t, &g->bar)) return false;
    if (!ReadScroll(tv, g->bar, g)) return false;
    const int trackH = g->bar.bottom - g->bar.top;
    const int minH = std::max(1, t.S(kThumbMin96));
    g->thumbH = std::max(minH, static_cast<int>(
                                   static_cast<long long>(trackH) * g->vis / g->total));
    g->thumbH = std::min(g->thumbH, trackH);
    const int travel = trackH - g->thumbH;
    const int pos = std::min(std::max(g->pos, 0), g->maxScroll);
    g->thumbY = g->bar.top + (g->maxScroll > 0
                                  ? static_cast<int>(static_cast<long long>(travel) * pos /
                                                     g->maxScroll)
                                  : 0);
    return true;
}

// 把滚动位置挪到 target（顶部条目索引）。
//
// 【为什么不用 `SB_THUMBPOSITION`】实测无效 —— 对 `SysTreeView32` 发
// `WM_VSCROLL(MAKEWPARAM(SB_THUMBPOSITION, n))` 与 `SB_THUMBTRACK`，`nPos` **纹丝不动**
// （探针 `tmp_probe/probe_scroll_method.py`：A/B/C 三条全 0）。同样无效的还有两个
// **假成功**：`SetScrollInfo(SIF_POS)` 与 `TVM_ENSUREVISIBLE` 会把 `nPos` 改成目标值，
// 但 `TVGN_FIRSTVISIBLE` 不变 —— 数字动了、画面没动，拖滑块会"看着像在工作"。
// 真能搬画面的只有 `SB_LINEUP/DOWN`、`SB_PAGEUP/DOWN`、`SB_TOP`、`SB_BOTTOM`。
//
// 而且 `SB_PAGEDOWN` 一步只走 **nPage-1 行**（实测 nPage=8 时 0→7），所以不能按
// 步长算好发几条，必须**每发一条就回读一次 nPos**，以"没再前进"作为终止条件。
void ScrollToPos(HWND tv, int target) {
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_POS | SIF_RANGE | SIF_PAGE;
    for (int guard = 0; guard < 20000; ++guard) {
        if (!GetScrollInfo(tv, SB_VERT, &si)) return;
        const int pos = si.nPos;
        const int page = std::max(1, static_cast<int>(si.nPage));
        const int maxPos = std::max(0, si.nMax - static_cast<int>(si.nPage) + 1);
        const int want = std::min(std::max(target, 0), maxPos);
        if (pos == want) return;
        // 两端抄近路：SB_TOP / SB_BOTTOM 各一条消息搞定（同样实测有效）。
        if (want == 0) {
            SendMessageW(tv, WM_VSCROLL, SB_TOP, 0);
        } else if (want == maxPos) {
            SendMessageW(tv, WM_VSCROLL, SB_BOTTOM, 0);
        } else {
            const int delta = want - pos;
            UINT code;
            if (delta > 0) code = (delta >= page) ? SB_PAGEDOWN : SB_LINEDOWN;
            else code = (delta <= -page) ? SB_PAGEUP : SB_LINEUP;
            SendMessageW(tv, WM_VSCROLL, code, 0);
        }
        SCROLLINFO after{};
        after.cbSize = sizeof(after);
        after.fMask = SIF_POS;
        if (!GetScrollInfo(tv, SB_VERT, &after) || after.nPos == pos) return;  // 走不动了
    }
}

// 把光标 y 换算成"滑块中心跟着光标走"的目标 top 索引。
int TargetPosForY(const Geom& g, int y) {
    const int travel = (g.bar.bottom - g.bar.top) - g.thumbH;
    if (travel <= 0 || g.maxScroll <= 0) return 0;
    int rel = y - g.bar.top - g.thumbH / 2;
    rel = std::min(std::max(rel, 0), travel);
    return static_cast<int>(static_cast<long long>(rel) * g.maxScroll / travel);
}

}  // namespace

bool HandleNcCalcSize(HWND tv, WPARAM wp, LPARAM lp) {
    if (!tv || !IsWindow(tv) || !lp) return false;
    // 样式位没开时系统本来就没留那一条，再往右推就是推出窗口外。
    if ((GetWindowLongPtrW(tv, GWL_STYLE) & WS_VSCROLL) == 0) return false;
    // wParam==FALSE 只出现在"窗口没有滚动条样式"的老路径上，上面已经排除。
    if (!wp) return false;

    // 先让默认过程把 rgrc[0] 从"窗口矩形"算成"客户区矩形"，再把它往右推。
    DefSubclassProc(tv, WM_NCCALCSIZE, wp, lp);
    auto* p = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
    // 带宽**实测**而不是查 SM_CXVSCROLL：`rgrc[1]` 是窗口矩形、`rgrc[0]` 现在是
    // 客户区矩形，两者右边界之差就是系统刚给滚动条留的那一条 —— 精确，且天然带 DPI。
    int band = static_cast<int>(p->rgrc[1].right - p->rgrc[0].right);
    if (band <= 0) {
        // 极少数路径下 `rgrc[1]` 没填：退回度量值，宁可多推一点也不留一条缝。
        band = MulDiv(GetSystemMetrics(SM_CXVSCROLL), DpiOf(tv), 96);
    }
    if (band > 0) p->rgrc[0].right += band;
    // 【这里必须无条件返回 true】默认过程已经跑过了，调用方若再调一次
    // `DefSubclassProc` 就是同一帧算两遍客户区（第二次还会把带宽再留出来）。
    return true;
}

void ApplyNoNcBand(HWND tv) {
    if (!tv || !IsWindow(tv)) return;
    if ((GetWindowLongPtrW(tv, GWL_STYLE) & WS_VSCROLL) == 0) return;
    // 【幂等闸门，也是防递归的唯一手段】`SWP_FRAMECHANGED` 会重发 `WM_NCCALCSIZE`
    // 与 `WM_SIZE`，而 `WM_SIZE` 的处理里又会调回这里 —— 不设闸门就是无限递归。
    // 判据用"客户区宽度够不够满"：子控件没有边框，非客户区宽度 0 时两者必然相等。
    RECT wr{}, cr{};
    if (!GetWindowRect(tv, &wr) || !GetClientRect(tv, &cr)) return;
    if (cr.right - cr.left >= wr.right - wr.left) return;   // 已经满宽，不必再抖一次
    SetWindowPos(tv, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void PaintScrollbar(HWND tv, HDC dc, const Theme& t) {
    Geom g;
    if (!ComputeGeom(tv, t, &g)) return;

    HDC target = dc;
    bool owned = false;
    if (!target) {
        target = GetDC(tv);
        owned = true;
    }
    if (!target) return;

    const int saved = SaveDC(target);
    IntersectClipRect(target, g.bar.left, g.bar.top, g.bar.right, g.bar.bottom);
    // **不画轨道**：非客户区带宽被压成 0 之后，这一截就是树自己的客户区，底色是
    // TVM_SETBKCOLOR 设的那个值（材质下是纯黑 ⇒ 框延伸遮罩后就是材质）。
    // 画轨道反而会盖掉它 —— 这正是"和文件列表同一套"的关键差别。
    const int inset = std::max(1, static_cast<int>(g.bar.right - g.bar.left) / 4);
    ui::FillRound(target,
                  RECT{g.bar.left + inset, g.thumbY, g.bar.right - inset,
                       g.thumbY + g.thumbH},
                  t.listHot, t.R(3));
    RestoreDC(target, saved);
    if (owned) ReleaseDC(tv, target);
}

namespace {

bool MouseDown(HWND tv, POINT pt, const Theme& t) {
    Geom g;
    if (!ComputeGeom(tv, t, &g)) return false;
    if (pt.x < g.bar.left) return false;   // 不在滚动条上：交还给树（点行/展开）
    if (pt.y >= g.thumbY && pt.y < g.thumbY + g.thumbH) {
        g_dragging = true;
        SetCapture(tv);
        return true;
    }
    // 轨道空白：翻页（与原生条一致，一页 = 一屏）。
    const int dir = pt.y < g.thumbY ? -1 : 1;
    const int target = std::min(std::max(g.pos + dir * g.vis, 0), g.maxScroll);
    ScrollToPos(tv, target);
    InvalidateRect(tv, nullptr, FALSE);
    return true;
}

bool MouseMove(HWND tv, POINT pt, const Theme& t) {
    if (!g_dragging) return false;
    Geom g;
    if (!ComputeGeom(tv, t, &g)) return true;   // 拖拽中几何失效：吃掉这一下，别让树选行
    // 拖拽时鼠标每次只挪几像素，换算出的 delta 也就几行 —— 阶梯几乎总是一两条消息。
    ScrollToPos(tv, TargetPosForY(g, pt.y));
    InvalidateRect(tv, nullptr, FALSE);
    return true;
}

}  // namespace

bool ScrollbarMouseUp(HWND tv) {
    if (!g_dragging) return false;
    g_dragging = false;
    if (GetCapture() == tv) ReleaseCapture();
    if (tv && IsWindow(tv)) InvalidateRect(tv, nullptr, FALSE);
    return true;
}

bool ScrollbarHandleMouse(HWND tv, UINT msg, POINT pt, const Theme& t) {
    if (msg == WM_LBUTTONDOWN) return MouseDown(tv, pt, t);
    if (msg == WM_MOUSEMOVE) return MouseMove(tv, pt, t);
    if (msg == WM_LBUTTONUP) return ScrollbarMouseUp(tv);
    return false;
}

}  // namespace navpane
