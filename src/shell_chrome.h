// Shell 视图里"由我们接管像素"的地方的统一入口：列标题覆盖窗。
//
// 【为什么要有这层门面】接管必须挂在同样的三个时机（视图建好 / 换肤 / 销毁），
// 而 `shell_view_theme.cpp` 已经超过 500 行基线（欠账只能变少）。把几个 Install
// 收成一个入口，接入点的行数就不变；以后再加别的接管也照此办理。
//
// 【曾经在这里接过"列表底色"，已证伪并删除】
// 曾经的判断：列表底比别处亮 25 级，是因为 shell 的 `SHELLDLL_DefView` 画了
// `#191919`，只要子类化它的 `WM_ERASEBKGND` 改刷纯黑就能压掉。
// 实测三重否定：
//   1. 子类化 `WM_ERASEBKGND` 后读数**一点没变** ⇒ 那层底不走擦除消息；
//   2. 跨进程 `PatBlt(BLACKNESS)` 直接刷三个候选窗口的 DC，屏幕读数也不变
//      （不改 DC 的 dirty 状态 ⇒ 不会触发重绘）；
//   3. `SetClassLongPtr(GCLP_HBRBACKGROUND)` 返回 err=5（跨进程改类刷被拒），
//      `SetWindowTheme` 三种模式（关样式 / DarkMode_Explorer / 还原）全无效。
// ⇒ 那层 25 **改不掉**，只能让别处跟它对齐。做法见 shell_header.cpp /
//   shell_scrollbar.cpp 的 PaintOverlay：底色取 `t.viewBg`（= #191919）而不是
//   `BarBackgroundFill`（材质下返回纯黑）。
#pragma once
#include <windows.h>

struct Theme;
struct IShellView;

namespace shellchrome {

// 建/更新接管。可反复调用（导航、换肤、尺寸变化后都要调）。
void Install(HWND container, HWND viewRoot, IShellView* view, const Theme* theme);

// 主题变化后按新 Theme 重画（不改几何）。
void Repaint(HWND container);

// 容器销毁前调：结束轮询、销毁覆盖窗、摘子类。
void Detach(HWND container);

}  // namespace shellchrome
