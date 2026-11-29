// shell 视图的选择集操作：全选 / 反选 / 按索引 / 按路径 / 按模式 / 回读。
//
// 【为什么与 shell_ops.cpp 分开】那里是"编辑族"（复制粘贴 / 删除 / 新建），
// 这里只改选择状态、不碰文件系统。作用域不同 —— AGENTS.md §3。
#include "shell_ops.h"
#include "shell_ops_internal.h"
#include "str.h"
#include <propkey.h>
#include "path_util.h"
#include "shell_op_exec.h"
#include "text_file.h"
#include "view_stats.h"

namespace shellops {

// 选中项里恰好只有文件夹时返回其路径（CmdOpen 用它实现"文件夹在当前标签进入"）。
bool FirstFolderSelection(IShellView* view, std::wstring* path) {
    if (!path) return false;
    path->clear();
    ComPtr<IFolderView2> fv2 = detail::GetFv2(view);
    if (!fv2) return false;
    ComPtr<IShellItemArray> sel;
    if (FAILED(fv2->GetSelection(FALSE, &sel)) || !sel) return false;
    DWORD n = 0;
    sel->GetCount(&n);
    if (n != 1) return false;
    ComPtr<IShellItem> item;
    if (FAILED(sel->GetItemAt(0, &item)) || !item) return false;
    SFGAOF attr = SFGAO_FOLDER;
    if (FAILED(item->GetAttributes(SFGAO_FOLDER, &attr)) || !(attr & SFGAO_FOLDER)) return false;
    PWSTR p = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &p)) || !p) return false;
    *path = p;
    CoTaskMemFree(p);
    return !path->empty();
}

bool SelectAll(IShellView* view) {
    // IShellView::SelectItem(nullptr) 是"全选"的旧写法，在 IFolderView2 视图上不生效。
    // 逐项 SelectItem，去掉 DESELECTOTHERS。
    ComPtr<IFolderView2> fv2 = detail::GetFv2(view);
    if (!fv2) return false;
    int count = 0;
    if (FAILED(fv2->ItemCount(SVGIO_ALLVIEW, &count)) || count <= 0) return false;
    bool any = false;
    for (int i = 0; i < count; ++i) {
        PITEMID_CHILD pidl = nullptr;
        if (FAILED(fv2->Item(i, &pidl)) || !pidl) continue;
        if (SUCCEEDED(view->SelectItem(pidl, SVSI_SELECT))) any = true;
        CoTaskMemFree(pidl);
    }
    return any;
}

bool SelectIndex(IShellView* view, int index) {
    ComPtr<IFolderView2> fv2 = detail::GetFv2(view);
    if (!fv2 || index < 0) return false;
    PITEMID_CHILD pidl = nullptr;
    if (FAILED(fv2->Item(index, &pidl)) || !pidl) return false;
    HRESULT hr = view->SelectItem(pidl, SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_ENSUREVISIBLE |
                                            SVSI_FOCUSED);
    CoTaskMemFree(pidl);
    return SUCCEEDED(hr);
}

// ---------------------------------------------------------------- 显式目标

// 取某个子项（PITEMID_CHILD）的完整文件系统路径。
// 非文件系统项（命名空间扩展、搜索结果里的虚拟项）返回 false —— 这类项
// 没有稳定路径，按路径定位本来就不适用，调用方应改用索引或拒绝。
bool detail::ItemFullPath(IShellFolder* folder, PCUITEMID_CHILD pidl, std::wstring* out) {
    if (!folder || !pidl || !out) return false;
    STRRET sr{};
    if (FAILED(folder->GetDisplayNameOf(pidl, SHGDN_FORPARSING, &sr))) return false;

    // 【不要用固定栈缓冲】原来这里是 `wchar_t buf[MAX_PATH*2]`：
    // 路径超过 519 字符时 StrRetToBufW 返回 STRSAFE_E_INSUFFICIENT_BUFFER，
    // 函数返回 false，而调用方把 false 当成"这不是文件系统项" ——
    // SelectByPath / SelectByPaths / StatItem / RenameTo 对深路径项全部静默失败。
    // nav_path.h 的注释里已经记过这条教训（"不用 MAX_PATH 栈缓冲"），这里又犯了一次。
    //
    // 改成让 shell 自己分配（StrRetToStrW），再转 std::wstring。
    PWSTR pw = nullptr;
    if (FAILED(StrRetToStrW(&sr, pidl, &pw)) || !pw) return false;
    std::wstring path(pw);
    CoTaskMemFree(pw);   // shell 分配的所有权还给它

    // ::{GUID} / shell: 这类命名空间路径没有文件系统语义，不适合当"目标"。
    if (path.empty() || path[0] == L':') return false;
    *out = std::move(path);
    return true;
}

