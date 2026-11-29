// 标签栏命中测试：鼠标位置 → 哪个标签 / 关闭钮 / + / »。
//
// 【为什么单独成文件】绘制按 AnimDx + PreviewDx 平移标签，命中必须用同一
// 口径；否则让位动画期间"看着点在这个标签、实际选了旁边那个"。偏移函数
// 与绘制共用（tab_strip_anim.cpp / tab_strip_layout.cpp），不另算一份。
#include "tab_strip.h"

int TabStrip::HitTab(int x, int y) const {
    POINT pt{x, y};
    const tabshape::Metrics sm = ShapeMetrics();
    // 裁切线用 tabViewRight_：+ 已移到标签右侧，»/+ 都在它右边，不属于任何标签。
    // 斜切样式的轮廓比槽位左右各多伸 over，裁切线也要跟着外移 ——
    // 否则最后一个可见标签的右下弧被切成一条竖边，而且那一块还点不到。
    const int clipRight = overflow_ ? tabViewRight_ + sm.over : 32767;
    // 横坐标落在裁切线右侧时一律不属于任何标签（判据与理由见 TabHitInView）。
    if (!TabHitInView(x, clipRight)) return -1;
    if (sm.slant) {
        // 斜切样式：像素归属由**轮廓**决定，不由槽位决定。
        // 相邻两个轮廓在底部交叠（交叠量 2*over），上层是谁由绘制顺序定
        // （见 tab_strip_paint.cpp）：激活标签压所有标签；两个非激活之间是
        // 左边的压右边。所以命中必须跟绘制顺序**同一口径**，否则"看着点在
        // 激活标签上、实际选中了它左边的邻居"。
        const int dx = tabshape::SideDxAtYInt(sm, clientH_, y);
        // 轮廓在高度 y 的左右边界：顶边在 [r.left+g/2, r.right-g/2]，
        // 往下每侧各外扩 dx(y)。
        const auto inShape = [&](size_t i) -> bool {
            RECT r = tabRects_[i];
            const int off = AnimDx(static_cast<int>(i)) + PreviewDx(static_cast<int>(i));
            if (off) { r.left += off; r.right += off; }
            if (r.right <= 0 || r.left >= clipRight) return false;
            return x >= r.left + sm.g / 2 - dx && x < r.right - sm.g / 2 + dx;
        };
        if (active_ >= 0 && static_cast<size_t>(active_) < tabRects_.size() &&
            inShape(static_cast<size_t>(active_)))
            return active_;
        // 其余从左到右找第一个命中：两个非激活标签交叠时是**左边**的压上层。
        for (size_t i = 0; i < tabRects_.size(); ++i) {
            if (static_cast<int>(i) == active_) continue;
            if (inShape(i)) return static_cast<int>(i);
        }
        // 轮廓之间留着一道楔形缝（越往下越窄，标签高约 28% 处闭合）。
        // 缝里点下去落回槽位判定：不选会留下一块"点不中"的死区，
        // 而缝里归属哪一格本来就是随意的（选左边的那个）。
    }
    for (size_t i = 0; i < tabRects_.size(); ++i) {
        RECT r = tabRects_[i];
        // 绘制按 AnimDx + PreviewDx 平移标签，命中必须同口径 —— 否则让位
        // 动画那几百毫秒里"看着点在这个标签、实际选了旁边那个"。
        const int dx = AnimDx(static_cast<int>(i)) + PreviewDx(static_cast<int>(i));
        if (dx) { r.left += dx; r.right += dx; }
        if (r.right <= 0 || r.left >= clipRight) continue;
        if (PtInRect(&r, pt)) return static_cast<int>(i);
    }
    return -1;
}

int TabStrip::HitClose(int x, int y) const {
    POINT pt{x, y};
    int tab = HitTab(x, y);
    if (tab < 0 || !CloseVisible(tab)) return -1;
    RECT r = closeRects_[static_cast<size_t>(tab)];
    const int dx = AnimDx(tab) + PreviewDx(tab);
    if (dx) { r.left += dx; r.right += dx; }
    return PtInRect(&r, pt) ? tab : -1;
}

bool TabStrip::CloseVisible(int index) const {
    if (index < 0 || index >= static_cast<int>(items_.size())) return false;
    if (items_[static_cast<size_t>(index)].locked) return false;
    // 固定标签不画关闭钮：误点率最高的一块区域不该放"关掉常用目录"。
    // 真要关，走右键菜单/命令（显式意图）。
    if (items_[static_cast<size_t>(index)].pinned) return false;
    return index == active_ || (hoverKind_ == kTab && hoverIndex_ == index) ||
           (hoverKind_ == kClose && hoverIndex_ == index);
}

bool TabStrip::HitNew(int x, int y) const {
    POINT pt{x, y};
    return PtInRect(&newRect_, pt) != FALSE;
}

bool TabStrip::HitOverflow(int x, int y) const {
    if (!overflow_) return false;
    POINT pt{x, y};
    return PtInRect(&ovfRc_, pt) != FALSE;
}

int TabStrip::MouseTargetAt(int x, int y) const {
    // 纯函数定优先级，这里只负责把四个命中结果喂进去。
    // 三处消息共用同一口径，避免"按下报 empty、抬起报 new_tab"导致
    // InputRouter 的 claim 吞掉默认行为。
    return TabMouseTarget(HitClose(x, y) >= 0, HitTab(x, y) >= 0, HitNew(x, y),
                          HitOverflow(x, y));
}

