// ShellView 的选中项观测与恢复。
//
// 路径快照与 PIDL 快照放在一起：前者服务会话恢复/AI 观测，后者服务主题重建
// （虚拟项没有稳定路径，必须用 shell 自己的身份）。两者共用 CurrentView()，
// 口径一致，不另写一份枚举。
#include "shell_view.h"

unsigned ShellView::SelectedCount() {
    if (!browser_) return 0;
    IShellView* view = nullptr;
    if (FAILED(browser_->GetCurrentView(IID_IShellView, reinterpret_cast<void**>(&view))) || !view)
        return 0;

    unsigned count = 0;
    IFolderView* fv = nullptr;
    if (SUCCEEDED(view->QueryInterface(IID_IFolderView, reinterpret_cast<void**>(&fv))) && fv) {
        // SVGIO_SELECTION 只数选中项。与 view_stats 用 IDataObject 的做法相比，
        // 这条路径不构造数据对象，代价更低，适合"每次判前置都调一次"。
        int n = 0;
        if (SUCCEEDED(fv->ItemCount(SVGIO_SELECTION, &n)) && n > 0)
            count = static_cast<unsigned>(n);
        fv->Release();
    }
    view->Release();
    return count;
}

unsigned ShellView::SelectionPaths(unsigned cap, std::vector<SelectionItem>& out) {
    out.clear();
    unsigned total = SelectedCount();   // 总数同源，用于截断判定
    if (total == 0 || cap == 0) return total;

    IShellView* view = CurrentView();   // 返回已 AddRef，本函数负责 Release
    if (!view) return 0;
    IFolderView* fv = nullptr;
    if (SUCCEEDED(view->QueryInterface(IID_IFolderView, reinterpret_cast<void**>(&fv))) && fv) {
        // Items() 交出的是**相对当前 folder 的子 PIDL**。以前用
        // SHCreateItemFromIDList 解析，等于按桌面根拼接：在 E:\x 里选中 a 会被
        // 读成 C:\Users\<me>\Desktop\a —— 文件名对、父目录错，且错得不容易看出来。
        // 必须带上父 folder 解析（与 StatItem 同一条口径）。
        IShellFolder* folder = nullptr;
        fv->GetFolder(IID_IShellFolder, reinterpret_cast<void**>(&folder));
        IEnumIDList* en = nullptr;
        if (SUCCEEDED(fv->Items(SVGIO_SELECTION, IID_IEnumIDList,
                                reinterpret_cast<void**>(&en))) && en) {
            out.reserve(total < cap ? total : cap);
            for (unsigned taken = 0; taken < cap; ++taken) {
                PITEMID_CHILD pidl = nullptr;
                if (en->Next(1, &pidl, nullptr) != S_OK || !pidl) break;
                IShellItem* item = nullptr;
                if (folder &&
                    SUCCEEDED(SHCreateItemWithParent(nullptr, folder, pidl, IID_IShellItem,
                                                     reinterpret_cast<void**>(&item))) && item) {
                    SelectionItem si;
                    PWSTR name = nullptr;
                    // DESKTOPABSOLUTEEDITING：文件系统给完整路径（C:\a\b），
                    // 命名空间给解析名（::{GUID}\子项）；比 PARSING 少一层显示转义。
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_DESKTOPABSOLUTEEDITING, &name)) && name) {
                        si.path = name;
                        CoTaskMemFree(name);
                    }
                    SFGAOF attr = 0;
                    item->GetAttributes(SFGAO_FOLDER, &attr);
                    si.isFolder = (attr & SFGAO_FOLDER) != 0;
                    if (!si.path.empty()) out.push_back(std::move(si));
                    item->Release();
                }
                CoTaskMemFree(pidl);
            }
            en->Release();
        }
        if (folder) folder->Release();
        fv->Release();
    }
    view->Release();
    return total;
}

unsigned long long ShellView::SelectionHash(unsigned cap) {
    // FNV-1a 64 位。选中集为空时返回 0；空集与"没取到"在下游是同一件事。
    unsigned long long h = 1469598103934665603ULL;
    const auto fold = [&h](const void* data, size_t n) {
        const unsigned char* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < n; ++i) {
            h ^= p[i];
            h *= 1099511628211ULL;
        }
    };
    if (!browser_) return 0;
    IShellView* view = CurrentView();
    if (!view) return 0;
    unsigned count = 0;
    IFolderView* fv = nullptr;
    if (SUCCEEDED(view->QueryInterface(IID_IFolderView, reinterpret_cast<void**>(&fv))) && fv) {
        int n = 0;
        if (SUCCEEDED(fv->ItemCount(SVGIO_SELECTION, &n)) && n > 0) {
            count = static_cast<unsigned>(n);
            IEnumIDList* en = nullptr;
            if (SUCCEEDED(fv->Items(SVGIO_SELECTION, IID_IEnumIDList,
                                    reinterpret_cast<void**>(&en))) &&
                en) {
                const unsigned limit = cap == 0 ? count : (count < cap ? count : cap);
                unsigned taken = 0;
                while (taken < limit) {
                    PITEMID_CHILD pidl = nullptr;
                    if (en->Next(1, &pidl, nullptr) != S_OK || !pidl) break;
                    // ILGetSize 含结尾的 0 项；直接按它哈希整个 PIDL。
                    fold(pidl, ILGetSize(pidl));
                    CoTaskMemFree(pidl);
                    ++taken;
                }
                en->Release();
            }
        }
        fv->Release();
    }
    view->Release();
    if (count == 0) return 0;
    // 数量折进去：超过 cap 时只有前 cap 条参与哈希，"选中变多/变少"靠这一步可见。
    fold(&count, sizeof(count));
    return h;
}

