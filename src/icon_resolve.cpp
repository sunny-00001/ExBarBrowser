// 统一图标识别实现（移植自 Exbar.cpp 的 NormalizeShellPath / ShellGuidFromParsing /
// VirtualNameMap / ResolveShellPath / IconFromLocation / LoadDefaultIconForGuid /
// GetPathIcon）。只保留通用链路，去掉 OpenList/Everything 专属品牌图标分支。
#include "icon_resolve.h"

#include <unordered_map>

#include <commoncontrols.h>

#include "ui_draw.h"
#include "text_file.h"

namespace ico {
namespace {

// "shell:::{GUID}" → "::{GUID}"。NSE 的 FORPARSING 报的是前者，本工程其余部分
// （"::{" 前缀判定、PIDL 解析）一律按后者写，必须在这里统一收口。
std::wstring NormalizeShellPath(const std::wstring& s) {
    // ⚠ substr(8)："shell:::" 共 8 个字符（substr(7) 会砍出三冒号，解析必失败）。
    if (s.rfind(L"shell:::", 0) == 0) return std::wstring(L"::") + s.substr(8);
    return s;
}

// 从 "::{GUID}[...]" 取 "{GUID}" 段；非花括号命名空间返回空。
std::wstring ShellGuidFromParsing(const std::wstring& s) {
    if (s.rfind(L"::{", 0) != 0) return {};
    size_t end = s.find(L'}', 3);
    if (end == std::wstring::npos) return {};
    return s.substr(2, end - 1);
}

// 友好显示名 → 解析串。桌面命名空间种子：Explorer 的此电脑/回收站等没有文件
// 系统路径，UI 里存的是 SIGDN_NORMALDISPLAY 文本，回喂 SHParseDisplayName 会失败，
// 靠这张表把它们映射回 "::{GUID}" 才能取到图标。
std::unordered_map<std::wstring, std::wstring>& VirtualNameMap() {
    static std::unordered_map<std::wstring, std::wstring> m;
    return m;
}

void EnsureVirtualNameMap(bool force = false) {
    static bool seeded = false;
    if (seeded && !force) return;
    seeded = true;
    IShellFolder* pd = nullptr;
    if (FAILED(SHGetDesktopFolder(&pd)) || !pd) return;
    IEnumIDList* pe = nullptr;
    if (SUCCEEDED(pd->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_INCLUDEHIDDEN, &pe)) &&
        pe) {
        PIDLIST_ABSOLUTE child = nullptr;  // desktop-rooted => 已是绝对 PIDL
        while (pe->Next(1, &child, nullptr) == S_OK && child) {
            LPWSTR nm = nullptr, ps = nullptr;
            if (SUCCEEDED(SHGetNameFromIDList(child, SIGDN_NORMALDISPLAY, &nm)) && nm &&
                SUCCEEDED(SHGetNameFromIDList(child, SIGDN_DESKTOPABSOLUTEPARSING, &ps)) &&
                ps) {
                if (VirtualNameMap().find(nm) == VirtualNameMap().end())
                    VirtualNameMap()[nm] = ps;
            }
            if (nm) CoTaskMemFree(nm);
            if (ps) CoTaskMemFree(ps);
            CoTaskMemFree(child);
        }
        pe->Release();
    }
    pd->Release();
}

// 存储路径 → SHParseDisplayName/SHGetFileInfo 能解析的串：
//   "::{...}" 与真实文件系统路径原样通过；友好显示名（"此电脑"）映射回解析串。
std::wstring ResolveShellPath(const std::wstring& s) {
    if (s.empty()) return s;
    std::wstring n = NormalizeShellPath(s);
    if (n.rfind(L"::{", 0) == 0) return n;  // 已是规范解析串
    // 只有"看起来像名字"（无路径分隔符、非盘符）才需要虚拟名映射；普通路径原样返回。
    bool looksLikeName =
        n.find(L'\\') == std::wstring::npos && !(n.size() >= 2 && n[1] == L':');
    if (!looksLikeName) return n;
    EnsureVirtualNameMap();
    auto it = VirtualNameMap().find(n);
    if (it != VirtualNameMap().end()) return NormalizeShellPath(it->second);
    // 映射未命中：自定义命名空间可能在首次种子后才注册，强制重扫一次桌面（仅一次）。
    static bool reseeded = false;
    if (!reseeded) {
        reseeded = true;
        EnsureVirtualNameMap(true);
        it = VirtualNameMap().find(n);
        if (it != VirtualNameMap().end()) return NormalizeShellPath(it->second);
    }
    return n;
}

// 导航期登记的权威显示名。键统一小写 + 规范化，且只按命名空间**根**存：
// "::{GUID}\子项" 的子项名来自 ShellView 的行文本，不该污染根名。
std::unordered_map<std::wstring, std::wstring>& DisplayAuthority() {
    static std::unordered_map<std::wstring, std::wstring> m;
    return m;
}

std::wstring DisplayKey(const std::wstring& path) {
    return str::Lower(nav::Normalize(NormalizeShellPath(path)));
}

// shell:RecycleBinFolder 这类别名先解析成 PidlName 给的 "::{GUID}"；
// 其余输入（文件系统路径、已经是 "::{...}" 的解析串）保持 ResolveShellPath 的口径。
std::wstring CanonicalParsing(const std::wstring& pathOrName) {
    std::wstring n = ResolveShellPath(pathOrName);
    if (n.empty() || n.rfind(L"shell:", 0) != 0) return n;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(n.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) return n;
    const std::wstring canonical = NormalizeShellPath(PidlName(pidl));
    CoTaskMemFree(pidl);
    return canonical.empty() ? n : canonical;
}

// "@%SystemRoot%\system32\shell32.dll,-8964" 里的环境变量必须先展开：
// SHLoadIndirectString 不会替我们展开，直接传原串只会得到空名。
// ExpandEnvironment 的实现已提升到 icon_resolve.h（地址栏也要用同一份语义）。

std::wstring RegString(HKEY hive, const std::wstring& subkey, const wchar_t* value) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(hive, subkey.c_str(), 0, KEY_READ, &hk) != ERROR_SUCCESS) return {};
    wchar_t buf[2048] = {};
    DWORD len = sizeof(buf);
    const LONG r = RegQueryValueExW(hk, value, nullptr, nullptr, reinterpret_cast<LPBYTE>(buf), &len);
    RegCloseKey(hk);
    if (r != ERROR_SUCCESS || !buf[0]) return {};
    return buf;
}

