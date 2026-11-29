// 云状态探针的实现（设计说明见 cloud_sync_probe.h）。
//
// 结构照 Pulse 的 app/cloud_sync_probe.cpp：
//   · 缓存 path → {stamp, snapshot, checked, queued, known}，上限 4096 条，
//     满了先淘汰"已结算且不在队列里"的（它们再被画到时重查即可）；
//   · 一条后台线程，MTA，队列空了睡 5 秒后自己退出，下次入队再起；
//   · 查询期间 stamp 变了（文件又被改动）就再排一次，不把旧答案盖上去。
//
// 【属性怎么读】用 SHGetPropertyStoreFromParsingName + IPropertyStore::GetValue。
// 不能用 IShellItem2::GetUInt32：本机实测 SHCreateItemFromParsingName 对云占位符
// 直接返回 E_FAIL（0x80004005），于是三个属性一个都读不到 —— 上一版"同步中/
// 出错永远不出现"的根因就是这条，只是失败被当成了"provider 报 0（Idle）"。
// Files 项目走 WinRT 的 RetrievePropertiesAsync，底层同样是属性存储。
#include "cloud_sync_probe.h"

#include "cloud_status_icon.h"
#include "log.h"
#include "text_file.h"

#include <objbase.h>
#include <propkey.h>
#include <propsys.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace cloudsync {
namespace {

// 三条 PROPERTYKEY 都内联：本机 mingw 头文件集里没有它们（propkey.h 只到 Win8
// 那一批），而 GUID/pid 是系统固定值，数值逐位抄自 Windows SDK 的 propkey.h。
constexpr PROPERTYKEY kPlaceholderStatus = {
    {0xB2F9B9D6, 0xFEC4, 0x4DD5, {0x94, 0xD7, 0x89, 0x57, 0x48, 0x8C, 0x80, 0x7B}}, 2};
constexpr PROPERTYKEY kOfflineAvailability = {
    {0xFCEFF153, 0xE839, 0x4CF3, {0xA9, 0xE7, 0xEA, 0x22, 0x83, 0x20, 0x94, 0xB8}}, 100};
constexpr PROPERTYKEY kProviderState = {
    {0xE77E90DF, 0x6271, 0x4F5B, {0x83, 0x4F, 0x2D, 0xD1, 0xF2, 0x45, 0xDD, 0xA4}}, 3};

// PLACEHOLDER_STATES（shobjidl_core.h）。注意它不是 cfapi 的 CF_PLACEHOLDER_STATE：
// 名字相近、语义完全不同，混用会把"内容已在本地"读成"仅在线"。
constexpr unsigned kPsFullPrimaryStream = 0x2;   // 主内容已完整可用
constexpr unsigned kPsCloudFilePlaceholder = 0x8;  // 是云占位符

constexpr unsigned kMissing = 0xFFFFFFFFu;   // 属性不存在 / 类型不对

constexpr size_t kMaxEntries = 4096;
constexpr ULONGLONG kIdleExitMs = 5000;
// 同步中的项要隔一会儿再问一次（判据见 Lookup）。
constexpr ULONGLONG kSyncingRecheckMs = 2000;
// 缓存保鲜期。"释放空间 / 取消固定"不改修改时间、也不改加载时那份属性位，
// 缓存键（见 CloudStamp）因此永远不变 —— 不设保鲜期，图标会一直停在旧状态。
// 3 秒是观感与开销的折中：可见行约 20 项 × 5 ms ≈ 100 ms / 周期。
constexpr ULONGLONG kFreshMs = 3000;

struct Entry {
    unsigned long long stamp = 0;
    Snapshot snap;
    ULONGLONG checked = 0;
    bool queued = false;
    // 排队优先级用。存在条目上而不是每次由调用方传：重查（Store 里 stamp 变了）
    // 那条路径没有调用方参数可拿，而它必须排回同一条队列。
    bool isFolder = false;
    // 这条答案出自哪一代"属性位变化"（见 NoteAttributesChanged）。与当前代数
    // 不一致 ⇒ 下一次被画到时重查。**只对被画到的行生效**，所以天然受视口
    // 规模约束，不会因为目录里有几万项就把后台线程压死。
    unsigned long long gen = 0;
    // 所在目录。换目录时据此把该目录的条目标成待重查（见 SetActiveDir）。
    std::wstring dir;
};

// 内容可用性判据。全部按 SDK 定义，不按某家 provider 的习惯：
//   · 文件夹优先 FileOfflineAvailabilityStatus（SDK：folders only）；
//   · 其余（文件、以及没有 FOA 的文件夹）走 PLACEHOLDER_STATES 的位。
// 实测对照（本机 OneDrive 根目录，与资源管理器状态列逐项一致）：
//   1.txt      fpo=8        → 仅在线（云朵）
//   ConfigFile fpo=14 foa=1 → 仅在线（文件夹部分离线，Explorer 也画云朵）
//   Pictures   fpo=14 foa=5 → 可用（空文件夹，Explorer 画勾）
Avail ClassifyAvail(bool isFolder, DWORD attrs, unsigned fpo, unsigned foa) {
    if (isFolder) {
        switch (foa) {
            case 0: return Avail::OnlineOnly;   // NOTAVAILABLEOFFLINE：内容在云端
            case 1: return Avail::OnlineOnly;   // PARTIAL：部分离线，仍算"不在本机"
            case 2: return Avail::Available;    // COMPLETE
            case 3: return Avail::Pinned;       // COMPLETE_PINNED
            case 4: return Avail::Excluded;     // EXCLUDED：provider 排除了它
            case 5: return Avail::Available;    // FOLDER_EMPTY
            default: break;                     // VT_EMPTY / 不存在 → 落到 fpo
        }
    }
    if (fpo != kMissing && (fpo & kPsCloudFilePlaceholder) != 0) {
        if ((fpo & kPsFullPrimaryStream) != 0) {
            // 内容已完整在本地：固定过的报"始终保留"，否则报"可用"。
            // 与 Files 的差别只有这一处 —— 它的 11 档里没有"固定"这一档，
            // 而资源管理器确实用实心勾区分，所以按属性位补回来。
            return (attrs & FILE_ATTRIBUTE_PINNED) != 0 ? Avail::Pinned : Avail::Available;
        }
        // 占位符但内容不在本地：即使 attrs 里有 PINNED（"固定了但还没下载"），
        // 现在的事实仍是"要联网才读得到"，所以报仅在线 —— 与 Files 一致。
        return Avail::OnlineOnly;
    }
    return Avail::Unknown;
}

struct Raw {
    DWORD attrs = INVALID_FILE_ATTRIBUTES;
    unsigned fpo = kMissing;
    unsigned foa = kMissing;
    unsigned sps = kMissing;
};

bool ReadU32(IPropertyStore* store, const PROPERTYKEY& key, unsigned* out) {
    PROPVARIANT pv;
    PropVariantInit(&pv);
    bool got = false;
    if (SUCCEEDED(store->GetValue(key, &pv))) {
        if (pv.vt == VT_UI4) {
            *out = pv.ulVal;
            got = true;
        } else if (pv.vt == VT_EMPTY) {
            *out = kMissing;   // 属性存在但为空（文件夹"内容在本机"的常规情况）
        }
    }
    PropVariantClear(&pv);
    return got;
}

Raw QueryRaw(const std::wstring& path) {
    Raw raw;
    // 属性位：判文件夹 + 固定位。走长路径前缀，>MAX_PATH 的目录才不会整层失败。
    raw.attrs = GetFileAttributesW(tf::ToExtended(path).c_str());
    // 属性存储要**裸路径**：解析函数不认 `\\?\`（返回 E_INVALIDARG）。
    IPropertyStore* store = nullptr;
    if (FAILED(SHGetPropertyStoreFromParsingName(path.c_str(), nullptr, GPS_DEFAULT,
                                                 IID_IPropertyStore,
                                                 reinterpret_cast<void**>(&store))) ||
        !store)
        return raw;
    ReadU32(store, kPlaceholderStatus, &raw.fpo);
    ReadU32(store, kOfflineAvailability, &raw.foa);
    ReadU32(store, kProviderState, &raw.sps);
    store->Release();
    return raw;
}

// provider 状态值 → 内容可用性。**与属性系统给的枚举文字逐条对齐**（本机实测
// System.PropList.StatusIcons 的枚举显示名）：1 联机时可用 / 2 在此设备上可用 /
// 3 始终在此设备上可用 / 4·5·6·10 同步被挂起·正在同步 / 7 错误 / 8 警告 /
// 9 已排除(未同步)。4~8、10 由 sync 那一档回答，这里只答"内容在哪"。
Avail AvailFromState(unsigned state) {
    switch (state) {
        case 1: return Avail::OnlineOnly;
        case 2: return Avail::Available;
        case 3: return Avail::Pinned;
        case 9: return Avail::Excluded;
        default: return Avail::Unknown;
    }
}

// 路径拆成"目录 + 文件名"。SHParseDisplayName / IShellFolder 都不认 `\\?\` 前缀，
// 根目录（"E:\"）也不能把反斜杠切掉。
void SplitPath(const std::wstring& path, std::wstring* dir, std::wstring* name) {
    std::wstring p = path;
    if (p.compare(0, 4, L"\\\\?\\") == 0) p.erase(0, 4);
    const size_t slash = p.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        dir->clear();
        *name = p;
        return;
    }
    *dir = p.substr(0, slash);
    *name = p.substr(slash + 1);
    if (dir->size() == 2 && (*dir)[1] == L':') dir->push_back(L'\\');
}

