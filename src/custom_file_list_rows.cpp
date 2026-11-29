// 自绘文件列表：行模型（分组）。
//
// 【为什么单独一个 TU】行模型是"分组"这一件事的唯一实现，但它的消费者有五个：
// 绘制（paint）、命中（actions）、滚动（actions）、键盘（input）、折叠（columns
// 右键菜单 / 鼠标点分组头）。放进任何一处，其余四处就得反向依赖那处的私有细节；
// 而塞进 actions.cpp 会顶破 500 行棘轮。
//
// 【核心不变量】关分组时 rows_ 与 items_ 一一对应（第 i 行 = 第 i 项，无分组头）。
// 于是"没开分组"的所有既有行为逐字节不变 —— 这是这次改动敢动的唯一理由。
//
// 【出处】分组作为"另一套行序列"这个模型照 Files（files-community/Files）的
// BaseLayoutPage::UpdateCollectionViewSource：那边把 GroupedCollection 与扁平集合
// 当作两套 Source 换给列表，列表只渲染拿到的那串东西。见
// docs/CUSTOM-FILE-LIST-2026-11-29.md §18.3。
#include "custom_file_list.h"

#include "config.h"
#include "custom_file_list_grid.h"
#include "custom_file_list_tree.h"   // 行内展开：把展开出来的子项行接在项行后面

#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <unordered_map>

