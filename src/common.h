// ExBarBrowser - 公共定义（唯一共享头，只放类型/常量/纯内联工具）
//
// 设计纪律（沿用 ExBar 工程）：
//   · 一个文件一个职责；本文件只做"语言级"共享，不含业务。
//   · 每个实现文件 <=500 行；跨文件只经显式接口。
//   · 独立 EXE 不受 Windhawk 单 TU 约束：真多文件、真命名空间。
#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <shlguid.h>
#include <dwmapi.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <knownfolders.h>

#include <algorithm>
#include <cstdarg>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// 路径语义的唯一实现（父级/叶子/盘根/向上目标）。本文件只做名字转发。
#include "nav_path.h"

// 日志的唯一实现（%TEMP%\ExBarBrowser.log + 轮转）。
// 以前这里有一份 inline LogDbg、shell_view.cpp 里另有一份 LogLine，两份轮转策略
// 还不一致（一份按大小、一份按行数）。2026-11-20 已合并到 log.h 的 LogLine/LogDbg。
#include "log.h"

// 字符串工具的唯一实现（Trim / Lower / ICmp / UTF-8 转换）。
#include "str.h"

// SHELLSTATE 掩码（mingw 的 shlobj.h 只声明了结构体，没有 SSF_* 常量）
#ifndef SSF_SHOWALLOBJECTS
#define SSF_SHOWALLOBJECTS 0x00000001
#endif
#ifndef SSF_SHOWEXTENSIONS
#define SSF_SHOWEXTENSIONS 0x00000002
#endif
#ifndef SSF_SHOWSUPERHIDDEN
#define SSF_SHOWSUPERHIDDEN 0x00040000
#endif

// 品牌串、窗口类名、进程级资源名的唯一来源（namespace id）。
// 以前这些字面量散在 9 个文件里，改名要动 9 处；现在只改 identity.h。
//   · kMainClass / kTabStripClass / ... → 见 identity.h
//   · kCopyDataMagic                    → 见 identity.h
#include "identity.h"

using id::kMainClass;
using id::kViewAreaClass;
using id::kTabViewClass;
using id::kTabStripClass;
using id::kNavBarClass;
using id::kStatusBarClass;
using id::kCustomFileListClass;

// 子窗口 -> 主窗口的自定义消息（避免跨文件依赖 App 头）
//
// 【标签类消息一律传 id，不传下标】这些都是 PostMessage：入队后到被处理之间，
// 队列里可能先执行了别的"关标签/重排"，集合一变下标就指错对象。标签 id 在
// TabSet 里稳定，主窗口侧用 TabSet::IndexOf(id) 现查下标。
// 例外是"落点"（WM_APP_TAB_MOVED 的 lParam）：那是空间语义，本来就该是下标。
enum : UINT {
    WM_APP_TAB_SELECT = WM_APP + 10,  // wParam=标签 id
    WM_APP_TAB_CLOSE,                 // wParam=标签 id（-1 = 无效）
    WM_APP_TAB_NEW,
    WM_APP_TAB_MENU,     // wParam=标签 id, lParam=动作号（菜单是模态的，期间集合可能被改）
    WM_APP_TAB_MOVED,    // wParam=from 标签 id, lParam=to 落点下标
    WM_APP_TAB_TEAROFF,  // wParam=标签 id：拖出栏体松手 → 移到新窗口（tab.move.window）
    WM_APP_CHROME_MENU,  // 通用：wParam=区域 id，lParam=POINT*
    WM_APP_STATUS_MENU,
    WM_APP_BMK_CHANGED,
    WM_APP_BMK_NAV,
    WM_APP_REFOCUS,      // 模态窗口/地址编辑结束后，把焦点还给当前视图
    WM_APP_NAV_REPLAY,   // shell_view 内部：ERROR_BUSY 排队导航的重放
    // AI 通道热插拔：config.set aiEnabled 之后由 UI 线程真正启停服务。
    // 必须走"投递到消息队列"而不是在命令 handler 里直接调 StopServer ——
    // 关通道的请求本身就可能来自该通道，同步 join 监听线程会让响应写不回去。
    WM_APP_SYNC_AI,

