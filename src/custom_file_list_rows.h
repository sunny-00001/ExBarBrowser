// 自绘文件列表：行模型（分组）的类型与不变量。
//
// 【为什么单独一个头】分组不是"绘制时多画一条标题"，而是**另一套行序列**。
// 关分组时 rows_ 与 items_ 一一对应（所有既有行为逐字节等价）；开分组时每组
// 的 GroupHeader 行插在组首。绘制 / 命中 / 滚动 / 键盘统一改走 rows_，于是
// "分组"只影响行序列怎么生成，不污染其它任何逻辑。
//
// 【为什么不在 custom_file_list.h 里定义】那个文件已经顶在 500 行记账线上，
// 两个结构体带注释要二十来行；而它们的消费者（paint / actions / input / rows）
// 各自只需要类型本身，不需要类定义。
//
// 【出处】照 Files（files-community/Files）的 UpdateCollectionViewSource：
// 那边分组也是"换一套数据源"（GroupedCollection vs 扁平集合），列表只渲染
// 它拿到的那串东西，分组头只是那串东西里的一种元素。详见
// docs/CUSTOM-FILE-LIST-2026-11-29.md §18.3。
#pragma once
#include <string>
#include <vector>

namespace customlist {

// 一行。行序列的元素只有三种：文件项、分组头、展开出来的子项（含占位行）。
// 用 kind 而不是"itemIndex 为 -1 就是组头"这类隐式约定 —— 后者在插入新字段时
// 会静默失效。
struct Row {
    enum class Kind : int { Item = 0, GroupHeader, Child };
    Kind kind = Kind::Item;
    int itemIndex = -1;    // Kind::Item：items_ 下标
    int groupIndex = -1;   // Kind::GroupHeader：groups_ 下标
    // Kind::Child：展开树节点下标（见 custom_file_list_tree.h）。**子项行不是
    // items_ 的成员**：它在别的目录里，shell 的选中模型装不下它 —— 所以子项行
    // 不可被选中，只承载"展开/折叠 + 双击打开"两件事。这正是给它单独一个 kind
    // 而不是塞进 itemIndex 的理由：任何"点到的行 = items_ 下标"的旧假设都会在
    // 这里被编译器/断言挡住，而不是静默取到错的那一项。
    int nodeIndex = -1;
};

// 一个组。count 是组内项数（折叠时也照实报，用于显示"名称 (12)"）。
// collapsed 是**本次重建时**从 Prefs().collapsedGroups 恢复出来的结果，
// 不是独立真相 —— 真相按组标签存在 Prefs 里（重排/刷新后下标会变，标签不会）。
struct Group {
    std::wstring label;
    int count = 0;
    bool collapsed = false;
};

// ---- 档位互转（config.groupBy ↔ 本层分组档位）----
//
// 【两边不同源，不能直接赋值】config.groupBy 是 shell 视图的口径（见
// shell_ops::SetGroup 的注释：0 无 / 1 类型 / 2 日期 / 3 大小），本层多两档
// （名称、状态），而且档序也不一样 —— 直接赋值会把"按类型分组"变成"按名称分组"。
//
//   本层  0 不分组  1 名称  2 修改日期  3 类型  4 大小  5 状态
//   config 0 无             2 日期     1 类型  3 大小
//
// 档数只有这一处定义：菜单文案数组（columns.cpp）、读盘夹取（config_io.cpp）
// 都以它为界，加档时漏改任何一处都会被 static_assert 或越界夹取挡住。
constexpr int kGroupKeyCount = 6;
constexpr int kGroupKeyMax = kGroupKeyCount - 1;
//
// 没有对应档的（名称、状态）写回 0：shell 那边宁可"不分组"，也不要分组到错的
// 维度上 —— 用户开回 shell 模式时看到的是整齐的列表，而不是按名称分的组。
int GroupKeyFromConfig(int groupBy);
int ConfigGroupByFromKey(int key);

// ---- 与 config.groupBy 的收敛 ----
//
// 【为什么要收敛】`view.group` 命令、配置文件、AI/命令面板都直接改 config.groupBy，
// 而自绘层盖住 shell 之后看不到 shell 的分组结果。不跟随的表现是"命令返回 ok、
// 界面一个字不变"—— 这正是本工程反复出现的假成功。
//
// 【为什么要哨兵】本层改分组时会回写 config；没有"上次写出的值"这个哨兵，
// "名称分组 → config 写 0（无对应档）"会在下一拍被读回来当成"不分组"，
// 用户刚选的档位自己消失。哨兵是**进程级**的：config 与 Prefs 都是全局唯一，
// 两个窗格共用同一对值，没有 per-window 语义。
//
// SyncGroupFromConfig：config 变了就把档位搬进 Prefs，返回 true = 变了。
// PublishGroupToConfig：本层改完档位后调用，回写 config 并记下写出的值。
bool SyncGroupFromConfig();
void PublishGroupToConfig(int key);

}  // namespace customlist
