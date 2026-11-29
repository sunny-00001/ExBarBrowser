#include "text_file.h"

#include <windows.h>

#include <cstring>   // memcpy（BOM 分支按字节拷贝，避免未对齐的 wchar_t 读）
#include <mutex>
#include <vector>

#include "str.h"

namespace tf {

// UTF-8 互转的唯一实现在 str.cpp：以前 text_file / ai_api / ai_server / commands
// 各有一份 WideCharToMultiByte 样板，边界条件（空串、非法序列）处理不一致。
std::string ToUtf8(const std::wstring& s) { return str::ToUtf8(s); }

std::wstring FromUtf8(const std::string& s) { return str::FromUtf8(s); }

bool ReadAllBytes(const std::wstring& path, std::string* out) {
    if (!out) return false;
    out->clear();
    // ToExtended：绕过 MAX_PATH(260)。深路径以前在这里直接返回 false，
    // 而调用方把它当成"文件不存在/读不出"。
    HANDLE h = CreateFileW(ToExtended(path).c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || size.QuadPart > (64LL << 20)) {
        CloseHandle(h);
        return false;
    }
    out->resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    bool ok = true;
    if (!out->empty())
        ok = ReadFile(h, &(*out)[0], static_cast<DWORD>(out->size()), &read, nullptr) != FALSE &&
             read == out->size();  // 短读=文件被并发截断，视为失败不交半截数据
    CloseHandle(h);
    if (!ok) out->clear();
    return ok;
}

bool ReadText(const std::wstring& path, std::wstring* out) {
    if (!out) return false;
    std::string bytes;
    if (!ReadAllBytes(path, &bytes)) return false;

    // BOM 分派：三种都要认。以前只认 UTF-8 与 UTF-16LE，UTF-16BE（FE FF）会掉进
    // UTF-8 分支变成整篇乱码 —— 而 Windows 记事本的"Unicode big endian"就是它。
    if (bytes.size() >= 2) {
        const auto b0 = static_cast<unsigned char>(bytes[0]);
        const auto b1 = static_cast<unsigned char>(bytes[1]);
        if (b0 == 0xFF && b1 == 0xFE) {  // UTF-16 LE
            const size_t chars = (bytes.size() - 2) / 2;
            out->assign(chars, L'\0');
            // memcpy 而不是 reinterpret_cast：+2 是奇数偏移时未对齐读在 ARM64 上会崩。
            if (chars) memcpy(&(*out)[0], bytes.data() + 2, chars * sizeof(wchar_t));
            return true;
        }
        if (b0 == 0xFE && b1 == 0xFF) {  // UTF-16 BE：逐 16 位翻转
            const size_t chars = (bytes.size() - 2) / 2;
            out->assign(chars, L'\0');
            for (size_t i = 0; i < chars; ++i) {
                const auto hi = static_cast<unsigned char>(bytes[2 + i * 2]);
                const auto lo = static_cast<unsigned char>(bytes[3 + i * 2]);
                (*out)[i] = static_cast<wchar_t>((hi << 8) | lo);
            }
            return true;
        }
    }

    size_t skip = 0;
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB && static_cast<unsigned char>(bytes[2]) == 0xBF)
        skip = 3;

    // 严格解码：非法 UTF-8 字节序列直接失败，而不是替换成 U+FFFD。
    //
    // 这一步是数据完整性的关键。宽松解码会把 GBK 的"中文"解成 4 个 U+FFFD（实测），
    // 中文名全变 "????"，调用方毫不知情；配合"加载失败当成空书签"就是永久损坏。
    // 读用户文件宁可失败（由 BookmarkStore 的护栏拒绝写盘、由调用方提示），
    // 也不能悄悄改坏它。
    if (!str::FromUtf8Strict(bytes.substr(skip), out)) {
        out->clear();
        return false;
    }
    return true;
}