// HKCR\CLSID\{GUID}\LocalizedString 是系统命名空间真正的本地化名来源：
// SIGDN_NORMALDISPLAY / IShellItem::GetDisplayName 对 "::{GUID}" 在部分系统上
// 会成功返回空串（实测此电脑/回收站），不能靠它们做兜底。
std::wstring LocalizedNameFromGuid(const std::wstring& guid) {
    const std::wstring raw = RegString(HKEY_CLASSES_ROOT, L"CLSID\\" + guid, L"LocalizedString");
    if (raw.empty()) return {};
    wchar_t out[512] = {};
    if (SUCCEEDED(SHLoadIndirectString(ExpandEnvironment(raw).c_str(), out, _countof(out),
                                       nullptr)) &&
        out[0])
        return out;
    return {};
}

std::wstring DefaultNameFromGuid(const std::wstring& guid) {
    return RegString(HKEY_CLASSES_ROOT, L"CLSID\\" + guid, nullptr);
}

// 从导航解析串里拆出根与子项后缀："{GUID}" 之后的部分原样保留，
// 只替换根的名字（第三方 NSE 也可能有 "::{GUID}\子项" 形式的历史条目）。
void SplitNamespaceRoot(const std::wstring& path, std::wstring* root, std::wstring* suffix) {
    *root = path;
    suffix->clear();
    if (path.rfind(L"::{", 0) != 0) return;
    const size_t close = path.find(L'}', 3);
    if (close == std::wstring::npos) return;
    *root = path.substr(0, close + 1);
    *suffix = path.substr(close + 1);
}

// 从 icon 路径+索引加载 HICON；small 决定填哪个尺寸槽（ExtractIconExW 的大/小是两个出参）。
HICON IconFromLocation(const wchar_t* iconPath, int idx, bool small) {
    if (!iconPath || !*iconPath) return nullptr;
    int px = GetSystemMetrics(small ? SM_CXSMICON : SM_CXICON);
    HICON h = nullptr;
    if (ExtractIconExW(iconPath, idx, small ? nullptr : &h, small ? &h : nullptr, 1) > 0 && h)
        return h;
    if (GetFileAttributesW(tf::ToExtended(iconPath).c_str()) != INVALID_FILE_ATTRIBUTES)
        h = (HICON)LoadImageW(nullptr, iconPath, IMAGE_ICON, px, px, LR_LOADFROMFILE);
    return h;
}

