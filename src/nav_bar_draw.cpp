// 导航栏绘制（从 nav_bar.cpp 拆出，保持单文件 <=500 行）
//
// 绘制原语一律走 ui::（字体池 / 字形 / 图标 / 填充），与 mod 的 NavDrawBar /
// DrawRichBreadcrumb 同源；这里只保留"布局矩形 → 调用原语"的胶水。
#include "nav_bar.h"

#include <algorithm>
#include <string>

#include "ui_draw.h"
#include "nav_metrics.h"

namespace {

// = DrawCrumbSep：面包屑分隔符用 Fluent 字形（不是 1px 折线，折线在深色下发锯齿）
// 面包屑收起态的「更多」箭头曾经自己拼字形（DrawSep 收一个裸 wchar_t），
// 是"绕过 IconId 层"的最后一处。现在直接走 ui::DrawChevron —— 全工程 chevron
// 只剩这一个绘制入口，字形表里左右码位再写反也不会三处一起错。
//
// 尺寸走令牌不按"区高比例"反推：这里原来是 MulDiv(12, 区高, 24)，
// 于是同一套 chevron 在面包屑里随栏高漂移、在标签栏/弹层里固定 —— 三套观感。

// 选中高亮不在这里画：单行 EDIT 的原生高亮高度 = 字体行高，Windows 无 API
// 可把它拉到 24px；手工画圆角蓝块要用 GDI 去猜 GDI 内部的选区矩形，
// 一有焦点/部分选中/缩放就错位（实测一整个下午对不齐）。全部交还原生 EDIT。

}  // namespace

void NavBar::DrawButton(HDC dc, const Btn& b, bool hover, bool down) {
    const int inset = theme_->S(1);
    RECT hr{b.rc.left + inset, b.rc.top + inset, b.rc.right - inset, b.rc.bottom - inset};
    // 圆角底板走唯一原语（ui::FillRound）：以前这里有一份私有 FillRound，
    // 别的栏拿不到只能画直角 —— 那就是"导航栏圆角、其余栏直角"的成因。
    if (down)
        ui::FillRound(dc, hr, theme_->pressed, theme_->radiusBtn());
    else if (hover)
        ui::FillRound(dc, hr, theme_->hover, theme_->radiusBtn());

    int arrowW = b.hasArrow ? theme_->S(kArrow96) : 0;
    RECT box{b.rc.left, b.rc.top, b.rc.right - arrowW, b.rc.bottom};
    const int isz = theme_->iconCompact();
    COLORREF color = b.enabled ? theme_->text : theme_->disabled;
    if (b.icon) {
        ui::DrawIconCentered(dc, b.icon, box, isz);
    } else if (b.glyph) {
        ui::DrawGlyph(dc, b.glyph, box, isz, color);
    }

    if (b.hasArrow) {
        int divX = b.rc.right - arrowW;
        RECT vr{divX, b.rc.top + theme_->S(6), divX, b.rc.bottom - theme_->S(6)};
        ui::DrawSeparator(dc, vr, true, theme_->line);
        // 分裂箭头曾经传 S(4)，被 DrawGlyph 的 8px 下限静默抬成 8px：96%~168% DPI
        // 区间里按钮从 24px 长到 42px，箭头却一动不动（见 theme.h iconChevron96 注释）。
        ui::DrawChevron(dc, divX + arrowW / 2, (b.rc.top + b.rc.bottom) / 2, theme_->iconChevron(),
                        color, 1);
    }
}

