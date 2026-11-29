// 自绘文件列表的列头偏好：唯一数据结构（列宽 / 列显隐 / 排序列）。
//
// 【为什么单独成头】config.h 已到 500 行棘轮，列头状态再塞进去就要拆文件；
// 而且这份结构是列头组件自己的语义，不该摊在全局 Settings 的注释堆里。
// 【为什么宽度以 96 DPI 存】与 Theme::S() 互逆：拖动时读到的物理像素先
// MulDiv(px, 96, dpi) 再存，绘制时 S() 还原，跨 DPI 不累积误差。
#pragma once
#include <array>
#include <string>
#include <vector>

#include "custom_file_list_extcols.h"   // customlist::ExtColumn（扩展列描述）

namespace customlist {

// 下标 = CustomFileListView::Column（名称 / 修改日期 / 类型 / 大小 / 状态）。
struct Prefs {
    static constexpr int kColCount = 5;
    // 名称列的下标。读盘层（config_io）要用它表达"名称列恒可见"，但配置层不该
    // 反过来 include UI 控件头 —— 所以在这里放一份，由 custom_file_list.h 用
    // static_assert 钉住它等于 Column::kName。
    static constexpr int kNameCol = 0;
    // 出厂列宽（96 DPI）。**唯一一份**：三处要用它（本结构初值、Columns() 的
    // 兜底、列头菜单的"恢复默认"），各写一遍就是三份真相，改一处漏两处。
    // 状态列 68：它现在**只画图标**（文字已下线，见 custom_file_list_paint.cpp），
    // 96 是"图标 + 文字"时代的遗留 —— 图标 + 内边距只要 24，68 是列头放得下"状态"
    // 两个字与右侧下拉箭头的最小值（与 MinWidth96 的下限同一个数，拖到头即默认宽）。
    static constexpr std::array<int, kColCount> kDefaultWidths = {0, 130, 96, 80, 68};
    // 0 = 弹性列（名称列吃剩余宽度）；其它列 0 = 用出厂默认宽度。
    std::array<int, kColCount> widths96 = kDefaultWidths;
    // 0/1 存整数，与 JSON 数组编解码同口径（bool 数组在 json.h 里没有对应物）。
    std::array<int, kColCount> visible = {1, 1, 1, 1, 1};
    // slot -> 逻辑列（Column 枚举）。拖动列头重排改这一份；出厂顺序把状态列
    // 放在名称右侧（kStatus=4），与用户要的布局一致。
    // 注意 widths96/visible/filter 都以**逻辑列**为下标，只有屏幕位置按 order。
    std::array<int, kColCount> order = {0, 4, 1, 2, 3};
    int sortCol = 0;
    bool sortAsc = true;
    // 多列排序：sortCol/sortAsc 是主键，下面是 Shift+点击追加的次键（最多 3 个）。
    // 0/1 存整数，与 JSON 数组编解码同口径。
    std::array<int, 3> sortExtraCols = {};
    std::array<int, 3> sortExtraAsc = {};
    int sortExtraCount = 0;

    // ---- 分组 ----
    //
    // 【为什么分组状态在这里而不在 Settings】与列宽/排序同源：它是本层自己的
    // 视图状态。config.groupBy 是**跨实现的公共口径**（shell 视图也吃它），
    // 但两边档位不同源（本层多"名称/状态"两档，档序也不同），互转只有一份实现：
    // customlist::GroupKeyFromConfig / ConfigGroupByFromKey（见 custom_file_list_rows.h）。
    // 收敛由 CustomFileListView::RefreshFromShell 每拍做一次（config 变了就跟随）。
    //
    // 取值：0 = 不分组，1 = 名称，2 = 修改日期，3 = 类型，4 = 大小，5 = 状态。
    int group = 0;
    bool groupAsc = true;
    // 折叠的组（按组标签记，不按下标 —— 重排/刷新后下标会变，标签不会）。
    std::vector<std::wstring> collapsedGroups;

    // 筛选状态跨会话保留（与列宽/排序同源，重启后由 config_io 恢复）。
    // -1 = 该列不限；filterText 存名称/类型列的文本值。
    std::array<int, kColCount> filterBucket = {-1, -1, -1, -1, -1};
    std::array<std::wstring, kColCount> filterText;
    // 全列文本筛选（Ctrl+F）：空格分词 AND 匹配 rawName，空串 = 不限。
    std::wstring nameFilter;

    // ---- 扩展列（内建 5 列之外的属性列，见 custom_file_list_extcols.h）----
    //
    // 屏幕顺序 = 本数组顺序，**排在内建列之后**。扩展列不参与 order[] 重排：
    // order 保持 5 元定长，老配置零迁移。要把扩展列拖到内建列中间，得等列模型
    // 整体换成 ColumnSpec 列表（那会同时改 config 结构，不塞在这一步里做）。
    //
    // 逻辑列下标约定（全工程唯一一处）：0..4 = 内建（Column 枚举），
    // 5 + i = extCols[i]。凡是"以逻辑列为下标"的状态（widths96/visible/filter）
    // 对扩展列都另存一份，见本结构与视图成员。
    std::vector<ExtColumn> extCols;
};

}  // namespace customlist
