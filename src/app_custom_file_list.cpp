// 自绘文件列表与 App 的接线：创建、开关切换。
//
// 【为什么单独成文件】app_panes.cpp 与 app.h 都压在 500/591 行棘轮边缘，而这些
// 回调闭包加起来要 40+ 行。按职责拆到这里，也符合"窗格生命周期"与"自绘列表接线"
// 是两件事：前者管 shell 视图的创建/导航，后者只管可选可见层的挂载与切换。
#include "app.h"

#include "config.h"
#include "custom_file_list.h"
#include "identity.h"
#include "shell_ops.h"
#include "view_modes.h"  // ModeIndexFor：跟随系统默认时自绘层要对齐 shell 的真实档位

namespace {

// 拉取选中时的枚举上限。**这不是语义上限，只是内存安全阀**：十万项全选时
// 一次拉取要建十万个 ShellItem，不设上限理论上可以吃掉几百 MB。上限之内是
// 精确同步；真的越过上限只会少画几行高亮（比 UI 冻住几秒好，且这种目录里
// LoadItems 自己就已经慢到用户不会去按 Ctrl+A）。
constexpr unsigned kSelectionSyncCap = 100000;
// 指纹哈希参与比较的条数上限：每 120ms 都要跑一次，必须有个界。
// 数量本身也折进哈希，所以"选中变多/变少"永远可见；这里只影响
// "超过 4096 条且条数不变、只是换了哪几条"这种极端情形。
constexpr unsigned kSelectionHashCap = 4096;

}  // namespace

