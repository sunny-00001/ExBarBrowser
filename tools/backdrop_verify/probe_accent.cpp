// probe_accent.cpp —— 判定【哪种材质 API 会让"窗口颜色随身后内容变化"（= 透光）】。
//
// 【为什么要问】用户反馈："深色亚克力窗口放在白色或黑色背景上方，窗口颜色没变化，
// 似乎不透光。" 这句话把问题从"好不好看"变成了一个可判定的物理问题：
// **材质到底采样的是"壁纸"还是"窗口身后的内容"？**
//   · 采样壁纸 ⇒ 窗口身后放什么都不影响它（放在白/黑背景上颜色一样）；
//   · 采样身后 ⇒ 身后换色，窗口跟着变（这才叫透光）。
//
// 【三种候选，同一窗口、同一背板，单变量】
//   mode 0：DWMWA_SYSTEMBACKDROP_TYPE = 3（亚克力）+ 客户区刷纯黑（= 产品深色路径）
//   mode 1：SetWindowCompositionAttribute(ACCENT_ENABLE_ACRYLICBLURBEHIND) + 不刷底
//   mode 2：SetWindowCompositionAttribute(ACCENT_ENABLE_HOSTBACKDROP) + 不刷底
//   mode 3：SetWindowCompositionAttribute(ACCENT_ENABLE_BLURBEHIND) + 不刷底
//
// 【背板必须自证】窗口正后方垫一块纯色板，并且**在窗口外**读一个点确认背板真的
// 显示出来了 —— 否则"读数不变"可能只是背板没上屏。第一版探针就是栽在这里。
//
// 用法：probe_accent.exe <mode 0|1|2|3>
// 只读屏幕、不抢前台、不投合成输入；跑完自动退出。
#include <windows.h>
#include <dwmapi.h>
#include <cstdio>

// ---- 未文档化接口：SetWindowCompositionAttribute ----
struct ACCENT_POLICY {
    int AccentState;
    int AccentFlags;
    int GradientColor;  // AABBGGRR
    int AnimationId;
};
struct WINCOMPATTRDATA {
    int Attribute;  // WCA_ACCENT_POLICY = 19
    PVOID Data;
    SIZE_T SizeOfData;
};
enum {
    ACCENT_DISABLED = 0,
    ACCENT_ENABLE_BLURBEHIND = 3,
    ACCENT_ENABLE_ACRYLICBLURBEHIND = 4,
    ACCENT_ENABLE_HOSTBACKDROP = 5,
};
using SetWcaFn = BOOL(WINAPI*)(HWND, WINCOMPATTRDATA*);

static const int kPanelX = 260, kPanelY = 260, kPanelW = 760, kPanelH = 560;
static const int kWinX = 340, kWinY = 340, kWinW = 420, kWinH = 320;

static COLORREF g_panelColor = RGB(255, 0, 255);
static HWND g_panel = nullptr, g_main = nullptr;
static int g_mode = 0;

static LRESULT CALLBACK PanelProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) {
        HDC dc = reinterpret_cast<HDC>(w);
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH br = CreateSolidBrush(g_panelColor);
        FillRect(dc, &rc, br);
        DeleteObject(br);
        return 1;
    }
    return DefWindowProcW(h, m, w, l);
}

// 主窗口：**不刷底、不画东西**。要看的就是"DWM 在客户区底下画了什么"。
static LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        if (g_mode == 0) {
            // 产品深色路径：框延伸区里刷纯黑 = 完全透明（透出材质）
            FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        }
        // 其它模式：什么都不画（留给 accent 透出来）
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void ApplyAccent(HWND h, int state, BYTE alpha) {
    SetWcaFn fn = reinterpret_cast<SetWcaFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
    if (!fn) {
        printf("  !! SetWindowCompositionAttribute 不可用\n");
        return;
    }
    ACCENT_POLICY ap{};
    ap.AccentState = state;
    ap.AccentFlags = 2;
    // GradientColor 是 AABBGGRR：alpha 决定材质强度
    ap.GradientColor = (static_cast<int>(alpha) << 24) | 0x00000000;
    WINCOMPATTRDATA d{};
    d.Attribute = 19;  // WCA_ACCENT_POLICY
    d.Data = &ap;
    d.SizeOfData = sizeof(ap);
    const BOOL ok = fn(h, &d);
    printf("  accent state=%d alpha=%d ok=%d\n", state, (int)alpha, (int)ok);
}

