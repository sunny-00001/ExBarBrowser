// Windows 11 宿主背景材质（Mica/Acrylic）的 DirectComposition 宿主。
//
// 【为什么需要它】DWMWA_SYSTEMBACKDROP_TYPE（见 common.h 的 ApplyBackdrop）只把材质
// 画在**非客户区背后**（微软文档原文 "behind the non-client area"），客户区拿不到。
// 要让客户区自绘栏也透出材质，必须用 C++/WinRT Composition 的
// Compositor.CreateHostBackdropBrush() + DesktopWindowTarget 挂到窗口视觉树。
//
// 【设计】PIMPL：本头**不**包含任何 WinRT 头（那些头很重、且带 WinRT 异常/宏），
// 只有 host_backdrop.cpp 包含。这样其它 TU 只看到一个不透明句柄，编译快、无污染。
//
// 【层次】给宿主 HWND 挂一个 isTopmost=false 的 target，root 是铺满客户区的
// SpriteVisual(brush)。子窗口（自绘栏）只要 WM_ERASEBKGND 返回 1 且 WM_PAINT
// 不填不透明底，就能透出这个材质层。
//
// 【降级】任何一步失败（Win10 / 高对比度 / COM 初始化失败）都静默不挂，
// 调用方继续用不透明主题色，不影响功能。
#pragma once
#include "common.h"

class HostBackdrop {
public:
    HostBackdrop();
    ~HostBackdrop();
    HostBackdrop(const HostBackdrop&) = delete;
    HostBackdrop& operator=(const HostBackdrop&) = delete;

    // 初始化线程级 DispatcherQueue（Compositor 的前置条件，进程启动调用一次）。
    static bool InitThread();

    // 把材质挂到指定窗口；成功 true。可反复调用（换档位/重建时重挂）。
    bool Attach(HWND hwnd, BackdropKind kind);

    // 同步视觉层尺寸（WM_SIZE / DPI 变化）。
    void SetSize(int w, int h);

    // 卸载视觉层（窗口销毁 / 档位切 off）。
    void Detach();

    bool Attached() const;

    // 【进程级】当前是否有宿主材质挂着。
    //
    // 【为什么是静态的】自绘栏位要决定"填不透明底"还是"完全不填底让材质透出"，
    // 这个判据必须在**每个栏位**里可用（五个 TU 都调 BarBackgroundFill），
    // 而 HostBackdrop 实例挂在 App 上 —— 栏位拿不到 App。
    // 用进程级状态而不是"每个栏位自己判断"，是为了让判据只有一处。
    //
    // 【为什么不能靠"档位非 off"来判】材质挂载是会失败的（Win10 / COM 失败 /
    // DispatcherQueue 拿不到），那时若不填底，栏位会变成**黑洞** ——
    // 比"没有材质"更糟。判据必须是"真的挂上了"。
    static bool Active();

private:
    struct Impl;
    Impl* impl_;
};
