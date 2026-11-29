// 自绘文件列表：列头交互（命中分区 / 列宽拖动 / 热态 / 右键菜单 / 筛选下拉）。
//
// 【为什么单独成文件】列头是一块独立的交互区域，与行的选中/拖放/枚举无关。
// 分区几何只有 HitTestHeader 一处，绘制（PaintHeader）与鼠标命中共用 Columns()，
// 不出现"看到的边界"和"点到的边界"两套真相。
// 【为什么不接 SysHeader32】本列头直接画在自绘窗口上，没有 hdwp 子控件，
// HDM_*/HDN_* 通知一律用不上；这里按自绘路径自己命中、自己弹菜单。
#include "custom_file_list.h"

#include "config.h"
#include "menu.h"
#include "str.h"
#include "ui_draw.h"

#include <algorithm>
#include <cstdlib>
#include <cwctype>
#include <set>
#include <vector>

namespace {

constexpr int kSplitGrab96 = 4;   // 分隔条抓取宽（画出来仍是 1px）

customlist::Prefs& Prefs() { return Config::Get().mutableSettings().customListPrefs; }

int FirstVisible() {
    const auto& p = Prefs();
    for (int i = 0; i < customlist::Prefs::kColCount; ++i)
        if (p.visible[i]) return i;
    return 0;
}

}  // namespace

// ---------------------------------------------------------------- 偏好同步