// 读命名空间声明的图标："CLSID\{GUID}\DefaultIcon"。guid 必须带花括号。
// 没有可加载图标时返回 nullptr（不分配），调用方可继续退 PIDL / stock 图标。
HICON LoadDefaultIconForGuid(const std::wstring& guid, bool small) {
    std::wstring subkey = L"CLSID\\" + guid + L"\\DefaultIcon";
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, subkey.c_str(), 0, KEY_READ, &hk) != ERROR_SUCCESS)
        return nullptr;
    wchar_t val[MAX_PATH] = {};
    DWORD vlen = sizeof(val);
    HICON hIcon = nullptr;
    if (RegQueryValueExW(hk, nullptr, nullptr, nullptr, (LPBYTE)val, &vlen) == ERROR_SUCCESS &&
        val[0]) {
        wchar_t iconPath[MAX_PATH] = {};
        int idx = -1;
        if (wchar_t* comma = wcsrchr(val, L',')) {
            *comma = 0;
            idx = _wtoi(comma + 1);
            wcscpy_s(iconPath, val);
        } else {
            wcscpy_s(iconPath, val);
        }
        hIcon = IconFromLocation(iconPath, idx, small);
    }
    RegCloseKey(hk);
    return hIcon;
}

// 路径 → HICON：exbar.cpp GetPathIcon 的通用链路。
// overlay 非空时同时写回覆盖图标索引（SHGFI_OVERLAYINDEX 的高 8 位）。
// 【为什么合并成一次调用】实测加这一个标志只多 0.37 ms/项，而分开查是 1.4 ms/项；
// 而且覆盖索引只有带 SHGFI_ICON 的调用才给（SHGFI_SYSICONINDEX|OVERLAYINDEX 对
// 全部项返回 0），所以没有更便宜的第二条路。
// 注意**不加** SHGFI_ADDOVERLAYS：徽标要由状态列单独画，烘焙进基图标会画两次。
HICON GetPathIcon(const std::wstring& rawPath, bool small, int* overlay) {
    if (overlay) *overlay = 0;
    std::wstring resolved = ResolveShellPath(rawPath);
    const wchar_t* path = resolved.c_str();
    SHFILEINFOW sfi = {};
    DWORD flags = SHGFI_ICON | (small ? SHGFI_SMALLICON : SHGFI_LARGEICON) | SHGFI_OVERLAYINDEX;

    if (path && wcsncmp(path, L"::{", 3) == 0) {
        // 虚拟 shell 命名空间（此电脑/回收站/网络/库/快速访问…）：
        // "::{GUID}[\子项]" 不是文件系统路径，转 PIDL 取每命名空间准确图标。
        std::wstring guid = ShellGuidFromParsing(path);
        // 区分命名空间**根**与其中的**子项**：根给命名空间标识图标，子项给条目
        // 图标（虚拟子项全是目录，直接系统文件夹图标，避开串解析不稳/回退成根图标）。
        std::wstring ws(path);
        size_t closeBr = ws.find(L'}');
        bool isRootNs = (closeBr != std::wstring::npos);
        for (size_t k = (isRootNs ? closeBr + 1 : 0); isRootNs && k < ws.size(); ++k)
            if (ws[k] != L'\\' && ws[k] != L'/') isRootNs = false;
        if (!isRootNs && !guid.empty()) {
            // 命名空间子项：系统文件夹图标。
            if (HICON h = ui::StockIcon(SIID_FOLDER, small)) return h;
        }
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(path, nullptr, &pidl, 0, nullptr)) && pidl) {
            SHFILEINFOW sfiP = {};
            if (SHGetFileInfoW((LPCWSTR)pidl, 0, &sfiP, sizeof(sfiP), flags | SHGFI_PIDL) &&
                sfiP.hIcon) {
                if (overlay) *overlay = static_cast<int>((sfiP.iIcon >> 24) & 0xFF);
                CoTaskMemFree(pidl);
                return sfiP.hIcon;
            }
            CoTaskMemFree(pidl);
        }
        // 回退 1：把 "::{GUID}" 串直接交给 SHGetFileInfo（Win10+ 对多数已知文件夹有效；
        // 此处用不带 SHGFI_PIDL 的干净 flags，避免串被误当 PIDL）。
        if (SHGetFileInfoW(path, 0, &sfi, sizeof(sfi), flags) && sfi.hIcon) {
            if (overlay) *overlay = static_cast<int>((sfi.iIcon >> 24) & 0xFF);
            return sfi.hIcon;
        }
        // 回退 2：注册表 CLSID DefaultIcon。
        if (!guid.empty()) {
            if (HICON hReg = LoadDefaultIconForGuid(guid, small)) return hReg;
        }
        // 落到下面的 stock 文件夹兜底。
    } else if (path && *path) {
        // 真实文件系统路径：先转 PIDL，让命名空间扩展（自定义注册的云盘等）返回
        // 真实图标，而不是通用文件系统文件夹图标。
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(path, nullptr, &pidl, 0, nullptr)) && pidl) {
            SHFILEINFOW sfiP = {};
            if (SHGetFileInfoW((LPCWSTR)pidl, 0, &sfiP, sizeof(sfiP), flags | SHGFI_PIDL) &&
                sfiP.hIcon) {
                if (overlay) *overlay = static_cast<int>((sfiP.iIcon >> 24) & 0xFF);
                CoTaskMemFree(pidl);
                return sfiP.hIcon;
            }
            CoTaskMemFree(pidl);
        }
        DWORD attr = 0;
        DWORD fa = GetFileAttributesW(tf::ToExtended(path).c_str());
        if (fa != INVALID_FILE_ATTRIBUTES && (fa & FILE_ATTRIBUTE_DIRECTORY))
            attr = FILE_ATTRIBUTE_DIRECTORY;
        if (SHGetFileInfoW(path, attr, &sfi, sizeof(sfi), flags) && sfi.hIcon) {
            if (overlay) *overlay = static_cast<int>((sfi.iIcon >> 24) & 0xFF);
            return sfi.hIcon;
        }
    }

    // 保证控件永不留空：系统 stock 文件夹图标。
    return ui::StockIcon(SIID_FOLDER, small);
}

}  // namespace

