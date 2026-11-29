// 自绘文件列表：列筛选（筛选桶匹配 / 下拉菜单 / 可见行裁剪）。
//
// 【为什么单独成文件】筛选与列头交互（命中 / 拖动 / 排序）是两件事：
// 前者只决定"哪些行进列表"，后者只决定"鼠标点哪一列哪一段"。
// 从 custom_file_list_header.cpp 拆出，既守住单文件 500 行棘轮，
// 也让"筛选口径"（扩展名 / 日期桶 / 大小桶）只有一处实现。
#include "custom_file_list.h"

#include "config.h"
#include "menu.h"
#include "prompt.h"
#include "str.h"

#include <cwctype>
#include <iterator>   // std::size
#include <set>
#include <vector>

namespace {

// 扩展名（含点，小写）；无扩展名返回空串。
std::wstring ExtOf(const std::wstring& name) {
    const size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 1 == name.size()) return std::wstring();
    std::wstring e = name.substr(dot);
    for (wchar_t& c : e) c = towlower(c);
    return e;
}

enum FilterAction {
    kFltAll = 1,
    // 名称列的"文本筛选…"：Ctrl+F 的**鼠标入口**。只有键盘入口时，焦点一旦不在
    // 自绘层（刚点过列头、刚切过标签）就没有任何可见线索能唤起它 —— 一个功能只有
    // 记得快捷键的人找得到，等于没接线。ID 取 2，与 kFltFirst 起的值段不相交。
    kFltNamePrompt = 2,
    // 「清除所有筛选」：多列同时筛过之后，逐列点开清除既慢又容易漏 —— 用户看到
    // 的是"列表少了一半行"，却要一列一列猜是哪一列在筛。这条一次清干净（含 Ctrl+F）。
    kFltClearAll = 3,
    kFltFirst = 100,
};

// 日期桶：按 24h 滚动窗口，避免"今天"按 UTC 零点算出来的跨日误会。
bool MatchDate(const FILETIME& ft, int bucket) {
    ULARGE_INTEGER modified{};
    modified.LowPart = ft.dwLowDateTime;
    modified.HighPart = ft.dwHighDateTime;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER n{};
    n.LowPart = now.dwLowDateTime;
    n.HighPart = now.dwHighDateTime;
    if (n.QuadPart < modified.QuadPart) return bucket == 0;
    const unsigned long long days = (n.QuadPart - modified.QuadPart) / 864000000000ULL;
    switch (bucket) {
        case 0: return days < 1;
        case 1: return days < 7;
        case 2: return days < 30;
        case 3: return days < 365;
        default: return days >= 365;
    }
}

// 状态列的取值是**闭集**（CloudState 七档），所以菜单写死一份，不从目录里现采。
// 与名称/类型列的区别：那两列的取值是开放数据（这个目录里有什么扩展名/类型），
// 只能采样；状态是枚举，写死才不会"筛过之后菜单只剩当前值"。
// 顺序即 CloudState 的语义顺序：先云后本地，最后无状态（普通文件）。
// 【必须与 CloudStateText 逐字一致】筛选是按文本比对的（filterText_），差一个字
// 这一档就永远筛不到 —— 所以这里不是"另一份文案"，是同一套文案的菜单形态。
const wchar_t* const kStatusNames[] = {L"仅在线", L"可用", L"始终保留", L"同步中",
                                       L"同步错误", L"已排除", L"无状态"};
constexpr int kStatusNameCount = static_cast<int>(std::size(kStatusNames));

bool MatchSize(const CustomFileListView::Item& it, int bucket) {
    switch (bucket) {
        case 0: return it.isFolder;
        // 文件夹现在有真实大小（后台递归算），但大小区间桶仍然只收文件：
        // "小于 1 MB" 如果连文件夹一起算，一个大目录里的小文件会被它自己所属的
        // 目录顶掉 —— 用户筛"小文件"是为了找零碎文件，不是找目录。
        case 1: return !it.isFolder && it.sizeValue == 0;
        case 2: return !it.isFolder && it.sizeValue < 1024ULL;
        case 3: return !it.isFolder && it.sizeValue < 1024ULL * 1024;
        case 4: return !it.isFolder && it.sizeValue < 1024ULL * 1024 * 1024;
        default: return !it.isFolder && it.sizeValue >= 1024ULL * 1024 * 1024;
    }
}

}  // namespace

