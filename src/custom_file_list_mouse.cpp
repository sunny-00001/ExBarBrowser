// 自绘文件列表：鼠标与滚轮（左键/右键/双击/移动/滚轮 + 两条滚动条的拖动）。
//
// 【为什么从 actions.cpp 拆出】actions.cpp 已顶 500 行棘轮，而"点到了什么"和
// "点下去之后做什么"是两件事：前者要 Columns()/RowFromPoint 的几何，后者是业务
// （选中/打开/框选/拖出）。拆开之后改鼠标反馈不必重编整个排序比较器。
//
// 【几何只有一份】所有命中都读 Columns()/Scroll()/HBar()/RowFromPoint —— 绘制端
// 读同一份，所以"看到的"就是"点到的"，本文件不写第二套算术。
#include "custom_file_list.h"

#include "custom_file_list_grid.h"  // 网格档的命中（与绘制共用 GridLayout）
#include "custom_file_list_tree.h"  // 行内展开：chevron 命中、子项行点击

#include <algorithm>

LRESULT CustomFileListView::OnLButtonDown(POINT pt, DWORD flags) {
    // 【必须自己取焦点】滚轮只投给**焦点窗口**，方向键/Home/End 也只到焦点窗口。
    // 以前点击不 SetFocus，焦点留在 shell 视图上，于是"点进自绘列表"之后
    // 滚轮和键盘全都不响应 —— 用户报的"滚动滚轮无效"有一半是这条。
    SetFocus(hwnd_);
    // 点哪一栏就把哪一栏变成活动窗格：空白处点击也必须生效（以前只有点到行
    // 才会经 SelectAt 触发 activateFn_，于是"点另一栏的空白"不切换活动栏，
    // 地址栏/标签/状态栏还指着旧窗格）。
    if (activateFn_) activateFn_();
    const bool ctrl = (flags & MK_CONTROL) != 0;
    const bool shift = (flags & MK_SHIFT) != 0;

    // 横向滚动条：**先判**它（它压在行区最底下，纵向条不覆盖那条带）。
    // 点在滑块上 = 开始拖；点在轨道上 = 翻半屏（与纵向条同款）。
    if (NeedsHScrollbar() && pt.y >= HBar().y) {
        const customlist::HBarGeom b = HBar();
        if (pt.x >= b.thumbX && pt.x < b.thumbX + b.thumbW) {
            hDragFromX_ = pt.x;
            SetCapture(hwnd_);
        } else {
            const int dir = pt.x < b.thumbX ? -1 : 1;
            hscroll_ = std::min(std::max(hscroll_ + dir * b.width / 2, 0), b.maxScroll);
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }
    if (NeedsScrollbar() && pt.x >= Scroll().x) {
        const ScrollGeom g = Scroll();
        if (pt.y >= g.thumbY && pt.y < g.thumbY + g.thumbH) {
            draggingScroll_ = true;
            lastDragY_ = pt.y;
            SetCapture(hwnd_);
        } else {
            const int dir = pt.y < g.thumbY ? -1 : 1;
            scroll_ = std::min(std::max(scroll_ + dir * VisibleRows(), 0), g.maxScroll);
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }
    // 分组头：单击折叠/展开（资源管理器行为）。
    // 【必须走 RowFromPoint】ItemFromPoint 对组头返回 -1，那样单击组头会落进
    // 下面的"空白"分支：清空选中 + 起框选 —— 看起来像"点了一下组标题，选中全没了"。
    // 行内展开那两种行（顶层文件夹的 chevron、展开出来的子项行）也在这里拦下，
    // 理由见 HandleTreeRowClick。
    const int hitRow = RowFromPoint(pt);
    if (hitRow >= 0) {
        if (rows_[static_cast<size_t>(hitRow)].kind == customlist::Row::Kind::GroupHeader) {
            ToggleGroupCollapse(rows_[static_cast<size_t>(hitRow)].groupIndex);
            return 0;
        }
        if (customlist::HandleTreeRowClick(*this, theme_, hitRow, pt)) return 0;
    }
    const int idx = ItemFromPoint(pt);
    if (idx >= 0) {
        SelectAt(idx, ctrl, shift);
        // 记下"可能是拖出的起点"。真正启动要等鼠标移过系统拖拽阈值 ——
        // 立刻起拖会让每一次普通点击都变成一次拖动尝试（单击选中就没了）。
        // 同时自己设捕获：否则鼠标快速移出窗口时收不到后续 WM_MOUSEMOVE，
        // 阈值判断永远不成立，拖出就成了"必须慢慢拖才行"。
        dragPending_ = true;
        dragStart_ = pt;
        SetCapture(hwnd_);
        return 0;
    }
    // 空白处：无修饰键先清空选中（资源管理器行为），然后起框选。
    // 以前空白点击什么都不做，"选了一片之后没法取消"。
    dragPending_ = false;
    if (!ctrl && !shift && !selectedPaths_.empty()) {
        selectedPaths_.clear();
        focusPath_.clear();
        NotifySelection();
    }
    marqueeBase_ = selectedPaths_;  // Ctrl 框选时在原有选中之上追加
    marqueeAnchor_ = pt;
    marqueeCurrent_ = pt;
    marquee_ = true;
    SetCapture(hwnd_);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    return 0;
}

LRESULT CustomFileListView::OnRButtonUp(POINT pt) {
    if (!hwnd_ || !IsWindow(hwnd_)) return 0;
    SetFocus(hwnd_);
    // pt 为负 = 键盘唤出（VK_APPS / Shift+F10），此时没有鼠标位置，用焦点行。
    const bool fromKeyboard = (pt.x < 0 || pt.y < 0);
    int idx = fromKeyboard ? IndexOfPath(focusPath_) : ItemFromPoint(pt);
    // 子项行（展开出来的那一行）：**不清选中、弹背景菜单**。ItemFromPoint 对它
    // 返回 -1，会落进下面的"空白处右键"分支 —— 于是右键一个展开出来的子项，
    // 上面选中的一批文件被清空，菜单还是背景菜单（新建/粘贴），看起来像"右键
    // 把选中弄没了"。子项在别的目录里，shell 的右键菜单装不下它（菜单动词作用
    // 在当前目录的选中集上），所以这里只能退化成背景菜单 —— 但**不许清选中**。
    if (!fromKeyboard && idx < 0 && pt.y >= HeaderHeight()) {
        const int row = RowFromPoint(pt);
        if (row >= 0 && rows_[static_cast<size_t>(row)].kind == customlist::Row::Kind::Child) {
            if (!contextMenuFn_) return 0;
            POINT screen = pt;
            ClientToScreen(hwnd_, &screen);
            (void)contextMenuFn_(std::wstring(), screen);
            return 0;
        }
    }
    POINT client = pt;
    if (fromKeyboard) {
        // 键盘唤出时没有鼠标位置：用焦点项反推一个落在它上面的点。
        const int row = idx >= 0 ? std::max(0, RowOfItem(idx) - scroll_) : 0;
        client.x = TextPadding();
        client.y = HeaderHeight() + row * RowHeight() + RowHeight() / 2;
        // 网格档焦点项可能在任意列：横向也要落在自己的格子上，否则菜单恒弹第一列。
        if (idx >= 0 && viewMode_ != 5) {
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            client = customlist::CellCenterOfItem(
                customlist::LayoutForMode(viewMode_, theme_.dpi, ContentWidth()), idx, rc.left,
                HeaderHeight(), scroll_, ContentWidth());
        }
    }
    std::wstring target;
    if (idx >= 0 && idx < static_cast<int>(items_.size())) {
        target = items_[static_cast<size_t>(idx)].path;
        // 右键未选中项 = 把它设为唯一选中（资源管理器行为）；右键已选中的项
        // 则保留整片多选，菜单里的"删除/复制"才对整片生效。
        if (selectedPaths_.count(target) == 0) SelectAt(idx, false, false);
    } else if (!selectedPaths_.empty()) {
        // 空白处右键：先清空选中，菜单才是**背景菜单**（新建/粘贴/查看/排序）。
        // 不清的话 shell 仍拿着旧选中，弹出来的是"删除/复制"—— 对着空白点右键
        // 却要删东西，是个很容易误触的组合。
        selectedPaths_.clear();
        focusPath_.clear();
        NotifySelection();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    if (!contextMenuFn_) return 0;
    POINT screen = client;
    ClientToScreen(hwnd_, &screen);
    (void)contextMenuFn_(target, screen);
    return 0;
}

LRESULT CustomFileListView::OnLButtonDblClk(POINT pt) {
    // 列头区一律不参与：列头双击是「分隔条 → 自动列宽」，由
    // OnHeaderLButtonDblClk 处理；它只在没命中任何列时返回 false（列头右侧
    // 空白），那种地方双击**不该**导航 —— 否则双击列头空白会莫名退到上一级。
    if (pt.y < HeaderHeight()) return 0;
    if (NeedsScrollbar() && pt.x >= Scroll().x) return 0;
    // 分组头上双击什么都不做：双击的默认语义是"打开"，而组头不是可打开的东西。
    // 不挡住的话它会落进下面的"空白 → NavUp"分支，表现是双击组标题直接退到上一级。
    const int rowHit = RowFromPoint(pt);
    if (rowHit >= 0) {
        const customlist::Row& hit = rows_[static_cast<size_t>(rowHit)];
        if (hit.kind == customlist::Row::Kind::GroupHeader) return 0;
        // 子项行：双击文件夹 = **导航进那个目录**（就地展开只由单击 chevron 触发，
        // 与 Finder/Pulse 的分工一致）；双击文件交给 shell。**不走 OpenItem**：子项没有 items_ 下标。
        if (hit.kind == customlist::Row::Kind::Child) {
            const customlist::Node* n = customlist::NodeAt(this, hit.nodeIndex);
            if (n && n->kind == customlist::NodeKind::Entry) {
                const Item* sub = customlist::NodeItem(this, *n);
                // 按值取：OpenPath 的文件夹分支会 SetPath 重建池子，引用会悬空。
                if (sub) OpenPath(sub->path, sub->isFolder);
            }
            return 0;
        }
    }
    const int idx = ItemFromPoint(pt);
    if (idx >= 0) {
        OpenItem(idx);
        return 0;
    }
    // 空白处双击 = 上一级（资源管理器增强工具的既有惯例，见 mouse_rules.cpp
    // LoadDefaults 里 MT_EMPTY + 左键 + 双击 → NavUp 那条内置规则）。
    //
    // 【为什么这里要显式转发】鼠标规则引擎（shell_input.cpp）是子类化在 **shell
    // 视图窗口**上的；自绘层一旦盖住 shell，那套子类化收不到鼠标消息，内置规则
    // 永远不会触发。转发到同一条命令，历史栈与 CanGoUp 判据仍然只有一份真相，
    // 不能在这里自造 SetPath(parent)。
    if (upFn_) upFn_();
    return 0;
}

LRESULT CustomFileListView::OnMouseMove(POINT pt) {
    if (!hoverTracked_) {
        TRACKMOUSEEVENT tme{};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;  // 默认收不到 WM_MOUSELEAVE，必须显式跟踪。
        tme.hwndTrack = hwnd_;
        if (TrackMouseEvent(&tme)) hoverTracked_ = true;
    }
    if (dragPending_) {
        if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
            dragPending_ = false;   // 键已经松开，本次不是拖拽
        } else {
            const int cx = GetSystemMetrics(SM_CXDRAG);
            const int cy = GetSystemMetrics(SM_CYDRAG);
            const int dx = pt.x - dragStart_.x;
            const int dy = pt.y - dragStart_.y;
            if (dx > cx || dx < -cx || dy > cy || dy < -cy) {
                dragPending_ = false;
                // SHDoDragDrop 是**模态**循环：它返回之前消息都在它自己手里，
                // 窗口可能已经被拖动改变了状态，所以返回后不能再假设什么。
                BeginDragOut();
                if (GetCapture() == hwnd_) ReleaseCapture();
                return 0;
            }
        }
    }
    if (hDragFromX_ >= 0) {
        const customlist::HBarGeom b = HBar();
        const int travel = std::max(1, b.width - b.thumbW);
        const int dx = pt.x - hDragFromX_;
        if (dx != 0) {
            hscroll_ = std::min(std::max(hscroll_ + dx * b.maxScroll / travel, 0), b.maxScroll);
            hDragFromX_ = pt.x;
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }
    if (draggingScroll_) {
        const ScrollGeom g = Scroll();
        const int travel = std::max(1, g.height - g.thumbH);
        const int dy = pt.y - lastDragY_;
        if (dy != 0) {
            scroll_ = std::min(std::max(scroll_ + dy * g.maxScroll / travel, 0), g.maxScroll);
            lastDragY_ = pt.y;
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }
    if (marquee_) {
        marqueeCurrent_ = pt;
        UpdateMarqueeSelection();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    // 悬停：子项行（展开出来的那一行）也要有 hover —— 否则鼠标移上去毫无反应，
    // 用户不知道"这一行能不能点"。hoverPath_ 是路径而非行号，所以子项行可以直接
    // 复用同一个字段（绘制端按 TreeNodePath 比对）。
    std::wstring hover;
    if (viewMode_ != 5) {
        // 网格档一个物理行有多个项：RowFromPoint 只能给出行首项，鼠标停在
        // 第 2..N 项时会没有悬停反馈（绘制端按路径比对）。改走命中同一份
        // GridLayout，做到"看到哪格就是哪格高亮"。
        const int idx = ItemFromPoint(pt);
        if (idx >= 0 && idx < static_cast<int>(items_.size()))
            hover = items_[static_cast<size_t>(idx)].path;
    } else {
        const int hoverRow = RowFromPoint(pt);
        if (hoverRow >= 0) {
            const customlist::Row& r = rows_[static_cast<size_t>(hoverRow)];
            if (r.kind == customlist::Row::Kind::Child)
                hover = customlist::TreeNodePath(this, r.nodeIndex);
            else if (r.kind == customlist::Row::Kind::Item && r.itemIndex >= 0 &&
                     r.itemIndex < static_cast<int>(items_.size()))
                hover = items_[static_cast<size_t>(r.itemIndex)].path;
        }
    }
    if (hover != hoverPath_) {
        hoverPath_ = hover;
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return 0;
}

LRESULT CustomFileListView::OnMouseWheel(int delta) {
    if (items_.empty()) return 0;
    // Shift+滚轮 = 横向（资源管理器 / Everything 同款）。加了几列属性列之后横向
    // 是常用动作，而带 Shift 的纵向滚轮是最顺手的入口（触控板的横滑走
    // WM_MOUSEHWHEEL，见 HandleWheelAt）。
    if ((GetKeyState(VK_SHIFT) & 0x8000) != 0 && NeedsHScrollbar()) {
        wheelAccum_ += delta;
        const int n = wheelAccum_ / WHEEL_DELTA;
        if (n == 0) return 0;
        wheelAccum_ -= n * WHEEL_DELTA;
        // 滚轮向上（delta > 0）= 看左边 ⇒ 偏移减少。
        const customlist::HBarGeom b = HBar();
        hscroll_ = std::min(std::max(hscroll_ - n * theme_.S(60), 0), b.maxScroll);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    // 【余数必须跨消息累计】高精度滚轮（触摸板/精密鼠标）一次只发 30/60，
    // 直接 delta/120 会被截成 0，滚动完全没反应。累计到满一格再走。
    wheelAccum_ += delta;
    const int notches = wheelAccum_ / WHEEL_DELTA;
    if (notches == 0) return 0;
    wheelAccum_ -= notches * WHEEL_DELTA;
    // 【别用 max(1, …)】负 delta 时 `delta / 120 * 3` 是 -3，套上 max(1, …)
    // 会被抬成 +1 —— 向下滚反而往上走。这里用有符号乘法，方向天然正确。
    const int rows = notches * 3;
    const int maxScroll = std::max(0, RowCount() - VisibleRows());
    scroll_ = std::min(std::max(scroll_ - rows, 0), maxScroll);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    return 0;
}

