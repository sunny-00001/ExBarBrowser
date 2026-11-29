// 自绘文件列表：网格几何实现（见 custom_file_list_grid.h 的设计说明）。
#include "custom_file_list_grid.h"

namespace customlist {

namespace {

// 名称块下方 2px（Pulse 的 kIconGridChromeDip 尾项）。其余排布常量都在头文件里，
// 因为绘制层（图标槽 / 名称区）也要用同一组值。
constexpr int kGridChromeDip = 2;

int S(int dip96, int dpi) { return MulDiv(dip96, dpi > 0 ? dpi : 96, 96); }

}  // namespace

GridLayout LayoutForMode(int mode, int dpi, int availW) {
    GridLayout g;
    if (mode < 0 || mode >= kViewStyleCount) mode = 5;
    const ViewStyle& st = kViewStyles[mode];
    g.kind = st.kind;
    g.textLines = st.textLines;
    if (st.kind == ViewKind::Details) return g;   // valid=false：走既有列布局

    const int d = dpi > 0 ? dpi : 96;
    // 钳到 256：这是 IShellItemImageFactory 能给的最大图标（jumbo）。再往上
    // 只会拿到 256 位图拉大，糊且白费内存。150%/200% 下 96 DIP 会超过 256，
    // 所以钳制对每个档位都生效，不只是超大图标。
    g.iconPx = std::min(kMaxShellIconPx, std::max(1, S(st.iconPx96, d)));
    const int width = std::max(1, availW);
    const int lines = std::max(1, st.textLines);
    const int inset = S(kGridInsetDip96, d);
    const int nameGap = S(kGridNameGapDip96, d);
    // 名字块高：lines*18 + 2（Pulse 的 IconGridNameBlockDip）。
    const int nameBlock = lines * S(kGridNameLineDip, d) + S(kGridChromeDip, d);

    if (st.cellW96 == 0) {
        // 平铺/内容：一项占满整行（信息在图标右侧横排）。这两档是"行列表"
        // 而不是图标网格，没有 gap / 行留白 / 余量吸收。
        g.cellW = width;
        g.boxH = std::max(1, S(st.cellH96, d));
        g.cellH = g.boxH;
        g.perRow = 1;
        g.valid = true;
        return g;
    }

    if (st.kind == ViewKind::List) {
        // 列表档是"固定格宽的多列行"，**不是**图标网格：格子 180×24（96 DPI 基准），
        // 图标与名称横排。它不能走下面的 icon_grid —— 那里 boxH 由
        // inset+icon+nameGap+名字块 反算（小图标档会算成 54 高），而列表档的行高
        // 就是表里的 24。少了这个分支，列表档会突然变成"两行高的稀疏格子"。
        g.cellW = std::max(1, S(st.cellW96, d));
        g.boxH = std::max(1, S(st.cellH96, d));
        g.cellH = g.boxH;
        g.perRow = std::max(1, width / g.cellW);
        g.valid = true;
        return g;
    }

    // ---- 图标网格族（超大/大/中/小图标）：按 Pulse 的 icon_grid 算 ----
    // 可见格高 = inset + iconPx + nameGap + 名字块 + 2（与 Pulse 逐项对齐，
    // 也与档位表里的 cellH96 恒等 —— 表里那几个数就是这么反推出来的）。
    g.boxH = inset + g.iconPx + nameGap + nameBlock + S(kGridChromeDip, d);

    const int pad = S(kGridMarginDip, d);
    const int gapX = S(kGridGapXDip, d);
    const int gapY = S(kGridGapYDip, d);
    const int avail = std::max(1, width - 2 * pad);

    // 格宽下限 = max(图标 + 左右 inset, 名称装得下)。**不再取档位表的 cellW96**：
    // 那个值是"旧模型下的格子宽"（如超大档 288 = 256+32），把它当下限会让
    // 每格白白多出几十像素，列数被算少、余量全堆在格子内部。图标像素与
    // minCell 才是真正的约束（Pulse 同口径）。
    const int minCell = S(lines >= 2 ? kGridMinCellDip : kGridMinCell1LineDip, d);
    const int cell0 = std::min(avail, std::max(1, std::max(g.iconPx + 2 * inset, minCell)));

    // 含 gap 的除法：N 列需要 N*cell0 + (N-1)*gapX ≤ avail。旧写法 `width/cellW`
    // 不含 gap，会把本可容纳的最后一列算丢。
    g.perRow = std::max(1, (avail + gapX) / std::max(1, cell0 + gapX));
    const int n = g.perRow;
    const int spare = std::max(0, avail - n * cell0 - (n - 1) * gapX);
    // 余量优先给格子吸收（上限 16 DIP），剩下才留白 ⇒ 宽窗口下格子变宽而不是右侧留空。
    g.cellW = cell0 + std::min(S(kGridMaxFillDip, d), spare / n);
    const int used = n * g.cellW + (n - 1) * gapX;
    g.originX = pad + std::max(0, (avail - used) / 2);   // 行居中
    g.originY = S(kGridTopDip, d);                       // 首行上方留白
    g.padX = pad;
    g.gapX = gapX;
    g.gapY = gapY;
    g.cellH = g.boxH + gapY;   // 行距（RowHeight()/滚动/VisibleRows 都用它）
    g.valid = true;
    return g;
}

int GridRowCount(const GridLayout& g, int itemCount) {
    if (!g.valid) return std::max(0, itemCount);
    if (itemCount <= 0) return 0;
    return (itemCount + g.perRow - 1) / g.perRow;
}

RECT GridCellRect(const GridLayout& g, int row, int col, int left, int top, int scrollRow,
                  int availW) {
    // 详细档退化：整行一块（与旧行为一致，调用方只在 !valid 时用它做兜底）。
    RECT rc{left, top, left + availW, top + (g.boxH > 0 ? g.boxH : g.cellH)};
    if (!g.valid || g.perRow <= 0) return rc;
    const int pitchX = g.cellW + g.gapX;
    const int pitchY = g.cellH;   // cellH 已经是行距（含 gapY）
    const int x = left + g.originX + col * pitchX;
    const int y = top + g.originY + (row - scrollRow) * pitchY;
    rc.left = x;
    rc.top = y;
    rc.right = std::min(x + g.cellW, left + availW);
    rc.bottom = y + g.boxH;
    return rc;
}

bool GridItemAt(const GridLayout& g, POINT pt, int left, int top, int scrollRow, int availW,
                int itemCount, int* outItem, int* outRow, int* outCol) {
    if (!g.valid || g.perRow <= 0 || itemCount <= 0) return false;
    if (pt.y < top) return false;
    const int pitchX = std::max(1, g.cellW + g.gapX);
    const int pitchY = std::max(1, g.cellH);
    const int gridX = pt.x - (left + g.originX);
    const int gridY = pt.y - top - g.originY;
    if (gridX < 0 || gridY < 0) return false;
    const int col = gridX / pitchX;
    const int row = scrollRow + gridY / pitchY;
    if (col < 0 || col >= g.perRow || row < 0) return false;
    // 落在格子可见区外（gap / 行留白 / 末列右侧余量）不算命中。gap 是显式量，
    // 必须判 —— 否则"点格子之间的缝也选中一项"。Pulse 的 HitTest 同口径：
    // gaps between cells and below the last row belong to no item。
    if (gridX - col * pitchX >= g.cellW) return false;
    if (gridY - (gridY / pitchY) * pitchY >= g.boxH) return false;
    const int item = row * g.perRow + col;
    if (item < 0 || item >= itemCount) return false;
    if (outItem) *outItem = item;
    if (outRow) *outRow = row;
    if (outCol) *outCol = col;
    return true;
}

int GridRowOfItem(const GridLayout& g, int itemIndex) {
    if (itemIndex < 0) return -1;
    if (!g.valid) return itemIndex;
    return itemIndex / std::max(1, g.perRow);
}

POINT CellCenterOfItem(const GridLayout& g, int itemIndex, int left, int top, int scrollRow,
                       int availW) {
    POINT pt{left, top};
    if (!g.valid || g.perRow <= 0 || itemIndex < 0) return pt;
    const RECT c = GridCellRect(g, itemIndex / g.perRow, itemIndex % g.perRow, left, top,
                                scrollRow, availW);
    pt.x = (c.left + c.right) / 2;
    pt.y = (c.top + c.bottom) / 2;
    return pt;
}

std::vector<int> RangeIndices(const GridLayout& g, int a, int b, int itemCount) {
    std::vector<int> out;
    const int n = std::max(0, itemCount);
    if (a < 0 || b < 0 || a >= n || b >= n) return out;
    const int lo = std::min(a, b);
    const int hi = std::max(a, b);
    if (!g.valid || g.perRow <= 1) {
        for (int i = lo; i <= hi; ++i) out.push_back(i);
        return out;
    }
    const int rowA = a / g.perRow, colA = a % g.perRow;
    const int rowB = b / g.perRow, colB = b % g.perRow;
    const int r0 = std::min(rowA, rowB), r1 = std::max(rowA, rowB);
    const int c0 = std::min(colA, colB), c1 = std::max(colA, colB);
    for (int r = r0; r <= r1; ++r) {
        for (int c = c0; c <= c1; ++c) {
            const int i = r * g.perRow + c;
            if (i >= 0 && i < n) out.push_back(i);  // 末行不满时自然截断
        }
    }
    return out;
}

}  // namespace customlist
