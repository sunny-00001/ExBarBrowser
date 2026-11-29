// probe_layered.cpp —— 判定【"逐像素 alpha"能不能把下层内容（含真材质）透上来】。
//
// ============================ 结论速查（实测，2026-11-29 第二轮）============================
// 【最终结论】浅色**不能**像深色那样在客户区拿到真材质。原因不是"没找到正确的
// 合成姿势"，而是**GDI 窗口的客户区内容层整片不透明**：
//   客户区在任何时刻、任何 visual 结构下都读到纯白 255，而标题栏稳定读到 243
//   （浅色云母）。试过的三种挂法全部一样：
//     · HostBackdropBrush 挂在 DC root 上        → 客户区 255
//     · root 透明 + 材质做**子 visual**（UWP 写法）→ 客户区 255
//     · 激活窗口（SetForegroundWindow）后         → 客户区 255
//   ⇒ 合成 visual 树在 DC 内容层**之下**；DC 内容层未绘制的像素是白，不是透明。
//   唯一的例外是框延伸（DwmExtendFrameIntoClientArea）：它把延伸区的 DC 内容从
//   "不透明像素"改成"遮罩"，材质才透得出来 —— 深色正是靠这个（压缩比 0.87），
//   浅色压缩比只有 0.047，深色文字被压到 5% 全消失，所以浅色用不了。
//
// 【逐像素 alpha 本身是成立的，只是下面没有材质可透】
//   · 分层窗口 alpha=0 的区域完全透出下层内容：popup 压在纯蓝子窗口上读到
//     0,0,255；alpha=255 的区域原色保真 200,0,0（不被任何遮罩重映射）。
//   · 但它透出的是"下层窗口的 DC 内容"——父窗口客户区本身是白的，所以透出白。
//
// 【只有顶层窗口能分层】三条创建路线，两条死：
//   A CreateWindowExW(WS_EX_LAYERED, ..., WS_CHILD|WS_VISIBLE) → NULL，err=0（静默）
//   B 先建普通子窗口再 SetWindowLongPtrW(GWL_EXSTYLE, ex|WS_EX_LAYERED)
//     → 返回 0 / err=0，**回读仍是 0x0**（位被静默丢弃），ULW 报 87
//   C 顶层 WS_POPUP + WS_EX_LAYERED → ULW 成功。唯一可行路线。
//   （SetParent 到主窗口后 ex 仍保住 0x80000、ULW 仍 ok，但位置会被 ULW 的 dst
//     反复改写，工程上还要另做定位同步。）
//
// 【两个必须踩对的顺序/写法（对产品同样适用）】
//   · 属性 20/17/38 要在 **ShowWindow 之前** 设：先 Show 后设，DWM 不重评材质。
//   · 主窗口过程必须自己吃掉 WM_ERASEBKGND 并让 WM_PAINT 什么都不画；用
//     DefWindowProcW 会把客户区擦成白色。
//   · 判材质读数时，窗口背后必须有可辨识的颜色：本机背后是白色页面时，材质
//     读数也是 255，与"材质没出来"无法区分（垫一块洋红背板即可分辨）。
//
// 【为什么问这个】深色能透真材质，靠的是框延伸的遮罩语义（黑=透明、白=不透明，
// 压缩比 (255-材质亮度)/255）。深色材质亮度 32 ⇒ 压缩比 0.87，文字几乎保真；
// 浅色材质亮度 243 ⇒ 压缩比 0.047，深色文字被压到 5% 全消失 ⇒ 那条路数学上无解。
// 于是怀疑"让内容不受遮罩"（逐像素 alpha）能绕开——本探针就是来验这一点的。
//
// 判据设计：主窗口里放一个**纯蓝**普通子窗口当参照，分层 popup 跨在它与空白
// 材质区的交界上，一次就能同时验"透出下层子窗口"和"透出父窗口材质"。
//
// 不发合成输入，只读；不动光标、不抢焦点。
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
static SpriteVisual g_mat{ nullptr };   // 材质子 visual（挂在 root 下）

static HWND g_main = nullptr;
static HWND g_blue = nullptr;      // 参照：纯蓝普通子窗口（下层）
static HWND g_lay = nullptr;       // 分层 popup（跨在蓝窗与材质区交界上）

static const int kW = 260, kH = 150;                       // 分层窗口尺寸
static const int kSqX = 16, kSqY = 16, kSqW = 64, kSqH = 48;

