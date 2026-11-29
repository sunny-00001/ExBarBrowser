// 扩展列（内建 5 列之外的 shell 属性列）：候选面 + 取值 + 文本化。
//
// 【为什么要这一层】内建 5 列（名称/修改日期/类型/大小/状态）是"每行都要看"的骨架，
// 写死在 Column 枚举里换来的是零成本。但 Everything 的 `Add column...` 说明用户还要
// 作者/标题/公司/标记/创建日期…——这些列"按需才加、加了才取值"，不能写死，也不能
// 在加载期就为每个文件查一遍（实测逐项 shell 调用 42.9ms/项）。
//
// 【为什么不复用 shell_columns 的 List()】那是给 **shell 视图** 的 IColumnManager
// 用的：要一个活着的 IShellView，枚举出来的是"这个视图当前能显示什么"。本层枚举走
// FindFirstFileW，手里没有子 PIDL、也不该为了列清单去碰 shell 视图。所以候选面取
// KnownProperties()（15 个稳定常用键，不依赖视图），取值走 IPropertyStore（按路径）。
//
// 【文本排序】11 个候选属性全是文本类（日期统一格式化成 ISO "yyyy-MM-dd HH:mm"，
// 文本序即时间序），所以扩展列按文本比较就够；不做"标量侧表"，省掉一整层缓存。
#pragma once
#include <string>
#include <vector>

namespace customlist {

// 扩展列数量上限。**不是性能上限，是"配置坏了也别把界面撑爆"**：手改 settings.json
// 塞 5000 条 extColumns，读盘时逐条建列会把表头算到几十万像素宽。
constexpr int kMaxExtColumns = 24;

// 扩展列宽度下限（96 DPI）。与内建列同口径 60（见 CustomFileListView::MinWidth96）；
// 配置层不该 include UI 头，所以在这里放一份，由视图侧用 static_assert 钉住。
constexpr int kMinExtWidth96 = 60;
constexpr int kMaxExtWidth96 = 2000;

// 一个已添加的扩展列。屏幕顺序 = 本结构在 Prefs::extCols 里的顺序。
struct ExtColumn {
    std::wstring id;      // "{GUID}:pid"，与 shellcolumns::ColumnIdToString 同口径
    std::wstring label;   // 列标题（读盘时缓存；取不到就回落 id，绝不空标题）
    int width96 = 96;
};

// 可添加的候选（内建 5 列已覆盖的语义不在其中，否则用户会加出两个"修改日期"）。
struct ColumnCandidate {
    std::wstring id;
    std::wstring label;
    // 面板里的分组标题（"时间" / "文档" / "文件" / "媒体"）。
    // **只有能真取到值的类别才建**：照 Everything 摆九大类、其中五类是空的，
    // 就是用户连着两轮报的"添加列菜单是空的"那件事换个地方重演。
    std::wstring group;
};
const std::vector<ColumnCandidate>& Candidates();

// id → 中文标签。未知 id 原样返回（显示 {GUID}:pid 好过显示空）。
std::wstring LabelForId(const std::wstring& id);

// 读一个文件的若干属性值，按 ids 顺序输出等长文本数组（取不到 = 空串）。
// **只能在后台线程调**：每次调用要开一个属性存储，是 I/O + COM。
// 空目录/非文件系统路径不会进来（调用方已判过 contentOk_）。
void ReadValues(const std::wstring& path, const std::vector<std::wstring>& ids,
                std::vector<std::wstring>* out);

}  // namespace customlist