bool detail::SamePath(const std::wstring& a, const std::wstring& b) {
    // 大小写不敏感比较：Windows 路径语义。用 CompareStringOrdinal 而不是 _wcsicmp，
    // 后者依赖当前 locale，在土耳其语等区域会错。
    //
    // 先统一分隔符：Win32 文件路径里 '/' 与 '\\' 等价（Shell 解析、CreateFile 都接受），
    // 但序数比较不认。fs.* 的路径来自外部（AI / 脚本 / 命令行），传 "C:/x/a.txt"
    // 而视图回读是 "C:\x\a.txt" 时，全部 fs.* 会判成"目标不在当前视图"并报
    // "命令执行失败"（2026-11-21 结构化测试实测：rename/copy/move 三条全挂）。
    // 在这里收口，比在每个 handler 各写一遍规范化可靠。
    auto slash = [](const std::wstring& s) {
        std::wstring out = s;
        for (auto& c : out)
            if (c == L'/') c = L'\\';
        return out;
    };
    const std::wstring na = slash(a);
    const std::wstring nb2 = slash(b);
    return CompareStringOrdinal(na.c_str(), -1, nb2.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool SelectNone(IShellView* view) {
    if (!view) return false;
    // SelectItem(nullptr) 在 IFolderView2 视图上是"全选"，不是"清空"。
    // 必须逐个取消选中。
    //
    // 注意索引空间：ItemCount(SVGIO_SELECTION) 给的是"选中项个数"，而 Item(i)
    // 的 i 是**视图全局索引** —— 两者不能混用。若第 5、9 项被选中，
    // 混用会去取消第 0、1 项（取消错的项）。正确做法是用 Items() 直接
    // 拿到选中项那组 PIDL，不必自己按下标去够。
    ComPtr<IFolderView2> fv2 = detail::GetFv2(view);
    if (!fv2) return false;

    ComPtr<IShellItemArray> sel;
    if (FAILED(fv2->Items(SVGIO_SELECTION, IID_IShellItemArray,
                          reinterpret_cast<void**>(&sel))) ||
        !sel)
        return true;   // 没有选中项，已是目标状态

    DWORD n = 0;
    sel->GetCount(&n);
    if (n == 0) return true;

    bool any = false;
    for (DWORD i = 0; i < n; ++i) {
        ComPtr<IShellItem> item;
        if (FAILED(sel->GetItemAt(i, &item)) || !item) continue;
        // 从 IShellItem 取回 PIDL 才能用 SelectItem 取消选中。
        ComPtr<IParentAndItem> pai;
        if (FAILED(item->QueryInterface(IID_IParentAndItem, reinterpret_cast<void**>(&pai))) ||
            !pai)
            continue;
        PIDLIST_ABSOLUTE abs = nullptr;
        if (FAILED(pai->GetParentAndItem(nullptr, nullptr, &abs)) || !abs) continue;
        // 视图里的 SelectItem 只认子 PIDL（最后一个 SHITEMID）。
        PCUITEMID_CHILD child = ILFindLastID(abs);
        if (child && SUCCEEDED(view->SelectItem(child, SVSI_DESELECT))) any = true;
        CoTaskMemFree(abs);
    }
    return any;
}

bool SelectByPath(IShellView* view, const std::wstring& fullPath) {
    if (!view || fullPath.empty()) return false;
    ComPtr<IFolderView2> fv2 = detail::GetFv2(view);
    if (!fv2) return false;
    ComPtr<IShellFolder> folder = detail::GetFolder(fv2.get());
    if (!folder) return false;

    // 这里用 SVGIO_ALLVIEW 配 Item(i) 是**正确**的：同一个索引空间
    // （视图里第 i 项）。下面 SelectNone 不能用同样的写法，因为那里要遍历
    // "选中项"，不是"所有项"。
    int count = 0;
    if (FAILED(fv2->ItemCount(SVGIO_ALLVIEW, &count)) || count <= 0) return false;

    for (int i = 0; i < count; ++i) {
        PITEMID_CHILD pidl = nullptr;
        if (FAILED(fv2->Item(i, &pidl)) || !pidl) continue;
        std::wstring p;
        const bool got = detail::ItemFullPath(folder.get(), pidl, &p);
        if (got && detail::SamePath(p, fullPath)) {
            // DESELECTOTHERS 保证"就选这一个"——调用方要的是精确目标，
            // 不是"在用户已有选中里再加一个"。
            HRESULT hr = view->SelectItem(pidl, SVSI_SELECT | SVSI_DESELECTOTHERS |
                                                    SVSI_ENSUREVISIBLE | SVSI_FOCUSED);
            CoTaskMemFree(pidl);
            return SUCCEEDED(hr);
        }
        CoTaskMemFree(pidl);
    }
    return false;   // 不在当前视图
}

bool SelectedSinglePath(IShellView* view, std::wstring* fullPath) {
    if (!view || !fullPath) return false;
    ComPtr<IFolderView2> fv2 = detail::GetFv2(view);
    if (!fv2) return false;

    // 同 SelectNone：用 Items(SVGIO_SELECTION) 拿选中项，而不是拿
    // "选中个数"当索引去 Item()。
    ComPtr<IShellItemArray> sel;
    if (FAILED(fv2->Items(SVGIO_SELECTION, IID_IShellItemArray,
                          reinterpret_cast<void**>(&sel))) ||
        !sel)
        return false;

    DWORD n = 0;
    sel->GetCount(&n);
    if (n != 1) return false;   // 恰好一个才谈得上"唯一选中项"

    ComPtr<IShellItem> item;
    if (FAILED(sel->GetItemAt(0, &item)) || !item) return false;

    PWSTR p = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) || !p) return false;
    *fullPath = p;
    CoTaskMemFree(p);
    return true;
}

