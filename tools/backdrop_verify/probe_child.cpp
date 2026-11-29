// 探针 2：弹层里的**子控件**是否参与"框延伸遮罩"。
//
// 【为什么必须先问这个】主窗口的导航树是 shell 的 NSTC（子窗口），实测能透出
// 材质（深色 32 / 浅色 243）。弹层的列表是**原生 LISTBOX** 子控件：
//   · 若子控件像素**不参与**遮罩 ⇒ LISTBOX 满铺会把材质全挡住 ⇒ 弹层永远
//     不可能露材质（除非去掉 LISTBOX 改自绘列表）。
//   · 若参与 ⇒ 只要把 LISTBOX 背景刷成"遮罩色"，材质就能从列表区透出来。
//
// 用法：probe_child.exe <dark 0|1> <backdrop 0=none 1=mica 2=acrylic>
// 布局：客户区左 1/3 = 父窗口自绘（纯黑遮罩），右 2/3 = 一个子 STATIC，
//       子 STATIC 用 WM_CTLCOLORSTATIC 返回黑色刷子 ⇒ 两段都是"黑"。
//       两段读数相同 ⇒ 子控件参与遮罩；子段读到 0 而父段读到材质色 ⇒ 不参与。
#include <windows.h>
#include <dwmapi.h>
#include <cstdio>

static const wchar_t* kClass = L"ExBarProbeChildWnd";
static HBRUSH g_black = nullptr;

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        const int w3 = rc.right / 3;
        RECT a{0, 0, w3, rc.bottom};
        RECT b{w3, 0, rc.right, rc.bottom};
        FillRect(dc, &a, g_black);
        FillRect(dc, &b, g_black);   // 子 STATIC 覆盖的父窗口区域
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(w);
        SetBkMode(dc, TRANSPARENT);
        return reinterpret_cast<LRESULT>(g_black);
    }
    case WM_ERASEBKGND:
        return 1;
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    int dark = 0, backdrop = 1;
    if (swscanf_s(GetCommandLineW(), L"%*s %d %d", &dark, &backdrop) != 2) {
        printf("usage: probe_child.exe <dark 0|1> <backdrop 0-2>\n");
        return 2;
    }
    g_black = CreateSolidBrush(RGB(0, 0, 0));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, kClass, L"probe", WS_POPUP, 40, 40, 420, 340, nullptr,
                                nullptr, wc.hInstance, nullptr);
    if (!hwnd) return 1;

    // 子 STATIC：覆盖右 2/3 客户区
    HWND child = CreateWindowExW(0, L"STATIC", L"child", WS_CHILD | WS_VISIBLE, 140, 0, 280, 340,
                                 hwnd, nullptr, wc.hInstance, nullptr);
    if (!child) return 1;

    ShowWindow(hwnd, SW_SHOWNORMAL);

    BOOL on = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 20, &on, sizeof(on));
    int value = 1;
    if (backdrop == 2) value = 3;   // TRANSIENTWINDOW
    else if (backdrop == 1) value = 2;  // MAINWINDOW
    DwmSetWindowAttribute(hwnd, 38, &value, sizeof(value));
    int got = -1;
    DwmGetWindowAttribute(hwnd, 38, &got, sizeof(got));

    MARGINS m{};
    m.cxLeftWidth = 420;
    m.cyTopHeight = 340;
    m.cyBottomHeight = 340;
    HRESULT hr = DwmExtendFrameIntoClientArea(hwnd, &m);

    printf("dark=%d backdrop=%d gotBd=%d hrExt=0x%08x child=%p\n", dark, backdrop, got,
           (unsigned)hr, child);
    fflush(stdout);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
