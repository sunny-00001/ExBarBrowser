// tab_uia 的内部接口：项 provider 与根 provider 分处两个 TU，这里是它们之间
// **唯一**的耦合面。
//
// 【为什么不放进 tab_uia.h】外部（标签栏/书签栏/文件列表）只需要
// HandleGetObject 与 Release 两个入口。把工厂与查找函数也公开出去，等于允许
// 任何人绕过 WM_GETOBJECT 自己造 provider —— 那些对象的生命周期归 UIA 管，
// 造出来没人 Release 就是泄漏。
//
// 【为什么两个 provider 必须分开】它们互相引用（根要造子项、项要回指根），
// 放在一个文件里会一路长到 500 行以上（撞 AGENTS.md §3 的单文件上限）。
// 拆开之后互相只见这三类声明，不认识对方的类。
#pragma once
#include "tab_uia.h"

#include <uiautomationcore.h>

// 不含 uiautomationclient.h（clang C++ 报 enum 前向声明错）；id 按 SDK 值本地登记。
#ifndef UIA_NamePropertyId
#define UIA_NamePropertyId 30005
#define UIA_ControlTypePropertyId 30003
#define UIA_AutomationIdPropertyId 30011
#define UIA_HelpTextPropertyId 30013
#define UIA_IsControlElementPropertyId 30016
#define UIA_IsContentElementPropertyId 30017
#define UIA_IsEnabledPropertyId 30010
#define UIA_IsKeyboardFocusablePropertyId 30009
#define UIA_HasKeyboardFocusPropertyId 30008
#define UIA_ItemStatusPropertyId 30026
#define UIA_TabControlTypeId 50018
#define UIA_TabItemControlTypeId 50019
#define UIA_SelectionItemPatternId 10010
#define UIA_InvokePatternId 10000
#endif

#include <oleauto.h>

namespace uia::detail {

// 本地 IID：不依赖 uuid.lib 是否收录 UIA 的 GUID。
// 头文件里的 const 对象是**内部链接**，每个 TU 各存一份 —— GUID 只用来比较，
// 重复无害，且比 inline 变量少一层 ODR 顾虑。
const GUID kIID_Simple = {0xd6dd68d1, 0x86fd, 0x4332, {0x86, 0x66, 0x9a, 0xbe, 0xde, 0xa2, 0xd2, 0x4c}};
const GUID kIID_Fragment = {0xf7063da8, 0x8359, 0x439c, {0x92, 0x97, 0xbb, 0xc5, 0x29, 0x9a, 0x7d, 0x87}};
const GUID kIID_FragmentRoot = {0x620ce2a5, 0xab8f, 0x40a9, {0x86, 0xcb, 0xde, 0x3c, 0x75, 0x59, 0x9b, 0x58}};
const GUID kIID_SelectionItem = {0x2acad808, 0xb2d4, 0x452d, {0xa4, 0x07, 0x91, 0xff, 0x1a, 0xd1, 0x67, 0xb2}};
const GUID kIID_Invoke = {0x54fcb24b, 0xe18e, 0x47a2, {0xb4, 0xd3, 0xec, 0xcb, 0xe7, 0x75, 0x99, 0xa2}};

// 项 provider 工厂。根那边（ElementProviderFromPoint / Navigate / GetFocus）
// 只通过它造子元素，不认识具体类 —— 否则两个 TU 互相 include 成环。
//
// `hint` = 造这个元素时它所在的下标。**不是身份**（身份是 id），只是让项 provider
// 的"我在第几个"从 O(n) 变成 O(1)：文件列表能有上万行，而 UIA 客户端枚举 n 项时
// 每项都要问一次位置 —— 逐项线性扫描就是 O(n²)。实测 2000 行的目录，
// FindAll(Children) 直接撞 UIA 的 COM 调用超时（读屏看到的是"列表读不出来"）。
// 命中不了（重排/筛选之后）就回落到线性扫描，语义不变。
IRawElementProviderFragment* NewItem(HWND hwnd, const std::wstring& id, const Traits& t,
                                     int hint = -1);

// 取该窗口根 provider 的三种接口视图。**各自已 AddRef**，调用方负责 Release。
// 不存在时返回 nullptr —— 项 provider 不能顺手把根"重建"出来：窗口销毁之后
// 再造一个根，UIA 客户端会拿到一个永远查不到数据的对象。
IRawElementProviderFragmentRoot* FindRootFragmentRoot(HWND hwnd);
IRawElementProviderFragment* FindRootFragment(HWND hwnd);
IRawElementProviderSimple* FindRootSimple(HWND hwnd);

// ---- VARIANT / SAFEARRAY 小工具（纯函数，无状态，两 TU 共用）----

inline SAFEARRAY* MakeRuntimeId(HWND hwnd, int child) {
    SAFEARRAY* a = SafeArrayCreateVector(VT_I4, 0, 2);
    LONG* p = nullptr;
    if (!a || FAILED(SafeArrayAccessData(a, reinterpret_cast<void**>(&p)))) {
        if (a) SafeArrayDestroy(a);
        return nullptr;
    }
    p[0] = static_cast<LONG>(reinterpret_cast<ULONG_PTR>(hwnd));
    p[1] = child;
    SafeArrayUnaccessData(a);
    return a;
}

inline void SetString(VARIANT* v, const wchar_t* s) {
    VariantInit(v);
    v->vt = VT_BSTR;
    v->bstrVal = SysAllocString(s ? s : L"");
}

inline void SetInt(VARIANT* v, LONG n) {
    VariantInit(v);
    v->vt = VT_I4;
    v->lVal = n;
}

inline void SetBool(VARIANT* v, BOOL b) {
    VariantInit(v);
    v->vt = VT_BOOL;
    v->boolVal = b ? VARIANT_TRUE : VARIANT_FALSE;
}

// 该窗口是否持有键盘焦点。
//
// 【为什么不能用 GetFocus()】provider 的方法**不在 UI 线程上执行**：UIA 在自己的
// 线程里回调它们（这也是"数据一律 SendMessage 回 UI 线程"的原因）。GetFocus()
// 是**线程相关**的 —— 它返回"调用线程消息队列里的焦点窗口"，在 UIA 的线程上
// 恒为 NULL。于是 UIA_HasKeyboardFocus 永远是 FALSE：读屏软件因此认为整个控件
// 没有焦点，念出来的每一项都不带"当前项"语义，而任何一步都不报错。
// GetGUIThreadInfo 问的是**目标窗口所属线程**的 GUI 状态，与调用线程无关。
inline bool WindowHasFocus(HWND hwnd) {
    if (!hwnd) return false;
    const DWORD tid = GetWindowThreadProcessId(hwnd, nullptr);
    if (!tid) return false;
    GUITHREADINFO gti{};
    gti.cbSize = sizeof(gti);
    if (!GetGUIThreadInfo(tid, &gti)) return false;
    return gti.hwndFocus == hwnd;
}

}  // namespace uia::detail
