// 自绘文件列表的目录变更监听：目录内容被外部改动就重枚举。
//
// 【为什么需要】自绘层是**快照式**枚举（LoadItems 一次读完），不像 shell 的
// DefView 会自己吃 shell 通知做增量更新。没有监听时，外部程序在本目录里
// 新建/删除/改名/写入之后，列表要等到下一次换目录才更新 —— 用户看到的是
// "文件明明已经在那儿了，列表里却没有"，接着按 F5 才出现。拖放落地后这个
// 缺口更明显：拖出去一项，目标目录那边完全是别人（explorer）在动。
//
// 【为什么用 FindFirstChangeNotification 而不是 ReadDirectoryChangesW】
// 拿到变化后我们是**整表重枚举**（保留滚动位置与选中），不需要知道"哪个文件
// 变了"。ReadDirectoryChangesW 要多维护重叠 I/O、缓冲区、字节偏移拼包，换来的
// 只有"可能做增量更新"——在几千项量级上增量反而更慢（还得重排序）。而
// FindFirstChangeNotification 与 nav_pane_root_watch.cpp 的目录监听同源，
// 出问题只看一处范式。真需要增量时再换，届时"哪一项变了"才有价值。
//
// 【两条通道，两种处置】内容变化（名/大小/写入时间）走整表重枚举；属性位变化
// 只作废云状态缓存并重绘状态列 —— 后者极其频繁（云盘每次水合/脱水都一批），
// 并进内容通道会让滚动位置和选中被反复打回。见下面的 kContentFilter / kAttrsFilter。
//
// 【线程模型】一个控件一条线程（双栏 = 两条）。线程只做三件事：等事件、
// 换目标目录、往控件窗口 PostMessage；**绝不碰 UI 状态**（与 nav_pane_root.h
// 的 Prefetch* 同一纪律）。目录是可热切换的：导航时只 SetEvent 让它换句柄，
// 不重建线程 —— 否则按住导航树方向键连翻目录，会变成"每次导航建/销一条线程"。
#include "custom_file_list.h"

#include "log.h"

#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace {

// 内容变化：增删改名 / 大小 / 最后写入 —— 需要整表重枚举。
constexpr DWORD kContentFilter =
    FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
    FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;

// 属性位变化：云盘的"释放空间 / 固定 / 取消固定"**只动这一位**，名字、大小、
// 写入时间全都不变。漏掉它，那三种操作之后一条通知都收不到，状态列图标就永远
// 停在旧值 —— 这正是"释放空间后图标没变"的根因。
//
// 【为什么单独一条通道而不是并进上面那组】属性变化极其频繁（云盘每完成一次
// 水合/脱水就一批），并进内容通道会变成"每次属性变化都整表重枚举"，滚动位置和
// 选中都会被反复打回。属性变化只影响状态列，走轻量路径：作废探针缓存 + 只重绘
// 状态列。取证见 tmp_probe/probe_attrnotify2.py（attrib +H/+R/+P 只让这一组响，
// 追加写入只让写入时间/大小响 —— 两组确实互不重叠）。
constexpr DWORD kAttrsFilter = FILE_NOTIFY_CHANGE_ATTRIBUTES;

class DirWatcher {
public:
    ~DirWatcher() { Stop(); }

