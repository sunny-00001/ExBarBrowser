// 导航树**竖直滚动条**的自绘（把原生条的非客户区压成 0 宽，在客户区里自己画）。
//
// 【为什么不是"盖在原生滚动条上"】第一版就是那么做的（子类接管 WM_NCPAINT，
// DefSubclassProc 之后重画那条 16px 带子），`PrintWindow(PW_RENDERFULLCONTENT)`
// 读回 `84`（看着像"材质透出来了"），但**用户在真屏幕上看到的是纯黑**：
// 拖动滑块时它还会变成材质色、松开又变回黑。⇒ **非客户区**那条带子的像素不参与
// 框延伸遮罩（PrintWindow 拿到的是 DWM 合成结果，会骗人）。
// 教训：判"用户看到什么"只能信屏幕，`PrintWindow` 只能判"应用自己画了什么"。
//
// 【为什么也不是"ShowScrollBar(SB_VERT, FALSE) 去掉样式位"】第二版是那么做的，
// 用户又报了两条：
//   · `没法用滚轮滚动滚动条` —— TreeView 的 `WM_MOUSEWHEEL` 处理看 `WS_VSCROLL`
//     样式位决定滚不滚，样式位没了滚轮就哑了（"消息处理与样式位无关"是**错的**）；
//   · `点击导航树，黑色导航条还是会一闪而过` —— 控件在内容/尺寸变化时把样式位加
//     回来，系统先画一帧原生条，我们下一帧才藏掉 ⇒ 闪一下。
//
// 【现在的做法：保留样式位，把非客户区带子的宽度压成 0】在 `WM_NCCALCSIZE` 里
// 把客户区右边界往右推"系统刚给滚动条留的那一条"（带宽实测 `rgrc[1].right -
// rgrc[0].right`，不查 `SM_CXVSCROLL`，天然带 DPI），让客户区**盖满**整个窗口：
//   · 非客户区宽度 = 0 ⇒ 系统那条滚动条**没有任何像素可画**（不是被盖住，是不存在）；
//   · `WS_VSCROLL` 一直保留 ⇒ 滚轮 / 滚动状态 / 原生命中全按控件自己的逻辑走；
//   · 那一截现在是**客户区**，由树自己的背景（`TVM_SETBKCOLOR`，材质下纯黑）填
//     ⇒ 遮罩后就是材质 ⇒ **轨道天然正确，我们一行都不用画**（与
//     `custom_file_list_paint.cpp:384` 同一个道理：画在客户区才吃得到遮罩）。
//   · 滑块与拖拽仍由我们自己画/自己接（见下）。
//
// 【跳位只能用"页/行"消息，不能用 SB_THUMBPOSITION】实测：对 `SysTreeView32` 发
// `WM_VSCROLL(SB_THUMBPOSITION/SB_THUMBTRACK, n)`，`nPos` 纹丝不动；
// `SetScrollInfo(SIF_POS)` 与 `TVM_ENSUREVISIBLE` 是**假成功**（`nPos` 变成目标值、
// `TVGN_FIRSTVISIBLE` 不变 ⇒ 数字动了画面没动）。真正搬画面的只有
// `SB_LINEUP/DOWN`、`SB_PAGEUP/DOWN`、`SB_TOP`、`SB_BOTTOM`。见 `ScrollToPos`。
//
// 【滚动状态从哪读】`GetScrollInfo` 拿不到时退回 `TVM_GETCOUNT` + 行高现算，
// 见 `ReadScroll`（正常情况下不会走到）。
#pragma once
#include "common.h"

struct Theme;

namespace navpane {

// 处理树的 `WM_NCCALCSIZE`：把非客户区里"让给竖直滚动条"的那一条收回来，
// 使客户区盖满整个窗口。返回 true = 已处理（调用方直接 return 0）。
//
// 判据用样式位而不是硬算坐标：只有 `WS_VSCROLL` 真的开着时系统才留了那一条，
// 否则客户区本来就满宽，再推一次会推出窗口外。
bool HandleNcCalcSize(HWND tv, WPARAM wp, LPARAM lp);

// 装好子类之后调一次：强制重算非客户区，让 `HandleNcCalcSize` 立刻生效。
// 不调的话，控件创建时那次 `WM_NCCALCSIZE` 早于子类安装，客户区会一直窄一条。
void ApplyNoNcBand(HWND tv);

// 在树的客户区右侧画滑块。dc 传 nullptr 表示自己 GetDC。
// 不需要滚动时静默返回（此时右侧那一截就是普通树背景）。
void PaintScrollbar(HWND tv, HDC dc, const Theme& t);

// 鼠标消息路由（`WM_LBUTTONDOWN` / `WM_MOUSEMOVE` / `WM_LBUTTONUP`，pt 为客户区坐标）。
//
// 返回 true = 这一条被滚动条吃掉了，调用方**不要**再交给树。
// 三条分开处理的原因是语义不同：
//   · DOWN 落在滑块上 ⇒ 起拖拽 + SetCapture；落在轨道空白 ⇒ 翻页；
//   · MOVE 只在拖拽中吃掉（否则会顺手把"拖动滑块"变成"框选/选中某行"）；
//   · UP 只在拖拽中吃掉。
bool ScrollbarHandleMouse(HWND tv, UINT msg, POINT pt, const Theme& t);

// 结束拖拽（捕获丢失时也要调）。返回 true 表示刚才确实在拖。
bool ScrollbarMouseUp(HWND tv);

}  // namespace navpane
