// 自绘文件列表：图标/列表/平铺/内容档的网格几何（纯计算，不碰窗口/GDI）。
//
// 【为什么单独一层】详细信息档的列宽/行高在 Columns()/RowHeight() 里算，命中与
// 绘制共用那一份。其余 7 档是另一套几何：按格子排布、一个物理行放多个文件。
// 两套几何如果各写在 paint/actions 里，迟早出现"看到的格子"和"点到的项"错位
// （与列头三段分区曾经踩过的坑同型）。这里把格子的算账收成纯函数：
//   · 绘制读 CellRect / LayoutForMode；
//   · 命中读 GridItemAt；
//   · 滚动读 GridRowCount / GridRowOfItem。
// 三者共用一个 GridLayout 值，没有第二套算术。
//
// 【图标尺寸的真话】iconPx 就是**图标会被画成这么大**：48px 起走
// ico::Sized（IShellItemImageFactory，SIIGBF_ICONONLY）按请求尺寸取真位图，
// 16/32 仍走系统缓存（ico::CachedEx）。此前这里写的是"槽是上限、不放大"，
// 于是 96/256 的格子画的还是 32px 图标 —— 切档只有格子变大、图标一动不动，
// 用户看到的就是"视图模式没反应"。
//
// 【格子怎么排 —— 2026-11-29 第二轮】图标画多大只是第一层；格子怎么排是第二层。
// 此前这里写的是 `perRow = width / cellW`（cellW 是表里的固定值），于是：
//   · 没有行左右留白（margin 8）⇒ 第一列图标顶到边框；
//   · 没有格子间距（gapX 6 / gapY 2）⇒ 余量全堆在格子内部，相邻图标空出上百像素；
//   · 没有余量吸收（maxFill 16）⇒ 宽窗口下格子宽固定，右侧一大片空；
//   · 没有行居中（originX）⇒ 末列右侧余量与左侧不对称；
//   · 除法不含 gap ⇒ 本可容纳的最后一列被算丢。
// 现在逐行照 Pulse 的 icon_grid（src/ui/view_layout.cpp:284-315）算：
//   cell0 = min(avail, max(iconPx + 2*inset, minCell90))
//   cols  = max(1, (avail + gapX) / (cell0 + gapX))          ← 含 gap 的除法
//   spare = max(0, avail - cols*cell0 - (cols-1)*gapX)
//   cellW = cell0 + min(maxFill16, spare/cols)               ← 余量优先给格子吸收
//   used  = cols*cellW + (cols-1)*gapX
//   originX = pad + max(0, (avail - used)/2)                 ← 剩下的整行居中
//   pitchX  = cellW + gapX；pitchY = boxH + gapY
//
// 【cellH 是行距，不是格高】RowHeight() 直接返回 cellH，滚动 / VisibleRows() /
// RowFromPoint() 全都拿它当行距用。所以这里让 cellH = 可见格高 + gapY，
// 另存 boxH 给 GridCellRect 画可见格子。混用的后果是"滚到底停在半行"。
//
// 【kMaxShellIconPx】IShellItemImageFactory 能给的最大图标就是 256（jumbo）。
// 与 viewmode::kMaxIconPx 同值但**不是同一个概念**：那个是 Ctrl+滚轮的缩放上限，
// 这个是 shell 的能力上限。超过它只会拿到 256 位图拉大，糊且白费内存。
#pragma once
#include "common.h"

