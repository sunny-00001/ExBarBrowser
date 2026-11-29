// 弹层窗口外壳：注册窗口类、PopupProc 消息分发、RunModal 建窗与模态循环，
// 两个公开 Show* 入口。输入状态机在 popup_list_input.cpp，树/几何在 popup_list_tree.cpp。
#include "popup_list_internal.h"

#include "config.h"           // 弹层手感来自设置（键入间隔 / 树弹层行数）
#include "modal.h"        // modal::Scope：登记模态层（AI 泵据此避让）
#include "platform_win.h"
#include "popup_list_draw.h"   // 行绘制 + 宽度计算（独立职责，见该文件头）
#include "popup_toggle.h"
#include "theme.h"

#include "ui_draw.h"

namespace {

using id::kPopupClass;

LRESULT CALLBACK PopupProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* st = reinterpret_cast<PopupState*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    switch (m) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(h, m, w, l);
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_MEASUREITEM: {
        // LBS_OWNERDRAWVARIABLE 下每加一行都会先问高度。按行号区分：
        // 分隔线 sepPx，其余 itemH。不处理这一步的话插入瞬间行高未定，
        // 列表会先按默认高度排一遍再接我们的 LB_SETITEMHEIGHT，视觉上抖一下。
        if (!st) break;
        auto* mis = reinterpret_cast<MEASUREITEMSTRUCT*>(l);
        mis->itemHeight = static_cast<UINT>(RowHeight(st, static_cast<int>(mis->itemID)));
        return TRUE;
    }
    case WM_PAINT: {
        // 底色交给 PaintBuffered（深色纯黑遮罩 / 浅色实色 listBg）；
        // LISTBOX 内的行底由 WM_DRAWITEM 逐行铺。
        // st 为空（还没 Show 过）时不自绘：break 交给 DefWindowProc 处理 WM_PAINT。
        // 以前这里塞了一个 RGB(255,255,255) 兜底 —— 那是"第二套调色板"的第一块砖，
        // 深色下漏一帧就是一块白板。
        if (!st) break;
        ui::PaintBuffered(h, SurfaceBackgroundFill(*st->theme, st->theme->listBg),
                          [](HDC, const RECT&) {});
        return 0;
    }
    case WM_NCPAINT: {
        if (!st) break;
        HDC dc = GetWindowDC(h);
        RECT rc;
        GetWindowRect(h, &rc);
        const int wndW = rc.right - rc.left;   // 不叫 w：本函数上半段已有一个 w
        const int hh = rc.bottom - rc.top;
        // 圆角外框走唯一原语；圆角开关关掉时半径归零，自动退回直角框。
        ui::FrameRoundColor(dc, RECT{0, 0, wndW, hh}, st->theme->radiusPopup(),
                            st->theme->line);
        ReleaseDC(h, dc);
        return 0;
    }
    case WM_DRAWITEM: {
        if (!st) return TRUE;
        auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        // 行绘制在独立 TU（popup_list_draw.cpp）：这里只把状态机里的东西
        // 整理成一份只读快照递过去，不让绘制逻辑认识捕获/type-ahead/懒加载。
        PopupDrawParams dp;
        dp.treeMode = st->treeMode;
        dp.rows = st->rows;
        dp.tree = st->treeMode ? &st->tree : nullptr;
        dp.visible = st->treeMode ? &st->visible : nullptr;
        dp.theme = st->theme;
        dp.iconS = st->iconS;
        dp.hot = st->hot;
        dp.curSel = st->curSel;
        dp.hotExpander = st->hotExpander;
        // 左侧单槽（方案 C）：checkCol 字段保留兼容，绘制层已忽略，勾与图标共槽。
        // 拖拽插入线：画在"插到这一行之前"的那一行上（见 popup_list_draw.cpp）。
        dp.dropIndex = st->dropIndex;
        PopupDrawItem(dis->hDC, dis, dp);
        return TRUE;
    }
    case WM_CTLCOLORLISTBOX: {
        if (!st) break;
        HDC dc = reinterpret_cast<HDC>(w);
        SetTextColor(dc, st->theme->text);
        // 列表底走 win::ApplyCtlBackground 的 kListSurface（无材质 listBg / 材质下
        // 纯黑遮罩 + 黑刷）。以前这里是「先算 SurfaceBackgroundFill，再用
        // `bg == RGB(0,0,0)` 反推要不要换黑刷」—— 那是拿**返回值**去嗅探主题层的
        // 决策，等于把"黑=透明"这条知识又抄了一份；而 `bg == CLR_INVALID` 那一支
        // 早已不可达（浅色自绘材质下线后 SurfaceBackgroundFill 只返回实色或黑）。
        return reinterpret_cast<LRESULT>(
            win::ApplyCtlBackground(dc, *st->theme, win::CtlBacking::kListSurface));
    }
    case WM_ACTIVATE:
        if (!st) return 0;
        if (LOWORD(w) == WA_ACTIVE || LOWORD(w) == WA_CLICKACTIVE) {
            st->wasActive = true;
        } else if (LOWORD(w) == WA_INACTIVE && st->wasActive && !st->done) {
            // 【不能一失活就关】判据见 popup_toggle.h。
            //
            // 点本程序自己的书签栏/标签栏时，系统**同步**发 WA_INACTIVE，
            // 而这次点击的 DOWN/UP 还没派发。若在这里就 PostMessage(WM_CLOSE)，
            // WM_CLOSE 会排在 DOWN 之前被处理 → 弹层先被销毁 → 捕获释放 →
            // UP 落到锚点控件 → 锚点在 UP 里又调一次 Show* → 菜单"关了又开"。
            // 这就是"每次点击都是重新弹出"的真因（不是时间窗、不是点击间隔）。
            //
            // 持有捕获 + 前景窗同线程（= 点的是本程序另一个窗口）时不关：
            // 那一组 DOWN/UP 由 ListSubclass 吞着，UP 判到"点在列表外"再关。
            if (popup::ShouldCloseOnDeactivate(st->self, st->list)) {
                st->done = true;
                PostMessageW(h, WM_CLOSE, 0, 0);
            }
        }
        return 0;
    case WM_TIMER:
        // 前台看门狗（见 RunModal 的 SetTimer）。判据是**线程**而不是具体窗口：
        // 本程序自己的任何窗口当前台都算"用户还在程序里"（点书签栏/标签栏时
        // 前台可能换到别的顶层窗口，那种情况下不该收）。
        if (w == kFgWatchTimer && st && !st->done) {
            const HWND fg = GetForegroundWindow();
            const DWORD fgTid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
            const DWORD myTid = GetWindowThreadProcessId(h, nullptr);
            if (fgTid == 0 || fgTid != myTid) {
                st->done = true;
                PostMessageW(h, WM_CLOSE, 0, 0);
            }
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (st) st->done = true;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

void EnsureClass() { win::RegisterClassOnce(kPopupClass, PopupProc, CS_DROPSHADOW); }

// 公共的窗口创建 + 模态循环
static void RunModal(PopupState& st, HWND owner, POINT screen, int width, int height) {
    HMONITOR mon = MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    // 高度必须先夹进工作区，再算 y —— 顺序反了会出下面这个洞：
    //   先按原高度决定"向上还是向下展开"，再把 y 推回 rcWork.top，
    //   于是 rcWork.top + height 越过工作区底边，最后几行和滚动条一起画到屏幕外，
    //   用户既点不到也滚不到（listbox 能滚，但滚动条本身在屏幕外）。
    // 标签右键菜单 22 行 × 24dp：125% DPI 下 660px，768 高的屏幕再去掉任务栏
    // 就顶到了边 —— 这不是理论风险。
    const int workH = static_cast<int>(mi.rcWork.bottom - mi.rcWork.top);
    if (height > workH) height = workH;

    int x = screen.x;
    int y = screen.y;
    if (x + width > mi.rcWork.right) x = static_cast<int>(mi.rcWork.right) - width;
    if (x < mi.rcWork.left) x = static_cast<int>(mi.rcWork.left);
    if (y + height > mi.rcWork.bottom) {
        y = screen.y - height;
        st.above = true;
    }
    if (y < mi.rcWork.top) y = mi.rcWork.top;

    // WS_EX_COMPOSITED：整窗自绘 + 子 LISTBOX 时，先画到离屏再合成，避免
    // "先白后深"的闪一帧（深色主题下特别刺眼）。
    st.owner = owner;
    // 【WS_EX_NOACTIVATE：弹层不抢前台】理由见下面 ShowWindow 那一段。
    st.self = win::CreatePopup(kPopupClass, owner, &st,
                               WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_COMPOSITED |
                                   WS_EX_NOACTIVATE,
                               WS_POPUP, x, y, width, height);
    if (!st.self) return;
    // 内缩 1px：WM_NCPAINT 画的 1px 边框在客户区外沿，LISTBOX 满铺会把它盖掉
    // （视觉上"菜单没有边框"，与 mod 的圆角描边不一致）。
    st.list = CreateWindowExW(0, L"LISTBOX", L"",
                              WS_CHILD | WS_VISIBLE | LBS_OWNERDRAWVARIABLE | LBS_NOTIFY |
                                  LBS_NOINTEGRALHEIGHT | WS_VSCROLL,
                              1, 1, width - 2, height - 2, st.self, nullptr,
                              GetModuleHandleW(nullptr), nullptr);
    if (!st.list) {
        DestroyWindow(st.self);
        st.self = nullptr;
        return;
    }

    // 原生 LISTBOX 的滚动条由系统绘制：不设主题时走浅色经典样式，
    // 在深色弹层上是一条亮灰宽条（与 mod 对齐：DarkMode_Explorer 下
    // 滚动条变深色且为 hover 展开的窄条，颜色/宽度一次解决）。
    AllowDarkForWindow(st.list, st.theme->dark);
    win::ThemeControl(st.list, st.theme->dark);
    // 父窗 + 列表按圆角裁剪（关掉开关时清空 region 回直角）。
    ApplyPopupRegion(&st);

    SendMessageW(st.list, WM_SETFONT, reinterpret_cast<WPARAM>(st.theme->font), TRUE);
    // 可变行高：分隔线按 sepPx 插入，条目按 itemH（LBS_OWNERDRAWVARIABLE 下
    // 每行都要显式设置，否则系统按默认 0 高插入 → 整列表塌成一条）。
    SendMessageW(st.list, LB_SETITEMHEIGHT, 0, st.itemH);
    if (st.treeMode) {
        CollectAllVisible(&st);
        for (int ni : st.visible) {
            int id = static_cast<int>(SendMessageW(st.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"")));
            if (id >= 0) {
                SendMessageW(st.list, LB_SETITEMDATA, static_cast<WPARAM>(id), static_cast<LPARAM>(ni));
                SendMessageW(st.list, LB_SETITEMHEIGHT, static_cast<WPARAM>(id), st.itemH);
            }
        }
    } else {
        for (size_t i = 0; i < st.rows->size(); ++i) {
            LRESULT idx = SendMessageW(st.list, LB_ADDSTRING, 0,
                                       reinterpret_cast<LPARAM>((*st.rows)[i].label.c_str()));
            if (idx >= 0) {
                SendMessageW(st.list, LB_SETITEMDATA, static_cast<WPARAM>(idx), static_cast<LPARAM>(i));
                SendMessageW(st.list, LB_SETITEMHEIGHT, static_cast<WPARAM>(idx),
                             RowHeight(&st, static_cast<int>(i)));
            }
        }
    }
    SetWindowSubclass(st.list, ListSubclass, 1, reinterpret_cast<DWORD_PTR>(&st));
    if (st.treeMode) ResizeToFit(&st);

    // 初态：预选并滚到指定行。必须在**所有行都加完**之后做 ——
    // LB_SETCURSEL 会把列表滚到"能看见该行"的位置，提前设会被后续 ADDSTRING 覆盖。
    // LBS_OWNERDRAWVARIABLE + 跳过分隔行：分隔/禁用行不可选，落到它们身上时往下找。
    if (!st.treeMode && st.selectRow >= 0) {
        int row = st.selectRow;
        const int n = RowCount(&st);
        while (row < n && RowInert(&st, row)) ++row;
        if (row >= n) {
            row = st.selectRow;
            while (row >= 0 && RowInert(&st, row)) --row;
        }
        if (row >= 0 && row < n && !RowInert(&st, row)) {
            st.curSel = row;
            SendMessageW(st.list, LB_SETCURSEL, static_cast<WPARAM>(row), 0);
            if (st.scrollTo) {
                // LB_SETCURSEL 只在"完全不可见"时才滚；部分可见时它不动。
                // 这里再显式保证整行可见（下拉里半截行读不出是哪一项）。
                SendMessageW(st.list, LB_SETTOPINDEX,
                             static_cast<WPARAM>(std::max(0, row - st.maxRows / 2)), 0);
            }
            LogDbg(L"[popup] 预选第 %d 行", row);
        }
    }

    // 框延伸必须在最终尺寸确定后设（ResizeToFit 可能改过窗口大小）。
    // 深色登记必须先于材质：DWM 依此决定材质深浅，漏登记会把弹层判成浅色窗。
    ApplyDarkTitleBar(st.self, st.theme->dark);
    AllowDarkForWindow(st.self, st.theme->dark);
    ApplyBackdrop(st.self, CurrentBackdropKind(), st.theme->dark);
    // 【弹层不抢前台 —— 这条是"开菜单主窗口变暗"的根因修复】
    //
    // 原来这里是 ShowWindow(SW_SHOW) + SetForegroundWindow(st.self)：弹层一开，
    // 主窗口就真的**失去前台/激活**。Win11 对非激活窗口的亚克力是**不透明回退**
    // （材质不再采样身后内容），于是整窗从"半透明磨砂"变成"一块死灰"，标题栏
    // 也一起变灰 —— 用户看到的就是"弹出弹层时窗口像失焦一样自动变暗、没有通透感"。
    //
    // 现在：窗口带 WS_EX_NOACTIVATE + SW_SHOWNOACTIVATE ⇒ 前台始终是主窗口，
    // 主窗口保持激活态，材质保持"活跃"渲染。
    //
    // 【为什么不能 SetFocus(list)】Win32 有一条不变量：**焦点窗口必须是活动窗口的
    // 后代**。给一个非活动的顶层窗口的子控件 SetFocus，系统会顺手把它激活 ——
    // 实测（tmp_probe/verify_popup_noactivate.py）：ShowWindow(SW_SHOWNOACTIVATE)
    // 之后 GetForegroundWindow() 还是主窗口，一旦 SetFocus(list) 就变成弹层自己，
    // 主窗口又变回非激活态，白改。所以焦点**留在原处**，键盘改由下面的模态循环
    // 直接改投给列表（见循环里那段 msg.hwnd 改写）。
    //
    // 与 nav_bar_suggest.cpp 的非模态建议列表同一套口径（那边也是 NOACTIVATE +
    // SW_SHOWNOACTIVATE），只是那边焦点本来就该留在 EDIT，这里则谁都不动。
    //
    // 代价：收不到 WM_ACTIVATE(WA_INACTIVE)（永远不激活），所以"用户切走了"
    // 改由前台看门狗定时器兜（见下面 SetTimer 与 PopupProc 的 WM_TIMER）。
    HWND prevFocus = GetFocus();
    ShowWindow(st.self, SW_SHOWNOACTIVATE);
    // 一行诊断：fg 应当等于 owner（主窗口）而不是弹层自己；focus 应当**不是** list。
    // 若 fg 是别的程序，说明弹层是在非前台状态下被命令/键位打开的 —— 看门狗会立刻收掉它。
    LogDbg(L"[popup] 非激活弹层 owner=%p fg=%p focus=%p list=%p", (void*)owner,
           (void*)GetForegroundWindow(), (void*)GetFocus(), (void*)st.list);

    // 【再点即收的机制所在】把鼠标捕获交给列表。
    //
    // 弹层开着期间，**所有**鼠标按下都先送到列表（捕获的语义就是如此），
    // 不管光标落在列表内还是跑到下面的锚点控件上：
    //   · 列表内 → 正常选行（ListSubclass 的 WM_LBUTTONUP）。
    //   · 列表外 → ListSubclass 的 WM_LBUTTONDOWN 认出"在客户区之外"，
    //              吃掉这一下并关窗。锚点**收不到**这次点击 → 不会重入 Show*。
    //
    // 这就是 TrackPopupMenu / 组合框下拉 / 资源管理器菜单的行为：菜单开着时点别处，
    // 那一下只用来关菜单，不会同时触发被点的控件。与时间无关，因此不存在
    // "用户想收回时窗口早过期"的问题。
    SetCapture(st.list);
    // 前台看门狗：弹层不激活 ⇒ 没有 WA_INACTIVE 可等。用户 Alt+Tab / 点别的程序时，
    // 靠这拍把弹层收掉（否则会留下一个"捕获在手、界面在外"的关不掉的菜单）。
    // 150ms 是"人能察觉的最慢一拍"与"每秒 6 次空转"之间的折中：读一次
    // GetForegroundWindow 是纯用户态调用，没有可测开销。
    SetTimer(st.self, kFgWatchTimer, 150, nullptr);
    // 外部移交的拖拽：进场即在拖（没有"按下"这一步可等），起始行号 -1 = 外部项。
    // 后续 WM_MOUSEMOVE 直接走 dragging 分支画插入线，UP 按落点提交或加入末尾。
    if (st.reorder.allowExternalFrom) {
        st.dragging = true;
        st.dragFrom = -1;
        st.dropIndex = -1;
    }
    popup::NoteOpened(st.toggleKey.c_str());

    // 对齐 mod 19298-19301：GetMessage 返回 -1 是错误（不能继续循环），
    // 返回 0 是 WM_QUIT（必须原样 PostQuitMessage 交还宿主）。
    // modal::Scope：把这段循环登记成"模态层" —— 模态期间不派发 AI 命令
    // （见 modal.h 里 Depth() 的说明）。
    modal::Scope modalScope;
    MSG msg{};
    int gm = 1;   // 初值非 0：首拍 st.done 已真时不会读未初始化值（与 modal::Run 同口径）
    while (!st.done && (gm = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        // 【键盘改投给列表】弹层不激活 ⇒ 焦点不在列表上（SetFocus 会把它激活，
        // 见上面那段）。于是键盘消息的 hwnd 是主窗口里原来那个控件 —— 直接派发
        // 就等于"菜单开着时方向键在动地址栏"。这里把它改写成列表：方向键/回车/
        // Esc/type-ahead 全部落到 ListSubclass 上，与"列表本来就有焦点"时逐字节同路径。
        //
        // 只改 WM_KEYDOWN/UP 与 WM_CHAR：WM_SYS* 不碰，否则 Alt+F4 之类会被吞掉
        // （系统热键本来也在进队列之前就处理了，这里留一条明路）。
        // TranslateMessage 在改写**之后**调，所以 WM_CHAR 也自动投给列表。
        if ((msg.message == WM_KEYDOWN || msg.message == WM_KEYUP || msg.message == WM_CHAR) &&
            msg.hwnd != st.list && !IsChild(st.self, msg.hwnd)) {
            msg.hwnd = st.list;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (gm == 0) PostQuitMessage(static_cast<int>(msg.wParam));

    KillTimer(st.self, kFgWatchTimer);
    if (GetCapture() == st.list) ReleaseCapture();
    // 【焦点要还回去】进场时我们已经不抢焦点了（见上面那段），但**点击列表内部**
    // 仍可能把焦点拉进去（DefWindowProc 处理 WM_LBUTTONDOWN 时会 SetFocus）。
    // 弹层一销毁，那个焦点窗口就没了 ⇒ 焦点落到 NULL，键盘从此失灵（最典型的
    // 症状是"关掉菜单后方向键不响应，点一下才恢复"）。prevFocus 在 ShowWindow
    // 之前取的，期间可能已被销毁（锚点控件重建），所以先判 IsWindow。
    if (IsWindow(prevFocus)) SetFocus(prevFocus);
    RemoveWindowSubclass(st.list, ListSubclass, 1);
    // 注销要无条件做：不管这次是"选中/Esc"主动结束，还是"点外部/失活"被动结束，
    // 弹层没了的下一瞬间，同键的 Show* 都必须能正常打开。
    popup::NoteClosed(st.toggleKey.c_str());
    if (IsWindow(st.self)) DestroyWindow(st.self);
}

// 树节点的 icon 来自 ico::Cached（进程内共享），这里只清结构、不 DestroyIcon。
// 原来的 FreeTree 会销毁每个节点 HICON；改成缓存后若继续销毁，第二次展开同一
// 目录就会拿到悬空句柄 —— 生命周期收口在 icon_resolve.cpp 一处。
void ClearTree(std::vector<TreeNode>& tree) {
    tree.clear();
}

}  // namespace

// 让弹层真的按圆角裁剪，而不只是画一圈描边：子 LISTBOX 满铺，会把 WM_NCPAINT
// 描边外的四个角盖回去 —— 只有窗口 region 能同时裁掉父窗和列表。
// 圆角开关关掉时 radius=0，清空 region 恢复满矩形，无需第二套绘制分支。
void ApplyPopupRegion(PopupState* st) {
    if (!st->self || !st->list || !st->theme) return;
    RECT rc{};
    GetClientRect(st->self, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    const int radius = st->theme->radiusPopup();
    // 父窗整窗裁剪；LISTBOX 内缩 1px 给描边留位，用自己客户区尺寸套同款圆角。
    ui::ApplyRoundRegion(st->self, w, h, radius);
    ui::ApplyRoundRegion(st->list, w - 2, h - 2, radius);
}

int ShowPopupList(HWND owner, const Theme& theme, POINT screen,
                  const std::vector<PopupRow>& rows, int minWidthPx, bool exactWidth,
                  int maxRows, const wchar_t* toggleKey, PopupInitial init,
                  PopupReorder reorder, PopupExpand expand) {
    if (rows.empty()) return -1;

    // 「再点即收」的兜底：正常情况下捕获模型已经让第二次点击到不了这里
    // （它被列表吃掉了）。但主窗口若通过键盘/命令重入调 Show*，这里也要挡住，
    // 否则会叠出两个菜单。判据是"同键的弹层此刻还开着"，与时间无关。
    if (popup::IsOpen(toggleKey)) return -1;

    EnsureClass();

    PopupState st;
    st.toggleKey = toggleKey ? toggleKey : L"";
    st.rows = &rows;
    st.theme = &theme;
    st.itemH = theme.S(24);
    st.sepPx = std::max(1, theme.S(2));   // 分隔线行高：2px（DPI 缩放下不为 0）
    st.iconS = theme.iconSmall();
    st.selectRow = init.selectRow;
    st.scrollTo = init.scrollTo;
    st.reorder = std::move(reorder);
    st.expand = std::move(expand);
    // 宿主给了 rebuildRows / onToggle → 行内容归弹层持有（重排或展开后要就地刷新）。
    // 否则弹层只借用调用方的只读数组，不复制也不改。
    if (st.reorder.rebuildRows || st.expand.onToggle) {
        st.rowsOwned = rows;
        st.rows = &st.rowsOwned;
        st.ownsRows = true;
    }

    int width = PopupMeasureWidth(owner, theme, &rows, nullptr, st.iconS, exactWidth, minWidthPx);
    // 上限至少 1 行：调用方传 0/负数时不能算出 0 高窗口（那样一个弹层都看不见）。
    if (maxRows < 1) maxRows = 1;
    st.maxRows = maxRows;
    int visible = std::min<int>(static_cast<int>(rows.size()), maxRows);
    int height = TotalHeight(&st, visible) + 2;

    RunModal(st, owner, screen, width, height);
    return st.picked;
}

std::wstring ShowFolderTree(HWND owner, const Theme& theme, POINT screen,
                            std::vector<TreeNode> topNodes, TreeChildrenFn children,
                            int minWidthPx, const wchar_t* toggleKey) {
    if (topNodes.empty()) return std::wstring();
    // 与 ShowPopupList 同一理由：捕获模型已让第二次点击到不了这里，这条只是
    // 键盘/命令重入时的兜底。
    if (popup::IsOpen(toggleKey)) {
        // 收起路径也要清空节点（icon 归进程缓存，不在这里销毁）。
        ClearTree(topNodes);
        return std::wstring();
    }

    EnsureClass();

    PopupState st;
    st.toggleKey = toggleKey ? toggleKey : L"";
    st.theme = &theme;
    st.treeMode = true;
    st.tree = std::move(topNodes);
    st.treeChildren = std::move(children);
    st.itemH = theme.S(24);
    st.iconS = theme.iconSmall();

    int width = PopupMeasureWidth(owner, theme, nullptr, &st.tree, st.iconS, false, minWidthPx);
    int topCount = 0;
    for (const auto& n : st.tree) if (n.parent < 0) ++topCount;
    // 树弹层可见行数来自设置 popupMaxRows（与 ResizeToFit 同一口径）。
    int visible = std::min<int>(topCount, Config::Get().s().popupMaxRows);
    int height = visible * st.itemH + 2;  // 树模式无分隔行，恒为 itemH

    RunModal(st, owner, screen, width, height);
    std::wstring result = st.treePicked;
    ClearTree(st.tree);   // 节点 icon 归 ico::Cached，弹层只清结构
    return result;
}
