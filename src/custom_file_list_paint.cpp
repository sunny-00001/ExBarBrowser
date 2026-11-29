// 自绘文件列表：绘制。全部走 ui_draw.h 的唯一原语，颜色/字体/尺寸只取 Theme。
// 列矩形与滚动几何由 Columns()/Scroll() 提供，与命中检测共用同一份结果。
#include "custom_file_list.h"

#include "cloud_status_icon.h"  // 状态列图标：系统属性配图（非自绘）
#include "config.h"
#include "custom_file_list_async.h"  // CustomFileListLoading：加载占位
#include "custom_file_list_grid.h"   // 网格档的几何（与命中共用同一份）
#include "custom_file_list_sizes.h"  // CustomFileListSizesRequest：文件夹大小按需计算
#include "custom_file_list_tree.h"   // 行内展开：子项行的绘制与折叠按钮几何
#include "icon_resolve.h"
#include "str.h"
#include "ui_draw.h"
#include "view_stats.h"

#include <cstdio>

namespace {

// shell 把「快捷方式角标」给这三类扩展名（.lnk 文件快捷方式 / .url 网页快捷方式 /
// .pif DOS 快捷方式）。判扩展名而不是属性位：这三类没有专属属性位，shell 自己也是
// 按扩展名挑角标的。只用于"要不要把覆盖位图画进状态列"这一个决定 —— 它的角标是
// 快捷方式箭头（类型标记），不是同步状态，画进去会让人以为"同步中"。
bool IsShortcutName(const std::wstring& name) {
    const size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    const wchar_t* ext = name.c_str() + dot;
    return StrCmpIW(ext, L".lnk") == 0 || StrCmpIW(ext, L".url") == 0 ||
           StrCmpIW(ext, L".pif") == 0;
}

// 状态列原来有一份"语义 → 文字颜色"的映射（CloudInk）。用户要求这一列**只画图标**，
// 文字整段删掉之后它就没有调用方了 —— 一并删除，别留死代码。

// 语义 → provider 状态值 → **系统图标**。
//
// 【为什么不自己画】上一版把每一档映射成一个字体字形（Segoe Fluent Icons 的
// E753/E73E/…），等于拿码位去模仿资源管理器的图标 —— 形状、描边、光学尺寸都
// 对不上，换主题也不跟。现在只做"语义档 → 状态值"这一步，图形由属性系统给：
// cloudsync::StatusIconForState 内部问 System.StorageProviderState 的枚举配图
// （实测就是 imageres.dll,-1404/-1400/-1405/-1401/-1402/-1403，与资源管理器状态列
// 同一批）。系统换图标这里自动跟着换，代码里没有任何一个资源号。
//
// 【这只是第三档兜底】探针还没答上来（第一帧）才走这里。答上来之后用快照里的
// iconRefs —— 那是 provider 自己的图标（WPS 的"冲突/上传失败"就是那条）。
unsigned ProviderStateOf(CustomFileListView::CloudState s) {
    switch (s) {
        case CustomFileListView::CloudState::OnlineOnly: return cloudsync::kStateOnlineOnly;
        case CustomFileListView::CloudState::Available:  return cloudsync::kStateAvailable;
        case CustomFileListView::CloudState::Pinned:     return cloudsync::kStatePinned;
        case CustomFileListView::CloudState::Syncing:    return cloudsync::kStateSyncing;
        case CustomFileListView::CloudState::Error:      return cloudsync::kStateError;
        // 已排除（9 = "已排除(未同步)"）在属性架构里**没有配图** —— 资源管理器这一档
        // 的图来自 provider 自己的自定义状态（见快照的 iconRefs）。兜底档给 9 就是
        // "没有图"，别再拿警告三角冒充。
        case CustomFileListView::CloudState::Excluded:   return cloudsync::kStateExcluded;
        default:                                         return 0;
    }
}

}  // namespace

