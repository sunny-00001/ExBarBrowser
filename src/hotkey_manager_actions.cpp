// 快捷键管理器：交互（点击 / 键盘 / 清除 / 还原）。
//
// 【一个动作只有一处实现】点击与键盘走同一个入口：点"编辑键位…"与按回车都调
// BeginCapture；点"清除"与按 Delete 都调 ClearSelected。各写一份的结局是
// "点得动、快捷键没反应"（或反过来），而那种缺陷没有任何检查会报。
//
// 【这一层只做分派】改键捕获的状态机在 hotkey_manager_capture.cpp，
// 右键菜单在 hotkey_manager_menu.cpp，撤销/剪贴板在 hotkey_manager_clip.cpp。
// 留在这里的是"点到哪儿 → 调哪个动作"的判定本身。
#include "hotkey_manager.h"

#include <algorithm>

#include "chord.h"
#include "keymap.h"
#include "str.h"

std::wstring HotkeyManager::HeldModsText() const {
    // 只读修饰键的**当前按住状态**用于回显。最终写下去的键仍由 chord::FromKey
    // 统一解析（AltGr 特判等规则在那一处），这里不另立一套。
    std::wstring s;
    if (GetKeyState(VK_CONTROL) & 0x8000) s += L"Ctrl+";
    if (GetKeyState(VK_SHIFT) & 0x8000) s += L"Shift+";
    if (GetKeyState(VK_MENU) & 0x8000) s += L"Alt+";
    return s;
}

