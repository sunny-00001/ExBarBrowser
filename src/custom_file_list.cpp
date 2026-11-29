// 自绘文件列表：窗口生命周期与消息分发。绘制见 custom_file_list_paint.cpp，
// 枚举/排序/命中见 custom_file_list_load.cpp / custom_file_list_actions.cpp，
// 无障碍见 custom_file_list_uia.cpp。
#include "custom_file_list.h"

#include "config.h"
#include "cloud_sync_probe.h"        // cloudsync::Revision：同步状态补答后重绘
#include "custom_file_list_async.h"  // kMsgCustomListLoadDone：异步枚举回交
#include "custom_file_list_grid.h"   // LayoutForMode/GridRowCount：DPI 变化后判要不要重建行
#include "custom_file_list_tree.h"   // 行内展开：销毁时要销户
#include "icon_resolve.h"            // SizedPending：大图标分帧补帧
#include "platform_win.h"
#include "tab_uia.h"
#include "ui_draw.h"
#include "view_mode_apply.h"         // 档位收敛：命令/配置改档位后自绘层跟随

CustomFileListView::~CustomFileListView() { Destroy(); }

bool CustomFileListView::Create(HWND parent, const wchar_t* cls, PathFn pathFn) {
    if (hwnd_ && IsWindow(hwnd_)) return true;
    parent_ = parent;
    pathFn_ = std::move(pathFn);
    // CS_DBLCLKS 必须注册时就带：事后改类样式对已建窗口无效。
    if (!win::RegisterClassOnce(cls, CustomFileListView::WndProc, CS_DBLCLKS)) return false;
    hwnd_ = win::CreateChild(cls, parent, this, RowHeight(), nullptr,
                             WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_TABSTOP);
    if (!hwnd_) return false;
    // 拖入必须自己注册：自绘层盖在 shell 视图上，shell 的 drop target 收不到
    // 落在这一层的拖放。失败不影响其它功能（列表照常显示/滚动/选择）。
    CustomFileListAttachDrop(this);
    // 目录监听同理：自绘层不跟 shell 的增量更新走，得自己盯目录。
    CustomFileListWatchAttach(hwnd_);
    // 文件夹大小的后台计算（没有廉价 API，只能递归，见 custom_file_list_sizes.h）。
    // 启动失败不影响列表本身：大小列只剩文件有值。
    CustomFileListSizesAttach(hwnd_);
    // 扩展属性列的取值线程。启动失败不影响列表本身：扩展列一直是空白。
    extvals::Attach(hwnd_);
    SetTimer(hwnd_, kCflTimerPoll, kCflTimerPollMs, nullptr);
    filterBucket_.fill(-1);
    {
        // 恢复上次会话的列筛选与文本筛选（与列宽/排序同源、同一次配置读写）。
        const customlist::Prefs& p = Config::Get().s().customListPrefs;
        for (int i = 0; i < kColumnCount; ++i) {
            filterBucket_[i] = p.filterBucket[i];
            filterText_[i] = p.filterText[i];
        }
        nameFilter_ = p.nameFilter;
    }
    ApplyColumnPrefs();
    return true;
}

