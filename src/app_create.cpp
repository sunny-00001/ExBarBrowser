// 主窗口的子窗口装配：viewArea / 边缘覆盖带 / 导航树 / 四条栏 / 滑块 / 分割条。
//
// 【为什么与 OnCreate 分开】OnCreate 剩下的部分是"回调接线 + 命令注册 + 状态加载"，
// 而这里只负责把窗口建出来。两类动作的顺序约束不同（栏高必须先于任何 Create，
// 预取必须先于建树），拆出来后顺序约束只在这一个函数里成立 —— AGENTS.md §3。
#include "app.h"
#include "platform_win.h"
#include "ai_api.h"
#include "ai_server.h"
#include "aichat_service.h"   // node 服务子进程（面板的前置条件）
#include "aichat_webview_msg.h"  // 页面 → 宿主的 status WebMessage
#include "app_commands.h"   // RunTerminal（面包屑段菜单的"在此打开终端"）
#include "app_input_config.h"  // InputConfig 适配（输入端不直接依赖 Config，R15）
#include "commands.h"
#include "kb_hook.h"        // 低层键盘钩子（救中文输入法吃掉的字母键）
#include "mcp_stdio.h"      // --mcp-stdio：stdio ⇄ 命名管道 桥接
#include "pane_ui.h"        // 双栏族：视图菜单接线 + 打勾状态（app_pane_chips.cpp）
#include "search_scope.h"   // searchscope::RangeId（搜索范围档位 → id）
#include "text_file.h"
#include "mouse_rules.h"
#include "shell_ops.h"
#include "shell_columns.h"   // 属性键文本格式的唯一来源（{GUID}:pid）
#include "view_modes.h"      // ModeIndexFor：从 shell 现读档位（D2）
#include "view_stats.h"
#include <map>
#include <memory>

