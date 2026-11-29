// 自绘文件列表：文件夹大小的**按需**计算 + 回填（声明见 custom_file_list_sizes.h）。
//
// 【大小从哪来】shell 属性系统：`IShellItem2::GetUInt64(PKEY_Size)`。
// 这不是"另一个近似值"，而是**原生详细信息视图大小列的同一个来源** ——
// 实测 `E:\OneDrive\ConfigFile` 返回 288470393 B（275.1 MB），与原生列显示一致。
//
// 【为什么改成按需，而不是预先扫全目录】上一版是"进目录就把所有子文件夹查一遍"，
// 带 30 秒预算。实测（tmp_probe/bench_sizes_cost.py，WinSxS 有 23078 个子目录）：
//   · 后台线程连续 **30.0 秒**占满一个核（累计 CPU 28.8s），预算用尽时只查完
//     10243/23078 —— 也就是说"用户什么都没做，机器先热了半分钟"；
//   · PKEY_Size 对目录是**递归统计**，查一个 100GB 的目录要秒级，而绝大多数
//     那些目录根本没被滚到过。
// Explorer / DOpus / Files 的做法都是**只算看得见的行**：目录大小是按需属性，
// 不值得为一个没被看到的数字烧掉半分钟 CPU。所以现在：
//   · UI 线程只在"真的要画某一行的文件夹大小"时把路径塞进请求队列；
//   · worker 按队列顺序算，算完回投；队列去重、容量封顶（滚动很快时不至于堆积）；
//   · 结果进缓存，同一个目录内来回滚不重算。
//
// 【为什么不自己递归】上一版用 diskscan 逐子树统计，代价是三件事：只能给"算全/
// 算了一半"（要造 "~" 前缀与三态）、超大目录几十秒且截断后恒空白、云占位符目录
// 要真走一遍文件系统。走 PKEY_Size 后这三点一起消失：值是权威的、不截断、与原生
// 列逐字节相同。
//
// 【为什么仍然要后台线程】PKEY_Size 对目录是递归统计、同步执行。放 UI 线程上，
// 一个 100GB 目录就是几秒假死。资源管理器自己也是后台算的。
#include "custom_file_list_sizes.h"

#include "custom_file_list.h"

#include "log.h"
#include "text_file.h"   // ToExtended：目录枚举/时间戳必须走长路径前缀
#include "view_stats.h"  // FormatSize：回填大小列的唯一实现

#include <shlobj.h>
#include <shobjidl.h>
#include <propkey.h>

#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

// 缓存有效期。目录的 last-write 只在"直接子项增删改名"时变，孙项的内容变化
// 碰不到它 —— 光看时间戳会一直报旧值。5 分钟到期重算，把"改了文件大小没变"
// 的窗口限制在可接受范围，又保住了"来回翻目录不重算"这个主要收益。
constexpr ULONGLONG kCacheTtlMs = 5ull * 60 * 1000;
// 查询失败的负缓存有效期。比成功值短得多：失败往往是因为"目录刚被删/权限刚变"，
// 过一会儿可能就好了；但绝不能短到让绘制端每帧重试（30 秒足够挡住那种循环）。
constexpr ULONGLONG kFailTtlMs = 30ull * 1000;
// 缓存最多留多少个路径。按需模式下缓存的是**单个文件夹路径**而不是目录，
// 所以上限要比"目录数"大得多：256 够覆盖"滚过几个屏再滚回来"的实际路径。
constexpr size_t kCacheMaxPaths = 256;
// 请求队列上限。滚动条拖很快时会一瞬间产生几十个请求；队列封顶后**丢最旧的**
// —— 那些正是已经被滚出视口的行，算出来也没人看。
constexpr size_t kQueueMax = 64;

