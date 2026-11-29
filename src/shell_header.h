// 原生 shell 文件列表**列标题**的透材质自绘（盖一层窗口，自己画标题）。
//
// ============================ 为什么必须"盖" ============================
//
// 【列标题没有 HWND】递归枚举 `DirectUIHWND` 全部后代只有两个
// `CtrlNotifySink` + `ScrollBar`，没有任何表头窗口；沿列标题横线做
// `WindowFromPoint` 一律命中 `DirectUIHWND` 本身。`GetClientRect` 与
// `GetWindowRect` 同尺寸（860x577，高度差 0）⇒ 它也不在非客户区，
// `WM_NCCALCSIZE` 压带宽那招（导航树滚动条用的）在这里无从下手。
//
// 【它是 DirectUI 自己画的不透明像素】材质开/关逐点比对：列标题恒为
// `(25,25,25)`，内容区 25 → 94。藏掉 `DirectUIHWND` 后同一点变 `(95,95,95)`
// ⇒ **底下本来是透的**，只是被 DirectUI 这层不透明像素盖住了。
// 滚动条能修是因为它有 HWND 可以藏；列标题没有，只能**盖**。
//
// 【为什么不能"把像素取过来做减法"】两条路都实测死了：
//   - `GetDC(DirectUIHWND)` + `BitBlt`：88.7% 逐点一致，混着陈旧内容与通道错位
//     的像素（还带着桌面壁纸色）⇒ 不可信；
//   - `PrintWindow(PW_CLIENTONLY|PW_RENDERFULLCONTENT)`：与屏幕逐色相同，可信，
//     但整客户区一次 **39.3 ms** ⇒ 放进轮询等于烧一个核。
// ⇒ 只剩自己排版重画。
//
// ============================ 做法 ============================
// 1. 在容器（我们的 `TabView`）上建一个 `STATIC` 覆盖窗口，盖住表头条。
//    它是普通 GDI 子窗口 ⇒ 像素参与顶层框延伸遮罩（与滚动条覆盖窗、自绘列表同机制）。
// 2. 底色填 `BarBackgroundFill`（材质下纯黑 ⇒ 透材质），标题/分隔线/排序箭头
//    一律用主题令牌，观感与自绘列表的 `PaintHeader` 一致。
// 3. 列信息来自 `IColumnManager`（`CM_ENUM_VISIBLE` 即显示顺序）+ 宽度；
//    排序状态来自 `IFolderView2::GetSortColumns`。拿不到列 ⇒ 不接管（原生表头照旧）。
// 4. `WM_NCHITTEST` 返回 `HTTRANSPARENT`：鼠标穿透给下面的原生表头，
//    **点列排序、拖列宽、右键列菜单全部照常**，我们只负责像素。
// 5. 80ms 轮询列布局签名，变了才重画。
//
// 【已知取舍】原生表头的悬停高亮与拖列宽的指示线画在下面，会被这层盖住
// （点击与拖拽本身不受影响）。要补的话得自己按光标位置画热态，本轮未做。
#pragma once
#include <windows.h>

struct Theme;
struct IShellView;

namespace shellheader {

// 建/更新覆盖窗口。可反复调用（导航、换肤、尺寸变化后都要调）。
// container 是我们的 TabView；viewRoot 是 SHELLDLL_DefView。
// view 会 AddRef 一份（导航换视图时旧对象仍活着 ⇒ 轮询不会踩野指针），
// 由 Detach 释放；ShellView::DestroyBrowser 已经调了 Detach。
void Install(HWND container, HWND viewRoot, IShellView* view, const Theme* theme);

// 主题变化后按新 Theme 重画（不改几何）。
void Repaint(HWND container);

// 容器销毁前调：结束轮询、销毁覆盖窗口。
void Detach(HWND container);

}  // namespace shellheader