std::wstring ShellView::SelectionMarkedPath() {
    if (!browser_) return std::wstring();
    IShellView* view = CurrentView();
    if (!view) return std::wstring();
    std::wstring path;
    IFolderView* fv = nullptr;
    if (SUCCEEDED(view->QueryInterface(IID_IFolderView, reinterpret_cast<void**>(&fv))) && fv) {
        // 先看数量：没有选中就没有标记项，省掉后面的调用。
        int total = 0;
        // 【注意这个 API 返回的是**下标**，不是 PIDL】`IFolderView::GetSelectionMarkedItem`
        // 给的是"带选中标记（焦点框）的那一项在视图里的序号"，要再用 `Item(i, &pidl)`
        // 换成子 PIDL。按 PIDL 去接会拿到 `int*` 形参的编译错误 —— 它和
        // `IFolderView2::GetSelectedItem(i, &psi)` 是两回事。
        int marked = -1;
        PITEMID_CHILD child = nullptr;
        if (SUCCEEDED(fv->ItemCount(SVGIO_SELECTION, &total)) && total > 0 &&
            SUCCEEDED(fv->GetSelectionMarkedItem(&marked)) && marked >= 0 &&
            SUCCEEDED(fv->Item(marked, &child)) && child) {
            // 与 SelectionPaths 同一条解析口径：子 PIDL 必须带父 folder 解析，
            // 否则会被当成桌面根的子项（文件名对、父目录错）。
            IShellFolder* folder = nullptr;
            fv->GetFolder(IID_IShellFolder, reinterpret_cast<void**>(&folder));
            IShellItem* item = nullptr;
            if (folder && SUCCEEDED(SHCreateItemWithParent(nullptr, folder, child, IID_IShellItem,
                                                          reinterpret_cast<void**>(&item))) &&
                item) {
                PWSTR name = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_DESKTOPABSOLUTEEDITING, &name)) && name) {
                    path = name;
                    CoTaskMemFree(name);
                }
                item->Release();
            }
            if (folder) folder->Release();
            CoTaskMemFree(child);
        }
        fv->Release();
    }
    view->Release();
    return path;
}

void ShellView::SelectPaths(const std::vector<std::wstring>& paths) {
    if (!browser_) return;
    IShellView* view = CurrentView();
    if (!view) {
        LogDbg(L"[sel] restore aborted: no current view (%d)", static_cast<int>(paths.size()));
        return;
    }
    // 【空集合 = 清空选中】以前这里直接 return，于是自绘列表里取消选中之后 shell
    // 仍保留旧选中 —— 接着按 Delete / Ctrl+C 作用的还是那一批文件，用户看到的
    // 是"没选中的东西被删了"。SelectItem(nullptr, SVSI_DESELECTOTHERS) 是文档里
    // 清空整个选中的写法（第二个参数是"对其余项做什么"，不是"对 nullptr 做什么"）。
    if (paths.empty()) {
        view->SelectItem(nullptr, SVSI_DESELECTOTHERS);
        view->Release();
        return;
    }
    IFolderView* fv = nullptr;
    if (FAILED(view->QueryInterface(IID_IFolderView, reinterpret_cast<void**>(&fv))) || !fv) {
        LogDbg(L"[sel] restore aborted: no IFolderView (%d)", static_cast<int>(paths.size()));
        view->Release();
        return;
    }
    // SelectItem 要**相对当前 folder 的子 pidl**；SHParseDisplayName 给绝对 pidl。
    // 由 IPersistFolder2::GetCurPIDL 拿 folder 绝对 pidl，再 ILFindChild 切出子段
    // （返回值指向 abs 内部，不单独释放）。条目不存在/目录已变 → 解析失败静默跳过。
    IPersistFolder2* pf = nullptr;
    PIDLIST_ABSOLUTE folder = nullptr;
    if (SUCCEEDED(fv->GetFolder(IID_IPersistFolder2, reinterpret_cast<void**>(&pf))) && pf) {
        pf->GetCurFolder(&folder);   // MinGW 的 IPersistFolder2 方法名（SDK 叫 GetCurPIDL）
        pf->Release();
    }
    if (!folder) {
        LogDbg(L"[sel] restore aborted: no folder pidl (%d)", static_cast<int>(paths.size()));
        fv->Release();
        view->Release();
        return;
    }
    int restored = 0;
    for (size_t i = 0; i < paths.size(); ++i) {
        PIDLIST_ABSOLUTE abs = nullptr;
        if (FAILED(SHParseDisplayName(paths[i].c_str(), nullptr, &abs, 0, nullptr)) || !abs)
            continue;
        const PCUITEMID_CHILD child = ILFindChild(folder, abs);
        if (child) {
            // 首条清掉旧选中；后续追加。失败静默：恢复是尽力语义。
            const UINT flags = (i == 0) ? (SVSI_SELECT | SVSI_DESELECTOTHERS) : SVSI_SELECT;
            if (SUCCEEDED(view->SelectItem(child, flags))) ++restored;
        }
        ILFree(abs);
    }
    LogDbg(L"[sel] restored %d/%d", restored, static_cast<int>(paths.size()));
    ILFree(folder);
    fv->Release();
    view->Release();
}

