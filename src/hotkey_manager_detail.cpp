// 快捷键管理器：右栏表单字段（命令 id / 范围 / 键位三个真 EDIT）。
//
// 【为什么单独一个文件】这三个字段的语义与「点哪一行、执行什么动作」无关：
// 它们只回答「选中行的数据怎么显示、键入怎么落盘」。留在 actions.cpp 里
// 会让那个文件同时管鼠标分派、键盘分派和表单提交，越过 500 行上限。
//
// 【内容归 EDIT，边框归绘制】SyncDetailEdits 只管把选中行的值写进控件；
// 标签、边框、说明文字由 draw.cpp 画。两边不各存一份文本，避免漂移。
#include "hotkey_manager.h"

#include "chord.h"
#include "keymap.h"
#include "menu.h"        // 菜单内容统一由 ui::Menu 组装（不在业务侧直接建 PopupRow）
#include "str.h"

void HotkeyManager::SyncDetailEdits() {
    if (!cmdEdit_ || !scopeEdit_ || !keyEdit_) return;
    const Row* row = Selected();
    if (!row) {
        SetWindowTextW(cmdEdit_, L"");
        SetWindowTextW(scopeEdit_, L"");
        SetWindowTextW(keyEdit_, L"");
        EnableWindow(scopeEdit_, FALSE);
        EnableWindow(keyEdit_, FALSE);
        ShowWindow(keyEdit_, SW_SHOW);
        pendingTypedKey_.clear();
        return;
    }
    SetWindowTextW(cmdEdit_, row->src.command.c_str());
    SetWindowTextW(scopeEdit_, row->src.scope.c_str());
    EnableWindow(scopeEdit_, TRUE);

    // 键位字段：序列/鼠标行不是 chord，显示只读摘要；捕获态把 EDIT 藏起来，
    // 让 PaintDetail 在 keyBox 上画"按下组合键…"的实时回显框。
    const bool chordRow = !row->sequence && !row->mouse;
    EnableWindow(keyEdit_, chordRow && !capturing_);
    ShowWindow(keyEdit_, capturing_ ? SW_HIDE : SW_SHOW);
    SetWindowTextW(keyEdit_, capturing_ ? L"" : row->keyText.c_str());
    pendingTypedKey_.clear();
}

void HotkeyManager::ApplyScopeFilter() {
    if (!scopeEdit_) return;
    const int len = GetWindowTextLengthW(scopeEdit_);
    if (len <= 0) { SetGroup(L"all"); return; }
    std::wstring text(static_cast<size_t>(len), L'\0');
    const int got = GetWindowTextW(scopeEdit_, text.data(), len + 1);
    text.resize(got > 0 ? static_cast<size_t>(got) : 0);
    text = str::Trim(text);
    if (text.empty()) { SetGroup(L"all"); return; }
    const std::wstring id = L"scope:" + text;
    bool exists = false;
    for (const Group& g : groups_) {
        if (g.id == id) { exists = true; break; }
    }
    if (!exists) {
        MessageBeep(MB_ICONWARNING);
        SetStatus(L"没有名为「" + text + L"」的范围分组", true);
        SyncDetailEdits();   // 还原成选中行的真实范围
        return;
    }
    SetGroup(id);
    SetStatus(L"已按范围筛选：" + text);
}

void HotkeyManager::CommitTypedKey() {
    const Row* row = Selected();
    if (!row || !keyEdit_) return;
    if (row->sequence || row->mouse) {
        SetStatus(L"这一行的键位请在编辑弹窗里修改", true);
        return;
    }
    const int len = GetWindowTextLengthW(keyEdit_);
    if (len <= 0) {
        SetStatus(L"先输入一个组合键，例如 Ctrl+Shift+K", true);
        return;
    }
    std::wstring text(static_cast<size_t>(len), L'\0');
    const int got = GetWindowTextW(keyEdit_, text.data(), len + 1);
    text.resize(got > 0 ? static_cast<size_t>(got) : 0);
    text = str::Trim(text);

    KeyChord c;
    if (!chord::Parse(text, &c) || !c.valid()) {
        MessageBeep(MB_ICONWARNING);
        SetStatus(L"无法识别这个键位：" + text + L"（格式如 Ctrl+Shift+K）", true);
        return;
    }
    const std::wstring key = chord::Format(c);   // 统一口径：与捕获路径写同样的文本
    if (chord::IsReserved(c)) {
        MessageBeep(MB_ICONWARNING);
        SetStatus(L"该组合被系统占用（" + key + L"），换一个", true);
        return;
    }

    // 冲突两步确认，判据与 capture.cpp 的 PeerOf 同口径：
    // "恰有一条是标签栏裸键"时可共存，不该拦。
    if (pendingTypedKey_ != key) {
        std::wstring peer;
        for (const Row& r : rows_) {
            if (r.src.setting == row->src.setting || r.sequence || r.unbound || r.mouse) continue;
            KeyChord other;
            if (!chord::Parse(r.src.key, &other)) continue;
            if (chord::Format(other) != key) continue;
            const bool otherTabBare = (other.mods == 0 && r.src.scope == L"标签栏");
            const bool selfTabBare = (c.mods == 0 && row->src.scope == L"标签栏");
            if (otherTabBare != selfTabBare) continue;
            peer = r.src.title;
            break;
        }
        if (!peer.empty()) {
            pendingTypedKey_ = key;
            MessageBeep(MB_ICONWARNING);
            SetStatus(L"该键已被「" + peer + L"」占用，再回车一次确认", true);
            return;
        }
    }
    pendingTypedKey_.clear();

    const std::wstring setting = row->src.setting;
    const std::wstring command = row->src.command;
    const std::wstring oldKey = row->unbound ? std::wstring(kHotkeyDisabled)
                                             : (row->custom ? row->src.key : std::wstring());
    if (!router_->SetKeyForSetting(setting, key)) {
        SetStatus(router_->LastWriteFailed() ? L"改键失败：写盘失败（改动只在本次会话有效）"
                                             : L"改键失败：命令不可绑键", true);
        return;
    }
    PushUndo({setting, oldKey, key});
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    SetStatus(L"已绑定：" + command + L" → " + key + L"（Ctrl+Z 可撤销）");
}

