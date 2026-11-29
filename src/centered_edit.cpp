// centered_edit.cpp —— 共享 EDIT 组件的唯一实现（见 centered_edit.h 的机制说明）。
#include "centered_edit.h"

#include "platform_win.h"

namespace ui {
namespace edit {

HWND Create(HWND parent, const Theme& theme, DWORD extraStyle) {
    HWND h = CreateWindowExW(0, L"EDIT", L"",
                             WS_CHILD | ES_MULTILINE | ES_AUTOHSCROLL | ES_LEFT | extraStyle,
                             0, 0, 10, 10, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!h) return nullptr;
    SetFont(h, theme.font);
    return h;
}

void SetFont(HWND edit, HFONT font) {
    if (edit) SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
}

void ApplyTheme(HWND edit, bool dark) {
    if (edit) win::ThemeControl(edit, dark, L"CFD");
}

void Place(HWND edit, int x, int y, int w, int innerH, int lineH, int leftPad) {
    if (!edit) return;
    if (w < 0) w = 0;
    if (innerH < 0) innerH = 0;
    MoveWindow(edit, x, y, w, innerH, TRUE);
    SetTextRect(edit, w, innerH, lineH, leftPad);
}

void SetTextRect(HWND edit, int w, int innerH, int lineH, int leftPad) {
    if (!edit) return;
    const int topPad = (innerH - lineH) / 2;
    RECT rc{leftPad, topPad, w, topPad + lineH};
    SendMessageW(edit, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&rc));
}

}  // namespace edit
}  // namespace ui
