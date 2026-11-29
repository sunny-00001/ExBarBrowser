// 自绘文件列表：列头右键菜单（列显隐 / 列宽 / 排序 / 分组）+ 列宽记账。
//
// 【为什么单独成文件】列头交互的其余部分（命中分区 / 拖宽 / 排序 / 筛选）留在
// custom_file_list_header.cpp；这里做的是"列集合的组织"与"列宽记账"，两者都不
// 属于单列的鼠标交互，而 header.cpp 已经贴着单文件 ≤500 行的闸门。
//
// 【列管理为什么只剩一个入口】上一版照搬 Everything 的三段式（添加列 / 最近移除
// 的列 / 管理列）：出厂 5 列全可见 ⇒「添加列」子菜单里只剩一行灰字「（所有列都
// 已显示）」，用户连着两轮报"添加列、管理列还是空的"。真病根是**列集合写死 5 列**
// （kColumnCount），不是菜单少了条目 —— 列模型扩成动态属性列之前，任何"添加"
// 入口都必然空。所以这里收成一个**循环式**列管理面板：勾选即生效、面板不关、
// 可连续改，与 shell 侧 App::ShowColumnMenu 同一手感。
#include "custom_file_list.h"

#include "config.h"
#include "menu.h"
#include "prompt.h"
#include "str.h"
#include "ui_draw.h"

#include <algorithm>
#include <cwchar>
#include <iterator>
#include <vector>

namespace {

customlist::Prefs& Prefs() { return Config::Get().mutableSettings().customListPrefs; }

int FirstVisible() {
    const auto& p = Prefs();
    for (int i = 0; i < customlist::Prefs::kColCount; ++i)
        if (p.visible[i]) return i;
    return 0;
}

int VisibleColumnCount() {
    const auto& p = Prefs();
    int n = 0;
    for (int i = 0; i < customlist::Prefs::kColCount; ++i) n += p.visible[i] ? 1 : 0;
    return n;
}

// 这一列能不能被隐藏。名称列与"最后一列"都不行：
//   · 名称列是"这一行是什么"的唯一载体（Explorer / DOpus 的 Name 列同样锁定）；
//   · 最后一列藏掉之后列表只剩一条表头，用户没有任何入口再点回来。
// 锁定的列在菜单里显示为**灰项**而不是点了没反应 —— 后者看起来就是 bug。
bool ColumnLocked(int col) {
    if (col == CustomFileListView::kName) return true;
    // 扩展列可以移除（Everything 的 Remove column 同款）；只有内建列参与
    // "只剩一列就不能再藏"这条保护 —— 扩展列全删掉也不影响可读性。
    if (col >= CustomFileListView::kColumnCount) return false;
    return Prefs().visible[col] != 0 && VisibleColumnCount() <= 1;
}

enum HeaderAction {
    kActNone = -1,
    kActAsc = 1, kActDesc, kActAutoSize, kActRestore,
    kActAutoSizeAll, kActHideThis, kActManage, kActDone,
    kActWidth = 9,       // 列宽档位二级菜单入口
    kActGroup = 10,      // 分组档位二级菜单入口
    // 【必须显式给值】上面 kActDone 是 8，自增会得到 9 —— 正好撞上 kActWidth。
    // 两个动作号同值不会立刻出错（它们不在同一个菜单里），但只要哪天把「全部显示」
    // 放进列头菜单，右键点它就会弹出列宽子菜单。
    kActShowAll = 11,    // 列管理面板「全部显示」
    kActAddExt = 12,     // 列管理面板「添加属性列…」（循环面板，见 custom_file_list_extpick.cpp）
    kActCol0 = 100,      // 100..104：列显隐切换（主菜单与列管理面板共用）
    kActWidth0 = 300,    // 300..304：列宽档位
    kActWidthCustom = 305,  // 精确列宽输入（工程共用 PromptText）
    kActGroup0 = 400,    // 400..405：分组档位（0 不分组 / 1 名称 / 2 日期 / 3 类型 / 4 大小 / 5 状态）
};

// 分组档位菜单项。标签顺序 = Prefs::group 的取值顺序，下标即档位值。
// 档数与 custom_file_list_rows.h 的 kGroupKeyCount 是同一条契约：加一档要同时
// 改这里（文案）、LabelForItem（怎么算标签）、config_io（读盘夹取上限）。
constexpr const wchar_t* kGroupLabels[] = {L"不分组", L"名称",   L"修改日期",
                                           L"类型",   L"大小",   L"状态"};
constexpr int kGroupCount = static_cast<int>(std::size(kGroupLabels));
static_assert(kGroupCount == customlist::kGroupKeyCount,
              "分组菜单文案与档位域不一致：加档要同时改 rows.h 与这里");

// 分组二级菜单。返回选中的档位（0..5），取消返回 -1。
// 与列宽/列管理同一范式：一级 Show 返回 → 二级 Show（本工程没有真子菜单）。
int ShowGroupSubMenu(HWND owner, const Theme& theme, POINT screen, int cur) {
    ui::Menu menu;
    for (int i = 0; i < kGroupCount; ++i)
        menu.AddChecked(kGroupLabels[i], cur == i, kActGroup0 + i, ico::IconId::None);
    const int act = menu.Show(owner, theme, screen);
    return (act >= kActGroup0 && act < kActGroup0 + kGroupCount) ? act - kActGroup0 : -1;
}

// 按 p.order 的显示顺序列出列。绘制、勾选列表、列管理面板、自动列宽共用这一份，
// 不出现"菜单里的顺序"和"表头上的顺序"两套真相。
std::vector<int> ColumnsInDisplayOrder() {
    std::vector<int> out;
    const auto& p = Prefs();
    for (int s = 0; s < customlist::Prefs::kColCount; ++s) {
        const int c = p.order[s];
        if (c >= 0 && c < CustomFileListView::kColumnCount) out.push_back(c);
    }
    return out;
}

// 某一列在"自动列宽"里该量的文本。状态列**只画图标不画文字**（见 paint），
// 没有文本可量 —— 它的宽度由图标 + 下拉区决定，走下面的 extra 分支。
const wchar_t* CellText(const CustomFileListView::Item& it, int col) {
    switch (col) {
        case CustomFileListView::kName: return it.name.c_str();
        case CustomFileListView::kDate: return it.dateText.c_str();
        case CustomFileListView::kType: return it.type.c_str();
        case CustomFileListView::kSize: return it.sizeText.c_str();
        default: return L"";
    }
}

}  // namespace

