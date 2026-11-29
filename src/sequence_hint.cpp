#include "sequence_hint.h"

#include "platform_win.h"

#include "ui_draw.h"

namespace {

// 类名由 identity.h 统一给出（规则 B1）
using id::kSeqHintClass;

}  // namespace

void SequenceHint::Create(HWND owner, const Theme& theme) {
    win::RegisterClassOnce(kSeqHintClass, SequenceHint::WndProc);
    owner_ = owner;
    theme_ = &theme;
    hwnd_ = win::CreatePopup(kSeqHintClass, owner, this,
                             WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, WS_POPUP, 0, 0,
                             10, 10);
    if (!hwnd_) return;
}

void SequenceHint::ReloadTheme() {
    if (visible_) InvalidateRect(hwnd_, nullptr, TRUE);
}

void SequenceHint::Show(const std::wstring& prefix,
                        const std::vector<std::pair<std::wstring, std::wstring>>& items) {
    if (!hwnd_ || !owner_ || items.empty()) {
        Hide();
        return;
    }
    prefix_ = prefix;
    items_ = items;

    // 量字走唯一原语（ui::MeasureText 内部选字体并还原）
    HDC dc = GetDC(hwnd_);
    int maxW = 0;
    for (const auto& kv : items_) {
        std::wstring line = kv.first + L"   " + kv.second;
        maxW = std::max(maxW, ui::MeasureText(dc, theme_->font, line));
    }
    std::wstring head = prefix_.empty() ? std::wstring(L"序列") : prefix_;
    maxW = std::max(maxW, ui::MeasureText(dc, theme_->font, head) + theme_->S(60));
    ReleaseDC(hwnd_, dc);

    const int pad = theme_->S(10);
    const int rowH = theme_->S(22);
    width_ = maxW + pad * 2;
    height_ = pad * 2 + rowH * (static_cast<int>(items_.size()) + 1);

    RECT rc{};
    GetWindowRect(owner_, &rc);
    int x = rc.right - width_ - theme_->S(16);
    int y = rc.bottom - height_ - theme_->S(40);
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, width_, height_, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    // 气泡四角不能露出直角底色。
    ui::ApplyRoundRegion(hwnd_, width_, height_, theme_->radiusPopup());
    // 尺寸定下来后再设框延伸（GetClientRect 取的就是这版尺寸）。
    // 深色全客户区延伸 + 自绘底刷黑 = 真 DWM 材质；浅色不延伸。
    // 深色登记必须先于材质：DWM 依此决定材质深浅，漏登记会把弹层判成浅色窗。
    ApplyDarkTitleBar(hwnd_, theme_->dark);
    AllowDarkForWindow(hwnd_, theme_->dark);
    ApplyBackdrop(hwnd_, CurrentBackdropKind(), theme_->dark);
    visible_ = true;
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void SequenceHint::Hide() {
    if (!hwnd_) return;
    if (visible_) ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
}

LRESULT CALLBACK SequenceHint::WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* self = GetThis<SequenceHint>(h);
    if (!self) return DefWindowProcW(h, m, w, l);
    switch (m) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        self->Paint(h);
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

void SequenceHint::Paint(HWND h) {
    ui::PaintBuffered(h, SurfaceBackgroundFill(*theme_, theme_->listBg),
                      [&](HDC mem, const RECT& rc) {
        // 边框：整窗一圈 1px 圆角描边（开关关掉时半径归零自动退回直角框）。
        ui::FrameRoundColor(mem, RECT{0, 0, rc.right, rc.bottom},
                            theme_->radiusPopup(), theme_->editBorder);

        ui::ScopedFont font(mem, theme_->font);
        const int pad = theme_->S(10);
        const int rowH = theme_->S(22);
        int y = pad;

        // 前缀行：g
        RECT head{pad, y, rc.right - pad, y + rowH};
        ui::DrawTextRow(mem, nullptr, prefix_.empty() ? L"序列" : prefix_, head, theme_->accent,
                        DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        y += rowH;

        for (const auto& kv : items_) {
            RECT r{pad, y, rc.right - pad, y + rowH};
            RECT rt = r;
            rt.right = r.left + theme_->S(28);
            ui::DrawTextRow(mem, nullptr, kv.first, rt, theme_->text,
                            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            rt = r;
            rt.left = r.left + theme_->S(28);
            ui::DrawTextRow(mem, nullptr, kv.second, rt, theme_->sub,
                            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            y += rowH;
        }
    });
}
