// 快捷键管理器：撤销/重做 与 剪贴板（复制 id / 导出 / 导入）。
//
// 【为什么从 actions.cpp 分出来】那个文件原本是"点击与键盘的动作"，加进撤销栈
// 与 JSON 导入导出之后长到 800 行（AGENTS.md §3 的上限是 500）。而这三件事
// 与"点击/按键"是两种语义：
//   · actions.cpp    —— 人的动作（点、按、改键、清除）
//   · 本文件          —— **数据的搬运**（撤销栈的推入/回放、剪贴板的序列化）
// 混在一起时，改一个"导出格式"要动那个每帧都在跑命中判定的翻译单元。
//
// 【撤销为什么必须存在】改键直接落盘（data/keymap.json）。一次误点就覆盖掉用户
// 用了半年的键位，而"还原此项默认"只对**改过**的行有效 —— 覆盖掉一个原本是
// 出厂的键之后，想回到"刚才那样"没有任何路径。撤销栈补的就是这条路。
#include "hotkey_manager.h"

#include "chord.h"
#include "clipboard.h"
#include "commands.h"
#include "json.h"
#include "key_binding.h"
#include "str.h"

// ---------------------------------------------------------------- 撤销 / 重做

void HotkeyManager::PushUndo(const UndoStep& step) {
    undo_.push_back(step);
    if (undo_.size() > kUndoLimit) undo_.erase(undo_.begin());
    // 新的改动让"重做"失效：重做栈记的是"被撤销的那些改动"，
    // 一旦往前走了一步，那条时间线就不存在了。
    redo_.clear();
}

void HotkeyManager::ApplyUndoStep(const UndoStep& step, bool forward) {
    // forward=true → 应用 newKey（重做）；false → 回到 oldKey（撤销）。
    // oldKey/newKey 为空 = 该侧"就是出厂值"，要还原而不是写成空串。
    const std::wstring& target = forward ? step.newKey : step.oldKey;
    if (step.sequence) {
        // 序列键按 command 回放：那侧没有序列 = 删掉，有 = 写回当时的 seq 文本。
        // 不能用 setting（"sequence:g g"）—— 编辑后文本就变了。
        if (target.empty()) router_->RemoveSequence(step.command);
        else router_->SetSequence(step.command, target);
        return;
    }
    // 按 setting 回放（不能按 command：一个 command 可能绑多条 setting，
    // 按 command 会把撤销写到另一条上）。setting 不存在时静默跳过 ——
    // 撤销栈里记的是本会话见过的 setting，正常情况下不会消失。
    if (target.empty()) {
        router_->ResetKeyForSetting(step.setting);           // 还原出厂键
    } else if (target == kHotkeyDisabled) {
        router_->SetKeyForSetting(step.setting, std::wstring());  // 空串 = 写解绑哨兵
    } else {
        router_->SetKeyForSetting(step.setting, target);
    }
}

void HotkeyManager::UndoLast() {
    if (undo_.empty()) {
        SetStatus(L"没有可撤销的改动", true);
        return;
    }
    const UndoStep step = undo_.back();
    undo_.pop_back();
    ApplyUndoStep(step, false);
    redo_.push_back(step);
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    SetStatus(L"已撤销：回到 " +
              (step.oldKey.empty() ? std::wstring(L"默认键位")
                                   : (step.oldKey == kHotkeyDisabled ? std::wstring(L"已解绑")
                                                                    : step.oldKey)));
}

void HotkeyManager::RedoLast() {
    if (redo_.empty()) {
        SetStatus(L"没有可重做的改动", true);
        return;
    }
    const UndoStep step = redo_.back();
    redo_.pop_back();
    ApplyUndoStep(step, true);
    undo_.push_back(step);
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    SetStatus(L"已重做：" +
              (step.newKey.empty() ? std::wstring(L"默认键位")
                                   : (step.newKey == kHotkeyDisabled ? std::wstring(L"已解绑")
                                                                     : step.newKey)));
}

// ---------------------------------------------------------------- 剪贴板

void HotkeyManager::CopySelectedIds() {
    const std::vector<std::wstring> settings = TargetSettings();
    if (settings.empty()) {
        SetStatus(L"先选一条命令", true);
        return;
    }
    std::wstring text;
    for (const std::wstring& s : settings) {
        for (const Row& r : rows_) {
            if (r.src.setting != s) continue;
            if (!text.empty()) text += L"\r\n";
            text += r.src.command;
            break;
        }
    }
    if (!SetClipboardText(hwnd_, text)) {
        SetStatus(L"复制失败：剪贴板被占用", true);
        return;
    }
    SetStatus(settings.size() == 1 ? (L"已复制命令 id：" + text)
                                   : (L"已复制 " + std::to_wstring(settings.size()) + L" 条命令 id"));
}

