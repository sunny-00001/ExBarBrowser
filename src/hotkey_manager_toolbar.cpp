// 快捷键管理器：工具栏几何、启用判定、浮层提示。
//
// 【为什么从 layout.cpp 拆出】工具栏有自己的一整套真相：按钮表 → 矩形 →
// 命中 → 启用原因 → 提示热区。它和三栏布局各自独立，合在一个文件里
// 只是因为历史原因。绘制在 hotkey_manager_toolbar_draw.cpp，这里只管
// 几何与判定 —— 三处共用同一份 toolRects_。
#include "hotkey_manager.h"

#include <algorithm>
#include <utility>

#include "ui_draw.h"

const HotkeyManager::ToolButton* HotkeyManager::ToolbarItems(int* count) {
    static const ToolButton kItems[] = {
        // 三张表的开关（并排三颗，当前那颗填强调色）。
        {kToolTabChord, ico::IconId::Keyboard, L"可改键的组合键表（回车改键 / Delete 清除）"},
        {kToolTabSeq, ico::IconId::Bolt, L"多键序列表（回车编辑 / Delete 删除）"},
        {kToolTabMouse, ico::IconId::Pointer, L"鼠标规则表（目标 × 按钮 × 触发 × 修饰键）"},
        {kToolNone, ico::IconId::None, L""},   // 分隔
        {kToolEdit, ico::IconId::Edit, L"为选中的命令录制新组合键（回车 / 双击行）"},
        {kToolClear, ico::IconId::Close, L"解绑选中的命令（Delete）"},
        {kToolReset, ico::IconId::Undo, L"把选中的命令还原成默认键位（F2）"},
        {kToolNone, ico::IconId::None, L""},   // 分隔
        {kToolUndo, ico::IconId::Undo, L"撤销上一次改键（Ctrl+Z）"},
        {kToolRedo, ico::IconId::Refresh, L"重做被撤销的改键（Ctrl+Shift+Z）"},
        {kToolNone, ico::IconId::None, L""},   // 分隔
        {kToolCopyId, ico::IconId::Copy, L"复制选中命令的 id（Ctrl+C）"},
        {kToolExport, ico::IconId::Export, L"把自定义键位导出到剪贴板（JSON）"},
        {kToolImport, ico::IconId::Import, L"从剪贴板导入键位（JSON，写回 keymap.json）"},
        {kToolExportFile, ico::IconId::Export, L"把自定义键位导出为 JSON 文件"},
        {kToolImportFile, ico::IconId::Import, L"从 JSON 文件导入键位（写回 keymap.json）"},
        {kToolNone, ico::IconId::None, L""},   // 分隔
        {kToolSelectAll, ico::IconId::Check, L"全选当前筛选下的所有行（Ctrl+A）"},
        {kToolClearSearch, ico::IconId::Close, L"清空搜索词，显示全部（Esc）"},
        {kToolSort, ico::IconId::Sort, L"循环切换排序键：命令 → 范围 → 键位 → 状态"},
        {kToolHelp, ico::IconId::Page, L"显示快捷键速查卡（F1）"},
    };
    if (count) *count = static_cast<int>(std::size(kItems));
    return kItems;
}


void HotkeyManager::LayoutToolbar() {
    if (!theme_) return;
    toolRects_.clear();
    int n = 0;
    const ToolButton* items = ToolbarItems(&n);
    // 按钮高度 = 栏高减上下各 2px。栏高现在跟行高走（见 Layout），所以这里
    // **必须由栏高推出来**，不能再挂一个独立常量 —— 行高调到 22 时那个常量
    // 会让按钮顶出栏外，而界面上只表现为"按钮压着分隔线"。
    const int barH = toolbar_.bottom - toolbar_.top;
    const int btnH = std::max(theme_->S(16), barH - theme_->S(4));
    const int y = toolbar_.top + (barH - btnH) / 2;
    // 分组内边距与组间距：组间距明显大于组内，才有"这是两组"的读法。
    const int padIn = theme_->S(4);
    const int padGroup = theme_->S(14);
    const int iconPx = theme_->iconSmall();
    int x = toolbar_.left + theme_->S(10);

    for (int i = 0; i < n; ++i) {
        const ToolButton& b = items[i];
        if (b.id == kToolNone) {
            // 分隔符：位置在布局里就定下来（画的时候直接用这一份）。
            //
            // 【为什么不再"画的时候从相邻按钮反推中点"】那套算法依赖"分隔符前面
            // 恰好有 i 颗按钮"这个巧合才能按下标取到正确的矩形；加一颗按钮、
            // 或两个分隔符相邻，就会取到别的按钮上（甚至越界）。
            // 现在它跟按钮一样是一条记录，只是 id = kToolNone（命中时天然等于
            // "没命中"），于是"有几颗按钮、几条线"两处不再各算一遍。
            const int sx = x + padGroup / 2;
            ToolRect tr;
            tr.id = kToolNone;
            tr.rc = {sx, toolbar_.top + theme_->S(6), sx + 1, toolbar_.bottom - theme_->S(6)};
            toolRects_.push_back(tr);
            x += padGroup;
            continue;
        }
        // 纯图标按钮：宽度 = 图标 + 左右内边距。文字移到 tip（状态栏），
        // 所以这里不再量字 —— 省下的横向空间全部让给搜索框。
        const int w = padIn * 2 + iconPx;
        ToolRect tr;
        tr.id = b.id;
        tr.rc = {x, y, x + w, y + btnH};
        toolRects_.push_back(tr);
        x += w + theme_->S(2);
    }

    // ---- 右端：搜索框 + 录制按钮，吃按钮剩下的空间 ----
    //
    // 【顺序是"先按钮、后搜索框"】纯图标按钮宽度固定，搜索框吃剩余。
    // 这里必须等按钮排完才知道剩多少 —— 以前先按固定 220 摆搜索框、再看
    // 左侧够不够，加两颗表开关后它要么压住按钮、要么整块消失，两种都不对。
    //
    // 【先缩后收】剩余空间不足 220 时按剩余给，低到 140 以下才整块收掉：
    // 从"能打字"到"没有"之间应该有一段"窄但能用"，否则窗口稍微窄一点搜索框
    // 就凭空消失，用户会以为搜索功能坏了。
    const int rightIn = toolbar_.right - theme_->S(10);
    const int recW = theme_->S(32);
    const int gap = theme_->S(6);
    recordBtn_ = {rightIn - recW, y, rightIn, y + btnH};
    const int avail = recordBtn_.left - gap - x;
    const int searchW = std::min(theme_->S(220), avail);
    if (searchW < theme_->S(140)) {
        // 按钮永远优先 —— 看不见搜索框只是不方便，看不见按钮是功能缺失。
        searchField_ = {};
        searchInner_ = {};
        searchIconRc_ = {};
        recordBtn_ = {};
    } else {
        searchField_ = {recordBtn_.left - gap - searchW, y, recordBtn_.left - gap, y + btnH};
        // 与地址栏同规格：外框缩 1px 得内腔，EDIT 与图标都落在内腔里。
        const int inset = theme_->S(ui::kEditVPad96);
        searchInner_ = {searchField_.left + inset, searchField_.top + inset,
                        searchField_.right - inset, searchField_.bottom - inset};
        const int searchIconPx = theme_->iconSmall();
        const int ix = searchInner_.left + theme_->S(6);
        const int iy = searchInner_.top + (searchInner_.bottom - searchInner_.top - searchIconPx) / 2;
        searchIconRc_ = {ix, iy, ix + searchIconPx, iy + searchIconPx};
    }
}


