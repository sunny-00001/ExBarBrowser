// 原生 shell 文件列表**竖直滚动条**的自绘（藏原生条 + 覆盖窗口）。
//
// ============================ 机制（全部实测，别重推） ============================
//
// 【原生 shell 的滚动条是一个真实控件窗口】
// `DirectUIHWND → CtrlNotifySink → ScrollBar`，实测 `style=0x50000001`
// （`WS_CHILD|WS_VISIBLE|SBS_VERT`）、窗口 17x462、客户区 16x461。
// 它是标准垂直滚动条控件，滚动状态**完全可读**：
//     GetScrollInfo(sb, SB_CTL, &si) → min=0 max=6299 page=1846 pos=0
// 注意必须传 `SB_CTL`（对滚动条控件自身）；传 `SB_VERT` 必然失败。
// 旧文档曾据 `WS_VSCROLL=False` + `GetScrollInfo` 失败判定它"是空壳、不可行" ——
// 三条都不成立：`WS_VSCROLL` 是**父窗口**的样式位，独立 ScrollBar 用 `SBS_VERT`。
//
// 【但直接子类化它自绘**没有用**】A/B 实测（材质开/关逐点比对）：
//     列头      开=(25,25,25)    关=(25,25,25)     逐点相同 ⇒ 不参与遮罩
//     内容区     开=(94,94,94)    关=(25,25,25)     不同     ⇒ 参与遮罩
//     滚动条槽   开=(23,23,23)    关=(23,23,23)     逐点相同 ⇒ 不参与遮罩
//     滑块      开=(23,23,23)    关=(23,23,23)     逐点相同 ⇒ 不参与遮罩
// ⇒ `ScrollBar` 窗口自己的像素**根本不进顶层窗口的框延伸遮罩**（shell 子树里
//   由它自己绘制的像素都这样），所以把槽刷成纯黑也只会变成"更黑的黑"。
//   列头同理，这就是"列标题与滚动条割裂"的机制。
//
// 【藏掉它，那块就参与遮罩了】跨进程 `ShowWindow(sb, SW_HIDE)` 后采同一点：
//     材质开=(109,109,109)   材质关=(20,20,20)
//   109 = 84(材质) + 25(#191919，DirectUI 画的背景) ⇒ 露出的父窗口**参与遮罩**。
//   这正是旧版本读数 109 的来源：那时滚动条没显示，露出的就是这块。
//   顺带说明"之前为什么可以"：能透的是"没被 shell 自己绘制覆盖的地方"，
//   一旦原生滚动条显示出来，它就盖上一层不进遮罩的死色。
//
// 【滚动仍可驱动】隐藏后向 `CtrlNotifySink` 发 `WM_VSCROLL` 实测有效：
//     SB_TOP      pos 4328 → 0     画面变了 ✓
//     SB_PAGEDOWN pos 3696 → 4328  画面变了 ✓
//
// ============================ 做法 ============================
// 1. 找到原生 `ScrollBar`（**竖直与水平两条都要**，见下），`ShowWindow(SW_HIDE)`；
//    定时器守护（DirectUI 可能在布局变化时把它加回来）。
// 2. 在容器上建一个**普通**（非 layered）覆盖窗口，位置与原生条重合。
//    它挂在我们的 `TabView` 下、Z 序在 shell 之上 ⇒ 像素参与遮罩
//    （与 `CustomFileListView` 同一机制：自绘列表整窗透材质就是这么来的）。
// 3. 覆盖窗口里：槽填 `t.bg`（= viewBg，深色 #191919），滑块 `FillRound(t.listHot)`。
//    **不能填纯黑**：见下面"槽色"那段实测。
// 4. 鼠标自己接：拖滑块 → 换算目标 pos → `WM_*SCROLL` 逼近（只用
//    `SB_TOP/BOTTOM/PAGE*/LINE*`，`SB_THUMBPOSITION` 对这类控件实测不可靠）。
// 5. 60ms 轮询 `GetScrollInfo`，位置变了就重画滑块。
//
// ====================== 横向滚动条（2026-11-29 补） ======================
//
// 【它是第二个独立窗口，不是同一个控件】DirectUI 在内容溢出时建**两个**
// `ScrollBar`：
//     竖直：`CtrlNotifySink(2529,143,2550,1560)` → `ScrollBar`  `SBS_VERT`
//     水平：`CtrlNotifySink(230,539,749,560)`   → `ScrollBar`  无 `SBS_VERT`
// 水平条只在"列总宽超出视图宽"时出现（实测 780x600 窗口下才 vis=1；
// 1103x801 与全屏下都不出现）。旧实现只匹配 `SBS_VERT` ⇒ 横条一直是原生黑条。
//
// 【`SBS_HORZ` 无法用位测】它等于 0，`style & SBS_HORZ` 恒为真。只能反判：
// 有 `SBS_VERT` 的是竖条，否则是横条。
//
// 【`SB_*` 码横竖同值】`SB_LINELEFT==SB_LINEUP==0`、`SB_PAGERIGHT==SB_PAGEDOWN==3`、
// `SB_LEFT==SB_TOP==6`、`SB_RIGHT==SB_BOTTOM==7` —— 数值本就相同，只有消息
// （`WM_VSCROLL` / `WM_HSCROLL`）不同。所以跳位函数可以共用一份。
//
// ====================== 槽色（2026-11-29 定案） ======================
//
// 槽**必须**画 `t.bg`（深色 #191919），不能画 `BarBackgroundFill`（材质下返回纯黑）。
// 实测同一帧同 y（材质开 / 关）：
//     滚动槽（纯黑）        61 / 23   ⇒ 内容贡献 0
//     文件列表底（shell）   86 / 25   ⇒ 内容贡献 25
// 遮罩强度两边相同（都是 61），差的 25 就是"我们画 0、shell 画 25"。
// 用户报的"滚动条还是黑色的"= 两侧 86、中间一条 61 的黑缝。
// 同一处修正也应用在 `shell_header.cpp` 的列标题带上（表头带同理）。
#pragma once
#include <windows.h>

struct Theme;

namespace shellscroll {

// 隐藏原生滚动条 + 建/更新覆盖窗口。可反复调用（导航、换肤、尺寸变化后都要调）。
// container 是我们的 TabView；viewRoot 是 SHELLDLL_DefView（找不到原生条时用它兜底）。
// theme 必须比这些窗口活得久（传 ShellView::theme_ 的地址）。
void Install(HWND container, HWND viewRoot, const Theme* theme);

// 主题变化后按新 Theme 重画（不改几何）。
void Repaint(HWND container);

// 容器销毁前调：结束轮询、销毁覆盖窗口、把原生条还原（避免留下隐藏状态）。
void Detach(HWND container);

}  // namespace shellscroll
