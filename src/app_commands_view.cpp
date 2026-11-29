// 视图族命令：搜索框聚焦 / 选择族 / 排序分组 / 视图属性与缩放。
//
// 【为什么与 app_commands_files.cpp 分开】那里是"文件操作"（选中集为入参），
// 这里是"视图呈现"（改选择状态 / 排序分组 / 图标尺寸）。作用域不同，
// 混在一起时读者要翻到文件中间才发现另一套语义 —— AGENTS.md §3。
#include "app.h"
#include "app_commands.h"
#include "transfer_undo.h"
#include "menu.h"           // 选择详细信息列的勾选菜单
#include "prompt.h"         // PromptText —— 批量改名/按模式选择的交互式输入
#include "search_url.h"     // searchurl::Trim —— 与导航栏搜索框共用同一套规范化
#include "search_scope.h"  // searchscope::RangeId —— 结果里回报用的范围档位 id
#include "shell_columns.h"  // IColumnManager 的唯一封装
#include "shell_ops.h"
#include "view_modes.h"     // 图标尺寸步进与边界
#include "file_tools.h"
#include "file_attr.h"
#include "file_rename_plan.h"   // filetools::PlanBatchRename —— 批量改名计划（纯函数）
#include "text_file.h"

namespace {

// 选目标文件夹（复制到/移动到）。用 IFileOpenDialog 的 FOS_PICKFOLDERS，
// 与系统一致（支持新建文件夹、地址栏、网络位置），比 SHBrowseForFolder 稳。
bool PickFolder(HWND owner, const std::wstring& start, std::wstring* out) {
    if (!out) return false;
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IFileOpenDialog, reinterpret_cast<void**>(&dlg))) ||
        !dlg)
        return false;
    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts)))
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(L"选择目标文件夹");
    if (!start.empty()) {
        ComPtr<IShellItem> si;
        if (SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_IShellItem,
                                                   reinterpret_cast<void**>(&si))) &&
            si)
            dlg->SetFolder(si.get());
    }
    if (FAILED(dlg->Show(owner))) return false;
    ComPtr<IShellItem> pick;
    if (FAILED(dlg->GetResult(&pick)) || !pick) return false;
    PWSTR p = nullptr;
    if (FAILED(pick->GetDisplayName(SIGDN_FILESYSPATH, &p)) || !p) return false;
    *out = p;
    CoTaskMemFree(p);
    return true;
}
}  // namespace

