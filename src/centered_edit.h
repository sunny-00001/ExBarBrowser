// 单行视觉、文字垂直居中的原生 EDIT —— 共享组件（唯一实现）。
//
// 【为什么用 ES_MULTILINE】单行 EDIT 的文字恒贴客户区顶：EM_POSFROMCHAR 量到的
// y 恒为 0，EM_SETRECT 对单行无效，挪窗口只能在"上宽下窄 / 上窄下宽"之间翻。
// 多行 EDIT 的 EM_SETRECT 是 Windows 唯一能精确指定文字行位置的公开机制 ——
// 因此这里用 ES_MULTILINE 取这个能力，ES_AUTOHSCROLL 保证不真换行。
// Enter / Esc / Tab 由调用方的子类回调拦截（多行 EDIT 默认会吃这些键）。
//
// 【组件边界】只管"创建 / 字体 / 几何居中"这三件两处都会写错的事；
// 配色（WM_CTLCOLOREDIT）与交互子类留给调用方 —— 搜索框/数字框配色本就不同，
// 强行统一反而会破坏各自的语义。
#pragma once
#include "common.h"
#include "theme.h"

namespace ui {
namespace edit {

// 创建控件。extraStyle 传调用方特有的样式（ES_RIGHT / ES_CENTER 等）。
// 刻意不加 WS_VISIBLE：显示时机由调用方决定（地址框编辑态才露、数字框按需露）。
HWND Create(HWND parent, const Theme& theme, DWORD extraStyle = 0);

// 设字体：创建与主题切换都走这里，避免两处各写 WM_SETFONT 而分叉。
void SetFont(HWND edit, HFONT font);

// 主题化（深色模式配色）。由调用方按需调用 —— 有的宿主自己处理 WM_CTLCOLOREDIT。
void ApplyTheme(HWND edit, bool dark);

// 摆位 + 垂直居中：
//   x, y, w  窗口在父窗口客户区的位置与宽度
//   innerH  内腔高（EDIT 窗口占满它）
//   lineH   文字行高（EM_SETRECT 把文字行放到内腔垂直正中）
//   leftPad 文字相对客户区左边的内缩（默认 0 = 贴着窗口左缘）。
//           典型用途：控件比可见文字宽（有边框/内白）时，让文字落在指定 x 上，
//           而不是落在窗口左缘 —— 就地改名框靠它把文字钉回行文字的 x，
//           否则按 F2 的瞬间名字会横向跳一段。
// 多行 EDIT 的文本矩形坐标相对客户区，故矩形顶 = (innerH - lineH) / 2；
// 文字与原生选中高亮都落在这一行上，上下留白必然相等。
void Place(HWND edit, int x, int y, int w, int innerH, int lineH, int leftPad = 0);

// 只更新文字矩形（窗口已 MoveWindow 过、只 lineH 变化时用）。
void SetTextRect(HWND edit, int w, int innerH, int lineH, int leftPad = 0);

}  // namespace edit
}  // namespace ui
