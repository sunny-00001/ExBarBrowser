// 探针 v2：验证全网调研发现的三个缺口在**真实 DWM** 下是否成立。
//
//   缺口 1：DWMWA_USE_HOSTBACKDROPBRUSH（属性 17）从未设置
//           —— 微软文档：设了它，Win32 app 才能用 Compositor.CreateHostBackdropBrush
//              构造宿主材质。Qt Fluent Widgets 明确在设 backdrop type **之前**先设它。
//   缺口 2：没有 Mica Alt（DWMSBT_TABBEDWINDOW = 4）——壁纸着色更浓。
//   缺口 3：SetWindowCompositionAttribute（旧 API 亚克力）从未试过。
//           它**只管窗口内容**且**要求框延伸 = 0**（与新 API 条件正好相反），
//           GradientColor = AABBGGRR 的 Alpha 通道可自由调材质亮度。
//
// 用法：
//   probe_backdrop2.exe <dark 0|1> <bd 0-4> <attr17 0|1> <host 0|1> <accent 0|1>
//                       <alpha 0-255> <paint 0|1> <extend 0|1>
//   bd:     0=NONE 1=MAINWINDOW(云母) 2=TRANSIENTWINDOW(亚克力) 4=TABBEDWINDOW(云母 Alt)
//   host:   1 = 用 CreateHostBackdropBrush + DesktopWindowTarget 做 root visual
//   accent: 1 = 用 SetWindowCompositionAttribute(ACCENT_ENABLE_ACRYLICBLURBEHIND)
//   paint:  1 = 客户区刷三段底色（黑/灰/白）；0 = **不刷**（让材质自己透）
//   extend: 1 = DwmExtendFrameIntoClientArea 铺满客户区
//
// 输出到 stdout：各步骤的 HRESULT + 属性回读，供 python 侧抓屏取样后比对。
#include <windows.h>
#include <dwmapi.h>
#include <dispatcherqueue.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>
#include <cstdio>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::UI::Composition;
using namespace winrt::Windows::UI::Composition::Desktop;

static const wchar_t* kClass = L"ExBarProbeBd2Wnd";
static const wchar_t* kChildClass = L"ExBarProbeBd2Child";

// 手写 interop：C++/WinRT 投影头缺 Desktop interop（只有 ICompositorInterop）
struct ICompositorDesktopInterop : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateDesktopWindowTarget(HWND hwnd, BOOL isTopmost,
                                                                 IUnknown** target) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnsureOnCurrentThread() = 0;
};
static const IID kIidCompositorDesktopInterop =
    { 0x29E691FA, 0x4567, 0x4DCA, { 0xB3,0x19,0xD0,0xF2,0x07,0xEB,0x68,0x07 } };

// 旧 API：用户态结构 + GetProcAddress 取函数指针（user32 未导出到 import lib）
struct AccentPolicy {
    DWORD AccentState;
    DWORD AccentFlags;
    DWORD GradientColor;
    DWORD AnimationId;
};
struct WindowCompositionAttributeData {
    DWORD Attribute;
    void* Data;
    SIZE_T SizeOfData;
};
enum AccentState {
    ACCENT_DISABLED = 0, ACCENT_ENABLE_GRADIENT = 1, ACCENT_ENABLE_TRANSPARENTGRADIENT = 2,
    ACCENT_ENABLE_BLURBEHIND = 3, ACCENT_ENABLE_ACRYLICBLURBEHIND = 4,
    ACCENT_ENABLE_HOSTBACKDROP = 5, ACCENT_ENABLE_GRADIENT_NOANIMATION = 6,
};

static bool g_paint = true;
static bool g_host = false;
// 【链路哨兵】paint 模式下左段刷**品红**（而不是纯黑）。
// 目的：python 侧抓屏读到品红 ⇒ 证明抓到的确实是探针窗口（而不是被别的
// 系统 topmost 窗口盖住后的画面）。实测本机有 8 个系统窗口排在探针之前
// （ForegroundStaging / ThumbnailDeviceHelperWnd / LockScreenBackstopFrame…），
// 没有哨兵就无法区分"读到材质"与"读到别人的窗口"。
// 材质实验（nopaint 模式）用同配置的 paint 轮哨兵做旁证。
static const COLORREF kSentinel = RGB(255, 0, 255);
    // 宿主材质挂载用（必须活到进程结束）
