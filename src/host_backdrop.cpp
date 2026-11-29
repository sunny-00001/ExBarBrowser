// 实现见 host_backdrop.h 的文件头说明。唯一包含 WinRT Composition 头的 TU。
#include "host_backdrop.h"

#include <dispatcherqueue.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>

#include <new>

using namespace winrt;
using namespace winrt::Windows::UI::Composition;
using namespace winrt::Windows::UI::Composition::Desktop;

// C++/WinRT 投影头缺失 Desktop interop（只有 ICompositorInterop），手写最小接口。
// IID 来自 Windows SDK windows.ui.composition.interop.idl，经 C#/WinRT 投影交叉核对。
struct ICompositorDesktopInterop : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateDesktopWindowTarget(
        HWND hwnd, BOOL isTopmost, IUnknown** target) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnsureOnCurrentThread() = 0;
};
static const IID kIidCompositorDesktopInterop =
    { 0x29E691FA, 0x4567, 0x4DCA, { 0xB3,0x19,0xD0,0xF2,0x07,0xEB,0x68,0x07 } };

struct HostBackdrop::Impl {
    Compositor comp{ nullptr };
    DesktopWindowTarget target{ nullptr };
    SpriteVisual visual{ nullptr };
    HWND hwnd{ nullptr };

    void Release() {
        // C++/WinRT 对象按声明析构即可；这里显式置空保证顺序（visual 靠 target）。
        visual = nullptr;
        target = nullptr;
        comp = nullptr;
        hwnd = nullptr;
    }
};

// DispatcherQueue 的生命周期由它的 controller 持有：controller 一销毁，queue 就关闭，
// 后续 Compositor() 会抛 "must initialize DispatcherQueue on this thread"。
// 探针里 controller 是全局变量活到进程退出，这里必须同样持有，不能创建后立刻 Release。
static ABI::Windows::System::IDispatcherQueueController* g_dqController = nullptr;

// 【进程级挂载标记】自绘栏位要判断"材质到底挂上了没有"（见 host_backdrop.h 的
// Active() 说明）。这里用一个进程级计数而不是每个实例一个字段：主窗口只有一个
// 实例，但栏位（五个 TU）拿不到实例，只能读这个全局。
// 用计数而不是布尔：多窗口（--new-window 会起第二个顶层窗口）时，
// 一个窗口 Detach 不该把另一个窗口的材质判成"没挂上"。
static int g_attachedCount = 0;

bool HostBackdrop::InitThread() {
    if (g_dqController) return true;
    // Compositor 要求当前线程有 DispatcherQueue；应用主线程在 main.cpp 已 OleInitialize。
    DispatcherQueueOptions opt{};
    opt.dwSize = sizeof(opt);
    opt.threadType = DQTYPE_THREAD_CURRENT;
    opt.apartmentType = DQTAT_COM_STA;
    HRESULT hr = CreateDispatcherQueueController(opt, &g_dqController);
    LogDbg(L"[hostbd] InitThread hr=0x%08x ctrl=%p", hr, g_dqController);
    if (SUCCEEDED(hr) && g_dqController) return true;
    // 已存在（HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) 等）也算初始化成功
    return hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
}

HostBackdrop::HostBackdrop() : impl_(new (std::nothrow) Impl()) {}

HostBackdrop::~HostBackdrop() {
    if (impl_) {
        impl_->Release();
        delete impl_;
    }
}

