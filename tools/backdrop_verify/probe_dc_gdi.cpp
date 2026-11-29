// probe_dc_gdi.cpp —— 判定【DC tree 与 GDI 子窗口的层级 / 宿主材质是否真的上屏】
//
// 【为什么必须重判】之前的结论"宿主材质盖住 GDI 子窗口"是用 PrintWindow
// 得出的，而 PrintWindow 对**带 DC target 的窗口只返回 DC tree 的内容，
// 不含 GDI 层** ⇒ 那次读数根本分不出层级（读到的是 DC tree 的材质色，
// GDI 子窗口压根没进画面）。会话解锁后屏幕抓屏重新可信 ⇒ 改用真实屏幕
// 像素判定。
//
// 【结构】
//   主窗口客户区：不擦底、不画东西（让 DC 材质层透上来）
//   DC root visual = HostBackdropBrush（真材质）
//   GDI 子窗口 A：填**不透明绿色**底（00c800）
//   GDI 子窗口 B：**完全不填底**（hbrBackground=NULL + WM_ERASEBKGND 返回 1）
//
// 【可切换的三个变量】（命令行）
//   layout 0|1  0 = 子窗口直挂主窗口（一层）
//                1 = 孙窗口（主窗口 → host → 孙窗口），复刻主程序结构
//                    （主程序的自绘栏位是 viewArea_ 的子窗口，是孙窗口）
//   early  0|1  0 = ShowWindow 之后 Attach
//                1 = WM_CREATE 里就 Attach（复刻主程序，主程序在 WM_CREATE 挂）
//   redraw 0|1  1 = Attach 之后强制子窗口 InvalidateRect + UpdateWindow
//
// 【判据（屏幕像素）】
//   A 读到绿色  ⇒ GDI 子窗口在 DC tree **之上** ⇒ 不填底的子窗口可透出材质
//   A 读到材质色 ⇒ DC tree 在 GDI **之上** ⇒ 内容必须搬进 DC child visual
//   A 读到白色  ⇒ DC tree 上屏了但 GDI 内容整体不在（被取代）
//   材质区读到白 ⇒ DC tree 根本没上屏（Attach 没生效）
//
// 用法：probe_dc_gdi.exe <dark 0|1> <bd 2|3|4> <attr17 0|1> [dc 0|1] [layout 0|1] [early 0|1] [redraw 0|1]
#include <windows.h>
#include <dwmapi.h>
#include <dispatcherqueue.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>
#include <cstdio>

using namespace winrt;
using namespace winrt::Windows::UI::Composition;
using namespace winrt::Windows::UI::Composition::Desktop;

struct ICompositorDesktopInterop : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateDesktopWindowTarget(HWND hwnd, BOOL isTopmost,
                                                                 IUnknown** target) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnsureOnCurrentThread() = 0;
};
static const IID kIidCompositorDesktopInterop =
    { 0x29E691FA, 0x4567, 0x4DCA, { 0xB3,0x19,0xD0,0xF2,0x07,0xEB,0x68,0x07 } };

static ABI::Windows::System::IDispatcherQueueController* g_dq = nullptr;
static Compositor g_comp{ nullptr };
static DesktopWindowTarget g_dwt{ nullptr };
static SpriteVisual g_root{ nullptr };

static const wchar_t* kChildSolid = L"ExBarProbeDcGdiSolid";
static const wchar_t* kChildClear = L"ExBarProbeDcGdiClear";
static const wchar_t* kChildHost = L"ExBarProbeDcGdiHost";
static HWND g_solid = nullptr;
static HWND g_clear = nullptr;
static HWND g_host = nullptr;
// WM_PAINT 计数：判定"子窗口内容消失"是【没重绘】还是【被覆盖】。
static int g_paintSolid = 0;
static int g_paintClear = 0;

