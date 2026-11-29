// 自绘文件列表：把目录枚举成 items_（枚举 / 换目录 / 外部改动后重载）。
//
// 单独一个 TU 的理由是行数棘轮：切分口径是**数据从哪来**：本文件只负责"把目录
// 变成 items_"，actions.cpp 只负责"对已有的 items_ 做动作"。
//
// 【异步枚举】UI 线程只做一次 FindFirstFileW —— 它同时判定"这个目录可不可以
// 枚举"（contentOk_ 语义不变，SetPath 据此显隐自绘层）并拿到句柄与首项，真正的
// 批量枚举交给 worker 线程（在途状态登记见 custom_file_list_async.h）。拆分
// 口径：
//   * worker **只枚举**（FindNextFileW 循环 + 隐藏项过滤），不装饰、不排序：
//     ftype::Resolve 的缓存与 SHGetFileInfoW 只许 UI 线程碰（file_type_cache.h
//     的线程契约）；sortCol_ 用户随时会改，排序留在 UI 线程。
//   * worker 完成后 PostMessage(kMsgCustomListLoadDone) 回交，代次不符即丢弃
//     —— 换目录 / 外部改动重载 / 窗口销毁都会作废旧代，天然互斥。
//   * 装饰（类型名/显示名/云状态/覆盖索引/大小与日期文本）在完成回填
//     OnLoadDone 里做：那是 UI 线程的一拍，且各项开销都被缓存摊薄。
#include "custom_file_list.h"

#include "custom_file_list_async.h"  // 在途登记：代次/存活/收尾参数
#include "custom_file_list_item.h"   // DecorateItem：装饰口径的唯一一份
#include "custom_file_list_tree.h"   // 行内展开树：换目录要清、外部改动要丢缓存
#include "file_type_cache.h"         // 类型名/显示名按扩展名缓存（大目录枚举的主要开销）
#include "icon_resolve.h"            // 换目录时释放真尺寸图标位图
#include "shell_ops.h"               // GetHiddenFlags：隐藏/系统项口径与 shell 视图同源
#include "text_file.h"               // tf::ToExtended：绕过 MAX_PATH 的枚举
#include "view_stats.h"              // FormatSize / FormatDate

#include <algorithm>
#include <atomic>
#include <cwchar>
#include <memory>
#include <thread>

namespace {

// worker 与 UI 线程之间的一次枚举任务。生命周期：LoadItems 里 make_unique 后
// release 交线程 → worker 填完 raw 后 PostMessage 移交所有权 → OnLoadDone 里
// unique_ptr 接管释放；PostMessage 失败（窗口已没）或存活失效时 worker 自己
// delete，两条路都不泄漏。
struct RawEntry {
    std::wstring rawName;  // 裸文件名（cFileName）：扩展名筛选/大小匹配的口径
    DWORD attrs = 0;       // 原始属性位：云状态判定（DetectCloudState）与目录判别用
    ULONGLONG size = 0;
    FILETIME modified{};
};

struct LoadJob {
    CustomFileListView* view = nullptr;  // 只用于完成时校验归属（HWND 复用兜底），不解引用
    HWND hwnd = nullptr;
    std::shared_ptr<std::atomic<bool>> alive;  // 与登记表共享：失效即放弃回交
    unsigned gen = 0;
    HANDLE find = INVALID_HANDLE_VALUE;  // UI 线程 FindFirstFileW 的句柄，worker 负责关
    WIN32_FIND_DATAW first{};            // FindFirstFileW 已带回的首项（worker 统一入表）
    std::wstring dir;                    // 当前目录（拼 it.path 用）
    std::wstring sep;                    // 路径分隔（目录末尾已有 \ 时为空）
    bool showAll = true;
    bool showSuper = true;
    // LoadItems 发起时刻：回填结束时算"端到端"耗时（枚举 + 排队 + 装饰 + 排序）。
    // 只有分段数字时看不到"worker 排队等了多久"——那一段在大目录/慢盘上往往最长。
    ULONGLONG t0 = 0;
    std::vector<RawEntry> raw;
};

// 隐藏/系统项口径与 shell 视图同源（快照由 UI 线程传进来）。Explorer 的
// 「隐藏受保护的系统文件」针对 System+Hidden 组合，不是单独 System：只看
// SYSTEM 会把普通可见的系统属性文件也藏掉，与 shell 视图/状态栏计数不同源。
void CollectEntry(const WIN32_FIND_DATAW& fd, bool showAll, bool showSuper,
                  std::vector<RawEntry>* out) {
    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) return;
    if (!showAll && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) return;
    if (!showSuper &&
        ((fd.dwFileAttributes & (FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN)) ==
         (FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN)))
        return;
    RawEntry it;
    it.rawName = fd.cFileName;  // 原始名：扩展名筛选/大小匹配的口径，不受显示名开关影响
    it.attrs = fd.dwFileAttributes;
    ULARGE_INTEGER size{};
    size.LowPart = fd.nFileSizeLow;
    size.HighPart = fd.nFileSizeHigh;
    it.size = size.QuadPart;
    it.modified = fd.ftLastWriteTime;
    out->push_back(std::move(it));
}

