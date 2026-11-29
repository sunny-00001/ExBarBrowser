// 扩展属性列的取值线程 + 缓存（声明与设计说明见 custom_file_list_extvals.h）。
//
// 【数据流】绘制端（UI 线程）对空单元格调 Request(path, id) → worker 合并同路径的
// 多个 id、**开一次属性存储**读回全部 → 投 kMsgExtValsUpdated → UI 线程 Take 出来
// 写进视图镜像 → 重绘（排序主键是扩展列时顺带重排）。
//
// 【为什么合并同路径】SHGetPropertyStoreFromParsingName 的成本几乎全在"打开"上
// （路径解析 + handler 加载），GetValue 本身很便宜。3 个扩展列如果各开一次，
// 就是 3 倍的 10.87ms。所以 PopJob 会把队列里同一路径的 id 全部并进来。
//
// 【为什么失败也要缓存】"作者"对 .txt、日期对某些虚拟项都是"查得到但没有值"，
// 结果同样是空串。如果不缓存这个空答案，绘制端每帧都会重新请求 —— 一屏 20 行
// × 60fps = 每秒 1200 次属性存储打开，比不缓存还糟。所以 cache_ 里存的是
// "已答过"，不是"有值"。
#include "custom_file_list_extvals.h"

#include "config.h"
#include "custom_file_list_extcols.h"
#include "custom_file_list_prefs.h"
#include "log.h"

#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace extvals {
namespace {

// 缓存有效期。属性值不像目录大小那样"随时在变"，但文件可以被重新标记/改作者；
// 5 分钟与文件夹大小同口径，主要收益是"来回翻目录不重读"。
constexpr ULONGLONG kCacheTtlMs = 5ull * 60 * 1000;
// 缓存最多留多少个 (路径,列) 对。比文件夹大小的 256 大得多：这里一个文件就要占
// 好几个键（每个扩展列一个），一屏 20 行 × 3 列 = 60。
constexpr size_t kCacheMax = 4096;
// 按需队列上限。滚动很快时会一瞬间产生几十个请求；封顶后**丢最旧的** ——
// 那些正是已经被滚出视口的行。
constexpr size_t kDemandMax = 64;
// 批量队列上限。3000 项 × 10.87ms ≈ 33 秒的后台 CPU，这是"不建索引"能接受的
// 上限；超过就只预热前 3000 项并记日志（其余按空值参与排序，见 docs §33）。
constexpr size_t kBulkMax = 3000;

// 缓存键：路径 + 列 id。分隔符用 \x1f（单元分隔符）：路径里不可能出现它，
// 而 ':' 会（盘符 C:）所以不能用。
std::wstring Key(const std::wstring& path, const std::wstring& id) {
    std::wstring k = path;
    k.push_back(L'\x1f');
    k += id;
    return k;
}

struct Job {
    std::wstring path;
    std::wstring id;
};

class ValWorker {
public:
    ~ValWorker() { Stop(); }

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

    void Request(const std::wstring& path, const std::wstring& id) {
        if (path.empty() || id.empty()) return;
        const std::wstring k = Key(path, id);
        bool deliver = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            const auto hit = cache_.find(k);
            if (hit != cache_.end() && GetTickCount64() - hit->second.at > kCacheTtlMs)
                cache_.erase(hit);
            else if (hit != cache_.end()) {
                // 命中缓存**也要回一趟**：视图镜像可能刚被清掉（换目录再回来、刷新
                // 重载都会 extValues_.clear()），而这里若像上一版那样直接 return，
                // 绘制端就永远收不到这批答案 —— 表现是"回访同一目录，扩展列整片
                // 空白，要等 5 分钟 TTL 到期才恢复"。走同一个投递通道，不重读属性。
                if (!pendingOut_) {
                    pendingOut_ = std::make_unique<Batch>();
                    pendingOut_->dir = dir_;
                }
                extvals::Entry e;
                e.path = path;
                e.id = id;
                e.text = hit->second.text;
                pendingOut_->entries.push_back(std::move(e));
                deliver = true;
            } else {
                if (pending_.find(k) != pending_.end()) return;  // 排着队或在算
                pending_.insert(k);
                demand_.push_back(Job{path, id});
                while (demand_.size() > kDemandMax) {
                    pending_.erase(Key(demand_.front().path, demand_.front().id));
                    demand_.pop_front();
                }
            }
        }
        if (deliver) {
            if (notify_ && IsWindow(notify_)) PostMessageW(notify_, msg_, 0, 0);
            return;
        }
        if (cmd_) SetEvent(cmd_);
    }