void App::RegisterViewCommands() {
    auto reg = cmd_reg::Register;
    auto regR = cmd_reg::RegisterWithResult;

    // 聚焦搜索框（Ctrl+F）。搜索框此前不存在，所以这条命令无处可去 ——
    // 现在它把光标带到导航栏右侧的搜索框里（而不是"假装做了点什么"）。
    reg(CmdId::FocusSearch, [this](const Args&) {
        navBar_.FocusSearch();
        return true;
    });

    // ---- 选择族（Ctrl+I 反选 / 只选文件 / 只选文件夹 / 按模式选）----
    //
    // 这四条此前 implemented=false，而 keymap.json 里都已经绑了键 ——
    // 按下去既不触发也不报错（InputRouter 对未实现命令直接 continue）。
    // 用户已经按了很多次"没反应"，却没有任何线索说明是键位错了还是功能没做。
    //
    // 语义统一交给 shellops::SelectWhere / SelectByPattern（枚举与选中各只有一份），
    // 这里只表达"选什么"。选中后都要 RefreshStats：状态栏的"已选 N"必须立刻准。
    reg(CmdId::SelectInvert, [this](const Args&) {
        return WithView([this](IShellView* v) {
            // 反选 = 当前未选中的全都选上。判据用 SelectedPaths 的集合，
            // 而不是"再点一次 SVSI_SELECT"（那样等于全选，用户会觉得命令没区别）。
            const std::vector<std::wstring> cur = shellops::SelectedPaths(v);
            int n = shellops::SelectWhere(
                v,
                [&](const shellops::DirEntry& e) {
                    if (e.path.empty()) return false;
                    for (const auto& p : cur)
                        if (str::IEquals(p, e.path)) return false;   // 已选中 -> 反掉
                    return true;
                },
                shellops::SelectMode::Replace);
            // 一项都没选上不是错误：目录里全都被选中时"反选"的结果就是空。
            // 但要让用户看到状态变化（状态栏已选数归零），所以照样刷。
            MarkStatsDirty(); RefreshStats();
            (void)n;
            return true;
        }, L"反向选择");
    });
    reg(CmdId::SelectFiles, [this](const Args&) {
        return WithView([this](IShellView* v) {
            const int n = shellops::SelectWhere(v, [](const shellops::DirEntry& e) {
                return !e.isFolder && !e.path.empty();
            });
            MarkStatsDirty(); RefreshStats();
            // 一个文件都没有时必须如实失败（"只选文件"在全是目录的目录里做不到）。
            return n > 0;
        }, L"只选文件");
    });
    reg(CmdId::SelectFolders, [this](const Args&) {
        return WithView([this](IShellView* v) {
            const int n = shellops::SelectWhere(v, [](const shellops::DirEntry& e) {
                return e.isFolder && !e.path.empty();
            });
            MarkStatsDirty(); RefreshStats();
            return n > 0;
        }, L"只选文件夹");
    });
    reg(CmdId::SelectByPattern, [this](const Args& args) {
        // 参数优先（命令面板/AI 可以点名模式）；没给才弹输入框。
        std::wstring pattern = args.Str(L"pattern");
        if (pattern.empty()) {
            // 交互式入口：给一个提示性初值，用户直接改。
            // 这是"人的路径"—— 与 Ctrl+Shift+K 一致（R20：同一条命令两种调用方式）。
            pattern = L"*.txt";
            if (!PromptText(hwnd_, theme_, L"按模式选择", L"匹配模式（分号分隔多个）", pattern,
                            &pattern))
                return false;
            if (str::Trim(pattern).empty()) return false;
        }
        shellops::PatternOptions opt;
        opt.matchFolders = args.Bool(L"folders", false);
        opt.caseSensitive = args.Bool(L"caseSensitive", false);
        return WithView([this, &pattern, &opt](IShellView* v) {
            const int n = shellops::SelectByPattern(v, pattern, opt);
            MarkStatsDirty(); RefreshStats();
            return n > 0;   // 没匹配到要如实报 false，不能假装成功
        }, L"按模式选择");
    });
    reg(CmdId::SelectByType, [this](const Args&) {
        // 按类型 = "和第一个选中项同扩展名的都选上"（Total Commander 的 Num+ 口径）。
        // 不取"所有选中项类型的并集"：那样选了两三种之后点一次就等于全选，
        // 命令会退化成"全选"，用户第二次就会觉得它坏了。
        return WithView([this](IShellView* v) {
            const std::vector<std::wstring> cur = shellops::SelectedPaths(v);
            if (cur.empty()) {
                MessageBoxW(hwnd_, L"先选中一个文件作为样板（按它的扩展名选同类）。",
                            id::kBrandShort, MB_ICONINFORMATION);
                return false;
            }
            const std::wstring& sample = cur.front();
            const size_t slash = sample.find_last_of(L"\\/");
            const std::wstring base =
                slash == std::wstring::npos ? sample : sample.substr(slash + 1);
            const size_t dot = base.rfind(L'.');
            if (dot == std::wstring::npos || dot == 0) {
                MessageBoxW(hwnd_,
                            (L"“" + base + L"”没有扩展名，无法按类型选择。").c_str(),
                            id::kBrandShort, MB_ICONINFORMATION);
                return false;
            }
            const std::wstring ext = str::Lower(base.substr(dot));

            const int n = shellops::SelectWhere(v, [&ext](const shellops::DirEntry& e) {
                if (e.isFolder || e.name.empty()) return false;
                const size_t d = e.name.rfind(L'.');
                if (d == std::wstring::npos || d == 0) return false;
                return str::Lower(e.name.substr(d)) == ext;
            });
            MarkStatsDirty(); RefreshStats();
            return n > 0;   // 只有样板本身时也算成功（它已经在选中里）
        }, L"按类型选择");
    });
    reg(CmdId::CmdNewFolder, [this](const Args&) {        return WithView([this](IShellView* v) {
            bool ok = shellops::NewFolder(v, hwnd_);
            if (ok) RefreshActive();
            return ok;
        }, L"新建文件夹");
    });
    reg(CmdId::CmdNewTextFile, [this](const Args&) {
        return WithView([this](IShellView* v) {
            std::wstring created;
            bool ok = shellops::NewTextFile(v, hwnd_, &created);
            if (ok) RefreshActive();
            return ok;
        }, L"新建文本文件");
    });
    reg(CmdId::CmdOpenWith, [this](const Args&) {
        auto paths = SelectedOrFolder();
        if (paths.empty()) return false;
        std::wstring args = L"shell32.dll,OpenAs_RunDLL \"" + paths.front() + L"\"";
        ShellExecuteW(hwnd_, L"open", L"rundll32.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
        return true;
    });
    // 复制到 / 移动到：选中项 + 目标文件夹（IFileOperation，撤销/冲突交给系统）
    auto transferTo = [this](bool move) {
        IShellView* view = ActiveView();
        if (!view) return false;
        std::wstring target;
        if (!PickFolder(hwnd_, ActivePath(), &target)) {
            view->Release();
            return false;
        }
        // 撤销记录要在**搬走之前**取源路径（搬完之后原路径已不存在）。
        const std::vector<std::wstring> sel = shellops::SelectedPaths(view);
        // 落点预探同样在转移之前（冲突与否的口径见 transfer_undo.h）。
        const std::vector<bool> preExisted = transferundo::PrecheckDest(sel, target);
        const bool ok = shellops::TransferToFolder(view, hwnd_, target, move);
        if (ok) {
            std::vector<fileundo::Item> items =
                transferundo::BuildItems(sel, target, preExisted);
            if (!items.empty())
                NoteFileOp(move ? fileundo::Op::Move : fileundo::Op::Copy, std::move(items),
                           move ? L"移动到" : L"复制到");
        }
        view->Release();
        if (ok) RefreshActive();
        return ok;
    };
    reg(CmdId::CopyToFolder, [transferTo](const Args&) { return transferTo(false); });
    reg(CmdId::MoveToFolder, [transferTo](const Args&) { return transferTo(true); });
    reg(CmdId::CmdOpenInNewTab, [this](const Args&) {
        auto paths = SelectedOrFolder();
        if (paths.empty()) return false;
        NewTab(paths.front(), NewTabIndex());
        return true;
    });
    reg(CmdId::CmdOpenInNewWindow, [this](const Args&) {
        auto paths = SelectedOrFolder();
        if (!paths.empty()) OpenPathInNewWindow(paths.front());
        return true;
    });
    reg(CmdId::FileFocusTop, [this](const Args&) {
        return WithView([](IShellView* v) { return shellops::SelectIndex(v, 0); }, L"定位首项");
    });
    reg(CmdId::FileFocusBottom, [this](const Args&) {
        return WithView([](IShellView* v) {
            ViewStats st;
            if (CollectViewStats(v, &st) && st.total > 0)
                return shellops::SelectIndex(v, static_cast<int>(st.total) - 1);
            return false;
        }, L"定位末项");
    });

    // ---------------- 视图 ----------------
    reg(CmdId::ViewMode, [this](const Args& args) {
        return ApplyViewMode(args.Int(L"preset", viewMode_));
    });
    reg(CmdId::ViewNext, [this](const Args&) {
        return ApplyViewMode((viewMode_ + 1) % static_cast<int>(ViewModeCount()));
    });
    reg(CmdId::ViewPrev, [this](const Args&) {
        int n = static_cast<int>(ViewModeCount());
        return ApplyViewMode((viewMode_ - 1 + n) % n);
    });
    reg(CmdId::ViewSort, [this](const Args& args) {
        int mode = args.Int(L"by");
        // 交互语义：对同一列再点一次就反向（由 SetSort 的 ascending=-1 表达）。
        const bool ok = WithView([mode](IShellView* v) { return shellops::SetSort(v, mode); },
                                 L"排序");
        if (!ok) return false;

        // 执行后从视图读回**真实**方向再落盘：交互时方向是 SetSort 内部推导的，
        // 这里不读回来就永远记不到降序。
        Settings& s = Config::Get().mutableSettings();
        bool changed = false;
        if (s.sortMode != mode) {
            s.sortMode = mode;
            changed = true;
        }
        if (IShellView* v = ActiveView()) {
            // D9：GetSort 只认 0..3 四列，用户此前若用 view.sort.bykey 设了任意
            // 属性列，它会返回 false → 方向落盘被跳过，配置与视图越来越偏。
            // GetSortKey 对任意列都成立，方向读写必须走它。
            PROPERTYKEY got{};
            bool gotAsc = true;
            if (shellops::GetSortKey(v, &got, &gotAsc)) {
                if (s.sortAscending != gotAsc) {
                    s.sortAscending = gotAsc;
                    changed = true;
                }
            }
            v->Release();
        }
        if (changed) Config::Get().Save();
        return true;
    });
    reg(CmdId::ViewGroup, [this](const Args& args) {
        int mode = args.Int(L"by");
        // 先执行、成功后再落盘：反过来写会在 SetGroup 失败时留下
        // "配置说已分组、实际没分组"的分歧，下次启动又按错的状态恢复。
        if (!WithView([mode](IShellView* v) { return shellops::SetGroup(v, mode); }, L"分组"))
            return false;
        Settings& s = Config::Get().mutableSettings();
        if (s.groupBy != mode) {
            s.groupBy = mode;
            Config::Get().Save();
        }
        return true;
    });
    reg(CmdId::ToggleHidden, [this](const Args&) {
        return WithView([this](IShellView* v) {
            bool ok = shellops::ToggleHidden(v, 0, hwnd_);
            MarkStatsDirty(); RefreshStats();
            // SHELLSTATE 变化目录监听看不见，自绘层不主动拉就停在旧口径（N1）。
            RefreshActiveCustomList();
            return ok;
        }, L"隐藏文件");
    });
    reg(CmdId::ToggleSystemFiles, [this](const Args&) {
        return WithView([this](IShellView* v) {
            bool ok = shellops::ToggleHidden(v, 1, hwnd_);
            MarkStatsDirty(); RefreshStats();
            RefreshActiveCustomList();
            return ok;
        }, L"系统文件");
    });
    reg(CmdId::ToggleExtensions, [this](const Args&) {
        return WithView([this](IShellView* v) {
            bool ok = shellops::ToggleHidden(v, 2, hwnd_);
            MarkStatsDirty(); RefreshStats();
            // 扩展名开关还要吃 ftype 缓存的键分代（键带 showExtensions），重枚举即生效。
            RefreshActiveCustomList();
            return ok;
        }, L"扩展名");
    });
    reg(CmdId::CycleHiddenSeg, [this](const Args&) {
        return WithView([this](IShellView* v) {
            shellops::CycleHiddenState(v, hwnd_);
            MarkStatsDirty(); RefreshStats();
            RefreshActiveCustomList();
            return true;
        }, L"隐藏状态三态");
    });
    reg(CmdId::TogglePreviewPane, [this](const Args&) {
        ShellView* host = ActiveShellViewHost();
        if (!host) return false;
        host->TogglePreviewPane();
        MarkStatsDirty(); RefreshStats();
        return true;
    });
    reg(CmdId::ToggleNavPane, [this](const Args&) {
        // 导航树现在整个窗口只有一棵（App 的 navPane_），不属于任何窗格 ——
        // 所以这里切的是全局开关，不是"活动窗格"的树（旧版那套已拆除）。
        if (!navPane_.ok()) {
            CommandBus::Get().NoteFailure(L"导航窗格不可用", FailKind::NotSupported);
            return false;
        }
        Settings& s = Config::Get().mutableSettings();
        s.showNavPane = !s.showNavPane;
        Config::Get().Save();
        ApplyNavPane();
        ApplyPaneChrome();
        MarkStatsDirty(); RefreshStats();
        return true;
    });
    reg(CmdId::NavTreeExpandAll, [this](const Args&) {
        if (!navPane_.ok() || !navPane_.visible()) {
            CommandBus::Get().NoteFailure(L"导航窗格当前不可见", FailKind::NotSupported);
            return false;
        }
        const bool ok = navPane_.ExpandAll();
        if (!ok)
            CommandBus::Get().NoteFailure(L"没找到可展开的导航树（树可能还没物化）",
                                         FailKind::NotSupported);
        return ok;
    });

    // 详细信息列：list 给机器稳定 id，set 真正落列布局，choose 是人用入口。
    regR(CmdId::ViewColumnsList, [this](const Args&, json::Value* result) {
        if (!result || RejectIfShellColumnsCovered()) return false;
        return WithView([result](IShellView* v) {
            std::vector<shellcolumns::ColumnDesc> cols;
            if (!shellcolumns::List(v, &cols)) {
                CommandBus::Get().NoteFailure(L"当前视图不支持详情列管理（需详细信息视图）",
                                         FailKind::NotSupported);
                return false;
            }
            json::Value arr = json::Value::MakeArray();
            for (const auto& c : cols) {
                json::Value row = json::Value::MakeObject();
                row.Set(L"id", json::Value::MakeStr(c.id));
                row.Set(L"name", json::Value::MakeStr(c.name));
                row.Set(L"visible", json::Value::MakeBool(c.visible));
                row.Set(L"canHide", json::Value::MakeBool(c.canHide));
                row.Set(L"width", json::Value::MakeInt(static_cast<int>(c.width)));
                arr.arr.push_back(std::move(row));
            }
            result->Set(L"columns", std::move(arr));
            return true;
        }, L"列出详情列");
    });
    reg(CmdId::ViewColumnsSet, [this](const Args& args) {
        if (RejectIfShellColumnsCovered()) return false;
        const std::vector<std::wstring> visible = args.StrArray(L"visible");
        return WithView([visible](IShellView* v) {
            if (!shellcolumns::SetVisible(v, visible)) {
                CommandBus::Get().NoteFailure(L"详情列设置失败：列 id 不存在或没有可见列");
                return false;
            }
            return true;
        }, L"设置详情列");
    });
    reg(CmdId::ViewColumnsChoose, [this](const Args&) {
        return ShowColumnMenu(navBar_.SettingsAnchor());
    });
    // P3-4：按任意属性排序/分组。key 用 shell_columns 的 {GUID}:pid（与
    // view.columns.list / view.props.list 输出的 id 完全同格式，可直接抄）。
    // 解析失败按 bad_args 分类 —— 机器侧拿到的是能改参数的码，不是一句中文。
    regR(CmdId::ViewSortByKey, [this](const Args& args, json::Value* result) {
        PROPERTYKEY key{};
        if (!shellcolumns::ColumnIdFromString(args.Str(L"key"), &key)) {
            CommandBus::Get().NoteFailure(L"属性键格式非法，应为 {GUID}:pid（见 view.props.list）",
                                          FailKind::PreconditionUnmet);
            return false;
        }
        int ascending = -1;
        if (args.Has(L"ascending")) ascending = args.Bool(L"ascending", true) ? 1 : 0;
        ShellView* host = ActiveShellViewHost();
        if (!host || !result) return false;
        IShellView* v = host->CurrentView();
        if (!v) return false;
        const bool ok = SUCCEEDED(shellops::SetSortByKey(v, key, ascending));
        if (ok) {
            // 回读真实生效值（ascending 省略时方向由 shell 推导，不能复述入参）。
            PROPERTYKEY got{};
            bool gotAsc = false;
            if (shellops::GetSortKey(v, &got, &gotAsc)) {
                result->Set(L"key", json::Value::MakeStr(shellcolumns::ColumnIdToString(got)));
                result->Set(L"ascending", json::Value::MakeBool(gotAsc));
            }
        }
        v->Release();
        return ok;
    });
    regR(CmdId::ViewGroupByKey, [this](const Args& args, json::Value* result) {
        PROPERTYKEY key{};
        if (!shellcolumns::ColumnIdFromString(args.Str(L"key"), &key)) {
            CommandBus::Get().NoteFailure(L"属性键格式非法，应为 {GUID}:pid（见 view.props.list）",
                                          FailKind::PreconditionUnmet);
            return false;
        }
        ShellView* host = ActiveShellViewHost();
        if (!host || !result) return false;
        IShellView* v = host->CurrentView();
        if (!v) return false;
        const bool ok = SUCCEEDED(shellops::SetGroupByKey(v, key));
        if (ok) {
            PROPERTYKEY got{};
            if (shellops::GetGroupKey(v, &got))
                result->Set(L"key", json::Value::MakeStr(shellcolumns::ColumnIdToString(got)));
        }
        v->Release();
        return ok;
    });
    regR(CmdId::ViewPropsList, [](const Args&, json::Value* result) {
        if (!result) return false;
        json::Value arr = json::Value::MakeArray();
        for (const auto& p : shellcolumns::KnownProperties()) {
            json::Value row = json::Value::MakeObject();
            row.Set(L"id", json::Value::MakeStr(p.id));
            row.Set(L"title", json::Value::MakeStr(p.title));
            arr.arr.push_back(std::move(row));
        }
        result->Set(L"properties", std::move(arr));
        return true;
    });
    reg(CmdId::ViewZoom, [this](const Args& args) {
        const int steps = args.Int(L"delta");
        if (!steps) return false;
        ShellView* host = ActiveShellViewHost();
        if (!host) return false;
        int fvm = 0, icon = 0;
        if (!host->GetViewMode(&fvm, &icon)) {
            CommandBus::Get().NoteFailure(L"读不到当前视图模式，无法缩放图标");
            return false;
        }
        host->SetViewMode(fvm, viewmode::ZoomIconPx(icon, steps));
        SyncZoomSlider();
        return true;
    });
    reg(CmdId::ViewZoomSet, [this](const Args& args) {
        const int px = args.Int(L"iconPx", 0);
        if (px < viewmode::kMinIconPx || px > viewmode::kMaxIconPx) {
            CommandBus::Get().NoteFailure(L"图标大小必须在 16..256 像素之间");
            return false;
        }
        ShellView* host = ActiveShellViewHost();
        if (!host) return false;
        int fvm = 0, icon = 0;
        if (!host->GetViewMode(&fvm, &icon)) {
            CommandBus::Get().NoteFailure(L"读不到当前视图模式，无法设置图标大小");
            return false;
        }
        host->SetViewMode(fvm, px);
        SyncZoomSlider();
        return true;
    });
    reg(CmdId::ViewZoomChoose, [this](const Args&) {
        ShowZoomMenu(navBar_.SettingsAnchor());
        return true;
    });
}
