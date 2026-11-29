// 自绘标签栏：图标 + 标题 + 关闭钮 + 锁定态 + 溢出滚动/» 菜单 + 拖拽排序。
//
// 只做"画 + 命中 + 发消息"，标签状态仍由 App 持有；顺序变化也只上报，不自己改。
#pragma once
#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "common.h"
#include "tab_hover_preview.h"
#include "mouse_rules.h"
#include "tooltip_host.h"
#include "tab_set.h"
#include "tab_shape.h"
#include "theme.h"

// 逻辑像素（Theme::S 再缩放）。Layout 与窗口初建尺寸共用，避免两处各写一个数。
// 【值只有一个出处】栏高令牌在 theme.h（Theme::barTab96）。这里不写第二遍数字 ——
// 标签栏按 26 建、布局按 28 排这类 1px 错位，只有"同一个来源"才能从根上避免。
constexpr int kTabBarHeightDp = Theme::barTab96;

// 动效时长与磁吸阈值的**默认值**在 config.h 的 Settings 成员初始化器里（唯一出处），
// 可被 settings.json 覆盖；这里不再写一份数字 —— 两份默认值迟早分叉，
// 表现为"设置里写着 140，实际按 120 跑"。
// 范围（含 0 = 关闭）的唯一出处是 settings_bounds.h 的 kTabAnimMs* / kTabTearOffDy*。

// 让位动画的剩余偏移（**纯函数**，便于单测）。
// t ∈ [0,1] 是归一化时间；返回值是"相对最终位置还要偏多少"：
//   t=0 → dx（停在起点），t=1 → 0（已就位）。
// 曲线是三次 ease-out（offset = dx·(1-t)³）：起步快、收尾稳。
// 线性插值会让最后几帧"还在动却快到了"，观感反而更差。
inline int TabAnimDx(int dx, double t) {
    if (t <= 0.0) return dx;
    if (t >= 1.0) return 0;
    const double inv = 1.0 - t;
    return static_cast<int>(dx * inv * inv * inv);
}

// 拖拽插入指示线画在哪个 x（客户区坐标）。-1 = 不画。**纯函数**，便于单测。
//
// drop 的语义来自 core::TabSet::Move：先删后插，所以它是"移动完成后所在的最终下标"。
//   · 往左拖（drop < drag）：最终落在目标格**左**边 → 线画目标格左边
//   · 往右拖（drop > drag）：最终落在目标格**右**边 → 线画目标格右边
//   · 原地（drop == drag）：没有插入动作，不画
// 一律画左边会让人误判"插到前面还是后面"，那正是"整格高亮"这种指示方式原有的歧义。
inline int TabDropLineX(const std::vector<RECT>& rects, int drag, int drop, bool dragging) {
    if (!dragging) return -1;
    if (drop < 0 || drop >= static_cast<int>(rects.size())) return -1;
    if (drag < 0 || drop == drag) return -1;
    const RECT& r = rects[static_cast<size_t>(drop)];
    return drop > drag ? static_cast<int>(r.right) : static_cast<int>(r.left);
}

// 拖拽落点（**纯函数**，便于单测）：被拖标签的**左缘**跨过多少个"其它标签"
// 的中点，就落到第几个位置。返回值是 TabSet::Move「先删后插」的最终下标。
//
// 为什么按左缘而不是光标：用 HitTab(光标 x) 会让光标在同一格里的小抖动
// 换来落点跳格 —— 插入线在相邻两格之间闪。Chromium 的
// GetInsertionIndexForDraggedBounds 用的是被拖标签 bounds 的左缘，不是鼠标点。
// draggedLeft = 鼠标 x - 按下时定格的抓取偏移（浮层粘手的那一点）。
//
// 方向记忆（滞后）：current 是当前落点，eps 是滞后带（dp，由调用方过 S()）。
// 理想落点与 current 不同时，必须等左缘**明确越过**两者间的分界 ±eps 才采纳
// —— 在中点附近 ±1px 抖动不会让插入线闪。eps=0 = 关闭滞后，每帧即时更新。
inline int TabDropTargetInView(const std::vector<RECT>& rects, int draggedLeft, int drag,
                               int current, int eps) {
    const int n = static_cast<int>(rects.size());
    if (n == 0 || drag < 0 || drag >= n) return -1;
    // 去掉被拖标签后，其余标签的中点按序就是落点分界。
    const auto midAt = [&](int k) {
        for (int i = 0, seen = 0; i < n; ++i) {
            if (i == drag) continue;
            if (seen++ == k)
                return static_cast<int>((rects[static_cast<size_t>(i)].left +
                                         rects[static_cast<size_t>(i)].right) / 2);
        }
        return 0;   // k < m 由调用点保证，这里是到不了兜底
    };
    int m = 0;                      // 落点分界数 = n-1（去掉被拖的那一个）
    for (int i = 0; i < n; ++i) if (i != drag) ++m;
    int ideal = 0;
    while (ideal < m && draggedLeft > midAt(ideal)) ++ideal;
    if (ideal == current) return current;
    if (eps > 0) {
        const int boundary = ideal > current ? midAt(current) : midAt(ideal);
        if (ideal > current && draggedLeft < boundary + eps) return current;
        if (ideal < current && draggedLeft > boundary - eps) return current;
    }
    return ideal;
}

