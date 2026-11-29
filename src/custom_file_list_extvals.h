// 自绘文件列表：扩展属性列的**取值通路**（实现在 custom_file_list_extvals.cpp）。
//
// 【为什么和 extcols 分成两层】custom_file_list_extcols.h 里的 ReadValues 只答
// "怎么问 shell"（给定路径与 id，返回值文本）。本模块答另外三件事：什么时候问、
// 问谁、结果放哪 —— 线程、队列、缓存、代次、消息回投。混在一起写会让"怎么读属性"
// 和"怎么调度"互相绑架，也没法单独验证前者。
//
// 【为什么必须后台】SHGetPropertyStoreFromParsingName 实测 **10.87 ms/项**（冷）。
// 20 行可见区 × 2 列压在 UI 线程上就是 0.4 秒冻结。
//
// 【两条队列，不是一个】这是本模块唯一不那么显然的设计：
//   · 按需队列（demand_）：绘制端每帧对**看得见的行**发起，容量 64，满了丢最旧。
//   · 批量队列（bulk_）：用户点了扩展列表头排序时，需要**整个目录**的值才能排对。
// worker **每处理一项就回去看按需队列**（不是先把批量跑完），于是滚动时可见行
// 永远先亮，用户不必盯着空白等排序把几千项跑完。
//
// 【文本即排序键】值一律以文本形式缓存，排序按文本比（StrCmpLogicalW）。
// 日期在 extcols 里已 ISO 化（文本序 = 时间序），数值走 StrCmpLogicalW 也正确
// （"9" < "10"）—— 所以不需要"标量侧表"这一层缓存。
#pragma once
#include "common.h"

#include <string>
#include <vector>

namespace extvals {

// 结果就绪通知。0x60 目录变更 / 0x61 文件夹大小 / 0x62 加载完成 / 0x63 属性位
// 都已占用（见 custom_file_list_host.h 与 custom_file_list_sizes.h）。
constexpr UINT kMsgExtValsUpdated = WM_APP + 0x64;

struct Entry {
    std::wstring path;   // 完整路径（缓存键的一半）
    std::wstring id;     // "{GUID}:pid"
    // 已格式化的文本。**空串有两种含义**：属性没有值、或这项根本没有该属性。
    // 对用户是同一件事（这一格没有内容），所以不区分 —— 但**必须当成"已答"**
    // 缓存下来，否则绘制端每帧都会重新请求（比如"作者"对 .txt 永远为空）。
    std::wstring text;
};

struct Batch {
    std::wstring dir;   // 这批结果属于哪个目录（消息排队期间用户可能已导航走）
    std::vector<Entry> entries;
};

// 为一个控件窗口挂上取值线程（幂等）。
bool Attach(HWND hwnd);
// 换目录：清两条队列与批量作业（旧目录的值已经没人看了），**不清值缓存**
// （按 (路径,列) 缓存，回访同一目录照样命中）。同目录且 force=false 时什么都不做
// —— 改筛选/外部改动重载不该把已排队的请求扔掉。
void Retarget(HWND hwnd, const std::wstring& dir, bool force = false);
// 请求一项的值。绘制端对每个空单元格每帧都会调；已排队/正在算的直接返回，
// **命中缓存则会把这批答案重新投递一次**（视图镜像可能刚被清掉：换目录再回来、
// 刷新重载都会清，若命中就静默返回，那一格会空白到 TTL 到期）。
void Request(HWND hwnd, const std::wstring& path, const std::wstring& id);
// 为一个目录的整批路径预热同一列（排序需要全量值才能排对）。
// **必须先问 BulkWanted**：这里会复制整批路径（大目录是 O(n) 字符串拷贝），
// 不能每次 SortItems 都白跑一遍。
void RequestAll(HWND hwnd, const std::wstring& dir, const std::vector<std::wstring>& paths,
                const std::wstring& id);
// 这个 (目录, 列) 还需要预热吗？已排队/已完成都返回 false。
bool BulkWanted(HWND hwnd, const std::wstring& dir, const std::wstring& id);
// UI 线程取走一批结果（取完即清）。没有新结果返回 false。
bool Take(HWND hwnd, Batch* out);
// 停线程并 join。**必须在 DestroyWindow 之前调**：join 之后不会再有消息投进来，
// 否则窗口句柄被系统复用时会打到别的窗口上（与目录监听/文件夹大小同一个理由）。
void Detach(HWND hwnd);

}  // namespace extvals
