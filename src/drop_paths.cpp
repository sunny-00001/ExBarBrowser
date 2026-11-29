#include "drop_paths.h"

#include <shlobj.h>

namespace {

std::wstring PidlToPathOrNamespace(LPCITEMIDLIST pidl) {
    if (!pidl) return std::wstring();
    // 优先 shell 解析名：虚拟项（此电脑/网络…）与命名空间扩展保持 ::{GUID} 形态，
    // 导航与图标解析都认这个。
    PWSTR pns = nullptr;
    if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_DESKTOPABSOLUTEPARSING, &pns)) && pns && *pns) {
        std::wstring ns = pns;
        CoTaskMemFree(pns);
        if (ns.rfind(L"::{", 0) == 0) return ns;
        // 非命名空间解析名只做兜底，先试文件系统路径。
        wchar_t path[MAX_PATH * 2] = L"";
        if (SHGetPathFromIDListW(pidl, path) && path[0]) return path;
        return ns;
    }
    wchar_t path[MAX_PATH * 2] = L"";
    if (SHGetPathFromIDListW(pidl, path) && path[0]) return path;
    return std::wstring();
}

}  // namespace

std::vector<std::wstring> ExtractDroppedPaths(IDataObject* pdo) {
    std::vector<std::wstring> paths;
    if (!pdo) return paths;

    // 首选 CFSTR_SHELLIDLIST（shell 拖放标准格式，含 CIDA PIDL 数组）。
    const UINT cf = RegisterClipboardFormatW(CFSTR_SHELLIDLIST);
    FORMATETC fe = {static_cast<CLIPFORMAT>(cf), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM sm = {};
    if (SUCCEEDED(pdo->GetData(&fe, &sm))) {
        // 校验 tymed：FORMATETC 要的是 HGLOBAL，但畸形/恶意拖源可能回别的 medium，
        // 直接当 HGLOBAL 去 GlobalLock 会读错内存。无论是否匹配，末尾都 Release。
        if (sm.tymed == TYMED_HGLOBAL && sm.hGlobal) {
            CIDA* cida = static_cast<CIDA*>(GlobalLock(sm.hGlobal));
            if (cida && cida->cidl > 0) {
                // aoffset[0]=父 PIDL，aoffset[1..cidl]=子项（相对父），ILCombine 拼全。
                LPCITEMIDLIST parent =
                    reinterpret_cast<LPCITEMIDLIST>(reinterpret_cast<BYTE*>(cida) + cida->aoffset[0]);
                for (UINT i = 1; i <= cida->cidl; ++i) {
                    LPCITEMIDLIST child =
                        reinterpret_cast<LPCITEMIDLIST>(reinterpret_cast<BYTE*>(cida) +
                                                        cida->aoffset[i]);
                    PIDLIST_ABSOLUTE full = ILCombine(parent, child);
                    if (!full) continue;
                    std::wstring p = PidlToPathOrNamespace(full);
                    CoTaskMemFree(full);
                    if (!p.empty()) paths.push_back(std::move(p));
                }
            }
            if (cida) GlobalUnlock(sm.hGlobal);
        }
        ReleaseStgMedium(&sm);
        // 拿到了格式但一项都没解析出来时不能提前返回，否则下面的 CF_HDROP /
        // IDList 回退永远走不到（部分拖源两种格式都给，其中一种为空）。
        if (!paths.empty()) return paths;
    }

    // 回退一：只提供 CF_HDROP 的拖源（部分第三方/跨进程应用不给 shell IDList）。
    // HDROP 就是 TYMED_HGLOBAL 里的 DROPFILES，直接交给全项目唯一的 HDROP 解析。
    {
        FORMATETC feHdrop = {static_cast<CLIPFORMAT>(CF_HDROP), nullptr, DVASPECT_CONTENT,
                             -1, TYMED_HGLOBAL};
        STGMEDIUM smHdrop = {};
        if (SUCCEEDED(pdo->GetData(&feHdrop, &smHdrop))) {
            if (smHdrop.tymed == TYMED_HGLOBAL && smHdrop.hGlobal)
                paths = PathsFromHDrop(reinterpret_cast<HDROP>(smHdrop.hGlobal));
            ReleaseStgMedium(&smHdrop);
            if (!paths.empty()) return paths;
        }
    }

    // 回退二：部分虚拟项不从 IDataObject 给 IDList，用 SHGetIDListFromObject。
    PIDLIST_ABSOLUTE pidlObj = nullptr;
    if (SUCCEEDED(SHGetIDListFromObject(pdo, &pidlObj)) && pidlObj) {
        std::wstring p = PidlToPathOrNamespace(pidlObj);
        CoTaskMemFree(pidlObj);
        if (!p.empty()) paths.push_back(std::move(p));
    }
    return paths;
}

std::vector<std::wstring> PathsFromHDrop(HDROP drop) {
    std::vector<std::wstring> paths;
    if (!drop) return paths;
    const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < n; ++i) {
        // 先问长度再分配：固定 MAX_PATH*2 会把深路径截断，落到错目录。
        const UINT need = DragQueryFileW(drop, i, nullptr, 0);
        if (!need) continue;
        std::wstring path(static_cast<size_t>(need) + 1, L'\0');
        if (!DragQueryFileW(drop, i, path.data(), need + 1)) continue;
        path.resize(need);
        paths.push_back(std::move(path));
    }
    return paths;
}