// 目录自身的"内容版本"：last-write 时间拼成 64 位。取不到返回 0（0 永远不算命中）。
unsigned long long DirStamp(const std::wstring& dir) {
    WIN32_FILE_ATTRIBUTE_DATA fd{};
    if (!GetFileAttributesExW(tf::ToExtended(dir).c_str(), GetFileExInfoStandard, &fd)) return 0;
    return (static_cast<unsigned long long>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
           static_cast<unsigned long long>(fd.ftLastWriteTime.dwLowDateTime);
}

// 一个文件夹的递归大小。失败（路径被删、provider 不认、属性系统拒绝）返回
// false —— 调用方据此**不产生条目**，上层保持 Unknown（空白），而不是写 0。
bool QueryFolderSize(const std::wstring& path, unsigned long long* bytes) {
    // 裸路径：SHCreateItemFromParsingName 不认 `\\?\` 前缀（返回 E_INVALIDARG），
    // 与 SHGetFileInfoW 同一条约束。长路径的支持由 shell 自己的解析负责。
    IShellItem2* item = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_IShellItem2,
                                           reinterpret_cast<void**>(&item))))
        return false;
    ULONGLONG value = 0;
    const HRESULT hr = item->GetUInt64(PKEY_Size, &value);
    item->Release();
    if (FAILED(hr)) return false;
    *bytes = value;
    return true;
}

class SizeWorker {
public:
    ~SizeWorker() { Stop(); }

    bool Start(HWND notify, UINT msg) {
        if (thread_.joinable()) return true;
        notify_ = notify;
        msg_ = msg;
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);   // 手动复位：一次置位永久退出
        cmd_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);    // 自动复位：攒着也没用
        if (!stop_ || !cmd_) {
            Stop();
            return false;
        }
        thread_ = std::thread([this] { Loop(); });
        return true;
    }

    // 请求一个文件夹的大小（按需）。已缓存/已排队/正在算的都直接忽略 ——
    // 绘制一拍可能对同一行调好几次（重绘、悬停、列宽变化），去重必须在这里做。
    void Request(const std::wstring& path) {
        if (path.empty()) return;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (cache_.find(path) != cache_.end()) return;      // 算过了
            if (pending_.find(path) != pending_.end()) return;  // 排着队
            if (inflight_ == path) return;                      // 正在算
            pending_.insert(path);
            queue_.push_back(path);
            // 队列封顶：丢**最旧的**（已被滚出视口的行）。丢掉的那些不在
            // pending_ 里了，下次被画到会重新入队。
            while (queue_.size() > kQueueMax) {
                pending_.erase(queue_.front());
                queue_.pop_front();
            }
        }
        if (cmd_) SetEvent(cmd_);
    }

    // 该路径上一次算完的结果（命中就立刻能画，不必等队列）。
    bool Cached(const std::wstring& path, unsigned long long* bytes) {
        if (path.empty()) return false;
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = cache_.find(path);
        if (it == cache_.end()) return false;
        // 失败的条目只用来"别再问了"，本身没有可画的值。
        const ULONGLONG ttl = it->second.failed ? kFailTtlMs : kCacheTtlMs;
        if (GetTickCount64() - it->second.checkedAt > ttl) {
            cache_.erase(it);
            return false;
        }
        if (it->second.failed) return false;
        if (bytes) *bytes = it->second.bytes;
        return true;
    }

    // 换目标：**总是**清掉待算队列（旧目录的行已经没人看了，留着只会拖慢新请求），
    // 并按需作废缓存。**不清整份缓存** —— 按路径缓存，回访同一个文件夹照样命中。
    void Retarget(const std::wstring& dir, bool purgeUnder) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            queue_.clear();
            pending_.clear();
            ++gen_;              // 在途结果作废（见 Loop 里的代际比对）
            cancel_.store(true);  // 正在跑的那一次立刻收工
            if (purgeUnder && !dir.empty()) {
                // 目录内容变了（监听防抖到期）：它下面每个子文件夹的大小都可能变。
                // 缓存键是完整路径，按前缀删即可（最多几百条，O(缓存) 无妨）。
                std::wstring prefix = dir;
                if (prefix.back() != L'\\' && prefix.back() != L'/') prefix += L'\\';
                for (auto it = cache_.begin(); it != cache_.end();) {
                    if (it->first.size() > prefix.size() &&
                        it->first.compare(0, prefix.size(), prefix) == 0)
                        it = cache_.erase(it);
                    else
                        ++it;
                }
            }
        }
        if (cmd_) SetEvent(cmd_);
    }

    bool Take(CustomListSizeBatch* out) {
        if (!out) return false;
        std::lock_guard<std::mutex> lock(mu_);
        if (!pendingOut_) return false;
        *out = std::move(*pendingOut_);
        pendingOut_.reset();
        return true;
    }

    // 一次锁把缓存里所有可用值取出来（失败项与过期项剔除）。
    std::vector<std::pair<std::wstring, unsigned long long>> Snapshot() {
        std::vector<std::pair<std::wstring, unsigned long long>> out;
        std::lock_guard<std::mutex> lock(mu_);
        out.reserve(cache_.size());
        const ULONGLONG now = GetTickCount64();
        for (const auto& kv : cache_) {
            if (kv.second.failed) continue;
            if (now - kv.second.checkedAt > kCacheTtlMs) continue;
            out.emplace_back(kv.first, kv.second.bytes);
        }
        return out;
    }

    void Stop() {
        if (stop_) SetEvent(stop_);
        if (thread_.joinable()) thread_.join();   // 线程只在 Wait 上阻塞；扫描中最多一项就返回
        if (stop_) {
            CloseHandle(stop_);
            stop_ = nullptr;
        }
        if (cmd_) {
            CloseHandle(cmd_);
            cmd_ = nullptr;
        }
    }

