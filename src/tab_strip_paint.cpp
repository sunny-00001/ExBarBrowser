// 标签栏绘制：底/悬停/激活底色、图标、标题、关闭钮、锁定字形、溢出箭头、新建 +。
//
// 只读 items_/tabRects_ 等已算好的状态（tab_strip_layout 负责几何），不改任何成员。
// 所有绘制走 ui:: 原语（双缓冲 / 分隔线 / 填充 / 画图标 / 量字），本文件零 GDI 句柄管理。
#include "tab_strip.h"

#include "ui_draw.h"

void TabStrip::Paint(HWND h) {
    const int clipRight = overflow_ ? tabViewRight_ : 0;

    // 【材质开启时底色必须刷纯黑】客户区材质走的是 DWM 框延伸（判据见
    // theme.h 的 SurfaceBackgroundFill）：延伸区的像素是**遮罩**而不是颜色 ——
    // 黑 = 完全透明，白 = 完全不透明。BarBackgroundFill 因此在深色+材质下返回
    // 纯黑，材质从标签栏透出来；若这里改填实色 viewBg，材质会被整块挡掉，
    // 只剩 hover 那几笔（最后画、边缘露底）看起来还有材质。
    //
    // 别指望"把 HostBackdropBrush 挂到子窗口下面，透明子窗口就能透出材质"——
    // 那条路已实测证伪：GDI 子窗口有自己的 redirection surface，未绘制的像素
    // 读出来是白，不透底。客户区材质只有框延伸一条机制。
    ui::PaintBuffered(h, BarBackgroundFill(*theme_), [&](HDC mem, const RECT& rc) {
        ui::ScopedFont font(mem, theme_->font);
        const int clipR = clipRight ? clipRight : rc.right;
        const int radius = theme_->radiusTab();
        const tabshape::Metrics sm = ShapeMetrics();
        // 底部色条两端各退多少：经典样式退圆角半径，斜切样式退半条顶隙
        // （退到与顶边同宽）。不能退到轮廓底边 —— 那里已经伸进邻居的地盘，
        // 色条会画到隔壁标签身上。
        const int barInset = sm.slant ? sm.g / 2 : radius;
        const size_t n = tabRects_.size();

        // ---- 第一遍：形状（底色 + 描边 + 拖放高亮）----
        //
        // 【为什么单独一遍】斜切样式的相邻轮廓在**底部交叠**（交叠量 2*over），
        // 谁压上层不是"后画的赢"这么随便 —— 目标图里交叉后可见的那条分隔线
        // 是**左边标签的右弧**，即左标签压上层。所以形状必须右→左画。
        //
        // 【为什么内容要第二遍】内容（图标/标题/关闭钮）画在形状之后，内容才
        // 不会被邻居的轮廓压住 —— 交叠带只有几像素宽，但正好压在标签左缘，
        // 那里恰好有图标。
        std::vector<POINT> pts;
        pts.reserve(static_cast<size_t>(tabshape::kSideSamples) * 2 + 4);
        // 绘制顺序（从底到顶）：斜切样式里相邻轮廓在**底部交叠**，谁在上层
        // 是有讲究的，不是"后画的赢"那么随便：
        //   · 两个非激活标签：左边的压右边的 —— 目标图实测交叉后可见的那条
        //     分隔线是**左标签的右弧**（右标签的左弧被完全盖住）；
        //   · 激活标签：压住所有非激活标签 —— 它必须**完整可见**，否则左邻
        //     会把它的右弧切掉，激活标签看着像缺了一块、像被"咬"了一口。
        // 经典样式相邻不重叠，顺序无所谓，仍走同一张表（省一个分支）。
        std::vector<int> order;
        order.reserve(n);
        if (sm.slant) {
            for (int i = static_cast<int>(n) - 1; i >= 0; --i)
                if (i != active_) order.push_back(i);
            if (active_ >= 0 && active_ < static_cast<int>(n)) order.push_back(active_);
        } else {
            for (size_t i = 0; i < n; ++i) order.push_back(static_cast<int>(i));
        }
        for (const int idx : order) {
            const size_t i = static_cast<size_t>(idx);
            RECT r = tabRects_[i];
            const int dx = AnimDx(static_cast<int>(i)) + PreviewDx(static_cast<int>(i));
            if (dx) OffsetRect(&r, dx, 0);
            if (r.right <= 0 || r.left >= clipR) continue;
            if (dragging_ && static_cast<int>(i) == dragIdx_) continue;
            const bool isActive = static_cast<int>(i) == active_;
            const bool isHover = hoverKind_ == kTab && hoverIndex_ == static_cast<int>(i);
            // 底色优先级：激活标签 > 悬停 > 标签自身颜色 > （斜切样式）浅灰底。
            //
            // 描边不是装饰 —— 激活标签底色与栏底同为 viewBg，只填底板看不出形状。
            //
            // 斜切样式的非激活标签**必须有底**：目标图里它是一块浅灰（#DCE1E7），
            // 激活标签是纯白，两者靠底色差把"当前标签"托出来。经典圆角样式的
            // 非激活标签是透出栏底的（不填），两者的观感不同是**有意的**：
            // 斜切形状靠"轮廓 + 底色"表达层级，光有轮廓在白底上看不出来。
            const COLORREF fill =
                isActive ? theme_->bg
                : isHover ? theme_->hover
                : (items_[i].colorFill != CLR_INVALID
                       ? items_[i].colorFill
                       : (sm.slant ? theme_->tabFill : CLR_INVALID));
            const bool hasFill = fill != CLR_INVALID;
            const int tw = r.right - r.left;
            const int th = r.bottom - r.top;
            if (sm.slant) {
                tabshape::BuildOutline(r.left, tw, th, sm, &pts);
                if (hasFill)
                    ui::FillPoly(mem, pts.data(), static_cast<int>(pts.size()), fill);
                ui::FramePoly(mem, pts.data(), static_cast<int>(pts.size()), theme_->line);
            } else {
                if (hasFill) ui::FillRound(mem, r, fill, radius);
                ui::FrameRoundColor(mem, r, radius, theme_->line);
            }
            // 外部拖放悬停在具体标签上：画一圈 accent 边框（两道，保持原来 2px 的
            // 视觉强度）。刻意不同于"激活标签的底部通栏色条"——那是"当前标签"，
            // 边框是"松手会把文件放进这一格所在的目录（可能就是某个子文件夹）"。
            if (static_cast<int>(i) == dropTargetTab_) {
                const int t = theme_->S(1);
                if (sm.slant) {
                    ui::FramePoly(mem, pts.data(), static_cast<int>(pts.size()), theme_->accent);
                    std::vector<POINT> inner;
                    tabshape::BuildOutline(r.left + t, tw - 2 * t, th - 2 * t, sm, &inner);
                    for (POINT& p : inner) p.y += t;   // 顶边也内缩 t（BuildOutline 从 y=0 起）
                    ui::FramePoly(mem, inner.data(), static_cast<int>(inner.size()), theme_->accent);
                } else {
                    ui::FrameRoundColor(mem, r, radius, theme_->accent);
                    RECT ri{r.left + t, r.top + t, r.right - t, r.bottom - t};
                    ui::FrameRoundColor(mem, ri, radius - t, theme_->accent);
                }
            }
        }

        // ---- 第二遍：内容（图标 / 标题 / 关闭钮 / 底部色条）----
        for (size_t i = 0; i < n; ++i) {
            // 让位动画 + 拖拽实时让位预览：两者互斥（拖动时 AnimDx=0，
            // 松手后 PreviewDx=0），叠加是安全的。被拖的那格始终留空槽，
            // 由 DrawDragGhost 跟随光标画 —— 其它格边拖边滑动腾位置。
            RECT r = tabRects_[i];
            const int dx = AnimDx(static_cast<int>(i)) + PreviewDx(static_cast<int>(i));
            if (dx) OffsetRect(&r, dx, 0);
            if (r.right <= 0 || r.left >= clipR) continue;
            if (dragging_ && static_cast<int>(i) == dragIdx_) continue;
            bool isActive = static_cast<int>(i) == active_;

            int textLeft = r.left + theme_->S(10);
            if (items_[i].icon) {
                const int iconPx = theme_->iconSmall();
                RECT ir{r.left + theme_->S(8), r.top, r.left + theme_->S(8) + iconPx, r.bottom};
                ui::DrawIconCentered(mem, items_[i].icon, ir, iconPx);
                textLeft = r.left + theme_->S(8) + iconPx + theme_->S(6);
            }

            // 固定标签只画图标（宽度已压到 40dp）：标题画进去也只会是省略号，
            // 反而挤掉图标。悬停提示（tooltip）仍给完整路径。
            if (!items_[i].pinned) {
                const RECT tr{textLeft, r.top, r.right - theme_->S(26), r.bottom};
                ui::DrawTextRow(mem, nullptr, items_[i].title, tr,
                                isActive ? theme_->text : theme_->sub,
                                DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            }

            // 部分可见的标签（右缘在 » 之后）如果照画关闭钮，会把 X 画进溢出按钮区。
            RECT crc = closeRects_[i];
            if (dx) OffsetRect(&crc, dx, 0);
            const bool closeInView = crc.right > 0 && crc.left < clipR;
            if (items_[i].pinned) {
                // 固定标签没有关闭钮，用图钉图标占位（恒定可见，不靠悬停）。
                if (closeInView)
                    ui::DrawGlyph(mem, ico::IconId::Pin, crc, theme_->iconGlyph(), theme_->sub);
            } else if (items_[i].locked) {
                if (closeInView)
                    ui::DrawGlyph(mem, ico::IconId::Lock, crc, theme_->iconGlyph(), theme_->sub);
            } else if (closeInView && CloseVisible(static_cast<int>(i))) {
                ui::DrawGlyph(mem, ico::IconId::Close, crc, theme_->iconGlyph(),
                              (hoverKind_ == kClose && hoverIndex_ == static_cast<int>(i))
                                  ? theme_->text
                                  : theme_->sub);
            }

            // 底部色条：
            //   激活标签 -> 通栏色条（有颜色用标签色，否则用主题 accent，保持原观感）
            //   非激活但着色的标签 -> 内缩细色条
            // 为什么非激活也要画：26% 的底色在深色主题下太弱，只靠底色分不出组。
            // 为什么内缩：通栏是"当前标签"的专属信号（原有约定），不能因为它有色就模糊。
            // 两端各退一个圆角半径：色条压在下缘弧线上会盖出两个方角。
            if (isActive) {
                RECT ul{r.left + barInset, r.bottom - theme_->S(2), r.right - barInset, r.bottom};
                ui::FillRectColor(mem, ul, items_[i].colorBar != CLR_INVALID
                                               ? items_[i].colorBar
                                               : theme_->accent);
            } else if (items_[i].colorBar != CLR_INVALID) {
                RECT ul{r.left + barInset, r.bottom - theme_->S(2),
                        r.right - barInset, r.bottom};
                ui::FillRectColor(mem, ul, items_[i].colorBar);
            }
        }

        // 拖拽插入指示：tear-off 已进入"移到新窗口"模式时不画（此时松手不重排）。
        if (!tearOff_) {
            if (const int dropX = DropLineX(); dropX >= 0 && dropX < rc.right) {
                const int half = theme_->S(2);
                RECT dl{dropX - half, theme_->S(2), dropX + half, rc.bottom - theme_->S(2)};
                ui::FillRectColor(mem, dl, theme_->accent);
            }
        }
        // 被拖标签跟手；tear-off 时改成整条提示（此时浮层没有意义，
        // 而且整条换成 brHover 能明确告诉用户"松手是另一件事"）。
        RECT viewClip{0, 0, clipR, rc.bottom};
        if (tearOff_ && dragging_) {
            FillRect(mem, &viewClip, theme_->brHover);
            ui::DrawTextRow(mem, nullptr, L"松开：移到新窗口", viewClip, theme_->accent,
                            DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        } else {
            DrawDragGhost(mem, viewClip);
        }

        // 溢出按钮：用下箭头（ChevronDown）而不是 0xE76C（那是"更多/省略号"，
        // 与书签栏溢出按钮撞脸，也表达不出"滚动到看不见的标签"）。
        if (overflow_) {
            if (hoverKind_ == kOverflow)
                ui::FillRound(mem, ovfRc_, theme_->hover, theme_->radiusBtn());
            ui::DrawGlyph(mem, ico::IconId::Overflow, ovfRc_, theme_->iconGlyph(), theme_->sub);
        }

        // 新建标签 +
        if (hoverKind_ == kNew)
            ui::FillRound(mem, newRect_, theme_->hover, theme_->radiusBtn());
        ui::DrawGlyph(mem, ico::IconId::Add, newRect_, theme_->iconGlyph(),
                      hoverKind_ == kNew ? theme_->text : theme_->sub);

        // 外部拖放悬停在**空白区**：整条底部一条 accent 线 = "松手会在新标签中打开"。
        // 悬停在具体标签上时改由那格的边框表达（落文件夹），不再画整条线 ——
        // 两种落点语义同时亮会把用户搞混。
        // 只画线不刷整条底色：刷底色会把标签标题压暗，拖动时反而看不清目标标签。
        // 与拖拽重排的竖线（DropLineX）不冲突 —— 那条是"插到哪一格"，
        // 这条是"整条都是落点"，两种手势本来就不重叠（外部拖放不进 dragging_）。
        if (dropHot_ && dropTargetTab_ < 0) {
            RECT ul{rc.left, rc.bottom - theme_->S(2), rc.right, rc.bottom};
            ui::FillRectColor(mem, ul, theme_->accent);
        }
    });
}
