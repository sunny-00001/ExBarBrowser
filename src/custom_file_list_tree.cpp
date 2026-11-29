// 自绘文件列表：行内展开树（实现）。类型与设计说明见 custom_file_list_tree.h。
//
// 【数据结构分三层，各自的真相只有一份】
//   expanded  —— 哪些文件夹是展开的（std::set<路径>）。唯一真相，换目录即清。
//   folders   —— 每个已枚举过的子目录的**原始**子项（未装饰）+ 展示进度 shown。
//                装饰很贵、枚举便宜，所以"枚举全部、只装饰展示得到的那些"。
//   nodes/pool—— 每次重建行序列时从头生成的**派生数据**：Node 描述一行树节点，
//                pool 是它引用的 Item 副本。它们不持有状态，随时可以丢。
//
// 【为什么不给 worker 线程】主列表的异步枚举（custom_file_list_async.h）是为
// "换目录必须立刻出画面"服务的；行内展开是用户主动点的、有 kTreeBatch 上限，
// 一帧内做完是可以接受的。代价与出路都记在 docs 的缺口表里：真要做成异步，
// 需要按 (view, path) 的代次登记表 + Loading 占位行，是独立一件事。
#include "custom_file_list_tree.h"

#include "custom_file_list_item.h"  // DecorateItem：与主列表同一份装饰口径
#include "custom_file_list_sizes.h"  // CustomFileListSizesRequest：子文件夹大小按需算
#include "icon_resolve.h"           // ico::CachedEx（图标与覆盖索引一次取回）
#include "shell_ops.h"              // GetHiddenFlags：隐藏/系统项口径与 shell 同源
#include "text_file.h"              // tf::ToExtended
#include "theme.h"
#include "ui_draw.h"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <map>
#include <set>

namespace {

using Item = CustomFileListView::Item;

// 枚举出来的裸子项。装饰（类型名/日期文本/云状态）推迟到真的要画时才做 ——
// 一个 5000 项的目录，装饰 200 行和装饰 5000 行差着一个数量级。
struct ChildRaw {
    std::wstring rawName;
    DWORD attrs = 0;
    ULONGLONG size = 0;
    FILETIME modified{};
    bool isFolder = false;
};

struct Folder {
    bool failed = false;             // 打不开（无权限 / 已删 / 不是文件系统目录）
    bool showExtensions = true;      // 装饰口径：与主列表同一次快照
    std::vector<ChildRaw> raw;       // 全部子项，已按「文件夹优先 + 名称自然序」排好
    std::vector<Item> items;         // 按需装饰，items.size() <= shown
    int shown = 0;                   // 当前展示多少行
};

struct Store {
    std::vector<customlist::Node> nodes;
    std::vector<Item> pool;
    std::map<std::wstring, Folder> folders;
    std::set<std::wstring> expanded;
};

// 按 view 指针登记（与 custom_file_list_async.h / drop.cpp 的 Registry 同范式）。
// 只在 UI 线程读写。
std::map<const CustomFileListView*, Store>& Registry() {
    static std::map<const CustomFileListView*, Store> m;
    return m;
}

Store* Find(const CustomFileListView* view) {
    const auto it = Registry().find(view);
    return it == Registry().end() ? nullptr : &it->second;
}

Store& Ensure(const CustomFileListView* view) { return Registry()[view]; }

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    const wchar_t last = dir.back();
    return (last == L'\\' || last == L'/') ? dir + name : dir + L"\\" + name;
}

