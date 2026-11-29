// 快捷键管理器：自绘三栏面板（左 筛选 / 中 命令表 / 右 详情 + 底部状态栏）。
//
// 【为什么整窗自绘，而不是原来的 ListBox + ListView + BUTTON】
// 旧实现只有"底色 + 深色标题栏"跟着主题走：ListBox / ListView / BUTTON 全是系统
// 画的，深色主题下那块控件仍是浅色（表头、滚动条、按钮、选中行都在系统配色里），
// 于是窗口看起来像"深色底上贴了三块白板"。这不是调色能修的 —— 系统控件的配色
// 由 uxtheme 决定，SetWindowTheme(DarkMode_Explorer) 只能救回一部分，表头与
// 滚动条依旧浅色（Explorer++ 至今卡在这一步，见 docs/RESEARCH-OPENSOURCE-*）。
// 所以跟设置对话框一样：**所有像素自己画**，颜色只从 Theme 取。
//
// 【为什么是非模态】旧实现用 EnableWindow(owner, FALSE) 把主窗口锁死。可这个
// 面板的用途恰好是"改完立刻试"：用户改完键位想回主窗口按一下看生效没，模态就
// 必须关窗再开窗。设置对话框早就按非模态做了（见 settings_dialog.h 的说明），
// 这里对齐同一套心智。代价是"捕获键位期间要自己盯着焦点"——见 BeginCapture。
//
// 【分层与设置对话框一致】五个 .cpp 按"做什么"分，不按行数分：
//   hotkey_manager.cpp           窗口生命周期 / 消息路由 / 子控件子类
//   hotkey_manager_model.cpp     模型（哪些行可见 / 冲突是谁 / 搜索匹配）
//   hotkey_manager_layout.cpp    三栏几何 / 行与详情命中 —— 与绘制共用矩形
//   hotkey_manager_toolbar.cpp   工具栏按钮表 / 几何 / 启用原因 / 浮层热区
//   hotkey_manager_draw.cpp      三栏绘制
//   hotkey_manager_toolbar_draw.cpp 工具栏绘制
//   hotkey_manager_actions.cpp   点击 / 键盘 / 工具分派
//   hotkey_manager_edit.cpp      批量改键动作（清除 / 还原）
//   hotkey_manager_detail.cpp    右栏三个 EDIT 的显示与提交
//   hotkey_manager_capture.cpp   改键捕获状态机
//   hotkey_manager_clip.cpp / file.cpp / mouse.cpp / sequence.cpp / menu.cpp
//                                剪贴板 / 文件 / 鼠标规则 / 序列 / 右键菜单
#pragma once
#include <string>
#include <vector>

#include "common.h"
#include "icon_glyph.h"
#include "input_router.h"
#include "theme.h"
#include "tooltip_host.h"

class HotkeyManager {
public:
    // 创建（owner = 主窗口；主窗口关掉时它跟着走）。已创建则直接返回 true。
    bool Create(HWND owner, const Theme& theme, InputRouter& router);
    // 显示并前置（不重复建窗口：两份管理器并排会让人搞不清改的是哪一份）。
    void Show();
    // 主题切换后重建字体/重排/重绘。App::ApplyTheme 调它（与 settingsDialog_ 同处）。
    void ReloadTheme();
    // 键位被**外部**改过（hotkey.set / hotkey.clear / hotkey.reset 命令、AI 通道）
    // 之后重读一遍。
    //
    // 【为什么需要】面板自己的改动会自己刷新，但命令总线上的改动它不知道 ——
    // 于是出现"AI 改了键、面板还显示旧键"。那是一块说谎的界面，比不显示更糟。
    // 只重读数据，不改筛选：外部改键不会改变"有哪些命令"。
    void OnKeymapChangedExternally();
    bool Visible() const;

private:
    // 一行的状态档。文案与颜色由 StatusText/StatusColor 一处给
    // （绘制与命中不各判一次 —— 两处各判一次迟早会分叉）。
    enum RowStatus { kOk = 0, kConflict, kReserved, kUnimplemented };

    // 排序键。点表头切换，再点同列反向。
    //
    // 【为什么"命令"是默认且必须存在】键位表原本的顺序是 keymap.json 的书写顺序，
    // 那对用户毫无意义（既不是字母序也不是分组序）。默认按标题排，至少能
    // "按名字找一条"；而按键位排是排查冲突时唯一有用的视角。
    enum SortKey { kSortTitle = 0, kSortKey, kSortScope, kSortStatus };