void ShellView::ClearThemeRestorePidls() {
    for (PIDLIST_ABSOLUTE pidl : themeRestorePidls_) ILFree(pidl);
    themeRestorePidls_.clear();
}

unsigned ShellView::CaptureSelectionPidls(unsigned cap,
                                          std::vector<PIDLIST_ABSOLUTE>& out) {
    ClearThemeRestorePidls();
    if (!browser_ || cap == 0) return 0;
    IShellView* view = CurrentView();
    if (!view) return 0;
    IFolderView* fv = nullptr;
    if (FAILED(view->QueryInterface(IID_IFolderView, reinterpret_cast<void**>(&fv))) || !fv) {
        view->Release();
        return 0;
    }
    IPersistFolder2* pf = nullptr;
    PIDLIST_ABSOLUTE folder = nullptr;
    if (SUCCEEDED(fv->GetFolder(IID_IPersistFolder2, reinterpret_cast<void**>(&pf))) && pf) {
        pf->GetCurFolder(&folder);
        pf->Release();
    }
    if (!folder) {
        fv->Release();
        view->Release();
        return 0;
    }
    IEnumIDList* en = nullptr;
    if (SUCCEEDED(fv->Items(SVGIO_SELECTION, IID_IEnumIDList,
                            reinterpret_cast<void**>(&en))) &&
        en) {
        for (unsigned taken = 0; taken < cap; ++taken) {
            PITEMID_CHILD child = nullptr;
            if (en->Next(1, &child, nullptr) != S_OK || !child) break;
            // Items() 给的是相对当前文件夹的 child PIDL；与 folder 拼成绝对路径。
            // ILCombine 返回新分配的 PIDL，直接交给 out 持有。
            PIDLIST_ABSOLUTE abs = ILCombine(folder, child);
            if (abs) out.push_back(abs);
            CoTaskMemFree(child);
        }
        en->Release();
    }
    ILFree(folder);
    fv->Release();
    view->Release();
    return static_cast<unsigned>(out.size());
}

void ShellView::SelectPidls(const std::vector<PIDLIST_ABSOLUTE>& pidls) {
    if (pidls.empty() || !browser_) return;
    IShellView* view = CurrentView();
    if (!view) return;
    IFolderView* fv = nullptr;
    if (FAILED(view->QueryInterface(IID_IFolderView, reinterpret_cast<void**>(&fv))) || !fv) {
        view->Release();
        return;
    }
    IPersistFolder2* pf = nullptr;
    PIDLIST_ABSOLUTE folder = nullptr;
    if (SUCCEEDED(fv->GetFolder(IID_IPersistFolder2, reinterpret_cast<void**>(&pf))) && pf) {
        pf->GetCurFolder(&folder);
        pf->Release();
    }
    if (!folder) {
        fv->Release();
        view->Release();
        return;
    }
    int restored = 0;
    for (size_t i = 0; i < pidls.size(); ++i) {
        const PCUITEMID_CHILD child = ILFindChild(folder, pidls[i]);
        if (child) {
            const UINT flags = (i == 0) ? (SVSI_SELECT | SVSI_DESELECTOTHERS) : SVSI_SELECT;
            if (SUCCEEDED(view->SelectItem(child, flags))) ++restored;
        }
    }
    LogDbg(L"[sel] restored pidl %d/%d", restored, static_cast<int>(pidls.size()));
    ILFree(folder);
    fv->Release();
    view->Release();
}