namespace {

// 本层偏好的唯一入口。columns.cpp 里有一份同形的 Prefs() —— 两边取的是同一个对象
// （Config 里的 customListPrefs）。这里必须换个名字：本文件后面有 `namespace
// customlist`，在那里面 `Prefs()` 会被解析成**类型**的构造（functional cast），
// 拿到的是临时对象，写进去的东西会当场丢掉（-Werror 之前先报"不能绑定到临时量"）。
customlist::Prefs& ListPrefs() { return Config::Get().mutableSettings().customListPrefs; }

// ---- 分组维度 ----
//
// 取值与 customlist::Prefs::group 一致：0 不分组 / 1 名称 / 2 修改日期 /
// 3 类型 / 4 大小 / 5 状态。前四档与 config.groupBy（0..3）同义。
enum GroupKey : int { kGroupNone = 0, kGroupName, kGroupDate, kGroupType, kGroupSize, kGroupStatus };

// 名称组：首字符。资源管理器中文环境下也是按首字分组，所以中日韩字符直接用首字，
// 不塞进"其它"—— 否则中文目录里所有文件挤进一个组，分组等于没做。
std::wstring NameGroupLabel(const std::wstring& rawName) {
    if (rawName.empty()) return L"其它";
    const wchar_t c = static_cast<wchar_t>(towupper(rawName[0]));
    if (iswalpha(c) || iswdigit(c) || c >= 0x2E80) return std::wstring(1, c);
    return L"其它";
}

// 日期组：今天 / 昨天 / 本周 / 本月 / 更早。
//
// 【返回档位而不是字符串】档位同时是**组序**（今天永远在最前）。组序不能靠
// "首次出现"——那要求 items_ 恰好按日期排好；用户按名称排序时首次出现的日期
// 是任意的，组序会变成乱序（实测：按名称排序 + 按日期分组，第一组是"本周"，
// 因为它名下的第一项恰好是本周的）。
const wchar_t* const kDateLabels[] = {L"今天", L"昨天", L"本周", L"本月", L"更早"};
constexpr int kDateCount = static_cast<int>(std::size(kDateLabels));

// 一天的 100ns 计数。日期分组的分桶、日序号换算都用它。
constexpr long long kTicksPerDay = 10000000LL * 60 * 60 * 24;

// SYSTEMTIME → 本地日序号。**只拆字段，不做时区转换** —— 传进来的必须是已经
// 转成本地时间的 SYSTEMTIME（`GetLocalTime` 的产物，或 `SystemTimeToTzSpecificLocalTime`
// 的产物）。跨时区比较 FILETIME 会把"昨晚 23:00"算成今天，分组就错位了。
long long DayNoOfSystemTime(const SYSTEMTIME& t) {
    FILETIME f{};
    if (!SystemTimeToFileTime(&t, &f)) return 0;
    ULARGE_INTEGER u{};
    u.LowPart = f.dwLowDateTime;
    u.HighPart = f.dwHighDateTime;
    return static_cast<long long>(u.QuadPart / kTicksPerDay);
}

// 【为什么用"本地日期"而不是直接比 FILETIME】FileTimeToSystemTime 只拆字段、
// **不做时区转换**（见 custom_file_list_load.cpp 的同一条教训）。跨时区比较
// FILETIME 会把"昨晚 23:00"算成今天，用户看到的就是分组错位。
int DateGroupRank(const FILETIME& ft) {
    SYSTEMTIME utc{};
    SYSTEMTIME local{};
    if (!FileTimeToSystemTime(&ft, &utc) ||
        !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
        return kDateCount - 1;

    SYSTEMTIME now{};
    GetLocalTime(&now);

    // 把两个时间折算成"本地日序号"再比，跨月/跨年/闰年都不用特判。
    const long long d = DayNoOfSystemTime(local);
    const long long today = DayNoOfSystemTime(now);
    const long long diff = today - d;   // 0 = 今天，1 = 昨天
    if (diff <= 0) return 0;
    if (diff == 1) return 1;
    if (diff < 7) return 2;
    if (local.wYear == now.wYear && local.wMonth == now.wMonth) return 3;
    return 4;
}

// ---- 日期档位批量版：把「每项三次时区 API」降到「每个不同 UTC 日两次」 ----
//
// 【为什么需要】SystemTimeToTzSpecificLocalTime 单次约 670 ns，30 万项 = 20 万次
// 调用 ≈ 200 ms；实测在机器有负载时会劣化到秒级（三次重复测量：276.8 / 1559.6 /
// 2975.4 ms）。而一个目录里不同的 UTC 日通常只有几百到几千个 —— 逐项转换等于把
// 同一天的答案重复算了几万遍。批量版同语料实测 9.7 / 11.9 / 158.2 ms。
//
// 【为什么结果一定相同】对每个 UTC 日取「日初」与「日末」两个瞬时，各自求
// 「本地 - UTC」偏移：
//   · 两个偏移相等 ⇒ 该日所有瞬时共用同一偏移，本地日号 = (utc + offset) / 一天，
//     纯算术，逐项转换必然得到同一结果；
//   · 两个偏移不等（跨夏令时切换那一天）⇒ 该日整日回落到逐项 DateGroupRank。
// 所以分桶只改变「算多少次」，不改变「算出来是什么」。30 万条随机语料 + 每月边界值
// 对拍，逐项版与批量版 0 处不一致（tmp_probe/probe_dategroup.cpp）。
//
// 【必须把瞬时量化到整毫秒】FileTimeToSystemTime 把亚毫秒截断进 wMilliseconds，
// 往返 SystemTimeToFileTime 会丢掉 ≤9999 ticks。不量化的话「日初偏移」与「日末
// 偏移」天然差 9999，两边永远不相等 ⇒ 分桶全废、每项都回落（实测 300072/300072）。
bool OffsetAtUtc(long long utcTicks, long long* out) {
    utcTicks = (utcTicks / 10000) * 10000;   // 量化到整毫秒，见上
    ULARGE_INTEGER u{};
    u.QuadPart = static_cast<ULONGLONG>(utcTicks);
    FILETIME f{};
    f.dwLowDateTime = u.LowPart;
    f.dwHighDateTime = u.HighPart;
    SYSTEMTIME utc{};
    SYSTEMTIME local{};
    if (!FileTimeToSystemTime(&f, &utc)) return false;
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return false;
    FILETIME lf{};
    if (!SystemTimeToFileTime(&local, &lf)) return false;
    ULARGE_INTEGER lu{};
    lu.LowPart = lf.dwLowDateTime;
    lu.HighPart = lf.dwHighDateTime;
    *out = static_cast<long long>(lu.QuadPart) - utcTicks;
    return true;
}

// 本地日号 → 该日的年月（拿日初的 FILETIME 拆字段，不做时区转换）。
bool LocalDayYearMonth(long long localDay, WORD* y, WORD* m) {
    ULARGE_INTEGER u{};
    u.QuadPart = static_cast<ULONGLONG>(localDay * kTicksPerDay);
    FILETIME f{};
    f.dwLowDateTime = u.LowPart;
    f.dwHighDateTime = u.HighPart;
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&f, &st)) return false;
    *y = st.wYear;
    *m = st.wMonth;
    return true;
}

