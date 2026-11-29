// 导航栏的交互动作：地址编辑 / Tab 补全 / 面包屑、历史、折叠、段菜单。
// （从 nav_bar.cpp 拆出；视图菜单一族另见 nav_bar_view_menu.cpp）
#include "nav_bar.h"
#include "config.h"   // navBarEditCaretAtEnd：进入编辑时全选 / 光标末尾的开关
#include "shell_command.h"  // 命令/程序分流必须在相对解析之前（见 CommitEdit）
#include "str.h"

#include "folder_tree.h"
#include "icon_resolve.h"
#include "menu.h"
#include "nav_pane.h"        // navpane::PathOfItem：命名空间路径归一化的唯一出口
#include "nav_pane_root.h"   // 导航树根集（与左侧导航窗格同一份定义）
#include "popup_toggle.h"
#include "text_file.h"

namespace {

// "此电脑"的 CLSID 不再在这里重复定义：唯一来源是 nav_path.h 的 nav::kThisPc。

// 树节点路径图标走 ico::Cached：与菜单路径行同一份进程级缓存，
// 弹层只借不销毁；特殊命名空间（此电脑/回收站/云存储）仍由 ico 分层解析拿准确图标。
HICON IconFor(const std::wstring& path) {
    return ico::Cached(path, true);
}

// 历史栈/最近访问只存解析串；label 必须走统一显示名入口，不能把 path 直接给人看。
// 普通路径仍显示完整路径（与资源管理器一致），"::{GUID}" 显示此电脑/回收站等本地化名。
std::wstring LabelFor(const std::wstring& path) {
    return ico::DisplayName(path);
}

// 左侧导航树的根集转成弹层树节点：首个分隔符（折叠钮）点开后弹出的列表
// 与导航树同源 —— 同一份 RootSpec::Defaults、同一套路径归一化、同一份图标缓存。
// 以前这里只给 folder_tree::Children(nav::kThisPc)，第一层光秃秃一列驱动器，
// 既不体现导航树的"主文件夹 / 此电脑 / 网络…"，点命名空间项也导航不过去。
std::vector<TreeNode> NavTreeRootNodes() {
    std::vector<TreeNode> out;
    for (const auto& spec : navpane::RootSpec::Defaults()) {
        // 与 NavPane::RebuildRoots 同一口径：发现层留下 PIDL 时从字节重建，
        // 省掉一次 shell 解析名绑定（第三方网盘扩展那 280ms 就省在这里）。
        IShellItem* item = spec.pidl.empty() ? nullptr : navpane::ItemFromPidlBytes(spec.pidl);
        if (!item) item = navpane::ItemFromRootSpec(spec);
        if (!item) continue;

        // 路径必须走 PathOfItem（补 shell: 前缀），否则主页等命名空间点下去
        // 会被 shell 以 E_INVALIDARG 拒绝 —— 与左侧树节点点击同一出口。
        const std::wstring path = navpane::PathOfItem(item);
        PWSTR raw = nullptr;
        std::wstring label;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &raw)) && raw) {
            label = raw;
            CoTaskMemFree(raw);
        }
        item->Release();
        if (path.empty()) continue;
        if (label.empty()) label = spec.label.empty() ? path : spec.label;
        out.push_back({label, path, ico::Cached(path, true), 0, -1, {}, true, false, false,
                       ico::IconId::Folder});
    }
    return out;
}

}  // namespace

