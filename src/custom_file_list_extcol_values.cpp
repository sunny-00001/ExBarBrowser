// 自绘文件列表：扩展列取值的**视图侧**（镜像 / 回填 / 排序预热 / 单元格文本）。
//
// 【为什么单独成文件】取值本身在 custom_file_list_extvals.cpp（线程/队列/缓存），
// 这里只做三件跟视图状态有关的事：把后台答案写进镜像、决定要不要重排、以及给
// 绘制与排序提供一次读。塞进 custom_file_list_actions.cpp 会让那个文件同时管
// "排序/命中/选择/打开/鼠标"和"扩展列缓存"，而后者跟鼠标一点关系都没有。
//
// 【镜像为什么在视图里，而不是 Item 里】
//   · 值属于 (路径, 列)，不属于"某一行的快照"；
//   · 塞进 Item 就要在 items_ 与 allItems_ 两份副本里各维护一次，漏一处就出现
//     "筛一下值就没了"——文件夹大小为这件事专门写了 FillFolderSizesFromCache；
//   · 镜像按路径索引，天然对筛选/重载免疫，而且绘制与排序读的是同一份。
//
// 【不加锁】只在 UI 线程写（ApplyExtValues），绘制也在 UI 线程；排序的并行比较器
// 只读。std::map 的并发只读是安全的，而**写只发生在排序之前**（ApplyExtValues 里
// 写完才调 SortItems），所以比较器看到的是一份不变的快照 —— 这正是比较器必须是
// 纯函数的要求（见 actions.cpp 里状态列那段说明）。
#include "custom_file_list.h"

#include "config.h"

const std::wstring& CustomFileListView::ExtValue(const std::wstring& path, int extIndex) const {
    static const std::wstring kEmpty;
    const auto& cols = Config::Get().s().customListPrefs.extCols;
    if (extIndex < 0 || extIndex >= static_cast<int>(cols.size())) return kEmpty;
    const auto hw = extValues_.find(path);
    if (hw == extValues_.end()) return kEmpty;
    // 按**列 id**而不是列下标查内层：列被删掉/换过之后，下标会指向别的列，
    // 那样会把"作者"的值画在"标题"下面，而且看不出来。
    const auto v = hw->second.find(cols[static_cast<size_t>(extIndex)].id);
    if (v == hw->second.end()) return kEmpty;
    return v->second;
}

void CustomFileListView::ApplyExtValues(const extvals::Batch& batch) {
    // 消息排队期间用户可能已经导航走了：整批丢弃（与 ApplyFolderSizes 同判据）。
    if (batch.dir != path_) return;
    bool changed = false;
    for (const auto& e : batch.entries) {
        std::wstring& slot = extValues_[e.path][e.id];
        if (slot == e.text) continue;
        slot = e.text;
        changed = true;
    }
    if (!changed || !hwnd_ || !IsWindow(hwnd_)) return;
    // 排序主键是扩展列 ⇒ 值变了顺序就得跟着变。这是"点了表头、过一会儿才排对"的
    // 正常收敛过程（不建索引的必然代价），不是 bug：批量队列一项一项回填，
    // 每一批回来重排一次，最终收敛到全量有序。
    if (sortCol_ >= kColumnCount) SortItems();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::PrefetchExtSortValues() {
    if (sortCol_ < kColumnCount || !hwnd_ || !IsWindow(hwnd_)) return;
    const auto& cols = Config::Get().s().customListPrefs.extCols;
    const int e = sortCol_ - kColumnCount;
    if (e < 0 || e >= static_cast<int>(cols.size())) return;
    const std::wstring& id = cols[static_cast<size_t>(e)].id;
    // **先问一句"还要不要预热"**：RequestAll 会复制整批路径，而 SortItems 在改筛选、
    // 外部改动重载、每批回填后都会被调到 —— 不先问就是每次白跑一遍 O(n) 字符串拷贝。
    if (!extvals::BulkWanted(hwnd_, path_, id)) return;
    std::vector<std::wstring> paths;
    paths.reserve(allItems_.size());
    for (const auto& it : allItems_) paths.push_back(it.path);
    extvals::RequestAll(hwnd_, path_, paths, id);
}
