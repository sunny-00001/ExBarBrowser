// 快捷键管理器：批量改键动作（清除 / 还原此项 / 还原全部）。
//
// 【为什么从 actions.cpp 拆出】这几个函数都是「收集 setting → 批量落盘 → 记账」，
// 与「点到哪儿调哪个动作」的分派逻辑不是一回事。混在一起时 actions.cpp
// 同时承担分派与事务两套职责，越过 500 行上限。
#include "hotkey_manager.h"

#include "chord.h"
#include "keymap.h"

void HotkeyManager::ClearSelected() {
    const std::vector<std::wstring> settings = TargetSettings();
    if (settings.empty()) {
        SetStatus(L"先在列表里选一条命令", true);
        return;
    }
    // 【为什么批量】Ctrl+A / Shift 连选不是装饰：多选后按清除，用户期待整批解绑。
    // 整批包在 BatchScope 里，只落盘 + 重建一次（逐条写会把正在输入的序列打断 20 次）。
    std::vector<UndoStep> steps;
    int seqSkipped = 0;
    int unboundSkipped = 0;
    int mouseChanged = 0;
    {
        InputRouter::BatchScope batch(*router_);
        for (const std::wstring& setting : settings) {
            const Row* row = FindRow(setting);
            if (!row) continue;
            if (row->sequence) {
                // 序列的"清除" = 从 keymap.json 的 sequences 里删掉这条。
                // 撤销栈记 command + 旧文本，回放走 SetSequence（见 ApplyUndoStep）。
                const std::wstring cmd = row->src.command;
                const std::wstring oldSeq = row->src.key;
                if (!router_->RemoveSequence(cmd)) { ++unboundSkipped; continue; }
                steps.push_back({L"sequence:" + cmd, oldSeq, std::wstring(), true, cmd});
                continue;
            }
            if (row->mouse) {
                // 鼠标表的"清除" = 删除这条规则（mouse.json 里删掉即禁用）。
                // 不进键盘撤销栈：ApplyUndoStep 只会 SetKeyForSetting，回放不了鼠标规则。
                if (row->src.mouseBuiltin) { ++seqSkipped; continue; }
                if (router_->RemoveMouseRule(row->src.mouseTarget, row->src.mouseButton,
                                             row->src.mouseTrigger, row->src.mouseMods))
                    ++mouseChanged;
                continue;
            }
            if (row->unbound) { ++unboundSkipped; continue; }
            const std::wstring oldKey = row->custom ? row->src.key : std::wstring();
            if (!router_->SetKeyForSetting(setting, std::wstring())) continue;
            steps.push_back({setting, oldKey, kHotkeyDisabled});
        }
    }
    for (const UndoStep& s : steps) PushUndo(s);
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    if (router_->LastWriteFailed()) {
        SetStatus(L"清除完成但写盘失败：改动只在本次会话有效，重启会丢", true);
    } else if (mouseChanged) {
        SetStatus(L"已删除 " + std::to_wstring(mouseChanged) + L" 条鼠标规则（从 mouse.json 移除）");
    } else if (steps.empty()) {
        SetStatus(seqSkipped ? L"没有可清除的序列（这条序列不存在）"
                             : (unboundSkipped ? L"选中的条目已经解绑了" : L"没有可清除的键位"), true);
    } else if (settings.size() == 1) {
        SetStatus(L"已解绑：" + steps[0].setting + L"（「还原」可恢复默认键，Ctrl+Z 可撤销）");
    } else {
        SetStatus(L"已解绑 " + std::to_wstring(steps.size()) + L" 条（Ctrl+Z 可撤销）");
    }
}

void HotkeyManager::ResetSelected() {
    const std::vector<std::wstring> settings = TargetSettings();
    if (settings.empty()) {
        SetStatus(L"先在列表里选一条命令", true);
        return;
    }
    std::vector<UndoStep> steps;
    int seqSkipped = 0;
    int defaultSkipped = 0;
    int mouseChanged = 0;
    {
        InputRouter::BatchScope batch(*router_);
        for (const std::wstring& setting : settings) {
            const Row* row = FindRow(setting);
            if (!row) continue;
            if (row->sequence) {
                // 序列的"还原" = 写回出厂序列（按 command 查 kSeqs）。
                const std::wstring cmd = row->src.command;
                const std::wstring oldSeq = row->src.key;
                const std::wstring defSeq = DefaultSequenceFor(cmd);
                if (defSeq.empty() || defSeq == oldSeq) { ++defaultSkipped; continue; }
                if (!router_->ResetSequence(cmd)) continue;
                steps.push_back({L"sequence:" + cmd, oldSeq, defSeq, true, cmd});
                continue;
            }
            if (row->mouse) {
                // 鼠标表的"还原此项" = 删掉用户加的规则，回到内置默认行为。
                // 内置规则本身没有文件条目可还原（ToolEnabled 已挡住）。
                if (row->src.mouseBuiltin) { ++defaultSkipped; continue; }
                if (router_->RemoveMouseRule(row->src.mouseTarget, row->src.mouseButton,
                                             row->src.mouseTrigger, row->src.mouseMods))
                    ++mouseChanged;
                continue;
            }
            // 本来就是默认值。跳过并计数，而不是让用户按了没反应、以为功能坏了。
            if (!row->custom && !row->unbound) { ++defaultSkipped; continue; }
            const std::wstring oldKey = row->custom ? row->src.key : kHotkeyDisabled;
            if (!router_->ResetKeyForSetting(setting)) continue;
            steps.push_back({setting, oldKey, std::wstring()});
        }
    }
    for (const UndoStep& s : steps) PushUndo(s);
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    // 还原也是"改动"：每个条目的撤销都要能回到还原之前那个自定义键/解绑态。
    if (router_->LastWriteFailed()) {
        SetStatus(L"还原完成但写盘失败：改动只在本次会话有效，重启会丢", true);
    } else if (mouseChanged) {
        SetStatus(L"已移除 " + std::to_wstring(mouseChanged) + L" 条鼠标规则，回到内置默认");
    } else if (steps.empty()) {
        SetStatus(seqSkipped ? L"这条序列没有出厂值可还原（它本来就是文件里加的）"
                             : (defaultSkipped ? L"选中的条目本来就是默认键位" : L"没有可还原的键位"), true);
    } else if (settings.size() == 1) {
        SetStatus(L"已还原默认：" + steps[0].setting + L"（Ctrl+Z 可撤销）");
    } else {
        SetStatus(L"已还原 " + std::to_wstring(steps.size()) + L" 条默认键位（Ctrl+Z 可撤销）");
    }
}

void HotkeyManager::ResetAll() {
    // 两步确认，不用 MessageBox：系统消息框在深色主题下是一块刺眼的浅色窗，
    // 而且它是**模态**的 —— 为了一次确认把整个面板卡住不值得。
    // 第一步把按钮文案改掉，3 秒内没有第二步就自动退回（OnTimer）。
    if (!resetArmed_) {
        resetArmed_ = true;
        SetTimer(hwnd_, kTimerReset, 3000, nullptr);
        SetStatus(L"再点一次「还原全部」= 所有组合键回到出厂键位（3 秒后取消）", true);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    KillTimer(hwnd_, kTimerReset);
    resetArmed_ = false;
    router_->ResetDefaults();
    const bool writeFailed = router_->LastWriteFailed();
    undo_.clear();   // 全量还原之后旧撤销步已无意义（它们指向的旧键位都没了）
    redo_.clear();
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    SetStatus(writeFailed ? L"已还原全部，但写盘失败（改动只在本次会话有效）"
                          : L"已还原全部默认键位",
              writeFailed);
}