int SelectByPaths(IShellView* view, const std::vector<std::wstring>& paths) {
    if (!view || paths.empty()) return 0;
    ComPtr<IFolderView2> fv2 = detail::GetFv2(view);
    if (!fv2) return 0;
    ComPtr<IShellFolder> folder = detail::GetFolder(fv2.get());
    if (!folder) return 0;

    int count = 0;
    if (FAILED(fv2->ItemCount(SVGIO_ALLVIEW, &count)) || count <= 0) return 0;

    // 先建"剩余待找集合"，避免 O(视图项数 × 目标数) 的重复比较 ——
    // 批量操作的目标可能上百个，而视图里可能有上万个项目。
    std::vector<std::wstring> remaining = paths;
    int hits = 0;
    bool first = true;

    for (int i = 0; i < count && !remaining.empty(); ++i) {
        PITEMID_CHILD pidl = nullptr;
        if (FAILED(fv2->Item(i, &pidl)) || !pidl) continue;
        std::wstring p;
        if (!detail::ItemFullPath(folder.get(), pidl, &p)) {
            CoTaskMemFree(pidl);
            continue;
        }
        for (size_t k = 0; k < remaining.size(); ++k) {
            if (!detail::SamePath(remaining[k], p)) continue;
            // 第一个用 DESELECTOTHERS 清掉用户原有选中，后续叠加。
            SVSIF flags = SVSI_SELECT | SVSI_ENSUREVISIBLE;
            if (first) flags |= SVSI_DESELECTOTHERS;
            if (SUCCEEDED(view->SelectItem(pidl, flags))) {
                ++hits;
                first = false;
            }
            remaining.erase(remaining.begin() + static_cast<ptrdiff_t>(k));
            break;
        }
        CoTaskMemFree(pidl);
    }
    return hits;
}

int SelectWhere(IShellView* view, const std::function<bool(const DirEntry&)>& pred,
                SelectMode mode) {
    if (!view || !pred) return 0;
    DirListing list;
    if (!ListView(view, 0, &list)) return 0;   // 没有视图
    if (list.entries.empty()) return 0;

    // 先筛出命中路径，再交给 SelectByPaths —— 枚举/选中各只有一份实现。
    //
    // 不在这里逐个 SelectItem 的原因：那会绕开 SelectByPaths 已经处理过的
    // "第一项带 DESELECTOTHERS" 语义，Replace 模式下反选的结果会变成
    // "旧选中 + 新选中"的并集（用户看到的是"反选后什么都在选中的状态里"）。
    std::vector<std::wstring> hits;
    hits.reserve(list.entries.size());
    for (const auto& e : list.entries) {
        if (e.path.empty()) continue;   // 命名空间项无完整路径，SelectByPaths 也匹配不到
        if (pred(e)) hits.push_back(e.path);
    }
    if (hits.empty()) {
        // "一个都不满足"时清空选中：反选的语义是"反过来选"，结果为空是合法答案，
        // 保留旧选中会让用户以为命令没执行。Add 模式则什么都不做（不该破坏现状）。
        if (mode == SelectMode::Replace) SelectNone(view);
        return 0;
    }
    if (mode == SelectMode::Add) {
        // 追加：先不清空。SelectByPaths 的 first 分支会 DESELECTOTHERS，
        // 所以追加要单独处理 —— 直接逐项 SVSI_SELECT（不清别人）。
        ComPtr<IFolderView2> fv2 = detail::GetFv2(view);
        if (!fv2) return 0;
        ComPtr<IShellFolder> folder = detail::GetFolder(fv2.get());
        if (!folder) return 0;
        int count = 0;
        if (FAILED(fv2->ItemCount(SVGIO_ALLVIEW, &count)) || count <= 0) return 0;
        int hitsN = 0;
        for (int i = 0; i < count; ++i) {
            PITEMID_CHILD pidl = nullptr;
            if (FAILED(fv2->Item(i, &pidl)) || !pidl) continue;
            std::wstring p;
            const bool got = detail::ItemFullPath(folder.get(), pidl, &p);
            if (got) {
                for (const auto& h : hits) {
                    if (!detail::SamePath(h, p)) continue;
                    if (SUCCEEDED(view->SelectItem(pidl, SVSI_SELECT))) ++hitsN;
                    break;
                }
            }
            CoTaskMemFree(pidl);
        }
        return hitsN;
    }
    return SelectByPaths(view, hits);
}

