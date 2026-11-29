// 自绘文件列表：shell 文件列表之外的可选可见层（列标题 + 行 + 图标/平铺多视图）。
// 【定位】与 ShellView 平行，不是替代品：IExplorerBrowser 仍导航、维护历史与选中，
// 右键/复制/删除/拖放由 shell 提供。本层在 customFileList 开启时盖在文件区上，
// 并把选中回写给 shell，让命令层继续工作。
// 【分层】layout 算矩形 → hit-test 共用 → paint 绘制，三者共用同一份几何；
// 所有绘制走 ui_draw.h 唯一原语 + Theme 令牌，不自建 DC/字体/画笔。
#pragma once
#include "cloud_sync_probe.h"        // cloudsync::Snapshot（FromSnapshot 的参数）
#include "common.h"
#include "custom_file_list_extvals.h"  // 扩展列取值的后台线程（ApplyExtValues 用）
#include "custom_file_list_host.h"    // 拖入目标 + 目录监听（宿主集成，见该头）
#include "custom_file_list_prefs.h"   // customlist::Prefs（kNameCol 的 static_assert 要用）
#include "custom_file_list_scroll.h"  // HBarGeom（横向滚动条几何）
#include "custom_file_list_rows.h"    // Row / Group：行模型（分组）的类型
#include "custom_file_list_sizes.h"   // 文件夹大小的后台计算结果（ApplyFolderSizes 用）
#include "theme.h"
#include "tooltip_host.h"

#include <array>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

class CustomFileListView {
public:
    enum Column : int { kName = 0, kDate, kType, kSize, kStatus, kColumnCount };
    // 读盘层用 Prefs::kNameCol 表达"名称列恒可见"（配置层不 include 本头），两处必须同值。
    static_assert(customlist::Prefs::kNameCol == kName, "Prefs::kNameCol 必须等于 kName");
    // 列标题文案：绘制 / 菜单 / 自动列宽共用这一份（C++20 inline constexpr）。
    static constexpr const wchar_t* kColumnLabels[kColumnCount] = {
        L"名称", L"修改日期", L"类型", L"大小", L"状态"};
    // 列宽上下限（96 DPI）的唯一口径：拖动/自动列宽/自定义输入/Columns() 压缩四处共用
    // （分散写就是"记账宽 62、显示宽 96、拖一下别的列就跳"的成因）。
    static constexpr int kMinColumnWidth96 = 60;
    static constexpr int kMaxColumnWidth96 = 2000;
    // 分列下限：名称 90 / 状态、大小 68（列头要放下"状态"+下拉，60 会被挤掉一个字）/ 其余 60；见 columns.cpp。
    static int MinWidth96(int col) {
        return col == kName ? 90 : ((col == kSize || col == kStatus) ? 68 : kMinColumnWidth96);
    }

    // ---- 云状态分段 ----
    // 分两段来源，各答一件事：
    //   ① 内容在哪（None/OnlineOnly/Available/Pinned/Excluded）—— 问 shell 属性
    //      System.FilePlaceholderStatus（文件）/ System.FileOfflineAvailabilityStatus
    //      （文件夹，SDK 注明 folders only）。**文件夹的属性位里没有云信息**
    //      （实测 attrs=0x10 只有 DIRECTORY），只看属性位整列文件夹会全空。
    //   ② 正在同步 / 出错（Syncing/Error）—— 问 System.StorageProviderState。
    // 逐档取值边界见 custom_file_list_status.cpp 与 cloud_sync_probe.cpp。
    //
    // 图标：overlay 位图优先（第三方网盘的自定义徽标只有这条路拿得到），没有就画
    // 系统图标字体字形（E753/E73E/F13E/E895/E7BA/E733）—— 资源管理器状态列用的
    // 也是这套字形，不是 overlay 位图（实测 OneDrive 未注册 handler，notepad 也是 ov=0）。
    enum class CloudState : int {
        None = 0,        // 非云项：普通本地文件（不画图标、不给文案）
        OnlineOnly,      // 仅在线（云）：内容不在本机，点开才下载
        Available,       // 可用（勾）：内容已完整在本机
        Pinned,          // 始终保留（实心勾）：已固定，不会为省空间被移出
        Syncing,         // 同步中（双箭头）：provider 报告正在传输
        Error,           // 同步出错（感叹号）：provider 报告失败/警告
        Excluded,        // 已排除（禁止）：provider 把它排除在同步之外
    };

