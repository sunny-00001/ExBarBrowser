#include "keymap.h"

#include "common.h"
#include "str.h"
#include "json.h"
#include "keymap.gen.h"
#include "text_file.h"

#include <algorithm>
#include <cwctype>

namespace {

// 默认表缓存：首次 DefaultKeymap() 时由生成头填满，之后只读。
// 放在 BuildDefault 之前——它引用这两个对象。
Keymap g_default;
bool g_defaultReady = false;

void BuildDefault() {
    if (g_defaultReady) return;
    for (const auto& d : keymap_gen::kHotkeys)
        g_default.hotkeys.push_back({d.setting, d.command, d.key});
    for (const auto& d : keymap_gen::kSeqs)
        g_default.sequences.push_back({d.seq, SplitSequence(d.seq), d.command});
    g_defaultReady = true;
}

// 声明"这个 setting 的系统默认键"，给 keymap.gen.h 里 key 为空的条目兜底。
// 这里**不放未实现命令的键**：原先有一行 {L"hotkeyBatchRename", L"F2"}，已删。
// 它现在是死数据（hotkeyBatchRename 的 key 是 Ctrl+Shift+R，非空就不查这张表），
// 但留着是个陷阱：只要 keymap 里那条 key 被清空 —— 用户自己的 keymap.json 就可能是
// 空 key，BuildRows/SystemKeyFor 还用它显示键名 —— F2 就会挂到这个未实现命令名下；
// 而 BuildBindings 的 hotkeys 循环跑在 kExtra 之前、add() 又是"先到先得"，等
// BatchRename 将来实现，F2 就会从 CmdRename 手里被抢走，重命名键静默失效。
const struct {
    const wchar_t* setting;
    const wchar_t* combo;
} kSysKeys[] = {
    {L"hotkeyCmdCopy", L"Ctrl+C"},          {L"hotkeyCmdCut", L"Ctrl+X"},
    {L"hotkeyCmdPaste", L"Ctrl+V"},         {L"hotkeyCmdDelete", L"Delete"},
    {L"hotkeyCmdUndo", L"Ctrl+Z"},          {L"hotkeyCmdRedo", L"Ctrl+Y"},
    {L"hotkeyCmdSelectAll", L"Ctrl+A"},
    {L"hotkeyCmdNewFolder", L"Ctrl+Shift+N"},{L"hotkeyNavBack", L"Alt+←"},
    {L"hotkeyNavForward", L"Alt+→"},        {L"hotkeyNavUp", L"Alt+↑"},
    {L"hotkeyNavRefresh", L"F5"},           {L"hotkeyTogglePreviewPane", L"Alt+P"},
    {L"hotkeyCopyPath", L"Ctrl+Shift+C"},
    {L"hotkeyTabNew", L"Ctrl+T"},           {L"hotkeyTabClose", L"Ctrl+W"},
    {L"hotkeyTabNext", L"Ctrl+Tab"},        {L"hotkeyTabPrev", L"Ctrl+Shift+Tab"},
    {L"hotkeyNewWindow", L"Ctrl+N"},        {L"hotkeyReopenClosedTab", L"Ctrl+Shift+T"},
};

}  // namespace

