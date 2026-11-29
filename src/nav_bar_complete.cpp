// 导航栏地址框的可见补全列表：输入即实时过滤候选的非模态建议列表。
//
// 【为什么改成非模态】原来用 ui::Menu::Show（模态）按需弹出：每敲一个字符就弹
// 会抢走 EDIT 焦点、把后续按键吞进 type-ahead —— 用户看到"列表在跳、输入框不动"。
// Explorer / Opus 的建议列表是非模态的：编辑框始终是焦点，↓↑ 在编辑框里移动
// 选中行，Enter 提交，Esc 收起。现在由 EditProc 的 EN_CHANGE 驱动 UpdateSuggest
// 实时过滤，NavSuggest 负责显示（不抢焦点、主题色、等宽、带图标）。
//
// 候选来源：当前目录子目录 + 后退/前进历史 + 最近访问 + 命名空间静态候选。
#include "nav_bar.h"

#include "icon_resolve.h"   // ico::DisplayName / ico::Cached：历史项显示名/图标
#include "nav_bar_suggest.h"
#include "str.h"

void NavBar::BuildSuggestRows(const std::wstring& typed, std::vector<PopupRow>* rows,
                              std::vector<std::wstring>* picks) {
    rows->clear();
    picks->clear();
    std::vector<std::wstring> seen;
    auto add = [&](const std::wstring& label, const std::wstring& path, bool folder) {
        if (picks->size() >= 18) return;
        for (const auto& s : seen)
            if (str::IEquals(s, path)) return;
        PopupRow r;
        r.label = label;
        r.path = path;
        r.icon = ico::Cached(path, true);  // 与所有自绘菜单同一份进程级图标缓存
        r.folder = folder;
        rows->push_back(std::move(r));
        seen.push_back(path);
        picks->push_back(path);
    };

    const nav::CompleteSplit cut = nav::SplitForComplete(typed);
    if (!cut.completable) return;

    // 1) 当前目录（相对目录先展开）下前缀匹配的子文件夹 —— 最高价值候选。
    const std::wstring base = model_.path();
    const std::wstring dir =
        nav::ResolveRelative(base, cut.dir.empty() ? base : cut.dir);
    std::vector<std::pair<std::wstring, std::wstring>> kids;
    NavModel::ChildFolders(dir, kids);
    for (const auto& kv : kids)
        if (cut.prefix.empty() || str::IStartsWith(kv.first, cut.prefix))
            add(kv.first, kv.second, true);

    // 2) 后退/前进历史 + 最近访问中以前缀开头的整条路径。
    auto addHistory = [&](const std::vector<std::wstring>& list) {
        for (const auto& p : list)
            if (typed.empty() || str::IStartsWith(p, typed)) add(ico::DisplayName(p), p, false);
    };
    if (historyList_) {
        addHistory(historyList_(true));
        addHistory(historyList_(false));
    }
    if (recentList_) addHistory(recentList_());

    // 3) 命名空间静态候选（地址栏里这些是友好名，走 ParsingPath 才能导航）。
    struct Ns { const wchar_t* label; const wchar_t* path; };
    static const Ns kNs[] = {
        {L"此电脑", nav::kThisPc},
        {L"回收站", L"::{645FF040-5081-101B-9F08-00AA002F954E}"},
    };
    for (const auto& n : kNs)
        if (typed.empty() || str::IStartsWith(n.label, typed)) add(n.label, n.path, false);
}

void NavBar::UpdateSuggest() {
    if (suppressSuggest_ || !editing_ || !edit_ || !theme_) {
        NavSuggest::Hide();
        return;
    }
    const std::wstring typed = nav::FromUserText(AddressOfEdit());
    std::vector<PopupRow> rows;
    std::vector<std::wstring> picks;  // 与 rows 平行：选中后提交的解析串
    BuildSuggestRows(typed, &rows, &picks);
    if (rows.empty()) {
        NavSuggest::Hide();
        return;
    }
    POINT at{fieldRc_.left, fieldRc_.bottom};
    ClientToScreen(hwnd_, &at);
    // 用当前输入文本在 rows 里定位选中行（前缀最贴近的优先），让 ↓ 从合理位置开始。
    NavSuggest::Show(hwnd_, *theme_, at, fieldRc_.right - fieldRc_.left, rows,
                     [this](const std::wstring& path) { OnSuggestPick(path); });
}

void NavBar::OnSuggestPick(const std::wstring& path) {
    if (!edit_) return;
    // 点击建议列表项时，WS_EX_NOACTIVATE 理论上让 EDIT 保持焦点；但保险起见，
    // 即使 KILLFOCUS 先一步 EndEdit 了，也要临时恢复编辑态把选中项提交出去。
    if (!editing_) {
        editing_ = true;
        ShowWindow(edit_, SW_SHOW);
    }
    // 抑制 EN_CHANGE：填入文本 + 提交期间不要再触发建议列表刷新。
    suppressSuggest_ = true;
    SetWindowTextW(edit_, path.c_str());
    CommitEdit();
    suppressSuggest_ = false;
    NavSuggest::Hide();
}

void NavBar::ShowCompleteList() {
    // 兼容原来的 ↓ 入口：输入时列表已由 EN_CHANGE 打开，这里只保证它开着。
    UpdateSuggest();
}