// 一次算完整张表的日期档位（0 今天 / 1 昨天 / 2 本周 / 3 本月 / 4 更早）。
std::vector<int> DateGroupRanksBatch(const std::vector<CustomFileListView::Item>& items) {
    std::vector<int> out(items.size(), kDateCount - 1);
    if (items.empty()) return out;

    SYSTEMTIME now{};
    GetLocalTime(&now);
    const long long today = DayNoOfSystemTime(now);

    struct Bucket {
        bool usable = false;   // 该 UTC 日的偏移是否恒定
        long long offset = 0;
    };
    std::unordered_map<long long, Bucket> buckets;   // 键是 UTC 日号
    buckets.reserve(64);
    std::unordered_map<long long, unsigned> ym;      // 本地日号 → (年<<8 | 月)，0 未算 / 1 算不出

    for (size_t i = 0; i < items.size(); ++i) {
        const FILETIME& ft = items[i].modified;
        ULARGE_INTEGER u{};
        u.LowPart = ft.dwLowDateTime;
        u.HighPart = ft.dwHighDateTime;
        const long long ticks = static_cast<long long>(u.QuadPart);
        const long long utcDay = ticks / kTicksPerDay;

        auto bit = buckets.find(utcDay);
        if (bit == buckets.end()) {
            Bucket b;
            long long a = 0;
            long long c = 0;
            if (OffsetAtUtc(utcDay * kTicksPerDay, &a) &&
                OffsetAtUtc(utcDay * kTicksPerDay + kTicksPerDay - 1, &c) && a == c) {
                b.usable = true;
                b.offset = a;
            }
            bit = buckets.emplace(utcDay, b).first;
        }
        if (!bit->second.usable) {
            out[i] = DateGroupRank(ft);   // 跨夏令时那一天：逐项
            continue;
        }

        const long long localDay = (ticks + bit->second.offset) / kTicksPerDay;
        const long long diff = today - localDay;
        if (diff <= 0) { out[i] = 0; continue; }
        if (diff == 1) { out[i] = 1; continue; }
        if (diff < 7) { out[i] = 2; continue; }

        auto yit = ym.find(localDay);
        if (yit == ym.end()) {
            WORD y = 0;
            WORD m = 0;
            const bool ok = LocalDayYearMonth(localDay, &y, &m);
            yit = ym.emplace(localDay, ok ? (static_cast<unsigned>(y) << 8 | m) : 1u).first;
        }
        if (yit->second <= 1u) {
            out[i] = DateGroupRank(ft);
            continue;
        }
        const WORD y = static_cast<WORD>(yit->second >> 8);
        const WORD m = static_cast<WORD>(yit->second & 0xFF);
        out[i] = (y == now.wYear && m == now.wMonth) ? 3 : 4;
    }
    return out;
}

// 大小组：资源管理器的桶边界（0 / 16KB / 1MB / 16MB / 128MB）。
// 文件夹没有"大小"语义，单独一组 —— 塞进"0 字节"组会让用户以为文件夹是空的。
// 顺序即档位：文件夹 → 未计算 → 0 → 递增。同 DateGroupRank，档位同时当组序。
const wchar_t* const kSizeLabels[] = {L"文件夹",    L"未计算",   L"0 字节",      L"1–16 KB",
                                      L"16 KB–1 MB", L"1–16 MB", L"16–128 MB", L"大于 128 MB"};

int SizeGroupRank(const CustomFileListView::Item& it) {
    if (it.isFolder) return 0;
    if (it.sizeState == CustomFileListView::SizeState::Unknown) return 1;
    const ULONGLONG v = it.sizeValue;
    if (v == 0) return 2;
    if (v < 16ULL * 1024) return 3;
    if (v < 1024ULL * 1024) return 4;
    if (v < 16ULL * 1024 * 1024) return 5;
    if (v < 128ULL * 1024 * 1024) return 6;
    return 7;
}