// ---------------------------------------------------------------- 命令定位
//
// 【为什么命令字段不是只读】它显示的是命令 id，但"看着一条、想跳到另一条"
// 是这张表的常见动作。做成可键入（回车按标题/id 定位）+ 右侧 ⌄ 弹列表，
// 比让用户回中栏翻 250 行更快。注意它**不改写命令本身**——只是移动选中项。

void HotkeyManager::CommitCommandJump() {
    if (!cmdEdit_) return;
    const int len = GetWindowTextLengthW(cmdEdit_);
    if (len <= 0) { SyncDetailEdits(); return; }
    std::wstring text(static_cast<size_t>(len), L'\0');
    const int got = GetWindowTextW(cmdEdit_, text.data(), len + 1);
    text.resize(got > 0 ? static_cast<size_t>(got) : 0);
    text = str::Trim(text);
    if (text.empty()) { SyncDetailEdits(); return; }

    const std::wstring want = str::Lower(text);
    int exact = -1;
    int partial = -1;
    for (int vi = 0; vi < static_cast<int>(view_.size()); ++vi) {
        const Row& r = rows_[static_cast<size_t>(view_[static_cast<size_t>(vi)])];
        const std::wstring title = str::Lower(r.src.title);
        const std::wstring cmd = str::Lower(r.src.command);
        if (title == want || cmd == want) { exact = vi; break; }
        if (partial < 0 && (title.find(want) != std::wstring::npos ||
                            cmd.find(want) != std::wstring::npos))
            partial = vi;
    }
    const int target = exact >= 0 ? exact : partial;
    if (target < 0) {
        MessageBeep(MB_ICONWARNING);
        SetStatus(L"没找到「" + text + L"」；点右侧 ⌄ 可从列表选", true);
        SyncDetailEdits();
        return;
    }
    SelectViewIndex(target);
    SetFocus(hwnd_);
    SetStatus(L"已定位到：" +
              rows_[static_cast<size_t>(view_[static_cast<size_t>(target)])].src.title);
}

void HotkeyManager::ShowCommandDropdown() {
    if (!hwnd_ || !theme_) return;
    if (view_.empty()) { SetStatus(L"当前没有可选的命令", true); return; }

    // 列表项就是当前视图（已按表/筛选/搜索收敛）——所见即所选，不另造一份命令表。
    ui::Menu menu;
    int currentRow = -1;
    for (int vi = 0; vi < static_cast<int>(view_.size()); ++vi) {
        const Row& r = rows_[static_cast<size_t>(view_[static_cast<size_t>(vi)])];
        const bool checked = (r.src.setting == selSetting_);
        const int row = menu.AddChecked(r.src.title, checked, vi, ico::IconId::None);
        // 右端键位走 Menu 的命令规格推导（与所有菜单同一份解析器），不手抄 keyText。
        if (!r.sequence && !r.mouse && !r.src.command.empty()) menu.Shortcut(row, r.src.command);
        if (checked) currentRow = row;
    }
    POINT pt{detail_.cmdBox.right, detail_.cmdBox.bottom};
    ClientToScreen(hwnd_, &pt);
    ui::MenuOptions opt;
    opt.minWidthPx = theme_->S(360);
    opt.maxRows = 20;
    opt.initialRow = currentRow;
    opt.scrollTo = true;
    const int picked = menu.Show(hwnd_, *theme_, pt, opt);
    if (picked < 0 || picked >= static_cast<int>(view_.size())) return;
    SelectViewIndex(picked);
    SetFocus(hwnd_);
}

