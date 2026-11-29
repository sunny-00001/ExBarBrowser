// 外部拖放数据 → 路径列表：全项目唯一实现。
//
// 【为什么抽成独立组件】两条拖放通道（OLE IDataObject 与 WM_DROPFILES 的 HDROP）
// 都要把"系统给的数据"翻成我们能导航的路径。CIDA 的 aoffset 偏移语义、
// `::{GUID}` 命名空间项的解析名形态都是踩过坑的地方 —— 书签栏一份、标签栏再抄
// 一份，抄的那份迟早会在"父 PIDL 拼接"或"命名空间前缀"上分叉，表现为
// "拖某个虚拟项到标签栏没反应，拖到书签栏正常"。
//
// 边界：本文件只做数据解析，不碰窗口、不碰命令总线、不决定落点。
#pragma once
#include <windows.h>

#include <shobjidl.h>   // IDataObject

#include <string>
#include <vector>

// IDataObject → 路径列表（保持拖入顺序）。
//
// 首选 CFSTR_SHELLIDLIST（shell 拖放标准格式，含 CIDA PIDL 数组）；部分虚拟项
// 不从 IDataObject 给 IDList，回退 SHGetIDListFromObject。
// 文件系统项给盘符路径；虚拟项（此电脑/网络/回收站）与命名空间扩展给
// `::{GUID}` 形态的解析名 —— 导航与图标解析都认这个形态（见 pathutil::ToShellPath）。
std::vector<std::wstring> ExtractDroppedPaths(IDataObject* pdo);

// HDROP（WM_DROPFILES 的 wParam）→ 路径列表。**只有文件系统路径**：
// 虚拟项走不到这条通道，需要虚拟项支持时用 OLE 那条。
// 不在这里过滤文件/目录 —— 调用方语义不同（书签栏只要目录，标签栏两者都收）。
std::vector<std::wstring> PathsFromHDrop(HDROP drop);
