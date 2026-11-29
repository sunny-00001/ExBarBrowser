// 换肤重建之后的"状态回灌"：把重建前的视图档位与选中项追回去。
//
// 【为什么单独成文件】换肤必须整棵重建 IExplorerBrowser（见 shell_view_theme.cpp
// 顶部说明），重建后新视图是"未选中 + 系统默认档位"。这段是按定时器重试的回灌
// 逻辑：等 GetCurrentView 就绪 → 恢复档位 → 恢复选中 → 收尾。它与"怎么把浏览器
// 拆掉再建回来"是两件事，混在一起会让主题重建那段越写越长。
#include "shell_view.h"

#include "log.h"
#include "shell_view_helpers.h"

bool ShellView::RestoreThemeState() {
    if (!browser_ || !container_) return true;
    auto selectionPending = [this] {
        return !themeRestorePidls_.empty() || !themeRestoreSelection_.empty();
    };
    if (themePendingFvm_ < 0 && !selectionPending()) {
        KillTimer(container_, kThemeRestoreTimer);
        return true;
    }

    // 实测 OnViewCreated 到达时 GetCurrentView 仍可能为空；此时直接回灌选中
    // 会静默丢弃全部待恢复项。先探一次，没就绪就让定时器下一拍再来。
    IShellView* probe = CurrentView();
    const bool viewReady = probe != nullptr;
    if (probe) probe->Release();
    if (!viewReady) {
        LogDbg(L"[theme] restore deferred: current view not ready (try=%d)",
               themeRestoreTries_ + 1);
    } else {
        if (themePendingFvm_ >= 0) {
            LogDbg(L"[theme] restore view mode fvm=%d icon=%d", themePendingFvm_,
                   themePendingIcon_);
            SetViewMode(themePendingFvm_, themePendingIcon_);
            themePendingFvm_ = -1;
            themePendingIcon_ = 0;
        }
        if (!themeRestorePidls_.empty()) {
            LogDbg(L"[theme] restore selection pidl=%d",
                   static_cast<int>(themeRestorePidls_.size()));
            SelectPidls(themeRestorePidls_);
            ClearThemeRestorePidls();
            themeRestoreSelection_.clear();
        } else if (!themeRestoreSelection_.empty()) {
            LogDbg(L"[theme] restore selection path=%d",
                   static_cast<int>(themeRestoreSelection_.size()));
            SelectPaths(themeRestoreSelection_);
            themeRestoreSelection_.clear();
        }
    }

    const bool done = themePendingFvm_ < 0 && !selectionPending();
    if (done) {
        KillTimer(container_, kThemeRestoreTimer);
        themeRestoreTries_ = 0;
        return true;
    }
    // 60ms × 20 = 1.2s：覆盖一次慢导航，又不会在 shell 卡住时无限重投。
    if (++themeRestoreTries_ >= 20) {
        LogDbg(L"[theme] restore abandoned after %d tries (fvm=%d sel=%d)",
               themeRestoreTries_, themePendingFvm_,
               static_cast<int>(themeRestorePidls_.size() + themeRestoreSelection_.size()));
        themeRestoreSelection_.clear();
        ClearThemeRestorePidls();
        themePendingFvm_ = -1;
        themePendingIcon_ = 0;
        themeRestoreTries_ = 0;
        KillTimer(container_, kThemeRestoreTimer);
    }
    return false;
}
