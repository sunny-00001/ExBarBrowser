// 自绘文件列表：**几何**（列矩形 / 滚动条 / 行数）。纯算术，不碰 GDI。
//
// 【为什么从 paint.cpp 拆出】paint.cpp 已顶 500 行棘轮，而"列在哪、滚动条多长"
// 这类算账本来就不该和 GDI 绘制挤在一个 TU 里：绘制改一次颜色要重编全部几何。
// 拆分按"纯算术 vs 碰 DC"划，命中检测（actions/header）与绘制共用同一份结果。
#include "custom_file_list.h"

#include "config.h"
#include "custom_file_list_grid.h"   // LayoutForMode：网格档的行高/内容宽
#include "custom_file_list_tree.h"   // kTreeSlot96：名称列文字让出的折叠槽

namespace {

constexpr int kHeaderH96 = 26;
constexpr int kRowH96 = 22;
constexpr int kTextPad96 = 8;
constexpr int kScrollW96 = customlist::kScrollWidth96;
constexpr int kThumbMin96 = 20;
// 序号列宽已上收为全视图档共用常量（customlist::kIndexCol96，见 custom_file_list_grid.h）：
// 详细档是固定 `#` 列，其它档是每格/每行的序号槽，宽度语义只有一份。

// 名称列（弹性列）的"期望宽"：判溢出时既不能按 0 算（永不溢出，横条永不出现），
// 也不能按剩余空间算（同样永不溢出）。取一个参考值 —— 比它宽就吃满剩余，
// 比它窄就先缩，缩到 MinWidth96 还放不下才出横条。这才是资源管理器的行为。
constexpr int kNameFlex96 = 200;

// 自然列宽（已按 DPI 缩放）：**不吃剩余空间、不做压缩**。
// Columns() / ColumnsWidth() / NeedsHScrollbar() 共用这一份 —— 各算一套的表现是
// "滚动条出来了，最后一列还是被压扁"（判溢出用的宽 ≠ 真画出来的宽）。
struct NaturalWidths {
    std::vector<int> w;   // 逻辑列 → 物理宽（0 = 不显示）
    int fixed = 0;        // 除弹性列之外的合计
    int elastic = -1;     // 名称列宽度为 0 ⇒ 弹性
    int elasticMin = 0;   // 弹性列缩到底的宽（MinWidth96）
};

NaturalWidths ComputeNaturalWidths(const Theme& theme, const customlist::Prefs& p, int n) {
    NaturalWidths out;
    out.w.assign(static_cast<size_t>(n), 0);
    for (int slot = 0; slot < CustomFileListView::kColumnCount; ++slot) {
        const int i = p.order[slot];
        if (i < 0 || i >= CustomFileListView::kColumnCount || !p.visible[i]) continue;
        if (p.widths96[i] == 0 && i == CustomFileListView::kName) {
            out.elastic = i;
            continue;
        }
        int w96 = p.widths96[i] > 0 ? p.widths96[i] : customlist::Prefs::kDefaultWidths[i];
        // 每列下限只认 MinWidth96（老配置存过 56 的也要夹上来）。
        w96 = std::max(w96, CustomFileListView::MinWidth96(i));
        out.w[i] = std::max(1, theme.S(w96));
        out.fixed += out.w[i];
    }
    for (int e = 0; e < static_cast<int>(p.extCols.size()); ++e) {
        const int i = CustomFileListView::kColumnCount + e;
        const int w96 = std::max(customlist::kMinExtWidth96,
                                 std::min(customlist::kMaxExtWidth96, p.extCols[e].width96));
        out.w[i] = std::max(1, theme.S(w96));
        out.fixed += out.w[i];
    }
    if (out.elastic >= 0) {
        out.elasticMin = theme.S(CustomFileListView::MinWidth96(CustomFileListView::kName));
        out.w[out.elastic] = std::max(out.elasticMin, theme.S(kNameFlex96));
    }
    return out;
}

// 判"要不要横向滚动"用的总宽：弹性列按参考宽算（不按剩余空间，也不按 0）。
// **唯一一份**：Columns() 与 NeedsHScrollbar() 都从这里取，两处一旦分叉就会出现
// "滚动条出来了但最后一列被压扁"或"列被推出画面却没有滚动条"。
int NaturalNeed(const NaturalWidths& nw) {
    return nw.elastic >= 0 ? nw.fixed + nw.w[static_cast<size_t>(nw.elastic)] : nw.fixed;
}


}  // namespace

int CustomFileListView::HeaderHeight() const {
    // 图标/列表/平铺/内容档没有列头：让那一截变成内容区，命中与滚动自然对齐。
    return viewMode_ == 5 ? theme_.S(kHeaderH96) : 0;
}
int CustomFileListView::RowHeight() const {
    // 网格档的行高 = 格子高；cellH 与 availW 无关，这里传简单值即可。
    if (viewMode_ != 5) {
        const auto g = customlist::LayoutForMode(viewMode_, theme_.dpi,
                                                  std::max(1, lastW_));
        if (g.valid) return g.cellH;
    }
    return theme_.S(kRowH96);
}
int CustomFileListView::TextPadding() const { return theme_.S(kTextPad96); }

