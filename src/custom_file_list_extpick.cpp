// 自绘文件列表：**添加属性列**面板（列头菜单 → 列管理 → 添加属性列…）。
//
// 【为什么不是一个模态对话框】资源管理器/Everything 的「选择列」是"左边可加、右边已加、
// 中间四个按钮"的模态框。本工程只有 prompt.cpp 那一个标准控件模态框，再开一个就等于
// 自带一套主题/键盘/DPI/焦点规则，而它换来的能力（"确认前不生效"）在这里恰恰是缺点：
// 加一列要不要生效，用户看表头就知道，没有"先攒着再提交"的必要。
// 所以走与「列管理」同一条路 —— **循环弹层**：点一下即生效、面板不关、可以连着加五列。
//
// 【"可搜索"落在哪】弹层自带 type-ahead（见 popup_list_input.cpp）：直接敲"创"就跳到
// 「创建日期」。这比一个搜索框更省事 —— 搜索框要先点进去、要处理"没有匹配"的空列表、
// 还要决定"回车是选中还是加列"。候选面只有 19 条，前缀跳转足够；真到上百条再换。
//
// 【分组标题是灰行】不是分隔线：分隔线不带字，用户看不出下面三条为什么归在一起。
// 灰行同时被 type-ahead 与点击跳过（见 popup_list_tree.cpp 的 RowInert），不会变成
// "点了没反应"的坏项。
#include "custom_file_list.h"

#include "config.h"
#include "log.h"
#include "menu.h"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace {

customlist::Prefs& Prefs() { return Config::Get().mutableSettings().customListPrefs; }

// 动作号：500 起，与 custom_file_list_columns.cpp 的 1..405 不重叠（那边最远是分组档
// 405）。**必须显式给值** —— 自增会撞上那边的列宽/分组档，届时点"添加列"会弹出列宽
// 子菜单（同 kActDone/kActWidth 那次踩坑）。
constexpr int kActCand0 = 500;
constexpr int kActHint = 499;   // 灰行（分组标题 / 说明），点了不动
constexpr int kActDone = 498;   // 「完成」：只用来关面板

// 新加的列给多宽。96 是"能放下一列数字"的宽度，日期类（ISO 16 字符）会被截成
// "2024-04-…" —— 而用户加"创建日期"就是为了看日期。120 够放 ISO 的日期部分。
constexpr int kNewColWidth96 = 120;

}  // namespace

void CustomFileListView::ShowExtColumnMenu(POINT screen) {
    auto& p = Prefs();
    const auto& cands = customlist::Candidates();
    // 配置里带来的、不在候选表里的列（老配置 / 手改 settings.json）。
    // **必须给一条移除入口**：不给的话那一列只能靠手改配置删掉，而界面上它和别的
    // 扩展列长得一模一样 —— 用户会一直点它、一直没反应。
    auto isOrphan = [&](const std::wstring& id) {
        return std::none_of(cands.begin(), cands.end(),
                            [&](const customlist::ColumnCandidate& c) { return c.id == id; });
    };

    // 每次 rebuild 都从 p.extCols 现读：加一列之后勾要立刻变，与「列管理」同一范式。
    auto build = [&]() {
        ui::Menu m;
        std::set<std::wstring> added;
        for (const auto& e : p.extCols) added.insert(e.id);
        std::wstring group;
        for (int i = 0; i < static_cast<int>(cands.size()); ++i) {
            const auto& c = cands[static_cast<size_t>(i)];
            if (c.group != group) {
                if (!group.empty()) m.Separator();
                m.Add(c.group, kActHint, ico::IconId::None, true);
                group = c.group;
            }
            m.AddChecked(c.label, added.count(c.id) != 0, kActCand0 + i, ico::IconId::None);
        }
        size_t orphanCount = 0;
        for (const auto& e : p.extCols) {
            if (!isOrphan(e.id)) continue;
            if (orphanCount++ == 0) {
                m.Separator();
                m.Add(L"配置带来的列（点一下移除）", kActHint, ico::IconId::None, true);
            }
            m.AddChecked(customlist::LabelForId(e.id), true,
                         kActCand0 + static_cast<int>(cands.size()) +
                             static_cast<int>(orphanCount) - 1,
                         ico::IconId::None);
        }
        m.Separator();
        m.Add(L"完成", kActDone, ico::IconId::Check);
        return m;
    };

    for (;;) {
        ui::Menu menu = build();
        ui::MenuOptions opt;
        // 行数按实际内容算，但**封顶 18**：19 个候选 + 4 个分组标题 + 分隔线 ≈ 27 行，
        // 按内容撑开会高过一屏（弹层跑出屏幕比滚动难用得多）。超出的走弹层自己的滚动。
        opt.maxRows = std::min(18, static_cast<int>(menu.rows().size()));
        const int act = menu.Show(hwnd_, theme_, screen, opt);
        if (act < kActCand0) break;   // 完成 / Esc / 点面板外

        const int idx = act - kActCand0;
        bool removedExt = false;
        if (idx >= 0 && idx < static_cast<int>(cands.size())) {
            const auto& c = cands[static_cast<size_t>(idx)];
            auto it = std::find_if(p.extCols.begin(), p.extCols.end(),
                                   [&](const customlist::ExtColumn& e) { return e.id == c.id; });
            if (it != p.extCols.end()) {
                p.extCols.erase(it);
                removedExt = true;
            } else if (static_cast<int>(p.extCols.size()) >= customlist::kMaxExtColumns) {
                // 静默失败是最糟的反馈：用户点了五次、每次都"没反应"。
                LogDbg(L"[customlist] 扩展列已达上限 %d，拒绝添加 %s",
                       customlist::kMaxExtColumns, c.label.c_str());
            } else {
                p.extCols.push_back({c.id, c.label, kNewColWidth96});
            }
        } else {
            const size_t k = static_cast<size_t>(idx) - cands.size();
            std::vector<size_t> orphanIdx;
            for (size_t i = 0; i < p.extCols.size(); ++i)
                if (isOrphan(p.extCols[i].id)) orphanIdx.push_back(i);
            if (k < orphanIdx.size()) {
                p.extCols.erase(p.extCols.begin() + orphanIdx[k]);
                removedExt = true;
            }
        }
        // 删掉一列之后，后面的扩展列下标整体前移一位 —— 记着旧下标的次排序键会
        // 指到别的列上（表头箭头还在，但按的已经不是那一列）。扩展列一旦参与过
        // 删除，就只保留内建列的次键（宁可少记一条，也不按错列排）。
        if (removedExt && sortExtraCount_ > 0) {
            int kept = 0;
            for (int k = 0; k < sortExtraCount_; ++k) {
                if (sortExtraCols_[k] >= kColumnCount) continue;
                sortExtraCols_[kept] = sortExtraCols_[k];
                sortExtraAsc_[kept] = sortExtraAsc_[k];
                ++kept;
            }
            sortExtraCount_ = kept;
        }
        // ApplyColumnPrefs 会重建标题缓存、把失效的排序列夹回来；SaveColumnPrefs 落盘。
        ApplyColumnPrefs();
        SaveColumnPrefs();
    }
}