// 拖动过程中的让位预览（**纯函数**，便于单测）：返回第 i 个标签此刻应该
// 平移多少像素，把"被拖标签将要插入的位置"空出来。这是 Chrome/Firefox/dopus
// 拖拽丝滑感的核心 —— 其它标签边拖边滑动，松手时已经是最终排布，没有跳变。
//
// 语义与 core::TabSet::Move 的「先删后插」严格对应：
//   · 往右拖（drop > drag）：drag 之后、drop 及之前的标签各左移一格
//   · 往左拖（drop < drag）：drop 及之后、drag 之前的标签各右移一格
//   · 被拖标签自己不平移（由 DrawDragGhost 跟手绘制），原地留空槽
//   · drop == drag（还没决定落点）：全体不动，只有插入线随光标走
//
// 步长统一取**被拖标签占用的宽度**（它右邻的 left 减自己的 left；末位则用
// 自身宽度）。不能用"每个标签与自己前邻的间距"：pinned 窄格后跟普通宽格时
// 两者步长不同，让位后的标签会互相重叠，松手瞬间"跳一下"。
inline int TabPreviewDx(const std::vector<RECT>& rects, int drag, int drop, int i) {
    const int n = static_cast<int>(rects.size());
    if (n < 2 || drag < 0 || drag >= n || drop < 0 || drop >= n) return 0;
    if (i < 0 || i >= n || i == drag || drop == drag) return 0;
    const int step = (drag + 1 < n)
                         ? static_cast<int>(rects[static_cast<size_t>(drag + 1)].left) -
                               static_cast<int>(rects[static_cast<size_t>(drag)].left)
                         : static_cast<int>(rects[static_cast<size_t>(drag)].right) -
                               static_cast<int>(rects[static_cast<size_t>(drag)].left);
    if (step <= 0) return 0;
    if (drop > drag) return (i > drag && i <= drop) ? -step : 0;
    return (i >= drop && i < drag) ? step : 0;
}

// x 是否落在"标签可视区"内（溢出处右侧属于 » 按钮，不属于任何标签）。**纯函数**。
//
// 判据必须按**点**判，不能只过滤标签自己的 rect：
// 一个跨过裁切线的标签（left < clipRight < right）在 » 按钮下面仍然命中，
// 于是点 » 变成切到那个被遮住的标签，溢出菜单永远打不开。标签刚好多到溢出时，
// 最后一个可见标签几乎必然跨界 —— 这不是理论边界。
inline bool TabHitInView(int x, int clipRight) { return x < clipRight; }

// 新建按钮的左边缘：紧跟最后一个标签的右缘（tabsRight），但夹在 [minX, maxX] 内。
// **纯函数**，便于单测。
//
// 为什么要有 maxX：溢出时最后一个标签可能整格滚出视野，"跟着它"会把 + 一起带走
// （用户就永远点不到新建了）。那种情况调用方传"可视区右缘"当 maxX，+ 就停在
// 看得见的最右侧；非溢出时传"栏右缘 - 按钮宽"，+ 便真正贴着标签走。
// minX/maxX 都传客户区 x；maxX < minX（栏窄到放不下）时贴 minX，至少不越界。
inline int TabNewButtonX(int tabsRight, int minX, int maxX) {
    if (maxX < minX) return minX;
    return std::min(std::max(tabsRight, minX), maxX);
}