void EnumerateJob(LoadJob* rawJob) {
    // 独立线程，绝不碰视图对象：只持有 job（值与句柄）与 alive 拷贝。
    std::unique_ptr<LoadJob> job(rawJob);
    std::vector<RawEntry> rows;
    rows.reserve(512);
    CollectEntry(job->first, job->showAll, job->showSuper, &rows);
    WIN32_FIND_DATAW fd{};
    while (FindNextFileW(job->find, &fd)) {
        // 换目录/重载/销毁都会作废旧代：每拍看一眼，尽早收摊别白烧
        // （大目录或慢速网络目录上被顶掉的旧 worker 在这里提前退出）。
        if (!job->alive->load()) break;
        CollectEntry(fd, job->showAll, job->showSuper, &rows);
    }
    FindClose(job->find);
    job->find = INVALID_HANDLE_VALUE;
    if (!job->alive->load()) return;  // 失效：结果丢弃，不回交
    job->raw = std::move(rows);
    // PostMessage 失败 = 窗口已经没了（alive 校验与销毁之间有个微小窗口）：
    // 所有权没移交出去，就地释放。
    LoadJob* toPost = job.release();
    if (!PostMessageW(toPost->hwnd, kMsgCustomListLoadDone, 0,
                      reinterpret_cast<LPARAM>(toPost)))
        delete toPost;
}

}  // namespace

bool CustomFileListView::LoadItems() {
    // UI 线程只做一次 FindFirstFileW（理由见文件头）。只在路径真的变了时才会
    // 走到失败分支（RefreshFromShell 有 now != path_ 门），日志不会刷屏。
    if (path_.empty()) {
        CustomFileListAsyncClearLoading(this);
        return false;
    }
    const wchar_t last = path_.back();
    const std::wstring sep = (last == L'\\' || last == L'/') ? L"" : L"\\";
    const std::wstring pattern = path_ + sep + L"*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(tf::ToExtended(pattern).c_str(), &fd);
    // 枚举不了 = 当前不是普通文件系统目录：此电脑/搜索/库/回收站/无权限目录。
    // 返回 false 让调用方把自绘层藏起来露出 shell 自己的内容页 —— 否则会出现
    // "进此电脑只剩一个空白列表"（这正是上一轮报的症状之一）。
    if (h == INVALID_HANDLE_VALUE) {
        LogDbg(L"[customlist] 枚举失败 path=%s err=%lu", path_.c_str(), GetLastError());
        CustomFileListAsyncClearLoading(this);
        return false;
    }
    if (!hwnd_ || !IsWindow(hwnd_)) {
        // 没窗口可回交：句柄自己关，列表留空（可枚举性已定，返回 true）。
        FindClose(h);
        CustomFileListAsyncClearLoading(this);
        return true;
    }
    // 隐藏/系统项的口径必须与 shell 视图**同源**（同一个 SHELLSTATE 掩码，
    // 见 shellops::GetHiddenFlags）。不同源的表现是：状态栏说 12 项、列表画
    // 15 行，而用户会以为状态栏算错了。快照在 UI 线程取一次传给 worker；
    // showExtensions 由完成回填另取（装饰也是 UI 线程的事）。
    const shellops::HiddenFlagsState hidden = shellops::GetHiddenFlags();
    unsigned gen = 0;
    std::shared_ptr<std::atomic<bool>> alive;
    if (!CustomFileListAsyncToken(this, &gen, &alive)) {
        FindClose(h);
        CustomFileListAsyncClearLoading(this);
        return true;
    }
    auto job = std::make_unique<LoadJob>();
    job->view = this;
    job->hwnd = hwnd_;
    job->alive = std::move(alive);
    job->gen = gen;
    job->find = h;
    job->first = fd;
    job->dir = path_;
    job->sep = sep;
    job->showAll = hidden.showAllObjects;
    job->showSuper = hidden.showSuperHidden;
    job->t0 = GetTickCount64();
    LoadJob* rawJob = job.release();
    try {
        std::thread(EnumerateJob, rawJob).detach();
    } catch (...) {
        // 建线程失败（极端）：就地收尾别泄漏句柄/内存；列表留空。可枚举性已定，
        // 返回 true 不影响显隐语义。
        FindClose(rawJob->find);
        delete rawJob;
        CustomFileListAsyncClearLoading(this);
        return true;
    }
    CustomFileListAsyncMarkLoading(this);
    return true;
}

