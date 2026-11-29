// 快捷键管理器：排布与命中。
//
// 【排布与命中必须同住一个文件】它们共用 rowLayout_：画的时候按它画，点的
// 时候按它判。两处各算一遍几何，差一个像素就是"点键位芯片却改了下一行"，
// 而这种错在界面上完全看不出规律，只能靠对着代码数像素。
//
// 【所有尺寸都从 Theme 来】不写死像素：128% / 168% DPI 下写死的 30 会变成
// "行高还是 30 物理像素、字已经 20 像素"——文字被裁一半，而代码里毫无异常。
#include "hotkey_manager.h"

#include <algorithm>
#include <utility>

#include "config.h"
#include "settings_bounds.h"
#include "ui_draw.h"
#include "centered_edit.h"

namespace {

// 三栏的基础宽度（96 DPI 逻辑值）。左栏只放筛选项与计数，够放下"系统对话框"
// 四个字 + 图标 + 计数；右栏要放下一个键位芯片与三四行说明。
//
// 【为什么这几个数现在从 Config 读】它们以前是这里的 constexpr —— 用户看得见的
// 界面却改不动，而"行距太挤""左栏太窄"正是最常被提的两条。现在落进 settings.json
// （hkRowHeight / hkRailWidth / ...），走 settings_reg 的夹取与命令入口。
// 常量只剩"中栏最小宽"这类**不是偏好而是下限**的值。
constexpr int kMidMinW96 = 420;
// 中栏表格的列宽：状态列要放下"系统占用"，芯片列要放下 "Ctrl+Shift+PageDown"。
constexpr int kStatusW96 = 88;
constexpr int kChipW96 = 152;
constexpr int kScopeW96 = 88;
constexpr int kPad96 = 12;

// 从配置读尺寸，并**夹在合法区间**。
//
// 【为什么要夹】config_io 读盘时已经夹过一次，但这里是运行期每次重排都会走的路：
// 用户用 config.set 改了、或者有人直接改了内存里的 Settings，界面不该因此画出
// 一个 0 高的工具栏。夹取用 settings_bounds.h 的同一对边界 —— 与命令 schema、
// 与读盘端是同一份数字（三个地方各写一遍就是"设置自己变回去"的来源）。
int CfgRowHeight() {
    return std::clamp(Config::Get().s().hkRowHeight, kHkRowHeightMin, kHkRowHeightMax);
}
int CfgRailWidth() {
    return std::clamp(Config::Get().s().hkRailWidth, kHkRailWidthMin, kHkRailWidthMax);
}
int CfgDetailWidth() {
    return std::clamp(Config::Get().s().hkDetailWidth, kHkDetailWidthMin, kHkDetailWidthMax);
}

}  // namespace

// 工具栏按钮表（唯一来源）。布局、命中、绘制、启用判定都读这一份。
//
// 【为什么用数据表而不是一串手写矩形】加一颗按钮要同步改四处（布局/命中/
// 绘制/禁用），手写必然漏一处；漏了的表现是"按钮画出来了但点不动"或反过来。
//
// 【为什么是成员函数里的静态数组】ToolButton 是私有嵌套类型，放在匿名
// 命名空间里编不过；做成成员函数既满足访问权限，又保证只有一份实例。
void HotkeyManager::MinClientSize(const Theme& theme, int* w, int* h) {
    // 最小宽度 = 三栏 + 两条内边距（栏与栏之间不重叠，所以只加 pad 不加边框）。
    if (w) *w = theme.S(CfgRailWidth()) + theme.S(kMidMinW96) + theme.S(CfgDetailWidth());
    // 最小高度 = 工具栏 + 表头 + 8 行 + 状态栏 + 上下留白。前四项各占**一行**，
    // 所以写成一个行高乘 11 —— 行高改了它自动跟着走。以前这里还多算了一条
    // "34"（那是搜索框独占中栏顶部时的残留），工具栏与行高统一后那条已经不存在了。
    // 8 行不是随手定的：短于这个高度，列表就只剩两三行，"筛选"这个动作
    // 看不到结果，界面等于坏了。
    if (h) *h = theme.S(CfgRowHeight()) * 11 + theme.S(24);
}

int HotkeyManager::RowHeight() const { return theme_->S(CfgRowHeight()); }