// 标签栏命中目标优先级（**纯函数**）：关闭钮 > 正文 > + > » > 空白。
// DOWN/UP/DBLCLK 必须共用它。一旦 DOWN 报 empty、UP 报 new_tab，
// InputRouter 就会拿 DOWN 的 claim 吞掉 UP 的默认行为（点 + 没反应）。
inline int TabMouseTarget(bool onClose, bool onTab, bool onNew, bool onOverflow) {
    if (onClose) return MT_TAB_CLOSE;
    if (onTab) return MT_TAB;
    if (onNew) return MT_NEW_TAB;
    if (onOverflow) return MT_OVERFLOW;
    return MT_EMPTY;
}

// 拖拽是否已"脱离"标签栏（tear-off）。**纯函数**，便于单测。
//
// 语义来自 Chromium 的 kVerticalDetachMagnetism：垂直方向离开栏体（**上或下**
// 两个方向）超过阈值才算脱离 —— 横向挪出去不算，小抖动也不算。理由：拖拽
// 重排时手会不自觉地上下抖，若按"出栏即脱离"判，想换位置的人会频繁误触发
// "移到新窗口"（那条路径会关掉源标签，代价比误排序大得多）。
// Chromium 头文件原话是 "Amount above or below the tabstrip the user has to
// drag before detaching" —— 上、下对称，本实现此前只认下方，漏了向上拖出
// （拖到标题栏方向）那一路，用户会看到"拖出去了却还在原地重排"。
//
// dy：鼠标 y 相对标签栏客户区顶部的偏移（可超出，> height 即在栏下方，
//     < 0 即在栏上方 —— 客户区坐标允许负值）。
// height：标签栏客户区高度。threshold：磁吸阈值（0 = 关闭磁吸，任何出栏都算脱离）。
inline bool TabIsTearOff(int dy, int height, int threshold) {
    if (height <= 0) return false;              // 还没布局：不判
    if (threshold <= 0) return dy < 0 || dy >= height;   // 磁吸关闭：出栏即脱离
    return dy <= -threshold || dy >= height + threshold; // 上下都要越过阈值
}

// 标签右键菜单动作（TabStrip -> App，走 WM_APP_TAB_MENU 的 lParam）
enum TabMenuAction {    kTabMenuNew = 1,
    kTabMenuSwitcher,   // 打开标签切换器（全局动作，但挂在标签菜单里便于发现）
    kTabMenuClose,
    kTabMenuCloseOther,
    kTabMenuCloseLeft,
    kTabMenuCloseRight,
    kTabMenuClone,
    kTabMenuToggleLock,
    kTabMenuTogglePin,   // 固定/取消固定（与 locked 分开）
    kTabMenuCopyPath,
    kTabMenuReopen,
    // ---- 下列为后加：同一套消息通道，动作号只增不改（C1）----
    kTabMenuRename,      // App 弹输入框；改名结果存 TabRef::alias
    kTabMenuCopyTitle,   // 复制当前显示名（含改名后的）
    kTabMenuDedup,       // 关闭与本源同路径的其他标签
    kTabMenuMoveLeft,
    kTabMenuMoveRight,
    kTabMenuMoveFirst,
    kTabMenuMoveLast,
    kTabMenuMoveNewWindow,   // 有损近似：新实例按路径打开 + 关闭源标签
    kTabMenuColor,       // 不是动作本身：TabStrip 再弹一层色板，选中行走 TabSetColor(color,index)
    // 标签组：复用 color 作组标识，三个动作都有对应命令（R20 人机等价）。
    kTabMenuGroupNext,   // 切到同组下一个标签
    kTabMenuGroupPrev,   // 切到同组上一个标签
    kTabMenuGroupClose,  // 关闭同组其他标签（保留被右键的这个）
    // 关闭历史条目：action = kTabMenuReopenBase + 序号（0 = 最近关闭）。
    // 用基址+偏移而不是为每条加一个枚举项：栈深 20，枚举会被撑成噪声。
    kTabMenuReopenBase = 1000,
};

