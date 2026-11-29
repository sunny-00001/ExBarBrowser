// 地址栏非模态建议列表的实现。设计动机见 nav_bar_suggest.h。
#include "nav_bar_suggest.h"

#include "platform_win.h"
#include "popup_list_draw.h"
#include "theme.h"
#include "ui_draw.h"

namespace {

const wchar_t* kSuggestClass = L"ExBarNavSuggest";

HWND g_wnd = nullptr;
HWND g_owner = nullptr;
const Theme* g_theme = nullptr;
std::vector<PopupRow> g_rows;
NavSuggest::PickFn g_onPick;
int g_sel = -1;    // 键盘选中行
int g_hot = -1;    // 鼠标悬停行
int g_itemH = 24;
int g_iconS = 16;
int g_width = 0;
int g_maxRows = 12;

int RowAtClient(int x, int y) {
    if (x < 0 || x >= g_width || y < 0) return -1;
    const int row = y / g_itemH;
    if (row < 0 || row >= static_cast<int>(g_rows.size())) return -1;
    return row;
}

void DrawRows(HDC dc) {
    RECT rc{};
    GetClientRect(g_wnd, &rc);
    // 底色由 PaintBuffered 统一铺（深色纯黑遮罩 / 浅色自绘材质），这里只画行。
    // 左侧单槽（方案 C）：勾与图标共槽，checkCol 不再需要。
    for (size_t i = 0; i < g_rows.size(); ++i) {
        RECT row{rc.left, rc.top + static_cast<int>(i) * g_itemH, rc.right,
                 rc.top + static_cast<int>(i + 1) * g_itemH};
        DRAWITEMSTRUCT dis{};
        dis.hDC = dc;
        dis.hwndItem = g_wnd;
        dis.itemID = static_cast<UINT>(i);
        dis.itemState = (static_cast<int>(i) == g_sel) ? ODS_SELECTED : 0;
        dis.rcItem = row;
        PopupDrawParams dp{};
        dp.rows = &g_rows;
        dp.theme = g_theme;
        dp.iconS = g_iconS;
        dp.hot = g_hot;
        dp.curSel = -1;  // 选中态已由 dis.itemState 传入，这里不要重复
        PopupDrawItem(dc, &dis, dp);
    }
}

void CommitRow(int row) {
    if (row < 0 || row >= static_cast<int>(g_rows.size())) return;
    const std::wstring path = g_rows[static_cast<size_t>(row)].path;
    NavSuggest::PickFn cb = g_onPick;
    NavSuggest::Hide();  // 先关列表再回调：回调里改 EDIT 文本会触发 EN_CHANGE 重入
    if (cb) cb(path);
}

LRESULT CALLBACK SuggestProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        // 主题没注入（Show 之前 / Hide 之后）时不自绘，交给 DefWindowProc ——
        // 以前这里用 RGB(255,255,255) 兜底，是第二套调色板的第一块砖。
        if (!g_theme) break;
        ui::PaintBuffered(h, SurfaceBackgroundFill(*g_theme, g_theme->listBg),
                          [](HDC dc, const RECT&) { DrawRows(dc); });
        return 0;
    }
    case WM_NCPAINT: {
        if (!g_theme) break;
        HDC dc = GetWindowDC(h);
        RECT rc{};
        GetWindowRect(h, &rc);
        const int wndW = rc.right - rc.left;
        const int hh = rc.bottom - rc.top;
        // 圆角描边（开关关掉时半径归零，自动退回直角框）。
        ui::FrameRoundColor(dc, RECT{0, 0, wndW, hh}, g_theme->radiusPopup(),
                            g_theme->line);
        ReleaseDC(h, dc);
        return 0;
    }
    case WM_MOUSEMOVE: {
        const int row = RowAtClient(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        if (row != g_hot) {
            g_hot = row;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const int row = RowAtClient(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        if (row >= 0 && row != g_sel) {
            g_sel = row;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        // 与项目所有控件同口径：动作在抬起时执行，且抬起点仍落在同一行。
        const int row = RowAtClient(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        if (row >= 0 && row == g_sel) CommitRow(row);
        return 0;
    }
    case WM_DESTROY:
        g_wnd = nullptr;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

}  // namespace

void NavSuggest::Show(HWND owner, const Theme& theme, POINT anchor, int widthPx,
                      const std::vector<PopupRow>& rows, PickFn onPick) {
    if (rows.empty()) {
        Hide();
        return;
    }
    win::RegisterClassOnce(kSuggestClass, SuggestProc, CS_DROPSHADOW);
    g_owner = owner;
    g_theme = &theme;
    g_onPick = std::move(onPick);
    g_rows = rows;
    g_itemH = theme.S(24);
    g_iconS = theme.iconSmall();
    g_width = widthPx;

    // 高度夹进工作区；超出底部则向上展开（覆盖地址框上方，而不是把列表画到屏幕外）。
    const int visible = std::min<int>(static_cast<int>(rows.size()), g_maxRows);
    int height = visible * g_itemH + 2;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &mi);
    const int workH = static_cast<int>(mi.rcWork.bottom - mi.rcWork.top);
    if (height > workH) height = workH;
    int x = anchor.x;
    int y = anchor.y;
    if (x + widthPx > mi.rcWork.right) x = static_cast<int>(mi.rcWork.right) - widthPx;
    if (x < mi.rcWork.left) x = static_cast<int>(mi.rcWork.left);
    if (y + height > mi.rcWork.bottom) y = anchor.y - height;
    if (y < mi.rcWork.top) y = static_cast<int>(mi.rcWork.top);

    if (!g_wnd || !IsWindow(g_wnd)) {
        // WS_EX_NOACTIVATE：窗口不抢焦点，EDIT 始终是输入焦点 —— 这是非模态的
        // 核心（模态 ShowPopupList 会 SetFocus(list)，输入就进不了 EDIT）。
        g_wnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                                kSuggestClass, L"", WS_POPUP, x, y, widthPx, height, owner,
                                nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g_wnd) return;
    } else {
        SetWindowPos(g_wnd, HWND_TOPMOST, x, y, widthPx, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    // 整窗按圆角裁剪：行绘制会填满四角，只有 region 能真正裁掉。
    ui::ApplyRoundRegion(g_wnd, widthPx, height, g_theme->radiusPopup());
    // 深色登记必须先于材质：DWM 依此决定材质深浅，漏登记会把弹层判成浅色窗。
    ApplyDarkTitleBar(g_wnd, g_theme->dark);
    AllowDarkForWindow(g_wnd, g_theme->dark);
    ApplyBackdrop(g_wnd, CurrentBackdropKind(), g_theme->dark);
    if (g_sel >= static_cast<int>(rows.size())) g_sel = -1;
    if (g_hot >= static_cast<int>(rows.size())) g_hot = -1;
    InvalidateRect(g_wnd, nullptr, FALSE);
    ShowWindow(g_wnd, SW_SHOWNOACTIVATE);
}

void NavSuggest::Hide() {
    if (g_wnd && IsWindow(g_wnd)) DestroyWindow(g_wnd);
    g_wnd = nullptr;
    g_owner = nullptr;
    g_theme = nullptr;
    g_rows.clear();
    g_onPick = nullptr;
    g_sel = -1;
    g_hot = -1;
    g_width = 0;
}

bool NavSuggest::IsOpen() { return g_wnd && IsWindow(g_wnd); }

bool NavSuggest::OnKeyDown(WPARAM w) {
    if (!IsOpen()) return false;
    switch (w) {
    case VK_DOWN:
        if (g_rows.empty()) return false;
        g_sel = (g_sel + 1) % static_cast<int>(g_rows.size());
        InvalidateRect(g_wnd, nullptr, FALSE);
        return true;
    case VK_UP:
        if (g_rows.empty()) return false;
        g_sel = g_sel <= 0 ? static_cast<int>(g_rows.size()) - 1 : g_sel - 1;
        InvalidateRect(g_wnd, nullptr, FALSE);
        return true;
    case VK_RETURN:
        // 没有选中行时不能吞掉 Enter —— 用户按回车应走正常的 CommitEdit。
        if (g_sel < 0 || g_sel >= static_cast<int>(g_rows.size())) return false;
        CommitRow(g_sel);
        return true;
    case VK_ESCAPE:
        Hide();
        return true;
    default:
        return false;
    }
}

int NavSuggest::RowAt(POINT screen) {
    if (!IsOpen()) return -1;
    RECT rc{};
    GetWindowRect(g_wnd, &rc);
    if (screen.x < rc.left || screen.x >= rc.right || screen.y < rc.top ||
        screen.y >= rc.bottom)
        return -1;
    return RowAtClient(screen.x - rc.left, screen.y - rc.top);
}
