#include "tab_drop.h"

#include "commands.h"
#include "drop_paths.h"
#include "json.h"
#include "log.h"
#include "nav_path.h"   // nav::IsNamespace：命名空间项不能作为 fs.copy.to 的 to
#include "tab_strip.h"

#include <shlobj.h>

#include <vector>

namespace {

// 悬停激活阈值（ms）：停够一会儿才把目标标签切到前台。
// 掠过一串标签时不会一路把激活态晃过去（dopus/Chrome 同款手感）。
constexpr ULONGLONG kDropHoverActivateMs = 600;

// 这个数据对象里有没有我们能解析的东西。**必须在 DragEnter 就判**：
// 否则拖一段文字/一张图片进来也会亮起"可放置"高亮，松手却什么都不发生
// （用户以为功能坏了）。判据只看格式，不真解析 —— DragOver 每帧都调。
bool HasShellItems(IDataObject* pdo) {
    if (!pdo) return false;
    FORMATETC fe = {};
    fe.dwAspect = DVASPECT_CONTENT;
    fe.lindex = -1;
    fe.tymed = TYMED_HGLOBAL;
    const UINT cfIdList = RegisterClipboardFormatW(CFSTR_SHELLIDLIST);
    if (cfIdList) {
        fe.cfFormat = static_cast<CLIPFORMAT>(cfIdList);
        if (pdo->QueryGetData(&fe) == S_OK) return true;
    }
    fe.cfFormat = CF_HDROP;
    return pdo->QueryGetData(&fe) == S_OK;
}

class TabDropTarget final : public IDropTarget {
public:
    TabDropTarget() = default;
    ~TabDropTarget() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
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

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* pdo, DWORD, POINTL,
                                        DWORD* pdwEffect) override {
        if (!pdwEffect) return E_POINTER;
        usable_ = HasShellItems(pdo);
        // 保留数据对象支持的 effect 位：虚拟项常是 MOVE|LINK，强制 COPY 会被系统
        // 对 LINK-only 项取消拖放（与书签栏同款处理）。
        if (usable_)
            *pdwEffect &= (DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK);
        else
            *pdwEffect = DROPEFFECT_NONE;
        Highlight(usable_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* pdwEffect) override {
        if (!pdwEffect) return E_POINTER;
        if (usable_)
            *pdwEffect &= (DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK);
        else
            *pdwEffect = DROPEFFECT_NONE;
        // pt 是屏幕坐标（IDropTarget 契约）；TabStrip 侧负责转客户区并复用命中。
        const int tab = owner_ ? owner_->TabAtScreenPoint(POINT{pt.x, pt.y}) : -1;
        if (tab != hoverTab_) {
            hoverTab_ = tab;
            hoverSince_ = GetTickCount64();
            activated_ = false;
            if (owner_) owner_->SetDropTargetTab(tab);
        } else if (tab >= 0 && !activated_ &&
                   GetTickCount64() - hoverSince_ >= kDropHoverActivateMs) {
            if (owner_) owner_->ActivateForDrop(tab);
            activated_ = true;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        usable_ = false;
        ClearHover();
        Highlight(false);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* pdo, DWORD, POINTL pt,
                                   DWORD* pdwEffect) override {
        if (!pdwEffect) return E_POINTER;
        const DWORD effect = *pdwEffect;
        const int tab = owner_ ? owner_->TabAtScreenPoint(POINT{pt.x, pt.y}) : -1;
        Highlight(false);
        usable_ = false;
        ClearHover();
        const std::vector<std::wstring> paths = ExtractDroppedPaths(pdo);

        // 落在具体标签上：把拖入项直接放进该标签所在目录（目录本身可能就是子文件夹）。
        // 落在空白/+/» 上：保持原语义 —— 每个路径开一个新标签。
        if (tab >= 0 && owner_) {
            const bool move = (effect & DROPEFFECT_MOVE) != 0;
            const int dropped = owner_->DropPathsIntoTab(tab, paths, move);
            if (dropped > 0) {
                *pdwEffect = effect;
                LogDbg(L"[tab] 拖放落标签：%d 项（%s）", dropped, move ? L"移动" : L"复制");
                return S_OK;
            }
        }

        const int opened = owner_ ? owner_->ApplyDroppedPaths(paths) : 0;
        *pdwEffect = opened > 0 ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        LogDbg(L"[tab] 拖放（走命令总线）：新标签 %d 个，跳过 %zu 个", opened,
               paths.size() - static_cast<size_t>(opened));
        return S_OK;
    }

    void Set(HWND h, TabStrip* owner) {
        hwnd_ = h;
        owner_ = owner;
    }

private:
    void Highlight(bool on) {
        if (owner_) owner_->SetDropHot(on);
    }
    void ClearHover() {
        hoverTab_ = -1;
        activated_ = false;
        if (owner_) owner_->SetDropTargetTab(-1);
    }

    ULONG ref_ = 1;
    HWND hwnd_ = nullptr;
    TabStrip* owner_ = nullptr;
    // 当前拖入的数据对象能不能解析。DragEnter 判一次，Drop 直接据此决定是否解析。
    bool usable_ = false;
    // 悬停落在哪一格、何时开始停、是否已触发过激活。换格/离开即重置，
    // 保证"一次停留只激活一次"，掠过一串标签不会把激活态一路晃过去。
    int hoverTab_ = -1;
    ULONGLONG hoverSince_ = 0;
    bool activated_ = false;
};

TabDropTarget* g_tabDrop = nullptr;

}  // namespace

void TabDropAttach(HWND strip, TabStrip* owner) {
    if (!strip || g_tabDrop) return;
    TabDropTarget* t = new TabDropTarget();
    t->Set(strip, owner);
    if (SUCCEEDED(RegisterDragDrop(strip, t))) {
        g_tabDrop = t;   // 窗口持一份引用
    } else {
        t->Release();
    }
}

void TabDropDetach(HWND strip) {
    if (!strip || !g_tabDrop) return;
    RevokeDragDrop(strip);
    g_tabDrop->Release();   // 配对 RegisterDragDrop 成功时的引用
    g_tabDrop = nullptr;
}