HICON Resolve(const std::wstring& path, bool small) {
    if (path.empty()) return nullptr;
    return GetPathIcon(path, small, nullptr);
}

HICON ResolveEx(const std::wstring& path, bool small, int* overlayIndex) {
    if (path.empty()) return nullptr;
    return GetPathIcon(path, small, overlayIndex);
}

namespace {

// 菜单借用图标的进程级缓存。键里带尺寸：同一路径的 16/32px 不能共用句柄。
// 值里带覆盖索引：缓存命中时也要把索引一起还回去，否则第二帧起状态列就没徽标了。
struct Entry {
    HICON icon = nullptr;
    int overlay = 0;
};

std::unordered_map<std::wstring, Entry>& IconCache() {
    static std::unordered_map<std::wstring, Entry> cache;
    return cache;
}

std::wstring CacheKey(const std::wstring& path, bool small) {
    std::wstring key = small ? L"s|" : L"l|";
    key += path;
    return key;
}

}  // namespace

HICON Cached(const std::wstring& path, bool small) { return CachedEx(path, small, nullptr); }

HICON CachedEx(const std::wstring& path, bool small, int* overlayIndex) {
    if (overlayIndex) *overlayIndex = 0;
    if (path.empty()) return nullptr;
    const std::wstring key = CacheKey(path, small);
    auto& cache = IconCache();
    const auto it = cache.find(key);
    if (it != cache.end()) {
        if (overlayIndex) *overlayIndex = it->second.overlay;
        return it->second.icon;
    }
    int overlay = 0;
    HICON icon = ResolveEx(path, small, &overlay);
    if (overlayIndex) *overlayIndex = overlay;
    if (!icon) return nullptr;
    // 【为什么只增不减、不设上限】每个 HICON 都是一个 USER 对象（每进程默认
    // 上限 1 万），但调用方对 Cached 返回的句柄是"只借不销毁"：nav_bar 的
    // leadIcon_、status_bar/app_stats 的 pathIcon 都是**跨帧成员**，菜单/弹层
    // 借用期就更长。任何形式的清池（整池清空 / LRU 淘汰）都会 DestroyIcon 掉
    // 别人仍持有的句柄 —— 轻则画错图，重则 DrawIcon 悬空崩溃。modal::Depth 只挡
    // 得住模态弹层，挡不住这些跨帧成员。上限保护不能靠销毁已有句柄实现。
    // 代价是缓存随"访问过的不同路径"增长；这是借用契约的必要成本。
    cache.emplace(key, Entry{icon, overlay});
    return icon;
}

void ClearCache() {
    for (const auto& kv : IconCache())
        if (kv.second.icon) DestroyIcon(kv.second.icon);
    IconCache().clear();
    TrimSizedCache();
}


std::wstring ParsingPath(const std::wstring& pathOrName) {
    if (pathOrName.empty()) return pathOrName;
    return ResolveShellPath(pathOrName);
}