// 材质的三个 DWM 开关。必须在 **ShowWindow 之前** 设：DWM 对已经合成过的窗口
// 不会重评材质（实测先 Show 再设，客户区读数停在 255,255,255）。
//   属性 20 = DWMWA_USE_IMMERSIVE_DARKMODE
//   属性 17 = DWMWA_USE_HOSTBACKDROPBRUSH（宿主材质硬开关，只可写不可读）
//   属性 38 = DWMSBT_*（2 = MainWindow/Mica，4 = TabbedWindow/Mica Alt）
static void SetMainBackdropAttrs(HWND h) {
    BOOL darkMode = FALSE;   // 浅色：本机系统是浅色，强推深色会让读数更难判
    const HRESULT h20 = DwmSetWindowAttribute(h, 20, &darkMode, sizeof(darkMode));
    BOOL useHostBrush = TRUE;
    const HRESULT h17 = DwmSetWindowAttribute(h, 17, &useHostBrush, sizeof(useHostBrush));
    const int bd = 2;
    const HRESULT h38 = DwmSetWindowAttribute(h, 38, &bd, sizeof(bd));
    printf("attr20 hr=0x%08x  attr17 hr=0x%08x  attr38(bd=%d) hr=0x%08x\n", (unsigned)h20,
           (unsigned)h17, bd, (unsigned)h38);
}

// 提交一张 32bpp 预乘位图：背景 alpha=0（全 0），方块 alpha=255 深红 (200,0,0)。
// dstIn 非空时用它当窗口位置（UpdateLayeredWindow 的 dst 同时决定窗口位置）。
static bool PushLayered(HWND h, const char* tag, const POINT* dstIn = nullptr) {
    if (!h) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = kW;
    bi.bmiHeader.biHeight = -kH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    HDC sdc = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(sdc);
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, dib);
    ZeroMemory(bits, static_cast<size_t>(kW) * kH * 4);   // 预乘全透明 ⇒ RGB 也必须是 0
    BYTE* p = static_cast<BYTE*>(bits);
    for (int y = kSqY; y < kSqY + kSqH; ++y) {
        for (int x = kSqX; x < kSqX + kSqW; ++x) {
            BYTE* q = p + (static_cast<size_t>(y) * kW + x) * 4;
            q[0] = 0;      // B
            q[1] = 0;      // G
            q[2] = 200;    // R  ⇒ 不透明深红 (200,0,0)
            q[3] = 255;    // A
        }
    }
    RECT wr{};
    GetWindowRect(h, &wr);
    POINT dst{dstIn ? dstIn->x : wr.left, dstIn ? dstIn->y : wr.top};
    SIZE sz{kW, kH};
    POINT src{0, 0};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    SetLastError(0);
    BOOL ok = UpdateLayeredWindow(h, sdc, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
    const DWORD e = GetLastError();
    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, sdc);
    printf("  [%s] UpdateLayeredWindow ok=%d err=%lu\n", tag, ok, e);
    return ok != FALSE;
}

static LRESULT CALLBACK BlueProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;   // 不擦底，统一在 WM_PAINT 里画
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH br = CreateSolidBrush(RGB(0, 0, 255));   // 纯蓝参照
        FillRect(dc, &rc, br);
        DeleteObject(br);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK LayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;   // 分层窗口不自己画，内容由 ULW 提交
    return DefWindowProcW(h, m, w, l);
}

// 背板窗口：纯洋红，摆在主窗口**后面**。宿主材质采样的是"窗口背后是什么"，
// 背后若是白色页面，材质读出来也是 255 白 —— 与"材质没出来"无法区分。
// 垫一块洋红背板后，材质读数明显偏品红（实测 225,0,225），一眼可辨。
static LRESULT CALLBACK BackProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) {
        HDC dc = (HDC)w;
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH br = CreateSolidBrush(RGB(255, 0, 255));
        FillRect(dc, &rc, br);
        DeleteObject(br);
        return 1;
    }
    return DefWindowProcW(h, m, w, l);
}

