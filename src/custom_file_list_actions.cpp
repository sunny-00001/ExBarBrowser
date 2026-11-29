// 自绘文件列表：排序、命中、选择、打开、鼠标动作。
// 与绘制共用 Columns()/Scroll()/VisibleRows()，保证"看到的行"就是"点到的行"。
// 「把目录枚举成 items_」那一半在 custom_file_list_load.cpp（切分口径见那个文件头）。
#include "custom_file_list.h"

#include "custom_file_list_grid.h"  // 网格档的命中（与绘制共用 GridLayout）
#include "custom_file_list_tree.h"  // 行内展开：chevron 命中、子项行点击
#include "parallel_sort.h"  // 并行稳定排序（比较器不变，输出逐字节相同）
#include "str.h"
#include "text_file.h"  // tf::IsDirectory（打开 .lnk 目标时用）

#include <algorithm>
#include <cwctype>

namespace {

std::wstring ExtOfName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return std::wstring();
    if (slash != std::wstring::npos && dot < slash) return std::wstring();
    std::wstring e = path.substr(dot);
    for (wchar_t& c : e) c = static_cast<wchar_t>(towlower(c));
    return e;
}

// 解析 .lnk 目标路径；失败返回 false。IShellLinkW 的 GetPath 对文件系统快捷方式
// 给真实目标（可能含环境变量/相对路径，由 shell 自己解析）。
bool ResolveLinkTarget(const std::wstring& lnk, std::wstring& out) {
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, reinterpret_cast<void**>(&link))))
        return false;
    // .lnk 的载入在 IPersistFile 上，不在 IShellLinkW 上。
    ComPtr<IPersistFile> persist;
    if (FAILED(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&persist))))
        return false;
    // IPersistFile 是 shell COM，必须喂裸路径：\\?\ 前缀 shell 不认（本项目已实证
    // SHGetFileInfo 系列全部返回 0），ToExtended 只用于 CreateFileW 那类 Win32 文件 API。
    if (FAILED(persist->Load(lnk.c_str(), STGM_READ))) return false;
    wchar_t buf[MAX_PATH * 2]{};
    WIN32_FIND_DATAW wfd{};
    if (FAILED(link->GetPath(buf, static_cast<int>(std::size(buf)), &wfd, SLGP_RAWPATH)))
        return false;
    out = buf;
    return !out.empty();
}

}  // namespace

int CustomFileListView::IndexOfPath(const std::wstring& path) const {
    for (size_t i = 0; i < items_.size(); ++i)
        if (items_[i].path == path) return static_cast<int>(i);
    return -1;
}