    // 大小列两态：区分「没算」与「真是 0」；值来自 PKEY_Size，没有"部分"档。
    enum class SizeState : int {
        Unknown = 0,     // 没算 / 取不到（显示空串）
        Complete,        // 有值（0 也是真值：空目录）
    };

    // 属性位 → 状态语义（RECALL_ON_DATA_ACCESS/OFFLINE ⇒ 仅在线，PINNED ⇒ 已固定，
    // 单独 UNPINNED ⇒ 不给状态）。判定顺序即优先级，逐位依据见 status.cpp。
    static CloudState DetectCloudState(DWORD fileAttributes);
    // 探针快照 → 列上那一档。byAttrs 是属性位判出的兜底值（探针没答时用）；
    // 同步态优先于可用性（正在传 / 出错了比"仅在线"更该被看见）。
    static CloudState FromSnapshot(CloudState byAttrs, const cloudsync::Snapshot& snap);
    // 短文案 = 状态列单元格那一行字（Files/Pulse 的列都带文字）；空串 = 不显示。
    static const wchar_t* CloudStateText(CloudState s);
    // 状态的中文**长**文案：tooltip / 筛选菜单（说得清楚"为什么是这个状态"）。
    static const wchar_t* CloudStateLabel(CloudState s);

    struct Item {
        std::wstring name;       // 显示名（shell 决定，可能去掉已知扩展名）
        std::wstring rawName;    // 原始文件名（cFileName），扩展名筛选必须用这个
        std::wstring path;
        std::wstring type;
        std::wstring dateText;
        std::wstring sizeText;
        FILETIME modified{};
        ULONGLONG sizeValue = 0;
        bool isFolder = false;
        // 属性位判出的语义。**不是**最终显示值：显示/筛选走 EffectiveCloud，
        // 排序故意只用这个稳定值（见 actions.cpp）。
        // 覆盖图标索引不再存在这里：它在绘制时由 ico::CachedEx 与基图标一起取回，
        // 存进 Item 就等于逼着加载期对全目录逐项查（实测 42.9 ms/项）。
        CloudState cloudState = CloudState::None;
        // 大小列：文件夹大小的计算进度/完整性（两态，见 SizeState）。
        SizeState sizeState = SizeState::Unknown;
    };

    // 这一行真正该显示/筛选的那一档：属性位语义叠上同步引擎此刻的答案（绘制/筛选/
    // tooltip 共用）。out 非空时把探针快照带出 —— 状态列要拿里面的 iconRefs。
    CloudState EffectiveCloud(const Item& it, cloudsync::Snapshot* out = nullptr) const;
    // 状态图标取图的唯一实现（详细/网格/行/平铺档共用，见 custom_file_list_paint.cpp）。
    HICON ResolveStatusIcon(const Item& it, int overlayIndex, cloudsync::Snapshot& snap) const;    // 探针缓存键：修改时间 ^ 属性位语义。释放空间/固定不改这两样 ⇒ 另有保鲜期兜底。
    static unsigned long long CloudStamp(const Item& it);

    struct ScrollGeom {
        int x = 0, top = 0, width = 0, height = 0;
        int thumbY = 0, thumbH = 0, maxScroll = 0;
    };

    // 读取 shell 视图当前路径（定时器轮询，覆盖所有导航来源，不必改 app_nav.cpp）。
    using PathFn = std::function<std::wstring()>;
    // 双击文件夹：交给 App 走正常导航（压历史、更新地址栏），返回 true 表示已处理。
    using NavFn = std::function<bool(const std::wstring&)>;
    using NavNewTabFn = std::function<void(const std::wstring&)>;
    // 鼠标侧键：0 = X1（后退）、1 = X2（前进）。走 NavBack/NavForward，历史栈只有一份真相。
    using SideNavFn = std::function<void(int button)>;
    // 空白处双击 = 上一级（转发到命令总线 NavUp，理由见 OnLButtonDblClk）。
    using UpFn = std::function<void()>;
    using ActivateFn = std::function<void()>;
    using SelectionFn = std::function<void(const std::vector<std::wstring>&)>;
    // 右键：path 为空表示点在空白处（App 弹背景菜单）。screen 是屏幕坐标。
    using ContextMenuFn = std::function<bool(const std::wstring& path, POINT screen)>;
    using ViewModeFn = std::function<int()>;  // 读 shell 实际档位下标；<0 = 读不到

