// 导航模型：路径 → 面包屑分段 / 直接子文件夹枚举 / 地址文本
//
// 路径语义（父级/叶子/命名空间/盘根）**不在这里实现** —— 唯一实现在 nav_path.h。
// 本文件只保留必须碰 Shell 的部分：面包屑分段、子文件夹枚举。
// 以前这里有一套基于 PathRemoveFileSpecW + MAX_PATH 的 ParentOf，与 common.h
// 那套规则不一致，且超长路径直接返回空导致地址栏补全静默失效。
#include "nav_model.h"

#include "text_file.h"  // tf::IsDirectory：同级跳转时判断"ghost 后代层级"是否仍存在

namespace {

// path 相对 prefix 的"剩余段名"。用 nav::Prefixes 的段边界比，不能拿
// wstring 前缀比 —— "C:\A" 是 "C:\AB" 的字符串前缀，但不是它的祖先目录。
std::vector<std::wstring> LeavesAfter(const std::wstring& path, const std::wstring& prefix) {
    std::vector<std::wstring> out;
    const std::vector<std::wstring> full = nav::Prefixes(path);
    const std::vector<std::wstring> head = nav::Prefixes(prefix);
    if (head.empty() || full.size() <= head.size()) return out;
    for (size_t k = 0; k < head.size(); ++k)
        if (!str::IEquals(full[k], head[k])) return out;
    for (size_t k = head.size(); k < full.size(); ++k) out.push_back(nav::Leaf(full[k]));
    return out;
}

// 把段名嫁接到新基准路径下。盘根 "C:\" 要先缩成 "C:" 再拼，否则得到
// "C:\\A" 这种 shell 不认的双斜杠。
std::wstring AppendLeaves(std::wstring base, const std::vector<std::wstring>& leaves) {
    while (base.size() > 2 && base.back() == L'\\') base.pop_back();
    for (const auto& leaf : leaves) {
        if (!base.empty() && base.back() != L'\\') base += L'\\';
        base += leaf;
    }
    return base;
}

}  // namespace

std::wstring NavModel::LeafOfPath(const std::wstring& path) { return nav::Leaf(path); }

std::wstring NavModel::ParentOf(const std::wstring& path) { return nav::ParentOf(path); }

bool NavModel::IsRoot() const { return !nav::CanNavigateUp(path_); }

std::wstring NavModel::AddressText() const {
    if (nav::IsNamespace(path_) && !display_.empty()) return display_;
    return path_;
}

void NavModel::Clear() {
    path_.clear();
    display_.clear();
    ghostPath_.clear();
    parts_.clear();
}

void NavModel::SetPath(const std::wstring& path, const std::wstring& display) {
    if (path == path_ && display == display_) return;

    if (!path_.empty() && !path.empty() && path != path_) {
        // ① 又走回 ghost 分支内部（点 ghost 段返回，或在分支里继续上/下）：
        //    ghost 仍是"比当前更深的那一支"，原样留着，Rebuild 按新深度截取。
        //    但空 ghost 不能算"任何路径的前缀"——漏了这个守卫，第一次向上
        //    导航就走不到 ②，ghost 永远建立不起来。
        const bool stillInsideGhost = !ghostPath_.empty() && str::IStartsWith(ghostPath_, path);

        // ② 向上导航：新路径是旧路径的祖先。连续向上时不能把 ghost 缩成一级 ——
        //    若旧 ghost 还挂在旧路径下面，优先保留它（C:\A\B\C\D → 上到 C:\A 仍留 B/C/D）。
        const bool wentUp = !stillInsideGhost && str::IStartsWith(path_, path);

        if (stillInsideGhost) {
            // 保留 ghostPath_，什么都不做。
        } else if (wentUp) {
            const std::vector<std::wstring> leaves = LeavesAfter(ghostPath_, path_);
            ghostPath_ = leaves.empty() ? path_ : ghostPath_;
        } else if (!ghostPath_.empty()) {
            // ③ 横向移动（同级 / 祖先的同级）。Opus「导航后保留匹配子文件夹」：
            //    新位置若有同样的后代层级（换个用户配置目录），ghost 嫁接到新位置；
            //    层级对不上就丢掉 —— 留在那儿只会指向一条根本不存在的路径。
            const std::vector<std::wstring> leaves = LeavesAfter(ghostPath_, path_);
            const std::wstring candidate = AppendLeaves(path, leaves);
            if (!leaves.empty() && tf::IsDirectory(candidate))
                ghostPath_ = candidate;
            else
                ghostPath_.clear();
        } else {
            ghostPath_.clear();
        }
    }
    // 首次 SetPath / 清空路径都不该带着上一条路径的 ghost。
    if (path.empty()) ghostPath_.clear();

    path_ = path;
    display_ = display;
    Rebuild();
}

