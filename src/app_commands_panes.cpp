// 双栏命令：开关、切换活动窗格、设置分栏比例、方向、互换、镜像。
//
// 这几条 view.pane.* 都 aiExposed=false 或 true 的口径：
//   · 开合/切换/比例/方向（本文件原有四条）：双栏是人的浏览姿态，AI 需要的是
//     "在哪个窗格中操作"，通过 state 的 dualPane/activePane 读回即可。
//   · swap / mirror（2026-11-26 新增）：它们改变**两栏各显示什么目录**，
//     是文件编排动作而不只是姿态 —— AI 无法用现有命令表达"把 B 目录换到
//     活动栏"，所以这两条暴露给 AI（与 fs.open.pane 同一批）。
#include "app.h"

#include "app_commands.h"
#include "view_mode_apply.h"   // P1：每目录覆盖表的写入/移除（与 Resolve 同一口径）
#include "search_url.h"        // P1 审查：拒绝在搜索视图里记下永不生效的孤儿规则

void App::RegisterViewPaneCommands() {
    auto reg = cmd_reg::Register;
    reg(CmdId::ViewToggleDualPane, [this](const Args&) {
        SetDualPane(!Config::Get().s().dualPane);
        return true;
    });
    reg(CmdId::ViewNextPane, [this](const Args&) {
        NextPane();
        return true;
    });
    reg(CmdId::ViewPaneSplitSet, [this](const Args& args) {
        SetPaneSplit(args.Int(L"percent", 50));
        return true;
    });
    reg(CmdId::ViewTogglePaneVertical, [this](const Args&) {
        SetPaneVertical(!Config::Get().s().paneVertical);
        return true;
    });
    // 双栏协同导航（实现见 app_panes.cpp 的 SwapPanes/MirrorPane）：
    // 都只动导航不动槽位；导航异步落地，成败由 OnTabNav 回调链收尾。
    reg(CmdId::ViewPaneSwap, [this](const Args&) {
        SwapPanes();
        return true;
    });
    reg(CmdId::ViewPaneMirror, [this](const Args&) {
        MirrorPane();
        return true;
    });
    // P1/P2：视图模式策略。写规则表后必须落盘，否则"记住"只在本次会话有效。
    reg(CmdId::ViewModeRemember, [this](const Args& args) {
        ShellView* host = ActiveShellViewHost();
        if (!host || host->path().empty()) {
            CommandBus::Get().NoteFailure(L"没有当前目录，无法记住视图");
            return false;
        }
        int mode = args.Int(L"preset", -1);
        if (mode < 0) mode = ActiveViewModeIndex();
        if (mode < 0) mode = Config::Get().s().viewMode;
        // 搜索视图的样式由 EnsureSearchDetailsView 固定，且策略对搜索豁免（Resolve
        // 返回 -1）——给它写覆盖表只会产生一条永远不生效的孤儿规则（状态快照
        // ruleCount 还会 +1）。明确拒绝并说明原因。
        if (searchurl::IsSearchTitle(host->path())) {
            CommandBus::Get().NoteFailure(L"搜索结果视图不参与视图记忆");
            return false;
        }
        Settings& s = Config::Get().mutableSettings();
        viewmodeapply::SetDirRule(&s, host->path(), mode);
        Config::Get().Save();
        LogDbg(L"[view] 记住目录 %s -> %d", host->path().c_str(), mode);
        return true;
    });
    reg(CmdId::ViewModeForget, [this](const Args&) {
        ShellView* host = ActiveShellViewHost();
        if (!host) return false;
        Settings& s = Config::Get().mutableSettings();
        int removed = -1;
        if (!viewmodeapply::RemoveDirRule(&s, host->path(), &removed)) {
            CommandBus::Get().NoteFailure(L"当前目录没有记住的视图档位");
            return false;
        }
        Config::Get().Save();
        return true;
    });
    reg(CmdId::ViewModeApplyAll, [this](const Args&) {
        const int mode = ActiveViewModeIndex();
        if (mode < 0) return false;
        Settings& s = Config::Get().mutableSettings();
        s.viewMode = mode;
        // 出厂的"跟随系统默认"会让全局档不生效；用户主动点这条命令就是要
        // 明确切到"所有目录统一用这个档位"，所以必须同时关掉跟随开关，
        // 否则命令看起来会"按了没反应"。
        s.viewPrefs.followSystemDefault = false;
        Config::Get().Save();
        viewMode_ = mode;  // 活状态跟上，否则菜单/状态栏还停在旧档位
        return true;
    });
}