int CustomFileListView::ContentWidth() const {
    // 网格档内容区宽 = 客户区宽 - 滚动条宽。**总是扣**（不看 NeedsScrollbar）：
    // 绘制、命中、rows_ 三处必须共用同一数值 —— 一旦某处改成"有滚动条才扣"，
    // 就会出现"画出来的最后一列点不中 / 滚到底停在空白行"。滚动条宽固定预留，
    // 没有滚动条时那 12px 归内容区右缘，视觉上无差别（背景同色）。
    return std::max(1, lastW_ - theme_.S(kScrollW96));
}

RECT CustomFileListView::NameTextRect(const RECT& cell) const {
    // 名称列文字可用框：与 PaintRows 里画 it.name 的矩形完全同一口径 ——
    // 左缘让出 pad*2（图标左 pad + 文字左 pad）、折叠按钮槽与图标宽，右缘让出 pad。
    // tooltip 的截断判断必须复用它，否则"看得到的宽"和"判断用的宽"是两套。
    RECT r = cell;
    r.left += TextPadding() * 2 + theme_.iconSmall() + theme_.S(customlist::kTreeSlot96);
    r.right -= TextPadding();
    return r;
}
int CustomFileListView::IndexColumnWidth() const { return theme_.S(customlist::kIndexCol96); }

RECT CustomFileListView::IndexColumnRect() const {
    RECT rc{};
    if (hwnd_ && IsWindow(hwnd_)) GetClientRect(hwnd_, &rc);
    const int w = IndexColumnWidth();
    return RECT{rc.left, rc.top + HeaderHeight(), rc.left + w, rc.bottom};
}

int CustomFileListView::VisibleRows() const {
    RECT rc{};
    if (hwnd_ && IsWindow(hwnd_)) GetClientRect(hwnd_, &rc);
    // 横向滚动条压在最底下、占掉一条的高度：不扣的话"滚到底"最后一行会被它盖住。
    const int usable = static_cast<int>(rc.bottom) - HeaderHeight() -
                       (NeedsHScrollbar() ? theme_.S(kScrollW96) : 0);
    return std::max(1, usable / std::max(1, RowHeight()));
}

bool CustomFileListView::NeedsScrollbar() const {
    // 用 RowCount() 而不是 items_.size()：分组开启后行数 = 项数 + 组头数。
    // 用错的表现是"明明还有一组没露出来，却没有滚动条"。
    return RowCount() > VisibleRows();
}

CustomFileListView::ScrollGeom CustomFileListView::Scroll() const {
    ScrollGeom g;
    RECT rc{};
    if (hwnd_ && IsWindow(hwnd_)) GetClientRect(hwnd_, &rc);
    g.width = theme_.S(kScrollW96);
    g.x = rc.right - g.width;
    g.top = HeaderHeight();
    // 高度让出横向滚动条：两条共用一个角，谁也不盖谁。
    g.height = std::max(0, static_cast<int>(rc.bottom) - g.top -
                              (NeedsHScrollbar() ? theme_.S(kScrollW96) : 0));
    // 滚动条的行程按**行**算（含分组头），与绘制/命中的行序一致；
    // 用项数会让"滚到底"停在一屏空白处（见 RowCount 的说明）。
    const int total = std::max(1, RowCount());
    const int vis = std::max(1, VisibleRows());
    g.maxScroll = std::max(0, total - vis);
    g.thumbH = std::max(theme_.S(kThumbMin96), g.height * vis / total);
    g.thumbH = std::min(g.thumbH, std::max(1, g.height));
    const double ratio = g.maxScroll > 0 ? static_cast<double>(scroll_) / g.maxScroll : 0.0;
    g.thumbY = g.top + static_cast<int>((g.height - g.thumbH) * ratio);
    return g;
}

