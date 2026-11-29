// 输入端总路由：改键写入（data/keymap.json 的唯一写入口）。
//
// 【为什么单独成文件】这段原来在 input_router.cpp 尾部。那个文件是"每次按键都会跑"
// 的热路径，而这里是"用户偶尔改一次键"的冷路径；而且它顶着 503 行的棘轮基线
// （上限 500），加一行就红。按职责搬出来，两边都清爽。
//
// 【一个 setting 一种写法】按 setting 写入是唯一精确口径 —— 一个 command 可以绑
// 多条 setting（FocusAddress×3、TabNext/TabPrev/… 各×2），按 command 匹配只会命中
// 第一条。GUI 必须走 SetKeyForSetting；按 command 的版本只留给 AI/命令面板。
#include "input_router.h"

#include <algorithm>

#include "str.h"

namespace {

// 落盘的公共段：把"这一批/这一次改过哪几条"交给 SaveKeymap（见 keymap.h 的 only）。
// 成功后清脏集 —— 紧接着的 Reload() 会重读文件，内存与文件此时必须视为一致；
// 失败则**保留**脏集，让下一次写回仍然只动这几条（重试不丢、也不多写）。
bool FlushKeymap(const std::wstring& path, const Keymap& km,
                 const std::vector<std::wstring>& dirty, bool allDirty,
                 const std::vector<std::wstring>& dirtySeq) {
    if (SaveKeymap(path, km, allDirty ? nullptr : &dirty,
                   dirtySeq.empty() ? nullptr : &dirtySeq))
        return true;
    LogDbg(L"[keymap] 写盘失败：%ls（改动只在本进程生效，重启会丢）", path.c_str());
    return false;
}

}  // namespace

// ---------------------------------------------------------------- 批次

// 【为什么要有批次】这三个写操作原来是"改一条 = Save() + Reload()"。
// Reload() 的代价不是写一个字段：它要重读 keymap.json、重建 281 条绑定、
// 重建序列状态机（seq_.Reset()）、隐藏序列提示（hint_.Hide()）。
// 于是"导入 20 条" = 20 次写盘 + 20 轮重建，而且中间每一轮都会把用户
// 正在输入的序列状态清掉 —— 那是可见的故障，不只是慢。
//
// 现在：BeginBatch() 之后的写入只改内存里的 keymap_，EndBatch() 才落盘 + 重建一次。
// 用 RAII（BatchScope）保证异常/早退也会 EndBatch —— 漏掉 EndBatch 的后果是
// "改了但没生效也没存"，那是最难查的一类。
void InputRouter::BeginBatch() { ++batchDepth_; }

void InputRouter::MarkDirty(const std::wstring& setting) {
    for (const auto& s : dirtySettings_)
        if (s == setting) return;
    dirtySettings_.push_back(setting);
}

void InputRouter::MarkSeqDirty(const std::wstring& command) {
    for (const auto& s : dirtySeqCommands_)
        if (s == command) return;
    dirtySeqCommands_.push_back(command);
}

void InputRouter::EndBatch() {
    if (batchDepth_ <= 0) return;
    --batchDepth_;
    if (batchDepth_ > 0) return;   // 还有外层批次没结束
    if (!batchDirty_) return;      // 这一批什么都没改，不必重建
    batchDirty_ = false;
    lastWriteFailed_ = !FlushKeymap(cfg_->KeymapPath(), keymap_, dirtySettings_, dirtyAll_,
                                    dirtySeqCommands_);
    if (!lastWriteFailed_) {
        dirtySettings_.clear();
        dirtySeqCommands_.clear();
        dirtyAll_ = false;
    }
    Reload();
}

bool InputRouter::CommitWrite() {
    // 批次内只标脏，批次外立即落盘 + 重建（保持单条改键的即时生效语义）。
    if (batchDepth_ > 0) {
        batchDirty_ = true;
        return true;   // 还没落盘，成没成由 EndBatch 报
    }
    // 写盘失败不吞掉：界面说"已绑定"、下次启动又变回去，是最难查的一类错。
    // 失败时保留脏集，下一次写回仍然只动这几条（重试不丢、也不多写）。
    lastWriteFailed_ = !FlushKeymap(cfg_->KeymapPath(), keymap_, dirtySettings_, dirtyAll_,
                                    dirtySeqCommands_);
    if (lastWriteFailed_) return false;
    dirtySettings_.clear();
    dirtySeqCommands_.clear();
    dirtyAll_ = false;
    Reload();
    return true;
}

