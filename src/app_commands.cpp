// 命令注册入口 + 通用动作 + 菜单。
//
// 注册按域分片（N2）：各域的实现见对应的 app_commands_*.cpp。本文件只做调度。
#include "app.h"

#include "app_commands.h"
#include "transfer_undo.h"
#include "view_modes.h"
#include "clipboard.h"
#include "file_undo.h"
#include "path_util.h"
#include "shell_ops.h"
#include "hotkey_manager.h"
#include "text_file.h"

#include "view_mode_apply.h"    // P0：按路径优先级解析视图档位（两处共用一份口径）
#include "custom_file_list.h"   // 自绘列表：视图档位要同步，否则 F1 切了没反应

#include <string>

namespace {

// 视图档位表在 view_modes.h（唯一来源）——它的下标是 view.mode 命令的 arg 契约，
// 不能在这里再写第二份。别名让本文件其余代码不必改动。
inline constexpr const viewmode::ViewMode* kViewModes = viewmode::kModes;
constexpr int kViewModeCount = viewmode::kCount;

std::wstring ExePath() {
    wchar_t buf[MAX_PATH * 2] = L"";
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(_countof(buf)));
    return std::wstring(buf, n);
}

}  // namespace

IShellView* App::ActiveView() {
    ShellView* host = ActiveShellViewHost();
    return host ? host->CurrentView() : nullptr;
}

bool App::CopyText(const std::wstring& text) {
    // 剪贴板写入唯一实现（clipboard.cpp）—— 以前这里和 BookmarkBar 各写一遍。
    // 失败必须回传：调用方（命令 handler）要据此报 ok=false，
    // 否则"剪贴板被占用、其实没复制"会被记成成功（审计与 AI 都会被误导）。
    if (!SetClipboardText(hwnd_, text)) {
        LogDbg(L"[clip] 写入失败（剪贴板被占用？）");
        CommandBus::Get().NoteFailure(L"剪贴板写入失败（可能被其他程序占用）",
                                      FailKind::LockConflict);
        return false;
    }
    return true;
}

void App::ShowPathProperties(const std::wstring& path) {
    if (path.empty()) return;
    // 走 shell 的"属性"动词：目录/文件/命名空间统一处理，自己不要去拼
    // SHObjectProperties 的参数形式（文件系统与虚拟项的参数不同）。
    // SEE_MASK_INVOKEIDLIST 让动词由 shell 解析 —— 与右键菜单里的"属性"完全同一份实现。
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.hwnd = hwnd_;
    sei.lpVerb = L"properties";
    sei.lpFile = path.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei))
        LogDbg(L"[props] 属性框打开失败：%s err=%lu", path.c_str(), GetLastError());
}

std::vector<std::wstring> App::SelectedOrFolder() {
    std::vector<std::wstring> out;
    IShellView* view = ActiveView();
    if (!view) return out;
    out = SelectedPaths(view, 256);
    if (out.empty()) {
        std::wstring folder = ViewFolderPath(view);
        if (!folder.empty()) out.push_back(folder);
    }
    view->Release();
    return out;
}