    // Shell 的 WM_PARENTNOTIFY 只有 DOWN、没有配对 UP；用独立消息告诉 InputRouter
    // 派发后立刻释放 clickClaimed_，避免残留 claim 吞掉下一次组件点击。
    WM_APP_MOUSE_DOWN_NOUP = WM_APP + 30,
    WM_APP_MOUSE_UP_NOUP,
    // 焦点事件观察（EVENT_OBJECT_FOCUS）回调里回投 UI 线程：双栏下焦点换了视图，
    // 据此同步活动窗格与外壳（地址栏/标签/状态栏）。只读观察，不改变焦点。
    WM_APP_FOCUS_CHANGED = WM_APP + 40,

    // 导航根集的**发现**在工作线程上跑完了（见 nav_pane_root.h 的 Prefetch*）：
    // 回到 UI 线程把根集换成完整清单。
    // 【为什么必须是独立消息而不是 Sleep 轮询】轮询会把 UI 线程拖住，
    // 正是本次要修的"启动半秒空白"。这里由工作线程 PostMessage，UI 线程
    // 一有空就处理；lParam 不用（清单本身在 nav_pane_root 的缓存里）。
    WM_APP_NAV_ROOTS_READY = WM_APP + 50,

    // 首帧已经画出来了：启动期押后的活（建右窗格视图）现在补。
    //
    // 【为什么不在 Run 里直接调】要让首帧先落到屏幕上，必须让消息循环开始转
    // （ShowWindow + UpdateWindow 之后 WM_PAINT 才被处理）。所以这里投一条消息：
    // 它的处理时刻"必然在首帧之后"，比在 Run 里调更早不了、也更晚不了。
    WM_APP_STARTUP_SETTLE = WM_APP + 51,

    // AI 面板：把"创建 WebView2"推迟到消息循环空闲时。
    //
    // 【为什么必须推迟】WebView2 的环境/控制器创建是异步的，回调靠本线程的
    // 消息循环派发。从命令处理器里同步调用 Start()，那一帧消息循环还没转回来，
    // 回调无处可送 —— 实测表现是 CreateCoreWebView2EnvironmentWithOptions 返回
    // S_OK，然后一片安静，永远等不到 OnEnvironmentReady。
    // 投一条消息，处理时刻必然在循环空闲之后，回调就能正常送到。
    WM_APP_AI_PANEL_CREATE = WM_APP + 52,

    // 关闭的标签页：视图已从界面摘掉，真正销毁推迟到这里。
    //
    // 【为什么延后】探针 84 实测 ShellView::Destroy（IExplorerBrowser::Destroy +
    // Release + DestroyWindow）= 20~69 ms per view，全在 UI 线程。关一个标签会
    // 同步销毁 1~2 个视图，于是"点 X 到界面有反应"要 20~138 ms。
    // 用户对"关闭"的期待是立刻消失，清理可以稍后做 —— 见 app.h 的 pendingDestroy_。
    WM_APP_RECLAIM_VIEWS = WM_APP + 53,

    // AI 面板：WebView2 就绪并可见后，投一条消息做一次"尺寸轻推"来强制呈现。
    //
    // 【为什么需要】WebView2 在父窗口已是最终尺寸时首次创建，内容会在内部
    // 渲染好，但合成器不会把它呈现出来 —— 面板一片纯白（实测取样 100% 白）。
    // 只要父窗口尺寸发生一次真实变化，合成器立刻重建可见表面并完成呈现
    // （取样从 1 种颜色变成上百种）。这是 WebView2Feedback #5673 记录的行为。
    // 就绪回调里 put_Bounds 用的是和已有值相同的矩形，不构成尺寸变化，
    // 所以必须在稍后的消息循环里把宿主缩小 2px 再还原，制造一次真实变化。
    WM_APP_AI_WEBVIEW_PRESENT = WM_APP + 54,