std::vector<RECT> CustomFileListView::Columns() const {
    const auto& p = Config::Get().s().customListPrefs;
    const int n = kColumnCount + static_cast<int>(p.extCols.size());
    std::vector<RECT> out(static_cast<size_t>(n));
    RECT rc{};
    if (hwnd_ && IsWindow(hwnd_)) GetClientRect(hwnd_, &rc);
    // 序号列固定占最左侧，其余列整体右移；它不进 widths/order，故不参与弹性计算。
    const int indexW = IndexColumnWidth();
    const int avail = std::max(0, static_cast<int>(rc.right) - indexW -
                                     (NeedsScrollbar() ? Scroll().width : 0));

    // 宽度与显隐只有一份真相：customlist::Prefs（settings.json）。
    // 名称列宽度 0 = 弹性：吃掉剩余空间；其它列 0 = 出厂默认宽。
    // 【顺序】内建列的屏幕位置按 order[slot]，扩展列恒排在其后；widths 仍以逻辑列
    // 为下标 —— 拖动重排只改 order，不动任何以逻辑列记账的状态。
    NaturalWidths nw = ComputeNaturalWidths(theme_, p, n);
    std::vector<int>& widths = nw.w;
    // 【溢出 ⇒ 横向滚动，不再压缩列宽】上一版把超出部分按比例压到 MinWidthFor，
    // 加三列属性列之后名称变 `app...`、日期只剩 `2024-…` —— 用户加列是为了看得更多，
    // 结果看得更少。资源管理器 / Everything / DOpus 一律给横向滚动条。
    //
    // 弹性名称列只在**不溢出**时吃剩余空间；溢出时它退回参考宽，多出来的部分
    // 交给横向滚动 —— 而不是把名称压到 1px（那是"永远不溢出"的另一种坏结局）。
    const bool overflow = NaturalNeed(nw) > avail;
    if (nw.elastic >= 0 && !overflow)
        widths[nw.elastic] = std::max(nw.elasticMin, avail - nw.fixed);

    // 横向偏移只作用在序号列右侧：`#` 列是"当前排序/筛选后的第几项"，滚走之后
    // 行号与内容对不上，等于把一列变成噪声。
    int x = indexW - (overflow ? hscroll_ : 0);
    for (int slot = 0; slot < n; ++slot) {
        const int i = LogicalColAtSlot(slot);
        if (i < 0 || widths[i] <= 0) continue;
        out[static_cast<size_t>(i)] = RECT{x, HeaderHeight(), x + widths[i], rc.bottom};
        x += widths[i];
    }
    return out;
}

int CustomFileListView::ColumnsWidth() const {
    const auto& p = Config::Get().s().customListPrefs;
    const int n = kColumnCount + static_cast<int>(p.extCols.size());
    const NaturalWidths nw = ComputeNaturalWidths(theme_, p, n);
    int t = 0;
    for (int w : nw.w) t += w;
    return IndexColumnWidth() + t;
}

bool CustomFileListView::NeedsHScrollbar() const {
    // 只有详细信息档有"列"：其它档是网格，横向不存在可滚的列。
    if (viewMode_ != 5) return false;
    RECT rc{};
    if (hwnd_ && IsWindow(hwnd_)) GetClientRect(hwnd_, &rc);
    // 【两条滚动条互相依赖，这里只做一次估算、不回代】横条吃高度（行数变少 ⇒ 可能需要
    // 竖条）、竖条吃宽度（可用宽变窄 ⇒ 可能需要横条）。回代会无限递归（VisibleRows →
    // NeedsHScrollbar → NeedsScrollbar → VisibleRows），所以竖条按"没有横条"的高度估。
    // 误差最多 12px 宽：极端情况下最后 12px 内容被竖条盖住，滚一下就能看到。
    const int usableH = static_cast<int>(rc.bottom) - HeaderHeight();
    const bool vbar = RowCount() > std::max(1, usableH / std::max(1, RowHeight()));
    const int avail = std::max(0, static_cast<int>(rc.right) - IndexColumnWidth() -
                                     (vbar ? theme_.S(kScrollW96) : 0));
    const auto& p = Config::Get().s().customListPrefs;
    const int n = kColumnCount + static_cast<int>(p.extCols.size());
    const NaturalWidths nw = ComputeNaturalWidths(theme_, p, n);
    return NaturalNeed(nw) > avail;
}

customlist::HBarGeom CustomFileListView::HBar() const {
    customlist::HBarGeom b;
    RECT rc{};
    if (hwnd_ && IsWindow(hwnd_)) GetClientRect(hwnd_, &rc);
    const int indexW = IndexColumnWidth();
    b.height = theme_.S(kScrollW96);
    b.y = std::max(0, static_cast<int>(rc.bottom) - b.height);
    b.width = std::max(0, static_cast<int>(rc.right) - indexW -
                              (NeedsScrollbar() ? Scroll().width : 0));
    const int content = std::max(1, ColumnsWidth() - indexW);
    const int view = std::max(1, b.width);
    b.maxScroll = std::max(0, content - view);
    b.thumbW = std::max(theme_.S(kThumbMin96), b.width * view / content);
    b.thumbW = std::min(b.thumbW, std::max(1, b.width));
    const double ratio = b.maxScroll > 0 ? static_cast<double>(hscroll_) / b.maxScroll : 0.0;
    b.thumbX = indexW + static_cast<int>((b.width - b.thumbW) * ratio);
    return b;
}

void CustomFileListView::ClampHScroll() {
    // 换目录 / 加删列 / 改窗口宽 / 切视图档之后必须调：不夹的话偏移留在旧值上，
    // 列会整体左移出画面（看起来像"表头少了几列"）。
    const int maxScroll = NeedsHScrollbar() ? HBar().maxScroll : 0;
    hscroll_ = std::min(std::max(0, hscroll_), maxScroll);
}