private:
    struct Entry {
        unsigned long long bytes = 0;
        ULONGLONG checkedAt = 0;
        // 查询失败（路径被删 / provider 不认 / 属性系统拒绝）。**必须记下来**：
        // 绘制端是"看到 Unknown 就请求"，失败若不进缓存，那一行每帧都会重新入队
        // —— 一屏 30 行 × 每次重绘 = 无限重试 COM，比不显示大小糟得多。
        bool failed = false;
    };

    // 超出上限时淘汰"最久没被查过"的那一条。
    void TrimCache() {
        while (cache_.size() > kCacheMaxPaths) {
            auto oldest = cache_.begin();
            for (auto it = cache_.begin(); it != cache_.end(); ++it)
                if (it->second.checkedAt < oldest->second.checkedAt) oldest = it;
            cache_.erase(oldest);
        }
    }

    void Loop() {
        // shell 属性查询需要 COM。用 MTA：后台线程没有消息泵，属性处理器若按
        // STA 语义回投会卡住；MTA 下 handler 自己负责线程安全。
        const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool coInit = SUCCEEDED(hrCo);
        if (!coInit && hrCo != RPC_E_CHANGED_MODE)
            LogDbg(L"[customlist] 文件夹大小线程 CoInitializeEx 失败 hr=0x%08X",
                   static_cast<unsigned>(hrCo));

        for (;;) {
            HANDLE waits[2] = {stop_, cmd_};
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (w == WAIT_OBJECT_0) break;                       // 停止
            if (w != WAIT_OBJECT_0 + 1) {
                LogDbg(L"[customlist] 文件夹大小 Wait 失败 %lu",
                       static_cast<unsigned long>(w));
                Sleep(300);
                continue;
            }

            // 一次把队列取空，逐个算；中途来了新请求会被 SetEvent 唤醒下一轮。
            for (;;) {
                std::wstring path;
                unsigned long long gen = 0;
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    if (queue_.empty()) break;
                    path = std::move(queue_.front());
                    queue_.pop_front();
                    pending_.erase(path);
                    gen = gen_;
                    inflight_ = path;
                    cancel_.store(false);
                }
                if (cancel_.load()) break;

                const unsigned long long t0 = GetTickCount64();
                unsigned long long bytes = 0;
                const bool ok = QueryFolderSize(path, &bytes);
                const ULONGLONG cost = GetTickCount64() - t0;
                // 慢项记一笔：PKEY_Size 对目录是递归统计，遇到大目录会明显拖长。
                // 这条日志是"为什么某些行的大小迟迟不出现"的唯一线索。
                if (cost > 200)
                    LogDbg(L"[customlist] 文件夹大小慢项 %llums ok=%d %s", cost, ok ? 1 : 0,
                           path.c_str());

                std::lock_guard<std::mutex> lock(mu_);
                inflight_.clear();
                if (gen != gen_) continue;   // 期间换过目录：丢弃
                if (!ok) {
                    // 失败也进缓存（负缓存），只是不产生条目、不画任何值。
                    // 见 Entry::failed 的说明：不记的话绘制端会每帧重问。
                    Entry bad;
                    bad.checkedAt = GetTickCount64();
                    bad.failed = true;
                    cache_[path] = bad;
                    TrimCache();
                    continue;
                }
                Entry e;
                e.bytes = bytes;
                e.checkedAt = GetTickCount64();
                cache_[path] = e;
                TrimCache();
                if (!pendingOut_) pendingOut_ = std::make_unique<CustomListSizeBatch>();
                CustomListSizeEntry ce;
                ce.name = path;   // 按需模式：用完整路径当键（不再按名字匹配）
                ce.bytes = bytes;
                ce.complete = true;
                pendingOut_->entries.push_back(std::move(ce));
            }
            // 有结果就通知 UI 线程（一批一起投，不逐项投）。
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (!pendingOut_) continue;
            }
            if (notify_ && IsWindow(notify_)) PostMessageW(notify_, msg_, 0, 0);
        }
        if (coInit) CoUninitialize();
    }

    HWND notify_ = nullptr;
    UINT msg_ = 0;
    HANDLE stop_ = nullptr;
    HANDLE cmd_ = nullptr;
    std::thread thread_;
    std::atomic<bool> cancel_{false};
    std::mutex mu_;
    std::deque<std::wstring> queue_;               // 待算（受 mu_ 保护）
    std::unordered_set<std::wstring> pending_;     // 队列成员去重（受 mu_ 保护）
    std::wstring inflight_;                        // 正在算的路径（受 mu_ 保护）
    unsigned long long gen_ = 0;                   // 受 mu_ 保护
    std::map<std::wstring, Entry> cache_;          // 受 mu_ 保护（按路径）
    std::unique_ptr<CustomListSizeBatch> pendingOut_;  // 受 mu_ 保护（等 UI 线程取走）
};

