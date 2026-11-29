// 导航栏输入状态机：窗口过程、地址框子类、鼠标捕获与键盘导航。
//
// 【为什么单独成文件】这里保存的是"按下→抬起→提交"的时序状态：downBtn_、
// tracking_、edit_ 子类回调、搜索框两条带的热区。它们与生命周期/几何无关，
// 混在生命周期文件里，改 Create 时极易顺手改到捕获顺序。
//
// 【捕获顺序不可改】WM_LBUTTONDOWN 只记 downBtn_ 并 SetCapture；动作在
// WM_LBUTTONUP 里执行，且抬起点必须仍落在同一颗按钮上。先清 downBtn_ 再
// ReleaseCapture，因为 ReleaseCapture 会同步派发 WM_CAPTURECHANGED。
// 这条时序错了就是"关弹层顺带导航"或"拖出栏外松手仍然导航"。
#include "nav_bar.h"

#include "commands.h"
#include "mouse_rules.h"
#include "nav_bar_suggest.h"
#include "platform_win.h"

namespace {

WNDPROC g_oldEditProc = nullptr;

}  // namespace

void NavBar::InstallEditSubclass(HWND edit) {
    g_oldEditProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(EditProc)));
    // 不再调用 SHAutoComplete：系统补全列表无法控制宽度（不跟地址栏等宽）、
    // 配色（不适配深浅主题）、图标（没有项目统一的 shell 图标）。用户实测输入
    // "\" 弹出的正是这个系统列表，三条外观问题都出在它身上。改由 UpdateSuggest
    // 自绘的非模态列表承担（EN_CHANGE 驱动，实时过滤、等宽、主题色、带图标）。
}

LRESULT CALLBACK NavBar::WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* self = GetThis<NavBar>(h);
    return self ? self->Handle(h, m, w, l) : DefWindowProcW(h, m, w, l);
}

LRESULT CALLBACK NavBar::EditProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* self = GetThis<NavBar>(GetParent(h));
    if (m == WM_KEYDOWN && self) {
        // 非模态建议列表优先消费 ↑↓/Enter/Esc：EDIT 始终持有焦点，列表只显示候选。
        // 修饰回车要走 CommitEdit 的"新标签/新窗口"语义，不能被列表当成"提交选中行"吞掉。
        // 没有选中行时 Enter/Esc 返回 false，继续走下面的正常编辑/提交逻辑。
        if (NavSuggest::IsOpen()) {
            const bool modified = (GetKeyState(VK_CONTROL) & 0x8000) ||
                                  (GetKeyState(VK_SHIFT) & 0x8000);
            if (!modified && NavSuggest::OnKeyDown(w)) return 0;
        }
        if (w == VK_RETURN) {
            // 修饰回车：Ctrl+Enter 新标签、Shift+Enter 新窗口（裸 Enter 当前标签）。
            // 这两个组合不在 InputRouter::GlobalWhileEditing 放行表里，EDIT 能收到，
            // 不会被全局路由再派发一次命令。GetKeyState 在 WM_KEYDOWN 时已刷新。
            NavTarget target = NavTarget::Current;
            if (GetKeyState(VK_CONTROL) & 0x8000) target = NavTarget::NewTab;
            else if (GetKeyState(VK_SHIFT) & 0x8000) target = NavTarget::NewWindow;
            self->CommitEdit(target);
            return 0;
        }
        if (w == VK_ESCAPE) {
            self->EndEdit(true);
            return 0;
        }
        if (w == VK_TAB) {
            // 有候选才吃 Tab；没有候选就退出编辑、把焦点还给视图，
            // 否则 Tab 在地址框里永远出不去（也插不进 \t，等于死键）。
            if (self->DoComplete()) return 0;
            self->EndEdit(true);
            return 0;
        }
        if (w == VK_DOWN) {
            // 补全列表：与地址框同宽的非模态建议列表（子目录 + 历史 + 命名空间）。
            // 输入时列表已由 EN_CHANGE 打开；没开（文本还没输入过）时这里补开。
            // 再送一次 ↓ 选中第一项 —— 按一次 ↓ 就能直接用 Enter 跳转。
            if (!NavSuggest::IsOpen()) self->ShowCompleteList();
            NavSuggest::OnKeyDown(VK_DOWN);
            return 0;
        }
        if (w == VK_F4) {
            // Opus：F4 是字段热键 —— 非编辑态由 keymap 的 FocusAddress 进入编辑；
            // 编辑态再按一次 = 展开右侧"历史记录 / 最近访问"列表（Leo: "pushing F4
            // twice will open the list of recent paths"）。走 ShowDropMenu，与点
            // 地址栏最右侧 ⌄ 是同一份菜单（后退/前进历史 + 最近访问 + 清除入口）。
            self->EndEdit(true);
            POINT pt{self->dropRc_.left, self->fieldRc_.bottom};
            ClientToScreen(self->hwnd_, &pt);
            self->ShowDropMenu(pt);
            return 0;
        }
        if (w == VK_F5) {
            // Opus 手册「手动路径编辑」：编辑态 F5 不刷新，而是退出编辑并打开
            // 当前文件夹菜单（最左侧折叠钮的菜单）。
            // 注意：编辑态裸 F4/F5 都不会被 InputRouter 派发成命令
            // （GlobalWhileEditing 只放行少数 Ctrl 组合），所以必须在这里拦。
            // 必须先 EndEdit 再弹层 —— 反过来在弹层抢焦点时 WM_KILLFOCUS 会再
            // EndEdit 一次，把焦点抢回视图，弹层立刻 WA_INACTIVE 关闭。
            self->EndEdit(true);
            POINT pt{self->moreRc_.left, self->fieldRc_.bottom};
            ClientToScreen(self->hwnd_, &pt);
            self->ShowFoldMenu(pt);
            return 0;
        }
    }
    if (m == WM_CONTEXTMENU && self) {
        POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (pt.x == -1 && pt.y == -1) {  // Shift+F10 / VK_APPS：锚到编辑框右下角
            RECT r{};
            GetWindowRect(h, &r);
            pt = POINT{r.left + 24, r.bottom - 2};
        }
        self->ShowEditContextMenu(h, pt);
        return 0;
    }
    if (m == WM_CHAR && (w == L'\r' || w == L'\t')) return 0;
    if (m == WM_KILLFOCUS && self) {
        NavSuggest::Hide();  // 焦点离开编辑框：建议列表跟着收起
        if (self->editing_ && !self->completeListOpen_) self->EndEdit();
    }
    return CallWindowProcW(g_oldEditProc, h, m, w, l);
}