// 一项的查询。**主路走文件夹对象**（cloud_status_icon.h 里有实测对比：
// IShellFolder2::GetDetailsEx 5.1 ms/项，按路径重开属性存储 22.6 ms/项）。
//
// 【文件夹对象可用但没有 UIStatus】= 这一项确实没有云状态（普通文件、非 cfapi
// provider 的文件）。此时**不要**再退回按路径读属性：那要多付 20 ms，而且答的还是
// 同一个"没有"。属性位仍然读一次（0.03 ms），给"内容在哪"兜底。
Snapshot QueryWith(const std::wstring& path, cloudsync::ShellFolder* folder) {
    Snapshot s;
    DWORD attrs = GetFileAttributesW(tf::ToExtended(path).c_str());
    const bool isFolder = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;

    std::wstring dir;
    std::wstring name;
    SplitPath(path, &dir, &name);
    if (folder && !dir.empty() && !name.empty()) {
        if (folder->dir() != dir) folder->Open(dir);   // 换目录才重绑（绑一次 ~10ms）
        cloudsync::StatusIcon icon;
        if (folder->valid() && folder->Query(name, &icon)) {
            s.known = true;
            s.providerState = icon.providerState;
            s.iconRefs = icon.iconRefs;
            s.text = icon.text;
            s.sync = Classify(icon.providerState);
            s.avail = AvailFromState(icon.providerState);
            // 状态值 0（没有 provider 状态）时退回属性位，否则普通文件会连
            // "仅在线"都画不出来。
            if (s.avail == Avail::Unknown)
                s.avail = ClassifyAvail(isFolder, attrs, kMissing, kMissing);
            return s;
        }
        if (folder->valid()) {
            s.known = true;
            s.avail = ClassifyAvail(isFolder, attrs, kMissing, kMissing);
            return s;
        }
    }

    // 文件夹对象绑不上（虚拟命名空间 / 权限 / 非文件系统项）：退回按路径读属性。
    const Raw raw = QueryRaw(path);
    if (raw.attrs == INVALID_FILE_ATTRIBUTES && raw.fpo == kMissing && raw.foa == kMissing &&
        raw.sps == kMissing)
        return s;   // 整条链都失败：保持"未知"，调用方退回属性位
    s.known = true;
    s.providerState = raw.sps == kMissing ? 0u : raw.sps;
    s.avail = ClassifyAvail((raw.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0, raw.attrs, raw.fpo,
                            raw.foa);
    s.sync = Classify(s.providerState);
    return s;
}

class Probe {
public:
    Snapshot Lookup(const std::wstring& path, unsigned long long stamp, bool isFolder) {
        if (path.empty()) return Snapshot();
        std::unique_lock<std::mutex> lock(mu_);
        auto it = entries_.find(path);
        if (it == entries_.end()) {
            if (entries_.size() >= kMaxEntries) EvictSettled();
            Entry& fresh = entries_[path];
            fresh.stamp = stamp;
            fresh.isFolder = isFolder;
            fresh.gen = forceGen_;   // 刚排队，别让代数判据再排一次
            std::wstring leaf;
            SplitPath(path, &fresh.dir, &leaf);
            Enqueue(path, fresh, isFolder);
            return Snapshot();   // 还没查过：先按属性位画
        }
        Entry& e = it->second;
        const ULONGLONG now = GetTickCount64();
        // 同步中的项要隔一会儿再问一次，否则"同步完成"之后图标永远停在双箭头上。
        // 判据用**分类**而不是原始数值：重查策略只关心"会不会变"。
        const bool transient = e.snap.sync == Sync::Syncing;
        // 保鲜期到了也重查：兜住"provider 只改 UIStatus、属性位不动"的变化
        // （WPS"上传失败"→"冲突"就是这一类）。只在被画到时生效，视口有界。
        const bool stale = now - e.checked >= kFreshMs;
        // 属性位变化过（文件系统通知，见 custom_file_list_watch.cpp）：这一代
        // 的答案一律作废。"释放空间 / 固定 / 取消固定"只动属性位，缓存键
        // （CloudStamp）不变，没有这条就只能等保鲜期。
        const bool forced = e.gen != forceGen_;
        if (!e.queued &&
            (e.stamp != stamp || stale || forced ||
             (transient && now - e.checked >= kSyncingRecheckMs))) {
            e.stamp = stamp;
            e.gen = forceGen_;
            Enqueue(path, e, isFolder);
        }
        return e.snap;
    }

    void SetActiveDir(const std::wstring& dir) {
        std::lock_guard<std::mutex> lock(mu_);
        if (dir == activeDir_) return;
        activeDir_ = dir;
        // 切回某个目录时，它里面已结算的项一律标成"待重查"（checked=0 即立刻过期）。
        for (auto& kv : entries_)
            if (kv.second.dir == dir) kv.second.checked = 0;
    }

    void NoteAttributesChanged() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            ++forceGen_;
        }
        // 顺带给"上次没解出来的图标"一次重试机会：属性变化往往就是 provider 刚换了
        // 自己那份 DLL / 重新挂上了盘。只清失败项，成功项一次都不重解。
        ClearFailedIcons();
    }

    void InvalidateDir(const std::wstring& dir) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (!it->second.queued && it->second.dir == dir)
                it = entries_.erase(it);
            else
                ++it;
        }
    }

    unsigned long long Revision() {
        std::lock_guard<std::mutex> lock(mu_);
        return revision_;
    }

    void Shutdown() {
        std::unique_lock<std::mutex> lock(mu_);
        stop_ = true;
        wake_.notify_all();
        lock.unlock();
        if (worker_.joinable()) worker_.join();
    }

