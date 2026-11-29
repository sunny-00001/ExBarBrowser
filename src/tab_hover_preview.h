// 标签悬停预览浮层：鼠标停在标签上，显示该标签目录的内容（小图标 + 名称）。
//
// 【为什么是独立窗口】标签栏只有 26dp 高，画不下预览；主窗口的绘制层也不该
// 被一个纯读操作的浮层污染。
//
// 【R21 硬约束】浮层必须 WS_EX_NOACTIVATE（不抢焦点）+ WS_EX_TRANSPARENT
// （鼠标穿透）—— 它是纯展示，用户正在打的字不能被它打断，点击要落到下层控件。
#pragma once
#include <windows.h>

#include <string>

#include "theme.h"

namespace tab_hover {

class HoverPreview {
public:
    HoverPreview() = default;
    HoverPreview(const HoverPreview&) = delete;
    HoverPreview& operator=(const HoverPreview&) = delete;
    ~HoverPreview();

    // 在 anchor（屏幕坐标）下方显示 path 的内容预览。owner 只用于坐标换算与
    // Z 序，绝不取焦点。重复调用会更新内容并重定位，不会叠出第二个窗口。
    void Show(HWND owner, const Theme& theme, const std::wstring& path, POINT anchor);
    void Hide();
    bool IsVisible() const { return hwnd_ != nullptr; }

private:
    HWND hwnd_ = nullptr;
};

}  // namespace tab_hover
