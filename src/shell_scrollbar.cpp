// 原生 shell 滚动条（竖 + 横）的自绘实现（原理与实测数据见 shell_scrollbar.h 顶部）。
#include "shell_scrollbar.h"

#include <commctrl.h>

#include <algorithm>

#include "log.h"
#include "theme.h"
#include "ui_draw.h"

namespace shellscroll {
namespace {

constexpr UINT_PTR kPollTimerId = 0x5B01;
constexpr int kPollMs = 60;
// 与自绘列表滚动条同一组令牌（custom_file_list_paint.cpp），观感才一致。
constexpr int kThumbMin96 = 20;

// 【为什么是两条】DirectUI 在内容溢出时建**两个**独立 `ScrollBar` 子窗口：
//   竖直：`CtrlNotifySink(2529,143,2550,1560)` → `ScrollBar`（`SBS_VERT`）
//   水平：`CtrlNotifySink(230,539,749,560)`  → `ScrollBar`（无 `SBS_VERT`，即 `SBS_HORZ`）
// 水平条只在"列总宽超出视图宽"时出现（实测 780x600 窗口下才 vis=1）。
// 旧实现只找 `SBS_VERT`，于是水平条一直是原生黑条 —— 用户截图底部那条
// `y=737..755 / 值 23 / 滑块 149` 就是它（不参与遮罩，所以永远是死色）。
enum Axis { kVert = 0, kHorz = 1, kAxisCount = 2 };

struct Bar {
    HWND overlay = nullptr;
    HWND native = nullptr;      // 被隐藏的原生 ScrollBar（滚动状态的真相源）
    HWND sink = nullptr;        // 它的父 CtrlNotifySink（WM_*SCROLL 的接收者）
    bool dragging = false;
    int dragGrab = 0;           // 按下点相对滑块起点的偏移
    int lastPos = -1;
    // 上一次"不接管"的原因（字符串字面量地址，可安全比较）。只用于抑制
    // 重复日志 —— 轮询定时器每 60ms 调一次 Install，同一个原因会刷很多行。
    const wchar_t* lastWhy = nullptr;
};

struct State {
    Bar bar[kAxisCount];
    const Theme* theme = nullptr;
};
State g;

// 滑块几何。竖条里 start/len 是 y/高度，横条里是 x/宽度 —— 同一套字段，
// 免得为两个方向各写一份读状态与命中测试（两份必然走偏）。
struct Geom {
    int trackStart = 0;
    int trackLen = 0;
    int thumbStart = 0;
    int thumbLen = 0;
};

bool IsVert(Axis ax) { return ax == kVert; }

// 读滚动状态并算滑块几何。返回 false = 不需要滚动（只留底色）。
// 【必须是 SB_CTL】对滚动条控件自身取状态；传 SB_VERT / SB_HORZ 必然失败。
bool ReadScroll(HWND sb, const RECT& rc, const Theme& t, Axis ax, Geom* out) {
    if (!sb) return false;
    const int cross = IsVert(ax) ? static_cast<int>(rc.right - rc.left)
                                 : static_cast<int>(rc.bottom - rc.top);
    const int len = IsVert(ax) ? static_cast<int>(rc.bottom - rc.top)
                               : static_cast<int>(rc.right - rc.left);
    if (len <= 0) return false;
    // 与原控件一致的几何：两端各留一个"宽 x 宽"的箭头按钮区（我们不画图标，
    // 只留底色）。保留它，拖动时的命中手感才和原生一致。
    const int arrow = std::min(cross, std::max(1, len / 4));
    out->trackStart = (IsVert(ax) ? rc.top : rc.left) + arrow;
    out->trackLen = std::max(1, len - arrow * 2);

    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL;
    if (!GetScrollInfo(sb, SB_CTL, &si)) return false;
    const int total = si.nMax - si.nMin + 1;
    const int vis = static_cast<int>(si.nPage);
    if (vis <= 0 || total <= vis) return false;
    const int maxScroll = total - vis;

    const int minLen = std::max(1, t.S(kThumbMin96));
    out->thumbLen =
        std::max(minLen, static_cast<int>(static_cast<long long>(out->trackLen) * vis / total));
    out->thumbLen = std::min(out->thumbLen, out->trackLen);
    const int travel = out->trackLen - out->thumbLen;
    const int pos = std::min(std::max(si.nPos, 0), maxScroll);
    out->thumbStart =
        out->trackStart +
        (maxScroll > 0 ? static_cast<int>(static_cast<long long>(travel) * pos / maxScroll) : 0);
    return true;
}

// 把滚动位置挪到 target。
//
// 只用 `SB_TOP/BOTTOM/PAGE*/LINE*`：`SB_THUMBPOSITION` 这类"绝对位置"消息对
// shell 托管的滚动条实测不可靠（与 SysTreeView32 同样的坑，见 nav_pane_scrollbar.h）。
// 因此每发一条就回读一次 nPos，以"没再前进"为终止条件 —— 不能按步长算条数。
//
// 【横竖共用同一组 SB_* 码】`SB_LINELEFT==SB_LINEUP==0`、`SB_PAGERIGHT==SB_PAGEDOWN==3`、
// `SB_LEFT==SB_TOP==6`、`SB_RIGHT==SB_BOTTOM==7` —— 数值本就相同，只有消息不同。
void ScrollToPos(Axis ax, int target) {
    Bar& b = g.bar[ax];
    if (!b.native || !b.sink) return;
    const UINT msg = IsVert(ax) ? WM_VSCROLL : WM_HSCROLL;
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL;
    for (int guard = 0; guard < 400; ++guard) {
        if (!GetScrollInfo(b.native, SB_CTL, &si)) return;
        const int pos = si.nPos;
        const int page = std::max(1, static_cast<int>(si.nPage));
        const int maxPos = std::max(0, si.nMax - static_cast<int>(si.nPage) + 1);
        const int want = std::min(std::max(target, 0), maxPos);
        if (pos == want) return;
        if (want == 0) {
            SendMessageW(b.sink, msg, SB_TOP, reinterpret_cast<LPARAM>(b.native));
        } else if (want == maxPos) {
            SendMessageW(b.sink, msg, SB_BOTTOM, reinterpret_cast<LPARAM>(b.native));
        } else {
            const int delta = want - pos;
            UINT code;
            if (delta > 0) code = (delta >= page) ? SB_PAGEDOWN : SB_LINEDOWN;
            else code = (delta <= -page) ? SB_PAGEUP : SB_LINEUP;
            SendMessageW(b.sink, msg, code, reinterpret_cast<LPARAM>(b.native));
        }
        SCROLLINFO after{};
        after.cbSize = sizeof(after);
        after.fMask = SIF_POS;
        if (!GetScrollInfo(b.native, SB_CTL, &after) || after.nPos == pos) return;   // 走不动了
    }
}

void PaintOverlay(HWND h, HDC dc, Axis ax) {
    const Theme* t = g.theme;
    if (!t) return;
    RECT rc{};
    if (!GetClientRect(h, &rc)) return;
    // 槽底走 BarBackgroundFill（= SurfaceBackgroundFill(t, t.bg)）。
    //
    // 【2026-11-29 定案】材质下返回 `t.bg`（深色 #191919），与 shell 画的列表底同值
    // ⇒ 遮罩后两边一样亮。曾经返回纯黑，于是那条槽比两侧暗 25 级 ——
    // 用户报的"滚动条还是黑色的"就是它。四条改不动 shell 的路见 theme.cpp。
ui::FillRectColor(dc, rc, BarBackgroundFill(*t));
    Geom geo;
    if (!ReadScroll(g.bar[ax].native, rc, *t, ax, &geo)) return;
    const int inset = std::max(
        1, (IsVert(ax) ? static_cast<int>(rc.right - rc.left)
                       : static_cast<int>(rc.bottom - rc.top)) /
               4);
    RECT thumb;
    if (IsVert(ax)) {
        thumb = RECT{rc.left + inset, geo.thumbStart, rc.right - inset,
                     geo.thumbStart + geo.thumbLen};
    } else {
        thumb = RECT{geo.thumbStart, rc.top + inset, geo.thumbStart + geo.thumbLen,
                     rc.bottom - inset};
    }
    ui::FillRound(dc, thumb, t->listHot, t->R(3));
}

// 这条滚动条此刻是否真的需要滚动。
//
// 【为什么要判】DirectUI 总是创建那两个 ScrollBar 窗口（内容少时只是 vis=0 或
// 0x0 尺寸），而我们的覆盖窗口一旦建出来就一直在原位画底色 —— 内容少的目录
// 会留下一条谁也不需要的底色带（用户报的"无需滚动时也会留下背景块"）。
bool NeedScroll(HWND sb) {
    if (!sb || !IsWindow(sb)) return false;
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL;
    if (!GetScrollInfo(sb, SB_CTL, &si)) return false;
    const int total = si.nMax - si.nMin + 1;
    return si.nPage > 0 && total > static_cast<int>(si.nPage);
}

// 覆盖窗口用系统 `STATIC` 类 + 子类接管绘制：不新增我们自己的窗口类
// （identity.h 是类名唯一来源，且规则 R12 要求控制类总数）。
constexpr UINT_PTR kSubclassId = 0x455B;

// 覆盖窗 → 方向的映射。窗口只有一个 HWND，方向只能靠状态反查。
Axis AxisOf(HWND h) { return (g.bar[kHorz].overlay == h) ? kHorz : kVert; }

// 鼠标坐标沿滚动方向的分量（竖条取 y，横条取 x）。
int Along(Axis ax, LPARAM l) {
    return IsVert(ax) ? static_cast<short>(HIWORD(l)) : static_cast<short>(LOWORD(l));
}

LRESULT CALLBACK OverlayProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id,
                             DWORD_PTR ref) {
    (void)id;
    (void)ref;
    const Axis ax = AxisOf(h);
    Bar& b = g.bar[ax];
    switch (m) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(h, &ps);
            if (dc) PaintOverlay(h, dc, ax);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;   // 整块在 WM_PAINT 里填满，再擦只会闪
        case WM_LBUTTONDOWN: {
            if (!g.theme) return 0;
            RECT rc{};
            GetClientRect(h, &rc);
            Geom geo;
            if (!ReadScroll(b.native, rc, *g.theme, ax, &geo)) return 0;
            const int p = Along(ax, l);
            if (p >= geo.thumbStart && p < geo.thumbStart + geo.thumbLen) {
                b.dragging = true;
                b.dragGrab = p - geo.thumbStart;
                SetCapture(h);
            } else {
                // 轨道空白：翻一页（与原生一致）
                SCROLLINFO si{};
                si.cbSize = sizeof(si);
                si.fMask = SIF_ALL;
                if (GetScrollInfo(b.native, SB_CTL, &si)) {
                    const int page = std::max(1, static_cast<int>(si.nPage));
                    const int maxPos = std::max(0, si.nMax - static_cast<int>(si.nPage) + 1);
                    const int dir = p < geo.thumbStart ? -1 : 1;
                    ScrollToPos(ax, std::min(std::max(si.nPos + dir * page, 0), maxPos));
                }
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!b.dragging || !g.theme) return 0;
            RECT rc{};
            GetClientRect(h, &rc);
            Geom geo;
            if (!ReadScroll(b.native, rc, *g.theme, ax, &geo)) return 0;
            SCROLLINFO si{};
            si.cbSize = sizeof(si);
            si.fMask = SIF_ALL;
            if (!GetScrollInfo(b.native, SB_CTL, &si)) return 0;
            const int maxPos = std::max(0, si.nMax - static_cast<int>(si.nPage) + 1);
            const int travel = geo.trackLen - geo.thumbLen;
            if (travel <= 0 || maxPos <= 0) return 0;
            int rel = Along(ax, l) - b.dragGrab - geo.trackStart;
            rel = std::min(std::max(rel, 0), travel);
            ScrollToPos(ax, static_cast<int>(static_cast<long long>(rel) * maxPos / travel));
            return 0;
        }
        case WM_LBUTTONUP:
            if (b.dragging) {
                b.dragging = false;
                if (GetCapture() == h) ReleaseCapture();
            }
            return 0;
        case WM_CAPTURECHANGED:
            b.dragging = false;
            return 0;
        case WM_TIMER:
            if (w == kPollTimerId) {
                // 守护三件事：原生条可能被 DirectUI 在布局变化时加回来；
                // 滚动位置可能被滚轮/键盘改掉，滑块要跟上；内容变化后可能
                // 不再需要滚动（或反过来）。
                if (b.native && IsWindow(b.native)) {
                    if (IsWindowVisible(b.native)) ShowWindow(b.native, SW_HIDE);
                    const bool need = NeedScroll(b.native);
                    if (need != (IsWindowVisible(h) != FALSE))
                        ShowWindow(h, need ? SW_SHOWNA : SW_HIDE);
                    SCROLLINFO si{};
                    si.cbSize = sizeof(si);
                    si.fMask = SIF_POS;
                    if (GetScrollInfo(b.native, SB_CTL, &si) && si.nPos != b.lastPos) {
                        b.lastPos = si.nPos;
                        InvalidateRect(h, nullptr, FALSE);
                    }
                }
            }
            return 0;
        case WM_NCDESTROY:
            KillTimer(h, kPollTimerId);
            if (b.overlay == h) {
                b.overlay = nullptr;
                b.dragging = false;
            }
            RemoveWindowSubclass(h, OverlayProc, kSubclassId);
            break;
        default:
            break;
    }
    return DefSubclassProc(h, m, w, l);
}

