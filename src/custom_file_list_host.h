// 自绘文件列表的**宿主集成**：OLE 拖入目标 + 目录变更监听线程。
//
// 【为什么单独成头】这两块不是"视图控件"的职责，而是"把控件接进宿主窗口"：
// 拖入是按**窗口**注册的 IDropTarget（落在自绘层上 shell 收不到），监听是另起
// 线程盯目录变化再投消息。它们只有自由函数与消息常量，一个类成员都不碰。
// 从 custom_file_list.h 拆出来时该文件正好顶到 500 行棘轮（一个文件只做一件事），
// 拆的是职责边界而不是行数——原来那份头同时讲"列/行/命中/选中"和"怎么接进宿主"。
#pragma once
#include "common.h"

#include <string>

// ---- 拖入（OLE IDropTarget）----
//
// 【为什么必须自己实现】自绘层是盖在 shell 视图上的最顶层子窗口，`IDropTarget`
// 是按窗口注册的 —— 拖放落在自绘层上时 shell 的 drop target 根本收不到。于是
// 「开自绘列表 ⇒ 文件区拖放整体失效」，这不是缺功能，是把已有能力弄坏了。
//
// 落点语义：光标压在文件夹行上 → 放进那个文件夹；否则放进当前目录。
// 实现在 custom_file_list_drop.cpp（数据解析复用 drop_paths.h 的唯一实现）。
class CustomFileListView;
bool CustomFileListAttachDrop(CustomFileListView* view);
void CustomFileListDetachDrop(HWND hwnd);

// ---- 目录变更监听（实现在 custom_file_list_watch.cpp）----
//
// 【为什么需要】本控件是快照式枚举，不像 shell 的 DefView 会自己吃 shell 通知
// 做增量更新。没有监听时，外部程序在本目录里新建/删除/改名之后列表要等到换目录
// 才更新 —— 表现为"文件已经在那儿了，列表里却没有"。
//
// 工作线程只投消息（不带参数）。消息号必须落在 WM_APP(0x8000)…0xBFFF 的**应用
// 私有区**（0xC000 以上是 RegisterWindowMessage 保留区；原先 +0x4C00 已越界）。
constexpr UINT kMsgCustomListDirChanged = WM_APP + 0x60;
// 属性位变了（云盘"释放空间/固定"只动属性位，名字/大小/写入时间都不变）。
// **不重枚举**：只作废探针缓存并重绘状态列（见 cloud_sync_probe.h）。
// 0x61 被 kMsgCustomListSizesUpdated 占了，0x62 被 kMsgCustomListLoadDone 占了。
constexpr UINT kMsgCustomListDirAttrs = WM_APP + 0x63;
bool CustomFileListWatchAttach(HWND hwnd);
// 换监听目录；空串 = 暂停（不可枚举的路径、或自绘列表被关掉）。
void CustomFileListWatchRetarget(HWND hwnd, const std::wstring& dir);
// 停线程并 join。**必须在 DestroyWindow 之前调**，否则句柄被复用会打到别的窗口上。
void CustomFileListWatchDetach(HWND hwnd);

// ---- 定时器 id（WndProc 用，custom_file_list.cpp 里 SetTimer 也用）----
//
// 【为什么放在这个头】WndProc 从 custom_file_list.cpp 拆到了
// custom_file_list_wndproc.cpp（守单文件 ≤500 行），而定时器 id 是"谁设的、谁收的"
// 之间的契约 —— 写在任一侧的 .cpp 里都会让另一侧够不着。与消息号同性质，放一起。
//
// 轮询 shell 视图路径：覆盖导航树、后退/前进、搜索、命令等**所有**导航来源，
// 不必在 app_nav.cpp 的每条路径上插一行（那些路径互相调用，漏一处就"地址栏变了
// 列表没变"）。120ms 与视图档位重套同一量级，肉眼看是即时的。
constexpr UINT_PTR kCflTimerPoll = 0x4C46;
constexpr int kCflTimerPollMs = 120;
// 目录变更的尾部防抖：解压/批量复制一次会连发几十条通知，每条都重枚举一遍
// 目录纯属白烧（大目录要几十毫秒）。用同一个定时器 id 反复 SetTimer 就是
// "重置计时"——停止写入 150ms 后才真正重枚举一次。
constexpr UINT_PTR kCflTimerDirDebounce = 0x4C47;
constexpr int kCflTimerDirDebounceMs = 150;
