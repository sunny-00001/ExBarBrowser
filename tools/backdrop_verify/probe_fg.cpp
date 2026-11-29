// probe_fg.cpp —— 判定"材质是纯色实心"到底是【系统级降级】还是【非激活窗口降级】。
//
// 【为什么需要这个探针】对运行实例的只读取证已经确定：
//   · 客户区 79.6% 的像素是**逐字节相同的中性 (84,84,84)**；
//   · 该窗口身后的壁纸均值是 (10,20,30) 深蓝、色度 19.4。
//   ⇒ 材质**没有采样壁纸**，处在"不透明实色"降级态。
// 剩下两个候选原因，行为完全一样但修法不同：
//   (a) 系统级：省电模式 / 透明效果关闭 ⇒ DWM 全局把材质画成实色；
//   (b) 窗口级：窗口不是前台窗口 ⇒ 亚克力降级成实色（Win11 已知行为）。
//
// 【判别方法】同一窗口、同一背板、同一材质，只改"是不是前台"这一个变量：
//   阶段 A：窗口 topmost 可见但**不抢前台**（终端仍是前台）—— 读像素
//   阶段 B：**只在窗口自己已经是前台时**再读一次 —— 不是前台就跳过
// 判据：材质正常工作时，亚克力会**混进背板的洋红**（R 明显大于 B）；
//       降级成实色时三通道相等（中性灰）。所以看"色度"即可，不用猜具体数值。
//
// 【为什么阶段 B 不自己抢前台】AGENTS.md R21 与 tools/check_components.py 的
// INPUT_GUARD 都禁止自动化脚本改变用户的前台窗口 —— 那会抢走用户正在打的字。
// 这条禁令对本探针是硬的：需要前台才能测的场景一律改成"没前台就跳过"。
// 当初得出"前台与否不影响读数"时用过一次人工确认的抢前台采样，那个版本没有
// 留在工具里；留在这里的是可反复运行、不会碰用户焦点的这一版。
//
// 用法：probe_fg.exe [bd 2|3]     2=云母 3=亚克力
// 只读屏幕、跑完自动退出；不投合成输入、不改变前台窗口。
#include <windows.h>
#include <dwmapi.h>
#include <cstdio>
#include <cstring>

static const int kPanelX = 200, kPanelY = 200, kPanelW = 900, kPanelH = 620;
static const int kWinX = 300, kWinY = 300, kWinW = 460, kWinH = 340;

static HWND g_panel = nullptr, g_main = nullptr;
static COLORREF g_panelColor = RGB(255, 0, 255);   // 洋红：任何采样都会留下 R>B 的痕迹
static int g_bd = 3;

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

// 复刻产品深色路径：框延伸区刷纯黑（= 完全透明，让材质显形）
static LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// 本机 GetPixel(GetDC(NULL)) 读数不可信，只能 BitBlt + GetDIBits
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
    if (!ok) return false;
    *b = buf[0]; *g = buf[1]; *r = buf[2];
    return true;
}

// 读窗口内部一块区域的中位数色 + 色度（R-B）
static void SampleInterior(const char* tag) {
    RECT wr{};
    GetWindowRect(g_main, &wr);
    const int cx = (wr.left + wr.right) / 2;
    const int cy = (wr.top + wr.bottom) / 2;
    const int pts[][2] = { {cx, cy}, {cx - 120, cy}, {cx + 120, cy}, {cx, cy - 90}, {cx, cy + 90} };
    printf("  [%s] foreground=%s\n", tag,
           GetForegroundWindow() == g_main ? "SELF" : "OTHER");
    for (int i = 0; i < 5; ++i) {
        int r = 0, g = 0, b = 0;
        if (!GrabPixel(pts[i][0], pts[i][1], &r, &g, &b)) {
            printf("    pt%d 抓屏失败\n", i);
            continue;
        }
        printf("    pt%d (%4d,%4d) rgb=(%3d,%3d,%3d) 色度(R-B)=%+4d %s\n",
               i, pts[i][0], pts[i][1], r, g, b, r - b,
               (abs(r - b) <= 2 && abs(r - g) <= 2) ? "← 中性=实色降级" : "← 有彩=材质在采样");
    }
}