static ABI::Windows::System::IDispatcherQueueController* g_dq = nullptr;static Compositor g_comp{ nullptr };
static DesktopWindowTarget g_dwt{ nullptr };
static SpriteVisual g_visual{ nullptr };

// 【子窗口探针】在客户区正中放一个 **纯色子窗口**（GDI 子窗口）。
// 目的：验证「开了宿主材质后，GDI 子窗口的像素是画在材质之上还是之下」。
//   · 读数 = 子窗口的颜色 ⇒ 子窗口在材质之上（我们的自绘栏位能保住）
//   · 读数 = 材质色 ⇒ 子窗口被材质盖住（这条路走不通）
// 这是决定「路线③ 能否落地」的关键判据：我们的五个栏位都是 WS_CHILD。
static bool g_childSolid = false;
static COLORREF g_childColor = RGB(0, 200, 0);

static LRESULT CALLBACK ChildProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH br = CreateSolidBrush(g_childColor);
        FillRect(dc, &rc, br);
        DeleteObject(br);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, m, w, l);
}

static bool SelfTest(HWND hwnd);  // 定义在下方（WM_TIMER 自测用）

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (g_paint) {
            // 四段底色（各占 1/4 宽）：
            //   ① 品红 = 哨兵（证明抓屏抓到的是探针本身）
            //   ② 纯黑 = 完全透出材质（遮罩值 0）
            //   ③ 中灰 = 半透（遮罩值 128）
            //   ④ 纯白 = 完全不透明（遮罩值 255）
            RECT rc;
            GetClientRect(h, &rc);
            const int w4 = rc.right / 4;
            HBRUSH sentinel = CreateSolidBrush(kSentinel);
            RECT a{0, 0, w4, rc.bottom};
            RECT b{w4, 0, 2 * w4, rc.bottom};
            RECT c{2 * w4, 0, 3 * w4, rc.bottom};
            RECT d{3 * w4, 0, rc.right, rc.bottom};
            FillRect(dc, &a, sentinel);
            DeleteObject(sentinel);
            FillRect(dc, &b, (HBRUSH)GetStockObject(BLACK_BRUSH));
            FillRect(dc, &c, (HBRUSH)GetStockObject(GRAY_BRUSH));
            FillRect(dc, &d, (HBRUSH)GetStockObject(WHITE_BRUSH));
        }
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_TIMER && w == 1) {
        // 延迟 1.5s 再自测：等 DWM 材质层与 DispatcherQueue 稳定
        KillTimer(h, 1);
        SelfTest(h);
        // 自测完成即退出：矩阵跑批需要每个 case 独立进程
        PostQuitMessage(0);
        return 0;
    }
    if (m == WM_ERASEBKGND) {
        if (!g_paint) return 1;  // 不擦底 ⇒ 客户区保持未绘制
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// 挂宿主材质：DispatcherQueue + Compositor + HostBackdropBrush + DesktopWindowTarget
static bool AttachHostBackdrop(HWND hwnd, const char** err) {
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
        auto brush = g_comp.CreateHostBackdropBrush();
        g_visual = g_comp.CreateSpriteVisual();
        RECT rc{};
        GetClientRect(hwnd, &rc);
        g_visual.Size({ float(rc.right), float(rc.bottom) });
        g_visual.Brush(brush);

        ICompositorDesktopInterop* interop = nullptr;
        auto abi = reinterpret_cast<IUnknown*>(get_abi(g_comp));
        HRESULT hrQi = abi ? abi->QueryInterface(kIidCompositorDesktopInterop,
                                                  reinterpret_cast<void**>(&interop))
                           : E_NOINTERFACE;
        if (FAILED(hrQi) || !interop) { *err = "QI ICompositorDesktopInterop"; return false; }
        IUnknown* raw = nullptr;
        HRESULT hr2 = interop->CreateDesktopWindowTarget(hwnd, FALSE, &raw);
        interop->Release();
        if (FAILED(hr2) || !raw) { *err = "CreateDesktopWindowTarget"; return false; }
        winrt::com_ptr<IUnknown> rawPtr;
        rawPtr.attach(raw);
        g_dwt = rawPtr.as<DesktopWindowTarget>();
        g_dwt.Root(g_visual);
        return true;
    } catch (winrt::hresult_error const& e) {
        printf("  host EXCEPTION hr=0x%08x msg=%ls\n", (unsigned)e.code(), e.message().c_str());
        *err = "winrt exception";
        return false;
    }
}