    // 导航窗格空白区右键：NSTC 的事件回调里不能跑模态弹层（会重入 shell），
    // 由占位 IContextMenu 投这条消息，回到正常消息循环后走 ui::Menu::Show。
    // lParam = 鼠标屏幕坐标（MAKEPOINT），wParam 不用。
    WM_APP_NAV_BLANK_MENU = WM_APP + 55,

    // 导航窗格**节点**右键：与空白区同一套"延后显示"手法（NSTC 回调栈里不能弹
    // 模态弹层），lParam = 鼠标屏幕坐标；目标节点的路径由 NavPane 在投递前记进
    // pendingMenuPath_（字符串无法随 PostMessage 传递）。
    WM_APP_NAV_NODE_MENU = WM_APP + 57,

    // 押后的主题重建（App::RebuildOneDeferredThemePane）。
    //
    // 【为什么必须押后】切深浅色要给每个 ShellView 重建 IExplorerBrowser（进程级
    // 深浅色只对新建的视图生效），单个实测 0.9~1.4s。这些重建全跑在
    // App::ApplyTheme 的同一帧里时，绘制队列被一次次长任务打断 —— 用户看到的就是
    // "栏位先变、文件区一块一块跟着变"，多标签时整段好几秒。自绘文件列表盖住
    // shell 时这些重建根本看不见（换肤的可见部分只有我们自己的窗口），所以先把
    // 可见层一次换完，再一条消息补一个窗格。
    WM_APP_THEME_REBUILD = WM_APP + 58,
    // WM_APP + 56 曾用于文件视图自动刷新（M7），已移除：
    // IShellView 自行响应 shell 通知做增量更新，宿主 Refresh() 会重建列表
    // 控件并丢失滚动位置。枚举值留空，不复用（跨版本消息兼容性）。
};

// 鼠标事件汇入 InputRouter（组件 -> App）。返回 true = 规则已接管，组件跳过默认行为。
// msg 用 WM_LBUTTONDOWN / WM_LBUTTONUP 等原始消息；button 用 mouse_rules.h 的 MB_*。
// 例外：WM_MOUSEWHEEL / WM_MOUSEHWHEEL 的 button 承载滚轮增量；上面的
// WM_APP_MOUSE_*_NOUP 表示无配对抬起的 Shell PARENTNOTIFY 路径。
using MouseSink = std::function<bool(int target, UINT msg, int button, int mods, POINT screen)>;

// 路径转发（WM_COPYDATA）。已有窗口收到后在新标签里打开；没有窗口则调用方新开进程。
//
// 【跨软件契约：magic 与 path 的位置/大小永不改】
// /select 要选中的目标作为**变长尾随数据**跟在 path 的 NUL 之后，不占结构字段：
// 发送端按"结构头 + path 实际字符 + 可选 select 实际字符"分配连续缓冲，
// 接收端先读 path 到 NUL，再从 NUL 之后按 cbData 剩余长度读 select。
// 这样新→老（老实例只读 path、忽略尾部）与老→新（cbData 只够 path、无 select）
// 都天然兼容 —— 这正是接收端"按 cbData 实际长度读"设计的本意。
using id::kCopyDataMagic;
struct CopyDataPayload {
    ULONG_PTR magic;
    wchar_t path[1024];
};

// 最小 ComPtr：只覆盖本项目用到的语义（不提供拷贝，避免误共享）。
template <class T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& other) noexcept : p_(other.p_) { other.p_ = nullptr; }
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            Reset();
            p_ = other.p_;
            other.p_ = nullptr;
        }
        return *this;
    }

    T** operator&() {
        Reset();
        return &p_;
    }
    T* operator->() const { return p_; }
    T* get() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }

    void Reset() {
        if (p_) {
            p_->Release();
            p_ = nullptr;
        }
    }

private:
    T* p_ = nullptr;
};

