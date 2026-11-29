// 自绘条目容器的 UIA **根** provider + 注册表 + 对外入口，设计见 tab_uia.h。
// 项 provider 在 tab_uia_item.cpp（两者互相引用，拆开才不撞单文件上限）。
// 条目数据只在 UI 线程：查询一律 SendMessage 回 UI 线程，provider 不碰宿主成员。
#include "tab_uia_internal.h"

#include "tab_strip.h"

#include <uiautomationcoreapi.h>

#include <cstdlib>
#include <map>
#include <mutex>

// TabTraitsFor：标签栏的 Traits 具体值（书签栏的见 bookmark_bar_uia.cpp，
// 文件列表的见 custom_file_list_uia.cpp）。
uia::Traits uia::TabTraitsFor(TabStrip* s) {
    Traits t;
    t.rootName = L"标签栏";
    t.rootControlType = 50018;              // UIA_TabControlTypeId
    t.itemControlType = 50019;              // UIA_TabItemControlTypeId
    t.automationPrefix = L"tab.";
    t.owner = s;
    return t;
}

namespace {

using uia::detail::kIID_Fragment;
using uia::detail::kIID_FragmentRoot;
using uia::detail::kIID_Simple;
using uia::detail::MakeRuntimeId;
using uia::detail::SetBool;
using uia::detail::SetInt;
using uia::detail::SetString;

class TabRootProvider;

std::mutex g_mtx;
std::map<HWND, TabRootProvider*> g_roots;

class TabRootProvider final : public IRawElementProviderSimple,
                              public IRawElementProviderFragment,
                              public IRawElementProviderFragmentRoot {
public:
    TabRootProvider(HWND hwnd, const uia::Traits& traits) : hwnd_(hwnd), traits_(traits) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_INVALIDARG;
        if (IsEqualIID(riid, kIID_FragmentRoot))
            *ppv = static_cast<IRawElementProviderFragmentRoot*>(this);
        else if (IsEqualIID(riid, kIID_Fragment))
            *ppv = static_cast<IRawElementProviderFragment*>(this);
        else if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, kIID_Simple))
            *ppv = static_cast<IRawElementProviderSimple*>(this);
        else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = InterlockedDecrement(&refs_);
        if (n == 0) {
            {
                std::lock_guard<std::mutex> lock(g_mtx);
                auto it = g_roots.find(hwnd_);
                if (it != g_roots.end() && it->second == this) g_roots.erase(it);
            }
            delete this;
        }
        return n;
    }

    // ---- Simple ----
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = ProviderOptions_ServerSideProvider;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID, IUnknown** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id, VARIANT* pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        switch (id) {
        case UIA_NamePropertyId: SetString(pRetVal, traits_.rootName); break;
        // 来自 traits：标签栏/书签栏是 Tab(50018)，文件列表是 List(50008)。
        // 这个字段以前声明了却没人读，两栏都写死 50018 —— 文件列表接进来就会
        // 被读屏念成"标签栏"，而且没有任何一处会报错。
        case UIA_ControlTypePropertyId: SetInt(pRetVal, traits_.rootControlType); break;
        case UIA_IsControlElementPropertyId:
        case UIA_IsContentElementPropertyId:
        case UIA_IsEnabledPropertyId: SetBool(pRetVal, TRUE); break;
        default: VariantInit(pRetVal); break;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_OK;
    }

    // ---- FragmentRoot ----
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y,
                                                       IRawElementProviderFragment** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = nullptr;
        POINT pt{static_cast<LONG>(x), static_cast<LONG>(y)};
        ScreenToClient(hwnd_, &pt);
        const int n = Count();
        for (int i = 0; i < n; ++i) {
            uia::ItemInfo info;
            QueryInfo(i, &info);
            if (PtInRect(&info.rect, pt)) {
                *pRetVal = uia::detail::NewItem(hwnd_, info.id, traits_, i);
                return S_OK;
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = nullptr;
        // 先找"显式焦点项"，找不到才回落到第一个选中项。
        // 【为什么要回落】标签栏/书签栏的 ItemInfo 没有 focused（恒 -1），它们
        // 的"活动项"就是 selected —— 保持原有行为。文件列表多选时 selected
        // 有 12 个，真正的焦点行只有一个，必须按 focused 认。
        // 【为什么要 anyExplicit】宿主一旦提供了 focused（文件列表），
        // 全 0 表示"当前没有焦点行"，此时不该拿选中项冒充焦点。
        const int n = Count();
        bool anyExplicit = false;
        bool haveFallback = false;
        std::wstring fallbackId;
        int fallbackIdx = -1;
        for (int i = 0; i < n; ++i) {
            uia::ItemInfo info;
            QueryInfo(i, &info);
            if (info.focused >= 0) anyExplicit = true;
            if (info.focused == 1) {
                *pRetVal = uia::detail::NewItem(hwnd_, info.id, traits_, i);
                return S_OK;
            }
            if (!haveFallback && info.selected) {
                haveFallback = true;
                fallbackIdx = i;
                fallbackId = info.id;
            }
        }
        if (haveFallback && !anyExplicit)
            *pRetVal = uia::detail::NewItem(hwnd_, fallbackId, traits_, fallbackIdx);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() override {
        ::SetFocus(hwnd_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection dir,
                                       IRawElementProviderFragment** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = nullptr;
        const int n = Count();
        if (n == 0) return S_OK;
        const int at = dir == NavigateDirection_FirstChild ? 0 :
                       dir == NavigateDirection_LastChild ? n - 1 : -1;
        if (at >= 0) {
            uia::ItemInfo info;
            QueryInfo(at, &info);
            *pRetVal = uia::detail::NewItem(hwnd_, info.id, traits_, at);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        POINT pts[2] = {{rc.left, rc.top}, {rc.right, rc.bottom}};
        MapWindowPoints(hwnd_, nullptr, pts, 2);
        pRetVal->left = pts[0].x;
        pRetVal->top = pts[0].y;
        pRetVal->width = pts[1].x - pts[0].x;
        pRetVal->height = pts[1].y - pts[0].y;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = static_cast<IRawElementProviderFragmentRoot*>(this);
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = MakeRuntimeId(hwnd_, 0);
        return *pRetVal ? S_OK : E_OUTOFMEMORY;
    }

private:
    int Count() const { return static_cast<int>(SendMessageW(hwnd_, uia::kMsgCount, 0, 0)); }
    void QueryInfo(int i, uia::ItemInfo* info) const {
        SendMessageW(hwnd_, uia::kMsgItem, static_cast<WPARAM>(i),
                     reinterpret_cast<LPARAM>(info));
    }

    LONG refs_ = 1;
    HWND hwnd_ = nullptr;
    uia::Traits traits_;   // 根名与根 ControlType 来自这里
};

}  // namespace

namespace uia::detail {

// 三个视图各自 QI 一次：调用方拿到的都是**已 AddRef** 的接口指针，
// 用完自己 Release。用 QI 而不是 static_cast，是因为这三者在本类上
// 是三个不同的基类，转换要经过 COM 的接口解析才安全。
IRawElementProviderFragmentRoot* FindRootFragmentRoot(HWND hwnd) {
    std::lock_guard<std::mutex> lock(g_mtx);
    auto it = g_roots.find(hwnd);
    if (it == g_roots.end()) return nullptr;
    IRawElementProviderFragmentRoot* p = nullptr;
    if (FAILED(it->second->QueryInterface(kIID_FragmentRoot, reinterpret_cast<void**>(&p))))
        return nullptr;
    return p;
}

IRawElementProviderFragment* FindRootFragment(HWND hwnd) {
    std::lock_guard<std::mutex> lock(g_mtx);
    auto it = g_roots.find(hwnd);
    if (it == g_roots.end()) return nullptr;
    IRawElementProviderFragment* p = nullptr;
    if (FAILED(it->second->QueryInterface(kIID_Fragment, reinterpret_cast<void**>(&p))))
        return nullptr;
    return p;
}

IRawElementProviderSimple* FindRootSimple(HWND hwnd) {
    std::lock_guard<std::mutex> lock(g_mtx);
    auto it = g_roots.find(hwnd);
    if (it == g_roots.end()) return nullptr;
    IRawElementProviderSimple* p = nullptr;
    if (FAILED(it->second->QueryInterface(kIID_Simple, reinterpret_cast<void**>(&p))))
        return nullptr;
    return p;
}

}  // namespace uia::detail

namespace uia {

LRESULT HandleGetObject(const Traits& traits, HWND hwnd, WPARAM w, LPARAM l) {
    if (!traits.owner || !hwnd) return 0;
    // EXBAR_NO_UIA_PROVIDER=1 → 不挂 provider（UIA 死锁诊断用）。
    static const bool kDisabled =
        (std::getenv("EXBAR_NO_UIA_PROVIDER") != nullptr);
    if (kDisabled) return 0;
    TabRootProvider* root = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        auto it = g_roots.find(hwnd);
        if (it == g_roots.end()) {
            root = new TabRootProvider(hwnd, traits);
            g_roots[hwnd] = root;
        } else {
            root = it->second;
        }
        root->AddRef();   // 锁内留住：与 Release(hwnd) 的竞态从这里开始被引用计数挡住
    }
    const LRESULT lr = UiaReturnRawElementProvider(hwnd, w, l, root);
    root->Release();      // 归还借出引用；UIA 那份由它自己持有
    return lr;
}

void Release(HWND hwnd) {
    TabRootProvider* root = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        auto it = g_roots.find(hwnd);
        if (it != g_roots.end()) {
            root = it->second;
            g_roots.erase(it);
        }
    }
    if (root) root->Release();
}

}  // namespace uia