std::wstring HotkeyManager::ToolDisabledReason(int id) const {
    const Row* row = Selected();
    switch (id) {
    case kToolTabChord:
    case kToolTabSeq:
    case kToolTabMouse:
        // 表开关永远可点：点当前这张表是"没有变化"，不是"不允许"。
        // 禁用它会让用户以为另一张表也坏了。
        return std::wstring();
    case kToolEdit:
    case kToolClear:
    case kToolReset:
        // 三种行都可操作：组合键走捕获、鼠标走下拉弹窗、序列走文本编辑弹窗。
        if (!row) return L"先在列表里选一条命令";
        if (row->mouse && row->src.mouseBuiltin)
            return L"这是内置默认鼠标规则，不可编辑（可在 mouse.json 里另加一条覆盖）";
        return std::wstring();
    case kToolUndo:
        return undo_.empty() ? L"没有可撤销的改动" : std::wstring();
    case kToolRedo:
        return redo_.empty() ? L"没有可重做的改动" : std::wstring();
    case kToolCopyId:
        return (row || !multiSel_.empty()) ? std::wstring() : L"先选中一条命令再复制 id";
    case kToolExport:
    case kToolExportFile:
        // 没有任何自定义时导出得到空表 —— 让它说清原因，而不是"按了没反应"。
        return totalCustom_ > 0 ? std::wstring() : L"还没有自定义键位可导出";
    case kToolImport:
    case kToolImportFile:
        return std::wstring();   // 能不能导入要看内容，点下去再判并说清原因
    case kToolSelectAll:
        return view_.empty() ? L"当前没有可全选的行" : std::wstring();
    case kToolClearSearch:
        return query_.empty() ? L"搜索框已经是空的" : std::wstring();
    case kToolSort:
        return view_.empty() ? L"当前没有可排序的行" : std::wstring();
    case kToolHelp:
        return std::wstring();
    case kToolNone:
        return std::wstring();   // 分隔符不进绘制/命中，理由不会被用到
    }
    return L"未知的工具按钮";   // 新枚举项漏加 case 时至少给得出反馈
}

void HotkeyManager::RebuildTooltips() {
    if (!hwnd_ || !theme_) return;
    // Attach 幂等（只在首次建窗），SetTools 在文本未变时只搬热区 ——
    // 所以每次 Layout 都调它是安全的，搜索时每敲一个字重排也不会抖。
    tooltips_.Attach(hwnd_, theme_->S(360));
    int n = 0;
    const ToolButton* btns = ToolbarItems(&n);
    std::vector<ui::TooltipHost::Item> items;
    items.reserve(toolRects_.size() + 1);
    for (const ToolRect& tr : toolRects_) {
        if (tr.id == kToolNone) continue;
        const wchar_t* tip = nullptr;
        for (int i = 0; i < n; ++i) {
            if (btns[i].id == tr.id) { tip = btns[i].tip; break; }
        }
        ui::TooltipHost::Item it;
        it.rc = tr.rc;
        it.text = (tip && *tip) ? tip : L"";
        items.push_back(std::move(it));
    }
    if (recordBtn_.right > recordBtn_.left) {
        ui::TooltipHost::Item it;
        it.rc = recordBtn_;
        it.text = L"按键录制：按下组合键即可按此键筛选列表（Esc 退出）";
        items.push_back(std::move(it));
    }
    tooltips_.SetTools(items);
}

int HotkeyManager::HitTool(int x, int y) const {
    const POINT pt{x, y};
    for (const ToolRect& tr : toolRects_)
        if (PtInRect(&tr.rc, pt)) return tr.id;
    return kToolNone;
}