// 图标真实像素宽（SHGFI_SMALLICON 给的是 16/20 位图；强行按 S(16) 拉伸会虚）
inline int IconPx(HICON icon, int fallback = 16) {
    if (!icon) return fallback;
    ICONINFO ii{};
    if (!GetIconInfo(icon, &ii)) return fallback;
    BITMAP bm{};
    int w = fallback;
    if (ii.hbmColor && GetObjectW(ii.hbmColor, sizeof(bm), &bm) && bm.bmWidth > 0) w = bm.bmWidth;
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    return w;
}

inline int DpiOf(HWND h) {
    static auto fn = reinterpret_cast<UINT(WINAPI*)(HWND)>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    UINT d = fn ? fn(h) : 96;
    return d ? static_cast<int>(d) : 96;
}

// PIDL -> 可显示/可再解析的路径（文件系统返回 C:\...，命名空间返回 ::{GUID}）
inline std::wstring PidlName(PCIDLIST_ABSOLUTE pidl) {
    if (!pidl) return std::wstring();
    PWSTR name = nullptr;
    if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_DESKTOPABSOLUTEPARSING, &name)) && name) {
        std::wstring s(name);
        CoTaskMemFree(name);
        return s;
    }
    return std::wstring();
}

// ---------------------------------------------------------------- 路径语义
//
// 唯一的实现在 nav_path.h（纯字符串、无 MAX_PATH 限制、可单测）。
// 这里只做**转发**，保留旧名字给既有调用点用 —— 不保留第二份实现：
// 以前 common.h 与 NavModel 各有一套 ParentOf/LeafOf，规则不一致导致
// "上一级"和"地址栏补全"算出不同结果，超长路径还会静默失效。
inline bool IsDriveRoot(const std::wstring& p) { return nav::IsDriveRoot(p); }
inline std::wstring ParentOf(const std::wstring& p) { return nav::ParentOf(p); }
inline std::wstring LeafOf(const std::wstring& p) { return nav::Leaf(p); }
inline bool CanNavigateUp(const std::wstring& p) { return nav::CanNavigateUp(p); }

// 桌面命名空间的根（"此电脑"）—— 保留旧名，实现只有 nav::kThisPc 一份。
inline constexpr const wchar_t* kThisPcPath = nav::kThisPc;

inline std::wstring CountText(unsigned n) {
    return std::to_wstring(n) + L" 个项目";
}

// 清历史（"只剩当前目录一条"）的唯一实现在 nav::History::ClearKeepingHere()。
// 以前这里是自由函数 CollapseHistoryToCurrent，与 App::ClearHistory 各写一遍规则。

inline void SetThis(HWND h, void* p) {
    SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(p));
}

template <class T>
inline T* GetThis(HWND h) {
    return reinterpret_cast<T*>(GetWindowLongPtrW(h, GWLP_USERDATA));
}

// 用注册表读系统深浅色（与 ExBarUI/ThemeSink 同口径：explorer 跟随"Windows 模式"）
inline bool SystemIsDark() {
    DWORD v = 1, cb = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &cb) == ERROR_SUCCESS) {
        return v == 0;
    }
    cb = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &cb) == ERROR_SUCCESS) {
        return v == 0;
    }
    return true;
}

// Win11 深色标题栏：20 是正式属性号，1809 用 19，逐个尝试。
inline void ApplyDarkTitleBar(HWND h, bool dark) {
    BOOL on = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(h, 20, &on, sizeof(on))))
        DwmSetWindowAttribute(h, 19, &on, sizeof(on));
}

// 【已退休：框延伸的条带几何】2026-11-29 定案改为"全客户区延伸"后，
// 顶部/底部/左侧三条带不再需要：ApplyBackdrop 直接取 GetClientRect 的高度
// 作 cyTopHeight。历史探针结论留在 docs/WINDOW-BACKDROP-2026-11-29.md。

