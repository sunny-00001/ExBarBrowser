// 自绘文件列表：文件夹大小的后台计算（实现在 custom_file_list_sizes.cpp）。
//
// 【大小从哪来】shell 属性系统 `PKEY_Size`（`IShellItem2::GetUInt64`）——
// 就是原生详细信息视图大小列的同一个来源，与原生列逐字节一致。
// 不是自己递归：目录大小确实没有"廉价"的文件系统 API（GetCompressedFileSizeW
// 对目录返回 0、FSCTL_QUERY_ALLOCATED_SIZE 在目录句柄上 ERROR_INVALID_FUNCTION、
// MFT 里没有聚合字段），但 shell 属性系统**有**，而且原生列已经在用它。
// 实测证据见 docs/CUSTOM-FILE-LIST-2026-11-29.md §19.1。
//
// 【数据流】UI 线程枚举目录（LoadItems）→ 本模块在**工作线程**上枚举子文件夹并
// 逐个查 PKEY_Size → 投 kMsgCustomListSizesUpdated → UI 线程取走并回填。
// 工作线程只做查询与投递，**绝不碰 UI 状态**（与 custom_file_list_watch.cpp 同纪律）。
#pragma once
#include "common.h"

#include <string>
#include <utility>
#include <vector>

// 结果就绪通知。必须落在 WM_APP(0x8000)…0xBFFF 的**应用私有区**
// （0xC000 以上是 RegisterWindowMessage 保留区）。0x60 已被目录变更监听占用。
constexpr UINT kMsgCustomListSizesUpdated = WM_APP + 0x61;

// 一个文件夹的统计结果。
struct CustomListSizeEntry {
    // **完整路径**（按需模式：不再是子项名）。理由：worker 不再枚举目录，
    // 只有路径能指明要查哪个文件夹；而且缓存键就是路径，用名字还得再拼一次
    // 目录前缀、并处理根目录（E:\）的尾分隔符差异。字段名沿用 name 以免
    // 改动所有调用点，语义见 custom_file_list_sizes.cpp 文件头。
    std::wstring name;
    unsigned long long bytes = 0;
    // 是否有值。PKEY_Size 没有"算了一半"这种中间态：要么给完整值、要么查询
    // 失败（失败时压根不产生条目）。这个字段保留是为了让"有值"与"值是 0"
    // 在数据结构上就分得开，不必靠 0 去猜。
    bool complete = false;
};

// 一次扫描的整批结果。
struct CustomListSizeBatch {
    std::wstring dir;                        // 这批结果属于哪个目录
    std::vector<CustomListSizeEntry> entries;
};

// 为一个控件窗口挂上计算线程（幂等）。
bool CustomFileListSizesAttach(HWND hwnd);
// 【按需模式】换目录：清掉待算队列（旧目录的行已经没人看了）。
// force = true 时清得更彻底（目录内容被外部改动后大小会变）。
// **不再扫全目录** —— 理由与实测见 custom_file_list_sizes.cpp 文件头。
void CustomFileListSizesRetarget(HWND hwnd, const std::wstring& dir, bool force = false);
// 【按需模式】请求某个文件夹的大小。绘制端在真的要把某一行画出来时调用；
// 已缓存/已排队/正在算的都直接忽略（重复调用免费）。
// path 是**完整路径**（不是名字）：按需模式不再枚举目录，只有路径才知道要查谁。
void CustomFileListSizesRequest(HWND hwnd, const std::wstring& path);
// 该路径**缓存的**结果（没有 / 已过期则 false）。命中就可以立刻画，不必等队列。
bool CustomFileListSizesCached(HWND hwnd, const std::wstring& path,
                               unsigned long long* bytes);
// 缓存快照（≤ kCacheMaxPaths 条，已剔除失败项与过期项）。重新枚举后"立刻填回
// 已有结果"用：缓存最多几百条，一次取回远比逐项查缓存（O(项数) 次加锁+哈希）
// 便宜 —— 两万项的目录能省下几毫秒，且不占 UI 线程的锁。
std::vector<std::pair<std::wstring, unsigned long long>> CustomFileListSizesSnapshot(HWND hwnd);
// UI 线程取走一批结果（取完即清）。没有新结果返回 false。
// 批里 entries[].name 是完整路径（与请求时给的一致）。
bool CustomFileListSizesTake(HWND hwnd, CustomListSizeBatch* out);
// 停线程并 join。**必须在 DestroyWindow 之前调**：join 之后不会再有消息投进来，
// 否则窗口句柄被系统复用时会打到别的窗口上（与目录监听同一个理由）。
void CustomFileListSizesDetach(HWND hwnd);
