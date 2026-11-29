// 导航树的“外壳消息层”：内部树子类化、shell/注册表变更触发的根集重发现、
// 以及结构刷新时的展开状态快照。
//
// 【为什么单独成文件】这三件事都由“窗口消息 + COM 通知”驱动，改动理由是
// “外部事件怎么变成树的变化”；nav_pane.cpp 则是控件生命周期/几何/主题。
// 【为什么在这里显示空白菜单】NSTC 的回调栈里跑模态弹层会重入 shell，实测卡死。
// 现在事件侧只交出一个“空 IContextMenu”让 NSTC 结束自己的流程，再用
// WM_APP_NAV_BLANK_MENU 把真正的 ui::Menu::Show 推迟到正常消息循环；那条路径与
// 书签栏右键菜单逐像素同源（同一个 PopupList 窗口、同一份 Theme）。
#include "nav_pane.h"

#include "commands.h"
#include "icon_resolve.h"   // ico::DisplayName（书签显示名）
#include "json.h"
#include "log.h"
#include "menu.h"
#include "nav_pane_root.h"
#include "nav_pane_scrollbar.h"   // 自绘竖直滚动条（原生条不透材质）
#include "path_util.h"      // pathutil::IsUnder（通知路径与展开节点的相关性判定）
#include "str.h"            // str::IEquals
#include "text_file.h"      // tf::IsDirectory（决定"打开终端"是否可用）

#include <commctrl.h>
#include <shlobj.h>

#include <algorithm>