// 【材质只剩一条路：框延伸】自绘栏位要决定"填什么底"，判据在这里收口：
//
//  ① 框延伸（DwmExtendFrameIntoClientArea）：延伸区的客户区像素是**遮罩**
//     而不是颜色 —— 实测 result = min(255, 材质 + 内容)（逐通道，加法饱和）。
//     ⇒ 只能让**比材质更亮**的内容看见：深色主题成立（白字压 84 底），
//     浅色主题不成立（深色文字被洗成材质色而消失）—— 平台层限制。
//  ② DirectComposition 宿主材质（host_backdrop.cpp）：把 HostBackdropBrush
//     挂成窗口的 DC root。**它只对非客户区（标题栏）有用** —— 客户区读不到
//     材质。实测（probe_layered.cpp，屏幕 BitBlt）：客户区任何时刻都是纯白
//     255（挂 DC root / 挂子 visual / 激活后重采，三种一样），标题栏稳定 243
//     （浅色云母）。原因是**合成 visual 树在 DC 内容层之下**，而 GDI 窗口的
//     DC 内容层整片不透明：未绘制的像素是白、不是透明（子窗口同理）。
//     ⇒ "不填底就能透材质"不成立。
//
// 【③ 自绘材质已删除】曾用 backdrop_paint.cpp 取壁纸 -> 缩略 -> 叠锚色，
// 在浅色主题下"自己画一份近似材质"。它已整条下线，两个理由：
//   · 观感上限低：不随窗口位置变化、不采样身后窗口、换壁纸要等重建，
//     本质是"壁纸纹理 + 一个锚色"，与真 DWM 材质并列时看得出两回事；
//   · 浅色下它只能做到 243 附近的几个色阶起伏（动态范围 12 级），
//     用户实际感受就是"开了跟没开差不多"。
// ⇒ 现在**材质只在深色主题下存在**，浅色主题一律不启用（判据在
//   theme.cpp 的 BackdropVisible）。这也是"深色亚克力做成可选开关"的前提：
//   开关一旦只影响深色，就不存在"浅色下开了没反应"的误解。
//
// 实现见 host_backdrop.cpp（进程级计数：多窗口时一个 Detach 不该把另一个
// 窗口的材质判成没挂上）。
bool HostBackdropActive();

// Win11 材质（只剩亚克力）的唯一收口。DWMWA_SYSTEMBACKDROP_TYPE = 38，
// 22000+ 才支持：属性号不被识别时 DwmSetWindowAttribute 返回失败，这里静默
// 降级为"无材质"，与工程里其它取不到系统能力时的处理口径一致。
//
// 【为什么只剩一档】云母（mica）与云母（浓）（micaalt）先后下线，理由不同：
//   · micaalt = DWMSBT_TABBEDWINDOW，被 DWM 在普通 WS_OVERLAPPEDWINDOW 上
//     退化成 MAINWINDOW，与 mica 逐字节同色（docs §13.1）；
//   · mica 是"深色下另一个可选材质"，但产品决定材质只保留亚克力这一种观感，
//     并把"要不要"做成布尔开关（config.h 的 acrylicBackdrop）。
// 于是 ApplyBackdrop 只处理 kAcrylic；kNone 走 DWMSBT_NONE。
//
// 【材质的明暗由属性 20 决定，不在这里算】实测（本机 Win11 26H2 / build 26300，
// 系统本身是浅色模式 AppsUseLightTheme=1），同一窗口改属性后抓屏读回：
//   attr20=1 + Acrylic -> 栏位底色 (84,84,84)    半透明混合，偏亮
//   attr20=0 + Acrylic -> 栏位底色 (211,211,211)
// 属性 20 = DWMWA_USE_IMMERSIVE_DARK_MODE，由上面的 ApplyDarkTitleBar 设置。
// 【Acrylic 偏亮是它的本质，不是 bug】Acrylic 要采样**身后内容**做模糊混合，
// 身后越亮材质越亮。所以深色主题 + Acrylic 时白字压在 ~84 的浅灰底上，
// 对比度只有 3:1 左右（实测），字发灰 —— 这也是它必须是个**可选开关**、
// 而不是默认开启的原因（出厂 false）。
//
// 【高对比度】系统要求不透明，且半透明材质会把高对比度文字压到不可读，
// 所以显式关掉（不能只等系统兜底）。
enum class BackdropKind {
    kNone,
    kAcrylic,  // DWMSBT_TRANSIENTWINDOW（唯一的材质档）
};

