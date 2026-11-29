// 外部拖放 → 地址栏导航：把文件夹从 Explorer / 书签栏 / 标签栏拖到地址框，
// 松手即导航到该文件夹（Explorer / Opus / TC 同口径）。
//
// 数据解析复用 drop_paths.h 的唯一实现（与书签栏/标签栏同源），本文件只负责
// 落点判定与导航提交 —— 拖到栏上别的区域（按钮/搜索框/面包屑）不接受。
#include "nav_bar.h"

#include "drop_paths.h"
#include "log.h"
#include "text_file.h"   // tf::IsDirectory

#include <shlobj.h>

namespace {

POINT PointFrom(POINTL pt) {
    return POINT{static_cast<LONG>(pt.x), static_cast<LONG>(pt.y)};
}

bool IsFolder(const std::wstring& p) {
    return nav::IsNamespace(p) || tf::IsDirectory(p);
}

class DropTarget : public IDropTarget {
public:
    DropTarget() : ref_(1) {}
    virtual ~DropTarget() {
        if (data_) data_->Release();  // 配对 DragEnter 里的 AddRef
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* pdo, DWORD, POINTL pt,
                                        DWORD* pdwEffect) override {
        if (!pdwEffect) return E_POINTER;
        *pdwEffect = Acceptable(pdo, PointFrom(pt)) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* pdwEffect) override {
        if (!pdwEffect) return E_POINTER;
        *pdwEffect = Acceptable(data_, PointFrom(pt)) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        ClearData();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* pdo, DWORD, POINTL pt,
                                   DWORD* pdwEffect) override {
        if (!pdwEffect) return E_POINTER;
        bool done = false;
        if (owner_ && owner_->IsAddressFieldPoint(PointFrom(pt))) {
            // 拖进来可能是一组文件：取第一个**目录**，文件不导航。
            for (const auto& p : ExtractDroppedPaths(pdo)) {
                if (owner_->ApplyDroppedPath(PointFrom(pt), p)) {
                    done = true;
                    break;
                }
            }
        }
        ClearData();
        *pdwEffect = done ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        LogDbg(L"[navdrop] drop ok=%d", done ? 1 : 0);
        return S_OK;
    }

    void Set(HWND h, NavBar* owner) {
        hwnd_ = h;
        owner_ = owner;
    }

private:
    // DragOver 不收到 IDataObject*（COM 接口签名就没有），只能在 DragEnter
    // 存下来。跨帧的 COM 指针必须 AddRef —— 借用指针会在拖拽中失效。
    void ClearData() {
        if (data_) data_->Release();
        data_ = nullptr;
        hasFolder_ = false;
    }

    // 返回 true = 换了新数据对象，需要重新解析一次；DragOver 传进来的还是
    // 同一个（ DragEnter 存下的）对象，就不必再枚举一遍 PIDL 数组。
    bool KeepData(IDataObject* pdo) {
        if (data_ == pdo) return false;
        ClearData();
        data_ = pdo;
        if (data_) data_->AddRef();
        return true;
    }

    bool Acceptable(IDataObject* pdo, POINT screen) {
        const bool fresh = KeepData(pdo);
        // 数据解析必须先于落点判断：注册目标是整个 NavBar 窗口，DragEnter
        // 完全可能落在按钮/面包屑上；那时若跳过解析，hasFolder_ 保持 false，
        // 之后拖到地址框上（DragOver 的 fresh 恒 false）会被误拒。
        if (fresh) {
            hasFolder_ = false;
            for (const auto& p : ExtractDroppedPaths(pdo)) {
                if (IsFolder(p)) {
                    hasFolder_ = true;
                    break;
                }
            }
        }
        if (!owner_ || !pdo || !owner_->IsAddressFieldPoint(screen)) return false;
        return hasFolder_;
    }

    ULONG ref_ = 1;
    HWND hwnd_ = nullptr;
    NavBar* owner_ = nullptr;
    IDataObject* data_ = nullptr;  // DragEnter 存下并 AddRef（DragOver 签名不带它）
    bool hasFolder_ = false;       // data_ 的解析缓存，换对象才重算
};

DropTarget* g_drop = nullptr;

}  // namespace

bool NavBar::IsAddressFieldPoint(POINT screen) const {
    if (!hwnd_) return false;
    POINT client = screen;
    ScreenToClient(hwnd_, &client);
    return client.x >= fieldRc_.left && client.x < fieldRc_.right &&
           client.y >= fieldRc_.top && client.y < fieldRc_.bottom;
}

bool NavBar::ApplyDroppedPath(POINT screen, const std::wstring& path) {
    if (!IsAddressFieldPoint(screen) || !IsFolder(path)) return false;
    // 拖进来的已是 shell 解析串（盘符路径或 ::{GUID}），不再过 FromUserText。
    if (onNavigate_) return onNavigate_(path);
    return false;
}

void NavDropAttach(HWND bar, NavBar* owner) {
    if (!bar || !owner || g_drop) return;
    DropTarget* t = new DropTarget();
    t->Set(bar, owner);
    if (SUCCEEDED(RegisterDragDrop(bar, t))) {
        g_drop = t;  // 窗口持一份引用
    } else {
        t->Release();
    }
}

void NavDropDetach(HWND bar) {
    if (!bar || !g_drop) return;
    RevokeDragDrop(bar);
    g_drop->Release();  // 配对 RegisterDragDrop 成功时的引用
    g_drop = nullptr;
}
