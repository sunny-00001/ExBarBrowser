// 键位表：读写 data/keymap.json —— **全部键位规则的唯一真相**。
//
// 【为什么用户改动也写这里，而不是另存一份覆盖表】以前 keymap.json 只当"出厂默认"，
// 用户在管理器里改的键写进 settings.json / state\tabs.json 的 hotkeys 段。于是同一个
// 问题（"Ctrl+W 现在绑给谁"）有两个答案：文件里写的和覆盖表里的。谁优先得看代码，
// 手改 keymap.json 常常"看起来没生效"，因为被覆盖表压着。现在只有一份：
// 改键 = 改写 keymap.json 里那条的 key 字段。删掉文件 = 恢复出厂默认。
//
// 配置文件缺失/损坏时退回 src/keymap.gen.h 的生成默认表（由 data/keymap.json 生成）。
//
// 字段口径与 mod 完全一致：
//   hotkeys[]   { setting, command, key }   key 为空 = 该命令没有默认组合键（用系统原生键）
//   sequences[] { seq, command }            seq 形如 "g g" / "x l a"
// key 写成 "-" = **显式解绑**（不是"没有键"，是不许回落系统原生键）。
#pragma once
#include <string>
#include <vector>

struct HotkeyBinding {
    std::wstring setting;  // 配置键，如 hotkeyNavBack（"改这一条"按它定位）
    std::wstring command;  // 命令名，与 commands.h 的 CommandDef::name 对齐
    std::wstring key;      // "Ctrl+Shift+T"；空 = 未绑定（回落系统原生键）；"-" = 显式解绑
};

struct SequenceBinding {
    std::wstring seq;                 // 原始文本 "g g"
    std::vector<std::wstring> tokens;  // {"g","g"}
    std::wstring command;
};

struct Keymap {
    std::vector<HotkeyBinding> hotkeys;
    std::vector<SequenceBinding> sequences;
};

// 读文件；失败返回 false 且 out 置为内置默认表
bool LoadKeymap(const std::wstring& path, Keymap* out);

// 写回文件。**只写 hotkeys 的 key 字段**：setting / command / 顺序、sequences、
// 以及顶层其它键（version 等）一律原样保留 —— 用户手写的注释性字段不该被吞掉，
// 顺序也不该被程序重排（手改过的人靠位置找条目）。
//
// 【为什么写回要读一遍原文件】内存里的 Keymap 只有解析后的三/两个字段，
// 直接 Stringify 它会丢掉 version、丢掉未识别的字段。所以先读原文，
// 只把 hotkeys[i].key 覆盖成新值，再整体写回。
//
// 返回 false = 写盘失败（只读目录、磁盘满）。调用方必须把失败说给用户听 ——
// "改了但没存进去"比"改不了"更糟。
//
// 【only 非空 = 只写这几条 setting 的 key】其余条目一律**保持文件里的原样**。
// 这是"文件也能被用户手改"的必然要求：程序开着时用户手改了两条，随后在管理器里
// 改第三条 —— 若把内存里 112 条全铺一遍，那两条手改会被启动时的旧值静默覆盖。
// 传 nullptr = 全写（「还原全部默认」那种确实要重写每一条的场景）。
//
// 【onlySeqCommands 非空 = 只写这几条 command 对应的序列】按 command 而不是按
// seq 文本定位：编辑序列时文本本身会变，拿旧文本当键就找不到新条目。传 nullptr
// 时 sequences 段原样保留（改组合键不该碰序列，也免得覆盖用户在文件外的手改）。
bool SaveKeymap(const std::wstring& path, const Keymap& km,
                const std::vector<std::wstring>* only = nullptr,
                const std::vector<std::wstring>* onlySeqCommands = nullptr);

// 在内存表里改一条组合键（按 setting 定位）。返回 false = 表里没有这个 setting。
//
// key 语义（与 keybinding::ResolveKey 同一套）：
//   · 正常组合键（"Ctrl+Shift+T"）→ 写进去
//   · 空串 → 删掉这条的 key（空 = 回落系统原生键 / 没有键）
//   · "-"  → 显式解绑哨兵
bool SetKeyInKeymap(Keymap* km, const std::wstring& setting, const std::wstring& key);

// 把某条 setting 的 key 写回**出厂值**（keymap.gen.h 里那条的 key）。
//
// 【为什么不是"清空"】出厂就是 Ctrl+W 的条目被清成空串会掉到系统原生键兜底上，
// 看起来像"还原成了另一个键"；而出厂本来就是空键的条目（靠系统原生键生效）清成
// 空串才是对的。两种都得跟出厂值逐字相同，所以只能按生成表回填，不能写死空串。
bool ResetKeyInKeymap(Keymap* km, const std::wstring& setting);

// 把所有 hotkeys 的 key 恢复成内置默认表（keymap.gen.h）的值，sequences 不动。
void ResetAllKeysInKeymap(Keymap* km);
const Keymap& DefaultKeymap();

// 序列键的增改删（按 command 定位，不是按 seq 文本 —— 文本会被改）。
// · SetSequenceInKeymap：改触发串，tokens 由 SplitSequence 重算；空串/无 token 拒绝。
// · RemoveSequenceInKeymap：删除该 command 的序列（= 禁用）。
// · ResetSequenceInKeymap：还原成出厂序列；出厂没有该 command 的序列则删除。
// 三者都只改内存；落盘由调用方用 SaveKeymap 的 onlySeqCommands 精确写回。
bool SetSequenceInKeymap(Keymap* km, const std::wstring& command, const std::wstring& seq);
bool RemoveSequenceInKeymap(Keymap* km, const std::wstring& command);
bool ResetSequenceInKeymap(Keymap* km, const std::wstring& command);

// 把所有序列恢复成出厂表（keymap.gen.h 的 kSeqs）：用户加的序列被丢弃、改过的被还原。
void ResetAllSequencesInKeymap(Keymap* km);

// 出厂序列文本（按 command 查，来自 keymap.gen.h 的 kSeqs）；没有则空串。
// "还原此项"要用它当撤销栈的 newKey —— 不能只记"还原"这个动作。
std::wstring DefaultSequenceFor(const std::wstring& command);

// mod 的系统原生键参考表（管理器里显示"实际生效键"，不写回配置）
std::wstring SystemKeyFor(const std::wstring& setting);

// 出厂默认键（keymap.gen.h 里那条的 key）。空 = 出厂就是空键（回落系统原生键），
// 找不到这个 setting 也返回空。
//
// 【谁需要它】快捷键管理器的"来源"列要分出"我改过"与"还是出厂值"。以前这个判断
// 靠"覆盖表里有没有这一项"，现在只有一份 keymap.json，只能拿当前值和出厂值比。
std::wstring DefaultKeyFor(const std::wstring& setting);

// 把 "g g" 切成 {"g","g"}；统一小写（字母）
std::vector<std::wstring> SplitSequence(const std::wstring& seq);