void NavBar::DrawBreadcrumb(HDC dc, const RECT& rc) {
    int save = SaveDC(dc);
    RECT clip{rc.left, rc.top, dropRc_.left, rc.bottom};
    HRGN rgn = CreateRectRgnIndirect(&clip);
    SelectClipRgn(dc, rgn);
    DeleteObject(rgn);

    int cx = rc.left + theme_->S(kLpad96);

    // 前导图标：当前文件夹的 shell 图标（与 mod 同尺寸 iconSize）
    if (leadIcon_) {
        ui::DrawIconVCentered(dc, leadIcon_, cx, rc.top, rc.bottom, theme_->iconCompact());
    }
    cx += theme_->S(kLead96);

    // 首个分隔符（常驻折叠钮）：平时「‹」；点开下拉后与其余面包屑分隔符同一口径 ——
    // 切到向下箭头 ⌄ + 按下底，收起后复原。以前这里恒画「‹」，于是用户点了它
    // 只看到列表出来、箭头本身毫无变化，看起来像"这个三角是坏的"。
    moreRc_ = {cx, rc.top, cx + theme_->S(kSep96), rc.bottom};
    {
        const bool open = openFold_;
        const bool hot = hotMore_ || open;
        RECT zone{cx + theme_->S(3), rc.top, cx + theme_->S(kSep96) - theme_->S(3), rc.bottom};
        if (hot) {
            RECT hr{zone.left - theme_->S(3), rc.top, zone.right + theme_->S(3), rc.bottom};
            ui::FillRound(dc, hr, open ? theme_->pressed : theme_->hover, theme_->radiusBtn());
        }
        if (open) {
            ui::DrawChevron(dc, (zone.left + zone.right) / 2, (zone.top + zone.bottom) / 2,
                            theme_->iconChevron(), hot ? theme_->text : theme_->chevron, 1);
        } else {
            ui::DrawChevron(dc, (zone.left + zone.right) / 2, (zone.top + zone.bottom) / 2,
                            theme_->iconChevron(), hot ? theme_->text : theme_->chevron, 0);
        }
    }
    cx += theme_->S(kSep96);

    const auto& parts = model_.parts();
    for (size_t k = 0; k < segRects_.size(); ++k) {
        const int pi = firstShown_ + static_cast<int>(k);
        // segRects_ 由 layout 按 parts 的实际范围生成，pi 必在 [0, parts.size()) 内。
        const CrumbPart& part = parts[static_cast<size_t>(pi)];

        if (hotSeg_ == pi) {
            RECT hr{segRects_[k].left - theme_->S(4), rc.top, segRects_[k].right + theme_->S(4),
                    rc.bottom};
            ui::FillRound(dc, hr, theme_->hover, theme_->radiusBtn());
        }
        // Opus 的幽灵面包屑默认斜体 + 变淡：斜体把它和"当前路径"一眼分开，
        // 淡色则说明它是历史痕迹（点它才回到那条分支）。
        HFONT f = (part.ghost && theme_->fontItalic) ? theme_->fontItalic : theme_->font;
        ui::DrawTextRow(dc, f, part.label, segRects_[k],
                        part.ghost ? theme_->disabled : theme_->text,
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        // 每级分隔符：复用通用 DrawChevron，rest 保持原来的箭头形态，
        // 仅点开菜单那一级切到 down（dir>0）体现展开态。与弹层 folder 行同一原语、同一尺寸。
        bool chevOpen = openChev_ == pi;
        bool chevHot = hotChev_ == pi || chevOpen;
        RECT zone{chevRects_[k].left + theme_->S(3), rc.top,
                  chevRects_[k].right - theme_->S(3), rc.bottom};
        if (chevHot) {
            RECT hr{zone.left - theme_->S(3), rc.top, zone.right + theme_->S(3), rc.bottom};
            // 与 mod 一致：展开态按 pressed 底色，悬停才是 hover
            ui::FillRound(dc, hr, chevOpen ? theme_->pressed : theme_->hover, theme_->radiusBtn());
        }
        // 用 chev 前缀：cx/cy 在外层已经用于"沿栏推进的 x 坐标"，
        // 同名会让读者以为这是同一个量。
        const int chevCx = (zone.left + zone.right) / 2;
        const int chevCy = (zone.top + zone.bottom) / 2;
        ui::DrawChevron(dc, chevCx, chevCy, theme_->iconChevron(),
                        chevHot ? theme_->text : theme_->chevron, chevOpen ? 1 : 0);
    }
    RestoreDC(dc, save);
}

void NavBar::DrawSearchBox(HDC dc) {
    if (!searchShown_) return;

    // 底色跟着焦点走，与地址框同一口径（Paint 里只有 `if (editing_)` 才铺 editBg）：
    //   聚焦 = editBg —— "我正在输入"的信号，与地址框编辑态同色；
    //   失焦 = 不铺，透出栏底（BarBackgroundFill）—— 与"其他背景"同色。
    // 以前是常驻铺 editBg，于是搜索框永远比栏底亮一档，看着像一直处于激活态，
    // 和旁边失焦的地址框并排时尤其明显（用户报的就是这一处）。
    // 走圆角填充：方角底色会在圆角边框的四个弧外侧留下一块方形色块。
    // 只铺输入底色；选中高亮由 EDIT 原生绘制（高度=字体行高，Windows 无 API 改）。
    // EDIT 子窗口的底色必须用**同一个条件**（nav_bar_input.cpp 的 WM_CTLCOLOREDIT），
    // 否则中间输入条与外框之间会露出接缝。
    if (searchFocused_) ui::FillRound(dc, searchFrameRc_, theme_->editBg, theme_->radiusField());
    // 悬停：整格高亮（与地址框内的下拉箭头同一套反馈）。
    if (hotSearchMenu_) ui::FillRound(dc, searchMenuRc_, theme_->hover, theme_->radiusBtn());
    if (hotSearchHist_) ui::FillRound(dc, searchHistRc_, theme_->hover, theme_->radiusBtn());

    // 放大镜：iconSmall 档（16px，对齐 mod 的 SIID_FIND stock 图标尺寸）。
    // 角上叠一个小箭头（Directory Opus 风格）—— 让用户看出这一带能点开菜单，
    // 而不是一个纯图标（纯图标用户只能靠猜）。
    // 尺寸走 iconChevron 档：主题里"分裂箭头"就归这一档（exbar 的 8px 是它自己的
    // 私有数字，我们不引入第二套尺寸口径）。偏移量在调用外算好 —— 图标原语的
    // 参数里不许出现裸 S(数字)（同一行三个图标各写一个数就是"大小不协调"的成因）。
    const int isz = theme_->iconSmall();
    const int ix = searchRc_.left + theme_->S(4);
    const int iy = searchRc_.top + ((searchRc_.bottom - searchRc_.top) - isz) / 2;
    const int ax = ix + isz - theme_->S(3);
    const int ay = iy + isz - theme_->S(2);
    RECT mag{ix, iy, ix + isz, iy + isz};
    ui::DrawGlyph(dc, ico::IconId::Search, mag, isz, theme_->text);
    ui::DrawChevron(dc, ax, ay, theme_->iconChevron(), theme_->text, 1);

    // 右带：历史下拉箭头（尺寸走 iconChevron 令牌，与地址框内的 ⌄ 同一档）。
    ui::DrawChevron(dc, (searchHistRc_.left + searchHistRc_.right) / 2,
                    (searchHistRc_.top + searchHistRc_.bottom) / 2, theme_->iconChevron(),
                    theme_->text, 1);
}

void NavBar::Paint(HWND h) {
    ui::PaintBuffered(h, BarBackgroundFill(*theme_), [&](HDC mem, const RECT& rc) {
        for (const auto& b : buttons_) DrawButton(mem, b, hoverBtn_ == b.id, downBtn_ == b.id);

        if (!buttons_.empty()) {
            const int sepX = buttons_.back().rc.right + theme_->S(kGap96) / 2;
            RECT vr{sepX, rc.top + theme_->S(6), sepX, rc.bottom - theme_->S(6)};
            ui::DrawSeparator(mem, vr, true, theme_->line);
        }

        // 26px 外框（描边）+ 24px 内腔。选中高亮不在这里画 —— 单行 EDIT 的
        // 原生高亮高度 = 字体行高，Windows 无 API 拉高；手工圆角蓝块永远对不齐。
        // 地址框不做整框 hover 底：段 / 分隔符 / 折叠钮 / ⌄ 各自按命中高亮，
        // 空白区保持栏底色 —— 与 Opus 面包屑"悬浮到哪段亮哪段"同口径。
        const int radius = theme_->radiusField();
        if (editing_)
            ui::FillRound(mem, fieldFrameRc_, theme_->editBg, radius);

        if (!editing_) {
            DrawBreadcrumb(mem, fieldFrameRc_);

            // 字段内下拉箭头：hover 高亮整格，箭头本身用向下字形
            if (hotDrop_) ui::FillRound(mem, dropRc_, theme_->hover, theme_->radiusBtn());
            ui::DrawChevron(mem, (dropRc_.left + dropRc_.right) / 2,
                            (dropRc_.top + dropRc_.bottom) / 2, theme_->iconChevron(), theme_->text,
                            1);
        }

        // 边框最后描（否则被框内填充盖掉）。圆角 4px：与 Windows 的输入框同档。
        ui::FrameRoundColor(mem, fieldFrameRc_, radius, theme_->editBorder);
        // 搜索框由本栏画（EDIT 自己只有内容区，没有边框）。
        // 与地址框同色同粗同圆角：两个输入框并排时边框不一致会显得像坏了一个。
        DrawSearchBox(mem);
        if (searchShown_) ui::FrameRoundColor(mem, searchFrameRc_, radius, theme_->editBorder);
    });
}
