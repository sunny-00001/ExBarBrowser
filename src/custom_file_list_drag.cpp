// 自绘文件列表的拖出：把选中项拖到资源管理器 / 别的应用 / 标签栏 / 书签栏。
//
// 【为什么必须自己实现】与拖入同一个根因：自绘层盖住 shell 视图之后，鼠标按下
// 落在这层上，shell 视图的 `IDropSource` 永远启动不了，拖出也就没了。
//
// 【数据格式】不自己拼 CF_HDROP —— 那只能表达文件系统路径，丢掉命名空间项
// （此电脑/回收站/库），且第三方扩展认不出。这里走 shell 标准做法：
// 绝对 PIDL 数组 → `IShellItemArray` → `BindToHandler(BHID_DataObject)`，
// 拿到的就是资源管理器自己拖东西时用的那个 `IDataObject`（含 CFSTR_SHELLIDLIST）。
//
// 【拖动循环】用 `SHDoDragDrop`（pdsrc 传 nullptr 时它内部造一个默认拖源）。
// 自己写 IDropSource 只是重复它的实现，没有收益。
#include "custom_file_list.h"

#include <shlobj.h>
#include <shobjidl.h>

namespace {

// 路径列表 → shell 标准数据对象。返回空 = 一个都解析不了（路径已失效）。
ComPtr<IDataObject> MakeShellDataObject(const std::vector<std::wstring>& paths) {
    // 元素类型必须是 PCIDLIST_ABSOLUTE（= const PIDL）：本机 SDK 的
    // SHCreateShellItemArrayFromIDLists 收 `const PCIDLIST_ABSOLUTE*`，
    // 传 `PIDLIST_ABSOLUTE*` 会因 "ITEMIDLIST** -> const ITEMIDLIST**" 不能隐式
    // 转换而编不过（那个转换本身就是不安全的，编译器拒绝得对）。
    std::vector<PCIDLIST_ABSOLUTE> pidls;
    pidls.reserve(paths.size());
    for (const auto& p : paths) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr)) && pidl)
            pidls.push_back(pidl);
    }
    ComPtr<IDataObject> out;
    if (!pidls.empty()) {
        ComPtr<IShellItemArray> arr;
        if (SUCCEEDED(SHCreateShellItemArrayFromIDLists(static_cast<UINT>(pidls.size()),
                                                        pidls.data(), &arr)) &&
            arr) {
            arr->BindToHandler(nullptr, BHID_DataObject, IID_IDataObject,
                               reinterpret_cast<void**>(&out));
        }
    }
    // PIDL 是 SHParseDisplayName 分配的，无论成败都要还。
    for (auto* p : pidls) ILFree(const_cast<PIDLIST_ABSOLUTE>(p));
    return out;
}

}  // namespace

bool CustomFileListView::BeginDragOut() {
    if (!hwnd_ || !IsWindow(hwnd_) || selectedPaths_.empty()) return false;
    const std::vector<std::wstring> paths(selectedPaths_.begin(), selectedPaths_.end());
    ComPtr<IDataObject> data = MakeShellDataObject(paths);
    if (!data) {
        LogDbg(L"[customlist] 拖出中止：%d 项都解析不出 PIDL", static_cast<int>(paths.size()));
        return false;
    }
    DWORD effect = DROPEFFECT_NONE;
    // 允许 COPY/MOVE/LINK 三种：实际用哪种由落点（对方）决定 —— 拖到别的盘是复制、
    // 拖到同一目录树是移动、拖到桌面快捷方式区域是链接。
    const HRESULT hr = SHDoDragDrop(hwnd_, data.get(), nullptr,
                                    DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK,
                                    &effect);
    if (FAILED(hr)) {
        LogDbg(L"[customlist] SHDoDragDrop 失败 hr=0x%08x", hr);
        return false;
    }
    // 移动出去了：源目录少了东西，必须重枚举。复制/链接则不用（列表没变）。
    if (effect == DROPEFFECT_MOVE) ReloadAfterExternalChange();
    LogDbg(L"[customlist] 拖出 %d 项 effect=%lu", static_cast<int>(paths.size()), effect);
    return effect != DROPEFFECT_NONE;
}