// ---------------------------------------------------------------- 列模型
//
// 【逻辑列下标】0..4 = 内建（Column 枚举），5 + i = Prefs::extCols[i]。
// 全工程只有"逻辑列"与"屏幕槽位"两种下标，换算只有 LogicalColAtSlot 一处。

int CustomFileListView::ColumnCount() const {
    return kColumnCount + static_cast<int>(Config::Get().s().customListPrefs.extCols.size());
}

int CustomFileListView::LogicalColAtSlot(int slot) const {
    if (slot < 0) return -1;
    if (slot < kColumnCount) {
        const int i = Config::Get().s().customListPrefs.order[static_cast<size_t>(slot)];
        return (i >= 0 && i < kColumnCount) ? i : -1;
    }
    // 扩展列不参与重排（Prefs::extCols 的说明）：屏幕序恒等于逻辑序。
    return slot < ColumnCount() ? slot : -1;
}

const wchar_t* CustomFileListView::ColumnLabel(int col) const {
    if (col >= 0 && col < kColumnCount) return kColumnLabels[col];
    const int e = col - kColumnCount;
    if (e >= 0 && e < static_cast<int>(extLabels_.size())) return extLabels_[e].c_str();
    return L"";
}

// ---------------------------------------------------------------- 列头右键菜单

bool CustomFileListView::OnHeaderRButtonUp(POINT pt, POINT screen) {
    if (pt.y < 0 || pt.y >= HeaderHeight()) return false;   // 不在表头条内 = 行右键
    const HeaderHit h = HitTestHeader(pt);
    // 表头**任意位置**都能开菜单（Explorer / DOpus 同款）：`#` 序号列与列宽不足
    // 时的右侧空白带不属于任何列，但用户右键的就是"列头"这块区域。落到当前排序列
    // 上，"升序/降序"两项才有意义。
    const int col = h.col >= 0 ? h.col
                    : (ColumnVisible(sortCol_) ? sortCol_ : FirstVisible());
    if (col < 0) return false;
    ShowHeaderMenu(col, screen, h.col < 0);
    return true;
}