    // 行类型：组合键 / 序列键 / 鼠标快捷键。
    //
    // 【为什么必须分开而不是混排】这三类东西的性质根本不同：
    //   · 组合键 —— 单个 chord，可在这里改键/清除/还原，写回 data/keymap.json
    //   · 序列键 —— 多键状态机（前缀 + 超时 + 唯一匹配），**只读**，要改得动文件
    //   · 鼠标键 —— 目标区 × 按钮 × 触发 × 修饰键，下拉式编辑（不录制），写回 data/mouse.json
    // 混在一张表里时，112 条可编辑的行被 169 条只读的行埋掉：用户滚半天点中一条
    // 才发现按钮是灰的。分开之后，"能改的东西"与"参考资料"各占一张表，
    // 工具栏的启用态也就不会整片发灰。
    enum RowType { kTypeChord = 0, kTypeSeq, kTypeMouse };

    // 工具栏按钮 id。0 保留为"没命中"，所以从 1 起。
    //
    // 【前两颗不是"动作"，是"表开关"】组合键与序列键是两张性质不同的表
    // （可编辑 vs 整表只读的参考信息）。把它们做成工具栏上的两个开关，而不是
    // 左栏筛选项的头两项，是因为"我在看哪一类"是**模式**，"我要做什么"是**命令**：
    // 混在筛选列表里时，点"序列键"看起来只是筛了一下，实际整张表都换了 ——
    // 用户会以为自己筛错了。模式开关归工具栏，筛选归左栏，各归各位。
    enum ToolId {
        kToolNone = 0,
        kToolTabChord = 1,   // 表开关：组合键
        kToolTabSeq,         // 表开关：序列键
        kToolTabMouse,       // 表开关：鼠标快捷键
        kToolEdit,           // 改键（等同回车）；鼠标表 = 编辑规则
        kToolClear,        // 清除键位（写解绑哨兵）
        kToolReset,        // 还原此项默认（写回出厂键）
        kToolUndo,         // 撤销
        kToolRedo,         // 重做
        kToolCopyId,       // 复制命令 id
        kToolExport,       // 导出自定义键位到剪贴板
        kToolImport,       // 从剪贴板导入自定义键位
        kToolExportFile,   // 导出自定义键位到 JSON 文件
        kToolImportFile,   // 从 JSON 文件导入自定义键位
        // 高频动作从键盘/右键提升成按钮：鼠标用户不必记快捷键。
        kToolSelectAll,    // 全选当前筛选下的可见行（Ctrl+A）
        kToolClearSearch,  // 清空搜索词，显示全部（Esc）
        kToolSort,         // 循环切换排序键（命令→范围→键位→状态）
        kToolHelp,         // 显示/隐藏快捷键速查卡（F1）
    };

    // 一次可撤销的改动。
    //
    // 【为什么记 setting + 旧值，而不是记"命令 + 键"】还原动作的旧值可能是
    // "出厂键位"（该条本来没被改过），那与"改成某个键"是两种状态，用一个
    // 字符串表达不了。oldKey 空 = 原本是出厂值（撤销时应当还原出厂键）。
    struct UndoStep {
        std::wstring setting;
        std::wstring oldKey;   // 空 = 原本就是出厂值 / 原本没有序列
        std::wstring newKey;   // 空 = 改动后就是出厂值 / 序列已删除
        // 序列键按 command 定位（seq 文本会被改，不能当身份）。
        bool sequence = false;
        std::wstring command;
    };

    // 一行 = 路由层的一行 + 派生态。
    //
    // 【为什么不直接拿 BindingRow 用】"冲突是同谁撞的"只有面板知道
    // （要给出**对方的名字**，而不是一个 bool）；"键位显示成什么"也要按
    // 序列/未绑定分别处理。这些是展示语义，不该塞回输入端。
    struct Row {
        BindingRow src;
        std::wstring keyText;   // 单元格文本："Ctrl+W" / "（未绑定）" / "g g"
        std::wstring peers;     // 真冲突的对方命令名（" · " 分隔；空 = 没真冲突）
        // 可共存的同键者：同键但对方是"标签栏作用域的裸键"（或自己是），
        // 焦点不在标签栏时一方让位，所以不算错。用弱色提示，不标红。
        std::wstring softPeers;
        int status = kOk;
        bool sequence = false;
        bool mouse = false;     // 鼠标规则行（第四类展示语义，走下拉编辑不录制）
        bool custom = false;    // 用户改过（键位芯片前画实心点）
        bool unbound = false;   // 显式解绑（画空心点）
    };