int main(int argc, char** argv) {
    if (argc > 1) g_bd = atoi(argv[1]);
    // argv[2] = 背板色 RRGGBB（十六进制）。默认洋红 —— 洋红是"是否采样身后"的
    // 最强指示剂；换中性深灰则是为了复刻"身后是一整块纯色窗口"的场景。
    if (argc > 2) {
        const unsigned v = static_cast<unsigned>(strtoul(argv[2], nullptr, 16));
        g_panelColor = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    }
    // argv[3] = "nopanel" ⇒ 不建背板，让窗口直接压在**桌面壁纸**上。
    // 用来判别"亚克力采样的是身后的窗口，还是身后的桌面"：
    //   · 若身后无窗口时退化成纯色 ⇒ 它只采窗口，主窗口压在桌面上必然一片平灰；
    //   · 若仍能读出壁纸纹理 ⇒ 它采桌面，那主窗口平就另有原因。
    const bool noPanel = (argc > 3 && strcmp(argv[3], "nopanel") == 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = PanelProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ProbeFgPanel";
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
    RegisterClassExW(&wc);
    wc.lpfnWndProc = MainProc;
    wc.lpszClassName = L"ProbeFgMain";
    RegisterClassExW(&wc);

    // 背板先建且 TOPMOST；主窗口后建 ⇒ 在同一 topmost 带里压住背板
    if (!noPanel) {
        g_panel = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"ProbeFgPanel", L"",
                                  WS_POPUP | WS_VISIBLE, kPanelX, kPanelY, kPanelW, kPanelH,
                                  nullptr, nullptr, wc.hInstance, nullptr);
    }
    g_main = CreateWindowExW(WS_EX_TOPMOST, L"ProbeFgMain", L"probe_fg",
                             WS_OVERLAPPEDWINDOW, kWinX, kWinY, kWinW, kWinH,
                             nullptr, nullptr, wc.hInstance, nullptr);

    // 材质属性必须在 ShowWindow 之前设，否则 DWM 不重评
    int value = g_bd;
    HRESULT hr = DwmSetWindowAttribute(g_main, 38, &value, sizeof(value));
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_main, 20, &dark, sizeof(dark));
    MARGINS m{};
    RECT rc{};
    GetClientRect(g_main, &rc);
    m.cyTopHeight = rc.bottom;   // 全客户区框延伸
    HRESULT hrExt = DwmExtendFrameIntoClientArea(g_main, &m);

    if (g_panel) ShowWindow(g_panel, SW_SHOWNA);
    ShowWindow(g_main, SW_SHOWNORMAL);
    if (g_panel) UpdateWindow(g_panel);
    UpdateWindow(g_main);

    printf("bd=%d attr38 hr=0x%08x  frameExtend hr=0x%08x  client=%ldx%ld\n",
           g_bd, static_cast<unsigned>(hr), static_cast<unsigned>(hrExt),
           rc.right, rc.bottom);

    // 背板自证：在窗口外读点，确认洋红真的上屏了
    bool panelOk = false;
    int pr = 0, pg = 0, pb = 0;
    const int wantR = GetRValue(g_panelColor);
    const int wantG = GetGValue(g_panelColor);
    const int wantB = GetBValue(g_panelColor);
    if (!g_panel) {
        panelOk = true;
        printf("  背板：不建（nopanel）⇒ 窗口直接压在桌面壁纸上\n");
    }
    for (int t = 0; t < 8 && !panelOk; ++t) {
        Sleep(250);
        GrabPixel(kWinX + kWinW + 40, kWinY + 60, &pr, &pg, &pb);
        panelOk = (abs(pr - wantR) <= 8 && abs(pg - wantG) <= 8 && abs(pb - wantB) <= 8);
        if (!panelOk) {
            InvalidateRect(g_panel, nullptr, TRUE);
            UpdateWindow(g_panel);
        }
    }
    printf("  背板自证 rgb=(%d,%d,%d) %s\n", pr, pg, pb,
           panelOk ? "OK" : "!! 背板不可见，本次读数作废");

    // 阶段 A：不抢前台
    printf("\n阶段 A：topmost 可见，但不抢前台\n");
    SampleInterior("A 非前台");

    // 阶段 B：只在**窗口自己已经是前台**时再采一次。
    // 【为什么不抢前台】R21 / INPUT_GUARD 禁止自动化改变用户的前台窗口 —— 会抢走
    // 用户正在打的字。需要前台才能测的场景一律改成"没前台就跳过"，这里照办：
    // 探针窗口若自然处在最前就采，否则跳过并明说本阶段无效，绝不 AttachThreadInput
    // 去破前台锁。前台与否本来就不影响材质读数（本轮结论），跳过不损失判别力。
    printf("\n阶段 B：仅当窗口已经是前台时采样\n");
    {
        HWND fg = GetForegroundWindow();
        if (fg == g_main) {
            SampleInterior("B 前台");
        } else {
            printf("  跳过：前台是 0x%p（不是本窗口）⇒ 本阶段不采，只信阶段 A\n",
                   static_cast<void*>(fg));
        }
    }

    // 【口径对照】本窗口只刷纯黑：PrintWindow 若读到材质色 ⇒ PrintWindow 含材质；
    // 若读到 0,0,0 ⇒ PrintWindow 只是应用自己的位图，不能用它判材质。
    {
        RECT wr{};
        GetWindowRect(g_main, &wr);
        const int w = wr.right - wr.left, h = wr.bottom - wr.top;
        HDC sdc = GetDC(nullptr);
        HDC mdc = CreateCompatibleDC(sdc);
        HBITMAP bmp = CreateCompatibleBitmap(sdc, w, h);
        SelectObject(mdc, bmp);
        const BOOL ok = PrintWindow(g_main, mdc, 2);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        BYTE* buf = new BYTE[w * h * 4];
        GetDIBits(mdc, bmp, 0, h, buf, &bi, DIB_RGB_COLORS);
        const int px = w / 2, py = h / 2;
        const BYTE* p = buf + (py * w + px) * 4;
        printf("\n[口径对照] PrintWindow ok=%d 中心像素 = (%d,%d,%d)\n",
               ok, p[2], p[1], p[0]);
        printf("  ⇒ %s\n",
               (p[0] == 0 && p[1] == 0 && p[2] == 0)
                   ? "纯黑 = PrintWindow 不含材质，不能用它判材质"
                   : "非黑 = PrintWindow 含材质（应用自己画的是纯黑）");
        delete[] buf;
        DeleteObject(bmp);
        DeleteDC(mdc);
        ReleaseDC(nullptr, sdc);
    }

    DestroyWindow(g_main);
    DestroyWindow(g_panel);
    return 0;
}