// 收工：藏掉覆盖窗口、把原生条还原。凡是"不需要接管"的路径都走这里，
// 不留任何残影 —— 这是本轮修复的核心。
void StandDown(Axis ax) {
    Bar& b = g.bar[ax];
    if (b.overlay && IsWindow(b.overlay)) ShowWindow(b.overlay, SW_HIDE);
    if (b.native && IsWindow(b.native)) ShowWindow(b.native, SW_SHOWNA);
}

// 带原因的收工。早退路径各说一句，日志里才看得出"为什么没接管"——
// 只打一句通用的 StandDown，排查时仍然要回去读代码。
// 同一原因只记一次（见 Bar::lastWhy），避免轮询定时器把日志刷满。
void StandDown(Axis ax, const wchar_t* why) {
    Bar& b = g.bar[ax];
    if (why != b.lastWhy) {
        b.lastWhy = why;
        LogDbg(L"[shellscroll] %s不接管：%s", IsVert(ax) ? L"竖条" : L"横条", why);
    }
    StandDown(ax);
}

struct Found {
    HWND vert = nullptr;
    HWND horz = nullptr;
};

BOOL CALLBACK FindBar(HWND h, LPARAM lp) {
    wchar_t cls[64] = L"";
    GetClassNameW(h, cls, _countof(cls));
    if (wcscmp(cls, L"ScrollBar") != 0) return TRUE;
    Found* f = reinterpret_cast<Found*>(lp);
    if (GetWindowLongPtrW(h, GWL_STYLE) & SBS_VERT) {
        if (!f->vert) f->vert = h;
    } else {
        // 没有 SBS_VERT 的就是横向（`SBS_HORZ` == 0，无法用位测，只能反判）。
        if (!f->horz) f->horz = h;
    }
    return TRUE;
}

