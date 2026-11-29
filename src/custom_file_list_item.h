// 自绘文件列表：把一个"裸元数据项"装饰成可绘制/可排序的 Item。
//
// 【为什么单独一份】"Item 怎么从 FindNextFileW 的结果变成能画的东西"这件事
// 有两个消费者：主列表（custom_file_list_load.cpp 的 OnLoadDone）与行内展开树
// （custom_file_list_tree.cpp 的子目录枚举）。两边各写一遍的后果不是"重复
// 二十行"，而是**两套口径**：日期时区、类型名缓存分代、云状态判据任何一处
// 改错，就会出现"主列表显示 8 小时前、展开的子项显示 16 小时前"这种没人查得
// 出来的错。
//
// 【线程契约】**只许 UI 线程调**：内部走 ftype::Resolve（缓存有线程契约）与
// shell 属性读取。worker 线程只枚举，不装饰 —— 与 custom_file_list_load.cpp
// 文件头写的是同一条。
//
// 【前置条件】调用前必须已经填好 rawName / name / path / isFolder / modified /
// sizeValue；本函数只补 type / name / dateText / sizeText / sizeState /
// cloudState 这六样。
#pragma once
#include "custom_file_list.h"

namespace customlist {

// attrs = FindNextFileW 给的原始属性位；showExtensions = shell 的"隐藏已知扩展名"
// 开关（显示名的算法按它分代缓存，见 file_type_cache.h）。
void DecorateItem(CustomFileListView::Item& it, DWORD attrs, bool showExtensions);

}  // namespace customlist
