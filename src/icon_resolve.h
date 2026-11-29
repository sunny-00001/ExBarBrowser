// 统一图标识别（对齐 Exbar.cpp 的 GetPathIcon，唯一入口）
//
// 此前地址栏/书签栏/标签栏各自裸调 SHGetFileInfoW(path)，对特殊命名空间
// （此电脑、回收站、侧边栏、云存储/NSE 扩展）拿不到准确图标，只会退成通用
// 文件夹图标。本模块把 exbar.cpp 那套分层解析搬过来，所有 UI 图标都走这里：
//   1. 友好显示名（"此电脑"、"网络"…）→ 桌面命名空间映射回 "::{GUID}" 解析串
//   2. 虚拟命名空间 "::{GUID}[\子项]" → SHParseDisplayName 转 PIDL 取真实图标
//      （子项直接给系统文件夹图标，避开串解析不稳）
//   3. 真实文件系统路径 → 先 PIDL 解析（让云盘等 NSE 扩展返回真实图标），
//      再退 SHGetFileInfoW
//   4. 兜底：CLSID 注册表 DefaultIcon → 系统 stock 文件夹图标
//
// 返回的 HICON 归调用方 DestroyIcon（缓存由调用方按路径管理）。
//
// 菜单/弹层不要各自 Resolve + Destroy：那会让同一路径在不同菜单里反复创建句柄，
// 而且一漏 Destroy 就是常驻 GDI 泄漏。菜单栏统一走 Cached —— 进程内按
// (路径, 尺寸) 共享，句柄由本模块持有到进程结束，调用方只读借用。

#pragma once
#include "common.h"