void CustomFileListView::SortItems() {
    // 一列内的比较口径（自然序 / 文件时间 / 数值），主键与次键共用，避免两套真相。
    // 捕获 this 是为了扩展列：它的值不在 Item 里（见 custom_file_list_extcol_values.cpp）。
    auto cmpOne = [this](int col, const Item& a, const Item& b) -> int {
        switch (col) {
            case kName:
                // StrCmpLogicalW：资源管理器里 "file2" 排在 "file10" 前。
                return StrCmpLogicalW(a.name.c_str(), b.name.c_str());
            case kDate:
                return CompareFileTime(&a.modified, &b.modified);
            case kType:
                return StrCmpLogicalW(a.type.c_str(), b.type.c_str());
            case kSize:
                return a.sizeValue < b.sizeValue ? -1 : (a.sizeValue > b.sizeValue ? 1 : 0);
            case kStatus:
                // 状态列排序：按**语义分段**（Item::cloudState，属性位判）而不是
                // shell 覆盖索引 —— 索引是"第几个已注册的 handler"，跨机器、跨云盘
                // 都不稳定，按它排出来的分组与用户看到的图标对不上（本机 ov=4 是
                // 云朵，换台机器可能是别的）。同段由末位名称兜底。
                //
                // 【这里**故意**不用 EffectiveCloud】比较器必须是纯函数：探针是后台
                // 线程在补答案的，排序途中答上来会让同一个元素两次比较得出不同结果
                // （非传递比较 = std::sort 未定义行为，实测可崩）。而且"同步中/出错"
                // 本身是瞬时态，不适合当排序主键 —— 资源管理器也只按可用性排。
                // 绘制/筛选/提示用合成值，排序用稳定值，这是有意的分工。
                return static_cast<int>(a.cloudState) < static_cast<int>(b.cloudState)
                           ? -1
                           : (static_cast<int>(a.cloudState) > static_cast<int>(b.cloudState)
                                  ? 1
                                  : 0);
            default:
                // 扩展列（逻辑列 5+i）：按**已解析文本**比。文本是 ISO 化的日期、
                // 十进制数值、或多值拼串，StrCmpLogicalW 对这些都给正确顺序
                // （"9" < "10"、ISO 文本序 = 时间序）。没取到值的按空串参与，
                // 所以排完一批会重排一次，逐步收敛（见 ApplyExtValues）。
                if (col >= kColumnCount)
                    return StrCmpLogicalW(ExtValue(a.path, col - kColumnCount).c_str(),
                                          ExtValue(b.path, col - kColumnCount).c_str());
                return 0;
        }
    };
    // 并行稳定排序：比较器与 std::stable_sort 完全一致，输出逐字节相同
    // （理由与实测见 parallel_sort.h）。大目录这一拍原本是 UI 线程上最大的单点
    // 阻塞：23080 项 170 ms，其中 165 ms 是 StrCmpLogicalW 本身（换成 wcscmp 后
    // 同一目录只剩 5 ms —— 所以瓶颈在比较器，不在元素搬移，搬移是 move）。
    par::StableSort(items_.data(), items_.size(), [&](const Item& a, const Item& b) {
        // 文件夹永远在文件前面（与资源管理器详细信息一致），不随升降序翻转。
        if (a.isFolder != b.isFolder) return a.isFolder;
        int cmp = cmpOne(sortCol_, a, b);
        if (cmp != 0) return sortAsc_ ? cmp < 0 : cmp > 0;
        // 主键相等才轮到次键，严格按 Shift 点击追加的先后顺序。
        for (int k = 0; k < sortExtraCount_; ++k) {
            cmp = cmpOne(sortExtraCols_[k], a, b);
            if (cmp != 0) return sortExtraAsc_[k] ? cmp < 0 : cmp > 0;
        }
        // 全相等时按名称升序兜底：否则同大小/同日期的一组行保留枚举原始顺序，
        // 看起来像排序没生效。这里固定升序，不跟主键方向翻转。
        return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
    });
    // 排序改了，行序列（分组头插在哪）必须跟着重建 —— 分组的组序就是
    // "排序后首次出现的顺序"（见 custom_file_list_rows.cpp），所以这两步
    // 是一件事的两半，任何一处单独调都会得到错位的结果。
    RebuildRows();
    // 主键是扩展列时预热整个目录：只靠"看得见的行按需取"永远只有一屏有值，
    // 那样排出来的顺序毫无意义。内建列时这一句直接返回（sortCol_ < 5）。
    PrefetchExtSortValues();
}

void CustomFileListView::NormalizeScroll() {
    const int maxScroll = std::max(0, RowCount() - VisibleRows());
    scroll_ = std::min(std::max(scroll_, 0), maxScroll);
}

void CustomFileListView::ScrollRowIntoView(int idx) {
    // idx 是 items_ 下标（焦点项），换行下标再算可见性：分组开启后两者不等。
    const int row = RowOfItem(idx);
    if (row < 0) return;
    const int maxScroll = std::max(0, RowCount() - VisibleRows());
    if (row < scroll_) scroll_ = row;
    if (row >= scroll_ + VisibleRows()) scroll_ = row - VisibleRows() + 1;
    scroll_ = std::min(std::max(scroll_, 0), maxScroll);
}

int CustomFileListView::ItemFromPoint(POINT pt) const {
    // 网格档：一个物理行有多个项，必须按列反算，不能只用 RowFromPoint 的行首项。
    if (viewMode_ != 5 && hwnd_ && IsWindow(hwnd_)) {
        // 与 RowFromPoint 同口径：滚动条带子里不命中格子，否则 hover 会
        // 落在最后一列上（点击已被前面的滚动条分支拦下，这里只影响悬停）。
        if (NeedsScrollbar() && pt.x >= Scroll().x) return -1;
        const auto g = customlist::LayoutForMode(viewMode_, theme_.dpi, ContentWidth());
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        int item = -1;
        if (!customlist::GridItemAt(g, pt, rc.left, HeaderHeight(), scroll_, ContentWidth(),
                                    static_cast<int>(items_.size()), &item, nullptr, nullptr))
            return -1;
        return item;
    }
    // 点在分组头上时返回 -1（不是"某项"）：调用方（选中/打开/右键）都该当空白处理，
    // 只有 OnLButtonDown 需要区分"分组头"与"空白"，它走 RowFromPoint。
    return ItemFromRow(RowFromPoint(pt));
}

int CustomFileListView::ColumnFromPoint(POINT pt) const {
    if (pt.y < 0 || pt.y >= HeaderHeight()) return -1;
    const auto cols = Columns();
    for (size_t i = 0; i < cols.size(); ++i)
        if (pt.x >= cols[i].left && pt.x < cols[i].right) return static_cast<int>(i);
    return -1;
}