    explicit CustomFileListView(const Theme& theme) : theme_(theme) {}
    ~CustomFileListView();

    CustomFileListView(const CustomFileListView&) = delete;
    CustomFileListView& operator=(const CustomFileListView&) = delete;

    bool Create(HWND parent, const wchar_t* cls, PathFn pathFn);
    void Destroy();
    // rc 是父窗口（ShellView 容器）里的矩形；本控件在父窗口客户区从 (0,0) 铺满。
    void Resize(const RECT& rc);
    void SetVisible(bool visible);
    void SetViewMode(int mode);  // 0..7（viewmode::kModes 下标；5 = 详细信息）
    bool visible() const { return visible_; }

    // 立即加载目录（双击文件夹时先自绘刷新，再由 NavFn 让 App 更新 shell 与历史）。
    void SetPath(const std::wstring& path);
    const std::wstring& path() const { return path_; }
    // 名称列 tooltip：hover 到截断的名称时提示完整名（实现在 custom_file_list_tooltip.cpp）。
    void RebuildTooltip();
    void RefreshFromShell();
    void ReloadTheme();

    void SetNavFn(NavFn fn) { navFn_ = std::move(fn); }
    void SetNavNewTabFn(NavNewTabFn fn) { navNewTabFn_ = std::move(fn); }
    void SetSideNavFn(SideNavFn fn) { sideNavFn_ = std::move(fn); }
    void SetUpFn(UpFn fn) { upFn_ = std::move(fn); }
    void SetActivateFn(ActivateFn fn) { activateFn_ = std::move(fn); }
    void SetSelectionFn(SelectionFn fn) { selectionFn_ = std::move(fn); }
    void SetContextMenuFn(ContextMenuFn fn) { contextMenuFn_ = std::move(fn); }
    void SetViewModeFn(ViewModeFn fn) { viewModeFn_ = std::move(fn); }

    // ---- 从 shell 侧拉选中（实现在 custom_file_list_sync.cpp）----
    // 【为什么必须"拉"】自绘层只是视图，真相在 shell：Ctrl+A、Esc、nav.refresh、
    // F2 改名这些命令全都直接改 shell 的选中，本控件无从得知。不拉回来的表现是
    // "状态栏说已选 3/3、列表里一行都没高亮"——接着按 Delete 会删掉 3 个文件，
    // 而屏幕上看起来什么都没选。这不是少个功能，是两个真相。
    // 【为什么要两级】完整枚举是 O(n) 次 GetDisplayName（全选时上万项），不能每
    // 120ms 做一次。所以先取"指纹"（数量 + 选中集 PIDL 哈希 + 焦点项，都不含
    // GetDisplayName），只有指纹真的变了才做一次完整枚举。
    struct ShellSelection {
        unsigned count = 0;
        unsigned long long hash = 0;
        std::wstring markedPath;
    };
    struct ShellSelectionSource {
        std::function<ShellSelection()> fingerprint;                // 廉价：每拍都调
        std::function<unsigned(std::vector<std::wstring>&)> paths;  // 昂贵：仅指纹变化时调
    };
    void SetShellSelectionSource(ShellSelectionSource src) { selSource_ = std::move(src); }

