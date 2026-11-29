// 自绘文件列表：**列头绘制**（表头条、分段热态、标题、排序箭头、重排指示线）。
//
// 【为什么从 header.cpp 拆出】header.cpp 已顶 500 行棘轮。拆分按"画 vs 算"划：
// 命中分区（HeaderSegmentRects / HitTestHeader）留在 header.cpp，绘制在这里 ——
// 两者共用同一份分段几何，绘制端没有任何"差不多"的偏移。
#include "custom_file_list.h"

#include "ui_draw.h"

#include <algorithm>

namespace {

// 排序箭头槽宽（96 DPI）：箭头 + 多键排序的优先级数字都要落在这个槽里。
// 只被绘制用（命中不关心箭头多宽），所以跟着绘制一起搬过来。
constexpr int kSortMark96 = 9;

}  // namespace

// ---------------------------------------------------------------- 绘制

void CustomFileListView::PaintHeader(HDC dc, const RECT& rc) {
    const RECT head{rc.left, rc.top, rc.right, rc.top + HeaderHeight()};
    ui::FillRectColor(dc, head, BarBackgroundFill(theme_));
    ui::DrawSeparator(dc, RECT{head.left, head.bottom - 1, head.right, head.bottom}, false,
                      theme_.line);

    // 列头 hover：浅色淡蓝、深色灰（Explorer 同款）。取舍已收进调色板的 headerHover，
    // 绘制层不再写 `dark ? listHot : listSel`。
    // 【曾经的错误】拿 mod 的 listHotBg(浅 #E8E8E8) 当 Explorer；深色用 hover(#3A3A3A)
    // 而本机实测是 #333333（listHot #353535 才对）。不能用 accent —— 本机是橙色。
    const COLORREF hdrHover = theme_.headerHover;

    const auto cols = Columns();
    const int pad = TextPadding();

    // 固定前置序号列表头：不排序、不拖宽、不筛选，只画 "#" 与右分隔线。
    // 它不进 HeaderSegmentRects，HitTestHeader 对这一带返回 col=-1，
    // 于是点序号列等价于点该行（与 dopus 的 # 列一致）。
    const RECT idxCol = IndexColumnRect();
    const RECT idxHead{idxCol.left, head.top, idxCol.right, head.bottom};
    ui::DrawTextRow(dc, theme_.font, L"#", idxHead, theme_.sub,
                    DT_CENTER | DT_VCENTER | DT_NOPREFIX | DT_SINGLELINE);
    ui::DrawSeparator(dc, RECT{idxCol.right - 1, head.top + theme_.SFloor(3),
                               idxCol.right, head.bottom - theme_.SFloor(3)},
                      true, theme_.line);

    // 横向滚动：列区裁到序号列右侧（`#` 列冻结，列从它下面滑过时不盖住它）。
    // 与 PaintRows 同一口径 —— 表头和数据行必须同时裁，否则横滚之后"表头文字
    // 比数据行多露出半列"，用户会以为列错位了。
    const int savedDc = SaveDC(dc);
    IntersectClipRect(dc, idxCol.right, head.top,
                      static_cast<int>(rc.right) - (NeedsScrollbar() ? Scroll().width : 0),
                      head.bottom);

    for (int i = 0; i < ColumnCount(); ++i) {
        if (!ColumnVisible(i)) continue;
        const RECT& col = cols[static_cast<size_t>(i)];
        if (col.right <= col.left) continue;
        const HeaderSegments s = HeaderSegmentRects(i);
        // 扩展列没有筛选桶（filterBucket_ 只覆盖内建 5 列），恒为未筛选。
        const bool filtered = i < kColumnCount && filterBucket_[i] >= 0;

        // 分段热态：字段段 / 下拉段各自独立点亮，互不连带。
        // divider 只换光标（见 OnHeaderMouseMove），不铺底色 —— 拖列宽时整列
        // 一起变色会把"我在哪一列"和"我在哪一段"混成同一个反馈。
        // 【上一版的真错误】高亮用 col.top..col.bottom（那是数据区整列高），
        // hover 表头时高亮跑到了下面的列表；现在一律用表头条内的分段矩形。
        // 分段各自独立点亮（用户要求），底色用 hdrHover（浅蓝 / 浅灰，分档见上）。
        if (i == hotCol_) {
            if (hotZone_ == HeaderZone::Body && s.body.right > s.body.left)
                ui::FillRectColor(dc, s.body, hdrHover);
            else if (hotZone_ == HeaderZone::Dropdown && s.dropdown.right > s.dropdown.left)
                ui::FillRectColor(dc, s.dropdown, hdrHover);
        }

        // 字段段与下拉段之间的细竖线：两块是各自可点的常驻视觉边界。
        // 上下留白，避免和表头上下边框接成一条长线。
        // 只在箭头真的画出来时才画这条线 —— 空闲态字段段吃满整列，此时再画一条
        // 竖线会让人以为"右边那条带子不属于这一列"。
        if (HeaderShowsDropdown(i) && s.dropdown.right > s.dropdown.left)
            ui::DrawSeparator(dc, RECT{s.dropdown.left, head.top + theme_.SFloor(4),
                                       s.dropdown.left + 1, head.bottom - theme_.SFloor(4)},
                              true, theme_.line);

        // 标题裁到字段段内（段右缘已排除下拉区，无需再 reserve）。
        // 列矩形是「整列高」（命中用），文字必须落在表头条内 —— DT_VCENTER
        // 才会把字放到表头中线，而不是整列的垂直中点。
        // 排序优先级：主键 = 1，Shift 追加的次键 = 2..4。
        int rank = 0;
        bool rankAsc = sortAsc_;
        if (i == sortCol_) {
            rank = 1;
        } else {
            for (int k = 0; k < sortExtraCount_; ++k) {
                if (sortExtraCols_[k] == i) { rank = k + 2; rankAsc = sortExtraAsc_[k]; break; }
            }
        }
        RECT text = s.body;
        text.left += pad;
        text.right -= pad;
        // 排序标记与标题的空间分配（两个条件决定，别再各自算一遍）：
        //   · 字段段够宽（标题 + 标记 + 两侧内边距装得下）⇒ 标记**居中**、标题让出
        //     右侧一槽。这是用户要的"箭头在字段中间"。
        //   · 不够宽（状态 / 大小这类窄列）⇒ 标记**贴字段段右缘**、标题**不让位**。
        //     窄列让位会把标题挤成"状"—— 68dp 的状态列让出 20px 后只剩 20px，
        //     连两个字都放不下。宁可让箭头贴着字尾，也不能吃掉标题。
        const int markW = theme_.S(kSortMark96) * 2;
        const int bodyW = static_cast<int>(s.body.right - s.body.left);
        const bool tightMark =
            rank > 0 &&
            bodyW < ui::MeasureText(dc, theme_.font, ColumnLabel(i)) + markW + pad * 2;
        if (rank > 0 && !tightMark) text.right -= markW + pad;
        const UINT fmt = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | DT_LEFT;
        // Explorer 列头字体是系统 message font 常规档（不是标题的半粗）：
        // theme.font = 9pt FW_NORMAL，theme.text = listText（亮 #1A1A1A）。
        // 之前用 fontBold + 强调色，观感像"选中态标题"而不是列标签。
        ui::DrawTextRow(dc, theme_.font, ColumnLabel(i), text,
                        filtered ? theme_.accent : theme_.text, fmt);

        // 下拉箭头：常驻（见 HeaderShowsDropdown）。墨色两档 —— 已筛选 = 漏斗 +
        // 强调色（状态指示），其余 = 文字色（与 Explorer 的 splitGlyphColor 同款；
        // 用 iconChevron 那种淡色在深色主题下几乎看不见，等于没有按钮）。
        if (HeaderShowsDropdown(i) && s.dropdown.right > s.dropdown.left) {
            ui::DrawGlyph(dc, filtered ? ico::IconId::Filter : ico::IconId::ChevronDown,
                          s.dropdown, theme_.iconChevron(), filtered ? theme_.accent : theme_.text);
        }

        // 拖动重排：指示线画在"源列真正会落到"的那一侧（见 ReorderMarkX）。
        if (reordering_ && i == reorderTargetCol_)
            ui::FillRectColor(dc, RECT{ReorderMarkX(i, col), head.top,
                                       ReorderMarkX(i, col) + theme_.S(2), head.bottom},
                              theme_.accent);

        // 列分隔线（拖列宽的位置，1px），上下缩短。
        // 屏幕最右一列不画，避免和窗口右缘叠成两条线。
        if (col.right < head.right - 1)
            ui::DrawSeparator(dc, RECT{col.right - 1, head.top + theme_.SFloor(3), col.right,
                                       head.bottom - theme_.SFloor(3)},
                              true, theme_.line);

        // 排序箭头：字段段够宽 ⇒ 水平居中（用户要的"在字段中间"）；窄列（tightMark）
        // ⇒ 贴字段段右缘，标题保住完整文字（见上面的空间分配）。
        // 垂直贴顶/贴底：升序顶、降序底（参考详情视图 / Directory Opus）。
        // 颜色用文字色（Explorer 的 chevron 用 s.text），不用 accent ——
        // 只有"筛选生效"才用强调色；本机 accent 是橙色，画箭头会串色。
        if (rank > 0) {
            const int mark = theme_.S(kSortMark96);
            const int midX = tightMark ? static_cast<int>(s.body.right) - mark
                                       : (s.body.left + s.body.right) / 2;
            const RECT vr{midX - mark, head.top + 1, midX + mark, head.bottom - 1};
            ui::DrawGlyph(dc, rankAsc ? ico::IconId::ChevronUp : ico::IconId::ChevronDown,
                          vr, rank == 1 ? mark : std::max(4, mark - 2), theme_.text,
                          DT_CENTER | (rankAsc ? DT_TOP : DT_BOTTOM));
            // 多列排序时把优先级序号画在箭头右侧，否则用户看不出谁先谁后。
            // 窄列不画：那里已经没有空位，序号会压到下拉箭头上（优先级仍能从
            // 各列箭头的有无看出来）。
            if (sortExtraCount_ > 0 && !tightMark) {
                const wchar_t digit[2] = {static_cast<wchar_t>(L'0' + rank), 0};
                ui::DrawTextRow(dc, theme_.font, digit,
                                RECT{midX + mark, head.top, midX + mark + theme_.S(10), head.bottom},
                                theme_.sub, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
        }
    }
    RestoreDC(dc, savedDc);
}
