// 快捷键管理器：鼠标规则编辑弹窗。
//
// 【为什么是下拉式而不是录制】组合键的"录制"是抓一次真实按键；鼠标规则的字段是
// 离散的枚举（落在哪个区域 / 哪个按钮 / 单击还是双击 / 按住什么修饰键），没有
// "录一次手势"这种自然交互 —— exbar mod 也是四个下拉 + 命令选择器。这里用
// Win32 标准 ComboBox，edit 控件在用户主动打开这个弹窗时才创建（R21 不模拟输入）。
//
// 【为什么模态】编辑一条规则要占住 5 个字段，非模态会出现"开着两个编辑器改同一条"
// 的竞态。模态期间用文件级 static 存上下文（对话框生命周期内唯一，R15 例外）。
#include "hotkey_manager.h"

#include "commands.h"
#include "identity.h"
#include "input_config.h"
#include "modal.h"
#include "mouse_rules.h"
#include "platform_win.h"
#include "str.h"
#include "ui_draw.h"

namespace {

constexpr int kDlgW = 420;
constexpr int kDlgH = 300;

// 控件 id
enum {
    IDC_TARGET = 100, IDC_BUTTON, IDC_TRIGGER, IDC_MODS, IDC_COMMAND,
    IDC_OK, IDC_CANCEL,
};

struct EditCtx {
    HWND dlg = nullptr;
    const Theme* theme = nullptr;   // 字体 / 深浅 / 颜色令牌的唯一来源
    InputRouter* router = nullptr;
    HotkeyManager* mgr = nullptr;
    // 编辑対象（新增时四元组为 -1 表示"无旧手势"）
    int oldTarget = -1, oldButton = -1, oldTrigger = -1, oldMods = 0;
    bool isNew = false;
    bool ok = false;
    bool done = false;   // modal::Run 的退出判据（由 DlgProc 置位，调用方销毁窗口）
    HWND cbTarget = nullptr, cbButton = nullptr, cbTrigger = nullptr, cbMods = nullptr;
    HWND edCommand = nullptr;
    HWND err = nullptr;   // 校验失败写在对话框里，不弹系统浅色 MessageBox
};

EditCtx* Ctx(HWND dlg) {
    return reinterpret_cast<EditCtx*>(GetWindowLongPtrW(dlg, GWLP_USERDATA));
}

// ---- 选项表 ----
struct Opt { const wchar_t* label; int value; };

const Opt kTargets[] = {
    {L"文件列表空白", MT_EMPTY}, {L"文件项", MT_FILE}, {L"文件夹项", MT_FOLDER},
    {L"视图区", MT_VIEW}, {L"标签", MT_TAB}, {L"标签关闭按钮", MT_TAB_CLOSE},
    {L"新建标签 +", MT_NEW_TAB}, {L"书签", MT_BOOKMARK}, {L"书签分类", MT_BOOKMARK_FOLDER},
    {L"书签栏空白", MT_BOOKMARK_EMPTY}, {L"导航栏", MT_NAV}, {L"地址框", MT_ADDRESS},
    {L"搜索框", MT_SEARCH}, {L"状态栏空白", MT_STATUS}, {L"状态栏段", MT_STATUS_SEG},
    {L"标题栏", MT_TITLE}, {L"工具栏", MT_TOOLBAR}, {L"导航树", MT_TREE},
    {L"分组头", MT_GROUP}, {L"列标题", MT_COLUMN}, {L"预览窗格", MT_PREVIEW},
};
const Opt kButtons[] = {
    {L"左键", MBTN_LEFT}, {L"右键", MBTN_RIGHT}, {L"中键", MBTN_MIDDLE},
    {L"侧键 1", MBTN_X1}, {L"侧键 2", MBTN_X2},
};
const Opt kTriggers[] = {
    {L"单击", TR_SINGLE}, {L"双击", TR_DOUBLE}, {L"长按", TR_HOLD},
    {L"滚轮上", TR_WHEEL_UP}, {L"滚轮下", TR_WHEEL_DOWN},
    {L"滚轮左", TR_WHEEL_LEFT}, {L"滚轮右", TR_WHEEL_RIGHT},
};
const Opt kMods[] = {
    {L"无", 0}, {L"Ctrl", 1}, {L"Shift", 2}, {L"Alt", 4},
    {L"Ctrl+Shift", 3}, {L"Ctrl+Alt", 5}, {L"Shift+Alt", 6}, {L"Ctrl+Shift+Alt", 7},
};

template <size_t N>
void FillCombo(HWND cb, const Opt (&opts)[N], int selected) {
    SendMessageW(cb, CB_RESETCONTENT, 0, 0);
    int selIndex = 0;
    for (size_t i = 0; i < N; ++i) {
        SendMessageW(cb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(opts[i].label));
        if (opts[i].value == selected) selIndex = static_cast<int>(i);
    }
    SendMessageW(cb, CB_SETCURSEL, static_cast<WPARAM>(selIndex), 0);
}

template <size_t N>
int ComboValue(HWND cb, const Opt (&opts)[N]) {
    const LRESULT idx = SendMessageW(cb, CB_GETCURSEL, 0, 0);
    if (idx < 0 || static_cast<size_t>(idx) >= N) return opts[0].value;
    return opts[static_cast<size_t>(idx)].value;
}

// 深色化标准控件（唯一实现在 platform_win）。EDIT 用 CFD，其它用 Explorer。
void DarkControl(EditCtx* c, HWND h, const wchar_t* subApp = L"Explorer") {
    win::ThemeControlWithFont(h, c->theme ? c->theme->font : nullptr,
                              c->theme && c->theme->dark, subApp);
}

HWND MakeControl(EditCtx* c, const wchar_t* cls, DWORD style, int id,
                 int x, int y, int w, int height, const wchar_t* subApp = L"Explorer") {
    HWND ctrl = CreateWindowExW(0, cls, L"", WS_CHILD | WS_VISIBLE | style,
                                x, y, w, height, c->dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                nullptr, nullptr);
    DarkControl(c, ctrl, subApp);
    return ctrl;
}

HWND AddLabel(EditCtx* c, int x, int y, int w, const wchar_t* text) {
    HWND h = CreateWindowExW(0, L"Static", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                             x, y, w, 20, c->dlg, nullptr, nullptr, nullptr);
    DarkControl(c, h);
    return h;
}

void OnCreate(EditCtx* c) {
    const int pad = 16, labelW = 72, fieldW = 300, rowH = 44;
    int y = 20;
    AddLabel(c, pad, y + 3, labelW, L"目标区域");
    c->cbTarget = MakeControl(c, WC_COMBOBOX, CBS_DROPDOWNLIST | WS_TABSTOP,
                              IDC_TARGET, pad + labelW, y, fieldW, 200);
    y += rowH;
    AddLabel(c, pad, y + 3, labelW, L"鼠标按钮");
    c->cbButton = MakeControl(c, WC_COMBOBOX, CBS_DROPDOWNLIST | WS_TABSTOP,
                              IDC_BUTTON, pad + labelW, y, fieldW, 200);
    y += rowH;
    AddLabel(c, pad, y + 3, labelW, L"触发方式");
    c->cbTrigger = MakeControl(c, WC_COMBOBOX, CBS_DROPDOWNLIST | WS_TABSTOP,
                               IDC_TRIGGER, pad + labelW, y, fieldW, 200);
    y += rowH;
    AddLabel(c, pad, y + 3, labelW, L"修饰键");
    c->cbMods = MakeControl(c, WC_COMBOBOX, CBS_DROPDOWNLIST | WS_TABSTOP,
                            IDC_MODS, pad + labelW, y, fieldW, 200);
    y += rowH;
    AddLabel(c, pad, y + 3, labelW, L"命令");
    c->edCommand = MakeControl(c, L"Edit", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP,
                               IDC_COMMAND, pad + labelW, y, fieldW, 22, L"CFD");

    const MouseRule init = c->isNew ? MouseRule{} : *MouseRules::Get().FindById(
        MouseRules::GestureId(c->oldTarget, c->oldButton, c->oldTrigger, c->oldMods));
    FillCombo(c->cbTarget, kTargets, init.target);
    FillCombo(c->cbButton, kButtons, init.button);
    FillCombo(c->cbTrigger, kTriggers, init.trigger);
    FillCombo(c->cbMods, kMods, init.mods);
    SetWindowTextW(c->edCommand, init.command.c_str());

    const int by = kDlgH - 48;
    // 错误行在按钮上方：校验失败写进主题内的 Static，不弹系统浅色 MessageBox。
    c->err = AddLabel(c, pad, by - 28, kDlgW - pad * 2, L"");
    MakeControl(c, L"Button", BS_DEFPUSHBUTTON | WS_TABSTOP, IDC_OK, kDlgW - 176, by, 76, 28);
    SetWindowTextW(GetDlgItem(c->dlg, IDC_OK), L"确定");
    MakeControl(c, L"Button", BS_PUSHBUTTON | WS_TABSTOP, IDC_CANCEL, kDlgW - 88, by, 76, 28);
    SetWindowTextW(GetDlgItem(c->dlg, IDC_CANCEL), L"取消");
}

void OnOk(EditCtx* c) {
    const int target = ComboValue(c->cbTarget, kTargets);
    const int button = ComboValue(c->cbButton, kButtons);
    const int trigger = ComboValue(c->cbTrigger, kTriggers);
    const int mods = ComboValue(c->cbMods, kMods);
    const int len = GetWindowTextLengthW(c->edCommand);
    std::wstring cmd(static_cast<size_t>(len > 0 ? len : 0), L'\0');
    if (len > 0) GetWindowTextW(c->edCommand, cmd.data(), len + 1);
    cmd = str::Trim(cmd);

    // 命令合法性：必须是已实现的命令（可带 :arg 内联参数）。
    std::wstring name, arg;
    SplitCommandSpec(cmd, &name, &arg);
    const auto fail = [&](const std::wstring& msg) {
        if (c->err) SetWindowTextW(c->err, msg.c_str());
        MessageBeep(MB_ICONWARNING);
    };
    const CommandDef* def = FindCommand(name);
    if (!def || !def->implemented) {
        fail(L"命令不存在或未实现。请填命令名，如 nav.up / tab.close。");
        return;
    }

    MouseRule r;
    r.target = target; r.button = button; r.trigger = trigger; r.mods = mods;
    r.action = L"command"; r.command = cmd;
    bool saved = false;
    if (c->isNew) {
        saved = c->router->AddMouseRule(r);
    } else {
        saved = c->router->UpdateMouseRule(c->oldTarget, c->oldButton, c->oldTrigger, c->oldMods, r);
    }
    if (!saved) {
        fail(c->router->LastWriteFailed()
                 ? L"写盘失败：改动只在本次会话有效，重启会丢。"
                 : L"这个手势组合已被另一条规则占用，请换一个组合。");
        return;
    }
    if (c->err) SetWindowTextW(c->err, L"");
    c->ok = true;
    c->done = true;   // 由 modal::Run 退出后统一销毁（不在窗口过程里 DestroyWindow）
}

LRESULT CALLBACK DlgProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    EditCtx* c = Ctx(dlg);
    switch (msg) {
    case WM_CREATE:
        c = reinterpret_cast<EditCtx*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(c));
        c->dlg = dlg;
        OnCreate(c);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_OK: OnOk(c); return 0;
        case IDC_CANCEL: c->done = true; return 0;
        }
        return 0;
    case WM_ERASEBKGND:
        // RegisterClassOnce 统一不设 hbrBackground（见 platform_win.cpp），
        // 这里自己填底色，否则缝隙会透出主窗口内容。
        if (!c || !c->theme) break;
        {
            RECT rc{};
            GetClientRect(dlg, &rc);
            // 深色+材质：刷黑让真材质从框延伸区透出；浅色+材质：自绘材质位图。
            ui::FillRectColor(reinterpret_cast<HDC>(wp), rc,
                                  BarBackgroundFill(*c->theme));
        }
        return 1;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        LRESULT r = 0;
        if (c && c->theme &&
            win::DialogCtlColor(msg, wp, *c->theme, &r))
            return r;
        break;
    }
    case WM_CLOSE:
        c->done = true;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(dlg, msg, wp, lp);
}