void InstallOne(Axis ax, HWND container, HWND bar) {
    Bar& b = g.bar[ax];
    const wchar_t* dir = IsVert(ax) ? L"竖条" : L"横条";
    if (!bar) {
        StandDown(ax, L"视图里还没有这个方向的 ScrollBar 窗口");
        b.native = nullptr;
        b.sink = nullptr;
        return;
    }
    if (bar != b.native) {
        b.native = bar;
        b.sink = GetParent(bar);
        b.lastPos = -1;
        // 【措辞】这里只表示"找到了原生条"，还没决定接管 —— 下面两道闸门
        // 都可能立刻 StandDown。写"接管"会让人在日志里看到浅色下也"接管"，
        // 误判成闸门失效（本行作者自己就误读过一次）。
        LogDbg(L"[shellscroll] 找到原生%s hwnd=%p sink=%s", dir, bar,
               b.sink ? L"CtrlNotifySink" : L"(无)");
    }
    // 【只在"材质真的可见"时接管】材质关（含浅色主题）时原生条自己就是协调的：
    // 深色下它是 #171717、内容区 #191919，差 2 级；浅色下它是浅灰、内容区白。
    // 接管反而多一层窗口、还容易在边界露缝 —— 所以直接还原原生条、藏掉自己。
    if (!BackdropVisible() || !g.theme->dark) {
        StandDown(ax, g.theme->dark ? L"材质未启用" : L"浅色主题（材质仅深色生效）");
        return;
    }

    // 藏掉原生条：它自己的像素不进框延伸遮罩，藏掉后露出的父窗口才参与。
    b.lastWhy = nullptr;   // 真接管了，下次收工要重新记原因
    if (IsWindowVisible(bar)) ShowWindow(bar, SW_HIDE);

    RECT sr{};
    if (!GetWindowRect(bar, &sr)) {
        StandDown(ax, L"取不到原生条矩形");
        return;
    }
    MapWindowPoints(HWND_DESKTOP, container, reinterpret_cast<POINT*>(&sr), 2);
    const int w = sr.right - sr.left;
    const int hgt = sr.bottom - sr.top;
    // 几何无效（内容少时 DirectUI 把它压成 0x0）或压根不需要滚动 ⇒ 收工。
    if (w <= 0 || hgt <= 0 || !NeedScroll(bar)) {
        StandDown(ax, L"内容不够一屏，不需要滚动条");
        return;
    }

    if (!b.overlay || !IsWindow(b.overlay)) {
        b.overlay = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                    sr.left, sr.top, w, hgt, container, nullptr,
                                    GetModuleHandleW(nullptr), nullptr);
        if (!b.overlay) {
            LogDbg(L"[shellscroll] %s覆盖窗口创建失败 err=%lu", dir, GetLastError());
            return;
        }
        // 窗口文本只作**探针/诊断用的身份标记**（不是窗口类名，不占类名配额；
        // 我们接管 WM_PAINT 后它不会被画出来）。
        SetWindowTextW(b.overlay, IsVert(ax) ? L"shell-scroll-overlay" : L"shell-hscroll-overlay");
        SetWindowSubclass(b.overlay, OverlayProc, kSubclassId, 0);
        SetTimer(b.overlay, kPollTimerId, kPollMs, nullptr);
    } else {
        SetWindowPos(b.overlay, HWND_TOP, sr.left, sr.top, w, hgt,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    InvalidateRect(b.overlay, nullptr, FALSE);
}

}  // namespace

void Install(HWND container, HWND viewRoot, const Theme* theme) {
    if (!container || !theme) return;
    g.theme = theme;
    Found f;
    EnumChildWindows(viewRoot ? viewRoot : container, FindBar, reinterpret_cast<LPARAM>(&f));
    InstallOne(kVert, container, f.vert);
    InstallOne(kHorz, container, f.horz);
}

void Repaint(HWND container) {
    (void)container;
    for (int i = 0; i < kAxisCount; ++i) {
        if (g.bar[i].overlay && IsWindow(g.bar[i].overlay))
            InvalidateRect(g.bar[i].overlay, nullptr, FALSE);
    }
}

void Detach(HWND container) {
    (void)container;
    for (int i = 0; i < kAxisCount; ++i) {
        Bar& b = g.bar[i];
        // 原生条还原成可见：否则下次进别的目录、覆盖窗口还没建出来时，
        // 会出现"这一条什么都没有"的空窗。
        if (b.native && IsWindow(b.native)) ShowWindow(b.native, SW_SHOWNA);
        if (b.overlay && IsWindow(b.overlay)) {
            KillTimer(b.overlay, kPollTimerId);
            DestroyWindow(b.overlay);
        }
    }
    g = State{};
}

}  // namespace shellscroll