void CustomFileListView::ApplyColumnPrefs() {
    const auto& p = Prefs();
    int c = p.sortCol;
    // **扩展列不能按 visible[] 判**：它"加进列表就可见"（没有 visible 位），而且删掉
    // 之后下标会失效。上一版写成 `c >= kColumnCount ⇒ 回落`，于是"按创建日期排序"
    // 在任何一次 ApplyColumnPrefs（换肤、读盘、加列）之后被悄悄改回名称列 ——
    // 表头箭头还在扩展列上，实际排的是名称。
    if (c < 0 || c >= ColumnCount() || (c < kColumnCount && !p.visible[c])) c = FirstVisible();
    sortCol_ = c;
    sortAsc_ = p.sortAsc;
    sortExtraCount_ = std::max(0, std::min(3, p.sortExtraCount));
    for (int k = 0; k < sortExtraCount_; ++k) {
        sortExtraCols_[k] = p.sortExtraCols[k];
        sortExtraAsc_[k] = p.sortExtraAsc[k] != 0;
    }
    // 扩展列标题缓存：ColumnLabel 返回 c_str()，必须在这里一次性同步 —— 在绘制时
    // 临时构造再返回指针就是悬垂（表头一帧画 N 次，每次都换一份临时串）。
    extLabels_.clear();
    extLabels_.reserve(p.extCols.size());
    for (const auto& e : p.extCols) extLabels_.push_back(e.label);
    // 列集合变了 ⇒ 横向可滚范围也变了（加列可能刚好越过可视宽）。不夹的话
    // 偏移留在旧值上，删掉最后一列之后画面会"少一截"。
    ClampHScroll();
    if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::SaveColumnPrefs() {
    auto& p = Prefs();
    p.sortCol = sortCol_;
    p.sortAsc = sortAsc_;
    p.sortExtraCount = sortExtraCount_;
    for (int k = 0; k < sortExtraCount_; ++k) {
        p.sortExtraCols[k] = sortExtraCols_[k];
        p.sortExtraAsc[k] = sortExtraAsc_[k] ? 1 : 0;
    }
    (void)Config::Get().Save();
}

bool CustomFileListView::ColumnVisible(int col) const {
    if (col < 0) return false;
    // 扩展列"加进列表就可见"：移除它的语义是**删除这一列**，不是隐藏
    // （与 Everything 的 Remove column 一致；"隐藏但保留"会多出一个只能靠界面
    // 恢复的中间态，而它没有收益 —— 属性取值本来就是按需的）。
    if (col >= kColumnCount) return col < ColumnCount();
    return Prefs().visible[col] != 0;
}

// ---------------------------------------------------------------- 命中分区

int CustomFileListView::FilterZoneWidth() const { return theme_.S(16); }

bool CustomFileListView::IsColumnFilterable(int col) const {
    // 所有列都可筛选 —— 包括状态列。上一版把状态列排除在外（`col < kStatus`），
    // 理由是 56dp 宽装不下"标题 + 下拉"，那是修**症状**：真正的病是列太窄。现在
    // 状态列只画图标、下限 68dp（见 MinWidth96），列头放得下"状态"与常驻下拉
    // （箭头是"这列可筛"的可见入口，不是装饰），限制自然解除。
    return col >= 0 && col < kColumnCount;
}

bool CustomFileListView::HeaderShowsDropdown(int col) const {
    // **常驻**显示，不再"悬停才出现"。用户连着两轮报"状态列右侧还是没有下拉按钮"：
    // 悬停才出现的按钮对用户等于不存在 —— 他要的是"这列能筛"的可见入口。
    // 已筛选时换成漏斗 + 强调色（状态指示），空闲时是淡色 chevron（可点提示）。
    return IsColumnFilterable(col);
}

CustomFileListView::HeaderSegments CustomFileListView::HeaderSegmentRects(int col) const {
    HeaderSegments s;
    if (col < 0 || col >= ColumnCount()) return s;
    RECT rc{};
    if (hwnd_ && IsWindow(hwnd_)) GetClientRect(hwnd_, &rc);
    const int top = rc.top;
    const int bottom = rc.top + HeaderHeight();
    const auto cols = Columns();
    const RECT& c = cols[col];
    const int grab = std::max(4, theme_.S(kSplitGrab96));
    const int drop = FilterZoneWidth();

    // 抓取区以列右缘为中心 [right-grab, right+grab)，绘制只画 1px 中线
    // （同 theme.edgeHit 的手法：可抓区宽、可见线细，悬停不改变任何宽度）。
    // 下拉段紧贴抓取区左缘，字段段吃掉剩下的 —— 三块首尾相接、互不重叠。
    const int left = static_cast<int>(c.left);
    const int right = static_cast<int>(c.right);
    const int splitLeft = right - grab;
    const int dropLeft = std::max(left, splitLeft - (IsColumnFilterable(col) ? drop : 0));
    // 下拉**命中区**恒定存在（否则"点了没反应 / 反而排了序"取决于此前有没有
    // mousemove）；变的只有**字段段**：空闲吃满到 splitLeft，箭头一出现退到 dropLeft。
    s.dropdown = RECT{dropLeft, top, splitLeft, bottom};
    s.body = RECT{left, top, HeaderShowsDropdown(col) ? dropLeft : splitLeft, bottom};
    s.divider = RECT{right - 1, top, right, bottom};
    return s;
}

CustomFileListView::HeaderHit CustomFileListView::HitTestHeader(POINT pt) const {
    HeaderHit hit;
    if (pt.y < 0 || pt.y >= HeaderHeight()) return hit;
    const auto cols = Columns();
    const int grab = std::max(4, theme_.S(kSplitGrab96));
    // 【必须按屏幕序遍历】抓取区以列右缘为中心，向左右各伸 grab，跨到相邻列内部。
    // 若按逻辑列序遍历，重排后屏幕左列逻辑号可能大于右列：右列的 Body 会被提前
    // 命中，抢在左列 Divider 前面 —— 表现为"某些列右缘拖不动列宽、hover 线也不对"。
    // Columns() 的 rect 按逻辑列下标存、但屏幕位置由 order[slot] 决定，这里必须
    // 照屏幕顺序逐列检查，才能让跨越边界的抓取区归属到它真正所属的那一列。
    const int n = ColumnCount();
    for (int slot = 0; slot < n; ++slot) {
        const int i = LogicalColAtSlot(slot);
        if (i < 0) continue;
        if (!ColumnVisible(i) || cols[static_cast<size_t>(i)].right <= cols[static_cast<size_t>(i)].left) continue;
        const HeaderSegments s = HeaderSegmentRects(i);
        // 顺序即优先级：最右缘拖列宽，紧邻其左是筛选下拉，其余是字段段。
        // 三块取自同一份分段几何，绘制端没有任何"差不多"的偏移。
        if (pt.x >= cols[i].right - grab && pt.x <= cols[i].right + grab) {
            hit.col = i;
            hit.zone = HeaderZone::Divider;
            return hit;
        }
        if (s.dropdown.right > s.dropdown.left &&
            pt.x >= s.dropdown.left && pt.x < s.dropdown.right) {
            hit.col = i;
            hit.zone = HeaderZone::Dropdown;
            return hit;
        }
        if (pt.x >= s.body.left && pt.x < s.body.right) {
            hit.col = i;
            hit.zone = HeaderZone::Body;
            return hit;
        }
    }
    return hit;
}

int CustomFileListView::ReorderMarkX(int targetCol, const RECT& col) const {
    // 源列总是占据 target 的原 slot，target 被挤向远离源列的一侧（落点规则见
    // OnHeaderLButtonUp）。from<to（向右拖）→ 源列落在 target 之后 → 画右缘；
    // from>to（向左拖）→ 源列落在 target 之前 → 画左缘。一律左缘会让向右拖时
    // "看着插到左缘、实际落在右缘"，差整整一列。
    const auto& ord = Config::Get().s().customListPrefs.order;
    int from = -1, to = -1;
    for (int s = 0; s < kColumnCount; ++s) {
        if (ord[s] == reorderCol_) from = s;
        if (ord[s] == targetCol) to = s;
    }
    return (from >= 0 && to >= 0 && from < to) ? col.right - theme_.S(2) : col.left;
}

// ---------------------------------------------------------------- 列宽拖动

bool CustomFileListView::OnHeaderLButtonDown(POINT pt, DWORD flags) {
    (void)flags;
    const HeaderHit h = HitTestHeader(pt);
    if (h.col < 0) return false;
    SetFocus(hwnd_);
    if (h.zone == HeaderZone::Divider) {
        // 显示宽与记账宽现在**恒等**（溢出改走横向滚动，不再按比例压缩列宽），
        // 所以不必再把压缩宽写回 prefs —— 旧的 MaterializeSqueezedWidths 已删。
        resizing_ = true;
        resizeCol_ = h.col;
        resizeStartX_ = pt.x;
        SetCapture(hwnd_);
        return true;
    }
    if (h.zone == HeaderZone::Dropdown) {
        POINT screen = pt;
        ClientToScreen(hwnd_, &screen);
        ShowFilterMenu(h.col, screen);
        return true;
    }
    // 列体：先记下按下点，抬起时再区分"点击排序"与"拖动重排"。
    // 若在 down 就排序，拖动列头会先误翻一次排序方向 —— 那是两种手势抢同一按下。
    reorderCol_ = h.col;
    reorderStartX_ = pt.x;
    reorderTargetCol_ = -1;
    reordering_ = false;
    SetCapture(hwnd_);
    return true;
}

bool CustomFileListView::OnHeaderLButtonDblClk(POINT pt) {
    const HeaderHit h = HitTestHeader(pt);
    if (h.col < 0) return false;
    if (h.zone == HeaderZone::Divider) AutoSizeColumn(h.col);
    return true;  // 列头双击不打开任何行
}

bool CustomFileListView::OnHeaderLButtonUp() {
    if (resizing_) {
        resizing_ = false;
        if (GetCapture() == hwnd_) ReleaseCapture();
        SaveColumnPrefs();
        return true;
    }
    if (reorderCol_ < 0) return false;

    const int col = reorderCol_;
    const int target = reorderTargetCol_;
    const bool moved = reordering_;
    reorderCol_ = -1;
    reorderTargetCol_ = -1;
    reordering_ = false;
    if (GetCapture() == hwnd_) ReleaseCapture();

    if (moved) {
        // 把 col 从原 slot 挪到 target 所在的 slot，其余列顺移（不是简单交换）。
        auto& p = Prefs();
        int from = -1, to = -1;
        for (int s = 0; s < kColumnCount; ++s) {
            if (p.order[s] == col) from = s;
            if (p.order[s] == target) to = s;
        }
        if (from >= 0 && to >= 0 && from != to) {
            const int movedCol = p.order[from];
            if (from < to)
                for (int s = from; s < to; ++s) p.order[s] = p.order[s + 1];
            else
                for (int s = from; s > to; --s) p.order[s] = p.order[s - 1];
            p.order[to] = movedCol;
            SaveColumnPrefs();
        }
    } else {
        // 没超过阈值 = 点击。修饰键语义对齐 Directory Opus：
        //   Ctrl+点击  = 追加/翻转次键（最多 3 个），主键不变
        //   Shift+点击 = 直接反向：异列降序、同列翻转；不做多列
        //   普通点击   = 同列翻转、异列升序，并清空次键
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (ctrl) {
            if (col == sortCol_) {
                sortAsc_ = !sortAsc_;
            } else {
                int found = -1;
                for (int k = 0; k < sortExtraCount_; ++k)
                    if (sortExtraCols_[k] == col) { found = k; break; }
                if (found >= 0) {
                    sortExtraAsc_[found] = !sortExtraAsc_[found];
                } else if (sortExtraCount_ < 3) {
                    sortExtraCols_[sortExtraCount_] = col;
                    sortExtraAsc_[sortExtraCount_] = true;
                    ++sortExtraCount_;
                } else {
                    // 次键已满：替换最后一个，至少这次点击有可见反馈。
                    sortExtraCols_[2] = col;
                    sortExtraAsc_[2] = true;
                }
            }
        } else if (shift) {
            sortExtraCount_ = 0;
            if (sortCol_ == col) sortAsc_ = !sortAsc_;
            else { sortCol_ = col; sortAsc_ = false; }
        } else {
            sortExtraCount_ = 0;
            if (sortCol_ == col) sortAsc_ = !sortAsc_;
            else { sortCol_ = col; sortAsc_ = true; }
        }
        auto& p = Prefs();
        p.sortCol = sortCol_;
        p.sortAsc = sortAsc_;
        p.sortExtraCount = sortExtraCount_;
        for (int k = 0; k < sortExtraCount_; ++k) {
            p.sortExtraCols[k] = sortExtraCols_[k];
            p.sortExtraAsc[k] = sortExtraAsc_[k] ? 1 : 0;
        }
        SortItems();
        NormalizeScroll();
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

bool CustomFileListView::OnHeaderMouseMove(POINT pt) {
    if (resizing_) {
        const auto cols = Columns();
        const RECT& col = cols[resizeCol_];
        // 【不再夹到客户区右缘】有横向滚动条之后，"拖得比窗口宽"是正常结果：
        // 拖到边就停会让人以为列宽有上限，而真正该发生的是横向滚动条变长。
        // kMaxColumnWidth96 仍然管"数值荒谬"那一头。
        const int phys = static_cast<int>(std::max(1L, static_cast<long>(pt.x) - col.left));
        const int w96 = MulDiv(phys, 96, std::max(96, theme_.dpi));
        auto& p = Prefs();
        // 下限只有一份（MinWidth96）：以前这里 kNameMin96=90、Columns() 用 S(90)、
        // 自定义输入夹 20、状态列夹 96 —— 四处各写一个数，拖一下就对不上。
        p.widths96[resizeCol_] =
            std::max(MinWidth96(resizeCol_), std::min(kMaxColumnWidth96, w96));
        ClampHScroll();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }
    if (reorderCol_ >= 0) {
        const int threshold = std::max(4, theme_.S(4));
        if (!reordering_ && std::abs(pt.x - reorderStartX_) > threshold)
            reordering_ = true;
        if (reordering_) {
            const HeaderHit over = HitTestHeader(pt);
            const int next = over.col >= 0 ? over.col : reorderCol_;
            if (next != reorderTargetCol_) {
                reorderTargetCol_ = next;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            // 重排是"移动列"，不是"缩放列宽"：用四向移动光标，与下面分隔条的
            // IDC_SIZEWE（水平缩放）区分开，避免两种手势给同一个反馈。
            SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
            return true;
        }
    }
    const HeaderHit h = HitTestHeader(pt);
    if (h.col != hotCol_ || h.zone != hotZone_) {
        hotCol_ = h.col;
        hotZone_ = h.zone;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    if (h.zone == HeaderZone::Divider)
        SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
    else if (h.zone == HeaderZone::Dropdown)
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
    return false;  // 不在列头时继续走行的 hover
}

void CustomFileListView::OnHeaderMouseLeave() {
    if (hotCol_ != -1 || hotZone_ != HeaderZone::None) {
        hotCol_ = -1;
        hotZone_ = HeaderZone::None;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}