std::wstring HotkeyManager::BuildExportJsonText(int* count) {
    // 导出格式与 data/keymap.json 的 hotkeys 段同构：{"setting": "key", ...}。
    //
    // 【为什么不导出自定义格式】导入方（可能是另一台机器、也可能是 AI）
    // 只要认识 keymap.json 就够了。自定义格式会多一层"还得写个转换器"。
    json::Value root = json::Value::MakeObject();
    int n = 0;
    for (const Row& r : rows_) {
        if (!r.custom && !r.unbound) continue;
        // unbound 导出成哨兵 "-"，与文件里的存法一致 —— 否则导入后
        // "已解绑"会变成"没有键"，语义反了。
        root.Set(r.src.setting, json::Value::MakeStr(r.unbound ? kHotkeyDisabled : r.src.key));
        ++n;
    }
    if (count) *count = n;
    if (n == 0) return std::wstring();
    return json::Stringify(root, 2);
}

void HotkeyManager::ExportToClipboard() {
    int n = 0;
    const std::wstring text = BuildExportJsonText(&n);
    if (n == 0) {
        SetStatus(L"没有自定义键位可导出", true);
        return;
    }
    if (!SetClipboardText(hwnd_, text)) {
        SetStatus(L"导出失败：剪贴板被占用", true);
        return;
    }
    SetStatus(L"已导出 " + std::to_wstring(n) + L" 条自定义键位到剪贴板（JSON）");
}

void HotkeyManager::ApplyImportText(const std::wstring& text) {
    json::Value root;
    std::wstring err;
    if (!json::Parse(text, root, &err) || !root.IsObject()) {
        SetStatus(L"导入失败：内容不是 JSON 对象" +
                      (err.empty() ? std::wstring() : (L"（" + err + L"）")),
                  true);
        return;
    }
    // 逐条写。未知 setting 跳过并计数 —— 静默丢弃最糟：
    // 用户会以为"导进去了"，实际什么都没发生。
    //
    // 【整批包在 BatchScope 里】导入 20 条若逐条 Save + Reload，就是 20 次写盘
    // 加 20 轮"重读 keymap + 重建 281 条绑定 + 重置序列状态机"。最后那条尤其
    // 难受：中间每一轮都会清掉用户正在输入的序列。批次内只改内存，出作用域
    // 时统一落盘 + 重建一次。
    int applied = 0;
    int skipped = 0;
    {
        InputRouter::BatchScope batch(*router_);
        for (const auto& kv : root.obj) {
            if (!kv.second.IsString() || kv.second.str.empty()) {
                ++skipped;
                continue;
            }
            const Row* srcRow = nullptr;
            std::wstring oldKey;
            for (const Row& r : rows_) {
                if (r.src.setting != kv.first) continue;
                srcRow = &r;
                // 空 = 这一条本来就是出厂值（撤销时按"还原出厂"处理）。
                oldKey = r.unbound ? std::wstring(kHotkeyDisabled)
                                   : (r.custom ? r.src.key : std::wstring());
                break;
            }
            if (!srcRow) {
                ++skipped;
                continue;
            }
            // 与手工改键同一套校验：手工路径会拒保留键、未实现命令、带必填参数
            // 的命令（见 BeginCapture/CommitCapture），导入不能绕过这道门 ——
            // 否则一份 JSON 就能往 keymap.json 里塞进按不出来的哑键。
            const std::wstring& imported = kv.second.str;
            if (imported != kHotkeyDisabled) {
                KeyChord c;
                if (!chord::Parse(imported, &c) || chord::IsReserved(c)) {
                    ++skipped;
                    continue;
                }
                std::wstring name, arg;
                SplitCommandSpec(srcRow->src.command, &name, &arg);
                const CommandDef* def = FindCommand(name);
                if (!def || !def->implemented || keybinding::ActingWithoutArgs(*def, arg)) {
                    ++skipped;
                    continue;
                }
            }
            // 按 setting 写：导入文件里每条的 key 就是 setting，直接精确落位。
            const bool ok = router_->SetKeyForSetting(kv.first, imported);
            if (!ok) {
                ++skipped;
                continue;
            }
            PushUndo({kv.first, oldKey, kv.second.str});
            ++applied;
        }
    }   // BatchScope 析构 → 落盘 + Reload 一次
    RebuildRows();
    RebuildGroups();
    Refilter();
    Layout();
    if (router_->LastWriteFailed()) {
        SetStatus(L"导入完成但写盘失败：改动只在本次会话有效，重启会丢", true);
    } else if (applied == 0) {
        SetStatus(L"导入失败：没有一条能应用（未知 setting，或键位非法/被占用/命令不可绑）", true);
    } else if (skipped) {
        SetStatus(L"已导入 " + std::to_wstring(applied) + L" 条，跳过 " +
                  std::to_wstring(skipped) + L" 条（未知 setting 或键位不合法）");
    } else {
        SetStatus(L"已导入 " + std::to_wstring(applied) + L" 条键位");
    }
}

void HotkeyManager::ImportFromClipboard() {
    const std::wstring text = GetClipboardText(hwnd_);
    if (str::Trim(text).empty()) {
        SetStatus(L"剪贴板里没有文本可导入", true);
        return;
    }
    ApplyImportText(text);
}
