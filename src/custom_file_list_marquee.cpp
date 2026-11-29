// 自绘文件列表：框选（拖出矩形 → 选中集）。
//
// 【为什么独立】框选横跨两种视图几何：详细信息档按"行"判相交（分组头也占一行），
// 网格/列表档按"格子"判相交（一个物理行有 perRow 个项）。两套几何都从
// ContentWidth()/GridCellRect() 取，与绘制/命中同源，这里不写第二套算术。
// 放进 actions.cpp 会让那个 TU 顶破 500 行棘轮，且框选本就是一件事。
#include "custom_file_list.h"

#include "custom_file_list_grid.h"

#include <algorithm>

RECT CustomFileListView::MarqueeRect() const {
    return RECT{std::min(marqueeAnchor_.x, marqueeCurrent_.x),
                std::min(marqueeAnchor_.y, marqueeCurrent_.y),
                std::max(marqueeAnchor_.x, marqueeCurrent_.x),
                std::max(marqueeAnchor_.y, marqueeCurrent_.y)};
}

void CustomFileListView::UpdateMarqueeSelection() {
    RECT rc{};
    if (hwnd_ && IsWindow(hwnd_)) GetClientRect(hwnd_, &rc);
    const RECT m = MarqueeRect();
    std::set<std::wstring> next = marqueeBase_;

    if (viewMode_ != 5) {
        // 网格/列表档：一个物理行放 perRow 个项，rows_ 每行只记行首项。
        // 必须按格子逐个判相交 —— 只 insert 行首会让"框选半行"时其余项全丢。
        const auto g = customlist::LayoutForMode(viewMode_, theme_.dpi, ContentWidth());
        const int rowCount = customlist::GridRowCount(g, static_cast<int>(items_.size()));
        const int top = HeaderHeight();
        const int availW = ContentWidth();
        for (int row = 0; row < rowCount; ++row) {
            for (int col = 0; col < g.perRow; ++col) {
                const int idx = row * g.perRow + col;
                if (idx >= static_cast<int>(items_.size())) break;
                const RECT cell =
                    customlist::GridCellRect(g, row, col, rc.left, top, scroll_, availW);
                RECT hit{};
                if (IntersectRect(&hit, &cell, &m))
                    next.insert(items_[static_cast<size_t>(idx)].path);
            }
        }
    } else {
        // 详细信息档：遍历**行**而不是项（分组头也占一行，用项下标算 y 会错位）。
        const int rh = std::max(1, RowHeight());
        const int top = HeaderHeight();
        for (int i = 0; i < RowCount(); ++i) {
            const customlist::Row& r = rows_[static_cast<size_t>(i)];
            if (r.kind != customlist::Row::Kind::Item) continue;
            const int y = top + (i - scroll_) * rh;
            const RECT row{rc.left, y, rc.right, y + rh};
            RECT hit{};
            if (IntersectRect(&hit, &row, &m))
                next.insert(items_[static_cast<size_t>(r.itemIndex)].path);
        }
    }
    // 只在集合真的变了才回写 shell：每次 WM_MOUSEMOVE 都 SelectPaths 会让
    // shell 视图反复重算选中，框选时明显卡顿。
    if (next != selectedPaths_) {
        selectedPaths_ = std::move(next);
        NotifySelection();
    }
}