int SelectByPattern(IShellView* view, const std::wstring& patterns, const PatternOptions& opt) {
    if (patterns.empty()) return 0;

    // 拆成多个模式（分号分隔）。顺手去掉两端空白 ——
    // 用户从别处粘 "*.txt; *.md" 时带空格很常见，不 Trim 就会有一个模式永远匹配不上。
    std::vector<std::wstring> pats;
    size_t start = 0;
    while (start <= patterns.size()) {
        const size_t semi = patterns.find(L';', start);
        const std::wstring one =
            str::Trim(patterns.substr(start, semi == std::wstring::npos ? std::wstring::npos
                                                                      : semi - start));
        if (!one.empty()) pats.push_back(one);
        if (semi == std::wstring::npos) break;
        start = semi + 1;
    }
    if (pats.empty()) return 0;

    // 匹配语义交给 Shlwapi 的 PathMatchSpecExW：它就是资源管理器里"*.txt"那套
    // 通配（`*` / `?`，分号天然支持多模式）。**不自创语法** —— 用户对此已有肌肉记忆。
    // 大小写：默认不敏感（与资源管理器一致）。mingw 的 shlwapi.h 只声明了
    // PMSF_NORMAL/MULTIPLE/DONT_STRIP_SPACES，没有 PMSF_CASESENSITIVE ——
    // 那个值（0x80000000）在 Win32 文档里是公开的，这里按文档写常量，
    // 而不是"为了能编过就悄悄丢掉大小写选项"（那会让 caseSensitive 参数变成装饰）。
    constexpr DWORD kPmsfCaseSensitive = 0x80000000;
    const DWORD kFlags = opt.caseSensitive ? kPmsfCaseSensitive : PMSF_NORMAL;
    return SelectWhere(
        view,
        [&](const DirEntry& e) {
            if (!opt.matchFolders && e.isFolder) return false;
            if (e.name.empty()) return false;
            // 【必须用磁盘上的名字，不能用显示名】DirEntry::name 是视图显示名，
            // 关掉"显示扩展名"时它是 "a_r" 而不是 "a_r.txt" —— 拿它匹配 "*.txt"
            // 永远匹配不上（2026-11-21 实测：修掉 S_FALSE 之后变成"一个都选不中"）。
            const wchar_t* leaf = e.path.empty() ? nullptr : PathFindFileNameW(e.path.c_str());
            const std::wstring target = (leaf && *leaf) ? std::wstring(leaf) : e.name;
            for (const auto& p : pats) {
                // 【必须写 == S_OK】PathMatchSpecExW 用 S_OK / S_FALSE 表示匹配 / 不匹配，
                // 而 SUCCEEDED(S_FALSE) 为真 —— 写成 SUCCEEDED(...) 等于"全都匹配"。
                if (PathMatchSpecExW(target.c_str(), p.c_str(), kFlags) == S_OK) return true;
            }
            return false;
        },
        SelectMode::Replace);
}

std::vector<std::wstring> SelectedPaths(IShellView* view) {
    std::vector<std::wstring> out;
    if (!view) return out;
    ComPtr<IFolderView2> fv2 = detail::GetFv2(view);
    if (!fv2) return out;

    // 用 Items(SVGIO_SELECTION) 拿选中项，而不是拿"选中个数"当索引去 Item()。
    // 后者在"选中项不连续"时会取到错误项（与 SelectNone / SelectedSinglePath 同一条坑）。
    ComPtr<IShellItemArray> sel;
    if (FAILED(fv2->Items(SVGIO_SELECTION, IID_IShellItemArray, reinterpret_cast<void**>(&sel))) ||
        !sel)
        return out;
    DWORD n = 0;
    sel->GetCount(&n);
    out.reserve(n);
    for (DWORD i = 0; i < n; ++i) {
        ComPtr<IShellItem> item;
        if (FAILED(sel->GetItemAt(i, &item)) || !item) continue;
        PWSTR p = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
            out.emplace_back(p);
            CoTaskMemFree(p);
        }
    }
    return out;
}
}  // namespace shellops