private:
    // 淘汰"已结算且不在队列"的条目。队列里的不能删：worker 还要回填。
    void EvictSettled() {
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->second.queued) {
                ++it;
                continue;
            }
            it = entries_.erase(it);
            if (entries_.size() < kMaxEntries) return;
        }
    }

    void Enqueue(const std::wstring& path, Entry& e, bool isFolder) {
        e.queued = true;
        // 文件夹优先：它没有属性位兜底，排在文件后面就等于"晚 100 多毫秒才出现"。
        (isFolder ? folderQueue_ : fileQueue_).push_back(path);
        if (worker_.joinable()) {
            wake_.notify_one();
            return;
        }
        try {
            worker_ = std::thread([this] { Worker(); });
        } catch (...) {
            // 起不了线程（极少）：这一项保持"未知"，绘制端按属性位处理。
            e.queued = false;
            (isFolder ? folderQueue_ : fileQueue_).pop_back();
            LogDbg(L"[cloudprobe] 后台线程启动失败，云状态只有属性位那一档");
        }
    }

    bool TakeOne(std::wstring* path, unsigned long long* stamp) {
        for (;;) {
            std::deque<std::wstring>* q = folderQueue_.empty() ? &fileQueue_ : &folderQueue_;
            if (q->empty()) return false;
            *path = std::move(q->front());
            q->pop_front();
            const auto it = entries_.find(*path);
            if (it == entries_.end()) continue;
            *stamp = it->second.stamp;
            return true;
        }
    }

    void Store(const std::wstring& path, unsigned long long stamp, const Snapshot& snap) {
        const auto it = entries_.find(path);
        if (it == entries_.end()) return;
        Entry& e = it->second;
        e.queued = false;
        e.checked = GetTickCount64();
        if (e.stamp != stamp) {   // 查询期间又被改动：重排一次，别把旧答案盖上去
            Enqueue(path, e, e.isFolder);
            return;
        }
        // 图标串也要比：provider 自定义状态可以在同一个 StorageProviderState 下
        // 换图（WPS"上传失败"→"冲突"都是 9），只比 avail/sync 就漏了这种变化，
        // 结果是后台答对了但界面不重绘。
        if (e.snap.avail != snap.avail || e.snap.sync != snap.sync ||
            e.snap.known != snap.known || e.snap.iconRefs != snap.iconRefs)
            ++revision_;
        e.snap = snap;
    }

    void Worker() {
        // **STA**：状态列走 IShellFolder2::GetDetailsEx，文件夹对象有 COM 单元亲和，
        // 只能在 STA 线程上用（MTA 下会被代理，实测拿不到值）。
        // 这条线程没有消息泵 —— 本机实测 36 项连续查询不会卡（shell 对文件系统
        // 文件夹是进程内直调，不走回投）；若将来某家 provider 出现卡死，这里就是
        // 第一嫌疑点，退路是给它加一个 PeekMessage 泵。
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        std::unique_lock<std::mutex> lock(mu_);
        for (;;) {
            std::wstring path;
            unsigned long long stamp = 0;
            if (!TakeOne(&path, &stamp)) {
                if (stop_) break;
                if (!wake_.wait_for(lock, std::chrono::milliseconds(kIdleExitMs),
                                    [this] { return !folderQueue_.empty() || !fileQueue_.empty() || stop_; })) {
                    // 【空闲退出必须在锁内把自己标成"不可 join"】Enqueue 的判断是
                    // `if (worker_.joinable()) { notify; return; }` —— 而 std::thread
                    // 在**线程函数返回后依然 joinable()**。不在这里 detach，退出后
                    // 这个判断永远为真：之后所有条目只入队、没人处理，状态列就永久
                    // 只剩属性位兜底那一档（文件夹与"已水合"文件整片空白，provider
                    // 自定义图标也画不出来）。本机复现：启动后空闲 >5 s 再导航必现。
                    //
                    // 放在锁内做是防丢活：wait_for 返回 false 时队列为空（谓词为假），
                    // 此刻 detach 之后进来的 Enqueue 会看到 joinable()==false 并起新线程。
                    //
                    // 顺序不能反：**先放掉文件夹对象再 detach**。IShellFolder 有单元
                    // 亲和，它是本线程 STA 建的；detach 之后新线程可能立刻起来用
                    // folder_，晚一步 Close 就是两个单元同时在动同一个对象。
                    folder_.Close();
                    worker_.detach();
                    break;
                }
                continue;
            }
            lock.unlock();
            const Snapshot snap = QueryWith(path, &folder_);
            lock.lock();
            Store(path, stamp, snap);
        }
        lock.unlock();
        folder_.Close();
        if (SUCCEEDED(hr)) CoUninitialize();
    }

    std::mutex mu_;
    std::condition_variable wake_;
    std::unordered_map<std::wstring, Entry> entries_;   // 受 mu_ 保护
    // 两条队列而不是一条：文件夹没有属性位兜底，必须排在文件前面（见头文件
    // isFolder 那段）。TakeOne 总是先掏 folderQueue_。
    std::deque<std::wstring> folderQueue_;              // 受 mu_ 保护
    std::deque<std::wstring> fileQueue_;                // 受 mu_ 保护
    std::thread worker_;                                // 受 mu_ 保护（joinable 即活着）
    // 当前目录的文件夹对象。**只由 worker 线程碰**（IShellFolder 有单元亲和），
    // 所以不受 mu_ 保护；换目录时重绑一次。
    cloudsync::ShellFolder folder_;
    unsigned long long revision_ = 0;                   // 受 mu_ 保护
    bool stop_ = false;                                 // 受 mu_ 保护
    std::wstring activeDir_;                            // 受 mu_ 保护（当前视图目录）
    // "属性位变化过"的代数。每次收到文件系统属性通知就 +1，让所有已结算条目
    // 在下次被画到时重查。用代数而不是"立刻扫全目录标脏"：后者在几万项目录里
    // 会把后台线程压死（一项 5 ms），而代数只影响被画到的那几十行。
    unsigned long long forceGen_ = 0;                   // 受 mu_ 保护
};