void NavModel::Rebuild() {
    parts_.clear();
    if (path_.empty()) return;

    // 分段规则唯一实现在 nav::Prefixes（纯字符串、可单测）。
    // 以前这里只认 "X:\" 一种形状：UNC 路径与命名空间子项都塌成单段，
    // 面包屑只剩一格 —— 而同一路径的"上一级"按钮是好的，于是"能上不能点"。
    const std::vector<std::wstring> paths = nav::Prefixes(path_);
    for (size_t k = 0; k < paths.size(); ++k) {
        // 命名空间（此电脑/回收站/shell:…）只有一段，且没有文件系统路径语义：
        // 显示文本必须用 shell 给的友好名（与 AddressText 同一口径），
        // 不能拿裸 "::{GUID}" 当路径切、更不能被 CrumbLabel 误判成盘根截成 "::"。
        // display_ 为空（Shell 回调未到）时退回 CrumbLabel，至少不会是空标签。
        const bool nsRoot = (paths.size() == 1 && nav::IsNamespace(path_));
        const std::wstring label =
            (nsRoot && !display_.empty()) ? display_ : nav::CrumbLabel(paths[k], k);
        parts_.push_back({label, paths[k], false});
    }

    // 幽灵段：Opus 显示"上次最深位置的整条分支"，不是只有最后一级。
    // 例：C:\A\B\C 上到 C:\A → 追加 B、C 两段；点 B 再上到 C:\A\B → 只剩 C。
    // 两段列表都来自 Prefixes（唯一的切段实现），逐段比对确认 ghost 仍在当前路径
    // 之下，避免展示一条与当前路径无关的"历史"。
    if (!ghostPath_.empty()) {
        const std::vector<std::wstring> ghostParts = nav::Prefixes(ghostPath_);
        const size_t keep = paths.size();
        if (ghostParts.size() > keep) {
            bool aligned = true;
            for (size_t k = 0; k < keep; ++k) {
                if (!str::IEquals(ghostParts[k], paths[k])) {
                    aligned = false;
                    break;
                }
            }
            if (aligned) {
                for (size_t k = keep; k < ghostParts.size(); ++k)
                    parts_.push_back({nav::CrumbLabel(ghostParts[k], k), ghostParts[k], true});
            }
        }
    }
}

bool NavModel::ChildFolders(const std::wstring& folder,
                            std::vector<std::pair<std::wstring, std::wstring>>& out) {
    out.clear();
    if (folder.empty()) return false;

    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(folder.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) return false;

    // 注意：SHBindToParent 拿到的是"父文件夹 + 本项子 PIDL"；要枚举本文件夹的
    // 子项，必须再 BindToObject 一次拿到它自己的 IShellFolder（否则列的是同级）。
    ComPtr<IShellFolder> parent;
    ComPtr<IShellFolder> sf;
    PCUITEMID_CHILD child = nullptr;
    if (SUCCEEDED(SHBindToParent(pidl, IID_IShellFolder, reinterpret_cast<void**>(&parent), &child)) &&
        parent &&
        SUCCEEDED(parent->BindToObject(child, nullptr, IID_IShellFolder,
                                      reinterpret_cast<void**>(&sf))) &&
        sf) {
        ComPtr<IEnumIDList> e;
        if (SUCCEEDED(sf->EnumObjects(nullptr, SHCONTF_FOLDERS, &e)) && e) {
            LPITEMIDLIST id = nullptr;
            while (e->Next(1, &id, nullptr) == S_OK) {
                SFGAOF attr = SFGAO_HIDDEN;
                PCUITEMID_CHILD one = id;
                sf->GetAttributesOf(1, &one, &attr);
                if (attr & SFGAO_HIDDEN) {
                    CoTaskMemFree(id);
                    continue;
                }

                std::wstring name;
                STRRET sr{};
                if (SUCCEEDED(sf->GetDisplayNameOf(id, SHGDN_NORMAL, &sr))) {
                    wchar_t buf[512] = L"";
                    if (SUCCEEDED(StrRetToBufW(&sr, id, buf, 512))) name = buf;
                }

                PIDLIST_ABSOLUTE full = ILCombine(pidl, id);
                std::wstring p = full ? PidlName(full) : std::wstring();
                CoTaskMemFree(id);
                if (full) CoTaskMemFree(full);
                if (!name.empty() && !p.empty()) out.emplace_back(name, p);
            }
        }
    }
    CoTaskMemFree(pidl);

    std::sort(out.begin(), out.end(), [](const std::pair<std::wstring, std::wstring>& a,
                                         const std::pair<std::wstring, std::wstring>& b) {
        return StrCmpLogicalW(a.first.c_str(), b.first.c_str()) < 0;
    });
    return !out.empty();
}