std::vector<std::wstring> SplitSequence(const std::wstring& seq) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : seq) {
        if (iswspace(c)) {
            if (!cur.empty()) {
                out.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(static_cast<wchar_t>(towlower(c)));
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

const Keymap& DefaultKeymap() {
    BuildDefault();
    return g_default;
}

std::wstring SystemKeyFor(const std::wstring& setting) {
    for (const auto& e : kSysKeys)
        if (str::IEquals(e.setting, setting.c_str())) return e.combo;
    return std::wstring();
}

std::wstring DefaultKeyFor(const std::wstring& setting) {
    for (const auto& d : keymap_gen::kHotkeys)
        if (setting == d.setting) return d.key;
    return std::wstring();
}

bool LoadKeymap(const std::wstring& path, Keymap* out) {
    if (!out) return false;
    *out = DefaultKeymap();

    std::wstring text;
    if (!tf::ReadText(path, &text)) return false;
    json::Value root;
    std::wstring err;
    if (!json::Parse(text, root, &err) || !root.IsObject()) {
        LogDbg(L"[keymap] 解析失败（%s）：%s", path.c_str(), err.c_str());
        return false;
    }

    Keymap km;
    if (const json::Value* hks = root.Find(L"hotkeys"); hks && hks->IsArray()) {
        for (const auto& v : hks->arr) {
            if (!v.IsObject()) continue;
            HotkeyBinding b;
            b.setting = v.GetStr(L"setting");
            b.command = v.GetStr(L"command");
            b.key = v.GetStr(L"key");
            if (!b.setting.empty() && !b.command.empty()) km.hotkeys.push_back(std::move(b));
        }
    }
    if (const json::Value* seqs = root.Find(L"sequences"); seqs && seqs->IsArray()) {
        for (const auto& v : seqs->arr) {
            if (!v.IsObject()) continue;
            SequenceBinding b;
            b.seq = v.GetStr(L"seq");
            b.command = v.GetStr(L"command");
            b.tokens = SplitSequence(b.seq);
            if (b.tokens.size() >= 1 && !b.command.empty()) km.sequences.push_back(std::move(b));
        }
    }
    if (km.hotkeys.empty() && km.sequences.empty()) return false;
    *out = std::move(km);
    return true;
}

namespace {

// 读原文件的 JSON 树（写回时用）。读不出返回 false —— 调用方应退回"整份重写"。
bool LoadRaw(const std::wstring& path, json::Value* root) {
    std::wstring text;
    if (!tf::ReadText(path, &text)) return false;
    std::wstring err;
    if (!json::Parse(text, *root, &err) || !root->IsObject()) return false;
    return true;
}

json::Value HotkeyObject(const HotkeyBinding& hk) {
    json::Value o = json::Value::MakeObject();
    o.Set(L"setting", json::Value::MakeStr(hk.setting));
    o.Set(L"command", json::Value::MakeStr(hk.command));
    o.Set(L"key", json::Value::MakeStr(hk.key));
    return o;
}

json::Value SequenceObject(const SequenceBinding& sq) {
    json::Value o = json::Value::MakeObject();
    o.Set(L"seq", json::Value::MakeStr(sq.seq));
    o.Set(L"command", json::Value::MakeStr(sq.command));
    return o;
}

}  // namespace

bool SaveKeymap(const std::wstring& path, const Keymap& km,
                const std::vector<std::wstring>* only,
                const std::vector<std::wstring>* onlySeqCommands) {
    // 只写这几条？—— 见 keymap.h 的说明（用户可能同时手改着这个文件）。
    auto wanted = [only](const std::wstring& setting) {
        if (!only) return true;
        for (const auto& s : *only)
            if (s == setting) return true;
        return false;
    };

    // 以**原文件**为基底：version 与将来可能新增的顶层键、以及用户手写的
    // 字段顺序都靠它保住。读不到原文件（首次写 / 文件坏了）就整份重建 ——
    // 此时内存里的 km 是 LoadKeymap 的兜底默认表，写出去等于"恢复出厂"，
    // 这正是"文件坏了 + 用户改了一次键"该有的结果。
    json::Value root;
    const bool haveRaw = LoadRaw(path, &root);

    // hotkeys：逐条按 setting 覆盖 key，其余字段与顺序以文件为准。
    // 以文件为准而不是以内存为准，是因为内存里的 HotkeyBinding 没有"用户额外
    // 写的字段"（比如有人给自己加了 note），整份重建会把它们抹掉。
    std::vector<json::Value> outHotkeys;
    outHotkeys.reserve(km.hotkeys.size());
    if (haveRaw) {
        if (const json::Value* rawHk = root.Find(L"hotkeys"); rawHk && rawHk->IsArray()) {
            for (const auto& item : rawHk->arr) {
                if (!item.IsObject()) continue;
                const std::wstring setting = item.GetStr(L"setting");
                // 内存里有同 setting 的条目 → 用内存的 key；没有 → 原样保留
                // （可能是本版本不认识的条目，不该丢）。
                const HotkeyBinding* found = nullptr;
                for (const auto& h : km.hotkeys)
                    if (h.setting == setting) { found = &h; break; }
                json::Value o = item;
                if (found && wanted(setting)) o.Set(L"key", json::Value::MakeStr(found->key));
                outHotkeys.push_back(std::move(o));
            }
        }
        // 内存里新增、文件里没有的条目（本版本新加的命令）追加到末尾。
        for (const auto& h : km.hotkeys) {
            if (!wanted(h.setting)) continue;
            bool inFile = false;
            for (const auto& item : outHotkeys)
                if (item.GetStr(L"setting") == h.setting) { inFile = true; break; }
            if (!inFile) outHotkeys.push_back(HotkeyObject(h));
        }
    } else {
        for (const auto& h : km.hotkeys) outHotkeys.push_back(HotkeyObject(h));
    }

    json::Value hkArr = json::Value::MakeArray();
    hkArr.arr = std::move(outHotkeys);
    root.Set(L"hotkeys", std::move(hkArr));

    // sequences：
    //   · onlySeqCommands 为空 → 原样保留文件里的整段（改组合键不碰序列）。
    //   · 非空 → 按 command 精确改写这几条：seq 用内存值，其余字段与顺序以
    //     文件为准；内存里已删除的 command 从文件里移除。
    // 上面 hotkeys 用 setting 定位，这里用 command —— 因为编辑序列时 seq 文本
    // 本身就是被改的东西，拿它当身份会"改完就找不到"。
    const json::Value* rawSeq = haveRaw ? root.Find(L"sequences") : nullptr;
    if (onlySeqCommands) {
        std::vector<json::Value> outSeq;
        if (rawSeq && rawSeq->IsArray()) {
            for (const auto& item : rawSeq->arr) {
                if (!item.IsObject()) continue;
                const std::wstring cmd = item.GetStr(L"command");
                const SequenceBinding* found = nullptr;
                for (const auto& s : km.sequences)
                    if (s.command == cmd) { found = &s; break; }
                const bool touched = std::find(onlySeqCommands->begin(),
                                               onlySeqCommands->end(), cmd) != onlySeqCommands->end();
                if (!found && touched) continue;   // 已删除
                json::Value o = item;
                if (found && touched) o.Set(L"seq", json::Value::MakeStr(found->seq));
                outSeq.push_back(std::move(o));
            }
        }
        for (const auto& s : km.sequences) {
            if (std::find(onlySeqCommands->begin(), onlySeqCommands->end(), s.command) ==
                onlySeqCommands->end()) continue;
            bool inFile = false;
            for (const auto& item : outSeq)
                if (item.GetStr(L"command") == s.command) { inFile = true; break; }
            if (!inFile) outSeq.push_back(SequenceObject(s));
        }
        json::Value sqArr = json::Value::MakeArray();
        sqArr.arr = std::move(outSeq);
        root.Set(L"sequences", std::move(sqArr));
    } else if (!rawSeq || !rawSeq->IsArray()) {
        json::Value sqArr = json::Value::MakeArray();
        for (const auto& s : km.sequences) sqArr.arr.push_back(SequenceObject(s));
        root.Set(L"sequences", std::move(sqArr));
    }

    if (!haveRaw) {
        // 整份重建时补 version：LoadKeymap 不读它，但 mod 与脚本认它。
        root.Set(L"version", json::Value::MakeInt(1));
    }

    // 不在这里 EnsureDir：data\ 由 Config::Load 一次性建好（它是所有落盘的父目录），
    // 键位写回只发生在用户改键时，那时目录必然已存在。
    return tf::WriteText(path, json::Stringify(root, 2));
}

bool SetKeyInKeymap(Keymap* km, const std::wstring& setting, const std::wstring& key) {
    if (!km) return false;
    for (auto& hk : km->hotkeys) {
        if (hk.setting != setting) continue;
        hk.key = key;
        return true;
    }
    return false;
}

bool ResetKeyInKeymap(Keymap* km, const std::wstring& setting) {
    if (!km) return false;
    // "还原默认" = 回到出厂时 keymap.json 里那条的写法（可能是空键，也可能是
    // 一个具体组合）。不能写成空串了事：出厂就是 Ctrl+W 的条目被写成空，
    // 它会掉到系统原生键兜底上，看起来像"还原成了另一个键"。
    for (const auto& d : keymap_gen::kHotkeys) {
        if (setting != d.setting) continue;
        return SetKeyInKeymap(km, setting, d.key);
    }
    return false;
}

void ResetAllKeysInKeymap(Keymap* km) {
    if (!km) return;
    for (auto& hk : km->hotkeys) {
        for (const auto& d : keymap_gen::kHotkeys) {
            if (hk.setting != d.setting) continue;
            hk.key = d.key;
            break;
        }
    }
}

// 序列行按 command 定位（见 keymap.h 的说明）。
bool SetSequenceInKeymap(Keymap* km, const std::wstring& command, const std::wstring& seq) {
    if (!km) return false;
    std::vector<std::wstring> tokens = SplitSequence(seq);
    if (tokens.empty() || command.empty()) return false;
    for (auto& s : km->sequences) {
        if (s.command != command) continue;
        s.seq = seq;
        s.tokens = std::move(tokens);
        return true;
    }
    // 出厂表里没有、用户想新增一条（例如给一个原本没有序列的命令绑序列）。
    km->sequences.push_back({seq, std::move(tokens), command});
    return true;
}

bool RemoveSequenceInKeymap(Keymap* km, const std::wstring& command) {
    if (!km) return false;
    for (auto it = km->sequences.begin(); it != km->sequences.end(); ++it) {
        if (it->command != command) continue;
        km->sequences.erase(it);
        return true;
    }
    return false;
}

bool ResetSequenceInKeymap(Keymap* km, const std::wstring& command) {
    if (!km) return false;
    const std::wstring def = DefaultSequenceFor(command);
    if (!def.empty()) return SetSequenceInKeymap(km, command, def);
    // 出厂就没有这条序列 → "还原" = 删掉用户加的。
    return RemoveSequenceInKeymap(km, command);
}

std::wstring DefaultSequenceFor(const std::wstring& command) {
    for (const auto& d : keymap_gen::kSeqs)
        if (command == d.command) return d.seq;
    return std::wstring();
}

void ResetAllSequencesInKeymap(Keymap* km) {
    if (!km) return;
    km->sequences.clear();
    for (const auto& d : keymap_gen::kSeqs)
        km->sequences.push_back({d.seq, SplitSequence(d.seq), d.command});
}
