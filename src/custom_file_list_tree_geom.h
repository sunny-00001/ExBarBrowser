// 自绘文件列表：行内展开树的**几何算术**（不依赖视图对象，可单测）。
//
// 【为什么单独一个头】这两条算术有三个消费者，而且分属两个层：
//   绘制（PaintRows 画顶层项的箭头 / PaintNodeRow 画子项的箭头）、
//   命中（ChevronRowAt 判"点没点到按钮"）、
//   单测（tests/cfl_tree_geom_test.cpp，只 include 本头 + theme.h）。
// 前两者必须共用同一份，否则会"看得到箭头、点不到箭头"；第三者要能编译，
// 就不能让这些函数跟着 CustomFileListView 走 —— 那个头会把整个控件、shell
// 依赖、图标缓存全拖进链接。
//
// 【出处】Pulse 的 TreeOffsetDip / TreeChevronAt（src/app/details_tree.h 与
// src/ui/ui_pane_list.cpp）是同一套模型：缩进按 depth 线性增长、按钮槽宽恒定。
#pragma once
#include "theme.h"

namespace customlist {

// ---- 几何常量（96 DPI；一律经 Theme::S 换算）----
//
// 按钮槽**每一行都预留**（含不是文件夹的行）：展开时子项往右缩进，而父行自己
// 一动不动 —— 列表横向不位移，用户的眼睛不用重新找列。这是 Pulse 的做法，
// 也是"点一下就整列跳一下"那种实现最容易挨骂的地方。
constexpr int kTreeSlot96 = 14;
// 每层缩进。与槽同宽：层级靠"递进"表达，不需要更宽。
constexpr int kTreeIndent96 = 14;
// 最深几层。**由名称列下限反推，不是拍脑袋**：缩进到最深一层时，
// 「缩进 + 图标」必须还装得进名称列下限（CustomFileListView::MinWidth96(kName)
// = 90dip），否则那一层的名字连一个图标都放不下 —— 用户展开到那儿只会看到
// 一片被裁掉的字。
//
// 【口径】depth 从 0 起（第一层子项 = 0），所以这里是**最大 depth 值**，
// 能画出来的层数 = kTreeMaxDepth + 1。递归判据是 `depth < kTreeMaxDepth`，
// 于是 depth == kTreeMaxDepth 的节点会被画出来但不再递归。
// 5 层 × 14dip = 70dip，加 16dip 图标 = 86dip，还剩 4dip 给文字 ⇒ kTreeMaxDepth = 4。
//
// 【踩过】这里曾写 5，注释却按"5 层"算（5×14=70）。实际最深层是 depth=5、
// 缩进 6×14=84，加图标 100dip > 90dip，名称列被压成负宽度；单测当时按
// `kTreeMaxDepth - 1` 算最深一层，正好把这条掩盖过去。现在单测按
// `kTreeMaxDepth` 算（就是真正画出来的最深那层），改大这里立刻红。
constexpr int kTreeMaxDepth = 4;

// 一行的缩进量（物理像素）。depth = -1 = 顶层项（不缩）。
inline int TreeShift(const Theme& t, int depth) {
    return depth < 0 ? 0 : t.S(kTreeIndent96) * (depth + 1);
}

// 折叠按钮槽的横向区间（绝对 x）。绘制箭头与命中判定共用这一份算术。
// pad 传 CustomFileListView::TextPadding()（同一个 96DPI 口径，不要在这里再乘一次）。
inline void TreeChevronSpan(int nameColLeft, int pad, int slot, int shift, int* left,
                            int* right) {
    *left = nameColLeft + shift + pad;
    *right = *left + slot;
}

}  // namespace customlist