class TabStrip {
public:
    ~TabStrip();
    void Create(HWND parent, const Theme& theme);
    HWND hwnd() const { return hwnd_; }
    // 只吃模型：标题兜底、图标解析与缓存都在本类内完成（App 不再持有 HICON）。
    // canReopen：关闭历史栈是否非空。菜单里"重新打开"能否点由它决定，
    // 不能让一个必然空操作的菜单项亮着（与"边界要灰掉"的原则冲突）。
    // closed：关闭历史（front = 最近关闭）。菜单用它列出最近 10 条，
    // 让"重开"从盲盒变成可选项。
    void SetTabs(const std::vector<core::TabRef>& refs, int active, bool canReopen,
                 const std::vector<std::wstring>& closed = {});
    void ReloadTheme();
    // 标签栏几何的**唯一**重排入口：改完标签宽度 / 形状后必须调它。
    //
    // 【为什么不靠 AffectsLayout】那条只管**整窗客户区**的分配；App::Layout 只
    // MoveWindow 标签栏，尺寸没变时不发 WM_SIZE —— 标签栏于是不会自己重排，
    // 表现为"config.set tabShape 返回成功、界面却没变"。
    void RefreshLayout();
    // 释放图标缓存；WM_DESTROY 与析构都会调，重复调用安全。
    void ReleaseIcons();
    void SetMouseSink(MouseSink fn) { sink_ = std::move(fn); }

    // ---- 外部拖放（tab_drop.cpp 调用）----
    // 拖入高亮：外部拖放悬停在栏上时点亮，告诉用户"松手会开新标签"。
    // 只影响绘制（底部一条 accent 线），不参与命中/布局。
    void SetDropHot(bool on);
    // 外部拖放的 CF_HDROP 通道（实现见 tab_strip_drop.cpp）：
    // OLE 通道在 tab_drop.cpp，两条通道最终都落到 ApplyDroppedPaths。
    void OnDropFiles(HDROP drop);

    // 把外部拖入的路径各开一个新标签（走命令总线，审计/断言同源）。返回成功条数。
    // 语义：目录 → 在新标签里打开它；文件 → 在新标签里打开它**所在的目录**
    // （拖文件到标签栏的意图是"去它那儿"，启动文件属于双击/Enter，不在手势里做）。
    // 命名空间项（此电脑/网络…）原样交给命令，不做父目录推导 —— 它们没有父级语义。
    int ApplyDroppedPaths(const std::vector<std::wstring>& paths);

    // ---- 拖到具体标签的落点语义（tab_drop.cpp 调用）----
    // 屏幕坐标落在哪个标签上；-1 = 空白/+/»/栏外。与鼠标命中同一口径，
    // 保证"高亮的是哪个标签、松手就落到哪个标签"不会分叉。
    int TabAtScreenPoint(POINT screen) const;
    // 第 i 个标签当前所在目录（拖入项的落点；目录本身可能就是子文件夹）。
    // 命名空间项原样返回，调用方须过滤（fs.copy.to 只吃文件系统路径）。
    std::wstring PathAt(int index) const;
    // 拖放悬停目标标签高亮（-1 = 清除）。只动绘制，不改选中态。
    void SetDropTargetTab(int index);
    // 悬停激活：转投 WM_APP_TAB_SELECT，与单击同一条路径（审计/回读同源）。
    void ActivateForDrop(int index);
    // 把拖入路径放进指定标签所在目录（走 fs.copy.to / fs.move.to）。
    // 返回成功条数；目标是命名空间项或命令失败时返回 0，由调用方回退到开新标签。
    // OLE 与 WM_DROPFILES 两条通道共用这一份，落点语义不可能分叉。
    int DropPathsIntoTab(int index, const std::vector<std::wstring>& paths, bool move);

private:
    // 行 = 一条标签的渲染数据，由 SetTabs 从 core::TabRef 生成；icon 归本类所有。
    struct TabStripItem {
        // core::TabRef::id 的快照。**动画与浮层用 id 做身份，不用下标**：
        // 重排后下标全体位移，按下标配对会把"旧位置"配给另一个标签，
        // 动画看起来就是乱飞。路径也不行（允许同路径多标签）。
        int id = 0;
        std::wstring title;
        std::wstring path;  // tooltip 用
        bool locked = false;
        bool pinned = false;   // 固定：图标化、无关闭钮、不被批量关闭
        HICON icon = nullptr;
        // 颜色：下标回传菜单打勾用；两个 COLORREF 是算好的绘制值。
        // 存 COLORREF 而不是每帧查主题：绘制热路径不该再算一次混色。
        int colorIdx = 0;
        COLORREF colorFill = CLR_INVALID;
        COLORREF colorBar = CLR_INVALID;
        // 同路径的其他标签是否存在（= 菜单里"关闭重复"能不能点）。
        // 在 SetTabs 里一次算完：菜单弹出时不该再遍历一遍全部标签。
        bool hasDuplicate = false;
    };