bool WriteText(const std::wstring& path, const std::wstring& text) {
    // 原子写：先写 <path>.<pid>.tmp，FlushFileBuffers，再 MoveFileEx 替换。
    //
    // 三处都是踩过的坑：
    // ① **tmp 名必须带 pid**。identity.h 的 kMultiInstanceEnv 故意允许双实例；
    //    固定 ".tmp" 时 A 与 B 会共用同一个临时文件 —— B 的 CREATE_ALWAYS 截断
    //    A 正在写的内容，A 的 MoveFileEx 就把 B 的半截数据改名上位。更糟的是
    //    一方失败后 DeleteFileW(tmp) 会删掉对方正在写的文件。
    // ② **必须 FlushFileBuffers**。WriteFile 只进系统缓存就改名，NTFS 日志只保证
    //    元数据顺序；断电后可能出现"文件名已换、内容是 0 字节"。这条链上
    //    settings.json / bookmarks.html / keymap.json / ai-token.txt 全都要走。
    // ③ MoveFileEx 加 MOVEFILE_WRITE_THROUGH，让改名本身也落盘。
    std::string bytes = ToUtf8(text);
    wchar_t suffix[32] = L"";
    swprintf(suffix, 32, L".%lu.tmp", static_cast<unsigned long>(GetCurrentProcessId()));
    const std::wstring tmp = path + suffix;

    HANDLE h = CreateFileW(ToExtended(tmp).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = bytes.empty() ||
              (WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written,
                         nullptr) != FALSE &&
               written == bytes.size());  // 短写（磁盘满）=失败，防半截文件被当成功替换
    if (ok) ok = FlushFileBuffers(h) != FALSE;   // 落盘后再改名，否则断电得到空文件
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(ToExtended(tmp).c_str());
        return false;
    }
    // 【为什么必须重试】MoveFileEx 带 MOVEFILE_REPLACE_EXISTING 替换目标文件时，
    // 只要目标此刻被别的句柄**以不共享删除的方式**打开着，就返回
    // ERROR_ACCESS_DENIED(5) / ERROR_SHARING_VIOLATION(32)。
    // 最常见的来源是**杀软/索引服务对新写入文件的实时扫描** —— 那是毫秒级的
    // 瞬时占用，纯属时机不巧，不是错误。
    //
    // 实测（本机，400 次连续替换）：撞到 1 次，错误码 5，失败率约 0.25%。
    // 单次写一个文件时几乎遇不到，但 Config::Save() 一次要写 **5 个**文件
    // （settings.json + session/history/tabs/window.json），配置回环测试里
    // 每次回环都走一遍 Save —— 850 次替换里总有一次撞上，于是"回环随机失败"
    // 成了一条查不出根因的玄学（失败键每次换一个，看起来像某个键坏了）。
    //
    // 所以这里对"占用类"错误做有限次重试：其余错误码（磁盘满、只读、路径非法…）
    // 立即失败 —— 那些重试也没用，只会拖慢真正的错误暴露。
    for (int attempt = 0;; ++attempt) {
        if (MoveFileExW(ToExtended(tmp).c_str(), ToExtended(path).c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
        const DWORD err = GetLastError();
        if (attempt >= 3 || (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION)) {
            DeleteFileW(ToExtended(tmp).c_str());
            return false;
        }
        // 递增间隔（10/30/70ms）：占用者通常在几十毫秒内松手。
        Sleep(10 + attempt * 20);
    }
}


std::wstring ToExtended(const std::wstring& path) {
    if (path.size() < 2) return path;

    // 幂等：已经加过前缀的直接返回，调用方可以无脑套。
    if (path.rfind(L"\\\\?\\", 0) == 0 || path.rfind(L"\\\\.\\", 0) == 0) return path;

    // 命名空间（shell:、::{GUID}、搜索: 之类）不是文件系统路径 ——
    // 加 \\?\ 前缀会让它彻底打不开，所以原样放过。
    if (path.rfind(L"::", 0) == 0) return path;
    const size_t colon = path.find(L':');
    if (colon != std::wstring::npos && colon > 0) {
        // "C:\..." 是盘符（colon==1 且后面跟分隔符）；其余 "xx:yyy" 视作命名空间。
        const bool driveLetter =
            (colon == 1) && (path.size() == 2 || path[2] == L'\\' || path[2] == L'/');
        if (!driveLetter) return path;
    }

    // 相对路径（不以盘符、也不以分隔符开头）：扩展前缀要求绝对路径，原样返回。
    const bool absolute = (colon == 1) || path[0] == L'\\' || path[0] == L'/';
    if (!absolute) return path;

    // 【必须把 / 换成 \】扩展长度路径**不做任何规范化** —— 这正是它绕开
    // MAX_PATH 与 . / .. 处理的原因，也意味着正斜杠不会被自动转换。
    // 而本工程的路径来源混合（SHGetKnownFolderPath 给反斜杠，用户输入/配置
    // 里可能有正斜杠），不转换就会得到"加了前缀却打不开"的路径。
    std::wstring p = path;
    for (auto& c : p)
        if (c == L'/') c = L'\\';

    // UNC：\\server\share  ->  \\?\UNC\server\share
    if (p.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + p.substr(2);

    return L"\\\\?\\" + p;
}

namespace {

// LineSink 的唯一实例由调用方持有；这把锁保护它的句柄与轮转状态。
//
// 【为什么必须是"进程级单句柄 + 锁"】Windows 不允许重命名仍有打开句柄的
// 文件（CreateFileW 没带 FILE_SHARE_DELETE 时直接失败）。所以只要有第二个
// 持久句柄指着同一个文件，Rotate 就**静默失败** —— 日志从此只涨不转。
// 以前 LineSink 是 thread_local（UI / worker / 钩子各一个句柄），正好踩这个：
// 实测 .1 是 4.06 MB，而主日志能一路涨到 4 MB 以上不转。
//
// 加 FILE_SHARE_DELETE 不是解：那样改名会"成功"，但别的线程的句柄继续写
// 那个已被改名的旧文件（现在是 .1），下一次它轮转时又会把新的小 .log 改名
// 覆盖掉正在写的 .1 —— 丢的是日志内容，比不轮转更糟。
//
// 锁的代价可忽略：日志约 95 行/启动 + 运行期零散几行，一次 WriteFile 是
// 微秒级；被替掉的旧实现是每行一次 CreateFile/Close（1.21 ms/行）。
//
// 【为什么是函数内静态而不是命名空间级变量】跨 TU 的静态初始化顺序未定义：
// 本文件若在 log.cpp 的 `static tf::LineSink sink` 之后才构造，早到的日志就会
// 用上一把未构造的 mutex（UB）。函数内静态由 C++11 保证"首次调用时构造且
// 线程安全"，把顺序问题彻底消掉。
std::mutex& SinkMutex() {
    static std::mutex m;
    return m;
}

// 轮转的唯一实现：把 path 改名成 <path>.1（旧的 .1 被覆盖）。
//
// 【为什么单独抽出来】AppendLine（每次开新句柄，按路径查大小）和
// LineSink::Append（持久句柄，按句柄查大小）查大小的方式不同，但"改名"
// 这一步必须逐字相同 —— 以前它在 log.cpp 与 CommandBus::Audit 里各写一遍，
// 阈值不同、其余一样，改一处忘另一处就是两套行为。现在只剩这一个调用点。
//
// 【调用方必须先关句柄】Windows 不允许重命名仍有打开句柄的文件（没有
// FILE_SHARE_DELETE 时直接失败），而 LineSink 平时一直开着 —— 所以它在
// 调用前先 CloseHandle，下一次写入时重新打开。
//
// 【`.1` 必须内联在这个调用里】check_components 的「日志轮转」判据是
// `MoveFileExW?\([^;]*\.1` —— 把 `path + L".1"` 提成一个变量，那条语句里就
// 没有 `.1` 了，规则从此 0 命中：看着绿，实际任何地方照抄这段都逃得掉。
// （以前靠"把 `.1` 挪到上一行"骗过检查器，是同一个假修的另一种写法。）
void Rotate(const std::wstring& path) {
    MoveFileExW(ToExtended(path).c_str(), ToExtended(path + L".1").c_str(),
                MOVEFILE_REPLACE_EXISTING);
}

// 超阈值才转（路径版：给"每行都关句柄"的 AppendLine 用）。
void RotateIfOver(const std::wstring& path, unsigned long long rotateAtBytes) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(ToExtended(path).c_str(), GetFileExInfoStandard, &fad) &&
        ((static_cast<unsigned long long>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow) >
            rotateAtBytes)
        Rotate(path);
}

}  // namespace

bool AppendLine(const std::wstring& path, const std::string& bytes,
                unsigned long long rotateAtBytes, int checkEveryN) {
    // 轮转：每 checkEveryN 次调用查一次大小，超阈值改名为 <path>.1（只留一份）。
    //
    // 用函数内 static 计数（不是成员）：本函数是纯 IO 工具，不知道调用方是谁；
    // 每个 path 各自的"查了几次"并不重要 —— 差几次不影响正确性，只是检查频率。
    static int sinceCheck = 0;
    if (checkEveryN > 0 && ++sinceCheck >= checkEveryN) {
        sinceCheck = 0;
        RotateIfOver(path, rotateAtBytes);
    }

    HANDLE h = CreateFileW(ToExtended(path).c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = bytes.empty() ||
                    (WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written,
                               nullptr) != FALSE &&
                     written == bytes.size());
    CloseHandle(h);
    return ok;
}

LineSink::~LineSink() {
    if (h_) CloseHandle(static_cast<HANDLE>(h_));
}

bool LineSink::Append(const std::wstring& path, const std::string& bytes,
                      unsigned long long rotateAtBytes, int checkEveryN) {
    // 【调用方必须保证只有一个 LineSink 实例】多实例 = 多句柄 = Rotate 必然
    // 失败（见 SinkMutex 处的说明）。锁只防多线程，防不了多实例。
    std::lock_guard<std::mutex> lk(SinkMutex());
    // 路径变了（%TEMP% 被改 / 多实例共进程）就换文件。正常情况下永远不变，
    // 但句柄绑的是具体路径，不判就会一直往旧文件里写。
    if (h_ && path_ != path) {
        CloseHandle(static_cast<HANDLE>(h_));
        h_ = nullptr;
    }
    if (!h_) {
        HANDLE h = CreateFileW(ToExtended(path).c_str(), FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        h_ = h;
        path_ = path;
        sinceCheck_ = 0;
        sinceFlush_ = 0;
    }
    HANDLE h = static_cast<HANDLE>(h_);

    DWORD written = 0;
    const bool ok = bytes.empty() ||
                    (WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written,
                               nullptr) != FALSE &&
                     written == bytes.size());

    // 每 32 行刷一次盘：崩溃最多丢 32 行，省掉的却是每行一次 FlushFileBuffers
    // —— 那才是持久句柄里真正贵的部分，不刷就只是一次内存拷贝。
    if (++sinceFlush_ >= 32) {
        sinceFlush_ = 0;
        FlushFileBuffers(h);
    }

    // 轮转：每 checkEveryN 行查一次大小，超阈值改名成 .1（只留一份）。
    // 按句柄查（GetFileSizeEx）比按路径查更准：路径可能已被外部替换。
    // 要改名就得先关句柄，关掉后下一次 Append 会自动重开。
    if (checkEveryN > 0 && ++sinceCheck_ >= checkEveryN) {
        sinceCheck_ = 0;
        LARGE_INTEGER sz{};
        if (GetFileSizeEx(h, &sz) && sz.QuadPart > static_cast<LONGLONG>(rotateAtBytes)) {
            CloseHandle(h);
            h_ = nullptr;
            Rotate(path);
        }
    }
    return ok;
}

bool Exists(const std::wstring& path) {
    return GetFileAttributesW(ToExtended(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool IsDirectory(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(ToExtended(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

// 文件最后写入时间（十进制 Unix 秒）。
//
// FILETIME 是 1601-01-01 起、100ns 为单位；Unix 是 1970-01-01 起、秒为单位，
// 两者相差 11644473600 秒 —— 这个偏移是常数，直接减即可，不用换算成 SYSTEMTIME
// 再换回来（那一步会引入时区误差：FILETIME 本身是 UTC，不是本地时间）。
std::wstring FileMtimeUnix(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (!GetFileAttributesExW(ToExtended(path).c_str(), GetFileExInfoStandard, &attr))
        return L"";
    ULARGE_INTEGER ticks;
    ticks.LowPart = attr.ftLastWriteTime.dwLowDateTime;
    ticks.HighPart = attr.ftLastWriteTime.dwHighDateTime;
    constexpr unsigned long long kEpochOffset = 116444736000000000ULL;  // 秒 → 100ns
    constexpr unsigned long long kTicksPerSecond = 10000000ULL;
    if (ticks.QuadPart < kEpochOffset) return L"";
    return std::to_wstring((ticks.QuadPart - kEpochOffset) / kTicksPerSecond);
}

bool EnsureDir(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(ToExtended(path).c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring parent = path;
    size_t slash = parent.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2) EnsureDir(parent.substr(0, slash));
    // 每个文件 API 都要过 ToExtended；以前这里漏了，深目录下 EnsureDir 成功
    // 但 CopyFileIfMissing 静默失败（>260 字符路径直接被系统拒绝）。
    return CreateDirectoryW(ToExtended(path).c_str(), nullptr) != FALSE;
}

bool CopyFileIfMissing(const std::wstring& from, const std::wstring& to) {
    if (Exists(to)) return true;
    if (!Exists(from)) return false;
    return CopyFileW(ToExtended(from).c_str(), ToExtended(to).c_str(), TRUE) != FALSE;
}


std::wstring ExeDir() {
    wchar_t buf[MAX_PATH * 2] = L"";
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(_countof(buf)));
    if (n == 0) return std::wstring();
    std::wstring s(buf, n);
    size_t slash = s.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : s.substr(0, slash);
}

std::wstring Join(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    wchar_t tail = a.back();
    if (tail == L'\\' || tail == L'/') return a + b;
    return a + L"\\" + b;
}

std::wstring FileName(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

}  // namespace tf