void CustomFileListView::Destroy() {
    // 先掐掉异步枚举的存活标志并销户：之后 worker 枚举完也不会再向本窗口投递
    //（WM_DESTROY 也会置一次，这里把 DestroyWindow 之前的窗口期也关死）。
    CustomFileListAsyncStop(this);
    // 行内展开的登记表按 view 指针索引：不销户就是一条永远留着的悬垂键
    //（本对象释放后，下一个同地址的新窗格会继承上一个的展开状态与子项缓存）。
    customlist::TreeReset(this);
    if (hwnd_ && IsWindow(hwnd_)) {
        // 先停监听线程并 join：之后不会再有 PostMessage 投进来（窗口句柄会被
        // 系统复用，晚一步就可能打到别的窗口上）。
        CustomFileListWatchDetach(hwnd_);
        // 大小计算线程同理：先 join 再销毁窗口。
        CustomFileListSizesDetach(hwnd_);
        // 扩展列取值线程同理。
        extvals::Detach(hwnd_);
        // 再撤销拖放目标：之后不会再有 DragEnter/Drop 回调进到这个即将销毁的对象。
        CustomFileListDetachDrop(hwnd_);
        KillTimer(hwnd_, kCflTimerPoll);
        tooltip_.Clear();
        DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    parent_ = nullptr;
}

void CustomFileListView::Resize(const RECT& rc) {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    const int w = std::max(0, static_cast<int>(rc.right - rc.left));
    const int h = std::max(0, static_cast<int>(rc.bottom - rc.top));
    // 几何没变就不重设/重绘：App::Layout 有指纹短路，但 Resize 也会被别的路径调到。
    if (w == lastW_ && h == lastH_) return;
    lastW_ = w;
    lastH_ = h;
    SetWindowPos(hwnd_, nullptr, 0, 0, w, h,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOCOPYBITS);
    // 宽度变了 ⇒ 每行能放的项数变了 ⇒ 网格行数变了，必须重建（否则滚动到底
    // 会停在一屏空白处，与"行数含分组头"那条不变量是同一类问题）。
    if (viewMode_ != 5) RebuildRows();
    NormalizeScroll();
    ClampHScroll();
    if (visible_ && contentOk_) BringToTop();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::BringToTop() {
    if (hwnd_ && IsWindow(hwnd_))
        SetWindowPos(hwnd_, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void CustomFileListView::SetVisible(bool visible) {
    visible_ = visible;
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    if (visible) {
        // 关闭期间定时器是停的；重新打开要恢复轮询。
        SetTimer(hwnd_, kCflTimerPoll, kCflTimerPollMs, nullptr);
        RefreshFromShell();
        // 路径没变时 RefreshFromShell 不会走 SetPath，所以这里补一次：监听目标
        // 必须跟着"当前路径 + 可枚举"走，不可枚举的路径（此电脑/搜索/库）不监听。
        CustomFileListWatchRetarget(hwnd_, contentOk_ ? path_ : std::wstring());
        CustomFileListSizesRetarget(hwnd_, contentOk_ ? path_ : std::wstring());
        extvals::Retarget(hwnd_, contentOk_ ? path_ : std::wstring());
        // 特殊路径（此电脑/搜索/库）枚举不了：不要用空白页盖住 shell 的内容页。
        ShowWindow(hwnd_, contentOk_ ? SW_SHOW : SW_HIDE);
        if (contentOk_) BringToTop();
    } else {
        KillTimer(hwnd_, kCflTimerPoll);
        // 关掉就别再盯目录：隐藏的列表不需要刷新，省下一次线程唤醒 + 枚举。
        CustomFileListWatchRetarget(hwnd_, std::wstring());
        // 大小计算同理：目录里正在算的递归扫描立刻取消（否则关掉开关后还在
        // 后台啃一个大目录，纯属白烧）。
        CustomFileListSizesRetarget(hwnd_, std::wstring());
        // 扩展列取值同理：隐藏的列表没人看这些值。
        extvals::Retarget(hwnd_, std::wstring());
        ShowWindow(hwnd_, SW_HIDE);
    }
}

void CustomFileListView::ReloadTheme() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    // 【DPI 变化必须重建行】格子的像素尺寸随 DPI 变，但窗口像素尺寸可能一点
    // 没变（跨 DPI 屏拖动时 Resize 被 `w==lastW_ && h==lastH_` 短路）⇒ rows_
    // 还按旧 perRow 算，RowCount() 与绘制行数不同源：滚动到底露白、点击错位。
    // 不存"上次 dpi"（多一个成员会顶破 500 行棘轮），直接比"现在该有几行"：
    // 非详细档 rows_.size() 恒等于 GridRowCount，perRow 一变就对不上。
    if (viewMode_ != 5 && !rows_.empty()) {
        const auto g = customlist::LayoutForMode(viewMode_, theme_.dpi, ContentWidth());
        if (g.valid) {
            const int expect = customlist::GridRowCount(g, static_cast<int>(items_.size()));
            if (expect != static_cast<int>(rows_.size())) {
                RebuildRows();
                NormalizeScroll();
            }
        }
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::RefreshFromShell() {
    if (!pathFn_) return;
    const std::wstring now = pathFn_();
    // 【空串不是"换到空目录"，是"shell 还没报告目录"】首次导航是异步的，
    // ShellView::path_ 要等 OnNavigated 才赋值；而本控件的初始路径是由
    // SetupCustomFileView 先种下的（否则启动首帧会露出原生列表）。若在这里把
    // 空串当成新路径去 SetPath("")，种下的路径立刻被抹掉、contentOk_ 变 false、
    // 本层被隐藏 —— 正好退回那个"先原生后自绘"的闪一下。
    // 真·换目录不会经过这里（换目录时 shell 的路径一定已经非空）。
    if (!now.empty() && now != path_) SetPath(now);
    if (!visible_ || !contentOk_ || !hwnd_ || !IsWindow(hwnd_)) return;
    // 上一帧的取图预算用完了 ⇒ 还有格子挂着 32px 占位。这里补一拍，让它们
    // 逐帧变清晰。判据在 ico 侧（它知道谁被推迟了），本层只负责重绘。
    if (ico::SizedPending()) InvalidateRect(hwnd_, nullptr, FALSE);
    // shell 侧的选中会被命令改掉（Ctrl+A / Esc / nav.refresh / F2 改名），本控件
    // 没有回流路径，必须自己拉（见 custom_file_list_sync.cpp）。
    SyncSelectionFromShell();
    // 同步引擎状态是后台探针补的：答案更新过（Revision 变了）就重绘一次，
    // 否则那一行会一直停在"仅在线"，直到下一次因为别的原因重绘。
    // 顺带在这个 120ms 的轮询里比对，不为它单开定时器。
    //
    // 同一拍里还要告诉探针"现在在看哪个目录"：换目录后把新目录的缓存标成待重查
    // （切回来时状态可能早变了）。**这里不做整目录保鲜扫描** —— 属性位变化走
    // 文件系统通知（kMsgCustomListDirAttrs），作废只落在被画到的行上；
    // 整目录扫描在几万项目录里会把后台线程压死。
    cloudsync::SetActiveDir(path_);
    const unsigned long long rev = cloudsync::Revision();
    if (rev != probeRev_) {
        probeRev_ = rev;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    // 分组档位同理：`view.group` 命令/配置文件/命令面板改的都是 config.groupBy，
    // 自绘层盖住 shell 后看不到 shell 的分组结果，不跟随就是"命令 ok、界面没变"。
    // 代价是每拍一次 int 比较（见 customlist::SyncGroupFromConfig）。
    if (customlist::SyncGroupFromConfig()) {
        RebuildRows();
        NormalizeScroll();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    // 视图档位同分组：`view.mode` / `config.set` 改的都是 Config（或每目录规则），
    // 自绘层盖住 shell 看不到结果，不跟随就是"命令 ok=true、界面一动不动"（F1）。
    // Resolve 返回 -1 = 跟随系统默认（含 view.mode.forget 删掉目录规则之后）。
    // 此时 shell 视图停在系统默认/文件夹模板决定的档位，而本层没有 DefView 可问；
    // 退回 st.viewMode（出厂=5 详细信息）就会和 shell 显示不同档 —— 用 App 注入的
    // ViewModeFn 现读 shell 档位对齐（与 ApplyPersistedViewState 的兜底同一口径）。
    {
        const Settings& st = Config::Get().s();
        int wanted = viewmodeapply::ResolveForPath(path_, st);
        if (wanted < 0) {
            wanted = viewModeFn_ ? viewModeFn_() : -1;
            if (wanted < 0) wanted = st.viewMode;
        }
        if (wanted != viewMode_) SetViewMode(wanted);
    }
    // shell 导航/主题重建会新建 DefView 并插到兄弟窗口最顶。只在真的被压住时抬，
    // 避免每 120ms 无条件 SetWindowPos 带来的闪烁。
    if (GetWindow(hwnd_, GW_HWNDPREV)) BringToTop();
}

bool CustomFileListView::HandleWheelAt(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!hwnd_ || !IsWindow(hwnd_) || !visible_ || !contentOk_) return false;
    if (!IsWindowVisible(hwnd_)) return false;
    // 滚轮消息只发给**焦点窗口**（与光标位置无关）。焦点在地址栏/搜索框时滚轮
    // 本来该归它们，所以这里只按光标是否压在本控件上判断，不抢焦点窗口的语义。
    POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
    RECT rc{};
    GetWindowRect(hwnd_, &rc);
    if (!PtInRect(&rc, pt)) return false;
    ScreenToClient(hwnd_, &pt);
    if (NeedsScrollbar() && pt.x >= Scroll().x) return true;  // 滚动条上滚轮不改行位置
    if (NeedsHScrollbar() && pt.y >= HBar().y) return true;   // 横条上滚轮不改行位置
    if (msg == WM_MOUSEWHEEL) {
        OnMouseWheel(GET_WHEEL_DELTA_WPARAM(wParam));
        return true;
    }
    // 横向滚轮（触控板双指横滑 / 倾斜滚轮）：**本层自己消费**。以前这里只
    // "消费掉但不做事"，宿主会把消息派给被盖住的 shell 视图，于是出现
    // "列表不动、底下的图标区反而横滚"的错乱。
    if (NeedsHScrollbar()) {
        const customlist::HBarGeom b = HBar();
        const int step = GET_WHEEL_DELTA_WPARAM(wParam) * theme_.S(60) / WHEEL_DELTA;
        hscroll_ = std::min(std::max(hscroll_ + step, 0), b.maxScroll);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return true;
}