// 枚举一个子目录。返回 false = 打不开。
//
// 【隐藏/系统口径必须与主列表同源】两处都用 shellops::GetHiddenFlags（同一个
// SHELLSTATE 掩码）—— 自己判属性位的表现是"父列表说 12 项、展开却有 15 行"。
bool EnumerateFolder(Folder& f, const std::wstring& dir) {
    const std::wstring pattern = JoinPath(dir, L"*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(tf::ToExtended(pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    const shellops::HiddenFlagsState hidden = shellops::GetHiddenFlags();
    f.showExtensions = hidden.showExtensions;
    std::vector<ChildRaw> raw;
    raw.reserve(64);
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (!hidden.showAllObjects && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) continue;
        if (!hidden.showSuperHidden &&
            ((fd.dwFileAttributes & (FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN)) ==
             (FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN)))
            continue;
        ChildRaw r;
        r.rawName = fd.cFileName;
        r.attrs = fd.dwFileAttributes;
        r.isFolder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        ULARGE_INTEGER size{};
        size.LowPart = fd.nFileSizeLow;
        size.HighPart = fd.nFileSizeHigh;
        r.size = size.QuadPart;
        r.modified = fd.ftLastWriteTime;
        raw.push_back(std::move(r));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    // 文件夹在前 + 名称自然序：与主列表的默认排序一致（"file2" 在 "file10" 前），
    // 用户不用重新学一套顺序。
    std::stable_sort(raw.begin(), raw.end(), [](const ChildRaw& a, const ChildRaw& b) {
        if (a.isFolder != b.isFolder) return a.isFolder;
        return StrCmpLogicalW(a.rawName.c_str(), b.rawName.c_str()) < 0;
    });
    f.raw = std::move(raw);
    f.shown = std::min(customlist::kTreeBatch, static_cast<int>(f.raw.size()));
    return true;
}

Folder& EnsureFolder(Store& st, const std::wstring& dir) {
    const auto it = st.folders.find(dir);
    if (it != st.folders.end()) return it->second;
    Folder f;
    const ULONGLONG t0 = GetTickCount64();
    f.failed = !EnumerateFolder(f, dir);
    const ULONGLONG ms = GetTickCount64() - t0;
    // 超过 30ms 就留一行：这是 UI 线程上唯一的同步枚举，回归必须看得见。
    if (ms > 30)
        LogDbg(L"[customlist] 展开枚举 %llu ms / %zu 项 path=%s", ms, f.raw.size(), dir.c_str());
    return st.folders.emplace(dir, std::move(f)).first->second;
}

// 把 items 装饰到 upto 个。**只装饰要画的那一批**：目录里有 5000 项时，
// 装饰全部是白烧（用户可能只看前 20 行）。
void DecorateUpTo(Folder& f, const std::wstring& dir, int upto) {
    upto = std::min(upto, static_cast<int>(f.raw.size()));
    while (static_cast<int>(f.items.size()) < upto) {
        const ChildRaw& r = f.raw[f.items.size()];
        Item it;
        it.rawName = r.rawName;
        it.name = r.rawName;   // DecorateItem 会用 shell 的显示名覆盖（可能去掉扩展名）
        it.path = JoinPath(dir, r.rawName);
        it.isFolder = r.isFolder;
        it.modified = r.modified;
        it.sizeValue = r.size;
        customlist::DecorateItem(it, r.attrs, f.showExtensions);
        f.items.push_back(std::move(it));
    }
}

// 重建行序列：把 dir 这个目录的子项（以及它们各自展开的子树）追加到 rows。
// 用 (dir, isFolder) 而不是 Item& 递归 —— 递归里会往 pool 追加元素，持有 Item
// 引用会在 vector 重新分配时悬垂。
void AppendFor(Store& st, const std::wstring& dir, int ownerItem, int depth,
               std::vector<customlist::Row>* rows) {
    Folder& f = EnsureFolder(st, dir);
    if (f.failed) {
        customlist::Node n;
        n.kind = customlist::NodeKind::Failed;
        n.depth = depth;
        n.ownerItem = ownerItem;
        n.dir = dir;
        customlist::Row r;
        r.kind = customlist::Row::Kind::Child;
        r.nodeIndex = static_cast<int>(st.nodes.size());
        st.nodes.push_back(std::move(n));
        rows->push_back(r);
        return;
    }
    if (f.raw.empty()) {
        customlist::Node n;
        n.kind = customlist::NodeKind::Empty;
        n.depth = depth;
        n.ownerItem = ownerItem;
        n.dir = dir;
        customlist::Row r;
        r.kind = customlist::Row::Kind::Child;
        r.nodeIndex = static_cast<int>(st.nodes.size());
        st.nodes.push_back(std::move(n));
        rows->push_back(r);
        return;
    }
    DecorateUpTo(f, dir, f.shown);
    for (int i = 0; i < f.shown && i < static_cast<int>(f.items.size()); ++i) {
        customlist::Node n;
        n.kind = customlist::NodeKind::Entry;
        n.depth = depth;
        n.ownerItem = ownerItem;
        n.expanded = f.items[static_cast<size_t>(i)].isFolder &&
                     st.expanded.count(f.items[static_cast<size_t>(i)].path) != 0;
        st.pool.push_back(f.items[static_cast<size_t>(i)]);
        n.item = static_cast<int>(st.pool.size()) - 1;
        // 【必须按值拷路径】两个理由：①递归会往 pool 追加元素，Item& 在 vector
        // 扩容后悬垂；②n 马上就要 move 进 nodes，之后 n.item 不能再用。
        // 曾经这里写的是 st.pool[r.nodeIndex] —— r.nodeIndex 是 **nodes 下标**，
        // 拿它去索引 pool 是串了两个数组：只要同一层出现过 Empty / Failed / More
        // 占位行（它们占 nodes 不占 pool），下标就错位，递归展开的是**别人的路径**，
        // 极端情况直接越界。前两层测试看着对，是因为那一层每个节点恰好都是 Entry。
        const std::wstring childPath = st.pool[static_cast<size_t>(n.item)].path;
        customlist::Row r;
        r.kind = customlist::Row::Kind::Child;
        r.nodeIndex = static_cast<int>(st.nodes.size());
        const bool recurse = n.expanded && depth < customlist::kTreeMaxDepth;
        st.nodes.push_back(std::move(n));
        rows->push_back(r);
        if (recurse) AppendFor(st, childPath, ownerItem, depth + 1, rows);
    }
    if (f.shown < static_cast<int>(f.raw.size())) {
        customlist::Node n;
        n.kind = customlist::NodeKind::More;
        n.depth = depth;
        n.ownerItem = ownerItem;
        n.dir = dir;
        n.total = static_cast<int>(f.raw.size());
        n.shown = f.shown;
        customlist::Row r;
        r.kind = customlist::Row::Kind::Child;
        r.nodeIndex = static_cast<int>(st.nodes.size());
        st.nodes.push_back(std::move(n));
        rows->push_back(r);
    }
}

// 重建行序列 + 夹取滚动 + 重绘。折叠/展开/翻批三条路都走这一处 —— 少调一个
// NormalizeScroll 的表现是"收起几十行之后滚动条还在原位，下面一片空白"。
void Refresh(CustomFileListView* view) {
    view->RebuildRows();
    view->NormalizeScroll();
    if (view->hwnd()) InvalidateRect(view->hwnd(), nullptr, FALSE);
}

}  // namespace