namespace navpane {

namespace {

// SHChangeNotifyRegister 的 wMsg 必须在 WM_USER..0x7FFF（不能用 WM_APP），
// 且通知发给宿主而不是顶层窗口：宿主过程的 this 指针是现成的，不必再做
// HWND -> App 的全局反查。0x55 与工程里其它 WM_USER 用途不冲突。
constexpr UINT kNavShellChangeMsg = WM_USER + 0x55;
constexpr UINT_PTR kNavRefreshTimer = 1;
constexpr UINT kNavRefreshDelayMs = 300;
constexpr size_t kMaxRestoredNodes = 256;
constexpr int kMaxTraverseDepth = 24;

// 只订阅"会改变导航树结构"的事件 —— 本文件的通知处理只服务导航树。
//
// 文件视图不订阅、也不回投刷新：IShellView 自己会响应 shell 变更做增量更新
// （explorer 就是这么工作的）。宿主额外调 Refresh() 会重建列表控件、把用户
// 的滚动位置打回顶部 —— 实测导航到磁盘根目录时，云盘在该盘任一子目录同步
// 都会让视图反复重建，滚动条根本停不住。用户主动刷新走 CmdRefresh。
//
// 【SHCNE_UPDATEDIR 不在订阅集里】它是云盘同步最高频的通知：实测本机
// WPS/天翼/小米云盘连发时，单会话 10 秒内触发 21 次根集重发现
// （日志 +500078~+510078ms，间隔 219~766ms）。目录结构真正变了有
// MKDIR/RMDIR/RENAMEFOLDER 覆盖，UPDATEDIR 加进来纯属浪费且造成闪烁。
constexpr DWORD kNavShellEvents =
    SHCNE_MKDIR | SHCNE_RMDIR | SHCNE_RENAMEFOLDER |
    SHCNE_ASSOCCHANGED | SHCNE_DRIVEADD | SHCNE_DRIVEREMOVED |
    SHCNE_MEDIAINSERTED | SHCNE_MEDIAREMOVED | SHCNE_NETSHARE | SHCNE_NETUNSHARE;

// 侧边栏根集（快速访问/命名空间）的自动变化只由 nav_pane_root_watch.cpp 驱动
// （注册表 Desktop 子树 + AutomaticDestinations 目录），入口在 app_create.cpp。
// shell 的目录通知不改变侧边栏项：一次重发现要枚举 21 个根、绑定多个云盘
// shell 扩展（数百 ms），连发时会让导航栏一直在重建。所以 shell 通知路径
// 只重建已展开节点，不重发现根集。
//
// 唯一的例外是**用户主动点"刷新"**（NavPane::Refresh）：那时重跑一遍发现
// 是用户明确要的，与"云盘连发通知"的性质不同。
void RequestRootRediscovery(HWND host) {
    HWND root = GetAncestor(host, GA_ROOT);
    if (!root) return;
    navpane::RefreshDefaultsAsync([root] {
        if (IsWindow(root)) PostMessageW(root, WM_APP_NAV_ROOTS_READY, 0, 0);
    });
}

// 从通知 PIDL 取文件系统路径。虚拟项（CLSID/搜索文件夹）取不到，返回空串 ——
// 调用方据此走"路径未知"的保守分支。
std::wstring NotifyPath(PIDLIST_ABSOLUTE pidl) {
    if (!pidl) return {};
    wchar_t buf[MAX_PATH] = {};
    if (!SHGetPathFromIDListW(pidl, buf)) return {};
    return buf;
}

// 通知是否落在某个已展开节点里（节点自身或子节点）。取不到路径（虚拟项）
// 时返回 true —— 宁可多刷一次，也不能让该更新的树保持旧内容。
bool NotifyTouchesExpanded(const std::wstring& notify,
                           const std::vector<std::wstring>& expanded) {
    if (notify.empty()) return true;
    for (const std::wstring& e : expanded) {
        if (str::IEquals(notify, e) || pathutil::IsUnder(notify, e)) return true;
    }
    return false;
}

}  // namespace

// ------------------------------------------------------------ 展开状态快照

std::vector<std::wstring> NavPane::CaptureExpandedPaths() const {
    std::vector<std::wstring> out;
    if (!tree_) return out;
    auto addUnique = [&out](const std::wstring& p) {
        if (p.empty() || out.size() >= kMaxRestoredNodes) return;
        if (std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
    };
    auto walk = [&](auto&& self, IShellItem* item, int depth) -> void {
        if (!item || depth > kMaxTraverseDepth || out.size() >= kMaxRestoredNodes) return;
        NSTCITEMSTATE state = NSTCIS_NONE;
        if (SUCCEEDED(tree_->GetItemState(item, NSTCIS_EXPANDED, &state)) &&
            (state & NSTCIS_EXPANDED)) {
            addUnique(PathOfItem(item));
        }
        IShellItem* child = nullptr;
        if (SUCCEEDED(tree_->GetNextItem(item, NSTCGNI_CHILD, &child)) && child) {
            self(self, child, depth + 1);
            child->Release();
        }
        IShellItem* next = nullptr;
        if (SUCCEEDED(tree_->GetNextItem(item, NSTCGNI_NEXT, &next)) && next) {
            self(self, next, depth);
            next->Release();
        }
    };
    ComPtr<IShellItemArray> roots;
    if (SUCCEEDED(tree_->GetRootItems(&roots)) && roots) {
        DWORD n = 0;
        if (SUCCEEDED(roots->GetCount(&n))) {
            for (DWORD i = 0; i < n; ++i) {
                IShellItem* root = nullptr;
                if (SUCCEEDED(roots->GetItemAt(i, &root)) && root) {
                    walk(walk, root, 0);
                    root->Release();
                }
            }
        }
    }
    return out;
}

void NavPane::RestoreExpandedPaths(const std::vector<std::wstring>& paths) {
    if (!tree_ || paths.empty()) return;
    // 与 RebuildRoots 同一条理由：SetItemState(NSTCIS_EXPANDED) 会在调用栈内
    // 同步抛 OnItemClick，不能让它把活动窗格带走。
    const bool prev = suppressClick_;
    suppressClick_ = true;
    size_t restored = 0;
    // 捕获顺序是前序：父在子前，正好满足 NSTC"先找到父才能展开子"的要求。
    for (const auto& path : paths) {
        IShellItem* item = ItemFromPath(path);
        if (!item) continue;
        HRESULT hr = tree_->SetItemState(item, NSTCIS_EXPANDED, NSTCIS_EXPANDED);
        if (FAILED(hr)) hr = tree_->EnsureItemVisible(item);
        if (SUCCEEDED(hr)) ++restored;
        item->Release();
    }
    suppressClick_ = prev;
    LogDbg(L"[navpane] 恢复导航树展开状态：%d/%d 个节点",
           static_cast<int>(restored), static_cast<int>(paths.size()));
}

// ------------------------------------------------------------ 内部树子类化
//
// 只处理绘制/滚动与安全的窗口销毁。右键完全留给 NSTC：这里拦截会重入 shell。
LRESULT CALLBACK NavPane::TreeSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                           UINT_PTR id, DWORD_PTR refData) {
    // 【WM_NCDESTROY 必须单独处理 —— 这是崩溃的根因】
    // 内部树是 NSTC 建的：RemoveAllRoots 之后它可能被**销毁并重建**，句柄也会被
    // 回收给别人。此时如果还拿着旧句柄去 RemoveWindowSubclass / 再挂一次，
    // comctl32 就会在野窗口上动链子 —— 实测直接崩在 comctl32.dll。
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &NavPane::TreeSubclassProc, id);
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    // 【WM_NCCALCSIZE 是整套方案的地基】在这里把非客户区里"让给竖直滚动条"的
    // 那一条收回来（客户区盖满整个窗口）⇒ 系统那条原生条**没有任何像素可画**。
    // 与上一版 `ShowScrollBar(SB_VERT, FALSE)` 的关键差别：`WS_VSCROLL` 一直保留，
    // 所以滚轮、滚动状态、控件自己的范围重算全都不受影响，也不会出现"控件把样式位
    // 加回来 → 先画一帧原生黑条 → 我们下一帧才藏掉"的一闪而过。
    if (msg == WM_NCCALCSIZE) {
        if (navpane::HandleNcCalcSize(hwnd, wp, lp)) return 0;
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
        const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
        if (refData) {
            auto* self = reinterpret_cast<NavPane*>(refData);
            self->PaintTreeOverlays(hwnd, msg == WM_PAINT ? nullptr
                                                          : reinterpret_cast<HDC>(wp));
        }
        return r;
    }
    // 【鼠标先给滚动条】原生条没有像素可画之后，那一截在控件眼里只是普通客户区 ——
    // 不在这里截住，点上去会选中"滑块背后那一行"，拖动更是什么都不发生。
    // 只有按下落在滚动条带上才吃掉；其余一律交回给树（点行/展开箭头/框选）。
    if (msg == WM_LBUTTONDOWN || msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP) {
        if (refData) {
            auto* self = reinterpret_cast<NavPane*>(refData);
            const POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (self->theme_ && navpane::ScrollbarHandleMouse(hwnd, msg, pt, *self->theme_))
                return 0;
        }
    }
    if (msg == WM_CAPTURECHANGED) {
        // 捕获被别人抢走（弹出菜单、拖放）时也要收尾，否则会留下"还在拖"的假状态。
        navpane::ScrollbarMouseUp(hwnd);
    }
    LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
    switch (msg) {
    // 【这几条必须**总是**全量重画】TreeView 滚动是 `ScrollWindowEx` 位块搬移：
    // 内容整体平移、只重画新暴露的一条。叠绘在客户区里的滑块会被一起搬走，屏幕上
    // 就留下"旧滑块 + 新滑块"两段（屏幕 BitBlt 拍到过 146..287 的 142 行并集，
    // 而 PrintWindow 只看到新滑块 —— 它是重跑 WM_PRINTCLIENT 画出来的，会骗人）。
    // 所以每条可能滚动的消息之后都要 InvalidateRect(nullptr) 全量重来。
    // 【WM_SIZE 必须在内】TreeView 是在自己处理 WM_SIZE 时重算范围、重新给滚动条
    // 留出非客户区带宽的；漏掉它就等于漏掉"改窗口尺寸 / 拖分隔条"整条路径。
    // （留出来的那条带宽由 `WM_NCCALCSIZE` 收回去，这里只管重画滑块位置。）
    case WM_VSCROLL:
    case WM_HSCROLL:
    case WM_MOUSEWHEEL:
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SIZE:
        if (refData) reinterpret_cast<NavPane*>(refData)->OnTreeGeometryChanged();
        break;
    default:
        break;
    }
    return r;
}

