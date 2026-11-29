// 导航后按视图模式策略重套档位（P0）。
//
// 与 shell_view_search.cpp 的 EnsureSearchDetailsView 同一套路：
// OnNavigationComplete 时 GetCurrentView 可能还指向旧视图，直接设模式会改错对象。
// 这里等"视图当前目录 == path_"再套；两侧都是 PidlName 的解析名口径。
#include "shell_view.h"

#include "shell_ops.h"
#include "view_modes.h"
#include "view_mode_policy.h"
#include "search_url.h"

void ShellView::EnsureViewMode(int modeIndex) {
    if (!container_) return;
    // 每次导航都是新意图：先清掉上一次挂起的重套（含其定时器），
    // 否则上一次的等待会在新视图就位时把旧档位套上去。
    // 这条对搜索视图尤其关键 —— Resolve 返回 -1 时若不清理，旧定时器仍活着。
    KillTimer(container_, kViewModeTimer);
    pendingViewMode_ = -1;
    viewModeTicks_ = 0;
    // modeIndex<0 = 本次不重套（搜索视图豁免 / 开关关闭），清理完到此为止。
    if (modeIndex < 0 || modeIndex >= viewmode::kCount) return;
    pendingViewMode_ = modeIndex;
    SetTimer(container_, kViewModeTimer, 120, nullptr);
}

void ShellView::OnViewModeTimer() {
    // 计数提到入口：下面每条早退都要消耗一拍，否则"视图永远建不好"时
    // Tick 不涨 → 定时器永不退出 → 每 120ms 一次空转 COM 调用到进程结束。
    if (++viewModeTicks_ > 25) {  // ~3 秒还没就位：放弃
        LogDbg(L"[view] 重套档位：等不到新视图，放弃 mode=%d", pendingViewMode_);
        KillTimer(container_, kViewModeTimer);
        pendingViewMode_ = -1;
        viewModeTicks_ = 0;
        return;
    }
    if (pendingViewMode_ < 0 || !container_) {
        KillTimer(container_, kViewModeTimer);
        viewModeTicks_ = 0;
        return;
    }
    // 二次判据：等待期间用户可能又导航去了搜索视图。此时 pendingViewMode_ 是
    // 上一次导航挂的旧档位，绝不能套到搜索结果上（那里由 EnsureSearchDetailsView
    // 固定为详细信息）。用现读的 path_ 重新确认；这条判据由纯函数单测覆盖。
    if (!viewmodepolicy::ShouldApplyPendingMode(pendingViewMode_,
                                                searchurl::IsSearchTitle(path_))) {
        LogDbg(L"[view] 重套档位放弃：目标已变为搜索视图 mode=%d", pendingViewMode_);
        KillTimer(container_, kViewModeTimer);
        pendingViewMode_ = -1;
        viewModeTicks_ = 0;
        return;
    }

    IShellView* sv = CurrentView();
    ComPtr<IFolderView2> fv2 = shellops::FolderView2(sv);
    if (sv) sv->Release();
    if (!fv2) return;  // 视图还没建好，下一拍再来

    // 判据：视图当前目录的解析名 == 我们导航到的 path_。
    // 规范化后比较，消除尾斜杠/大小写差异（与每目录覆盖表的键同一套规则）。
    bool ready = false;
    ComPtr<IPersistFolder2> pf;
    if (SUCCEEDED(fv2->GetFolder(IID_IPersistFolder2, reinterpret_cast<void**>(&pf))) && pf) {
        PIDLIST_ABSOLUTE cur = nullptr;
        if (SUCCEEDED(pf->GetCurFolder(&cur)) && cur) {
            PWSTR nm = nullptr;
            if (SUCCEEDED(SHGetNameFromIDList(cur, SIGDN_DESKTOPABSOLUTEPARSING, &nm)) && nm) {
                ready = viewmodepolicy::NormalizeKey(nm) == viewmodepolicy::NormalizeKey(path_);
                CoTaskMemFree(nm);
            }
            CoTaskMemFree(cur);
        }
    }
    if (!ready) return;

    const viewmode::ViewMode& m = viewmode::kModes[pendingViewMode_];
    fv2->SetViewModeAndIconSize(static_cast<FOLDERVIEWMODE>(m.fvm), m.icon);
    LogDbg(L"[view] 导航后重套档位 %d -> %d/%d", pendingViewMode_, m.fvm, m.icon);
    KillTimer(container_, kViewModeTimer);
    pendingViewMode_ = -1;
    viewModeTicks_ = 0;
}