void CustomFileListView::Paint(HDC dc, const RECT& rc) {
    // 整窗底 = 行底（theme_.bg）。**不要用 listBg**：那是下拉列表底，
    // 深色下比文件列表底亮一档，铺在这里会让行区之外的空白露成另一种颜色。
    ui::FillRectColor(dc, rc, SurfaceBackgroundFill(theme_, theme_.bg));
    if (viewMode_ == 5) {
        PaintHeader(dc, rc);
        PaintRows(dc, rc);
    } else {
        PaintGridView(dc, rc);
    }
    // 就地改名的编辑框边框。**只能在这里画**：编辑框是子窗口，本窗口带
    // WS_CLIPCHILDREN（子窗口内腔轮不到父窗口画），而那 1px 边框又不在子窗口里。
    // 颜色取 `theme_.text`：浅色近黑、深色近白，随主题反转 —— Explorer / DOpus
    // 的改名框都是一条**强边框**；`editBorder` 是输入框常态的淡边，浅色下几乎看不见。
    if (renameEdit_ && renameRect_.right > renameRect_.left)
        ui::FrameRectColor(dc, renameRect_, theme_.text);
    if (NeedsScrollbar() || NeedsHScrollbar()) PaintScrollbar(dc, rc);
    // tooltip 随 hover/滚动/列宽变化重建：这些都触发本窗口重绘，统一在这里收口。
    RebuildTooltip();
    // 空目录占位：否则"空文件夹"和"枚举失败"长得一模一样，都是纯底色。
    // 枚举失败（contentOk_ == false）时窗口本身是隐藏的，不会走到这里。
    if (items_.empty() && contentOk_) {
        // 区分三种空态：加载中 / 真·空目录 / 筛选后全空。异步枚举在途时 items_
        // 还是空表（换目录先清行），显示"正在读取…"，否则用户以为目录空了；
        // 筛选后全空则提示清除筛选。
        bool anyFilter = !nameFilter_.empty();
        for (int b : filterBucket_) anyFilter = anyFilter || b >= 0;
        const wchar_t* hint =
            CustomFileListLoading(this) ? L"正在读取…"
            : anyFilter                 ? L"没有匹配的项目（清除筛选）"
                                        : L"此文件夹为空";
        const RECT area{rc.left, rc.top + HeaderHeight(), rc.right, rc.bottom};
        ui::DrawTextRow(dc, theme_.font, hint, area, theme_.sub,
                        DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    // 框选矩形画在最上层：半透明底 + 1px accent 边（GDI 没有 alpha，
    // 这里用 accent 描边就够辨认，填色会盖住行文字）。
    if (marquee_) {
        const RECT m = MarqueeRect();
        if (m.right > m.left && m.bottom > m.top)
            ui::FrameRectColor(dc, m, theme_.accent);
    }
}

void CustomFileListView::PaintRows(HDC dc, const RECT& rc) {
    const auto cols = Columns();
    const RECT idxCol = IndexColumnRect();
    const int rh = RowHeight();
    const int pad = TextPadding();
    const int first = scroll_;
    const int last = std::min(RowCount(), first + VisibleRows() + 1);
    const int iconPx = theme_.iconSmall();
    // 列区右界：让出纵向滚动条（它画在行之上，列文字不许伸到它下面）。
    const int clipRight = static_cast<int>(rc.right) - (NeedsScrollbar() ? Scroll().width : 0);
    for (int i = first; i < last; ++i) {
        const customlist::Row& r = rows_[static_cast<size_t>(i)];
        const int y = rc.top + HeaderHeight() + (i - first) * rh;
        const RECT row{rc.left, y, rc.right, std::min(y + rh, static_cast<int>(rc.bottom))};
        if (row.bottom <= row.top) break;

        // ---- 分组头 ----
        //
        // 与行同高（RowHeight）不是偷懒：RowFromPoint 用 `(pt.y - HeaderHeight()) / RowHeight()`
        // 直接算行号，行高一旦不一致，命中的行与看到的行会错位。要做异高就得先把
        // 行几何改成前缀和，那是另一件事。
        if (r.kind == customlist::Row::Kind::GroupHeader) {
            if (r.groupIndex < 0 || r.groupIndex >= static_cast<int>(groups_.size())) continue;
            const customlist::Group& g = groups_[static_cast<size_t>(r.groupIndex)];
            // 底色用 bar（比 bg 高/低一档）：深色下是 #202020 vs #191919，浅色下同样
            // 是"淡一档"，两个主题都能看出这是一条分隔，而不是某一行的选中态。
            ui::FillRectColor(dc, row, BarBackgroundFill(theme_));
            ui::FillRectColor(dc, RECT{row.left, row.top, row.right, row.top + 1}, theme_.line);
            // 折叠箭头：收起来时指向右（内容在右边被收起），展开时指向下。
            // 走 ui::DrawChevron —— 与面包屑、弹层展开器、顶层文件夹行同一个绘制入口，
            // 颜色也统一取 theme_.chevron（"折叠符是控件、不是内容"）。
            ui::DrawChevron(dc, row.left + pad + iconPx / 2, (row.top + row.bottom) / 2,
                            theme_.iconChevron(), theme_.chevron, g.collapsed ? 0 : 1);
            // 标签 + 项数。项数照实报（折叠时也是全量），否则用户不知道收起来了多少。
            wchar_t count[32];
            swprintf(count, 32, L"  (%d)", g.count);
            RECT textRect{row.left + pad * 2 + iconPx, row.top, row.right - pad, row.bottom};
            ui::DrawTextRow(dc, theme_.font, g.label + count, textRect, theme_.text,
                            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            continue;
        }

        // ---- 展开出来的子项行 / 占位行 ----
        //
        // 与顶层项同高（RowFromPoint 用整数除法算行号，行高不一致就错位）。
        // 底色/文字/图标全交给 PaintNodeRow：子项行的列几何与顶层项共用同一份
        // Columns()，没有第二套算术。
        if (r.kind == customlist::Row::Kind::Child) {
            const customlist::Node* node = customlist::NodeAt(this, r.nodeIndex);
            if (!node) continue;
            const bool hovered =
                !hoverPath_.empty() && hoverPath_ == customlist::TreeNodePath(this, r.nodeIndex);
            customlist::PaintNodeRow(dc, theme_, *this, *node, row, cols, idxCol, hovered);
            continue;
        }

        const Item& it = items_[static_cast<size_t>(r.itemIndex)];
        const bool selected = selectedPaths_.count(it.path) != 0;
        const bool hovered = it.path == hoverPath_;
        // 拖拽落点优先于选中/悬停：用户正在拖东西，需要一眼确认"会放进这个文件夹"。
        const bool dropTarget = !dropHighlight_.empty() && it.path == dropHighlight_;
        // Explorer 深色文件列表底实测 #191919，与视图底令牌同值（Theme::bg）；
        // listBg(#202020) 是"下拉列表底"令牌，不是文件列表底 —— 用错会整体亮一档。
        // 普通行底色走统一判据：深色+材质刷黑透真材质，浅色+材质画自绘材质。
        // 选中/悬停/落点下面会覆盖成实色令牌，保持可见反馈。
        COLORREF bg = SurfaceBackgroundFill(theme_, theme_.bg);
        COLORREF fg = theme_.text;
        if (dropTarget) {
            bg = theme_.selSolid;
            fg = ui::EnsureContrast(theme_.selSolidFg, bg, 4.5);
        } else if (selected) {
            // Explorer 对照（本机深色模式实测）：浅色选中 = #CCE8FF 淡蓝；
            // 深色选中 = #333333 灰（文字 #DEDEDE），不是亮蓝 —— UIA 选中一行后
            // PrintWindow 逐像素采样的结果。listHot(#353535) 是最接近的现成令牌；
            // 聚焦/失焦都用这一档（pressed #2E2E2E 比实测暗 5 级，已弃用）。
            if (theme_.dark)
                bg = theme_.listHot;
            else
                bg = hasFocus_ ? theme_.listSel : theme_.listHot;
            fg = ui::EnsureContrast(theme_.text, bg, 4.5);
        } else if (hovered) {
            bg = theme_.listHot;
            fg = ui::EnsureContrast(theme_.text, bg, 4.5);
        }
        ui::FillRectColor(dc, row, bg);
        // 焦点框不因选中而消失（与网格档同判据）：选中底色在材质下会被冲淡，
        // 只靠底色判断"键盘焦点在哪"太弱；资源管理器详细信息档也是焦点项带框。
        if (it.path == focusPath_) ui::FrameRectColor(dc, row, theme_.accent);

        // 固定序号列：当前排序/筛选后的显示序（1-based），不是文件属性。
        // 用 itemIndex 而不是行下标 i：分组头也占一行，用 i 的话每个组头都会让
        // 序号凭空跳 1；而 itemIndex 是"排序后第几项"，折叠/展开都不会变。
        wchar_t ordinal[16];
        swprintf(ordinal, 16, L"%d", r.itemIndex + 1);
        ui::DrawTextRow(dc, theme_.font, ordinal,
                        RECT{idxCol.left, row.top, idxCol.right, row.bottom}, theme_.sub,
                        DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        // ---- 横向滚动：列区裁到序号列右侧 ----
        // 序号列是**冻结**的（不随横滚移动），列从它下面滑过去时不能盖住行号。
        // 没有这道裁剪，滚一格行号就被名称列的文字压掉一半 —— 这正是"冻结列"
        // 必须有裁剪才能成立的原因。行底/焦点框在裁剪之前画，仍覆盖整行。
        const int savedDc = SaveDC(dc);
        IntersectClipRect(dc, idxCol.right, row.top, clipRight, row.bottom);

        // 折叠按钮槽：**每一行都占着它**（文件行只是不画箭头）。展开/收起时
        // 整列横向一动不动，用户的眼睛不用重新找列 —— 这是 Pulse 的做法，也是
        // "点一下整列跳一格"最容易挨骂的地方。顶层项的 shift 是 0（不缩进）。
        const int slot = theme_.S(customlist::kTreeSlot96);
        const int chevPx = theme_.iconChevron();
        if (it.isFolder) {
            int x0 = 0;
            int x1 = 0;
            customlist::TreeChevronSpan(cols[kName].left, pad, slot, 0, &x0, &x1);
            const int ccx = (x0 + x1) / 2;
            const int ccy = (row.top + row.bottom) / 2;
            const bool expanded = customlist::IsExpanded(this, it.path);
            // 走 ui::DrawChevron：方向语义（0=右 / 1=下）只在那一个函数里定义，
            // 绘制层不再自己挑 ChevronRight / ChevronDown。
            ui::DrawChevron(dc, ccx, ccy, chevPx, hovered ? theme_.text : theme_.chevron,
                            expanded ? 1 : 0);
        }

        // 名称列图标与覆盖索引一次取回：CachedEx 内部是同一次 SHGetFileInfo
        // （加 SHGFI_OVERLAYINDEX 只多 0.37 ms/项）。**不再在加载期对全目录逐项
        // 取图标** —— 那是 42.9 ms/项的冷调用，几十项就是几百毫秒的 UI 冻结。
        int overlayIndex = 0;
        HICON icon = ico::CachedEx(it.path, true, &overlayIndex);
        if (icon)
            ui::DrawIconVCentered(dc, icon, cols[kName].left + pad + slot, row.top, row.bottom,
                                  iconPx);

        // 列矩形是「整列高」（命中检测用），单元格文字必须裁到本行内 ——
        // 否则 DT_VCENTER 会把每一行的文字都放到该列的垂直中点，几十行叠成一条黑带。
        const auto cellRect = [&cols, &row](size_t c) {
            return RECT{cols[c].left, row.top, cols[c].right, row.bottom};
        };

        const UINT leftFmt = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;
        RECT nameRect = NameTextRect(cellRect(kName));
        ui::DrawTextRow(dc, theme_.font, it.name, nameRect, fg, leftFmt);

        RECT dateRect = cellRect(kDate);
        dateRect.left += pad;
        dateRect.right -= pad;
        ui::DrawTextRow(dc, theme_.font, it.dateText, dateRect, fg, leftFmt);

        RECT typeRect = cellRect(kType);
        typeRect.left += pad;
        typeRect.right -= pad;
        ui::DrawTextRow(dc, theme_.font, it.type, typeRect, fg, leftFmt);

        RECT sizeRect = cellRect(kSize);
        sizeRect.left += pad;
        sizeRect.right -= pad;
        // 文本原样画：文件夹大小的 "~" 前缀（可能偏小）与空白（还没算出来）都由
        // ApplyFolderSizes 写进 sizeText，绘制这层不再拼串 —— 自动列宽 / 排序 /
        // 筛选读的必须是同一份文本。
        //
        // 对齐 = 左（与日期/类型同一条基线）。曾经是右对齐（Explorer 的"数字靠右"），
        // 但本层每列都是"标签 + 值"的文本列，右对齐让大小列的文字孤零零贴着分隔线，
        // 且窄列省略号从左边开始吃 —— 用户读到的是一列"半个数字"。
        //
        // 【按需计算】文件夹且还没算过 ⇒ 就在这里发起请求（Explorer/DOpus 同做法：
        // 只算看得见的行）。**必须在绘制时发起，不能在加载期预扫** —— 上一版进
        // 目录就把所有子文件夹查一遍，WinSxS（23078 个子目录）实测连续占满一个核
        // 30 秒、只查完 10243 个，而其中绝大多数根本没被滚到过。
        // 请求本身是廉价的：已缓存/已排队/正在算的都在 worker 里直接返回。
        if (it.isFolder && it.sizeState == SizeState::Unknown)
            CustomFileListSizesRequest(hwnd_, it.path);
        ui::DrawTextRow(dc, theme_.font, it.sizeText, sizeRect, fg, leftFmt);

        // 状态列：**只画图标，不画文字**。这一列窄，塞文字既挤又和图标重复；
        // 语义由 tooltip 负责（CloudStateLabel / provider 自己给的文字）。
        // 取图三来源（provider 自定义 / shell 覆盖 / 标准枚举配图）收口在
        // ResolveStatusIcon —— 网格/列表/平铺/内容档的徽标走同一个实现，
        // 免得出现"详细档有状态、图标档没有"这类只在一半视图里的差异。
        const RECT statusRect = cellRect(kStatus);
        if (statusRect.right > statusRect.left) {
            // 语义合成只有一份（EffectiveCloud）：绘制 / 排序 / 筛选 / tooltip 共用，
            // 免得出现"列上写同步中、筛选却筛不到"。anyCloud_ 为假时它不问探针。
            // 顺带把快照带出来（ResolveStatusIcon 的 ① 用它，省一次缓存查询）。
            cloudsync::Snapshot snap;
            EffectiveCloud(it, &snap);
            if (HICON statusIcon = ResolveStatusIcon(it, overlayIndex, snap))
                ui::DrawIconVCentered(dc, statusIcon, statusRect.left + pad, row.top, row.bottom,
                                      iconPx);
        }

        // ---- 扩展属性列 ----
        // 值不在 Item 里（镜像在视图级，理由见 custom_file_list_extcol_values.cpp），
        // 没取到就先发一次后台请求、这一帧留空。请求很廉价：已缓存/已排队/正在算的
        // 都在 worker 里直接返回 —— 所以这里可以"每帧都问"，不必自己记状态。
        const auto& extCols = Config::Get().s().customListPrefs.extCols;
        for (int e = 0; e < static_cast<int>(extCols.size()); ++e) {
            const RECT cr = cellRect(static_cast<size_t>(kColumnCount + e));
            if (cr.right <= cr.left) continue;   // 列被压缩到 0 宽（客户区不够）
            const std::wstring& v = ExtValue(it.path, e);
            if (v.empty()) extvals::Request(hwnd_, it.path, extCols[static_cast<size_t>(e)].id);
            RECT r = cr;
            r.left += pad;
            r.right -= pad;
            ui::DrawTextRow(dc, theme_.font, v, r, fg, leftFmt);
        }
        RestoreDC(dc, savedDc);
    }
}

void CustomFileListView::PaintScrollbar(HDC dc, const RECT& rc) {
    if (NeedsScrollbar()) {
        const ScrollGeom g = Scroll();
        ui::FillRectColor(dc, RECT{g.x, g.top, g.x + g.width, g.top + g.height},
                          BarBackgroundFill(theme_));
        const int inset = std::max(1, g.width / 4);
        ui::FillRound(dc, RECT{g.x + inset, g.thumbY, g.x + g.width - inset, g.thumbY + g.thumbH},
                      theme_.listHot, theme_.R(3));
    }
    // 横向滚动条：条带与纵向条同宽（视觉对称），起点让出序号列 —— 那一列是冻结的，
    // 条带从它右缘开始画，用户才不会以为"拖动能把行号也滚走"。
    if (NeedsHScrollbar()) {
        const customlist::HBarGeom b = HBar();
        const int x0 = IndexColumnWidth();
        ui::FillRectColor(dc, RECT{x0, b.y, x0 + b.width, b.y + b.height},
                          BarBackgroundFill(theme_));
        const int inset = std::max(1, b.height / 4);
        ui::FillRound(dc, RECT{b.thumbX, b.y + inset, b.thumbX + b.thumbW, b.y + b.height - inset},
                      theme_.listHot, theme_.R(3));
    }
    (void)rc;
}

// 状态图标取图的唯一实现。图标三条来源，全部是系统/provider 给的，代码里没有
// 一个资源号：
//   ① provider 自定义状态（WPS 的"冲突/上传失败"就是这条）：资源串来自
//      System.StorageProviderUIStatus → ItemCustomState.IconReferences，
//      探针已经查好，snap 里只带缓存键。见 cloud_status_icon.h。
//   ② shell 覆盖图标：IShellIconOverlayIdentifier 自己判"这项归不归我"，
//      调用方在取文件图标时顺带拿到索引（CachedEx 的出参），这里只查缓存。
//   ③ 标准枚举配图：System.StorageProviderState 每个值配的 imageres 图
//      （与资源管理器状态列同一批）—— 快照还没答上来时按语义档兜底。
// 快捷方式不画覆盖徽标（.lnk 的角标是快捷方式箭头，不是同步状态）。
// 详细档的状态列与网格/列表/平铺/内容档的角标共用这一份 —— 上一版只有详细档
// 有状态图标，其余四档什么都没有，与"状态是多视图共有的列"相悖。
HICON CustomFileListView::ResolveStatusIcon(const Item& it, int overlayIndex,
                                            cloudsync::Snapshot& snap) const {
    // ① provider 自定义状态：候选是**一串**，逐个试到第一个能取到图的。
    HICON statusIcon = cloudsync::IconFromRefs(snap.iconRefs);
    if (!statusIcon && !IsShortcutName(it.rawName))
        statusIcon = ico::OverlayIconCached(overlayIndex);
    if (!statusIcon) {
        // ③ 标准枚举配图：快照答过就用 System.StorageProviderState 的**原值**，
        //    不再经 CloudState 二次映射 —— 那层只认 6 个已知档，遇到枚举表之外的
        //    值一律丢成 0，于是 provider 明明给了状态、我们却画不出图。
        //    用原值直查的好处是对**将来**免疫：属性系统扩了枚举并配了图，这里不用改。
        //    ProviderStateOf 只在快照还没答上来（第一帧）时兜底。
        unsigned state = snap.providerState;
        if (state == 0) state = ProviderStateOf(EffectiveCloud(it));
        statusIcon = cloudsync::StatusIconForState(state);
    }
    return statusIcon;
}
