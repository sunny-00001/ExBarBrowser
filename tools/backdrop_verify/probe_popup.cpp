// 探针：验证「弹层（WS_POPUP）能否透出**真** DWM 材质」+「浅色主题下
// 框延伸遮罩除了纯黑还有没有别的可行值」。
//
// 【为什么要有这个探针】主窗口已实测：深色下框延伸 + 纯黑遮罩能透出真材质；
// 浅色下动态范围只有 12 级 ⇒ 深色文字被洗没，所以浅色改走**自绘材质**
// （backdrop_paint.cpp）。但自绘材质只是「壁纸缩略 + 锚色」的**近似**，
// 与真 DWM 材质观感有差。而弹层（右键菜单/下拉/快捷键管理器/设置对话框）
// 还没适配。
//
// 【三个待验命题】
//   命题 A：WS_POPUP 窗口用 DWMSBT_TRANSIENTWINDOW(3) + 框延伸 + 纯黑遮罩，
//           客户区能不能透出真 Acrylic？（主窗口的结论是「GDI 子窗口像素不透明
//           会盖住 DC visual」，但那是**子窗口**；popup 自己就是顶层窗口，
//           它的客户区就是「延伸区」，可能不一样。）
//   命题 B：浅色下把遮罩刷成**中灰**（而不是纯黑）能否保住文字对比度？
//           公式 result = 材质 + 内容*(255-材质)/255：
//             材质 243、内容 0   → 243（完全透出）
//             材质 243、内容 255 → 255（完全不透明）
//             材质 243、内容 128 → 243 + 128*12/255 ≈ 249
//           即浅色下内容越黑透出越多，但深色文字(≈32)被映射到 243+32*12/255≈244.5
//           ⇒ 与底(≈255)无差别。命题 B 要验的是：**浅色下延伸区能不能既透出
//           材质、又保住深色文字**（用「浅底 + 深字」以外的组合）。
//   命题 C：popup 上 DwmSetWindowAttribute(DWMWA_SYSTEMBACKDROP_TYPE) 是否
//           被接受（不返回 E_INVALIDARG）——「TRANSIENTWINDOW 只对 WS_POPUP 有效」
//           这条约束要实测确认。
//
// 用法：probe_popup.exe <mode> <dark 0|1> <backdrop 0=none 1=mica 2=acrylic>
//   mode: 0=popup(WS_POPUP) 1=overlapped(WS_OVERLAPPEDWINDOW)
//         2=popup + 强制 TRANSIENTWINDOW(3)
//         3=popup + 不刷底(WM_ERASEBKGND return 1)
//   无论 mode 是什么，backdrop=2(acrylic) 都用 DWMSBT_TRANSIENTWINDOW(3)；
//   backdrop=1(mica) 用 DWMSBT_MAINWINDOW(2)（mode=2 时强制改 3）。
#include <windows.h>
#include <dwmapi.h>
#include <cstdio>

static const wchar_t* kClass = L"ExBarProbePopupWnd";
static int g_mode = 0;

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        if (g_mode == 3) {
            // 不刷底：让客户区保持「未绘制」，看材质能不能自己透出来
        } else {
            // 左边 1/3 刷纯黑（模拟遮罩），中间刷中灰，右边刷白 —— 三种底色
            // 一次抓屏就能读出各自的映射结果。
            HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
            HBRUSH gray = (HBRUSH)GetStockObject(GRAY_BRUSH);
            HBRUSH white = (HBRUSH)GetStockObject(WHITE_BRUSH);
            const int w3 = rc.right / 3;
            RECT a{0, 0, w3, rc.bottom};
            RECT b{w3, 0, 2 * w3, rc.bottom};
            RECT c{2 * w3, 0, rc.right, rc.bottom};
            FillRect(dc, &a, black);
            FillRect(dc, &b, gray);
            FillRect(dc, &c, white);
        }
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND) {
        if (g_mode == 3) return 1;  // 不擦底
        return 0;
    }
    if (m == WM_CREATE) {
        SetTimer(h, 1, 30000, nullptr);
        return 0;
    }
    if (m == WM_TIMER && w == 1) {
        KillTimer(h, 1);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    int dark = 0, backdrop = 1;
    if (swscanf_s(GetCommandLineW(), L"%*s %d %d %d", &g_mode, &dark, &backdrop) != 3) {
        printf("usage: probe_popup.exe <mode 0-3> <dark 0|1> <backdrop 0-2>\n");
        return 2;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    DWORD style = (g_mode == 1) ? WS_OVERLAPPEDWINDOW : WS_POPUP;
    HWND hwnd = CreateWindowExW(0, kClass, L"probe", style, 40, 40, 420, 340, nullptr,
                                nullptr, wc.hInstance, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, SW_SHOWNORMAL);

    BOOL on = dark ? TRUE : FALSE;
    HRESULT hrDark = DwmSetWindowAttribute(hwnd, 20, &on, sizeof(on));

    // DWMWA_SYSTEMBACKDROP_TYPE = 38
    int value = 1;  // 1 = NONE
    if (backdrop == 2) value = 3;              // TRANSIENTWINDOW = acrylic
    else if (backdrop == 1) value = 2;         // MAINWINDOW = mica
    if (g_mode == 2) value = 3;               // 强制 TRANSIENTWINDOW
    HRESULT hrBd = DwmSetWindowAttribute(hwnd, 38, &value, sizeof(value));

    // 回读，确认属性真的生效
    int got = -1;
    DwmGetWindowAttribute(hwnd, 38, &got, sizeof(got));

    // 框延伸：整个客户区都延伸进去（popup 没有栏位几何，直接全铺）
    MARGINS m{};
    m.cxLeftWidth = 420;
    m.cyTopHeight = 340;
    m.cyBottomHeight = 340;
    HRESULT hr = DwmExtendFrameIntoClientArea(hwnd, &m);

    printf("mode=%d dark=%d backdrop=%d setBd=0x%08x gotBd=%d hrDark=0x%08x hrExt=0x%08x\n",
           g_mode, dark, backdrop, (unsigned)hrBd, got, (unsigned)hrDark, (unsigned)hr);
    fflush(stdout);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