void NavPane::HookTreeScroll() {
    HWND tv = FindSysTree();
    if (!tv) return;
    if (treeHooked_ == tv) return;
    treeHooked_ = nullptr;
    if (SetWindowSubclass(tv, &NavPane::TreeSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        treeHooked_ = tv;
        // 挂上子类之后立刻收一次带宽：控件创建时那次 `WM_NCCALCSIZE` 早于子类安装，
        // 客户区会一直窄一条。先收再画，第一帧就不会有原生条。
        navpane::ApplyNoNcBand(tv);
    }
}

void NavPane::UnhookTreeScroll() {
    // 子类链随窗口一起消失，不要对可能已死的窗口 RemoveWindowSubclass。
    treeHooked_ = nullptr;
}

void NavPane::OnTreeGeometryChanged() {
    HWND tv = FindSysTree();
    if (!tv) return;
    // TreeView 在内容/尺寸变化时会自己重算滚动范围、重新给滚动条留出非客户区带宽。
    // 这里补一次（幂等）：带宽收回去之后客户区才是满宽，滑块也才贴得住右边。
    navpane::ApplyNoNcBand(tv);
    // **无条件全量重画**：滚动是位块搬移，叠绘的滑块会跟着被搬走留下残影
    // （详见 TreeSubclassProc 里那段注释）。只在"真藏过条"时重画会漏掉它。
    InvalidateRect(tv, nullptr, FALSE);
}

// ------------------------------------------------------------ 宿主窗口消息

LRESULT CALLBACK NavPane::HostWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self = reinterpret_cast<NavPane*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self) return self->HandleHostMessage(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT NavPane::HandleHostMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case kNavShellChangeMsg: {
        LONG event = 0;
        PIDLIST_ABSOLUTE* pidls = nullptr;
        std::wstring notifyPath;
        HANDLE lock = SHChangeNotification_Lock(reinterpret_cast<HANDLE>(wp),
                                                static_cast<DWORD>(lp), &pidls, &event);
        if (!lock) {
            ScheduleShellRefresh();
            return 0;
        }
        if (pidls && pidls[0]) notifyPath = NotifyPath(pidls[0]);
        if (event & kNavShellEvents) {
            // 只有变化落在已展开节点里才重建树。云盘在别的目录同步时，
            // 重建整棵树没有任何可见收益，只会让导航窗格闪一下。
            if (NotifyTouchesExpanded(notifyPath, CaptureExpandedPaths()))
                ScheduleShellRefresh();
        }
        // 文件视图不在这里刷新。IShellView 自己会响应 shell 变更通知做增量
        // 更新（explorer 就是这么工作的）；宿主额外调 Refresh() 会重建列表
        // 控件、把用户的滚动位置打回顶部 —— 实测在磁盘根目录尤其明显：
        // 云盘在该盘任一子目录同步都会让根目录视图反复重建。
        SHChangeNotification_Unlock(lock);
        return 0;
    }
    case WM_TIMER:
        if (wp == kNavRefreshTimer) {
            if (refreshTimer_) KillTimer(hwnd, refreshTimer_);
            refreshTimer_ = 0;
            RefreshExpandedItems();
            return 0;
        }
        break;
    case WM_APP_NAV_BLANK_MENU:
        // lParam 是发出右键时的屏幕坐标；此时 NSTC 的事件栈已经退出。
        ShowBlankMenu(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_APP_NAV_NODE_MENU:
        // 同上，只是目标是某个节点（路径已由事件侧记进 pendingMenuPath_）。
        ShowNodeMenu(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// 空白区菜单内容与书签栏右键菜单走同一个构建器、同一个展示器：
// ui::Menu::Show -> ShowPopupList。差别只在动作号映射到命令总线。
void NavPane::ShowBlankMenu(POINT screen) {
    if (!ok() || !theme_ || !host_) return;

    enum : int { kRefresh = 0, kExpandAll = 1 };
    ui::Menu menu;
    menu.Add(L"刷新", kRefresh, ico::IconId::Refresh).Cmd(CmdId::NavRefresh);
    menu.Add(L"展开所有文件夹", kExpandAll, ico::IconId::Folder)
        .Cmd(CmdId::NavTreeExpandAll);

    ui::MenuOptions opt;
    opt.toggleKey = L"nav.blank";   // 同一锚点连点第二下只收起，不重开
    const int action = menu.Show(host_, *theme_, screen, opt);
    if (action < 0) return;

    CmdId id = CmdId::None;
    if (action == kRefresh) id = CmdId::NavRefresh;
    if (action == kExpandAll) id = CmdId::NavTreeExpandAll;
    if (id == CmdId::None) return;
    CommandBus::Get().Invoke(id, Args::Empty(), Actor::Ui());
}

// 树节点右键菜单。内容与空白区菜单同一个构建器（ui::Menu），同一个展示器
// （ui::Menu::Show -> ShowPopupList），所以视觉与书签栏/标签栏右键逐像素同源。
//
// 【与 explorer 的口径差异（有意）】explorer 树节点右键给的是 shell 的文件夹
// 动词（固定到快速访问/发送到/…）。这里给的是**导航语义**的动作：
// 新标签/新窗口/终端/复制路径/加书签/属性。理由：
//   · 本工程的标签/双栏/书签是自己的概念，shell 动词里没有对应项；
//   · 同一个文件夹的完整 shell 菜单仍能从文件区（Shift+F10）拿到，不丢能力；
//   · 让树右键走同一条自绘弹层，才能与其它三栏的右键菜单视觉一致。
void NavPane::ShowNodeMenu(POINT screen) {
    const std::wstring path = pendingMenuPath_;
    pendingMenuPath_.clear();
    if (path.empty() || !theme_ || !host_) return;

    // 目录才能"打开终端"：命名空间节点（此电脑/回收站）没有文件系统路径；
    // 文件节点也没有（树里本来就只挂文件夹，这条是防御）。
    const bool dir = !nav::IsNamespace(path) && tf::IsDirectory(path);

    enum : int {
        kOpenTab = 0,
        kOpenWindow,
        kTerminal,
        kCopyPath,
        kBookmark,
        kProperties,
        kRefresh,
        kExpandAll,
    };
    ui::Menu menu;
    menu.Add(L"在新标签页中打开", kOpenTab, ico::IconId::TabBar).Cmd(CmdId::TabNew);
    menu.Add(L"在新窗口中打开", kOpenWindow, ico::IconId::NewWindow)
        .Cmd(CmdId::FsOpenInNewWindow);
    menu.Add(L"在此处打开终端", kTerminal, ico::IconId::Terminal, !dir).Cmd(CmdId::ExtTerminalAt);
    menu.Separator();
    menu.Add(L"复制路径", kCopyPath, ico::IconId::Copy).Cmd(CmdId::ClipboardCopy);
    menu.Add(L"添加到书签", kBookmark, ico::IconId::Bookmark).Cmd(CmdId::BmkAdd);
    menu.Add(L"属性", kProperties, ico::IconId::Settings).Cmd(CmdId::FsProperties);
    menu.Separator();
    menu.Add(L"刷新", kRefresh, ico::IconId::Refresh).Cmd(CmdId::NavRefresh);
    menu.Add(L"展开所有文件夹", kExpandAll, ico::IconId::Folder).Cmd(CmdId::NavTreeExpandAll);

    // 锚点键带路径：不同节点的右键菜单互不当成"连点"。
    // 必须指向活到 Show 返回的串（临时串的 c_str() 是悬空指针）。
    const std::wstring toggleKey = L"nav.node:" + path;
    ui::MenuOptions opt;
    opt.toggleKey = toggleKey.c_str();
    const int action = menu.Show(host_, *theme_, screen, opt);
    if (action < 0) return;

    // 统一派发：一次动作 = 一条命令。参数名由命令自己定（见 commands_table）。
    auto invokePath = [](CmdId id, const wchar_t* key, const std::wstring& target) {
        json::Value a = json::Value::MakeObject();
        a.Set(key, json::Value::MakeStr(target));
        (void)CommandBus::Get().Invoke(id, Args::FromJson(a), Actor::Ui());
    };
    switch (action) {
    case kOpenTab:
        invokePath(CmdId::TabNew, L"path", path);
        break;
    case kOpenWindow:
        invokePath(CmdId::FsOpenInNewWindow, L"path", path);
        break;
    case kTerminal:
        if (dir) invokePath(CmdId::ExtTerminalAt, L"path", path);
        break;
    case kCopyPath:
        invokePath(CmdId::ClipboardCopy, L"text", path);
        break;
    case kBookmark: {
        // 名字显式给：命名空间项的裸 "::{GUID}" 不该显示到书签栏上
        // （与书签栏拖放同一口径，见 bookmark_bar_drop.cpp 的 DroppedName）。
        json::Value a = json::Value::MakeObject();
        a.Set(L"path", json::Value::MakeStr(path));
        a.Set(L"name", json::Value::MakeStr(ico::DisplayName(path)));
        (void)CommandBus::Get().Invoke(CmdId::BmkAdd, Args::FromJson(a), Actor::Ui());
        break;
    }
    case kProperties:
        invokePath(CmdId::FsProperties, L"target", path);
        break;
    case kRefresh:
        (void)CommandBus::Get().Invoke(CmdId::NavRefresh, Args::Empty(), Actor::Ui());
        break;
    case kExpandAll:
        (void)CommandBus::Get().Invoke(CmdId::NavTreeExpandAll, Args::Empty(), Actor::Ui());
        break;
    default:
        break;
    }
}

// ------------------------------------------------------------ shell 变更刷新

void NavPane::Refresh() {
    if (!ok()) return;
    RefreshExpandedItems();
    RequestRootRediscovery(host_);
}

void NavPane::RegisterShellChanges() {
    if (shellReg_ || !host_) return;
    SHChangeNotifyEntry entry{};
    entry.pidl = nullptr;
    entry.fRecursive = TRUE;
    shellReg_ = SHChangeNotifyRegister(
        host_, SHCNRF_InterruptLevel | SHCNRF_ShellLevel | SHCNRF_RecursiveInterrupt |
                   SHCNRF_NewDelivery,
        static_cast<LONG>(kNavShellEvents), kNavShellChangeMsg, 1, &entry);
    if (!shellReg_) {
        shellReg_ = SHChangeNotifyRegister(host_, SHCNRF_ShellLevel | SHCNRF_NewDelivery,
                                           static_cast<LONG>(kNavShellEvents),
                                           kNavShellChangeMsg, 1, &entry);
    }
    if (!shellReg_) LogDbg(L"[navpane] SHChangeNotifyRegister 失败，自动刷新不可用");
}

void NavPane::UnregisterShellChanges() {
    if (shellReg_) {
        SHChangeNotifyDeregister(shellReg_);
        shellReg_ = 0;
    }
    if (refreshTimer_ && host_) KillTimer(host_, refreshTimer_);
    refreshTimer_ = 0;
}

void NavPane::ScheduleShellRefresh() {
    if (!tree_ || !host_ || refreshing_ || refreshTimer_) return;
    refreshTimer_ = SetTimer(host_, kNavRefreshTimer, kNavRefreshDelayMs, nullptr);
    if (!refreshTimer_) RefreshExpandedItems();
}

void NavPane::RefreshExpandedItems() {
    if (!tree_ || refreshing_) return;
    refreshing_ = true;

    // 只重建"已经物化且展开过的"节点。折叠目录的子项在 NSTC 里根本没建，
    // 重建它们没有任何可见收益，反而会把网盘/搜索类节点全枚举一遍。
    const std::vector<std::wstring> expanded = CaptureExpandedPaths();
    if (!expanded.empty()) {
        const bool prev = suppressClick_;
        suppressClick_ = true;
        const std::wstring oldSelection = selection_;
        RebuildRoots();
        RestoreExpandedPaths(expanded);
        selection_.clear();
        if (!oldSelection.empty()) SyncTo(oldSelection);
        suppressClick_ = prev;
        RepaintTreeColorsFromCache();
        ApplyLayoutToControl(false);
    }
    refreshing_ = false;
}

}  // namespace navpane