namespace customlist {

// 自绘滚动条宽度（96 DPI 基准）。网格算每行能放几项时要扣掉它，
// 否则"滚动条出现 → 每行多挤一项 → 更不需要滚动条"会来回抖。
constexpr int kScrollWidth96 = 12;

// shell 图像工厂（IShellItemImageFactory）能给的最大图标边长。
constexpr int kMaxShellIconPx = 256;

// 序号槽宽（96 DPI 基准）。**全视图档共用一份**：详细信息档的固定 `#` 列
// （IndexColumnWidth）与网格/列表/平铺/内容档的每格序号都必须用同一个数 ——
// DOpus 的 `#` 列是跨视图的（图标档每个图标左上角也有序号），序号槽在详细档
// 是"一整列"、在其它档是"每格/每行的一个槽"，但宽度语义只有一份。
constexpr int kIndexCol96 = 34;

// 图标网格的排布常量（DIP）。绘制层（图标槽 / 名称区）与几何层（格高 / 列数）
// 必须用**同一组**数字，否则"格子算出来 304 高、内容只占 296"这种缝隙会随机出现。
// 与 Pulse 的 kIconGrid* 逐项对齐（src/ui/view_layout.cpp）。
constexpr int kGridMarginDip = 8;      // 行左右留白
constexpr int kGridTopDip = 4;         // 首行上方留白
constexpr int kGridGapXDip = 6;        // 格子水平间距
constexpr int kGridGapYDip = 2;        // 格子垂直间距
constexpr int kGridInsetDip96 = 4;     // 格子边 → 图标（左右、上）
constexpr int kGridNameGapDip96 = 4;   // 图标 → 名称
constexpr int kGridNameInsetDip96 = 3; // 格子边 → 名称（左右）
constexpr int kGridNameLineDip = 18;   // 名称行高
constexpr int kGridMinCellDip = 90;    // 两行相机文件名装得下
constexpr int kGridMinCell1LineDip = 60;  // 单行名称的最小格宽
constexpr int kGridMaxFillDip = 16;    // 格子可吸收的余量上限

// 布局族。详细信息档不进网格（kind=Details 且 valid=false）。
enum class ViewKind : int { Details = 0, Grid, List, Tile, Content };

struct ViewStyle {
    ViewKind kind;
    int iconPx96;   // 96 DPI 基准的图标**画多大**（不是槽上限，见文件头）
    // cellW96 的语义分两族：
    //   · 平铺/内容（cellW96 == 0）：一项铺满整行，值为 0 就是"铺满"这个信号；
    //   · 图标网格族：**已不参与算宽度**。格宽 = max(iconPx + 2*inset, minCell)
    //     再按可用宽度吸收余量（见 LayoutForMode）。留着这几个数只为不改动
    //     "下标即契约"的档位表形状；改成 0 会与"铺满整行"的判据撞车。
    int cellW96;
    int cellH96;    // 平铺/内容的固定行高；网格族由 iconPx + inset + 名称块反算
    int textLines;  // 名称占用行数（1 或 2）
};

// 下标 = viewmode::kModes 的下标（0..7），与 view.mode 命令的 arg 同契约。
// 唯一一份：绘制/命中/滚动都从这里取风格，不在别处写第二张表。
inline constexpr ViewStyle kViewStyles[] = {
    {ViewKind::Grid,   256, 288, 304, 2},  // 0 超大图标（shell 上限 256）
    {ViewKind::Grid,    96, 120, 144, 2},  // 1 大图标
    {ViewKind::Grid,    48, 106,  96, 2},  // 2 中图标
    {ViewKind::Grid,    16,  68,  46, 1},  // 3 小图标
    {ViewKind::List,    16, 180,  24, 1},  // 4 列表
    {ViewKind::Details, 16,   0,  22, 1},  // 5 详细信息
    {ViewKind::Tile,    48,   0,  64, 2},  // 6 平铺
    {ViewKind::Content, 32,   0,  36, 1},  // 7 内容
};
inline constexpr int kViewStyleCount = static_cast<int>(sizeof(kViewStyles) / sizeof(kViewStyles[0]));

struct GridLayout {
    ViewKind kind = ViewKind::Details;
    bool valid = false;    // false = 详细信息档，走 Columns()/RowHeight()
    int perRow = 1;
    int cellW = 0;         // 可见格子宽（不含 gapX）
    int cellH = 0;         // **行距** = boxH + gapY（RowHeight()/滚动/VisibleRows 用这个）
    int boxH = 0;          // 可见格子高
    int iconPx = 0;
    int textLines = 1;
    // 排布参数（全部按当前 DPI 缩放后的像素）。固定布局族（列表/平铺/内容）
    // 里 padX/gapX/gapY 恒 0、originX 恒 0，调用方不必分支。
    int padX = 0;          // 行左右留白（首列左缘 + 末列右缘各一份）
    int gapX = 0;          // 格子水平间距
    int gapY = 0;          // 格子垂直间距
    int originX = 0;       // 首列左缘相对内容区左缘（行居中的结果）
    int originY = 0;       // 首行上缘相对内容区上缘（Pulse 的 kIconGridTopDip）
};

// mode 越界或 Details 返回 valid=false；availW<=0 时钳到 1，避免除零。
GridLayout LayoutForMode(int mode, int dpi, int availW);
// 网格物理行数（一个物理行放 perRow 个项）。
int GridRowCount(const GridLayout& g, int itemCount);
// 第 row 物理行、第 col 列的格子矩形（row 是含 scroll 的绝对行号）。
// left/top 是**内容区**左缘与首行上缘；originX/gap 由 g 自带，调用方不要再加。
RECT GridCellRect(const GridLayout& g, int row, int col, int left, int top, int scrollRow,
                  int availW);
// 点 → 项。命中格子之间的空隙返回 false；out* 可为 nullptr。
// availW 显式参与判定（0 = 不限）：最后一列右侧的余量不是格子。以前靠
// "perRow = availW/cellW" 隐式保证，改 perRow 算法就会回归"画出最后一格点不中"。
// 现在余量与 gap 都显式存在，判据改成"落在格子可见区内"—— gap 不属于任何项
// （Pulse 的 HitTest 同口径：gaps between cells belong to no item）。
bool GridItemAt(const GridLayout& g, POINT pt, int left, int top, int scrollRow, int availW,
                int itemCount, int* outItem, int* outRow, int* outCol);
// 项所在格子的中心点（键盘唤出右键菜单的锚点：没有鼠标位置）。
POINT CellCenterOfItem(const GridLayout& g, int itemIndex, int left, int top, int scrollRow,
                       int availW);
// 项 → 物理行（滚动/键盘跟随用）。
int GridRowOfItem(const GridLayout& g, int itemIndex);
// Shift 扩选的项下标集合（升序）。详细信息档是线性区间；网格档是**矩形**：
// 行范围 × 列范围。用线性下标在网格里会画成"蛇形"（跨行时只选到目标列，
// 下一行又从第 0 列开始），与用户看到的矩形不一致。
std::vector<int> RangeIndices(const GridLayout& g, int a, int b, int itemCount);

}  // namespace customlist
