// 窗口类注册与自绘子窗口外壳（唯一实现）。见 platform_win.h。
#include "platform_win.h"

#include "theme.h"

#include <string>
#include <unordered_set>
#include <uxtheme.h>

namespace win {
namespace {

// 已注册类名集合：以前每个文件一个 bool 门闩，11 份；这里收成一张表，
// 新增类不需要再加静态变量，也顺手挡住"同一个类名注册两次"。
std::unordered_set<std::wstring>& Registered() {
    static std::unordered_set<std::wstring> s;
    return s;
}

}  // namespace

bool RegisterClassOnce(const wchar_t* name, WNDPROC proc, UINT style, HICON icon) {
    if (!name || Registered().count(name)) return true;
    WNDCLASSW wc{};
    wc.style = style;
    wc.lpfnWndProc = proc ? proc : DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = icon;
    wc.lpszClassName = name;
    if (!RegisterClassW(&wc)) return false;
    Registered().insert(name);
    return true;
}

HWND CreateChild(const wchar_t* cls, HWND parent, void* self, int heightPx, HINSTANCE inst,
                 DWORD style) {
    // 与 CreatePopup 同一约定：self 走 lpCreateParams，创建后再补设一次。
    // 本工程的栏都用 GetThis<T>(h) 在过程开头读 GWLP_USERDATA，不处理 WM_NCCREATE，
    // 所以事后设置对它们是够的；但**约定必须一致** —— 否则下一个给栏加 WM_NCCREATE
    // 的人会拿到空指针，而 CreatePopup 那边却正常，这种不一致最难查。
    HWND h = CreateWindowExW(0, cls, L"", style, 0, 0, 100, heightPx, parent, nullptr,
                             inst ? inst : GetModuleHandleW(nullptr), self);
    if (h && self) SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    return h;
}

HWND CreatePopup(const wchar_t* cls, HWND owner, void* self, DWORD exStyle, DWORD style, int x,
                 int y, int w, int height, const wchar_t* title) {
    // 【必须用 lpCreateParams 传 self，不能创建后再 SetWindowLongPtrW】
    // 本工程的弹层/对话框窗口过程都实现了 WM_NCCREATE，里面会读
    // CREATESTRUCTW::lpCreateParams 写进 GWLP_USERDATA：
    //     SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
    // WM_NCCREATE 发生在 CreateWindowExW 返回**之前**。若这里传 nullptr 再事后补设，
    // WM_NCCREATE 会先用 nullptr 覆盖一次（无害），但更糟的是：任何在 WM_NCCREATE
    // 里就要用 this 的窗口过程会直接拿到空指针。统一走 lpCreateParams 才是唯一安全解。
    HWND h = CreateWindowExW(exStyle, cls, title ? title : L"", style, x, y, w, height, owner,
                             nullptr, GetModuleHandleW(nullptr), self);
    if (h && self) {
        // 兜底：窗口过程**没有**处理 WM_NCCREATE 的情形（如纯 DefWindowProcW 的窗口类）
        if (!GetWindowLongPtrW(h, GWLP_USERDATA))
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    return h;
}

void ThemeControl(HWND h, bool dark, const wchar_t* subApp) {
    if (!h) return;
    if (!subApp || !*subApp) subApp = L"Explorer";
    // 深色统一加 DarkMode_ 前缀；浅色就是后缀本身（Explorer / CFD 都是系统已知的 SubAppName）
    std::wstring name = dark ? (std::wstring(L"DarkMode_") + subApp) : subApp;
    SetWindowTheme(h, name.c_str(), nullptr);
}

void ThemeControlWithFont(HWND h, HFONT font, bool dark, const wchar_t* subApp) {
    if (!h) return;
    if (font) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    ThemeControl(h, dark, subApp);
}

HBRUSH ApplyCtlBackground(HDC dc, const ::Theme& theme, CtlBacking backing) {
    if (!dc) return nullptr;
    switch (backing) {
    case CtlBacking::kField:
        SetBkColor(dc, theme.editBg);
        return theme.brEdit;
    case CtlBacking::kSurface: {
        // 与栏底同一判据：无材质是 bg，材质下是纯黑（遮罩里完全透明）。
        // 画刷必须跟着这个判据走 —— 只改 BkColor 而返回 brBg 的话，
        // 材质下会擦出一块 0x191919（被遮罩成 ~101），比栏底亮一档。
        SetBkColor(dc, BarBackgroundFill(theme));
        return BackdropFrameActive(theme) ? static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH))
                                          : theme.brBg;
    }
    case CtlBacking::kListSurface: {
        // 列表底比栏底亮一档（深色 #202020 vs #191919），所以判据传 listBg
        // 而不是走 BarBackgroundFill —— 否则列表行间 1px 缝隙会露出栏底色。
        SetBkColor(dc, SurfaceBackgroundFill(theme, theme.listBg));
        return BackdropFrameActive(theme) ? static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH))
                                          : theme.brList;
    }
    case CtlBacking::kTransparentSurface:
        SetBkColor(dc, RGB(0, 0, 0));   // 黑 = 遮罩里完全透明，透出 DWM 材质
        return static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    }
    return nullptr;
}

bool DialogCtlColor(UINT msg, WPARAM w, const ::Theme& theme, LRESULT* result) {
    if (!result) return false;
    // 【深色+材质】框延伸区的子窗口像素是遮罩：实色底 bg(0x191919) 经
    //   result = min(255, 材质 + 内容)
    // 在 mica(32) 底上被洗成 ~54、acrylic(84) 底上 ~101。dimText(154) 压在
    // 101 灰上对比度只有 1.6:1 ⇒ 读不清。改黑刷（黑=完全透材质）+ text 主文字色。
    // 走 BackdropFrameActive 单一判据，off / 高对比度 / 浅色保持原实色口径。
    const bool material = BackdropFrameActive(theme);
    if (msg == WM_CTLCOLORSTATIC) {
        HDC dc = reinterpret_cast<HDC>(w);
        // 底色 = "与所在表面同色"，正好就是 kSurface 的语义（无材质 bg /
        // 材质下纯黑遮罩 + 黑刷）。这里以前把 `material ? 黑 : bg` 又写了一遍，
        // 与 ApplyCtlBackground 里的 kSurface 是同一件事的两份实现。
        // 文字色仍按材质分：材质下用 text（dimText 压在 ~101 灰上只有 1.6:1）。
        SetTextColor(dc, material ? theme.text : theme.sub);
        *result = reinterpret_cast<LRESULT>(
            ApplyCtlBackground(dc, theme, CtlBacking::kSurface));
        return true;
    }
    if (msg == WM_CTLCOLOREDIT) {
        HDC dc = reinterpret_cast<HDC>(w);
        SetTextColor(dc, theme.text);
        *result = reinterpret_cast<LRESULT>(ApplyCtlBackground(
            dc, theme, material ? CtlBacking::kTransparentSurface : CtlBacking::kField));
        return true;
    }
    return false;
}

}  // namespace win