    bool Start(HWND notify) {
        if (thread_.joinable()) return true;
        notify_ = notify;
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);   // 手动复位：一次置位永久退出
        cmd_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);    // 自动复位：攒着也没用
        if (!stop_ || !cmd_) {
            Stop();
            return false;
        }
        thread_ = std::thread([this] { Loop(); });
        return true;
    }

    // 换监听目录；空串 = 暂停（不可枚举的路径、或用户关了自绘列表）。
    void Retarget(const std::wstring& dir) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (dir == target_) return;
            target_ = dir;
        }
        if (cmd_) SetEvent(cmd_);
    }

    void Stop() {
        if (stop_) SetEvent(stop_);
        if (thread_.joinable()) thread_.join();   // 线程只在 Wait 上阻塞，置位后立刻返回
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
    static HANDLE OpenWatch(const std::wstring& dir, DWORD filter) {
        const HANDLE h = FindFirstChangeNotificationW(dir.c_str(), FALSE, filter);
        if (h == INVALID_HANDLE_VALUE) {
            // 无权限/目录刚被删：不监听即可，列表照常显示（只是不会自动刷新）。
            LogDbg(L"[customlist] 无法监听目录 %s filter=0x%lx err=%lu", dir.c_str(), filter,
                   GetLastError());
        }
        return h;
    }

    void Post(UINT msg) {
        // PostMessage 是线程安全的，且不会阻塞在本线程上。
        // 窗口已销毁时 IsWindow 为假 —— 正常情况下走不到（Detach 先
        // join 再 DestroyWindow），这里是兜底。
        if (notify_ && IsWindow(notify_)) PostMessageW(notify_, msg, 0, 0);
    }

    void Loop() {
        HANDLE content = INVALID_HANDLE_VALUE;
        HANDLE attrs = INVALID_HANDLE_VALUE;
        std::wstring cur;
        for (;;) {
            // 句柄必须**连续摆放**：中间留空洞会让下标与 n 对不上，
            // 于是 WaitForMultipleObjects 永远等不到属性位那一路。
            HANDLE waits[4];
            waits[0] = stop_;
            waits[1] = cmd_;
            DWORD n = 2;
            DWORD contentIdx = 0;
            DWORD attrsIdx = 0;
            if (content != INVALID_HANDLE_VALUE) {
                contentIdx = n;
                waits[n++] = content;
            }
            if (attrs != INVALID_HANDLE_VALUE) {
                attrsIdx = n;
                waits[n++] = attrs;
            }

            const DWORD w = WaitForMultipleObjects(n, waits, FALSE, INFINITE);
            if (w == WAIT_OBJECT_0) break;                        // 停止
            if (w == WAIT_OBJECT_0 + 1) {                          // 目标变了
                std::wstring want;
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    want = target_;
                }
                if (want != cur) {
                    if (content != INVALID_HANDLE_VALUE) {
                        FindCloseChangeNotification(content);
                        content = INVALID_HANDLE_VALUE;
                    }
                    if (attrs != INVALID_HANDLE_VALUE) {
                        FindCloseChangeNotification(attrs);
                        attrs = INVALID_HANDLE_VALUE;
                    }
                    cur = want;
                    if (!cur.empty()) {
                        content = OpenWatch(cur, kContentFilter);
                        attrs = OpenWatch(cur, kAttrsFilter);
                    }
                }
                continue;
            }
            // 通知是一次性的：取走之后必须续上，否则只报第一次。
            if (contentIdx && w == WAIT_OBJECT_0 + contentIdx) {
                FindNextChangeNotification(content);
                Post(kMsgCustomListDirChanged);
                continue;
            }
            if (attrsIdx && w == WAIT_OBJECT_0 + attrsIdx) {
                FindNextChangeNotification(attrs);
                Post(kMsgCustomListDirAttrs);
                continue;
            }
            // WAIT_FAILED / WAIT_ABANDONED：别空转烧 CPU，歇一下重来。
            LogDbg(L"[customlist] 目录监听 Wait 失败 %lu",
                   static_cast<unsigned long>(w));
            Sleep(300);
        }
        if (content != INVALID_HANDLE_VALUE) FindCloseChangeNotification(content);
        if (attrs != INVALID_HANDLE_VALUE) FindCloseChangeNotification(attrs);
    }

    HWND notify_ = nullptr;
    HANDLE stop_ = nullptr;
    HANDLE cmd_ = nullptr;
    std::thread thread_;
    std::mutex mu_;
    std::wstring target_;   // 受 mu_ 保护
};

// 一个窗口一个监听器。用 map 而不是全局单例：双栏下两个窗格各有一个自绘
// 列表，单例会让第二个窗格把第一个的监听顶掉（与 custom_file_list_drop.cpp
// 的 Registry 同理由）。只在 UI 线程读写，所以不需要额外的锁。
std::map<HWND, std::unique_ptr<DirWatcher>>& Registry() {
    static std::map<HWND, std::unique_ptr<DirWatcher>> m;
    return m;
}

}  // namespace

bool CustomFileListWatchAttach(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    auto& m = Registry();
    if (m.find(hwnd) != m.end()) return true;
    auto w = std::make_unique<DirWatcher>();
    if (!w->Start(hwnd)) {
        LogDbg(L"[customlist] 目录监听启动失败，列表不会自动刷新");
        return false;
    }
    m[hwnd] = std::move(w);
    return true;
}

void CustomFileListWatchRetarget(HWND hwnd, const std::wstring& dir) {
    const auto it = Registry().find(hwnd);
    if (it != Registry().end()) it->second->Retarget(dir);
}

void CustomFileListWatchDetach(HWND hwnd) {
    const auto it = Registry().find(hwnd);
    if (it == Registry().end()) return;
    // 先 join 再让调用方销毁窗口：join 之后不会再有 PostMessage 投进来，
    // 于是不存在"消息落在已回收的 HWND 上"的窗口（句柄会被系统复用）。
    it->second->Stop();
    Registry().erase(it);
}
