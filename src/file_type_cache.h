// 文件类型名 / 显示名：按扩展名缓存（自绘列表枚举用）
//
// 【为什么需要】LoadItems 对每一项调一次 SHGetFileInfoW(SHGFI_TYPENAME |
// SHGFI_DISPLAYNAME)。一次调用要查注册表关联、算显示名，而**结果只取决于扩展名**
// —— 一个目录通常只有十几种扩展名，于是绝大多数调用都在算同一个答案。大目录
// （数千项）里这就是枚举的主要开销。
//
// 【为什么显示名不能一律"去掉最后一个扩展名"】只有 shell 认得的类型才剥扩展名
// （关掉「隐藏已知文件类型的扩展名」时 readme.txt 显示成 readme，但 .gitignore
// 原样显示）。"认不认得"由注册表关联决定，本模块**不复刻这条规则**，而是拿第一次
// 见到该扩展名时 shell 的真实输出反推：
//     display == rawName                     ⇒ 该扩展名不剥
//     display == rawName 去掉最后一段扩展名   ⇒ 该扩展名剥
//     两者都不是                              ⇒ 不可派生（kStripUnknown），此后该扩展名
//                                               逐项回落到 shell 调用（正确性优先）
// 这样"猜"这个动作被限制在"用 shell 自己的答案反推"，任何反推不了的形状都自动
// 退回慢路径，不会静默画错名字。
//
// 【键为什么带 showExtensions】开关一翻，同一扩展名的剥/不剥就反了。键里带上它
// 就等于自动分代，不需要任何失效逻辑（旧代条目留着也不会被命中）。
//
// 【线程】只允许 UI 线程调用 —— LoadItems 的全部调用点都是消息/拖放处理。
#pragma once
#include <cstddef>
#include <string>

namespace ftype {

struct Info {
    std::wstring type;  // 类型名（"文本文档" / "文件夹"…）；shell 取不到时给中文兜底
    std::wstring name;  // 显示名（受「隐藏已知文件类型的扩展名」影响）
};

// path 只用于 shell 调用，必须传裸路径：SHGetFileInfoW 不认 `\\?\` 前缀，套
// tf::ToExtended 会让类型名/显示名**全部**取不到（见 file_type_cache.cpp 实测注释）。
// 深路径(>MAX_PATH) 裸路径下 shell **不报错但返回垃圾值**（显示名「此电脑」、
// 类型名「系统文件夹」），PIDL 路线实测 E_INVALIDARG ⇒ 那条分支改为**只按扩展名
// 问**（合成短名 + SHGFI_USEFILEATTRIBUTES），见 .cpp 的 ProbeByExt。
// rawName 是裸文件名。out->type / out->name 一律被写满，调用方不必预置。
void Resolve(const std::wstring& path, const std::wstring& rawName, bool isFolder,
             bool showExtensions, Info* out);

// 仅供诊断：清空缓存，返回被清掉的条目数。正常流程不需要调。
std::size_t ClearCache();

}  // namespace ftype