// ---------------------------------------------------------------- 单条写入

bool InputRouter::SetKeyForSetting(const std::wstring& setting, const std::wstring& key) {
    // "清除" = 显式解绑（写哨兵）。不能把 key 写成空串：空串会回落
    // SystemKeyFor，用户看到的是"清不掉"。
    if (!SetKeyInKeymap(&keymap_, setting, key.empty() ? kHotkeyDisabled : key)) return false;
    MarkDirty(setting);
    return CommitWrite();
}

bool InputRouter::ResetKeyForSetting(const std::wstring& setting) {
    // 还原 = 写回 keymap.gen.h 里那条的出厂写法（可能是空键，也可能是具体组合）。
    // 不能写空串了事：出厂就是 Ctrl+W 的条目写成空会掉到系统原生键兜底上。
    if (!ResetKeyInKeymap(&keymap_, setting)) return false;
    MarkDirty(setting);
    return CommitWrite();
}

bool InputRouter::SetKeyForCommand(const std::wstring& command, const std::wstring& key) {
    for (const auto& r : rows_) {
        if (r.isSequence || !str::IEquals(r.command, command)) continue;
        return SetKeyForSetting(r.setting, key);   // 首个绑定：AI/命令面板口径
    }
    return false;
}

bool InputRouter::ResetKeyForCommand(const std::wstring& command) {
    for (const auto& r : rows_) {
        if (r.isSequence || !str::IEquals(r.command, command)) continue;
        return ResetKeyForSetting(r.setting);
    }
    return false;
}

void InputRouter::ResetDefaults() {
    // 全部 hotkeys 的 key 回到 keymap.gen.h 的出厂值；sequences 不动
    // （序列各自有"还原此项"，不与组合键的批量还原混在一起）。
    ResetAllKeysInKeymap(&keymap_);
    // 「还原全部」是唯一确实要重写每一条的路径 —— 语义就是"把文件里的键全换掉"，
    // 所以这里不按脏集写（nullptr），手改过的条目也该被还原。
    dirtyAll_ = true;
    // 全量还原必然有改动：批次内也要标脏，否则 EndBatch 会以为"什么都没改"
    // 而跳过重建，界面继续显示旧的键位。
    batchDirty_ = true;
    CommitWrite();
}

// ---------------------------------------------------------------- 序列键

bool InputRouter::SetSequence(const std::wstring& command, const std::wstring& seq) {
    if (!SetSequenceInKeymap(&keymap_, command, seq)) return false;
    MarkSeqDirty(command);
    return CommitWrite();
}

bool InputRouter::RemoveSequence(const std::wstring& command) {
    if (!RemoveSequenceInKeymap(&keymap_, command)) return false;
    MarkSeqDirty(command);
    return CommitWrite();
}

bool InputRouter::ResetSequence(const std::wstring& command) {
    if (!ResetSequenceInKeymap(&keymap_, command)) return false;
    MarkSeqDirty(command);
    return CommitWrite();
}

void InputRouter::ResetAllSequences() {
    // 先把"当前文件里出现过的 command"记下来：reset 之后内存只剩出厂序列，
    // 用户自加的那些不在里面，但文件里还有 —— 必须点名它们才会被移除。
    std::vector<std::wstring> touched;
    for (const auto& s : keymap_.sequences) touched.push_back(s.command);
    ResetAllSequencesInKeymap(&keymap_);
    for (const auto& s : keymap_.sequences)
        if (std::find(touched.begin(), touched.end(), s.command) == touched.end())
            touched.push_back(s.command);
    for (const auto& c : touched) MarkSeqDirty(c);
    batchDirty_ = true;   // 必然有改动
    CommitWrite();
}