    void RequestAll(const std::wstring& dir, const std::vector<std::wstring>& paths,
                    const std::wstring& id) {
        if (paths.empty() || id.empty()) return;
        {
            std::lock_guard<std::mutex> lock(mu_);
            const std::wstring k = Key(dir, id);
            if (bulkKey_ == k && (bulkActive_ || bulkDone_)) return;
            bulkKey_ = k;
            bulkActive_ = true;
            bulkDone_ = false;
            for (const auto& p : paths) {
                if (bulk_.size() >= kBulkMax) break;
                const std::wstring pk = Key(p, id);
                if (cache_.find(pk) != cache_.end()) continue;   // 已有值，不必再排队
                if (!pending_.insert(pk).second) continue;       // 已在按需队列里
                bulk_.push_back(Job{p, id});
            }
            // 一项都没排上（全部命中缓存 / 全部已在按需队列）⇒ 直接算完成，
            // 否则 BulkWanted 会永远说"还要预热"，SortItems 每次都要重建路径表。
            if (bulk_.empty()) {
                bulkActive_ = false;
                bulkDone_ = true;
            } else if (paths.size() > kBulkMax) {
                LogDbg(L"[customlist] 扩展列预热截断：目录 %zu 项，只排前 %zu 项",
                       paths.size(), kBulkMax);
            }
        }
        if (cmd_) SetEvent(cmd_);
    }

    bool BulkWanted(const std::wstring& dir, const std::wstring& id) {
        std::lock_guard<std::mutex> lock(mu_);
        const std::wstring k = Key(dir, id);
        return !(bulkKey_ == k && (bulkActive_ || bulkDone_));
    }

    // 换目录 / 外部改动：清队列与批量作业。**不清 cache_**（按 (路径,列) 存，
    // 回访同一目录照样命中）。gen_ 自增让在途结果作废。
    void Retarget(const std::wstring& dir, bool force) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (dir == dir_ && !force) return;   // 同目录重载：队列与批量都不动
            dir_ = dir;
            demand_.clear();
            bulk_.clear();
            pending_.clear();
            bulkKey_.clear();
            bulkActive_ = false;
            bulkDone_ = false;
            ++gen_;
            cancel_.store(true);
        }
        if (cmd_) SetEvent(cmd_);
    }

    bool Take(Batch* out) {
        if (!out) return false;
        std::lock_guard<std::mutex> lock(mu_);
        if (!pendingOut_) return false;
        *out = std::move(*pendingOut_);
        pendingOut_.reset();
        return true;
    }

    void Stop() {
        if (stop_) SetEvent(stop_);
        if (thread_.joinable()) thread_.join();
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
        std::wstring text;
        ULONGLONG at = 0;
    };

    void TrimCache() {
        while (cache_.size() > kCacheMax) {
            auto oldest = cache_.begin();
            for (auto it = cache_.begin(); it != cache_.end(); ++it)
                if (it->second.at < oldest->second.at) oldest = it;
            cache_.erase(oldest);
        }
    }

    // 取一个作业：**按需优先**，两条都空返回 false。同一路径上排着的其它列会被
    // 并进来（一次属性存储打开就能全读回来，见文件头）。
    bool PopJob(std::wstring* path, std::vector<std::wstring>* ids, unsigned long long* gen) {
        std::lock_guard<std::mutex> lock(mu_);
        *gen = gen_;
        std::deque<Job>* src = !demand_.empty() ? &demand_ : (!bulk_.empty() ? &bulk_ : nullptr);
        if (!src) return false;
        *path = std::move(src->front().path);
        ids->push_back(std::move(src->front().id));
        src->pop_front();
        for (auto it = src->begin(); it != src->end();) {
            if (it->path == *path) {
                ids->push_back(std::move(it->id));
                it = src->erase(it);
            } else {
                ++it;
            }
        }
        for (const auto& id : *ids) pending_.erase(Key(*path, id));
        cancel_.store(false);
        return true;
    }

    void Loop() {
        // shell 属性系统需要 COM。用 MTA：后台线程没有消息泵，属性 handler 若按
        // STA 语义回投会卡住（与文件夹大小线程同一个理由）。
        const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool coInit = SUCCEEDED(hrCo);
        if (!coInit && hrCo != RPC_E_CHANGED_MODE)
            LogDbg(L"[customlist] 扩展列线程 CoInitializeEx 失败 hr=0x%08X",
                   static_cast<unsigned>(hrCo));

        for (;;) {
            HANDLE waits[2] = {stop_, cmd_};
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (w == WAIT_OBJECT_0) break;                       // 停止
            if (w != WAIT_OBJECT_0 + 1) {
                LogDbg(L"[customlist] 扩展列 Wait 失败 %lu",
                       static_cast<unsigned long>(w));
                Sleep(300);
                continue;
            }

            // **一项一轮**：每处理完一项就回去看队列，按需请求因此能立刻插到
            // 批量作业前面（见头文件的"两条队列"）。
            for (;;) {
                std::wstring path;
                std::vector<std::wstring> ids;
                unsigned long long gen = 0;
                if (!PopJob(&path, &ids, &gen)) break;
                if (cancel_.load()) break;

                const ULONGLONG t0 = GetTickCount64();
                std::vector<std::wstring> texts;
                customlist::ReadValues(path, ids, &texts);
                const ULONGLONG cost = GetTickCount64() - t0;
                // 慢项记一笔：这是"为什么某些单元格迟迟是空白"的唯一线索。
                if (cost > 100)
                    LogDbg(L"[customlist] 扩展列慢项 %llums %zu 列 %s", cost, ids.size(),
                           path.c_str());

                std::lock_guard<std::mutex> lock(mu_);
                if (gen != gen_) continue;   // 期间换过目录：丢弃
                const ULONGLONG now = GetTickCount64();
                for (size_t i = 0; i < ids.size(); ++i) {
                    // **先接住再分发**：cache 与投递批是两份所有者，至少要有一次拷贝。
                    // 上一版写成 `e.text = std::move(texts[i])` 之后又 `out.text = texts[i]`
                    // —— 前者把 texts[i] 掏空了，后者读到的永远是空串，于是"缓存里有值、
                    // 界面上全空白"，而 worker 日志显示 len=16 一切正常，极难看出来。
                    std::wstring text;
                    if (i < texts.size()) text = std::move(texts[i]);
                    Entry e;
                    e.text = text;
                    e.at = now;
                    cache_[Key(path, ids[i])] = std::move(e);
                    if (!pendingOut_) {
                        pendingOut_ = std::make_unique<Batch>();
                        // **只在建批时盖目录**，不在投递时重盖：投递那一步读到的
                        // dir_ 可能已经被 Retarget 换掉了，那会把这批属于旧目录的
                        // 结果盖上"新目录"的名字，UI 侧就照收不误（gen_ 拦不住
                        // 已经生成好的批）。这里刚比对过 gen_，dir_ 与取值时一致。
                        pendingOut_->dir = dir_;
                    }
                    extvals::Entry out;
                    out.path = path;
                    out.id = ids[i];
                    out.text = std::move(text);
                    pendingOut_->entries.push_back(std::move(out));
                }
                TrimCache();
                if (bulk_.empty() && bulkActive_) {
                    bulkActive_ = false;
                    bulkDone_ = true;
                }
            }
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
    std::wstring dir_;                              // 受 mu_ 保护（标在批上）
    std::deque<Job> demand_;                        // 按需（受 mu_ 保护）
    std::deque<Job> bulk_;                          // 批量（受 mu_ 保护）
    std::unordered_set<std::wstring> pending_;      // 两条队列的成员去重（受 mu_ 保护）
    std::wstring bulkKey_;                          // 受 mu_ 保护
    bool bulkActive_ = false;                       // 受 mu_ 保护
    bool bulkDone_ = false;                         // 受 mu_ 保护
    unsigned long long gen_ = 0;                    // 受 mu_ 保护
    std::map<std::wstring, Entry> cache_;           // 受 mu_ 保护
    std::unique_ptr<Batch> pendingOut_;             // 受 mu_ 保护（等 UI 线程取走）
};

// 一个窗口一个线程（双栏 = 两条）。用 map 而不是全局单例：单例会让第二个窗格把
// 第一个的目标顶掉（与 custom_file_list_sizes.cpp / _watch.cpp 同理由）。
// 只在 UI 线程读写，不需要额外的锁。
std::map<HWND, std::unique_ptr<ValWorker>>& Registry() {
    static std::map<HWND, std::unique_ptr<ValWorker>> m;
    return m;
}

}  // namespace