void CustomFileListView::OnLoadDone(LPARAM lParam) {
    // 所有权随消息移交：无论代次/归属是否匹配，job 都在离开时释放。
    std::unique_ptr<LoadJob> job(reinterpret_cast<LoadJob*>(lParam));
    if (!job || job->view != this) return;
    bool reloadKeep = false;
    std::set<std::wstring> keepSel;
    int keepScroll = 0;
    // 代次不符 = 换目录/重载已再发起，或窗口已销毁销户：丢弃，不碰任何成员。
    if (!CustomFileListAsyncFinish(this, job->gen, &reloadKeep, &keepSel, &keepScroll))
        return;

    // —— 装饰（UI 线程专属）：worker 只采 Win32 元数据，所有 shell 调用都留在
    // 这一拍（ftype::Resolve 的缓存与 SHGetFileInfoW 都不许进 worker）。
    // 【耗时日志】这一拍是 UI 线程上的 O(n) 工作，历史上最大的卡顿源（逐项
    // SHGetFileInfo 是 42.9 ms/项）。留一行耗时便于以后一眼看出回归 —— 只在
    // 超过 50 ms 时打，正常目录不刷屏。
    const ULONGLONG decorateStart = GetTickCount64();
    // 分段计时：这条路径上有四段各自 O(n) 的活，只看总时长看不出该动
    // 哪一段（历史上就出现过"以为在优化装饰，实际 60% 在排序"）。
    ULONGLONG tMark = decorateStart;
    ULONGLONG msDecorate = 0, msCopy = 0, msCloud = 0, msFilter = 0, msSort = 0;
    const shellops::HiddenFlagsState hidden = shellops::GetHiddenFlags();
    // 本目录自己是不是云目录（一次属性读）。用处：为"整目录只有文件夹、且文件夹
    // 属性位不带云信息"这种情况兜底（见下面 anyCloud_）。必须在循环之前算。
    const bool dirCloud = cloudsync::DirectoryIsCloud(job->dir);
    std::vector<Item> fresh;
    fresh.reserve(job->raw.size());
    for (const RawEntry& raw : job->raw) {
        Item it;
        it.rawName = raw.rawName;
        it.name = raw.rawName;
        it.path = job->dir + job->sep + raw.rawName;
        it.isFolder = (raw.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        it.modified = raw.modified;
        it.sizeValue = raw.size;
        // 类型名/显示名/云状态/日期与大小文本统一由 customlist::DecorateItem 填：
        // 行内展开的子项走同一份（见 custom_file_list_item.h 的理由）。以前这段
        // 代码在本循环里内联，复制一份给子树就等于给自己留了两套时区/缓存口径。
        // 【这里不再取图标/覆盖索引】SHGetFileInfoW(SHGFI_ICON|ADDOVERLAYS|
        // OVERLAYINDEX) 是 **42.9 ms/项的冷调用**，全压在 UI 线程上 —— 用户看到的
        // "目录里十来个文件，肉眼可见一个个渲染"就是它。现在图标与覆盖索引由绘制端
        // ico::CachedEx 一次取回（同一次 SHGetFileInfo，加 OVERLAYINDEX 只多
        // 0.37 ms/项），且**只对真正被画到的行**取，与 Pulse/Files 一致。
        customlist::DecorateItem(it, raw.attrs, hidden.showExtensions);
        fresh.push_back(std::move(it));
    }
    {
        const ULONGLONG now = GetTickCount64();
        msDecorate = now - tMark;
        tMark = now;
    }
    items_ = std::move(fresh);
    // 文件夹大小先按同一目录上一次的结果填（新枚举出来的项仍是 Unknown）：
    // 这一步必须在 allItems_ = items_ 之前，缓存只改 items_。
    FillFolderSizesFromCache();
    // 全集与视图分离：allItems_ 保留未筛选全集，items_ 才是筛选后的可见行。
    // 下拉取值必须来自 allItems_ —— 若从已被 ApplyFilter 收窄的 items_ 取，
    // 筛了 .txt 后下拉只剩 .txt，再也点不回 .jpg（单向筛选）。
    allItems_ = items_;
    {
        const ULONGLONG now = GetTickCount64();
        msCopy = now - tMark;
        tMark = now;
    }
    // 本目录有没有云项：决定绘制端要不要向同步引擎问"正在同步/出错"。
    // 【判据】目录自己是不是云目录 → 子项属性位有没有云线索 → 随便挑一个子文件夹
    // 问一句（覆盖"整目录只有文件夹、且文件夹属性位不带云信息"这种情况）。
    //
    // 【推翻一条旧结论】这里原本写着"FindNextFileW 不返回云端属性位"，并据此把
    // 属性位判据整个绕开、改去扫 overlay 索引。实测（tmp_probe/probe_attrs_vs_ps）：
    // 裸路径 / `\\?\` 长路径 / GetFileAttributesExW 三种取法在 16 项上**逐位一致
    // 0 处不同**，云端那几位（RECALL_ON_DATA_ACCESS / PINNED / UNPINNED / OFFLINE）
    // 都在。旧结论是把"文件夹属性位不带云信息"（这一条是真的）误推广成了"枚举
    // 不带云信息"。所以属性位判据是可靠的，而且成本是 0 —— 枚举时已经拿到了。
    anyCloud_ = dirCloud;
    if (!anyCloud_) {
        for (const auto& it : allItems_)
            if (it.cloudState != CloudState::None) {
                anyCloud_ = true;
                break;
            }
    }
    if (!anyCloud_) {
        for (const auto& it : allItems_)
            if (it.isFolder) {
                anyCloud_ = cloudsync::DirectoryIsCloud(it.path);
                break;
            }
    }
    {
        const ULONGLONG now = GetTickCount64();
        msCloud = now - tMark;
        tMark = now;
    }
    // 筛选是本层视图语义：在排序之前收窄 items_，shell 的选中/状态栏不动。
    ApplyFilter();
    {
        const ULONGLONG now = GetTickCount64();
        msFilter = now - tMark;
        tMark = now;
    }
    // worker 只枚举不排序：sortCol_ 用户随时会改，排序在 UI 线程的这一拍做。
    SortItems();
    msSort = GetTickCount64() - tMark;

    if (reloadKeep) {
        // 外部改动重载的收尾（原 ReloadAfterExternalChange 语义）：选中集只保留
        // 仍存在的项 —— 被拖走/被删的项不该继续"选中"，否则接着按 Delete 会
        // 作用在一批已经不存在的路径上；滚动恢复同理夹取。
        std::set<std::wstring> pruned;
        for (const auto& p : keepSel)
            if (IndexOfPath(p) >= 0) pruned.insert(p);
        const bool selChanged = pruned != keepSel;
        selectedPaths_ = std::move(pruned);
        // 滚动量按行算（含分组头），keepScroll 也是行下标（见 custom_file_list_rows.cpp）。
        const int maxScroll = std::max(0, RowCount() - VisibleRows());
        scroll_ = std::min(std::max(keepScroll, 0), maxScroll);
        // 只有真的变了才回写 shell：目录监听会频繁触发（解压、下载中），
        // 每次都回写等于每 150ms 往 shell 塞一次选中，白白搅动它自己的刷新。
        if (selChanged) NotifySelection();
    }
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    const ULONGLONG decorateMs = GetTickCount64() - decorateStart;
    if (decorateMs > 50)
        LogDbg(L"[customlist] 装饰耗时 %llu ms / %zu 项（超 50ms 说明又有 O(n) shell 调用）",
               decorateMs, allItems_.size());
    // 端到端：发起 → 画得出来。与"装饰耗时"配对看：差值就是 worker 枚举 + 消息排队。
    // 分段：装饰 / 全集拷贝 / 云判据 / 筛选 / 排序。四段都是 O(n)，只看
    // 总时长会误判（"装饰慢"经常其实是排序慢）。
    if (decorateMs > 50)
        LogDbg(L"[customlist] 分段 装饰=%llu 拷贝=%llu 云=%llu 筛选=%llu 排序=%llu (ms)",
               msDecorate, msCopy, msCloud, msFilter, msSort);
    // 只记大目录（小目录刷屏没意义），阈值与上面那条对齐。
    const ULONGLONG totalMs = job->t0 ? GetTickCount64() - job->t0 : 0;
    if (totalMs > 50)
        LogDbg(L"[customlist] 加载完成 %zu 项 总计=%llums 装饰=%llums 枚举+排队=%llums",
               allItems_.size(), totalMs, decorateMs, totalMs - decorateMs);
    if (visible_) ShowWindow(hwnd_, contentOk_ ? SW_SHOW : SW_HIDE);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::SetPath(const std::wstring& path) {
    // 换目录 = 正在改的那一行不在了：编辑框必须先收掉，否则它贴着旧坐标、会改错项。
    EndRenameEdit();
    path_ = path;
    // 上一个目录的真尺寸图标位图全部作废（借用契约：只有本层用、绘制完即弃，
    // 所以这里销毁是安全的）。不清的话翻十个大目录就攒满 192 项 × 256KB。
    ico::TrimSizedCache();
    // 行内展开是"这个目录里的临时状态"：换目录就整个丢掉（展开集合 + 子项缓存）。
    // 不丢的表现是：进新目录后某个同名文件夹莫名其妙是展开的，而它的子项还是
    // 上一个目录枚举出来的东西。
    customlist::TreeReset(this);
    scroll_ = 0;
    // 横向偏移同理归零：新目录的第一眼应该是"从名称列开始看"，而不是停在上一个
    // 目录滚到的位置（那时连表头都可能只剩半列）。
    hscroll_ = 0;
    wheelAccum_ = 0;
    selectedPaths_.clear();
    hoverPath_.clear();
    focusPath_.clear();
    anchorPath_.clear();
    marquee_ = false;
    marqueeBase_.clear();
    // 换了目录：指纹必须清空，否则"新旧目录的选中恰好都是 0 项"会让下一拍
    // 的同步以为没变化而跳过 —— shell 可能在新目录里恢复了选中，那样就漏了。
    shellSel_ = ShellSelection{};
    // 异步枚举：先作废旧代（在途 worker 的回交会因代次不符被丢弃），新目录的
    // 旧行立刻作废 —— 异步期间画"正在读取…"占位，换表在 OnLoadDone 里做
    // （装饰/筛选/排序都在那一拍）。
    CustomFileListAsyncBegin(this, false, {}, 0);
    items_.clear();
    allItems_.clear();
    // 行序列也必须跟着清：它是 items_ 的投影，留着旧行会在异步枚举期间
    // 让 RowCount()/滚动算术按上一个目录的行数算（画出来是空的，滚动条却还在）。
    RebuildRows();
    contentOk_ = LoadItems();
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    // 监听目标跟着路径走；枚举不了的路径（此电脑/搜索/库）不监听。
    CustomFileListWatchRetarget(hwnd_, contentOk_ ? path_ : std::wstring());
    // 文件夹大小同样跟着路径走：换目录立刻取消上一轮扫描（大目录要几十秒，
    // 用户早走了就别算），新目录从头算。不可枚举的路径传空串 = 停。
    CustomFileListSizesRetarget(hwnd_, contentOk_ ? path_ : std::wstring());
    // 扩展列的值缓存跟着路径走：镜像整份丢掉（旧目录的路径对新目录一点用没有，
    // 留着只会让内存跟着"逛过的目录数"涨），worker 那边的按 (路径,列) 缓存保留
    // —— 回访同一个目录时可见行会立刻从缓存命中，不重读属性。
    extValues_.clear();
    extvals::Retarget(hwnd_, contentOk_ ? path_ : std::wstring());
    // 枚举不了就别用空白页盖住 shell 的内容页（此电脑/搜索/库/无权限目录）。
    if (visible_) ShowWindow(hwnd_, contentOk_ ? SW_SHOW : SW_HIDE);
    if (visible_ && contentOk_) BringToTop();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::ReloadAfterExternalChange() {
    // 行号可能整体错位：收掉编辑框（这是"取消"，内容在用户手里变化时不该替他落盘）。
    EndRenameEdit();
    // 子项缓存作废（拖进来一个文件，展开着的那几个文件夹内容已经变了），
    // 但**展开集合保留**：刷新一下把用户展开的全收起来，是最招人烦的一种"聪明"。
    customlist::TreeReload(this);
    // 保留滚动位置与选中：这是"就地增删几项"，把用户滚到一半的位置清掉，
    // 他会找不到刚拖进去（或被别人新建）的那个文件。异步化之后"剪枝 + 夹取"
    // 挪到完成回调（OnLoadDone 的 reloadKeep 分支），剪枝对象是发起时的快照。
    const std::set<std::wstring> keepSel = selectedPaths_;
    const int keepScroll = scroll_;
    CustomFileListAsyncBegin(this, true, keepSel, keepScroll);
    contentOk_ = LoadItems();
    if (!contentOk_) {
        // 目录可能刚被删/改名：完成回调不会来了，就地按旧收尾走 —— 清空本地
        // 选中并回写 shell（旧行全没了，继续"选中"只会删到不存在的路径），
        // 退回 shell 的内容页。
        const bool selChanged = !keepSel.empty();
        selectedPaths_.clear();
        scroll_ = 0;
        if (selChanged) NotifySelection();
        if (!hwnd_ || !IsWindow(hwnd_)) return;
        if (visible_) ShowWindow(hwnd_, SW_HIDE);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    // 成功：老快照留在屏幕上（不闪空白），换表与收尾都在完成回调里做。
}

namespace customlist {

void DecorateItem(CustomFileListView::Item& it, DWORD attrs, bool showExtensions) {
    // 文件夹大小由 shell 属性系统给（PKEY_Size），查询在后台线程上做，这里只放占位：
    // 结果经 kMsgCustomListSizesUpdated 回投（见 ApplyFolderSizes）。占位是**空串**
    // 而不是 "0"：还没查出来时显示 0 是谎报，用户会以为目录是空的。
    it.sizeText = it.isFolder ? L"" : FormatSize(it.sizeValue);
    it.sizeState = it.isFolder ? CustomFileListView::SizeState::Unknown
                               : CustomFileListView::SizeState::Complete;

    // 类型名与显示名都按扩展名缓存（file_type_cache.h）：一个目录通常只有十几种
    // 扩展名，逐项问 shell 是大目录枚举的主要开销。"显示名怎么算"的规则也留在
    // 那一处 —— 包括「隐藏已知文件类型的扩展名」开关的分代（键里带它）。
    ftype::Info fi;
    ftype::Resolve(it.path, it.rawName, it.isFolder, showExtensions, &fi);
    it.type = fi.type;
    it.name = fi.name;

    // 云/同步状态：**语义**由属性位判（DetectCloudState，跨机器稳定），覆盖图标
    // 只是为了"画得像资源管理器"才向 shell 借的原生位图（绘制端按需取）。
    it.cloudState = CustomFileListView::DetectCloudState(attrs);

    // 【必须是本地时间】FindNextFileW 给的 ftLastWriteTime 是 **UTC**；
    // FileTimeToSystemTime 只把 FILETIME 拆成字段、**不做时区转换**。原先直接
    // 格式化，于是"修改日期"列比 Explorer 少 8 小时（CST）—— 自绘层与 shell 的
    // 列表并排时一眼就能看出来，而且不报任何错。
    // 用 SystemTimeToTzSpecificLocalTime 而不是 FileTimeToLocalFileTime：后者拿
    // **当前**的夏令时偏移去换算所有历史时刻，跨 DST 的日期会错一小时。
    SYSTEMTIME utc{};
    SYSTEMTIME local{};
    if (FileTimeToSystemTime(&it.modified, &utc) &&
        SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
        it.dateText = FormatDate(local);
}

}  // namespace customlist
