// 快捷键管理器：窗口生命周期与消息路由。
//
// 【这个文件只管"窗口活着"这件事】模型在 *_model、几何在 *_layout、像素在
// *_draw、动作在 *_actions。这里只做三件：建/销毁窗口、把消息分派给那四个、
// 以及**主题切换**（那是窗口级的事，不属于任何一栏）。
//
// 分层理由与设置对话框一致（见 settings_dialog.cpp 顶部）：模型与绘制混在一起，
// 就会出现"点到的地方和画出来的地方不是同一处"——这种错在界面上表现为
// "点键位芯片没反应、点下一行反而开始改键"，极难查。
#include "hotkey_manager.h"

#include <algorithm>

#include "centered_edit.h"
#include "config.h"
#include "platform_win.h"
#include "settings_bounds.h"
#include "str.h"
#include "ui_draw.h"

#include <commctrl.h>

bool HotkeyManager::Create(HWND owner, const Theme& theme, InputRouter& router) {
    if (hwnd_) return true;
    owner_ = owner;
    theme_ = &theme;
    router_ = &router;

    // CS_DBLCLKS：双击行 = 开始改键（鼠标用户的第二条路，与回车等价）。
    // 不给这个类风格，WM_LBUTTONDBLCLK 根本不会来 —— 系统会把第二次按下
    // 当普通按下再发一次，双击就成了"选中两次"。
    if (!win::RegisterClassOnce(id::kHotkeysClass, WndProc, CS_DBLCLKS)) return false;

    // 初始尺寸从设置读（hkWindowWidth/Height）：这是"下次打开时多大"的偏好，
    // 而不是运行期约束。夹取在这里也做一次 —— 手改过 settings.json 的人
    // 不该得到一个 2400 宽的窗口跑到屏幕外。
    const int w = theme.S(std::clamp(Config::Get().s().hkWindowWidth, kHkWinWidthMin,
                                     kHkWinWidthMax));
    const int h = theme.S(std::clamp(Config::Get().s().hkWindowHeight, kHkWinHeightMin,
                                     kHkWinHeightMax));
    RECT orc{};
    if (owner) GetWindowRect(owner, &orc);
    if (orc.right - orc.left <= 0) {
        RECT wa{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        orc = wa;
    }
    const int x = orc.left + ((orc.right - orc.left) - w) / 2;
    const int y = orc.top + ((orc.bottom - orc.top) - h) / 2;

    hwnd_ = win::CreatePopup(id::kHotkeysClass, owner, this, 0,
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, h, L"快捷键管理器");
    if (!hwnd_) return false;

    ApplyDarkTitleBar(hwnd_, theme.dark);
    AllowDarkForWindow(hwnd_, theme.dark);
    ApplyBackdrop(hwnd_, CurrentBackdropKind(), theme.dark);  // 深色全客户区延伸；低版本静默降级

    // 搜索框是真 EDIT（有输入法、撤销、Ctrl+A）—— 自绘的假输入框这些都没有。
    // 与地址框/设置对话框共用 ui::edit：ES_MULTILINE + EM_SETRECT 才能把文字行
    // 精确放在内腔垂直正中；单行 EDIT 的文字恒贴客户区顶，怎么挪窗口都会
    // "上紧下松"（用户报的"文字与边框上下不对齐"就是它）。Enter/Esc/Tab
    // 由 SearchSub 拦下，不会变成多行 EDIT 的换行/制表符。
    searchEdit_ = ui::edit::Create(hwnd_, theme);
    if (searchEdit_) {
        ui::edit::ApplyTheme(searchEdit_, theme.dark);
        SetWindowTextW(searchEdit_, kSearchPlaceholder);
        ShowWindow(searchEdit_, SW_SHOW);
        SetWindowSubclass(searchEdit_, SearchSub, 1, reinterpret_cast<DWORD_PTR>(this));
    }

    // 右栏三块表单字段也是真 EDIT：命令可键入跳转 / 点 ⌄ 弹列表，范围可键入
    // 筛选，键位可键入绑定。subclass 的 uId 区分三者的回车目的地（见 DetailEditSub）。
    // 三个字段都不设 ES_READONLY：只读字段既不能改，也让人以为不能复制或点开，
    // 在这里没有意义。
    cmdEdit_ = ui::edit::Create(hwnd_, theme);
    scopeEdit_ = ui::edit::Create(hwnd_, theme);
    keyEdit_ = ui::edit::Create(hwnd_, theme);
    HWND detailEdits[] = {cmdEdit_, scopeEdit_, keyEdit_};
    for (int i = 0; i < 3; ++i) {
        if (!detailEdits[i]) continue;
        // 【不能只靠 WM_CTLCOLOREDIT】那只是背景/文字色；控件自身的深色视觉样式
        // （光标、选中高亮、边框）由 ThemeControl(CFD) 决定。漏掉它，深色主题下
        // 三个字段仍是系统浅色控件 —— 用户报的"编辑框没有适配主题"就是它。
        ui::edit::ApplyTheme(detailEdits[i], theme.dark);
        ShowWindow(detailEdits[i], SW_SHOW);
        SetWindowSubclass(detailEdits[i], DetailEditSub, static_cast<UINT_PTR>(i + 1),
                          reinterpret_cast<DWORD_PTR>(this));
    }

    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    SyncDetailEdits();
    return true;
}

void HotkeyManager::Show() {
    if (!hwnd_) return;
    // 每次打开都重读一次：面板可能关了又开，期间 AI / 命令面板改过键位。
    OnKeymapChangedExternally();
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd_);
    // 焦点落在搜索框：这个窗口最常见的第一个动作是"找一条命令"。
    // 想直接按键盘筛选的话，搜索框右边那颗录制按钮就是干这个的。
    if (searchEdit_) SetFocus(searchEdit_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void HotkeyManager::ReloadTheme() {
    if (!hwnd_ || !theme_) return;
    ApplyDarkTitleBar(hwnd_, theme_->dark);
    AllowDarkForWindow(hwnd_, theme_->dark);
    ApplyBackdrop(hwnd_, CurrentBackdropKind(), theme_->dark);
    if (searchEdit_) {
        ui::edit::SetFont(searchEdit_, theme_->font);
        ui::edit::ApplyTheme(searchEdit_, theme_->dark);
    }
    // 右栏三个字段同理：字体与深色样式都要跟着主题换，不能只重绘边框。
    HWND detailEdits[] = {cmdEdit_, scopeEdit_, keyEdit_};
    for (HWND e : detailEdits) {
        if (!e) continue;
        ui::edit::SetFont(e, theme_->font);
        ui::edit::ApplyTheme(e, theme_->dark);
    }
    // 字体换了 → 行高与键位芯片的宽度都可能变，必须重排，不能只重绘。
    Layout();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void HotkeyManager::OnKeymapChangedExternally() {
    if (!hwnd_) return;
    // 外部（AI / 命令面板）改过键位，撤销栈里记的旧值可能已经被覆盖 ——
    // 此时按 Ctrl+Z 会把外部改动静默改回去。宁可丢掉撤销历史，也不说谎。
    undo_.clear();
    redo_.clear();
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

bool HotkeyManager::Visible() const { return hwnd_ && IsWindowVisible(hwnd_); }

// ---------------------------------------------------------------- 窗口过程

LRESULT CALLBACK HotkeyManager::WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    // 与 settings_dialog 同一约定：this 走 lpCreateParams，在 WM_NCCREATE 里落进
    // GWLP_USERDATA。CreatePopup 那边用同一个窗口消息传 —— 两处必须一致，
    // 否则"有的窗口过程在 WM_NCCREATE 里就要用 this" 的那个会拿到空指针。
    if (m == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(h, m, w, l);
    }
    auto* self = GetThis<HotkeyManager>(h);
    if (!self) return DefWindowProcW(h, m, w, l);
    return self->Handle(h, m, w, l);
}

LRESULT HotkeyManager::Handle(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND:
        return 1;   // 全部自绘（ui::PaintBuffered 已经铺过底）
    case WM_CTLCOLOREDIT: {
        // 不处理这条消息，所有 EDIT 都是系统白底 —— 浅色主题下从灰底框里
        // 凸出三块白。四个 EDIT 共用同一份底色（win::ApplyCtlBackground），
        // 但文字颜色不同：搜索框在占位态用 sub（灰），右栏字段永远是 text
        // （否则占位态时命令/键位字段会一起变灰，看起来像"没内容"）。
        if (!theme_) break;
        HDC dc = reinterpret_cast<HDC>(w);
        const bool search = (reinterpret_cast<HWND>(l) == searchEdit_);
        SetTextColor(dc, (search && searchPlaceholder_) ? theme_->sub : theme_->text);
        return reinterpret_cast<LRESULT>(
            win::ApplyCtlBackground(dc, *theme_, win::CtlBacking::kField));
    }
    case WM_PAINT:
        Paint(h);
        return 0;
    case WM_SIZE:
        Layout();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_GETMINMAXINFO: {
        // 最小尺寸由三栏常量反推，不写死"手感值"：写死的数与布局脱钩之后，
        // 后果不是难看，而是右栏被压成一条缝、说明看不见 —— 没有任何检查会报。
        if (!theme_) return 0;
        auto* mmi = reinterpret_cast<MINMAXINFO*>(l);
        int cw = 0;
        int ch = 0;
        MinClientSize(*theme_, &cw, &ch);
        RECT fr{0, 0, cw, ch};
        AdjustWindowRectEx(&fr, static_cast<DWORD>(GetWindowLongPtrW(h, GWL_STYLE)), FALSE,
                           static_cast<DWORD>(GetWindowLongPtrW(h, GWL_EXSTYLE)));
        if (mmi->ptMinTrackSize.x < fr.right - fr.left) mmi->ptMinTrackSize.x = fr.right - fr.left;
        if (mmi->ptMinTrackSize.y < fr.bottom - fr.top) mmi->ptMinTrackSize.y = fr.bottom - fr.top;
        return 0;
    }
    case WM_COMMAND: {
        if (searchEdit_ && l == reinterpret_cast<LPARAM>(searchEdit_) && HIWORD(w) == EN_CHANGE) {
            // 只在这里读控件文本（缓存到 searchText_），别处一律读缓存：
            // 控件身上挂着子类回调，回调里再给控件发 WM_GETTEXT 就是递归。
            const std::wstring raw = SearchRawText();
            searchPlaceholder_ = str::IEquals(raw, kSearchPlaceholder) || raw.empty();
            searchText_ = raw;
            query_ = searchPlaceholder_ ? std::wstring() : str::Trim(raw);
            Refilter();
            // 可见行变了 → 每一行的矩形都得重算。漏这一步的表现不是"难看"，
            // 而是"命中判定按新行、绘制按旧行"。
            Layout();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        break;
    }
    case WM_MOUSEWHEEL:
        ScrollBy(GET_WHEEL_DELTA_WPARAM(w));
        return 0;
    case WM_MOUSEMOVE: {
        const int x = GET_X_LPARAM(l);
        const int y = GET_Y_LPARAM(l);
        const int row = HitRow(x, y);
        const int grp = HitGroup(x, y);
        const int tool = HitTool(x, y);
        const int sortHd = HitSortHeader(x, y);
        const POINT pt{x, y};
        const bool rec = PtInRect(&recordBtn_, pt) != FALSE;
        if (row != hoverRow_ || grp != hoverGroup_ || rec != hoverRecord_ || tool != hoverTool_ ||
            sortHd != hoverSort_) {
            hoverRow_ = row;
            hoverGroup_ = grp;
            hoverRecord_ = rec;
            hoverTool_ = tool;
            hoverSort_ = sortHd;
            InvalidateRect(h, nullptr, FALSE);
        }
        // 悬停解释走 ui::TooltipHost 浮层（见 RebuildTooltips），不再写状态栏：
        // 状态栏是"操作结果"的位置，被按钮解释长期占着，用户做完一步就看不到
        // 反馈了 —— 这正是"点了没反应"的一半成因。
        if (!tracking_) {
            // 自绘控件的 hover 必须自己登记 TME_LEAVE：窗口默认收不到 WM_MOUSELEAVE。
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = h;
            TrackMouseEvent(&tme);
            tracking_ = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_ = false;
        // 按住时把鼠标拖出窗口再松开，WM_LBUTTONUP 不会到这里 —— 不在这里
        // 清按下态的话，按钮会一直亮着，像"卡住了"。
        pressedTool_ = kToolNone;
        if (hoverRow_ != -1 || hoverGroup_ != -1 || hoverRecord_ || hoverTool_ != kToolNone ||
            hoverSort_ != -1) {
            hoverRow_ = -1;
            hoverGroup_ = -1;
            hoverRecord_ = false;
            hoverTool_ = kToolNone;
            hoverSort_ = -1;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        // 点窗口任何空处都把焦点从搜索框收回 —— 但捕获/录制期间不能收，
        // 那两件事靠"焦点在本窗口"来收键。
        if (!capturing_ && !recording_) SetFocus(h);
        const int tool = HitTool(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        if (tool != pressedTool_) {
            pressedTool_ = tool;
            InvalidateRect(h, nullptr, FALSE);
        }
        OnClick(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    }
    case WM_LBUTTONUP:
        // 按下态只维持到抬起：让"点下去了"这件事在这一瞬间看得见。
        if (pressedTool_ != kToolNone) {
            pressedTool_ = kToolNone;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_RBUTTONUP:
        // 用 UP 而不是 DOWN：右键按下就弹菜单会让"按下-拖走"（取消手势）失效。
        OnRightClick(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    case WM_CONTEXTMENU: {
        // 键盘 Shift+F10 / 菜单键也走这里。lParam = -1 表示来自键盘，
        // 此时用选中行的位置当锚点。
        int x = GET_X_LPARAM(l);
        int y = GET_Y_LPARAM(l);
        if (x == -1 && y == -1) {
            const int vi = SelectedViewIndex();
            if (vi < 0) return 0;
            const RowLayout& rl = rowLayout_[static_cast<size_t>(vi)];
            x = rl.row.left + theme_->S(40);
            y = (rl.row.top + rl.row.bottom) / 2;
        }
        OnRightClick(x, y);
        return 0;
    }
    case WM_LBUTTONDBLCLK:
        OnDoubleClick(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        // Alt+字母走 WM_SYSKEYDOWN，捕获组合键时必须一并接。
        const UINT vk = static_cast<UINT>(w);
        // Alt+F4 放行给 DefWindowProc：它不是"要捕获的键"，是"关窗"。
        // 拦掉的话用户会发现这个窗口关不掉（只能用 Esc 或标题栏叉）。
        if (!capturing_ && !recording_ && m == WM_SYSKEYDOWN && vk == VK_F4)
            return DefWindowProcW(h, m, w, l);
        // 只按修饰键：更新实时回显，不算一个完整组合键。
        if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN ||
            vk == VK_RWIN) {
            if (capturing_ || recording_) InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        OnKeyDown(vk);
        return 0;
    }
    case WM_KILLFOCUS:
        // 捕获/录制期间焦点跑掉（用户点了主窗口或别的程序）：安静取消。
        // 不取消的话，用户以为还在改键，之后按的每个键都会被他处消费 ——
        // 而他看到的是"我按了 Ctrl+W，程序没反应"。
        if (capturing_) {
            CancelCapture();
            SetStatus(L"已取消改键：焦点离开了快捷键管理器", true);
        }
        if (recording_) StopRecording();
        return 0;
    case WM_TIMER:
        OnTimer(w);
        return 0;
    case WM_CLOSE:
        if (capturing_) CancelCapture();
        StopRecording();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        // 窗口没了，所有"指向某一行 / 某个键"的瞬态都要复位：对象是 App 成员，
        // 会跨窗口存活，留着它们下次打开就落在错误的行上。
        hwnd_ = nullptr;
        searchEdit_ = nullptr;
        cmdEdit_ = scopeEdit_ = keyEdit_ = nullptr;
        // tooltip 窗口的 owner 就是这个 hwnd，已经随它销毁；用移动赋值把对象
        // 里的旧句柄一起清掉，否则下次 Create 时 Attach 以为窗口还在。
        tooltips_ = ui::TooltipHost();
        pressedTool_ = kToolNone;
        helpVisible_ = false;
        pendingTypedKey_.clear();
        capturing_ = false;
        recording_ = false;
        conflictPending_ = false;
        resetArmed_ = false;
        // 撤销栈里的旧值跨会话可能早已失效（关窗期间 AI/命令面板改过键），
        // 留着它下次打开按 Ctrl+Z 会把别人的改动静默改回去 —— 关窗即作废。
        undo_.clear();
        redo_.clear();
        captureSetting_.clear();
        selSetting_.clear();
        hoverRow_ = -1;
        hoverGroup_ = -1;
        hoverRecord_ = false;
        hoverTool_ = kToolNone;
        hoverSort_ = -1;
        tracking_ = false;
        scroll_ = 0;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

// 搜索框子类：Esc = 清空搜索（不是关窗口），回车把焦点交给列表。
//
// 【只处理键，不读控件文本】读文本 = 给控件发 WM_GETTEXT，而这条回调就挂在
// 那个控件身上 —— 回调里再读一次就是无限递归（爆栈）。文本一律走 EN_CHANGE
// 缓存在 searchText_ 里。
//
// 【占位文字不是内容】首次真实输入/粘贴之前先清掉它，否则字会插进提示词里
// （用户报的"每次搜索都要先清理"）；退格/删除也是直接清空而不是逐字删。
// 规则照搬设置对话框的 SearchSub，两处的搜索框行为必须一致。
LRESULT CALLBACK HotkeyManager::SearchSub(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR,
                                          DWORD_PTR ref) {
    auto* self = reinterpret_cast<HotkeyManager*>(ref);
    const bool placeholder = self && self->searchPlaceholder_;
    const auto ClearPlaceholder = [&]() {
        if (placeholder) { SetWindowTextW(h, L""); SendMessageW(h, EM_SETSEL, 0, 0); }
    };
    if (self && self->hwnd_) {
        switch (m) {
        case WM_CHAR:
        case WM_IME_CHAR:
        case WM_PASTE:
            ClearPlaceholder();
            break;
        case WM_KILLFOCUS:
            // 失焦且框空 → 放回占位文字（空框看起来像"坏了"）。
            if (self->searchText_.empty()) SetWindowTextW(h, kSearchPlaceholder);
            break;
        case WM_KEYDOWN:
            if (placeholder && (w == VK_BACK || w == VK_DELETE)) {
                ClearPlaceholder();   // 删占位符 = 清空搜索，不逐字删
                return 0;
            }
            if (w == VK_ESCAPE) {
                // 搜索框里的 Esc = 清搜索，不是关窗口（那太容易误触）。
                SetWindowTextW(h, kSearchPlaceholder);   // EN_CHANGE → 查询归零
                return 0;
            }
            if (w == VK_RETURN) {
                SetFocus(self->hwnd_);
                if (!self->view_.empty() && self->selSetting_.empty()) self->SelectViewIndex(0);
                InvalidateRect(self->hwnd_, nullptr, FALSE);
                return 0;
            }
            if (w == VK_DOWN || w == VK_UP) {
                // 直接上下移动列表，不用先 Tab 出去 —— 搜到了就想选。
                SetFocus(self->hwnd_);
                self->OnKeyDown(static_cast<UINT>(w));
                return 0;
            }
            if (w == VK_TAB) {
                // 多行 EDIT 会把 Tab 写进文本；焦点交给列表，与回车同一个去向。
                SetFocus(self->hwnd_);
                return 0;
            }
            break;
        default:
            break;
        }
        // 多行 EDIT 默认会把回车/制表写成字符，这里拦掉，别响提示音。
        if (m == WM_CHAR && (w == VK_RETURN || w == VK_TAB || w == VK_ESCAPE)) return 0;
    }
    return DefSubclassProc(h, m, w, l);
}

// 右栏三个 EDIT 的子类。uIdSubclass：1=命令(可键入跳转) 2=范围 3=键位。
//
// 【为什么只拦键、不在这里读文本】与 SearchSub 同理：控件上挂着本回调，
// 回调里 WM_GETTEXT 会递归。这里只在回车时让宿主去读一次，Esc 时让宿主
// 用 SyncDetailEdits 还原 —— 读写都只有一处。
LRESULT CALLBACK HotkeyManager::DetailEditSub(HWND h, UINT m, WPARAM w, LPARAM l,
                                              UINT_PTR id, DWORD_PTR ref) {
    auto* self = reinterpret_cast<HotkeyManager*>(ref);
    if (self && self->hwnd_) {
        // 进字段就全选：三个字段都是"改一整段"而不是"追加一个字"。
        if (m == WM_SETFOCUS) {
            LRESULT r = DefSubclassProc(h, m, w, l);
            SendMessageW(h, EM_SETSEL, 0, -1);
            return r;
        }
        if (m == WM_KEYDOWN) {
            switch (w) {
            case VK_RETURN:
                if (id == 1) self->CommitCommandJump();
                else if (id == 2) self->ApplyScopeFilter();
                else if (id == 3) self->CommitTypedKey();
                return 0;
            case VK_ESCAPE:
                self->SyncDetailEdits();   // 还原成选中行的真实值
                return 0;
            case VK_TAB:
                SetFocus(self->hwnd_);
                return 0;
            default:
                break;
            }
        }
        // 多行 EDIT 默认会把回车写成换行、Esc 响提示音 —— 一律吞掉。
        if (m == WM_CHAR && (w == VK_RETURN || w == VK_ESCAPE || w == VK_TAB)) return 0;
    }
    return DefSubclassProc(h, m, w, l);
}
