// 探针：验证 DWM 框延伸的**左侧延伸**（MARGINS.cxLeftWidth）是否可用，
// 以及子窗口刷黑是否能透出材质。
//
// 目的：导航树（SysTreeView32）要透出材质，必须有一条"左侧竖带"进延伸区，
// 且树自己刷黑。本探针构造最小场景验证：
//   顶层窗口：客户区 400x300
//     左子窗口 0..200（刷黑）—— 模拟导航树
//     右子窗口 200..400（刷白）—— 模拟文件列表区
//   MARGINS: cxLeftWidth=200, cyTopHeight=0, cyBottomHeight=0
// 预期：左侧 0..200 透出材质（深色下 32），右侧保持白。
//
// 用法：probe_left.exe <dark:0|1> <mica:0|1>
#include <windows.h>
#include <dwmapi.h>
#include <cstdio>

static const wchar_t* kClass = L"ExBarProbeLeftWnd";

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
        HBRUSH white = (HBRUSH)GetStockObject(WHITE_BRUSH);
        RECT left{0, 0, 200, rc.bottom};
        RECT right{200, 0, rc.right, rc.bottom};
        FillRect(dc, &left, black);
        FillRect(dc, &right, white);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_CREATE) {
        SetTimer(h, 1, 20000, nullptr);
        return 0;
    }
    if (m == WM_TIMER && w == 1) {
        // 【寿命改成 20 秒】原来 800ms 就退出，抓屏脚本还没抓到窗口就没了。
        KillTimer(h, 1);
        SetTimer(h, 1, 20000, nullptr);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    // 命令行：<exe> <dark:0|1> <mica:0|1>
    int dark = 0, mica = 0;
    if (swscanf_s(GetCommandLineW(), L"%*s %d %d", &dark, &mica) != 2) {
        printf("usage: probe_left.exe <dark 0|1> <mica 0|1>\n");
        return 2;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, kClass, L"probe", WS_OVERLAPPEDWINDOW, 40, 40, 420, 340,
                                nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, SW_SHOWNORMAL);

    BOOL on = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 20, &on, sizeof(on));
    int value = mica ? 2 : 1;  // 2=MAINWINDOW(mica), 1=NONE
    DwmSetWindowAttribute(hwnd, 38, &value, sizeof(value));

    MARGINS m{};
    m.cxLeftWidth = 200;
    m.cyTopHeight = 0;
    m.cyBottomHeight = 0;
    HRESULT hr = DwmExtendFrameIntoClientArea(hwnd, &m);

    printf("hr=0x%08x\n", (unsigned)hr);
    fflush(stdout);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
