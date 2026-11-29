#include "file_type_cache.h"

#include "common.h"  // SHGetFileInfoW / SHFILEINFOW

#include <cwctype>
#include <unordered_map>

namespace ftype {
namespace {

// 该扩展名的显示名该怎么算。kStripUnknown 是"反推不出来"，不是"还没查过"。
constexpr int kStripUnknown = -1;
constexpr int kStripNo = 0;
constexpr int kStripYes = 1;

struct Entry {
    std::wstring typeName;
    int strip = kStripUnknown;
};

// 上限只为防病态输入（真实扩展名种类数是几十到几百）。超了整池清空。
// 与 ico::Cached 的"只增不减"不同：这里的值是可重算的纯字符串，没有借出的
// 句柄，清池不会让任何人悬空 —— 代价只是下一次重新问一遍 shell。
constexpr std::size_t kMaxEntries = 512;

// 【两个口径必须分开】点在第 0 位（".gitignore"）时：
//   · 类型名按扩展名算 —— shell 给的是 "GITIGNORE 文件"，所以键要用 ".gitignore"；
//   · 显示名不剥 —— shell 原样返回 ".gitignore"。
// 早先把两者都按"首点不算扩展名"处理，结果 .gitignore 与真正无扩展名的 noext
// 撞进同一个键，noext 被安上了 "GITIGNORE 文件" 的类型名（实测差异项）。
std::wstring ExtKey(const std::wstring& rawName) {
    const std::size_t dot = rawName.find_last_of(L'.');
    if (dot == std::wstring::npos) return std::wstring();
    std::wstring e = rawName.substr(dot);
    // 大小写归一：README.TXT 与 readme.txt 在 shell 眼里是同一个类型。
    for (wchar_t& c : e) c = static_cast<wchar_t>(towlower(c));
    return e;
}

std::wstring StripLastExt(const std::wstring& rawName) {
    const std::size_t dot = rawName.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return rawName;  // 首点：不剥
    return rawName.substr(0, dot);
}

// 拿 shell 的实际输出反推派生方式。display 与 rawName 都是同一份原件，比较可以
// 用精确相等（不做大小写折叠）—— 越严格越容易落到 kStripUnknown，也就越安全。
int DeriveStrip(const std::wstring& rawName, const std::wstring& display) {
    if (display == rawName) return kStripNo;
    const std::wstring stem = StripLastExt(rawName);
    if (stem != rawName && display == stem) return kStripYes;
    return kStripUnknown;
}

std::unordered_map<std::wstring, Entry>& Cache() {
    static std::unordered_map<std::wstring, Entry> cache;
    return cache;
}

// 文件夹不参与扩展名：目录的类型名恒为 shell 的"文件夹"、显示名恒为原名，
// 所以所有目录共用同一个键。
std::wstring MakeKey(const std::wstring& ext, bool isFolder, bool showExtensions) {
    std::wstring k = isFolder ? std::wstring(L"<dir>") : ext;
    k += showExtensions ? L"|ext-on" : L"|ext-off";
    return k;
}

// 只用扩展名问 shell。合成短名 "x" + ext 配 SHGFI_USEFILEATTRIBUTES：带这个标志时
// shell **完全不碰文件系统**，纯按注册表里的扩展名注册信息回答 —— 于是路径深度、
// 文件是否存在、有没有权限，都不影响结果。
//
// 【什么时候用它】真实路径那一次没拿到可信答复时（ret=0，或深路径保险）。实测
// 它对同一扩展名给出的类型名与"剥不剥扩展名"的决定，与真实短路径的答复**完全一致**
// （.txt/.md/.gitignore/.unknownext/无扩展名/.lnk/.exe 七组 7/7 相同；取证记录见
// docs/CUSTOM-FILE-LIST-2026-11-29.md §13.7）——所以这不是"猜"，是换个更稳的问法。
struct ExtProbe {
    std::wstring typeName;
    bool strip = false;  // 探针名末尾的扩展名被 shell 剥掉了吗
    bool ok = false;
};

ExtProbe ProbeByExt(const std::wstring& ext) {
    ExtProbe r;
    const std::wstring probeName = L"x" + ext;  // ext 为空 ⇒ "x"（无扩展名的项）
    SHFILEINFOW sfi{};
    if (!SHGetFileInfoW(probeName.c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                        SHGFI_USEFILEATTRIBUTES | SHGFI_TYPENAME | SHGFI_DISPLAYNAME))
        return r;
    r.ok = true;
    r.typeName = sfi.szTypeName;
    // 显示名是对**探针名**的回答，不能当本项的名字用；只取"剥不剥"这一个决定。
    r.strip = sfi.szDisplayName[0] != 0 && wcscmp(sfi.szDisplayName, probeName.c_str()) != 0;
    return r;
}

}  // namespace

void Resolve(const std::wstring& path, const std::wstring& rawName, bool isFolder,
             bool showExtensions, Info* out) {
    if (!out) return;
    const std::wstring ext = isFolder ? std::wstring() : ExtKey(rawName);
    const std::wstring key = MakeKey(ext, isFolder, showExtensions);
    auto& cache = Cache();
    const auto found = cache.find(key);

    // 命中且派生方式已知 ⇒ 零 shell 调用。这是本模块存在的全部理由。
    if (found != cache.end() && found->second.strip != kStripUnknown) {
        const Entry& e = found->second;
        out->type = e.typeName;
        out->name = (e.strip == kStripYes) ? StripLastExt(rawName) : rawName;
        return;
    }

    // 未命中，或该扩展名的显示名反推不出来（会一直走这里，这是有意的降级）。
    out->type.clear();
    out->name = rawName;
    // 【深路径这一条要按实测说，别按传言说】2026-11-29 15:20 用 ctypes 直调
    // SHGetFileInfoW 做了四组矩阵（短/长 × 存在/不存在，深路径经 `\\?\` 真建出文件）：
    //     短 存在 → ret=1 正确；短 不存在 → ret=0
    //     长 266/395 字符 存在 → ret=1 **正确**；长 不存在 → ret=0
    // 即在本机（Win11）**没有**"深路径返回垃圾值"这回事（文档 §5.2.6 那份实测
    // 的"此电脑/系统文件夹"在此不可复现，多半是当时那条深路径根本没建成 ⇒ 走的是
    // 不存在分支）。所以这里**不拿长度当判据**去换路 —— 那是在修一个不存在的 bug。
    //
    // 真正可复现的失败形态是 ret=0（shell 拒绝：路径不存在 / 无权限 / 不认的前缀）。
    // 此时老代码给的是兜底"文件"，而"类型名只取决于扩展名"这条事实仍然成立 ⇒
    // 用合成短名再问一次，拿得到就比"文件"准。深路径仍保留一道保险：万一某台机器
    // 真按 MAX_PATH 截断，ret=0 之外还可能给出错值，此时走同一条合成名路径。
    const bool deep = path.size() >= MAX_PATH;
    bool asked = false;
    if (!deep) {
        SHFILEINFOW sfi{};
        // 【必须用裸路径】SHGetFileInfoW **不认** `\\?\` 前缀：传扩展路径时它每次都返回
        // 0（实测 ret=0、szTypeName / szDisplayName 全空）。后果不是"深路径取不到"，
        // 而是**全部**取不到 —— 类型列恒为兜底的"文件"、显示名恒等于原名、「隐藏已知
        // 文件类型的扩展名」对自绘列表完全无效。这里曾经无脑套 tf::ToExtended，正是
        // 踩了这一条（icon_resolve.cpp 用的是裸路径，所以图标一直是对的）。
        if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi),
                           SHGFI_TYPENAME | SHGFI_DISPLAYNAME)) {
            asked = true;
            if (sfi.szDisplayName[0]) out->name = sfi.szDisplayName;
            if (sfi.szTypeName[0]) out->type = sfi.szTypeName;
        }
    }
    if (!asked) {
        if (isFolder) {
            // 目录：类型名恒为"文件夹"、显示名恒为原名 —— 这两条是已知事实，不必
            // 为深路径去问一个必然给垃圾的 API。
            out->name = rawName;
        } else {
            const ExtProbe probe = ProbeByExt(ext);
            if (probe.ok) {
                if (!probe.typeName.empty()) out->type = probe.typeName;
                // 探针说"剥"就按**本项的真名**剥：StripLastExt 对 ".gitignore" 这类
                // 首点名字不剥，与 shell 对这类名字的口径一致（键仍按扩展名分开）。
                if (probe.strip) out->name = StripLastExt(rawName);
            }
        }
    }
    if (out->type.empty()) out->type = isFolder ? L"文件夹" : L"文件";

    // 每个键只在第一次（以及"不可派生"的键的每一次）走到这里 —— 所以这行日志的
    // 条数**就是**这一轮枚举真正问过 shell 的次数。目录变大而条数不变，就说明
    // 缓存按预期生效了；条数跟着项数涨，说明那个扩展名落进了 kStripUnknown。
    LogDbg(L"[ftype] shell ext=%s strip=%d name=%s", ext.c_str(),
           DeriveStrip(rawName, out->name), out->name.c_str());

    // 只有"第一次见到这个键"才落条目：已经标成 kStripUnknown 的键不再改写，
    // 否则某一项恰好能被反推（比如同扩展名里名字更短的）会把整族又变成可派生。
    if (found == cache.end()) {
        if (cache.size() >= kMaxEntries) cache.clear();
        Entry e;
        e.typeName = out->type;
        e.strip = DeriveStrip(rawName, out->name);
        cache.emplace(key, std::move(e));
    }
}

std::size_t ClearCache() {
    auto& cache = Cache();
    const std::size_t n = cache.size();
    cache.clear();
    return n;
}

}  // namespace ftype
