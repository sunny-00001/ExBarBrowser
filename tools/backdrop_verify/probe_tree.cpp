// probe_tree.cpp —— 判定【SysTreeView32 把 BK 色设成 CLR_NONE 后是否真的不填底】。
//
// 【为什么必须验】导航树是 shell 的原生树控件，材质要透出来只有一条路：
// 树自己不填底，让父窗口画的材质位图透上来。TreeView 的 TVM_SETBKCOLOR 是否
// 支持 CLR_NONE 没有把握（ListView 的 LVM_SETBKCOLOR 文档明确支持，TreeView
// 没写）⇒ 用一个渐变父窗口 + 两棵树（CLR_NONE / 纯白对照）直接看像素。
//
// 【判据】父窗口画的是横向 RGB 渐变（左黑右白）：
//   · 树的底色跟着父窗口渐变走 ⇒ CLR_NONE 生效（不填底）
//   · 树的底色是单一颜色     ⇒ CLR_NONE 不生效（仍填底）
//
// 输出 BMP（top-down 32bpp）到 argv[1]，用 tools/bmp2png.py 转 PNG。
#include <windows.h>
#include <commctrl.h>
#include <cstdio>
#include <utility>

static HWND g_treeNone = nullptr;
static HWND g_treeWhite = nullptr;

static LRESULT CALLBACK ParentProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        // 横向渐变：x 从 0 到 w，颜色从 (20,20,20) 到 (240,240,240)
        for (int x = 0; x < rc.right; ++x) {
            const int v = 20 + (220 * x) / (rc.right > 1 ? rc.right - 1 : 1);
            HBRUSH br = CreateSolidBrush(RGB(v, v, v));
            RECT col{x, 0, x + 1, rc.bottom};
            FillRect(dc, &col, br);
            DeleteObject(br);
        }
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void FillTree(HWND tv) {
    TVINSERTSTRUCTW is{};
    is.hParent = TVI_ROOT;
    is.hInsertAfter = TVI_LAST;
    is.item.mask = TVIF_TEXT;
    const wchar_t* names[] = {L"快速访问", L"此电脑", L"网络"};
    for (int i = 0; i < 3; ++i) {
        is.item.pszText = const_cast<wchar_t*>(names[i]);
        TreeView_InsertItem(tv, &is);
    }
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR cmd, int) {
    SetProcessDPIAware();
    InitCommonControls();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = ParentProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"ExBarProbeTree";
    wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"treeprobe", WS_OVERLAPPEDWINDOW,
                                200, 200, 520, 260, nullptr, nullptr, hInst, nullptr);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);

    g_treeNone = CreateWindowExW(0, WC_TREEVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_BORDER,
                                 10, 10, 230, 180, hwnd, nullptr, hInst, nullptr);
    g_treeWhite = CreateWindowExW(0, WC_TREEVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_BORDER,
                                  260, 10, 230, 180, hwnd, nullptr, hInst, nullptr);
    FillTree(g_treeNone);
    FillTree(g_treeWhite);
    // 左边：CLR_NONE（期望不填底）；右边：纯白（对照）
    SendMessageW(g_treeNone, TVM_SETBKCOLOR, 0, static_cast<LPARAM>(CLR_NONE));
    SendMessageW(g_treeWhite, TVM_SETBKCOLOR, 0, static_cast<LPARAM>(RGB(255, 255, 255)));
    InvalidateRect(g_treeNone, nullptr, TRUE);
    InvalidateRect(g_treeWhite, nullptr, TRUE);
    UpdateWindow(hwnd);

    // 【必须用真实屏幕像素】PrintWindow 对 WC_TREEVIEW 子窗口不渲染内容
    // （实测两棵树都读到父窗口渐变色），分不出"填底"与"不填底"。
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    Sleep(800);
    RECT wr;
    GetWindowRect(hwnd, &wr);
    const int w = wr.right - wr.left, h = wr.bottom - wr.top;
    // 遮挡校验：采样点必须命中本进程窗口
    DWORD pid = GetCurrentProcessId();
    auto occluded = [&](int sx, int sy) {
        POINT pt{sx, sy};
        HWND hit = WindowFromPoint(pt);
        DWORD hp = 0;
        if (hit) GetWindowThreadProcessId(hit, &hp);
        return hp != pid;
    };
    HDC sdc = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(sdc);
    HBITMAP bmp = CreateCompatibleBitmap(sdc, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    BOOL ok = BitBlt(mem, 0, 0, w, h, sdc, wr.left, wr.top, SRCCOPY);

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    const int bytes = w * h * 4;
    BYTE* buf = static_cast<BYTE*>(HeapAlloc(GetProcessHeap(), 0, bytes));
    GetDIBits(mem, bmp, 0, h, buf, &bi, DIB_RGB_COLORS);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, sdc);

    const wchar_t* path = (cmd && cmd[0]) ? cmd : L"probe_tree.bmp";
    FILE* f = _wfopen(path, L"wb");
    if (f) {
        BITMAPFILEHEADER fh{};
        BITMAPINFOHEADER ih{};
        ih.biSize = sizeof(ih);
        ih.biWidth = w;
        ih.biHeight = -h;
        ih.biPlanes = 1;
        ih.biBitCount = 32;
        fh.bfType = 0x4D42;
        fh.bfOffBits = sizeof(fh) + sizeof(ih);
        fh.bfSize = fh.bfOffBits + bytes;
        fwrite(&fh, sizeof(fh), 1, f);
        fwrite(&ih, sizeof(ih), 1, f);
        fwrite(buf, bytes, 1, f);
        fclose(f);
    }
    // 顺带打一行读数：两棵树的左上内侧像素（客户区坐标 → 全窗坐标 + 边框）
    auto at = [&](int x, int y) {
        const int o = (y * w + x) * 4;
        return std::make_pair(buf[o + 2], buf[o + 1]);
    };
    // 树客户区左上角约在窗口 (10+1,10+1)+标题栏(约31)
    printf("screen bitblt ok=%d size=%dx%d\n", ok, w, h);
    struct { const char* tag; int x; } pts[] = {
        {"treeNone ", 40}, {"treeNone ", 200}, {"parent   ", 250}, {"treeWhite", 300}};
    for (auto& p : pts) {
        const int cx = p.x, cy = 70;   // 窗口客户区坐标
        const bool occ = occluded(wr.left + cx, wr.top + cy);
        auto c = at(cx, cy);
        printf("  %s x=%3d rgb=%3d,%3d %s\n", p.tag, cx, c.first, c.second,
               occ ? "<<OCCLUDED>>" : "");
    }
    fflush(stdout);
    HeapFree(GetProcessHeap(), 0, buf);
    return 0;
}
