// 快捷键管理器：序列键编辑弹窗。
//
// 【为什么是文本输入而不是按键录制】序列的 token 由 seqov::TokenChar(vk) 产生 ——
// 单个小写字母或数字（"g g"、"x 1"）。一次"录制"只能抓一个键，而序列是多个键；
// 真要录制得开一个多步捕获状态机，还得处理超时与中途取消。这里让用户直接填文本，
// 校验时按同一份 TokenChar 口径卡住非法字符 —— 填进去的序列保证按得出来。
#include "hotkey_manager.h"

#include <algorithm>
#include <iterator>

#include "commands.h"
#include "identity.h"
#include "keymap.h"
#include "modal.h"
#include "platform_win.h"
#include "sequence_overlay.h"
#include "str.h"
#include "ui_draw.h"

namespace {

constexpr int kDlgW = 400;
constexpr int kDlgH = 196;

enum { IDC_SEQ = 100, IDC_OK, IDC_CANCEL };

struct EditCtx {
    HWND dlg = nullptr;
    const Theme* theme = nullptr;   // 字体 / 深浅 / 颜色令牌的唯一来源
    InputRouter* router = nullptr;
    std::wstring command;
    std::wstring oldSeq;
    std::wstring result;
    bool done = false;
    bool ok = false;
    HWND edSeq = nullptr;
    HWND err = nullptr;             // 校验失败写在对话框里，不再弹系统浅色 MessageBox
};

EditCtx* Ctx(HWND h) {
    return reinterpret_cast<EditCtx*>(GetWindowLongPtrW(h, GWLP_USERDATA));
}

bool TokenOk(wchar_t c) {
    c = static_cast<wchar_t>(towlower(static_cast<wint_t>(c)));
    return (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9');
}

// 与 seqov::TokenChar / SplitSequence 同一口径：每 token 恰好一个 [a-z0-9]。
bool NormalizeSeq(const std::wstring& raw, std::wstring* out) {
    const std::vector<std::wstring> toks = SplitSequence(raw);
    if (toks.empty() || toks.size() > 8) return false;
    std::wstring norm;
    for (const std::wstring& t : toks) {
        if (t.size() != 1 || !TokenOk(t[0])) return false;
        if (!norm.empty()) norm += L' ';
        norm += static_cast<wchar_t>(towlower(static_cast<wint_t>(t[0])));
    }
    *out = norm;
    return true;
}

// 文件里的 seq 也要先归一化再比 —— "G  G" 与 "g g" 是同一个序列。
std::wstring CanonSeq(const std::wstring& seq) {
    std::wstring out;
    if (NormalizeSeq(seq, &out)) return out;
    return str::Lower(seq);
}

void OnCreate(EditCtx* c) {
    const Theme& t = *c->theme;
    const int x = 16, y = 22, w = kDlgW - 32;
    auto label = [&](const wchar_t* text, int px, int py, int pw, int ph) {
        HWND h = CreateWindowExW(0, L"Static", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                                 px, py, pw, ph, c->dlg, nullptr, nullptr, nullptr);
        win::ThemeControlWithFont(h, t.font, t.dark, L"Explorer");
        return h;
    };
    label(L"命令", x, y, 56, 20);
    label(c->command.c_str(), x + 60, y, w - 60, 20);
    label(L"序列（空格分隔，如 g g）", x, y + 40, w, 20);
    c->edSeq = CreateWindowExW(0, L"Edit", c->oldSeq.c_str(),
                               WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
                               x, y + 66, w, 24, c->dlg, reinterpret_cast<HMENU>(IDC_SEQ),
                               nullptr, nullptr);
    win::ThemeControlWithFont(c->edSeq, t.font, t.dark, L"CFD");

    const int by = kDlgH - 48;
    // 错误行在按钮上方：系统 MessageBox 是浅色的，深色对话框里一弹就很刺眼；
    // 写进自己的 Static 既不跳出主题，也不会抢走输入焦点。
    c->err = label(L"", x, by - 28, w, 22);
    auto button = [&](const wchar_t* text, int px, DWORD style, int id) {
        HWND h = CreateWindowExW(0, L"Button", text,
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | style,
                                 px, by, 76, 28, c->dlg, reinterpret_cast<HMENU>(id),
                                 nullptr, nullptr);
        win::ThemeControlWithFont(h, t.font, t.dark, L"Explorer");
    };
    button(L"确定", kDlgW - 176, BS_DEFPUSHBUTTON, IDC_OK);
    button(L"取消", kDlgW - 88, BS_PUSHBUTTON, IDC_CANCEL);
}

void OnOk(EditCtx* c) {
    const int len = GetWindowTextLengthW(c->edSeq);
    std::wstring raw(static_cast<size_t>(len > 0 ? len : 0), L'\0');
    if (len > 0) GetWindowTextW(c->edSeq, raw.data(), len + 1);
    std::wstring norm;
    const auto fail = [&](const std::wstring& msg) {
        if (c->err) SetWindowTextW(c->err, msg.c_str());
        MessageBeep(MB_ICONWARNING);
    };
    if (!NormalizeSeq(raw, &norm)) {
        fail(L"序列只能是空格分隔的单字符 token（字母 a-z / 数字 0-9），最多 8 段。");
        return;
    }
    // 同键已被别的命令占用？先到先得的状态机里后者永远按不出来 —— 拦。
    for (const SequenceBinding& s : c->router->Sequences()) {
        if (s.command == c->command) continue;
        const CommandDef* def = FindCommand(s.command);
        if (CanonSeq(s.seq) != norm) continue;
        const std::wstring who = def ? def->title : s.command;
        fail(L"序列「" + norm + L"」已被「" + who + L"」占用。");
        return;
    }
    if (c->err) SetWindowTextW(c->err, L"");
    c->result = norm;
    c->ok = true;
    c->done = true;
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

// 返回 true = 用户确认了一条新序列（结果在 *out）。取消 / 校验失败返回 false。
bool ShowSequenceDialog(HWND owner, InputRouter* router, const Theme& theme,
                        const std::wstring& command, const std::wstring& oldSeq,
                        std::wstring* out) {
    if (!win::RegisterClassOnce(id::kSequenceEditClass, DlgProc)) return false;
    HINSTANCE inst = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(owner, GWLP_HINSTANCE));
    EditCtx ctx;
    ctx.theme = &theme;
    ctx.router = router;
    ctx.command = command;
    ctx.oldSeq = oldSeq;

    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT,
                               id::kSequenceEditClass, L"编辑序列键",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                               0, 0, kDlgW, kDlgH, owner, nullptr, inst, &ctx);
    if (!dlg) return false;
    ApplyDarkTitleBar(dlg, theme.dark);
    ApplyBackdrop(dlg, CurrentBackdropKind(), theme.dark);  // 深色全客户区延伸；低版本静默降级
    RECT pr{}, dr{};
    GetWindowRect(owner, &pr);
    GetWindowRect(dlg, &dr);
    SetWindowPos(dlg, nullptr,
                 pr.left + (pr.right - pr.left - (dr.right - dr.left)) / 2,
                 pr.top + (pr.bottom - pr.top - (dr.bottom - dr.top)) / 2,
                 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(dlg, SW_SHOW);
    EnableWindow(owner, FALSE);

    modal::Scope modalScope;
    modal::Run([&ctx] { return ctx.done; }, [&](MSG& msg) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            SendMessageW(dlg, WM_COMMAND, IDC_CANCEL, 0);
            return true;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN &&
            msg.hwnd == ctx.edSeq) {
            SendMessageW(dlg, WM_COMMAND, IDC_OK, 0);
            return true;
        }
        return false;
    });
    DestroyWindow(dlg);
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    if (!ctx.ok) return false;
    *out = ctx.result;
    return true;
}

}  // namespace

