// 标签栏的 OLE 拖放目标：把外部拖入的文件夹（含命名空间项）各开一个新标签。
//
// 【为什么需要两条通道】与书签栏同一个理由（见 bookmark_drop.h）：
// WM_DROPFILES 只带 CF_HDROP 且只有文件系统路径；虚拟项（此电脑/网络/回收站）
// 必须走 OLE IDropTarget + CFSTR_SHELLIDLIST。两条通道的落点语义在这里统一：
// **拖到标签栏任意位置 = 新标签**（不像书签栏那样区分"插到第几位/放进哪个分类"，
// 标签栏没有"容器"这一层）。
#pragma once
#include <windows.h>

class TabStrip;

// 在标签栏窗口注册 OLE drop target（OleInitialize 已在 main 完成）。
void TabDropAttach(HWND strip, TabStrip* owner);
// 注销并释放（窗口销毁前调用；幂等）。
void TabDropDetach(HWND strip);