// 【布局模式】复刻主程序的结构：主窗口 → viewArea_（子窗口）→ 导航树（孙窗口）。
// 主程序的自绘栏位是**孙窗口**（viewArea_ 的子），不是主窗口的直接子窗口；
// 探针若只做一层，结论不能直接套到主程序上。
static int g_layout = 0;   // 0 = 一层（子窗口直挂主窗口）, 1 = 两层（孙窗口）
static int g_redraw = 0;   // 1 = Attach 后强制子窗口重绘
static int g_earlyAttach = 0;  // 1 = WM_CREATE 里就 Attach
static int g_clipChildren = 0; // 1 = 主窗口带 WS_CLIPCHILDREN（主程序有）
static int g_attached = 0;
static const char* g_attachErr = "";
static bool g_attachDone = false;

static bool Attach(HWND hwnd, const char** err);

// ---------------------------------------------------------------- 屏幕取样
// 屏幕像素 = 真实合成结果（会话解锁时才可信）。返回 0xRRGGBB。
static unsigned long ScreenPixelAt(int sx, int sy, bool* ok) {
    HDC dc = GetDC(nullptr);
    if (!dc) { *ok = false; return 0; }
    COLORREF c = GetPixel(dc, sx, sy);
    ReleaseDC(nullptr, dc);
    *ok = (c != CLR_INVALID);
    return (unsigned long)(c & 0xFF) | ((unsigned long)((c >> 8) & 0xFF) << 8) |
           ((unsigned long)((c >> 16) & 0xFF) << 16);
}

static void PrintPixel(const char* tag, unsigned long v, bool ok) {
    printf("  %-14s %06lx rgb=(%lu,%lu,%lu)%s\n", tag, v, v & 0xFF, (v >> 8) & 0xFF,
           (v >> 16) & 0xFF, ok ? "" : " [READ FAIL]");
}

static LRESULT CALLBACK SolidChildProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        ++g_paintSolid;
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH br = CreateSolidBrush(RGB(0, 200, 0));
        FillRect(dc, &rc, br);
        DeleteObject(br);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK ClearChildProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        ++g_paintClear;
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);   // 什么都不画 ⇒ 底色不落地
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1;   // 不擦底
    return DefWindowProcW(h, m, w, l);
}