// 分组维度当前取值。**读 Prefs 而不是 config**：Prefs 是本层自己的档位（多两档、
// 档序也不同），config.groupBy 只是跨实现的公共口径，两者由 GroupKeyFromConfig /
// ConfigGroupByFromKey 显式互转 —— 直接读 config 会把"按类型分组"变成"按名称分组"。
int GroupKeyOf(const customlist::Prefs& p) {
    if (p.group < 0 || p.group > kGroupStatus) return kGroupNone;
    return p.group;
}

// 一项属于哪一组：标签 + 组序权重（rank）。
// 是自由函数而不是成员：它只依赖"分组键 + 项"，不碰窗口、滚动、选中 ——
// 挂在类上会让人以为改分组要动视图状态。
std::wstring LabelForItem(int key, const CustomFileListView::Item& it, int* rank) {
    *rank = 0;   // 名称/类型没有天然档位：同 rank，组序退化成按标签自然排序
    switch (key) {
        case kGroupName:   return NameGroupLabel(it.rawName);
        case kGroupDate:   *rank = DateGroupRank(it.modified); return kDateLabels[*rank];
        case kGroupType:   return it.type.empty() ? L"未指定" : it.type;
        case kGroupSize:   *rank = SizeGroupRank(it); return kSizeLabels[*rank];
        // 分组头用**短**文案：长文案是给 tooltip 的整句（"仅在线（内容在云端，
        // 打开时才下载）"），当组标题会把一行撑满还看不出是分组。无状态的项归一组，
        // 标签照实写"无状态"（空串会让分组头只剩项数）。
        case kGroupStatus: {
            *rank = static_cast<int>(it.cloudState);
            const wchar_t* t = CustomFileListView::CloudStateText(it.cloudState);
            return (t && *t) ? std::wstring(t) : std::wstring(L"无状态");
        }
        default:           return std::wstring();
    }
}

// 分组维度对应的列（-1 = 没有对应列）。只用于"降序时组序也降"这一条判断。
int ColForGroupKey(int key) {
    switch (key) {
        case kGroupName:   return CustomFileListView::kName;
        case kGroupDate:   return CustomFileListView::kDate;
        case kGroupType:   return CustomFileListView::kType;
        case kGroupSize:   return CustomFileListView::kSize;
        case kGroupStatus: return CustomFileListView::kStatus;
        default:           return -1;
    }
}

}  // namespace

namespace customlist {

// 档位互转的**唯一一份**（映射表见 custom_file_list_rows.h 的说明）。
// switch 而不是算术：两边的档序毫无规律，写成 `groupBy + 1` 这类式子
// 下一个人根本看不出对不对，也改不动。
int GroupKeyFromConfig(int groupBy) {
    switch (groupBy) {
        case 1: return 3;   // 类型
        case 2: return 2;   // 修改日期
        case 3: return 4;   // 大小
        default: return 0;  // 0 无 / 越界
    }
}

int ConfigGroupByFromKey(int key) {
    switch (key) {
        case 3: return 1;   // 类型
        case 2: return 2;   // 修改日期
        case 4: return 3;   // 大小
        default: return 0;  // 不分组 / 名称 / 状态：shell 没有对应档
    }
}

// 上一次读/写的 config.groupBy。-1 = 还没同步过。
// 进程级而非成员：config 与 customListPrefs 都全局唯一，两个窗格共用同一对值，
// 没有 per-window 语义（理由见 custom_file_list_rows.h）。
static int g_cfgGroupSeen = -1;

bool SyncGroupFromConfig() {
    const int cfgBy = Config::Get().s().groupBy;
    if (cfgBy == g_cfgGroupSeen) return false;   // 没变：每 120ms 一拍，绝大多数是这一支
    // 启动后第一拍：Prefs.group 刚从 customList.group 读出来，而 groupBy 是同一份
    // 配置文件里的另一个字段。cfgBy=0 有两种含义 —— "用户选了不分组"和"上次选的
    // 名称/状态档没有 shell 对应值、被 PublishGroupToConfig 写成了 0"。后者拿它去
    // 覆盖 Prefs 就会把档位抹掉（重启一次分组就没了）。所以首次对齐只认明确档。
    const bool firstSync = g_cfgGroupSeen < 0;
    g_cfgGroupSeen = cfgBy;
    const int key = GroupKeyFromConfig(cfgBy);
    if (firstSync && key == kGroupNone) return false;
    customlist::Prefs& p = ListPrefs();
    if (p.group == key) return false;
    p.group = key;
    // 换维度后旧的折叠标签没有意义（"文件夹"在新维度里可能根本不存在，
    // 而"今天"这种标签又会意外命中），清掉比留着更不容易骗人。
    p.collapsedGroups.clear();
    (void)Config::Get().Save();
    return true;
}

void PublishGroupToConfig(int key) {
    Settings& s = Config::Get().mutableSettings();
    const int cfgBy = ConfigGroupByFromKey(key);
    s.groupBy = cfgBy;
    g_cfgGroupSeen = cfgBy;   // 记下写出的值，否则下一拍会把它读回来当成外部改动
    (void)Config::Get().Save();
}

}  // namespace customlist