// 故意泄漏：worker 是 detached 语义的常驻线程，进程退出时可能还在查一项；
// 析构一个它正在用的对象会崩在退出路径上（Pulse 的 Instance() 也是这个取舍）。
Probe& Instance() {
    static Probe* probe = new Probe();
    return *probe;
}

}  // namespace

Sync Classify(unsigned providerState) {
    switch (providerState) {
        case 4:    // PENDING_UPLOAD
        case 5:    // PENDING_DOWNLOAD
        case 6:    // TRANSFERRING
        case 10:   // PENDING_UNSPECIFIED
            return Sync::Syncing;
        case 7:    // ERROR
        case 8:    // WARNING
            return Sync::Error;
        default:
            return Sync::Idle;
    }
}

Snapshot Cached(const std::wstring& path, unsigned long long stamp, bool isFolder) {
    return Instance().Lookup(path, stamp, isFolder);
}

bool DirectoryIsCloud(const std::wstring& dirPath) {
    // 同步一次属性读（~1ms，每个目录一次）。文件夹的云状态**只**在 FOA/FPO 里，
    // 属性位那一层永远看不到它 —— 这是"整目录文件夹状态列空白"的唯一根因。
    const Raw raw = QueryRaw(dirPath);
    if (raw.foa != kMissing) return true;
    return raw.fpo != kMissing && (raw.fpo & kPsCloudFilePlaceholder) != 0;
}

unsigned long long Revision() { return Instance().Revision(); }

void SetActiveDir(const std::wstring& dir) { Instance().SetActiveDir(dir); }

void NoteAttributesChanged() { Instance().NoteAttributesChanged(); }

void InvalidateDir(const std::wstring& dir) { Instance().InvalidateDir(dir); }

void Shutdown() { Instance().Shutdown(); }

}  // namespace cloudsync