void NavBar::BeginEdit() {
    if (!edit_ || editing_) return;
    editing_ = true;
    SetWindowTextW(edit_, model_.AddressText().c_str());
    ShowWindow(edit_, SW_SHOW);
    SetFocus(edit_);
    // 默认整条全选：Ctrl+L / 点击地址栏后直接输路径即整条替换，与 Explorer 同口径。
    // 设置项 navBarEditCaretAtEnd 打开时改为光标落末尾，供"在原路径后追加一层"的手感。
    // 读取点现读配置（config_apply 里是纯数据，下一次进入编辑即生效）。
    if (Config::Get().s().navBarEditCaretAtEnd) {
        const int n = GetWindowTextLengthW(edit_);
        SendMessageW(edit_, EM_SETSEL, static_cast<WPARAM>(n), static_cast<LPARAM>(n));
    } else {
        SendMessageW(edit_, EM_SETSEL, 0, -1);
    }
    Layout();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void NavBar::EndEdit(bool refocus) {
    if (!editing_) return;
    editing_ = false;
    tabMatches_.clear();
    tabIdx_ = -1;
    tabBase_.clear();
    if (refocus) {
        HWND main = hwnd_ ? GetAncestor(hwnd_, GA_ROOT) : nullptr;
        if (refocus_) refocus_();
        else if (main) SetFocus(main);  // 没接回调时至少别把焦点留在隐藏的 EDIT 上
    }
    if (edit_) ShowWindow(edit_, SW_HIDE);
    Layout();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

std::wstring NavBar::AddressOfEdit() const {
    if (!edit_) return std::wstring();
    int n = GetWindowTextLengthW(edit_);
    std::wstring s(static_cast<size_t>(n) + 1, L'\0');
    GetWindowTextW(edit_, &s[0], n + 1);
    s.resize(static_cast<size_t>(n));
    while (!s.empty() && s.back() == L' ') s.pop_back();
    return s;
}

void NavBar::CommitEdit(NavTarget target) {
    if (!editing_) return;
    // raw 保留正斜杠（FromUserTextRaw 只 trim + 剥引号）：URL / 命令参数靠 `/`。
    // pathText 走 Normalize（正斜杠转反斜杠）—— 只有真当路径时才用。
    const std::wstring raw = nav::FromUserTextRaw(AddressOfEdit());
    std::wstring text = nav::FromUserText(AddressOfEdit());
    // 文本没变时：裸 Enter 直接收摊；但修饰回车仍要派发（Ctrl+Enter 想在当前
    // 目录开新标签、Shift+Enter 开新窗口，不改文本是常见用法），不能被吞。
    if (text.empty() || (target == NavTarget::Current && text == model_.AddressText())) {
        EndEdit(true);
        return;
    }
    // 命令/程序分流：判据必须在 FromUserText 的 Normalize **之前**（见上）。
    // Explorer 语义是**路径优先**：当前目录下真有同名文件夹/文件时先当路径，
    // 否则才当命令 —— 否则用户敲子目录名 `sub` 会被当成程序执行。
    const shellcmd::Command cmd = shellcmd::Parse(raw);
    bool isCommand = cmd.isCommand;
    if (isCommand && cmd.file.find_first_of(L"\\:") == std::wstring::npos) {
        // 裸名（URL 的 file 含 ":"，已排除）：当前目录存在同名项 → 让位给路径。
        std::wstring probe = model_.path();
        if (!probe.empty() && !nav::IsNamespace(probe)) {
            if (probe.back() != L'\\') probe += L'\\';
            if (tf::Exists(probe + cmd.file)) isCommand = false;
        }
    }
    if (isCommand) {
        text = raw;  // 命令原文（含 / 参数、URL）不经过任何路径变换
    } else {
        text = ico::ExpandEnvironment(text);
        text = nav::ResolveRelative(model_.path(), text);
        text = nav::Normalize(text);
        text = ico::ParsingPath(text);
    }
    // 修饰回车：Ctrl+Enter → 新标签，Shift+Enter → 新窗口；其余仍走当前标签。
    // 扩展回调没接时一律退回 NavFn —— 不能因为宿主没绑就吞掉一次提交。
    // 导航失败时保留编辑框原文让用户直接改（App 侧 ReportNavFailure 已弹框）。
    bool ok;
    if (target != NavTarget::Current && onNavigateEx_)
        ok = onNavigateEx_(text, target);
    else
        ok = !onNavigate_ || onNavigate_(text);
    // 失败时 MessageBox 关闭后焦点落回主窗口，EDIT 还亮着却收不到按键 ——
    // 想让用户"直接改"，就得主动把焦点抢回编辑框（不 EndEdit，文本原样保留）。
    if (ok) EndEdit(true);
    else if (edit_ && editing_) SetFocus(edit_);
}

bool NavBar::DoComplete() {
    if (!edit_) return false;
    // 补全也要先过一遍用户输入清理（带引号的粘贴文本补不出来是同一类问题）
    std::wstring text = nav::FromUserText(AddressOfEdit());
    if (text != tabBase_) {
        tabBase_ = text;
        tabMatches_.clear();
        tabIdx_ = -1;

        // 切分口径唯一实现在 nav::SplitForComplete：按**最后一个反斜杠**切。
        // 以前用 ParentOf + Leaf，盘根 `D:\` 与 UNC 半截 `\\server\sh` 上
        // ParentOf 都返回空 → 回退到"当前目录 + 整串前缀" → 一个候选都没有，
        // Tab 在用户最需要它的两处（换盘、敲共享名）变成死键。
        const nav::CompleteSplit cut = nav::SplitForComplete(text);
        if (!cut.completable) return false;
        // 相对目录部分（..\、.\）也要按当前目录展开，否则 ChildFolders 直接落空。
        const std::wstring dir =
            nav::ResolveRelative(model_.path(), cut.dir.empty() ? model_.path() : cut.dir);
        const std::wstring& prefix = cut.prefix;

        std::vector<std::pair<std::wstring, std::wstring>> kids;
        NavModel::ChildFolders(dir, kids);
        for (const auto& kv : kids) {
            if (prefix.empty() || str::IStartsWith(kv.first, prefix))
                tabMatches_.push_back(kv.first);
        }
        if (tabMatches_.empty()) return false;
    }
    if (tabMatches_.empty()) return false;

    tabIdx_ = (tabIdx_ + 1) % static_cast<int>(tabMatches_.size());
    // 拼回完整路径：目录部分（可能为空 → 用当前目录） + 命中的名字。
    // 目录部分本身已带尾反斜杠（SplitForComplete 保证），不再补。
    std::wstring out = nav::SplitForComplete(tabBase_).dir;
    if (out.empty()) {
        out = model_.path();
        if (!out.empty() && out.back() != L'\\') out += L'\\';
    }
    out += tabMatches_[static_cast<size_t>(tabIdx_)];

    SetWindowTextW(edit_, out.c_str());
    int len = static_cast<int>(out.size());
    SendMessageW(edit_, EM_SETSEL, static_cast<WPARAM>(len), static_cast<LPARAM>(len));
    return true;
}

void NavBar::ShowChildMenu(int partIndex, POINT screen) {
    (void)screen;
    const auto& parts = model_.parts();
    if (partIndex < 0 || partIndex >= static_cast<int>(parts.size())) return;

    // 分隔符归属于它**左边**那一级：列该级自己的直接子文件夹。
    // 例：D:\Windhawk 右侧的 › 列 Windhawk 的内容，而不是 D:\ 下的同级目录
    // （与 mod ShowCrumbMenu 的 EnumChildFoldersAt(crumbPidls[partIndex]) 同口径）。
    const std::wstring target = parts[static_cast<size_t>(partIndex)].path;
    if (target.empty()) return;

    // 顶层 = 该段的直接子文件夹；子节点由弹层按需懒加载、就地内联展开
    // （枚举与展开都走 folder_tree，与书签栏图标点击同一份实现）
    std::vector<TreeNode> top = folder_tree::Children(target);
    if (top.empty()) {
        // 没有子目录：**别弹空菜单，也别什么都不做**。
        // 以前这里直接 return —— 用户点了分隔符，箭头闪都不闪、列表不出、也不导航，
        // 看起来就是"这个三角是坏的"。与书签栏 ShowChildTree 同口径：
        // 确认是目录才直接进入（弹空菜单等于点了没反应）；命名空间项不动。
        if (onNavigate_ && tf::IsDirectory(target)) onNavigate_(target);
        return;
    }

    // 对齐到该段的 chevron 区（不是鼠标点），否则菜单会"飘"在鼠标位置
    int k = partIndex - firstShown_;
    RECT anchor =
        (k >= 0 && k < static_cast<int>(chevRects_.size())) ? chevRects_[static_cast<size_t>(k)]
                                                            : fieldRc_;
    POINT at{anchor.left, fieldRc_.bottom};
    ClientToScreen(hwnd_, &at);

    // 锚点键带段索引：不同级的 chevron 是不同锚点，不能互相干扰。
    const std::wstring toggleKey = L"nav.crumb." + std::to_wstring(partIndex);

    // 【先判再置位】弹层若还开着（= 用户点的是"收起"），立刻把箭头恢复 ›、不弹列表。
    //
    // 正常情况下这一支根本走不到 —— 关掉弹层的那一下点击已经被弹层自己吃掉了
    // （见 popup_list.cpp 的捕获模型），锚点压根收不到它。这里留着是为了
    // 键盘（Ctrl+L 后回车）/ 命令面板等**不经鼠标**的重入路径。
    // 判据是"同键弹层此刻是否开着"，不是时间窗。
    if (popup::IsOpen(toggleKey.c_str())) {
        openChev_ = -1;
        hotChev_ = -1;
        if (hwnd_) {
            InvalidateRect(hwnd_, nullptr, FALSE);
            UpdateWindow(hwnd_);
        }
        return;
    }

    // 分隔符切到展开态「⌄」并立即重绘（模态菜单弹出前，用户能看到形态变化）
    openChev_ = partIndex;
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateWindow(hwnd_);
    }
    // 点击 folder 行 chevron 内联展开子树（与 exbar.cpp treeMode 一致），
    // 节点 icon 借自 ico::Cached，弹层只借不销毁。
    std::wstring picked =
        folder_tree::Show(hwnd_, *theme_, at, std::move(top), 0, toggleKey.c_str());
    // 与 mod 28756-28758 一致：恢复 › 的同时清掉悬停态，避免光标下高亮残留
    openChev_ = -1;
    hotChev_ = -1;
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateWindow(hwnd_);
    }
    if (!picked.empty() && onNavigate_) onNavigate_(picked);
}

