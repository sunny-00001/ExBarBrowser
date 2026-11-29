// 原生 shell 列标题的透材质自绘（原理与实测数据见 shell_header.h 顶部）。
#include "shell_header.h"

#include <commctrl.h>

#include <algorithm>
#include <string>
#include <vector>

#include "common.h"
#include "icon_glyph.h"
#include "log.h"
#include "shell_ops.h"   // shellops::FolderView2（IFolderView2 的唯一取法）
#include "theme.h"
#include "ui_draw.h"

namespace shellheader {
namespace {

// 0x4558=shellinput, 0x4559=已删除的 shellmaterial, 0x455B=shellscroll
constexpr UINT_PTR kSubclassId = 0x455C;
constexpr UINT_PTR kPollTimerId = 0x5C01;
constexpr int kPollMs = 80;

// 表头条基准高度，与自绘列表同源（custom_file_list_paint.cpp 的 kHeaderH96）。
// 用 SFloor 而不是 S：26@125% = 32.5，MulDiv 会进位成 33，多盖 1px 到首行上；
// 实测原生表头正是 32。
constexpr int kHeaderH96 = 26;

struct Col {
    std::wstring title;
    int left = 0;
    int right = 0;
    bool sorted = false;
    bool desc = false;
};

struct State {
    HWND overlay = nullptr;
    HWND container = nullptr;
    HWND viewRoot = nullptr;
    IShellView* view = nullptr;   // 弱引用：ShellView 在销毁浏览器前调 Detach
    const Theme* theme = nullptr;
    std::wstring lastSig;
    const wchar_t* lastWhy = nullptr;   // 抑制重复日志（80ms 轮询会把日志刷满）
};
State g;

// ---------------------------------------------------------------- 几何

BOOL CALLBACK FindDuiProc(HWND h, LPARAM lp) {
    wchar_t cls[64] = L"";
    GetClassNameW(h, cls, _countof(cls));
    if (wcscmp(cls, L"DirectUIHWND") != 0) return TRUE;
    RECT r{};
    if (!GetWindowRect(h, &r)) return TRUE;
    const long area = (r.right - r.left) * (r.bottom - r.top);
    auto* best = reinterpret_cast<std::pair<HWND, long>*>(lp);
    if (area > best->second) {
        best->first = h;
        best->second = area;
    }
    return TRUE;
}

// 列表里最大的那个 DirectUIHWND（同级还有空壳）。
HWND FindDui(HWND root) {
    if (!root) return nullptr;
    std::pair<HWND, long> best{nullptr, -1};
    EnumChildWindows(root, FindDuiProc, reinterpret_cast<LPARAM>(&best));
    return best.first;
}

BOOL CALLBACK FindBarProc(HWND h, LPARAM lp) {
    wchar_t cls[64] = L"";
    GetClassNameW(h, cls, _countof(cls));
    if (wcscmp(cls, L"ScrollBar") != 0) return TRUE;
    if ((GetWindowLongPtrW(h, GWL_STYLE) & SBS_VERT) == 0) return TRUE;
    if (!IsWindowVisible(h)) return TRUE;
    RECT r{};
    if (!GetWindowRect(h, &r)) return TRUE;
    if (r.right <= r.left) return TRUE;
    *reinterpret_cast<int*>(lp) = static_cast<int>(r.right - r.left);
    return FALSE;
}

// 竖直滚动条宽度：它从表头顶上一路到底，右端压住表头，覆盖窗口要让出来。
int ScrollBarWidth(HWND dui) {
    int w = 0;
    EnumChildWindows(dui, FindBarProc, reinterpret_cast<LPARAM>(&w));
    return w;
}

// 表头条高度。优先用"首个文件项在视图坐标里的 y" —— 它天然等于表头高度，
// 且随 DPI/系统字体自动正确；取不到（空目录、已滚动到负坐标）再退回 DPI 常量。
int HeaderHeight(IFolderView2* fv2, const Theme& t) {
    const int fallback = t.SFloor(kHeaderH96);
    if (!fv2) return fallback;
    int count = 0;
    if (FAILED(fv2->ItemCount(SVGIO_ALLVIEW, &count)) || count <= 0) return fallback;
    int best = -1;
    for (int i = 0; i < std::min(count, 8); ++i) {
        PITEMID_CHILD pidl = nullptr;
        if (FAILED(fv2->Item(i, &pidl)) || !pidl) continue;
        POINT pt{};
        const HRESULT hr = fv2->GetItemPosition(pidl, &pt);
        CoTaskMemFree(pidl);
        if (FAILED(hr)) continue;
        if (pt.y > 0 && pt.y <= 200 && (best < 0 || pt.y < best)) best = pt.y;
    }
    return best > 0 ? best : fallback;
}

// ---------------------------------------------------------------- 列信息

std::vector<Col> ReadColumns(IShellView* view) {
    std::vector<Col> out;
    if (!view) return out;
    // 【走 shellops::FolderView2 而不是手写 QI】check_components 有这条规则：
    // 手写 QI 容易漏掉 ComPtr 的 Reset 语义而造成引用泄漏；统一入口见 shell_ops.h。
    ComPtr<IFolderView2> fv2 = shellops::FolderView2(view);
    if (!fv2) return out;
    ComPtr<IColumnManager> cm;
    if (FAILED(fv2->QueryInterface(IID_IColumnManager, reinterpret_cast<void**>(&cm))) || !cm)
        return out;

    UINT n = 0;
    if (FAILED(cm->GetColumnCount(CM_ENUM_VISIBLE, &n)) || !n) return out;
    std::vector<PROPERTYKEY> keys(n);
    if (FAILED(cm->GetColumns(CM_ENUM_VISIBLE, keys.data(), n))) return out;

    // 排序状态：主键/次键都收，箭头按列匹配（本项目只画方向，不画优先级序号）。
    std::vector<SORTCOLUMN> sorts;
    int sortCount = 0;
    if (SUCCEEDED(fv2->GetSortColumnCount(&sortCount)) && sortCount > 0) {
        sorts.resize(static_cast<size_t>(sortCount));
        if (FAILED(fv2->GetSortColumns(sorts.data(), sortCount))) sorts.clear();
    }

    int x = 0;
    for (UINT i = 0; i < n; ++i) {
        CM_COLUMNINFO ci{};
        ci.cbSize = sizeof(ci);
        ci.dwMask = CM_MASK_NAME | CM_MASK_WIDTH;
        if (FAILED(cm->GetColumnInfo(keys[i], &ci))) continue;
        Col c;
        c.title = ci.wszName;
        c.left = x;
        c.right = x + static_cast<int>(ci.uWidth);
        for (const SORTCOLUMN& s : sorts) {
            if (IsEqualPropertyKey(s.propkey, keys[i])) {
                c.sorted = true;
                c.desc = s.direction < 0;
                break;
            }
        }
        x = c.right;
        out.push_back(std::move(c));
    }
    return out;
}

// ---------------------------------------------------------------- 收工 / 绘制

void StandDown(HWND container);

void StandDown(HWND container, const wchar_t* why) {
    if (why != g.lastWhy) {
        g.lastWhy = why;
        LogDbg(L"[shellhdr] 不接管：%s", why);
    }
    StandDown(container);
}

void StandDown(HWND container) {
    if (g.overlay && IsWindow(g.overlay)) ShowWindow(g.overlay, SW_HIDE);
    (void)container;
}

void PaintOverlay(HWND h, HDC dc) {
    const Theme* t = g.theme;
    if (!t) return;
    RECT rc{};
    if (!GetClientRect(h, &rc)) return;
    // 【必须设 TRANSPARENT】ui::DrawTextRow 只设 SetTextColor，不动 BkMode —— 它默认
    // 假设调用方的 DC 已经是透明底（自绘列表的 DC 由父窗口继承下来是透明的）。
    // 覆盖窗是新建的 STATIC，DC 默认 BkMode=OPAQUE + 白背景，于是每段标题都被刷成
    // 一块白色实心矩形（实测：表头带里 4 个 20x20 白块，正是标题的文字外框）。
    SetBkMode(dc, TRANSPARENT);
    // 底色走 BarBackgroundFill（= SurfaceBackgroundFill(t, t.bg)）。
    //
    // 【2026-11-29 定案】材质下 SurfaceBackgroundFill 返回 `t.bg`（深色 #191919），
    // 与 shell 自己画的文件列表底**同值** ⇒ 遮罩后两边都是 材质+25，看不出台阶。
    // 曾经返回纯黑（= 材质+0），于是表头带比列表暗 25 级，用户报的"色差"就是它。
    // 为什么不能让列表也变黑（四条路全试过）：见 theme.cpp 的 SurfaceBackgroundFill。
ui::FillRectColor(dc, rc, BarBackgroundFill(*t));

    const std::vector<Col> cols = ReadColumns(g.view);
    if (cols.empty()) return;

    const int pad = t->S(6);
    const int mark = t->S(7);
    for (const Col& c : cols) {
        if (c.right <= c.left) continue;
        RECT text{c.left + pad, rc.top, c.right - pad, rc.bottom};
        if (c.sorted) {
            // 排序箭头贴列右缘，标题让出一条槽 —— 与自绘列表同一取舍（让右侧，
            // 因为所有列标题都是左对齐，让左侧会把标题推离数据列的起点）。
            const int slot = std::min(mark * 2, std::max(0, static_cast<int>((text.right - text.left) / 2)));
            text.right -= slot;
        }
        if (text.right > text.left) {
            ui::DrawTextRow(dc, t->font, c.title, text, t->text,
                            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | DT_LEFT);
        }
        if (c.sorted) {
            const RECT vr{c.right - pad - mark, rc.top + 1, c.right - pad, rc.bottom - 1};
            ui::DrawGlyph(dc, c.desc ? ico::IconId::ChevronDown : ico::IconId::ChevronUp, vr, mark,
                          t->text, DT_CENTER | (c.desc ? DT_BOTTOM : DT_TOP));
        }
        // 列分隔线：上下缩短，最右一列不画（避免和窗口右缘叠成两条）。
        if (c.right < rc.right - 1) {
            ui::DrawSeparator(dc, RECT{c.right - 1, rc.top + t->SFloor(3), c.right,
                                       rc.bottom - t->SFloor(3)},
                              true, t->line);
        }
    }
    // 表头下沿：与内容区的分界。
    ui::DrawSeparator(dc, RECT{rc.left, rc.bottom - 1, rc.right, rc.bottom}, false, t->line);
}

LRESULT CALLBACK OverlayProc(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR id,
                             DWORD_PTR ref) {
    switch (msg) {
    case WM_NCHITTEST:
        // 【必须穿透】覆盖窗口只负责像素：点列排序、拖列宽、右键列菜单都要落到
        // 下面的原生表头上。返回 HTTRANSPARENT 让命中判定跳过我们。
        return HTTRANSPARENT;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(h, &ps);
        if (dc) PaintOverlay(h, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_TIMER:
        if (w == kPollTimerId) {
            // 几何/列布局变了才重画。签名不含时间，纯内容比较。
            if (!g.theme || !IsWindow(g.overlay)) return 0;
            HWND dui = FindDui(g.viewRoot ? g.viewRoot : g.container);
            if (!dui) {
                StandDown(g.container, L"DirectUIHWND 不在了");
                return 0;
            }
            // 走 shellops::FolderView2 统一入口（见 shell_ops.h 与 check_components 的规则）。
            ComPtr<IFolderView2> fv2 = shellops::FolderView2(g.view);
            RECT band{};
            const int hh = HeaderHeight(fv2.get(), *g.theme);
            RECT dr{};
            if (!GetWindowRect(dui, &dr)) return 0;
            MapWindowPoints(HWND_DESKTOP, g.container, reinterpret_cast<POINT*>(&dr), 2);
            band.left = dr.left;
            band.top = dr.top;
            band.right = dr.right - ScrollBarWidth(dui);
            band.bottom = dr.top + hh;

            std::wstring sig = std::to_wstring(band.left) + L"," + std::to_wstring(band.top) +
                               L"," + std::to_wstring(band.right) + L"," +
                               std::to_wstring(band.bottom);
            for (const Col& c : ReadColumns(g.view)) {
                sig += L"|" + c.title + L":" + std::to_wstring(c.left) + L":" +
                       std::to_wstring(c.right) + (c.sorted ? (c.desc ? L"v" : L"^") : L"-");
            }
            if (sig != g.lastSig) {
                g.lastSig = sig;
                SetWindowPos(g.overlay, HWND_TOP, band.left, band.top,
                             band.right - band.left, band.bottom - band.top,
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
                InvalidateRect(g.overlay, nullptr, FALSE);
            } else {
                if (!IsWindowVisible(g.overlay)) ShowWindow(g.overlay, SW_SHOWNA);
                // InitBrowser 会把 ExplorerBrowserControl 重新压到容器子窗口最顶层；
                // 覆盖窗只在签名变化时 SetWindowPos，那之后就一直被盖住了。
                // 这里每拍顶一次（位置尺寸不变 ⇒ 无重绘、无闪烁）。
                SetWindowPos(g.overlay, HWND_TOP, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            return 0;
        }
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(h, OverlayProc, kSubclassId);
        // 容器被换肤重建时覆盖窗会跟着一起销毁，HWND 变悬空 —— 这里清掉，
        // 否则下一次 tick 的 IsWindow() 只是在赌运气。
        if (h == g.overlay) {
            g.overlay = nullptr;
            g.lastSig.clear();
        }
        break;
    default:
        break;
    }
    return DefSubclassProc(h, msg, w, l);
}

}  // namespace

void Install(HWND container, HWND viewRoot, IShellView* view, const Theme* theme) {
    if (!container || !theme) return;
    g.container = container;
    g.viewRoot = viewRoot;
    g.theme = theme;
    // 【必须持强引用】导航会换掉 IShellView：弱引用在"旧视图已 Release、新视图
    // 还没到 OnViewCreated"的那一拍就是野指针，而 80ms 轮询一定会撞上它。
    // 持一份引用后最坏只是读到旧视图的列布局（下一次 Install 会替换），不会 AV。
    if (view && view != g.view) {
        if (g.view) g.view->Release();
        g.view = view;
        g.view->AddRef();
    }

    // 【闸门】材质只在深色下生效（CurrentBackdropKind 在浅色直接返回 kNone）。
    // 浅色/无材质时原生表头自己就是协调的，接管只会多一层窗口。
    if (!BackdropFrameActive(*theme)) {
        StandDown(container, theme->dark ? L"材质未启用" : L"浅色主题（材质仅深色生效）");
        return;
    }
    if (!g.view) {
        StandDown(container, L"还没有 IShellView");
        return;
    }
    HWND dui = FindDui(viewRoot ? viewRoot : container);
    if (!dui) {
        StandDown(container, L"还没有 DirectUIHWND");
        return;
    }
    // 走 shellops::FolderView2 统一入口（见 shell_ops.h 与 check_components 的规则）。
    ComPtr<IFolderView2> fv2 = shellops::FolderView2(g.view);
    const int hh = HeaderHeight(fv2.get(), *theme);

    RECT dr{};
    if (!GetWindowRect(dui, &dr)) {
        StandDown(container, L"取不到 DirectUIHWND 矩形");
        return;
    }
    MapWindowPoints(HWND_DESKTOP, container, reinterpret_cast<POINT*>(&dr), 2);
    RECT band{dr.left, dr.top, dr.right - ScrollBarWidth(dui), dr.top + hh};
    if (band.right - band.left <= 0 || band.bottom - band.top <= 0) {
        StandDown(container, L"表头条几何无效");
        return;
    }
    // 列拿不到就整条退回原生：只画一条空底色会让列名消失，比不透材质更糟。
    if (ReadColumns(g.view).empty()) {
        StandDown(container, L"拿不到列信息（视图不支持 IColumnManager）");
        return;
    }

    g.lastWhy = nullptr;
    if (!g.overlay || !IsWindow(g.overlay)) {
        g.overlay = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                    band.left, band.top, band.right - band.left,
                                    band.bottom - band.top, container, nullptr,
                                    GetModuleHandleW(nullptr), nullptr);
        if (!g.overlay) {
            LogDbg(L"[shellhdr] 覆盖窗口创建失败 err=%lu", GetLastError());
            return;
        }
        // 窗口文本只作探针/诊断用的身份标记（不是类名，不占类名配额）。
        SetWindowTextW(g.overlay, L"shell-header-overlay");
        SetWindowSubclass(g.overlay, OverlayProc, kSubclassId, 0);
        SetTimer(g.overlay, kPollTimerId, kPollMs, nullptr);
    }
    g.lastSig.clear();   // 强制下一次 tick 重排一次
    SetWindowPos(g.overlay, HWND_TOP, band.left, band.top, band.right - band.left,
                 band.bottom - band.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g.overlay, nullptr, FALSE);
}

void Repaint(HWND container) {
    (void)container;
    if (g.overlay && IsWindow(g.overlay)) InvalidateRect(g.overlay, nullptr, FALSE);
}

void Detach(HWND container) {
    (void)container;
    if (g.overlay && IsWindow(g.overlay)) {
        KillTimer(g.overlay, kPollTimerId);
        DestroyWindow(g.overlay);
    }
    if (g.view) {
        g.view->Release();
        g.view = nullptr;
    }
    g = State{};
}

}  // namespace shellheader