namespace ico {

// 展开字符串里的 %VAR%（整串或嵌在路径中间，如 C:\Users\%USERNAME%\x）。
// 唯一实现原本锁在 icon_resolve.cpp 的匿名 namespace 里，只服务于间接字符串；
// 地址栏的 %TEMP% 输入需要同一份语义，故提升到这里共用 —— 别再抄第二份。
// 失败（未定义变量 / 数为 0）时原样返回，让调用方的错误路径照常生效。
inline std::wstring ExpandEnvironment(const std::wstring& s) {
    const UINT n = ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
    if (!n) return s;
    std::wstring out(n, L'\0');
    const UINT written = ExpandEnvironmentStringsW(s.c_str(), &out[0], n);
    if (!written || written > n) return s;
    out.resize(written - 1);
    return out;
}

// path 可以是：文件系统路径 / "::{GUID}[\子项]" / 友好显示名。
// small=true 取 16px 槽，false 取 32px 槽。
// overlayIndex 非空时写入 shell 覆盖图标索引（0 = 无覆盖）—— 与基图标同一次
// SHGetFileInfo 拿到，不额外查一遍。实测本机 16 项：加 SHGFI_OVERLAYINDEX 只多
// 0.37 ms/项（1.06 → 1.43），而单独再查一遍是 1.4 ms/项。
HICON Resolve(const std::wstring& path, bool small);
HICON ResolveEx(const std::wstring& path, bool small, int* overlayIndex);
HICON Cached(const std::wstring& path, bool small);
HICON CachedEx(const std::wstring& path, bool small, int* overlayIndex);
void ClearCache();

// ---- 按目标像素取**真实尺寸**图标位图（大图标/超大图标档）----
//
// 【为什么需要它】Cached/CachedEx 背后是 SHGetFileInfo(SHGFI_ICON)，系统只给
// 16/32 两档；而 ui_draw 的规则是"槽是上限、不放大"。于是 96/256 的格子画的
// 还是 32px 图标 —— "大图标"与"中图标"除了格子大小完全一样，用户看到的就是
// "切档没反应"。这里走 IShellItemImageFactory::GetImage(SIIGBF_ICONONLY)，
// 按请求尺寸返回 32bpp 带 alpha 的位图（实测 16/32/48/96/256 都能精确拿到，
// 0~31ms/项）。ICONONLY 明确排除缩略图提取，所以不会在大目录里触发解码风暴。
//
// 【借用契约】返回的 HBITMAP 归本模块持有，调用方**只许在本次绘制内使用**：
// 不得 DeleteObject，不得跨帧保存。与 Cached 的"只借不销毁、永不淘汰"不同，
// 这里的缓存**有上限且会淘汰**（256px 一枚就是 256KB，几万项会吃掉几个 GB）。
// 正因为借用期只有一次绘制，淘汰时 DeleteObject 才是安全的。
//
// overlayIndex 非空时写入 shell 覆盖图标索引（0 = 无覆盖），与位图同一次查询
// 拿到，调用方不必再为徽标单独走一遍 CachedEx。
// 取不到（路径不存在 / 不是 shell 项 / 内存不足）返回 nullptr，调用方退回
// CachedEx 的 32px HICON —— 大图标档因此是"增强"，不是"必需"。
HBITMAP Sized(const std::wstring& path, int px, int* outW, int* outH, int* overlayIndex);
// 换目录 / 换档位时清空（自绘列表是唯一消费者，它知道什么时候这批位图再也用不到）。
void TrimSizedCache();

// ---- 分帧取图（绘制热路径）----
//
// 【为什么必须分帧】实测 96px/256px 各 4.4~4.8ms/项（120 项 531ms），一屏 30 项
// 就是 130ms 一次绘制 —— 滚动时每次新行露出都要停这么久，用户感觉是"卡"。
// 所以绘制时只给一个时间预算：预算内的取真图，超了就先画 32px 占位并把
// "还有没取完的"记下来，由 120ms 轮询补下一帧。视觉上像缩略图逐张变清晰，
// 而不是整片停顿。
//
// 每帧绘制开头调一次 BeginSizedFrame（budgetMs<=0 表示不限，给离屏绘制用）。
void BeginSizedFrame(int budgetMs);
// 只查缓存，绝不触发 shell 查询。
HBITMAP SizedCached(const std::wstring& path, int px, int* outW, int* outH, int* overlayIndex);
// 缓存命中就返回；未命中且本帧预算还够才真取；预算用完返回 nullptr 并记 pending。
// 取图**失败**返回 nullptr 但**不**记 pending —— 失败已负缓存，补帧只会重打 shell。
HBITMAP SizedFrame(const std::wstring& path, int px, int* outW, int* outH, int* overlayIndex);
// 本帧有因预算被推迟的项（调用方据此安排下一次重绘）。
bool SizedPending();

// Shell 覆盖图标（OneDrive 云朵 / 本地可用绿勾 / 同步箭头等）的唯一取用入口。
// overlayIndex 来自 SHFILEINFOW.iIcon 的高 8 位（SHGFI_OVERLAYINDEX）；0 = 无覆盖。
// 进程级按索引缓存、只借不销毁（与 Cached 同一借用契约）；取不到返回 nullptr。
// 【为什么单独一个入口】覆盖图标不在文件的基图标里 —— ico::Cached 走的是
// SHGFI_ICON，没有 SHGFI_ADDOVERLAYS，拿到的永远是纯基图标。
HICON OverlayIconCached(int overlayIndex);

// 友好显示名 → shell 解析串（"此电脑" → "::{20D04FE0-...}"）。
//
// 【为什么要暴露它，而不是留在 Resolve 内部】地址栏显示的是**友好名**
// （命名空间没有文件系统路径，只能显示 display），用户按回车时交回来的也是友好名。
// 把"此电脑"直接丢给 SHCreateItemFromParsingName 必失败 —— 症状是
// "在地址栏里回车没反应"，而屏幕上的文字看起来完全正常。
//
// 对已经是路径/解析串的输入原样返回（幂等）；认不出来的名字也原样返回，
// 让调用方的错误路径照常生效（不要在这里吞掉失败原因）。
std::wstring ParsingPath(const std::wstring& pathOrName);

// 路径 / 解析串 → 面向用户的显示名（全项目唯一实现）。
//
// 【为什么必须收口】"::{GUID}" 是 shell 的解析串，不是给人看的文字。历史栈
// （nav::History）与最近访问（Config::recentPaths）只存解析串，没有 display 字段；
// 导航栏下拉、书签兜底等显示点过去各自把 path 直接当 label，于是 "此电脑"
// 的历史项显示成 "::{20D04FE0-...}"。给每处加 if(IsNamespace) 特判正是"打补丁" ——
// 显示名的推导只在这里做一次，所有显示点复用。
//
// 数据源按优先级：
//   1. RememberDisplay 登记的导航期权威名（来自 shell 回调，含第三方 NSE）
//   2. 桌面枚举已经缓存的 display → parsing 反查（第三方 NSE）
//   3. HKCR\CLSID\{GUID}\LocalizedString → SHLoadIndirectString（系统本地化名，
//      不依赖"本次是否访问过"，跨会话恢复的历史也能显示正确名字）
//   4. HKCR\CLSID\{GUID}\ 默认值（英文名兜底）
// 文件系统路径原样返回（历史下拉显示完整路径，与资源管理器一致）。
//
// 命名空间带子项（::{GUID}\...）时保留子项后缀，只替换根的名字。
std::wstring DisplayName(const std::wstring& pathOrParsing);

// 带 Shell 回调值的版本：display 非空且不是解析串时优先（它是导航期权威名，
// 第三方 NSE 的名字只能从这里拿到）；否则回落到上面的统一推导。
std::wstring DisplayName(const std::wstring& pathOrParsing, const std::wstring& display);

// 登记导航期拿到的权威显示名（App::OnTabNav 调用）。仅命名空间有意义；
// 普通路径的显示名是 shell 给的 leaf 名，不进这张表。
void RememberDisplay(const std::wstring& path, const std::wstring& display);

}  // namespace ico
