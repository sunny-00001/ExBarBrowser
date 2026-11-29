// 悬停预览浮层的窗口与绘制：纯展示、不抢焦点、不拦截鼠标（R21）。
//
// 目录枚举限 12 项且用 FindFirstFileW 同步走一次 —— 只在定时器到点后跑一次，
// 不在每帧消息里跑；网络慢盘最坏是这一次卡顿，不会持续拖住 UI。
#include "tab_hover_preview.h"

#include "identity.h"
#include "icon_resolve.h"
#include "nav_path.h"
#include "text_file.h"
#include "theme.h"   // SurfaceBackgroundFill：弹层底色判据（深色纯黑遮罩 / 浅色自绘材质）
#include "ui_draw.h"

#include <algorithm>
#include <vector>

namespace tab_hover {

namespace {

constexpr int kMaxItems = 12;
constexpr int kPadDp = 8;
constexpr int kTitleDp = 22;
constexpr int kRowDp = 22;
constexpr int kWidthDp = 260;

struct Item {
    std::wstring name;
    std::wstring full;
    bool isDir = false;
};

// 窗口自己的状态，存在 GWLP_USERDATA（不用文件级全局量 —— 无全局可变状态规则）。
struct State {
    const Theme* theme = nullptr;
    std::wstring path;
    std::vector<Item> items;
};

std::vector<Item> Enumerate(const std::wstring& path) {
    std::vector<Item> out;
    // 命名空间项（此电脑/网络…）没有普通文件枚举语义，不显示预览。
    if (path.empty() || nav::IsNamespace(path)) return out;

    // 判据要求 FindFirstFileW( 紧跟 tf::ToExtended(，所以 pattern 拼接放进 lambda。
    const auto pattern = [](const std::wstring& p) {
        if (p.empty()) return std::wstring();
        return p.back() == L'\\' ? p + L'*' : p + L"\\*";
    };

    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(tf::ToExtended(pattern(path)).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;

    std::vector<Item> dirs, files;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) continue;
        Item it;
        it.name = fd.cFileName;
        it.full = path + L"\\" + fd.cFileName;
        it.isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        (it.isDir ? dirs : files).push_back(std::move(it));
    } while (FindNextFileW(h, &fd) && dirs.size() + files.size() < kMaxItems * 2);
    FindClose(h);

    const auto byName = [](const Item& a, const Item& b) { return a.name < b.name; };
    std::sort(dirs.begin(), dirs.end(), byName);
    std::sort(files.begin(), files.end(), byName);
    // 文件夹排在文件前面：预览的用途是"这个目录长什么样"，先看结构。
    for (const auto& d : dirs) {
        out.push_back(d);
        if (out.size() >= kMaxItems) return out;
    }
    for (const auto& f : files) {
        out.push_back(f);
        if (out.size() >= kMaxItems) break;
    }
    return out;
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        auto* st = reinterpret_cast<State*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (!st || !st->theme) return DefWindowProcW(h, m, w, l);
        const Theme& th = *st->theme;
        RECT client{};
        GetClientRect(h, &client);
        ui::PaintBuffered(h, BarBackgroundFill(th), [&](HDC mem, const RECT& r) {
            ui::ScopedFont font(mem, th.font);
            const int pad = th.S(kPadDp);
            const int titleH = th.S(kTitleDp);
            const int rowH = th.S(kRowDp);
            const int iconPx = th.iconSmall();
            const int lineH = std::max(1, th.S(1));

            RECT tr{r.left + pad, r.top, r.right - pad, r.top + titleH};
            ui::DrawTextRow(mem, nullptr, st->path, tr, th.text,
                            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            RECT line{r.left, r.top + titleH, r.right, r.top + titleH + lineH};
            FillRect(mem, &line, th.brHover);

            int y = r.top + titleH + lineH;
            for (const auto& it : st->items) {
                HICON icon = ico::Cached(it.full, true);  // 进程级缓存，只读借用，不 Destroy
                if (icon) {
                    RECT ir{r.left + pad, y, r.left + pad + iconPx, y + rowH};
                    ui::DrawIconCentered(mem, icon, ir, iconPx);
                }
                RECT nr{r.left + pad + iconPx + th.S(6), y, r.right - pad, y + rowH};
                ui::DrawTextRow(mem, nullptr, it.name, nr, th.text,
                                DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                y += rowH;
            }
            if (st->items.empty()) {
                RECT er{r.left + pad, y, r.right - pad, y + rowH};
                ui::DrawTextRow(mem, nullptr, L"（空文件夹）", er, th.sub,
                                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            }
        });
        return 0;
    }
    if (m == WM_DESTROY) {
        auto* st = reinterpret_cast<State*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        delete st;
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

void EnsureClass() {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = id::kTabHoverPreviewClass;
    wc.hbrBackground = nullptr;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    registered = true;
}

}  // namespace

HoverPreview::~HoverPreview() { Hide(); }

void HoverPreview::Hide() {
    if (!hwnd_) return;
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
}

void HoverPreview::Show(HWND owner, const Theme& theme, const std::wstring& path, POINT anchor) {
    EnsureClass();

    auto* st = new State();
    st->theme = &theme;
    st->path = path;
    st->items = Enumerate(path);

    const int pad = theme.S(kPadDp);
    const int titleH = theme.S(kTitleDp);
    const int rowH = theme.S(kRowDp);
    const int rows = std::max(1, static_cast<int>(st->items.size()));
    const int w = theme.S(kWidthDp);
    const int h = titleH + std::max(1, theme.S(1)) + rows * rowH + pad;

    // 锚点下方；超出工作区则翻到上方。多显示器按锚点所在屏取工作区。
    HMONITOR mon = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    int x = anchor.x - w / 2;
    int y = anchor.y + theme.S(4);
    if (y + h > mi.rcWork.bottom) y = anchor.y - h - theme.S(4);
    x = std::max(static_cast<int>(mi.rcWork.left),
                 std::min(x, static_cast<int>(mi.rcWork.right - w)));
    y = std::max(static_cast<int>(mi.rcWork.top),
                 std::min(y, static_cast<int>(mi.rcWork.bottom - h)));

    if (hwnd_) {
        // 已开：先换 state 再重定位，避免旧内容闪一帧。
        auto* old = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd_, GWLP_USERDATA));
        SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        delete old;
        SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    hwnd_ = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
                            id::kTabHoverPreviewClass, L"", WS_POPUP,
                            x, y, w, h, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd_) {
        delete st;
        return;
    }
    SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
    // 弹层材质：档位直达（mica→MAINWINDOW(2) / acrylic→TRANSIENTWINDOW(3)，实测两档
    // 在 WS_POPUP 上均有效，见 common.h）。深色整客户区延伸 + 底色刷纯黑 = 透出真材质。
    {
        const bool popupDark = st->theme && st->theme->dark;
        // 深色登记必须先于材质：DWM 依此决定材质深浅，漏登记会把弹层判成浅色窗。
        ApplyDarkTitleBar(hwnd_, popupDark);
        AllowDarkForWindow(hwnd_, popupDark);
        ApplyBackdrop(hwnd_, CurrentBackdropKind(), popupDark);
    }
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
}

}  // namespace tab_hover