    enum Hover { kNone = 0, kTab, kClose, kNew, kOverflow };

    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(HWND, UINT, WPARAM, LPARAM);
    void Layout();
    // 当前形状的几度量（经典样式下 d/g/over 全为 0，调用方不必分支"是不是斜切"）。
    // 形状是配置项、几何按**物理**栏高换算，比例令牌在 theme.h（见 tab_shape.h）。
    tabshape::Metrics ShapeMetrics() const;
    void Paint(HWND);
    void UpdateHover(HWND, int x, int y);
    // 悬停预览的启停与到点显示（实现在 tab_strip_hover.cpp，守 500 行上限）。
    void UpdateHoverPreview(HWND h);
    void CancelHoverPreview(HWND h);
    int ShowHoverPreview(HWND h);
    int HitTab(int x, int y) const;
    int HitClose(int x, int y) const;
    // 关闭钮只在"激活标签 / 悬停在该标签"时绘制；命中测试必须用同一判据，
    // 否则未激活的标签右端有一块"看不见但能关"的区域（点了没反应的反例）。
    bool CloseVisible(int index) const;
    bool HitNew(int x, int y) const;
    bool HitOverflow(int x, int y) const;
    // 按下/抬起/双击共用的目标判定：三处必须用同一口径。
    // 曾经 DOWN 只算 tab/close/empty，而 UP 还算 new/overflow —— 点在 "+" 上时，
    // DOWN 被当成空白（命中 double=NavUp 规则并 claim），UP 却被当成 new_tab，
    // 于是一次单击被规则吞掉；双击时第一次 UP 没生效，最后一次 UP 又真新建了标签。
    int MouseTargetAt(int x, int y) const;
    void ShowTabMenu(int index, POINT screen);
    // 标签栏空白处的右键菜单：没有目标标签，只列与集合相关的动作
    // （新建/切换器/最近关闭）。动作号复用 kTabMenu*，由 App 侧按 index=-1 分发。
    void ShowEmptyAreaMenu(POINT screen);
    // 颜色二级菜单（从 ShowTabMenu 里再弹一层）。当前色打勾。
    void ShowTabColorMenu(int index, POINT screen);
    void ShowOverflowMenu(POINT screen);
    void ScrollBy(int dx);
    void EnsureVisible(int index);
    // 拖拽时鼠标落在 (x,y) 应插到第几个位置（按被拖标签左缘算，见纯函数
    // TabDropTargetInView）。WM_MOUSEMOVE 与边缘滚动定时器共用同一口径。
    int DropTargetAt(int x, int y) const;
    // 拖拽靠近可视区边缘时启停自动滚动。x 是客户区横坐标（定时器里用缓存值）。
    // step>0 向右看（scrollX 增大），step<0 向左看；0 = 停。
    void UpdateAutoScroll(int x, int step);
    void StopAutoScroll();
    // 复位拖拽中的瞬态（dragIdx_/dragging_/dropIdx_/closeDownIdx_），并按需要提供
    // 是否重绘。捕获丢失（WM_CAPTURECHANGED）与 Esc 取消都走这里 —— 两处各写一份
    // 状态清理，迟早会出现"Esc 取消后残留 dropIdx_、下次点击 jumped"的分叉。
    void CancelDrag(HWND h, bool releaseCapture);
    // 拖拽提交（松手那一刻）：停表 → 清瞬态 → 放捕获 → 按定格的 id 发消息。
    // 单独成文件（tab_strip_input_drag.cpp）：本文件只做消息分发，提交是
    // "落点 → 命令"的语义；同时避免 tab_strip_input.cpp 顶到 500 行硬上限。
    bool HandleDragCommit(HWND h);
    // 拖拽插入位置的那条竖线画在哪：返回屏幕无关的客户区 x，-1 = 不画。
    //
    // 为什么需要它：dropIdx_ 只说"插到第几个"，而拖拽时用户需要看的是
    // **插在这一侧的边界上**。只把目标标签刷成悬停底色，读起来是"这个标签被选中了"
    // ——Chrome / Edge / VS Code / Opus 一律画竖线，就是因为整格高亮有歧义。
    int DropLineX() const;
    // 拖动中第 i 格的让位预览偏移（纯函数 TabPreviewDx 的成员包装，读当前瞬态）。
    // 与 AnimDx 叠加：拖动时 AnimDx 为 0、PreviewDx 生效；松手后反之。
    int PreviewDx(int i) const;
    // ---- 拖拽让位动画（实现见 tab_strip_anim.cpp）----
    // 只在"同规模重排"（拖拽提交）时启动：增删标签各有既有路径（rapid close 还要
    // 冻结宽度），把关闭/新建也做成滑动会打乱关闭钮的落点，得不偿失。
    // oldOrder 是重排前的 id 序列，oldLeft 是 id -> 旧客户区 left。
    void StartReorderAnim(const std::vector<int>& oldOrder, const std::map<int, int>& oldLeft);
    void StopReorderAnim();
    // 当前帧该下标相对最终位置的横向偏移（0 = 已就位）。
    int AnimDx(int index) const;
    // 被拖标签的浮层：跟随光标抬升绘制（实现见 tab_strip_anim.cpp）。
    // 只画，不改命中/布局；clip 是标签可视区，浮层不越过 » 按钮。
    void DrawDragGhost(HDC dc, const RECT& clip);
    void RebuildTooltip(HWND);
    // 滚动/宽度恢复时只移动热区，不重建整套工具（文本和 id 没变）。
    void UpdateTooltipRects();
    // Chromium 的 rapid closure：关掉一个标签后，右侧标签左移，使下一个关闭钮
    // 仍落在鼠标下。内容宽模式下各标签宽度不同，直接左移会点空，因此记录
    // 被关标签的宽度，让接管该位置的标签临时用它；鼠标离开标签栏即恢复。
    void CancelRapidClose();
    void NotifyClose(int index);
    void NotifySelect(int index);
    // 小图标的唯一取图点：命中缓存就复用，未命中才去 Resolve。
    HICON TabIcon(const std::wstring& path);
    // 缓存到顶时清掉本次不再展示的 path（正在用的 icon 不能销毁）。
    void PruneIcons(const std::vector<core::TabRef>& refs);