// 主窗口过程：**必须** 自己吃掉 WM_ERASEBKGND 且 WM_PAINT 什么都不画。
// 用 DefWindowProcW 时它会把客户区擦成白色，材质被整片盖掉（实测客户区读数恒为
// 255,255,255；换成"不擦底"立刻变成材质的颜色）—— 这条对产品同样成立：
// 哪块区域想让材质露出来，那块区域就不能被 GDI 擦底。
static LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        FillRect(dc, &rc, (HBRUSH)GetStockObject(NULL_BRUSH));   // 不擦底
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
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
        RECT rc{};
        GetClientRect(hwnd, &rc);
        g_root = g_comp.CreateSpriteVisual();
        g_root.Size({ float(rc.right), float(rc.bottom) });
        // 【本轮关键对照】材质做成**子 visual**（UWP 亚克力面板的标准写法），
        // 而不是直接挂在 DC root 上。实测 DC root 带 HostBackdropBrush 时客户区
        // 恒为纯白（材质不出），改用子 visual 才有可能真正画出来。
        g_root.Brush(nullptr);                           // root 透明
        g_mat = g_comp.CreateSpriteVisual();
        g_mat.Size({ float(rc.right), float(rc.bottom) });
        g_mat.Brush(g_comp.CreateHostBackdropBrush());   // 材质在子 visual 上
        g_root.Children().InsertAtTop(g_mat);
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

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    SetProcessDPIAware();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"ExBarProbeLayeredMain";
    RegisterClassExW(&wc);

    WNDCLASSEXW bc{};
    bc.cbSize = sizeof(bc);
    bc.lpfnWndProc = BlueProc;
    bc.hInstance = hInst;
    bc.lpszClassName = L"ExBarProbeBlueChild";
    RegisterClassExW(&bc);

    WNDCLASSEXW lc{};
    lc.cbSize = sizeof(lc);
    lc.lpfnWndProc = LayProc;
    lc.hInstance = hInst;
    lc.lpszClassName = L"ExBarProbeLayChild";
    RegisterClassExW(&lc);

    WNDCLASSEXW bk{};
    bk.cbSize = sizeof(bk);
    bk.lpfnWndProc = BackProc;
    bk.hInstance = hInst;
    bk.lpszClassName = L"ExBarProbeMagentaBack";
    RegisterClassExW(&bk);

    // 背板先建 ⇒ 在主窗口下面（宿主材质才有可辨识的颜色可采）
    HWND back = CreateWindowExW(WS_EX_TOOLWINDOW, bk.lpszClassName, L"back", WS_POPUP | WS_VISIBLE,
                                150, 150, 1000, 800, nullptr, nullptr, hInst, nullptr);
    UpdateWindow(back);
    printf("magenta back hwnd=%p\n", (void*)back);

    g_main = CreateWindowExW(0, wc.lpszClassName, L"layered",
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 260, 260, 620, 460, nullptr,
                             nullptr, hInst, nullptr);
    SetMainBackdropAttrs(g_main);   // 必须在 ShowWindow 之前
    ShowWindow(g_main, SW_SHOWNORMAL);
    UpdateWindow(g_main);
    SetWindowPos(g_main, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    // 蓝色子窗口故意做得比分层窗口窄：分层窗口右半截会跨到它外面（空白材质区），
    // 一次就能测"透出下层 GDI 子窗口"与"透出父窗口材质"两种下层。
    g_blue = CreateWindowExW(0, bc.lpszClassName, L"", WS_CHILD | WS_VISIBLE, 12, 12, 200, 190,
                             g_main, nullptr, hInst, nullptr);
    UpdateWindow(g_blue);
    printf("blue child hwnd=%p\n", (void*)g_blue);

    // ---- A：创建时直接带 WS_EX_LAYERED（子窗口）——已知必败，保留现场 ----
    SetLastError(0);
    HWND a = CreateWindowExW(WS_EX_LAYERED, lc.lpszClassName, L"", WS_CHILD | WS_VISIBLE, 0, 0, kW,
                             kH, g_main, nullptr, hInst, nullptr);
    printf("[A] CreateWindowExW(WS_EX_LAYERED, WS_CHILD) -> hwnd=%p err=%lu\n", (void*)a,
           GetLastError());

    // ---- B：建普通子窗口，再 SetWindowLongPtr 追加 WS_EX_LAYERED ——已知必败 ----
    SetLastError(0);
    HWND b = CreateWindowExW(0, lc.lpszClassName, L"", WS_CHILD | WS_VISIBLE, 0, 0, kW, kH, g_main,
                             nullptr, hInst, nullptr);
    if (b) {
        const LONG_PTR ex0 = GetWindowLongPtrW(b, GWL_EXSTYLE);
        SetLastError(0);
        const LONG_PTR prev = SetWindowLongPtrW(b, GWL_EXSTYLE, ex0 | WS_EX_LAYERED);
        const DWORD e = GetLastError();
        const LONG_PTR ex1 = GetWindowLongPtrW(b, GWL_EXSTYLE);
        printf("[B] SetWindowLongPtr(GWL_EXSTYLE) prev=0x%llx err=%lu -> ex=0x%llx layered=%d\n",
               (unsigned long long)prev, e, (unsigned long long)ex1,
               (ex1 & WS_EX_LAYERED) ? 1 : 0);
        SetLastError(0);
        HDC sdc0 = GetDC(nullptr);
        const BOOL ulw =
            UpdateLayeredWindow(b, sdc0, nullptr, nullptr, nullptr, nullptr, 0, nullptr, ULW_ALPHA);
        printf("  [B] UpdateLayeredWindow ok=%d err=%lu\n", ulw, GetLastError());
        ReleaseDC(nullptr, sdc0);
        DestroyWindow(b);
    }

    // ---- C：顶层 WS_POPUP + WS_EX_LAYERED（唯一能走通的路），跨在蓝窗右边界上 ----
    SetLastError(0);
    g_lay = CreateWindowExW(WS_EX_LAYERED, lc.lpszClassName, L"", WS_POPUP, 0, 0, kW, kH, nullptr,
                            nullptr, hInst, nullptr);
    printf("[C] CreateWindowExW(WS_EX_LAYERED, WS_POPUP) -> hwnd=%p err=%lu\n", (void*)g_lay,
           GetLastError());
    if (g_lay) {
        RECT br{};
        GetWindowRect(g_blue, &br);
        POINT p{br.left + 120, br.top + 40};   // 蓝窗右边界在 br.left+200，popup 跨过去
        PushLayered(g_lay, "C popup", &p);      // ULW 的 dst 同时决定窗口位置
        ShowWindow(g_lay, SW_SHOWNOACTIVATE);
        SetWindowPos(g_lay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        RECT r{};
        GetWindowRect(g_lay, &r);
        printf("[C] popup rect=(%ld,%ld)-(%ld,%ld)  blue child=(%ld,%ld)-(%ld,%ld)\n",
               (long)r.left, (long)r.top, (long)r.right, (long)r.bottom, (long)br.left,
               (long)br.top, (long)br.right, (long)br.bottom);
    }

    // ---- 挂材质（DC root）----
    const char* err = "";
    const bool ok = Attach(g_main, &err);
    printf("attach ok=%d err=%s\n", (int)ok, err);

    // ---- 取样器：一次 BitBlt 全屏 + GetDIBits，然后按点位打印 ----
    const int sw = GetSystemMetrics(0), sh = GetSystemMetrics(1);
    const DWORD pid = GetCurrentProcessId();
    auto CaptureAndSample = [&](const char* phase) {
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

        auto at = [&](int sx, int sy, const char* tag) {
            const int o = (sy * sw + sx) * 4;
            POINT hp{sx, sy};
            HWND hit = WindowFromPoint(hp);
            DWORD hpid = 0;
            if (hit) GetWindowThreadProcessId(hit, &hpid);
            printf("  %-30s (%4d,%4d) rgb=%3d,%3d,%3d %s\n", tag, sx, sy, buf[o + 2], buf[o + 1],
                   buf[o], hpid == pid ? "" : "<<OTHER PROCESS>>");
        };

        RECT br{}, lr{}, mr{};
        GetWindowRect(g_blue, &br);
        GetWindowRect(g_main, &mr);
        if (g_lay) GetWindowRect(g_lay, &lr);
        printf("[%s] bitblt=%d\n", phase, blt);
        at((mr.left + mr.right) / 2, mr.top + 12, "caption (DWM real material)");
        at(br.left + 6, br.top + 6, "blue ref (outside popup)");
        if (g_lay) {
            at(br.left + 40, br.top + 70, "popup BG over BLUE child");
            at(br.right + 40, br.top + 70, "popup BG over MATERIAL");
            at(br.right + 40 + kW - 60, br.top + 70, "material ref (uncovered)");
            at(lr.left + kSqX + kSqW / 2, lr.top + kSqY + kSqH / 2, "popup square opaque");
        }
        at(mr.right - 30, mr.bottom - 30, "material_zone (far corner)");
        fflush(stdout);
        HeapFree(GetProcessHeap(), 0, buf);
    };

    // T0：Attach 刚完成（材质正在渲染的时刻）
    CaptureAndSample("T0 immediately");

    // T1：等 0.4s（验"材质会不会自己消失"）
    Sleep(400);
    CaptureAndSample("T1 +0.4s");

    // T2：再等 1.2s 看读数会不会变（验"材质会不会自己消失"）
    // 【不做激活测试】R21 禁止自动化脚本抢前台。激活态那一轮已经手工验过：
    // 激活前后客户区都是 255、标题栏都是 243，结论不变，故不在脚本里保留。
    Sleep(1200);
    CaptureAndSample("T2 +1.6s");
    return 0;
}