// 一个窗口一个计算线程（双栏 = 两条）。用 map 而不是全局单例：单例会让第二个
// 窗格把第一个的目标顶掉（与 custom_file_list_watch.cpp / _drop.cpp 同理由）。
// 只在 UI 线程读写，不需要额外的锁。
std::map<HWND, std::unique_ptr<SizeWorker>>& Registry() {
    static std::map<HWND, std::unique_ptr<SizeWorker>> m;
    return m;
}

}  // namespace

bool CustomFileListSizesAttach(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    auto& m = Registry();
    if (m.find(hwnd) != m.end()) return true;
    auto w = std::make_unique<SizeWorker>();
    if (!w->Start(hwnd, kMsgCustomListSizesUpdated)) {
        LogDbg(L"[customlist] 文件夹大小线程启动失败，大小列只有文件会有值");
        return false;
    }
    m[hwnd] = std::move(w);
    return true;
}

void CustomFileListSizesRetarget(HWND hwnd, const std::wstring& dir, bool force) {
    // 按需模式：dir 只用来判断"要不要作废缓存"，不再拿它去枚举目录。
    //   · 每次换目标都清待算队列（旧目录的行已经没人看了）；
    //   · force = 目录内容真的变了（监听防抖到期）⇒ 连带作废该目录下的大小缓存，
    //     否则用户刚删掉半个目录，大小列还挂着旧数字。
    const auto it = Registry().find(hwnd);
    if (it != Registry().end()) it->second->Retarget(dir, force);
}