void App::SetupCustomFileView(Tab* tab, int paneIndex, ShellView* view,
                              const std::wstring& initialPath) {
    if (!tab || !view || !Config::Get().s().customFileList) return;
    Pane* p = PaneAt(tab, paneIndex);
    if (!p || p->customView) return;

    // ShellView* 是身份标记：所有回调都用它反查标签/槽位，不捕获 Pane*
    // （标签关闭后 Pane 会销毁，捕获裸指针会得到悬空回调）。
    ShellView* raw = view;
    auto custom = std::make_unique<CustomFileListView>(theme_);

    custom->SetNavFn([this, raw](const std::wstring& path) {
        Tab* t = nullptr;
        int idx = 0;
        if (!FindPane(raw, &t, &idx)) return false;
        Pane* pn = PaneAt(t, idx);
        return pn ? NavigateInPane(pn, path, true) : false;
    });
    custom->SetNavNewTabFn([this, raw](const std::wstring& path) {
        Tab* t = nullptr;
        int idx = 0;
        if (!FindPane(raw, &t, &idx) || path.empty()) return;
        json::Value a = json::Value::MakeObject();
        a.Set(L"path", json::Value::MakeStr(path));
        (void)CommandBus::Get().Invoke(CmdId::FsOpenInNewTab, Args::FromJson(a), Actor::Ui());
    });
    // 侧键导航不依赖具体窗格（NavBack/NavForward 的 Scope 是 CurrentTab），
    // 因此 lambda 无需捕获 raw —— 与导航栏 SetBackFn/SetForwardFn 同构。
    custom->SetSideNavFn([](int button) {
        (void)CommandBus::Get().Invoke(
            button == 0 ? CmdId::NavBack : CmdId::NavForward,
            Args::Empty(), Actor::Ui());
    });
    // 空白处双击 → 上一级。与导航栏 SetUpFn（app.cpp）同一条命令：
    // 自绘层盖住 shell 后鼠标规则引擎收不到消息，规则表里的内置规则失效，
    // 必须由控件显式转发，否则「双击空白退上级」只在 shell 模式下可用。
    custom->SetUpFn([] { (void)CommandBus::Get().Invoke(CmdId::NavUp, Args::Empty(), Actor::Ui()); });
    custom->SetActivateFn([this, raw] { OnPaneActivated(raw); });
    custom->SetSelectionFn([this, raw](const std::vector<std::wstring>& paths) {
        Tab* t = nullptr;
        int idx = 0;
        if (!FindPane(raw, &t, &idx)) return;
        Pane* pn = PaneAt(t, idx);
        if (pn && pn->view) pn->view->SelectPaths(paths);
    });
    // 反向：从 shell 读选中（拉取式）。Ctrl+A / Esc / nav.refresh / F2 改名
    // 这些命令只动 shell，本控件不拉就永远不知道自己该高亮哪几行 ——
    // 症状是"状态栏说已选 3/3、列表一行都没高亮"，按 Delete 却真删 3 个。
    custom->SetShellSelectionSource(CustomFileListView::ShellSelectionSource{
        [this, raw]() -> CustomFileListView::ShellSelection {
            CustomFileListView::ShellSelection fp;
            Tab* t = nullptr;
            int idx = 0;
            if (!FindPane(raw, &t, &idx)) return fp;
            Pane* pn = PaneAt(t, idx);
            if (!pn || !pn->view) return fp;
            fp.count = pn->view->SelectedCount();
            fp.hash = pn->view->SelectionHash(kSelectionHashCap);
            fp.markedPath = pn->view->SelectionMarkedPath();
            return fp;
        },
        [this, raw](std::vector<std::wstring>& out) -> unsigned {
            Tab* t = nullptr;
            int idx = 0;
            if (!FindPane(raw, &t, &idx)) return 0;
            Pane* pn = PaneAt(t, idx);
            if (!pn || !pn->view) return 0;
            std::vector<ShellView::SelectionItem> items;
            const unsigned total = pn->view->SelectionPaths(kSelectionSyncCap, items);
            out.reserve(items.size());
            for (auto& si : items) out.push_back(std::move(si.path));
            return total;
        }});
    // 就地改名：编辑框只收字符串，落盘走 `fs.rename` —— 那是全工程唯一一份
    // 「RenameTo + FOF_ALLOWUNDO + 撤销记账 + 失败分类」的实现。
    // **不在这里直接调 shellops::RenameTo**：那会多出第二份撤销记账，两边迟早分叉。
    custom->SetRenameFn([this, raw](const std::wstring& oldPath, const std::wstring& newName,
                                   std::wstring* why) -> bool {
        Tab* t = nullptr;
        int idx = 0;
        if (!FindPane(raw, &t, &idx)) return false;
        json::Value a = json::Value::MakeObject();
        a.Set(L"target", json::Value::MakeStr(oldPath));
        a.Set(L"newName", json::Value::MakeStr(newName));
        const bool ok = CommandBus::Get().Invoke(CmdId::FsRename, Args::FromJson(a), Actor::Ui());
        // 原因只能从总线取：`fs.rename` 的 handler 在 return false 之前写了
        // NoteFailure（含 HRESULT 的可读翻译）。谁呈现由控件决定 —— 见 RenameFn 的注释。
        if (!ok && why) *why = CommandBus::Get().lastBlockReason();
        return ok;
    });
    // 右键：走与 Shift+F10 同一条链路（shellops::ShowContextMenu）。
    // 菜单作用于 **shell 的选中项** —— 控件在弹菜单之前已经把选中回写过去了，
    // 所以这里不需要用 path 重建菜单；path 只在"要不要清空选中"上起作用
    // （空白处右键 → 控件已清空 → shell 弹背景菜单）。
    custom->SetContextMenuFn([this, raw](const std::wstring& path, POINT screen) {
        Tab* t = nullptr;
        int idx = 0;
        if (!FindPane(raw, &t, &idx)) return false;
        Pane* pn = PaneAt(t, idx);
        if (!pn || !pn->view) return false;
        (void)path;
        IShellView* v = pn->view->CurrentView();   // 已 AddRef
        if (!v) return false;
        const bool ok = shellops::ShowContextMenu(v, hwnd_, screen);
        v->Release();
        // 菜单关掉后焦点停在 owner 窗口上，方向键/直接输入都会失效。
        FocusActiveView();
        // 自绘层开启且内容可枚举时要把焦点交还它自己，否则方向键发给被盖住的
        // shell 视图，表现为"右键菜单后键盘失灵"（A8）。
        if (ok && pn->customView) {
            HWND cv = pn->customView->hwnd();
            if (cv && IsWindow(cv)) SetFocus(cv);
        }
        return ok;
    });
    // 跟随系统默认（含 view.mode.forget 之后）时，ResolveForPath 返回 -1，
    // 自绘层要现读 shell 的真实档位才能不跟它显示成两种视图。
    // 与 ApplyPersistedViewState 的兜底同一口径：GetViewMode + ModeIndexFor。
    custom->SetViewModeFn([this, raw]() -> int {
        Tab* t = nullptr;
        int idx = 0;
        if (!FindPane(raw, &t, &idx)) return -1;
        Pane* pn = PaneAt(t, idx);
        if (!pn || !pn->view) return -1;
        int fvm = 0, icon = 0;
        if (!pn->view->GetViewMode(&fvm, &icon)) return -1;
        return viewmode::ModeIndexFor(fvm, icon);
    });
    // 主题重建会换掉 ShellView 的容器窗口（EBC 只能整棵重建）。自绘层是容器的
    // 子窗口，不接管就会跟着旧容器一起销毁 —— 换肤后文件区空白一拍再重新枚举。
    // 把"搬到新容器并压到最上"交给 ShellView 在换容器的两个时机回调
    // （新容器建好 / EBC 建好之后），本层只负责搬自己。
    view->SetOverlayReorderFn([this, raw](HWND container) {
        Tab* t = nullptr;
        int idx = 0;
        if (!FindPane(raw, &t, &idx)) return;
        Pane* pn = PaneAt(t, idx);
        if (!pn || !pn->customView) return;
        HWND cv = pn->customView->hwnd();
        if (!cv || !IsWindow(cv)) return;
        if (GetParent(cv) != container) SetParent(cv, container);
        // 新容器与旧容器几何一致 ⇒ 子窗口 (0,0,w,h) 不动；只要压回最上
        // （InitBrowser 会把 ExplorerBrowserControl 建到容器子窗口的顶层）。
        SetWindowPos(cv, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        InvalidateRect(cv, nullptr, FALSE);
    });
    // 定时器读 shell 视图现路径：导航树/后退/前进/搜索/命令全部覆盖，
    // 不必在 app_nav.cpp 的每条路径上插同步调用（那些路径互相调用，必漏）。
    const bool created =
        custom->Create(view->hwnd(), id::kCustomFileListClass, [this, raw]() -> std::wstring {
            Tab* t = nullptr;
            int idx = 0;
            if (!FindPane(raw, &t, &idx)) return std::wstring();
            Pane* pn = PaneAt(t, idx);
            return pn && pn->view ? pn->view->path() : std::wstring();
        });
    if (!created) {
        // 建窗口失败（类注册失败 / 无内存）：**不要**把它挂进 p->customView ——
        // 挂上去就等于"开关开着、界面永远是 shell"，而且 ApplyCustomFileList
        // 见到非空就再也不会重试。保持空，下次开关/建视图时会重新尝试。
        LogDbg(L"[customlist] Create 失败，自绘文件列表未启用");
        return;
    }
    // 【启动首帧不能先露原生列表】本函数是在 `view->Create()` 之后立刻调用的，而
    // Create 里的首次导航是**异步**的：`ShellView::path_` 要等 OnNavigated 才赋值。
    // 不种路径的话，SetVisible(true) → RefreshFromShell 读到空串 → SetPath("") →
    // contentOk_=false → 本层被 SW_HIDE，只能等 120ms 轮询看到路径后才显示 ——
    // 这段时间屏幕上就是 shell 自己的列表（实测主窗口可见后约 0.5 s 才换过来；
    // 亚克力材质下那块原生白底与通透栏位反差最大，所以最扎眼）。
    // 调用方已经知道目标目录（EnsurePaneView 的 settled / 主题重建时的 view->path()），
    // 先按它枚举一次即可：路径不可枚举（此电脑/搜索/库）时 LoadItems 自己会失败，
    // 本层照旧藏起来露出 shell 的内容页，语义不变。
    if (!initialPath.empty()) custom->SetPath(initialPath);
    custom->Resize(RECT{0, 0, view->lastW_, view->lastH_});
    custom->SetVisible(true);
    p->customView = std::move(custom);
}

void App::FocusActiveView() {
    // 【为什么自绘层优先】自绘列表是 ShellView 容器的子窗口，盖在 shell 视图上面。
    // 把焦点给容器（或容器里的 shell 视图）时，WM_KEYDOWN 全部发给那个**看不见**
    // 的窗口：方向键还能靠 120ms 的选中回读装成"有反应"，但 type-ahead（OnChar）、
    // Ctrl+F 筛选、空格切换选中、F2 就地改名全部收不到 —— 症状是"列表看起来正常、
    // 键盘半死不活"。切标签（SwitchTo）/ Alt+F6 换窗格 / Shift+F10 弹菜单 /
    // 地址栏回车之后都会走到这里，所以必须在源头改道。
    //
    // 只在窗口**真的可见**时改道：路径不可枚举时控件自己 SetVisible(false) 露出
    // shell（contentOk_ 判据），那种情况焦点仍然该给 shell，否则键盘又没人接。
    if (Pane* p = ActivePane()) {
        if (p->customView) {
            HWND cv = p->customView->hwnd();
            if (cv && IsWindowVisible(cv)) {
                SetFocus(cv);
                return;
            }
        }
    }
    // 活动窗格的容器窗口本身就是 tab view（ShellView::hwnd）：焦点给它，
    // shell 内部视图会接过键盘（type-ahead、方向键、Delete 都由 shell 处理）。
    HWND target = ActiveShellViewHost() ? ActiveShellViewHost()->hwnd() : nullptr;
    if (!target) {
        if (viewArea_) SetFocus(viewArea_);
        return;
    }
    SetFocus(target);
}

bool App::HandleCustomWheel(UINT msg, WPARAM wParam, LPARAM lParam) {
    // 只查活动标签：非活动标签的容器是隐藏的，HandleWheelAt 里的
    // IsWindowVisible 门本来就会拒绝，遍历全部标签纯属浪费。
    Tab* t = Active();
    if (!t) return false;
    for (int i = 0; i < 2; ++i) {
        Pane* p = PaneAt(t, i);
        if (!p || !p->customView) continue;
        if (p->customView->HandleWheelAt(msg, wParam, lParam)) return true;
    }
    return false;
}

void App::RefreshActiveCustomList() {
    // 【为什么需要】隐藏口径（Ctrl+H / Ctrl+Shift+H / v c）、扩展名显隐（Ctrl+Alt+E）
    // 与 F5 刷新改的都是 shell 侧状态：前两者写 SHELLSTATE —— 目录监听的
    // FILE_NOTIFY_CHANGE_* 位一个都不碰，FindFirstChangeNotification 不报；
    // F5 只调 view->Refresh()。两条路都不经自绘层，快照式枚举就永远停在旧口径
    // ⇒ 表现是"开关按了、列表一个字不变"。ReloadAfterExternalChange 会重跑
    // LoadItems（现读 GetHiddenFlags + ftype 缓存键里带 showExtensions 分代，
    // 口径自动生效），并保留滚动位置与选中。
    // 只刷活动窗格：非活动窗格的容器隐藏着，120ms 轮询会在它变活动时用
    // RefreshFromShell 走 SetPath 同步（隐藏口径也一并重算）。
    Pane* p = ActivePane();
    if (p && p->customView && p->customView->visible()) p->customView->ReloadAfterExternalChange();
}

// 押后的主题重建：一次只补一个窗格。
//
// 【为什么押后】切深浅色必须给每个 ShellView 重建 IExplorerBrowser（进程级
// 深浅色只对新建的视图生效），单个实测 0.9~1.4s。以前这些重建全跑在
// App::ApplyTheme 的同一帧里：绘制队列被一次次长任务打断，用户看到的就是
// "栏位先变、文件区一块一块跟着变"，多标签时整段好几秒。
// 自绘文件列表盖住 shell 时这些重建**根本看不见**（换肤的可见部分只有我们
// 自己的窗口），所以先把可见层一次换完，再一条消息补一个窗格 —— 消息之间
// 消息循环能喘气，绘制和输入都能插进来。
//
// 【为什么一次一个】重建在 UI 线程上是同步的（EBC 创建 + 导航）。一次全做
// 等于把冻结点从 ApplyTheme 搬到这里，白忙一场。
//
// 【为什么要判"有没有进展"】这条链是**消息自投**的：补完一个就再 Post 一次。
// 某个窗格若重建失败却仍停在"待重建"（FinishThemeSwitch 的成功/失败两条路径
// 都会清标志，理论上不该出现），自投就成了无限循环 —— 那比原来的"一块一块变"
// 严重得多（假死）。所以这里显式看标志有没有清：没清就断链，把重试留给下一次
// 换肤或下一次导航。
void App::RebuildOneDeferredThemePane() {
    // 返回值：0 = 这个标签没有待补窗格，1 = 补成了，2 = 试过但仍是待重建。
    auto rebuildPane = [this](Tab* t) -> int {
        if (!t) return 0;
        for (int i = 0; i < 2; ++i) {
            Pane* p = PaneAt(t, i);
            if (!p || !p->view || !p->view->themeSuspended()) continue;
            // 容器对换：自绘层（若在）被搬到新容器上，HWND 全程不消失 ——
            // 见 ShellView::RebuildBrowserForTheme 的说明。
            // 计时与 ApplyTheme 那条配对：两条日志加起来才是"一次换肤"的总成本，
            // 而前者决定"可见层多久换完"（用户感知），后者只影响之后的可交互性。
            const ULONGLONG t0 = GetTickCount64();
            p->view->FinishThemeSwitch();
            if (p->customView) {
                HWND cw = p->customView->hwnd();
                if (cw && IsWindow(cw))
                    p->customView->ReloadTheme();
                else
                    p->customView.reset();   // 兜底：没搬成就按"已销毁"重建
            }
            if (!p->customView && Config::Get().s().customFileList)
                SetupCustomFileView(t, i, p->view.get(), p->view->path());
            const bool still = p->view->themeSuspended();
            LogDbg(L"[theme] deferred rebuild pane=%d %llums%s", i,
                   GetTickCount64() - t0, still ? L"（仍待重建）" : L"");
            return still ? 2 : 1;
        }
        return 0;
    };
    // 活动标签优先：用户正看着它，右键菜单/选中回读都依赖浏览器在场。
    int r = rebuildPane(Active());
    if (r == 0) {
        for (auto& kv : tabs_) {
            r = rebuildPane(kv.second.get());
            if (r) break;
        }
    }
    if (r == 1)
        PostMessage(hwnd_, WM_APP_THEME_REBUILD, 0, 0);   // 还有别的窗格，继续
    else if (r == 2)
        LogDbg(L"[theme] 押后重建没有进展，断链（等下次换肤或导航重试）");
}

void App::ApplyCustomFileList() {
    const bool on = Config::Get().s().customFileList;
    for (auto& kv : tabs_) {
        Tab* t = kv.second.get();
        if (!t) continue;
        for (int i = 0; i < 2; ++i) {
            Pane* p = PaneAt(t, i);
            if (!p || !p->view) continue;
            if (on) {
                if (!p->customView)
                    SetupCustomFileView(t, i, p->view.get(), p->view->path());
                else
                    p->customView->SetVisible(true);
            } else if (p->customView) {
                p->customView->SetVisible(false);
            }
        }
    }
}
