// probe_mask.cpp —— 判定【属性 17（USE_HOSTBACKDROPBRUSH）会不会改变"深色框延伸
// 黑底遮罩区"透出来的材质观感】。
//
// 【为什么要问】产品的深色路径是：框延伸 + 栏位刷纯黑（遮罩）+ host_backdrop
// 挂了 HostBackdropBrush 当 DC root。黑 = 完全透明 ⇒ 透出"DC 内容层下面是什么"。
// 那个"下面"有两个候选：
//   · 没设属性 17 ⇒ HostBackdropBrush 不生效 ⇒ 透出的是 DWM 系统材质
//     （attr 38 = 3 = DWMSBT_TRANSIENTWINDOW，带模糊+噪点+tint 的真亚克力）
//   · 设了属性 17 ⇒ brush 生效，成为 DC root visual ⇒ 透出的可能是
//     **宿主材质刷子**（只是"窗口背后内容的模糊"，没有亚克力那层 tint/噪点）
// 两者观感不同。若属实则"深色亚克力变差"就是属性 17 引入的，而不是错觉。
//
// 【单变量】只切 attr17，其余（暗色/档位/框延伸/黑底遮罩/DC root 挂载）完全一致。
//
// 【第一版为什么白跑】第一版把三分区刷黑/灰/白，三档读数全是 0,0,0（连"白"
// 那一格也是黑）——那不是"材质没差异"，是**探针根本没画出内容**。教训：
// 探针必须自带"我画上了没有"的自证，否则读数全同会被误读成"没有差异"。
// 本版因此加了三组自证（见 PrintDiag）：
//   1. WM_PAINT 计数（0 = 一次都没画）
//   2. GetDC(hwnd) 逐点读（看**栏位自己画了什么**，不受合成/遮挡影响）
//   3. WindowFromPoint + GetAncestor(GA_ROOT) + 类名（看那一点**屏幕上是谁**）
// 只有 2 读出黑/灰/白 且 3 命中本窗口时，屏幕读数才可信。
//
// 用法：probe_mask.exe <attr17 0|1> [bd 2|3|4] [dark 0|1] [attach 0|1|2]
//   默认 bd=3（亚克力）、dark=1、attach=1（挂 HostBackdropBrush 当 DC root）。
//   attach=0 不挂；attach=1 挂且尺寸=客户区；attach=2 挂但**不设尺寸**（0x0）。
//   attach=2 用来验证"brush 尺寸为 0 ⇒ 盖不住内容"——产品的 Attach 是在窗口
//   还没有客户区尺寸时调的，若那条路成立，产品的 brush 其实是**惰性的**。
// 只读屏幕、不抢前台、不投合成输入；跑完自动退出。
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

// 和产品 host_backdrop.cpp::Attach 同构：HostBackdropBrush 挂在 DC root 上。
// sizing: 0 = 不设尺寸（SpriteVisual 默认 0x0），1 = 设为客户区尺寸。
static bool AttachHostBrush(HWND hwnd, int sizing, const char** err) {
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
        g_root = g_comp.CreateSpriteVisual();
        if (sizing) {
            RECT rc2{};
            GetClientRect(hwnd, &rc2);
            g_root.Size({ float(rc2.right), float(rc2.bottom) });
            printf("  visual size = %ldx%ld\n", (long)rc2.right, (long)rc2.bottom);
        } else {
            printf("  visual size = 未设（0x0）\n");
        }
        g_root.Brush(g_comp.CreateHostBackdropBrush());
        ICompositorDesktopInterop* interop = nullptr;
        auto abi = reinterpret_cast<IUnknown*>(get_abi(g_comp));
        if (FAILED(abi->QueryInterface(kIidCompositorDesktopInterop,
                                       reinterpret_cast<void**>(&interop))) ||
            !interop) {
            *err = "QI";
            return false;
        }
        IUnknown* raw = nullptr;
        HRESULT hr2 = interop->CreateDesktopWindowTarget(hwnd, FALSE, &raw);
        interop->Release();
        if (FAILED(hr2) || !raw) {
            *err = "CreateDesktopWindowTarget";
            return false;
        }
        winrt::com_ptr<IUnknown> rp;
        rp.attach(raw);
        g_dwt = rp.as<DesktopWindowTarget>();
        g_dwt.Root(g_root);
        return true;
    } catch (winrt::hresult_error const& e) {
        printf("  EXCEPTION hr=0x%08x\n", (unsigned)e.code());
        *err = "winrt exception";
        return false;
    }
}

