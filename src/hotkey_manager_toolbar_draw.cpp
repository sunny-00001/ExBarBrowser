// 快捷键管理器：顶部工具栏的绘制。
//
// 【为什么单独一个文件】工具栏是"所有动作的入口面"，它的绘制规则与中栏/右栏
// 不是一回事：按钮有四种态（禁用 / 悬停 / 主操作常驻 / 普通）、有分隔符、
// 右端还有统计。混在 draw.cpp 里时，改一处按钮态要跨过 200 行行绘制。
//
// 【几何只从 toolRects_ 来】布局（layout.cpp 的 LayoutToolbar）算好矩形，
// 这里按它画，HitTool 按它判命中 —— 三处共用一份，不存在"画在这里、点在那里"。
#include "hotkey_manager.h"

#include "ui_draw.h"

void HotkeyManager::PaintToolbar(HDC dc) {
    // 工具栏是通栏的，底色取 editBg（与输入框同一档"浮起"色）：
    // 深色下它比内容区高一档，浅色下与内容区同色 —— 后者靠下缘那条分隔线
    // 把"这是一条可点的条"读出来。以前这里用的是 barAlt 令牌，值与 editBg
    // 恒等，只多一个名字（已删）。
    ui::FillRectColor(dc, toolbar_, theme_->editBg);
    RECT sep{toolbar_.left, toolbar_.bottom - 1, toolbar_.right, toolbar_.bottom};
    ui::DrawSeparator(dc, sep, false, theme_->line);

    int n = 0;
    const ToolButton* items = ToolbarItems(&n);
    const int iconPx = theme_->iconSmall();
    const int radius = theme_->radiusBtn();

    // 分隔符：矩形在布局里就算好了（id = kToolNone 的那几条），这里照画。
    for (const ToolRect& tr : toolRects_) {
        if (tr.id == kToolNone) ui::DrawSeparator(dc, tr.rc, true, theme_->line);
    }

    for (int i = 0; i < n; ++i) {
        const ToolButton& b = items[i];
        if (b.id == kToolNone) continue;   // 分隔符已在上面画过
        // 分隔符占了一个下标但不在 toolRects_ 里，所以按下标取矩形会错位 ——
        // 按 id 找。按钮数是个位数，线性找比维护映射表更不容易错。
        RECT rc{};
        bool found = false;
        for (const ToolRect& tr : toolRects_) {
            if (tr.id == b.id) { rc = tr.rc; found = true; break; }
        }
        if (!found) continue;

        const bool enabled = ToolEnabled(b.id);
        const bool hot = hoverTool_ == b.id;
        const bool isPrimary = (b.id == kToolEdit);
        // 表开关：当前这张表填强调色。
        //
        // 【为什么用"填色"而不是"按下态"】它表达的是**当前状态**（我在看哪张表），
        // 与录制按钮开着时整颗转强调色是同一套读法。反过来用"凹陷/描边"表达，
        // 用户得先知道"这两颗是互斥开关"才看得懂。
        const bool isTab = (b.id == kToolTabChord || b.id == kToolTabSeq ||
                            b.id == kToolTabMouse);
        const bool on = (b.id == kToolTabChord && tableType_ == kTypeChord) ||
                        (b.id == kToolTabSeq && tableType_ == kTypeSeq) ||
                        (b.id == kToolTabMouse && tableType_ == kTypeMouse);

        // 纯图标按钮：状态只用底色表达，不画任何描边。圆角填充配直角描边
        // 会在四个角上露馅，而且一排带框的图标看起来像一排输入框 —— 这不是
        // 工具栏该有的读法。
        if (isTab) {
            if (on) {
                ui::FillRound(dc, rc, theme_->accent, radius);
            } else if (hot) {
                ui::FillRound(dc, rc, theme_->hover, radius);
            } else {
                // 未选中的那颗也给一层底：两颗并排时只有一颗有形状，会让人
                // 以为另一颗是标签而不是按钮。
                ui::FillRound(dc, rc, theme_->editBg, radius);
            }
        } else if (!enabled) {
            // 禁用态不画底：灰色图标已经说明"现在不能用"。
        } else if (pressedTool_ == b.id) {
            // 按下态：这一帧给一次明确的"按到了"反馈（点到抬起之间），
            // 用户不再需要靠状态栏文字去猜按钮有没有收到点击。
            ui::FillRound(dc, rc, theme_->softSel, radius);
        } else if (hot) {
            ui::FillRound(dc, rc, isPrimary ? theme_->accent : theme_->hover, radius);
        } else if (isPrimary) {
            // 主操作常驻一层浅强调底（不描边）：它仍是这个面板 90% 的动作，
            // 但不能靠边框来喊"这里能点"。
            ui::FillRound(dc, rc, theme_->softSel, radius);
        }

        COLORREF fg = theme_->text;
        if (isTab) fg = on ? theme_->selSolidFg : theme_->sub;
        else if (!enabled) fg = theme_->disabled;
        else if (hot && isPrimary) fg = theme_->selSolidFg;
        else if (isPrimary) fg = theme_->accent;

        // 图标在按钮矩形里居中：文字已搬到 tip，不需要给右侧留空。
        const int ix = rc.left + (rc.right - rc.left - iconPx) / 2;
        const int iy = rc.top + (rc.bottom - rc.top - iconPx) / 2;
        ui::DrawGlyph(dc, b.icon, {ix, iy, ix + iconPx, iy + iconPx}, iconPx, fg);
    }

    // ---- 右端：搜索框 + 录制按钮 ----
    //
    // 【为什么搜索框在这里而不是中栏顶部】它原来独占中栏顶部一整行（~34px），
    // 而那一行只放了一个输入框。搬到工具栏后：① 列表多出整整一行的高度；
    // ② "找到它 → 改它"落在同一条视觉带上，眼睛不用上下跳两次。
    const int searchRadius = theme_->radiusBtn();   // 4px@96dpi，与地址栏 kFieldRadius96 同档
    if (searchField_.right > searchField_.left) {
        // 与地址框同一个画法：圆角填充 → 圆角描边。以前是 FillRound 配
        // FrameRectColor（圆角底 + 直角框），四个角必然露馅，看着就"没对齐"。
        ui::FillRound(dc, searchField_, theme_->editBg, searchRadius);
        ui::FrameRoundColor(dc, searchField_, searchRadius,
                            recording_ ? theme_->accent : theme_->editBorder);
        if (searchIconRc_.right > searchIconRc_.left)
            ui::DrawGlyph(dc, ico::IconId::Search, searchIconRc_, theme_->iconSmall(), theme_->sub);
    }
    if (recordBtn_.right > recordBtn_.left) {
        // 录制按钮：开了之后按键不再进搜索框，而是被译成组合键做筛选
        // （VS Code 的 Record Keys）。开着时整颗转成强调色，不可能看错。
        if (recording_) {
            ui::FillRound(dc, recordBtn_, theme_->accent, searchRadius);
        } else if (hoverRecord_) {
            ui::FillRound(dc, recordBtn_, theme_->rowHover, searchRadius);
        } else {
            // 与纯图标动作按钮同一套读法：只用底色，不描边。
            ui::FillRound(dc, recordBtn_, theme_->softSel, searchRadius);
        }
        const int kpx = theme_->iconSmall();
        RECT kir{recordBtn_.left + (recordBtn_.right - recordBtn_.left - kpx) / 2,
                 recordBtn_.top + (recordBtn_.bottom - recordBtn_.top - kpx) / 2,
                 recordBtn_.left + (recordBtn_.right - recordBtn_.left - kpx) / 2 + kpx,
                 recordBtn_.top + (recordBtn_.bottom - recordBtn_.top - kpx) / 2 + kpx};
        ui::DrawGlyph(dc, ico::IconId::Keyboard, kir, kpx,
                      recording_ ? theme_->selSolidFg : theme_->sub);
    }

    // 左端统计与搜索框之间的空白：放"自定义 N 条 · 冲突 N"。
    // 它贴在搜索框左边（而不是最右端），因为最右端已经被搜索框占了。
    std::wstring right = L"自定义 " + std::to_wstring(totalCustom_) + L" 条";
    if (totalConflict_) right += L" · 冲突 " + std::to_wstring(totalConflict_);
    const int statRight = searchField_.right > searchField_.left
                              ? searchField_.left - theme_->S(12)
                              : toolbar_.right - theme_->S(12);
    RECT rr{toolbar_.left, toolbar_.top, statRight, toolbar_.bottom};
    ui::DrawTextRow(dc, theme_->font, right, rr,
                    totalConflict_ ? theme_->danger : theme_->inert,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_RIGHT | DT_END_ELLIPSIS);
}

// ---------------------------------------------------------------- 左栏
