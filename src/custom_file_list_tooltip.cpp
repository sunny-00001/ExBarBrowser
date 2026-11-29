// 自绘文件列表：名称列 tooltip（实现在 custom_file_list.h 声明的 RebuildTooltip）。
//
// 【为什么单独成文件】tooltip 走工程唯一的 ui::TooltipHost（TTTOOLINFOW_V1_SIZE=56
// 的那个），逻辑独立；放这里避免把已达 500 行棘轮边缘的 actions/paint 再撑大。
//
// 【语义】两列各有自己的提示：
//   · 名称列：只在名称被省略时给出提示，提示文本是 rawName（含扩展名的完整原名）
//     —— 与 Explorer 一致：显示名可能被系统去掉已知扩展名，但悬浮提示要给全名。
//   · 状态列：图标没有文字，压上去给出这一档的含义（"仅在线" / "此设备可用"）。
//     没有状态的行不给提示（与"没有状态就不画图标"同口径）。
//
// 【截断判断必须与绘制同源】判断"是否被省略"用的是**绘制文本 it.name** 和
// **绘制时的文字可用框**：PaintRows 用 NameTextRect(cellRect(kName)) 画 it.name，
// 本处就复用同一个 NameTextRect 算可用宽。曾经这里拿 rawName 配 `列宽-S(28)`
// 另算一套宽：文本更长、宽又更宽，于是"画得下却提示 / 画不下却不提示"两种误判
// 都可能发生。现在判断归判断（it.name + 绘制框），提示归提示（rawName 全名）。
// hover 行变化、滚动、列宽变化、重绘后都会重建。
#include "custom_file_list.h"

#include "ui_draw.h"

void CustomFileListView::RebuildTooltip() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    tooltip_.Attach(hwnd_, theme_.S(600));

    const int hoverIdx = hoverPath_.empty() ? -1 : [&]() -> int {
        for (size_t i = 0; i < items_.size(); ++i)
            if (items_[i].path == hoverPath_) return static_cast<int>(i);
        return -1;
    }();
    if (hoverIdx < 0) {
        tooltip_.SetTools({});   // 没悬停行：撤掉全部工具
        return;
    }

    const auto cols = Columns();
    const RECT& nameCol = cols[kName];
    const Item& it = items_[static_cast<size_t>(hoverIdx)];

    // 行矩形（整行高）：下面两条提示都用它做垂直范围。
    // 垂直位置按**行**下标算（分组头也占一行），横向下标仍是项下标。
    const int hoverRow = RowOfItem(hoverIdx);
    const RECT rowRect = {
        nameCol.left,
        HeaderHeight() + (hoverRow - scroll_) * RowHeight(),
        nameCol.right,
        HeaderHeight() + (hoverRow - scroll_ + 1) * RowHeight(),
    };

    // ① 状态列：图标本身没有文字，"这朵云/这个对勾是什么意思"只能靠猜。
    // 只在光标**真的压在该列单元格上**时才提示（与名称列"只取文字区"同一手法），
    // 否则鼠标在名称列时会被状态提示抢走。
    // 光标位置直接问系统而不另存 hover 列号：RebuildTooltip 由绘制/移动/滚动
    // 三处调用，多存一份 hover 列就多一处要同步的状态。
    // 用 EffectiveCloud 而不是 it.cloudState：单元格画的是"属性位 + 同步引擎答案"
    // 合成后的那一档，提示必须说同一件事 —— 否则列上写"同步中"、悬停却说"仅在线"。
    const CloudState cs = EffectiveCloud(it);
    if (cs != CloudState::None) {
        POINT cur{};
        if (GetCursorPos(&cur) && ScreenToClient(hwnd_, &cur)) {
            const RECT st = {cols[kStatus].left, rowRect.top, cols[kStatus].right,
                             rowRect.bottom};
            if (PtInRect(&st, cur)) {
                tooltip_.SetTools({{st, CloudStateLabel(cs)}});
                return;
            }
        }
    }

    // ② 名称列：被省略时才提示全名。
    // 与 PaintRows 画 it.name 时用的矩形同源：同一横向几何、同一绘制文本。
    // 行矩形用 nameCol（整列高）传给 NameTextRect，只用其左右算可用宽。
    const RECT textRect = NameTextRect(nameCol);
    const int avail = static_cast<int>(textRect.right - textRect.left);

    HDC dc = GetDC(hwnd_);
    const bool truncated = ui::MeasureText(dc, theme_.font, it.name) > avail;
    ReleaseDC(hwnd_, dc);
    if (!truncated) {
        tooltip_.SetTools({});
        return;
    }

    // 工具矩形用名称列的整列高（垂直命中覆盖整行）；水平只取文字区，
    // 避免鼠标在相邻列时误触发这条提示。
    const RECT row = {
        nameCol.left + theme_.S(2),
        rowRect.top,
        nameCol.right,
        rowRect.bottom,
    };
    tooltip_.SetTools({{row, it.rawName}});
}