LRESULT NavBar::Handle(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND:
        return 1;
    case WM_COMMAND:
        // 地址 EDIT（id=0）的 EN_CHANGE：输入文字后实时过滤建议列表。
        // 搜索框有独立 id，不会落进这条分支。
        if (HIWORD(w) == EN_CHANGE && LOWORD(w) == 0 &&
            reinterpret_cast<HWND>(l) == edit_)
            UpdateSuggest();
        return 0;
    case WM_SIZE:
        Layout();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_PAINT:
        Paint(h);
        return 0;
    case WM_CTLCOLOREDIT: {
        // 配色一律交回原生 EDIT（与 HEAD 一致）：选中文字用系统
        // COLOR_HIGHLIGHTTEXT/COLOR_HIGHLIGHT，未选中用主题色。
        // 之前的"全选分支"是错的根源 —— 要么 BkColor=高亮把整条客户区涂蓝，
        // 要么 SetTextColor(HIGHLIGHTTEXT) 把未选中文字刷白。父窗口只负责
        // 24px 蓝带的上下 4px，中间 16px 由 EDIT 自己画，别再插手配色。
        //
        // 底色与画刷走 win::ApplyCtlBackground（全工程唯一实现），不自建画刷。
        // 两个 EDIT（地址框、搜索框）都是本栏子窗口，走的是同一条消息，所以
        // 档位必须在这里按"它此刻是不是激活态"分，而不是按"它是谁"：
        //   搜索框失焦 → kSurface（与栏底同色，画面上就是一整块栏底 + 边框）
        //   其余       → kField（editBg：地址框编辑态、搜索框聚焦）
        // 与 DrawSearchBox 的 `if (searchFocused_)` 必须同条件，否则中间输入条
        // 和外框会露出接缝。
        HDC dc = reinterpret_cast<HDC>(w);
        SetTextColor(dc, theme_->text);
        const bool unfocusedSearch =
            reinterpret_cast<HWND>(l) == search_ && !searchFocused_;
        return reinterpret_cast<LRESULT>(win::ApplyCtlBackground(
            dc, *theme_, unfocusedSearch ? win::CtlBacking::kSurface : win::CtlBacking::kField));
    }
    case WM_MOUSEMOVE: {
        if (!tracking_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
            tracking_ = true;
        }
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        int btn = HitButton(x, y);
        int arrowId = 0;
        if (HitArrow(x, y, &arrowId)) btn = arrowId;
        bool more = HitMore(x, y);
        bool drop = HitDrop(x, y);
        int seg = HitSeg(x, y);
        int chev = HitChev(x, y);
        // 搜索框的两条带（左侧=范围、右侧=历史）。它们画在搜索框里但**不是**
        // EDIT 的一部分，点击落在编辑控件上时根本到不了这里 ——
        // 所以命中判定只对这两条带有效。
        bool sm = HitSearchMenu(x, y);
        bool sh = HitSearchHist(x, y);
        // 不做整框悬停底：与 Opus 面包屑同一口径 —— 悬浮到哪一段 / 哪一格就只亮
        // 那一段，空白区保持栏底色。整框变底会让人看不出当前究竟落在哪个按钮上。
        if (btn != hoverBtn_ || more != hotMore_ || drop != hotDrop_ || seg != hotSeg_ ||
            chev != hotChev_ || sm != hotSearchMenu_ || sh != hotSearchHist_) {
            hoverBtn_ = btn;
            hotMore_ = more;
            hotDrop_ = drop;
            hotSeg_ = seg;
            hotChev_ = chev;
            hotSearchMenu_ = sm;
            hotSearchHist_ = sh;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        // 动作在这里执行（DOWN 只画按下态）。抬起点必须仍落在同一颗按钮上 ——
        // 按下后拖出去再松手 = 取消，这是所有按钮控件的标准语义。
        const int btn = downBtn_;
        downBtn_ = 0;
        // 先清状态再释放捕获：ReleaseCapture 会**同步**派发 WM_CAPTURECHANGED，
        // 那里的复位逻辑看到 downBtn_ 已为 0 就不会再动一次。
        if (GetCapture() == h) ReleaseCapture();
        if (!btn) return 0;
        InvalidateRect(h, nullptr, FALSE);

        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        if (HitButton(x, y) != btn) return 0;   // 拖出去了：取消

        const Btn* b = nullptr;
        for (const auto& it : buttons_)
            if (it.id == btn) b = &it;
        if (!b || !b->enabled) return 0;

        POINT pt{x, y};
        ClientToScreen(h, &pt);
        if (btn == kBack && onBack_) onBack_();
        else if (btn == kForward && onForward_) onForward_();
        else if (btn == kUp && onUp_) onUp_();
        else if (btn == kRefresh && onRefresh_) onRefresh_();
        // 视图按钮 = nav.viewmenu：与系统菜单「视图菜单(&V)」、命令面板同一条
        // 命令路径。以前这里直调 ShowViewMenu(pt)，打开菜单这个动作本身没有
        // 审计也没有事件 —— 菜单里的每一行都走总线，唯独"打开它"这一下不走。
        else if (btn == kView)
            (void)CommandBus::Get().Invoke(CmdId::NavViewMenu, Args::Empty(), Actor::Ui());
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_ = false;
        hoverBtn_ = 0;
        // 按住按钮把光标拖出栏外时**不清 downBtn_**：抬起点是否还在按钮上由
        // WM_LBUTTONUP 判定（不在就是取消）。这里清掉会让"拖出去再拖回来"丢状态。
        hotMore_ = hotDrop_ = false;
        hotSeg_ = hotChev_ = -1;
        hotSearchMenu_ = hotSearchHist_ = false;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_CAPTURECHANGED:
        // 捕获被抢走（弹层/切窗口）：按下态必须复位，否则残留的 downBtn_
        // 会让下一次无关的抬起触发一次导航。
        if (downBtn_) {
            downBtn_ = 0;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        POINT pt{x, y};
        ClientToScreen(h, &pt);

        const int target = NavTargetAt(x, y);
        if (sink_ && sink_(target, m, MBTN_LEFT, CurrentMods(), pt)) return 0;

        int arrowId = 0;
        if (HitArrow(x, y, &arrowId)) {
            ShowHistoryMenu(arrowId == kBack, pt);
            return 0;
        }
        int btn = HitButton(x, y);
        if (btn) {
            // 只记"按下了哪一颗"，动作留到 WM_LBUTTONUP 再执行。
            //
            // 【为什么必须改成 UP 触发】本工程其余所有控件（标签、书签、状态栏段）
            // 都在 UP 里执行动作，弹层的"点别处只关菜单、不触发那个控件"也是
            // 靠这一点成立的。导航按钮原来是 DOWN 触发 —— 于是菜单开着时点它，
            // 会"关菜单 + 立刻导航"两件事一起发生，而用户的本意通常只是关菜单。
            // UP 触发还顺手拿到"按下后拖出去 = 取消"这个标准行为。
            downBtn_ = btn;
            // 捕获：按下后把光标拖出栏外再拖回来，抬起时仍能正确判定
            // （不捕获的话 WM_MOUSELEAVE 会清掉 downBtn_，拖回来时按钮已经"松开"了，
            // 而光标下看起来还是按着的 —— 典型的手感 bug）。
            SetCapture(h);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (HitMore(x, y)) {
            ShowFoldMenu(pt);
            return 0;
        }
        if (HitDrop(x, y)) {
            ShowDropMenu(pt);
            return 0;
        }
        int chev = HitChev(x, y);
        if (chev >= 0) {
            ShowChildMenu(chev, pt);
            return 0;
        }
        int seg = HitSeg(x, y);
        if (seg >= 0) {
            if (onNavigate_) onNavigate_(model_.parts()[static_cast<size_t>(seg)].path);
            return 0;
        }
        // 搜索框的两条带。必须排在 `x >= fieldRc_.left` 之前 ——
        // 搜索框在地址框右边，不先判掉就会被当成"点地址框"（去编辑地址）。
        if (HitSearchMenu(x, y)) {
            ShowSearchScopeMenu();
            return 0;
        }
        if (HitSearchHist(x, y)) {
            ShowSearchHistoryMenu();
            return 0;
        }
        if (x >= fieldRc_.left) BeginEdit();
        return 0;
    }
    case WM_RBUTTONUP: {
        const int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        POINT pt{x, y};
        ClientToScreen(h, &pt);
        if (sink_ && sink_(NavTargetAt(x, y), m, MBTN_RIGHT, CurrentMods(), pt)) return 0;

        int btn = HitButton(x, y);
        if (btn == kBack || btn == kForward) {
            ShowHistoryMenu(btn == kBack, pt);
            return 0;
        }
        // 面包屑段右键：作用于"右键的那一段"，不是当前目录。
        // 以前这里什么都不做 —— 用户想「复制 D:\ 的路径」只能先导航过去。
        // Opus / TC / XYplorer 的面包屑右键都是段级菜单。
        const int seg = HitSeg(x, y);
        if (seg >= 0) {
            ShowSegmentMenu(seg, pt);
            return 0;
        }
        return 0;
    }
    case WM_MBUTTONDOWN: {
        const int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        POINT pt{x, y};
        ClientToScreen(h, &pt);
        const int target = NavTargetAt(x, y);
        if (sink_ && sink_(target, m, MBTN_MIDDLE, CurrentMods(), pt)) return 0;
        // 中键点地址框 = 粘贴并前往（Explorer / Opus / TC 同口径）。放在鼠标
        // 规则之后：用户若给地址框中键绑了自定义动作，规则优先；没绑才落默认。
        if (target == MT_ADDRESS && x >= fieldRc_.left && x < fieldRc_.right &&
            y >= fieldRc_.top && y < fieldRc_.bottom && PasteAndGo())
            return 0;
        return 0;
    }
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP: {
        // 侧键在导航栏同样可达：前进/后退规则落在 MT_NAV（按钮区）与
        // MT_ADDRESS（地址/面包屑区）等 target 上，与文件视图同口径。
        const int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        POINT pt{x, y};
        ClientToScreen(h, &pt);
        const int button = XButtonFromWParam(w);
        if (button < 0) return 0;
        if (sink_ && sink_(NavTargetAt(x, y), m, button, CurrentMods(), pt)) return 0;
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}