    // 判断一行是否属于当前表。三态逻辑只在这里写一遍 —— 以前是
    // `r.sequence == (tableType_==kTypeSeq)` 这个二值式散落在 Refilter /
    // RebuildGroups / 命中数三处，加第三张表时极易漏改一处导致空表/串表。
    bool RowInCurrentTable(const Row& r) const;

    // 左栏一个筛选项。
    //
    // 【为什么不写死一串中文】旧实现把 8 个范围名硬编码在数组里，再拿**字符串**
    // 去比对 r.scope —— 只要某个命令的 scopeUi 不在那 8 个里（新增一类、
    // 或拼写不同），它的行就永远只能在"全部"下看到，而且没有任何检查会报。
    // 现在筛选项从数据里长出来：范围名取实际出现的值，计数也是数出来的。
    struct Group {
        std::wstring id;      // "all" / "custom" / "conflict" / "sequence" / "scope:<名>"
        std::wstring name;
        ico::IconId icon = ico::IconId::None;
        int total = 0;        // 组内总项数
        int hits = 0;         // 当前搜索词下的命中数
    };

    // 一行在屏幕上的几何。绘制与命中**共用**这一份：两处各算一遍迟早错位，
    // 错位的表现是"点在键位芯片上却选中了下一行"。
    struct RowLayout {
        RECT row{};
        RECT title{};
        RECT scope{};
        RECT chip{};
        RECT status{};
    };

    // 几何。右栏现在是"表单"：命令 id / 范围 / 键位三块都是真 EDIT
    // （可复制、可选中、可键入），不是画出来的假文字。Box 是画在父窗口上的
    // 边框，Edit 是内缩 1px 的控件落位 —— 控件背景不会盖掉这圈边框。
    struct DetailLayout {
        RECT title{};
        RECT cmdLabel{};
        RECT cmdBox{};
        RECT cmdEdit{};
        RECT cmdDrop{};      // 命令字段右端的 ⌄：点开命令下拉列表
        RECT scopeLabel{};
        RECT scopeBox{};
        RECT scopeEdit{};
        RECT keyLabel{};
        RECT keyBox{};       // 捕获态时也在这里画实时回显框
        RECT keyEdit{};
        RECT meta{};         // "来源 默认"
        RECT defaultKey{};   // "默认 Ctrl+L"
        RECT conflict{};     // 冲突说明（可能多行）
        RECT edit{};
        RECT clear{};
        RECT reset{};
        RECT resetAll{};
        RECT hint{};
    };

    // 工具栏上的一颗按钮。
    //
    // 【为什么按钮表是数据而不是一串手写矩形】工具栏是这一版新增的骨架，按钮
    // 数量会随功能长（现在 10 颗动作按钮 + 2 颗表开关）。手写矩形意味着每加
    // 一颗都要同步改布局、命中、绘制、禁用判定四处；做成表之后，加按钮只是
    // 往 kToolbar 里加一行，四处自动跟上。
    struct ToolButton {
        int id;                // ToolId
        ico::IconId icon;
        const wchar_t* tip;    // 悬停浮层提示（图标是唯一视觉，tip 是唯一文字解释）
    };
    // 【为什么删掉 text 字段】工具栏是纯图标条：按钮上不再出现文字，也不再
    // 用描边圈出按钮形状（只靠底色表达悬停/选中/主操作）。文字留在 tip 里，
    // 鼠标停上去由 ui::TooltipHost 浮层给出 —— 状态栏那块留给操作结果，
    // 不再被"按钮解释"长期占着（那是用户报的"悬浮没提示"的根因）。
    struct ToolRect {
        int id = 0;
        RECT rc{};
    };

