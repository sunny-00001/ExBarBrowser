// 自绘文件列表：键盘输入（方向键/键入定位）与拖放边缘滚动。
// 从 custom_file_list_actions.cpp 拆出（原 493-596 行）：这三个函数只依赖
// custom_file_list.h 声明的成员与 VisibleRows()/HeaderHeight()，不需要
// shell_ops/text_file，故可独立成一个 TU。
#include "custom_file_list.h"

#include "custom_file_list_grid.h"  // 网格档上下/翻页的 perRow 几何
#include "custom_file_list_tree.h"  // 左右方向键：折叠/展开焦点行

#include <algorithm>
#include <cwctype>

LRESULT CustomFileListView::OnKeyDown(WPARAM key, LPARAM lParam) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (ctrl && key == 'F') {
        PromptNameFilter();
        return 0;
    }
    // Esc：框选中 = 取消这次框选（回到按下前的选中集，与资源管理器一致）；
    // 否则清空选中。**必须自己接**：自绘层拿着焦点，shell 收不到 Esc，
    // 不接的表现是"按 Esc 没反应，选中还在"。
    if (key == VK_ESCAPE) {
        if (marquee_) {
            marquee_ = false;
            if (GetCapture() == hwnd_) ReleaseCapture();
            selectedPaths_ = marqueeBase_;
        } else if (!selectedPaths_.empty()) {
            selectedPaths_.clear();
            focusPath_.clear();
        } else {
            return 0;   // 本来就没选中：不吃键，让上层（关标签等）拿到 Esc
        }
        NotifySelection();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    if (items_.empty()) return DefWindowProcW(hwnd_, WM_KEYDOWN, key, lParam);
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    int idx = IndexOfPath(focusPath_);
    // 滚动量按**行**算（含分组头），而 idx 是项下标：两者只在关分组时相等。
    const int maxScroll = std::max(0, RowCount() - VisibleRows());
    // 网格/列表档：一个物理行放 perRow 个项。上下键必须跳一整行，翻页跳
    // 一整屏的行数×perRow；否则"按↓在同一行横着走、PageDown 只前进一行"。
    // 详细信息档 perRow=1，以下式子自动退化成原来的逐项行为。
    const bool grid = viewMode_ != 5;
    int perRow = 1;
    if (grid) {
        const auto g = customlist::LayoutForMode(viewMode_, theme_.dpi, ContentWidth());
        perRow = g.valid ? std::max(1, g.perRow) : 1;
    }
    switch (key) {
        case VK_HOME:
            scroll_ = 0;
            idx = 0;
            break;
        case VK_END:
            scroll_ = maxScroll;
            idx = static_cast<int>(items_.size()) - 1;
            break;
        case VK_UP:
            idx = idx < 0 ? 0 : std::max(0, idx - perRow);
            break;
        case VK_DOWN:
            idx = idx < 0 ? 0 : std::min(static_cast<int>(items_.size()) - 1, idx + perRow);
            break;
        case VK_PRIOR:
            idx = idx < 0 ? 0 : std::max(0, idx - VisibleRows() * perRow);
            break;
        case VK_NEXT:
            idx = idx < 0 ? 0
                          : std::min(static_cast<int>(items_.size()) - 1,
                                     idx + VisibleRows() * perRow);
            break;
        case VK_SPACE:
            if (idx >= 0) SelectAt(idx, true, false);
            return 0;
        case VK_RETURN:
            if (idx >= 0) OpenItem(idx);
            return 0;
        // 左右方向键：折叠/展开焦点行（详细视图）。以前这两键压根没有分支，
        // 文档 §4 记的就是这个缺口；DOpus / 资源管理器的树都是这个键位。
        //
        // 【语义】左 = 收起当前（已展开则收起；未展开则跳到父项 —— 这里没有
        // "父项"概念，所以只做收起）；右 = 展开。焦点行由 focusPath_ 决定，
        // 它只可能是 items_ 里的项（子项行不参与选中，见 rows.h 的说明）。
        case VK_LEFT:
        case VK_RIGHT: {
            // 网格档没有树节点可折叠：左右键按逐项移动（资源管理器图标视图同款）。
            if (grid) {
                idx = idx < 0 ? 0
                              : (key == VK_LEFT ? std::max(0, idx - 1)
                                                : std::min(static_cast<int>(items_.size()) - 1,
                                                           idx + 1));
                break;
            }
            const std::wstring fp = focusPath_;
            if (fp.empty()) return 0;
            if (!customlist::IsExpanded(this, fp)) {
                if (key == VK_RIGHT) (void)customlist::ToggleFolder(this, fp);
                return 0;
            }
            if (key == VK_LEFT) (void)customlist::ToggleFolder(this, fp);
            return 0;
        }
        default:
            return DefWindowProcW(hwnd_, WM_KEYDOWN, key, lParam);
    }
    // 【键盘范围多选】Shift+方向/Home/End 走与鼠标 Shift+点击同一条 SelectAt，
    // 锚点来自 focusPath_（第 7 项修复后不再被同步清空）。以前这里写死
    // SelectAt(idx,false,false)，方向键永远清空式单选，键盘用户做不了范围选。
    SelectAt(idx, ctrl, shift);
    // 保证光标行可见。
    ScrollRowIntoView(idx);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    return 0;
}

void CustomFileListView::AutoScrollOnDrag(POINT screen) {
    if (!hwnd_ || !IsWindow(hwnd_) || items_.empty()) return;
    POINT pt = screen;
    ScreenToClient(hwnd_, &pt);
    const int edge = 24;  // 距上下边缘 24px 内开始滚
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int top = HeaderHeight();
    const int bottom = rc.bottom;
    int delta = 0;
    if (pt.y >= top && pt.y < top + edge)
        delta = -1;
    else if (pt.y > bottom - edge && pt.y <= bottom)
        delta = 1;
    if (delta == 0) return;
    const int maxScroll = std::max(0, RowCount() - VisibleRows());
    const int next = std::min(std::max(scroll_ + delta, 0), maxScroll);
    if (next != scroll_) {
        scroll_ = next;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void CustomFileListView::OnChar(WPARAM ch) {
    const wchar_t c = static_cast<wchar_t>(ch);
    // 只认可打印字符（字母/数字/空格/点等），控制字符交给 OnKeyDown。
    if (c < 0x20 || items_.empty()) return;
    const DWORD now = GetTickCount();
    if (now - typeAheadTick_ > 1000) typeAhead_.clear();  // 超过 1s 视为新前缀
    typeAheadTick_ = now;
    typeAhead_.push_back(static_cast<wchar_t>(towlower(c)));

    // 从当前焦点的下一项开始环形扫描，跳过焦点自身，敲同一个字母能逐项循环。
    const int n = static_cast<int>(items_.size());
    const int cur = IndexOfPath(focusPath_);
    for (int k = 1; k <= n; ++k) {
        const int i = (cur + k) % n;
        const std::wstring& name = items_[static_cast<size_t>(i)].rawName;
        if (name.size() < typeAhead_.size()) continue;
        bool match = true;
        for (size_t j = 0; j < typeAhead_.size(); ++j) {
            if (static_cast<wchar_t>(towlower(name[j])) != typeAhead_[j]) {
                match = false;
                break;
            }
        }
        if (match) {
            SelectAt(i, false, false);
            ScrollRowIntoView(i);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }
}