void CustomFileListSizesRequest(HWND hwnd, const std::wstring& path) {
    const auto it = Registry().find(hwnd);
    if (it != Registry().end()) it->second->Request(path);
}

bool CustomFileListSizesCached(HWND hwnd, const std::wstring& path,
                               unsigned long long* bytes) {
    const auto it = Registry().find(hwnd);
    return it != Registry().end() && it->second->Cached(path, bytes);
}

bool CustomFileListSizesTake(HWND hwnd, CustomListSizeBatch* out) {
    const auto it = Registry().find(hwnd);
    return it != Registry().end() && it->second->Take(out);
}

std::vector<std::pair<std::wstring, unsigned long long>> CustomFileListSizesSnapshot(HWND hwnd) {
    const auto it = Registry().find(hwnd);
    if (it == Registry().end()) return {};
    return it->second->Snapshot();
}

void CustomFileListSizesDetach(HWND hwnd) {
    const auto it = Registry().find(hwnd);
    if (it == Registry().end()) return;
    // 先 join 再让调用方销毁窗口：join 之后不会再有 PostMessage 投进来。
    it->second->Stop();
    Registry().erase(it);
}

void CustomFileListView::ApplyFolderSizes(const CustomListSizeBatch& batch) {
    // 按需模式：batch.entries[].name 是**完整路径**。只更新对得上的项，
    // 不重建视图、不重排序 —— 大小是逐行补上的，重排会让用户正在看的行乱跳
    //（Explorer 也不会因为大小算完了就把列表重排）。
    //
    // 【为什么不是逐条 IndexOfPath】批里最多 kQueueMax(64) 条，而 items_ 可能有两万多
    // 项；逐条线性查找是 O(项数 × 批大小)，滚动时每批都要几千万次 wstring 比较。
    // 反过来：把批做成小哈希表，items_/allItems_ 各扫一遍 —— O(项数 + 批大小)。
    if (batch.entries.empty()) return;
    std::unordered_map<std::wstring, unsigned long long> byPath;
    byPath.reserve(batch.entries.size() * 2);
    for (const auto& e : batch.entries) byPath.emplace(e.name, e.bytes);

    bool changed = false;
    // 两遍：items_ 是可见行（要重画），allItems_ 是筛选全集（切筛选后不能丢大小）。
    for (auto* list : {&items_, &allItems_}) {
        for (auto& it : *list) {
            const auto f = byPath.find(it.path);
            if (f == byPath.end()) continue;
            if (it.sizeState == SizeState::Complete && it.sizeValue == f->second) continue;
            it.sizeState = SizeState::Complete;
            it.sizeValue = f->second;
            it.sizeText = FormatSize(f->second);
            changed = true;
        }
    }
    if (changed && hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::FillFolderSizesFromCache() {
    // 重新枚举后（改筛选 / 外部改动）立刻把缓存里已有的结果填回去：
    // 否则大小列会"闪一下空了"，而且同一个文件夹要重算一遍。
    // 只填缓存里有的 —— 没算过的仍留 Unknown（空白），等被画到时按需请求。
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    // 缓存最多几百条，而 items_ 可能两万多：**先取快照再单遍匹配**，
    // 不要逐项去查缓存（那是 O(项数) 次加锁 + 哈希）。
    const auto snap = CustomFileListSizesSnapshot(hwnd_);
    if (snap.empty()) return;
    std::unordered_map<std::wstring, unsigned long long> byPath;
    byPath.reserve(snap.size() * 2);
    for (const auto& kv : snap) byPath.emplace(kv.first, kv.second);
    for (auto& it : items_) {
        if (!it.isFolder || it.sizeState == SizeState::Complete) continue;
        const auto f = byPath.find(it.path);
        if (f == byPath.end()) continue;
        it.sizeState = SizeState::Complete;
        it.sizeValue = f->second;
        it.sizeText = FormatSize(f->second);
    }
}