// 【历史标识，只为读老配置】settings.json 曾经用字符串 backdropMode 存档位。
// 现在字段是布尔 acrylicBackdrop，这四个常量只在 config_io 的迁移分支里用来
// 认老值；产品里已经没有"档位"这个概念了。别在新代码里引用它们。
namespace backdropmode {
inline constexpr const wchar_t* kOff = L"off";
inline constexpr const wchar_t* kAcrylic = L"acrylic";   // 唯一能迁移成"启用"的值
inline constexpr const wchar_t* kMica = L"mica";         // 已下线：迁移成"不启用"
inline constexpr const wchar_t* kMicaAlt = L"micaalt";   // 已下线：迁移成"不启用"
}  // namespace backdropmode

inline bool HighContrastActive() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, hc.cbSize, &hc, 0) &&
           (hc.dwFlags & HCF_HIGHCONTRASTON);
}

// 系统是否支持 DWMWA_SYSTEMBACKDROP_TYPE（Win11 22000+）。
// RtlGetVersion 不受 manifest 的 GetVersionEx 降级影响；读不到就保守判不支持。
// 自绘栏透明化必须用这个判据兜底 —— Win10 上属性 38 失败，
// 透明底下面没有材质，会变成黑洞。
inline bool BackdropSupported() {
    using Fn = LONG(WINAPI*)(OSVERSIONINFOW*);
    static Fn fn = reinterpret_cast<Fn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    if (!fn) return false;
    OSVERSIONINFOW vi{};
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (fn(&vi) != 0) return false;
    return vi.dwMajorVersion == 10 && vi.dwBuildNumber >= 22000;
}

