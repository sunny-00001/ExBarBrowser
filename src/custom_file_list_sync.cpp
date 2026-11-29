// 自绘文件列表与 shell 的选中集同步（两个方向都在这里）。
//
// 【为什么单独成文件】这里是"两个真相"的交汇处：shell 的选中是权威，本控件的
// selectedPaths_ 只是它的**视图**。写入方向（点击/框选/键盘）以前散在各手势里，
// 读取方向（Ctrl+A、Esc、nav.refresh、file.select.pattern 之后）一直是空的 ——
// 于是出现"状态栏说已选 3/3、列表里一行都没高亮"，此时按 Delete 会删掉 3 个
// 文件，而屏幕上看起来什么都没选。两个方向放在一处，才不会有人只改一半。
#include "custom_file_list.h"

#include "custom_file_list_async.h"  // CustomFileListLoading：异步枚举在途守卫

void CustomFileListView::NotifySelection() {
    if (!selectionFn_) return;
    // 记录写入时刻 + **写入前那一刻 shell 的指纹**：SelectPaths 走 shell 的
    // SelectItem 是异步落地的，紧接着的一两拍拉取会读到"选中还没生效"的中间态
    // （next 为空），把刚设好的 focusPath_ 清掉（A2）。
    // 判据交给指纹而不是固定时长（见 SyncSelectionFromShell）：固定窗口在连续
    // 点击/框选下会被不断顺延，期间用户按 Ctrl+A 就再也拉不回来。
    lastSelectionWriteTick_ = GetTickCount();
    preWriteSel_ = selSource_.fingerprint ? selSource_.fingerprint() : ShellSelection{};
    std::vector<std::wstring> paths;
    paths.reserve(selectedPaths_.size());
    for (const auto& p : selectedPaths_) paths.push_back(p);
    selectionFn_(paths);
}

void CustomFileListView::SyncSelectionFromShell() {
    if (!selSource_.fingerprint) return;
    // 异步枚举在途不拉取：拉回的 shell 选中要和 items_ 求交集，而 items_ 此刻
    // 还没就绪（换目录后是空表）—— 空交集会把本层尚未恢复的选中清光。
    // 回填完成（OnLoadDone）后的下一拍自然会对齐。
    if (CustomFileListLoading(this)) return;
    // 框选进行中不拉：用户正在自己画选中，每拍拉一次只会把 shell 刚收到的
    // 选中又枚举回来（框住 200 行就是 200 次 GetDisplayName），而他真正要的
    // 结果在松手那一刻就定了。松手后第一拍自然会对齐。
    if (marquee_) return;

    // 第一级：廉价指纹。相同就什么都不做。
    const ShellSelection now = selSource_.fingerprint();

    // 刚写过选中：只要 shell 的指纹**还停在写入前那一刻**，说明 SelectItem 还没
    // 落地，此刻拉回的是中间态，会把本层刚设好的焦点/锚点清掉（A2）。
    // 【为什么不用固定 200ms】连续点击/框选每次都重置计时器，窗口被无限顺延；
    // 期间用户按 Ctrl+A 也拉不回来，高亮与 shell 真相分叉（Delete 会删错集）。
    // 指纹一变就立刻放行 —— 那要么是本次写入落地了，要么是用户改了选中。
    // 2s 只是兜底：写入"本来就选中的项"时指纹永远不变，不能无限等。
    if (GetTickCount() - lastSelectionWriteTick_ < 2000 &&
        now.count == preWriteSel_.count && now.hash == preWriteSel_.hash &&
        now.markedPath == preWriteSel_.markedPath)
        return;
    if (now.count == shellSel_.count && now.hash == shellSel_.hash &&
        now.markedPath == shellSel_.markedPath)
        return;
    shellSel_ = now;

    // 第二级：只在指纹变了时才完整枚举。不能每 120ms 做 —— 全选上万项时那是
    // 上万次 SHCreateItemWithParent + GetDisplayName，UI 线程会直接卡住。
    std::vector<std::wstring> paths;
    if (selSource_.paths) (void)selSource_.paths(paths);

    // 【必须求交集，不能直接采信】shell 的选中可能包含本控件没画出来的项
    // （隐藏项口径不同、枚举之后被删、命名空间项）。直接塞进 selectedPaths_
    // 会让"高亮行数"和"已选 N 项"继续对不上 —— 只是换了个方向错。
    //
    // 【必须走一次 items_ 求交，不能逐条 IndexOfPath】后者是 O(选中数 × 行数)，
    // 全选 1 万项就是 1 亿次字符串比较，正好卡在用户按 Ctrl+A 的那一刻。
    const std::set<std::wstring> shellPaths(paths.begin(), paths.end());
    std::set<std::wstring> next;
    for (const auto& it : items_)
        if (shellPaths.count(it.path)) next.insert(it.path);

    const bool selChanged = next != selectedPaths_;
    selectedPaths_ = std::move(next);

    // 焦点/锚点是 UI 态，不等于选中态：写回侧 ShellView::SelectPaths 只用
    // SVSI_SELECT，不带 SVSI_FOCUSED，所以 shell 侧常常没有"标记项"
    // （markedPath 为空）。以前这里无条件清空 focusPath_/anchorPath_，
    // 于是用户点一行后约 120ms 焦点就没了：方向键从首行重来、Shift 扩选失效。
    // 修法：shell 给了有效标记项就听 shell；没给时，只要本地焦点仍在本层的
    // 选中集 next 里就保留（选中真相仍来自 shell，这里只保住 UI 焦点）。
    std::wstring focus;
    if (IndexOfPath(now.markedPath) >= 0)
        focus = now.markedPath;
    else if (!focusPath_.empty() && selectedPaths_.count(focusPath_))
        focus = focusPath_;
    const bool focusChanged = focus != focusPath_;
    focusPath_ = std::move(focus);
    if (focusChanged) anchorPath_ = focusPath_;

    // 这里**不回写 shell**：本次的方向是"从 shell 来"，回写就是回声，会把
    // 用户刚用命令做出来的选中又搅一遍。
    if ((selChanged || focusChanged) && hwnd_ && IsWindow(hwnd_))
        InvalidateRect(hwnd_, nullptr, FALSE);
}