bool Attach(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    auto& m = Registry();
    if (m.find(hwnd) != m.end()) return true;
    auto w = std::make_unique<ValWorker>();
    if (!w->Start(hwnd, kMsgExtValsUpdated)) {
        LogDbg(L"[customlist] 扩展列线程启动失败，扩展列会一直是空白");
        return false;
    }
    m[hwnd] = std::move(w);
    return true;
}

void Retarget(HWND hwnd, const std::wstring& dir, bool force) {
    const auto it = Registry().find(hwnd);
    if (it != Registry().end()) it->second->Retarget(dir, force);
}

void Request(HWND hwnd, const std::wstring& path, const std::wstring& id) {
    const auto it = Registry().find(hwnd);
    if (it != Registry().end()) it->second->Request(path, id);
}

void RequestAll(HWND hwnd, const std::wstring& dir, const std::vector<std::wstring>& paths,
                const std::wstring& id) {
    const auto it = Registry().find(hwnd);
    if (it != Registry().end()) it->second->RequestAll(dir, paths, id);
}

bool BulkWanted(HWND hwnd, const std::wstring& dir, const std::wstring& id) {
    const auto it = Registry().find(hwnd);
    return it != Registry().end() && it->second->BulkWanted(dir, id);
}

bool Take(HWND hwnd, Batch* out) {
    const auto it = Registry().find(hwnd);
    return it != Registry().end() && it->second->Take(out);
}

void Detach(HWND hwnd) {
    const auto it = Registry().find(hwnd);
    if (it == Registry().end()) return;
    // 先 join 再让调用方销毁窗口：join 之后不会再有 PostMessage 投进来。
    it->second->Stop();
    Registry().erase(it);
}

}  // namespace extvals
