// 自绘条目容器的 UIA **项** provider（标签/书签/文件列表共用），设计见 tab_uia.h。
// 条目数据只在 UI 线程：查询一律 SendMessage 回 UI 线程，provider 不碰宿主成员。
//
// 【为什么与根 provider 分处两个文件】两者互相引用（根造子项、项回指根），
// 放一个文件里会一路长到 500 行以上。拆开后项这边只知道 tab_uia_internal.h 里
// 那三个 FindRoot* 与工厂，不认识根的具体类（见那个文件头的说明）。
#include "tab_uia_internal.h"

namespace {

using uia::detail::kIID_Fragment;
using uia::detail::kIID_FragmentRoot;
using uia::detail::kIID_Invoke;
using uia::detail::kIID_SelectionItem;
using uia::detail::kIID_Simple;
using uia::detail::MakeRuntimeId;
using uia::detail::SetBool;
using uia::detail::SetInt;
using uia::detail::SetString;

class TabItemProvider final : public IRawElementProviderSimple,
                              public IRawElementProviderFragment,
                              public ISelectionItemProvider,
                              public IInvokeProvider {
public:
    // 存稳定 id 而非下标：重排后旧下标指向别的标签，Invoke 会切错对象。
    // 下标只作**提示**（hint_），用前必须核对 id。
    TabItemProvider(HWND hwnd, const std::wstring& id, const uia::Traits& traits, int hint)
        : hwnd_(hwnd), id_(id), traits_(traits), hint_(hint) {}
    ~TabItemProvider() = default;

    // ---- IUnknown ----
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_INVALIDARG;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, kIID_Simple))
            *ppv = static_cast<IRawElementProviderSimple*>(this);
        else if (IsEqualIID(riid, kIID_Fragment))
            *ppv = static_cast<IRawElementProviderFragment*>(this);
        else if (IsEqualIID(riid, kIID_SelectionItem))
            *ppv = static_cast<ISelectionItemProvider*>(this);
        else if (IsEqualIID(riid, kIID_Invoke))
            *ppv = static_cast<IInvokeProvider*>(this);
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
        if (n == 0) delete this;
        return n;
    }

    // ---- IRawElementProviderSimple ----
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = ProviderOptions_ServerSideProvider;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID id, IUnknown** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = nullptr;
        if (id == UIA_SelectionItemPatternId) {
            *pRetVal = static_cast<ISelectionItemProvider*>(this);
            AddRef();
        } else if (id == UIA_InvokePatternId) {
            *pRetVal = static_cast<IInvokeProvider*>(this);
            AddRef();
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id, VARIANT* pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        uia::ItemInfo info;
        QueryInfo(&info);
        switch (id) {
        case UIA_NamePropertyId: SetString(pRetVal, info.name.c_str()); break;
        // ControlType 来自 traits：标签/书签是 TabItem(50019)，文件列表是
        // ListItem(50007)。写死成 50019 会让文件列表的每一行被读屏念成"标签页"。
        case UIA_ControlTypePropertyId: SetInt(pRetVal, traits_.itemControlType); break;
        case UIA_AutomationIdPropertyId: {
            const std::wstring s = std::wstring(traits_.automationPrefix) + id_;
            SetString(pRetVal, s.c_str());
            break;
        }
        case UIA_HelpTextPropertyId: SetString(pRetVal, info.path.c_str()); break;
        // 列值的唯一出口：文件列表把"类型 · 大小 · 修改时间"塞在这里。
        // 空串 ⇒ 不提供（VT_EMPTY），否则读屏会给每一项念一个空字段。
        case UIA_ItemStatusPropertyId:
            if (info.status.empty()) VariantInit(pRetVal);
            else SetString(pRetVal, info.status.c_str());
            break;
        case UIA_IsControlElementPropertyId:
        case UIA_IsContentElementPropertyId:
        case UIA_IsEnabledPropertyId:
        case UIA_IsKeyboardFocusablePropertyId: SetBool(pRetVal, TRUE); break;
        // HasKeyboardFocus = 键盘焦点在此，不是"活动标签"/"选中项"；
        // 拿 selected 冒充会让读屏把无焦点项读成当前焦点（多选列表里尤其错：
        // 12 个选中项会被念成 12 个焦点）。宿主给了 focused 就听它，没给才回落。
        case UIA_HasKeyboardFocusPropertyId:
            // "这一项有键盘焦点" = 它是宿主给出的焦点项（或单选容器的选中项）
            // **且**宿主窗口本身持有焦点。后半句不能用 GetFocus()，见
            // detail::WindowHasFocus 的说明。
            SetBool(pRetVal, (info.focused >= 0 ? info.focused != 0 : info.selected) &&
                                 uia::detail::WindowHasFocus(hwnd_));
            break;
        default: VariantInit(pRetVal); break;   // 不支持 → VT_EMPTY
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_OK;
    }

    // ---- IRawElementProviderFragment ----
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection dir,
                                       IRawElementProviderFragment** pRetVal) override;
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        uia::ItemInfo info;
        QueryInfo(&info);
        POINT pts[2] = {{info.rect.left, info.rect.top}, {info.rect.right, info.rect.bottom}};
        MapWindowPoints(hwnd_, nullptr, pts, 2);
        pRetVal->left = pts[0].x;
        pRetVal->top = pts[0].y;
        pRetVal->width = pts[1].x - pts[0].x;
        pRetVal->height = pts[1].y - pts[0].y;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** pRetVal) override;
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = MakeRuntimeId(hwnd_, CurrentIndex() + 1);
        return *pRetVal ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() override {
        // 多选容器：只移焦点行。UIA 客户端在 Add/Remove/Select **之前**都会先
        // 调一次 SetFocus，若这里做单选替换，紧随其后的 Add 就成了空操作
        // （目标项已经被选中了）。单选容器保持"焦点过去即选中"。
        SendMessageW(hwnd_, traits_.multiSelect ? uia::kMsgFocus : uia::kMsgSelect,
                     static_cast<WPARAM>(CurrentIndex()), 0);
        // 多选容器在 UI 线程上自己 SetFocus（kMsgFocus 的处理里）——从 UIA 的线程
        // 对别的线程的窗口调 ::SetFocus 是无效的（只改调用线程的焦点）。
        if (!traits_.multiSelect) ::SetFocus(hwnd_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_OK;
    }

    // ---- ISelectionItemProvider ----
    HRESULT STDMETHODCALLTYPE Select() override {
        SendMessageW(hwnd_, uia::kMsgSelect, static_cast<WPARAM>(CurrentIndex()), 0);
        return S_OK;
    }
    // 单选容器（标签栏/书签栏）没有"追加"这回事：保持空实现。
    // 多选容器（文件列表）必须真做 —— UIA 客户端用 Ctrl+空格 加选时走这里，
    // 空实现的表现是"读屏用户永远只能选一个文件"，连复制两个文件都做不到。
    HRESULT STDMETHODCALLTYPE AddToSelection() override {
        if (traits_.multiSelect)
            SendMessageW(hwnd_, uia::kMsgAddSelect, static_cast<WPARAM>(CurrentIndex()), 0);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override {
        if (traits_.multiSelect)
            SendMessageW(hwnd_, uia::kMsgRemoveSelect, static_cast<WPARAM>(CurrentIndex()), 0);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL* pRetVal) override {
        if (!pRetVal) return E_INVALIDARG;
        uia::ItemInfo info;
        QueryInfo(&info);
        *pRetVal = info.selected ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_SelectionContainer(IRawElementProviderSimple** pRetVal) override;

    // ---- IInvokeProvider ----
    // Invoke = 执行默认动作（标签=切换，书签=打开，文件=打开），与 Select 语义不同；
    // 故发 kMsgInvoke 交各容器自己处理（E23：原先误发 kMsgSelect 导致只移焦点）。
    HRESULT STDMETHODCALLTYPE Invoke() override {
        SendMessageW(hwnd_, uia::kMsgInvoke, static_cast<WPARAM>(CurrentIndex()), 0);
        return S_OK;
    }

private:
    int Count() const {
        return static_cast<int>(SendMessageW(hwnd_, uia::kMsgCount, 0, 0));
    }
    // 按 id 现查下标。**先核对提示下标**：UIA 客户端枚举 n 项时每项都要问一次
    // 位置（get_Name / get_ItemStatus / GetRuntimeId 全走这里），逐项线性扫描就是
    // O(n²) —— 实测 2000 行的目录 FindAll(Children) 直接撞 UIA 的 COM 调用超时。
    // 提示只用来**定位候选**，命中仍以 id 相等为准，所以重排/筛选之后不会指错项。
    int CurrentIndex() const {
        uia::ItemInfo info;
        if (hint_ >= 0 && SendMessageW(hwnd_, uia::kMsgItem, static_cast<WPARAM>(hint_),
                                       reinterpret_cast<LPARAM>(&info)) &&
            info.id == id_)
            return hint_;
        hint_ = -1;
        for (int i = 0, n = Count(); i < n; ++i) {
            if (SendMessageW(hwnd_, uia::kMsgItem, i, reinterpret_cast<LPARAM>(&info)) &&
                info.id == id_) {
                hint_ = i;
                return i;
            }
        }
        return -1;
    }
    void QueryInfo(uia::ItemInfo* info) const {
        if (info) SendMessageW(hwnd_, uia::kMsgItem, static_cast<WPARAM>(CurrentIndex()),
                               reinterpret_cast<LPARAM>(info));
    }

    LONG refs_ = 1;
    HWND hwnd_ = nullptr;
    std::wstring id_;      // 稳定身份（TabRef::id / 书签 id / 文件路径），跨重排不变
    uia::Traits traits_;   // automationId 前缀与两个 ControlType 来自这里
    // 上次算出的下标。mutable：CurrentIndex() 是 const（查询不该改语义），
    // 但它顺手把结果记住，下一次同样的调用就不用再扫。
    mutable int hint_ = -1;
};

HRESULT TabItemProvider::Navigate(NavigateDirection dir, IRawElementProviderFragment** pRetVal) {
    if (!pRetVal) return E_INVALIDARG;
    *pRetVal = nullptr;
    if (dir == NavigateDirection_Parent) {
        // FindRootFragment 已带引用返回，这里再 AddRef 会凭空多出一层导致内存泄漏。
        *pRetVal = uia::detail::FindRootFragment(hwnd_);
        return S_OK;
    }
    const int n = Count();
    const int cur = CurrentIndex();
    int target = -1;
    if (dir == NavigateDirection_NextSibling && cur + 1 < n) target = cur + 1;
    if (dir == NavigateDirection_PreviousSibling && cur > 0) target = cur - 1;
    if (target >= 0) {
        uia::ItemInfo info;
        SendMessageW(hwnd_, uia::kMsgItem, static_cast<WPARAM>(target),
                     reinterpret_cast<LPARAM>(&info));
        *pRetVal = uia::detail::NewItem(hwnd_, info.id, traits_, target);
    }
    return S_OK;
}

HRESULT TabItemProvider::get_FragmentRoot(IRawElementProviderFragmentRoot** pRetVal) {
    if (!pRetVal) return E_INVALIDARG;
    // FindRootFragmentRoot 已带引用返回，转入接口指针不再额外 AddRef。
    *pRetVal = uia::detail::FindRootFragmentRoot(hwnd_);
    return S_OK;
}

HRESULT TabItemProvider::get_SelectionContainer(IRawElementProviderSimple** pRetVal) {
    if (!pRetVal) return E_INVALIDARG;
    *pRetVal = uia::detail::FindRootSimple(hwnd_);
    return S_OK;
}

}  // namespace

namespace uia::detail {

IRawElementProviderFragment* NewItem(HWND hwnd, const std::wstring& id, const Traits& t,
                                     int hint) {
    return new TabItemProvider(hwnd, id, t, hint);
}

}  // namespace uia::detail
