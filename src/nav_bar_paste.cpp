// 地址栏「粘贴并前往」：右键菜单项 + 中键点击共用同一条实现。
// （独立 TU：nav_bar_actions.cpp 已接近项目 500 行硬规则。）
//
// Explorer / Opus / TC 都把"剪贴板里的一条路径"当成地址栏的一等输入：
// 右键菜单有「粘贴并前往」，中键点地址栏直接执行。裸 Ctrl+V 只粘贴不导航
// （保留给用户继续编辑），差别就在最后有没有调 CommitEdit。
#include "nav_bar.h"

#include "clipboard.h"
#include "menu.h"

bool NavBar::PasteAndGo() {
    const std::wstring clip = GetClipboardText(hwnd_);
    if (clip.empty()) return false;
    if (!editing_) BeginEdit();
    if (!edit_) return false;
    SetWindowTextW(edit_, clip.c_str());
    // 与手动回车同一条链：环境变量 / 相对解析 / ParsingPath / 失败保留 /
    // 修饰分流（中键与右键项都是裸语义，走 Current）。
    CommitEdit();
    return true;
}

void NavBar::ShowEditContextMenu(HWND edit, POINT screen) {
    if (!theme_) return;
    ui::Menu menu;
    menu.Add(L"撤销", 1, ico::IconId::Undo)
        .Add(L"剪切", 2, ico::IconId::Edit)
        .Add(L"复制", 3, ico::IconId::Copy)
        .Add(L"粘贴", 4, ico::IconId::Edit)
        .Separator()
        .Add(L"粘贴并前往", 5, ico::IconId::Folder);

    // 与补全列表同一套焦点保护：模态弹层抢焦点时别让 EDIT 走 WM_KILLFOCUS
    // 提前收摊（选中项还没执行就没了）。
    const int pick = [&]() {
        completeListOpen_ = true;
        const int r = menu.Show(hwnd_, *theme_, screen);
        completeListOpen_ = false;
        return r;
    }();
    if (editing_ && edit_) SetFocus(edit_);

    switch (pick) {
    case 1: SendMessageW(edit, EM_UNDO, 0, 0); break;
    case 2: SendMessageW(edit, WM_CUT, 0, 0); break;
    case 3: SendMessageW(edit, WM_COPY, 0, 0); break;
    case 4: SendMessageW(edit, WM_PASTE, 0, 0); break;
    case 5: PasteAndGo(); break;
    default: break;
    }
}