inline void ApplyBackdrop(HWND h, BackdropKind kind, bool extendFrame = false) {
    if (!h) return;
    if (HighContrastActive()) kind = BackdropKind::kNone;
    // 【档位直达：不要把 WS_POPUP 的材质改成别的】
    // 实测（tools/backdrop_verify/probe_popup.exe mode=0 dark=1）：
    //   backdrop=1(DWMSBT_MAINWINDOW=2) 黑底遮罩区透出 (40,33,27) 暖灰纹理；
    //   backdrop=2(DWMSBT_TRANSIENTWINDOW=3) 透出 (84,84,84)。
    // 档位只有唯一来源 CurrentBackdropKind()，这里原样透传。
    // 【只剩亚克力一档】云母（浓）被 DWM 退化（attr38=4 与 2 逐字节同色，docs §13.1）、
    // 云母本身已从产品下线（材质只保留亚克力，开关是布尔 acrylicBackdrop）。
    int value = 1;  // DWMSBT_NONE
    if (kind == BackdropKind::kAcrylic) value = 3;  // DWMSBT_TRANSIENTWINDOW

    // 【属性 17 = DWMWA_USE_HOSTBACKDROPBRUSH，在属性 38 之前设】
    // 语义（微软文档）：非 UWP 窗口借此可用宿主背景笔刷（Compositor.
    // CreateHostBackdropBrush）做透明效果。Qt Fluent Widgets 也先设它再设 backdrop type。
    //
    // 【它不是旋钮 —— 旧注释已撤回】曾据 probe_dc_layer 的横向扫描写下"不设⇒材质区
    // 全 000000、设了⇒读出渐变 181818→444545"，把它当宿主材质的硬开关。probe_mask
    // 的单变量复测（不挂 / 挂满尺寸 / 挂 0 尺寸三种挂法 × 开关两组）读数**逐字节相同**
    // ⇒ 上面那组对比里的差异来自挂法，不是这个属性。本机 build 26300 上该调用还返回
    // E_INVALIDARG（纯 no-op）。保留调用只为老 build；**别再从它推任何结论**。
    // 宿主材质由 host_backdrop.cpp::Attach 负责，那里也设一次（幂等，弹层只走本函数）。
    {
        BOOL useHostBrush = TRUE;
        DwmSetWindowAttribute(h, 17, &useHostBrush, sizeof(useHostBrush));
    }

    const HRESULT hr = DwmSetWindowAttribute(h, 38, &value, sizeof(value));
    LogDbg(L"[backdrop] hwnd=%p kind=%d value=%d hr=0x%08x", h, static_cast<int>(kind), value, hr);

    // 【框延伸 = 客户区透出材质的唯一入口】
    // DWMWA_SYSTEMBACKDROP_TYPE 只把材质画在**非客户区背后**（微软文档原文），
    // 客户区拿不到。要让自绘栏位也透出材质，必须再调 DwmExtendFrameIntoClientArea
    // 把框延伸进客户区的那几条带子。
    //
    // 【延伸区的像素是"遮罩"，不是颜色】实测（tools/backdrop_probe4.cpp）：
    //   延伸区里 result = min(255, 材质 + 内容)（逐通道，加法饱和）。
    //   即 黑色 = 完全透明（透出材质）、白色 = 完全不透明、中间色整体被抬升。
    //   自绘栏位因此把底色刷成**纯黑**，材质就透出来了；
    //   但也意味着**内容只能比材质更亮才看得见** ⇒ 这条路只支持深色主题
    //   （浅色主题的材质本身很亮，深色文字会被洗成材质色而消失）。
    //
    // 【历史】早先只延伸顶部/底部/左侧三条带，文件列表与弹层留在框外；
    // 2026-11-29 定案后改为全客户区延伸（见下方"深色 + 材质"段）。
    //
    // 【边距的坐标基准 = 客户区顶/底，实测标定过】
    //   cyTopHeight = 从**客户区顶**往下延伸多少像素；cyBottomHeight = 从
    //   **客户区底**往上延伸多少像素。两者都是 1:1 的**物理像素**。
    //   标定证据（tools/backdrop_probe12.cpp，DPI-aware，dpi=120）：
    //     cyTopHeight = 0/10/20/30/40/60/80/100/140/200
    //     实际延伸进客户区的高度 = 0/10/20/30/40/60/80/100/140/200（完全一致）
    //   **不要**再加非客户区高度（标题栏）—— 基准是客户区，加了会多吃一段
    //   客户区（实测多 38px，正好是标题栏高），把材质推进文件列表区。
    //   （早先一版探针跑出"斜率 1.25"的假规律，是进程没声明 DPI-aware 导致
    //     逻辑像素与物理像素混用；DPI-aware 后即为严格 1:1。）
    //
    // 【深色 + 材质 = 框延伸吃满整个客户区】用户定案（2026-11-29）：深色主题
    // 下所有自绘区域（含文件列表、弹层、对话框留白）都要透出真 DWM 材质。
    // 做法：cyTopHeight = 整个客户区高度，从顶延伸到底 = 全客户区都是遮罩区。
    // 延伸区的客户区像素是遮罩，自绘底色刷纯黑即透材质
    // （公式 result = min(255, 材质+内容)，黑=透、白=不透）。
    // 浅色主题不延伸（extendFrame 传 theme_.dark=false）：浅色材质太亮，
    // 遮罩动态范围只有 12 级，深色文字会被洗没 —— 且浅色的自绘材质近似已整条
    // 删除（见上文 ③），所以浅色主题下**根本没有材质**，栏位照常填实色。
    // 原生 GDI 子控件（LISTBOX/EDIT/COMBOBOX）像素不透明会盖住材质，
    // 这些区域保持实色底，属平台硬限制。
    MARGINS m{};
    if (extendFrame && kind != BackdropKind::kNone) {
        RECT rc{};
        GetClientRect(h, &rc);
        m.cyTopHeight = rc.bottom;  // 从客户区顶延伸到底 = 整个客户区
    }
    const HRESULT hr2 = DwmExtendFrameIntoClientArea(h, &m);
    LogDbg(L"[backdrop] extend hr=0x%08x top=%d bottom=%d left=%d", hr2, m.cyTopHeight,
           m.cyBottomHeight, m.cxLeftWidth);
}
