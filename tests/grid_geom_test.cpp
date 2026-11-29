// 网格几何的纯函数自测：不碰窗口/GDI，只验 LayoutForMode 的排布不变量。
// 单独一份，因为 tests/run_all.sh 在本机缺 RoGetActivationFactory 链接符号（既有环境问题）。
#include <cstdio>
#include <cstdlib>

#include "custom_file_list_grid.h"

static int g_fail = 0;
static void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL  %s\n", what);
        ++g_fail;
    }
}

int main() {
    using namespace customlist;
    const int kDpi = 120;          // 125%
    const int kAvail = 819;        // 实测内容区宽

    // ---- 不变量 1：格宽不小于"图标 + 左右 inset" ----
    for (int m = 0; m < kViewStyleCount; ++m) {
        const GridLayout g = LayoutForMode(m, kDpi, kAvail);
        if (!g.valid || g.kind == ViewKind::List || g.kind == ViewKind::Tile ||
            g.kind == ViewKind::Content)
            continue;
        const int inset = MulDiv(kGridInsetDip96, kDpi, 96);
        Check(g.cellW >= g.iconPx + 2 * inset, "格宽 ≥ 图标 + 2*inset");
    }

    // ---- 不变量 2：N 列 + gap 必须装得进可用宽度 ----
    for (int m = 0; m < kViewStyleCount; ++m) {
        const GridLayout g = LayoutForMode(m, kDpi, kAvail);
        if (!g.valid) continue;
        const int used = g.originX + g.perRow * g.cellW + (g.perRow - 1) * g.gapX;
        Check(used <= kAvail, "列宽合计 + 留白 ≤ 可用宽度");
    }

    // ---- 不变量 3：originX 让整行居中（左右余量差 ≤ 1px 的舍入）----
    {
        const GridLayout g = LayoutForMode(1, kDpi, kAvail);   // 大图标
        const int rightSlack = kAvail - (g.originX + g.perRow * g.cellW +
                                         (g.perRow - 1) * g.gapX);
        Check(std::abs(g.originX - rightSlack) <= 1, "大图标档行居中（左右余量相等）");
    }

    // ---- 不变量 4：cellH 是行距 = boxH + gapY（RowHeight 依赖它）----
    for (int m = 0; m < kViewStyleCount; ++m) {
        const GridLayout g = LayoutForMode(m, kDpi, kAvail);
        if (!g.valid) continue;
        Check(g.cellH == g.boxH + g.gapY, "cellH == boxH + gapY");
    }

    // ---- 不变量 5：格子矩形之间的间距恰好是 gapX（相邻两格）----
    {
        const GridLayout g = LayoutForMode(1, kDpi, kAvail);
        const RECT a = GridCellRect(g, 0, 0, 0, 0, 0, kAvail);
        const RECT b = GridCellRect(g, 0, 1, 0, 0, 0, kAvail);
        Check(b.left - a.right == g.gapX, "相邻格子间距 == gapX");
        const RECT c = GridCellRect(g, 1, 0, 0, 0, 0, kAvail);
        Check(c.top - a.bottom == g.gapY, "相邻行间距 == gapY");
    }

    // ---- 不变量 6：命中与绘制同源（格子中心必须命中自己）----
    {
        const GridLayout g = LayoutForMode(1, kDpi, kAvail);
        for (int i = 0; i < 12; ++i) {
            const POINT pt = CellCenterOfItem(g, i, 0, 0, 0, kAvail);
            int item = -1;
            const bool hit = GridItemAt(g, pt, 0, 0, 0, kAvail, 12, &item, nullptr, nullptr);
            Check(hit && item == i, "格子中心命中自己");
        }
    }

    // ---- 不变量 7：gap 不属于任何项（点缝不选中）----
    {
        const GridLayout g = LayoutForMode(1, kDpi, kAvail);
        const RECT a = GridCellRect(g, 0, 0, 0, 0, 0, kAvail);
        POINT gapPt{a.right + g.gapX / 2, (a.top + a.bottom) / 2};
        int item = -1;
        Check(!GridItemAt(g, gapPt, 0, 0, 0, kAvail, 12, &item, nullptr, nullptr),
              "格子间隙不命中任何项");
    }

    // ---- 不变量 8：列表档行高就是表里的 24（不能走 icon_grid 反算）----
    {
        const GridLayout g = LayoutForMode(4, 96, kAvail);
        Check(g.valid && g.boxH == 24, "列表档行高 = 24（96 DPI 基准）");
        Check(g.gapX == 0 && g.padX == 0, "列表档无 gap / 无行留白");
    }

    // ---- 不变量 9：平铺/内容铺满整行 ----
    for (int m : {6, 7}) {
        const GridLayout g = LayoutForMode(m, kDpi, kAvail);
        Check(g.valid && g.perRow == 1 && g.cellW == kAvail, "平铺/内容铺满整行");
    }

    // ---- 不变量 10：DPI 翻倍时格宽与图标同步放大（钳 256）----
    {
        const GridLayout a = LayoutForMode(1, 96, kAvail);
        const GridLayout b = LayoutForMode(1, 192, kAvail);
        Check(b.iconPx >= a.iconPx, "DPI 升高图标不变小");
        Check(b.iconPx <= kMaxShellIconPx, "图标不超过 shell 上限 256");
    }

    std::printf(g_fail ? "grid_geom_test: %d FAIL\n" : "grid_geom_test: all PASS\n", g_fail);
    return g_fail ? 1 : 0;
}