void CustomFileListView::RebuildRows() {
    rows_.clear();
    groups_.clear();
    // 行内展开的节点池是派生数据：每次重建都从头生成（理由见 custom_file_list_tree.h）。
    customlist::TreeBeginBuild(this);

    // 非详细信息档：一个物理行放 perRow 个项，rows_ 每行只记该行首项。
    // 分组在这些档下不渲染（与资源管理器图标视图一致）；RowCount()/滚动算术
    // 因此完全不用改 —— 它仍然只是 rows_.size()。
    if (viewMode_ != 5) {
        const auto g = customlist::LayoutForMode(viewMode_, theme_.dpi, ContentWidth());
        rows_.reserve(customlist::GridRowCount(g, static_cast<int>(items_.size())));
        for (int i = 0; i < static_cast<int>(items_.size()); i += g.perRow) {
            customlist::Row r;
            r.kind = customlist::Row::Kind::Item;
            r.itemIndex = i;
            rows_.push_back(r);
        }
        return;
    }

    const int key = GroupKeyOf(ListPrefs());
    if (key == kGroupNone) {
        // 【不变量】不分组 = 一一对应。这里不插任何头，行号即项号，
        // 所有走 RowCount() 的算术与改造前完全等价。
        rows_.reserve(items_.size());
        for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
            customlist::Row r;
            r.kind = customlist::Row::Kind::Item;
            r.itemIndex = i;
            rows_.push_back(r);
            customlist::AppendChildRows(this, i, items_[static_cast<size_t>(i)], &rows_);
        }
        return;
    }

    // ---- 建组：先按标签归并，再按档位定组序 ----
    //
    // 【为什么组序不能靠"首次出现"】那要求 items_ 恰好按分组维度排好；用户按名称
    // 排序时首次出现的日期是任意的，组序就成了乱序（实测第一组是"本周"）。
    // 现在每个维度自带档位（日期 今天..更早、大小 文件夹..大于128MB），档位即组序；
    // 名称/类型没有天然档位，退化成按标签自然排序（StrCmpLogicalW）。
    struct Entry {
        std::wstring label;
        int rank = 0;
        int count = 0;
        int old = -1;   // 归并时的下标：排序后要用它把 groupOfItem 重映射
    };
    std::vector<Entry> uniq;
    std::vector<int> groupOfItem(items_.size(), -1);
    // 按日期分组时先把整张表的档位批量算好：逐项调 DateGroupRank 是 O(n) 次时区
    // 转换，而不同 UTC 日只有几百到几千个（理由与实测见 DateGroupRanksBatch）。
    std::vector<int> dateRanks;
    if (key == kGroupDate) dateRanks = DateGroupRanksBatch(items_);
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        int rank = 0;
        std::wstring label;
        if (key == kGroupDate) {
            rank = dateRanks[static_cast<size_t>(i)];
            label = kDateLabels[rank];
        } else {
            label = LabelForItem(key, items_[static_cast<size_t>(i)], &rank);
        }
        int gi = -1;
        for (int g = 0; g < static_cast<int>(uniq.size()); ++g) {
            if (uniq[static_cast<size_t>(g)].label == label) { gi = g; break; }
        }
        if (gi < 0) {
            gi = static_cast<int>(uniq.size());
            uniq.push_back(Entry{label, rank, 0, gi});
        }
        uniq[static_cast<size_t>(gi)].count++;
        groupOfItem[static_cast<size_t>(i)] = gi;
    }
    std::stable_sort(uniq.begin(), uniq.end(), [](const Entry& a, const Entry& b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        return StrCmpLogicalW(a.label.c_str(), b.label.c_str()) < 0;
    });
    // 分组维度就是当前排序列、且用户选了降序时，组序也跟着降 —— 否则会出现
    // "组按 A→Z 排、组内项按 Z→A 排"的自相矛盾。
    if (sortCol_ == ColForGroupKey(key) && !sortAsc_) std::reverse(uniq.begin(), uniq.end());

    // 旧组号 → 新组号（排序打乱了下标，而 groupOfItem 里存的是旧号）。
    std::vector<int> remap(uniq.size(), -1);
    for (int n = 0; n < static_cast<int>(uniq.size()); ++n)
        remap[static_cast<size_t>(uniq[static_cast<size_t>(n)].old)] = n;

    // 折叠状态从 Prefs 恢复（按标签记，不按下标）。
    const auto& collapsed = ListPrefs().collapsedGroups;
    groups_.reserve(uniq.size());
    for (const Entry& e : uniq) {
        customlist::Group g;
        g.label = e.label;
        g.count = e.count;
        g.collapsed = std::find(collapsed.begin(), collapsed.end(), e.label) != collapsed.end();
        groups_.push_back(g);
    }

    // 组内项按 items_ 的既有顺序（用户选的排序列），按**新**组号分桶。
    std::vector<std::vector<int>> members(groups_.size());
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        const int newGroup = remap[static_cast<size_t>(groupOfItem[static_cast<size_t>(i)])];
        if (newGroup >= 0) members[static_cast<size_t>(newGroup)].push_back(i);
    }

    rows_.reserve(items_.size() + groups_.size());
    for (int g = 0; g < static_cast<int>(groups_.size()); ++g) {
        customlist::Row head;
        head.kind = customlist::Row::Kind::GroupHeader;
        head.groupIndex = g;
        rows_.push_back(head);
        if (groups_[static_cast<size_t>(g)].collapsed) continue;   // 折叠：只留头
        for (int i : members[static_cast<size_t>(g)]) {
            customlist::Row r;
            r.kind = customlist::Row::Kind::Item;
            r.itemIndex = i;
            rows_.push_back(r);
            customlist::AppendChildRows(this, i, items_[static_cast<size_t>(i)], &rows_);
        }
    }
}

