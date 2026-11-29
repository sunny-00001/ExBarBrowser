// 窗口类的注册与"自绘子窗口"的统一外壳（唯一实现）。
//
// 收编理由：RegisterClassW 在 11 个文件各写一遍，每份都是同样的 8 行
//   WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr);
//   wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.lpszClassName = ...; RegisterClassW(&wc);
// 再配一个 `bool g_classReady` 门闩。而且**其中 7 处**注册时把 lpfnWndProc 填成
// DefWindowProcW，创建窗口后再用 SetWindowLongPtrW(GWLP_WNDPROC) 换掉 —— 这不是
// 必要手段，只是照着上一份抄的结果：窗口还没创建，直接注册真实 WndProc 即可。
//
// 规则 R12 目标：窗口类 ≤3（Lister / Popup / Dialog）。现实仍多，但至少
// "注册"这件事现在只有一份实现，新增一个类是一行调用而不是 8 行样板 + 一个静态变量。
#pragma once
#include <windows.h>

struct Theme;  // 全局 Theme（theme.h）；不能在 namespace win 内前置声明

namespace win {

// 注册一次（幂等）。style 可加 CS_DBLCLKS / CS_DROPSHADOW；
// hIcon 只在顶层窗口类需要（子窗口传 nullptr）。
// 返回 false = 注册失败（类名冲突或系统资源不足），调用方应据此放弃创建。
bool RegisterClassOnce(const wchar_t* name, WNDPROC proc, UINT style = 0, HICON icon = nullptr);

// 创建自绘子窗口 + 挂 this 指针（GWLP_USERDATA）+ 统一 WndProc 转发。
// 省掉"SetThis + SetWindowLongPtrW(GWLP_WNDPROC)"这套事后补丁。
// 已注册的类必须用注册时的真实 WndProc；本函数不再改写窗口过程。
//
// heightPx 是**已缩放的像素**（调用方传 theme.S(h96)）；初始宽度统一 100，
// 随后由 Layout/Resize 决定真实几何。style 默认可见子窗口。
HWND CreateChild(const wchar_t* cls, HWND parent, void* self, int heightPx,
                 HINSTANCE inst = nullptr,
                 DWORD style = WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN);

// 创建顶层/弹出窗口（带 this 指针）。exStyle 用于 WS_EX_TOOLWINDOW 等。
HWND CreatePopup(const wchar_t* cls, HWND owner, void* self, DWORD exStyle, DWORD style, int x,
                 int y, int w, int h, const wchar_t* title = L"");

// 给原生控件套主题（EDIT / LISTBOX / TREEVIEW…）。
// 以前 nav_bar / popup_list / shell_view 各写一遍同一个三元表达式
// `dark ? L"DarkMode_<X>" : L"Explorer"`，且 X 取值散落（CFD / Explorer）。
//
// subApp 是深浅两套 SubAppName 的**共同后缀**：
//   "Explorer" → 深色用 DarkMode_Explorer（列表/树/滚动条）
//   "CFD"      → 深色用 DarkMode_CFD（编辑框，即 Common File Dialog 那套）
void ThemeControl(HWND h, bool dark, const wchar_t* subApp = L"Explorer");

// 标准控件的"字体 + 视觉样式"一次设齐。prompt / 序列 / 鼠标规则三个对话框
// 以前各写一遍 WM_SETFONT + ThemeControl；字体漏设的表现是深色对话框里
// 一段系统 9pt 字，和主题字体明显不同号。EDIT 的 subApp 传 L"CFD"。
void ThemeControlWithFont(HWND h, HFONT font, bool dark, const wchar_t* subApp = L"Explorer");

// 原生控件（EDIT / STATIC / BUTTON / LISTBOX）的底色与画刷：全工程唯一实现。
// WM_CTLCOLOREDIT / WM_CTLCOLORSTATIC / WM_CTLCOLORBTN / WM_CTLCOLORLISTBOX
// 一律调它 —— 这四个消息回答的是同一个问题"这个控件底下垫什么色"，
// 分散实现就会出现"同一个弹层里按钮是 bg、列表是 listBg、编辑框是 editBg、
// 材质下还各差一档"。
// 文字色不在里面定 —— 占位文字要比正文淡，那是各控件自己的语义。
//
// 四档都是"位置语义"，不是四套配色：底色取值仍只有一处（editBg / bg / listBg）。
//   kField              输入框态 —— editBg。地址框/搜索框**获得焦点**时、对话框输入框。
//   kSurface            栏位表面 —— BarBackgroundFill（无材质是 bg，材质下是纯黑遮罩）。
//                       搜索框**失焦**时用这一档：它此时只是"栏上一块可点区域"，
//                       不该有一条比栏底亮的底。进度窗的按钮也是这一档。
//   kListSurface        列表表面 —— SurfaceBackgroundFill(listBg)。下拉列表 / 建议列表。
//                       与 kSurface 分开是因为列表底比栏底亮一档（深色 #202020 vs #191919），
//                       混用会让列表行间的 1px 缝隙露出栏底色。
//   kTransparentSurface 对话框客户区 —— 纯黑透材质（周围 STATIC 已是遮罩，控件若
//                       用实色会从材质里凸出一块方块）。
enum class CtlBacking { kField, kSurface, kListSurface, kTransparentSurface };
HBRUSH ApplyCtlBackground(HDC dc, const ::Theme& theme, CtlBacking backing);

// WM_CTLCOLORSTATIC / WM_CTLCOLOREDIT 的唯一实现（原生控件对话框专用）。
// static 用 bg/sub，EDIT 转给 ApplyCtlBackground（底色取值只有那一处）。
// 【深色+材质】框延伸把子窗口像素也当遮罩：实色底会被洗成 ~101 灰，dimText(154)
// 压在上面只有 1.6:1，读不清。此时改黑刷（完全透材质）+ text 主文字色。
// 判据收口在函数内（BackdropFrameActive），调用方不各写一遍。
// 返回 false = 这条消息不归它管，调用方继续 DefWindowProc。
bool DialogCtlColor(UINT msg, WPARAM w, const ::Theme& theme, LRESULT* result);

}  // namespace win