bool CustomFileListView::ApplyFilterOne(const Item& it) const {
    // 全文筛选（Ctrl+F）：空格分词、AND 匹配 rawName（含扩展名），不区分大小写。
    // 与列筛选叠加：两者都通过才可见。空 pattern 直接放行，零额外开销。
    if (!nameFilter_.empty()) {
        std::wstring hay = it.rawName;
        for (wchar_t& ch : hay) ch = towlower(ch);
        size_t pos = 0;
        while (pos < nameFilter_.size()) {
            while (pos < nameFilter_.size() && nameFilter_[pos] == L' ') ++pos;
            if (pos >= nameFilter_.size()) break;
            const size_t end = nameFilter_.find(L' ', pos);
            std::wstring tok = nameFilter_.substr(
                pos, end == std::wstring::npos ? std::wstring::npos : end - pos);
            for (wchar_t& ch : tok) ch = towlower(ch);
            if (!tok.empty() && hay.find(tok) == std::wstring::npos) return false;
            if (end == std::wstring::npos) break;
            pos = end + 1;
        }
    }
    for (int c = 0; c < kColumnCount; ++c) {
        const int b = filterBucket_[c];
        if (b < 0) continue;
        switch (c) {
            case kName: {
                if (filterText_[c] == L"<文件夹>") {
                    if (!it.isFolder) return false;
                } else {
                    if (it.isFolder || ExtOf(it.rawName) != filterText_[c]) return false;
                }
                break;
            }
            case kType:
                if (StrCmpIW(it.type.c_str(), filterText_[c].c_str()) != 0) return false;
                break;
            case kDate:
                if (!MatchDate(it.modified, b)) return false;
                break;
            case kSize:
                if (!MatchSize(it, b)) return false;
                break;
            case kStatus: {
                // 用 EffectiveCloud 而不是 it.cloudState：列上画的是"属性位 + 同步引擎
                // 答案"，筛选必须按同一个值判，否则"同步中"这一档永远筛不到东西。
                // 无状态项（普通本地文件）也占一档：一列筛选里"没有云状态"本身就是
                // 用户会问的问题（"这个目录里哪些不是云文件"）。
                const wchar_t* t = CloudStateText(EffectiveCloud(it));
                const std::wstring cur = (t && *t) ? std::wstring(t) : std::wstring(L"无状态");
                if (cur != filterText_[c]) return false;
                break;
            }
            default:
                break;
        }
    }
    return true;
}

void CustomFileListView::ApplyFilter() {
    bool any = !nameFilter_.empty();
    for (int b : filterBucket_) any = any || b >= 0;
    if (!any) return;
    std::vector<Item> kept;
    kept.reserve(items_.size());
    for (auto& it : items_)
        if (ApplyFilterOne(it)) kept.push_back(std::move(it));
    items_ = std::move(kept);
}

void CustomFileListView::SetNameFilter(const std::wstring& text) {
    // 去首尾空白；纯空白 = 清除筛选。
    std::wstring t = text;
    const size_t b = t.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) {
        t.clear();
    } else {
        const size_t e = t.find_last_not_of(L" \t\r\n");
        t = t.substr(b, e - b + 1);
    }
    nameFilter_ = t;
    // 与列宽/排序同源：筛选状态写进同一份 customList 配置，重启后由 config_io 恢复。
    customlist::Prefs& p = Config::Get().mutableSettings().customListPrefs;
    p.nameFilter = nameFilter_;
    for (int i = 0; i < kColumnCount; ++i) {
        p.filterBucket[i] = filterBucket_[i];
        p.filterText[i] = filterText_[i];
    }
    (void)Config::Get().Save();
    // 从 allItems_ 重建视图并重裁剪；被筛掉的选中项同步清掉、回写 shell。
    ReloadAfterExternalChange();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::ClearAllFilters() {
    // 先清内存，再让 SetNameFilter 落盘重载 —— 它的落盘是把**成员**写回 prefs，
    // 顺序反了就会把旧筛选原样写回去（"点了清除，列表没变"）。
    filterBucket_.fill(-1);
    for (auto& t : filterText_) t.clear();
    SetNameFilter(std::wstring());
}

void CustomFileListView::PromptNameFilter() {
    std::wstring out;
    if (!PromptText(hwnd_, theme_, L"文本筛选",
                    L"匹配文件名（空格分隔多个词，全部需命中；留空清除）：",
                    nameFilter_, &out))
        return;
    SetNameFilter(out);
}