bool HostBackdrop::Attach(HWND hwnd, BackdropKind kind) {
    if (!impl_) {
        LogDbg(L"[hostbd] Attach FAIL: impl_ null");
        return false;
    }
    Detach();
    if (!hwnd || kind == BackdropKind::kNone) {
        LogDbg(L"[hostbd] Attach skip: hwnd=%p kind=%d", hwnd, static_cast<int>(kind));
        return false;
    }

    try {
        Compositor comp = Compositor();
        LogDbg(L"[hostbd] compositor ok");

        // 【属性 17 = DWMWA_USE_HOSTBACKDROPBRUSH：宿主材质的硬开关】
        // 微软文档原文："Enables a non-UWP window to use host backdrop brushes.
        // If this flag is set, then a Win32 app that calls Windows::UI::Composition
        // APIs can build transparency effects using the host backdrop brush
        // (see Compositor.CreateHostBackdropBrush)."
        // Qt Fluent Widgets 的 setMicaEffect 也是**先设它再设 backdrop type**。
        //
        // 【实测（tools/backdrop_verify/probe_dc_layer.exe，横向 PROFILE 扫描）】
        //   不设 ⇒ 材质区读数全 000000（宿主材质完全不出现，客户区一片死黑）
        //   设了 ⇒ 材质区读出真材质渐变 181818→444545
        // ⇒ 此前 Attach() 挂了 brush 却没开这个开关，等于白挂。
        //
        // 【DC root 的层级：实测结论，别照抄直觉】
        // 直觉是"材质层在内容之下 ⇒ GDI 栏位会盖住材质"。实测（屏幕 BitBlt
        // 取样，tools/backdrop_verify/probe_layered.cpp）：
        //   · 客户区**任何时刻**都是纯白 255（挂 DC root / 挂子 visual / 激活
        //     窗口后重采，三种都一样），标题栏稳定读到 243（浅色云母真材质）；
        //   · 材质确实挂在窗口上，但它**出不来客户区**：合成 visual 树在 DC
        //     内容层之下，而 GDI 窗口的 DC 内容层整片不透明 —— 未绘制的像素是
        //     白、不是透明（子窗口同理：clear_child 不擦底不画东西，读数仍白）。
        // ⇒ 想让材质进客户区只有一条机制：**框延伸**（它把延伸区的 DC 内容从
        //   "不透明像素"改成"遮罩"）。深色靠它（压缩比 87%，几乎无损）；浅色
        //   压缩比只有 4.7%，深色文字必被洗没，所以浅色不用框延伸。
        // 所以宿主材质只对**非客户区（标题栏）**有意义；客户区材质走框延伸遮罩
        // （见 theme.cpp 的 SurfaceBackgroundFill；浅色主题没有材质）。
        {
            BOOL useHostBrush = TRUE;
            HRESULT hr17 = DwmSetWindowAttribute(hwnd, 17, &useHostBrush, sizeof(useHostBrush));
            LogDbg(L"[hostbd] attr17 USE_HOSTBACKDROPBRUSH hr=0x%08x", static_cast<unsigned>(hr17));
        }

        auto brush = comp.CreateHostBackdropBrush();
        LogDbg(L"[hostbd] host backdrop brush ok");        auto visual = comp.CreateSpriteVisual();
        RECT rc{};
        GetClientRect(hwnd, &rc);
        visual.Size({ float(rc.right), float(rc.bottom) });
        visual.Brush(brush);
        LogDbg(L"[hostbd] sprite visual ok %dx%d", rc.right, rc.bottom);

        // 手写 interop：QI Compositor 拿 ICompositorDesktopInterop
        ICompositorDesktopInterop* interop = nullptr;
        auto abi = reinterpret_cast<IUnknown*>(get_abi(comp));
        HRESULT hrQi = abi ? abi->QueryInterface(kIidCompositorDesktopInterop,
                                                  reinterpret_cast<void**>(&interop))
                           : E_NOINTERFACE;
        LogDbg(L"[hostbd] QI interop hr=0x%08x ptr=%p", hrQi, interop);
        if (FAILED(hrQi) || !interop) return false;

        IUnknown* raw = nullptr;
        HRESULT hr = interop->CreateDesktopWindowTarget(hwnd, FALSE, &raw);
        interop->Release();
        LogDbg(L"[hostbd] CreateDesktopWindowTarget hr=0x%08x raw=%p", hr, raw);
        if (FAILED(hr) || !raw) return false;

        // 用 com_ptr 接管 raw 引用，再 as<>() 转成投影类型（探针验证过的写法；
        // attach_abi 要求 abi_t 精确类型，IUnknown* 直接传会编译失败）。
        winrt::com_ptr<IUnknown> rawPtr;
        rawPtr.attach(raw);
        DesktopWindowTarget dwt = rawPtr.as<DesktopWindowTarget>();
        // isTopmost=FALSE：材质层在所有子窗口之下、窗口背景之上，子窗口透明即可透出。
        dwt.Root(visual);
        LogDbg(L"[hostbd] ROOT SET -- MATERIAL ATTACHED hwnd=%p", hwnd);

        impl_->comp = std::move(comp);
        impl_->visual = std::move(visual);
        impl_->target = std::move(dwt);
        impl_->hwnd = hwnd;
        ++g_attachedCount;
        return true;
    } catch (winrt::hresult_error const& e) {
        LogDbg(L"[hostbd] WINRT EXCEPTION hr=0x%08x msg=%ls",
               static_cast<unsigned>(e.code()), e.message().c_str());
        Detach();
        return false;
    } catch (...) {
        LogDbg(L"[hostbd] UNKNOWN EXCEPTION");
        Detach();
        return false;
    }
}

void HostBackdrop::SetSize(int w, int h) {
    if (impl_ && impl_->visual) {
        try {
            impl_->visual.Size({ float(w), float(h) });
        } catch (...) {
        }
    }
}

void HostBackdrop::Detach() {
    // 【先判后清】Release() 会把 impl_->target 置空，所以"是否挂过"必须在
    // 释放**之前**问 —— 否则计数永远减不到 0，Active() 会一直说"挂着"。
    if (impl_ && impl_->target) {
        impl_->Release();
        if (g_attachedCount > 0) --g_attachedCount;
    }
}

bool HostBackdrop::Attached() const {
    return impl_ && impl_->target != nullptr;
}

bool HostBackdrop::Active() {
    return g_attachedCount > 0;
}

// 自由函数出口（声明在 common.h）。自绘栏位（五个 TU）只 include common.h，
// 拿不到 HostBackdrop 类 —— 判据因此收口到这个自由函数，栏位不各自 include。
bool HostBackdropActive() {
    return HostBackdrop::Active();
}
