// 文件操作 / 视图 两组命令。
//
// 共同点：都要"拿当前 IShellView 干活再判成败"，统一走 App::WithView（失败记账 + 响铃）。
#include "app.h"

#include "app_commands.h"
#include "custom_file_list.h"   // BeginRename —— 自绘层盖着时 shell 的改名框看不见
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

// 目录清单里的名字集合（用于交互式改名后做差集）。
std::vector<std::wstring> NamesOf(const shellops::DirListing& listing) {
    std::vector<std::wstring> names;
    names.reserve(listing.entries.size());
    for (const auto& e : listing.entries)
        if (!e.name.empty()) names.push_back(e.name);
    return names;
}

// 集合差集：after 里多出来的 = added，before 里多出来的 = removed。
void DiffNames(const std::vector<std::wstring>& before, const std::vector<std::wstring>& after,
               std::vector<std::wstring>* added, std::vector<std::wstring>* removed) {
    if (added) added->clear();
    if (removed) removed->clear();
    for (const auto& n : after) {
        if (std::find(before.begin(), before.end(), n) == before.end() && added)
            added->push_back(n);
    }
    for (const auto& n : before) {
        if (std::find(after.begin(), after.end(), n) == after.end() && removed)
            removed->push_back(n);
    }
}


}  // namespace


