// 行内展开树（可折叠按钮）的几何契约自测。
//
// 【测什么】只测**纯算术**那两件事：缩进量与折叠按钮槽的横向区间。它们不是
// 无关紧要的细节 —— 绘制（PaintRows / PaintNodeRow 画箭头）与命中
// （ChevronRowAt 判"点没点到按钮"）都调这两个函数，一旦两处各算一套，就会
// 出现"看得到箭头、点不到箭头"或者反过来。这条纪律没法靠代码审查长期保住
// （下一个人只会觉得"这里重算一下更清楚"），只能靠机械判据。
//
// 【为什么不测展开后的行序列】那段逻辑要一个真的 CustomFileListView（枚举、
// 图标、shell 属性全在 UI 线程上），属于集成测试的范畴。这里只钉住"算错就会
// 静默错位"的那一层。
//
// 【为什么能独立编】被测的两条算术放在 custom_file_list_tree_geom.h（纯 inline、
// 只依赖 theme.h），不拖 CustomFileListView 与 shell 依赖 —— 于是这个测试**不链接
// 任何 src/*.cpp**，跑起来也不碰桌面、不碰窗口。
//
// 编译（在 ExBarBrowser/ 下）：
//   clang++ -std=c++20 -O1 -DUNICODE -D_UNICODE -DWINVER=0x0A00 \
//     -D_WIN32_WINNT=0x0A00 -D_WIN32_IE=0x0A00 -Isrc -static \
//     tests/cfl_tree_geom_test.cpp -o tmp_tests/cfl_tree_geom.exe
// 或直接：bash tests/run_all.sh cfl_tree_geom
#include <cstdio>

#include "custom_file_list_tree_geom.h"
#include "theme.h"

namespace {

int g_fail = 0;

void Check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

// 只用到 dpi，其余令牌留零值即可 —— S() 就是 MulDiv(px, dpi, 96)。
Theme MakeTheme(int dpi) {
    Theme t;
    t.dpi = dpi;
    return t;
}

void TestShift(const Theme& t, int dpi) {
    std::printf("缩进量 @%ddpi\n", dpi);
    // 顶层项（depth = -1）不缩进：它就是"按钮槽 + 图标"那一层，子项从它右边开始。
    Check(customlist::TreeShift(t, -1) == 0, "depth=-1（顶层项）缩进为 0");
    // 第一层子项缩一格，第二层两格 —— 单调递增且步长恒定，层级才看得出来。
    const int one = customlist::TreeShift(t, 0);
    const int two = customlist::TreeShift(t, 1);
    Check(one > 0, "depth=0（第一层子项）缩进 > 0");
    Check(two - one == one, "每层缩进步长恒定（depth1 - depth0 == depth0）");
    Check(one == t.S(customlist::kTreeIndent96), "缩进步长 == S(kTreeIndent96)");
    // 最深一层也不能把名称列吃光：缩进 + 图标必须装得进名称列下限
    // （CustomFileListView::MinWidth96(kName) = 90dip）。这条不等式就是
    // kTreeMaxDepth 的取值依据 —— 改大它，这里先红，而不是等到用户把树
    // 展开到那一层、发现名字连一个图标都放不下。
    //
    // 【口径】depth 从 0 起，递归判据是 `depth < kTreeMaxDepth`，所以真正被画出来的
    // 最深一层是 depth == kTreeMaxDepth（它画出但不递归）。这里以前写的是
    // `kTreeMaxDepth - 1`，少算一层，正好把"5 层实际缩进 84dip"的越界盖住。
    const int deepest = customlist::TreeShift(t, customlist::kTreeMaxDepth);
    const int icon = t.S(16);   // Theme::iconSmall96
    Check(deepest + icon <= t.S(90), "最深一层：缩进 + 图标 <= 名称列下限（90dip）");
}

void TestChevronSpan(const Theme& t, int dpi) {
    std::printf("折叠按钮槽 @%ddpi\n", dpi);
    const int nameLeft = 240;
    const int pad = t.S(8);
    const int slot = t.S(customlist::kTreeSlot96);
    int l0 = 0, r0 = 0, l1 = 0, r1 = 0;
    customlist::TreeChevronSpan(nameLeft, pad, slot, 0, &l0, &r0);
    customlist::TreeChevronSpan(nameLeft, pad, slot, customlist::TreeShift(t, 1), &l1, &r1);
    // 槽宽恒定：这是"展开/收起时整列横向不动"的全部依据 —— 槽窄一点，子项的
    // 图标就会和父行的图标错开半格，看起来像两套缩进规则。
    Check(r0 - l0 == slot, "槽宽 == S(kTreeSlot96)");
    Check(r1 - l1 == slot, "缩进后槽宽不变");
    // 槽随缩进整体右移，且位移量正好等于缩进量（不多不少）。
    Check(l1 - l0 == customlist::TreeShift(t, 1), "槽位移 == 缩进量");
    // 槽左缘在名称列起点右侧（含 pad）：不能压住名称列左边框/序号列。
    Check(l0 >= nameLeft + pad, "槽左缘不越过名称列起点 + pad");
    // 槽右缘必须让出图标位置：箭头槽与图标不能重叠，否则箭头会盖在文件夹图标上。
    Check(r0 <= l0 + slot, "槽右缘 == 槽左缘 + 槽宽");
}

}  // namespace

int main() {
    std::printf("== 行内展开树几何 ==\n");
    for (const int dpi : {96, 120, 144, 192}) {
        const Theme t = MakeTheme(dpi);
        TestShift(t, dpi);
        TestChevronSpan(t, dpi);
    }
    std::printf(g_fail == 0 ? "全部通过\n" : "%d 项失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