void HotkeyManager::Layout() {
    if (!hwnd_ || !theme_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    // 工具栏、表头、行、状态栏**同高**：它们都是"一行"，只是内容不同。
    //
    // 【工具栏为什么不再有自己的高度】它以前是独立设置项（默认 40），于是
    // 顶栏比列表每一行都高，两套节奏叠在同一屏里 —— 看着就是"工具栏胖了"。
    // 一个数管到底之后，"工具栏比行高"这种不一致从结构上不可能出现；
    // 想让整体更疏就调 hkRowHeight，四处一起变。
    const int rowH = theme_->S(CfgRowHeight());
    const int statusH = rowH;
    const int toolH = rowH;

    statusBar_ = {0, rc.bottom - statusH, rc.right, rc.bottom};
    toolbar_ = {0, 0, rc.right, toolH};
    // 三栏从工具栏下沿开始：工具栏是**通栏**的，不属于任何一栏。
    // 这样它才能同时管左栏（筛选）与中栏（排序/改键）的动作 ——
    // 嵌进某一栏会让另一栏的动作看起来"不在这栏里"。
    const int top = toolH;
    const int topH = rc.bottom - statusH;

    colA_ = {0, top, theme_->S(CfgRailWidth()), topH};
    colC_ = {rc.right - theme_->S(CfgDetailWidth()), top, rc.right, topH};
    colB_ = {colA_.right, top, colC_.left, topH};

    LayoutToolbar();

    // ---- 左栏：标题 + 筛选项 + 页脚计数 ----
    railList_ = {colA_.left + theme_->S(6), colA_.top + theme_->S(44), colA_.right - theme_->S(6),
                 colA_.bottom - theme_->S(36)};
    railFoot_ = {colA_.left, colA_.bottom - theme_->S(34), colA_.right, colA_.bottom};

    // ---- 中栏：表头 + 行 ----
    //
    // 【搜索框为什么搬去工具栏】它原来是中栏顶部的一条独立头带，占掉一整行
    // 高度（~34px），而那一行只放了一个输入框与一颗录制按钮。搬到工具栏右端后
    // 省下这一整行给列表，且"搜索"与"动作"落在同一条视觉带上 —— 它们本来
    // 就是同一件事的两半（找到它 → 改它）。
    //
    // 【这里以前还有两行清零】`searchBox_ = {}` / `recordBtn_ = {}` 是搬家的残留：
    // 它们在 LayoutToolbar() **之后**执行，把刚算好的录制按钮矩形抹成零 ——
    // 于是那颗按钮既画不出来也点不到（PtInRect 对零矩形恒假），而代码里看着
    // 像"已经挪到工具栏了"。搬走的东西就不要再在原处清一遍。
    tableHead_ = {colB_.left, colB_.top, colB_.right, colB_.top + rowH};
    body_ = {colB_.left, tableHead_.bottom, colB_.right, colB_.bottom - theme_->S(6)};

    // 与地址框同规格：EDIT 占满内腔高，文字行由共享组件用 EM_SETRECT 精确居中。
    // 单行 EDIT 的文字恒贴客户区顶，CenteredLineRect 只挪窗口不挪文字 ——
    // 那正是用户报的"文字与边框上下不对齐"。多行 EDIT 的文本矩形顶 =
    // (内腔高 - 行高)/2，文字与原生选中高亮都落在这一行，上下留白必然相等。
    if (searchEdit_ && searchInner_.right > searchInner_.left) {
        int lineH = theme_->S(18);
        if (HDC dc = GetDC(hwnd_)) {
            lineH = ui::EditLineHeight(dc, theme_->font, lineH);
            ReleaseDC(hwnd_, dc);
        }
        const int left = searchIconRc_.right + theme_->S(6);
        const int w = std::max(1, static_cast<int>(searchInner_.right - theme_->S(4) - left));
        const int innerH = searchInner_.bottom - searchInner_.top;
        ui::edit::Place(searchEdit_, left, searchInner_.top, w, innerH, lineH);
    }

    LayoutRows();
    LayoutRight();
    // 工具栏热区跟着按钮走：浮层提示必须在布局之后重建，否则按钮挪了、
    // 提示还停在老位置（"悬浮到按钮上没反应"的一种隐蔽成因）。
    RebuildTooltips();
}

bool HotkeyManager::ToolEnabled(int id) const {
    // 启用判定与"点下去为什么没反应"的文案同源：只留一个真相。
    return id != kToolNone && ToolDisabledReason(id).empty();
}


int HotkeyManager::HitSortHeader(int x, int y) const {
    const POINT pt{x, y};
    if (!PtInRect(&tableHead_, pt)) return -1;
    // 直接读 LayoutRows 算好的列矩形 —— 与绘制表头同一份，不再各反推一遍。
    for (const Column& c : columns_)
        if (PtInRect(&c.rc, pt)) return c.sortKey;
    return -1;
}

void HotkeyManager::LayoutRows() {
    if (!theme_) return;
    const int pad = theme_->S(kPad96);
    const int rh = RowHeight();
    const int right = body_.right - pad;
    const int statusW = theme_->S(kStatusW96);
    const int chipW = theme_->S(kChipW96);
    const int scopeW = theme_->S(kScopeW96);

    const int statusL = right - statusW;
    const int chipL = statusL - theme_->S(10) - chipW;
    const int scopeL = chipL - theme_->S(12) - scopeW;
    const int titleL = body_.left + pad + theme_->S(16);   // 16 = 自定义圆点的位置

    // ---- 表头列：在这里算一次，绘制与排序命中都读 columns_ ----
    //
    // 【为什么不再"从第一行反推"】原来绘制表头时取 rowLayout_[0] 的列矩形反推，
    // 命中时又反推一遍。两份反推在"视图为空"时各走一条兜底分支，而那两条
    // 兜底是各写一遍的常量 —— 于是搜索无结果时点表头可能排错列。
    // 现在只有这一处算，两边都读同一份。
    columns_.clear();
    columns_.push_back({kSortTitle, L"命令", {titleL, tableHead_.top, scopeL - theme_->S(8),
                                              tableHead_.bottom}});
    columns_.push_back({kSortScope, L"范围", {scopeL, tableHead_.top, scopeL + scopeW,
                                              tableHead_.bottom}});
    columns_.push_back({kSortKey, tableType_ == kTypeMouse ? L"手势" : L"键位",
                        {chipL, tableHead_.top, chipL + chipW, tableHead_.bottom}});
    columns_.push_back({kSortStatus, L"状态", {statusL, tableHead_.top, right,
                                               tableHead_.bottom}});

    if (rowLayout_.size() != view_.size()) rowLayout_.assign(view_.size(), RowLayout{});
    for (int vi = 0; vi < static_cast<int>(view_.size()); ++vi) {
        const int top = body_.top + vi * rh - scroll_;
        RowLayout& rl = rowLayout_[static_cast<size_t>(vi)];
        rl.row = {body_.left, top, body_.right, top + rh};
        rl.title = {titleL, top, scopeL - theme_->S(8), top + rh};
        rl.scope = {scopeL, top, scopeL + scopeW, top + rh};
        rl.chip = {chipL, top + theme_->S(2), chipL + chipW, top + rh - theme_->S(2)};
        rl.status = {statusL, top, right, top + rh};
    }

    // 滚动范围：内容总高减视口高。少算一次就会"滚到底还差半行"，
    // 或者"内容早没了还能继续滚"（滚出大片空白）。
    const int total = static_cast<int>(view_.size()) * rh;
    const int viewH = body_.bottom - body_.top;
    scrollMax_ = std::max(0, total - viewH);
    scroll_ = std::min(scroll_, scrollMax_);
    scroll_ = std::max(0, scroll_);
}

void HotkeyManager::LayoutRight() {
    if (!theme_) return;
    const int pad = theme_->S(kPad96);
    detailBox_ = {colC_.left + pad, colC_.top + theme_->S(10), colC_.right - pad,
                  colC_.bottom - theme_->S(10)};

    const int l = detailBox_.left;
    const int r = detailBox_.right;
    const int lineH = theme_->S(20);
    int y = detailBox_.top;

    detail_.title = {l, y, r, y + theme_->S(46)};   // 两行
    y = detail_.title.bottom + theme_->S(4);

    // ---- 三个表单字段：标签在左，EDIT 在右 ----
    //
    // 【为什么是真 EDIT 而不是画出来的文字】命令 id 要能选中复制（粘到
    // hotkey.set），键位要能直接键入（不必先按回车进捕获态）。画出来的
    // 文字两样都做不到 —— 那正是"侧边栏缺少编辑框"的反馈。
    // Box 画在父窗口上（父窗口先绘制，子控件后绘制），Edit 内缩 1px，
    // 于是控件自己的背景不会盖掉这圈边框。
    const int labelW = theme_->S(40);
    const int inset = 1;
    auto field = [&](RECT& label, RECT& box, RECT& edit, int h) {
        label = {l, y, l + labelW, y + h};
        box = {l + labelW + theme_->S(4), y, r, y + h};
        edit = {box.left + inset, box.top + inset, box.right - inset, box.bottom - inset};
        y = box.bottom + theme_->S(6);
    };
    field(detail_.cmdLabel, detail_.cmdBox, detail_.cmdEdit, lineH);
    // 命令字段右端留一颗 ⌄：它把"只读 id"变成"可键入跳转 + 点开列表选命令"。
    // EDIT 收窄到箭头左侧，否则输入光标会压在箭头上。
    const int dropW = theme_->iconChevron() + theme_->S(10);
    detail_.cmdDrop = {detail_.cmdBox.right - dropW, detail_.cmdBox.top,
                       detail_.cmdBox.right, detail_.cmdBox.bottom};
    detail_.cmdEdit.right = detail_.cmdDrop.left - inset;
    field(detail_.scopeLabel, detail_.scopeBox, detail_.scopeEdit, lineH);
    // 键位字段与中栏芯片同高（RowHeight）：它是这块表单的主字段。
    field(detail_.keyLabel, detail_.keyBox, detail_.keyEdit, RowHeight());
    y += theme_->S(2);

    detail_.meta = {l, y, r, y + lineH};
    y = detail_.meta.bottom + theme_->S(2);
    detail_.defaultKey = {l, y, r, y + lineH};

    // 四颗按钮自下而上叠：还原全部（破坏性，最靠下、离主操作最远）/
    // 还原此项 / 清除 / 编辑。主操作放最上面，因为它是这个面板 90% 的动作。
    const int btnH = theme_->S(28);
    const int gap = theme_->S(6);
    detail_.resetAll = {l, detailBox_.bottom - btnH, r, detailBox_.bottom};
    detail_.reset = {l, detail_.resetAll.top - gap - btnH, r, detail_.resetAll.top - gap};
    detail_.clear = {l, detail_.reset.top - gap - btnH, r, detail_.reset.top - gap};
    detail_.edit = {l, detail_.clear.top - gap - btnH, r, detail_.clear.top - gap};
    detail_.hint = {l, detail_.edit.top - theme_->S(8) - theme_->S(32), r,
                    detail_.edit.top - theme_->S(8)};
    // 冲突说明吃掉中间剩下的空间（可能三四行）。
    detail_.conflict = {l, detail_.defaultKey.bottom + theme_->S(10), r,
                        std::max(detail_.defaultKey.bottom + theme_->S(10), detail_.hint.top - theme_->S(6))};

    // 三个 EDIT 的文字行垂直居中（与地址栏/搜索框同一个组件）。
    int editLineH = lineH - 2 * inset;
    if (HDC dc = GetDC(hwnd_)) {
        editLineH = ui::EditLineHeight(dc, theme_->font, editLineH);
        ReleaseDC(hwnd_, dc);
    }
    auto placeEdit = [&](HWND e, const RECT& rc) {
        if (!e) return;
        ui::edit::Place(e, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, editLineH);
    };
    placeEdit(cmdEdit_, detail_.cmdEdit);
    placeEdit(scopeEdit_, detail_.scopeEdit);
    placeEdit(keyEdit_, detail_.keyEdit);
}

int HotkeyManager::HitGroup(int x, int y) const {
    if (!theme_) return -1;
    const POINT pt{x, y};
    if (!PtInRect(&railList_, pt)) return -1;
    // 与绘制同一个行高（RowHeight）：左栏与中栏现在统一 28px，
    // 以前这里是 S(32)、中栏是 S(30)，两栏的行距肉眼可见地不齐。
    const int rh = RowHeight();
    const int idx = (y - railList_.top) / rh;
    if (idx < 0 || idx >= static_cast<int>(visibleGroups_.size())) return -1;
    // 返回的是**可见序号**（绘制时第几行），不是 groups_ 下标 —— 搜索收敛后
    // 两者不再相等。调用方要拿 id 必须再过一次 visibleGroups_。
    return idx;
}

int HotkeyManager::HitRow(int x, int y) const {
    const POINT pt{x, y};
    if (!PtInRect(&body_, pt)) return -1;
    const int rh = RowHeight();
    const int vi = (y - body_.top + scroll_) / rh;
    if (vi < 0 || vi >= static_cast<int>(view_.size())) return -1;
    return vi;
}

int HotkeyManager::HitDetail(int x, int y) const {
    const POINT pt{x, y};
    // 命令字段的 ⌄ 先判：它在 cmdBox 右端，与 cmdEdit 不重叠，但放前面
    // 更稳（万一以后把 EDIT 撑满，命中也不会被 EDIT 吃掉）。
    if (PtInRect(&detail_.cmdDrop, pt)) return 5;
    if (PtInRect(&detail_.edit, pt)) return 1;
    if (PtInRect(&detail_.clear, pt)) return 2;
    if (PtInRect(&detail_.reset, pt)) return 3;
    if (PtInRect(&detail_.resetAll, pt)) return 4;
    return 0;
}

void HotkeyManager::ScrollBy(int delta) {
    if (!theme_) return;
    const int step = RowHeight() * (delta > 0 ? -1 : 1) * 3;
    const int before = scroll_;
    scroll_ = std::max(0, std::min(scrollMax_, scroll_ + step));
    if (scroll_ != before) {
        LayoutRows();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void HotkeyManager::EnsureVisible(int viewIndex) {
    if (!theme_ || viewIndex < 0) return;
    const int rh = RowHeight();
    const int top = viewIndex * rh;
    const int viewH = body_.bottom - body_.top;
    if (top < scroll_) {
        scroll_ = top;
    } else if (top + rh > scroll_ + viewH) {
        scroll_ = top + rh - viewH;
    }
    scroll_ = std::max(0, std::min(scrollMax_, scroll_));
    LayoutRows();
}