void App::OpenPathInNewWindow(const std::wstring& path) {
    if (path.empty()) return;
    // 必须带 --new-window：新进程默认会"转发给已有窗口并激活"，不开新窗口。
    // 这条命令的语义就是"再开一个窗口"，所以显式要求新实例（共享同一份用户数据）。
    const std::wstring args = std::wstring(id::kNewWindowArg) + L" \"" + path + L"\"";
    ShellExecuteW(hwnd_, L"open", ExePath().c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
}

bool App::ApplyViewMode(int index) {
    if (index < 0 || index >= static_cast<int>(kViewModeCount)) {
        CommandBus::Get().NoteFailure(L"视图档位越界");
        return false;
    }
    ShellView* host = ActiveShellViewHost();
    if (!host) {
        CommandBus::Get().NoteFailure(L"没有活动视图");
        return false;
    }
    host->SetViewMode(kViewModes[index].fvm, kViewModes[index].icon);
    viewMode_ = index;
    SyncZoomSlider();   // 换模式会换图标尺寸，滑块要跟着走
    // 自绘层是盖在 shell 上的兄弟窗口：只换 shell 的 FVM 会被它挡住，用户看到
    // "切了没反应"（F1）。**只推当前活动视图对应的那一个窗格** —— 命令作用域是
    // CurrentTab；广播到所有标签会让别的标签下一拍被各自的目录规则拉回，产生
    // "切档 → 120ms 后跳回"的闪烁，并顺手重置它们的滚动位置。
    Tab* t = nullptr;
    int paneIdx = 0;
    if (FindPane(host, &t, &paneIdx)) {
        Pane* p = PaneAt(t, paneIdx);
        if (p && p->customView) p->customView->SetViewMode(index);
    }
    // 【2026-11-28 二次定案：默认跟随系统，手动点档位 = 记住当前目录】
    // 出厂 viewFollowSystem=true 时已经没有"全局默认档自动套用"这回事 —— 系统
    // 默认可以是任何档位（由文件夹模板 / ShellBag 决定）。所以原先"点中的档位
    // 等于基线就删规则"的优化现在会把用户刚点的设置直接抹掉，必须去掉：
    // 任何手动点档都写入①覆盖表（作用于该目录及子目录）。
    // 回到系统默认的入口是「清除此目录的视图记忆」(view.mode.forget)。
    // 搜索视图不参与记忆（策略豁免），只做本次生效。
    Settings& s = Config::Get().mutableSettings();
    const std::wstring& path = host->path();
    if (path.empty() || searchurl::IsSearchTitle(path)) return true;   // 已生效，但不记忆
    viewmodeapply::SetDirRule(&s, path, index);
    Config::Get().Save();
    return true;
}

// 把配置里的视图偏好（模式/排序/分组/窗格）套到某个标签上。
// 放在本文件是因为 kViewModes 与 shellops 只在这里同时可见；
// app_tabs.cpp 的 NewTab 只负责调用。
void App::ApplyPersistedViewState(ShellView* view) {
    if (!view) return;
    const Settings& s = Config::Get().s();
    // -1 = 本次不套用：搜索视图 / 未手动设置而跟随系统默认。
    const int mode = viewmodeapply::ResolveForPath(view->path(), s);
    int resolved = mode;  // 本次真正落定的档位；-1 表示两路都没定下来
    if (mode >= 0) {
        view->SetViewMode(kViewModes[mode].fvm, kViewModes[mode].icon);
        viewMode_ = mode;
    } else {
        // 不重套档位，但活状态必须跟上视图的真实档位 —— 否则视图菜单打勾、
        // 状态栏、缩放滑块都停在旧值（例如上一次导航留下的"详细信息"）。
        int fvm = 0, icon = 0;
        if (view->GetViewMode(&fvm, &icon)) {
            const int idx = viewmode::ModeIndexFor(fvm, icon);
            if (idx >= 0) {
                viewMode_ = idx;
                resolved = idx;
            }
        }
    }
    // 自绘层有自己的 viewMode_，不吃 shell 的 SetViewMode。这里不推，它就一直
    // 停在上一档 —— "跟随系统默认"分支尤其明显（shell 已是详细信息，自绘层
    // 还画着大图标）。建视图早期 customView 还不存在，FindPane 取不到就跳过，
    // 之后的定时收敛会补上。
    if (resolved >= 0) {
        Tab* t = nullptr;
        int paneIdx = 0;
        if (FindPane(view, &t, &paneIdx)) {
            Pane* pn = PaneAt(t, paneIdx);
            if (pn && pn->customView) pn->customView->SetViewMode(resolved);
        }
    }
    // 排序/分组与档位无关：不能因为"跟随系统默认"就连带跳过。

    if (IShellView* sv = view->CurrentView()) {
        // 显式传方向：启动恢复不能走"再点一次反向"的交互语义，否则降序会被翻回升序。
        shellops::SetSort(sv, s.sortMode, s.sortAscending ? 1 : 0);
        // 分组必须无条件应用：groupBy == 0 表示"取消分组"，
        // 只在 >0 时调用会让上次的分组状态残留到本次启动。
        shellops::SetGroup(sv, s.groupBy);
        sv->Release();
    }
    // 窗格状态不在这里设：ShellView::Create() 已在 InitBrowser() 之前按配置初始化，
    // 这里再调一次只是重复赋值 + 多排一个校正定时器。
}

bool App::WithView(const std::function<bool(IShellView*)>& fn, const wchar_t* what) {
    IShellView* view = ActiveView();
    if (!view) return false;
    const bool ok = fn(view);
    view->Release();
    if (!ok) {
        LogDbg(L"[cmd] %s 失败", what);
        MessageBeep(MB_ICONWARNING);
    }
    return ok;
}

bool App::TransferTargets(const Args& args, bool move) {
    // 路径归一化（正斜杠→反斜杠、折叠连续分隔符）：shell 的解析 API 只认反斜杠，
    // 不归一化会得到 E_INVALIDARG，而报错完全指不出真正原因。
    std::vector<std::wstring> targets;
    targets.reserve(args.StrArray(L"targets").size());
    for (const auto& p : args.StrArray(L"targets")) targets.push_back(pathutil::ToShellPath(p));
    const std::wstring to = pathutil::ToShellPath(args.Str(L"to"));
    if (targets.empty() || to.empty()) return false;

    return TransferSelTo(targets, to, move);
}

// 对侧即目标（fs.copy.pane / fs.move.pane 的共用体）：源=活动窗格选中项，
// 目标=另一窗格当前目录。与 TransferTargets 汇合在 TransferSelTo ——
// "选中→转移→撤销记录→刷新"只有这一份（P0-2 的根本要求：不复制第三份链路）。
bool App::TransferToOtherPane(bool move) {
    IShellView* view = ActiveView();
    if (!view) return false;
    // 选中集要在转移**之前**取：搬走之后原路径已不存在（与 transferTo 同一顺序）。
    const std::vector<std::wstring> sel = shellops::SelectedPaths(view);
    view->Release();
    if (sel.empty()) {
        CommandBus::Get().NoteFailure(L"活动窗格没有选中项");
        return false;
    }

    // 目标 = 另一窗格当前目录。单栏时先开双栏（与 fs.open.pane 同语义）：
    // "对侧即目标"的前置就是对侧存在，一按就出现对侧并转移过去。
    Tab* t = Active();
    if (!t) return false;
    if (!Config::Get().s().dualPane) SetDualPane(true);
    t = Active();   // SetDualPane 可能改标签/状态，重取
    if (!t) return false;
    const int other = t->activePane == 0 ? 1 : 0;
    Pane* p = PaneAt(t, other);
    if (!p) return false;
    // 第二窗格可能还没有视图（按需创建）：路径兜底逻辑与 EnsurePaneView 相同 ——
    // 没路径就继承主窗格/主页。这里不建视图：转移目标是目录路径，与视图无关；
    // 转移完成后用户切过去自然能看到（EnsurePaneView 在那时补建）。
    std::wstring to = p->path();
    if (to.empty()) {
        Pane* main = PaneAt(t, 0);
        to = main && !main->path().empty() ? main->path() : HomePath();
    }
    return TransferSelTo(sel, to, move);
}

// 「选中 → 转移 → 撤销记录 → 刷新」的唯一链路。
// 调用方：TransferTargets（fs.copy/fs.move，显式点名目标）与
// TransferToOtherPane（fs.copy.pane/fs.move.pane，目标=对侧）。目标来源不同，
// 其余步骤必须完全一致 —— 否则又是"人机两条路径两套行为"（P0-11 同源问题的翻版）。
bool App::TransferSelTo(const std::vector<std::wstring>& targets, const std::wstring& to,
                        bool move) {
    if (targets.empty() || to.empty()) return false;

    return WithView([&](IShellView* v) {
        // 与 FsDelete 同样的一次性做法：全部选中 -> 一次转移。
        // 循环里"选一个转一个"会产生 N 次 IFileOperation 与 N 次刷新，
        // 而且中途失败时用户看到的是一半已移动、一半没动。
        const int hit = shellops::SelectByPaths(v, targets);
        if (hit == 0) {
            // fs.* 的语义边界：只操作**当前视图里**的项（不靠路径凭空动视图外的目录）。
            // 目标不在视图里时过去只说"命令执行失败" —— 与"权限不足/被占用"混在一起，
            // 调用方没法判断该换个目录还是该换条路径（2026-11-21 实测：把 sub\a.txt
            // 移回父目录，因为 sub 不在视图里而失败）。
            CommandBus::Get().NoteFailure(L"目标不在当前视图：" + targets.front());
            return false;
        }
        // 落点预探必须在**转移之前**：转移后才探到的"已存在"分不清是
        // "我们刚产生的副本"还是"用户原本就有的同名文件"（见 transfer_undo.h）。
        const std::vector<bool> preExisted = transferundo::PrecheckDest(targets, to);
        const bool ok = shellops::TransferToFolder(v, hwnd_, to, move);
        RefreshActive();
        if (hit < static_cast<int>(targets.size()))
            LogDbg(L"[cmd] %ls 只命中 %d/%zu 个目标", move ? L"FsMoveTo" : L"FsCopyTo", hit,
                   targets.size());
        // 撤销记录：源路径 → 真实落点。
        //
        // **源用入参 targets，不用转移之后的 SelectedPaths**：移动把源项搬走之后，
        // 视图里已经没有它们了，事后读选中集拿到的是空/别的项 —— 那会让"撤销移动"
        // 整条记录成空。
        //
        // 冲突（目标目录原本就有同名文件）由 transfer_undo 过滤掉：那种情况下
        // shell 按 FOF_RENAMEONCOLLISION 改了名，真实落点不可知；照旧记一条
        // 指向用户原有文件的记录，撤销时就会删错文件。
        if (ok) {
            std::vector<fileundo::Item> items =
                transferundo::BuildItems(targets, to, preExisted);
            if (!items.empty())
                NoteFileOp(move ? fileundo::Op::Move : fileundo::Op::Copy, std::move(items),
                           move ? L"移动到" : L"复制到");
        }
        return ok;
    }, move ? L"移动到" : L"复制到");
}

int App::ViewModeCount() { return static_cast<int>(kViewModeCount); }

void App::RegisterCommands() {
    RegisterTabCommands();
    RegisterGoCommands();
    RegisterFileCommands();
    RegisterViewPaneCommands();
    RegisterScanCommands();
    RegisterCompareCommands();
    RegisterJobCommands();
    RegisterMiscCommands();
    RegisterConfigCommands();
    RegisterContextCommands();
    RegisterFocusCommands();
    RegisterUndoCommands();
    RegisterExternalCommands();
    RegisterBookmarkIoCommands();
    RegisterWindowCommands();
    RegisterDevCommands();
    RegisterArchiveCommands();
    RegisterSearchCommands();
    RegisterAiPanelCommands();
}