    // ---- 就地重命名（实现在 custom_file_list_rename.cpp）----
    // 【为什么必须自己做】`file.rename` 走的是 shell 的 rename 动词，shell 把编辑框
    // 建在 DefView 里 —— 而本控件是盖在 DefView 上的 **HWND_TOP 兄弟窗口**，于是那个
    // 编辑框在自绘层**下面**：用户看不见、点不到，只能盲打。这不是"缺个功能"，
    // 是把已有的改名能力弄坏了。
    // 【提交不自己落盘】编辑框只负责收字符串，落盘交给 `fs.rename`
    // （`shellops::RenameTo` + `FOF_ALLOWUNDO` + 撤销记账 + 失败分类，全工程唯一一份）。
    // 顺带解决一件事：交互式改名的"旧名→新名"在这里是**确定的**，不必再靠改名前后
    // 两次目录清单做差集去猜（那条路在用户中途改主意时会算错，宁可少记一条）。
    // why：失败原因由宿主填（它才拿得到命令总线的 lastBlockReason）。本层不自己
    // 编原因 —— 自绘层看不到 HRESULT，"重命名失败"这四个字对使用者毫无用处。
    // 呈现时机也归本层：焦点迁移触发的提交不能弹模态框，只有人按 Enter 才弹。
    using RenameFn = std::function<bool(const std::wstring& oldPath, const std::wstring& newName,
                                        std::wstring* why)>;
    void SetRenameFn(RenameFn fn) { renameFn_ = std::move(fn); }
    // 对"唯一选中的那一项"开就地编辑框。返回 false = 本层不接（未启用 / 多选 /
    // 不是可枚举的文件系统目录 / 没有焦点行），调用方应回落到 shell 的 rename 动词。
    bool BeginRename();
    bool renaming() const { return renameEdit_ != nullptr; }

    // 宿主按光标位置转交滚轮（滚轮只发给焦点窗口，见 App::Run 的说明）。
    // 返回 true = 已消费，宿主不再派发。
    bool HandleWheelAt(UINT msg, WPARAM wParam, LPARAM lParam);

    // ---- 拖放（实现在 custom_file_list_drop.cpp）----
    // 光标下的**文件夹行**路径；不在文件夹行上返回空。拖拽高亮与落点共用。
    std::wstring FolderPathAt(POINT screen) const;
    // 拖放落点目录：FolderPathAt → 否则当前目录。空 = 不接受这次拖放。
    std::wstring DropTargetPath(POINT screen) const;
    // 拖拽过程中高亮的落点（空 = 无）。只影响绘制，不参与业务。
    void SetDropHighlight(const std::wstring& path);
    const std::wstring& dropHighlight() const { return dropHighlight_; }
    // 循环拖放自过滤：src==dst 或 dst 在 src 目录内部则跳过。
    // 独立成函数以便验证盘根 "C:\" 这类带尾斜杠源路径（拼接前先归一）。
    static bool IsDropIntoSelf(const std::wstring& src, const std::wstring& dst);
    // 一次落盘之后重新枚举（拖出移走 / 拖入完成都要调）。
    void ReloadAfterExternalChange();
    // 拖放靠近列表上下边缘时滚动（DragOver 调用，内部做屏幕→客户区转换）。
    void AutoScrollOnDrag(POINT screen);

    HWND hwnd() const { return hwnd_; }
    int selectedCount() const { return static_cast<int>(selectedPaths_.size()); }
    unsigned itemCount() const { return static_cast<unsigned>(items_.size()); }

    // 供 paint / hit-test 共用的几何（唯一计算处）。
    int HeaderHeight() const;
    int RowHeight() const;
    int TextPadding() const;
    // 网格档内容区宽：绘制/命中/行模型共用（否则"画出来的格子点不中"）。
    int ContentWidth() const;
    // 名称列文字矩形：绘制与 tooltip 截断判断共用（杜绝两种行宽）。
    RECT NameTextRect(const RECT& cell) const;
    // 固定前置序号列（dopus 的 # 列）：不排序/筛选/隐藏，也不进 Prefs（会迫使
    // 老配置迁移）；宽度写死常量，这正是 dopus 的 # 列行为。
    int IndexColumnWidth() const;
    RECT IndexColumnRect() const;  // 整列高，与 Columns() 同口径（绘制时裁到行/表头条）
    // 列总数 = 内建 5 列 + 扩展属性列（见 custom_file_list_extcols.h）。
    int ColumnCount() const;
    // 逻辑列 → 标题。内建走 kColumnLabels；扩展列走 Prefs::extCols 的标签缓存
    // （返回稳定指针，绘制/菜单/自动列宽都直接当 const wchar_t* 用）。
    const wchar_t* ColumnLabel(int col) const;
    // 逻辑列宽度下限：内建分列取（见 MinWidth96），扩展列统一 60（同口径）。
    int MinWidthFor(int col) const {
        return col < kColumnCount ? MinWidth96(col) : customlist::kMinExtWidth96;
    }
    // 屏幕槽位 → 逻辑列。**唯一的换算式**：0..4 走 order[]，其后扩展列逻辑序即屏幕序
    // （扩展列不参与重排，见 Prefs::extCols 的说明）。越界返回 -1。
    int LogicalColAtSlot(int slot) const;
    std::vector<RECT> Columns() const;
    ScrollGeom Scroll() const;
    int VisibleRows() const;
    bool NeedsScrollbar() const;
    // 横向滚动（详细信息档）：ColumnsWidth 是自然总宽，HBar 的 maxScroll 取它减可见宽。
    customlist::HBarGeom HBar() const;  bool NeedsHScrollbar() const;
    int ColumnsWidth() const;  void ClampHScroll();
    int ItemFromPoint(POINT pt) const;