// host 窗口（两层模式里的中间层）：不擦底、不画东西
static LRESULT CALLBACK HostChildProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, (HBRUSH)GetStockObject(NULL_BRUSH));
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, (HBRUSH)GetStockObject(NULL_BRUSH));   // 客户区不擦底
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_CREATE) {
        // early 模式：在 WM_CREATE 里就 Attach（复刻主程序时机）
        if (g_earlyAttach) {
            const char* err = "";
            g_attached = Attach(h, &err) ? 1 : 0;
            g_attachErr = err;
            printf("  [early] WM_CREATE attach ok=%d err=%s\n", g_attached, err);
            fflush(stdout);
        }
        return 0;
    }
    if (m == WM_TIMER && w == 1) {
        KillTimer(h, 1);
        RECT hr{}; GetClientRect(h, &hr);
        POINT pSolid{0, 0}, pClear{0, 0}, pMat{0, 0};
        if (g_solid) {
            RECT cr{}; GetClientRect(g_solid, &cr);
            pSolid.x = cr.right / 2; pSolid.y = cr.bottom / 2;
            ClientToScreen(g_solid, &pSolid);
        }
        if (g_clear) {
            RECT cr{}; GetClientRect(g_clear, &cr);
            pClear.x = cr.right / 2; pClear.y = cr.bottom / 2;
            ClientToScreen(g_clear, &pClear);
        }
        // 材质区：主窗口客户区右侧空白处（两个子窗口之外的区域）
        pMat.x = hr.right - 20;
        pMat.y = hr.bottom / 2;
        ClientToScreen(h, &pMat);
        bool ok1 = false, ok2 = false, ok3 = false;
        unsigned long sSolid = ScreenPixelAt(pSolid.x, pSolid.y, &ok1);
        unsigned long sClear = ScreenPixelAt(pClear.x, pClear.y, &ok2);
        unsigned long sMat = ScreenPixelAt(pMat.x, pMat.y, &ok3);
        RECT wr{}; GetWindowRect(h, &wr);
        printf("  diag winrect=(%ld,%ld,%ld,%ld) visible=%d topmost=%d\n", (long)wr.left,
               (long)wr.top, (long)wr.right, (long)wr.bottom, IsWindowVisible(h),
               (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) ? 1 : 0);
        printf("  diag solid_screen=(%ld,%ld) clear_screen=(%ld,%ld) mat_screen=(%ld,%ld)\n",
               (long)pSolid.x, (long)pSolid.y, (long)pClear.x, (long)pClear.y,
               (long)pMat.x, (long)pMat.y);
        printf("  diag paints solid=%d clear=%d  attach=%d layout=%d early=%d redraw=%d clip=%d\n",
               g_paintSolid, g_paintClear, g_attached, g_layout, g_earlyAttach, g_redraw,
               g_clipChildren);
        PrintPixel("solid_child", sSolid, ok1);
        PrintPixel("clear_child", sClear, ok2);
        PrintPixel("material_zone", sMat, ok3);
        const bool gdiOnTop = (sSolid & 0xFF) < 80 && ((sSolid >> 8) & 0xFF) > 150;
        printf("  判定: GDI 子窗口 %s\n",
               gdiOnTop ? "在 DC tree 之上 (=> 不填底可透材质)"
                        : "被 DC tree 盖住 (=> 内容必须搬进 DC child visual)");
        printf("  判定: 不填底子窗口 %s\n",
               (sClear != sMat && (sClear & 0xFF) != 0xFF) ? "透出材质 OK" : "未透出(被遮/被填)");
        fflush(stdout);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int dark = 0, bd = 2, attr17 = 1, useDc = 1;
    swscanf_s(GetCommandLineW(), L"%*s %d %d %d %d %d %d %d %d", &dark, &bd, &attr17, &useDc,
              &g_layout, &g_earlyAttach, &g_redraw, &g_clipChildren);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ExBarProbeDcGdi";
    wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);

    WNDCLASSEXW cs{};
    cs.cbSize = sizeof(cs);
    cs.lpfnWndProc = SolidChildProc;
    cs.hInstance = wc.hInstance;
    cs.lpszClassName = kChildSolid;
    cs.hbrBackground = nullptr;
    RegisterClassExW(&cs);

    WNDCLASSEXW cc{};
    cc.cbSize = sizeof(cc);
    cc.lpfnWndProc = ClearChildProc;
    cc.hInstance = wc.hInstance;
    cc.lpszClassName = kChildClear;
    cc.hbrBackground = nullptr;
    RegisterClassExW(&cc);

    WNDCLASSEXW ch{};
    ch.cbSize = sizeof(ch);
    ch.lpfnWndProc = HostChildProc;
    ch.hInstance = wc.hInstance;
    ch.lpszClassName = kChildHost;
    ch.hbrBackground = nullptr;
    RegisterClassExW(&ch);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"dcgdi",
                                WS_OVERLAPPEDWINDOW | (g_clipChildren ? WS_CLIPCHILDREN : 0),
                                200, 200, 600, 400, nullptr, nullptr, wc.hInstance, nullptr);

    // 属性的设置时机与主程序一致：先 attr20/17/38，再挂 DC。
    BOOL on = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 20, &on, sizeof(on));
    if (attr17) {
        BOOL use = TRUE;
        HRESULT hr17 = DwmSetWindowAttribute(hwnd, 17, &use, sizeof(use));
        DWORD got = 0;
        DwmGetWindowAttribute(hwnd, 17, &got, sizeof(got));
        printf("attr17 hr=0x%08x readback=%lu\n", (unsigned)hr17, got);
    }
    int value = bd;
    DwmSetWindowAttribute(hwnd, 38, &value, sizeof(value));

    if (!g_earlyAttach) {
        ShowWindow(hwnd, SW_SHOWNORMAL);
        UpdateWindow(hwnd);
    }

    // 子窗口装配：layout=1 时多一层 host（孙窗口）。
    HWND parent = hwnd;
    if (g_layout == 1) {
        g_host = CreateWindowExW(0, kChildHost, L"host", WS_CHILD | WS_VISIBLE,
                                 10, 10, 300, 140, hwnd, nullptr, wc.hInstance, nullptr);
        parent = g_host;
    }
    g_solid = CreateWindowExW(0, kChildSolid, L"solid", WS_CHILD | WS_VISIBLE,
                              20, 20, 120, 80, parent, nullptr, wc.hInstance, nullptr);
    g_clear = CreateWindowExW(0, kChildClear, L"clear", WS_CHILD | WS_VISIBLE,
                              170, 20, 120, 80, parent, nullptr, wc.hInstance, nullptr);
    UpdateWindow(g_solid);
    UpdateWindow(g_clear);

    if (g_earlyAttach) {
        ShowWindow(hwnd, SW_SHOWNORMAL);
        UpdateWindow(hwnd);
    }

    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);

    const char* err = "";
    bool ok = true;
    if (!g_earlyAttach) {
        if (useDc) {
            ok = Attach(hwnd, &err);
        } else {
            ok = true;
            err = "skipped(dc=0)";
        }
        printf("attach ok=%d err=%s  (dark=%d bd=%d attr17=%d dc=%d layout=%d early=%d redraw=%d)\n",
               (int)ok, err, dark, bd, attr17, useDc, g_layout, g_earlyAttach, g_redraw);
        fflush(stdout);
        if (g_redraw && ok) {
            // 强制子窗口重绘：区分"被 DC tree 吞掉"与"只是没重绘"
            InvalidateRect(g_solid, nullptr, TRUE);
            InvalidateRect(g_clear, nullptr, TRUE);
            UpdateWindow(g_solid);
            UpdateWindow(g_clear);
            printf("  [redraw] forced child repaint\n");
            fflush(stdout);
        }
    } else {
        printf("attach ok=%d err=%s  (early in WM_CREATE) dark=%d bd=%d attr17=%d dc=%d "
               "layout=%d early=%d redraw=%d\n",
               g_attached, g_attachErr, dark, bd, attr17, useDc, g_layout, g_earlyAttach,
               g_redraw);
        fflush(stdout);
        if (g_redraw && g_attached) {
            InvalidateRect(g_solid, nullptr, TRUE);
            InvalidateRect(g_clear, nullptr, TRUE);
            UpdateWindow(g_solid);
            UpdateWindow(g_clear);
            printf("  [redraw] forced child repaint\n");
            fflush(stdout);
        }
    }

    SetTimer(hwnd, 1, 2500, nullptr);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