void NavBar::ShowSegmentMenu(int partIndex, POINT screen) {
    (void)screen;
    const auto& parts = model_.parts();
    if (partIndex < 0 || partIndex >= static_cast<int>(parts.size())) return;
    const std::wstring target = parts[static_cast<size_t>(partIndex)].path;
    if (target.empty()) return;
    // 幽灵段（向上导航后被放弃的更深分支）是"历史痕迹"，不是可操作目标：
    // 它对应的目录可能已经被删了，右键菜单里的"属性/终端"会立刻失败。
    if (parts[static_cast<size_t>(partIndex)].ghost) return;

    // 菜单作用于**用户右键的那一段**，不是当前目录。
    // Opus / TC / XYplorer 的面包屑右键都是这个语义；如果这里用"当前目录"，
    // 用户右键 D:\ 却复制出 D:\Projects\foo 的路径，那是纯粹的错。
    // 菜单内容交给统一组件；这里只描述动作与分隔符。
    ui::Menu menu;
    // 每行 `.Cmd(CmdId)` = 声明执行哪条命令，快捷键由键位表自动推出（见 menu.h）。
    //
    // 这五项在 App 侧全部转投命令总线（见 app.cpp 的 SetSegmentCmdFn），所以挂
    // CmdId 是如实的。其中三项（open.window / clipboard.copy / fs.properties）
    // 带必填 path/target，键位表按空参执行做不出这行的效果 —— key_binding 会在
    // 解析层自动判空，不需要这里记得别写。
    menu.Add(L"在新标签页打开", kSegOpenNewTab, ico::IconId::Add).Cmd(CmdId::TabNew)
        .Add(L"在新窗口打开", kSegOpenNewWindow, ico::IconId::NewWindow)
        .Cmd(CmdId::FsOpenInNewWindow)
        .Separator()
        .Add(L"复制此路径", kSegCopyPath, ico::IconId::Copy).Cmd(CmdId::ClipboardCopy)
        .Add(L"在此打开终端", kSegTerminal, ico::IconId::Terminal).Cmd(CmdId::ExtTerminalAt)
        .Separator()
        .Add(L"属性", kSegProperties, ico::IconId::Settings).Cmd(CmdId::FsProperties);

    // 锚点 = 该段的文本区（与 chevron 菜单同一套定位逻辑，菜单不跟着鼠标漂）
    int k = partIndex - firstShown_;
    RECT anchor = (k >= 0 && k < static_cast<int>(segRects_.size()))
                      ? segRects_[static_cast<size_t>(k)]
                      : fieldRc_;
    POINT at{anchor.left, fieldRc_.bottom};
    ClientToScreen(hwnd_, &at);

    const std::wstring toggleKey = L"nav.seg." + std::to_wstring(partIndex);
    ui::MenuOptions opt;
    opt.toggleKey = toggleKey.c_str();
    const int action = menu.Show(hwnd_, *theme_, at, opt);
    if (action > 0 && segmentCmd_) segmentCmd_(target, static_cast<SegCmd>(action));
}