void HotkeyManager::EditSequence(const Row& row) {
    std::wstring norm;
    if (!theme_ || !router_ || !hwnd_) return;
    if (!ShowSequenceDialog(hwnd_, router_, *theme_, row.src.command, row.src.key, &norm)) return;
    if (norm == row.src.key) {
        SetStatus(L"序列键没变");
        return;
    }
    const std::wstring oldSeq = row.src.key;
    if (!router_->SetSequence(row.src.command, norm)) {
        SetStatus(L"序列键保存失败：命令不存在或序列不合法", true);
        return;
    }
    PushUndo({L"sequence:" + row.src.command, oldSeq, norm, true, row.src.command});
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    if (router_->LastWriteFailed())
        SetStatus(L"序列键改动只在本次会话有效，重启会丢（写盘失败）", true);
    else
        SetStatus(L"序列键已改为「" + norm + L"」（写回 data/keymap.json，Ctrl+Z 可撤销）");
}

void HotkeyManager::ResetAllSequences() {
    if (!router_ || !hwnd_) return;
    // 与 ResetAll 同样的两步确认（共用 resetArmed_ / kTimerReset）：
    // 这个动作会丢弃用户自加的序列，不能一键就执行。
    if (!resetArmed_) {
        resetArmed_ = true;
        SetTimer(hwnd_, kTimerReset, 3000, nullptr);
        SetStatus(L"再点一次「还原全部序列」= 所有序列键回到出厂（3 秒后取消）", true);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    KillTimer(hwnd_, kTimerReset);
    resetArmed_ = false;
    router_->ResetAllSequences();
    const bool writeFailed = router_->LastWriteFailed();
    undo_.clear();   // 全量还原后旧撤销步已无意义
    redo_.clear();
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    SetStatus(writeFailed ? L"已还原全部序列，但写盘失败（改动只在本次会话有效）"
                          : L"已还原全部序列键",
              writeFailed);
}