// 【屏幕抓屏在锁屏时不可信】会话被锁时，LockScreenBackstopFrame 盖住全屏，
// 抓屏读到的是锁屏壁纸（实测抓到海浪壁纸，探针根本没被拍到）。
// ⇒ 改用 **PrintWindow(PW_RENDERFULLCONTENT|PW_CLIENTONLY)** 在**本进程内**
// 把窗口的 DWM 合成结果读回内存 DC，绕开屏幕与 z 序。
// PW_RENDERFULLCONTENT(2) 是关键：普通 PrintWindow 只给 GDI 内容，
// 不含 DWM 合成的材质。
static bool SelfTest(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int w = rc.right, h = rc.bottom;
    if (w <= 0 || h <= 0) return false;

    HDC screen = GetDC(hwnd);
    if (!screen) return false;
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    BOOL ok = PrintWindow(hwnd, mem, PW_CLIENTONLY | PW_RENDERFULLCONTENT);

    // 读回像素
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // 自上而下
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    std::vector<unsigned char> buf((size_t)w * h * 4);
    GetDIBits(mem, bmp, 0, h, buf.data(), &bi, DIB_RGB_COLORS);

    auto at = [&](int x, int y) -> unsigned long {
        size_t o = ((size_t)y * w + x) * 4;
        return (unsigned long)buf[o + 2] | ((unsigned long)buf[o + 1] << 8) |
               ((unsigned long)buf[o] << 16);
    };
    const int w4 = w / 4, ymid = h / 2;
    printf("SELFTEST printWindow=%d size=%dx%d\n", (int)ok, w, h);
    printf("  q1_sentinel=%06lx q2_black=%06lx q3_gray=%06lx q4_white=%06lx\n",
           at(w4 / 2, ymid), at(w4 + w4 / 2, ymid), at(2 * w4 + w4 / 2, ymid),
           at(3 * w4 + w4 / 2, ymid));
    printf("  q1_sentinel_rgb=(%lu,%lu,%lu)\n", at(w4 / 2, ymid) & 0xff,
           (at(w4 / 2, ymid) >> 8) & 0xff, (at(w4 / 2, ymid) >> 16) & 0xff);

    // 【路线③ 的致命限制取证】宿主材质 + GDI 子窗口：
    // 子窗口中心若读到**材质色**而不是子窗口自己的纯色 ⇒ 材质盖住了 GDI 绘制。
    HWND childWnd = FindWindowExW(hwnd, nullptr, kChildClass, nullptr);
    if (childWnd) {
        RECT cr{};
        GetClientRect(childWnd, &cr);
        POINT p{ cr.right / 2, cr.bottom / 2 };
        ClientToScreen(childWnd, &p);
        ScreenToClient(hwnd, &p);
        if (p.x >= 0 && p.x < w && p.y >= 0 && p.y < h) {
            unsigned long c = at(p.x, p.y);
            printf("  child_center=%06lx rgb=(%lu,%lu,%lu) expect=00c800\n", c,
                   c & 0xff, (c >> 8) & 0xff, (c >> 16) & 0xff);
        } else {
            printf("  child_center=OUTSIDE (%ld,%ld)\n", (long)p.x, (long)p.y);
        }
    }

    // 【交叉验证：屏幕路径 vs PrintWindow 路径】同进程内再抓一次**屏幕像素**
    // （GetDC(hwnd) 取的是窗口所在屏幕的 DC，BitBlt 起点 = 客户区原点）
    // —— 用来判定两条取证路径哪条是"屏幕上真正显示的"。
    // 锁屏态下 LockScreenBackstopFrame 覆盖全屏 ⇒ 屏幕路径会读到锁屏壁纸，
    // 品红哨兵缺失 ⇒ 由此可**自动识别**屏幕路径是否可信，不必人工判断。
    {
        HDC sdc = GetDC(hwnd);
        if (sdc) {
            HDC m2 = CreateCompatibleDC(sdc);
            HBITMAP b2 = CreateCompatibleBitmap(sdc, w, h);
            HGDIOBJ o2 = SelectObject(m2, b2);
            POINT org{ 0, 0 };
            ClientToScreen(hwnd, &org);
            BOOL ok2 = BitBlt(m2, 0, 0, w, h, sdc, org.x, org.y, SRCCOPY);
            BITMAPINFO bi2{};
            bi2.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi2.bmiHeader.biWidth = w;
            bi2.bmiHeader.biHeight = -h;
            bi2.bmiHeader.biPlanes = 1;
            bi2.bmiHeader.biBitCount = 32;
            std::vector<unsigned char> b2buf((size_t)w * h * 4);
            GetDIBits(m2, b2, 0, h, b2buf.data(), &bi2, DIB_RGB_COLORS);
            auto at2 = [&](int x, int y) -> unsigned long {
                size_t o = ((size_t)y * w + x) * 4;
                return (unsigned long)b2buf[o + 2] | ((unsigned long)b2buf[o + 1] << 8) |
                       ((unsigned long)b2buf[o] << 16);
            };
            unsigned long s1 = at2(w4 / 2, ymid);
            printf("  SCREEN bitblt=%d sentinel=%06lx black=%06lx gray=%06lx white=%06lx%s\n",
                   (int)ok2, s1, at2(w4 + w4 / 2, ymid),
                   at2(2 * w4 + w4 / 2, ymid), at2(3 * w4 + w4 / 2, ymid),
                   // 哨兵是品红 ⇒ 屏幕路径可信；否则说明被遮挡/锁屏覆盖
                   ((s1 & 0xFF) > 200 && ((s1 >> 8) & 0xFF) < 60 &&
                    ((s1 >> 16) & 0xFF) > 200) ? " [TRUSTED]" : " [UNTRUSTED: 被覆盖]");
            SelectObject(m2, o2);
            DeleteObject(b2);
            DeleteDC(m2);
            ReleaseDC(hwnd, sdc);
        }
    }
    fflush(stdout);

    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(hwnd, screen);
    return ok != FALSE;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    // 【必须 DPI-aware】否则 GetClientRect 返回**虚拟化的逻辑坐标**，
    // 而 python 侧抓屏用物理像素 ⇒ 采样点整体错位（实测偏了一个分段）。
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int dark = 0, bd = 0, attr17 = 0, host = 0, accent = 0, alpha = 128, paint = 1, extend = 0;
    int frameless = 0, child = 0, selfTest = 0;
    int n = swscanf_s(GetCommandLineW(), L"%*s %d %d %d %d %d %d %d %d %d %d %d",
                      &dark, &bd, &attr17, &host, &accent, &alpha, &paint, &extend,
                      &frameless, &child, &selfTest);
    if (n < 8) {
        printf("usage: probe_backdrop2.exe <dark> <bd 0-4> <attr17> <host> <accent> <alpha> <paint> <extend> [frameless] [child] [selftest]\n");
        return 2;
    }
    g_childSolid = child != 0;
    g_paint = paint != 0;
    g_host = host != 0;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    WNDCLASSEXW cc{};
    cc.cbSize = sizeof(cc);
    cc.lpfnWndProc = ChildProc;
    cc.hInstance = wc.hInstance;
    cc.lpszClassName = kChildClass;
    RegisterClassExW(&cc);

    DWORD style = frameless ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    HWND hwnd = CreateWindowExW(0, kClass, L"probe", style, 60, 60, 420, 340, nullptr,
                                nullptr, wc.hInstance, nullptr);
    if (!hwnd) { printf("CreateWindow failed %lu\n", GetLastError()); return 1; }

    // 子窗口探针：客户区正中 120x60 的纯色子窗口
    HWND childWnd = nullptr;
    if (g_childSolid) {
        RECT cr{};
        GetClientRect(hwnd, &cr);
        childWnd = CreateWindowExW(0, kChildClass, L"child", WS_CHILD | WS_VISIBLE,
                                   cr.right / 2 - 60, cr.bottom / 2 - 30, 120, 60,
                                   hwnd, nullptr, wc.hInstance, nullptr);
        if (childWnd) SetWindowPos(childWnd, HWND_TOP, 0, 0, 0, 0,
                                   SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    }

    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    if (childWnd) UpdateWindow(childWnd);

    BOOL on = dark ? TRUE : FALSE;
    HRESULT hrDark = DwmSetWindowAttribute(hwnd, 20, &on, sizeof(on));

    // 属性 17：USE_HOSTBACKDROPBRUSH —— 必须**在** backdrop type 之前设
    HRESULT hr17 = E_NOTIMPL;
    if (attr17) {
        BOOL use = TRUE;
        hr17 = DwmSetWindowAttribute(hwnd, 17, &use, sizeof(use));
        DWORD got17 = 0;
        DwmGetWindowAttribute(hwnd, 17, &got17, sizeof(got17));
        printf("  attr17 set hr=0x%08x readback=%lu\n", (unsigned)hr17, got17);
    }

    // 属性 38：系统背景类型
    int value = bd;  // 0 NONE / 1 MAINWINDOW / 2 TRANSIENTWINDOW / 4 TABBEDWINDOW
    HRESULT hrBd = DwmSetWindowAttribute(hwnd, 38, &value, sizeof(value));
    int gotBd = -1;
    DwmGetWindowAttribute(hwnd, 38, &gotBd, sizeof(gotBd));

    // 旧 API：ACCENT_ENABLE_ACRYLICBLURBEHIND
    HRESULT hrAccent = E_NOTIMPL;
    if (accent) {
        typedef BOOL(WINAPI* SetWindowCompositionAttributeFn)(HWND, WindowCompositionAttributeData*);
        auto fn = (SetWindowCompositionAttributeFn)GetProcAddress(GetModuleHandleW(L"user32.dll"),
                                                                  "SetWindowCompositionAttribute");
        if (fn) {
            AccentPolicy ap{};
            // accent=1 → 亚克力模糊；accent=2 → 渐变（GradientColor 生效路径不同）
            ap.AccentState = (accent == 2) ? ACCENT_ENABLE_GRADIENT : ACCENT_ENABLE_ACRYLICBLURBEHIND;
            ap.AccentFlags = 2;
            // AABBGGRR：Alpha = 材质不透明度/亮度
            ap.GradientColor = ((DWORD)(255 - alpha) << 24) | 0x00FFFFFF;
            WindowCompositionAttributeData data{ 19, &ap, sizeof(ap) };  // WCA_ACCENT_POLICY = 19
            hrAccent = fn(hwnd, &data) ? S_OK : GetLastError();
        }
    }

    // 宿主材质（DirectComposition）
    bool hostOk = false;
    const char* hostErr = "";
    if (host) {
        hostOk = AttachHostBackdrop(hwnd, &hostErr);
        printf("  host attach ok=%d err=%s\n", (int)hostOk, hostErr);
    }

    // 框延伸
    HRESULT hrExt = E_NOTIMPL;
    if (extend) {
        MARGINS m{};
        m.cxLeftWidth = 420;
        m.cyTopHeight = 340;
        m.cyBottomHeight = 340;
        hrExt = DwmExtendFrameIntoClientArea(hwnd, &m);
    }

    // 样式回读：LAYERED 是否存在（Qt 指出 WS_EX_LAYERED 会让材质降级为纯色）
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);

    printf("dark=%d bd=%d attr17=%d host=%d accent=%d alpha=%d paint=%d extend=%d\n",
           dark, bd, attr17, host, accent, alpha, paint, extend);
    printf("  hrDark=0x%08x hr17=0x%08x hrBd=0x%08x gotBd=%d hrAccent=0x%08x hrExt=0x%08x exStyle=0x%llx layered=%d\n",
           (unsigned)hrDark, (unsigned)hr17, (unsigned)hrBd, gotBd, (unsigned)hrAccent,
           (unsigned)hrExt, (unsigned long long)ex, (ex & WS_EX_LAYERED) ? 1 : 0);
    fflush(stdout);

    // 自测：PrintWindow 读回本窗口的 DWM 合成结果（不依赖屏幕可见性）
    if (selfTest) {
        SetTimer(hwnd, 1, 1500, nullptr);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