static const int kW = 420, kH = 340;
static HWND g_hwnd = nullptr;
static int g_paints = 0;

// 左三分之一刷纯黑（遮罩）、中间刷中灰、右边刷白 —— 一次抓屏读三种映射。
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        const int w3 = rc.right / 3;
        RECT a{0, 0, w3, rc.bottom};
        RECT b{w3, 0, 2 * w3, rc.bottom};
        RECT c{2 * w3, 0, rc.right, rc.bottom};
        FillRect(dc, &a, (HBRUSH)GetStockObject(BLACK_BRUSH));
        FillRect(dc, &b, (HBRUSH)GetStockObject(GRAY_BRUSH));
        FillRect(dc, &c, (HBRUSH)GetStockObject(WHITE_BRUSH));
        EndPaint(h, &ps);
        ++g_paints;
        return 0;
    }
    if (m == WM_TIMER && w == 1) {
        KillTimer(h, 1);

        RECT wr{};
        GetWindowRect(h, &wr);
        RECT cr{};
        GetClientRect(h, &cr);
        printf("paints=%d  windowrect=(%ld,%ld)-(%ld,%ld)  client=%ldx%ld\n", g_paints,
               (long)wr.left, (long)wr.top, (long)wr.right, (long)wr.bottom, (long)cr.right,
               (long)cr.bottom);
        if (g_paints == 0) {
            printf("  !! WM_PAINT 一次都没跑 ⇒ 下面的读数无效\n");
        }

        // 三个取样点（客户区中部，各占一条竖带）
        POINT pts[3] = { { cr.right / 6, cr.bottom / 2 },
                         { cr.right / 2, cr.bottom / 2 },
                         { cr.right / 6 * 5, cr.bottom / 2 } };
        const char* tags[3] = { "BLACK 1/3", "GRAY 1/3", "WHITE 1/3" };

        // ---- 自证 2：栏位自己画了什么（窗口 DC，不受遮挡影响）----
        HDC wdc = GetDC(h);
        printf(" -- GetDC(hwnd)（栏位自绘内容）--\n");
        for (int i = 0; i < 3; ++i) {
            const COLORREF c = GetPixel(wdc, pts[i].x, pts[i].y);
            printf("  %-10s (%3ld,%3ld) rgb=%3d,%3d,%3d\n", tags[i], (long)pts[i].x,
                   (long)pts[i].y, GetRValue(c), GetGValue(c), GetBValue(c));
        }
        ReleaseDC(h, wdc);

        // ---- 自证 3：屏幕上那一点是谁 ----
        printf(" -- WindowFromPoint --\n");
        for (int i = 0; i < 3; ++i) {
            POINT sp = pts[i];
            ClientToScreen(h, &sp);
            HWND hit = WindowFromPoint(sp);
            HWND root = hit ? GetAncestor(hit, GA_ROOT) : nullptr;
            wchar_t cls[64] = L"?";
            if (hit) GetClassNameW(hit, cls, 64);
            printf("  %-10s screen(%4ld,%4ld) hit=%p root=%p %s  is_mine=%d\n", tags[i],
                   (long)sp.x, (long)sp.y, (void*)hit, (void*)root,
                   hit == h ? "self" : "OTHER", (int)(root == h || hit == h));
        }

        // ---- 屏幕像素（BitBlt，唯一可信的合成结果）----
        const int sw = GetSystemMetrics(0), sh = GetSystemMetrics(1);
        HDC sdc = GetDC(nullptr);
        HDC mem = CreateCompatibleDC(sdc);
        HBITMAP bmp = CreateCompatibleBitmap(sdc, sw, sh);
        HGDIOBJ old = SelectObject(mem, bmp);
        const BOOL blt = BitBlt(mem, 0, 0, sw, sh, sdc, 0, 0, SRCCOPY);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = sw;
        bi.bmiHeader.biHeight = -sh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        BYTE* buf = static_cast<BYTE*>(HeapAlloc(GetProcessHeap(), 0,
                                                 static_cast<size_t>(sw) * sh * 4));
        GetDIBits(mem, bmp, 0, sh, buf, &bi, DIB_RGB_COLORS);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        ReleaseDC(nullptr, sdc);

        printf(" -- 屏幕 BitBlt（合成结果）bitblt=%d --\n", blt);
        for (int i = 0; i < 3; ++i) {
            POINT sp = pts[i];
            ClientToScreen(h, &sp);
            if (sp.x < 0 || sp.y < 0 || sp.x >= sw || sp.y >= sh) {
                printf("  %-10s 越界\n", tags[i]);
                continue;
            }
            const int o = (sp.y * sw + sp.x) * 4;
            printf("  %-10s (%4ld,%4ld) rgb=%3d,%3d,%3d\n", tags[i], (long)sp.x, (long)sp.y,
                   buf[o + 2], buf[o + 1], buf[o]);
        }
        fflush(stdout);
        HeapFree(GetProcessHeap(), 0, buf);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    SetProcessDPIAware();
    int attr17 = 1, bd = 3, dark = 1, attach = 1;
    swscanf_s(GetCommandLineW(), L"%*s %d %d %d %d", &attr17, &bd, &dark, &attach);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"ExBarProbeMask";
    RegisterClassExW(&wc);

    // 【窗口样式要和产品一致】WS_OVERLAPPEDWINDOW：框延伸的行为、非客户区的
    // 处理都依赖真实边框。第一版用 WS_POPUP 无边框，画出来的东西没上屏。
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"mask", WS_OVERLAPPEDWINDOW, 200, 200, kW, kH,
                             nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) {
        printf("CreateWindow failed err=%lu\n", GetLastError());
        return 1;
    }

    // 【顺序】属性必须在 ShowWindow 之前设（先 Show 后设，DWM 不重评材质）。
    BOOL on = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(g_hwnd, 20, &on, sizeof(on));
    if (attr17) {
        BOOL use = TRUE;
        const HRESULT hr17 = DwmSetWindowAttribute(g_hwnd, 17, &use, sizeof(use));
        printf("attr17=1 hr=0x%08x\n", (unsigned)hr17);
    } else {
        printf("attr17=0（不设）\n");
    }
    const HRESULT hrBd = DwmSetWindowAttribute(g_hwnd, 38, &bd, sizeof(bd));
    printf("bd=%d dark=%d hr38=0x%08x\n", bd, dark, (unsigned)hrBd);

    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    UpdateWindow(g_hwnd);

    // 框延伸：整个客户区（复刻产品"全客户区延伸"的定案）
    RECT cr{};
    GetClientRect(g_hwnd, &cr);
    MARGINS m{};
    m.cxLeftWidth = cr.right;
    m.cyTopHeight = cr.bottom;
    m.cyBottomHeight = cr.bottom;
    DwmExtendFrameIntoClientArea(g_hwnd, &m);

    const char* err = "";
    const bool ok = attach ? AttachHostBrush(g_hwnd, attach == 1 ? 1 : 0, &err) : false;
    printf("attach=%d ok=%d err=%s\n", attach, (int)ok, err);

    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    InvalidateRect(g_hwnd, nullptr, TRUE);
    SetTimer(g_hwnd, 1, 900, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