// 抓屏幕像素（只能 BitBlt+GetDIBits，本机 GetPixel(GetDC(NULL)) 读数不可信）
static bool GrabPixel(int x, int y, int* r, int* g, int* b) {
    HDC sdc = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(sdc);
    HBITMAP bmp = CreateCompatibleBitmap(sdc, 1, 1);
    HGDIOBJ old = SelectObject(mem, bmp);
    const BOOL ok = BitBlt(mem, 0, 0, 1, 1, sdc, x, y, SRCCOPY);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 1;
    bi.bmiHeader.biHeight = -1;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    BYTE buf[4] = {};
    GetDIBits(mem, bmp, 0, 1, buf, &bi, DIB_RGB_COLORS);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, sdc);
    *b = buf[0];
    *g = buf[1];
    *r = buf[2];
    return ok != 0;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    SetProcessDPIAware();
    int mode = 0;
    swscanf_s(GetCommandLineW(), L"%*s %d", &mode);
    g_mode = mode;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;

    wc.lpfnWndProc = PanelProc;
    wc.lpszClassName = L"ExBarAccentPanel";
    RegisterClassExW(&wc);
    // 背板：比主窗口大一圈，专门留出"窗口外"的自证取样点
    // 【必须 TOPMOST】否则背板会被前台窗口压住 —— 自证点读到的是桌面，整组读数作废
    g_panel = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, wc.lpszClassName, L"panel",
                              WS_POPUP | WS_VISIBLE, kPanelX, kPanelY, kPanelW, kPanelH,
                              nullptr, nullptr, hInst, nullptr);
    ShowWindow(g_panel, SW_SHOWNA);

    wc.lpfnWndProc = MainProc;
    wc.lpszClassName = L"ExBarAccentMain";
    RegisterClassExW(&wc);
    // 主窗口后建 ⇒ 在 topmost 带里压在背板之上
    g_main = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"accent", WS_OVERLAPPEDWINDOW,
                             kWinX, kWinY, kWinW, kWinH, nullptr, nullptr, hInst, nullptr);

    // 【顺序】属性必须在 ShowWindow 之前设
    if (mode == 0) {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(g_main, 20, &dark, sizeof(dark));
        BOOL host = TRUE;
        DwmSetWindowAttribute(g_main, 17, &host, sizeof(host));
        int bd = 3;  // DWMSBT_TRANSIENTWINDOW = 亚克力
        const HRESULT hr = DwmSetWindowAttribute(g_main, 38, &bd, sizeof(bd));
        printf("mode 0: attr38=3 hr=0x%08x\n", (unsigned)hr);
    }
    ShowWindow(g_main, SW_SHOWNORMAL);
    UpdateWindow(g_main);

    if (mode == 0) {
        RECT cr;
        GetClientRect(g_main, &cr);
        MARGINS m{};
        m.cxLeftWidth = cr.right;
        m.cyTopHeight = cr.bottom;
        m.cyBottomHeight = cr.bottom;
        DwmExtendFrameIntoClientArea(g_main, &m);
    } else if (mode == 1) {
        ApplyAccent(g_main, ACCENT_ENABLE_ACRYLICBLURBEHIND, 0x99);
    } else if (mode == 2) {
        ApplyAccent(g_main, ACCENT_ENABLE_HOSTBACKDROP, 0x99);
    } else if (mode == 3) {
        ApplyAccent(g_main, ACCENT_ENABLE_BLURBEHIND, 0x99);
    } else if (mode == 4) {
        // Win7 时代的 Aero 玻璃：让 DWM 在客户区后面画"身后内容的模糊"。
        // Win11 上是否还真的采样身后内容，就是本模式要回答的问题。
        DWM_BLURBEHIND bb{};
        bb.dwFlags = DWM_BB_ENABLE;
        bb.fEnable = TRUE;
        bb.hRgnBlur = nullptr;
        const HRESULT hr = DwmEnableBlurBehindWindow(g_main, &bb);
        printf("mode 4: DwmEnableBlurBehindWindow hr=0x%08x\n", (unsigned)hr);
    } else if (mode == 5) {
        // 组合：blur behind + 全客户区框延伸 + 不刷底
        DWM_BLURBEHIND bb{};
        bb.dwFlags = DWM_BB_ENABLE;
        bb.fEnable = TRUE;
        bb.hRgnBlur = nullptr;
        const HRESULT hr = DwmEnableBlurBehindWindow(g_main, &bb);
        RECT cr;
        GetClientRect(g_main, &cr);
        MARGINS m{};
        m.cxLeftWidth = cr.right;
        m.cyTopHeight = cr.bottom;
        m.cyBottomHeight = cr.bottom;
        DwmExtendFrameIntoClientArea(g_main, &m);
        printf("mode 5: blurbehind hr=0x%08x + 全客户区框延伸\n", (unsigned)hr);
    }
    InvalidateRect(g_main, nullptr, TRUE);
    UpdateWindow(g_main);

    RECT wr;
    GetWindowRect(g_main, &wr);
    const int cx = (wr.left + wr.right) / 2;
    const int cy = (wr.top + wr.bottom) / 2;
    // 自证点：背板内、主窗口外（窗口右侧 40px）
    const int px2 = wr.right + 40;
    const int py2 = cy;

    const COLORREF colors[3] = { RGB(255, 0, 255), RGB(255, 255, 255), RGB(0, 0, 0) };
    const char* names[3] = { "magenta", "white", "black" };
    printf("mode=%d  window=(%ld,%ld)-(%ld,%ld)  sample=(%d,%d)  panel_ref=(%d,%d)\n", mode,
           (long)wr.left, (long)wr.top, (long)wr.right, (long)wr.bottom, cx, cy, px2, py2);

    int prev[3] = { -1, -1, -1 };
    for (int i = 0; i < 3; ++i) {
        g_panelColor = colors[i];
        InvalidateRect(g_panel, nullptr, TRUE);
        UpdateWindow(g_panel);
        // 【背板自证 + 重试】读不到背板色就重画重读，最多 6 次；始终读不到就明说作废。
        int pr = -1, pg = -1, pb = -1;
        bool panelOk = false;
        for (int t = 0; t < 6 && !panelOk; ++t) {
            Sleep(250);
            GrabPixel(px2, py2, &pr, &pg, &pb);
            const int wantR = GetRValue(colors[i]), wantG = GetGValue(colors[i]),
                      wantB = GetBValue(colors[i]);
            panelOk = (abs(pr - wantR) <= 8 && abs(pg - wantG) <= 8 && abs(pb - wantB) <= 8);
            if (!panelOk) {
                InvalidateRect(g_panel, nullptr, TRUE);
                UpdateWindow(g_panel);
            }
        }
        int r, g, b;
        GrabPixel(cx, cy, &r, &g, &b);
        printf("  panel=%-8s window rgb=%3d,%3d,%3d    panel_ref rgb=%3d,%3d,%3d  %s\n", names[i],
               r, g, b, pr, pg, pb, panelOk ? "OK" : "!! 背板不可见，本行作废");
        prev[i] = r;
        fflush(stdout);
    }
    DestroyWindow(g_main);
    DestroyWindow(g_panel);
    return 0;
}