    // ---- 行模型 ----（实现在 custom_file_list_rows.cpp；行数含分组头，滚动算术一律用它）
    int RowCount() const { return static_cast<int>(rows_.size()); }
    void RebuildRows();
    int ItemFromRow(int row) const;
    int RowOfItem(int itemIndex) const;
    int RowFromPoint(POINT pt) const;
    void ToggleGroupCollapse(int groupIndex);
    // 行序列的元素 / 第 i 项。**调用方先判下标有效**（RowFromPoint >= 0、i < itemCount()）。
    const customlist::Row& RowAt(int row) const { return rows_[static_cast<size_t>(row)]; }
    const Item& ItemAt(int i) const { return items_[static_cast<size_t>(i)]; }
    void NormalizeScroll();   // 行数变化后必须调，否则"收起几十行"会让下面露白

    int ColumnFromPoint(POINT pt) const;
    // 列头命中分区：列体（排序）/ 右缘分隔条（拖列宽）/ 右侧下拉区（筛选）。
    // 三者共用一个 Columns() 结果，绘制与命中没有第二套几何。
    enum class HeaderZone : int { None, Body, Divider, Dropdown };
    struct HeaderHit {
        int col = -1;
        HeaderZone zone = HeaderZone::None;
    };
    // 列头三段几何：字段段（排序）/ 下拉段（筛选）/ 分隔条（拖列宽）。
    // 绘制与命中共用这一份结果，杜绝"看到的边界"和"点到的边界"两套真相 ——
    // 上一版下拉区绘制用 col.right-pad-drop、命中用 col.right-grab-drop，
    // 两套几何差了 pad 与 grab，于是 hover 的块和点的块对不上。
    struct HeaderSegments {
        RECT body{};      // 字段段：标题 + 排序箭头
        RECT dropdown{};  // 下拉段：筛选按钮，独立 hover 高亮
        RECT divider{};   // 分隔条：1px 绘制区，抓取区比它宽（见 HitTestHeader）
    };
    HeaderSegments HeaderSegmentRects(int col) const;
    HeaderHit HitTestHeader(POINT pt) const;
    // 重排指示线画在 target 列的哪一侧（x 坐标）：源列落到 target 原 slot，
    // 向右拖(from<to)落在 target 之后→右缘，否则左缘。绘制与验证共用同一份计算。
    int ReorderMarkX(int targetCol, const RECT& col) const;
    int FilterZoneWidth() const;   // 右侧下拉区宽（物理像素）
    // 这一列现在要不要画下拉箭头：绘制与分段几何（字段段让位）共用这一份判据。
    bool HeaderShowsDropdown(int col) const;

private:
    static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l);
    void Paint(HDC dc, const RECT& rc);
    void PaintHeader(HDC dc, const RECT& rc);
    void PaintRows(HDC dc, const RECT& rc);
    void PaintGridCells(HDC, const RECT&), PaintInfoRows(HDC, const RECT&), PaintGridView(HDC, const RECT&);
    void PaintScrollbar(HDC dc, const RECT& rc);

    // 返回 false = 当前路径不是可枚举的文件系统目录（此电脑/搜索/库等），
    // 调用方应把自绘层隐藏，露出 shell 自己的内容页。
    // 【异步枚举】UI 线程只做一次 FindFirstFileW（判定可枚举 + 拿句柄），批量
    // 枚举交 worker，完成回填在 OnLoadDone（在途登记见 custom_file_list_async.h）。
    bool LoadItems();
    // 异步枚举的完成回填（实现在 custom_file_list_load.cpp）：装饰（类型名/
    // 显示名/云状态/覆盖/大小与日期文本，全部 shell 调用只许 UI 线程）→ 筛选/
    // 排序 → 重载收尾（剪枝选中/夹取滚动）。代次不符的回交在这里被丢弃。
    void OnLoadDone(LPARAM lParam);
    // 把后台算完的文件夹大小回填到 allItems_（实现在 custom_file_list_sizes.cpp）。
    // batch.dir 与当前路径不符时整批丢弃 —— 消息排队期间用户可能已经导航走了。
    void ApplyFolderSizes(const CustomListSizeBatch& batch);
    // 重新枚举后（改筛选 / 目录被外部改动）把上一次算完的大小立刻填回 items_：
    // 否则大小列会"闪一下空了"，还得为同一目录再扫一遍。
    void FillFolderSizesFromCache();
    // ---- 扩展列取值（实现在 custom_file_list_extcol_values.cpp）----
    void ApplyExtValues(const extvals::Batch& batch);
    // 排序主键是扩展列时预热整个目录：只靠"看得见的行按需取"永远排不对。
    void PrefetchExtSortValues();
    // 单元格文本：还没取到返回空串（与"取到了但没有值"在界面上同义）。
    const std::wstring& ExtValue(const std::wstring& path, int extIndex) const;
    void SortItems();
    // 把第 idx 行夹进视口（方向键跟随、UIA SetFocus 都要用同一套夹取）。
    void ScrollRowIntoView(int idx);
    void SelectAt(int idx, bool ctrl, bool shift);
    void NotifySelection();
    // 把 shell 的选中拉回来（见 SetShellSelectionSource 的说明）。
    void SyncSelectionFromShell();
    // 按路径找行号；找不到返回 -1。成员而非匿名命名空间里的自由函数：
    // 枚举/选择/同步三个文件都要用同一份口径。
    int IndexOfPath(const std::wstring& path) const;
    void OpenItem(int idx);
    // 打开一个路径（文件夹先刷新再交 App 导航，文件交给 shell）。**参数按值传**：
    // 文件夹分支会 SetPath 重建 items_，引用到这里已经悬空；子项行没有 items_ 下标。
    void OpenPath(std::wstring path, bool isFolder);    void BringToTop();
    RECT MarqueeRect() const;
    void UpdateMarqueeSelection();

    LRESULT OnKeyDown(WPARAM wParam, LPARAM lParam);
    void OnChar(WPARAM ch);   // 键入即定位：累积前缀跳到首项
    // ---- UIA（无障碍，实现在 custom_file_list_uia.cpp）----
    // 【为什么是成员】UIA 的 provider 跑在 UIA 的线程上，它要的每一样东西
    // （items_ / selectedPaths_ / focusPath_ / 行几何）都是私有成员；经
    // SendMessage 回到 UI 线程后，只有成员函数能直接回答。做成自由函数就得
    // 把这些逐个开成 public —— 为了无障碍把封装拆掉不划算。
    // 收口的消息：WM_GETOBJECT（取根 provider）+ uia::kMsg*（数量/取项/选中/
    // 只移焦点/加选/减选/激活）。消息号与标签栏、书签栏同一套（不同 hwnd，不冲突）。
    LRESULT OnUiaMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT OnLButtonDown(POINT pt, DWORD flags);
    LRESULT OnLButtonDblClk(POINT pt);
    LRESULT OnRButtonUp(POINT pt);
    LRESULT OnMouseMove(POINT pt);
    LRESULT OnMouseWheel(int delta);
    // 把选中项拖出去（实现在 custom_file_list_drag.cpp）。返回 true = 对方接受了。
    bool BeginDragOut();

    // ---- 列头交互（实现在 custom_file_list_header.cpp）----
    void ApplyColumnPrefs();
    void SaveColumnPrefs();
    bool OnHeaderLButtonDown(POINT pt, DWORD flags);
    bool OnHeaderLButtonDblClk(POINT pt);
    bool OnHeaderLButtonUp();
    bool OnHeaderMouseMove(POINT pt);
    void OnHeaderMouseLeave();
    bool OnHeaderRButtonUp(POINT pt, POINT screen);
    // fellBack = 右键落在 `#` 列/空白带，col 是回落来的排序列（单列操作要标出列名）。
    void ShowHeaderMenu(int col, POINT screen, bool fellBack = false);
    void ShowColumnChooser(POINT screen);  // 循环面板：勾选不关、可拖重排；唯一入口（见 .cpp 头）
    // 添加/移除属性列（循环面板，分组 + type-ahead 搜索，实现在 custom_file_list_extpick.cpp）。
    void ShowExtColumnMenu(POINT screen);
    void ShowColumnWidthSubMenu(int col, POINT screen);  // 档位近似；精确值走 PromptText
    void ToggleColumn(int col);        // 名称列与"最后一列"锁定（见 ColumnLocked）
    void ShowFilterMenu(int col, POINT screen);
    void AutoSizeColumn(int col);
    void ApplyFilter();
    bool ApplyFilterOne(const Item& it) const;
    // Ctrl+F 文本筛选：空格分词 AND 匹配文件名（含扩展名）；空 pattern 清除。状态跨会话保留。
    void PromptNameFilter();
    void SetNameFilter(const std::wstring& text);
    void ClearAllFilters();   // 清全部筛选（各列桶 + Ctrl+F）；必须连内存一起清，见 .cpp
    const std::wstring& nameFilter() const { return nameFilter_; }
    bool IsColumnFilterable(int col) const;
    bool ColumnVisible(int col) const;

    // ---- 就地重命名（实现在 custom_file_list_rename.cpp）----
    // 编辑框的子类过程：Enter 提交 / Esc 取消。静态成员才能碰私有成员，
    // 同时用 SetWindowSubclass 的 dwRefData 带 this（不用全局变量 ——
    // 双栏下两个窗格各有一个编辑框，全局变量会串）。
    static LRESULT CALLBACK RenameEditSub(HWND h, UINT m, WPARAM w, LPARAM l,
                                          UINT_PTR id, DWORD_PTR ref);
    // fromFocusLoss：点别处触发的提交。此时不能弹模态框（焦点正在迁移），
    // 失败原因只进日志/审计，界面回落到旧名。
    void CommitRename(bool fromFocusLoss);
    void EndRenameEdit();
    // 把编辑框贴到目标行上。目标行被滚出视口时自动收摊（编辑框浮在别的行上
    // 等于骗人：看起来在改 A，实际提交的是 B）。
    void LayoutRenameEdit();

    const Theme& theme_;
    HWND hwnd_ = nullptr;
    HWND parent_ = nullptr;
    bool visible_ = false;        // 用户开关（设置项）
    bool contentOk_ = false;      // 当前路径可枚举；false 时窗口隐藏，露出 shell
    // 本目录有没有云项：为假就压根不问同步引擎（普通目录问一圈全是 Idle）。
    // 判据三条并集（目录自己 / 子项云线索 / 一个子文件夹），理由见 load.cpp。
    bool anyCloud_ = false;
    // 上次重绘时同步引擎状态的代数（cloudsync::Revision）。变了就重绘一次：
    // 后台探针补上答案之后，那一行才能从"仅在线"换成"同步中"。
    unsigned long long probeRev_ = 0;
    bool hasFocus_ = false;
    bool hoverTracked_ = false;
    bool draggingScroll_ = false;
    bool marquee_ = false;
    // 按下在行上之后还没超过拖拽阈值：超过就转成"拖出去"（见 BeginDragOut）。
    bool dragPending_ = false;
    POINT dragStart_{};
    int lastDragY_ = 0, lastW_ = 0, lastH_ = 0;
    // 横条滑块拖动起点 x（-1 = 没在拖）；与 draggingScroll_ 分开记账，否则拖横条会带着行滚。
    int hDragFromX_ = -1;
    int wheelAccum_ = 0;          // 高精度滚轮的余数，跨消息累计
    POINT marqueeAnchor_{};
    POINT marqueeCurrent_{};

    std::wstring path_;
    std::vector<Item> allItems_;  // 未筛选全集；筛选下拉从这里取值，items_ 是筛选后视图
    std::vector<Item> items_;
    // 行序列：绘制/命中/滚动/键盘的唯一遍历源（分组关闭时与 items_ 一一对应）。
    std::vector<customlist::Row> rows_;
    std::vector<customlist::Group> groups_;
    std::set<std::wstring> selectedPaths_;
    std::set<std::wstring> marqueeBase_;   // 框选开始时的选中集合（Ctrl 追加用）
    std::wstring hoverPath_;
    std::wstring dropHighlight_;   // 拖拽中的落点行（绘制用）
    std::wstring focusPath_;
    std::wstring anchorPath_;
    std::wstring typeAhead_;       // 键入即定位的累积前缀（WM_CHAR）
    DWORD typeAheadTick_ = 0;      // 上次敲键的 tick，>1s 清空前缀
    DWORD lastSelectionWriteTick_ = 0;  // 本层刚写过 shell 选中的时刻，用于避开异步落地中间态
    ShellSelection preWriteSel_;        // 写入那一刻 shell 的指纹：没变=还没落地
    int sortCol_ = kName;
    bool sortAsc_ = true;
    // Shift+点击追加的次排序键（最多 3 个），rank = 下标 + 2。
    std::array<int, 3> sortExtraCols_{};
    std::array<bool, 3> sortExtraAsc_{};
    int sortExtraCount_ = 0;
    int viewMode_ = 5;  // 当前视图档位（0..7，5=详细信息）
    int scroll_ = 0;
    int hscroll_ = 0;   // 横向偏移（不落盘：它是"此刻在看哪一段"的瞬时状态）

    // 列头热态 / 分隔条拖动（分区几何见 HitTestHeader / HeaderSegmentRects）。
    // hotCol_ + hotZone_ 必须成对消费：只有列号表达不了"字段段 hover"和
    // "下拉段 hover"的区别，上一版整列一起亮就是漏了 zone。
    int hotCol_ = -1;
    HeaderZone hotZone_ = HeaderZone::None;
    bool resizing_ = false;
    int resizeCol_ = -1;
    int resizeStartX_ = 0;
    // 列头字段段按下：抬起时区分"点击排序"与"拖动重排"（超阈值才算拖动）。
    // reorderTargetCol_ 是拖动中落点列，绘制插入指示线用。
    int reorderCol_ = -1;
    int reorderStartX_ = 0;
    int reorderTargetCol_ = -1;
    bool reordering_ = false;
    // 筛选：-1 = 该列不限；类型/名称列的文本值另行存。
    // 【口径】筛选只影响本层可见行，shell 的选中与状态栏计数仍是真相。
    std::array<int, kColumnCount> filterBucket_{};
    std::array<std::wstring, kColumnCount> filterText_;
    std::wstring nameFilter_;  // Ctrl+F 全文筛选 pattern（空 = 不限）
    // 扩展列的标题缓存：ColumnLabel 要返回稳定指针，不能每次临时构造。
    // 与 Prefs::extCols 同步的唯一时机是 ApplyColumnPrefs（加/删/读盘之后）。
    std::vector<std::wstring> extLabels_;
    // 扩展列已解析的值：path → 列 id → 文本。**视图级而不塞进 Item**：值属于
    // (路径, 列)，塞进 Item 会让 items_/allItems_ 两份副本各自过期。
    std::map<std::wstring, std::map<std::wstring, std::wstring>> extValues_;

    PathFn pathFn_;
    NavFn navFn_;
    NavNewTabFn navNewTabFn_;
    SideNavFn sideNavFn_;
    UpFn upFn_;
    ActivateFn activateFn_;
    SelectionFn selectionFn_;
    ContextMenuFn contextMenuFn_;
    ViewModeFn viewModeFn_;
    RenameFn renameFn_;
    ui::TooltipHost tooltip_;
    ShellSelectionSource selSource_;
    ShellSelection shellSel_;   // 上次拉到的指纹：用来判断"选中变了没有"

    // 就地改名的编辑框。renamePath_ 在编辑期间**不变** —— 它标识"这一行在改"，
    // 编辑框里的文字只是候选新名。renameFinishing_ 挡住重入：DestroyWindow
    // 会同步派发 WM_KILLFOCUS，不挡就会在提交过程中再提交一次。
    // renameRect_ 是**边框矩形**（含那 1px 边），不是编辑框本身：编辑框让出 1px
    // 边框在它里面。边框只能由父窗口画 —— 编辑框是子窗口，父窗口带 WS_CLIPCHILDREN，
    // 子窗口内腔的像素轮不到父窗口碰；反过来那 1px 环又不在子窗口里。
    HWND renameEdit_ = nullptr;
    std::wstring renamePath_;
    RECT renameRect_{};
    bool renameFinishing_ = false;
};