std::wstring DisplayName(const std::wstring& pathOrParsing) {
    if (pathOrParsing.empty()) return pathOrParsing;
    const std::wstring path = CanonicalParsing(pathOrParsing);
    if (!nav::IsNamespace(path)) return path;  // 文件系统路径保持原样，历史下拉显示完整路径

    std::wstring root, suffix;
    SplitNamespaceRoot(path, &root, &suffix);

    std::wstring name;
    const auto auth = DisplayAuthority().find(DisplayKey(root));
    if (auth != DisplayAuthority().end()) name = auth->second;

    // 桌面枚举拿到的 display→parsing 映射：覆盖第三方 NSE（注册表没有 CLSID 项时）。
    if (name.empty()) {
        EnsureVirtualNameMap();
        for (const auto& kv : VirtualNameMap()) {
            if (str::IEquals(ResolveShellPath(kv.second), root)) {
                name = kv.first;
                break;
            }
        }
    }
    if (name.empty()) name = LocalizedNameFromGuid(ShellGuidFromParsing(root));
    if (name.empty()) name = DefaultNameFromGuid(ShellGuidFromParsing(root));

    // 连名字都推导不出来时退回**完整**解析串：至少不会退化成 "::"
    return name.empty() ? path : name + suffix;
}

std::wstring DisplayName(const std::wstring& pathOrParsing, const std::wstring& display) {
    if (!display.empty() && !nav::IsNamespace(display)) return display;
    return DisplayName(pathOrParsing);
}

void RememberDisplay(const std::wstring& path, const std::wstring& display) {
    if (path.empty() || display.empty()) return;
    if (display.rfind(L"::{", 0) == 0 || display.rfind(L"shell:", 0) == 0) return;

    const std::wstring canonical = CanonicalParsing(path);
    if (!nav::IsNamespace(canonical) || canonical.rfind(L"::{", 0) != 0) return;
    std::wstring root, suffix;
    SplitNamespaceRoot(canonical, &root, &suffix);
    if (!suffix.empty()) return;  // 只登记命名空间根；子项显示名由 ShellView 现取
    DisplayAuthority()[DisplayKey(root)] = display;
}

HICON OverlayIconCached(int overlayIndex) {
    if (overlayIndex <= 0) return nullptr;
    static std::unordered_map<int, HICON> cache;  // 只增不减：HICON 是借出的，不销毁
    const auto found = cache.find(overlayIndex);
    if (found != cache.end()) return found->second;
    // 不引用 SDK 的 IID_IImageList 符号：本工程的链接器配置没有 uuid.lib，
    // 那个 DEFINE_GUID 只给了 extern 声明。GUID 值直接内联（commoncontrols.h）。
    static const GUID kIidImageList = {
        0x46eb5926, 0x582e, 0x4017, {0x9f, 0xdf, 0xe8, 0x99, 0x8d, 0xaa, 0x09, 0x50}};
    HICON icon = nullptr;
    IImageList* list = nullptr;
    if (SUCCEEDED(SHGetImageList(SHIL_SMALL, kIidImageList,
                                 reinterpret_cast<void**>(&list)))) {
        // 【必须先换算再取图】overlay 索引是**双索引模型**：SHGFI_OVERLAYINDEX 给的
        // 是"第几个已注册的 overlay handler"（1 起算），而 IImageList 的 image
        // index 是另一套编号，两者不是同一个坐标系。
        // 直接 GetIcon(overlayIndex) 拿到的是**错图标**：实测本机 OneDrive 的
        // overlay=4（仅在线/云朵）换算后应是 image 30 —— 那是云朵；不换算直接
        // GetIcon(4) 拿到的是 image 4，一个左下回转箭头。
        // 同理 overlay=2（此设备可用/绿勾）换算后是 image 29（对勾），
        // 不换算拿到的是 image 2（一个文件夹形状）。
        // 像素级比对见 docs/CUSTOM-FILE-LIST-2026-11-29.md §14.2（根因 C）。
        int imageIndex = 0;
        if (SUCCEEDED(list->GetOverlayImage(overlayIndex, &imageIndex)) && imageIndex >= 0) {
            if (FAILED(list->GetIcon(imageIndex, ILD_TRANSPARENT, &icon))) icon = nullptr;
        }
        list->Release();
    }
    cache[overlayIndex] = icon;  // 失败也缓存，避免每帧重试同一坏索引
    return icon;
}

}  // namespace ico