void NavBar::ShowFoldMenu(POINT screen) {
    (void)screen;
    std::vector<TreeNode> top;

    if (firstShown_ > 0) {
        const auto& parts = model_.parts();
        for (int i = 0; i < firstShown_ && i < static_cast<int>(parts.size()); ++i) {
            // Opus：幽灵段永不进溢出菜单 —— 它是历史痕迹，放进"被折叠的上级路径"
            // 列表里会被当成可导航的真实层级。
            if (parts[static_cast<size_t>(i)].ghost) continue;
            top.push_back({parts[static_cast<size_t>(i)].label, parts[static_cast<size_t>(i)].path,
                           IconFor(parts[static_cast<size_t>(i)].path),
                           0, -1, {}, true, false, false, ico::IconId::Folder});
        }
    } else {
        // 没折叠时，首个分隔符与其他面包屑分隔符同口径：弹出**与左侧导航树
        // 同源的根集**（同一份 RootSpec::Defaults + PathOfItem 归一化）。
        top = NavTreeRootNodes();
    }
    if (top.empty()) return;

    POINT at{moreRc_.left, fieldRc_.bottom};
    ClientToScreen(hwnd_, &at);
    const wchar_t* const toggleKey = L"nav.fold";

    // 与 ShowChildMenu 同一套时序：先判"弹层是否还开着"（键盘/命令重入），
    // 再置展开态并**同步重绘** —— 模态弹层弹出前用户能看到首个分隔符变成 ⌄，
    // 与点其余分隔符的观感一致；返回后立即复原。
    auto repaint = [&]() {
        if (hwnd_) {
            InvalidateRect(hwnd_, nullptr, FALSE);
            UpdateWindow(hwnd_);
        }
    };
    if (popup::IsOpen(toggleKey)) {
        openFold_ = false;
        repaint();
        return;
    }
    openFold_ = true;
    repaint();

    // 弹层仍走内联树：点 chevron 就地展开，节点 icon 借自 ico::Cached
    std::wstring picked = folder_tree::Show(hwnd_, *theme_, at, std::move(top), 0, toggleKey);

    openFold_ = false;
    repaint();
    if (!picked.empty() && onNavigate_) onNavigate_(picked);
}

