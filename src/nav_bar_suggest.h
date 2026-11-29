// 地址栏的非模态建议列表。
//
// 【为什么不用 ui::Menu / ShowPopupList】它们是模态的：SetForegroundWindow +
// SetFocus(list) + 自己的消息循环。输入时每敲一个字符都弹一次，会抢走 EDIT
// 焦点并把后续按键吞进 type-ahead —— 用户看到"列表在跳、输入框不动"。
// Explorer / Opus 的建议列表是**非模态**的：编辑框始终是焦点，列表只显示候选，
// ↓↑ 在编辑框里移动选中行，Enter 提交，Esc 收起，点击列表项直接跳转。
//
// 【为什么不用 SHAutoComplete】系统补全列表无法控制宽度（不跟地址栏等宽）、
// 配色（不跟随深浅主题）、图标（没有项目统一的 shell 图标）。用户实测输入
// "\" 弹出的正是这个系统列表，三条外观问题都出在它身上。
//
// 【绘制复用】行绘制直接调 popup_list_draw.cpp 的 PopupDrawItem —— 与所有自绘
// 菜单同一套主题色、图标槽、勾选列、chevron，不在这里复制第二份绘制逻辑。
#pragma once
#include "common.h"
#include "popup_list.h"
#include "theme.h"

class NavSuggest {
public:
    using PickFn = std::function<void(const std::wstring& path)>;

    // 更新列表。rows 为空 → 自动收起（无候选时不弹空列表，点了没反应比没有更糟）。
    // owner 是 NavBar 窗口；anchor 是列表左上角（屏幕坐标）；widthPx 与地址框等宽。
    // onPick 在用户选中一行时回调（列表先关闭，再回调）。
    static void Show(HWND owner, const Theme& theme, POINT anchor, int widthPx,
                     const std::vector<PopupRow>& rows, PickFn onPick);
    static void Hide();
    static bool IsOpen();

    // 键盘导航（由 NavBar::EditProc 转发，EDIT 始终持有焦点）。
    // 返回 true = 该键已被列表消费，调用方不要再处理。
    static bool OnKeyDown(WPARAM w);

    // 命中行号（屏幕坐标；不在列表内返回 -1）。鼠标点击由列表窗口自己处理，
    // 这里只给 NavBar 判断"点击是否落在建议列表上"用（防止点列表顺带导航）。
    static int RowAt(POINT screen);
};
