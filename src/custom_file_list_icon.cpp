// 自绘文件列表：图标/列表/平铺/内容档的绘制。
//
// 【为什么独立成文件】详细信息档的绘制在 custom_file_list_paint.cpp（列头 + 列行），
// 这里画的是另一套形态：网格格子 / 紧凑列表 / 左图右文。两套都只调用 ui_draw 的
// 唯一原语与 Theme 令牌，几何来自 custom_file_list_grid.h 的同一份 GridLayout。
// 选中/悬停/落点的颜色判据与详细信息档逐字一致 —— 同一行在不同视图下必须同色。
#include "custom_file_list.h"

#include "cloud_status_icon.h"       // ResolveStatusIcon 的三来源（本文件的徽标用）
#include "config.h"
#include "custom_file_list_async.h"  // CustomFileListLoading：加载占位
#include "custom_file_list_grid.h"
#include "icon_resolve.h"
#include "ui_draw.h"

#include <cstdio>

namespace {

// 与详细信息档 PaintRows 相同的三态判据，抽成纯函数让两套视图共用同一份脸色。
// 顺序：落点 > 选中 > 悬停 > 普通（拖拽时一眼看清会放进哪个文件夹）。
struct RowInk {
    COLORREF bg;
    COLORREF fg;
};

RowInk InkFor(const Theme& theme, bool dropTarget, bool selected, bool hovered, bool focused) {
    // 普通底走材质判据（材质开⇒纯黑透材质）；选中/悬停/落点下面直接覆盖
    // **实色令牌**，绝不能再把这几种高亮色喂给 SurfaceBackgroundFill ——
    // 那个函数在材质开时无条件返回纯黑，会把高亮整块吃掉（详细档同口径）。
    RowInk ink{SurfaceBackgroundFill(theme, theme.bg), theme.text};
    if (dropTarget) {
        ink.bg = theme.selSolid;
        ink.fg = ui::EnsureContrast(theme.selSolidFg, ink.bg, 4.5);
    } else if (selected) {
        ink.bg = theme.dark ? theme.listHot
                            : (focused ? theme.listSel : theme.listHot);
        ink.fg = ui::EnsureContrast(theme.text, ink.bg, 4.5);
    } else if (hovered) {
        ink.bg = theme.listHot;
        ink.fg = ui::EnsureContrast(theme.text, ink.bg, 4.5);
    }
    return ink;
}

// ---- 序号 + 状态徽标：全视图档与详细档共用同一份口径 ----
//
// 【为什么要在网格档补这两样】`#` 序号与云状态是本列表的两个固有列（详细档一直有），
// 但视图档位是**同一份 items_ 的另一种呈现**，不该因为换了呈现形态就丢信息。
// 参考实证：
//   · Directory Opus —— `#` 列跨视图存在，图标档每个图标左上角带序号；
//   · Pulse —— 图标格左上角画 IndexBadge（ui_pane_list.cpp），状态角标叠在
//     缩略图右下（cloud badge），平铺/内容行左缘是序号槽、右缘是状态。
// 【序号语义与详细档逐字一致】显示序 = r.itemIndex + 1（1-based 排序位次）。
// 【徽标语义与详细档的状态列逐字一致】EffectiveCloud 合成 + ResolveStatusIcon
// 三来源；无状态不画（与"没有状态就不画图标"同口径）。
void DrawOrdinalText(HDC dc, const Theme& t, int index, const RECT& rc) {
    wchar_t ordinal[16];
    swprintf(ordinal, 16, L"%d", index + 1);
    ui::DrawTextRow(dc, t.font, ordinal, rc, t.sub,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

// 状态徽标：slot 是徽标锚定框（一般是行/格的右缘窄条）。返回是否画了。
bool DrawStateBadge(HDC dc, const CustomFileListView& view, const CustomFileListView::Item& it,
                    int overlayIndex, const RECT& slot, int px) {
    if (slot.right <= slot.left || slot.bottom <= slot.top) return false;
    cloudsync::Snapshot snap;
    const CustomFileListView::CloudState st = view.EffectiveCloud(it, &snap);
    if (st == CustomFileListView::CloudState::None) return false;
    const HICON icon = view.ResolveStatusIcon(it, overlayIndex, snap);
    if (!icon) return false;
    ui::DrawIconCentered(dc, icon, slot, px);
    return true;
}

// 序号槽：压在左上角的小字。给它一个淡底（行底/格子底已画，这里只是"垫"一层
// bar 底让数字在任何图标上都读得清），宽 = kIndexCol96 的缩放值。
void DrawIndexBadge(HDC dc, const Theme& t, int index, const RECT& cell) {
    const int w = t.S(customlist::kIndexCol96);
    RECT rc{cell.left, cell.top, std::min(cell.right, cell.left + w), cell.top + t.S(16)};
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    ui::FillRectColor(dc, rc, BarBackgroundFill(t));
    DrawOrdinalText(dc, t, index, rc);
}

// 取文件图标时顺带拿到的 shell 覆盖索引（CachedEx/SizedFrame 的出参）。
// 徽标只借它做"② shell 覆盖"这一档来源；这是**绘制态查询**（不是加载期预扫），
// 与详细档 PaintRows 的用法同一口径。
int overlayIndexOf(const CustomFileListView::Item& it) {
    int ov = 0;
    (void)ico::CachedEx(it.path, true, &ov);
    return ov;
}

// 从这一档起改走真尺寸位图。32 以下用 16/32 系统缓存就够（32px 图标画进 46
// 高的槽只差 2px，肉眼无差），96/256 的槽必须真图 —— 那才是"切档有反应"的分界。
constexpr int kSizedIconMinPx = 48;

// 单帧取图预算（毫秒）。4.4ms/项 ⇒ 约 4 项/帧：一屏 30 项分 8 拍补齐，
// 每拍最多 20ms，滚动不掉帧；用户看到的是图标逐张变清晰，而不是整片停顿。
constexpr int kSizedFrameBudgetMs = 20;

// 右下角覆盖徽标（OneDrive 云朵 / 绿勾 / 同步箭头）。两档图标走同一条路径，
// 免得"大图标档有徽标、小图标档没有"这种只在一半视图里出现的差异。
void DrawOverlayBadge(HDC dc, const RECT& slot, int slotPx, int overlay) {
    if (!overlay) return;
    HICON badge = ico::OverlayIconCached(overlay);
    if (!badge) return;
    const int badgePx = std::max(8, slotPx / 2);
    RECT br{slot.right - badgePx, slot.bottom - badgePx, slot.right, slot.bottom};
    ui::DrawIconCentered(dc, badge, br, badgePx);
}

// 画一枚文件图标 + 右下角覆盖徽标。
// 【大档走位图，小档走缓存】ico::CachedEx 背后是 SHGetFileInfo，系统只给
// 16/32 两档，而 ui_draw 的规则是"槽是上限、不放大"。所以 96/256 的格子必须
// 从 IShellItemImageFactory 取真尺寸位图（ico::Sized），否则切到"大图标"看到的
// 仍是 32px 图标，只有格子变大了 —— 这正是"视图模式没反应"的真身。
// 【失败要退回】虚拟项、无权限、内存不足都可能取不到位图；那时退回 32px
// 缓存图标，画小一点总比画一个空格子强。
void DrawItemIcon(HDC dc, const CustomFileListView::Item& it, const RECT& slot, int slotPx) {
    if (slotPx >= kSizedIconMinPx) {
        int bw = 0, bh = 0, overlay = 0;
        // SizedFrame 而不是 Sized：一帧只花 kSizedFrameBudgetMs 取新图，超预算
        // 就返回 nullptr 让这里画 32px 占位，由 120ms 轮询补下一帧（实测 4.4ms/项，
        // 一屏 30 项同步取要 130ms，滚动会明显停顿）。
        if (HBITMAP bmp = ico::SizedFrame(it.path, slotPx, &bw, &bh, &overlay)) {
            // 正方形图标在槽里居中；槽比图标窄（极窄窗口 / 末列被裁）时缩进槽内。
            const int room = std::min(slot.right - slot.left, slot.bottom - slot.top);
            const int side = std::max(1, std::min(slotPx, room));
            const int x = slot.left + (slot.right - slot.left - side) / 2;
            const int y = slot.top + (slot.bottom - slot.top - side) / 2;
            ui::DrawBitmapAlpha(dc, bmp, bw, bh, RECT{x, y, x + side, y + side});
            DrawOverlayBadge(dc, slot, slotPx, overlay);
            return;
        }
    }
    int overlay = 0;
    HICON icon = ico::CachedEx(it.path, slotPx <= 24, &overlay);
    if (icon) ui::DrawIconCentered(dc, icon, slot, slotPx);
    DrawOverlayBadge(dc, slot, slotPx, overlay);
}

}  // namespace

// ---------------------------------------------------------------- 网格 / 列表

void CustomFileListView::PaintGridCells(HDC dc, const RECT& rc) {
    // 本帧取图预算：超出的项画占位，交给 120ms 轮询补帧（见 ico::BeginSizedFrame）。
    ico::BeginSizedFrame(kSizedFrameBudgetMs);
    const int availW = ContentWidth();
    const customlist::GridLayout g =
        customlist::LayoutForMode(viewMode_, theme_.dpi, availW);
    if (!g.valid) return;
    const int rowCount = customlist::GridRowCount(g, static_cast<int>(items_.size()));
    const int visible = std::max(1, static_cast<int>(rc.bottom - rc.top) / std::max(1, g.cellH));
    const int first = scroll_;
    const int last = std::min(rowCount, first + visible + 1);
    const int pad = TextPadding();
    const bool twoLines = g.textLines >= 2;
    // 【名称居中】图标在格子里居中、名称却左对齐 ⇒ 短名字看起来"挂在左边"，
    // 长名字撑满时又像居中，整行参差不齐。Pulse 的 DrawCenteredIconName 明确
    // SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER)，这里对齐同一口径。
    // 单行档用 DT_CENTER 而不是 DT_LEFT；两行档同样居中（DT_WORDBREAK 保留）。
    const UINT nameFmt = twoLines ? (DT_CENTER | DT_TOP | DT_WORDBREAK)
                                  : (DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    for (int row = first; row < last; ++row) {
        for (int col = 0; col < g.perRow; ++col) {
            const int idx = row * g.perRow + col;
            if (idx >= static_cast<int>(items_.size())) break;
            const Item& it = items_[static_cast<size_t>(idx)];
            const RECT cell =
                customlist::GridCellRect(g, row, col, rc.left, rc.top, first, availW);
            if (cell.bottom <= cell.top || cell.right <= cell.left) continue;

            const bool selected = selectedPaths_.count(it.path) != 0;
            const bool hovered = it.path == hoverPath_;
            const bool dropTarget = !dropHighlight_.empty() && it.path == dropHighlight_;
            const RowInk ink = InkFor(theme_, dropTarget, selected, hovered, hasFocus_);
            ui::FillRectColor(dc, cell, ink.bg);
            // 焦点框不因选中而消失：网格档格子大、选中项若只靠底色反馈太弱
            // （材质下底色曾整块被冲黑）。与资源管理器大图标视图一致：焦点项
            // 始终有 accent 边框，其余选中项只有底色。
            if (it.path == focusPath_)
                ui::FrameRectColor(dc, cell, theme_.accent);

            // 图标槽与名称区：几何全部来自 g（inset/nameGap/nameInset 与 Pulse 同值），
            // 不再在这里写第二套 pad。列表档横排（左图右文），其余档图标在上、名称在下。
            const bool horizontal = g.kind == customlist::ViewKind::List;
            RECT iconSlot;
            RECT nameRect;
            // 极窄窗口下 cell 宽度可能小于 inset*2+iconPx，算出来是负宽 —— 非法矩形
            // 会让 DrawIconCentered 内部减出反向的居中偏移。一律钳到至少 1px。
            const int inset = std::max(1, theme_.S(customlist::kGridInsetDip96));
            const int nameInset = std::max(1, theme_.S(customlist::kGridNameInsetDip96));
            const int iconW =
                std::max(1, std::min(g.iconPx,
                                     static_cast<int>(cell.right - cell.left - inset * 2)));
            if (horizontal) {
                // 列表档：序号画在格内最左（图标左侧的窄槽），状态画在格内最右。
                // 一格高 24px，序号不再叠图标上方（那是图标档的布局），而是横向排：
                // [序号][图标][名称……][状态]。
                DrawIndexBadge(dc, theme_, idx,
                               RECT{cell.left, cell.top, cell.right, cell.bottom});
                iconSlot = RECT{cell.left + pad + theme_.S(customlist::kIndexCol96),
                                cell.top, cell.left + pad + theme_.S(customlist::kIndexCol96) + iconW,
                                cell.bottom};
                nameRect = RECT{iconSlot.right + pad, cell.top,
                                cell.right - pad, cell.bottom};
            } else {
                // 图标槽顶部居中、左右各内缩 inset（Pulse 的 ThumbnailRect）。
                const int x = cell.left + (cell.right - cell.left - iconW) / 2;
                iconSlot = RECT{x, cell.top + inset, x + iconW, cell.top + inset + g.iconPx};
                // 名称区：图标下方 nameGap 处，左右各内缩 nameInset（Pulse 的 NameRect）。
                // 下界留到格子底（boxH 已经算进了名字块高），不额外减 pad。
                const int nameTop = std::min(static_cast<int>(cell.bottom) - 1,
                                             static_cast<int>(iconSlot.bottom) +
                                                 theme_.S(customlist::kGridNameGapDip96));
                nameRect = RECT{cell.left + nameInset, nameTop, cell.right - nameInset,
                                cell.bottom};
            }
            DrawItemIcon(dc, it, iconSlot, g.iconPx);
            ui::DrawTextRow(dc, theme_.font, it.name, nameRect, ink.fg, nameFmt);

            // ---- 序号 + 状态徽标（与详细档的 `#` 列 / 状态列同一份语义）----
            // 图标档（非列表）：序号叠格子左上角（DOpus/Pulse 同位），状态徽标
            // 叠格子右下角（与 DrawItemIcon 的覆盖徽标同位 —— 但那是"shell 覆盖
            // 图标"（同步方向），这个是"云状态档"（同步结果），两者可共存）。
            // 列表档：序号已由 DrawIndexBadge 画进格内左槽；状态画格内右缘。
            if (horizontal) {
                // 右缘窄条：让出名称区，压在格子右端 22px 内。
                const int bw = std::max(12, theme_.iconSmall());
                RECT badge{cell.right - bw - 2, cell.top,
                           cell.right - 2, cell.bottom};
                DrawStateBadge(dc, *this, it, overlayIndexOf(it), badge, theme_.iconSmall());
            } else {
                DrawIndexBadge(dc, theme_, idx, cell);
                const int bw = std::max(12, g.iconPx / 2);
                RECT badge{cell.right - bw - inset, cell.bottom - bw - inset,
                           cell.right - inset, cell.bottom - inset};
                DrawStateBadge(dc, *this, it, overlayIndexOf(it), badge, bw);
            }
        }
    }
}

// ---------------------------------------------------------------- 平铺 / 内容

void CustomFileListView::PaintInfoRows(HDC dc, const RECT& rc) {
    ico::BeginSizedFrame(kSizedFrameBudgetMs);
    const int availW = ContentWidth();
    const customlist::GridLayout g =
        customlist::LayoutForMode(viewMode_, theme_.dpi, availW);
    if (!g.valid || g.perRow != 1) return;
    const int rowCount = customlist::GridRowCount(g, static_cast<int>(items_.size()));
    const int visible = std::max(1, static_cast<int>(rc.bottom - rc.top) / std::max(1, g.cellH));
    const int first = scroll_;
    const int last = std::min(rowCount, first + visible + 1);
    const int pad = TextPadding();
    const bool tile = g.kind == customlist::ViewKind::Tile;

    for (int row = first; row < last; ++row) {
        const int idx = row;
        if (idx >= static_cast<int>(items_.size())) break;
        const Item& it = items_[static_cast<size_t>(idx)];
        const RECT cell =
            customlist::GridCellRect(g, row, 0, rc.left, rc.top, first, availW);
        if (cell.bottom <= cell.top) continue;

        const bool selected = selectedPaths_.count(it.path) != 0;
        const bool hovered = it.path == hoverPath_;
        const bool dropTarget = !dropHighlight_.empty() && it.path == dropHighlight_;
        const RowInk ink = InkFor(theme_, dropTarget, selected, hovered, hasFocus_);
        ui::FillRectColor(dc, cell, ink.bg);
        if (it.path == focusPath_)
            ui::FrameRectColor(dc, cell, theme_.accent);

        RECT iconSlot{cell.left + pad, cell.top,
                      cell.left + pad + g.iconPx, std::min(cell.bottom, cell.top + g.iconPx)};
        DrawItemIcon(dc, it, iconSlot, g.iconPx);

        const int textX = iconSlot.right + pad * 2;
        // 行尾状态徽标槽：右缘留一条窄带（宽 = 图标 + 左右 pad），文字区右缘
        // 让出它 —— 否则长名称/长 meta 会一直铺到行尾，徽标只能叠在字上。
        const int badgeW = theme_.iconSmall() + pad;
        const int textRight = cell.right - badgeW - pad;

        RECT nameRect{textX, cell.top + pad / 2,
                      textRight, cell.top + g.cellH / 2};
        ui::DrawTextRow(dc, theme_.font, it.name, nameRect, ink.fg,
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        // 平铺档第二行是类型；内容档第二行横排「类型 · 日期 · 大小」。
        if (tile) {
            RECT typeRect{textX, cell.top + g.cellH / 2,
                          textRight, cell.bottom - pad / 2};
            ui::DrawTextRow(dc, theme_.font, it.type, typeRect, theme_.sub,
                            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        } else {
            std::wstring meta = it.type;
            if (!it.dateText.empty()) meta += L"  ·  " + it.dateText;
            if (!it.sizeText.empty()) meta += L"  ·  " + it.sizeText;
            RECT metaRect{textX, cell.top + g.cellH / 2,
                          textRight, cell.bottom - pad / 2};
            ui::DrawTextRow(dc, theme_.font, meta, metaRect, theme_.sub,
                            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        // ---- 序号 + 状态徽标（与详细档的 `#` 列 / 状态列同一份语义）----
        // 平铺/内容档是"行"形态：序号画在**行首图标左侧**的窄槽（DOpus 的平铺
        // 视图同位），状态画在**行尾**窄带（与详细档状态列的"行右端"一致）。
        RECT idxSlot{cell.left, cell.top, cell.left + pad + g.iconPx / 2, cell.bottom};
        DrawOrdinalText(dc, theme_, idx, idxSlot);
        RECT badge{cell.right - badgeW, cell.top, cell.right, cell.bottom};
        DrawStateBadge(dc, *this, it, overlayIndexOf(it), badge, theme_.iconSmall());
    }
}

// ---------------------------------------------------------------- 统一入口

void CustomFileListView::PaintGridView(HDC dc, const RECT& rc) {
    // 只取 kind/valid 决定走哪条绘制路径；perRow/availW 由下游各自从
    // ContentWidth() 取，避免这里是第三套宽度算术。
    const customlist::GridLayout g =
        customlist::LayoutForMode(viewMode_, theme_.dpi, ContentWidth());
    if (!g.valid) return;
    if (g.kind == customlist::ViewKind::Tile || g.kind == customlist::ViewKind::Content)
        PaintInfoRows(dc, rc);
    else
        PaintGridCells(dc, rc);
}

void CustomFileListView::SetViewMode(int mode) {
    if (mode < 0 || mode >= customlist::kViewStyleCount) mode = 5;
    if (mode == viewMode_) return;
    viewMode_ = mode;
    scroll_ = 0;
    hscroll_ = 0;   // 网格档没有列；切回详细信息时从名称列开始看
    // 切档 = 整体重新布局。框选矩形、待起拖的按下点、悬停高亮都绑在旧几何上，
    // 留着会让新档位第一帧画出错位的框/高亮（鼠标没动，坐标却已经不是那一项）。
    marquee_ = false;
    dragPending_ = false;
    hoverPath_.clear();
    // 换档 = 图标像素变了，上一档取回的真尺寸位图再也用不到。256px 一枚就是
    // 256KB，不清就是几十 MB 白占着（缓存有上限，但上限是给"同档位翻页"用的）。
    ico::TrimSizedCache();
    RebuildRows();
    NormalizeScroll();
    // 焦点项在旧档位可能刚好在视野里，新档位每行放的项变了 ⇒ 要重新滚进视野，
    // 否则切到大图标后焦点项跑到屏外，键盘导航"按了没反应"。
    const int focusIdx = focusPath_.empty() ? -1 : IndexOfPath(focusPath_);
    if (focusIdx >= 0) ScrollRowIntoView(focusIdx);
    if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}