int CustomFileListView::ItemFromRow(int row) const {
    if (row < 0 || row >= static_cast<int>(rows_.size())) return -1;
    const customlist::Row& r = rows_[static_cast<size_t>(row)];
    return r.kind == customlist::Row::Kind::Item ? r.itemIndex : -1;
}

int CustomFileListView::RowOfItem(int itemIndex) const {
    if (itemIndex < 0) return -1;
    if (viewMode_ != 5) {
        const auto g = customlist::LayoutForMode(viewMode_, theme_.dpi, ContentWidth());
        return customlist::GridRowOfItem(g, itemIndex);
    }
    if (rows_.size() == items_.size()) return itemIndex;  // 无分组无展开：行号即项号
    for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
        const customlist::Row& r = rows_[static_cast<size_t>(i)];
        if (r.kind == customlist::Row::Kind::Item && r.itemIndex == itemIndex) return i;
    }
    return -1;
}

int CustomFileListView::RowFromPoint(POINT pt) const {
    if (!hwnd_ || pt.y < HeaderHeight()) return -1;
    if (NeedsScrollbar() && pt.x >= Scroll().x) return -1;
    const int row = scroll_ + (pt.y - HeaderHeight()) / std::max(1, RowHeight());
    if (row < 0 || row >= RowCount()) return -1;
    return row;
}

void CustomFileListView::ToggleGroupCollapse(int groupIndex) {
    if (groupIndex < 0 || groupIndex >= static_cast<int>(groups_.size())) return;
    const std::wstring label = groups_[static_cast<size_t>(groupIndex)].label;
    auto& col = ListPrefs().collapsedGroups;
    const auto it = std::find(col.begin(), col.end(), label);
    if (it == col.end())
        col.push_back(label);
    else
        col.erase(it);
    SaveColumnPrefs();   // 与列宽/排序同源：折叠状态也要跨会话保留
    RebuildRows();
    NormalizeScroll();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}