    // 表头列（排序 + 命中共用一份定义）。
    //
    // 【为什么要抽出来】表头绘制、排序命中、列矩形三处都要知道"有哪些列、
    // 各占哪一段"。以前绘制一处按行矩形反推、命中一处再反推一遍 ——
    // 两份反推迟早分叉，表现是"点'键位'却按'范围'排了"。
    struct Column {
        int sortKey;           // SortKey
        const wchar_t* title;
        RECT rc{};
    };

    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK SearchSub(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    // 右栏三个 EDIT 的子类：uIdSubclass = 1 命令 / 2 范围 / 3 键位。
    // 命令可键入跳转（回车）/ 点右侧 ⌄ 弹列表；范围回车筛选；键位回车绑定。
    // Esc 一律还原成选中行的真实值，Tab 把焦点交回列表。
    static LRESULT CALLBACK DetailEditSub(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);

    // 搜索框的占位提示。框里确实写着这几个字（无 comctl32 v6 清单，用不了
    // cue banner），但**语义上它是占位而不是内容**：子类在首次真实输入前
    // 自动清掉它，退格/删除也是直接清空而非逐字删（规则同设置对话框）。
    // 因此 searchPlaceholder_ == true 与"用户没在搜"永远等价。
    static constexpr const wchar_t* kSearchPlaceholder = L"搜索命令、键位或 id";

    // ---- 模型（hotkey_manager_model.cpp）----
    void RebuildRows();     // 从 router 重读 + 派生（冲突对方 / 状态 / 键位文本）
    void RebuildGroups();   // 从数据长出筛选项（含计数）
    void Refilter();        // 按 (group_, query_) 重算 view_ 与各组 hits
    bool Matches(const Row& r) const;
    const Row* Selected() const;
    const Row* FindRow(const std::wstring& setting) const;   // 批量动作的落位（按 setting 精确找行）
    int SelectedViewIndex() const;              // -1 = 没选中 / 不在当前视图里
    void SelectViewIndex(int vi);
    // 排序：设键 + 方向（同列再点反向）。改完要 Refilter（view_ 的顺序就是显示顺序）。
    void SetSort(SortKey key);
    // 切换筛选项（只在当前表内筛）。表由 SetTableType 管，不经过这里。
    void SetGroup(const std::wstring& id);
    // 切换表（组合键 / 序列键）。**tableType_ 只允许经过这里改**。
    //
    // 【为什么把"切表"与"筛选"拆成两个入口】它们以前合在 SetGroup 里：
    // 点左栏的"序列键"既是切表又是筛选，于是 group_ 与 tableType_ 必须
    // 手工保持一致（代码里得写一段"若 id == sequence 则 tableType_ = ..."）。
    // 现在切表走工具栏开关、筛选走左栏，两者各有一个写入点，就不需要
    // "保持一致"这种靠注释维持的约定了。
    void SetTableType(RowType t);
    bool IsSelectedSetting(const std::wstring& setting) const;
    void SelectAllVisible();
    void ClearMultiSelection();
    // 多选时受影响的 setting 集合：多选非空则用它，否则用当前单选行。
    std::vector<std::wstring> TargetSettings() const;

    // ---- 撤销（hotkey_manager_actions.cpp）----
    void PushUndo(const UndoStep& step);
    void UndoLast();
    void RedoLast();
    void ApplyUndoStep(const UndoStep& step, bool forward);

    // ---- 排布与命中（hotkey_manager_layout.cpp）----
    static void MinClientSize(const Theme& theme, int* w, int* h);
    // 工具栏按钮表（唯一来源，定义在 layout.cpp）。布局/命中/绘制/启用判定共用。
    static const ToolButton* ToolbarItems(int* count);
    void Layout();
    void LayoutToolbar();
    void LayoutRows();
    void LayoutRight();
    int RowHeight() const;
    int HitGroup(int x, int y) const;      // -1 = 没命中
    int HitRow(int x, int y) const;        // view_ 下标；-1 = 没命中
    int HitDetail(int x, int y) const;     // 0 无 / 1 编辑 / 2 清除 / 3 还原此项 / 4 还原全部 / 5 命令⌄
    int HitTool(int x, int y) const;       // ToolId；0 = 没命中
    int HitSortHeader(int x, int y) const; // SortKey；-1 = 没命中
    void ScrollBy(int delta);
    void EnsureVisible(int viewIndex);
    bool ToolEnabled(int id) const;
    // 按钮禁用原因（空 = 可用）。启用判定与提示文案同源：禁用一颗按钮却不
    // 说为什么，用户只会得到"点了没反应"—— 这正是第二轮反馈的第 2 条。
    std::wstring ToolDisabledReason(int id) const;
    // 从 toolRects_ + ToolButton::tip 重建工具栏浮层。布局一变就调：
    // 矩形热区要跟着按钮走，否则"图标挪了、提示还在老地方"。
    void RebuildTooltips();

    // ---- 绘制（hotkey_manager_draw.cpp）----
    void Paint(HWND hwnd);
    void PaintRail(HDC dc);
    void PaintToolbar(HDC dc);
    void PaintTable(HDC dc);
    void PaintRow(HDC dc, int viewIndex);
    void PaintDetail(HDC dc);
    void PaintStatus(HDC dc);
    // 键位芯片（键帽那个样子）。同一处画，中栏与右栏共用，
    // 于是"同一组合键在两处宽度不同"这种低级不一致不可能发生。
    // fg 由调用方给（未绑定用 inert、冲突用 danger），底色与边框只在这里定。
    void PaintChip(HDC dc, const RECT& rc, const std::wstring& text, bool emphasis, COLORREF fg);
    // 一颗小方块：自定义 = accent，已解绑 = inert。没这两者就不画。
    void PaintSourceDot(HDC dc, const RECT& rc, const Row& row);

    // ---- 交互（hotkey_manager_actions.cpp）----
    void OnClick(int x, int y);
    void OnDoubleClick(int x, int y);
    void OnRightClick(int x, int y);
    void OnKeyDown(UINT vk);
    void OnTimer(UINT_PTR id);
    void OnTool(int id);
    void ToggleRecording();
    void StopRecording();
    void BeginCapture();
    void CancelCapture();
    // 鼠标规则的编辑走下拉式弹窗（不是键盘捕获），见 hotkey_manager_mouse.cpp。
    void EditMouseRule(const Row& row);
    // 序列键的编辑走文本弹窗（多键序列不是一次按键捕获），见 hotkey_manager_sequence.cpp。
    void EditSequence(const Row& row);
    // 序列表的「还原全部序列」（两步确认，只动 sequences）。
    void ResetAllSequences();
    // 捕获到一个完整组合键。可能先要过"这键已经被别人占了"这一关。
    void CommitCapture(const KeyChord& c);
    void ClearSelected();
    void ResetSelected();
    void ResetAll();
    // 鼠标表下新增一条规则（走下拉弹窗），见 hotkey_manager_mouse.cpp。
    void AddMouseRule();
    // 复制选中行的命令 id（可粘到 hotkey.set 里）。多选时逐行。
    void CopySelectedIds();
    void ExportToClipboard();
    void ImportFromClipboard();
    void ExportToFile();
    void ImportFromFile();
    // 导出/导入的共用核心。剪贴板与文件两条路必须共用同一套序列化与校验 ——
    // 否则"导出到文件"存出来的格式和"导入剪贴板"认的格式迟早分叉。
    // 返回导出文本；count 为实际导出的条数（0 = 没有自定义，调用方别写空文件）。
    std::wstring BuildExportJsonText(int* count);
    void ApplyImportText(const std::wstring& text);
    void SetStatus(const std::wstring& msg, bool error = false);
    // 右栏"键位"EDIT 回车：chord::Parse → 冲突两步确认 → 落盘。
    // 与捕获路径共用 PeerOf 口径，避免"捕获说冲突、键入说能绑"。
    void CommitTypedKey();
    // 右栏"命令"EDIT 回车：按标题/id 定位到对应行（不改写命令本身）。
    void CommitCommandJump();
    // 右栏"命令"字段右侧 ⌄：复用 ShowPopupList 列出当前视图的命令。
    void ShowCommandDropdown();
    // 右栏"范围"EDIT 回车：把该范围筛成当前组（走 SetGroup）。
    void ApplyScopeFilter();
    // 把选中行的命令/范围/键位写回三个 EDIT。选中项变了就必须调。
    void SyncDetailEdits();
    // 当前按住的修饰键文案（"Ctrl+Shift+"），用于捕获/录制期间的实时回显。
    std::wstring HeldModsText() const;
    void SyncSearchBox();
    std::wstring SearchRawText() const;

    HWND hwnd_ = nullptr;
    HWND owner_ = nullptr;
    HWND searchEdit_ = nullptr;
    // 右栏三个真 EDIT（命令 id 只读 / 范围可筛选 / 键位可键入提交）。
    HWND cmdEdit_ = nullptr;
    HWND scopeEdit_ = nullptr;
    HWND keyEdit_ = nullptr;
    // 键入键位时的冲突两步确认：记下待确认的键文本（空 = 没有待确认）。
    std::wstring pendingTypedKey_;
    ui::TooltipHost tooltips_;
    const Theme* theme_ = nullptr;
    InputRouter* router_ = nullptr;

    std::vector<Row> rows_;      // 全量（与 router_->Rows() 同序）
    std::vector<Group> groups_;
    // 左栏当前真正画出来的组（groups_ 的下标）。搜索时 Refilter 把 0 命中的组
    // 剔掉，只留"全部"和有命中的组；绘制与命中都读这一份，所以"看不见的组"
    // 也点不到。groups_ 始终是全量，清词时原样恢复。
    std::vector<int> visibleGroups_;
    std::vector<int> view_;      // 可见行（rows_ 下标）
    std::vector<RowLayout> rowLayout_;   // 与 view_ 同序

    // 分表：组合键 / 序列键。工具栏最左两颗开关切换（见 SetTableType）。
    //
    // 【为什么用"当前表"而不是"两张表各滚各的"】同一时刻只有一个滚动位置、
    // 一个选中项、一个详情面板。两张表各自独立滚动听起来更"完整"，但用户
    // 切回来会发现"刚才看的那条不知道在哪了" —— 而这两张表的规模（112 / 169）
    // 都不需要各自的滚动记忆。
    RowType tableType_ = kTypeChord;

    std::wstring group_ = L"all";
    std::wstring selSetting_;    // 选中行的 setting（跨重排稳定）
    std::wstring query_;
    std::wstring searchText_;
    bool searchPlaceholder_ = true;

    // ---- 排序 ----
    SortKey sortKey_ = kSortTitle;
    bool sortAsc_ = true;

    // ---- 多选（Ctrl/Shift 点击、Ctrl+A）。存 setting 而不是下标：重排/筛选后下标全变。----
    std::vector<std::wstring> multiSel_;
    int anchorView_ = -1;        // Shift 连选的锚点（view_ 下标）

    // ---- 撤销 / 重做 ----
    //
    // 【为什么要撤销】改键是直接落盘的（data/keymap.json）。一次误点就把用户
    // 用了半年的键位覆盖掉了 —— 而"还原此项默认"只对**改过**的行有效，
    // 覆盖掉一个原本是出厂的键之后，用户想回到"刚才那样"没有任何路径。
    // 撤销栈补的就是这条路。
    std::vector<UndoStep> undo_;
    std::vector<UndoStep> redo_;
    static constexpr size_t kUndoLimit = 100;

    std::wstring status_;
    bool statusError_ = false;

    // ---- 捕获 ----
    bool capturing_ = false;
    std::wstring captureSetting_;
    // 冲突待确认：已按过的组合键 + 占用它的命令名。再按同一个键才真写下去。
    bool conflictPending_ = false;
    KeyChord pendingChord_;
    std::wstring pendingPeer_;

    // ---- 录制（按键盘来筛选，VS Code 的 Record Keys）----
    bool recording_ = false;
    int recordMods_ = 0;

    // ---- 还原全部默认的两步确认（不用 MessageBox：那是系统浅色框，深色下刺眼）----
    bool resetArmed_ = false;

    int hoverRow_ = -1;
    int hoverGroup_ = -1;
    bool hoverRecord_ = false;
    int hoverTool_ = 0;          // ToolId；0 = 没悬停在按钮上
    int hoverSort_ = -1;         // SortKey；-1 = 没悬停在表头上
    int pressedTool_ = kToolNone; // 按下态：点下去到抬起来之间给一次可见反馈
    bool helpVisible_ = false;    // F1 / 帮助按钮的速查卡
    bool tracking_ = false;

    int scroll_ = 0;
    int scrollMax_ = 0;

    int totalAll_ = 0;
    int totalCustom_ = 0;
    int totalConflict_ = 0;

    // 几何（物理像素）
    RECT toolbar_{};
    std::vector<ToolRect> toolRects_;
    RECT colA_{};
    RECT colB_{};
    RECT colC_{};
    RECT statusBar_{};
    // 工具栏上的搜索框：绘制、EDIT 落位、点击放行三处共用这一份。
    // 以前还有一个 searchBox_（搬家前的"绘制用矩形"），只写不读 —— 已删：
    // 两个矩形表达同一个东西，迟早有一处画的是旧值。
    RECT searchField_{};
    // 边框内腔（地址栏同规格：外框缩 1px）与放大镜图标的落位。
    // 它们由 Layout 算一次，绘制与 EDIT 摆位只读，不各算一遍。
    RECT searchInner_{};
    RECT searchIconRc_{};
    RECT railList_{};
    RECT railFoot_{};
    RECT recordBtn_{};       // 录制按钮（工具栏右端，搜索框右边）
    RECT tableHead_{};
    std::vector<Column> columns_;   // 表头列（排序命中与绘制共用）
    RECT body_{};
    RECT detailBox_{};
    DetailLayout detail_{};

    static constexpr UINT_PTR kTimerReset = 0x5301;
    static constexpr UINT_PTR kTimerStatus = 0x5302;
};