    HWND hwnd_ = nullptr;
    HWND parent_ = nullptr;
    ui::TooltipHost tooltip_;
    const Theme* theme_ = nullptr;
    std::vector<TabStripItem> items_;
    // path -> HICON（本类拥有，ReleaseIcons 统一销毁）。上限见 tab_strip.cpp TabIcon。
    std::map<std::wstring, HICON> iconCache_;
    // 缓存自上次清理后是否新装填过条目（TabIcon 置位、SetTabs 清理后复位）：
    // 没涨也全量扫一遍 PruneIcons 是白做的 O(n·m)。
    bool iconCacheGrew_ = false;
    std::vector<RECT> tabRects_;
    std::vector<RECT> closeRects_;
    RECT newRect_{};
    RECT ovfRc_{};
    // 标签可视右缘（客户区 x）：裁切线。非溢出=栏右缘；溢出=»/+ 左侧。
    // 命中与绘制都读它，不再从 ovfRc_.left 反推 —— + 移到标签右侧后，
    // » 已经不在标签右边紧邻，从它反推会把 + 区域误算成标签区。
    int tabViewRight_ = 0;
    int active_ = -1;
    int scrollX_ = 0;
    int maxScroll_ = 0;
    bool overflow_ = false;
    // 快速关闭模式：保存关闭前每个标签的**实际绘制宽度**，关闭后原样套用到
    // 剩余标签（去掉被关索引），使下一个关闭钮落在鼠标下。鼠标离开即恢复。
    std::vector<int> lastWidths_;    // 最近一次 Layout 的实际宽度，每次重排都刷新
    std::vector<int> rapidWidths_;   // 非空 = 快速关闭模式生效
    int rapidCloseIndex_ = -1;
    // 关闭历史是否非空（来自 App 的 TabSet，决定"重新打开"菜单项是否可点）。
    bool canReopen_ = false;
    // 关闭历史快照（front = 最近关闭）。只用于菜单展示；真正的重开走
    // WM_APP_TAB_MENU，由 App 从 TabSet 里取走 —— 本类不持有业务状态。
    std::vector<std::wstring> closed_;
    Hover hoverKind_ = kNone;
    int hoverIndex_ = -1;
    // 悬停预览：定时器 id=5（主窗口用 1/2，本窗口 3/4 已被拖拽/动画占用）。
    // 500ms 预备期，到点才枚举目录并建浮层，掠过标签不会弹闪。
    static constexpr UINT_PTR kHoverPreviewTimer = 5;
    static constexpr UINT kHoverPreviewDelayMs = 500;
    int hoverPreviewTab_ = -1;
    tab_hover::HoverPreview hoverPreview_;
    bool tracking_ = false;
    // 双击尾巴的那一次 UP 不是新的单击：关闭标签后若再 NotifySelect，
    // 消息顺序会是 CLOSE → SELECT(旧下标)，旧下标此时已经指向别的标签。
    bool suppressDblUp_ = false;