void CustomFileListView::ShowFilterMenu(int col, POINT screen) {
    ui::Menu menu;
    // 文案限定作用范围：以前叫"全部（清除筛选）"，实际只清本列 —— 用户以为清了
    // 全部，回到列表发现还是被别的列筛着，只能再逐列找一遍。
    // 名称列还要叠上 Ctrl+F 的文本筛选：那一个生效时本列 bucket 仍是 -1，
    // 只按 bucket 判勾会把"正在筛选"画成"没筛选"。
    const bool colClean = filterBucket_[col] < 0 && !(col == kName && !nameFilter_.empty());
    menu.AddChecked(L"全部（清除本列筛选）", colClean, kFltAll, ico::IconId::None);
    // 名称列的文本筛选入口（Ctrl+F 的等价项）：挂在菜单顶部，紧挨"清除本列"。
    // 有生效中的文本筛选时勾上，用户才知道"列表少了一半行"是因为它。
    if (col == kName) {
        menu.AddChecked(L"文本筛选…", !nameFilter_.empty(), kFltNamePrompt, ico::IconId::None);
    }
    {
        // 任何一列（或全文筛选）生效时才给这条，空闲时不留一条无效行。
        bool anyFilter = !nameFilter_.empty();
        for (int b : filterBucket_) anyFilter = anyFilter || b >= 0;
        if (anyFilter) menu.Add(L"清除所有筛选", kFltClearAll, ico::IconId::None);
    }
    menu.Separator();
    std::vector<std::wstring> values;
    const wchar_t* const kDateNames[] = {L"最近 1 天", L"最近 7 天", L"最近 30 天",
                                         L"最近 1 年", L"更早"};
    const wchar_t* const kSizeNames[] = {L"文件夹", L"空文件（0 字节）", L"小于 1 KB",
                                         L"小于 1 MB", L"小于 1 GB", L"1 GB 以上"};
    if (col == kDate || col == kSize) {
        menu.Separator();
        const int n = col == kDate ? 5 : 6;
        for (int i = 0; i < n; ++i)
            menu.AddChecked(col == kDate ? kDateNames[i] : kSizeNames[i],
                            filterBucket_[col] == i, kFltFirst + i, ico::IconId::None);
    } else if (col == kStatus) {
        menu.Separator();
        for (int i = 0; i < kStatusNameCount; ++i)
            menu.AddChecked(kStatusNames[i],
                            filterBucket_[col] >= 0 && filterText_[col] == kStatusNames[i],
                            kFltFirst + i, ico::IconId::None);
    } else {
        // 名称列列扩展名、类型列列 shell 类型名：都取自**未筛选全集 allItems_
        // 的实际出现值**，菜单不会列出一堆这个目录里根本筛不到的桶，也不会
        // 因为已经筛过而只剩当前值（那样就点不回被筛掉的项，筛选成单向）。
        // 扩展名从 rawName 取：显示名在「隐藏已知扩展名」下去掉了点号后缀。
        std::set<std::wstring> seen;
        if (col == kName) {
            bool hasFolder = false;
            for (const auto& it : allItems_) {
                if (it.isFolder) { hasFolder = true; continue; }
                const std::wstring e = ExtOf(it.rawName);
                if (!e.empty()) seen.insert(e);
            }
            if (hasFolder) values.push_back(L"<文件夹>");
        } else {
            for (const auto& it : allItems_) if (!it.type.empty()) seen.insert(it.type);
        }
        for (const auto& v : seen) {
            if (values.size() >= 40) break;  // 菜单太长反而不可扫
            values.push_back(v);
        }
        menu.Separator();
        for (size_t i = 0; i < values.size(); ++i)
            menu.AddChecked(values[i], filterBucket_[col] >= 0 && filterText_[col] == values[i],
                            kFltFirst + static_cast<int>(i), ico::IconId::None);
    }

    const int act = menu.Show(hwnd_, theme_, screen);
    if (act == kFltNamePrompt) {
        // 先弹输入框再走收尾：PromptNameFilter 内部会改 nameFilter_，随后
        // SetNameFilter 重算可见行并回写 shell 选中集（与 Ctrl+F 同一条路）。
        PromptNameFilter();
        return;
    }
    if (act == kFltClearAll) {
        ClearAllFilters();
        return;
    }
    if (act == kFltAll) {
        filterBucket_[col] = -1;
        filterText_[col].clear();
        // 名称列的"清除本列"必须连全文筛选一起清：Ctrl+F 的 pattern 也存在名称列
        // 这一档语义里，只清 bucket 会让用户点了"清除"却什么都没变。
        if (col == kName && !nameFilter_.empty()) {
            SetNameFilter(std::wstring());
            return;
        }
    } else if (act >= kFltFirst) {
        const int idx = act - kFltFirst;
        if (col == kDate || col == kSize) {
            filterBucket_[col] = idx;
            filterText_[col].clear();
        } else if (col == kStatus) {
            if (idx >= 0 && idx < kStatusNameCount) {
                filterBucket_[col] = 1;   // 1 = "按文本筛"，与名称/类型列同一口径
                filterText_[col] = kStatusNames[idx];
            }
        } else if (idx >= 0 && idx < static_cast<int>(values.size())) {
            filterBucket_[col] = 1;
            filterText_[col] = values[idx];
        }
    }
    // 筛选只改变本层可见行，但被筛掉的选中项**必须**同步清掉：留着"看不见却仍选中"
    // 的项，用户接着按 Delete 会删掉屏幕上看不到的文件（与 Ctrl+A 后筛选同一类危险）。
    // 走 ReloadAfterExternalChange 保留滚动位置，并让它 prune 选中 + 回写 shell，
    // 于是状态栏计数也跟着降下来，不会出现"列表 5 行、状态栏还说选了 12 个"。
    SetNameFilter(nameFilter_);
}