void NavBar::ShowHistoryMenu(bool backward, POINT screen) {
    (void)screen;
    if (!historyList_) return;
    std::vector<std::wstring> items = historyList_(backward);
    if (items.empty()) return;

    ui::Menu menu;
    int n = std::min<int>(static_cast<int>(items.size()), 24);
    for (int i = 0; i < n; ++i) {
        const std::wstring& path = items[static_cast<size_t>(i)];
        menu.AddPath(LabelFor(path), path, i);
    }

    // 对齐到对应的分裂按钮（后退/前进），与资源管理器一致
    RECT anchor = fieldRc_;
    for (const auto& b : buttons_)
        if (b.id == (backward ? kBack : kForward)) anchor = b.rc;
    POINT at{anchor.left, anchor.bottom};
    ClientToScreen(hwnd_, &at);
    // 后退/前进各自一个锚点：两个按钮的下拉不能共用键，否则"关掉后退下拉、
    // 马上点前进"会被误判成连点。
    ui::MenuOptions opt;
    opt.toggleKey = backward ? L"nav.hist.back" : L"nav.hist.forward";
    const int pick = menu.Show(hwnd_, *theme_, at, opt);
    if (pick >= 0 && historyJump_) historyJump_(pick, backward);
}

void NavBar::ShowDropMenu(POINT screen) {
    (void)screen;
    if (!historyList_) return;
    std::vector<std::wstring> back = historyList_(true);
    std::vector<std::wstring> fwd = historyList_(false);
    std::vector<std::wstring> recent;
    if (recentList_) recent = recentList_();
    if (back.empty() && fwd.empty() && recent.empty()) return;

    const std::wstring cur = model_.path();
    ui::Menu menu;
    std::vector<std::wstring> seen;
    std::vector<std::wstring> recentPaths;
    int initial = -1;
    auto addPath = [&](const std::wstring& p, int action) {
        const int row = menu.AddPath(LabelFor(p), p, action);
        seen.push_back(p);
        if (initial < 0 && str::IEquals(p, cur)) initial = row;
    };

    for (size_t i = 0; i < back.size() && i < 16; ++i)
        addPath(back[i], static_cast<int>(i));
    if (!back.empty() && !fwd.empty()) menu.Separator();
    for (size_t i = 0; i < fwd.size() && i < 16; ++i)
        addPath(fwd[i], 1000 + static_cast<int>(i));
    if (!recent.empty()) {
        if (!back.empty() || !fwd.empty()) menu.Separator();
        int n = 0;
        for (const auto& p : recent) {
            if (n >= 12) break;
            bool dup = false;
            for (const auto& s : seen)
                if (str::IEquals(s, p)) { dup = true; break; }
            if (!dup) {
                addPath(p, 2000 + n);
                recentPaths.push_back(p);
                ++n;
            }
        }
    }

    // 底部固定一条“清除历史记录”：它是作用于整个列表的动作，不与路径条目混排。
    // 快捷键由键位表自动推出（NavHistoryClear 无必填参数，键就是这一行的动作）。
    //
    // 【这一行现在走命令总线】App 侧绑定的是 CommandBus::Invoke(NavHistoryClear)，
    // 不是直调 ClearHistory()。这条命令是破坏性的（清历史 + 清最近访问），
    // 按项目政策执行前要问一次 —— 以前菜单这一路不确认、快捷键那一路确认，
    // 同一动作确认强度差一半。现在两路同源。
    menu.Separator().Add(L"清除历史记录", 3000, ico::IconId::Close)
        .Cmd(CmdId::NavHistoryClear);

    // 与地址栏左对齐、从字段底边展开，宽度不小于字段宽
    POINT at{fieldRc_.left, fieldRc_.bottom};
    ClientToScreen(hwnd_, &at);

    // 地址框右侧 ⌄：严格与地址框同宽（左右边缘齐平），长路径靠省略号收
    LogDbg(L"[drop] field=%d..%d w=%d anchor=%d,%d", fieldRc_.left, fieldRc_.right,
           fieldRc_.right - fieldRc_.left, at.x, at.y);
    ui::MenuOptions opt;
    opt.minWidthPx = fieldRc_.right - fieldRc_.left;
    opt.exactWidth = true;
    opt.toggleKey = L"nav.drop";
    opt.initialRow = initial;
    const int data = menu.Show(hwnd_, *theme_, at, opt);
    if (data >= 3000) {
        // 清空历史。不导航：用户只是整理了历史，当前目录不该跟着跳。
        if (clearHistory_) clearHistory_();
    } else if (data >= 2000) {
        const size_t k = static_cast<size_t>(data - 2000);
        if (k < recentPaths.size() && onNavigate_) onNavigate_(recentPaths[k]);
    } else if (data >= 1000) {
        if (historyJump_) historyJump_(data - 1000, false);
    } else if (data >= 0 && historyJump_) {
        historyJump_(data, true);
    }
}