    bool dragging_ = false;
    int dragIdx_ = -1;
    // 被拖标签的 id，在 LBUTTONDOWN 时定格。排序提交必须带 id 而非下标：
    // 消息入队到被处理之间集合可能被别的消息改动，下标会指错标签（见 common.h）。
    int dragId_ = -1;
    POINT dragStart_{};
    int dropIdx_ = -1;
    // 拖拽边缘自动滚动：定时器只在拖到可视区边缘时运行。
    // 起停与边缘判定收口在 edge::Update/Stop（src/edge_autoscroll.h，与书签栏
    // 共用的唯一实现）；本类只持有状态与定时器 id。
    static constexpr UINT_PTR kDragScrollTimer = 3;  // 主窗口已用 1/2
    int dragScrollStep_ = 0;    // 0=停；>0 向右看；<0 向左看
    int dragMouseX_ = 0;        // 定时器没有鼠标坐标，用最后一次 MOUSEMOVE 的 x
    // 拖拽时的实时鼠标位置（浮层跟手用）与"已越过垂直磁吸阈值"标记。
    // tearOff_ 为真时：不画插入线，松手走"移到新窗口"而不是重排。
    POINT dragMouse_{};
    // 按下时鼠标相对被拖标签左缘的偏移：浮层"粘手"用。**不能在绘制时现算** ——
    // 拖到边缘自动滚动会改 tabRects_，现算会让浮层随滚动跳位。
    int dragGrabDx_ = 0;
    bool tearOff_ = false;
    // Layout 缓存的客户区高度：WM_MOUSEMOVE 判垂直越界要看它。
    int clientH_ = 0;
    // 拖拽让位动画：animFrom_[i] = 该位动画起点的客户区 x；animating_ 时
    // Paint 按 AnimDx(i) 偏移绘制。结束/取消一律走 StopReorderAnim。
    std::vector<int> animFrom_;
    ULONGLONG animStart_ = 0;
    bool animating_ = false;
    // 拖动提交那一下的"跳过下一次让位动画"标志：拖动中其它标签已实时让位到
    // 最终排布，松手后 SetTabs 直接落位即可，再跑一次动画反而从让位位置弹回
    // 原始位置重滑一遍（视觉上"跳一下"）。HandleDragCommit 置位，
    // StartReorderAnim 消费一次即清；CancelDrag 取消时也清（没提交就不跳）。
    bool skipNextAnim_ = false;
    static constexpr UINT_PTR kAnimTimer = 4;   // 标签栏窗口内的定时器 id
    // 关闭按钮按下时锁定索引：up 必须用按下时的索引，否则按 A 松到 B 会关掉 B。
    int closeDownIdx_ = -1;

    // 外部拖放悬停在栏上（tab_drop.cpp 维护）。只用于绘制那条底部 accent 线。
    bool dropHot_ = false;
    // 外部拖放悬停在**具体标签**上的下标（-1 = 无）。只用于绘制目标边框，
    // 与 dropHot_ 并存：整条线说"这里可放"，边框说"松手落进这一格"。
    int dropTargetTab_ = -1;

    MouseSink sink_;
};