void HotkeyManager::SetStatus(const std::wstring& msg, bool error) {
    status_ = msg;
    statusError_ = error;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------- 分派

void HotkeyManager::OnClick(int x, int y) {
    const POINT pt{x, y};

    // 速查卡是覆盖层：任何一次点击先把它收掉。放在工具栏判定之前，
    // 于是"点帮助按钮关卡、点别处也关卡"，不会出现卡还挂着却点了别的东西。
    if (helpVisible_) {
        helpVisible_ = false;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    // 【顺序很要紧】先判"点到哪"，再决定要不要取消捕获/录制。
    // 反过来写（先无条件 CancelCapture）会出现两个错：点「取消改键」会立刻
    // 重新进入捕获，点录制按钮会先停再开 —— 两处都是"按了没反应"的观感。

    // 0) 工具栏（通栏，最优先：它压在三栏之上）
    const int tool = HitTool(x, y);
    if (tool != kToolNone) {
        OnTool(tool);
        return;
    }

    // 0a) 录制按钮与搜索框（都在工具栏里，但不是"动作按钮"）。
    //
    // 搜索框的点击不能在这里吞掉：它必须落到那个真正的 EDIT 上，否则
    // 用户点搜索框不会出现插入光标。所以这里只处理录制按钮，搜索框放行。
    if (PtInRect(&recordBtn_, pt)) {
        ToggleRecording();
        return;
    }
    if (PtInRect(&searchField_, pt)) return;   // 交给 EDIT 自己处理

    // 0b) 表头：点列标题排序。表头不是"行"，所以在判行之前处理。
    const int sortCol = HitSortHeader(x, y);
    if (sortCol >= 0) {
        if (recording_) StopRecording();
        if (capturing_) CancelCapture();
        SetSort(static_cast<SortKey>(sortCol));
        return;
    }

    // 2) 右栏动作
    switch (HitDetail(x, y)) {
    case 1:
        if (capturing_) {
            CancelCapture();
        } else {
            BeginCapture();
        }
        return;
    case 2:
        if (capturing_) CancelCapture();
        ClearSelected();
        return;
    case 3:
        if (capturing_) CancelCapture();
        ResetSelected();
        return;
    case 4:
        if (capturing_) CancelCapture();
        // 第 4 颗按钮按表变化：鼠标表 = 新增规则；序列表 = 还原全部序列；
        // 组合键表 = 还原全部默认。以前序列表也落到 ResetAll（只重置组合键），
        // 是"在序列页点还原、结果组合键全变了"的跨表误伤。
        if (tableType_ == kTypeMouse) AddMouseRule();
        else if (tableType_ == kTypeSeq) ResetAllSequences();
        else ResetAll();
        return;
    case 5:
        // 命令字段右端的 ⌄：弹当前视图的命令列表（不是改写命令 id）。
        if (capturing_) CancelCapture();
        ShowCommandDropdown();
        return;
    default:
        break;
    }

    // 3) 左栏筛选项（表切换在工具栏的两颗开关上，见 OnTool）
    const int gi = HitGroup(x, y);
    if (gi >= 0 && gi < static_cast<int>(visibleGroups_.size())) {
        if (recording_) StopRecording();
        if (capturing_) CancelCapture();
        // gi 是绘制序号，搜索收敛后要用 visibleGroups_ 映射回真正的组。
        SetGroup(groups_[static_cast<size_t>(visibleGroups_[static_cast<size_t>(gi)])].id);
        return;
    }

    // 4) 行。点键位芯片 = 直接改这一行的键（与 VS Code 点 Keybinding 单元格同款），
    //    点行的别处只是选中。Ctrl/Shift 走多选。
    const int vi = HitRow(x, y);
    if (vi >= 0) {
        if (recording_) StopRecording();
        if (capturing_) CancelCapture();

        const std::wstring setting = rows_[static_cast<size_t>(view_[static_cast<size_t>(vi)])].src.setting;
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

        if (shift && anchorView_ >= 0) {
            // Shift 连选：从锚点到当前行整段加入多选（不清空已有的 ——
            // 那才是列表控件的常规语义；清空的话第二次 Shift 点击会丢掉第一段）。
            const int a = std::min(anchorView_, vi);
            const int b = std::max(anchorView_, vi);
            for (int k = a; k <= b && k < static_cast<int>(view_.size()); ++k) {
                const std::wstring s = rows_[static_cast<size_t>(view_[static_cast<size_t>(k)])].src.setting;
                if (!IsSelectedSetting(s)) multiSel_.push_back(s);
            }
            selSetting_ = setting;
            SelectViewIndex(vi);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        if (ctrl) {
            // Ctrl 点击 = 切换这一行的多选状态（不移动光标）。
            bool removed = false;
            for (size_t k = 0; k < multiSel_.size(); ++k) {
                if (multiSel_[k] == setting) {
                    multiSel_.erase(multiSel_.begin() + static_cast<long>(k));
                    removed = true;
                    break;
                }
            }
            if (!removed) multiSel_.push_back(setting);
            anchorView_ = vi;
            SelectViewIndex(vi);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }

        // 普通点击：清掉多选，回到单选。
        multiSel_.clear();
        SelectViewIndex(vi);
        const RowLayout& rl = rowLayout_[static_cast<size_t>(vi)];
        if (PtInRect(&rl.chip, pt)) {
            BeginCapture();
        } else if (!status_.empty()) {
            status_.clear();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return;
    }

    // 5) 空白处：只收掉瞬态，不清选择。
    if (recording_) StopRecording();
    if (capturing_) CancelCapture();
}

void HotkeyManager::OnDoubleClick(int x, int y) {
    const int vi = HitRow(x, y);
    if (vi < 0) return;
    SelectViewIndex(vi);
    BeginCapture();
}

// ---------------------------------------------------------------- 键盘

void HotkeyManager::OnKeyDown(UINT vk) {
    if (capturing_) {
        if (vk == VK_ESCAPE) {
            CancelCapture();
            return;
        }
        if (vk == VK_DELETE || vk == VK_BACK) {
            // 捕获态下按 Delete = 清空这一条（VS Code 同款），比"先 Esc 再点清除"快。
            CancelCapture();
            ClearSelected();
            return;
        }
        // Esc/修饰键之外，任何键都算一个完整组合键。
        const KeyChord c = chord::FromKey(vk);
        CommitCapture(c);
        return;
    }

    if (recording_) {
        if (vk == VK_ESCAPE) {
            StopRecording();
            return;
        }
        const KeyChord c = chord::FromKey(vk);
        if (!c.valid()) return;
        // 录到的组合键直接当搜索词：与手打 "ctrl+shift" 走同一条匹配路径，
        // 于是"按出来能筛到"与"打出来能筛到"不可能不一致。
        query_ = chord::Format(c);
        SyncSearchBox();
        Refilter();
        Layout();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    // F1 = 速查卡（放在捕获/录制之后：那两个状态下 F1 是要被捕获的键）。
    if (vk == VK_F1) {
        helpVisible_ = !helpVisible_;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    switch (vk) {
    case VK_UP:
        if (!view_.empty()) {
            const int vi = SelectedViewIndex();
            const int next = vi <= 0 ? 0 : vi - 1;
            if (!(GetKeyState(VK_SHIFT) & 0x8000)) multiSel_.clear();
            SelectViewIndex(next);
        }
        return;
    case VK_DOWN:
        if (!view_.empty()) {
            const int vi = SelectedViewIndex();
            const int next = vi < 0 ? 0 : std::min(static_cast<int>(view_.size()) - 1, vi + 1);
            if (!(GetKeyState(VK_SHIFT) & 0x8000)) multiSel_.clear();
            SelectViewIndex(next);
        }
        return;
    case VK_HOME:
        if (!view_.empty()) SelectViewIndex(0);
        return;
    case VK_END:
        if (!view_.empty()) SelectViewIndex(static_cast<int>(view_.size()) - 1);
        return;
    case VK_PRIOR:
        ScrollBy(120);
        return;
    case VK_NEXT:
        ScrollBy(-120);
        return;
    case VK_RETURN:
        BeginCapture();
        return;
    case VK_SPACE:
        // 空格 = 改键（VS Code 的 Enter 语义 + 资源管理器的"空格预览"位置，
        // 这里选改键：面板里空格没有别的用途，而改键是最常用的动作）。
        BeginCapture();
        return;
    case VK_DELETE:
        ClearSelected();
        return;
    case VK_F2:
        ResetSelected();
        return;
    case VK_F3:
    case 'F': {
        // Ctrl+F = 回到搜索框（浏览器/编辑器的通用手势）。
        if (vk == 'F' && !(GetKeyState(VK_CONTROL) & 0x8000)) break;
        if (searchEdit_) SetFocus(searchEdit_);
        return;
    }
    case 'A':
        // Ctrl+A = 全选可见行。
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            SelectAllVisible();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        break;
    case 'Z':
        // Ctrl+Z = 撤销；Ctrl+Shift+Z = 重做（与 VS Code / Photoshop 同手势）。
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            if (GetKeyState(VK_SHIFT) & 0x8000) RedoLast();
            else UndoLast();
            return;
        }
        break;
    case 'Y':
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            RedoLast();   // Ctrl+Y 是 Windows 上的重做，一并支持
            return;
        }
        break;
    case 'C':
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            CopySelectedIds();
            return;
        }
        break;
    case VK_ESCAPE:
        // 速查卡开着时 Esc 只关卡，不顺手关窗/清搜索。
        if (helpVisible_) {
            helpVisible_ = false;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        // Esc 的语义分三层：捕获中 → 取消捕获；有搜索词 → 清搜索；
        // 都没有 → 关窗。一层到底会让"想清搜索"变成"窗口没了"。
        if (!query_.empty()) {
            query_.clear();
            SyncSearchBox();
            Refilter();
            Layout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        if (!multiSel_.empty()) {
            ClearMultiSelection();
            return;
        }
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        return;
    default:
        break;
    }
}

void HotkeyManager::OnTool(int id) {
    // 【先把"为什么不能点"说清楚】禁用态的按钮以前点下去什么都不做 ——
    // 用户报的"点击后功能未响应"有一半就是这些灰按钮。现在禁用原因与
    // 启用判定同源（ToolDisabledReason），点一下就在状态栏给出可行动的话。
    const std::wstring reason = ToolDisabledReason(id);
    if (!reason.empty()) {
        MessageBeep(MB_ICONWARNING);
        SetStatus(reason, true);
        return;
    }
    switch (id) {
    case kToolTabChord: SetTableType(kTypeChord); return;
    case kToolTabSeq: SetTableType(kTypeSeq); return;
    case kToolTabMouse: SetTableType(kTypeMouse); return;
    case kToolEdit: BeginCapture(); return;
    case kToolClear: ClearSelected(); return;
    case kToolReset: ResetSelected(); return;
    case kToolUndo: UndoLast(); return;
    case kToolRedo: RedoLast(); return;
    case kToolCopyId: CopySelectedIds(); return;
    case kToolExport: ExportToClipboard(); return;
    case kToolImport: ImportFromClipboard(); return;
    case kToolExportFile: ExportToFile(); return;
    case kToolImportFile: ImportFromFile(); return;
    case kToolSelectAll:
        SelectAllVisible();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    case kToolClearSearch:
        query_.clear();
        SyncSearchBox();
        Refilter();
        Layout();
        SetStatus(L"已清空搜索词，显示全部");
        return;
    case kToolSort: {
        // 循环切到下一列；SetSort 自身只负责"设键 + 同步视图"，
        // 同列反向交给表头点击（那里才需要反向手势）。
        int k = static_cast<int>(sortKey_) + 1;
        if (k > kSortStatus) k = kSortTitle;
        SetSort(static_cast<SortKey>(k));
        static const wchar_t* const kNames[] = {L"命令", L"键位", L"范围", L"状态"};
        SetStatus(std::wstring(L"当前按「") + kNames[k] + L"」排序");
        return;
    }
    case kToolHelp:
        helpVisible_ = !helpVisible_;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    default: break;
    }
}

void HotkeyManager::OnTimer(UINT_PTR id) {
    if (id != kTimerReset) return;
    KillTimer(hwnd_, kTimerReset);
    // 两步确认的窗口期过了：按钮回到"还原此项默认"，避免它长时间停在一个
    // 危险的状态上（用户半小时后回来点一下，以为只是还原一项）。
    if (resetArmed_) {
        resetArmed_ = false;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}