void App::RegisterFileCommands() {
    auto reg = cmd_reg::Register;
    // 产出结构化结果的命令用 regR（检查脚本按 `regR(CmdId::` 字面扫描"谁注册了谁"，
    // 所以不能写 cmd_reg::RegisterWithResult，也不能靠循环传 id）。
    auto regR = cmd_reg::RegisterWithResult;

    // ---------------- 文件操作 ----------------
    // 返回 fn 的真实成败：以前 `fn(view); return true;` 让删除/粘贴/新建/重命名
    // 的失败完全静默（审计日志还记 ok=1，排查时反而误导）。失败时统一在这里
    // 记日志 + 响一声，命令返回 false 让 Audit 记 ok=0。
    reg(CmdId::CmdCopy, [this](const Args&) {
        return WithView([this](IShellView* v) {
            bool ok = shellops::CopySelection(v, false);
            if (ok) RefreshActive();
            return ok;
        }, L"复制");
    });
    reg(CmdId::CmdCut, [this](const Args&) {
        return WithView([this](IShellView* v) {
            bool ok = shellops::CopySelection(v, true);
            if (ok) RefreshActive();
            return ok;
        }, L"剪切");
    });
    reg(CmdId::CmdPaste, [this](const Args&) {
        return WithView([this](IShellView* v) {
            bool ok = shellops::Paste(v, hwnd_);
            RefreshActive();
            return ok;
        }, L"粘贴");
    });
    reg(CmdId::CmdDelete, [this](const Args&) {
        return WithView([this](IShellView* v) {
            bool ok = shellops::DeleteSelection(v, hwnd_);
            RefreshActive();
            return ok;
        }, L"删除");
    });
    reg(CmdId::CmdDeletePermanent, [this](const Args&) {
        return WithView([this](IShellView* v) {
            // 不记 fileundo：这条命令刻意绕过回收站/撤销栈，
            // 记一条撤不回去的"撤销记录"只会骗人。
            bool ok = shellops::DeleteSelectionPermanently(v, hwnd_);
            RefreshActive();
            return ok;
        }, L"永久删除");
    });
    reg(CmdId::CmdRename, [this](const Args&) {
        // 自绘层盖着时，shell 的重命名编辑框建在 DefView 里 —— 而自绘层是
        // **HWND_TOP 兄弟窗口**，那个框就在它下面：看不见、点不到，用户只能盲打。
        // 所以先让自绘层接（它自己开编辑框、提交仍走 fs.rename）；
        // 它不接（未启用 / 多选 / 不是可枚举目录）时原样回落到 shell 动词。
        if (Pane* p = ActivePane(); p && p->customView) {
            // 已经在改：再按一次 F2 什么都不做。**不能**回落到 shell 动词 ——
            // 那会同时开出第二个（被自绘层盖住的）编辑框，用户以为按了没反应。
            if (p->customView->renaming()) return true;
            if (p->customView->BeginRename()) return true;
        }
        return WithView([this](IShellView* v) {
            // 撤销栈需要知道"旧名 → 新名"。
            // 交互式改名走 shell 的重命名框（InvokeSelectionVerb），新名字
            // 是人在框里敲的，**拿不到** —— 只能在前后各取一次目录清单做差集：
            //   多出来的名字 = 新名；消失的名字 = 旧名。
            // 差集不是 1:1（用户中途改了主意、或清单在改名期间变了）就不记 ——
            // 宁可少一条撤销记录，也不要记一条错的（错的记录撤回去会毁文件）。
            std::wstring oldPath;
            if (!shellops::SelectedSinglePath(v, &oldPath)) return false;
            std::vector<std::wstring> before;
            {
                shellops::DirListing listing;
                if (shellops::ListView(v, 0, &listing)) before = NamesOf(listing);
            }
            const bool ok = shellops::InvokeSelectionVerb(v, hwnd_, "rename");
            if (!ok) return false;
            std::vector<std::wstring> after;
            {
                shellops::DirListing listing;
                if (shellops::ListView(v, 0, &listing)) after = NamesOf(listing);
            }
            std::vector<std::wstring> added, removed;
            DiffNames(before, after, &added, &removed);
            if (added.size() == 1 && removed.size() == 1) {
                const std::wstring dir = ParentOf(oldPath);
                fileundo::Item item;
                item.beforePath = dir.empty() ? removed[0] : tf::Join(dir, removed[0]);
                item.afterPath = dir.empty() ? added[0] : tf::Join(dir, added[0]);
                item.beforeName = removed[0];
                NoteFileOp(fileundo::Op::Rename, {item}, L"重命名");
            } else {
                LogDbg(L"[undo] 交互式改名未能推出新旧名（差集 %zu/%zu），不记撤销记录",
                       added.size(), removed.size());
            }
            return true;
        }, L"重命名");
    });

    // ---- 批量重命名（Ctrl+Shift+R）----
    //
    // 刻意**不做**规则编辑器（查找替换 / 正则 / 大小写 / 日期 / 元数据）：那是
    // PowerRename 的领域，自建一套只能做一半，且解释成本比模式串高一个量级。
    // 这里只提供最小可解释集合：{name} {ext} {old} {n} {nn} {nnn}。
    //
    // 三条安全约束（都由 filetools::PlanBatchRename 保证，可单测）：
    //   1. 先算完整计划、全部校验通过才动手（重名/撞已有文件/非法字符/空名）；
    //   2. 人看到的是一份"旧 → 新"预览，确认后才落盘；
    //   3. 每个改名都走 shellops::RenameTo（FOF_ALLOWUNDO），所以 Ctrl+Z 能整体退回。
    regR(CmdId::BatchRename, [this](const Args& args, json::Value* result) {
        if (!result) return false;
        const bool human = IsHumanCall(args);

        std::wstring pattern = args.Str(L"pattern");
        if (pattern.empty() && human) {
            // 人的路径：弹框问模式。初值给一个最常见的"原名 + 序号"，直接回车也有用。
            pattern = L"{name}_{nn}";
            if (!PromptText(hwnd_, theme_, L"批量重命名",
                            L"模式：{name} 原名　{ext} 扩展名　{n}/{nn}/{nnn} 序号　{old} 原名全称",
                            pattern, &pattern))
                return false;
        }
        if (str::Trim(pattern).empty()) {
            if (human)
                MessageBoxW(hwnd_, L"模式为空。", id::kBrandShort, MB_ICONINFORMATION);
            return false;
        }

        return WithView([&](IShellView* v) -> bool {
            // 目标：参数点名优先，否则用当前选中项（人的路径）。
            std::vector<std::wstring> targets = args.StrArray(L"targets");
            if (targets.empty()) targets = shellops::SelectedPaths(v);
            if (targets.empty()) {
                CommandBus::Get().NoteFailure(L"没有目标：targets 为空，且当前没有选中项");
                if (human)
                    MessageBoxW(hwnd_, L"先选中要改名的项目。", id::kBrandShort,
                                MB_ICONINFORMATION);
                return false;
            }

            // 目录里现有的全部名字（用视图列表，和用户看到的完全一致）。
            // limit=0 表示不截断：冲突检测少看一个名字就可能覆盖一个真文件。
            shellops::DirListing listing;
            if (!shellops::ListView(v, 0, &listing)) return false;
            std::vector<std::wstring> existing;
            existing.reserve(listing.entries.size());
            for (const auto& e : listing.entries)
                if (!e.name.empty()) existing.push_back(e.name);

            // 只取名字：RenameTo 要的是"名字"，路径由它自己算父目录。
            std::vector<std::wstring> oldNames;
            oldNames.reserve(targets.size());
            for (const auto& t : targets) {
                const size_t slash = t.find_last_of(L"\\/");
                oldNames.push_back(slash == std::wstring::npos ? t : t.substr(slash + 1));
            }

            std::vector<filetools::RenamePair> plan;
            unsigned same = 0;
            std::wstring err;
            if (!filetools::PlanBatchRename(oldNames, existing, pattern, &plan, &same, &err)) {
                LogDbg(L"[cmd] file.rename.batch 计划失败：%s", err.c_str());
                CommandBus::Get().NoteFailure(err);   // 具体到"哪一条冲突/哪个字符非法"
                if (human)
                    MessageBoxW(hwnd_, (L"没有改名：\r\n" + err).c_str(), id::kBrandShort,
                                MB_ICONWARNING);
                return false;
            }

            if (human) {
                // 预览最多 20 行：确认框不是给人读完整清单的，是给人判断"方向对不对"。
                std::wstring preview;
                size_t shown = 0;
                for (const auto& p : plan) {
                    if (shown++ >= 20) {
                        preview += L"…（共 " + std::to_wstring(plan.size()) + L" 项）\r\n";
                        break;
                    }
                    preview += p.from + L"  →  " + p.to + L"\r\n";
                }
                const std::wstring msg = L"即将改名 " + std::to_wstring(plan.size()) + L" 项" +
                                         (same ? L"（" + std::to_wstring(same) + L" 项不变）" : L"") +
                                         L"：\r\n\r\n" + preview + L"\r\n改名可用 Ctrl+Z 撤销。";
                if (MessageBoxW(hwnd_, msg.c_str(), L"批量重命名",
                                MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
                    return false;
            }

            json::Value renamed = json::Value::MakeArray();
            json::Value failures = json::Value::MakeArray();
            std::wstring dir = ViewFolderPath(v);
            unsigned okCount = 0;
            // 撤销记录：一次批量 = 一条（不是每个文件一条）——
            // 人按一次 Ctrl+Z 期望退掉整批，而不是退一个文件。
            std::vector<fileundo::Item> undoItems;
            for (const auto& p : plan) {
                const std::wstring from = dir.empty() ? p.from : tf::Join(dir, p.from);
                std::wstring why;
                if (shellops::RenameTo(v, hwnd_, from, p.to, &why)) {
                    ++okCount;
                    fileundo::Item item;
                    item.beforePath = from;
                    item.afterPath = dir.empty() ? p.to : tf::Join(dir, p.to);
                    item.beforeName = p.from;
                    undoItems.push_back(std::move(item));
                    json::Value o = json::Value::MakeObject();
                    o.Set(L"from", json::Value::MakeStr(p.from));
                    o.Set(L"to", json::Value::MakeStr(p.to));
                    renamed.arr.push_back(std::move(o));
                } else {
                    // 失败项要带**原因**，不能只报文件名：
                    // "a.txt 失败"对使用者没用 —— 是被占用？权限不足？还是重名？
                    json::Value f = json::Value::MakeObject();
                    f.Set(L"from", json::Value::MakeStr(p.from));
                    f.Set(L"reason", json::Value::MakeStr(why.empty() ? L"未知原因" : why));
                    failures.arr.push_back(std::move(f));
                }
            }
            if (okCount) RefreshActive();
            if (!undoItems.empty()) NoteFileOp(fileundo::Op::Rename, std::move(undoItems),
                                               L"批量重命名");

            result->Set(L"pattern", json::Value::MakeStr(pattern));
            result->Set(L"renamed", renamed);
            result->Set(L"failed", failures);
            result->Set(L"skippedSame", json::Value::MakeNum(static_cast<double>(same)));

            if (failures.arr.empty()) return true;
            LogDbg(L"[cmd] file.rename.batch：%u 项失败", static_cast<unsigned>(failures.arr.size()));
            if (human) {
                MessageBoxW(hwnd_,
                            (L"改了 " + std::to_wstring(okCount) + L" 项，" +
                             std::to_wstring(failures.arr.size()) +
                             L" 项失败（可能被其他程序占用）。\r\n改成功的部分可用 Ctrl+Z 撤销。")
                                .c_str(),
                            L"批量重命名", MB_ICONWARNING);
            }
            // 部分失败必须如实报失败，不能因为"改了一些"就算成功
            CommandBus::Get().NoteFailure(L"改了 " + std::to_wstring(okCount) + L" 项，" +
                                          std::to_wstring(failures.arr.size()) +
                                          L" 项失败（原因见 failed[].reason）",
                                          FailKind::LockConflict);
            return false;
        }, L"批量重命名");
    });
    reg(CmdId::CmdProps, [this](const Args&) {
        return WithView([this](IShellView* v) {
            return shellops::InvokeSelectionVerb(v, hwnd_, "properties") ||
                   shellops::InvokeFolderVerb(v, hwnd_, "properties");
        }, L"属性");
    });
    // 属性框只能"看"，这条把写入也补上：只改显式传了的位，没传的保持原值。
    regR(CmdId::FileAttrSet, [this](const Args& args, json::Value* out) {
        const json::Value* a = args.Any(L"attrs");
        fileattr::Delta delta;
        if (!a || !fileattr::ParseDelta(*a, &delta)) {
            CommandBus::Get().NoteFailure(L"请给出要改的属性：readonly/hidden/system/archive 至少一项");
            return false;
        }
        return WithView([this, &delta, out](IShellView* v) -> bool {
            const std::vector<std::wstring> targets = shellops::SelectedPaths(v);
            if (targets.empty()) {
                CommandBus::Get().NoteFailure(L"没有选中项");
                return false;
            }
            std::vector<DWORD> bits;
            if (!fileattr::Apply(targets, delta, &bits)) {
                CommandBus::Get().NoteFailure(L"属性写入失败（路径、权限或回读校验不通过）");
                return false;
            }
            fileattr::WriteResult(bits, out);
            return true;
        }, L"设置属性");
    });

    // fs.* 这一组按路径操作，单独成文件（app_commands_fs.cpp）：
    // 作用域不同（路径 vs 选中集），混在一起会让两组命令的入参语义对不上号。
    RegisterFsCommands();

    reg(CmdId::CmdOpen, [this](const Args&) {
        return WithView([this](IShellView* v) {
            // 文件夹在当前标签内进入（explorer 语义），文件才交给 shell 打开
            std::wstring folder;
            if (shellops::FirstFolderSelection(v, &folder) && !folder.empty()) {
                NavigateActive(folder, true);
                return true;
            }
            return shellops::InvokeSelectionVerb(v, hwnd_, "open");
        }, L"打开");
    });
    reg(CmdId::CmdSelectAll, [this](const Args&) {
        return WithView([this](IShellView* v) {
            bool ok = shellops::SelectAll(v);
            MarkStatsDirty(); RefreshStats();
            return ok;
        }, L"全选");
    });

    RegisterViewCommands();

    // ---------------- 只读查询（P6：读操作返回结构化结果）----------------
    //
    // 这两条是第一批带 outputSchema 的命令。它们证明"命令能返回数据"这条路
    // 走得通 —— 以前 handler 只返回 bool，所以"列目录"这类需求只能另起一套
    // 并行的查询 API，破坏"命令是唯一契约"（P1）。
    regR(CmdId::OpListDir, [this](const Args& args, json::Value* result) {
        if (!result) return false;

        shellops::DirListing listing;
        const int limit = args.Int(L"limit", 0);
        // ActiveView() 返回已 AddRef 的指针，必须 Release —— 否则每列一次目录漏一个引用。
        IShellView* view = ActiveView();
        if (!view) return false;
        const bool ok = shellops::ListView(view, limit, &listing);
        view->Release();
        if (!ok) return false;

        result->Set(L"path", json::Value::MakeStr(listing.path));
        result->Set(L"truncated", json::Value::MakeBool(listing.truncated));
        json::Value arr = json::Value::MakeArray();
        for (const auto& e : listing.entries) {
            json::Value o = json::Value::MakeObject();
            o.Set(L"name", json::Value::MakeStr(e.name));
            o.Set(L"path", json::Value::MakeStr(e.path));
            o.Set(L"isFolder", json::Value::MakeBool(e.isFolder));
            o.Set(L"hidden", json::Value::MakeBool(e.hidden));
            // 用 MakeNum 而不是 MakeInt：文件常超过 2 GB，强转 int 会变负数。
            if (e.sizeKnown) o.Set(L"size", json::Value::MakeNum(static_cast<double>(e.size)));
            arr.arr.push_back(std::move(o));
        }
        result->Set(L"entries", arr);
        return true;
    });

    regR(CmdId::OpStat, [this](const Args& args, json::Value* result) {
        const std::wstring path = args.Str(L"path");
        if (path.empty() || !result) return false;

        shellops::ItemInfo info;
        IShellView* view = ActiveView();
        if (!view) return false;
        const bool ok = shellops::StatItem(view, path, &info);
        view->Release();
        if (!ok) return false;

        result->Set(L"name", json::Value::MakeStr(info.name));
        result->Set(L"path", json::Value::MakeStr(info.path));
        result->Set(L"isFolder", json::Value::MakeBool(info.isFolder));
        result->Set(L"hidden", json::Value::MakeBool(info.hidden));
        result->Set(L"readonly", json::Value::MakeBool(info.readonly_));
        result->Set(L"typeName", json::Value::MakeStr(info.typeName));
        // 同上：大文件不能强转 int（会溢出成负数）。
        if (info.sizeKnown)
            result->Set(L"size", json::Value::MakeNum(static_cast<double>(info.size)));
        return true;
    });

    // 体积统计 / 摘要 / 查重 / 比较这四条长任务命令搬去了
    // app_commands_scan.cpp 与 app_commands_compare.cpp：
    // 那些活可能跑很久，必须在工作线程上跑（进度 + 取消 + async），
    // 而并发约定只该有一份。搬走之后本文件回到行数上限以内。
}

// 把视图里**真实**的图标像素回灌给状态栏滑块。
//
// 【为什么读回来而不是自己记一份】滑块拖到 32px 只是"请求"，shell 可能落到
// 30 或 34（它自己会归整）。滑块显示的必须是**实际**值，否则它会长期显示一个
// 与界面不符的数字 —— 而"数字对不上"正是滑块最招人烦的毛病。真源只有一个：
// 视图里的 (FVM, iconPx)。
void App::SyncZoomSlider() {
    ShellView* host = ActiveShellViewHost();
    if (!host) return;
    int fvm = 0, icon = 0;
    if (!host->GetViewMode(&fvm, &icon)) return;
    zoomSlider_.SetIconPx(icon);
}

