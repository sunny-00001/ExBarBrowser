// 探针 2：弹层里的**子控件**是否参与"框延伸遮罩"，以及 WS_EX_COMPOSITED 的影响。
//
// 【背景】主窗口的导航树是 shell 的 NSTC（子窗口），实测能透出材质。
// 探针 1（probe_child.cpp）已证：popup + TRANSIENTWINDOW + 框延伸 + 纯黑遮罩，
//   **子 STATIC 覆盖段与父段读数完全相同**（84/211/32）⇒ 子控件参与遮罩。
// 那 "原生 LISTBOX 会挡住材质" 的担心就不成立 —— 但还有两个变量没验：
//   · 原生 LISTBOX（带主题的滚动条）是否同样参与；
//   · WS_EX_COMPOSITED（弹层实际用的样式）会不会改变合成方式。
//
// 用法：probe_child2.exe <dark 0|1> <backdrop 0-2> <child 0=static 1=listbox> <composited 0|1>
// 布局：客户区左 1/3 父窗口自绘（黑），右 2/3 子控件（黑）。两段读数比较。
#include <windows.h>
#include <dwmapi.h>
#include <cstdio>

static const wchar_t* kClass = L"ExBarProbeChild2Wnd";
static HBRUSH g_black = nullptr;
static int g_child = 0;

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
        FillRect(dc, &b, g_black);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(w);
        SetBkColor(dc, RGB(0, 0, 0));
        SetTextColor(dc, RGB(255, 255, 255));
        return reinterpret_cast<LRESULT>(g_black);
    }
    case WM_DRAWITEM: {
        auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        RECT rc = dis->rcItem;
        FillRect(dis->hDC, &rc, g_black);
        SetTextColor(dis->hDC, RGB(255, 255, 255));
        SetBkMode(dis->hDC, TRANSPARENT);
        const wchar_t* t = L"row";
        TextOutW(dis->hDC, rc.left + 4, rc.top + 4, t, 3);
        return TRUE;
    }
    case WM_ERASEBKGND:
        return 1;
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    int dark = 0, backdrop = 1, child = 0, composited = 0;
    if (swscanf_s(GetCommandLineW(), L"%*s %d %d %d %d", &dark, &backdrop, &child,
                  &composited) != 4) {
        printf("usage: probe_child2.exe <dark> <backdrop> <child 0|1> <composited 0|1>\n");
        return 2;
    }
    g_child = child;
    g_black = CreateSolidBrush(RGB(0, 0, 0));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    DWORD ex = 0;
    if (composited) ex |= WS_EX_COMPOSITED;
    HWND hwnd = CreateWindowExW(ex, kClass, L"probe", WS_POPUP, 40, 40, 420, 340, nullptr,
                                nullptr, wc.hInstance, nullptr);
    if (!hwnd) return 1;

    HWND ch = nullptr;
    if (child == 0) {
        ch = CreateWindowExW(0, L"STATIC", L"child", WS_CHILD | WS_VISIBLE, 140, 0, 280, 340,
                             hwnd, nullptr, wc.hInstance, nullptr);
    } else {
        ch = CreateWindowExW(0, L"LISTBOX", L"",
                             WS_CHILD | WS_VISIBLE | LBS_OWNERDRAWVARIABLE | LBS_NOTIFY |
                                 LBS_NOINTEGRALHEIGHT | WS_VSCROLL,
                             140, 0, 280, 340, hwnd, nullptr, wc.hInstance, nullptr);
        if (ch) {
            for (int i = 0; i < 20; ++i)
                SendMessageW(ch, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"x"));
            SendMessageW(ch, LB_SETITEMHEIGHT, 0, 24);
        }
    }
    if (!ch) return 1;

    ShowWindow(hwnd, SW_SHOWNORMAL);

    BOOL on = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 20, &on, sizeof(on));
    int value = 1;
    if (backdrop == 2) value = 3;
    else if (backdrop == 1) value = 2;
    DwmSetWindowAttribute(hwnd, 38, &value, sizeof(value));
    int got = -1;
    DwmGetWindowAttribute(hwnd, 38, &got, sizeof(got));

    MARGINS m{};
    m.cxLeftWidth = 420;
    m.cyTopHeight = 340;
    m.cyBottomHeight = 340;
    HRESULT hr = DwmExtendFrameIntoClientArea(hwnd, &m);

    printf("dark=%d backdrop=%d child=%d composited=%d gotBd=%d hrExt=0x%08x\n", dark,
           backdrop, child, composited, got, (unsigned)hr);
    fflush(stdout);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