void CustomFileListView::ShowHeaderMenu(int col, POINT screen, bool fellBack) {
    ui::Menu menu;
    // 单列操作的落点标注：右键 `#` 列或右侧空白带时 col 是回落值，"自动调整列宽"
    // 会作用在用户没点的那一列上 —— 不标出来就是"点了这列、那列变了"。
    //
    // 标注走 AppendLabel（行尾追加说明），**不能**把列名拼进文案：
    // check_ai_meta 第 16 项用 `\.Add\(\s*L"..."\s*,` 抓菜单项，拼接之后
    // 这一行就不再匹配 —— 整项静默逃出菜单审计（漏登记也照样绿）。
    const std::wstring scope =
        fellBack ? std::wstring(L"（") + kColumnLabels[col] + L"）" : std::wstring();
    auto annotate = [&](int row) {
        if (!scope.empty()) menu.AppendLabel(row, scope);
    };
    menu.AddChecked(L"升序排序", sortCol_ == col && sortAsc_, kActAsc, ico::IconId::Sort);
    menu.AddChecked(L"降序排序", sortCol_ == col && !sortAsc_, kActDesc, ico::IconId::Sort);
    menu.Separator();
    // 分组是"列表怎么组织"，与"按哪一列排"同级但互不影响：分组不改变排序，
    // 只是把排好的序列按维度切开（见 custom_file_list_rows.cpp）。
    // 放在列头菜单而不是视图菜单：用户在这里整理列表，顺手就能切。
    menu.Add(L"分组(G)...", kActGroup, ico::IconId::Tag);
    menu.Separator();
    menu.Add(L"自动调整列宽", kActAutoSize, ico::IconId::None);
    annotate(static_cast<int>(menu.rows().size()) - 1);
    menu.Add(L"列宽(N)...", kActWidth, ico::IconId::None);
    annotate(static_cast<int>(menu.rows().size()) - 1);
    // DOpus / Everything 里最高频的一条。以前要滚到菜单底部找勾选，现在就在手边；
    // 名称列与最后一列显示为灰项（见 ColumnLocked）。
    // 文案恒为"隐藏此列"：能走到这里的 col 一定可见 —— 要么命中真实列段
    // （Columns() 只给可见列排位置），要么是回落值且过了 ColumnVisible 检查。
    // 写 `ColumnVisible ? 隐藏 : 显示` 是够不着的分支，且会把文案推出审计扫描面。
    menu.Add(L"隐藏此列", kActHideThis, ico::IconId::None, ColumnLocked(col));
    annotate(static_cast<int>(menu.rows().size()) - 1);
    menu.Separator();
    menu.Add(L"自动调整所有列宽", kActAutoSizeAll, ico::IconId::ListView);
    menu.Separator();
    // 唯一的列管理入口（循环面板）。本工程没有真子菜单，二级层一律"一级 Show
    // 返回 → 二级 Show"，所以这里是一个显式入口，不是摆设。
    menu.Add(L"列管理(M)...", kActManage, ico::IconId::Settings);
    // 【删掉了一份重复的勾选列表】上一版在「列管理」下面又平铺了一遍 5 列勾选：
    // 同一批动作在同一个菜单里出现两次，勾了上面那份、下面那份不跟着变（各自独立
    // 构建的 ui::Menu），看起来就是"勾选没生效"。勾选只在列管理面板里做 ——
    // 那里是循环的，能连续改，且能拖拽重排。
    menu.Separator();
    // 名实相符：这一项重置 widths + visible + order 全部，不只是列宽。
    menu.Add(L"恢复默认列布局", kActRestore, ico::IconId::None);

    const int act = menu.Show(hwnd_, theme_, screen);
    if (act == kActAsc || act == kActDesc) {
        sortCol_ = col;
        sortAsc_ = (act == kActAsc);
        sortExtraCount_ = 0;  // 右键选单列排序 = 明确放弃多列组合
        SaveColumnPrefs();
        SortItems();
    } else if (act == kActAutoSize) {
        AutoSizeColumn(col);
        return;
    } else if (act == kActWidth) {
        ShowColumnWidthSubMenu(col, POINT{screen.x + 8, screen.y + 8});
        return;
    } else if (act == kActHideThis) {
        ToggleColumn(col);
        return;
    } else if (act == kActGroup) {
        const int picked =
            ShowGroupSubMenu(hwnd_, theme_, POINT{screen.x + 8, screen.y + 8}, Prefs().group);
        if (picked >= 0 && picked != Prefs().group) {
            Prefs().group = picked;
            // 换维度后旧的折叠标签没有意义，清掉（与 SyncGroupFromConfig 同一口径）。
            Prefs().collapsedGroups.clear();
            // 回写公共口径：shell 侧只认 0..3（无/类型/日期/大小），名称与状态没有
            // 对应档，写 0 表示"shell 不分组"。PublishGroupToConfig 会记下写出的值，
            // 免得下一拍的收敛逻辑把它读回来当成外部改动（见 rows.h 的说明）。
            customlist::PublishGroupToConfig(picked);
            SaveColumnPrefs();   // 落盘 Prefs（含 group / collapsedGroups）
            RebuildRows();
            NormalizeScroll();
        }
        return;
    } else if (act == kActAutoSizeAll) {
        for (int c : ColumnsInDisplayOrder())
            if (ColumnVisible(c)) AutoSizeColumn(c);
        return;
    } else if (act == kActManage) {
        ShowColumnChooser(POINT{screen.x + 8, screen.y + 8});
        return;
    } else if (act == kActRestore) {
        auto& p = Prefs();
        p.widths96 = customlist::Prefs::kDefaultWidths;   // 出厂宽度的唯一一份
        p.visible.fill(1);
        p.order = {0, 4, 1, 2, 3};  // 名称 → 状态 → 日期 → 类型 → 大小
        // 折叠组归零：用户点"恢复默认列布局"时若分组还收着，会以为这项没生效。
        p.collapsedGroups.clear();
        p.sortCol = kName;
        p.sortAsc = true;
        p.sortExtraCount = 0;
        ApplyColumnPrefs();
        SaveColumnPrefs();
        // 筛选（含 Ctrl+F）也必须清，否则"恢复了默认布局"但列表还是空的。
        // 走 ClearAllFilters：它同时清内存成员与 prefs（只清 prefs 会被成员覆盖回去）。
        ClearAllFilters();
    } else if (act >= kActCol0 && act < kActCol0 + static_cast<int>(kColumnCount)) {
        ToggleColumn(act - kActCol0);
        return;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::ToggleColumn(int col) {
    auto& p = Prefs();
    if (col < 0 || col >= kColumnCount || ColumnLocked(col)) return;
    p.visible[col] = p.visible[col] ? 0 : 1;
    bool resorted = false;
    if (!p.visible[sortCol_]) {
        sortCol_ = FirstVisible();
        resorted = true;
    }
    // 次键指向已隐藏的列 ⇒ 排序仍按一列看不见的列走，表头却没有箭头，用户无法
    // 从界面推断顺序。隐藏一列就把它从次键里摘掉（其余次键保持先后）。
    int kept = 0;
    for (int k = 0; k < sortExtraCount_; ++k) {
        if (!p.visible[sortExtraCols_[k]]) continue;
        sortExtraCols_[kept] = sortExtraCols_[k];
        sortExtraAsc_[kept] = sortExtraAsc_[k];
        ++kept;
    }
    if (kept != sortExtraCount_) {
        sortExtraCount_ = kept;
        resorted = true;
    }
    if (resorted) SortItems();
    SaveColumnPrefs();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::ShowColumnChooser(POINT screen) {
    auto& p = Prefs();
    // 每次 rebuild 都从 p.order 现读：拖拽后行序立即刷新（同 bookmark 范式）。
    auto build = [&]() {
        ui::Menu m;
        for (int c : ColumnsInDisplayOrder())
            m.AddChecked(CustomFileListView::kColumnLabels[c], ColumnVisible(c), kActCol0 + c,
                         ico::IconId::None, ColumnLocked(c));
        m.Separator();
        // 「全部显示」：一列列勾回来的反向操作。名称列恒可见，所以这里只放开其余列。
        m.Add(L"全部显示", kActShowAll, ico::IconId::None);
        // 属性列（内建 5 列之外）的入口。**必须在这里给**：上一版只有配置注入一条路，
        // 用户界面上根本找不到"添加列"，于是连着两轮报"添加列是空的"。
        m.Add(L"添加属性列(A)...", kActAddExt, ico::IconId::Add);
        m.Add(L"完成", kActDone, ico::IconId::Check);
        return m;
    };
    ui::MenuOptions opt;
    // 行数 = 列数 + 分隔 + 「完成」。按实际列数算而不是写死 kColumnCount：
    // 写死的话以后列集合一变，面板最后一行就会被滚动区截掉（用户看不到「完成」）。
    opt.maxRows = static_cast<int>(ColumnsInDisplayOrder().size()) + 3;
    bool reordered = false;
    // 只有列行能被拖：「完成」与分隔行不是列，拖它们会让 order 的按下标记账错位。
    opt.reorder.canDrag = [](int row) {
        return row >= 0 && row < static_cast<int>(ColumnsInDisplayOrder().size());
    };
    opt.reorder.onReorder = [&](int from, int to) {
        const auto order = ColumnsInDisplayOrder();
        if (from < 0 || from >= static_cast<int>(order.size()) ||
            to < 0 || to > static_cast<int>(order.size())) return;
        const int movedCol = order[static_cast<size_t>(from)];
        // to = "插到第 to 行之前"，按被拖行仍在列表里的坐标（见 popup_list.h）。
        // 先移除再插入：to > from 时目标位置减一（宿主各自折算一次，不重复）。
        std::vector<int> next(order.begin(), order.end());
        next.erase(next.begin() + from);
        const int insertAt = to > from ? to - 1 : to;
        next.insert(next.begin() + insertAt, movedCol);
        for (int s = 0; s < kColumnCount; ++s) p.order[s] = next[static_cast<size_t>(s)];
        reordered = true;
        // **必须立刻重绘**：p.order 变了，Columns() 的屏幕位置就变了，但窗口没有
        // 收到任何重绘请求 —— 面板关掉之后表头还是旧顺序，用户以为拖拽没生效
        // （直到滚动/换目录才突然变过来）。
        InvalidateRect(hwnd_, nullptr, FALSE);
    };
    opt.reorder.rebuildRows = [&](std::vector<PopupRow>* out) -> bool {
        ui::Menu fresh = build();
        *out = fresh.rows();
        fresh.FillShortcuts(out);
        return true;
    };
    // 循环：勾选一列不关面板（与 shell 侧 App::ShowColumnMenu 同一手感）。
    // 「完成」/ Esc / 点面板外退出。上一版一次只能改一列，改三列要开三次菜单 ——
    // 这也是用户觉得"管理列"没用的直接原因。
    for (;;) {
        ui::Menu menu = build();
        const int act = menu.Show(hwnd_, theme_, screen, opt);
        if (act == kActShowAll) {
            p.visible.fill(1);
            // 主键/次键不受影响（它们本来就指向可见列），只需重绘 + 落盘。
            SaveColumnPrefs();
            InvalidateRect(hwnd_, nullptr, FALSE);
            continue;   // 面板不关：用户可能接着拖顺序
        }
        if (act == kActAddExt) {
            // 二级面板也是循环的：加完一列回来继续，不用重开菜单。
            ShowExtColumnMenu(POINT{screen.x + 8, screen.y + 8});
            continue;
        }
        if (act < kActCol0 || act >= kActCol0 + static_cast<int>(kColumnCount)) break;
        ToggleColumn(act - kActCol0);
    }
    if (reordered) SaveColumnPrefs();
}

void CustomFileListView::ShowColumnWidthSubMenu(int col, POINT screen) {
    // 档位存 96 DPI 基准，实际像素由 theme_.S() 缩放。
    // 精确输入走工程共用的 PromptText（书签重命名同款），不新建 UI。
    //
    // 【状态列下限为什么从 96 降到 68】状态列**只画图标**、不画文字（见 paint）：
    // 内边距 8 + 图标 16 = 24，96 是"图标 + 文字"时代的遗留（那时要塞下"仅在线"
    // 三个字）。文字下线之后 96 就成了"拖到头还是很宽"的直接原因。
    // 68 的边界是**列头**：字段段 = 68 - 抓取 4 - 下拉 16 = 48，减两侧内边距 16 还剩
    // 32，容得下"状态"两个字（96 DPI 约 24）并留一档余量。**别再压到 60**：60 是
    // 零余量，125% DPI 下实测第二个字被挤掉、只剩"状"—— 那是用户第一眼就会看到的缺陷。
    // 大小列同一条下限：它是短数字（"1.2 GB"≈40 + 内边距 16），且已改成左对齐
    // （与其他文本列同基线），68 放得下常见值。
    static constexpr int kWidths96[] = {0, 60, 96, 140, 200};
    static const wchar_t* const kTierNames[] = {L"", L"窄", L"标准", L"宽", L"很宽"};
    const wchar_t* defaultLabel = (col == kName) ? L"自动（弹性列）" : L"默认宽度";
    constexpr int n = static_cast<int>(std::size(kWidths96));
    // 档位低于本列下限时**夹到下限**再显示：名称列下限 90、状态/大小列 68，其余 60
    // （"窄(60)"对这两列会被夹到 68）。若照原值判勾，勾选态会停在"窄(60)"上而实际
    // 宽度是 90 —— 用户看到的勾和实际宽度不是一个数。
    const int lo = MinWidth96(col);
    auto effective = [&](int i) { return kWidths96[i] == 0 ? 0 : std::max(kWidths96[i], lo); };
    ui::Menu menu;
    for (int i = 0; i < n; ++i) {
        wchar_t label[64];
        if (kWidths96[i] == 0) wcscpy(label, defaultLabel);
        else swprintf(label, 64, L"%s (%d)", kTierNames[i], effective(i));
        menu.AddChecked(label, Prefs().widths96[col] == effective(i), kActWidth0 + i,
                        ico::IconId::None);
    }
    menu.Separator();
    menu.Add(L"自定义(N)...", kActWidthCustom, ico::IconId::None);
    const int act = menu.Show(hwnd_, theme_, screen);
    if (act == kActWidthCustom) {
        const int cur = Prefs().widths96[col];
        const std::wstring initial = std::to_wstring(cur > 0 ? cur : 96);
        std::wstring out;
        const int lo = MinWidth96(col);
        wchar_t hint[128];
        swprintf(hint, 128, L"列宽（96 DPI 基准，%d–%d）：", lo, kMaxColumnWidth96);
        if (PromptText(hwnd_, theme_, L"列宽", hint, initial, &out)) {
            int px = 0;
            if (swscanf(out.c_str(), L"%d", &px) == 1) {
                // 以前只判 20..2000 就直接写进 prefs：填 20 会得到一列窄到
                // 连下拉箭头都盖住标题的列，而绘制端又夹回 60 —— 记账与显示分叉。
                Prefs().widths96[col] = std::max(lo, std::min(kMaxColumnWidth96, px));
                ApplyColumnPrefs();
                SaveColumnPrefs();
            }
        }
        return;
    }
    if (act < kActWidth0 || act >= kActWidth0 + n) return;
    Prefs().widths96[col] = effective(act - kActWidth0);
    ApplyColumnPrefs();
    SaveColumnPrefs();
}

// ---------------------------------------------------------------- 自动列宽

void CustomFileListView::AutoSizeColumn(int col) {
    if (!ColumnVisible(col)) return;
    HDC dc = GetDC(hwnd_);
    if (!dc) return;
    const int pad = TextPadding();
    // 量字字体必须与 PaintHeader 同源：列头改常规后，自动列宽也按常规算，
    // 否则用半粗量出来的宽度偏大，标题右边空一截。
    int px = ui::MeasureText(dc, theme_.font, CustomFileListView::kColumnLabels[col]) + pad * 2 +
             FilterZoneWidth();
    // 本列带排序标记时，标题要让出一条槽（见 PaintHeader 的 slot）—— 不把它算进
    // 宽度，双击分隔条"自动列宽"之后标题仍被箭头挤成省略号，用户以为没生效。
    int rank = 0;
    if (col == sortCol_) {
        rank = 1;
    } else {
        for (int k = 0; k < sortExtraCount_; ++k)
            if (sortExtraCols_[k] == col) { rank = k + 2; break; }
    }
    if (rank > 0) px += theme_.S(9) * 2 + pad;
    // 采样：≤4000 项全量量，更多则等距抽样。旧实现只量首屏（VisibleRows()+1 项），
    // 最长的名字落在屏幕外时双击分隔条量完还是截断 —— 用户以为自动列宽没生效。
    const size_t total = items_.size();
    const size_t step = total <= 4000 ? 1 : total / 4000;
    for (size_t i = 0; i < total; i += step) {
        const Item& it = items_[i];
        const int extra = (col == kName || col == kStatus) ? pad + theme_.iconSmall() : 0;
        px = std::max(px, ui::MeasureText(dc, theme_.font, CellText(it, col)) + pad * 2 + extra);
    }
    ReleaseDC(hwnd_, dc);
    int w96 = MulDiv(px, 96, std::max(96, theme_.dpi));
    // 【不再夹到客户区右缘】自绘层现在有横向滚动条，"量出来比窗口宽"是正常结果
    // （超长文件名本来就该整列显示，多出来的部分横向滚）。上一版夹到 room 是
    // 因为没有横滚 —— 夹的结果是"双击自动列宽之后标题仍被截断"，用户以为没生效。
    Prefs().widths96[col] = std::max(MinWidth96(col), std::min(kMaxColumnWidth96, w96));
    SaveColumnPrefs();
    ClampHScroll();
    InvalidateRect(hwnd_, nullptr, FALSE);
}