static bool Attach(HWND hwnd, const char** err) {
    DispatcherQueueOptions opt{};
    opt.dwSize = sizeof(opt);
    opt.threadType = DQTYPE_THREAD_CURRENT;
    opt.apartmentType = DQTAT_COM_STA;
    HRESULT hr = CreateDispatcherQueueController(opt, &g_dq);
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
        *err = "CreateDispatcherQueueController";
        return false;
    }
    try {
        g_comp = Compositor();
        RECT rc{}; GetClientRect(hwnd, &rc);
        g_root = g_comp.CreateSpriteVisual();
        g_root.Size({ float(rc.right), float(rc.bottom) });
        g_root.Brush(g_comp.CreateHostBackdropBrush());   // 真材质做 root

        ICompositorDesktopInterop* interop = nullptr;
        auto abi = reinterpret_cast<IUnknown*>(get_abi(g_comp));
        HRESULT hrQi = abi->QueryInterface(kIidCompositorDesktopInterop,
                                           reinterpret_cast<void**>(&interop));
        if (FAILED(hrQi) || !interop) { *err = "QI ICompositorDesktopInterop"; return false; }
        IUnknown* raw = nullptr;
        HRESULT hr2 = interop->CreateDesktopWindowTarget(hwnd, FALSE, &raw);
        interop->Release();
        if (FAILED(hr2) || !raw) { *err = "CreateDesktopWindowTarget"; return false; }
        winrt::com_ptr<IUnknown> rawPtr;
        rawPtr.attach(raw);
        g_dwt = rawPtr.as<DesktopWindowTarget>();
        g_dwt.Root(g_root);
        return true;
    } catch (winrt::hresult_error const& e) {
        printf("  EXCEPTION hr=0x%08x msg=%ls\n", (unsigned)e.code(), e.message().c_str());
        *err = "winrt exception";
        return false;
    }
}
