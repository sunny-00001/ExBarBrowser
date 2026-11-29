// probe_dc_layer.cpp —— 决定性验证：DirectComposition 分层能否同时做到
//   ① 客户区透出**真**材质（宿主 backdrop brush）
//   ② 深色内容**不被遮罩重映射**（内容层与材质层分离）
//
// 背景：本工程深色下用「框延伸 + 纯黑遮罩」能透材质（实测深色 Mica 32 / Acrylic 84），
// 但浅色 Mica 材质亮度 243 ⇒ 遮罩公式 result = 243 + 内容×12/255 ⇒ 黑字被洗成 243 灰。
// 框延伸路线在浅色下数学上无解。
// 官方（WinUI3 / WPF / Qt / apply-mica-win32）都不靠框延伸做客户区，
// 而是「材质作为 DC tree 的 root brush，内容作为 child visual」—— 两层分离。
//
// 本探针用最小结构验证该分层是否成立：
//   root  visual : HostBackdropBrush（真材质）
//   child visual : SolidColorBrush（深色 0x20,0x20,0x20）⇒ 应当**原样显示**不被洗
//
// 用法：probe_dc_layer.exe <dark 0|1> <bd 2|3|4> <attr17 0|1>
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

// 手写 interop：C++/WinRT 投影头缺 Desktop interop（只有 ICompositorInterop）
struct ICompositorDesktopInterop : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateDesktopWindowTarget(HWND hwnd, BOOL isTopmost,
                                                                 IUnknown** target) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnsureOnCurrentThread() = 0;
};
static const IID kIidCompositorDesktopInterop =
    { 0x29E691FA, 0x4567, 0x4DCA, { 0xB3,0x19,0xD0,0xF2,0x07,0xEB,0x68,0x07 } };

// 宿主材质挂载用（必须活到进程结束）
static ABI::Windows::System::IDispatcherQueueController* g_dq = nullptr;
static Compositor g_comp{ nullptr };
static DesktopWindowTarget g_dwt{ nullptr };
static SpriteVisual g_root{ nullptr };
static SpriteVisual g_child{ nullptr };

static bool Attach(HWND hwnd, const char** err, unsigned char cr, unsigned char cg, unsigned char cb);

// ---------------------------------------------------------------- 取样
static bool ReadPixels(HWND hwnd, unsigned long* child, unsigned long* mat, int& w, int& h) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    w = rc.right; h = rc.bottom;
    HDC screen = GetDC(hwnd);
    if (!screen) return false;
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    BOOL ok = PrintWindow(hwnd, mem, PW_CLIENTONLY | PW_RENDERFULLCONTENT);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    std::vector<unsigned char> buf((size_t)w * h * 4);
    GetDIBits(mem, bmp, 0, h, buf.data(), &bi, DIB_RGB_COLORS);
    auto at = [&](int x, int y) -> unsigned long {
        size_t o = ((size_t)y * w + x) * 4;
        return (unsigned long)buf[o + 2] | ((unsigned long)buf[o + 1] << 8) |
               ((unsigned long)buf[o] << 16);
    };
    *child = at(w / 8, h / 2);            // child visual 区域
    *mat = at((int)(w * 0.85), h / 2);    // 纯材质区
    {   // 横向扫描：打印中线 12 个采样点，定位 child/material 边界
        printf("  PROFILE ");
        for (int i = 0; i < 12; ++i) {
            int x = (int)(w * (i + 0.5) / 12.0);
            unsigned long v = at(x, h / 2);
            printf("%02x%02x%02x ", (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
        }
        printf("\n");
    }
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(hwnd, screen);
    return ok != FALSE;
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        // 客户区**不擦底**、不画任何东西：让 DC 材质层透出来
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, (HBRUSH)GetStockObject(NULL_BRUSH));
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_TIMER && w == 1) {
        KillTimer(h, 1);
        unsigned long c = 0, mm = 0; int cw = 0, ch = 0;
        if (ReadPixels(h, &c, &mm, cw, ch)) {
            printf("DC-LAYER child=%06lx rgb=(%lu,%lu,%lu)  material=%06lx rgb=(%lu,%lu,%lu)  size=%dx%d\n",
                   c, c & 0xff, (c >> 8) & 0xff, (c >> 16) & 0xff,
                   mm, mm & 0xff, (mm >> 8) & 0xff, (mm >> 16) & 0xff, cw, ch);
            printf("  判定: child %s ; 材质 %s\n",
                   ((c & 0xFF) < 90 && ((c >> 8) & 0xFF) < 90 && ((c >> 16) & 0xFF) < 90)
                       ? "原样保留(未被重映射) OK" : "被洗白 FAIL",
                   (mm != 0 && mm != 0xFFFFFF) ? "透出 OK" : "未透出/纯白 FAIL");
        } else {
            printf("DC-LAYER readpixels failed\n");
        }
        fflush(stdout);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int dark = 0, bd = 2, attr17 = 1, childColor = 0x202020;
    swscanf_s(GetCommandLineW(), L"%*s %d %d %d %x", &dark, &bd, &attr17, &childColor);
    const unsigned char cr = (unsigned char)(childColor >> 16);
    const unsigned char cg = (unsigned char)(childColor >> 8);
    const unsigned char cb = (unsigned char)childColor;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ExBarProbeDcLayer";
    wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"dc", WS_OVERLAPPEDWINDOW,
                                100, 100, 420, 320, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);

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

    const char* err = "";
    bool ok = Attach(hwnd, &err, cr, cg, cb);
    printf("attach ok=%d err=%s\n", (int)ok, err);
    fflush(stdout);

    SetTimer(hwnd, 1, 2000, nullptr);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

static bool Attach(HWND hwnd, const char** err, unsigned char cr, unsigned char cg, unsigned char cb) {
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
        g_root.Brush(g_comp.CreateHostBackdropBrush());   // ← 真材质做 root

        g_child = g_comp.CreateSpriteVisual();            // ← 内容层（深色）
        g_child.Size({ float(rc.right / 2), float(rc.bottom) });
        g_child.Brush(g_comp.CreateColorBrush(
            Windows::UI::Color{ cr, cg, cb, 0xFF }));

        g_root.Children().InsertAtTop(g_child);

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