bool ShowMouseDialog(HotkeyManager* self, HWND owner, InputRouter* router, const Theme& theme,
                     int oldTarget, int oldButton, int oldTrigger, int oldMods) {
    // 窗口类注册走统一实现（进程内幂等，内部用 GetModuleHandleW(nullptr) 取实例）。
    if (!win::RegisterClassOnce(id::kMouseRuleEditClass, DlgProc)) return false;

    EditCtx ctx;
    ctx.theme = &theme;
    ctx.router = router;
    ctx.mgr = self;
    ctx.oldTarget = oldTarget;
    ctx.oldButton = oldButton;
    ctx.oldTrigger = oldTrigger;
    ctx.oldMods = oldMods;
    ctx.isNew = (oldTarget < 0);

    HINSTANCE inst = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(owner, GWLP_HINSTANCE));
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT,
                               id::kMouseRuleEditClass,
                               ctx.isNew ? L"新增鼠标规则" : L"编辑鼠标规则",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                               0, 0, kDlgW, kDlgH, owner, nullptr, inst, &ctx);
    if (!dlg) return false;
    ApplyDarkTitleBar(dlg, theme.dark);
    ApplyBackdrop(dlg, CurrentBackdropKind(), theme.dark);  // 深色全客户区延伸；低版本静默降级
    // 居中于 owner。
    RECT pr{}, dr{};
    GetWindowRect(owner, &pr);
    GetWindowRect(dlg, &dr);
    SetWindowPos(dlg, nullptr,
                 pr.left + (pr.right - pr.left - (dr.right - dr.left)) / 2,
                 pr.top + (pr.bottom - pr.top - (dr.bottom - dr.top)) / 2,
                 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(dlg, SW_SHOW);
    EnableWindow(owner, FALSE);   // 模态：禁用 owner

    // 模态泵走统一实现（modal::Run），ESC 由 onKey 拦：发送 WM_COMMAND/CANCEL
    // 让 DlgProc 置 done，而不是在这里直接 DestroyWindow（modal.h 的纪律）。
    modal::Scope modalScope;
    modal::Run([&ctx] { return ctx.done; }, [&](MSG& msg) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            SendMessageW(dlg, WM_COMMAND, IDC_CANCEL, 0);
            return true;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN &&
            msg.hwnd == ctx.edCommand) {
            SendMessageW(dlg, WM_COMMAND, IDC_OK, 0);
            return true;
        }
        return false;
    });
    DestroyWindow(dlg);
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    return ctx.ok;
}

}  // namespace

void HotkeyManager::EditMouseRule(const Row& row) {
    if (!theme_) return;
    const bool saved = ShowMouseDialog(this, hwnd_, router_, *theme_, row.src.mouseTarget,
                                       row.src.mouseButton, row.src.mouseTrigger, row.src.mouseMods);
    if (!saved) return;   // 取消 / 校验失败 / 写盘失败：弹窗内已说明原因，别谎报成功
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    SetStatus(L"鼠标规则已保存（写回 data/mouse.json）");
}

void HotkeyManager::AddMouseRule() {
    if (!router_ || !hwnd_ || !theme_) return;
    if (ShowMouseDialog(this, hwnd_, router_, *theme_, -1, -1, -1, 0)) {
        RebuildRows();
        RebuildGroups();
        Refilter();
        Layout();
        SetStatus(L"已新增鼠标规则（写回 data/mouse.json）");
    }
}
