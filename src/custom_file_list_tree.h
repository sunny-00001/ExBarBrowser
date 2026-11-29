// 自绘文件列表：行内展开树（可折叠按钮 / inline expand）。
//
// 【这是什么】详细信息档下，文件夹行左侧有一个折叠按钮（chevron）：点它就在
// **原地**把该文件夹的子项展开成下面若干行，再点收起。子项自己也是行，文件夹
// 子项还带自己的按钮 —— 于是它是一棵树，不是"一层预览"。参照物：
//   · Directory Opus —— 序号列（#）右侧的展开三角、层级缩进、子项不参与本目录选中；
//   · Pulse —— src/ui/details_tree_rows.h 的 DetailsTreeRow{depth, expandable,
//     expanded, kind=Entry/Loading/Empty/Failed/More} 与 ui_pane_list.cpp 的
//     TreeChevronAt 命中；**每一行都预留按钮槽**，所以展开不会让整列横向位移。
//
// 【为什么不塞进 Row】Row 是"行序列的元素"，它只需要知道"这一行指向哪个节点"。
// 节点的内容（子项数据、展开状态、还有多少没展示）是另一件事，而且只有本模块与
// 绘制需要。更硬的理由：custom_file_list.h 顶在 500 行记账线上，Node 放进去
// 立刻多一条欠账（见 docs/CUSTOM-FILE-LIST-2026-11-29.md §25.5）。
//
// 【状态为什么按 view 指针登记】与 custom_file_list_async.h / drop.cpp 的
// Registry 同一范式：双栏下每个窗格各有一棵树，做成成员要动类布局。表只在
// UI 线程读写，不需要锁。
//
// 【展开状态不落盘，换目录即清】资源管理器也不跨会话记住"这个文件夹在列表里
// 是展开的"。落盘会带来两个真问题：① 回目录时一帧里几十个已展开的目录要同时
// 重新枚举；② 配置 schema 要加字段并迁移。分组折叠（Prefs::collapsedGroups）
// 落盘是因为它是**视图偏好**；行内展开是**导航过程中的临时状态**，两者不同源
// 是对的。刷新（ReloadAfterExternalChange）**不清**展开状态 —— 见 TreeReload。
#pragma once
#include "custom_file_list.h"
#include "custom_file_list_tree_geom.h"  // 缩进/按钮槽算术（可单测）

#include <array>
#include <string>
#include <vector>

namespace customlist {

// 一行树节点是什么。Entry 是真子项；其余三种是占位行（Pulse 的四态去掉 Loading：
// 本模块同步枚举、有上限，不存在"还在读"的中间态）。
enum class NodeKind : int {
    Entry = 0,   // 一个真实子项
    Empty,       // 目录是空的
    Failed,      // 枚举失败（无权限 / 刚被删 / 不是文件系统目录）
    More,        // 还有更多子项没展示，点一下再放一批
};

// 展开树的一个节点。
struct Node {
    NodeKind kind = NodeKind::Entry;
    // 0 = 顶层项的直接子项。缩进量 = (depth + 1) * kTreeIndent96（见 TreeShift）。
    int depth = 0;
    int item = -1;          // Entry：子项池下标（用 NodeItem 取，不要自己算）
    int ownerItem = -1;     // 所属顶层项：items_ 下标
    int total = 0;          // More：这个目录一共有多少子项
    int shown = 0;          // More：已经展示了多少
    bool expanded = false;  // Entry 且是文件夹：此刻展开着吗
    // Empty / Failed / More：这是哪个目录的占位行（点"显示更多"要回到那个目录）。
    std::wstring dir;
};

// 一个目录一次放多少子项。Pulse 是 100；这里 200 是"同步枚举"的预算 —— 200 项
// 的枚举 + 装饰在毫秒级，2000 项会明显卡一下。
constexpr int kTreeBatch = 200;

// ---- 生命周期 ----
//
// TreeReset：换目录 / 销毁时清空（展开集合与子项缓存一起丢）。
// TreeReload：只丢子项缓存、保留展开集合 —— 外部改动重载（拖入/删除/下载完）
// 之后重新读盘，但用户展开的那几个文件夹还是展开的。
void TreeReset(const CustomFileListView* view);
void TreeReload(const CustomFileListView* view);

// TreeBeginBuild：RebuildRows 开头调。节点池与子项池是**派生数据**，每次重建
// 行序列都从头生成；这个调用把上一轮的丢掉。
void TreeBeginBuild(const CustomFileListView* view);

// AppendChildRows：为一个顶层项追加它展开出来的行（没有展开就一行不加）。
// 子项数据第一次用到时才枚举并缓存，之后走缓存。
void AppendChildRows(const CustomFileListView* view, int ownerItem,
                     const CustomFileListView::Item& it, std::vector<Row>* rows);

// ---- 查询 ----
bool IsExpanded(const CustomFileListView* view, const std::wstring& path);
const Node* NodeAt(const CustomFileListView* view, int nodeIndex);
const CustomFileListView::Item* NodeItem(const CustomFileListView* view, const Node& n);
// 节点指向的路径；非 Entry 返回空串。
std::wstring TreeNodePath(const CustomFileListView* view, int nodeIndex);

// ---- 交互 ----
// 折叠/展开一个文件夹（chevron 点击、键盘左右键共用）。内部重建行序列、夹取
// 滚动并重绘。**不碰选中**：点按钮不改变选中，是资源管理器/DOpus 一致的约定。
bool ToggleFolder(CustomFileListView* view, const std::wstring& path);

// 点在这个位置的折叠按钮上吗？是则返回行号，否则 -1。命中区 = 整行高的槽宽，
// 比画出来的箭头宽（Pulse 的 TreeChevronAt 同样放宽 3dip）—— 箭头本身只有
// 10px，按图形命中等于要求用户拿鼠标点中一个小字。
int ChevronRowAt(const CustomFileListView& view, const Theme& t, POINT pt);

// 单击一行子项：Entry 文件夹 = 折叠/展开；More = 再放一批；占位行 = 吃掉点击。
// 返回 true = 已消费（调用方不要再走选中/框选那条路）。
bool ClickTreeNode(CustomFileListView* view, int row);

// 单击落在"行内展开"相关的行上吗？返回 true = 已消费。收口三件事：
//   ① 顶层文件夹行的折叠按钮（chevron）→ 只切展开，**不动选中**（资源管理器与
//      DOpus 都是这个约定：点箭头却把选中跳走是最容易挨骂的一类"顺手"）；
//   ② 子项行 → ClickTreeNode。子项不是 items_ 的成员，落进"空白"分支会清空
//      选中并起框选，看起来像"点了一下子项，上面选中的文件全没了"；
//   ③ 其余（普通项行、组头）→ false，交回调用方。
// 这三条为什么收在一处：漏掉任何一条的表现都是"点一下，选中莫名没了"，
// 而它们的判据又都在本模块（行种类 / 节点种类 / chevron 几何）。
bool HandleTreeRowClick(CustomFileListView& view, const Theme& t, int row, POINT pt);

// ---- 绘制 ----
// 画一行子项/占位行。cols 与 idxCell 由调用方从 Columns()/IndexColumnRect()
// 取来传进来 —— 几何只有那两处真相，本函数不自己算列宽。
void PaintNodeRow(HDC dc, const Theme& t, const CustomFileListView& view, const Node& n,
                  const RECT& row,
                  const std::vector<RECT>& cols,
                  const RECT& idxCell, bool hovered);

}  // namespace customlist