void App::CreateChrome() {
    // WS_CLIPSIBLINGS：导航树、两个文件视图、AI 面板和三条边界条现在全是
    // viewArea_ 的兄弟窗口。没有这一位，某个内容窗口重绘时会把它上方的边界条
    // 一起盖掉 —— 实测表现就是分隔线"悬浮一下就没了 / 时断时续"。
    viewArea_ = CreateWindowExW(
        0, kViewAreaClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0,
        10, 10, hwnd_, nullptr, hInst_, nullptr);
    theme_.ApplyToViewArea(viewArea_);

    // 两条内容区边缘覆盖带。复用 viewArea 的窗口类和背景刷：它们只做一件事 ——
    // 用内容底色盖住 Shell 视图在顶行/底行自己画的 0x646464 边框。
    // 上下栏仍各自画 1px theme.line，于是每侧最终只留下那条线。
    const DWORD coverStyle = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS;
    viewTopCover_ = CreateWindowExW(0, kViewAreaClass, L"", coverStyle, 0, 0, 0, 0, viewArea_,
                                    nullptr, hInst_, nullptr);
    viewBottomCover_ = CreateWindowExW(0, kViewAreaClass, L"", coverStyle, 0, 0, 0, 0, viewArea_,
                                       nullptr, hInst_, nullptr);

    // 全局导航窗格：建在 viewArea 上、固定在左侧。它不属于任何窗格，所以双栏
    // （左右或将来上下）都共用这一棵 —— 见 src/nav_pane.h 的说明。
    // 点中节点 = 让**活动窗格**导航到那里（不是固定左栏），与命令/地址栏同源。
    {
        const int navW = Config::Get().s().navPaneWidth;

        // 【建树时就用真实高度，不要再用占位值】
        // 以前这里写死 100。那 100px 高的树会被**画出来**（NSTC 在 Create 内就
        // 完成首次布局），探针 77 逐帧实测：显示前 treeH=80、节点 3、可见行 3、
        // 这 3 行**全是空白**；300ms 后才变成 treeH=463、19 行、全部有图标。
        // 用户看到的就是"图标还没渲染完"。
        //
        // 现在按与 Layout() 完全相同的公式先算 viewH（主窗口客户区减去
        // 标签/导航/书签/状态四条栏），直接建成最终高度 —— 不存在"先矮后高"
        // 的那一帧。公式必须与 Layout() 保持一致，否则会有 1~2px 的二次 Resize。
        int viewH = 100;
        {
            RECT rc{};
            if (GetClientRect(hwnd_, &rc) && rc.bottom > 0) {
                const Settings& s = Config::Get().s();
                // 与 Layout() 共用同一个公式（Theme::ChromeHeight）：两处各算一遍
                // 是整个"启动第一帧树是空白"问题的成因，见 theme.h 的栏高令牌说明。
                // 与 Layout() 同一口径：TabBarVisible 是唯一语义来源。
                const bool showTabBar = TabBarVisible(s, tabSet_.Count());
                viewH = rc.bottom - theme_.ChromeHeight(showTabBar, s.showNav, s.showBookmark,
                                                        s.showStatus);
                if (viewH < 100) viewH = 100;
            }
        }


        // 【预取必须在建树**之前**起 —— 探针 81 实测】
        // 预取线程跑 DiscoverExplorerRoots()，它内部会解析那 18 个 CLSID
        // （AppendClsidRoot / OwnFolder 都解析过同一批 GUID）。也就是说它
        // **顺便把第三方 shell 扩展加载热了**。
        //
        // 探针 81 实测这份预热的价值：
        //   · 冷启动直接解析 17 个 CLSID = 151.7 ms
        //   · 先让工作线程预热，主线程再解析 = 64.4 ms   （省 87 ms / 58%）
        //   · 热极限（第二次解析）          = 43.7 ms
        // 代价是工作线程那 155 ms —— 但它本来就在等、而且不占 UI 线程。
        //
        // 以前这行写在 Create **之后**：那时树已经按冷状态解析完 27 个根了，
        // 预热的成果一点用不上（日志可见 [navPane 建树完成] 早于 [根清单 27 项]）。
        // 提到前面后，NSTC Initialize 与建树两段 shell 调用就能吃到预热。
        //
        // 【配置里写了根就不要预取】发现结果只会被 ApplyDiscoveredRootsIfReady
        // 丢掉（它尊重用户配置），预取就成了纯浪费的 461 ms + 18 次 DLL 绑定。
        // 但**预热**对这个场景仍然有益（建树还是要解析配置里那些根），所以这里
        // 只跳过"回填根集"，不跳过预热 —— 判据在回调里已经由
        // ApplyDiscoveredRootsIfReady 自己处理，这里传回调即可。
        if (Config::Get().s().navPaneRoots.empty()) {
            navpane::PrefetchDefaultsAsync([this] {
                if (hwnd_) PostMessageW(hwnd_, WM_APP_NAV_ROOTS_READY, 0, 0);
            });
            // explorer 里取消/新增侧边栏项改的是注册表，不会有 shell 事件告诉我。
            // 监听配置子树；一有变化就重跑发现，再走同一个"根集就绪"消息换树。
            navpane::StartRootChangeWatch([this] {
                navpane::RefreshDefaultsAsync([this] {
                    if (hwnd_) PostMessageW(hwnd_, WM_APP_NAV_ROOTS_READY, 0, 0);
                });
            });
        }

        if (navPane_.Create(viewArea_, theme_, navW, viewH)) {
            LogDbg(L"[boot] navPane 建树完成");
            navPane_.SetPickFn([](const std::wstring& p) { CommandBus::Get().InvokeLegacy(CmdId::NavGo, p, Actor::Ui()); });
            ApplyNavPane();   // 把配置里的根集套上去
        } else {
            LogDbg(L"[navpane] 原生导航树创建失败，退回无树模式（功能不受影响）");
        }
    }

    tabStrip_.Create(hwnd_, theme_);
    navBar_.Create(hwnd_, theme_);
    bookmarkBar_.Create(hwnd_, theme_);
    statusBar_.Create(hwnd_, theme_);
    // 图标大小滑块：状态栏行右端，独立子窗口（见 status_zoom_slider.h）。
    zoomSlider_.Create(hwnd_, theme_, id::kZoomSliderClass);
    // 拖动 → 走命令总线（view.zoom.set），与 Ctrl+滚轮、视图菜单同一路径：
    // 审计、前置检查、界面落地都只有一处。
    zoomSlider_.SetOnChange([this](int iconPx) {
        json::Value a = json::Value::MakeObject();
        a.Set(L"iconPx", json::Value::MakeInt(iconPx));
        CommandBus::Get().Invoke(CmdId::ViewZoomSet, Args::FromJson(a), Actor::Ui());
        SyncZoomSlider();
    });
    LogDbg(L"[boot] 四条栏已创建");

    // 三条可拖的布局边界（窗格间 / 导航|文件 / 文件|AI 面板）：
    // 与窗格同父或与主窗口同父由 app_panes.cpp 决定 —— 它属于"布局"那一域，
    // 不是四条栏的第五条（见 CreateSplitBars 的说明）。
    CreateSplitBars();
}