void CustomFileListView::SelectAt(int idx, bool ctrl, bool shift) {
    if (idx < 0 || idx >= static_cast<int>(items_.size())) return;
    const std::wstring path = items_[static_cast<size_t>(idx)].path;
    const int anchor = anchorPath_.empty() ? -1 : IndexOfPath(anchorPath_);
    // 【Ctrl+Shift 必须是"在已有选中之上追加一段"】以前先判 shift 再判 ctrl，
    // Ctrl+Shift 落进 shift 分支并**先清空**，于是"Ctrl 点几个再 Shift 扩范围"
    // 会丢掉前一批 —— 这正是多选最常见的手势。所以这里先处理 shift，再看 ctrl：
    // 有 ctrl 就不清空（并保留锚点），只有纯 shift 才重置成单段区间。
    if (shift && anchor >= 0) {
        if (!ctrl) selectedPaths_.clear();
        // 区间形状由几何层决定：网格档是矩形，详细信息档是线性区间。
        const auto g = customlist::LayoutForMode(viewMode_, theme_.dpi, ContentWidth());
        for (int i : customlist::RangeIndices(g, anchor, idx, static_cast<int>(items_.size())))
            selectedPaths_.insert(items_[static_cast<size_t>(i)].path);
    } else if (shift) {
        selectedPaths_.clear();
        selectedPaths_.insert(path);
        anchorPath_ = path;
    } else if (ctrl) {
        if (selectedPaths_.count(path))
            selectedPaths_.erase(path);
        else
            selectedPaths_.insert(path);
        anchorPath_ = path;
    } else {
        selectedPaths_.clear();
        selectedPaths_.insert(path);
        anchorPath_ = path;
    }
    focusPath_ = path;
    NotifySelection();
    if (activateFn_) activateFn_();
    if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}

void CustomFileListView::OpenItem(int idx) {
    if (idx < 0 || idx >= static_cast<int>(items_.size())) return;
    // 【必须先取值再重入】SetPath 会 items_.clear() 再重建 items_，任何指向
    // items_[idx] 的引用在 SetPath 返回时已经悬空。以前这里先拿 `const Item& it`，
    // 再 `SetPath(it.path)`、`navFn_(it.path)` —— 第二次读的是重建后 items_[idx]
    // （子目录里的另一项）的路径：双击文件夹进去的同时，NavigateInPane 把那个
    // 文件当目标 ShellExecute 打开了。症状就是"双击文件夹，瞬间打开里面的文件"。
    // 现在按值取出交给 OpenPath，那条路径上再也拿不到 items_ 的引用。
    OpenPath(items_[static_cast<size_t>(idx)].path, items_[static_cast<size_t>(idx)].isFolder);
}

void CustomFileListView::OpenPath(std::wstring path, bool isFolder) {
    if (path.empty()) return;
    if (isFolder) {
        // 先刷新自绘层，避免等 shell 导航时看起来"双击没反应"；
        // NavFn 交给 App 走正式导航（压历史、地址栏、shell 视图同步）。
        SetPath(path);
        if (navFn_) (void)navFn_(path);
        return;
    }
    // ShellExecuteW 是 shell API，必须喂裸路径：tf::ToExtended 的 \\?\ 前缀 shell 不认
    // （本项目已实证 SHGetFileInfo 系列全返回 0），普通文件双击会因此打不开。
    // ToExtended 只用于 CreateFileW / FindFirstFileW 那类 Win32 文件 API。
    // 指向文件夹的 .lnk：在应用内导航过去，而不是甩给系统 Explorer（独立进程
    // 文件浏览器的连贯体验）。解析失败/目标是文件则照常 ShellExecute。
    if (str::IEquals(ExtOfName(path), L".lnk")) {
        std::wstring target;
        if (ResolveLinkTarget(path, target) && tf::IsDirectory(target)) {
            SetPath(target);
            if (navFn_) (void)navFn_(target);
            return;
        }
    }
    const HINSTANCE r =
        ShellExecuteW(hwnd_, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    // ShellExecuteW 失败返回值 <= 32（SE_ERR_*），以前 (void) 丢弃导致
    // "双击没反应"无从排查。至少留一条日志，用户/诊断能区分"没关联程序"与"文件已删"。
    if (reinterpret_cast<INT_PTR>(r) <= 32)
        LogDbg(L"[customlist] 打开失败 path=%s code=%d", path.c_str(),
               static_cast<int>(reinterpret_cast<INT_PTR>(r)));
}