namespace customlist {

void TreeReset(const CustomFileListView* view) { Registry().erase(view); }

void TreeReload(const CustomFileListView* view) {
    // 只丢子项缓存，保留展开集合：外部改动（拖入/删除/下载完）之后重新枚举，
    // 但用户展开的那几个文件夹还是展开的。
    Store* st = Find(view);
    if (st) st->folders.clear();
}

void TreeBeginBuild(const CustomFileListView* view) {
    Store& st = Ensure(view);
    st.nodes.clear();
    st.pool.clear();
}

void AppendChildRows(const CustomFileListView* view, int ownerItem, const Item& it,
                     std::vector<Row>* rows) {
    if (!it.isFolder) return;
    Store& st = Ensure(view);
    // 快路径：一个都没展开（绝大多数目录）时每项只多一次 empty() 判断。
    if (st.expanded.empty()) return;
    if (st.expanded.count(it.path) == 0) return;
    AppendFor(st, it.path, ownerItem, 0, rows);
}

bool IsExpanded(const CustomFileListView* view, const std::wstring& path) {
    const Store* st = Find(view);
    return st && !st->expanded.empty() && st->expanded.count(path) != 0;
}

bool ToggleFolder(CustomFileListView* view, const std::wstring& path) {
    if (path.empty()) return false;
    Store& st = Ensure(view);
    const auto it = st.expanded.find(path);
    if (it == st.expanded.end()) {
        st.expanded.insert(path);
    } else {
        st.expanded.erase(it);
        // 收起时把这一支的子项缓存丢掉：下次展开重新读盘，不会拿着旧清单骗人。
        st.folders.erase(path);
    }
    Refresh(view);
    return true;
}

const Node* NodeAt(const CustomFileListView* view, int nodeIndex) {
    const Store* st = Find(view);
    if (!st || nodeIndex < 0 || nodeIndex >= static_cast<int>(st->nodes.size())) return nullptr;
    return &st->nodes[static_cast<size_t>(nodeIndex)];
}

const Item* NodeItem(const CustomFileListView* view, const Node& n) {
    const Store* st = Find(view);
    if (!st || n.kind != NodeKind::Entry) return nullptr;
    if (n.item < 0 || n.item >= static_cast<int>(st->pool.size())) return nullptr;
    return &st->pool[static_cast<size_t>(n.item)];
}

std::wstring TreeNodePath(const CustomFileListView* view, int nodeIndex) {
    const Node* n = NodeAt(view, nodeIndex);
    if (!n || n->kind != NodeKind::Entry) return std::wstring();
    const Item* it = NodeItem(view, *n);
    return it ? it->path : std::wstring();
}

int ChevronRowAt(const CustomFileListView& view, const Theme& t, POINT pt) {
    // 非详细信息档没有列头（HeaderHeight() == 0），也没有折叠按钮：网格档的
    // RowFromPoint 按格子行反算，不挡住就会在图标视图里命中一个看不见的按钮。
    if (view.HeaderHeight() <= 0) return -1;
    const int row = view.RowFromPoint(pt);
    if (row < 0) return -1;
    const Row& r = view.RowAt(row);
    int shift = 0;
    if (r.kind == Row::Kind::Child) {
        const Node* n = NodeAt(&view, r.nodeIndex);
        if (!n || n->kind != NodeKind::Entry) return -1;
        const Item* it = NodeItem(&view, *n);
        if (!it || !it->isFolder) return -1;
        shift = TreeShift(t, n->depth);
    } else if (r.kind == Row::Kind::Item) {
        if (r.itemIndex < 0 || r.itemIndex >= static_cast<int>(view.itemCount())) return -1;
        if (!view.ItemAt(r.itemIndex).isFolder) return -1;
        shift = TreeShift(t, -1);
    } else {
        return -1;
    }
    int x0 = 0;
    int x1 = 0;
    TreeChevronSpan(view.Columns()[CustomFileListView::kName].left, view.TextPadding(),
                    t.S(kTreeSlot96), shift, &x0, &x1);
    return (pt.x >= x0 && pt.x < x1) ? row : -1;
}

bool ClickTreeNode(CustomFileListView* view, int row) {
    if (!view || row < 0) return false;
    const Row& r = view->RowAt(row);
    if (r.kind != Row::Kind::Child) return false;
    Store* st = Find(view);
    if (!st || r.nodeIndex < 0 || r.nodeIndex >= static_cast<int>(st->nodes.size())) return false;
    const Node n = st->nodes[static_cast<size_t>(r.nodeIndex)];   // 值拷贝：下面会重建行序列
    if (n.kind == NodeKind::More) {
        const auto fit = st->folders.find(n.dir);
        if (fit != st->folders.end()) {
            fit->second.shown =
                std::min(fit->second.shown + kTreeBatch, static_cast<int>(fit->second.raw.size()));
            Refresh(view);
        }
        return true;
    }
    if (n.kind == NodeKind::Entry) {
        const Item* it = NodeItem(view, n);
        if (!it) return true;
        const std::wstring path = it->path;
        if (it->isFolder) ToggleFolder(view, path);
    }
    return true;
}

bool HandleTreeRowClick(CustomFileListView& view, const Theme& t, int row, POINT pt) {
    const Row& r = view.RowAt(row);
    if (r.kind == Row::Kind::Child) {
        (void)ClickTreeNode(&view, row);
        return true;
    }
    if (r.kind != Row::Kind::Item) return false;
    if (ChevronRowAt(view, t, pt) < 0) return false;
    if (r.itemIndex < 0 || r.itemIndex >= static_cast<int>(view.itemCount())) return false;
    (void)ToggleFolder(&view, view.ItemAt(r.itemIndex).path);
    return true;
}

void PaintNodeRow(HDC dc, const Theme& t, const CustomFileListView& view, const Node& n,
                  const RECT& row, const std::vector<RECT>& cols,
                  const RECT& idxCell, bool hovered) {
    const int pad = view.TextPadding();
    const int iconPx = t.iconSmall();
    const int chevPx = t.iconChevron();
    const int slot = t.S(kTreeSlot96);
    // 缩进：depth 0（第一层子项）缩一格，与父行的图标错开；父行自己不动。
    const int shift = TreeShift(t, n.depth);
    const int nameLeft = cols[CustomFileListView::kName].left + shift;
    const int nameRight = cols[CustomFileListView::kName].right;
    const int cy = (row.top + row.bottom) / 2;

    // 子项行不参与 shell 选中（它在别的目录里，shell 装不下这个语义），
    // 所以底色只有"悬停"和"拖拽落点"两档 —— 落点用 selSolid（与主列表同一档），
    // 否则拖到子项文件夹上时整片没有反馈，用户不知道会落到哪儿。
    const Item* it = NodeItem(&view, n);
    const bool dropTarget =
        it && !view.dropHighlight().empty() && view.dropHighlight() == it->path;
    COLORREF bg = SurfaceBackgroundFill(t, t.bg);
    COLORREF fg = t.text;
    if (dropTarget) {
        bg = t.selSolid;
        fg = ui::EnsureContrast(t.selSolidFg, bg, 4.5);
    } else if (hovered) {
        bg = t.listHot;
        fg = ui::EnsureContrast(t.text, bg, 4.5);
    }
    ui::FillRectColor(dc, row, bg);

    // 横向滚动：与主列表同一个口径 —— 列区裁到序号列右侧。子项行也吃同一份
    // Columns() 偏移，不裁的话横滚之后子项的名称会滑到行号上面去。
    RECT client{};
    if (view.hwnd()) GetClientRect(view.hwnd(), &client);
    const int savedDc = SaveDC(dc);
    IntersectClipRect(dc, idxCell.right, row.top, client.right, row.bottom);

    const UINT leftFmt = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;

    // ---- 占位行：空目录 / 打不开 / 还有更多 ----
    if (n.kind != NodeKind::Entry) {
        std::wstring text;
        switch (n.kind) {
            case NodeKind::Empty:  text = L"（空文件夹）"; break;
            case NodeKind::Failed: text = L"（无法读取此文件夹）"; break;
            case NodeKind::More: {
                wchar_t buf[96];
                swprintf(buf, 96, L"显示更多（共 %d 项，已显示 %d 项）", n.total, n.shown);
                text = buf;
                break;
            }
            default: break;
        }
        const RECT tr{nameLeft + pad + slot, row.top, nameRight - pad, row.bottom};
        ui::DrawTextRow(dc, t.font, text, tr, t.sub, leftFmt);
        RestoreDC(dc, savedDc);
        return;
    }


    // 折叠按钮：文件夹才画。文件行同样占着这个槽（不画），于是展开/收起时
    // 整列横向一动不动 —— 这正是"每行都预留槽"的全部理由。
    // 走 ui::DrawChevron：与顶层行、分组头、面包屑同一个入口、同一个颜色令牌。
    if (it->isFolder) {
        int x0 = 0;
        int x1 = 0;
        TreeChevronSpan(cols[CustomFileListView::kName].left, pad, slot, shift, &x0, &x1);
        ui::DrawChevron(dc, (x0 + x1) / 2, cy, chevPx, hovered ? t.text : t.chevron,
                        n.expanded ? 1 : 0);
    }

    int overlayIndex = 0;
    HICON icon = ico::CachedEx(it->path, true, &overlayIndex);
    if (icon)
        ui::DrawIconVCentered(dc, icon, nameLeft + pad + slot, row.top, row.bottom, iconPx);

    RECT nameRect{nameLeft + pad * 2 + slot + iconPx, row.top, nameRight - pad, row.bottom};
    ui::DrawTextRow(dc, t.font, it->name, nameRect, fg, leftFmt);

    const auto cellRect = [&cols, &row](size_t c) {
        return RECT{cols[c].left, row.top, cols[c].right, row.bottom};
    };
    RECT dateRect = cellRect(CustomFileListView::kDate);
    dateRect.left += pad;
    dateRect.right -= pad;
    ui::DrawTextRow(dc, t.font, it->dateText, dateRect, fg, leftFmt);

    RECT typeRect = cellRect(CustomFileListView::kType);
    typeRect.left += pad;
    typeRect.right -= pad;
    ui::DrawTextRow(dc, t.font, it->type, typeRect, fg, leftFmt);

    RECT sizeRect = cellRect(CustomFileListView::kSize);
    sizeRect.left += pad;
    sizeRect.right -= pad;
    // 文件夹大小与主列表一样按需算（只算看得见的行）。
    if (it->isFolder && it->sizeState == CustomFileListView::SizeState::Unknown)
        CustomFileListSizesRequest(view.hwnd(), it->path);
    // 左对齐：与主列表同一口径（见 custom_file_list_paint.cpp 的大小列）。
    ui::DrawTextRow(dc, t.font, it->sizeText, sizeRect, fg, leftFmt);

    // 序号列与状态列**故意留空**：序号是"本目录排序后的第几项"，子项不是本目录
    // 的项，编个号就是谎报；状态列的图标要问同步引擎"这个路径归不归我管"，
    // 子项不在当前目录的上下文里，问了也答不准（见 docs 的缺口表）。
    (void)idxCell;
    (void)overlayIndex;
    RestoreDC(dc, savedDc);
}

}  // namespace customlist
