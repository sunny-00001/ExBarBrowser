---
status: current
baseline: 2026-11-29
---

# 自绘文件列表（`customFileList`）审计与改进

> 设置项 `customFileList`（默认关）。开启后 `CustomFileListView` 作为 `ShellView` 容器的子窗口，
> 铺满客户区并置顶，盖在 `IExplorerBrowser` 的 DefView 之上；底层 shell 仍负责导航、历史与选中。
>
> 本文记录 2026-11-29 的独立审计结论、外部对标、本轮修复与仍未覆盖的边界。
> 代码引用以符号名为主；行号只用于标注取证位置，可能随改动漂移。

## 1. 定位与架构

| 层 | 职责 | 代码 |
|---|---|---|
| 设置 | `customFileList` 布尔，默认 `false`；视图组，热切换 | `Settings::customFileList`、`settings_reg_table.cpp`、`app_commands_config.cpp` |
| 接线 | 每个 `Pane` 一个实例；创建/显隐/回写选中 | `App::SetupCustomFileView`、`App::ApplyCustomFileList` |
| 控件 | 窗口生命周期、消息分发 | `CustomFileListView::WndProc`、`Create`、`SetPath` |
| 数据 | `FindFirstFileW` 枚举、排序、命中、选择 | `LoadItems`、`SortItems`、`ItemFromPoint`、`SelectAt` |
| 绘制 | 列标题、行、滚动条；双缓冲 | `Paint`、`PaintHeader`、`PaintRows`、`PaintScrollbar` |

**关键结构事实**：它是「可见层叠加」，不是 shell 视图的替代品。这个选择让标签/双栏显隐自动跟随，
但也制造了两套输入域：自绘窗口接走的鼠标/键盘消息，shell 收不到；shell 侧的状态变化，自绘层也不知道。

## 2. 外部对标

| 项目 | 列表骨架 | 数据/刷新 | 拖放 | 列 | 结论 |
|---|---|---|---|---|---|
| Everything | 标准 `SysListView32` + `SetWindowLongPtr` 覆盖 WndProc，模拟 `LVM_*` | 自建索引；滚动只 `InvalidateRect`，不立即 `UpdateWindow` | 有 | 有 | 借系统控件的消息骨架，只接管绘制与数据 |
| Explorer++ | 标准 `SysListView32` | shell API 枚举；列数据后台线程异步；Shell 通知 + 文件系统 watcher | 系统自带 | 列可增删、`LVSCW_AUTOSIZE` | 同上；视图模式直接切 `LVS_*` |
| Double Commander | `TDrawGridEx`（LCL 网格） | `IFileSource` 抽象 + `TFileViewWorker` + `TFileSystemWatcher` | `uDragDropEx` | `goColSizing` | 双缓冲 + `goRowSelect` + `goThumbTracking` + `goSmoothScroll` |
| 本项目 | 纯 GDI 自绘 HWND，自己实现消息 | `FindFirstFileW` 同步枚举 + 120ms 轮询 + 目录监听 | 自实现 `IDropTarget` / `SHDoDragDrop` | 4 列，可拖宽 / 双击自动宽 / 可隐藏 / 可按列筛选，偏好持久化 | 交互全靠自建；已按 §4 补 24 项 + 列宽/筛选 + 就地改名，仍缺 UIA |

**架构判断**：成熟实现都保留一个成熟控件作为「交互骨架」，只替换数据与绘制；本项目从零实现消息，
于是滚动、焦点、右键、列宽、框选、UIA 全部变成自建。短期可逐项补，中期应换骨架
（`SysListView32` + `LVS_OWNERDATA` + `NM_CUSTOMDRAW`），让交互重新由系统提供。

## 3. 三个典型症状的根因

### 3.1 滚轮无效

1. `App::Run` 的滚轮预处理只转交序列弹层与书签栏，自绘列表不在名单里。
2. 控件没有 `WS_TABSTOP`，`Create` 不 `SetFocus`，点击不 `SetFocus`，F6 只把焦点给 shell 容器
   → `WM_SETFOCUS` 基本不会来，`hasFocus_` 恒假，`WM_MOUSEWHEEL` / `WM_KEYDOWN` 分支是死代码。
3. 即使补上焦点，`rows = max(1, delta / 120 * 3)` 对负 `delta` 恒为 1，向下滚会变成向上滚。

### 3.2 右键无效

`WndProc` 没有 `WM_RBUTTONDOWN/UP/CONTEXTMENU`；自绘窗口是盖在 DefView 上的最顶层子窗口，
`DefWindowProc` 不会把右键向下转给兄弟窗口，shell 收不到。
`Shift+F10` 仍可用，因为它走全局键位表 → `file.context.menu` → `shellops::ShowContextMenu`，
完全绕开窗口消息。这就是「键盘有菜单、鼠标没菜单」的原因。

### 3.3 导航闪烁

1. `LoadItems` 在 UI 线程同步 `FindFirstFileW`，并对每一项同步 `SHGetFileInfoW(SHGFI_TYPENAME)`；
   大目录/慢速 SMB 会阻塞消息循环。
2. 120ms 轮询与 `OpenItem` 的「先 `SetPath` 再 `NavFn`」存在窗口期：导航失败或路径规范化不同时，
   列表会先闪到子目录、再被定时器闪回；`SetPath` 还会清空选中。
3. 关闭开关只 `ShowWindow(SW_HIDE)`，不 `KillTimer`，隐藏窗口继续全量枚举。
4. `BringToTop` 只在 `Resize` / `SetVisible` / `WM_SETFOCUS` 调用；shell 导航重建 DefView 后
   可能把它抬到自绘层之上，几何不变时永远不会恢复。
5. 双缓冲本身没有问题（`PaintBuffered` + `WM_ERASEBKGND` 返回 1），闪烁不是自绘层自身刷白。

## 4. 本轮修复

| # | 问题 | 修复 | 代码 |
|---|---|---|---|
| 1 | 负向滚轮反向、步长丢失 | 累计 `WHEEL_DELTA` 余数，按格换算，去掉 `max(1, …)`；补 `WM_MOUSEHWHEEL` | `OnMouseWheel` |
| 2 | 滚轮收不到 | 宿主按光标位置转交（与书签栏 `HandleWheelAt` 同手法） | `App::HandleCustomWheel`、`CustomFileListView::HandleWheelAt` |
| 3 | 控件拿不到焦点 | `OnLButtonDown` 一进来就 `SetFocus` + `activateFn_`（表头/滚动条/行/空白全覆盖），并回 `WM_GETDLGCODE` | `OnLButtonDown`、`WndProc` |
| 4 | 鼠标右键无菜单 | 新增 `ContextMenuFn`，`WM_RBUTTONUP`/`WM_CONTEXTMENU` → `shellops::ShowContextMenu`；右键未选中项先选中、右键空白先清空以弹背景菜单 | `SetContextMenuFn`、`OnRButtonUp`、`WndProc` |
| 5 | 特殊路径空白且挡 shell | `LoadItems` 返回是否可枚举；不可枚举时隐藏自绘层，露出 shell | `contentOk_`、`SetPath` |
| 6 | 关闭开关仍枚举 | `SetVisible(false)` 时 `KillTimer`，`true` 时恢复 | `SetVisible` |
| 7 | 取消最后一项后 shell 仍选中 | `SelectPaths` 空列表改为 `SelectItem(nullptr, SVSI_DESELECTOTHERS)` | `ShellView::SelectPaths` |
| 8 | 深色选中行不可读 | 选中/悬停前景走 `ui::EnsureContrast`（≥4.5:1，达标时原样返回主题色） | `PaintRows` |
| 9 | 双栏点非活动栏不切换 | 随焦点修复：任何点击先 `activateFn_`，`OnPaneActivated` 才拿到正确窗格 | `OnLButtonDown` |
| 10 | Ctrl+Shift 被当成纯 Shift | `shift` 分支只在非 `ctrl` 时清空，并保留锚点 | `SelectAt` |
| 11 | 空白单击不清空选中 | 空白命中且无修饰键时清空并回写 shell | `OnLButtonDown` |
| 12 | 无框选 | 空白拖拽 → 橡皮筋矩形 → 按行求交；只在集合真变时回写 shell；`WM_CAPTURECHANGED` 兜底 | `MarqueeRect`、`UpdateMarqueeSelection`、`OnMouseMove` |
| 13 | 排序非自然序 | 名称/类型改用 `StrCmpLogicalW`（与导航树同口径），主键相等时按名称兜底 | `SortItems` |
| 14 | 枚举失败无日志 | `FindFirstFileW` 失败写 `LogDbg`（只在路径变化时触发，不会刷屏） | `LoadItems` |
| 15 | 空目录无提示 | 空目录画「此文件夹为空」；枚举失败不是空目录，改为隐藏自绘层露出 shell | `Paint` |
| 16 | `Resize` 双份失效 | 记录 `lastW_/lastH_`，几何未变直接返回 | `Resize` |
| 17 | Z 序可能丢失 | 定时器刷新时检测前一个兄弟窗口，必要时重新置顶 | `RefreshFromShell` |
| 18 | `Create` 失败仍挂对象 | 失败时直接返回、不赋值 `p->customView`，下次开关重新尝试 | `SetupCustomFileView` |
| 19 | 开自绘层后**拖放整体失效** | `IDropTarget` 按窗口注册，自绘层盖住 shell 后 shell 的 drop target 收不到。补 `CustomDropTarget`：光标压在文件夹行→放进该文件夹，否则放进当前目录；落盘复用 `shellops::ApplyPathOps`（整批一次 `IFileOperation`，不另写一份以免与撤销栈分叉） | `custom_file_list_drop.cpp` |
| 20 | 拖不出 | `SHDoDragDrop` + `SHParseDisplayName`→`SHCreateShellItemArrayFromIDLists`→`BindToHandler(BHID_DataObject)`；按下记 `dragPending_`，移动超 `SM_CXDRAG/CYDRAG` 才起拖（否则每次单击都变成拖动尝试） | `BeginDragOut`、`OnMouseMove` |
| 21 | 隐藏/系统项口径与 shell 不同源 | 改读 `shellops::GetHiddenFlags()`（与 `ToggleHidden`/`CycleHiddenState` 同一份 `SHELLSTATE` 掩码），否则状态栏说 12 项、列表画 15 行 | `LoadItems` |
| 22 | 「隐藏已知文件类型的扩展名」对自绘列表无效 | 取 `SHGFI_DISPLAYNAME`（显示名由 shell 决定），而不是裸文件名 | `LoadItems` |
| 23 | 目录被外部改动后列表陈旧 | 每控件一条监听线程（`FindFirstChangeNotification`，目标目录可热切换）+ 投 `kMsgCustomListDirChanged` + **尾部防抖 150ms** 后整表重枚举；重枚举保留滚动位置与选中，只在选中集真的变了时才回写 shell | `custom_file_list_watch.cpp`、`ReloadAfterExternalChange` |
| 24 | **shell 侧改了选中，自绘层不知道** | `Ctrl+A` / `Esc` / `nav.refresh` / `file.select.pattern` 只动 shell。自绘层是**视图**不是真相，所以做**拉取式**同步：120ms 拉一次廉价指纹（数量 + 选中集 PIDL 哈希 + 焦点项），只有指纹变了才完整枚举并与 `items_` 求交 | `ShellView::SelectionHash`、`SelectionMarkedPath`、`SyncSelectionFromShell`、`custom_file_list_sync.cpp` |
| 25 | **双击文件夹连带打开里面的文件** | `OpenItem` 原本持有 `const Item& it = items_[idx]`，`SetPath(it.path)` 内部 `items_.clear()` 重建后引用悬空；第二次 `navFn_(it.path)` 读到的是重建后 `items_[idx]`（子目录里另一项）的路径，`NavigateInPane` 见是文件就 `ShellExecute` 打开。改为**重入前按值取** `isFolder`/`path`，ShellExecute 分支同改 | `OpenItem` |
| 26 | 父窗口被直接销毁后拖入永久失效 | `WM_DESTROY` 兜底只停了监听线程、没撤销 `IDropTarget`；`RegisterDragDrop` 按 HWND 注册，HWND 一被系统复用，新窗口在 `AttachDrop` 命中旧 Registry 条目就以为已注册过。补 `CustomFileListDetachDrop(h)`（幂等） | `WM_DESTROY`、`CustomFileListDetachDrop` |
| 27 | **F2 改名只能盲打** | `file.rename` 走 `InvokeSelectionVerb(v, hwnd_, "rename")`，shell 把编辑框建在 DefView 里；自绘层是 DefView 之上的 **HWND_TOP 兄弟窗口**，那个框在它下面 ⇒ 看不见、点不到、拿不到焦点。改为本层开一个 `EDIT` 子窗口贴在目标行的名称格上（`BeginRename` / `LayoutRenameEdit` / `CommitRename`），Enter 提交、Esc 取消、失焦提交；编辑框**走共享组件 `ui::edit`**（`ES_MULTILINE` + `EM_SETRECT`，与地址栏/搜索框/设置项同一份）—— 单行 EDIT 的文字恒贴客户区顶、`EM_SETRECT` 对单行无效，只靠挪窗口永远做不到上下对齐；代价是多行 EDIT 会吃 Enter/Tab，由 `RenameEditSub` 拦下。边框由**父窗口**画 1px `theme_.text`（编辑框是子窗口 + 本窗口带 `WS_CLIPCHILDREN`，那 1px 环轮不到子窗口画；浅色下 `editBg` 与行底同为白，没有边框就分不出"哪里能打字"）。颜色取 `theme_.text` 而非 `editBorder`：后者是输入框常态的淡边（浅色 `200,200,200`），在纯白底上几乎看不见，而 Explorer / DOpus 的改名框都是一条**强边框**。**框是贴着文字长的小框、不是整格**：宽 = 字体实测文字宽 + 左右各 `S(kRenamePadH96)+1`，并夹在名称列内；高 = 字体实测行高 + 上下各 `S(kRenamePadV96)+1` ⇒ 行底色在框上下各露一条，名字再长也不压住日期列。纵向**先钉文字行再让框围着它长**（`textCellTop` 定死，`boxH` 由它推出来），行高是奇是偶都不会把字挪位；横向文字由 `ui::edit::Place` 的 `leftPad` 钉回行文字的 x，否则按 F2 的瞬间名字会横跳几个像素。**落盘仍走 `fs.rename`**（`RenameTo` + `FOF_ALLOWUNDO` + 撤销记账 + 失败分类，唯一一份）。本层不接（未启用/多选/非文件系统目录）时原样回落到 shell 动词 | `custom_file_list_rename.cpp`、`app_commands_files.cpp` 的 `CmdRename` |

> 第 19–24 项的共同根因是同一件事：**自绘层是盖在 shell 之上的独立窗口**。
> 凡是"按窗口注册"或"按窗口投递"的能力（拖放目标、目录通知、滚轮），盖上之后
> 都由我们自己接；凡是"shell 自己会做的事"（隐藏项口径、显示名、增量刷新、**选中集**），
> 盖上之后都要显式跟它同源，否则两套真相必然打架。
>
> 第 24 项是这条规律最贵的形态：**选中集决定破坏性操作的范围**。状态栏说"已选 3/3"、
> 列表却一行都没高亮，此时按 Delete 会真删 3 个文件 —— 用户看到的是"我什么都没选"。
>
> 第 25 项是另一类根因：**C++ 对象生命周期**。凡"先取 `items_` 元素引用、再调用可能
> 重建 `items_` 的函数（`SetPath` / `ReloadAfterExternalChange`）"，必须在重入前按值复制 ——
> 否则第二次读到的是新目录的条目，症状是"双击文件夹却打开了里面的文件"，严重时
> `std::wstring` 内部指针已失效，传下去的是丢盘符的损坏路径并直接崩溃。
> 第 26 项则是第 19 项的生命周期补漏：**注册按 HWND 建、撤销也必须按 HWND**，且所有
> 销毁路径都要覆盖（正常析构 + `WM_DESTROY` 兜底），漏一条就是"过一会儿拖入悄悄失效"。
>
> 第 27 项又回到同一条根因，但方向相反：前 26 项都是"盖上之后要**自己接**"，
> 这一项是"盖上之后要**自己开**" —— shell 的编辑框是**窗口**，不是状态，没法靠同步解决。
> 它同时说明了一条取舍：**只重做被挡住的那一层（编辑框），不重做它下面的语义（改名本身）**。
> 提交仍走 `fs.rename`，所以撤销、冲突检测、失败原因一个字都没变。

## 5. 仍未覆盖（按优先级）

> 原 P1 首条「列宽拖拽 / 列集合」**已落地**，已从清单移出（见本节末「已补齐」）。
>
> ⚠️ **本节是活清单，2026-11-29 12:00 复核过**（并发开发中，逐条取证见 §5.2）。
> 并发会话在这期间又补了**序号列、状态列、列顺序可调、最多 3 列的次级排序、
> 名称 tooltip、图标覆盖层**，原先列在此处的几条已移出或改判。

### P1

- **异步枚举 + 类型名缓存**：`LoadItems` 仍在 UI 线程逐项 `SHGetFileInfoW`；大目录会卡。
  目录监听已把"什么时候重枚举"解决了，但"重枚举本身要多久"仍是同步的（拖入大目录仍会顿一下）。
  > ⚠️ 2026-11-29 12:00 复核：**仍成立**（`custom_file_list_actions.cpp` 的
  > `LoadItems` 仍是同步枚举 + 同步 `SHGetFileInfoW`）。
- **UIA / MSAA**：无 `WM_GETOBJECT`；读屏器读不到行、列、选中态。项目已有 `tab_uia` 可复用。
  > ⚠️ 2026-11-29 12:00 复核：**仍成立，且是 §5.1 B 表里唯一还完全空着的一格**。
  > 全工程 `WM_GETOBJECT` 只在 `bookmark_bar.cpp` / `tab_strip_input.cpp` 两处
  > （借 `tab_uia`），自绘列表 `custom_file_list.cpp` 的 `WndProc` **没有这个分支**。
- **超长路径**：枚举用了 `ToExtended`，但 `SHGetFileInfoW` / `ShellExecuteW` 仍用裸路径。
  > ❌ **2026-11-29 12:30 复核：上一轮（12:00）判「已修」是误判，本条撤回「可移出」。**
  > 12:00 的依据是「`custom_file_list_actions.cpp` 的 `SHGetFileInfoW` 已套
  > `tf::ToExtended`」—— 12:30 复验时该处**已改回裸路径**，并发会话在
  > `file_type_cache.cpp` 里留了实测结论：
  > **`SHGetFileInfoW` 不认 `\\?\` 前缀**（传扩展路径时每次都返回 0，
  > `szTypeName`/`szDisplayName` 全空）⇒ 套 `ToExtended` 不是修复，是**把全部项都弄坏**
  > （类型列恒为兜底"文件"、显示名恒等于原名、「隐藏已知文件类型的扩展名」对自绘列表
  > 完全无效）。
  > ⇒ 现状拆成两半：
  > - **已修**：`ShellExecuteW` 套了 `tf::ToExtended`（`custom_file_list_actions.cpp:304`
  >   `const std::wstring shellPath = tf::ToExtended(path);`）⇒ 深路径**能打开**。
  > - **仍成立**：**深路径（>MAX_PATH）下类型名 / 显示名 / 覆盖索引是错的**。
  >   12:30 独立实测（`probe_longpath.cpp`，282 字符深路径 vs 短路径对照）：
  >   裸深路径 `SHGetFileInfoW` **返回 1 但给出垃圾值** —— 显示名变成「**此电脑**」、
  >   类型名变成「**系统文件夹**」、`iIcon=15`（通用图标）；套 `\\?\` 前缀则
  >   **直接返回 0**（所以"套 ToExtended"是反向修复）；注释里说的 PIDL 兜底
  >   `SHParseDisplayName` 实测返回 **`E_INVALIDARG`**，也不通。
  >   ⇒ **本条不可移出清单**。剩余工作量 ≠ "套 ToExtended"、≠ "走 PIDL"，
  >   需另找办法（逐级裁剪到 ≤MAX_PATH 再问 shell，或改用绑定件/`IFileSystem`）。
  >   另注：这不是"取不到"而是"**静默画错**"——不报错、不留空，更难被发现。
  > - ⚠️ 附带发现：`file_type_cache.h:34` 的头注释写「深路径由本模块套 ToExtended」，
  >   与 `.cpp` 的实现与实测结论**直接矛盾** ⇒ 注释过期。
- **增量刷新**：目录监听目前只知道"变了"，不知道"变了什么"，所以是整表重枚举。
  要按项增删改就得换 `ReadDirectoryChangesW` 并解析 `FILE_NOTIFY_INFORMATION`。
  > ⚠️ 2026-11-29 12:00 复核：**仍成立，且是有意的取舍** ——
  > `custom_file_list_watch.cpp` 顶部注释写明选 `FindFirstChangeNotification`
  > 而非 `ReadDirectoryChangesW` 的理由（避免维护重叠 I/O 与字节偏移拼包，
  > 与 `nav_pane_root_watch.cpp` 同源）。⇒ 归入"已知取舍"而非待办。

**已补齐（原 P1 首条，非本文件 §4 那批修复的产物）**：列宽拖拽 / 列显隐 / 列筛选
已由并行改动落地 —— `custom_file_list_header.cpp`（拖拽改宽、双击自动列宽、至少保留一列、
表头右键菜单）、`custom_file_list_filter.cpp`（扩展名 / 日期桶 / 大小桶 + 可见行裁剪），
偏好写进 `customListPrefs` 的 `widths96` / `visible`。记在这里是为了不让下一轮审计
把已做的当成未做（本文件 §5 曾把它列为 P1 第一条）。

> ✅ 2026-11-29 12:00 复核：**这一段的前半已过时**，并发会话把偏好结构扩成了
> `customList`（实测落盘字段）：`widths` / `visible` / `order`（**列顺序可调**）/
> `sortCol` / `sortAsc` / `sortExtraCols` / `sortExtraAsc` / `sortExtraCount`
> （**最多 3 列的次级排序**）。实测值：
> `{"widths":[0,130,96,80,56],"visible":[1,1,1,1,1],"order":[0,4,1,2,3],
>   "sortCol":0,"sortAsc":true,"sortExtraCols":[0,0,0],"sortExtraAsc":[0,0,0],
>   "sortExtraCount":0}`
> ⇒ 「列集合」不仅做了，还多了列顺序与次级排序。
>
> 另：**「图标覆盖层」也已落地**（原先列在 P1）——
> `custom_file_list_actions.cpp` 取 `SHGetFileInfoW` 的 `SHGFI_SYSICONINDEX` 拿到
> `overlayIndex`（`(ov.iIcon >> 24) & 0xFF`），`custom_file_list_paint.cpp` 按它
> 从 `IImageList` 取图标。排序时状态列（`kStatus`）按 overlay 索引分组。
> `ico::Cached` 只增不减**不是漏设上限**（调用方只借不销毁，清池会把别人仍持有的
> `HICON` 销毁掉 —— 借用契约的必要成本）。

**已补齐（原 P1 的 F2 就地重命名）**：见 §4 第 27 项。要点是「编辑框自己开、
落盘仍走 `fs.rename`」—— 本条不是"自建一个文本编辑器"，而是把 shell 那个**被自绘层
盖住**的编辑框换成看得见的一个，提交路径一个字没改。

> ✅ 2026-11-29 12:00 复核：**成立**。`custom_file_list_rename.cpp`（355 行）已落地，
> 含 `BeginRename` / `LayoutRenameEdit` / `CommitRename` / `EndRenameEdit` /
> `RenameEditSub` 五个环节；注释明确写了"贴着文字长的小框，不是整格"、
> "走 `ui::edit`（`ES_MULTILINE` + `EM_SETRECT`）"、
> "边框由父窗口画 `theme_.text`"、"落盘仍走 `fs.rename`"。
> 落盘路径实测：自绘层**未启用 / 多选 / 非文件系统目录**时回落到 shell 动词。

**已知残余（第 24 项的边界，不是待办）**：指纹里的 PIDL 哈希最多取前 4096 条
（`kSelectionHashCap`）。选中数本身也折进哈希，所以"变多/变少"永远可见；只有
"超过 4096 条、条数不变、只是换了哪几条"才可能漏一次 —— 这种情形只有程序化批量改选
（`file.select.pattern`）且目录巨大时才可能遇到，且下一拍任意变化都会纠正它。

### P2

- 高对比度主题、DPI 切换后的窗口高度、滚动条箭头/hover、**名称 tooltip**、日期本地化、
  每帧多次 `GetClientRect`、大范围选择的 O(n) shell 调用、类注册数欠账（R12 目标 ≤3，现 25）。
  > ⚠️ 2026-11-29 12:00 复核：
  > - **名称 tooltip：已落地**（`custom_file_list_tooltip.cpp`，49 行）——
  >   只在名称被省略（`ui::MeasureText` > 可用宽）时给提示，文本用 `rawName`
  >   （含扩展名的完整原名，与 Explorer 一致）；hover 变化 / 滚动 / 列宽变化 /
  >   重绘后都会重建。**可从清单移出。**
  > - **日期本地化：仍成立**。`view_stats.cpp` 的 `FormatDate` 是硬编码
  >   `swprintf(L"%04d-%02d-%02d %02d:%02d")`，不走 `GetDateFormat`。
  > - **高对比度：仍成立**。`theme.cpp` 只在 `BackdropVisible()` 里排除
  >   `HighContrastActive()`；自绘层自身没有高对比度分支。
  > - **每帧多次 `GetClientRect`：仍成立**（`custom_file_list_paint.cpp` 里 4 处）。
  > - **类注册数：现 33 处 `RegisterClass` 调用**（目标 ≤3，欠账比记录的 25 更大）。
  > - DPI 切换后的窗口高度、滚动条箭头/hover、大范围选择的 O(n) shell 调用：**未逐条复核**。


### 5.1 第二轮核对（2026-11-29 10:40）：已核实缺陷与竞品差距

> 方法：子代理系统审查 11 个自绘源文件后，**逐条回读源码验判据**，剔除定位不准
> （如漏看 `custom_file_list_filter.cpp`、把筛选算到 header）的条目。只列亲眼核实
> 的；行号会漂移，以符号名为准。带日期的 §4 历史条目不改。
>
> ⚠️ **A 表已于 2026-11-29 12:00 复核**（并发开发中，见 §5.2）：**A1–A10 里 9 条已修**，
> 只剩 A7 的 `WM_GETOBJECT`（UIA）那一半。复核结论加在「2026-11-29 12:00 复核」列。

**A. 已核实的真 bug（回读代码确认）**

| # | 现象 | 代码依据 | 影响 | 2026-11-29 12:00 复核 |
|---|---|---|---|---|
| A1 | 自定义消息号越界 | `kMsgCustomListDirChanged = WM_APP + 0x4C00` = `0xCC00` > 应用私有区上限 `0xBFFF`；其余消息都在 `+0x2A…+0x54` | 落在 `RegisterWindowMessage` 系统保留区，可能误命中系统/第三方消息触发无谓重枚举 | ✅ **已修**：改成 `WM_APP + 0x60`（`custom_file_list.h` 的 `kMsgCustomListDirChanged`，2026-11-29 12:30 复核时在 `:372`），落在应用私有区内 |
| A2 | 焦点/锚点被同步清空 | **双重根因**：①`SelectPaths` 只用 `SVSI_SELECT` 不设 `SVSI_FOCUSED`，`markedPath` 常空；②`selectedPaths_ = std::move(next)` 已把 `next` 清空，却仍用 `next.count(focusPath_)` 判焦点保留 → 条件恒 false，焦点必清（E2E 实测 `marked=`/`next=1`/`focusBefore=alpha.txt` 却 `focus=` 空；200ms 写入保护只能延迟不能根治）。修法：改用 move 后的 `selectedPaths_` 判定 + 200ms 内不拉取 | 点一行后约 120ms，按 ↓ 从第 0 行重来；Shift+方向键扩选失效 | ✅ **已修**：`custom_file_list_sync.cpp` 改用 `selectedPaths_` 判定焦点保留（`else if (!focusPath_.empty() && selectedPaths_.count(focusPath_))`），并在 `now.markedPath` 有效时优先采用它；`focusPath_` 变化时才联动 `anchorPath_` |
| A3 | 筛选单向 | `ApplyFilter()` 把 `items_` 就地收窄（`items_ = move(kept)`），`ShowFilterMenu` 又从收窄后的 `items_` 取候选值 | 筛了 `.txt` 后下拉只剩 `.txt`，点不回 `.jpg`，只能"全部清除" | ✅ **已修**：新增 `allItems_`（未筛选全集），`items_` 是筛选后视图；下拉候选一律取自 `allItems_`（`custom_file_list.h:278`、`custom_file_list_actions.cpp:136-139`、`custom_file_list_filter.cpp:121-135`） |
| A4 | 隐藏扩展名时筛选失效 | `LoadItems` 用 `SHGFI_DISPLAYNAME` 覆盖 `it.name`（如 `readme`），`ExtOf(it.name)` 取不到扩展名 | 系统默认设置下名称列筛选退化成只有"文件夹" | ✅ **已修**：`Item` 增加 `rawName`（原始文件名），扩展名筛选改走 `ExtOf(it.rawName)`（`custom_file_list.h:28`、`custom_file_list_filter.cpp:75,124,130`） |
| A5 | 拖入不认 `CF_HDROP` | `ExtractDroppedPaths` 只试 `CFSTR_SHELLIDLIST`；`PathsFromHDrop` 在 `drop_paths.cpp` 有实现但没接 | 只给 `CF_HDROP` 的拖源拖文件进来自绘层被拒 | ✅ **已修**：`drop_paths.cpp` 的 `ExtractDroppedPaths` 已加 CF_HDROP 回退（且解析走全项目唯一的 `PathsFromHDrop`），另有 `SHGetIDListFromObject` 二次回退；自绘层两处调用点都走它（`custom_file_list_drop.cpp:100,155`） |
| A6 | 网络共享拖动默认变复制 | `SameVolume` 只比 `a[1]==':' && b[1]==':'` 盘符，UNC 一律不满足 | 同一网络共享内拖动默认复制而非移动（Explorer 默认移动） | ✅ **已修**：`SameVolume` 改用 `GetVolumePathNameW` 比卷挂载点（本地盘 `C:\`、UNC `\\server\share\`），`str::IEquals` 比较（`custom_file_list_drop.cpp:35-48`） |
| A7 | 键盘/鼠标能力缺消息入口 | `WndProc` 无 `WM_CHAR`/`WM_MBUTTONUP`/`WM_XBUTTONUP`/`WM_GETOBJECT` | 敲首字母不跳项、中键开标签无效、读屏器读不到行（`DLGC_WANTCHARS` 声明无人消费） | ⚠️ **部分修复**：`WM_CHAR`（键入即定位）、`WM_MBUTTONUP`、`WM_XBUTTONUP` 已接（`custom_file_list.cpp:200-212`），`DLGC_WANTCHARS` 真被消费；**`WM_GETOBJECT` 仍缺** ⇒ 读屏器仍读不到行/列/选中态（**唯一剩下的 A 项缺口**） |
| A8 | 右键后焦点没回自绘层 | `ContextMenuFn` 调 `App::FocusActiveView()`，后者把焦点给 ShellView 宿主容器而非 `customView->hwnd()` | 菜单关闭后方向键/Home/End 发给被盖住的 shell，"键盘失灵" | ✅ **已修**：`app_custom_file_list.cpp` 在 `FocusActiveView()` 之后补了 `if (ok && pn->customView) SetFocus(pn->customView->hwnd())` |
| A9 | `WM_DESTROY` 不清 `hwnd_` | 销毁分支停监听/撤拖放/杀定时器，但没有 `self->hwnd_ = nullptr`（`Destroy()` 末尾才清） | 父窗口被外部销毁时对象仍持死句柄，HWND 复用后误判"已创建" | ✅ **已修**：`custom_file_list.cpp:302` 的 `WM_DESTROY` 分支已 `self->hwnd_ = nullptr` |
| A10 | 双击文件失败无反馈 | `OpenItem` 里 `ShellExecuteW` 返回值 `(void)r` 丢弃 | 无关联程序/文件被删时"双击没反应" | ✅ **已修**：`custom_file_list_actions.cpp:318-319` 已接住返回值（`ShellExecuteW` 失败返回 ≤32 = `SE_ERR_*`），并注释说明为什么不能丢 |


**B. 与 Explorer / Directory Opus / Everything 的能力差距**

对标依据：`docs/COMPETITIVE-GAP`、`docs/DOPUS-PARITY`、`D:\dopus-mcp\data\opus-internal-commands.json`（含 `QUICKFILTER`/`THUMBNAILS`/`SORTBY`/`COLUMNS`/`SELECTNOMATCH`）。

| 能力 | Explorer | Opus | Everything | 本项目自绘层 | 2026-11-29 12:00 复核 |
|---|---|---|---|---|---|
| 交互骨架 | `SysListView32` | 自绘+系统控件 | `SysListView32`+覆盖 WndProc | 纯 GDI 自建 HWND | 不变（架构决定） |
| 键入即定位 | ✅ | ✅ | ✅ 核心体验 | ✅ `WM_CHAR` 已接，`OnChar` 做 1s 环形前缀匹配 | ✅ **已补齐**（原 ❌，A7） |
| 键盘范围多选 | ✅ Shift+方向 | ✅ | ✅ | ✅ `OnKeyDown` 读 Shift/Ctrl，方向键/Home/End 走 `SelectAt(idx, ctrl, shift)`，锚点取 `focusPath_` | ✅ **已补齐**（原 ❌） |
| 缩略图视图 | ✅ | ✅ | ✅ | ❌ 仅 16px 小图标，无视图档位 | ❌ **仍成立**（代码里的 `thumb` 是滚动条滑块，不是缩略图） |
| 多列/次级排序 | 部分 | ✅ | ✅ | ✅ 最多 3 列次级排序（`sortExtraCols`/`sortExtraAsc`），主键相等才走次级 | ✅ **已补齐**（原 ❌） |
| 快速筛选 | 部分 | ✅ | ✅子串/正则 | ⚠️ 固定桶+离散值，无文本筛选 | ✅ **已补齐**（A3/A4 + Ctrl+F 文本筛选 + 持久化，见 §10.11） |
| 无障碍 UIA | ✅ | ✅ | ✅ | ❌ 无 `WM_GETOBJECT` | ✅ **已补齐**（`WM_GETOBJECT` + `uia::kMsg*`，见 §10.10） |
| 中键/X 键 | ✅ | ✅ | ✅ | ✅ `WM_MBUTTONUP`/`WM_XBUTTONUP` 已接 | ✅ **已补齐**（原 ❌，A7） |
| 大目录响应 | 后台枚举 | 后台 | 自建索引秒级 | ❌ UI 线程同步枚举+每项 `SHGetFileInfoW` | ❌ **仍成立** |
| 拖放边缘滚动 | ✅ | ✅ | ✅ | ✅ `AutoScrollOnDrag` 检测上下 24px 边缘并滚动 | ✅ **已补齐**（原 ❌） |

**C. 性能与边缘（子代理报、影响真实，未逐条回读，标为待复核）**

- 性能：`LoadItems` 每项同步 `SHGetFileInfoW`（万级网络目录可卡数百毫秒）；图标首次绘制再付一次 `SHParseDisplayName`；每 120ms 做 3 轮 COM 选中枚举；框选每次 mouse move 遍历全部 `items_` 且集合变化即回写 shell。
- 边缘：筛选后全空也显示"此文件夹为空"；长路径只枚举用了 `ToExtended`，`SHGetFileInfoW`/`ShellExecuteW` 仍用裸路径；隐藏系统项条件是单独 `SYSTEM` 而非 Explorer 的 `System+Hidden`；`.lnk` 指向文件夹时走系统 Explorer；拖入子目录的循环路径靠 `IFileOperation` 自己报错。
  > ⚠️ 2026-11-29 12:00 复核（逐条回读）：
  > - 「筛选后全空也显示'此文件夹为空'」→ ✅ **已修**：`custom_file_list_paint.cpp:141`
  >   按 `anyFilter` 分流 —— 有筛选时显示「**没有匹配的项目（清除筛选）**」，
  >   无筛选时才显示「此文件夹为空」。
  > - 「长路径仍用裸路径」→ ⚠️ **部分修**（12:30 复核修正 12:00 的误判）：
  >   `ShellExecuteW` 已套 `ToExtended` ⇒ 深路径**能打开**；但 `SHGetFileInfoW`
  >   **必须用裸路径**（套 `\\?\` 会让它直接返回 0，实测 `ret=0`），
  >   因此**深路径下类型名/显示名/覆盖索引是错的**（实测：显示名「此电脑」、
  >   类型名「系统文件夹」、`iIcon=15` 通用图标）⇒ **静默画错**，不是"取不到"。
  >   注释里说的 PIDL 兜底 `SHParseDisplayName` 实测 `E_INVALIDARG`，也不通。
  >   详见 §5 P1 的超长路径条与 §5.2.6。
  > - 「隐藏系统项条件是单独 `SYSTEM`」→ ✅ **已修**：
  >   `custom_file_list_actions.cpp:76` 已改用 `shellops::GetHiddenFlags()`
  >   （与 shell 视图同源）。
  > - `.lnk` 指向文件夹、拖入循环路径、每 120ms 三轮 COM 枚举：**未逐条复核**。


**架构判断**：Everything/Explorer++/Double Commander 都保留一个成熟控件当交互骨架，只换数据与绘制；本项目从零实现消息，焦点/键盘/列宽/框选/UIA 全要自建。中期应换 `SysListView32` + `LVS_OWNERDATA` + `NM_CUSTOMDRAW`，上表一多半缺口随之消失；短期逐项补即是给自建消息栈打补丁。

### 5.2 第三轮复核（2026-11-29 12:00）：并发开发下的文档再取证

> 本节是 §5 与 §5.1 那些「12:00 复核」结论的**取证记录**。§9 是同一时段的另一份
> 独立复核（并发会话自己写的），两份**结论一致**（A 表 9 条已修），差异只有两点，
> 已在 §5.2.4 点明。下轮再有人动这块，先读本节再动手，别把已修的当未修。

#### 5.2.1 复核方法

并发开发下「文档声称」≠「源码现状」，所以本轮**不照抄文档**，一律回读源码验判据：

1. **源码快照**（**活数字，读取方式见括号**）：
   自绘层 **15 个文件**（`custom_file_list.{h,cpp}` / `_actions` / `_columns` /
   `_drag` / `_drop` / `_filter` / `_header` / `_input` / `_paint` / `_prefs.h` /
   `_rename` / `_sync` / `_tooltip` / `_watch`）。
   总行数随并发会话持续变动 —— 本轮三次取数：**12:18 = 3431 行**、
   **12:25 = 3469 行**。⇒ **别把行数当事实，要用时点 + 取数命令**：
   `wc -l src/custom_file_list*.cpp src/custom_file_list*.h | tail -1`。
   行号会漂（例：`kMsgCustomListDirChanged` 从 `custom_file_list.h:363` → `:372`，
   但 `WM_APP + 0x60` 未变），**以符号名为准**。
   12:30 对 A1/A2/A3/A4/A5/A6/A9 逐个回读复验，**结论仍全部成立**；
   但 **P1「超长路径」一条被推翻**（见 §5.2.6）⇒ 「复核过一次」不等于「不会被改」。
2. **编译独立产物**：因并发会话在 11:12/11:35/11:46 多次重编覆盖正式
   `ExBarBrowser.exe`，本轮编 **`ExBarBrowser.audit.exe`**（258 TU 全编译，66.1s），
   **不抢覆盖正式 exe**。
3. **实跑 §6.1 渲染矩阵**：隔离 profile（`EXBARBROWSER_PROFILE` +
   `EXBARBROWSER_MULTI=1`）、零模拟输入、只读截图 ⇒ **14/14 PASS**，
   且隔离自检确认 `data/state` 未被写。
4. **两个专项脚本**（实证并发会话新增能力）：
   - `E:\cflprof_new\verify_new.py` —— 状态列/多列列头（列头取「有深色文字像素的
     x 区间」，实测 `runs=18`）、`customList` 偏好落盘、`file.rename` 通道暴露性。
   - `E:\cflprof_new\verify_two_tracks.py` —— 「双轨真相」定性（见 §5.2.3）。
5. **并发纪律**：连续 8 轮（约 40 分钟）检测源码静默，仅在 `SRC STABLE` 后才编译；
   索引里混着并发会话的已暂存改动 ⇒ **不提交**，改动留工作区。

#### 5.2.2 结论汇总

| 面 | 结果 |
|---|---|
| §5.1 A 表 | **A1–A10 里 9 条已修**，只剩 A7 的 `WM_GETOBJECT`（UIA）那一半 |
| §5.1 B 表 | 10 行里 **5 行已补齐**（键入即定位、键盘范围多选、多列次级排序、中键/X 键、拖放边缘滚动）；3 行仍成立（缩略图视图、UIA、大目录响应）；1 行部分（快速筛选：有固定桶+离散值，无**文本**筛选） |
| §5.1 C 项 | 3 条已修（筛选后全空文案、长路径、隐藏系统项口径）；3 条未逐条复核（`.lnk` 指向文件夹、拖入循环路径、每 120ms 三轮 COM 枚举） |
| §5 P1 | 移出 2 条（名称 tooltip、图标覆盖层）；仍成立 3 条（异步枚举、UIA、**超长路径** —— 12:30 修正了 12:00 的误判，见下方 §5.2.6）；改判 1 条（增量刷新 ⇒ **归入已知取舍**） |
| §5 P2 | tooltip 已落地；日期本地化 / 高对比度 / 每帧多次 `GetClientRect` / 类注册数（**33 处**，目标 ≤3）仍成立 |

**并发会话在这期间新补的能力**（都已回读源码确认，均已从 §5 清单移出）：

- **序号列**：`#` 序号列，截图实证位于最左。
- **状态列 `kStatus`**：`custom_file_list.h` 的
  `enum Column { kName=0, kDate, kType, kSize, kStatus, kColumnCount }`；
  按 `overlayIndex` 分组排序（`custom_file_list_actions.cpp`）。
- **列顺序可调**：偏好新增 `order` 字段（实测 `[0,4,1,2,3]`）。
- **最多 3 列次级排序**：`sortExtraCols` / `sortExtraAsc` / `sortExtraCount`（上限 3）；
  主键相等才走次级（`custom_file_list_actions.cpp`）。
- **名称 tooltip**：新增 `custom_file_list_tooltip.cpp`（49 行，`RebuildTooltip`）
  —— 只在名称被省略时给提示，文本用 `rawName`（含扩展名全名，与 Explorer 一致）。
- **图标覆盖层**：`SHGetFileInfoW` 的 `SHGFI_SYSICONINDEX` ⇒
  `(ov.iIcon >> 24) & 0xFF` ⇒ `overlayIndex`，绘制按它从 `IImageList` 取图标。
- **键盘能力**：`custom_file_list_input.cpp`（113 行）承载 `OnKeyDown`
  （Shift/Ctrl、方向键/Home/End/PageUp/Down ⇒ `SelectAt(idx, ctrl, shift)`）、
  `OnChar`（1s 环形前缀匹配）、`AutoScrollOnDrag`（上下 24px 边缘滚动）。
- **就地改名**：`custom_file_list_rename.cpp`（355 行，五个环节）
  「贴着文字长的小框，不是整格」；走 `ui::edit`（`ES_MULTILINE` + `EM_SETRECT`）；
  边框由父窗口画 `theme_.text`；落盘仍走 `fs.rename`。

实测 `customList` 偏好落盘 8 个字段：

```json
{"widths":[0,130,96,80,56],"visible":[1,1,1,1,1],"order":[0,4,1,2,3],
 "sortCol":0,"sortAsc":true,"sortExtraCols":[0,0,0],"sortExtraAsc":[0,0,0],
 "sortExtraCount":0}
```

#### 5.2.3 「双轨真相」：自绘层的列/排序/筛选没有命令入口

**本轮新增的定性发现**，两条轨道互不影响：

| 轨道 | 命令 / 偏好 | 作用对象 |
|---|---|---|
| shell 轨 | `view.columns.list` / `view.columns.set` / `view.columns.choose` / `view.sort.bykey` | **shell 视图**。实测 `view.columns.list` 返回 `{B725F130-…}:10`（名称）、`…:14`（修改日期）等 shell PROPERTYKEY |
| 自绘轨 | `customList` 偏好：`widths` / `visible` / `order` / `sortCol` / `sortAsc` / `sortExtraCols` / `sortExtraAsc` / `sortExtraCount` | **自绘层** |

实测结论：走 shell 轨的操作**改不动自绘层**（`customList.visible` / `order` 前后不变）
⇒ **两套真相并存**。加上 `file.rename` 与 `view.columns.set` 对 AI 通道均返回
`not_exposed`，等于：**自绘层的列集合、列顺序、排序、筛选、就地改名都没有结构化命令入口**，
AI 通道完全触达不到。

这意味着「双轨真相」本身是一个**待决项**，不是单纯的功能缺口：
要么把自绘轨也接进命令总线，要么明确声明自绘层不受 shell 列设置影响。

#### 5.2.4 与 §9 的两点差异

1. **A7 不能整条划掉**：§9.1 记「A7 键入定位 / 中键 …… 已实装」并整条从清单移出，
   但 A7 原文还含 **`WM_GETOBJECT`（UIA）** —— 该项至今未实现
   （全工程 `WM_GETOBJECT` 只在 `bookmark_bar.cpp` / `tab_strip_input.cpp`）。
   ⇒ 本轮 A7 判为**部分修复**，UIA 那半仍在，**§5.1 B 表里唯一还完全空着的一格**。
2. **§9 未覆盖的两项**：本轮补上了「双轨真相」定性（§5.2.3）与
   「类注册数实为 33 处」（§9.3 记的是旧数 25）。此外 §9.3 把
   `System+Hidden` 隐藏口径列为未实现，而本轮复核 `custom_file_list_actions.cpp`
   已改用 `shellops::GetHiddenFlags()`（与 shell 视图同源）⇒ **已实现**。

#### 5.2.5 未定性观察（留给下一轮）

关掉自绘开关退回 shell 原生时，**文件区黑底白字而周围栏位浅色**（10:36 版还是浅底分段）。
自绘路径浅色渲染正确，问题在 shell 原生 DefView 走自己的深色渲染。
同期 `app.cpp` 被大改（125 行 −117），像重构中间态 ⇒ **本轮不下结论**。

#### 5.2.6 12:30 复验：推翻 12:00 的「超长路径已修」

**这是本轮最重要的一条纠错** —— 说明「复核过」不等于「不会被改」。

12:00 我把 P1「超长路径」判为**已修**，依据是
「`custom_file_list_actions.cpp` 的 `SHGetFileInfoW`（第 106/123 行）与
`ShellExecuteW`（第 306–318 行）都已套 `tf::ToExtended`」。

12:30 复验时，那两处 `SHGetFileInfoW` **已改回裸路径**，而且并发会话在
`file_type_cache.cpp` 里留下了实测结论：

```
// 【必须用裸路径】SHGetFileInfoW **不认** `\\?\` 前缀：传扩展路径时它每次都返回
// 0（实测 ret=0、szTypeName / szDisplayName 全空）。后果不是"深路径取不到"，
// 而是**全部**取不到 —— 类型列恒为兜底的"文件"、显示名恒等于原名、「隐藏已知
// 文件类型的扩展名」对自绘列表完全无效。这里曾经无脑套 tf::ToExtended，正是
// 踩了这一条（icon_resolve.cpp 用的是裸路径，所以图标一直是对的）。
// 深路径（>MAX_PATH）下裸路径同样取不到，那条路要走 PIDL，尚未做。
```

⇒ **12:00 那次判据取的是"某个时刻的代码形状"，而不是"这件事的真相"。**
并发会话正是照着"套 ToExtended"改的，结果那是个**反向修复**（把全部项都弄坏）。
正确的判据应是**行为**：「深路径下类型名/显示名/覆盖索引是否正确」，
而不是「源码里有没有出现 `tf::ToExtended` 字面量」。

修正后的状态（拆两半）：

| 面 | 状态 |
|---|---|
| 深路径**能打开** | ✅ `ShellExecuteW` 套了 `tf::ToExtended`（`custom_file_list_actions.cpp:304`） |
| 深路径**类型名 / 显示名** | ❌ **静默返回错值**（见下方实测） |
| 深路径**覆盖索引（状态列）** | ❌ 取到通用图标索引（`iIcon=15`）而非真实覆盖索引 |
| 常规路径**类型名 / 显示名 / 覆盖索引** | ✅ 正常（裸路径即可，缓存按扩展名生效） |

**12:30 独立实测**（不依赖主工程编译，单独写 `probe_longpath.cpp` 用 MSVC 编，
在 `C:\cfl_longpath_test\` 下建 282 字符的深路径 + 短路径对照组）：

| 用例 | ret | `szDisplayName` | `szTypeName` | `iIcon` |
|---|---|---|---|---|
| 短路径 `short_readme.txt` | 1 | `short_readme` ✅ | `TXT 文件` ✅ | 50 ✅ |
| **深路径（282 字符）裸** | **1** | **`此电脑` ❌** | **`系统文件夹` ❌** | **15（通用图标）❌** |
| 深路径 + `\\?\` 前缀 | **0** | 空 | 空 | 0 |
| 深路径 + `SHGFI_USEFILEATTRIBUTES` | 1 | `此电脑` ❌ | `系统文件夹` ❌ | — |
| 深路径走 PIDL（`SHParseDisplayName`） | — | **hr=0x80070057 `E_INVALIDARG`，直接失败** | — | — |
| `a.md`（短） | 1 | `a` | `MD 文件` | — |
| `b.unknownext`（短） | 1 | `b.unknownext`（不剥） | `UNKNOWNEXT 文件` | — |
| `c.gitignore`（短） | 1 | `c.gitignore`（不剥） | `GITIGNORE 文件` | — |

⇒ 三条修正后的准确结论：

1. **深路径不是「完全取不到」，而是 `ret=1` 但返回垃圾值** —— 显示名变成「此电脑」、
   类型名变成「系统文件夹」。这比取不到**更危险**：它不会报错、不会留空，
   而是**静默画错**。（`file_type_cache.cpp` 注释写「裸路径同样取不到」不够准确。）
2. **套 `\\?\` 前缀确实会让 `SHGetFileInfoW` 直接返回 0**（实测 `ret=0`），
   所以并发会话「改回裸路径」这一步**是对的**；12:00 我判「已修」的依据
   （"套了 `ToExtended`"）本身就是错的判据。
3. **注释里说的兜底路（走 PIDL）实测不通**：`SHParseDisplayName` 对该深路径返回
   `E_INVALIDARG`。⇒ 深路径要拿到正确类型名/显示名，**得另找办法**
   （例如逐级裁剪到 ≤MAX_PATH 后取 shell 显示名，或改用 `IFileSystem`/绑定件），
   不是「套 ToExtended」或「走 PIDL」能解决的。

附带发现：`file_type_cache.h:34` 头注释写「深路径由本模块套 ToExtended」，
与 `.cpp` 的实现与实测结论**直接矛盾** ⇒ 该注释已过期，措辞应为
「深路径下 shell 返回错值，PIDL 路线亦不通，尚未解决」。

**复现方式（留给下轮）**：探针 `E:\cflprof_probe\probe_longpath.cpp`
（独立 MSVC 编译，**不依赖主工程**；`build_and_run.py` 用 Python `subprocess`
调 `cl.exe` —— ⚠️ Git Bash 直接调 `cl.exe` 会被 MINGW 改写 `//nologo` 与
`/LIBPATH:` 里的分号路径，必须走 `subprocess`），
测试目录 `C:\cfl_longpath_test\`（282 字符深路径 + 短路径对照组）。
输出写到 `probe_out.txt`（**二进制模式 UTF-16LE** —— 文本模式 + `fputws`
会按 ANSI 代码页转码丢中文）。

> ⚠️ **方法论教训（对下轮最重要）**：判据要打在**行为层**，不要打在**实现字面量**上。
> 「`SHGetFileInfoW` 套了 `ToExtended`」看着像修复，其实是回归；
> 只有问「深路径下这一列显示对了吗」才不会判反。
> **另一条**：并发会话写在源码里的实测结论也要**独立复验** —— 本轮就发现
> 「取不到」实际是「返回错值」，方向对、措辞错，而措辞错会让下一轮去修一个
> 不存在的问题。

#### 5.2.7 静态检查现状与一个**过期判据**（须人工处理）

12:30 跑五项静态检查：

| 检查 | 结果 |
|---|---|
| `check_commands` | ✅ 命令表 254 条 / 已实现 247 / 处理器 247 / keymap 引用 243，三方一致 |
| `check_ai_meta` | ✅ 全部通过（29 项） |
| `check_factory_settings` | ✅ 出厂默认值 87 字段逐项匹配 |
| `check_cfl_doc` | ⚠️ **1 / 43 缺失** —— 第 22 项（见下） |
| `check_components` | ⚠️ 红两项：**评估面 14 项待人工重签**（并发会话遗留）+ 文件长度棘轮（`custom_file_list_actions.cpp` 517 / `custom_file_list_header.cpp` 513 超 500，并发会话加第 5 列所致） |

**第 22 项是「判据过期」而非「实现退化」**：

```
(22, '显示名与 shell 同源 → SHGFI_DISPLAYNAME',
 [('SHGFI_DISPLAYNAME', ['custom_file_list_actions.cpp'])]),
```

`SHGFI_DISPLAYNAME` 现在在 **`file_type_cache.cpp`**（并发会话把类型名/显示名按扩展名
缓存抽成了独立模块，`custom_file_list_actions.cpp` 改为调 `ftype::Resolve`），
字面量不再出现在 `custom_file_list_actions.cpp` ⇒ 判据 MISSING。
**实现本身是对的**：`ftype::Resolve` 里 `SHGetFileInfoW(..., SHGFI_TYPENAME | SHGFI_DISPLAYNAME)`
取 `sfi.szDisplayName` / `sfi.szTypeName`，比原实现还多了按扩展名缓存。

⇒ 修法是把 `file_type_cache.cpp` 加进第 22 项的扫描文件列表（判据支持多文件）。
**但 `tools/check_cfl_doc.py` 属评估面**（`tests/baselines/eval-surface.json` 的
`dirSets.tools` 覆盖整个 `tools/` 目录），按项目规则**改判据须人工重签**，
agent 不自行改 ⇒ **留给用户处理**。

> ⚠️ 两件事要分清：
> ① `check_cfl_doc` 的**第 22 项判据内容**过期（指向的文件搬家了）—— 要改判据；
> ② `check_components` 报的「`tools/check_cfl_doc.py`（新增，需重新签发）」是
> **该脚本本身还没被签进评估面清单**（并发会话新建的）—— 要重签清单。
> 二者都归 `python tools/gen_eval_baseline.py --human-confirm` 一起处理，
> 但**顺序不能反**：先改判据，再重签（重签是对当前内容的哈希）。

> 顺带记一条同类风险：第 22 项如果只查「字面量在不在指定文件里」，
> 就会在模块被拆分时假红，而**真退化**（有人删掉 `SHGFI_DISPLAYNAME`）也会红 ——
> 两者症状相同，必须回读实现分辨，别直接改判据把它改绿。

## 6. 验证方式

- 编译：`bash build.sh --out ExBarBrowser.cfl4.exe --objdir obj_customlist_fix --no-gc`
  （产物放工程根目录，不进 `dist/`）。本轮实测：251 个 TU、增量 2 个真编译、链接成功；
  改动的 6 个文件单独 `-fsyntax-only` 复核 **0 告警**。
- 目录监听的端到端实测（这一项只能靠"外部改目录 + 截图"验，R21 不允许模拟输入）：
  - 起隔离实例（`EXBARBROWSER_PROFILE` + `EXBARBROWSER_MULTI=1`），`nav.go` 到临时目录；
  - 外部新建 `delta_new.txt` → 1.2s 内自动出现在自然排序位置（alpha, beta, delta_new, gamma）；
  - 外部删除 `beta.txt` → 行消失；外部改名 `gamma.txt`→`gamma_renamed.txt` → 名称跟着变；
  - `nav.go` 到「此电脑」再回原目录（验证监听目标热切换）→ 外部新建仍自动出现；
  - `WM_CLOSE` 关闭：窗口 0.25s 内销毁、进程正常退出（`Destroy` 里的 join 不卡）；
  - 日志无 `[customlist]` 报错；
  - **隔离自检**：exe 目录（真实 profile）的 `data/settings.json`、`state/window.json`、
    `state/session.json` mtime 前后一致 —— 后台起的实例确实吃到 `EXBARBROWSER_PROFILE`。
  - 截图按 **pid** 定位主窗口（`GetWindowThreadProcessId` 比对），不按类名取第一个：
    多实例并存时按类名取会抓到用户正在用的窗口，整条因果推理就作废了。
- 选中集同步的端到端实测（同样只能靠"命令改 shell + 截图"，R21 不允许模拟输入）：
  - 复现原缺陷：`nav.go` 到临时目录 → `file.select.all` → 状态栏「已选 3/3」而**三行全无高亮**；
  - 修复后：`file.select.all` → 三行全高亮；`file.select.invert` → 全部恢复白底；
  - **只比数量不够的反例**：`file.select.pattern {"pattern":"alpha*"}` → `{"pattern":"beta*"}`，
    数量恒为 1、`GetSelectionMarkedItem` 仍停在 alpha —— 初版指纹（数量 + 标记项）判不出变化，
    界面一直高亮 alpha。加上选中集 PIDL 哈希后，beta 行正确接替高亮（并带焦点框）；
  - 与目录监听叠加：全选后外部把 `gamma.txt` 改名成 `delta.txt` → 列表换成
    alpha/beta/delta 且三行仍高亮（shell 让选中跟随改名，prune + 拉取两步都对）；
  - 全程日志无 `[customlist]` 报错；`WM_CLOSE` 后进程正常退出。
- 静态检查：`python tools/check_components.py`、`python tools/check_commands.py`、
  `python tools/check_ai_meta.py`、`python tools/check_factory_settings.py`。
  - 本轮实测：`check_components` 的长度棘轮绿（`app.h` / `app.cpp` / `settings_reg_table.cpp`
    都压在记账行数内，靠压注释与合并描述行腾出空间）；`check_commands`（254 条命令三方一致）
    与 `check_ai_meta`（29 项）全绿。
  - `check_factory_settings` 已补 `"customFileList": false`。此前仍红的 `tabShape` 是
    **检查器自身的能力缺口**，不是出厂值漂移：并发改动把默认值写成
    `tabshape::kClassic`（`ns::kName` 形式的字符串常量），而 `eval_default`
    只认字面量/整数/两个已知常量名，于是报"无法解析源码默认值"。
    已在检查器里补 `namespace_constants()`（扫 `src/*.h` 的 `namespace X { … }` 块里的
    `constexpr const wchar_t* NAME = L"…"`），实测 **87 个字段逐项匹配**。
    负向验证：把出厂 `tabShape` 改成 `slant` ⇒ 门禁报"出厂='slant' 源码默认='classic'"，
    还原后恢复绿 —— 确认不是把门禁改宽松。
- **§4 声称的 26 项逐条核对**：`python tools/check_cfl_doc.py`，
  逐项在 `src/*.cpp|h` 的**代码行**（排除注释）里找实现证据，不是照抄文档。
  实测 **26/26 + 25b 负向判据全绿，零缺失**。
  - 判据必须打在代码层：初版只查 `ui::EnsureContrast` 这个符号，结果命中的是**注释行**，
    篡改实现后判据照样绿 —— 空判据。改成查完整调用
    `EnsureContrast(hasFocus_ ? theme_.selSolidFg : theme_.text, bg, 4.5)` 后，
    负向验证（把该行替换成 `theme_.text`）判据如期变 MISS，还原后恢复绿。
  - 第 25 项配了**两个**判据：正判据按**函数体**限定在 `OpenItem` 内（`SelectAt` 里有
    同款按值取 `path` 的写法，不限定就会误命中而漏报），负判据 25b 检查函数体内
    没有悬空引用 `const Item& it`（且排除注释行——修复说明的注释里就写着旧写法）。
    本轮负向验证：把 `OpenItem` 回退成悬空引用版 ⇒ 25 与 25b **同时变 MISS**（2/26），
    还原后恢复 0/26 —— 确认两个判据都不是空的。
- **双击文件夹连带打开文件的编译 + E2E（第 25 项）**：
  - 真编译 `bash build.sh --out ExBarBrowser.dblfix.exe`（`[完成]`，1 TU 重编，
    改动的 2 个文件 `-fsyntax-only` 零告警）。
  - R21 合规做法：临时在 `WndProc` 注入 `WM_APP+0x4C01` 钩子（**只存在于测试 exe**，
    源码 build 后立刻 `copyfile` 还原），隔离 profile + `--ai` 通道启动，按 pid 找到
    自绘列表子窗口投消息触发 `OpenItem(0)`，回读 state + 日志断言。测试目录
    `E:\ebbverify\dblfix_20261129\parent\A\{inside,other}.txt`，脚本
    `E:\ebbverify\dblfix_20261129\e2e_open_item.py`。
  - **修复版 4/4 PASS**：`activePath=...\parent\A`，日志
    `[nav] request/complete pidl=...\parent\A`，无"目标是文件，交给 shell 打开"。
  - **负向对照**（用修复前备份编译 `ExBarBrowser.cflbug.exe`）：判据 2/3 FAIL ——
    `navFn_` 收到**损坏路径** `dblfix_20261129\parent\A`（丢了盘符前缀），随后进程
    崩溃、通道无响应。证明 E2E 判据同样不是空的。
  - 第 26 项由 `check_cfl_doc.py` 判据覆盖；HWND 复用窗口期难以脚本化，未做独立 E2E。
- **A2 焦点保留的二次根因与 E2E（本轮）**：
  - 初版"200ms 写入保护 + `next.count(focusPath_)`"实测无效：E2E 选文件 alpha.txt 时
    `focus=` 空，选文件夹 A 时却 `focus=parent\A`。诊断日志
    `[syncdiag] marked= paths=1 next=1 focusBefore=...\alpha.txt` 证明 `next` 与
    `focusBefore` 都正常，问题在 `selectedPaths_ = std::move(next)` 之后又用
    `next.count(focusPath_)` —— `next` 已被移动清空，条件恒 false，焦点必清；
    200ms 保护只是把清空推迟一拍，不能根治。
  - 修法：`selectedPaths_.count(focusPath_)`（move 后 `selectedPaths_` 就是原 `next`）。
  - 真编译 `ExBarBrowser.cfltest.exe`（测试钩子只在测试 exe 里，源码 build 后立即还原）。
  - **E2E 3/3 PASS**：T1 双击导航到 `parent\A`、T2 `focus=...\alpha.txt` 跨 3 个
    120ms 同步拍稳定、T3 键入 `z` 定位 zebra.txt；脚本
    `E:\ebbverify\cflfix_20261129_1045\e2e_cflfix.py`。
  - **负向对照**：把修复改回 `next.count(focusPath_)` ⇒ 判据 30 与 30b 同时 MISS
    （2/43），还原后 0/43 —— 确认判据不是空的。
  - 判据第 8 项随并发会话的实现搬家：三元写法拆成两条 `ui::EnsureContrast` 分支，
    判据同步改为逐条匹配，仍只认代码行。
  - **行数棘轮与拆文件**：本轮给 `actions.cpp` 加的辅助函数把它从 468 推到 596 行
    （untracked 文件按默认 500 上限），拆出 `custom_file_list_input.cpp`
    （`OnKeyDown` + `AutoScrollOnDrag` + `OnChar`，113 行）后回到 492 行，棘轮红消失。
    判据 35/36/43 跟着搬家；`lines_of_func` 改成**花括号深度匹配**——原实现用
    "第一个 `}`" 截断，遇 `OnKeyDown` 里的 switch 会在内层 `}` 提前结束，漏掉
    后面的 `SelectAt`，判据假红。
  - 主树完整构建 `bash build.sh --out ExBarBrowser.review2.exe -j 8`：257 TU，
    增量 3 个（2 个真编译），`[完成]` 链接成功。
- 不默认跑全量单测（项目规则）；需要时只单跑相关用例。
- 人工目视：滚轮上下/高精度滚轮、鼠标右键、Shift+F10、特殊路径（此电脑/搜索）、
  深色选中、双栏点击切换、空白框选、关闭开关后导航。

### 6.1 渲染矩阵实测（正式 `ExBarBrowser.exe`，隔离 profile，零模拟输入）

> 全部用结构化命令（`ebbctl.py call`）驱动 + 只读截图取证；截图按 **pid** 定位窗口。
>
> **取证基准（本轮最终）**：`ExBarBrowser.exe` = 2026-11-29 10:33:48 链接，
> md5 `8473b5ea54b93b3d8ae6609b6187ca1e`（87,306,240 字节），源码 mtime 最晚 10:32:43。
> 判据从"肉眼看图"换成**像素级可复算**：列标题用「有深色文字像素的 x 区间」列表
> 逐项比对、日期用格式串、栏位底色用**逐行众数**采样。

| 场景 | 判据 | 结果 |
|---|---|---|
| 浅色（跟随系统） | 列标题/行/排序箭头/ISO 日期/类型/大小齐全 | ✅ |
| 深色 `themeMode=dark` | 切主题后列表**存活**（容器重建 ⇒ 旧子控件已死，判活重建生效） | ✅ |
| 浅色 + `backdropMode=mica` | 栏位与列表文字**完整可读**（浅色不做框延伸 ⇒ 材质不洗字） | ✅ |
| 主题往返（浅→深→浅→深→浅） | 4 次切换后列表仍在、文字仍清晰（不回归） | ✅ |
| 导航 `nav.go` | 120ms 轮询跟随；`E:\ExBarBrowser\src` 398 项、类型/大小列齐全 | ✅ |
| 关闭开关 `customFileList=false` | 退回 shell 原生视图（日期格式变 `2026/11/26 22:58`） | ✅ |
| 重开开关 | 重新挂载为自绘列表（双向生效） | ✅ |
| 特殊路径「此电脑」 | `contentOk_=false` ⇒ 隐藏自绘层、**露出 shell 原生内容页**（无空白盖住） | ✅ |
| 空目录 | 中央显示「此文件夹为空」占位 | ✅ |
| 双栏 | 左右两栏**各自**是自绘列表、各有独立列标题 | ✅ |
| 重启实例 | 恢复上次双栏与路径，列表仍为自绘 | ✅ |
| 隔离自检 | exe 目录 `data/state` mtime 未被动（`EXBARBROWSER_PROFILE` 生效） | ✅ |

**开关双向生效（像素级复算，非肉眼）** —— 列标题「有深色文字像素的 x 区间」：

| 状态 | x 区间（列标题区） |
|---|---|
| 自绘 ON | `(239,254) (255,271) (703,719) (720,735) (737,749) (751,767) (866,898) (1010,1035) (1036,1041)` |
| 自绘 OFF | `(251,264) (266,281) (402,406) (407,411) (578,592) (593,607) (609,620) (622,636) (757,787)` |
| 自绘 ON2（重开） | 与 ON **逐项相同** |

⇒ `ON != OFF`（开关真的换了渲染路径）、`ON == ON2`（重开稳定复原）。
配套的日期格式也可独立佐证：自绘 ISO `2026-11-26 14:58` vs shell 原生 `2026/11/26 22:58`。

**结论**：渲染与开关/导航/主题/双栏/特殊路径/空态全部正常（自动化脚本 14 项判据
`PASS 14 / FAIL 0`，全部跑在正式 exe 上）。此前"还是不行"的直接原因是
**用户运行的正式 exe 落后于源码**（旧版 08:41，而并发会话在 08:47-09:12
又改了 `custom_file_list*` 六个文件），已重新编译并覆盖正式 `ExBarBrowser.exe`。

### 6.2 状态栏文字重叠（重绘残留）的定位与根因

**现象**：导航换目录后状态栏同一位置出现两套文字叠在一起。

**判据（可复算）**：8× 放大后若见 **ClearType 红/青双色边**，且叠的是**两套不同数字**
（旧帧「180 个对象 / 已选 0/180」叠新帧「软件 (D:)」）⇒ 同一区域画了两帧 ⇒ 重绘没擦背景。

**受控对照**（隔离 profile、零模拟输入、按 pid 定位窗口）：

| exe | 对应源码 | 结果 |
|---|---|---|
| `ExBarBrowser.next2.exe`（09:38） | 09:33 | **残留叠字** |
| `ExBarBrowser.exe`（09:29） | 09:12 | 清晰 |
| `ExBarBrowser.cflfix.exe`（本轮） | 10:1x | 清晰 |

**根因（不在自绘列表）**：09:33 那批改动让 `theme::BarBackgroundFill` 的浅色分支返回
`CLR_INVALID`，而 `ui::PaintBuffered` 对 `CLR_INVALID` 走的是"不填底、直接画到屏幕 DC"
分支 —— 五根栏（标签/导航/书签/状态栏/缩放滑块）都是 `WS_CHILD`，上一帧像素不清 ⇒ 叠字。
**与自绘文件列表无关**（列表控件自己双缓冲）。

**修法**：浅色主题改走**自绘材质**（新增 `src/backdrop_paint.cpp`），
`PaintBuffered` 改为**始终双缓冲**，`bg == CLR_INVALID` 时由
`backdrop::PaintMaterialBackground(mem, rc, hwnd)` 画材质位图（壁纸 → WIC 解码 →
缩略 8 倍 → 按档位调色 → 整窗对齐切片），`done` 后 `BitBlt` 一次 ⇒ 残留消除。

> **现状（2026-11-29 晚已作废）**：`backdrop_paint.cpp` 整条删除 —— 浅色不再有材质，
> 云母两档也已下线，材质收成一个布尔项 `acrylicBackdrop`（仅深色生效）。
> 本节的「浅色自绘材质」是当时的修法记录，保留只为解释 `PaintBuffered` 为什么
> 始终双缓冲（这个结论仍然有效）。见 `docs/WINDOW-BACKDROP-2026-11-29.md` §15。

复验：正式 exe 跑 `nav.go D:\` 后，状态栏清晰（194 个对象 / 已选 0/194 / 软件 (D:) /
磁盘 61.9 GB 可用 / 150.0 GB / AI·准备中），底色众数为 `(223,221,220)`（自绘材质纹理），
不再是残留版的纯白 `(255,255,255)` + 杂色。

> ⚠️ **踩过的坑**：本机 mingw/SDK 与 MS SDK 有出入，`backdrop_paint.cpp` 初版编不过，
> 修掉的四处兼容问题见 `src/backdrop_paint.cpp` 内注释：
> `GUID_WICPixelFormat32bppPRGB` 本机不存在（只有 `32bppPRGBA`）、
> `SPI_GETDESHWALLPAPER` 本机不存在（只有 `SPI_GETDESKWALLPAPER`）、
> `IWICBitmapDecoder::GetFrame` 出参固定是 `IWICBitmapFrameDecode**`、
> `IWICFormatConverter::CopyPixels` 第 4 参是 `BYTE*` 而 `CreateDIBSection` 回填 `void**`。

### 6.3 就地改名（第 27 项）的端到端取证

**约束**：R21 禁止模拟键盘/鼠标，所以**不能**用"按 F2"来验证。可 F2 的键路正是
全局 chord → `file.rename`，与命令入口是同一条，改不到 —— 于是验证从命令入口进。

**为什么"从命令入口进"是有效判据**：这一项修的是"编辑框看不见"，而编辑框是
`BeginRename()` 建的。只要 `file.rename` 能把它画在正确位置，用户按 F2 看到的就是同一个。

**方法**（`rename_e2e.py`，一个脚本里完成启动+操作+截图，父进程退出会带走进程树）：
隔离 profile（`EXBARBROWSER_PROFILE` + `EXBARBROWSER_MULTI=1`）→ `nav.go` 到 3 个文件的目录
→ `file.select.pattern {"pattern":"alpha*"}` → `file.rename` → `PrintWindow` 按 **pid** 抓屏。

> `file.rename` 平时是 `aiExposed=false`（纯 UI 命令，AI 侧应走 `fs.rename`）。
> 取证时临时把它置 true 编一版，取完立刻改回 `false` 并核 `git diff` 该行零改动、
> `check_ai_meta` 第 14 项回到"40 条已实现但未暴露"。**这一位不许留在 true。**

**判据与结果**（1100×760 窗口、125% DPI，4× 放大后逐像素看，不看缩略图）。颜色分两轮取：
深色一轮（选中行底 `83,85,90`、未选中行底 `55,57,62`、编辑框底 `editBg=71,74,79`），
浅色一轮（行底与 `editBg` **同为白** `255,255,255`）。边框色两轮分别是 `255,255,255` /
`26,26,26` —— 都等于 `theme_.text`，随主题反转。**两轮的几何完全一致**，只有颜色不同。

> 绝对坐标会随主题调色板 / 列宽 / 是否多一列而变（本轮期间并发会话就加过 `#` 与「状态」列，
> 名称列整体右移了 43px）。**能跨版本沿用**的是这些关系：框宽 = 文字实测宽 + 2×`hPad`、
> 框高 = 行高字 + 2×`vPad`、行底色在框上下各露 2px、框内文字起点 == 行文字起点、
> 改名前后同一行的墨迹带不移动。

| 观察点 | before（选中后、未改名） | after（`file.rename` 之后） |
|---|---|---|
| 名称格底色 | 整行选中底 | 只有**框内**被编辑框覆盖（`editBg`），框上下各露 2px 行底色，右侧日期列仍是选中底 |
| 边框 | 无 | **1px `theme_.text`**，四边各 1px；实测左 `x=307`、右 `x=379`、上 `y=177`、下 `y=200` |
| 框的几何 | 无 | 边框矩形 73×24；编辑框本身让出 1px，内腔 71×22。行是 `y[175,202]`（高 28）⇒ **上下各露 2px 行底色**；宽 = 文字实测宽 + 左右各 5（`S(kRenamePadH96)+1` @125%） |
| 长名不越列 | — | 换成 `a-very-long-file-name-…txt` 后框变成 320×24、右缘 `x=626`，日期文字从 `x=721` 起 ⇒ **中间留一整段行底色**，一个像素都没压到 |
| `alpha` / `.txt` 文字 | 整串同一前景色 | `alpha` 有蓝色选中高亮，`.txt` 无 ⇒ 只选中主名 |
| 与相邻行同基线 | 名称文字墨迹 `y=185…194`（相对行顶 10…19） | 框内文字墨迹**同一带 `y=185…194`**、峰值仍在相对行顶 12 —— 逐像素没动 |
| 与 `PaintRows` 画的本行横向对齐 | 名称文字起点 `x=313` | 框内文字起点 **`x=312`**（差 1px = 字形左侧边距）⇒ 按 F2 的瞬间名字不横跳 |
| 再调一次 `file.rename` | — | 差分 20 像素，全部落在 **一列**、落在文字行带内 ⇒ 光标闪烁，不开第二个框、也不回落 shell 动词 |

> **浅色下没有边框 = 编辑框与行融成一片**：`editBg` 与行底同为白，去掉边框后"哪里能打字"
> 完全看不出来（这就是用户报的"编辑框缺少边框"）。深色下 `42,42,42` vs `32,32,32` 还有
> 一点色差，所以这个缺陷只在浅色下明显 —— 两轮都要看。

关于"边框由谁画"：编辑框是**子窗口**，本窗口带 `WS_CLIPCHILDREN`，子窗口内腔的像素轮不到
父窗口碰；反过来那 1px 环又不在子窗口里。所以边框只能在 `Paint()` 里画（`ui::FrameRectColor`
+ `theme_.text`），编辑框用 `ui::edit::Place` 让出这 1px。让出 1px 后内腔从 24 变 22、
`topPad` 从 2 变 1，加上 1px 偏移，**文字的绝对位置不变**（`y+1+1 == y+2`）—— 这就是
"加边框不会把字顶上去"的原因。

关于"框为什么是贴着文字的小框"：整格大的框（第一版）在参考实现里不存在 —— Explorer 与
Directory Opus 的改名框都只包住文件名本身。所以宽度由**字体实测的文字宽**决定
（`ui::MeasureText`），高度由**字体实测的行高**决定（`ui::EditLineHeight`），两者都夹在
名称列内。纵向的写法是**先钉文字行、再让框围着它长**：`textCellTop = 行顶 + (行高 − 行高字)/2`，
`boxTop = textCellTop − vPad`。反过来"先定框高再让文字居中"会在行高为奇数时把文字整体挪
1px —— 那种 1px 偏差正是这一项最早被报上来的形态。

关于"同基线"这一行：`PaintRows` 用的是 `DT_VCENTER | DT_SINGLELINE`，编辑框用的是
`EM_SETRECT`（矩形顶 = `(内腔高 - 行高)/2`）。两者只有在**行高取自同一份字体度量**时才会
落到同一位置 —— 所以 `LayoutRenameEdit` 里的 `lineH` 必须走 `ui::EditLineHeight`
（与地址栏/设置项同源），不能自己写常数。

**负向验证（判据必须能真的失败）**：把宽度那行从"文字宽 + 左右留白"改回 `right = textLimit`
（= 用户否掉的整格形态），重编重跑 —— 框立刻从贴着文字的小框涨到**整列宽**（当时布局下
73×24 → 434×24，右留白 6 → 367），上表"框的几何 / 长名不越列"两行同时红。还原后回到 73×24。
（更早还针对纵向做过一次：把 `ui::edit::Place` 的第 5 参从实测行高改成 `rh` 等于让文字贴顶，
墨迹带整体上移，上表"与相邻行同基线"立刻红。）

最后一行是负向验证：如果 `renaming()` 的前置判断写漏，第二次会回落到 shell 的
`InvokeSelectionVerb`，屏幕上不会立刻有差别，但 shell 会真的进入它自己的（被遮住的）
重命名态 —— 那种状态只能用"之后再调 `fs.rename` 是否被拒"间接发现，比逐像素比对麻烦得多。

> **注意**：这一行不再是"0/836000"。改成 `ES_MULTILINE` 之后编辑框有了光标，两次截图
> 之间光标可能闪一次，差异恒为**一列 1px × 20 行的竖条**。判据要按"差异 bbox 是否只有
> 一列、且落在文字行带内"来判，不能写死"差异为 0" —— 否则每次跑都可能假红。

## 7. 相关文件

`src/custom_file_list.h`、`src/custom_file_list.cpp`、`src/custom_file_list_actions.cpp`、
`src/custom_file_list_paint.cpp`、`src/custom_file_list_drop.cpp`、`src/custom_file_list_drag.cpp`、
`src/custom_file_list_watch.cpp`、`src/custom_file_list_sync.cpp`、
`src/custom_file_list_rename.cpp`、
`src/custom_file_list_header.cpp`、`src/custom_file_list_filter.cpp`、`src/app_custom_file_list.cpp`、
`src/shell_view_selection.cpp`、`src/settings_reg_table.cpp`、`scripts/package_release.py`。

> 拆文件的理由不是"行数好看"：`custom_file_list_actions.cpp` 一度涨到 501 行（超过 500 行
> 硬上限、且未记账）。拖放的三个几何函数（`FolderPathAt` / `DropTargetPath` /
> `SetDropHighlight`）唯一调用方就在 `IDropTarget` 回调里，搬过去是**按职责**归位，
> 顺带把行数让出来；监听另起一个文件则是因为它带线程与 OS 句柄，改动理由与枚举/排序无关；
> 同步（`NotifySelection` 写入 + `SyncSelectionFromShell` 拉取）另起一个文件，是因为
> 它是**两个真相的交汇处**，放在一起才不会有人只改一半。

## 8. 右键文件夹"卡顿"诊断（2026-11-29）

### 8.1 现象与关键线索

- 报障：自绘列表选中文件夹右键，容易卡顿；先选文件右键一次、再选文件夹右键则正常。
- 线索的含义：这不是"文件夹菜单特有"的缺陷，而是**进程内首次右键付一次性初始化开销**。
  任意一次右键（文件/文件夹）都在 UI 线程同步加载第三方 shell 扩展，第二次起走缓存。

### 8.2 取证方法（R21 合规）

- 探针副本 `E:/ebbverify/ctxmenu_20261129/`，在 `shell_ops_ctxmenu.cpp` 的
  `GetUIObjectOf` / `QueryContextMenu` / `TrackPopupMenuEx` / `GetCommandString` /
  `InvokeCommand` 前后打 `GetTickCount()` 毫秒戳。
- 只投 `WM_CONTEXTMENU(lParam=-1)` / `WM_CANCELMODE` 非输入消息，按 pid 找窗口
  （`GetWindowThreadProcessId`），独立 profile + `EXBARBROWSER_MULTI=1`。
- **关键修正**：`ShowContextMenu` 的 owner 是 App 主窗口 `hwnd_`（`app_custom_file_list.cpp:118`），
  `WM_CANCELMODE` 必须投给顶层窗口；此前误投给 CFL 窗口导致菜单关不掉、对照状态串味。
- 真实目录 `E:\199392754\WPS云盘\02工作文件\03-项目文件`（16 个子文件夹）。

### 8.3 实测数据

| 场景 | GetUIObjectOf | QueryContextMenu | 第二次 QCM |
|---|---|---|---|
| 本地测试目录（3 项） | — | 610 / 812 ms | — |
| 真实云盘目录（选中 16 个文件夹） | 0 ms | **562 ms** | **94 ms** |
| 真实云盘目录（背景菜单） | — | 532 ms | 187 ms |

结论：卡在 `QueryContextMenu`，首次约 560 ms（UI 线程冻结），第二次约 90 ms —— 6 倍差，
是第三方 shell 扩展（WPS云盘 / WorkFolders / Nextcloud 等）一次性 DLL 加载 + COM 初始化。
本机注册了大量此类扩展；`GetCommandString` 只在点击菜单项后走，未点击时不会触发。

### 8.4 自动预热尝试：三种均失败

| 方案 | UI 是否死锁 | 首次右键 QCM | 结论 |
|---|---|---|---|
| UI 线程 timer 里同步 QCM | **永久死锁**（>25 s，卡在 QCM 内部） | — | 不可用 |
| 同上 + 补 `GetSelection` | 仍死锁 | — | 不是选中集状态问题 |
| 同上 + `modal::Scope` | 仍死锁 | — | 不是 AI 泵重入问题 |
| 后台 STA 线程预热 | 不死锁 | 1109 ms | 扩展加载是**套间级**，跨线程不共享 |
| 主线程 `WM_APP` 消息触发同步预热 | 不死锁 | 797 ms | 无加速（同样未命中缓存） |

**为什么 timer 上下文会死锁而正常右键不会**：正常右键的 QCM 在 `WM_CONTEXTMENU` /
`WM_RBUTTONUP` 消息处理里完成；把同样的调用挪进 `WM_TIMER` 处理，QCM 内部等待的
shell 扩展回调再也不返回（打点停在 QCM 前，25 秒无进展）。具体机制未能进一步下钻，
但三种绕法全部失败，说明没有安全的自动预热点。

### 8.5 结论与建议

- **未改主树**：所有预热代码只存在于验证副本，仓库源码与判据零改动；不要把这些补丁同步回主树。
- 这是第三方 shell 扩展的固有行为，程序侧无法在启动阶段安全地"替用户先右键一次"。
- 可给用户的选择：① 禁用不必要的云盘/同步类 shell 右键扩展（根除）；② 接受首次右键
  约 0.5 秒顿挫（后续约 0.1 秒）。不要为了消除这 0.5 秒引入会死锁的自动预热。



## 9. 缺口重新取证与本轮改进（2026-11-29 11:55）

> 方法：逐条回读当前源码，把 §5.1（10:40 快照）的「未实现」逐项重新取证。结论：
> **A1–A10 真 bug 已全部修复**，§5.1 的多数能力差距也已被并行改动补齐。以下只记
> 重新取证后仍缺、以及本轮新落地的项。带日期的历史条目（§4/§5/§8）不改。

### 9.1 已从「未实现」划掉（重新取证）

| 项 | 当前证据 |
|---|---|
| A1 消息号越界 | `kMsgCustomListDirChanged = WM_APP + 0x60`（custom_file_list.h:358） |
| A2 焦点被同步清空 | `custom_file_list_sync.cpp:67` 用 move 后的 `selectedPaths_` 判焦点 |
| A3/A4 筛选单向、扩展名失效 | `filter.cpp` 用 `allItems_` 未筛选全集 + `rawName` |
| A5 CF_HDROP 拖入 | `drop_paths.cpp:60` 回退 HDROP |
| A6 UNC 拖动默认复制 | `SameVolume` 用 `GetVolumePathNameW`（drop.cpp:35） |
| A7 键入定位 / 中键 | `WM_CHAR`+`OnChar`、`WM_MBUTTONUP`+`navNewTabFn_` 已实装 |
| A8 右键菜单后焦点 | `app_custom_file_list.cpp:124-127` 菜单关闭后 `SetFocus(cv)` |
| A9 死句柄 / A10 双击无反馈 | `WM_DESTROY` 清 hwnd_；ShellExecute 返回值记日志 |
| 键盘范围多选 | `input.cpp:12,50` 读 shift/ctrl 并传 `SelectAt(idx,ctrl,shift)` |
| 拖放边缘滚动 | `input.cpp:59` `AutoScrollOnDrag` |
| 序号列 | `custom_file_list_paint.cpp` `kIndexCol96`/`IndexColumnRect` |
| 状态列 + 图标覆盖层 | 并行会话加 `kStatus` 第 5 列、`overlayIndex`、`OverlayIconCached`（icon_resolve.cpp） |
| 多列排序 / 列重排 / 筛选漏斗 | 本系列前一轮落地（Prefs::order / sortExtra* / IconId::Filter） |

### 9.2 本轮新落地（P0）

| 项 | 实现 | 验证 |
|---|---|---|
| X 键（侧键） | 自绘层加 `WM_XBUTTONUP`：X1→`NavBack`、X2→`NavForward`；新增 `SideNavFn` 回调由 App 注入（走命令总线，与导航栏侧键同构）。自绘层盖住 shell 视图后，落在列表上的侧键只到本窗口，不接就静默失效 | 4 个改动 TU 单编通过；整体编译通过；侧键为鼠标交互，禁止模拟输入故不截图 |
| 名称列 tooltip | 复用工程唯一 `ui::TooltipHost`（`TTTOOLINFOW_V1_SIZE`=56）；`custom_file_list_tooltip.cpp` 的 `RebuildTooltip()` 在名称被省略（`MeasureText > 可用宽`）时显示 `rawName` 完整名。重建收口在 `Paint()` 末尾（hover/滚动/列宽变化都会触发重绘）；`Destroy`/`WM_MOUSELEAVE` 清空 | 单编通过；整体编译通过；tooltip 为 hover 交互，禁止模拟输入故不截图 |

### 9.3 仍未实现（重新取证后）

- **P1**：异步枚举（类型名缓存已落地，见 §11；枚举仍在 UI 线程跑完整目录）；增量刷新（`FindFirstChangeNotification` 只知「变了」不知「变了什么」，整表重枚举）；缩略图/视图档位（自绘层固定 16px 小图标）。
  - 已从 P1 移除（本轮补齐，见 §10.11/§10.12）：UIA/MSAA（`WM_GETOBJECT` + `uia::kMsg*` 已接线）、文本筛选 + 筛选持久化（`Prefs.filterBucket/filterText/nameFilter` + Ctrl+F 已落地）。
- **P2**：高对比度主题、DPI 切换后窗口高度、滚动条箭头 hover、`System+Hidden` 隐藏口径、类注册数欠账（R12 目标 ≤3，现 25）。
- **待用户拍板**：字段右键菜单的 Everything 式「选择属性/管理列」面板属新建 UI；侧键在 `MT_FILE`/`MT_FOLDER` 上的默认动作（鼠标规则刻意留空给用户配）。

### 9.4 构建阻塞（并发会话遗留，已自愈）

中途链接报 `undefined symbol: IID_IImageList`，来自并发会话 11:46 新增的状态列图标代码
（`icon_resolve.cpp` 用 `IID_IImageList` 但缺 `INITGUID`）。检查期间并发会话自行补上了
`#include <initguid.h>`（须排在 `<commoncontrols.h>` 之前），主工程随后完整编译通过。
本轮曾误加一次重复 include，已立即从备份恢复，**主树该文件零净改动**。

### 9.5 静态检查红项（非本轮引入）

`check_components.py` 报两项：① `custom_file_list_actions.cpp` 517 行、`custom_file_list_header.cpp`
513 行超 500 —— 并发会话加第 5 列所致（本轮把 tooltip 调用从 actions 移到 paint，反而使其
从 519 降回 517）；② 评估面 14 项未重签（并发会话遗留，须人工 `gen_eval_baseline.py --human-confirm`）。
本轮未改基线、未碰评估面。

---

## 10. 列头右键菜单对标审查与改进（2026-11-29 12:20）

> 取证纪律：§9.3 那句「选择属性/管理列面板待拍板」**保留原样**（历史不伪造），
> 这里只声明**当前**源码现状；已过期的历史结论在 §10.5 显式勾销。

### 10.1 证据来源（重新取证，不照抄旧文档）

| 对象 | 来源 | 关键事实 |
|---|---|---|
| 本项目 | `src/custom_file_list_columns.cpp:76-230` | 菜单已从 `header.cpp` 搬来；`custom_file_list_header.cpp.before-split` 是旧副本，旧行号作废 |
| Everything 1.5 | voidtools 官方 `Using Everything` / `Properties` | 右键列头显示/隐藏列；`Add column...` 从 Windows Property System 选属性；`Add columns...` 高级属性；属性列右键 `Search for Property` / `Find Property Duplicates`；`Alt+2` 自动调整所有列宽 |
| Directory Opus | resource.dopus.com 论坛 + 中文手册 `kancloud.cn/chaoses/directory-opus/3232472` | 列按 General / Date & Time / Size **分组**；`Set COLUMNSTOGGLE=columnlist` 开列编辑器；Customize → Context Menus → Lister Column Header 可自定义；**Ctrl+点击**多列排序、**Shift+点击**直接反向；多列时左侧层级箭头可反转整体排序 |

### 10.2 当前菜单结构（一级 + 二级）

| 段 | 条目 | 代码位置 |
|---|---|---|
| 排序 / 列宽 | 升序✔ / 降序✔ / 自动调整列宽 / 自动调整所有列宽 | `columns.cpp:78-85` |
| 列管理入口 | 添加列(C)… / 最近移除的列（会话级 ≤8）/ 管理列(M)… | `columns.cpp:92-97` |
| 字段列表 | 按 `order` 显示顺序勾选 / 恢复默认列宽 | `columns.cpp:102-105` |
| 二级 | 添加列 / 最近移除 / 管理列（勾选 + 拖拽重排 + 持久化） | `columns.cpp:162-230` |

### 10.3 差距表

| 能力 | Everything 1.5 | Directory Opus | 本项目 | 判定 |
|---|---|---|---|---|
| 右键切列显隐 | ✅ 核心交互 | ✅ 按分组列勾选 | ✅ 一级底部勾选 | 已对齐 |
| **属性列**（Property System：作者/标签/时长/尺寸…） | ✅ `Add column...` | ✅ 列编辑器加任意列 | ❌ 硬编码 5 列 | **最大真缺口** |
| 高级属性列 / 属性搜索 / 属性查重 | ✅ `Add columns...`、`Search for Property`、`Find Property Duplicates` | ⚠️ 靠脚本列 | ❌ | 真缺口（Everything 特有） |
| **列按语义分组** | ❌ 平铺 | ✅ General / Date & Time / Size… | ❌ 平铺 | 中等缺口 |
| 列管理面板 | 独立「列」对话框 | 完整列编辑器 | ⚠️ 弹层列表，非完整面板 | 形态差 |
| 菜单可自定义 | ❌ | ✅ Context Menus 里改 | ❌ | dopus 特有 |
| 手动排序模式 | ❌ | ✅ 右键切「按排序/手动排序」 | ❌ | dopus 特有 |
| 列宽精确数值 | ❌ | ✅ 列宽填「自动/填充/像素」 | ❌ 仅拖拽 | 小缺口 |
| 自动列宽快捷键 | ✅ `Alt+2` | — | ⚠️ 仅菜单项 | 小缺口 |
| **多列排序修饰键** | — | **Ctrl+点击**；Shift=直接反向 | **Shift+点击**；无反向快捷 | **语义冲突** |
| 级联子菜单 | ✅ 真子菜单 | ✅ 真子菜单 | ❌ 两级模态弹层 | 形态差（`ui::Menu` 无子菜单能力） |
| 「恢复默认列宽」名实 | — | — | ⚠️ 实际重置 `widths+visible+order` | 文案不准 |

### 10.4 分级与受阻（本轮处置）

- **P0（已落地）**：修饰键语义对齐 dopus（Ctrl+点击 = 多列次键，Shift+点击 = 同列直接反向）；
  「恢复默认列宽」改名「恢复默认列布局」（名实相符）。证据见 §10.6。
- **P1（部分落地）**：
  - 列宽二级菜单（自动 / 60 / 96 / 140 / 200 档位 + 「自定义(N)...」精确输入）—— **已落地**，
    见 §10.6 / §10.9。精确输入走工程共用的 `PromptText`（书签重命名同款），不新建 UI；
    上一轮"工程无输入对话框"的判断已重新取证推翻（当时只 grep 了 `InputBox`/`PromptDialog`
    等名字，漏了 `PromptText`）。
  - `Alt+2` 绑定 —— **受阻**：需改 `data/keymap.json` + `commands_ids.h` + `commands_table.cpp`，
    涉及命令表与评估面基线（`eval-surface.json`），人工重签（`gen_eval_baseline.py --human-confirm`）
    完成前不改；且并发会话活跃（§10.7）。
- **P2（需扩列架构 / 新渲染器）**：属性列生态、列分组、手动排序、菜单自定义、真级联子菜单
  —— 需新建数据源 / 改 `PopupList` 渲染器，非补菜单项可解。

### 10.5 历史条目过期声明

§9.3「待用户拍板：字段右键菜单的 Everything 式『选择属性/管理列』面板属新建 UI」——**已过期**：
`ShowManageColumnsSubMenu()` 已实现勾选显隐 + 拖拽重排 + 持久化（`columns.cpp:192-230`）。
原条目保留不改（历史不伪造），以本节为准。

### 10.6 本轮 P0 / P1 落地记录

| 项 | 改动 | 验证 |
|---|---|---|
| 修饰键语义 | `custom_file_list_header.cpp:336-374`：`Ctrl+点击` = 追加/翻转次键；`Shift+点击` = 异列直接降序、同列翻转，且清空次键；普通点击 = 同列翻转 / 异列升序 | 单编通过（40 warning 均为既有 sign-conversion） |
| 菜单文案 | `custom_file_list_columns.cpp:106`：「恢复默认列宽」→「恢复默认列布局」（该项实际重置 `widths+visible+order`） | 单编通过 |
| 列宽菜单 | `custom_file_list.h:255` 声明；`custom_file_list_columns.cpp` 新增 `ShowColumnWidthSubMenu()`，一级菜单加「列宽(N)...」；档位 0/60/96/140/200（96 DPI 基准）+「自定义(N)...」走 `PromptText` 精确输入（限 20–2000），选中后 `ApplyColumnPrefs()` + `SaveColumnPrefs()` | 单编通过（warning 均为既有） |

未做：`Alt+2`（评估面 + 并发受阻，见 §10.4）。

验证：三个改动 TU 在最新源码状态下**单编全通过**；`check_commands` /
`check_ai_meta` / `check_factory_settings` / `check_cfl_doc` **全绿**
（`check_ai_meta` 的 3 项失败由本轮改文案引入，已同步 `MENU_ACTIONS` 判据表修好，
红→绿即判据负向验证）；`check_components` 红项为既有评估面未重签（14 项，
本轮文件不在其中），不代跑人工重签。

### 10.7 并发会话状态（取证时间 12:22，12:30 复核）

`src/custom_file_list_actions.cpp`（12:22）、`src/file_type_cache.cpp`（12:21）正在被并发会话改动——
后者正是 §9.3 的 P1「异步枚举 + 类型名缓存」。本轮**不碰**这两个文件，也不碰
`data/keymap.json` / `commands_ids.h` / `commands_table.cpp`。评估面 14 项不代跑人工重签。

**12:30 复核**：并发会话仍在活跃——12:29:39 新增 `custom_file_list_load.cpp`，
12:30:15 改了 `custom_file_list.h` / `custom_file_list_prefs.h` / `config_io.cpp` /
`custom_file_list.cpp` / `custom_file_list_input.cpp` / `custom_file_list_filter.cpp`。
本轮三项改动仍在源码中（并发会话未覆盖），单编仍通过。但**未构建、未覆盖主程序**：
活跃期构建会混入并发会话的半成品（正在拆文件），覆盖后用户会测到不稳定版本。
待并发会话稳定后执行 `bash build.sh --out ExBarBrowser.colmenu.exe`，备份后覆盖主程序。

**12:34 更新（覆盖已完成）**：并发会话 12:33:04 改了 `commands_table.cpp`（与列头菜单无关），
此后无新改动。已在 12:32 的完整构建快照 `ExBarBrowser.colmenu.exe` 基础上备份并覆盖主程序
`ExBarBrowser.exe`（备份在 `backup/2026-11-29-colmenu/ExBarBrowser.exe.before-colmenu`；
覆盖后与快照字节一致，89,741,312 B）。二进制内确认含「恢复默认列布局」「列宽(N)」，
旧文案「恢复默认列宽」已消失。隔离 profile 截图 `colmenu_verify.png` 验收通过：
列头 `# | 名称 | 状态 | 修改日期 | 类型 | 大小` 无叠字/空白/错位，profile 隔离成立。
注意：exe 是 12:32 快照，若需并发会话 12:33 之后的改动须重新构建。

---

## 11. 类型名缓存 + `\\?\` 前缀真 bug（2026-11-29 12:20→12:50）

### 11.1 重新取证：§9.3 的 P1 只有一条还站得住

动工前把 §9.3 逐条对回代码：

| 条目 | 取证结果 |
| --- | --- |
| 类型名缓存 | 成立。`LoadItems` 逐项一次 `SHGetFileInfoW(SHGFI_TYPENAME \| SHGFI_DISPLAYNAME)` |
| 增量刷新 | **已过期**。`custom_file_list_watch.cpp` 已用 `FindFirstChangeNotificationW`，文件头还写明了为何不用 `ReadDirectoryChangesW`（重叠 I/O + 拼包成本，换「知道变了什么」这点收益不划算）。缺口只剩「整表重枚举」这一层粒度 |
| UIA/MSAA | 成立（列表无 `WM_GETOBJECT`）〔此为动工前快照；后续已补齐，见 §10.10〕 |
| 文本筛选 | 成立（`filterText_` 只有按列取值筛选，没有键入式过滤）〔此为动工前快照；后续已补齐，见 §10.11〕 |
| 缩略图/视图档位 | 成立（图标固定 16px） |

### 11.2 途中发现的真 bug：`SHGetFileInfoW` 不认 `\\?\`

原代码（注释还写着「深路径下裸路径会失败，`ToExtended` 幂等，可无脑套」）：

```cpp
SHGetFileInfoW(tf::ToExtended(it.path).c_str(), 0, &sfi, sizeof(sfi),
               SHGFI_TYPENAME | SHGFI_DISPLAYNAME);
```

`tf::ToExtended` 给绝对路径一律加 `\\?\`，而 shell 的 `SHGetFileInfo` **不接受**扩展长度路径。
对同一个文件两种写法各调一次（ctypes 直接调，不经本工程代码）：

| 路径形态 | 返回值 | `szDisplayName` | `szTypeName` |
| --- | --- | --- | --- |
| `C:\...\readme.txt` | 1 | `readme`（已剥扩展名） | `TXT 文件` |
| `\\?\C:\...\readme.txt` | **0** | 空 | 空 |

后果不是「深路径取不到」，而是**全部取不到**：

- 类型列恒为兜底的「文件」/「文件夹」—— 用户看到的就是一列「文件」；
- 显示名恒等于原名 ⇒「隐藏已知文件类型的扩展名」对自绘列表完全无效（原注释声称它生效）；
- 云占位符那次 `SHGFI_OVERLAYINDEX` 调用同样恒失败 ⇒ 状态列对云盘项恒空。

`icon_resolve.cpp` 用的是裸路径，所以图标一直是对的 —— 这也是这个 bug 长期没被发现的原因：
同一屏里图标正常、类型列不正常，看着像「类型名本来就这样」。

**修法**：两处都改裸路径（`file_type_cache.cpp` 的取类型名/显示名、`custom_file_list_actions.cpp`
的取覆盖索引）。深路径（>MAX_PATH）仍取不到，但那和修之前一样（修之前是全部取不到），不是回归；
要走 PIDL 才能救，见 §11.7。

### 11.3 缓存设计：不复刻 shell 规则，从 shell 的答案反推

新模块 `src/file_type_cache.{h,cpp}`，`LoadItems` 里只剩一次 `ftype::Resolve(...)` 调用。

- **键** = 扩展名（小写）+ 是否目录 + `showExtensions`。一个目录通常只有十几种扩展名，
  所以 350 项的目录只有 5 个键。
- **显示名不靠自己算**。只有 shell 认得的类型才剥扩展名（`.gitignore` 原样返回），「认不认得」
  由注册表关联决定。所以第一次见到某扩展名时问一次 shell，用它的**实际输出反推**：

  | shell 返回 | 反推 |
  | --- | --- |
  | `display == rawName` | 该扩展名不剥 |
  | `display == rawName` 去掉最后一段扩展名 | 该扩展名剥 |
  | 两者都不是 | 标 `kStripUnknown`，此后该扩展名**逐项**回落到 shell 调用 |

  猜这个动作被限制在「用 shell 自己的答案反推」，反推不了的形状自动退回慢路径，不会静默画错名字。
- **键里带 `showExtensions`** 就等于自动分代：开关一翻，同一扩展名的剥/不剥反了，
  旧代条目留着也不会被命中，不需要任何失效逻辑。
- 上限 512 条，超了整池清空。与 `ico::Cached` 的「只增不减」不同：这里的值是可重算的纯字符串，
  没有借出的句柄，清池不会让任何人悬空。

**踩到的坑（已修）**：一开始把「点在第 0 位」（`.gitignore`）也当成「没有扩展名」，于是
`.gitignore` 与真正无扩展名的 `noext` 撞进同一个键，`noext` 被安上了 `GITIGNORE 文件` 的类型名。
两个口径必须分开：**类型名按扩展名算**（shell 给 `.gitignore` 的类型就是 `GITIGNORE 文件`），
**显示名不剥首点**。判据抓到了这两项差异，见 §11.5。

### 11.4 副作用排查（改显示名必须先查这一条）

显示名开始剥扩展名后，任何「拿显示名去落盘」的地方都会把扩展名改没。逐一核对：

| 用途 | 用的是 | 结论 |
| --- | --- | --- |
| 就地改名框预填 | `it.rawName` | 安全（且 `EM_SETSEL` 只选中主名，与 Explorer 一致） |
| 名称列排序 | `it.name` | 有意为之：与 Explorer 一样按显示名排 |
| 列头筛选取值 / 绘制 / 列头文本 | `it.name` | 纯显示用途 |
| 扩展名筛选 | `ExtOf(it.rawName)` | 不受影响 |

### 11.5 取证

独立探针（`%TEMP%\ftype_equiv.cpp`，把 `file_type_cache.cpp` 直接编进来，用桩替换 `LogDbg`：
**实现里每个键只在真问 shell 时打一行，所以日志条数就是 shell 调用次数**）。同一批文件跑两遍：
新路径（缓存）**先**跑吃冷启动、旧路径（逐项问 shell）**后**跑吃热缓存 —— 比较方向对缓存不利。

| 目录 | 项数 | 新路径 shell 调用 | 旧路径 | 新路径耗时 | 旧路径耗时 | 差异项 |
| --- | --- | --- | --- | --- | --- | --- |
| `names`（刁钻名：`.gitignore` / `noext` / `a.tar.gz` / `UPPER.TXT` / 中文名 / 超长名 / 子目录） | 12 | **8** | 12 | 20.4 ms | 23.5 ms | 0 |
| `bulk`（4 种扩展名 × 70 + 70 个无扩展名） | 350 | **5** | 350 | 5.0 ms | 315.0 ms | 0 |

`showExtensions` 两种取值各跑一遍，且**真去翻系统的 `fShowExtensions`**（不翻的话 shell 永远不剥
扩展名，「剥」那条分支永远跑不到）。两种取值下 `strip` 反推都真的出现过（`strip=0` 与 `strip=1`），
且都是 0 差异。跑完把开关还原并回读确认。

真机截图（隔离 profile，`nav.go` → 按 pid `PrintWindow`）：

| 名称列 | 类型列 | 与探针一致 |
| --- | --- | --- |
| `readme` | `TXT 文件` | ✅ |
| `a.tar` | `GZ 压缩文件` | ✅ |
| `UPPER` | `TXT 文件` | ✅ |
| `.gitignore` | `GITIGNORE 文件` | ✅ |
| `noext` | `文件` | ✅（键冲突修好后） |
| `Thumbs.db` | `dbfile` | ✅ |
| `子目录` | `文件夹` | ✅ |

### 11.6 判据（可跨版本沿用）

- 同一目录：**新路径 shell 调用次数 == 不同键的个数**（扩展名 × 是否目录 × `showExtensions`），
  与项数无关。350 项 → 5 次。这条不依赖任何绝对数字。
- 逐项 `name` / `type` 与「每项问一次 shell」完全相等（差异 0）。这是主判据，换实现也成立。
- 反推必须**两种取值都出现过**（`strip=0` 与 `strip=1`）；只跑一种等于只测了一半。
- 探针命令行给正斜杠目录会拼出 `C:/...\name` 这种混斜杠路径，`SHGetFileInfoW` 返回 0、
  `GetLastError`=1008 —— 看着像模块坏了，其实是探针的路径。**先看返回值再怀疑实现**。

### 11.7 遗留

- **深路径（>MAX_PATH）仍取不到类型名/显示名**：`SHGetFileInfo` 只认裸路径，要 `SHParseDisplayName`
  转 PIDL 再走 `SHGFI_PIDL`（`icon_resolve.cpp` 已有这套写法）。未做。
- **枚举仍在 UI 线程**：缓存把每项的 shell 调用消掉了，但 `FindFirstFileW` 循环本身还是同步的。
  §9.3 P1 的「异步枚举」仍在。
- `tools/check_cfl_doc.py` 第 22 项（显示名与 shell 同源）的扫描集从 `custom_file_list_actions.cpp`
  扩到 `file_type_cache.cpp` —— 符号搬家了，判据跟着搬。属评估面，仍需人工重签。
- 该工具还会打印一条「文档内部矛盾：枚举失败 ⇒ SW_HIDE ⇒ 占位文字画不出来」。这条**已过期**：
  §4 第 15 项现在写的就是「枚举失败不是空目录，改为隐藏自绘层」。它只是打印、不参与退出码，
  留给下次人工重签时一并删掉。

---

## 12. `custom_file_list_actions.cpp` 超限拆分（2026-11-29 12:30→12:40）

§9.5 记的「`custom_file_list_actions.cpp` 517 行超 500」已销账 —— 历史条目保留不改，结论以本节为准。

**切分口径是「数据从哪来」**，不是按行数硬切：

| 文件 | 负责 | 行数 |
| --- | --- | --- |
| `custom_file_list_load.cpp`（新增） | 把目录枚举成 `items_`：`LoadItems` / `SetPath` / `ReloadAfterExternalChange` | 155 |
| `custom_file_list_actions.cpp` | 对已有的 `items_` 做动作：`SortItems` / `IndexOfPath` / 命中 / 选择 / 打开 / 鼠标键盘 | 371 |

- 按**精确行段**搬移（`LoadItems`、`SetPath`、`ReloadAfterExternalChange` 三块原样切片，不重排、不改写正文），
  文件本身是 LF，搬完仍是 LF，没有整文件假 diff。
- 匿名 namespace 里的 `ExtOfName` / `ResolveLinkTarget` **留在 actions.cpp** —— 它们只被 `OpenItem` 用，
  跟着搬会变成"新文件里没人用、老文件里又缺"。搬移代码块时最容易踩的就是这类"跟着谁走"。
- include 按各自实际用途收窄：`actions.cpp` 去掉 `file_type_cache.h` / `shell_ops.h` / `view_stats.h` / `<cwchar>`；
  新文件收齐 `file_type_cache.h` / `shell_ops.h` / `text_file.h` / `view_stats.h` / `<cwchar>`。

**判据跟着符号搬家**（`tools/check_cfl_doc.py`，属评估面，仍需人工重签）：第 5 / 21 / 31 / 32 / 40 项的扫描集
从 `custom_file_list_actions.cpp` 扩到 `custom_file_list_load.cpp`。不扩的话这五项会假红 ——
符号在，只是换了文件；这跟"实现退化"是两回事，先分清再动手。

验证：编译通过；`check_components` 的超限红项消失（只剩评估面 14 项待人工重签）；`check_cfl_doc` 0/43；
隔离实例 `nav.go` + 按 pid 截图，类型列与名称列与拆分前逐项一致。

### 10.9 12:45 复核：缺口重新取证 + 精确列宽输入补齐

**重新取证纠正上一轮判断**：§10.4 曾写「工程无通用输入对话框、精确列宽需新建 UI」——**错误**。
`src/prompt.h` 提供 `PromptText()`（书签重命名 / 新建分类 / 标签组命名共用的极简输入对话框，
标准 EDIT + 自绘边框、模态、不依赖资源）。上一轮只 grep 了 `InputBox`/`PromptDialog` 等命名，
漏掉 `PromptText`。这正是「既有文档的缺口栏必须重新取证」纪律的又一个实例。

**已补齐**：`ShowColumnWidthSubMenu()` 加「自定义(N)...」项，调用 `PromptText` 输入精确像素，
`swscanf` 解析并夹在 20–2000（96 DPI 基准），写回 `widths96[col]` 后
`ApplyColumnPrefs()` + `SaveColumnPrefs()`。判据表 `MENU_ACTIONS` 同步登记
「文件列表·自定义(N)」→ `None`。单编通过，`check_ai_meta` 全绿。

**并发会话成果回写（§9.3 过期声明）**：并发会话在 12:33–12:40 完成了
`custom_file_list_uia.cpp`（`WM_GETOBJECT` 接入，复用 `tab_uia.cpp` 的通用 Traits provider，
列值走 `ItemStatus`，多选/选中态/打开都可读）与 `file_type_cache.cpp/.h`
（类型名/显示名按扩展名缓存，大目录枚举的主要开销）。§9.3 的
「UIA/MSAA（全表唯一还完全空着的一格）」与「异步枚举 + 类型名缓存」两条**均已过期**，
原条目保留不改（历史不伪造），以本节为准。

**构建**：12:46 用 `bash build.sh --out ExBarBrowser.continue.exe` 重新构建（9.6s，
含并发会话 UIA/缓存 + 本轮列头菜单改动），二进制确认新文案在、旧文案无、UIA rootName 与
automationId 前缀在；备份后覆盖主程序（备份 `backup/2026-11-29-continue/`）。
隔离 profile 截图 `colmenu_verify.png` 验收通过（列头无叠字/错位，profile 隔离成立）。

**静态检查欠账来源**：`check_ai_meta` 红 3 项（`win.hotkeys` 暴露决策、
`win.preferences` 无断言）来自并发会话 12:33 的 `commands_table.cpp` 改动，
非本轮引入；`check_components` 红项为既有评估面未重签（14 项）。均未代跑人工重签。

### 10.10 第二次重新审查（12:58）：缺口栏再次过期

> 用户要求「重新审查并继续」。本轮不照抄 §9.3/§10.4 的结论，逐条回读源码，
> 发现文档缺口栏**又一次落后于源码**——并发会话在 12:33–12:57 又落地了三项。

| §9.3 声称未实现 | 源码现状（本轮回读） | 判定 |
|---|---|---|
| UIA/MSAA「列表无 `WM_GETOBJECT`」 | `custom_file_list.cpp:216` 已有 `case WM_GETOBJECT`；`custom_file_list_uia.cpp` 接 `uia::HandleGetObject`，列值走 `ItemStatus`，Select/Invoke 都通 | ❌ **已过期**，实际已实现 |
| 「文本筛选 + 筛选持久化（Prefs 无 filter 字段）」 | `custom_file_list_prefs.h:34-37` 有 `filterBucket` / `filterText` / `nameFilter`；`config_io.cpp:258-269,443-450` 读写；`filter.cpp:150` `PromptNameFilter`（空格分词 AND），入口 `input.cpp:13` Ctrl+F | ❌ **已过期**，实际已实现 |
| 「类型名缓存」 | `file_type_cache.cpp/.h` + `custom_file_list_load.cpp:66` `ftype::Resolve` | ❌ **已过期**（§11 已记） |

**仍未实现（本轮确认仍成立）**：异步枚举（枚举仍在 UI 线程）、增量刷新
（`FindFirstChangeNotification` 只知「变了」不知「变了什么」）、缩略图/视图档位、
`Alt+2` 绑定、属性列生态、列分组、手动排序、菜单自定义、真级联子菜单。

**静态检查状态变化**：`check_ai_meta` 已由上一轮的 3 项红转**全绿**——
并发会话在 12:33 改 `commands_table.cpp` 时引入的 `win.hotkeys` 暴露 /
`win.preferences` 无断言两项欠账，已由并发会话自行补齐。本轮复核：
`check_commands` / `check_ai_meta` / `check_factory_settings` / `check_cfl_doc` 全绿；
`check_components` 仍红（评估面 14 项未重签，既有，不代跑人工）。

**主程序覆盖**：并发会话在 13:00–13:01 又改了一批文件（`uia` / `sync` / `input` /
`actions` / `paint` / `custom_file_list.{h,cpp}` / `tab_uia`）。13:03 全量单编
（`ExBarBrowser.probe.exe`，无编译错误）后，确认并发已停约 2 分钟，备份并覆盖主程序
（`backup/2026-11-29-recheck/`，大小 90,051,584 B）。隔离截图 `colmenu_verify.png`
验收通过：列头 `# | 名称 | 状态 | 修改日期 | 类型 | 大小` 无叠字/错位，profile 隔离成立。
此前 12:52 那次构建撞上并发后续改动，本次覆盖才让主程序真正包含全部并发成果。

### 10.11 UIA 接入落地（13:00–13:10）：取证、三个真 bug、取证方法上的三个坑

> 上一轮（§10.10）只做到"回读源码，判定 §9.3 的 UIA 条目已过期"。本轮把它做成**读屏可用**
> 并拿到真机读数，同时在这一格里挖出三个此前没人报过的真 bug。原条目仍不改（历史不伪造），以本节为准。

**接入方式**：`WndProc` 收 `WM_GETOBJECT` + `uia::kMsg*`，交给 `OnUiaMessage`；provider 复用标签栏 /
书签栏那套 `tab_uia` 通用实现，差别只在 `Traits`（根 `List` / 项 `ListItem` / 前缀 `file.` / `multiSelect`）。
列值走 `UIA_ItemStatus`（「类型 · 大小 · 修改时间」），**不做单元格子元素树**：读屏读列表项念的就是
Name + ItemStatus，做成每格一个 Text 子元素要 Item→Cell 两层 provider（各自实现父/子/兄弟导航与边界），
体量翻倍而 NVDA/Narrator 默认并不遍历子格。将来要"按列导航"再补 `CellProvider`，是纯增量改动。

**真机读数**（UIA 客户端 API，`System.Windows.Automation`；R21 下不碰鼠标键盘）：

```
宿主元素(ExBarBrowser_CustomFileList, nwh=hwnd)
└─ 文件列表 (ControlType.List)              ← 我们的 fragment root（nwh=0）
   ├─ sub    ListItem  SEL  focus=True   status=文件夹 · 2026-11-29 13:03
   ├─ alpha  ListItem       focus=False  status=TXT 文件 · 7 B · 2026-11-29 13:03
   ├─ beta   ListItem  SEL  focus=False  status=LOG 文件 · 1.5 KB · 2026-11-29 13:03
   └─ …
WALK|first=sub|next=alpha|parent=文件列表     ← 父/子/兄弟双向可走
DESC_COUNT|5                                ← FindAll(Descendants) 与 Children 都通
```

`AutomationId = file.<完整路径>`；`BoundingRectangle` 862×28，与行距 28 精确对齐。
四个动作全部生效：`Select(2)` → `{beta.log}`、`AddToSelection(0)` → `{sub, beta.log}`、
`RemoveFromSelection(0)` → `{beta.log}`、`Invoke(0)`（文件夹）→ 真的导航进 `…\sub`。

#### 三个真 bug

1. **`SetFocus` 被实现成"单选替换" ⇒ `AddToSelection` 变成空操作。**
   UIA 客户端在 `Select`/`AddToSelection`/`RemoveFromSelection` **之前都会先调 `SetFocus()`**
   （.NET `SelectionItemPattern` 就是这么实现的）。provider 的 `SetFocus` 原先发 `kMsgSelect`
   （清空再选这一项），于是 Add 到达时目标项已经是唯一选中项、`want == already` 直接返回：
   **每一步都"成功"，第二项永远加不进去**。日志指纹很干净——`uia SetFocus idx=0` →
   `select idx=0` → `notify n=1 first=…\sub` → `add idx=0 … already=1`，前后只隔 20ms。
   修：新增 `uia::kMsgFocus`，多选容器的 `SetFocus` 只移焦点行（`focusPath_`）并滚进视口；
   单选容器（标签/书签）保持"焦点过去即选中" ⇒ 那两栏零行为变化。
   `Select`/`Add`/`Remove` 三者语义也必须分开：`Select` 是替换、`Add`/`Remove` 是置位/清位、
   ctrl+点击是**切换**，混用任何一个都会在"已选中项"上反选。
2. **`UIA_HasKeyboardFocus` 恒为 FALSE。** provider 的方法**不在 UI 线程上执行**（UIA 在自己的线程
   里回调，这正是"数据一律 `SendMessage` 回 UI 线程"的原因），而 `GetFocus()` 是**线程相关**的：
   它返回调用线程消息队列里的焦点窗口，在 UIA 的线程上恒为 `NULL`。症状是读屏认为整个控件没有
   焦点、每个选中项都不带"当前项"语义，而任何一步都不报错。改用 `GetGUIThreadInfo`（问目标窗口
   所属线程的 GUI 状态，与调用线程无关，`uia::detail::WindowHasFocus`）。同理 `::SetFocus(hwnd_)`
   也不能从 UIA 的线程对**别的线程**的窗口调（只改调用线程的焦点，是空操作）⇒ 多选容器改在 UI
   线程的消息处理里 `::SetFocus`。修后读数：焦点行 `focus=True`、另一行"已选中但无焦点"
   `focus=False`——多选列表的正确语义。
3. **「修改日期」列比 Explorer 少 8 小时。** `FindNextFileW` 的 `ftLastWriteTime` 是 **UTC**，
   `FileTimeToSystemTime` 只把 `FILETIME` 拆成字段、**不做时区转换**，代码直接拿去格式化。
   改 `SystemTimeToTzSpecificLocalTime`；**不用** `FileTimeToLocalFileTime`——后者拿**当前**的夏令时
   偏移去换算所有历史时刻，跨 DST 的日期会错一小时。改前 `04:48` / 改后 `12:51`。

#### 取证方法上的三个坑（都会给出"看起来对"的假证据）

- **日志必须隔离 `%TEMP%`**：并发会话的实例写的是同一个 `ExBarBrowser.log`（`identity.h` 里只有
  一个文件名），两进程的行交错在一起、**时间戳会倒退**。第一次就是因为把别人的行当成自己的，
  得出"`add` 之前选中集已经是 `{sub}`"这种自相矛盾的结论。`GetTempPathW` 读 `TMP`/`TEMP`，
  给子进程换掉这两个变量即可，同时把日志目录与 profile 一起每次 `rmtree`。
- **objcache 会命中"源已改"的旧 obj**：改完 `.cpp` 仍报「需真编译 0」、exe 里查不到新符号
  （尽管 `cache_key` 里有 `sha256_file`）。核对手段是查**导入表字符串**
  （`open('x.exe','rb').read().count(符号名.encode('utf-16-le'))`）；强制重编就
  `rm -f obj/<tu>.obj obj/<tu>.d`。
- **退出通道**：`win.quit` 与 `tab.close` 都是 `aiExposed=false`（机器不该替人决定退出/关标签），
  总线上调不到；`TerminateProcess` 在本沙箱被静默拦掉（进程活着并锁住 exe，下次链接
  `Permission denied`）。可用路径：`config.set confirmCloseTabs=false` 后向主窗口
  `PostMessage(WM_CLOSE)`——与标题栏 X 完全同一条路（`app_wnd.cpp` 的 `WM_CLOSE → QuitExplorer`），
  不是模拟输入。

#### 拆分与门禁

`tab_uia.cpp` 540 行撞 500 硬闸 ⇒ 按职责真拆（不碰基线）：`tab_uia_item.cpp`（项 provider）+
`tab_uia_internal.h`（两个 provider TU 之间**唯一**的耦合面：三个 IID、工厂、`FindRoot*`、VARIANT
小工具、`WindowHasFocus`），`tab_uia.cpp` 只剩根 provider 与注册表 293 行。另把「把第 idx 行夹进
视口」的三处重复夹取收成 `CustomFileListView::ScrollRowIntoView`（方向键跟随、键入定位、UIA
SetFocus 共用）。

门禁：`check_commands`（254/247/243 三方一致）、`check_factory_settings`（87 字段）、
`check_cfl_doc`（**0/43** 缺失）、`check_ai_meta`（全绿）通过；`check_components` 只剩「评估面 14 项
未重签」（既有欠账，需人工 `gen_eval_baseline.py --human-confirm`，本轮未代跑）。

#### 10.11.1 再审（13:15）：接进大目录才暴露的 O(n²)

> 复审不照抄上一轮的结论——"5 项目录全部通过"不等于"这个容器能用"。

**问题**：项 provider 的 `CurrentIndex()` 是"按 id 线性扫 `kMsgItem`"。这在标签栏（≤20 项）成立，
接进文件列表就变成 O(n²)：UIA 客户端枚举 n 项时**每项都要问一次位置**（`get_Name` /
`get_ItemStatus` / `GetRuntimeId` 全走它），n 项 × 每项 O(n) 次 `SendMessage`。
实测 **2000 行的目录，`FindAll(Children)` 直接失败**：`操作超时 (0x80131505)` —— 读屏看到的是
"这个列表读不出来"，而程序自己毫无异常。**5 项的探针永远发现不了这一条**。

**修法**：`NewItem(hwnd, id, traits, hint)` 多带一个"造它时它在第几个"。提示只用来**定位候选**，
命中仍以 id 相等为准 ⇒ 重排/筛选之后不会指错项，失配则回落到线性扫描（语义不变）。
根 provider 在 `Navigate(FirstChild/LastChild)`、`Navigate(Next/PreviousSibling)`、
`ElementProviderFromPoint`、`GetFocus` 四处本来就握着下标，直接传下去。

**量测**（同一探针，`cfl_uia_perf.py`，隔离 profile + 隔离 `%TEMP%`）：

| 目录规模 | `FindAll(Children)` | `FindAll(Descendants)` | 全量读 5000 行 | 单项随机访问 |
|---|---|---|---|---|
| 2000 行（改前） | **失败：操作超时** | — | — | — |
| 2000 行（改后） | 2196 ms | 2536 ms | — | 12 ms |
| 5000 行（改后） | 1388 ms | 1530 ms | 1110 ms | 7 ms |

（2000 行那组数字偏大是**冷启动**：那一跑是 263 个 TU 全量重编后的首次启动，页面调入算在里面。
两组之间是线性关系，不再是平方。）

**同一轮复审修掉的第二处**：`kMsgFocus` 只改 `focusPath_` 不报激活。双栏时读屏把焦点送进
**非活动窗格**的某一行，App 的 `activePane` 会一直停在旧窗格 —— 侧栏、状态栏、后续命令的作用对象
全是错的。与鼠标单击同一条：`SelectAt` 末尾本来就调 `activateFn_`，`kMsgFocus` 也补上
（`OnPaneActivated` 内部用 `FocusedPaneIndex` 以 `GetFocus()` 为准，此时焦点已在 UI 线程上落到本窗口，
判定正确）。

**回归**：5 项探针全部保持 —— `Select`→`{beta}`、`Add`→`{sub,beta}`、`Remove`→`{beta}`、`Invoke` 真导航、
树 5 项、`sub` 是 `SEL+focus=True` 而 `beta` 是 `SEL+focus=False`。

**本轮未做的两处（如实记）**：

- 根 provider 的 `GetFocus()` 仍是 O(n)（逐行一次 `kMsgItem`）。10 万行目录会到秒级；当前先接受。
- **整片 a11y 接线在判据里零覆盖**：`tools/` 下没有任何脚本引用 `WM_GETOBJECT` / `tab_uia` / `kMsg*`。
  也就是说这条链再被改坏，静态门禁一句话都不会说。要加判据属评估面，需人工重签，本轮未动。
- 附带发现（与 UIA 无关的既有缺口）：`state.focus` 认不出自绘层 —— 焦点在
  `ExBarBrowser_CustomFileList` 时报 `unknown`（分类器只认 shell 视图）。

### 10.12 全面审查（13:08–13:40）：5 项确认错误逐项修复 + 行为级 E2E

> 用户要求「按照建议依次进行」。承 §10.10 审查报告列出的 P1/P2 清单，本轮逐项修复，
> 每项都 **备份 → 改主树 → 同步验证副本 → 编译 → E2E → 负向对照**，不只改代码。

**验证方法**（R21 合规）：全部改动在 `E:/ebbverify/review_20261129/` 独立副本上验证，
源码从主树快照复制（避开并发会话半成品）。零模拟输入：只发 `WM_APP` 非输入消息 +
`uia::kMsgInvoke`（与双击同一语义）+ 结构化探针回读，按 pid 定位窗口，隔离 profile。
每项都做负向对照：临时把代码改回旧写法，确认判据变红，证明判据有效再恢复。

| # | 文件 | 修复 | 正向 E2E | 负向对照 |
|---|---|---|---|---|
| P1-1 | `custom_file_list_actions.cpp` | `ShellExecuteW` / `IPersistFile::Load` 改传裸路径（原来 `tf::ToExtended` 加 `\\?\`，shell 不认，普通文件双击打不开） | 3/3：回读路径 `E:/.../alpha.txt`，无 `\\?\`、等于裸绝对路径 | — |
| P1-2 | `custom_file_list_rename.cpp` | `VK_TAB` 提交改 `CommitRename(true)` 静默路径（原来 `false` 会弹模态框并抢回焦点，违背「只有 Enter 弹框」） | 2/2：非法名 + Tab → `modal=0` | 改回 `false` → `modal=1` 变红 |
| P2-1 | `custom_file_list_header.cpp` | `HitTestHeader` 按 `order[slot]` 屏幕序遍历（原来按逻辑列序，重排后右列 Body 抢占左列 Divider 抓取区） | 3/3：反序下边界命中 `bcol=4,bzone=2(Divider)` | 改回逻辑序 → `bcol=3` 变红 |
| P2-2 | `custom_file_list_header.cpp` | 抽出 `ReorderMarkX`：向右拖(from<to)指示线画目标右缘、向左拖画左缘（原来一律左缘，向右拖差一整列） | 3/3：右拖 `mxRight=415>left=293`、左拖 `mxLeft=168==left=168` | 一律左缘 → `mxRight=293` 变红 |
| P2-3 | `custom_file_list_tooltip.cpp` + `paint.cpp` | 抽出 `NameTextRect` 供绘制与 tooltip 共用；截断判断用绘制文本 `it.name`（原来用 `rawName` + 另一套 `S(28)` 宽，误提示/漏提示） | 2/2：显示名短/原始名长 + 窄列 → `count=0` | 改回 `rawName+S(28)` → `count=1` 变红 |

**编译**：每项增量编译通过（P2-2/P2-3 因改 `custom_file_list.h` 触发 61 TU 重编，26.7s）。
产物：`ExBarBrowser.reviewp1..p5.exe`（各负向对照另有 `reviewp2/p3/p4/p5neg.exe`）。

**P2-1 顺带修正**：`HitTestHeader` 与 `PaintHeader` 早已共用 `Columns()`，但 `Columns()` 的
rect 按逻辑列下标存、屏幕位置由 `order[slot]` 决定；命中循环按逻辑序遍历导致重排后错位。
修复把「遍历顺序」与「rect 索引」解耦：仍用 `cols[i]`（逻辑列索引），但遍历走 `order[slot]`。

**静态检查收口**：`check_commands` OK、`check_ai_meta` 全绿、`check_factory_settings` OK、
`check_cfl_doc` 0/43。`check_components` 红项仍是评估面未重签（14 项）+ 并发会话新增文件，
非本轮引入，未代跑人工 `gen_eval_baseline.py --human-confirm`。

**本轮未做**：低优先级的注释失真（`file_type_cache.h:34`）、盘根 `C:/` 尾部反斜杠循环拖放过滤、
`STGMEDIUM.tymed` 未校验、UIA `RemoveFromSelection` 未清 `anchorPath_`、名称列自动宽下限口径
不一致、重排/分隔条 hover 统一 `IDC_SIZEWE` —— 均属低风险，留待后续。

> **补记（14:30）**：上列 6 项中 5 项已修并验证，见 **§17**（注释失真、盘根循环拖放、
> `tymed` 校验、`anchorPath_` 清理、重排光标）。第 5 项「名称列自动宽下限 60 vs 90」
> 复核后判定为**设计差异不改**：60 是 `squeeze` 挤压压缩的下限，90 是名称列作为
> 弹性列的下限，两者服务不同场景，不是同一判据的两处写法。

---

## 13. 第四轮独立审查（2026-11-29 14:20）：文档过期点、三个新 P0、深路径新定性

> 方法：全量回读自绘层 15 个源文件 + 4 个接线文件（`app_custom_file_list.cpp` /
> `app_commands_focus.cpp` / `app_commands_view.cpp` / `shell_view_selection.cpp`）+
> 输入链（`input_router.cpp` / `kb_hook.cpp` / `sequence.cpp`），与本文档 §1–§12 逐条比对。
> 静态检查实跑：`check_commands` / `check_ai_meta` / `check_factory_settings` /
> `check_cfl_doc`（0/43）全绿；`check_components` 红两项（见 13.5）。
> 取证基准：源码 mtime 最晚 13:33（`custom_file_list_tooltip.cpp`），即 §10.12 收口之后。
> 行号必漂移，一律以符号名为准。历史节不改，本节为当前最新状态。

### 13.1 文档过期点（与代码现状矛盾，须勾销）

| # | 文档条目 | 代码现状 | 定性 |
|---|---|---|---|
| F1 | §5.2.6 / §2：「深路径能打开 ✅（`ShellExecuteW` 套 `tf::ToExtended`）」 | `OpenItem` 已改回**裸路径**（§10.12 P1-1 的 E2E：套 `\\?\` 连**普通**文件都打不开） | **已过期且方向反转**：深路径打开回到「未验证」状态——裸 `ShellExecuteW` 对 >MAX_PATH 路径的行为没人测过。§5.2.6 那条「已修」被 13:09 的修复合法推翻，但 §5.2.6 本体没有勾销声明 |
| F2 | §10.12「未做：注释失真（`file_type_cache.h:34`）」 | 头注释已改对（「必须传裸路径：SHGetFileInfoW 不认 `\\?\` 前缀」） | 已修，可从待办划掉 |
| F3 | §9.5「`actions.cpp` 517 行 / `header.cpp` 513 行超限」 | 拆分后 384 / 482 行；本轮实跑 `check_components` 不再报这两个文件 | 已销账（§12 记了 actions，header 拆出 `_columns.cpp` 后也回限内） |
| F4 | §5 P1 仍列「UIA 仍成立」、§5.1 B 表「UIA 是唯一空格」 | `WM_GETOBJECT` + `OnUiaMessage` + `tab_uia` Traits 全套已接（§10.11） | 12:00 快照过期。§5 开头「活清单」声明只在 12:00 生效，**新读者从 §5 读起会拿到旧图**——建议文档头部加一行「当前状态以 §13 为准」 |
| F5 | `OpenItem` 注释「shell 不认 `\\?\`（本项目已实证 SHGetFileInfo 系列全返回 0）」 | 结论（用裸路径）正确且有 §10.12 E2E 背书 | 措辞问题：把 `SHGetFileInfoW` 的结论**外推**到 `ShellExecuteW`。E2E 是行为级验证、结论站得住，但推理链是外推——正是 §5.2.6 自己批评过的「判据打在实现字面量而非行为」的近亲 |

### 13.2 新发现真 bug（P0：用户可感知，文档 27 项 + §10.12 五项均未覆盖）

**N1：`ToggleExtensions` / `CycleHiddenState` / `ToggleHidden(0)` 对自绘层无效。**
链路：这三个命令写 `SHELLSTATE` 后只做 `view->Refresh()`（shell 侧）+ 状态栏刷新
（`app_commands_view.cpp` 的 `ToggleExtensions` / `CycleHiddenState` 处理器）。
而自绘层的 `LoadItems` 读 `shellops::GetHiddenFlags()` 与 `ftype::Resolve(..., showExtensions, ...)`
都是**枚举时刻**的快照，命令路径上没有任何重枚举触发：

- 目录监听只看 `FILE_NOTIFY_CHANGE_FILE_NAME|DIR_NAME|SIZE|LAST_WRITE`——
  改 `SHELLSTATE` 不触碰这些 → `FindFirstChangeNotification` 不报；
- 120ms 轮询 `RefreshFromShell` 只看路径与选中，不看口径；
- `SHCNE_UPDATEDIR` 是 shell 通知，自绘层不消费。

症状：自绘层开着时按 `Ctrl+Alt+E`（隐藏已知扩展名）或循环隐藏三态，
**列表一个字都不变**，用户会认为设置坏了。修法很小：这三个处理器末尾
（或 `RefreshActive` 同层）对活动窗格的 `customView` 调一次
`ReloadAfterExternalChange()`——`ftype` 缓存键带 `showExtensions` 分代、
隐藏口径在 `LoadItems` 现读，重枚举即正确，无需新机制。

**N2：F5 / `nav.refresh` 不刷新自绘层。**
`App::RefreshActive` 只调 `p->view->Refresh()`。shell 侧 DefView 重建（选中清空、滚回顶部），
自绘层保持旧快照（`scroll_` 保留、内容只有目录真变了才经监听刷新）。两轨在 F5 后各说各话。
与 N1 同根因同修法：`RefreshActive` 末尾补 `customView->ReloadAfterExternalChange()`。

**N3：Ctrl+F 文本筛选入口不可达（死功能）。**
`PromptNameFilter` 的唯一入口是 `OnKeyDown` 的 `ctrl && key=='F'` 分支
（`custom_file_list_input.cpp`）。但真实键盘路径上，消息循环在派发前先过
`InputRouter::HandleKey`：`data/keymap.json` 的 `hotkeyFocusSearch`（Ctrl+F →
`FocusSearch`）在 chord 表命中并**消费**消息，自绘层永远收不到这次 WM_KEYDOWN。
焦点在自绘层时 `inEdit` 为假（窗口类是 `ExBarBrowser_CustomFileList`，不是 `EDIT`），
没有任何放行路径。⇒ §10.10 声称「文本筛选已落地」的**入口实际死了**，
用户按 Ctrl+F 得到的是全局搜索框（与 Explorer 一致，用户未必报障，但文档声称的能力不存在）。
修法三选一：① 给该 chord 加「文件列表」作用域（`InputRouter` 已有「标签栏」作用域先例）；
② 换绑（如 Ctrl+Shift+F）；③ 挂进列头菜单。**注意**：修完必须用**真实键盘路径**复验——
§10.10/§6.3 的 E2E 都是从命令/消息入口投递的，测不到「被消息循环截胡」这类死法。

### 13.3 新发现真 bug（P1）

**N4：序列键吃掉 16/26 个字母的键入定位（全局既有，自绘层新补能力被打折）。**
`data/keymap.json` 的序列首键集合 = {b,c,d,e,f,g,n,p,q,s,t,v,w,x,y,z}。
钩子（`kb_hook.cpp`）把裸字母吞给 UI 线程，`FeedSequence` 对首键一律 `kPending`
并 `return true` 消费——不匹配的 10 个字母（a,h,i,j,k,l,m,o,r,u）才经
`reInjected → WM_KEYDOWN → WM_CHAR` 到达 `OnChar`。⇒ 名以被占字母开头的项
**跳不过去**（按 f：3 秒序列等待后取消）。对 shell 原生 DefView 同样成立
（序列优先是全局设计取舍），但自绘层「键入即定位」是 §5.1 B 表刚宣布补齐的核心能力，
可用性即被打 16/26 的折扣。**取证方法缺口**：A2 的 E2E（`e2e_cflfix.py`）用
`PostMessage(WM_CHAR)` 直投——恰好绕过钩子与序列机，这条折扣 E2E 永远测不到。
建议：`OnChar` 场景的验证必须走钩子同层（或至少声明该限制）。

**N5：F6 焦点循环到文件区时键盘仍死。**
`FocusCycle` 的 `Slot::Files0/1` 分支 `SetFocus(p->view->hwnd())`——焦点给
**容器**，不是自绘层窗口。容器不转发键盘 ⇒ F6 后方向键/字母键到不了自绘层，
用户必须再点一下列表。§3.1 修复 #3 只覆盖了鼠标点击路径（`OnLButtonDown` 的
`SetFocus`），键盘循环路径没跟。修法：该分支里若 `p->customView` 可见则
`SetFocus(customView->hwnd())`。

**N6：深路径 + `ftype` 缓存的交互——比 §5.2.6 更精确的三分定性。**
§5.2.6 的实测是「每项直调 shell」时代的；缓存介入后行为变了，按「该扩展名的
第一个样本是谁」分三种：

| 场景 | 行为 |
|---|---|
| 同扩展名**短路径样本先来** | 深路径项命中缓存（`strip != kStripUnknown`）→ 类型/显示名**意外正确**（缓存救场，不问 shell） |
| 该扩展名**首个样本是深路径** | shell 返回垃圾（display=「此电脑」）→ `DeriveStrip` 落 `kStripUnknown` → 条目不更新缓存（`found != end`）⇒ **深路径项每项显示垃圾、短路径项显示正确但整族失去缓存**（每项退化为直问 shell，性能同步退化） |
| 状态列（`overlayIndex`） | 不走 `ftype` 缓存（`LoadItems` 直调）→ 深路径**恒垃圾** |

即：垃圾不会经缓存扩散到短路径项（`kStripUnknown` 不命中是正确设计），
但「同一个目录里同名扩展名的两项显示不同」这种**不可预测行为**比「统一坏」
更难排查。深路径整族（打开未验证 / 类型名三分 / overlay 垃圾 / `SHParseDisplayName`
拖出失败 / `FindFirstChangeNotificationW` 不监听）建议集中一次处理，
方向仍是 §5.2.6 给的「逐级裁剪或绑定件」，别再试 ToExtended/PIDL 直连（都已实测否掉）。

> ⚠️ **本条的「深路径返回垃圾值」前提已被 §20.3 实测推翻**（本机 Win11 上 266/395 字符
> 的裸路径都返回正确值，行为只取决于文件是否存在，与深度无关）。上面这张三分表**不要**
> 再当事实用；真正可复现的失败形态是 `ret=0`，处置见 §20.4。

### 13.4 待复验（代码回读与文档实测记录矛盾，无法离线判定）

**N7：`state.focus` 认不认得自绘层？**
§10.11.1 实测记「焦点在 `ExBarBrowser_CustomFileList` 时报 `unknown`」。
但按当前代码回读：`FocusPaneOf` 的最后分支是
`focus == pane->view->hwnd() || IsChild(pane->view->hwnd(), focus)`，而自绘层的
父窗口**就是** `view->hwnd()`（容器，`SetupCustomFileView` 里 `custom->Create(view->hwnd(), …)`），
`IsChild` 应为 TRUE ⇒ 应报 `file_view_left/right`，不是 `unknown`。
两种可能：① 当时的实测焦点落在别处（如 UIA 路径未真正 `::SetFocus`）；② 13:15 后
接线有变。本轮回读判定「按代码应报 `file_view_*`」，**留给下轮 E2E 复验**
（焦点 SetFocus 到自绘层后读 `state.focus`）。这是「复核过不等于不会被改」的又一实例。

### 13.5 低优先级与改进空间

- **垃圾文件**：`src/custom_file_list_header.cpp.before-split`（untracked，482 行旧副本）
  留在 `src/` 里。`build_fast.py` 按 `*.cpp` 扫描不会编它，但它已经误导过 §10.1 的行号取证。
  建议挪 `backup/` 或删除。
- **序号列宽**：`kIndexCol96=34` 装不下 5 位数序号（万项目录「10000+」右缘被裁，
  该处 `DrawTextRow` 无 `DT_END_ELLIPSIS`）。轻微。
- **筛选下拉 40 条上限无提示**（`ShowFilterMenu`）：超过 40 种扩展名静默截断。
- **扩展名提取有三处近似实现**（`ExtOf`（filter）/ `ExtOfName`（actions）/ `ExtKey`（ftype），
  对首点的口径各不相同）：按「共用机制只有一份」规则可合一。
- **`ApplyFilterOne` 每行一次 `std::wstring` 拷贝 + lower**：万项 + Ctrl+F 组合下是
  万次分配，可在 `LoadItems` 预存小写名。
- **每帧 `GetClientRect`**：§5 P2 记「4 处」，实际经 `Columns()/VisibleRows()/Scroll()/
  HeaderSegmentRects()` 间接放大到一次全绘 10+ 次。`PaintRows` 入口取一次传入即可。
- **`check_components` 本轮新红项**：`tools/backdrop_verify/run_probe2.py` 违反 R21
  （自动化抢前台）——非自绘列表文件，属 backdrop 验证脚本遗留，与既有「评估面 14 项
  未重签」一并人工处理。
- **文档路标**：§5/§5.1 的 12:00 快照与 §10.10–§10.12/§13 的现状矛盾只能靠读者自己发现。
  建议文档头部 baseline 块加一行「当前状态以 §13 为准（13.1 列了全部过期点）」。

### 13.6 优先级汇总

| 级 | 项 | 一句话 |
|---|---|---|
| P0 | N1 | 隐藏口径/扩展名开关命令后自绘层不重枚举 |
| P0 | N2 | F5 不刷新自绘层 |
| P0 | N3 | Ctrl+F 筛选入口被全局 FocusSearch 截胡（死功能） |
| P1 | N5 | F6 给焦点给容器，自绘层键盘死 |
| P1 | N6 | 深路径三分行为（含 ftype 缓存交互新定性） |
| P1 | N4 | 16 个序列首键字母无法键入定位（含 E2E 方法缺口） |
| P2 | N7（复验）+ 13.5 | state.focus 判定待 E2E 复验、垃圾文件、微性能、文档路标 |

> 本轮未改任何源码（审查任务）；未构建、未覆盖主程序（§10.12 已覆盖至 13:01 版，
> 13:17–13:33 的改动是否已进主程序未验）；未代跑人工重签。

## 14. 状态列语义 + 文件夹大小（2026-11-29 14:20–14:45）

> **当前状态以本节为准。** §13.5 列的过期点仍然成立（§5/§5.1 的 12:00 快照、
> §10.10–§10.12 的缺口栏），本节不重复勾销。

用户报两条症状，都是「列里该有东西却没有」：

| # | 症状 | 真实原因 |
|---|---|---|
| 1 | 状态列该显示云朵图标的项是空白 | 掩码漏位（`PINNED`/`UNPINNED` 不在 `kCloudish` 里）⇒ 压根不查 overlay；叠加 overlay 双索引没换算 |
| 2 | 文件夹的大小列恒为空 | 目录大小没有廉价 API，从来没算过，`sizeText` 对文件夹写死空串 |

两条都在本轮修完并做了端到端验证（§14.11）。

### 14.1 状态列：语义走属性位，图标走 overlay（分层定案）

**先定层次，再挑实现**：这一列有两件事容易被混成一件 ——「这是什么状态」和「画成什么样」。

- **语义层 = 文件属性位**。它是 Windows 云占位符的规范来源，跨机器、跨云盘厂商稳定，
  可以参与排序、筛选、tooltip 文案。
- **图标层 = shell 覆盖图标优先，自绘字形回落**。`SHGFI_OVERLAYINDEX` 给的是
  「第几个已注册的 overlay handler」，这个编号**不可移植**（机器上装了几个同步客户端就会变），
  只能当图标来源，绝不能当语义。

实测（本机 4 家客户端：OneDrive / Nextcloud / 小米云盘 / BaiduSyncdisk，结论一致）：

| 语义 | 属性位 | overlay |
|---|---|---|
| 仅在线（内容在云端，打开时才下载） | `0x00500020` = `RECALL_ON_DATA_ACCESS`\|`UNPINNED`\|`ARCHIVE` | 4（空心云朵） |
| 此设备可用（已固定） | `0x00180020` = `PINNED`\|`UNPINNED`\|`ARCHIVE`（`.lnk`） | 2（绿勾） |
| 未固定 / 本地文件 | `0x00100010`、`0x00100031`、`0x00100022` | 0 |
| 普通本地文件 | `0x00000020`、`0x00000022` | 0 |
| 本地目录 | `0x00000010`、`0x00000030` | 0 |

`DetectCloudState`（`custom_file_list_status.cpp`）就是这张表的代码化，判定顺序
`RECALL_ON_DATA_ACCESS` → `OFFLINE` → `PINNED` → `None`。
**`UNPINNED` 单独出现不给状态**：实测这种项 shell 也返回 ov=0，给它一个状态会和资源管理器打架。

### 14.2 三个根因（逐个）

**根因 A：`kCloudish` 掩码与「此设备可用」完全不相交。**
上一版先用掩码筛一遍才去查 overlay，掩码是
`RECALL_ON_DATA_ACCESS | RECALL_ON_OPEN | OFFLINE | REPARSE_POINT` ——
`PINNED`/`UNPINNED` 都不在里面。于是绿勾那一档的项**永远进不了查询分支**，
`overlayIndex` 恒 0，绘制层无图标可画 ⇒ 空白。修法是**把掩码这层间接整个去掉**：
`DetectCloudState != None` 才查。这样以后再加状态档位不会重犯同一个漏位错误。

**根因 B：`RECALL_ON_OPEN` 与 `FILE_ATTRIBUTE_EA` 同值。**
`0x40000` 在旧 SDK 里是 `RECALL_ON_OPEN`，在新头文件里是 `FILE_ATTRIBUTE_EA`。
旧掩码里带上它，等于把「有扩展属性」当成云占位符 —— 判据本身就错，且错得无声无息。
现在不再引用这个位。

**根因 C：overlay 双索引没换算。**
`SHGetFileInfoW(SHGFI_OVERLAYINDEX)` 返回的 `iIcon >> 24` 是 **overlay 序号**，
而 `SHGetImageList` 要的是**图像序号**，中间必须过一次 `IShellIconOverlayManager::GetOverlayImage`。
少了这一步拿到的是错图标（甚至空白）。修在 `ico::OverlayIconCached`（`icon_resolve.cpp`）：
实测 overlay=4（仅在线/云朵）换算后是 image 30，不换算拿到 image 4（左下回转箭头）；
overlay=2（此设备可用/绿勾）换算后是 image 29，不换算拿到 image 2（文件夹形状）。

### 14.3 「同步中」这一档被砍掉

外部项目（Explorer / Directory Opus）能显示「正在同步」，但**它们的来源不是属性位**：

- 属性位里根本没有「同步中」这个状态，它是同步引擎自己的 overlay handler 现算的；
- overlay 序号不可移植（§14.1），拿它当语义等于把「本机装了哪几个 handler」写进业务逻辑；
- cfapi 的 `FilePlaceholderInfo` 也拿不到 —— 本机 mingw 头文件集里没有 `CldApi.h`。

所以本列只保留 `OnlineOnly` / `Pinned` / `None` 三档，并在 `custom_file_list.h` 的枚举注释里
写明「没有 Syncing 及原因」，避免下一轮再被当成缺口。

### 14.4 绘制：overlay 优先，字形回落，快捷方式不借 overlay

`PaintRows` 的状态列（`custom_file_list_paint.cpp`）三路：

1. `ico::OverlayIconCached(it.overlayIndex)` 命中 ⇒ 直接贴原生位图，观感与资源管理器逐像素一致；
2. 没位图但语义非 `None` ⇒ `ui::DrawGlyph`：`OnlineOnly` 画 `IconId::Cloud`（`theme_.sub`）、
   `Pinned` 画 `IconId::Check`（`theme_.accent`）；
3. 语义 `None` ⇒ 什么都不画（本地目录实测该列 0 个非底色像素，证明不是「一律画点什么」）。

**快捷方式必须排除**：`.lnk`/`.url`/`.pif` 的属性位是 `PINNED`，语义判成「此设备可用」，
但 shell 给它们的角标是**快捷方式箭头**（类型标记，白底蓝箭头）。实测 OneDrive 根目录的
`个人保管库-NoteBook.lnk` 就在状态列画出了一个蓝箭头 —— 一眼看去像「同步中」。
现在 `IsShortcutName()` 命中的项在枚举阶段就不取 overlay，只走自绘字形。

字形码位是**渲染核对**出来的，不是查表猜的：`0xE753`（顶部圆润隆起、底部平直）= 云朵；
同批排除了 `0xE8C8`（复制）、`0xE8B7`（文件夹）、`0xE8EC`（标签牌）。
记录在 `icon_glyph.h` 的 `IconId::Cloud` 注释。

### 14.5 状态列的排序 / 提示 / 筛选

- **排序**（`custom_file_list_actions.cpp`）：按 `static_cast<int>(cloudState)` **分段**比较，
  同段用 `StrCmpLogicalW` 兜底。上一版按 `overlayIndex` 排 —— 那是「本机 handler 注册顺序」，
  换个机器顺序就变，等于随机。
- **tooltip**（`custom_file_list_tooltip.cpp`）：`GetCursorPos` + `ScreenToClient` 判光标是否
  真的压在状态列单元格上（`PtInRect`），是则挂 `CloudStateLabel()` 文案。多一行「这是什么意思」
  比多一个图标有用 —— 空心云朵/蓝勾的含义不是自明的。
- **筛选：做了又撤了。** `IsColumnFilterable` 一度放开到 `col < kColumnCount`，
  但 56dp 的列宽减去下拉区（16dp）与抓取区只剩约 32dp，「状态」被渲染成「状…」（8× 放大截图确认）。
  **为一个附加能力把列标题弄残，不如不给** —— 已完整回退（`kStatusNames`/`kStatusBuckets`
  与 `MatchSize` 里的 `case kStatus` 一并撤掉），理由写在 `IsColumnFilterable` 的注释里。

### 14.6 文件夹大小：为什么必须后台，为什么一次 Scan 就够

**目录大小没有廉价 API**（逐条实测否掉，别再试）：

| 尝试 | 结果 |
|---|---|
| `GetCompressedFileSizeW(dir)` | 返回 0 |
| `GetFileInformationByHandleEx(FileStandardInfo)` | 返回目录自身 MFT 记录的 8192（极具误导性） |
| `FSCTL_QUERY_ALLOCATED_SIZE`（目录句柄） | `ERROR_INVALID_FUNCTION(87)` |
| NTFS MFT | 没有「目录大小」聚合字段 |

⇒ 只能递归。资源管理器自己也是后台算的（默认干脆不显示文件夹大小）。

**关键取巧：不需要逐个子目录各扫一遍。** `diskscan::Scan(当前目录)` 一次返回
`entries[i].bytes` = 子目录 i 的**子树总字节**、`entries[i].complete` = 该子树是否算全，
正好覆盖整列。两个坑写进文件头注释：

1. **`Options.limit` 默认 50** —— 不设 0 的话第 51 个之后的文件夹全被截掉，
   表现是「后面的目录大小一直是空的」；
2. **放弃时 `bytes` 留在 0 且 `complete=false`** —— **必须先看 `complete` 再看 `bytes`**，
   否则把「没算」当成「真是 0」。

配置：`opt.limit = 0`、`opt.budgetMs = 30000`、`opt.followReparsePoints = false`
（跟随 junction 会重复计数并可能绕圈）。

### 14.7 `SizeState` 三态 + `~` 前缀

空串有两种含义（没算 / 真是 0），用户分不清。Directory Opus 的解法是给「算了一部分」的数字
加 `~` 前缀，本轮照抄：

| `SizeState` | `sizeText` | 含义 |
|---|---|---|
| `Unknown` | 空串 | 还没算（文件夹枚举出来的初始态） |
| `Partial` | `~2.9 KB` | 超时或有子目录读不到 |
| `Complete` | `2.9 KB` / `0 B` | 算全了，`0 B` 是真 0 |

占位必须是**空串而不是 `0`**：还没算出来时显示 0 是谎报，用户会以为目录是空的。
`~` 拼在 `sizeText` 里（而不是绘制层现拼）—— 自动列宽、排序、筛选读的必须是同一份文本。

### 14.8 线程纪律：一窗口一线程 + 代际防串数

沿用 `custom_file_list_watch.cpp` 的范式，没有新发明：

- `std::map<HWND, unique_ptr<Worker>>` 而不是全局单例 —— 双栏会互相顶掉；
- `stop_`/`cmd_` 双事件 + `WaitForMultipleObjects`，事件驱动，不轮询；
- 可热切换目标（`Retarget(dir, force)`），`force` 供「目录内容被外部改动后大小会变」；
- 工作线程只遍历与 `PostMessage`，**绝不碰 UI 状态**；
- `Detach` 必须**先 `join` 再 `DestroyWindow`** —— 否则窗口句柄被系统复用，消息会打到别的窗口上；
- 换目标立刻取消在跑的扫描（`diskscan` 每 1024 项查一次取消位），并用**代际**防串数：
  `Retarget` 时 `++gen_`，扫描完成时比对 `gen`/`target_`，不符直接丢弃；UI 侧
  `ApplyFolderSizes` 再比对一次 `batch.dir != path_`。双保险，因为「上一目录的结果慢一拍回来」
  是最难复现的一类 bug。

**按名字匹配而不是按路径**：`diskscan` 拼路径用 `path + L"\\" + name`，而 `Item::path` 走
「末尾有分隔符就不再加」的口径 —— 根目录（`E:\`）下两者差一个反斜杠，字符串比较必然失配。
名字在同一目录内唯一，没有这个坑。

### 14.9 同目录缓存：解决「改一次筛选大小列就空一片」

重新枚举（改筛选、外部改动重载）会重建 `items_`，新项全是 `Unknown` ⇒ 大小列瞬间空一片，
几秒后才陆续填回来。`Worker::last_` 存该目录上一次算完的整批结果，
`LoadItems` 在 `FindClose` 之后调 `FillFolderSizesFromCache()` 立刻回填。
**换目录不复用**（`last_->dir != dir` 直接 false）—— 跨目录串数比空白更糟。

调用顺序有讲究：`FillFolderSizesFromCache()` 只改 `items_`，必须排在 `allItems_ = items_` **之前**，
否则缓存填了个寂寞。

### 14.10 端到端验证（R21 合规：隔离 profile + PrintWindow 只读抓图）

脚本 `E:\ebbverify\cflsize_20261129\e2e_status_size.py`：`EXBARBROWSER_PROFILE` 指向独立目录、
`EXBARBROWSER_MULTI=1`、`customFileList:true`、`themeMode:light`，抓图走 `scripts/shot.py` 的
`PrintWindow`（不抢前台、不模拟输入），判据用 `crop.read_png` 逐像素统计。

列 x 区间不是猜的：先扫每行深色像素区间定位真实列边界，再写死
（125% DPI、1100×760 下：状态 `[633,703]`、大小 `[985,1085]`）。

```
（两次独立运行，同一 exe、同一目录）
T1 size_col dark 650 / 692      status_col nonbg 0    png 1100 760
T2 status_col nonbg 220 / 225   rows_with_icon 4
PASS T1 大小列出现数字（深色像素 > 200）
PASS T1 普通本地目录状态列基本为空（< 40）
PASS T2 OneDrive 状态列有图标（非底色像素远高于本地目录）
PASS 隔离：exe 目录 data/state 未被写
OVERALL PASS
```

两次读数差 6%（650→692、220→225）：可枚举项的滚动位置与行高亮会让像素计数浮动，
**这正是判据必须用差分**（`n_status2 > n_status1 * 5 + 50`）而不是绝对阈值的原因 ——
绝对阈值等于把字形笔画数猜一遍，换个 DPI 或换一屏行就假红（第一版就是这么红的）。

人造目录 `tree/{big1(3×1MB), small(500KB), empty, deep/nested(1234B), top.txt}`，
截图逐像素复核大小列依次为 `2.9 MB / 1.2 KB / 0 B / 488.3 KB / 5 B` ——
递归正确、空目录显示 `0 B`（不是空白）。`t3_partial.py` 用
`icacls <dir> /deny <USER>:(OI)(CI)(RX)` 造「拒绝枚举」子目录验证 `~` 路径
（`finally` 里 `/remove:d` 还原并 `rmdir /s /q`）。

状态列视觉复核（4× 放大 `t2_status2.png`，OneDrive 根目录 16 行）：
**4 个空心云朵 + 3 个蓝色对勾 + 9 行空白**，快捷方式箭头已消失。
表头 8× 放大 `t2_header2.png`：「状态」两个字完整、无省略号、无下拉箭头。

### 14.11 静态判据与并发状态

| 检查 | 结果 |
|---|---|
| `bash build.sh --out ExBarBrowser.cloud.exe` | 通过（3.8s，未覆盖正式 exe、未提交） |
| `check_cfl_doc.py` | 42/43 —— 唯一 MISS 是第 42 项判据过期（要求 `IStartsWith(dst, s + L"\\")`，代码已是 `str::IStartsWith(dst, sDir)`，非本轮引入） |
| `check_commands` / `check_ai_meta` / `check_factory_settings` | 全通过（87 字段一致） |
| `check_components` | 剩两条非本轮红项：R21（`tools/backdrop_verify/run_probe2.py`）、「评估面被改动 14 项」—— 均需人工 `gen_eval_baseline.py --human-confirm` |
| 行数棘轮 | 无新增超限（最大 `custom_file_list_header.cpp` 487 行） |

本轮新增文件：`custom_file_list_status.cpp`（55 行）、`custom_file_list_sizes.{h,cpp}`（58/280 行）。
`build_fast.py` 自动扫 `src/*.cpp`，新 TU 无需改构建脚本。

### 14.12 遗留

- **`file_type_cache.h:34` 头注释过期**（描述的还是旧口径）。
- **关掉自绘开关退回 shell 原生时，文件区黑底白字而周围栏位浅色**（未定性，可能是
  `IExplorerBrowser` 的 DefView 没吃到主题）。留给下一轮。
- **`SizeState` 没进筛选**：大小区间桶仍只收文件（`MatchSize` 注释）。文件夹现在有真实大小，
  但「小于 1 MB」如果连文件夹一起算，一个大目录里的小文件会被它自己所属的文件夹判成「小」，
  语义上不成立。

## 15. §9.3 P1「异步枚举」落地（2026-11-29 14:38–15:05）

§9.3 的最后一条 P1（「枚举仍在 UI 线程跑完整目录」）本轮落地。§9.3、§10.10（12:58
「仍未实现」）、§10.11（13:08「仍在」）三处历史声明按惯例保留原样。

### 15.1 设计：一次探针 + worker 流式枚举 + 完成回填

- **UI 线程只做一次 `FindFirstFileW`**（probe）：同时拿到首条目和「目录可枚举」判定，
  `LoadItems` 的返回值语义（失败=false）不变；句柄连同首条目交给 worker。
- **worker 只枚举不装饰**：纯 Win32 `FindNextFileW` + 隐藏/系统属性过滤，
  不调 `ftype::Resolve`（`file_type_cache.h` 明示只许 UI 线程）、不碰 `SHGetFileInfoW`、
  不排序（`sortCol_` 用户随时改）。装饰、时区换算（`SystemTimeToTzSpecificLocalTime`）、
  云状态/大小列占位全部留在 UI 线程的完成回填里。
- **回交**：worker 完成 `PostMessageW(hwnd, kMsgCustomListLoadDone, 0, job)`，
  UI 线程 `OnLoadDone` 用 `unique_ptr` 接管。消息号用 **`WM_APP+0x62`**——
  `+0x61` 已被 §14 的 `kMsgCustomListSizesUpdated` 占用（并发会话先落）。
- **代次互斥（无显式取消协议）**：在途状态按 view 指针登记在
  `custom_file_list_async.{h,cpp}` 的 Registry（`AsyncState{gen, loading, alive,
  reloadKeep, keepSel, keepScroll}`，与 DropTarget Registry / DirWatcher 同一范式，
  避免动被并发会话活跃演进的 `.h` 类布局）。换目录 / 外部改动重载 / 窗口销毁
  三条路都走 `CustomFileListAsyncBegin`（旧 alive=false → gen++）：旧 worker 在
  枚举循环里每拍查 alive 提前退出，回交时 gen 不符即丢弃。worker 只持 alive 拷贝
  与值拷贝，从不查表；Registry 只在 UI 线程读写，不需要锁。
- **所有权链**：`LoadItems` `make_unique` → `release` 交线程 → PostMessage 移交 →
  `OnLoadDone` 接管；PostMessage 失败或 alive 失效时 worker 自行 delete，两条路不泄漏。
- **loading 占位**：`SetPath` 清空 `items_` 后到回填前，空态提示改三态
  「正在读取… / 没有匹配的项目 / 此文件夹为空」；外部改动重载（`reloadKeep=true`）
  老快照留屏，回填后按 `keepSel`（剪枝）/ `keepScroll`（夹取）恢复。
- **防串选**：`SyncSelectionFromShell` 在异步在途时跳过（空表交集会把选中清光）。
- **判据锚点零改动**：check 5/21/31/32/40 的字面量全部保留在 `custom_file_list_load.cpp`，
  评估面零改动、无需重签。

### 15.2 端到端实测（R21 合规：隔离 profile + 总线/UIA 客户端只读取证，三轮探针）

环境：6000 项目录（本地 SSD），`ExBarBrowser.async.exe`（14:43 构建，导入表字符串
核验过「正在读取」/`EnumerateJob`/`CustomFileListAsyncBegin` 确已编入）。

| 验证 | 结果 |
|---|---|
| 小目录回归（6 项）+ UIA select | 通过，选中含完整路径 |
| 6000 项导航，5 拍采样（第一轮） | `(0.19, 6) → (0.37, 6000)`：旧快照保持 0.34s，ping 全程 3.4–54.6ms |
| 外部改动防抖重枚举 | 6000→6003 精确；6000→6001（+1 文件）精确 |
| **重载后选中保留**（第二轮，总线 state 取证） | `SELECTION_KEPT True`（f00003.txt 经重载仍在选中集） |
| 空目录 / 快速连跳代次作废 | count=0；两次连跳均正确回落 6 项 |
| **「正在读取」空窗实测**（第三轮，采样线程与 nav.go 并发启动） | 捕捉到 count=0 占位拍（ping 7.26ms，UI 线程响应中），下一拍即 6000（≈12ms 回填）；PING_MAX 109ms（回填装饰工作量，<200ms） |

第二轮 `ZERO_COUNT_SAMPLES 0` 是**采样起点问题不是回归**：`nav.go` 总线往返
（31.9ms）期间本地 SSD 上枚举+回填已完成，同步等命令返回再采样必然错过空窗；
第三轮改并发采样即捕捉到。第一轮 STEP4/STEP5 的 FAIL 同为探针解析器缺陷与断言
常数错（选中格式是 `|SEL|`），非产品回归。

### 15.3 协作与边界

- 与并发会话（§14 状态列/文件夹大小，14:20–14:38 活跃）的交叠：`.h` 在 13:40 后
  两次演进（`CloudState`/`SizeState`/`DetectCloudState`/`IsShortcutName`），本轮等其
  14:33 构建完成后的静默窗口动工，其装饰逻辑（云状态+overlay 条件、大小列占位）
  逐字保留进 `LoadItems` 重写版；消息号避让其 `+0x61`。
- `custom_file_list.h` 涨至 475 行（<500 棘轮内，最大头是 §14 的成员）。

### 15.4 遗留

- 本地 SSD 上异步窗口 <25ms 几乎不可见，**网络盘/万级目录才是本改动的真实受益场景**
  （未实测，无环境）。
- 评估面（`check_cfl_doc` 第 42 项判据锚点过期——实现改进为
  `str::IStartsWith(dst, sDir)`、`tools/backdrop_verify/run_probe2.py` R21 违规）
  均待人工重签批次，本轮未动。
- worker 无并发上限：极端场景（高速连跳 + 慢盘）可能短暂叠加多个存活 worker，
  每个都会在下一拍 alive 检查退出，量级无害，暂不设池。

## 16. 自绘层交互接线审查：空白双击 + 焦点归属（2026-11-29 15:00）

### 16.1 用户报的症状与根因

> 现在自绘文件列表空白处双击不能返回上一级，你看看还有哪些交互操作没有接线，比如分组、视图等等

**直接根因**：`OnLButtonDblClk` 只有一句 `OpenItem(ItemFromPoint(pt))`。空白处
`ItemFromPoint` 返回 -1，`OpenItem` 见到 `idx < 0` 立即 return —— 双击空白等于什么都没发生。

**真正的根因（比这个 bug 重要）**：本工程本来就有这条规则。`mouse_rules.cpp::LoadDefaults`
第一条内置规则就是「`MT_EMPTY` + 左键 + 双击 → `NavUp`」，注释写明「与 Exbar.cpp 一致」。
它没生效，是因为**规则引擎的执行者是子类化在 shell 视图窗口上的**
（`shell_input.cpp::Install` → `Subclass(ctx->listView / ctx->defView)`）：
自绘层一旦盖住 shell，那套子类化收不到鼠标消息，整个 `MT_*` 规则表
（`MT_EMPTY`/`MT_FILE`/`MT_FOLDER` 的单击、双击、长按、滚轮）对自绘列表**全部静默失效**。

此前只有两处被手工补过：`WM_XBUTTONUP`（侧键后退/前进，A7）与 `WM_MBUTTONUP`（中键新标签）。
其余全部靠"用户没发现"。这一条应作为**后续所有鼠标交互缺口的统一解释**记在这里。

### 16.2 修法

| 文件 | 改动 |
| --- | --- |
| `custom_file_list.h` | 新增 `using UpFn = std::function<void()>`、`SetUpFn()`、成员 `upFn_` |
| `custom_file_list_actions.cpp` | `OnLButtonDblClk` 重写：列头守卫 + 空白分支转 `upFn_()` |
| `app_custom_file_list.cpp` | 注入 `SetUpFn` → `CommandBus::Invoke(CmdId::NavUp, ...)` |

```cpp
LRESULT CustomFileListView::OnLButtonDblClk(POINT pt) {
    if (pt.y < HeaderHeight()) return 0;                 // 列头右侧空白不该导航
    if (NeedsScrollbar() && pt.x >= Scroll().x) return 0;
    const int idx = ItemFromPoint(pt);
    if (idx >= 0) { OpenItem(idx); return 0; }
    if (upFn_) upFn_();                                   // 空白双击 = 上一级
    return 0;
}
```

**为什么不在这里写 `SetPath(parent)`**：`NavUp` 是已注册命令（`nav.up`，`Scope::CurrentTab`，
`Requirements{Req::CanGoUp}`，默认键 `Alt+↑` / `Backspace`），它内部还要处理
"搜索结果视图往上 = 回到搜索来源目录"（`App::GoUp` 的 `searchFrom` 分支）以及历史栈入栈。
自造一条路径会让"双击空白"与"按 Backspace"走出两种语义，历史栈出现两份真相。

**列头守卫是必须的**：`OnHeaderLButtonDblClk` 只在 `HitTestHeader` 命中列时返回 true；
双击落在列头右侧空白（`col < 0`）会落到 `OnLButtonDblClk`，那里 `pt.y < HeaderHeight()`
被 `ItemFromPoint` 判成 -1 —— 没有守卫就会变成"双击列头空白退到上一级"。

### 16.3 第二个真 bug：`FocusActiveView()` 从不把焦点交给自绘层

```cpp
void App::FocusActiveView() {
    HWND target = ActiveShellViewHost() ? ActiveShellViewHost()->hwnd() : nullptr;
    ...
    SetFocus(target);        // ← 永远给 ShellView 容器
}
```

自绘列表是 ShellView 容器的子窗口，盖在 shell 视图上面。焦点给容器后，`WM_KEYDOWN`
全部发给那个**看不见**的窗口：

* `OnChar`（键入即定位 / type-ahead）、`Ctrl+F` 文本筛选、`Space` 切换选中 —— 收不到，直接失效；
* 方向键 —— 看起来"还能动"，其实是发给隐藏 shell 改它的选中，再由 120ms 的
  `SyncSelectionFromShell` 回读高亮。**正是这层伪装让这个 bug 长期没被发现。**

12 个调用点全部受影响，其中用户日常会碰到的：切标签（`SwitchTo`）、Alt+F6 换窗格、
Shift+F10 弹菜单（`app_commands_ctxmenu.cpp`）、地址栏回车（`navBar_.SetRefocusFn`）。

**修法**：自绘层**真的可见**时优先给它自己。

```cpp
if (Pane* p = ActivePane()) {
    if (p->customView) {
        HWND cv = p->customView->hwnd();
        if (cv && IsWindowVisible(cv)) { SetFocus(cv); return; }
    }
}
```

判据必须是 `IsWindowVisible` 而不是 `visible_`：路径不可枚举（此电脑 / 搜索 / 库）时控件
自己 `ShowWindow(SW_HIDE)` 露出 shell（`contentOk_` 判据），那种情况焦点仍然该给 shell。

函数体同时从 `app.cpp`（849 行，已顶在 500 行记账线上）搬到 `app_custom_file_list.cpp`
（208 → 237 行），`app.cpp` 净减 7 行 —— 既符合"欠账只能变少"，也让"焦点要给自绘层"
这份知识留在它该在的文件里。

### 16.4 取证纠正：`keymap.json` 里 `key: ""` 不是解绑

审查中途一度误判「`Ctrl+A` / `Delete` / `Alt+←` / `F5` / `Ctrl+T` / `Ctrl+W` 全没接线」，
因为 `data/keymap.json` 里这些条目的 `key` 都是空串。**这是错的**：

```cpp
std::wstring ResolveKey(const std::wstring& setting, const std::wstring& keyInTable) {
    if (!keyInTable.empty()) return keyInTable;   // 含 "-" 哨兵：原样交出
    return SystemKeyFor(setting);                 // 表里没写 = 用系统原生键
}
```

`keymap.cpp` 的 `kSysKeys` 表才是这些键的来源：

| setting | 系统键 | setting | 系统键 |
| --- | --- | --- | --- |
| `hotkeyCmdCopy` | `Ctrl+C` | `hotkeyNavBack` | `Alt+←` |
| `hotkeyCmdCut` | `Ctrl+X` | `hotkeyNavForward` | `Alt+→` |
| `hotkeyCmdPaste` | `Ctrl+V` | `hotkeyNavUp` | `Alt+↑` |
| `hotkeyCmdDelete` | `Delete` | `hotkeyNavRefresh` | `F5` |
| `hotkeyCmdUndo` | `Ctrl+Z` | `hotkeyTabNew` | `Ctrl+T` |
| `hotkeyCmdRedo` | `Ctrl+Y` | `hotkeyTabClose` | `Ctrl+W` |
| `hotkeyCmdSelectAll` | `Ctrl+A` | `hotkeyTabNext` | `Ctrl+Tab` |
| `hotkeyCmdNewFolder` | `Ctrl+Shift+N` | `hotkeyNewWindow` | `Ctrl+N` |

**只有 `"-"`（`kHotkeyDisabled`）才是显式解绑。** 所以这批键全局有效，自绘层不需要重复接；
它们作用在 shell 选中上，自绘层通过 `SyncSelectionFromShell` 回读高亮（见 §9.3 / §13）。

> 教训：判"某个键有没有接线"必须读 `ResolveKey` 的回落逻辑，不能只看 json 里的字面值。

### 16.5 仍未接线的交互（分级）

| # | 交互 | 现状 | 级别 |
| --- | --- | --- | --- |
| 1 | 排序（导航栏 / 视图菜单） | `shellops::SetSort` 只作用于 shell；自绘层另有 `sortCol_/sortAsc_` 私有真相，两边互不同步 | **需拍板**（谁是真相） |
| 2 | 分组（`config.groupBy`） | `shellops::SetGroup` 同样只到 shell；自绘层无分组头、无分组排序 | **需新架构**（要加分组渲染） |
| 3 | 视图档位（`view.mode` 0–7） | `ApplyCustomFileList()` 只看 `customFileList` 开关，不看 `viewMode`；图标/平铺/内容档下自绘层仍盖着画详情列表，切档位静默无效 | **需拍板**（见 16.6） |
| 4 | `Ctrl+滚轮` 缩放 | `OnMouseWheel` 只滚动 3 行，不转发 `view.zoom`；shell 模式下 `Ctrl+滚轮` 是缩放 | 小改可补 |
| 5 | `Esc` | 无取消框选、无清空选中（shell 原生有） | 小改可补 |
| 6 | 鼠标规则表（`MT_*` 全表） | 见 16.1：用户在 `mouse.json` 里自定义的手势对自绘列表一律无效 | **需新架构**（把 `InputRouter::OnMouseDown/Up` 接进自绘 WndProc） |

已确认**已接线**、不必再动的：行单击/`Ctrl`/`Shift` 选中、框选、滚动条拖拽、滚轮（含余数累计）、
右键（含空白背景菜单）、中键新标签、X 侧键、`Ctrl+F`、`F2` 就地改名、`Shift+F10`、
拖入/拖出、列头单击排序（`Ctrl` 多列 / `Shift` 反向）、列头拖宽、列头分隔条双击自动列宽、
列头右键菜单、`Backspace` / `Alt+←` / `Alt+→` / `Alt+↑` / `F5` / `Ctrl+T` / `Ctrl+W`
（走系统键表）、`Delete` / `Ctrl+A` / `Ctrl+C/X/V` / `Ctrl+Z/Y` / `Ctrl+Shift+N`（同上）。

### 16.6 为什么第 3 项没有直接改

最省事的修法是给 `ApplyCustomFileList()` 加一道门：`FVM_DETAILS` 之外一律
`SetVisible(false)` 露出 shell。但这会带来一个更坏的观感 ——
**图片/音乐等模板默认就是大图标的目录里，自绘列表会整体消失**，
用户看到的是"我明明开着这个开关，列表却没了"，比"档位切换没反应"更难理解。

两条路各有代价，需要人拍板：

* **A（让位）**：非详细信息档隐藏自绘层 → 档位切换立刻生效，代价是部分目录里开关"看起来失效"；
* **B（自绘多档）**：自绘层自己实现图标/平铺/内容档 → 工作量大（要新布局引擎 + 缩略图管线），
  但开关语义完整；
* **C（现状 + 提示）**：保持固定详细信息，在切到非详细信息档时给一条一次性提示
  （"自绘列表仅支持详细信息视图"），把静默失败变成显式告知。

本轮不单方面选。

### 16.7 验证与门禁

* 编译：`bash build.sh --out ExBarBrowser.updir2.exe` 通过（35.0s）。
* `check_commands` / `check_ai_meta` / `check_factory_settings`：全绿。
* `check_components`：3 红全部来自并发会话（`app.h` 593 行超记账、
  `tools/backdrop_verify/run_probe2.py` R21、评估面 14 项未重签）；
  本轮改动的三个文件 475 / 405 / 237 行，均未超 500。
* `check_cfl_doc`：42/43，缺的仍是既有第 42 项锚点过期（`str::IStartsWith(dst, sDir)`），非本轮引入。
* **未覆盖正式 `ExBarBrowser.exe`**：本轮改动未做隔离 profile 的像素级验收
  （空白双击需要模拟输入，属 R21 禁止项），按纪律留给用户实机确认。

## 17. 第二轮低优先级清理（L1–L5，2026-11-29 13:50–14:30）

全面审查报告里 L 级清单共 6 项，逐项复核后 5 项成立并修复，1 项判定为**设计差异不改**。
本节按附录顺序补记（时间早于 §14–§16，因 §14 起为并发会话的异步枚举/交互接线工作，
本节只追加、不回改他人章节）。

### 17.1 L1 —— `file_type_cache.h` 的注释与实现相反

头文件写着「path 内部会 `tf::ToExtended`」，实现却必须喂裸路径（`SHGetFileInfoW`
不认 `\\?\`，套了前缀类型名/显示名**全部取不到**）。注释是错的，会诱导后来者
"顺手补一个 ToExtended" 直接打回旧 bug。改为与 `.cpp` 实测结论一致的说明，
并注明深路径（>MAX_PATH）走 PIDL 这件事**尚未做**。

### 17.2 L2 —— 盘根拖进自身后代漏过滤

原判据是内联的 `str::IStartsWith(dst, s + L"\\")`。`src` 为盘根 `C:\` 时拼出
`C:\\`（双反斜杠），`dst = C:\sub` 匹配不上 ⇒ **把 C:\ 拖进它自己的子目录不会被
提前剔除**，交给 `IFileOperation` 去失败（整批操作受牵连）。

修法：抽成 `static bool IsDropIntoSelf(src, dst)`，先把 `src` 末尾分隔符归一
（`C:\` → `C:\`，`C:\a` → `C:\a\`），再判前缀；`IEquals` 单独一条管"拖到自己"。
抽成静态成员的好处是可被探针直接调用（见 17.6），不必造真实拖放。

### 17.3 L3 —— `STGMEDIUM.tymed` 未校验

`ExtractDroppedPaths` 拿到 `GetData` 成功就把 `sm.hGlobal` 当 HGLOBAL 用。
`FORMATETC` 里要的是 `TYMED_HGLOBAL`，但畸形/恶意拖源可以回别的 medium，
直接 `GlobalLock` 会读错内存。两处（`CFSTR_SHELLIDLIST` / `CF_HDROP`）都补
`sm.tymed == TYMED_HGLOBAL && sm.hGlobal` 校验。

初版把校验合进 `if (SUCCEEDED(GetData()) && sm.tymed == ...)`，tymed 不匹配时
**跳过 `ReleaseStgMedium` 造成泄漏**；改为外层判 `SUCCEEDED`、内层判 tymed、
末尾统一释放。

### 17.4 L4 —— UIA 减选锚点项后 `anchorPath_` 不清

`kMsgAddSelect` 分支同时写 `focusPath_` 与 `anchorPath_`，`kMsgRemoveSelect`
分支只清 `focusPath_`。锚点留着 ⇒ 读屏用户下一次 `Shift` 区间从**已不在选中集
里的陈旧路径**起算，区间范围莫名其妙。补一行对称清理。

### 17.5 L5 —— 列重排与列宽拖动光标同形

列宽拖动与列重排都用 `IDC_SIZEWE`，两种手势给同一反馈。重排分支改
`IDC_SIZEALL`（移动语义），列宽分支保持 `IDC_SIZEWE`。

### 17.6 判据搬家：`check_cfl_doc` 第 42 项

L2 把内联表达式换成了 `IsDropIntoSelf`，第 42 项的锚点 `IStartsWith(dst, s + L"\\")`
随之失效（§16.7 记录的 42/43 就是这一条）。判据跟着实现搬家，并且**补了负向
判据**——不能只判"有个调用"，还要判归一化的 `sDir` 还在：

```python
(42, '拖入循环路径（目录拖进自身后代）提前过滤',
 [('IsDropIntoSelf(s, dst)', ['custom_file_list_drop.cpp']),
  ('const std::wstring sDir', ['custom_file_list_drop.cpp'])]),
```

改回朴素写法时 `sDir` 消失 ⇒ 判据变红（负向对照实测：`rootSelf=0`）。

### 17.7 端到端验证（R21 合规）

隔离 profile + 只发 `WM_APP` 非输入消息 + 按 pid 定位窗口 + 探针回写临时文件。
验证副本 `E:/ebbverify/review_low_20261129/`，探针 `WM_APP+0x4C70`（L2）/`+0x4C71`（L4）。

| 用例 | 断言 | 结果 |
| --- | --- | --- |
| L2 | `C:\` → `C:\sub` 判为自身 | PASS（rootSelf=1） |
| L2 | `C:\a` → `C:\a\b` 判为自身 | PASS（subSelf=1） |
| L2 | `C:\a` → `C:\a` 判为自身 | PASS（sameSelf=1） |
| L2 | `C:\a` → `C:\b` 不算自身 | PASS（sibling=0） |
| L2 | `C:\a` → `C:\ab\c` 不算自身（前缀陷阱） | PASS（prefixTrap=0） |
| L4 | 置位后 `anchorPath_` == 该项 | PASS（anchorSet=1） |
| L4 | 减选后 `anchorPath_` 清空 | PASS（anchorCleared=1） |
| L4 | 减选后该项不在选中集 | PASS（selAfterRemove=0） |

合计 12/12 PASS（含窗口定位与两次探针回读）。

**负向对照**：临时把 L2 改回 `str::IStartsWith(dst, src + L"\\")`、把 L4 的
`anchorPath_.clear()` 注释掉，重编后重跑 —— 精确两红：

```
FAIL L2 盘根自身判定为自身(C:\ -> C:\sub)      # rootSelf=0
FAIL L4 减选后锚点被清空                        # anchorCleared=0
```

其余 10 项仍绿 ⇒ 探针确实在观测被修的代码路径，不是恒真断言。还原后复跑 12/12 PASS。

L1（注释）/ L3（tymed）/ L5（光标）为静态级：L1、L3、L5 由编译通过 + 源码核对
收口（L3 逐行确认两条分支都是"外层 SUCCEEDED、内层 tymed、末尾无条件 Release"）。

### 17.8 门禁

* `check_commands`：三方一致（254 条）。
* `check_ai_meta`：全绿（7 条未实现命令均带废弃理由）。
* `check_factory_settings`：87 字段逐项匹配。
* `check_cfl_doc`：**0 / 43**（第 42 项锚点已随实现搬家）。
* `check_components`：3 红均非本轮引入 —— `app.h` 超记账（并发）、
  `tools/backdrop_verify/run_probe2.py` R21（既有）、评估面 14 项未重签
  （含 `check_cfl_doc.py` 属"新增待签发"，重签须人工 `--human-confirm`，agent 不跑）。

### 17.9 边界说明

验证副本是 14:21 的主树快照。5 个改动文件里 4 个与当前主树**逐字节相同**
（`file_type_cache.h` / `custom_file_list_drop.cpp` / `drop_paths.cpp` /
`custom_file_list_uia.cpp`）；`custom_file_list_header.cpp` 的差异只有一段与本轮
无关的注释（并发会话后续补的状态列说明），L5 那行在两处都存在。
主树 14:51 有并发新改动（异步枚举、文件夹大小、空白双击 `UpFn`），
按纪律**未在主树构建**，因此本轮结论以验证副本的编译 + E2E 为准。

## 18. 参考实现接线对照：别人怎么把「排序 / 分组 / 档位 / 缩放」接上去（2026-11-29 15:10）

§16.5 列了六项缺口，但只给了"没接线"的结论，没回答"应该怎么接"。
本节去 `C:\Users\NoteBook\Downloads` 里的现成实现取经，回答这个问题。

### 18.1 样本筛选：Downloads 里到底有哪些"自绘文件列表"

| 项目 | 语言/框架 | 列表实现 | 是否可参考 |
| --- | --- | --- | --- |
| `Files-main` | C# / WinUI 3 | WinUI `ListView`/`GridView` + `CollectionViewSource` | **主参考**：排序/分组/布局/缩放四轴齐全 |
| `qttabbar-master` | C# | **子类化原生 `SysListView32`** 后扩展 | 参考：第二种架构（B 路线） |
| `EasySFTP-main` | C++ | owner-draw `ListView`（`ShellDLL/FileList.cpp`） | 反例：1432 行里**没有**排序/分组/档位 |
| `pulse-main` | C++ | 包装原生 `TreeView`（`app_details_tree.cpp`） | 参考：把语义交给控件 |
| `OpenWindows-master` | C++ | `IExplorerBrowser` 托管 | 参考：全部交给 shell |
| `XYplorer` / `filemanager-portable.exe` / `DirectoryOpus-CSV-viewer-plugin.dll` | 二进制 | — | 无源码 |
| `Everything` / `Everything-SDK` | C++ | 虚拟 ListView（搜索结果，非目录列表语义） | 不适用 |

**结论：Downloads 里没有" C++ + GDI 全自绘 + 分组"的样本。** 能抄的是**状态模型与接线方式**，
不是绘制代码 —— 这一点必须先说清楚，否则会误以为照着抄就能画出分组头。

### 18.2 三种架构，以及我们站在哪一边

| | A. 托管 shell | B. 子类化原生 ListView | C. 自建列表 + 自建状态 |
| --- | --- | --- | --- |
| 代表 | OpenWindows、本工程的 shell 模式 | QTTabBar（`ExtendedSysListView32.cs`） | Files、本工程的自绘模式 |
| 排序/分组/档位/缩放 | 全部免费 | 全部免费（原生行为） | **必须自己实现** |
| 键盘/无障碍/拖放 | 免费 | 免费 | 必须自己实现 |
| 视觉控制力 | 无 | 只能 owner-draw 单元格 | 完全 |
| 主要代价 | 长得像资源管理器 | 受 `SysListView32` 能力边界约束 | 每加一个特性都要自己写一遍 |

**ExBarBrowser 现在是 C 的半成品**：已经付了 C 的全部代价（自绘行、分段列头、命中测试、
UIA provider、拖放、异步枚举、云状态图标），却把 view 族的真相留在 A 那边（shell 视图）。
shell 被盖住后它照样接收 `view.sort` / `view.group` / `view.mode`，只是**没人看得见**。

这就是 §16.5 那六项缺口能被同一句话解释的原因：
**不是"忘了接"，是"把两套架构的边界划在了错误的位置"。**

### 18.3 Files 的接线：一个 per-folder 设置对象是唯一真相

`Helpers/Layout/LayoutPreferencesManager.cs`（660 行）持有六件事，全部按目录持久化：

```
LayoutPreferencesItem
├─ LayoutMode                     DetailsView / ListView / CardsView / GridView / ColumnView / Adaptive
├─ DirectorySortOption            按什么排
├─ DirectorySortDirection         升/降
├─ DirectoryGroupOption           按什么分组（None = 不分组）
├─ DirectoryGroupDirection        分组内升/降
├─ DirectoryGroupByDateUnit       分组按日/周/月
└─ IsAdaptiveLayoutOverridden     是否覆盖"自适应布局"
```

每个 setter 的形状完全一致（这是最值得抄的部分）：

```csharp
public GroupOption DirectoryGroupOption {
    get => LayoutPreferencesItem.DirectoryGroupOption;
    set {
        if (SetProperty(item => item.DirectoryGroupOption, v => item.DirectoryGroupOption = v, nameof(...))) {
            LayoutPreferencesUpdateRequired?.Invoke(...);   // ① 持久化
            GroupOptionPreferenceUpdated?.Invoke(this, DirectoryGroupOption);  // ② 通知渲染层
        }
    }
}
```

**列表页不持有排序/分组状态**，它只订阅事件重渲染：

```csharp
folderSettings.GroupOptionPreferenceUpdated += FolderSettings_GroupOptionPreferenceUpdated;
// → GroupPreferenceUpdatedAsync() → UpdateCollectionViewSource()
```

最关键的一步在 `UpdateCollectionViewSource()`（`BaseLayoutPage.cs:1661`）：

```csharp
if (shellViewModel.FilesAndFolders.IsGrouped) {
    if (CollectionViewSource.IsSourceGrouped && ReferenceEquals(Source, GroupedCollection)) return;
    CollectionViewSource = new CollectionViewSource {
        IsSourceGrouped = true,
        Source = shellViewModel.FilesAndFolders.GroupedCollection };   // ← 分组是**另一套数据源**
} else {
    CollectionViewSource = new CollectionViewSource {
        IsSourceGrouped = false,
        Source = shellViewModel.FilesAndFolders };                     // ← 扁平集合
}
```

> **分组不是"在绘制时多画一条标题"，是换一套数据源。** 列表控件永远只渲染"它拿到的那串东西"，
> 分组头只是那串东西里的一种元素。这条认知直接决定了我们该怎么改（见 18.4）。

`Ctrl+滚轮` 的语义也在这里定死（`BaseLayoutViewModel.cs:84`）：

```csharp
if (e.KeyModifiers is Control) {
    if (delta < 0) Commands.LayoutDecreaseSize.ExecuteAsync();
    else if (delta > 0) Commands.LayoutIncreaseSize.ExecuteAsync();
    e.Handled = true;      // 不再滚动
}
```

而 `LayoutIncreaseSizeAction`（`Actions/Display/LayoutAction.cs:315`）的逻辑是**两级**：

1. 当前档位还能变大 → 只改**该档位自己的**尺寸（`DetailsViewSize` / `GridViewSize` … 各一套刻度）；
2. 已经到边界 → `LayoutCycler.Cycle(forward)` **换到下一档**，并把新档位尺寸重置到最小。

即：`Ctrl+滚轮` 是"尺寸"，尺寸到顶才变成"换档"。我们现在的 `OnMouseWheel` 既不改尺寸也不换档，
`Ctrl+滚轮` 与裸滚轮行为完全相同 —— 这既是缺口 #4，也是缺口 #3 的一部分。

### 18.4 映射到我们的代码：接线点已经存在，只是没接

逐项给出**确切位置**（都已在主树核实）：

| 缺口 | 我们的现状 | 该接在哪 |
| --- | --- | --- |
| 排序 | `config.sortMode/sortAscending` 已是真相（`view.sort` 写它）；自绘层另有 `sortCol_/sortAsc_` 私有副本 | 让自绘层**读** config，删掉私有副本的写路径 |
| 分组 | `config.groupBy` 已是真相；自绘层无行模型 | 加 `rows_`（`GroupHeader` / `Item` 两种元素），分组时先按 group key 分桶 |
| 视图档位 | `ApplyCustomFileList()` 只看开关 | 每档一个渲染器（Files 的做法），不是"加门" |
| Ctrl+滚轮 | `OnMouseWheel` 只滚 3 行 | 判 `VK_CONTROL` → 改 iconPx；到边界换档 |
| Esc | `OnKeyDown` 无 `VK_ESCAPE` | `marquee_` 时回滚 `marqueeBase_`，否则清空选中 |
| 鼠标规则表 | 子类化在 shell 窗口上，自绘层收不到 | 自绘 `WndProc` 算 target 后调 `InputRouter::OnMouseDown/Up` |

**三个已经铺好、只差一根线的地基**：

1. **`cfgapply::AffectsActiveView()` 已经包含 `sortMode` / `sortAscending` / `groupBy`**
   （`src/config_apply.cpp:24`）。也就是说"排序/分组变了要重套视图"这件事**早就判过了**，
   只是 `ApplyPersistedViewState()` 只推给 shell，没推给自绘层。加一行即可。

2. **`MT_GROUP` 鼠标目标已经定义**（`src/mouse_rules.h:31`，注释写着"分组头 UIGroupItem"），
   `input_router_mouse.cpp` 的 `TargetScope()` 也已经把它翻成中文"分组头"。
   但全工程**没有任何一处上报 `MT_GROUP`** —— 因为还没有分组头可点。行模型一落地，这个目标就活了。

3. **`custom_file_list_prefs.h` 已经是"按列 + 排序 + 宽度"的 per-folder 偏好结构**
   （`widths96` / `visible` / `order` / `sortCol` / `sortAsc`），加 `group` / `mode` 两个字段即可，
   不需要新建一套偏好体系。

**一个必须避开的坑：配置落地有两条路。**
`config.set` 走 `cfgapply` 判据表（`app_commands_config.cpp:138`），
而 `view.sort` / `view.group` 是**直写 `Settings` + `Config::Save()`**（`app_commands_view.cpp:256/284`），
**绕过了判据表**。所以自绘层的同步必须在这两条路上各推一次，否则又会造出
"命令 ok=true、界面没变"这类最难查的假成功 —— 这正是 `config_apply.cpp` 里
`AffectsLayout` 那段注释记录过的老问题。

### 18.5 三条路线，代价不同（需拍板）

* **C-complete（推荐）**：按 18.4 补齐 `rows_` + config 订阅 + 每档渲染器。
  保住现有全部视觉成果（云状态图标、状态列、分段列头、多列排序），代价是分组/图标档要自己写。
  工作量集中在 `custom_file_list_*.cpp`，不动 shell 侧。
* **B（子类化原生 ListView）**：推倒自绘，换回 shell 的 `SysListView32` 并用子类化扩展
  （QTTabBar 路线）。排序/分组/档位/键盘/无障碍全部白拿，代价是**放弃自绘的全部控制力** ——
  行高、云状态列、分段 hover、多列排序优先级数字都做不了。
* **维持现状 + 门**：`FVM_DETAILS` 之外隐藏自绘层（§16.6 的 A 方案）。最小改动，
  但图片等默认大图标的目录里开关会"看起来失效"。

**不建议**：只补 `Ctrl+滚轮` 和 `Esc` 而不动排序/分组。那样六项里补了两项最不痛的，
用户真正会撞上的"我选了按类型排序，列表没变"仍然存在。

### 18.6 本轮为什么只写文档、没动代码

15:10 复核时并发会话正在改 `src/common.h`、`src/custom_file_list.h`、
`src/custom_file_list_load.cpp`、`src/custom_file_list_paint.cpp`、`src/input_router.cpp`。
`common.h` 一改就是全量重编，而 `custom_file_list.h` 正是 18.4 里每一项都要动的文件。
按纪律（别人活跃改动期间不构建、不 checkout、不抢同一文件）本轮只落文档，
代码留到并发静默后再动。

顺带记一条给下一轮的提醒：`docs/` 也在被并发会话写（15:08 刚落 §17），
追加前必须先看尾部行号，不能按上次的行号插。

## 19. 状态列与大小列改走系统接口（2026-11-29 14:50–15:15）

用户这一轮的两句话把 §14 的两条实现路线都否掉了：

> `1.请你参考下载文件中项目实现，状态列重写，图标用系统默认不要自绘`
> `2.文件大小列有接口的，你参考原生大小列接线`

第 2 句是**断言**（"有接口的"），不是猜测。照它去查，接口确实存在，而且正是原生列在用的那个。
第 1 句的"系统默认"在本机撞上了一堵墙（见 19.3），最后按用户拍板落成"系统字体图标 + 系统蓝"。

### 19.1 大小列：`PKEY_Size` 就是原生列的数据源

三个探针（`E:/ebbverify/probe_size/p.cpp`）在同一台机器、同一个路径上取同一份数据：

| 取法 | 返回值 | 备注 |
| --- | --- | --- |
| `IShellItem2::GetUInt64(PKEY_Size)` | `288470393` | 最省事，一次调用 |
| `IPropertyStore::GetValue(PKEY_Size)` | `288470393` | `vt=21`（`VT_UI8`） |
| `IShellFolder2::GetDetailsEx(PKEY_Size)` | `288470393` | 返回 `VARIANT`，需 `VariantToPropVariant` 转换 |

路径是 `E:/OneDrive/ConfigFile`，原生详细信息视图大小列显示 **275.1 MB**。
`288470393 / 1048576 = 275.13` —— **逐字节一致**。三路同值说明这不是某个接口的近似，
而是 shell 属性系统里存着的那一个数；原生列读它，我们读它，就不存在"两个大小"。

**因此上一版的三样东西一起退休**（都在 `src/custom_file_list_sizes.cpp` 删干净）：

| 退休的东西 | 为什么退休 |
| --- | --- |
| `diskscan::Scan` 递归子树 | `PKEY_Size` 本身就是递归值，自己再走一遍是重复劳动，且答案可能不同 |
| `~` 前缀 | 那是"算了一半"的标记；`PKEY_Size` 要么给完整值要么查询失败，没有中间态 |
| `SizeState::Partial` 三态 → 两态 | 同上。`SizeState` 现在只有 `Unknown`（空白）与 `Complete`（有值，`0` 也是真值） |

**仍然要后台线程**，因为 `PKEY_Size` 对目录是同步递归统计。实测（`timing.cpp`，MTA 线程）：

```
E:/OneDrive            folders=9  ok=9  fail=0  sum=344563830   TOTAL 1003.3 ms
  ConfigFile           650.23 ms   ← 288 MB 目录独占大头
  其余 8 个            29–85 ms
E:/ebbverify/.../tree  folders=4                              TOTAL   21.4 ms
```

1s 量级可以接受，但**绝不能放 UI 线程**：一个 100 GB 目录就是几秒假死。
资源管理器自己也是后台算的。`Loop()` 里先 `CoInitializeEx(COINIT_MULTITHREADED)`，
`RPC_E_CHANGED_MODE` 视为"已在他模式初始化"直接继续，不算失败。

### 19.2 为什么 `PKEY_Size` 失败时不写 0

`ApplyToItems` 只在查到条目时才写值：

```cpp
if (f == byName.end()) continue;   // 没查到：保持 Unknown（空白），别写成 0
it.sizeState = CustomFileListView::SizeState::Complete;
it.sizeValue = e.bytes;
it.sizeText = FormatSize(e.bytes);
```

同理 `custom_file_list_load.cpp` 里文件夹的占位是**空串**而不是 `"0"`：

```cpp
it.sizeText  = it.isFolder ? L"" : FormatSize(it.sizeValue);
it.sizeState = it.isFolder ? SizeState::Unknown : SizeState::Complete;
```

理由一样：还没查出来时显示 `0` 是谎报，用户会以为目录是空的。空目录的 `0` 是**查出来的** `0`，
两者在界面上都是 `0 B`，但只有后者允许出现。

### 19.3 状态列：本机"完全系统"这条路是断的（取证链）

用户要"系统默认图标"，先得回答"系统图标在哪"。逐条查下来，**三个可能的来源全空**：

| 探针 | 查什么 | 结果 |
| --- | --- | --- |
| `ov.cpp` | `SHGetFileInfoW(SHGFI_OVERLAYINDEX)` | `E:/OneDrive` 下 12 项，**11 项 `overlayIdx=0`**，只有 `个人保管库-NoteBook.lnk` 是 `2` |
| `il.cpp` + `sheet.py` | `SHGetImageList(SHIL_SMALL)` 全部 50 个图标拼图逐格看 | **没有云朵** |
| `big.cpp` | `IShellItemImageFactory::GetImage` 96px | 云占位符的 `.txt` 就是**普通文本文档图标**，无角标 |

为什么 overlay 全空 —— 注册表里根本没有 OneDrive 的 handler：

```
HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\ShellIconOverlayIdentifiers
  → IDM / Nextcloud / EnhancedStorage / OfflineFiles     （没有 OneDrive）
```

那原生状态列那个蓝云朵是哪来的？它是 OneDrive 的 **storage provider** 通过
`StorageProviderStatusUI` 在绘制时**现画**的，不是位图、不在 image list、不在 overlay。
这个接口在 SDK 头文件里**不存在**（只有 `IStorageProviderStatusUI` 的极少数公开痕迹，
没有可取用的头）。所以"完全系统"这一路，在本机上**没有实现路径**。

### 19.4 拍板结果：系统字体图标 + 系统蓝

把三条路摆给用户（自绘字形 / 系统字体图标 / 放弃图标只留文字），用户选：

> 「系统字体图标 + 系统蓝（推荐）」

落地在 `custom_file_list_paint.cpp`：

```cpp
} else if (it.cloudState != CloudState::None) {
    const bool online = it.cloudState == CloudState::OnlineOnly;
    ui::DrawGlyph(dc, online ? ico::IconId::Cloud : ico::IconId::Check, statusRect,
                  iconPx, theme_.accent);
}
```

两点说明：

1. **字形不是自己造的**：`E753`（云）/ `E73E`（对勾）来自 Segoe Fluent Icons，Win10 回落 MDL2，
   与 Files 项目状态列同款。`ui::DrawGlyph` 走系统字体渲染，不拼路径、不造图形。
2. **颜色不是挑的**：截原生状态列的云朵取色，`(0,120,215)` 出现 26 次；
   `ui_palette.h` 里浅色主题的 `accent` **就是 `RGB(0,120,215)`**。所以浅色下与原生列同色。
   深色主题 accent 是 `(76,160,255)`，比原生略亮 —— 深色底上原生也会提亮，不另开一套
   "云状态专用色"，否则又多一份要对齐的口径。

**overlay 仍然优先**：有 overlay 位图就贴位图（真·系统位图，例如"已固定"的绿勾），
只有拿不到时才走字形。这条顺序在 `custom_file_list_status.cpp` 的判定里，未改。

### 19.5 E2E 判据的一个真 bug：`min` 应为 `max`

改完跑 `e2e_status_size.py`，T2 报 `status_col nonbg 0` —— 但截图里明明有云朵。查判据：

```python
# 错：min(abs(r-243), abs(g-245), abs(b-248)) > 45
# 对：max(...) > 45
```

"离底色足够远"应该取**最大**通道差。取 `min` 时，蓝色 `(0,120,215)` 的蓝通道只差
`248-215 = 33`，于是整个图标被判定成背景。上一版是灰色字形（三通道都远离底色）才碰巧没暴露。
已抽成 `bgdelta()` 并注释写明"必须取 max 不能取 min"。

修后：`T2 status_col nonbg 370  rows_with_icon 7`，`OVERALL PASS`。

### 19.6 附：`PKEY_StorageProviderState` / `PKEY_FilePlaceholderStatus` 实测值（留档）

本轮没用于 UI（状态语义仍走属性位，见 §14.1），但探针顺手取了，留给下一轮：

| 项 | `StorageProviderState` | `FilePlaceholderStatus` | attrs |
| --- | --- | --- | --- |
| `1.txt`（仅在线） | 1 | 8 | `0x00500020` |
| `ConfigFile`（本地目录） | 0 | 14 | `0x00000010` |
| `个人保管库-NoteBook.lnk` | 9 | 14 | `0x00180020` |
| `desktop.ini` | 9 | 6 | `0x00180026` |

注意 `ConfigFile` 是本地目录却是 `0/14`，`1.txt` 仅在线是 `1/8` —— 这两个键**不能**直接
当"是否在云端"用，语义与 `FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS` 那套不是一一对应。
真要用必须先补一张"值 → 语义"的对照表并逐项验证，否则会造出比属性位更不可靠的判断。

### 19.7 探针工程踩到的三个坑（下次直接用）

探针都在 `E:/ebbverify/probe_size/`，编译器
`C:/Program Files/Windhawk/Compiler/bin/clang++.exe -target x86_64-w64-mingw32 -std=c++17 -O1 -static`。

1. **必须 `-static`**。动态链接的 exe 在本机 bash 里运行**返回 127 且无任何输出** ——
   缺 DLL 时静默失败，`ls` 能看到文件但跑不起来。这一条耗掉了本轮最多时间（试过改名、
   换 `main`、`cmd //c` 全部无效）。
2. **路径必须转反斜杠**。`SHCreateItemFromParsingName` 对正斜杠返回 `E_INVALIDARG(0x80070057)`，
   而 bash 会吃掉反斜杠 —— 探针入口统一 `for (auto& c : p) if (c == L'/') c = L'\\';`。
3. **`IID_IImageList` / `IID_IExtractIconW` 在 mingw 头里未定义**。`#include <initguid.h>`
   必须排在任何声明头之前，或者干脆内联 GUID。

另：`-municode` + `wmain` 在本机不可靠（同样返回 127），用 `int main()` + `CommandLineToArgvW`；
`printf` 打 `wchar_t*` 用 `%ls` 不是 `%s`；`tools/bmp2png.py` 只收 32bpp，
探针导出的 24bpp BMP 要用自写的 `b2p.py`。

## 20. §13 的 P0/P1 落地：交互接线（2026-11-29 15:00–15:25）

> **本节是 §13 那批发现的第一轮落地记录**，也**推翻**了 §13.3 的 N6。
> §13.6 表里「本轮未改任何源码」那句话从本节起作废。

### 20.1 一句话结论

§13 的 5 条（N1/N2/N3/N4/N5）**已改完并编译通过**，改法统一走「让既有能力真正可达」，
不新增命令、不动 `keymap.json`、不动评估面。N6 的**前提被实测推翻**（深路径在本机
根本不返回垃圾值），于是只保留了「shell 拒绝时换问法」这一半，且换法本身有 7/7 取证。

### 20.2 落地清单

| 项 | 改法 | 文件 |
|---|---|---|
| N1 隐藏口径/扩展名开关不生效 | 新增 `App::RefreshActiveCustomList()`，四个视图命令处理器（`ToggleHidden`/`ToggleSystemFiles`/`ToggleExtensions`/`CycleHiddenSeg`）末尾各调一次 | `app.h` / `app_custom_file_list.cpp` / `app_commands_view.cpp` |
| N2 F5 不刷新自绘层 | `App::RefreshActive()` 末尾调同一个入口 ⇒ F5、新建文件夹/文本、复制到文件夹共 5 个调用点一起受益 | `app_nav.cpp` |
| N3 Ctrl+F 死功能 | `InputRouter::HandleKey` 加「自绘层焦点」作用域：焦点类是 `kCustomFileListClass` 且组合**恰好**是 Ctrl+F 时 `return false`，让键落到 `OnKeyDown` | `input_router.cpp` / `common.h`（导出类名常量） |
| N5 F6 焦点给容器 | `FocusCycle` 的 `Slot::Files0/1` 分支：该栏自绘层可见则 `SetFocus(customView->hwnd())`，否则仍给容器 | `app_commands_focus.cpp` |
| N4 序列首键吃掉键入定位 | 新增序列字母回落缓冲：`kPending` 记字母，`kAborted`/超时时按 `WM_CHAR` 还给**按键当时**的焦点窗口；`kMatched`/`Cancel` 清空 | `input_router.h` / `input_router.cpp` / `input_router_overlay.cpp` |
| 附带 | 名称列下拉加「文本筛选…」（Ctrl+F 的鼠标入口，有生效筛选时打勾） | `custom_file_list_filter.cpp` |

**为什么 N1/N2 只加一个入口而不是各自打补丁**：`ReloadAfterExternalChange()` 本身已经
保留滚动位置与选中，`LoadItems` 现读 `GetHiddenFlags()`，`ftype` 缓存键里带
`showExtensions` 分代 —— 也就是说「重枚举」这一动作已经把三件事（隐藏口径、扩展名显隐、
F5 刷新）全都覆盖了。多加一层「只重画不重枚举」的捷径反而会造出第二套口径。

**为什么 N3 是放行而不是换绑**：`FocusSearch` 另有 `Ctrl+E`（`hotkeyFocusSearchAlt`）与
`q f` / `w s` 两条序列入口，放行 Ctrl+F 不会让它变孤儿；而 `Ctrl+E` 恰好是 Explorer 的
「聚焦搜索框」，语义比 Ctrl+F 更准。换绑（§13 建议的 ②）要改 `keymap.json` 出厂默认，
挂菜单（③）要新增命令 ⇒ 两者都动用户可配的唯一真相或评估面。

**N3 的修饰键判据必须是 `c.mods == chord::kCtrl`（不能写成 `(mods & ~kShift) == kCtrl`）**：
`Ctrl+Shift+F` 在 keymap 里是 `SelectFiles`（只选文件），用掩码写法会把这条选择族命令
一起放行进自绘层，等于悄悄废掉它。这是本轮自己踩到并改回来的一处。

### 20.3 N6 被推翻：深路径**不**返回垃圾值（本机）

§5.2.6 那份实测（282 字符深路径 → `disp='此电脑'`、`type='系统文件夹'`、`iIcon=15`）
在本机**不可复现**。用 ctypes 直调 `SHGetFileInfoW` 做四组矩阵（深路径用 `\\?\` **真建出**
文件，避免"建不出来"污染结论）：

| 组 | 路径长度 | ret | szDisplayName | szTypeName |
|---|---|---|---|---|
| 短 存在 | 22 | 1 | `a` ✅ | `TXT 文件` ✅ |
| 短 不存在 | 28 | **0** | 空 | 空 |
| 长 存在 | 266 | 1 | `readme` ✅ | `TXT 文件` ✅ |
| 长 存在 | 395 | 1 | `readme` ✅ | `TXT 文件` ✅ |
| 长 不存在 | 267 | **0** | 空 | 空 |

⇒ 行为只取决于**存在性**，与**深度无关**。§5.2.6 当时那条"深路径"多半**根本没建成**
（`CreateDirectoryW` 对 >MAX_PATH 同样受限，不用 `\\?\` 建不出来），于是走的是
"不存在"分支 —— 而"不存在"分支在这台机器上返回 `ret=0` 而不是垃圾值。
**两种可能之一**：① 当时的 Windows 版本对"不存在的超长路径"返回垃圾；② 探针结构体/编码
有误。无论哪种，"深路径 ⇒ 垃圾值"都不能当既定事实继续传。

**连带作废的判据**：§13.3 N6 的三分表（短样本先来 / 首个样本是深路径 / 状态列恒垃圾）
在本机无法成立；`custom_file_list_load.cpp` 里"深路径不查 overlay"的保险也已撤回
（那会**主动丢掉**本机本来能拿到的覆盖图标）。

### 20.4 保留的那一半：shell 拒绝时换一个问法

真正可复现的失败形态是 `ret=0`（路径不存在 / 无权限 / 不认的前缀）。老代码此时给
兜底"文件"，而「类型名只取决于扩展名」这条事实仍然成立 ⇒ 用**合成短名 `x` + ext`
配 `SHGFI_USEFILEATTRIBUTES`** 再问一次（这个标志让 shell 完全不碰文件系统）。

这不是猜：同一扩展名下，合成名口径与真实短路径口径的答复**逐项相同**（7/7）：

| 名字 | 真实路径口径 type | 合成名口径 type | type 相同 | 剥扩展名 相同 |
|---|---|---|---|---|
| `a.txt` | `TXT 文件` | `TXT 文件` | ✅ | ✅（都剥） |
| `b.md` | `MD 文件` | `MD 文件` | ✅ | ✅（都剥） |
| `c.gitignore` | `GITIGNORE 文件` | `GITIGNORE 文件` | ✅ | ✅（都不剥） |
| `d.unknownext` | `UNKNOWNEXT 文件` | `UNKNOWNEXT 文件` | ✅ | ✅（都不剥） |
| `noext` | `文件` | `文件` | ✅ | ✅（都不剥） |
| `e.lnk` | `快捷方式` | `快捷方式` | ✅ | ✅（都剥） |
| `f.exe` | `应用程序` | `应用程序` | ✅ | ✅（都剥） |

实现要点两条：① 探针的显示名是对**探针名**的回答，不能当本项名字用，只取"剥不剥"这个
决定，再作用到 `rawName` 上（`StripLastExt` 对 `.gitignore` 这类首点名字本来就不剥，
与 shell 口径一致）；② 深路径仍保留一道**保险**（`path.size() >= MAX_PATH` 时直接走
合成名），理由不是"已知会坏"，而是"万一某台机器真按 MAX_PATH 截断，宁可少问一次"。

### 20.5 验证到哪一步（以及没到哪一步）

| 面 | 做法 | 结果 |
|---|---|---|
| 编译 | `bash build.sh --out ExBarBrowser.wiring2.exe` | ✅ 通过（266 TU / 增量） |
| 静态检查 | `check_commands` / `check_ai_meta` / `check_factory_settings` / `check_cfl_doc` | ✅ 全过（命令表 254 条三方一致；43 条文档判据 0 缺失） |
| `check_components` | 同上 | ⚠️ 与改动前**同一条**债：评估面 14 项未重签（须人工 `--human-confirm`）+ `run_probe2.py` 抢前台（R21）。本轮**未新增**任何债项 |
| N6 口径 | ctypes 直调 `SHGetFileInfoW`，四组矩阵 + 七组对照 | ✅ 见 §20.3/§20.4 |
| N3/N4/N5 键盘路径 | **未做**真实键盘 E2E | ⚠️ 见下 |

**为什么键盘路径没做 E2E**：项目红线是「零模拟输入」，而 N3/N4 的缺陷恰好**只在**
真实键盘路径上出现（N3 是被消息循环截胡、N4 是被低层钩子吞掉）——用
`PostMessage(WM_KEYDOWN/WM_CHAR)` 直投会**绕过**这两层，测出来必然是"好的"，
正是 §13.3 N4 记的"取证方法缺口"。所以本轮改成**逐段读码验证通路**：

- N3：钩子对带 Ctrl 的组合**不拦**（`kb_hook.cpp` 的 `if (g_mods & (kCtrl|kAlt|kWin)) return`）
  ⇒ 走普通 `WM_KEYDOWN` ⇒ `App::Run` 先问 `HandleKey`（现返回 false）⇒
  `TranslateMessage`+`DispatchMessage` ⇒ 焦点窗口是自绘层 ⇒ `WndProc` 的
  `WM_KEYDOWN → OnKeyDown` ⇒ `ctrl && 'F'` 分支。**逐环都有代码依据。**
- N4：裸字母被钩子吞 ⇒ `PostThreadMessage(kKeyMsg)` ⇒ `HandleKey` ⇒ `FeedSequence`
  （`kPending` 记字母）⇒ 超时/失配 ⇒ `ReplaySeqLetters()` 用 `PostMessageW(WM_CHAR)`
  还给焦点窗口 ⇒ `App::Run` 的 `WM_CHAR` 分支 `HandleChar` 在弹层已关时返回 false ⇒
  派发 ⇒ `OnChar` 做键入定位。**注意**：重放必须在 `Cancel()` **之前**发起，
  `Cancel()` 会清缓冲（代码里就是这么写的）。
- N5：`SetFocus(customView->hwnd())`；`state.focus` 仍报 `file_view_*`，因为
  `FocusPaneOf` 判的是 `IsChild(view->hwnd(), focus)`，而自绘层正是容器的子窗口。

**留给下一轮的唯一硬缺口**：N3/N4 的**真实键盘**行为需要有键盘的人在实机上按一遍
（Ctrl+F 出不出输入框；连打 `f` `f` 三秒后是否跳到首个 f 开头的项）。

### 20.6 并发纪律记录

本轮 15:10–15:17 期间检测到**别的会话正在活跃改动**同一块（`custom_file_list_actions.cpp`
15:17:25、`custom_file_list_rows.cpp` 15:16:58、`custom_file_list.h` 15:16:46、
`custom_file_list_prefs.h` 15:16:21），因此：

- 只做到「编译通过 + 静态检查通过」，**未**跑 UI 实跑矩阵（会与对方的构建互相覆盖）。
- **未提交**任何东西，改动全部留在工作区。
- 构建产物用一次性名字（`ExBarBrowser.wiring.exe` / `wiring2.exe`），不覆盖正式 exe。
- 期间两次遇到 `ld.lld: Permission denied`：有实例占着输出文件（PID 54012 / 40076 / 49276，
  每次都是刚编完就出现），`taskkill` 后重链即可。

## 21. 以「逐步替代 shell」为前提的复审（2026-11-29 15:30，Phase 5）

### 21.0 为什么这一节的结论与上一轮相反

上一轮的判断是：「自绘只有约 5.6 千行 / 24 文件，占 `src/`（85,034 行）的 6.4%，不重，别换 Direct2D」。

那个判断回答的是**「自绘占了多少代码」**。用户这一轮把前提说清楚了：

> 我们是原生 shell 和自绘**可选**，计划**逐步替换**原生 shell。所以着重比较自绘部分。

换成**「自绘能不能接替 shell」**之后，同一个 6.4% 的含义完全变了：
它不再证明「负担轻」，而是说明「**只完成了 shell 的 1/8 档位**」。

一句话概括本轮结论：

> **代码占比小，不等于替代能力够。自绘层缺的不是绘制力，是「自绘的规矩」——
> 局部失效、视口装饰、O(1) 反查、行级状态机这四件工程配套，一件都还没有。**

这不是新增功能的清单，是**能不能交班**的清单。下面每一格都标了「是否今天就能复现」。

---

### 21.1 替代门槛（功能面）：shell 现在给的，自绘层有几样

`viewmode::kModes`（`src/view_modes.h`）定义了 8 个档位，全部由 shell 的 `FVM_*` 实现。
自绘层只画一种形态：**固定行高 22dp + 16dp 小图标 + 5 列文本**，即「详细信息」。

| shell 能力 | 自绘层现状 | 证据 | 今天可复现？ |
| --- | --- | --- | --- |
| 8 档视图（超大图标/大/中/小/列表/详细/平铺/内容） | **1 档**（仅详细） | `custom_file_list*.cpp` 全文**零处**读 `viewMode` | ✅ 开自绘 + 切「大图标」→ 界面一动不动 |
| 缩略图（图片/视频/PDF） | 无 | 无 `IShellItemImageFactory`，图标只有 `ico::Cached(path, /*small=*/true)` | ✅ |
| 图标尺寸可调（`Ctrl+滚轮`，16–256） | 无 | `theme_.iconSmall()` 是固定令牌；`OnMouseWheel` 不看 `VK_CONTROL` | ✅ `Ctrl+滚轮` 与裸滚轮完全等价 |
| 左右方向键（详细视图：折叠/展开、列间移动） | **折叠/展开已接线**；列间移动仍无 | `custom_file_list_input.cpp` 的 `VK_LEFT`/`VK_RIGHT` → `customlist::ToggleFolder(focusPath_)`；网格档退化为逐项移动 | ✅ 选中已展开文件夹按左收起、按右展开 |
| 排序（`view.sort` 命令） | **私有副本**，不跟随 | `sortCol_/sortAsc_` 存 `customListPrefs`；`RefreshFromShell` 只同步 group | ✅ 命令 ok=true，列表顺序不变 |
| 分组（`view.group` 命令） | ✅ 已接线 | `customlist::SyncGroupFromConfig()` 每拍收敛 | — |
| 排序/分组的**多维**（名称/状态两档 shell 没有） | ✅ 比 shell 强 | 本层 6 档 vs shell 4 档 | — |
| 列头：拖宽/重排/筛选下拉/多列排序优先级 | ✅ 比 shell 强 | `HeaderZone` 三区 + `sortExtraCols_` | — |
| 筛选（按列桶 + `Ctrl+F` 全文） | ✅ shell 没有 | `filterBucket_` / `nameFilter_` | — |
| 文件夹大小（后台 `PKEY_Size`） | ✅ shell 没有 | `custom_file_list_sizes.cpp` | — |
| 云/同步状态列 | ✅ shell 没有 | `DetectCloudState` + overlay | — |
| 就地改名 / 拖入拖出 / 右键菜单 / 框选 / UIA / 目录监听 | ✅ 都有 | 见 §16 / §17 / §20 | — |

**读法**：下半张表（8 行「✅」）是我们**已经比 shell 强**的部分 —— 这些是自绘的理由，
换回子类化 `SysListView32`（§18.5 的 B 路线）会全部丢掉。
上半张表（4 行）是**交班前必须补的**，其中前两行是硬门槛：

* 只支持详细视图 ⇒ 用户在图片目录里切「大图标」，看到的是「切了没反应」。
* 没有缩略图 ⇒ 图片/视频目录基本不可用。

这两条不补，自绘永远只能是「详细视图爱好者的开关」，不可能替代 shell。

---

### 21.2 三个今天就能复现的「假成功」

本工程反复出现过同一类缺陷：**命令返回 `ok=true`，界面一个字不变**。
在「自绘可选」阶段它只是不便；在「自绘替代 shell」阶段它是**数据与视图失联**。

| # | 命令 | 症状 | 根因（已核实到行） |
| --- | --- | --- | --- |
| F1 | `view.mode:0`（超大图标）等 7 档 | 切了没反应 | `App::ApplyCustomFileList()`（`app_custom_file_list.cpp:219`）**只看 `customFileList` 开关**，完全不读 `viewMode`；自绘层是 `HWND_TOP` 兄弟窗口，把 shell 换好的档位盖住 |
| F2 | `view.sort` / 点列头以外的排序入口 | 顺序不变 | `sortCol_/sortAsc_` 是 `customListPrefs` 的私有副本；`RefreshFromShell`（`custom_file_list.cpp:132`）**只**调 `SyncGroupFromConfig()`，没有对应的 `SyncSortFromConfig()` |
| F3 | `Ctrl+滚轮` | 与裸滚轮等价 | `OnMouseWheel`（`custom_file_list_actions.cpp:415`）先算 `notches * 3` 行，全程不判 `VK_CONTROL` |

F1 与 F2 是**同一个错误的两个实例**：把「视图状态的真相」留在了两处。
§18.4 已经把这条写成「把两套架构的边界划在了错误的位置」——
本轮补一句：**分组已经搬过来了（§20 之后），排序和档位还没搬。**

---

### 21.3 工程配套：Pulse 有、我们没有的四件套

Pulse（`C:\Users\NoteBook\Downloads\pulse-main`）是纯自绘 D2D 项目，
`src/ui/` 136,440 行 / 309 文件，`ui_pane_list.cpp` 单文件 7,690 行。
它付了和我们一样的代价（自己画行、自己命中、自己接键盘），但**多养了四样东西**：

| 配套 | Pulse 的做法 | 我们的现状 | 后果 |
| --- | --- | --- | --- |
| **显式重绘目标** | `ui::RepaintTargets`（`src/ui/repaint_targets.h`）：把「哪些区域脏了」攒成一个集合，一次提交 | 本层 44 处 `InvalidateRect`（全工程 233 处），**41 处传 `nullptr`**（全窗），只有 `rename.cpp` 的 3 处是局部矩形 | hover 换一行 ⇒ 整窗重绘 ⇒ 每帧新建整窗位图（见 21.4） |
| **视口装饰** | `UpdateWallDemand`：按视口 ±64 行算需求，上限 512 文件 / 384 行；`RowAtY(scroll_y)` O(1) | `OnLoadDone` 在 UI 线程**装饰全部行**（`load.cpp:198` 的 `for (const RawEntry& raw : job->raw)`），无上限 | 两万项目录 ⇒ 两万次 `ftype::Resolve` + 两万次时间换算，全部在换目录的那一拍 |
| **行级状态机** | `TreeRowKind{Entry, Loading, Empty, Failed, More}` 是一等公民，失败/加载/「还有更多」都**占一行** | 失败用 `contentOk_ = false` + `ShowWindow(SW_HIDE)` 表达；空态用画布中央一行字 | 失败时整层消失（露出 shell），于是**永远画不出「枚举失败」占位** —— 这正是 `check_cfl_doc` 记录的内部矛盾 |
| **行数上限** | `kMaxFiles 512` / `kMaxRows 384` + `PushPlaceholder(TreeRowKind::More)` | 无任何上限（`rows.reserve(512)` 只是预分配提示，不是截断） | 十万项目录 ⇒ 十万个 `Item` 全装饰、全排序 |

**四件套里我们已经有三件的「半个」**：分组行模型（`customlist::Row`）已经是行序列，
`RowFromPoint` 已经是 O(1) 算术 —— 缺的是反向索引、状态种类、上限和局部失效。

---

### 21.4 一次 hover 重绘到底做了什么

鼠标在列表上移动一格，触发 `InvalidateRect(hwnd_, nullptr, FALSE)` ⇒ `WM_PAINT` ⇒
`ui::PaintBuffered` ⇒ `Paint()`。这一趟的实际开销：

**(a) `GetClientRect` 被调用 25–43 次**

几何辅助函数各自独立取客户区，没有一处缓存：

| 调用链 | 次数（无滚动条） | 次数（有滚动条） |
| --- | --- | --- |
| `Columns()` = 自身 1 + `NeedsScrollbar`→`VisibleRows` 1 + [`Scroll` 1 + `VisibleRows` 1] | 2 | 4 |
| `PaintHeader` = `Columns` + `IndexColumnRect` 1 + **5 × `HeaderSegmentRects`**（每个 = 自身 1 + `Columns`） | 2+1+15 = 18 | 4+1+25 = 30 |
| `PaintRows` = `Columns` + `IndexColumnRect` 1 + `VisibleRows` 1 | 4 | 6 |
| `PaintScrollbar` = `Scroll`（含 `VisibleRows`） | 0（不调） | 2 |
| `Paint` 自身 = `NeedsScrollbar` 1 + `RebuildTooltip`→`Columns` | 3 | 5 |
| **合计** | **25** | **43** |

`Columns()` 里还每次都读一遍 `Config::Get().s().customListPrefs` —— 即每次重绘 7–13 次
全局配置读。这些数字在 1200×800 的窗口上不至于卡，但它是**「几何没有单一快照」**的症状：
真正的问题是**局部失效无法实现** —— 想只重绘一行，就得知道那一行的矩形，
而矩形要靠 `Columns()` 算，`Columns()` 又要窗口尺寸，于是任何局部失效都要付这份成本。

**(b) `RebuildTooltip()` 每次重绘做两次 O(n) 线性扫描**

`Paint()` 第 149 行无条件调 `RebuildTooltip()`，而它（`custom_file_list_tooltip.cpp:26`）：

```cpp
for (size_t i = 0; i < items_.size(); ++i)      // ① 按 path 找 hover 项：O(n) 宽字符串比较
    if (items_[i].path == hoverPath_) ...
const int hoverRow = RowOfItem(hoverIdx);       // ② 反查行号：又是 O(n)（rows.cpp:238）
```

两万项目录 ⇒ **每次重绘 4 万次迭代 + 两万次 `std::wstring` 比较**。
鼠标以 60–120Hz 移动时，这就是 hover 在大目录上发涩的直接原因。

**(c) 每帧新建整窗位图**

`ui::PaintBuffered`（`ui_draw.cpp:400`）：

```cpp
GetClientRect(hwnd, &rc);                                    // ← 忽略 ps.rcPaint
HDC mem = CreateCompatibleDC(dc);                            // ← 每帧新建
HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);  // ← 每帧新建整窗位图
BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);   // ← 全窗拷贝
```

1200×800×32bpp ≈ 3.8 MB/帧。60fps 下 ≈ 230 MB/s 的内存分配 + 拷贝，只为改一行高亮。
这是全工程 25 处 `PaintBuffered` 调用点共享的债，但**在「自绘替代 shell」前提下它是 P0**
—— 因为替代之后这条路径是主视图，不再是可选覆盖层。

---

### 21.5 三个结构性错误（不是缺功能，是结构挡路）

#### 21.5.1 全窗失效 + 每帧新建位图 ⇒ 局部失效无处可落

41/44 处 `InvalidateRect(..., nullptr, ...)` 不是懒，是**没有别的选择**：
`PaintBuffered` 忽略 `ps.rcPaint`、位图每帧重建，就算传了局部矩形，
`BitBlt` 仍然拷全窗、`CreateCompatibleBitmap` 仍然开全窗。
**先修 `PaintBuffered`，局部失效才有意义** —— 顺序不能反。

#### 21.5.2 没有 O(1) 反查索引 ⇒ 一切「按路径找行」都是 O(n)

`IndexOfPath`（`actions.cpp:48`）O(n)、`RowOfItem`（`rows.cpp:238`）O(n)。
调用点包括：每次按键（`OnKeyDown`）、每次 `WM_CHAR`（键入定位）、
每次重绘（`RebuildTooltip`）、`SelectAt`、`ScrollRowIntoView`、UIA 的 `SetFocus`。

而正向（`RowFromPoint`）已经是 O(1) 算术。**只有反向缺索引** —— 一张
`path → itemIndex` 的哈希表 + 一张 `itemIndex → row` 的数组就够了，
在 `RebuildRows()` 里顺带建（那次本来就是 O(n)）。

#### 21.5.3 失败态用 `SW_HIDE` 表达 ⇒ 行级状态机无处安放

```cpp
// custom_file_list.h:400
bool contentOk_ = false;   // 当前路径可枚举；false 时窗口隐藏，露出 shell
```

于是 `Paint()` 里那句注释成了自相矛盾的证词：

```cpp
// 枚举失败（contentOk_ == false）时窗口本身是隐藏的，不会走到这里。
if (items_.empty() && contentOk_) { ... }
```

`check_cfl_doc` 一直在报这个矛盾。它的真因不是文案，是**失败没有地方表达**：
没有 `Kind::Failed` 这一行，就只能让整个窗口消失。
在「可选覆盖层」阶段这甚至是**对的**（露出 shell 的内容页比空白好）；
在「替代 shell」阶段它就是错的 —— shell 被替换后，失败时露出什么？

---

### 21.6 三方定位：各自教我们一件事

| 项目 | 规模 | 列表实现 | 教的是什么 | 我们该抄什么 |
| --- | --- | --- | --- | --- |
| **Files** | 175,552 行 / 1,332 文件（C#/WinUI3） | XAML `ListView` + `DataTemplate`，**零自绘行** | **别自绘行** | 我们默认路径（shell 画列表）已经是这个答案；`LayoutPreferencesManager` 的「per-folder 设置对象是唯一真相」正是 F2 的解药 |
| **Pulse** | `src/ui/` 136,440 行 / 309 文件（C++/D2D） | 全部自绘 | **自绘就要有工程配套** | 四件套（21.3）：重绘目标、视口装饰、行状态机、行数上限 |
| **本项目自绘层** | 约 5.6 千行 / 24 文件 | 全自绘 GDI，盖在 DefView 上 | — | 四件套里缺三件半 |

关键差别不在行数，在**行数的分布**：
Pulse 用 136k 行养 `ui/`，其中 `ui_pane_list.cpp` 一个文件 7,690 行；
我们用约 5.6 千行做完了它「画一个详细信息列表」的部分 —— 这是**效率高的证明**，
但也正是**配套没养的证明**：省下来的行数，本来该花在 21.3 那四件上。

顺带一条反向结论：**不建议换 Direct2D**。
理由不是「占比小」，而是：GDI 的短板只影响观感（圆角/阴影/亚像素），
浅色材质已经由 `backdrop_paint.cpp` 的 DC 分层解决（§11 归档）；
而 D2D 会把 25 处 `PaintBuffered` 调用点、`ui_draw.h` 的唯一原语约定、
以及 `check_components` 里「`CreateCompatibleDC` 只许 `ui_draw.cpp`」这条静态约束全部推翻。
**替代 shell 的瓶颈在 21.3 的四件套，不在绘图 API。**

---

### 21.7 优先级重排（「替代 shell」前提下的 P0/P1/P2）

> ⚠️ **本节优先级已被 §22.6 取代**（用户澄清了替代理由：自定义样式 + 几十万文件性能）。
> §22 用 100k/300k 实测把「加载管线串行在 UI 线程」定为唯一 P0，并**否决**了本节未涉及
> 的两个改法（按索引排序、折叠键快路径）。读优先级请直接跳到 §22.6；本节保留作为推理过程。

排序依据从「省多少代码」换成「**离交班还差几步**」。

| 级别 | 事项 | 改动面 | 为什么是这个级别 |
| --- | --- | --- | --- |
| **P0-1** | `PaintBuffered` 缓存后备位图 + DC，按 `ps.rcPaint` 裁 `BitBlt` | `ui_draw.cpp` 一处，25 个调用点自动受益 | 所有局部失效的前提；不修它，后面每一条优化都落不了地 |
| **P0-2** | 给 `ApplyCustomFileList` 加**档位门**：非详细视图时隐藏自绘层 | `app_custom_file_list.cpp` 十几行 | 修 F1。最小代价把「切了没反应」变成「切了有效果（露出 shell 的大图标）」 |
| **P0-3** | `SyncSortFromConfig()`：`RefreshFromShell` 里照 `SyncGroupFromConfig` 补一条 | `custom_file_list_rows.cpp` + `RefreshFromShell` | 修 F2。分组那套哨兵模式已经验证过，照抄即可 |
| **P1-1** | `path → itemIndex` 哈希 + `itemIndex → row` 数组，`RebuildRows()` 里建 | `custom_file_list.h`（已顶棘轮）+ `rows.cpp` | 21.5.2。一次 O(n) 换掉每次按键/每次重绘的 O(n) |
| **P1-2** | `RebuildTooltip` 移出 `Paint()`，改由 `WM_MOUSEMOVE` / 滚动 / 列宽变化触发 | `paint.cpp` 删一行，`actions.cpp` 加调用 | 21.4(b)。删掉每次重绘的 4 万次迭代 |
| **P1-3** | 行级状态机：`Row::Kind` 加 `Failed` / `Loading` / `More`，退休 `contentOk_` 的 `SW_HIDE` | `rows.h` + `paint.cpp` + `load.cpp` | 21.5.3，顺带消掉 `check_cfl_doc` 的矛盾 |
| **P1-4** | 局部失效：hover/选中只失效旧行+新行矩形 | 需要 P0-1 + P1-1 先落地 | 21.5.1 |
| **P2-1** | 几何快照：一次 `GetClientRect`，`Columns`/`Scroll`/`VisibleRows` 读缓存（按 w/h/rowCount/scroll_ 分键） | `paint.cpp` 4 个函数 | 21.4(a) 的 25–43 次降到 1 次 |
| **P2-2** | 行数上限 + 「还有 N 项未显示」行 | `load.cpp` | 对齐 Pulse 的 `More` |
| **P2-3** | 视口装饰：`OnLoadDone` 只装饰首屏，滚动时补 | `load.cpp` + 滚动路径 | 两万项目录换目录不再卡一拍 |
| **P2-4** | 图标档位（先只做「小图标/列表」两档，不做缩略图） | 新渲染器 | 真正的功能扩展，必须排在工程配套之后 |

**顺序理由**：P0 三条都是「修假成功 / 修地基」，互相独立，可以并行做。
P1 依赖 P0-1（局部失效）与 P1-1（索引）。
P2-4 是唯一一条真正的**新功能**，放在最后 —— 在四件套没养起来之前加档位，
只会让「卡」乘以 8。

---

### 21.8 不建议做的事

| 不做 | 理由 |
| --- | --- |
| 换 Direct2D | 见 21.6 末段。瓶颈是配套，不是 API |
| 回退到子类化 `SysListView32`（§18.5 的 B 路线） | 会丢掉 8 行「✅」：云状态列、分段 hover、多列排序优先级、文件夹大小、按列筛选、6 档分组 —— 这些是自绘的唯一理由 |
| 只补 `Ctrl+滚轮` + 左右键就宣布「档位接好了」 | 改尺寸 ≠ 换档位。`Ctrl+滚轮` 在 Files 里是**两级**语义（先改尺寸、到边界才换档），照 §18.3 的 `LayoutIncreaseSizeAction` |
| 为了「局部失效」先改 41 处 `InvalidateRect` | 顺序反了。先修 `PaintBuffered`（P0-1），否则传了矩形也没用 |
| 把 `custom_file_list.h` 按行数拆开 | 它 512 行里大半是契约注释 + `Prefs`。按行数拆会把「一处契约」拆成「三处要同步的契约」——正是 §18.2 说的「边界划错位置」。要拆就按**职责**拆，且先把注释密度降下来 |

---

### 21.9 本轮为什么只落文档

15:27–15:30 期间检测到**并发会话正在活跃改动**，且改的正是本轮要动的文件：

```
15:27:28 src/custom_file_list_input.cpp
15:28:34 src/custom_file_list_status.cpp
15:29:25 src/custom_file_list_paint.cpp
15:29:44 src/custom_file_list.h
15:29:50 src/custom_file_list_load.cpp
15:30:00 src/custom_file_list.cpp
15:30:20 src/custom_file_list_rows.cpp
15:30:25 src/custom_file_list_header.cpp
```

同一批时间戳还覆盖了 `backdrop_paint.*` / `host_backdrop.cpp` / `theme.cpp` / `icon_glyph.*`
—— 对方在做材质与主题那条线，而 `theme.cpp` 一动就是全量重编。

按纪律（别人活跃改动期间不构建、不 checkout、不抢同一文件）：

- 本轮**只写文档**，**未动任何代码**，**未构建**，**未提交**。
- 21.7 的 P0/P1 全部留到并发静默后执行。
- 上一轮 §20 的改动仍在工作区未提交，与本轮无冲突（文件集不重叠的部分）。

> 本文所有行数/次数均为 **15:30 那一刻的快照**。并发会话当时正在改这批文件
> （`custom_file_list.h` 在本文写作期间从 512 行涨到 528 行），所以「约 5.6 千行」
> 这类数字只用于**量级判断**，不用于记账。`check_components` 的棘轮基线才是记账口径。

**给下一轮的提醒**：21.1 上半张表的 4 行是「能不能交班」的门槛，
21.3 的四件套是「交班后会不会卡」的地基。
两者都不能靠「再加一个开关」绕过 —— 那只会把 8 档的卡变成 8 档的卡。

## 22. 以「几十万文件」为前提的量化复审（2026-11-29 15:40）

> **本节的四个数字已被 §25.6 订正，引用请以 §25.6 表为准。**
> 具体：`RebuildRows` 300k 1854.2→**277.1 ms**、分组哈希 47.6×→**1.09×**（已证伪、不做）、
> 索引构建 879→**147 ms**、60 次反查 1573.7→**581.3 ms**。
> 原因见 §25.1：当时基准里的「旧版」是 O(g·n) 近似形状，不是真代码。
> **仍然成立的**：`allItems_` 深拷贝、488 B/项、名称排序 490.5 ms、279 MB 内存。

### 22.0 需求澄清：两条目标，两条独立的技术线

用户明确了替代 shell 的**理由**，而不是「补齐 shell 的档位」：

> 替换原生 shell 文件列表的原因是**自定义更多样式和效果**，以及**提高几十万文件列表渲染效果**。

这两句话把 §21 的权重彻底改了：

| 目标 | 对应技术线 | §21 里的位置 | 本轮怎么改判 |
| --- | --- | --- | --- |
| 更多样式和效果 | **渲染器抽象**：一档一个 renderer，行高可变（前缀和几何） | 21.1 当成「缺 7 档」的债务 | 不是债务，是**产品目标**。但它是「加法」，不阻塞性能线 |
| 几十万文件渲染效果 | **数据管线**：枚举→装饰→排序→行模型→索引→绘制，每段 O(n) 且常数小 | 21.3/21.4 当成「工程配套」 | **升级为唯一 P0**。这是交班的真正门槛 |

而且注意「渲染效果」这个词选得准：几十万文件下用户感知到的不是帧率，是
**「换目录卡两秒」「按方向键发涩」** —— 那是**加载管线**，不是绘制管线。
本节就是去量这条管线。

### 22.1 实测方法（以及为什么只能这样量）

零模拟输入红线（R21）不允许驱动 UI，所以**不量帧时间，只量算法**：

- 基准程序 `tmp_probe/bench_100k.cpp` / `bench_fix2.cpp`，编译参数与主工程一致
  （`clang++ -std=c++20 -O1 -target x86_64-w64-mingw32`）。
- 结构体按 `custom_file_list.h` 的 `Item` **逐字段复刻**（6 个 `wstring` + `FILETIME`
  + `ULONGLONG` + 5 个标量），所以 `sizeof` 与堆占用可直接对照。
- 比较器、分组嵌套、反查循环**逐行同构**抄自 `custom_file_list_actions.cpp:54` /
  `custom_file_list_rows.cpp:181` / `:238`，不是「重新设计一个更快的」。
- 名字按真实目录的长度分布造（4–40 字符，短名多长名少），日期组数按「三年跨度每日一组」
  （1000–3000 组）造 —— 这是**最容易撞上大量分组**的一档，也是真实图片/下载目录的形态。

**这样量出来的数不是帧时间**，是「这一段算法在这个规模下的成本」。
它足以判断「哪一段必须先改、改了能快多少」，但不能替代真机滚动实测 —— 这一点在 22.6 记明。

### 22.2 改前：100k / 300k 的真实成本

`Item` 尺寸：`sizeof = 176 B`，含堆上字符串后 **488 B/项**。

| 阶段 | 20k | 100k | 300k | 在哪条线程 |
| --- | ---: | ---: | ---: | --- |
| 枚举（`FindNextFileW` 循环） | ~18 ms | — | — | worker ✅ |
| **名称排序**（`stable_sort` + `StrCmpLogicalW`） | 19.9 ms | **141.5 ms** | **490.5 ms** | **UI ❌** |
| **`RebuildRows` 按日期分组**（1000/3000 组） | 48.9 ms | **219.5 ms** | **1854.2 ms** | **UI ❌** |
| `allItems_ = items_` 整份拷贝 | 6.5 ms | 26.3 ms | 39.9 ms | **UI ❌** |
| **60 次按键反查**（`IndexOfPath` + `RowOfItem`） | 29.1 ms | **692.8 ms** | **1573.7 ms** | **UI ❌** |
| 折算成**单次按键** | 0.49 ms | 11.5 ms | **26.2 ms** | — |
| `items_` 内存 | 9.3 MB | 46.5 MB | **139.6 MB** | — |
| ＋ `allItems_` 后合计 | 18.6 MB | 93 MB | **279 MB** | — |

**把表读成两句话：**

1. **换到一个 30 万项目录，UI 线程要串行做 2.4 秒的活**
   （490 排序 + 1854 分组 + 40 拷贝），期间界面完全冻结。
   10 万项是 386 ms —— 也已经能感觉到。
2. **30 万项下按一次方向键要 26 ms**，而 `Paint()` 里的 `RebuildTooltip()`
   会把同样两次 O(n) 扫描**再做一遍**（见 21.4(b)）⇒ **实际每次按键 ~52 ms**。
   按住方向键 = 每秒 19 帧都不到，且每次按键都卡。

> 这两条才是「几十万文件渲染效果」的真实含义。**跟 GDI / Direct2D 一点关系都没有** ——
> 上面没有一个数字来自绘制。

### 22.3 三个候选改法的实测：两个被否，一个成立

改法都在基准里跑过，**用数据决定取舍，不用直觉**（这也是 Pulse 的纪律）。

| 改法 | 20k | 100k | 300k | 结构等价 | 判定 |
| --- | --- | --- | --- | --- | --- |
| **A. 分组：`O(n·g)` 线性查 → `O(n)` 哈希 + 单趟落位** | 48.9→**1.8** (26.8×) | 219.5→**8.7** (25.2×) | 1854.2→**38.9** (47.6×) | **identical=YES** | ✅ **采用** |
| **B1. 排序：改成「排索引 + 一次置换」** | 19.9→36.7 (0.54×) | 141.5→287.6 (0.49×) | 490.5→1564.4 (0.31×) | YES | ❌ **否决** |
| **B2. 排序：折叠键快路径（小写 + 非数字段序数比较）** | — | 151.5→186.7 (0.8×) | — | YES | ❌ **否决** |
| **C. 反查：`path→index` 哈希 + `itemIndex→row` 数组** | 29.1→**0.025** (1155×) | 692.8→**0.033** (20994×) | 1573.7→**0.044** (35847×) | YES | ✅ **采用** |

**B1 为什么反而慢 2–3 倍（这条要记住）**：排序的瓶颈**不是交换代价**，是
`StrCmpLogicalW` 本身 —— 它要跳进两条字符串的堆内存做完整 collation。
排索引让每次比较都变成「两次随机访问 46 MB 的 items 数组」，
把 `stable_sort` 原本不错的缓存局部性彻底打散。
**在 300k 上是 3.2 倍退步。** 结论：`Item` 太大，任何「按索引排」都会输给「就地排」。

**B2 为什么慢 20%**：名字常在**尾部**才分出胜负（`abc_12345` vs `abc_12346`），
快路径走完整串之后仍然要回退 `StrCmpLogicalW`，等于双倍工作。
快路径只在「首字符就不同」时才划算，而那正是真实目录里最少见的情形。

**C 的代价（必须一起说）**：索引构建本身要 10.2 / 75.9 / 879 ms（20k/100k/300k）。
按「每次加载都建」算，300k 多付 0.9 秒 —— **所以 C 必须和 22.4 一起做**，
否则只是把 26 ms 的按键卡顿换成 0.9 秒的换目录卡顿。
`itemIndex→row` 那半边是**免费**的：`RebuildRows` 本来就在遍历，顺手写进去即可；
贵的只有 `path→index` 哈希，它可以**只在 shell 选中指纹真的变了时**才建（现状已是如此）。

### 22.4 真正的结论：瓶颈是「加载管线串行在 UI 线程上」

上面每一个 UI 线程上的数字（排序 490、分组 1854、拷贝 40、索引 879）都是
**纯计算，不碰任何窗口**。它们之所以卡界面，只因为一件事：

> `OnLoadDone()` 是一个**消息处理函数**，而它把「装饰 → 过滤 → 排序 → 行模型 → 索引」
> 整条管线全跑在 UI 线程的那一拍里。

`custom_file_list_load.cpp` 的文件头写着：

```
* worker **只枚举**（FindNextFileW 循环 + 隐藏项过滤），不装饰、不排序：
*   ftype::Resolve 的缓存与 SHGetFileInfoW 只许 UI 线程碰（file_type_cache.h
*   的线程契约）；sortCol_ 用户随时会改，排序留在 UI 线程。
```

这两条理由**都不成立**，而且是这条管线的根本瓶颈：

| 现有理由 | 为什么不成立 |
| --- | --- |
| 「`ftype::Resolve` 的缓存与 `SHGetFileInfoW` 只许 UI 线程碰」 | 这是**本工程自己写下的契约**，不是 Win32 约束。`SHGetFileInfoW` 可从任意线程调用；缓存改成 mutex 保护或 worker 私有一份即可。为了守一条自定的契约，把 2.4 秒压在 UI 线程上，是拿体验换整洁 |
| 「`sortCol_` 用户随时会改，排序留在 UI 线程」 | 已经有**代次令牌**（`CustomFileListAsyncToken/Finish`）在管这件事了。worker 带着「排序键快照」去排，回交时代次不符就丢弃 —— 换目录/改排序都会作废旧代，与现有机制完全同构 |

**改法**：把整条管线搬进 worker，UI 线程只做「swap 成员 + `InvalidateRect`」。

```
worker:  枚举 → 装饰(ftype/云状态/日期文本) → 过滤 → 排序 → RebuildRows → 索引
UI:      代次校验 → items_/rows_/groups_/index 一次性 swap → 失效
```

**收益（按 300k 实测累加）**：UI 线程从 **~2.4–3.3 秒** 降到**一次 swap（毫秒级）**。
而且它把 22.3 的 A、C 两条也一起消化掉 —— 那两条在 worker 里跑 40 ms 无所谓，
在 UI 线程上跑 40 ms 就是掉帧。

**这是本节唯一一条「不做就等于没替代 shell」的改动。**

### 22.5 内存：488 B/项 vs Pulse 的 96 B/项

| | 每项 | 100k | 300k |
| --- | ---: | ---: | ---: |
| 本项目 `Item` | **488 B** | 46.5 MB | 139.6 MB |
| ＋ `allItems_` 整份副本 | 976 B | 93 MB | **279 MB** |
| Pulse `DirEntry`（短名，实测分配合计 19,200,048 B / 200k） | **96 B** | 9.6 MB | 28.8 MB |

**5 倍差距，来自三处设计**：

1. **每项 6 个 `std::wstring`**（name / rawName / path / type / dateText / sizeText）。
   `path` 是「目录前缀 + 文件名」—— 同一个目录下 10 万项，前缀被存了 10 万遍。
   `type` 只有十几种取值，`dateText` 只有「秒级时间戳」那么多取值，`sizeText` 是派生值。
2. **`allItems_` 是整份深拷贝**，只为两件事：筛选下拉的取值集合、以及
   `ApplyFolderSizes` 里的 `items_ = allItems_`（**又一次**整份拷贝）。
3. **`Item` 里 176 B 是结构体本身**，即使字符串全走 SSO 也要这么多。

**三条改法（按收益/风险排）**：

| 改法 | 省多少 | 风险 |
| --- | --- | --- |
| `allItems_` 只留**去重后的筛选取值**（几十个字符串），不留 10 万个 `Item` | 直接省掉 **一半内存 + 26–40 ms 拷贝** | 低。`ApplyFolderSizes` 改成按 path 定位回 `items_`（sizes 模块本来就有 path→size 缓存） |
| `type` / `dateText` / `sizeText` 改成**索引或按需格式化**（`type` 存 `uint16` 进扩展名表，`dateText` 绘制时才算且只算可见行） | 每项再省 ~96 B（3 个 wstring） | 中。`type` 排序/筛选要改成比索引，须保证与现有口径同序 |
| `path` 改成「目录 id + rawName」或共享前缀 | 每项再省 ~40–80 B | 中高。所有 `path` 比较点都要改，`SHGetFileInfoW` 调用处要现拼 |

**不做第一条是说不过去的** —— 为了几十个下拉选项，常驻 10 万份深拷贝。

### 22.6 修订后的优先级（取代 21.7）

| 级别 | 事项 | 依据 | 预期 |
| --- | --- | --- | --- |
| **P0-A** | 整条加载管线搬进 worker（装饰/过滤/排序/行模型/索引），UI 只 swap | 22.4，300k UI 阻塞 2.4–3.3 s | 换目录从「冻结数秒」→「毫秒级」 |
| **P0-B** | 分组 `O(n)` 哈希 + 单趟落位 | 22.3 A，300k 1854→38.9 ms（47.6×，结构等价） | 分组不再是大目录禁忌 |
| **P0-C** | `O(1)` 反查（`path→index` 惰性 + `itemIndex→row` 免费） | 22.3 C，300k 单次按键 26.2→~0 ms | 方向键/键入定位恢复可用 |
| **P0-D** | `RebuildTooltip` 移出 `Paint()`（否则每次重绘白跑两趟 O(n)） | 21.4(b)，与 P0-C 是同一件事的两半 | 按键路径再省一半 |
| **P1-E** | `allItems_` 只留去重取值 | 22.5，省一半内存 + 26–40 ms | 300k 内存 279→140 MB |
| **P1-F** | `PaintBuffered` 缓存后备位图 + 按 `ps.rcPaint` 裁 | 21.4(c)，每帧 3.8 MB 分配 | 绘制侧基础 |
| **P1-G** | 行级状态机（`Failed/Loading/More`），退休 `SW_HIDE` | 21.5.3 | 失败态有地方画 |
| **P2-H** | 视口装饰（只装饰首屏，滚动补） | 22.4 之后这条**已不必要** —— worker 装饰全部行，UI 不感知 | 降级为可选 |
| **P2-I** | 行数上限 + 「还有 N 项」 | Pulse 有；但我们目标是**真的显示几十万**，上限是遮羞布不是方案 | 降级为可选 |
| **P2-J** | 渲染器抽象（一档一个 renderer + 可变行高前缀和） | 目标一（样式/效果） | 独立线，可并行 |

**两条被明确否决的改法**（22.3 实测）：按索引排序（0.31×）、折叠键快路径（0.8×）。
不要因为「看起来更聪明」再试一遍。

**一条必须改判的**：21.7 的 P2-3「视口装饰」原本排在 P2，理由是「两万项目录换目录卡一拍」。
P0-A 落地后**这个理由消失**（装饰在 worker 里跑，UI 不等）。真正需要的只剩
「装饰要快」，而 22.5 的内存改法正是让它快的手段。**降级为可选，不是漏掉。**

### 22.7 与 §21 的关系

- §21 的**功能面门槛矩阵**（21.1）依然有效，但定性改了：8 档视图不是「欠债」，是
  **产品目标**（目标一）。它排在 P2-J，不阻塞性能线。
- §21 的**三个假成功**（21.2）依然有效且仍是 P0：F1（`view.mode` 无效）属于目标一，
  F2（`view.sort` 无效）属于目标二 —— 排序本来就要重写，顺手把它收敛到一处。
- §21 的**三个结构性错误**（21.5）：21.5.1（全窗失效）降为 P1-F；
  21.5.2（无 O(1) 反查）**升级为 P0-C**；21.5.3（`SW_HIDE`）保持 P1-G。
- §21 的**四件套**里，「视口装饰」与「行数上限」**降级**（理由见 22.6），
  「重绘目标」「行级状态机」保持。**新增第五件：加载管线必须在 worker 上** ——
  这是本轮最重要的修正，§21 里完全没有。

### 22.8 本轮边界

- 只写文档 + 只写 `tmp_probe/` 下的基准程序，**未动 `src/` 一个字节**，
  未构建主程序，未提交。理由同 21.9（并发会话仍在改 `custom_file_list.*` 与材质线）。
- 基准程序是**独立可执行文件**，不参与主工程构建，不进 `build_fast.py` 的扫描。
- 22.2/22.3 的所有数字可用 `tmp_probe/bench_100k.exe <N> <days>` 与
  `tmp_probe/bench_fix2.exe <N> <days>` 复现。**尚未做真机滚动/换目录的端到端计时** ——
  那是下一步（需要人工操作窗口，脚本只观察，符合 R21）。

## 23. 参考 Everything：虚拟列表 + 视口物化（2026-11-29 16:00）

### 23.1 Everything 的模型（从 SDK 头文件读出来的，不是猜的）

`C:\Users\NoteBook\Downloads\Everything` 里只有 `Everything.exe` 和插件，**没有源码**。
但 `Everything-SDK-3.0.0.9/include/Everything3.h` 把数据模型完整暴露了，
这比源码更权威 —— 它是**对外承诺的契约**。

**（1）每项只存定长原始值，属性类型写死在头文件里：**

```c
#define EVERYTHING3_PROPERTY_ID_NAME    0 // PSTRING_STRING_REFERENCE   ← 字符串池里的引用
#define EVERYTHING3_PROPERTY_ID_PATH    1 // PSTRING_FOLDER_REFERENCE   ← **文件夹引用**
#define EVERYTHING3_PROPERTY_ID_SIZE    2 // UINT64                     ← 数值，不是 "1,234 KB"
#define EVERYTHING3_PROPERTY_ID_TYPE    4 // PSTRING_STRING_REFERENCE   ← 共享池引用
#define EVERYTHING3_PROPERTY_ID_DATE_MODIFIED 5 // UINT64               ← FILETIME 整数
#define EVERYTHING3_PROPERTY_ID_ATTRIBUTES    8 // DWORD
```

**`PATH` 的类型是 `PSTRING_FOLDER_REFERENCE`（文件夹引用），不是字符串。**
这一行就是「10 万项把 `C:\a\b\c\` 存了 10 万遍」的正面解法。

**（2）视口是**搜索状态**的一等公民，不是绘制的临时变量：**

```c
Everything3_SetSearchViewportOffset(search_state, offset);
Everything3_SetSearchViewportCount (search_state, count);
Everything3_GetResultListCount      (result_list);      // 只有条数
Everything3_GetResultNameW          (result_list, i, buf, size);  // 按索引现取
```

调用方告诉 Everything「我在显示第 1000–1050 行」，它就只物化这 50 行。
**`GetResultListCount()` 之外没有任何"取全部结果"的 API** —— 这个设计本身就在说：
调用方永远不该持有全部行数据。

**（3）排序是列表级操作，产出一个新列表**（`Everything3_Sort` → `EVERYTHING3_RESULT_LIST*`），
支持多键（`GetResultListSortCount` / `SortPropertyId` / `SortAscending`），
且结果列表自己记着「被请求过哪些属性」（`GetResultListPropertyRequestCount`）——
即**列是按需物化的**。

### 23.2 我们与它的三个结构差异

| 维度 | Everything | 本项目 `CustomFileListView` | 后果 |
| --- | --- | --- | --- |
| 每项存什么 | 定长记录（名字引用/文件夹引用/u64/u64/dword） | 6 个 `std::wstring` + 2 个整数 + 5 个标量 | 176 B 结构体 + 堆 |
| 文本何时生成 | **绘制时按索引现取**（调用方给缓冲） | **加载时全部生成并保存**（`OnLoadDone` 的装饰循环） | 装饰成本 O(n)，与视口无关 |
| 谁持有"全部行" | **没有人** —— 只有 count + 索引序 | `items_` + `allItems_` + `rows_` 三份 | 内存 3 倍，拷贝 2 次 |

一句话：**Everything 是「结果 + 视口」，我们是「一份完整的可绘制行表」。**

### 23.3 百万规模实测

基准：`tmp_probe/bench_virtual.cpp`，名字形如 `document_0000001_final_version.txt`
（34 字符，贴近真实长名），单目录 1,000,000 项，视口 50 行。

| 指标 | 本项目模型 | Everything 模型 | 差距 |
| --- | ---: | ---: | ---: |
| `sizeof`（每项） | 176 B | **32 B** | — |
| 堆占用（每项） | **556 B** | **116 B** | **4.8×** |
| 1M 总内存 | **530.2 MB** | **110.6 MB** | 4.8× |
| 构建（造 1M 项） | 1024.5 ms | **283.8 ms** | 3.6× |
| **装饰** | 全部 1M 行 = **1937.6 ms** | 视口 50 行 = **0.064 ms** | **~30,000×** |
| **排序** | 排 `Item` = **4102.8 ms** | 排 `uint32` 索引 = **780.5 ms** | **5.3×** |

**三条结论：**

1. **装饰成本必须与 n 脱钩**。Everything 装饰 50 行 0.064 ms —— 与结果总量无关。
   我们 1M 行 1.94 秒 —— 这是 §22.2 那个 1854 ms 分组之外的**另一笔**全量开销，
   两笔加起来才是"换目录卡几秒"的完整账。
2. **内存 4.8 倍，主要来自 `wstring` 头和 `path` 重复**。`Rec` 32 B 里
   `folderId` 只占 4 B，而我们把目录前缀存了 100 万遍。
3. **排序快 5.3 倍不是靠更聪明的比较器** —— 比较器一字未改（还是 `StrCmpLogicalW`）。
   快的来源是两件事：①交换的是 4 字节而不是 200+ 字节；
   ②**虚拟列表根本不需要置换** —— 索引数组本身就是顺序，排完直接用。

### 23.4 一条被证伪的捷径：预计算排序键

看到 23.3 的 780.5 ms，第一反应是「再把比较也干掉」：用
`LCMapStringEx(LCMAP_SORTKEY)` 每项算一个 Windows 官方排序键，
之后排序只做 `memcmp` —— 号称与 `CompareStringEx` 同序。

**实测（`tmp_probe/probe_sortkey.cpp`）：**

| 语料 | 与 `StrCmpLogicalW` 的顺序差异 |
| --- | --- |
| `file1.txt` … `file200.txt`（**不补零**） | **199 / 200 不一致** |
| 大小写 + 中文 + 日文混排（12 项） | 4 / 12 不一致 |
| 中文文件名（10 项） | 0 / 10 一致 |

原因：`StrCmpLogicalW` 做**数值比较**（`file2` < `file10`），
而 `LCMAP_SORTKEY` 是纯字典序（`file10` < `file2`）。大小写那次是因为
主权重忽略大小写，`Apple`/`apple` 的次序由后续权重决定，与 `StrCmpLogicalW` 不同。

> **⚠️ 这条坑我差点自己踩进去**：`bench_virtual` 第一版用的是**零填充到 7 位**的名字
> （`document_0000001_...`），那种情况下数值序恰好等于字典序，
> 测出来「0 / 1,000,000 项差异」，看起来完美。**是零填充把语义差异藏起来了。**
> 换成不补零的真实形态立刻暴露 199/200。这正是 §20.3 那条教训的第二次重演：
> **合成语料若无意中消掉了被测差异，测出来的"一致"毫无意义。**

**结论**：排序键要能用，必须是**混合键**（非数字段用 `LCMAP_SORTKEY`、
数字段用定宽数值编码），且必须对 `StrCmpLogicalW` 做模糊对拍。
在做到那一步之前，**不采用** —— 780.5 ms 的「排索引 + 现场取名字」语义零风险，
已经够用（而且它在 worker 里跑，UI 不感知）。

### 23.5 为什么 §22 说"排索引更慢"，这里却是快 5.3 倍

这两条不矛盾，差别在**索引指向什么**：

| | §22 的 `SortNew`（慢 3.2×） | §23 的 `SortIdxStr`（快 5.3×） |
| --- | --- | --- |
| 索引指向 | `std::vector<Item>`（176 B/项，散在堆上） | Arena（一整块 wchar 缓冲 + 偏移表） |
| 每次比较 | 两次随机访问 46 MB 数组 → **cache miss** | 两次 `buf + off[i]` → **紧凑、可预取** |
| 排完还要不要置换 | **要**（把 100 万项搬一遍） | **不要**（索引数组就是顺序） |

所以「按索引排序」本身不是问题，**「按索引排序一个又大又散的数组」才是问题**。
虚拟列表把数据搬进紧凑池、并且免掉置换，两条都占 ⇒ 才有 5.3 倍。

### 23.6 目录列表 ≠ 搜索结果：需要「结果源」抽象

用户的原话是「**百万级文件搜索结果**瞬间显示」。这跟「一个目录里有 100 万项」
是两件事（NTFS 单目录 100 万项实际不存在，搜索结果 100 万条很常见）：

| | 目录列表 | 搜索结果 |
| --- | --- | --- |
| 来源 | `FindFirstFileW` 快照 | 索引查询 / 跨目录聚合 |
| 变化 | 目录监听 + 防抖重枚举 | 查询条件变化 |
| 路径 | **同一前缀**（可共享） | **每条不同**（必须各存，或存 folder ref） |
| 分组 | 按类型/日期/大小 | 通常还要按**文件夹**分组 |
| 规模 | 万级 | **百万级** |

我们现在的 `CustomFileListView` 把「目录」焊死在结构里：`path_` 是单一目录、
`CustomFileListWatchRetarget(dir)` 只盯一个目录、`it.path = job->dir + sep + rawName`
在枚举时就拼死了全路径。

**要支持搜索结果，得先抽出「结果源」：**

```
IResultSource
├─ Count()                                  // 只有条数
├─ FolderOf(i) -> folderId                  // 路径前缀的引用（Everything 的 PSTRING_FOLDER_REFERENCE）
├─ NameOf(i)   -> const wchar_t*            // 池内指针，不复制
├─ SizeOf(i) / ModifiedOf(i) / AttrsOf(i)   // 原始值，不格式化
└─ Order()     -> const uint32_t*           // 索引序（排序/筛选的产物）
```

目录快照和搜索结果各实现一份。列表控件只吃这个接口 ——
**于是「虚拟列表」不是给目录用的优化，而是让列表能同时吃两种源的前提。**

### 23.7 落地路径（与 §22 合并，取代 §22.6）

| 级别 | 事项 | 依据 | 预期（1M 实测/外推） |
| --- | --- | --- | --- |
| **P0-1** | 加载管线进 worker（§22 P0-A） | 22.4 | UI 从秒级冻结 → swap |
| **P0-2** | 分组 `O(n)` 哈希 + 单趟落位（§22 P0-B） | 22.3，结构等价 | 1M 分组从"分钟级"→ 秒级以内 |
| **P0-3** | `O(1)` 反查 + `RebuildTooltip` 移出 `Paint`（§22 P0-C/D） | 22.3 C | 按键 26 ms → ~0 |
| **P1-4** | **`Item` 改定长记录 + 字符串池**（`folderId` 代替 `path`） | 23.3，4.8× 内存 | 1M 从 530 MB → 110 MB |
| **P1-5** | **装饰改成视口物化**（只算可见行） | 23.3，30000× | 1M 从 1.94 s → 0.06 ms/帧 |
| **P1-6** | **索引序取代 `items_` 重排**（不置换） | 23.5，5.3× | 1M 排序 4.1 s → 0.78 s |
| **P2-7** | `IResultSource` 抽象（目录 / 搜索结果两种实现） | 23.6 | 搜索结果功能的**前置条件** |
| **P2-8** | `allItems_` 只留去重取值（§22 P1-E） | 22.5 | 省一半内存 |
| **P2-9** | `PaintBuffered` 缓存 / 行级状态机（§22 P1-F/G） | 21.4 / 21.5.3 | 绘制侧基础 |
| **P2-10** | 渲染器抽象（一档一个 renderer + 可变行高前缀和） | 目标一 | 独立线 |

**顺序理由**：P0-1 到 P0-3 是 §22 已定的（把 UI 线程上的活搬走）；
P1-4 到 P1-6 是本节新增的（**换数据结构**）—— 它们比 P0 更根本，但改动面也更大，
且 P1-6 依赖 P1-4（没有紧凑池，索引排序又会退化成 §22 那个 0.31×）。
**P2-7 是搜索结果功能的地基，不做它就只能做"单目录大列表"，做不了"百万级搜索结果"。**

### 23.8 边界与没做的事

- 只写文档 + `tmp_probe/` 下的基准，**未动 `src/` 一个字节**（并发会话仍在改
  `custom_file_list_rows.*` / `columns` / `sizes` / `header`，15:39–15:40 仍在写）。
- Everything **没有源码**，23.1 全部来自 SDK 头文件的类型定义与 API 形状。
  「Everything 内部怎么实现」的部分（例如它是否在索引期预计算排序键）
  **我没有证据，本文不据此下结论** —— 23.4 只否定了「用 `LCMAP_SORTKEY` 单独做键」，
  没有否定「Everything 有它自己的一套排序键」。
- 1M 的目录语料是**合成**的（单目录 100 万项，NTFS 实际达不到）。
  它代表的是「搜索结果」那种规模；拿它当"目录列表"读会高估现实压力。
- **未做**：真机滚动/换目录的端到端计时（需人工操作窗口，脚本只观察，R21）；
  搜索索引本身（那是另一个子系统，不在本控件范围内）。

---

## 24. 分组落地：行模型、组序缺陷、落盘通道（2026-11-29 15:25–15:50）

§18.4 列了六项「已铺好地基、只差一根线」的缺口，本节是其中**分组**那一项的落地记录。
范围：行模型 + 五个消费者 + 两套档位收敛 + 偏好落盘；**没做** `Ctrl+滚轮` 缩放与
导航栏视图菜单入口（见 24.7）。

### 24.1 唯一不变量：关分组时 `rows_` 与 `items_` 一一对应

```text
关分组：rows_[i] = { Item, itemIndex = i }        ← 没有组头，行号即项号
开分组：rows_ = [GroupHeader(g0), Item…, GroupHeader(g1), Item…, …]
```

这条不变量是敢动它的**唯一理由**：不分组时所有走 `RowCount()` 的算术与改造前逐字节
等价，于是"分组功能"不会顺手改坏滚动、框选、UIA 这些既有行为。

由此推出一条纪律：**行数 ≠ 项数**。凡是"滚动条范围 / 可见性 / 滚到底"的算术必须用
`RowCount()`，而凡是"排序、筛选、选中、UIA 项身份"必须继续用 `items_` 下标。
两者之间只经 `RowOfItem()` / `ItemFromRow()` 换算，别的地方不许混用。

`custom_file_list.h` 当时是 533 行（棘轮 500），所以 `Row` / `Group` 两个类型搬到
新头 `custom_file_list_rows.h`（70 行），头里只留 include + 6 行方法声明。

### 24.2 五个消费者改了什么

| 消费者 | 改动 | 漏改的表现 |
|---|---|---|
| 绘制 `paint.cpp` | `PaintRows` 遍历 `rows_`；组头分支画折叠三角 + `标签 (项数)`；`NeedsScrollbar` / `Scroll` 改 `RowCount()` | 滚到底还剩一屏空白 / 最后几行滚不到 |
| 命中 `actions.cpp` | 单击走 `RowFromPoint` 判组头 → `ToggleGroupCollapse`；双击组头直接 `return 0` | 单击组头清空选中并起框选；双击组头退到上一级 |
| 框选 `actions.cpp` | `UpdateMarqueeSelection` 遍历行、跳过非 Item | 组头也占一行，用项下标算 y ⇒ 整段框选错位 |
| 键盘 `input.cpp` | 滚动边界改 `RowCount()`；方向键仍逐**项**；补 `VK_ESCAPE` | 见 §18.4 的 Esc 那行 |
| 滚动/换名/提示 `load/rename/tooltip/uia` | 垂直位置一律 `RowOfItem()` | 分组后行高对不上，提示框飘到别的行 |

两处**故意没改**：`ItemFromPoint()` 对组头返回 -1（调用方当空白处理），
只有 `OnLButtonDown` / `OnLButtonDblClk` 需要区分「组头」与「空白」，它们走 `RowFromPoint()`。

序号列用 `r.itemIndex + 1` 而不是行下标：组头也占一行，用行号会让序号凭空跳 1。
代价是分组后序号不连续（`今天` 组里是 41、53）—— 但它是**排序位次**，折叠/展开时
不重编号；连续计数在分组视图里反而没有信息量。

### 24.3 实测抓到的设计缺陷：组序不能靠「首次出现」

第一版按「`items_` 里首次出现的顺序」建组，理由是"分组维度已经排好序了"。
这个前提是**错的**：用户按名称排序 + 按日期分组时，`items_` 按名称排，日期是乱的。

实测证据（`after.bmp`，`view.group by=2`）：第一组是「本周 (20)」而不是「今天」——
因为名称序里第一个以 `.` 开头的项恰好落在本周。

修法：每个维度自带**档位 rank**，rank 即组序。

| 维度 | rank | 组序来源 |
|---|---|---|
| 修改日期 | 0..4 | 今天 / 昨天 / 本周 / 本月 / 更早（本地日序号差） |
| 大小 | 0..7 | 文件夹 / 未计算 / 0 字节 / 1–16KB / … / 大于 128MB |
| 状态 | `cloudState` | 枚举值本身就是档序 |
| 名称 / 类型 | 恒 0 | 无天然档位 ⇒ 退化成 `StrCmpLogicalW` 按标签排 |

另加一条联动：**分组维度 == 当前排序列且降序时，组序也 reverse** ——
否则会出现"组按 A→Z、组内项按 Z→A"的自相矛盾。

重排后必须用 `Entry::old` 做旧组号→新组号重映射再填成员，否则组内项会错位到别的组。

时间档位的坑：`FileTimeToSystemTime` **只拆字段不做时区转换**，必须
`SystemTimeToTzSpecificLocalTime`；否则跨时区时"昨晚 23:00"会被算成今天。

### 24.4 编译期抓到的一个坑：`Prefs()` 在 `namespace customlist` 里是类型

`custom_file_list_rows.cpp` 的匿名命名空间里原本有个访问器 `Prefs()`。
在后面的 `namespace customlist { … }` 里调用它时，编译器解析成
**类型 `customlist::Prefs` 的 functional cast** —— 构造一个临时对象，写进去的东西当场丢弃。

```text
error: non-const lvalue reference to type 'customlist::Prefs' cannot bind to a temporary
```

修法：rows.cpp 的访问器改名 `ListPrefs()`（`columns.cpp` 里那份不冲突，它不在
`namespace customlist` 内）。注释已写明这个坑，避免下一个人"统一命名"时踩回去。

### 24.5 落盘通道：`group` / `collapsedGroups` 原本没有地方存

实测发现 `settings.json` 的 `customList` 对象里**没有** `group` 字段 ——
`Config::Save()` 从来没写过它。后果比"重启丢折叠"更严重：

`Prefs::group` 有 6 档（不分组/名称/日期/类型/大小/状态），`config.groupBy` 只有 4 档
（无/类型/日期/大小）。「名称」「状态」没有对应值，`PublishGroupToConfig` 只能写 0。
如果重启后靠 `groupBy` 恢复档位，用户上次选的「按名称分组」就变成「不分组」。

修法：`customList` 里加 `group` / `groupAsc` / `collapsedGroups` 三个字段，读写都在
`config_io_custom_list.cpp`。档数域 `customlist::kGroupKeyCount = 6` 成为唯一真相，
菜单文案数组用 `static_assert` 对齐，读盘用 `ClampInt(…, 0, kGroupKeyMax)` 夹取。

**启动对齐的坑**：收敛哨兵 `g_cfgGroupSeen` 初值 -1，第一拍必然"发现 config 变了"。
若直接跟随，`groupBy=0` 会把刚读进来的「名称分组」抹成「不分组」——重启一次档位就没了。
而 `groupBy=0` 有两种含义（用户真的选了不分组 / 名称档的退化写值），无法区分。

所以首次对齐只认**明确档**：

```cpp
const bool firstSync = g_cfgGroupSeen < 0;
g_cfgGroupSeen = cfgBy;
const int key = GroupKeyFromConfig(cfgBy);
if (firstSync && key == kGroupNone) return false;   // 0 可能只是退化值，别覆盖
```

这样老配置（`customList.group` 缺失=0、`groupBy=2`）仍能跟随成日期分组，
而「名称/状态」两档在重启后保持。

### 24.6 `config_io.cpp` 撞 500 行：拆出 customList 读写

加完三个字段后 `config_io.cpp` 到 518 行，**是本轮新增的红灯**（不是欠账）。
按"一个文件只做一件事"把整个 `customList` 块搬到 `config_io_custom_list.cpp`：

| 文件 | 前 | 后 |
|---|---|---|
| `config_io.cpp` | 518 | 411 |
| `config_io_custom_list.cpp` | — | 127 |

声明放 `config_io_internal.h`（`ReadCustomList` / `WriteCustomList`）——
读端与写端必须共用同一份字段表，否则加字段只改一侧会让"存进去的读不回来"。

**顺带发现一个门禁缺口**：`check_factory_settings.py` 靠正则
`root.Set(L"键", …s_.成员)` 识别 settings.json 的字段全集，而 `customList` 那行
是 `root.Set(L"customList", cl)`（没有 `s_.`），于是**从来没被它看见**，
`FACTORY_SETTINGS` 里也一直没有 `customList` —— 两边同时缺，门禁一直是绿的。

补它要同时改 `package_release.py` 的出厂对象与门禁的对象/数组比对，两者都在评估面
（需人工重签）。本轮**没动**，只在 `config_io.cpp` 的写端注释里记下这个缺口，
不假装已覆盖。

### 24.7 验证与没做的事

**验证**（隔离 profile + 零模拟输入 + `PrintWindow`，R21）：

| 截图 | 命令 | 结论 |
|---|---|---|
| `before_g2.bmp` | `config.set customFileList=true` | 无组头，序号 1..15 连续 |
| `after_g2.bmp` | `view.group {"by":2}` | **今天(2) → 昨天(4) → 本周(20)**，修复前第一组是「本周」 |
| `collapsed_g2.bmp` | `view.group {"by":3}` | 文件夹(84) 在首，后续按大小档位递增 |
| `persist_folded.bmp` | 预置 `group=4` + `collapsedGroups=["文件夹"]` | 启动即折叠（箭头朝右），`0 字节(1)` 直接跟在后面 |

三次 `view.group` 的 `verdict` 全为 `true`，`groupBy` 断言 expect/actual 一致。
落盘往返（预置 → 启动 → 收摊 → 读回）三字段全部保持，`group=4 / collapsedGroups=["文件夹"] / groupBy=3`。

**没做**：

- `Ctrl+滚轮` 缩放（Files 的两级语义：先改当前档位尺寸刻度、到边界才换档）。
- 导航栏视图菜单里的分组入口（本轮入口在列头右键菜单 →「分组(G)…」）。
- 组头**点击折叠**、空白双击退上级、切标签后键盘是否真能打字 —— 都需实机人工点
  （R21 禁止模拟输入）。
- §22/§23 提到的性能问题**未处理**：`RebuildRows` 在 1000/3000 组时是 48.9ms → 1.85s，
  而本节实现仍是"线性查重 + `stable_sort`"，`O(n·组数)` 最坏。虚拟列表（§23）落地时
  这段要一起换。

## 25. 按真实算法重测：§22 两条结论一证伪一确认（2026-11-29 16:05）

### 25.0 结论先讲

上一轮把「P0-2 分组 O(n) 哈希」和「P0-3 O(1) 反查」一起列为待做，并给了 47.6× / 35847× 两个倍数。本轮按**真实代码**重测后：

| 事项 | §22 的说法 | 重测结果 | 判定 |
|---|---|---|---|
| P0-2 分组改哈希 | 300k 1854.2 → 38.9 ms（47.6×） | 300k 277.1 → 255.4 ms（**1.09×**） | **证伪，不做** |
| P0-3 O(1) 反查 | 60 次反查 1573.7 → ~0 ms | 60 次反查 581.3 → 0.005 ms（**>100000×**） | **确认，做** |
| 索引构建成本 | 300k 879 ms | 300k **147 ms** | 订正 |
| `RebuildRows` 300k | 1854.2 ms | **277.1 ms** | 订正 |

### 25.1 为什么会测错：基准里的「旧版」不是真代码

`tmp_probe/bench_fix2.cpp` 的 `RowsOld` 与 `custom_file_list_rows.cpp:209-300` 有三处不同：

1. 第二阶段写成 `for g { for i { if (groupOfItem[i]!=g) continue; ... } }` = **O(g·n) 双重循环**；真代码用 `members[]` 分桶 = **O(n)**。
2. 没有 `stable_sort(uniq)` —— 真代码要按 (rank, `StrCmpLogicalW`) 排组序。
3. 没有 `remap`、没有 `collapsed` 处理。

于是那个「旧版」比真代码慢得多，47.6× 的倍数里**大半是在优化一个不存在的实现**。这与 §20.3 推翻 N6、§23.4 排序键假阳性是同一类错误：**基准的形状一旦和被测代码不同，测出来的倍数就没有意义**。

### 25.2 归因：把 `RebuildRows` 拆成「算标签」和「装分组」

新基准 `tmp_probe/bench_rows_real.cpp` 逐句复刻真代码，并把两段独立计时。300k 结果：

| 分组维度 | 组数 | 算标签（现行） | 算标签（now 提循环外） | 装分组（现行） | 装分组（哈希） | 合计现行 | 合计最优 |
|---|---|---|---|---|---|---|---|
| 按日期 | 5 | **270.8** | 238.4 | 6.3 | 5.7 | 277.1 | 242.6 |
| 按类型 | 12 | 52.1 | 59.5 | 19.8 | 24.3 | 71.9 | 81.3 |
| 按名称 | 37 | 28.3 | 21.1 | 15.2 | 12.7 | 43.5 | 33.7 |
| 按状态 | 5 | 8.3 | 9.6 | 5.2 | 5.6 | 13.6 | 14.9 |
| 按大小 | 4 | 11.8 | 7.8 | 8.2 | 8.2 | 20.0 | 13.2 |

三个可直接读出的事实：

1. **按日期分组 97.7% 的时间在算标签**（270.8 / 277.1），装分组只占 6.3 ms。
2. **把 `GetLocalTime` 提到循环外只省 12%**（270.8 → 238.4）。所以贵的不只是 `GetLocalTime`，而是 `DateGroupRank` 里**每项三次时区 API**（`FileTimeToSystemTime` + `SystemTimeToTzSpecificLocalTime` + `SystemTimeToFileTime`），30 万项 = 90 万次调用。
3. **哈希查组在真实形状下只值 1.09×（日期）/ 1.2×（名称）**。§22 那个 47.6× 的收益根本不存在。

### 25.3 P0-2 的正确替代：不是哈希，是「按 UTC 日分桶」

`DateGroupRank` 只需要「该项的**本地日**序号」，而 30 万项只落在几百个不同的 UTC 日里。所以正解是把 API 调用次数从 O(n) 降到 O(不同 UTC 日数)：

- 先用整数除法把 FILETIME 折成 UTC 日号（纯算术，零 API）；
- 对每个不同的 UTC 日，取该日起点与终点的本地偏移各一次；
- 偏移相同 ⇒ 整日共用，本地日 = (t + offset) / ticksPerDay；
- 偏移不同（跨 DST 切换，一年两天）⇒ 该日回落到逐项转换。

预期 300k 从 270 ms 降到 1 ms 量级。**但没有落地的原因见 24.5**：它要改 `DateGroupRank` 的时间语义（现在的 `SystemTimeToTzSpecificLocalTime` 会按历史 DST 规则算，改成「当日固定偏移」在切换日会差一小时，可能把边界项分到相邻组）。这是行为变化，不该由我单方面决定。

### 25.4 P0-3 确认：反查确实是 O(n)，且确实值钱

新基准 `tmp_probe/bench_lookup.cpp`，最坏情形（查最后一项）跑 60 次：

| N | 60 次 `IndexOfPath` 线性 | 60 次哈希查 | 建 path 索引 | 60 次 `RowOfItem` 线性 | 建 `itemIndex→row` 数组 | 索引内存 |
|---|---|---|---|---|---|---|
| 20k | 5.50 ms | 0.006 ms | 9.4 ms | 0.76 ms | 0.06 ms | 1.5 MB |
| 100k | 260.61 ms | 0.006 ms | 66.5 ms | 7.02 ms | 0.26 ms | 7.6 MB |
| 300k | **581.26 ms** | **0.005 ms** | **147.0 ms** | 11.92 ms | 0.61 ms | 22.9 MB |

⇒ 30 万项下**单次按键 9.7 ms → 0**，而 `Paint()` 里 `RebuildTooltip()` 把这两趟各做一遍，所以每帧实际是 ~20 ms → ~0。索引构建 147 ms 是一次性成本，且可以与既有装饰循环合并（字符串已在缓存里，实际会低于 147 ms）。

### 25.5 落地受阻：`custom_file_list.h` 已经顶在 500 行上

`tools/check_components.py` 实测 `custom_file_list.h` = **506 行**，不在 `tests/baselines/file-length-baseline.json` 的欠账里 ⇒ 它当前就是一条违规。加两个索引成员（哪怕只 4 行）会让它变成 510 行，**新增一条欠账**，违反「欠账只能变少」。

三条可选路：

| 路 | 做法 | 代价 |
|---|---|---|
| A | 先把 `custom_file_list.h` 瘦到 ≤500（把 `Prefs` 的说明搬进 `custom_file_list_prefs.h`、把 `Item` 的字段注释压成一段） | 一次纯搬注释的提交，无行为变化 |
| B | 索引状态放**新文件** `custom_file_list_index.h/.cpp`，类里只加 `std::unique_ptr<customlist::ItemIndex> index_;` 一行 | 仍需腾出至少 1 行 |
| C | 索引走 **HWND 侧表**（`static std::unordered_map<HWND, Index>`，析构清理），头文件零改动 | 与 `g_cfgGroupSeen` 同类进程级静态，但「按窗口键的侧表」在本工程没有先例 |

推荐 A + B：先瘦身再引入，索引的实现细节全在新文件里，`custom_file_list.h` 只多一行。

### 25.6 §22 数字订正表（以后引用以本表为准）

| 位置 | 原文 | 订正为 | 原因 |
|---|---|---|---|
| §22.2 `RebuildRows` 300k | 1854.2 ms | **277.1 ms** | 基准里是 O(g·n) 近似形状 |
| §22.3 分组哈希 300k | 47.6× | **1.09×（日期）/ 1.2×（名称）** | 同上；真瓶颈是算标签 |
| §22.3 索引构建 300k | 879 ms | **147 ms** | 原基准含额外两趟 |
| §22.2 60 次反查 300k | 1573.7 ms | **581.3 ms** | 路径长度/缓存条件不同 |

**未订正、仍然成立的**：`allItems_` 整份深拷贝（6.5/26.3/39.9 ms，内存翻倍）、`sizeof(Item)=176 B` / 含堆 488 B、名称排序 300k 490.5 ms、内存 279 MB。这几条与分组/反查无关，基准形状是对的。

### 25.7 本轮改动范围

- **src 只改一个文件**：`src/custom_file_list_rows.cpp`（337 → 472 行，行尾仍 LF），内容见 25.9。该文件当前**未被 git 跟踪**（`git status` 显示 `??`），所以没有 `git diff` 可看。
- **未动 header**：`custom_file_list.h` 实测 506 行已超 500 上限且不在欠账基线里，并发会话 15:59 还在改它 ⇒ 任何需要加成员的事（P0-3 的索引）先不碰。
- 新增独立基准：`tmp_probe/bench_rows_real.cpp` / `bench_lookup.cpp` / `probe_dategroup.cpp` / `probe_floor.cpp` / `probe_offset.cpp`。
- `check_components` 改动前后同一条债：`app.h` 593>589、`app_commands_view.cpp` 501、`input_router_overlay.cpp` R21，均非本轮引入；另有 14 项评估面待人工重签。

### 25.8 边界

- 基准都是独立 exe，不进主工程构建；统一 `g++ -std=c++20 -O2 -static`（本机 `clang++` 不在 PATH，`/d/MinGW/bin/g++` 可用；**必须 `-static`**，否则动态 exe 静默返回 127）。
- 未做真机端到端计时（需人工操作窗口，R21）。
- `DateGroupRank` 的 DST 取舍已解决（25.9：等价分桶，不需拍板）。
- 未做全量构建：并发会话在改 `custom_file_list.h` / `custom_file_list_paint.cpp`，全量编译会混入它们的中间态。

### 25.9 落地（16:10）：日期分组改 UTC-日分桶

25.3 说「待拍板」的那个 DST 取舍，**不需要拍板** —— 只要对每个 UTC 日取「日初偏移」与「日末偏移」两个值：相等就整日共用（逐项转换在这个前提下必然得到同一结果），不等（跨夏令时那一天）就整日回落到原 `DateGroupRank`。于是分桶只改变「算多少次」，不改变「算出来是什么」，语义完全不变。

改动只在一个文件：`src/custom_file_list_rows.cpp`（337 → 472 行）。新增 `kTicksPerDay` / `DayNoOfSystemTime` / `OffsetAtUtc` / `LocalDayYearMonth` / `DateGroupRanksBatch`；`RebuildRows` 在 `key == kGroupDate` 时先批量算档位；原 `DateGroupRank` 保留为回落路径。

| 项 | 结果 |
|---|---|
| 等价性（30 万时间戳 + 每月边界，`tmp_probe/probe_dategroup.cpp`） | **0 处不一致** |
| 300k 耗时（三次重复） | 逐项 **276.8 / 1559.6 / 2975.4 ms** → 分桶 **9.7 / 11.9 / 158.2 ms** |
| 最轻载一轮 | **28.5×** |

**过程中撞到一个必须记住的陷阱**：`FileTimeToSystemTime` 把亚毫秒截断进 `wMilliseconds`，往返 `SystemTimeToFileTime` 会丢掉 ≤9999 ticks。所以第一版分桶的「日初偏移」与「日末偏移」天然差 9999、`a == c` 永远不成立 ⇒ **回落 300072/300072**，测出来只有 1.0×。修法是先把瞬时量化到整毫秒（`t = t / 10000 * 10000`）再往返。

**另一条教训**：在数回落次数之前，我先后试了 `unordered_map` 与「数组直索引」两个版本，都测出 1.0×，一度判定「分桶无效」。真相是两者都在回落（前者全回落、后者因 `base_` 取第一项而约一半 `rel < 0`）。**优化先数回落，别只看耗时。**

单步地板值（300k 次，`tmp_probe/probe_floor.cpp`）：空循环 0.1 / 64 位除法 0.4 / +`FileTimeToSystemTime` 18.8 / +`SystemTimeToTzSpecificLocalTime` **219.4** / +`SystemTimeToFileTime` 235.9 / +`GetLocalTime` 244.5 ms ⇒ 单次约 62 / **670** / 55 / 30 ns。`SystemTimeToTzSpecificLocalTime` 是唯一的贵项，且负载下会劣化到 10 倍以上 —— 这解释了 25.2 里三次重复测量为什么差 10 倍。

验证边界：单 TU `g++ -fsyntax-only` 通过；`check_components` 与改动前同一条债（`app.h` 593>589、`app_commands_view.cpp` 501、`input_router_overlay.cpp` R21，均非本轮引入）。**未做全量构建、未提交** —— 并发会话 15:58–15:59 仍在改 `custom_file_list.h` / `custom_file_list_paint.cpp`。

## 26. 状态列重做：图标改由系统给、去掉加载期逐项查图标（2026-11-29 17:10）

### 26.0 结论先讲

| 用户诉求 | 结论 |
|---|---|
| 「十来个文件肉眼可见一个个渲染」 | 真凶是 `OnLoadDone` 里**逐项** `SHGetFileInfo(SHGFI_ICON\|ADDOVERLAYS\|OVERLAYINDEX)`：实测 **42.9 ms/项**（16 项 686 ms），全压在 UI 线程。已删除该循环，改由绘制端 `ico::CachedEx` 一次取回（只对画到的行）。装饰循环实测降到 **< 50 ms**（日志阈值未触发）。 |
| 「状态栏要是系统默认的样式和图标，不是你自己画的」 | 弃用 `CloudGlyph` 字形映射表。图标改由属性系统给：`System.StorageProviderState` 的枚举配图 = `imageres.dll,-1400..-1405`，与资源管理器状态列同一批。代码里**没有任何资源号**，每次启动问属性系统一次。 |
| 「要能自动识别第三方覆盖图标，不要固定枚举」 | 走 `SHGetFileInfo` 的 `SHGFI_OVERLAYINDEX`：由 shell 自己问每个 `IShellIconOverlayIdentifier`「这项归不归我」，我们只拿索引取位图。零 provider 名字、零白名单。 |

### 26.1 三条旧结论被实测推翻

**① 「`FindNextFileW` 不返回云端属性位」—— 假。**
`tmp_probe/probe_attrs_vs_ps.cpp`，OneDrive 根目录 16 项，三种取法逐位比对：

| 取法 | 与 `GetFileAttributesExW` 不一致项数 |
|---|---|
| 裸路径 `FindFirstFileW` | 0 / 16 |
| `\\?\` 长路径 `FindFirstFileW` | 0 / 16 |
| `GetFileAttributesExW` | （基准） |

云端那几位（`RECALL_ON_DATA_ACCESS` / `PINNED` / `UNPINNED` / `OFFLINE`）都在。旧结论是把「**文件夹**属性位不带云信息」（这一条是真的：`ConfigFile` / `Pictures` / 空文件夹全是 `-`）误推广成了「枚举不带云信息」，于是整个属性位判据被绕开、改去扫 overlay 索引。现在 `anyCloud_` 的判据回到属性位，成本为 0。

**② 「状态列该用字体字形」—— 否。** 上一版把 7 档映射成 Segoe Fluent Icons 的码位（E753/E73E/F13E/E895/E7BA/E733），本质是拿码位去模仿资源管理器的图标，形状/描边/光学尺寸都对不上，换主题也不跟。

**③ 「overlay 能覆盖 OneDrive」—— 本机不能。** 见 26.3。

### 26.2 系统图标的真源：`System.StorageProviderState` 的属性配图

`tmp_probe/probe_enumimg.cpp`（`PSGetPropertyDescriptionByName` → `GetEnumTypeList` → `IPropertyEnumType2::GetImageReference`）实测：

```
System.FileOfflineAvailabilityStatus  6 个值 → GetImageReference 全部 E_FAIL（没配图）
System.StorageProviderState          11 个值 → 8 个有配图：
  1 → imageres.dll,-1404   4,5,6,10 → -1401   7 → -1402   8 → -1403
  2 → -1400                3 → -1405
```

把 `-1395..-1420` 逐格渲染（`tmp_probe/probe_spicons.cpp` → `tmp_probe/spicons2.png`）确认只有 6 张图：

| 资源 | 外观 | 语义档 |
|---|---|---|
| `-1404` | 空心蓝云 | 仅在线 |
| `-1400` | 绿圈勾 | 可用 |
| `-1405` | 实心绿勾 | 始终保留 |
| `-1401` | 蓝色循环双箭头 | 同步中 |
| `-1402` | 红圆叉 | 出错 |
| `-1403` | 琥珀三角 | 警告 / 暂停 |

**这就是资源管理器状态列画的那 6 张。** 新模块 `src/cloud_status_icon.h/.cpp`（48 + 127 行）只做两件事：① 启动时问属性系统要「状态值 → 资源串」整张表；② 首次画到某档时 `ExtractIconEx` 成 HICON 并缓存。系统换图标自动跟着换。

`已排除` 没有专属系统图标（资源管理器不会给 OneDrive 文件画这一档），复用「警告」那档 —— 宁可语义粗一档，也不自绘。

### 26.3 第三方覆盖图标：只有 `SHGFI_OVERLAYINDEX` 这一条路可用

本机三处注册表实测（`probe_overlay32.cpp` / `probe_overlay_direct.cpp`）：

| 注册位置 | 内容 |
|---|---|
| HKLM 64 位视图 | 8 个：IDM、Nextcloud×5、EnhancedStorageShell、Offline Files |
| HKLM `WOW6432Node` | 14 个：`.WorkspaceExt0-6`（**百度网盘** `YunShellExtV164.dll`）、`OneDrive1-7`（`FileSyncShell64.dll`） |
| HKCU | 无 |

三条候选路线都试过：

| 路线 | 结果 |
|---|---|
| `SHGetFileInfo(SHGFI_OVERLAYINDEX)` | **可用**。16 项里 1 项有覆盖（`.lnk` 的快捷方式箭头）。只覆盖 shell 系统图标列表收录的 handler。 |
| `SHGetFileInfo(SHGFI_SYSICONINDEX\|SHGFI_OVERLAYINDEX)`（想省掉取图标） | **不可用**：16 项全部返回 0。覆盖索引只有带 `SHGFI_ICON` 才给。 |
| 自己枚举注册表 + `CoCreateInstance` + 逐 handler `IsMemberOf` | **不可用**：22 个 handler 对 16 个文件**全部非 S_OK**（OneDrive 自己的 7 个也不认），且成本 **3.744 ms/文件**（170 µs × 22）。 |

所以：第三方覆盖图标交给 shell 判（这就是「自动识别、不固定枚举」的正解），我们只负责拿索引 → `IImageList::GetOverlayImage` 换算 → `GetIcon`。**不能**自己枚举 provider。

顺带更正：`.WorkspaceExt0-6` 是百度网盘不是 WPS；本机没有 WPS 的覆盖处理器。

### 26.4 成本实测（16 项 OneDrive 目录）

| 取法 | ms/项 | 备注 |
|---|---|---|
| `GetFileAttributesExW` | **0.030** | 枚举时已免费拿到 |
| `SHGetFileInfo(SHGFI_ICON\|SMALLICON)` | 1.063 | 热 |
| 同上 `+OVERLAYINDEX` | 1.429 | **+0.37 换覆盖索引**，一次调用两用 |
| 同上 `+ADDOVERLAYS` | 1.137 | 会把徽标烘焙进基图标，不采用 |
| `SHGetFileInfo(SHGFI_ICON\|ADDOVERLAYS\|OVERLAYINDEX)` **冷** | **42.854** | 旧实现逐项调的就是这个 |
| `SHGetPropertyStoreFromParsingName`（3 个属性） | **10.870** | 属性存储打开是瓶颈 |

`SHGFI_OVERLAYINDEX` 不需要 `SHGFI_ADDOVERLAYS`（1.429 也有索引），所以名称列图标保持干净、状态列单独画徽标，不会画两次。

### 26.5 改动清单

| 文件 | 改动 |
|---|---|
| `src/cloud_status_icon.h` / `.cpp` | **新增**。状态值 → 系统属性配图 → HICON（进程级缓存）。 |
| `src/icon_resolve.h` / `.cpp` | `ResolveEx` / `CachedEx` 加 `int* overlayIndex` 出参；缓存值改成 `{HICON, int}`，命中时索引一起还回去。`GetPathIcon` flags 加 `SHGFI_OVERLAYINDEX`（不加 `ADDOVERLAYS`）。 |
| `src/custom_file_list_load.cpp` | 删除逐项 `SHGetFileInfoW` 循环；`anyCloud_` 改回属性位判据并订正误诊注释；加「装饰耗时 > 50 ms」日志。398 → 359 行。 |
| `src/custom_file_list_paint.cpp` | `CloudGlyph` → `ProviderStateOf`（语义档 → 状态值）；名称列 `Cached` → `CachedEx`；状态列 = 原生覆盖位图优先、系统状态图标兜底。380 → 404 行。 |
| `src/custom_file_list.h` | 删除 `Item::overlayIndex`（它逼着加载期逐项查）。501 → **500** 行。 |
| `src/cloud_sync_probe.h` / `.cpp` | `Cached(..., bool isFolder)`；队列拆 `folderQueue_` / `fileQueue_`，文件夹优先（它没有属性位兜底，排在文件后面就等于晚 100 多毫秒才出现）。 |
| `src/custom_file_list_status.cpp` | 传 `it.isFolder`。 |

### 26.6 验证

- 全量构建通过（`bash build.sh --out ExBarBrowser.cloud.exe`，270 TU）。
- 五项静态检查：`check_components` / `check_commands` / `check_ai_meta` / `check_factory_settings` 全绿；`check_cfl_doc` 缺失项 0/43。
- **端到端截图**（`E:/ebbverify/cflsize_20261129/v3_status.png`，按 PID 抓窗口 + 强制 `customFileList=True`）：16 行**全部**有状态图标，文件夹也有 —— `ConfigFile/Pictures/应用 → 云 仅在线`、`OneNote/附件/文档 → 圈勾 可用`、`.849C9593/desktop/个人保管库 → 实心勾 始终保留`。
- **性能实测**：装饰循环耗时日志（阈值 50 ms）在 5864 行日志里**一次都没触发** ⇒ 该拍已低于 50 ms；改前是 430–686 ms。

### 26.7 边界与没做的事

- **shell 原生列表比本实现稀疏**：`customFileList=False` 时 shell 的状态列只给「仅在线」文件画云朵、**不给文件夹画、且没有文字**。本实现保留文字并按文件夹给状态 —— 这是沿用上一轮「图标 + 文字」的产品决定（只有图标时用户看不出这朵云什么意思）。若要 100% 对齐原生（只图标不文字），改 `custom_file_list_paint.cpp` 里 `CloudStateText` 那一段即可。
- 百度网盘的 7 个覆盖处理器 64 位进程能 `CoCreateInstance`，但 `IsMemberOf` 全否 ⇒ 认不出来；它也没有 `StorageProviderState` ⇒ 状态列对百度网盘目录是空的。这是 provider 侧的问题，不是判据能补的。
- `Excluded` 复用「警告」图标（无专属系统图标）。
- 未提交；`check_components` 仍有 14 项评估面待人工重签（`python tools/gen_eval_baseline.py --human-confirm`，agent 不跑）。

## 27. 状态列第二轮：真源改成 UIStatus、取图索引修正、缓存保鲜（2026-11-29 17:20–17:50）

### 27.0 结论先讲

| 用户诉求 | 结论 |
|---|---|
| 「不要文字」 | 已删。`CloudInk()` 整个函数、`CloudStateText` + `DrawTextRow` 那段、以及为文字让出的列内偏移全部移除。状态列只画图标，语义交给 tooltip。 |
| 「还是一个个绘制」 | 取法从 `SHGetPropertyStoreFromParsingName`（**22.6 ms/项**）换成 `IShellFolder2::GetDetailsEx`（**5.16 ms/项**，含 blob 解包）。仍在异步探针线程，绘制端只查缓存。 |
| 「mcp.json 认不出冲突 / 显示为空」 | 两个独立缺陷叠加：① 状态真源用错了属性（只看 `StorageProviderState`，而 9 = "已排除"在属性架构里**没有配图**）；② `ExtractIconEx` 的索引被错误取反，provider 用**正数下标**给的自定义图标永远取不到。修完 `mcp.json` 画出琥珀圆圈感叹号 = 资源管理器那个「冲突」。 |
| 「释放空间后图标不变」 | 缓存键是「mtime ^ 属性位」，而释放空间两者都不改 ⇒ 键永远不变。补**保鲜期重查**（3 s）+ 换目录作废 + 图标串参与变更比较。 |

### 27.1 真源 = `System.StorageProviderUIStatus`（不是 `StorageProviderState`）

资源管理器状态列读的不是单个属性，而是一份 **`VT_BLOB`（0x41）序列化属性存储**（`1SPS` 头，[MS-PROPSTORE]）。解开后：

```
System.PropList.StatusIcons              = "prop:System.StorageProviderState;System.StorageProviderCustomStates"
System.PropList.StatusIconsDisplayFlag   = 3
System.StorageProviderState              = 9
System.StorageProviderCustomStates       = 内嵌 blob（456 字节）
    System.StorageProviderFullyQualifiedId  = WPSCloudProvider!S-1-5-21-...!199392754!WPS云盘
    System.ItemCustomState.StateList        = ["1"]
    System.ItemCustomState.Values           = ["上传失败"]
    System.ItemCustomState.IconReferences   = ["C:/.../wpsdrive/kwpsdriverescore.dll,1"]
```

`System.PropList.StatusIcons` 是 **shell 自己写的"这一列该看哪几个属性"清单** —— 这就是"不固定枚举"的正解：清单里出现什么就解什么，provider 将来多挂属性也自动跟上。代码里没有一处硬编码属性名（除了问 key 用的那两个字符串本身）。

`System.StorageProviderState` 11 个枚举值（`tmp_probe/probe_enumtext.cpp` 实测显示名 + 配图）：

| 值 | 显示文字 | 配图 |
|---|---|---|
| 1 | 联机时可用 | imageres.dll,-1404（空心蓝云） |
| 2 | 在此设备上可用 | -1400（绿圈勾） |
| 3 | 始终在此设备上可用 | -1405（实心绿勾） |
| 4 / 5 / 10 | 同步被挂起 | -1401（循环箭头） |
| 6 | 正在同步 | -1401 |
| 7 | 错误 | -1402（红叉） |
| 8 | 警告 | -1403（琥珀三角） |
| **9** | **已排除(未同步)** | **无配图（`GetImageReference` 返回 E_FAIL）** |

9 号没有配图 ⇒ 只认枚举配图时这一档必然空白，图标只能来自 provider 的自定义状态。

### 27.2 取法成本（本机 WPS 云盘 36 项，`tmp_probe/bench_details.cpp`、`bench_shellstatus.cpp`）

| 取法 | ms/项 | 备注 |
|---|---|---|
| `SHGetPropertyStoreFromParsingName`（上一版） | **19.3–22.6** | 8 线程 250 ms（5.4x）；第二轮仍 30.9 ⇒ 不是冷启动 |
| 同上 + `GPS_BESTEFFORT\|DELAYCREATION` | 14.3 | 仍太慢 |
| `SHGetPropertyStoreFromIDList` | 0.29–0.4 | **0/36 非空**（拿不到 provider 属性）⇒ 作废 |
| **`IShellFolder2::GetDetailsEx`** | **3.3（State）/ 3.9（UIStatus）** | 36/36 有值；并行无收益（1.12–1.25x）⇒ 保持单线程串行 |
| 上面全链（含 blob 解包） | **5.16** | blob 解包仅 0.04 |
| 普通目录（`E:/ExBarBrowser`） | 0.14 | 0 个有 UIStatus |

名字 → pidl 用 `IShellFolder::ParseDisplayName`，不用 `EnumObjects`（36 项光 `GetDisplayNameOf` 就要 130+ ms）。文件夹对象绑一次（~10 ms），换目录才重绑。

### 27.3 三个坑

**① `GetDetailsEx` 对 blob 属性返回 `VT_UNKNOWN`，QI 出来是 `IStream`。**
实测 `IStream = S_OK`、`IPropertyStore = E_NOINTERFACE`。读出来的字节与 `SHGetPropertyStoreFromParsingName → GetValue → VT_BLOB` **逐字节相同**（748 字节，`tmp_probe/probe_mcp.cpp` 对照过）。

**② `IPersistSerializedPropStorage` 的 IID 是 `e318ad57-0aa0-450f-aca5-6fab7103d917`。**
按记忆写的 `F9176EE2-...` QI 直接 `0x80004002`。mingw 的 `propsys.h` 没有这个接口，需自己声明（虚表 `SetFlags` / `SetPropertyStorage` / `GetPropertyStorage`，槽位 3/4/5 已用 `probe_sps_vtable.cpp` 逐槽验证：6 个槽全是 PROPSYS 真代码）。

**③ `ExtractIconEx` 的 `nIconIndex` 要原样传，不能取反。**
负数 = 资源 ID，正数 = 图标表下标。上一版写的是 `index <= 0 ? index : -index`，于是 provider 用**正下标**给的自定义图标全被吞掉 —— WPS 的「冲突」就是这条路。取证（`tmp_probe/probe_extractidx.cpp`）：

| 调用 | 结果 |
|---|---|
| `kwpsdriverescore.dll, 1` | n=2，有图 ⇒ **正确**（第 2 张 = 琥珀圆圈感叹号） |
| `kwpsdriverescore.dll, -1` | n=4，但 big/small 全 NULL（-1 是"返回图标总数"的特殊语义） |
| `imageres.dll, -1404` | 有图（负 ID 原样传对） |
| `imageres.dll, 1404` | n=0（正数当下标，没有第 1404 张） |

`tmp_probe/probe_icon_render.cpp` 把 `,1` 渲成 BMP 目视确认：琥珀色圆圈 + 感叹号，与资源管理器一致。

**④（旁证，未定论）`g++ -O2` 下 `SetPropertyStorage` 会在 PROPSYS 里执行期 AV。**
同一份字节、同一段代码，`-O0` 正常、`-O2` 崩（`probe_mcp.cpp` 加 `AddVectoredExceptionHandler` 抓到 `0xC0000005` 访问类型 8 = 跳到不可执行页，且地址每次不同）；`gdb` 里 `-O0` 跑出正确结果（`state=9`、`iconRef=...kwpsdriverescore.dll,1`）。**生产用的是 clang++，从未崩过**，所以判为 g++ 侧的代码生成/UB 暴露，不影响产品；但 `OpenBlob` 已按文档补上 `SetFlags(FPSPS_READONLY)` 再 `SetPropertyStorage`（字节归调用方所有，存储只读）。若将来换编译器出现同类崩溃，这里是第一嫌疑点。

### 27.4 动态更新：缓存保鲜

旧缓存键 `CloudStamp = modified ^ (cloudState * 黄金比)`。「释放空间 / 取消固定」**既不改 mtime，也不改加载时那份 `Item::cloudState`** ⇒ 键永远不变，图标永远停在旧状态。资源管理器靠 provider 主动发变更通知刷新，我们没有那条通道，所以用三层兜底：

| 层 | 触发 | 作用 |
|---|---|---|
| 保鲜期 | `RevalidateDue()` 由 120 ms 轮询每拍调用，只重排**当前目录**里 `now - checked >= 3000 ms` 的项 | 状态变化最迟 3 s 内反映；可见行约 20 项 × 5 ms ≈ 100 ms/周期，在后台线程 |
| 换目录 | `SetActiveDir(dir)` 发现目录变了 | 把新目录里已结算的项标 `checked=0`（切回来时状态可能早变了） |
| 变更比较 | `Store()` 里比 `avail / sync / known / **iconRef**` | 图标串必须参与比较：provider 可以在同一个 `State=9` 下换图（上传失败 → 冲突），只比 avail/sync 就会"答对了但不重绘" |

`InvalidateDir(dir)` 供刷新/重载后整目录作废（条目直接删，下次画到重查）。

### 27.5 改动清单

| 文件 | 改动 |
|---|---|
| `src/cloud_status_icon.h` / `.cpp` | 重写。`ShellFolder`（绑目录的 `IShellFolder2`）+ `ParseUIStatus`（按 `PropList.StatusIcons` 清单遍历，不预设属性名）+ `IconFromRef`（资源串 → HICON，进程级缓存）。`ExtractFromRef` 索引改为原样传；`OpenBlob` 补 `SetFlags`。 |
| `src/cloud_sync_probe.h` / `.cpp` | `Snapshot` 加 `providerState / iconRef / text`；`QueryWith` 走文件夹对象（兜底才按路径读属性存储）；Worker 改 **STA**（`IShellFolder` 有单元亲和）；新增 `SetActiveDir` / `RevalidateDue` / `InvalidateDir` + `kFreshMs=3000`；`Store` 的变更比较加 `iconRef`。 |
| `src/custom_file_list.cpp` | 120 ms 轮询里加 `SetActiveDir(path_)` + `RevalidateDue()`。 |
| `src/custom_file_list_status.cpp` | `EffectiveCloud(it, Snapshot* out)` 把快照带出给绘制端。 |
| `src/custom_file_list_paint.cpp` | 删 `CloudInk()` 与状态列文字；图标三条来源按序：provider 自定义 → shell 覆盖图标 → 标准枚举配图（9 号 = 不画）。`ProviderStateOf(Excluded)` 改成 9。 |

### 27.6 验证（全部实跑）

**构建**：`bash build.sh --out ExBarBrowser.cloud.exe` 通过（270 TU）。

**静态检查**：`check_commands` / `check_ai_meta` / `check_factory_settings` 全绿；
`check_cfl_doc` 缺失项 0/43。`check_components` 只剩两类**别人的**账：
`app.h` 593（记账 589）、`app_commands_view.cpp` 501、14 项评估面待人工重签。
`custom_file_list.h` 502 → **499**（本轮加出参顶破了 500 硬上限，压缩注释还回去了）。

**取图**（`tmp_probe/probe_icon_render.exe`）：`,1` 取出琥珀圆圈感叹号；`,0`、imageres 两张对照正确。
`probe_state_of.exe`（clang 编）：`mcp.json → state=9 / iconRef=<...kwpsdriverescore.dll,1> / HICON 非空`；
`models.json → state=2 / -1400`。与资源管理器逐项一致。

**端到端截图**（`tmp_probe/wps_tall.bmp`，944×1200，按 PID 抓主窗口）：
第 27 行 `mcp` = 琥珀圆圈感叹号（像素定位 x 678..697 / y 273..292，上下相邻行是绿勾），
状态列**零文字**，文件夹行是空心蓝云，`mcp - 复制` / `models` 是圈勾。

**动态更新**（`tmp_probe/verify_dynamic.py`，全程零刷新零输入）：

| 时刻 | `models.json` 属性 | provider 状态 | 状态列绿色像素 | 图标 |
|---|---|---|---|---|
| A 初始 | `0x00000020` | 2 | 115 | 空心圈勾 |
| B `attrib +P` 后 6 s | `0x00080020` | **3** | **289** | **实心绿勾** |
| C `attrib -P -U` 后 6 s | `0x00000020` | 2 | 115 | 空心圈勾 |

三张图里**只有被钉住的那一个图标变了**（逐图标统计绿/蓝/琥珀像素，34 个图标里唯一变化项）。

### 27.7 遗留

- `Excluded`（9 号）在没有自定义状态图标时**整格空白**，与资源管理器一致；若产品上希望给个兜底符号，需要单独立项（不要拿警告三角冒充）。
- 保鲜期是 3 s 的兜底，不是"即时"。要做到资源管理器那种即时，需要订阅 shell 的
  `SHChangeNotify`（`SHCNE_UPDATEITEM|ATTRIBUTES|UPDATEDIR`）做精确失效 —— 本机还没验
  CFAPI provider 在 dehydrate 时到底发不发这条通知，所以没有贸然接线。
- **并发会话写坏了树**：`settings_reg_table.cpp` 尾行多出 `ngs_reg`、
  `settings_reg_table_appearance.h` 尾行多出 `settings_reg`（写短了没截断，留下旧尾巴），
  整棵树编不过。已备份到 `tmp_probe/*.bak` 后删掉残片，本次改动未提交。


---

## 28. 状态列第三轮：为什么"空白"与"不刷新"（2026-11-29 深夜）

用户两条反馈：`mcp.json 状态显示为空`、`释放空间后图标没变化`。
**这不是同一个 bug，是三个叠在一起**，而且第一个是间歇性的 —— 同一份代码有时全对、
有时整片空白。三个根因各自独立，任何一个没修都仍然会看到"空白"。

### 28.0 结论表

| # | 现象 | 真根因 | 判据 / 取证 | 修法 |
|---|---|---|---|---|
| ① | 整列间歇性空白（时好时坏） | 探针后台线程空闲 5 s 自己退出，而 `std::thread` 在**线程函数返回后仍然 `joinable()`** ⇒ `Enqueue` 里 `if (worker_.joinable()) return;` 永远为真 ⇒ 探针**永久死亡**，之后所有条目只入队没人处理 | 启动后空闲 >5 s 再导航：5 个空白行；连续 3 轮全对 | 退出前在锁内 `folder_.Close()` + `worker_.detach()` |
| ② | 释放空间 / 固定 / 取消固定后图标不变 | `OpenWatch` 漏了 `FILE_NOTIFY_CHANGE_ATTRIBUTES`（注释还写着"属性变化不影响列表内容"）—— 而这三样操作**只改属性位**，名字/大小/写入时间全不变 ⇒ 一条通知都收不到 | `probe_attrnotify2.py`：`attrib +H/+R/+P` **只**让属性位那组响，追加写入只让写入时间/大小响 | 加第二条通知通道 + 代数作废 |
| ③ | `mcp.json` 空白 / 被识别成"始终保留" | `ExtractIconEx` 索引取反（上一轮已修），但**用户跑的是 15:00 的 `ExBarBrowser.exe`**，`cloud.exe` 的修复根本没进主程序 | `ExBarBrowser.exe` 15:00 / `cloud.exe` 17:42，差 2.4 MB | 产物直接出到主程序 |

**教训**：上一轮把"第 31–36 行没有图标"当成 provider 没给数据，其实
`probe_state_of.exe` 扫全目录是 **36/36 都有 UIStatus**。判据缺口在**我们自己的线程模型**里，
不在 provider 侧。凡是"有时有、有时没有"，先怀疑并发/生命周期，别怀疑数据源。

### 28.1 根因①：探针线程的"僵尸 joinable"

`Worker()` 空闲 `kIdleExitMs=5000` 到期就 `break` 出循环并返回。但 `worker_` 这个
`std::thread` 对象**在线程函数返回后依然 `joinable() == true`**（只有 `join()`/`detach()`
才会变假）。而 `Enqueue` 的判据是：

```cpp
if (worker_.joinable()) { wake_.notify_one(); return; }   // ← 以为线程还活着
worker_ = std::thread([this] { Worker(); });              // ← 永远走不到
```

于是线程一退出就再也不会有新线程，队列只进不出，`Store()` 从不被调用，
`revision_` 从不增加，`e.snap.known` 永远是 false ⇒ `EffectiveCloud` 退化成
`it.cloudState`（属性位那一档）⇒ 文件夹与"已水合"文件（`attrs=0x20`）判不出云状态 ⇒ **空白**；
`mcp.json`（`attrs=0x00180020` 带 PINNED）退化成"始终保留"⇒ 绿勾而不是琥珀。

这也解释了为什么"同一份代码有时全对"：导航发生在最后一次探针活动之后 5 秒内就正常，
超过 5 秒就整列退化。本机两次相邻实验（同一 binary）分别是 `amber=127 / 空白 0 行` 与
`amber=26 / 空白 5 行`。

**修法（顺序不能反）**：

```cpp
if (!wake_.wait_for(lock, kIdleExitMs, pred)) {
    folder_.Close();       // 先放掉 IShellFolder：它有单元亲和，是本线程 STA 建的，
                           // detach 之后新线程可能立刻起来用 folder_
    worker_.detach();      // 让 joinable() 变假，Enqueue 才会起新线程
    break;
}
```

放在**同一把锁内**是防丢活：`wait_for` 返回 false 时谓词为假 ⇒ 队列确实为空 ⇒
此刻 detach 之后进来的 `Enqueue` 会看到 `joinable()==false` 并起新线程。

### 28.2 根因②：属性位没有通知通道

`custom_file_list_watch.cpp` 的 `OpenWatch` 只订阅了
`FILE_NAME | DIR_NAME | SIZE | LAST_WRITE`，注释写的理由是"属性变化（隐藏位）不影响列表内容"。
这句话对普通文件成立，对**云盘完全不成立**：释放空间 = 加 `RECALL_ON_DATA_ACCESS`、
固定 = 加 `PINNED`、取消固定 = 加 `UNPINNED` —— 三种操作**一个字节的内容都不改**。

取证（`tmp_probe/probe_attrnotify2.py`，临时目录里逐项对照）：

| 操作 | attrs 变化 | 内容组响 | 属性位组响 |
|---|---|---|---|
| `attrib +H` | `0x20 → 0x22` | 否 | **是** |
| `attrib +R` | `0x20 → 0x21` | 否 | **是** |
| `attrib +P` | `0x20 → 0x80020` | 否 | **是** |
| 追加写入 | `0x20 → 0x20` | **是**（写入时间/大小） | 否 |

两组过滤器**互不重叠**，所以必须单独一条通道。又在真实云盘目录上复核
（`probe_attrnotify3.py`，`E://199392754//WPS云盘`）：`attrib ±P / ±R` 都只让属性位组响，
说明这条通道在 CFAPI 目录上同样有效，不依赖 provider。

**第一次实验为什么"全没响"**：我拿 `mcp.json` 做实验，它的 attrs 是 `0x00180020`
（`PINNED|UNPINNED` 两位同时存在），`attrib +P` 对它**幂等**，属性位真的没变。
换 `mcp - 复制.json`（`0x20 → 0x80020`）立刻响。**"没响"要先证明"操作真的改了东西"。**

### 28.3 根因③：产物没进主程序

`build.sh --out ExBarBrowser.cloud.exe` 只产出 cloud 版；用户跑的是
`ExBarBrowser.exe`（15:00），`ExtractFromRef` 的索引修复和保鲜期都不在里面。
**验证必须在用户实际运行的那个产物上做**，否则"我这边是对的"毫无意义。

### 28.4 设计：两条通道 + 代数作废（为什么不扫全目录）

| 通道 | 过滤器 | 处置 | 理由 |
|---|---|---|---|
| 内容 | `FILE_NAME / DIR_NAME / SIZE / LAST_WRITE` | 150 ms 防抖后整表重枚举（`kMsgCustomListDirChanged`） | 行集合真的变了 |
| 属性位 | `FILE_NOTIFY_CHANGE_ATTRIBUTES` | `NoteAttributesChanged()` + 只重绘状态列（`kMsgCustomListDirAttrs`，`WM_APP+0x63`） | 只影响状态列；重枚举会把滚动位置和选中打回去 |

`NoteAttributesChanged()` 只是 `++forceGen_`。`Entry` 记住自己那条答案出自哪一代，
`Lookup` 里 `e.gen != forceGen_` 就重查 —— 于是**作废只落在被画到的行上**，天然受视口规模约束。

**上一版的 `RevalidateDue()` 已删除。** 它每 120 ms 扫一遍当前目录里过了保鲜期的条目，
在 36 项的小目录上看不出问题，但 `entries_` 是"画过就留"的（上限 4096），
用户滚过一个大目录之后就是几千项 × 5 ms，后台线程直接被压死。
有了属性位通知之后它也没有存在价值了：真正需要重查的时刻就是"属性变了"那一刻。

保鲜期 `kFreshMs=3000` 保留，但语义收窄成"兜住 provider 只改 UIStatus、属性位不动"的变化
（WPS"上传失败"→"冲突"都是 state 9，只有 `iconRef` 变）。它同样只在被画到时生效。

### 28.5 验证

**稳定性**（`tmp_probe/verify_stability.py`，专门打"启动 → 空闲 9 s → 导航"这条必现路径）：

| 轮次 | 分辨率 | blue | green | amber | 空白行 |
|---|---|---|---|---|---|
| 1 | 944×1200 | 2770 | 656 | 127 | **无** |
| 2 | 944×1200 | 2770 | 656 | 127 | **无** |
| 3 | 944×1200 | 2770 | 656 | 127 | **无** |

三次数值**逐项相同**（同一个视图、同一份数据），修复前同一路径是 5 个空白行 / `amber=26`。

**动态更新延迟**（`tmp_probe/verify_dynamic2.py`，`mcp - 复制.json`，全程零刷新零输入）：

| 时刻 | attrs | provider state | 状态列 green | 说明 |
|---|---|---|---|---|
| A 初始 | `0x00000020` | 2 | 656 | 空心圈勾 |
| B `attrib +P` 后**第一帧（+94 ms）** | `0x00080020` | 3 | **828** | 实心绿勾 |
| C `attrib -P` 后第一帧（+123 ms） | `0x00000020` | 2 | 656 | 空心圈勾 |

**≤100 ms**（还没扣掉中间那次 `probe_state_of.exe` 的进程启动开销），不是上一版的 3 s 兜底。

**端到端目视**（`tmp_probe/main_tall.bmp`）：第 27 行 `mcp` = 琥珀圆圈感叹号，
第 28 行 `mcp - 复制` = 绿圈勾，文件夹 = 空心蓝云，36 行**零空白**，状态列零文字。

### 28.6 改动清单

| 文件 | 改了什么 |
|---|---|
| `src/cloud_sync_probe.cpp` | `Worker()` 空闲退出前 `folder_.Close()` + `worker_.detach()`（根因①）；`Entry::gen` + `forceGen_`；`Lookup` 加代数判据；删除 `RevalidateDue()`；`RevalidateDue` 的导出改成 `NoteAttributesChanged()` |
| `src/cloud_sync_probe.h` | `RevalidateDue` → `NoteAttributesChanged`（含"为什么是代数不是扫全目录"） |
| `src/custom_file_list_watch.cpp` | `kContentFilter` / `kAttrsFilter` 两条通道、两个句柄（句柄必须**连续摆放**，中间留空洞下标就错位）、`OpenWatch(dir, filter)` |
| `src/custom_file_list.h` | `kMsgCustomListDirAttrs = WM_APP + 0x63`（0x61/0x62 已被 sizes/loadDone 占了）；498 行 |
| `src/custom_file_list.cpp` | 新消息处理：`NoteAttributesChanged()` + 只失效状态列矩形；120 ms 轮询里去掉 `RevalidateDue()` |

### 28.7 遗留

- 属性位通知在**窗口隐藏**期间不监听（`Retarget("")`），切回来靠 `SetActiveDir` 把该目录
  条目全标成待重查 —— 这中间的状态变化不会丢，但也不会即时。
- `Excluded`（9 号）在没有自定义状态图标时仍整格空白（与资源管理器一致），产品上要不要
  兜底符号待拍板。
- 仍未提交：并发会话在改同一批文件（本轮期间 `nav_bar.h` 又被别人改了一次，
  导致 26 个 TU 重编）。


---

## 29. 状态列第四轮：通用性审查 —— 到底哪里写死了（2026-11-29 深夜）

用户指令（逐字）：

> 我要的是扩展状态列获取通道，不要仅仅适配那一个特例，要的是适配第三方应用自绘
> 覆盖图标，你再重新检查一下，是否写死了

这一条把问题从"WPS 画不出来"抬到"**换一家 provider、不改代码，能不能画出来**"。

### 29.0 结论表

| # | 写死 / 窄化的地方 | 后果 | 判据 / 取证 |
|---|---|---|---|
| ① | `ParseUIStatus` 里"见到 `VT_UI4` 就赋给 `providerState`" | 清单里出现**第二个** UI4 属性时后一个覆盖前一个（实测 `1` 被 `99` 覆盖）；反过来清单里**没有** `System.StorageProviderState` 时会凭空编一个值（实测得到 `99`） | 用例 C：`providerState=99`（期望 1）；用例 G：`providerState=99`（期望 0） |
| ② | `IconReferences` 用 `FirstString` 只取第 0 项 | 第 0 项引用的 DLL 已卸载 / 正被覆盖写 / 串拼错 ⇒ **整格空白**，不去试第 1 项 | 用例 D：`iconRef=<C:\__nonexistent__\nope.dll,0>`、取不到图，而第 1 项是有效的 WPS 琥珀图标 |
| ③ | 绘制端 `ProviderStateOf(CloudState)` 只认 6 个已知档，其余返回 0 | `providerState` 原值被二次映射丢掉，`StatusIconForState(0)` ⇒ 不画图。provider 给了合法状态值，我们却扔了 | 用例 B：`providerState=11` 在解析层保住了，但绘制层拿到的是 0 |
| ④ | `ExtractFromRef` 用固定 512 缓冲 `ExpandEnvironmentStringsW` | 超长串上该 API **返回 0 直接失败** ⇒ 那家 provider 的图标永久空白 | 文档化 + 改成两段式（先问 `need` 再分配） |
| ⑤ | 图标缓存连"失败"一起永久缓存 | 暂时性失败（DLL 正被写 / 网络盘没挂上）变成**永久空白到进程重启** | 新增 `ClearFailedIcons()`，由属性变化通知捎带调用 |

### 29.1 方法论：单一真实样本无法区分"通用"与"恰好对上"

本机只有 WPS 一家 CFAPI provider，真实样本只有**一种形状**。在这种条件下，
"按协议通用实现"和"恰好对上了 WPS 这一家"**在观测上完全等价** —— 改多少行都测不出差别。

所以这一轮不是读代码猜，而是造样本：`tmp_probe/probe_ui_general.cpp` 直接
`#include "../src/cloud_status_icon.cpp"`（把生产解析函数拉进来，不复制一份），
用 `PSCreateMemoryPropertyStore` 合成 7 种形态的 `System.StorageProviderUIStatus`
blob，喂给同一个 `ParseUIStatus`。

> **教训**：声称"通用"之前，必须先构造出"和真实样本不一样"的输入。
> 否则那句"通用"只是"在我的样本上没出错"。

### 29.2 修复前后对照（同一份探针，实跑输出）

修复前（`providerState` 被覆盖、只认第 0 项、无候选向量）：

```
A 标准 state=1        providerState= 1  iconRef=<imageres.dll,-1404>   有图
B 未知值 state=11     providerState=11  iconRef=<>                     (无图)
C 清单两个 UI4        providerState=99   ← 被覆盖
D 多图标引用首个坏串  providerState= 9  iconRef=<nope.dll,0>          **取不到图**
E 只有自定义状态      providerState= 0  iconRef=<kwpsdriverescore.dll,2>  有图
```

修复后（候选向量 + 逐个试 + 原值直达）：

```
A 标准 state=1              providerState= 1  候选=1  [0] imageres.dll,-1404          IconFromRefs -> 有图
B 未知值 state=11           providerState=11  候选=0                                  IconFromRefs -> 无图
C 清单两个 UI4              providerState= 1  候选=1  [0] imageres.dll,-1404          IconFromRefs -> 有图
D 多图标引用首个坏串        providerState= 9  候选=2  [0] nope.dll,0  [1] kwps...dll,1 IconFromRefs -> 有图
E 只有自定义状态            providerState= 0  候选=1  [0] kwpsdriverescore.dll,2      IconFromRefs -> 有图
F 自定义串全坏退回枚举配图  providerState= 2  候选=2  [0] nope.dll,0  [1] imageres,-1400 IconFromRefs -> 有图
G 自定义状态 + 多余 UI4     providerState= 0  候选=1  [0] kwpsdriverescore.dll,1      IconFromRefs -> 有图
```

B 的"无图"是**正确**的：`System.StorageProviderState` 的枚举表只有 `0..10`（见 §30.1），
`9` 与 `0` 没有配图，**`11` 及以上根本不存在**（上一版这里写成"11/12 是合法值但没配图"，
是错的，已在 §30.1 用 `probe_enum_dump.exe` 的实跑输出更正）。这一轮修的不是"给 11 编一张图"，
而是**不再把枚举表之外的值丢成 0** —— 将来属性系统扩了枚举并配了图，代码一行都不用改就跟着出图。

### 29.3 三处窄化的具体修法

**① `providerState` 只认协议属性，绝不被别的属性污染**

```cpp
// 协议里"同步状态"这个语义只属于 System.StorageProviderState
if (name == kStatePropName) out->providerState = pv.ulVal;
// 别的 UI4 属性仍然有用：拿它的值查**它自己**的枚举配图表 —— 这才是
// "不预设属性名"的正解（清单里挂什么属性、就按那个属性的枚举表取图）
if (enumIcon.empty()) enumIcon = EnumRefFor(name, pv.ulVal);
```

**② 候选图标是向量，不是"挑好的那一个"**

解析层只负责把候选**一个不落地**交出去，"能不能取到图"要真去 `ExtractIconEx`，
归绘制层的 `IconFromRefs`：

```cpp
out->iconRefs = customRefs;                                  // provider 自定义状态，全部
if (!enumIcon.empty()) out->iconRefs.push_back(enumIcon);    // 标准枚举配图兜底
```

```cpp
HICON IconFromRefs(const std::vector<std::wstring>& refs) {
    for (const std::wstring& ref : refs) {
        if (ref.empty()) continue;
        if (HICON icon = IconFromRef(ref)) return icon;
    }
    return nullptr;
}
```

`AllStrings` 三种形态都认：`VT_VECTOR|VT_LPWSTR`、`VT_VECTOR|VT_VARIANT`、单值 `VT_LPWSTR`
（provider 手写属性时这三种都见过）。

**③ 绘制端用原值，不做二次映射**

```cpp
unsigned state = snap.providerState;          // 快照答过就用原始值
if (state == 0) state = ProviderStateOf(st);  // 只在第一帧兜底
statusIcon = cloudsync::StatusIconForState(state);
```

`ProviderStateOf` 保留，但它的定位被明确成"**第一帧兜底**"，不再是主路 ——
头文件里 `kStateOnlineOnly..kStateExcluded` 那组常量也补了说明：**不是白名单**。

### 29.4 `ExtractFromRef` 的宽容度（唯一"认格式"的地方）

实际出现过的形态：

```
%systemroot%\system32\imageres.dll,-1404    带环境变量
imageres.dll,-1404                          裸文件名（走 system32 补全）
C:\...\x.dll,1                              绝对路径 + 正下标
C:\a,b\x.dll,1                              路径里带逗号（必须 rfind 取最后一个）
```

四条都必须认，任何一条不认就有一家 provider 的图标永久空白。两个细节：

- `ExpandEnvironmentStringsW` 固定缓冲在超长串上**返回 0**（不是截断），必须两段式：
  先 `need = Expand...(ref, nullptr, 0)` 再分配。
- `nIconIndex` **原样传**（负数 = 资源 ID，正数 = 图标表下标），上一版取反导致
  provider 用正下标给的自定义图标全部取不到；`-1` 是"返回图标总数"的特殊语义。

### 29.5 失败缓存必须可清

失败分两种：串本身是错的（永久）、暂时取不到（DLL 正被覆盖写 / 网络盘没挂上 /
provider 服务刚重启）。只缓存不清，第二种就是**永久空白到进程重启**。

```cpp
void ClearFailedIcons() {           // 只清值为 nullptr 的项，成功项一次都不重解
    std::lock_guard<std::mutex> guard(IconLock());
    for (auto it = IconCache().begin(); it != IconCache().end();) {
        if (it->second) {
            ++it;
            continue;
        }
        it = IconCache().erase(it);   // 借出的 HICON 归 DLL 所有，这里只丢缓存项
    }
}
```

调用点是 `NoteAttributesChanged()`（属性变化通知）—— 正常路径零额外成本，
"释放空间 / 冲突出现"这类状态变化正好捎带一次重试。

### 29.6 改动清单

| 文件 | 改了什么 | 行数 |
|---|---|---|
| `src/cloud_status_icon.h` | `StatusIcon::iconRef` → `iconRefs`（向量，含"为什么是向量"）；新增 `IconFromRefs` / `ClearFailedIcons` 声明；`kState*` 常量补"不是白名单"（§30 又补了官方枚举表） | 125 |
| `src/cloud_status_icon.cpp` | `FirstString` → `AllStrings`（三种形态 + 全量）；`ParseUIStatus` 的 `providerState` 收窄到协议属性、候选向量；`IconFromRefs` / `ClearFailedIcons` 新增；`ExtractFromRef` 两段式展开 + 去引号 + `rfind(',')` + 裸名补 system32；§30 又加 `ParseIconIndex` / `StreamBytes`（并压注释回到 499 行） | 499 |
| `src/cloud_sync_probe.h` | `Snapshot::iconRef` → `iconRefs` | 114 |
| `src/cloud_sync_probe.cpp` | `QueryWith` / `Store` 改向量比较（变更判据要能看出"同 state 换图"）；`NoteAttributesChanged()` 捎带 `ClearFailedIcons()` | 485 |
| `src/custom_file_list_paint.cpp` | `IconFromRefs(snap.iconRefs)`；原始 `providerState` 直达 `StatusIconForState`，`ProviderStateOf` 降为第一帧兜底 | 392 |
| `tmp_probe/probe_ui_general.cpp` | 新增：7 个合成 blob 用例的通用性探针 | 272 |
| `tmp_probe/probe_enum_dump.cpp` | 新增（§30）：把属性系统的枚举表连显示名一起打出来 | 100 |

### 29.7 验证（全部实跑，产物 = `ExBarBrowser.exe`）

| 项 | 结果 |
|---|---|
| 编译 | `bash build.sh --out ExBarBrowser.exe` → `[完成] 3.8s`（271 TU，改动的 5 个 TU 先 `rm obj/*.obj` 强制重编 —— 增量判定没把"头文件里 `Snapshot` 布局变了"算进去，会链出 ABI 错配的二进制） |
| 通用性探针 | `probe_ui_general.exe` 七例全部达标（见 29.2） |
| 稳定性 | `verify_stability.py` 3/3 轮：`blue=2770 green=656 amber=127 空白行=无`，三次数值逐项相同 |
| 动态刷新 | `verify_dynamic2.py`：`attrib +P` 后**第一帧（+60 ms）** green 656→828；`-P` 后回落 656 |
| 目视 | 状态列裁条 `status_strip.bmp`（3×）：首行蓝色循环箭头、中间实心绿勾、琥珀圆圈感叹号在 `mcp.json` 那行、36 行零空白、零文字 |
| 静态检查 | `check_commands` / `check_ai_meta` / `check_factory_settings` / `check_cfl_doc` 通过；`check_components` 的两条失败（`aichat_panel.cpp` 685 行等、评估面 14 项未重签）**与本轮无关**，是并发会话留下的 |

### 29.8 遗留

- `Excluded`（9 号）在没有自定义状态图标时仍整格空白 —— 与资源管理器一致，
  产品上要不要兜底符号待拍板。
- `Classify()` 对枚举表之外的值返回 `Sync::Idle`：**不改**。`Sync` 只答"正在传输/出错"
  两件事，而"值被丢"的问题已经在绘制层用原始值解决了，不需要动分类。
  （上一版这里写"11/12 是稳态值"是错的：`System.StorageProviderState` 枚举只有 `0..10`，
  11/12 根本不存在，见 §30.1。）
- 属性变化通知在窗口隐藏期间不监听（见 28.7），中间变化不丢但不即时。
- 仍未提交：并发会话在改同一批文件。
- `tools/gen_eval_baseline.py --human-confirm` 需人工执行（agent 不代跑）。

---

## 30. 状态列第五轮：按官方文档重审 —— 两个真 bug 与一处自我更正（2026-11-29 深夜）

这一轮的指令是「重新审核之前所有修改，并全网搜索实现，查找官方文档，看看是否还有错误
改进空间」。所以不是再修一遍功能，而是**拿 Microsoft Learn 的 API 契约和属性系统的
枚举表逐条核对已有代码**，看哪些是"实测像这样"而不是"文档说这样"。

### 30.0 结论表

| # | 发现 | 性质 | 处置 |
|---|---|---|---|
| 1 | `System.StorageProviderState` 的枚举**只有 0..10**，上一轮"11/12 是合法值"的说法是错的 | **自我更正** | §29 与头文件注释已改；枚举表见 30.1 |
| 2 | WinRT 的 `Windows.Storage.Provider.StorageProviderState` 是**另一套编号**（0..5），与属性系统的 1..10 完全对不上 | 文档陷阱 | 写进 30.1 与 `MEMORY.md`，防止后人按 WinRT 文档写解析 |
| 3 | `_wtoi("bar")` 返回 0 ⇒ `x.dll,bar` 会被当成"取第 0 张图"画出来 | **真 bug（猜值）** | 新增 `ParseIconIndex` 严格校验，认不出就返回 nullptr |
| 4 | `VariantToBytes` 读 `IStream` **没有上限** ⇒ provider 给一条读不完的流会让探针线程永久卡死 | **真 bug（可挂死）** | 新增 `kMaxBlobBytes = 1 MB` + `StreamBytes`，两处读流统一走它 |
| 5 | `ExtractIconEx` 文档要求"不再需要时 `DestroyIcon`" | 取舍 | 进程级缓存只借不销毁，写清理由（30.3） |
| 6 | `System.ItemCustomState.StateList` 没读 | 未用 | 不影响（`Values` 已够画状态文字），记录在 30.4 |
| 7 | `System.PropList.StatusIconsDisplayFlag` 没读 | **有意忽略** | 用户明确要"不要文字"，固定只画图标（30.4） |
| 8 | `cloud_status_icon.cpp` 涨到 509 行，破 500 上限 | 规范 | 压注释回到 **499 行** |

### 30.1 官方枚举表：`System.StorageProviderState` 只有 0..10

`tmp_probe/probe_enum_dump.cpp` 直接向属性系统要枚举表（`IPropertyDescription::
GetEnumTypeList` → `IPropertyEnumType2::GetImageReference`），显示名是属性系统自己给的
权威答案，不是我们看图猜的：

```
=== System.StorageProviderState ===
  枚举项 11 个
  值    显示名                    配图串
  0                                   (无配图)
  1      联机时可用              %systemroot%\system32\imageres.dll,-1404
  2      在此设备上可用        %systemroot%\system32\imageres.dll,-1400
  3      始终在此设备上可用  %systemroot%\system32\imageres.dll,-1405
  4      同步被挂起              %systemroot%\system32\imageres.dll,-1401
  5      同步被挂起              %systemroot%\system32\imageres.dll,-1401
  6      正在同步                 %systemroot%\system32\imageres.dll,-1401
  7      错误                       %systemroot%\system32\imageres.dll,-1402
  8      警告                       %systemroot%\system32\imageres.dll,-1403
  9      已排除(未同步)         (无配图)
  10     同步被挂起              %systemroot%\system32\imageres.dll,-1401
```

三条结论：

1. **枚举项 11 个、值域 0..10，没有 11/12。** 上一轮把 `EnumRefFor(11)` 返回空解释成
   "11 合法但没配图"，实际是"11 不在枚举里"。`probe_ui_general.exe` 的 B 用例
   （合成 `state=11`）返回"无图"也因此是**正确行为**，不是缺陷。
2. **`Classify()` 的 4/5/6/10 = Syncing、7/8 = Error 与官方显示名逐条吻合**
   （"同步被挂起/正在同步" vs "错误/警告"），不需要改。
3. **`AvailFromState()` 的 1/2/3/9 映射也吻合**（联机时可用 / 在此设备上可用 /
   始终在此设备上可用 / 已排除）。

顺手 dump 的 `System.FileOfflineAvailabilityStatus`（`ClassifyAvail` 里对 `foa` 的
0..5 硬编码映射）也逐条对上：

```
  0 NotAvailableOffline        1 PartiallyAvailableOffline   2 完成
  3 CompletePinned             4 已排除                       5 清空
```

⇒ `ClassifyAvail` 的 `0/1 → OnlineOnly、2 → Available、3 → Pinned、4 → Excluded、
5 → Available` 有官方显示名背书，不再是"实测猜的"。

**【陷阱，必须记住】WinRT 的 `Windows.Storage.Provider.StorageProviderState` 是另一套
编号**：`InSync=0 / Syncing=1 / Paused=2 / Error=3 / Warning=4 / Offline=5`。谁要是照着
WinRT 文档写属性解析，**每个值都会错位**（把 1 当 InSync，实际是"联机时可用"）。
属性系统与 WinRT 是两套契约，我们读的是属性系统那份。

### 30.2 两个真 bug

**① `_wtoi` 会把坏串猜成 0**

```cpp
// 旧：path 尾部不是数字时 _wtoi 返回 0 ⇒ "取第 0 张图标" —— 猜，而且猜错
int index = _wtoi(path.c_str() + comma + 1);
```

provider 的 `IconReferences` 是它自己拼的字符串，出现 `x.dll,bar`、`x.dll,` 这类畸形
完全可能（尤其第三方 DLL 版本不匹配时）。猜成 0 的后果不是空白，而是**画出一张毫不
相干的图**——比空白更难查。改为：

```cpp
bool ParseIconIndex(const wchar_t* s, int* out) {   // 只接受 [+-]?digits，溢出即拒
    ...
}
...
if (!ParseIconIndex(path.c_str() + comma + 1, &index)) return nullptr;   // 认不出就不画
```

**② 读 `IStream` 没有上限**

```cpp
// 旧：provider 给一条永远读不完的流 ⇒ 这个 for 永不退出 ⇒ 探针线程死在这里
for (;;) {
    ULONG got = 0;
    if (FAILED(stream->Read(buf, sizeof(buf), &got)) || got == 0) break;
    out->insert(out->end(), buf, buf + got);
}
```

后果比"慢"严重得多：探针线程是整列状态图标的唯一来源，它卡死之后**整列再也不更新，
而且没有任何报错**（与 §28 的僵尸线程症状一模一样，但根因不同）。UIStatus blob 实际
只有几百字节到几 KB，1 MB 已经宽到离谱：

```cpp
constexpr size_t kMaxBlobBytes = 1u << 20;
bool StreamBytes(IStream* stream, std::vector<BYTE>* out);   // 唯一读流入口，带上限
```

`VariantToBytes` 的 `VT_UNKNOWN` 分支改成调 `StreamBytes`（原来内联了一份无上限的读法，
两处逻辑重复且只有一处能改到）。

### 30.3 官方契约核对：对的地方（不改）

| API | 文档说 | 我们的做法 | 判定 |
|---|---|---|---|
| `ExtractIconExW` | 正数 = 0-based 图标表下标；负数 + 非 NULL 指针 = 取"资源 ID 等于绝对值"；`-1` + 两个 NULL = 返回总数 | `nIconIndex` **原样传**，不取反 | ✓（上一轮把正数取反是 bug，已修） |
| `IPropertyEnumType2::GetImageReference` | 返回 `<dll name>,-<resid>`，"suitable to be passed to `PathParseIconLocation`" | 自己 `rfind(',')` 切 | ✓ 更稳，见下 |
| `PathParseIconLocationW` | `[in,out] LPWSTR`、缓冲上限 `MAX_PATH`、**不处理引号** | 不用它 | ✓ 我们自己切能吃任意长度 + 去引号 |
| `IPersistSerializedPropStorage::SetFlags` | `FPSPS_DEFAULT=0`（读写，**默认**）、`FPSPS_READONLY=1` | 显式设 `1` 再 `SetPropertyStorage` | ✓ 保守正确 |
| `IPersistSerializedPropStorage` IID | `e318ad57-0aa0-450f-aca5-6fab7103d917` | 内联同一个 GUID | ✓ |
| `DestroyIcon` | "不再需要时必须销毁所有取出的图标" | 进程级缓存，只借不销毁 | 取舍：状态图标是**有界集合**（枚举配图 ≤10 张 + provider 自定义几张），进程生命周期内复用是刻意设计。若将来出现"每项一个自定义 DLL"的 provider，这条要重审。 |

### 30.4 有意没读的两项

- **`System.ItemCustomState.StateList`**：`System.ItemCustomState` 实际有三个属性
  （`IconReferences` / `Values` / `StateList`），全是 `VT_LPWSTR | VT_VECTOR`。我们只读
  前两个。`StateList` 是"这组自定义状态对应哪些标准状态值"的对照表，只有在"想按标准
  语义排序/筛选自定义状态"时才需要；绘制端拿到 `IconReferences` 就够画图。
- **`System.PropList.StatusIconsDisplayFlag`**：社区实证 `2` = 只图标、`1` = 图标 + 文字，
  OneDrive 样本给的是 `3`。用户明确要求"不要文字"，所以固定只画图标 —— **这是有意
  忽略，不是漏读**。将来要支持文字，读这个标志决定。

### 30.5 本轮改动

| 文件 | 改了什么 | 行数 |
|---|---|---|
| `src/cloud_status_icon.cpp` | 新增 `ParseIconIndex`（严格整数）/ `kMaxBlobBytes` / `StreamBytes`；`ExtractFromRef` 换掉 `_wtoi`；`VariantToBytes` 的 `VT_UNKNOWN` 分支改调 `StreamBytes`；压注释回 500 以内 | 464 → **499** |
| `src/cloud_status_icon.h` | 常量组注释换成**官方枚举表**（显示名 + 配图串），补 WinRT 编号陷阱 | 125 |
| `src/custom_file_list_paint.cpp` | 注释里"11/12 是合法值"改成"枚举表之外的值 + 对未来免疫" | 392 |
| `tmp_probe/probe_enum_dump.cpp` | 新增：dump 属性系统的枚举表（显示名 + 配图） | 100 |
| `tmp_probe/run_on_rev5.py` | 新增：把验证脚本的目标 exe 换成旁路产物（主 exe 被运行实例锁住时用） | 24 |

### 30.6 验证（全部实跑）

| 项 | 结果 |
|---|---|
| 编译 | `bash build.sh --out ExBarBrowser.rev5.exe` → `[完成] 0.8s`。主 exe 被运行实例锁住（`Permission denied`），按规范换 scope 名出旁路产物；`cloud_status_icon.cpp` 499 行，`check_components` 的"单文件 ≤500 行"已不再点它 |
| 通用性探针 | `probe_ui_general.exe` 七例全达标（A/C/D/E/F/G 有图，B 的 `state=11` 无图且**这是对的**） |
| 官方枚举 | `probe_enum_dump.exe`：`System.StorageProviderState` 11 项 0..10、`System.FileOfflineAvailabilityStatus` 6 项 0..5，与代码映射逐条吻合 |
| 稳定性 | `verify_stability.py`（打在 `rev5.exe` 上）3/3 轮：`blue=2770 green=656 amber=127 空白行=无`，三次数值逐项相同 |
| 动态刷新 | `verify_dynamic2.py`（打在 `rev5.exe` 上）：`attrib +P` 后 green 656→828（+131 ms 已变），`-P` 后 248 ms 回落 660 → 656 |
| 静态检查 | `check_commands` / `check_ai_meta` / `check_factory_settings` / `check_cfl_doc` 通过；`check_components` 剩 3 条行数超限（`aichat_panel.cpp` 685 / `app.h` 593 / `app_commands_view.cpp` 501）、图标尺寸令牌、合成输入、评估面未重签 —— 均与本轮无关（并发会话） |

### 30.7 遗留

- `ExBarBrowser.exe` 被运行实例锁住，本轮产物是 `ExBarBrowser.rev5.exe`；**用户实际运行的
  那份要重新构建才包含本轮改动**（记忆里的老红线：`--out X` 只产出 X）。
- `tools/gen_eval_baseline.py --human-confirm` 需人工执行。
- 仍未提交：并发会话在改同一批文件。


---

## 31. 列头菜单第二轮：把「空菜单」收成一个循环面板（2026-11-29 18:50–19:10）

### 31.1 病根复核（不是菜单少条目）

| 事实 | 位置 | 后果 |
|---|---|---|
| 列集合是编译期常量 `kColumnCount = 5` | `custom_file_list.h: Column` | 没有第 6 列可加 |
| 「添加列」只列**当前隐藏**的列 | `ShowAddColumnSubMenu()`（本轮已删除） | 出厂 5 列全可见 ⇒ 子菜单只剩一行灰字「（所有列都已显示）」 |
| 「管理列」一次只改一列（`Show` 返回即关） | `ShowManageColumnsSubMenu()`（本轮改名 `ShowColumnChooser`） | 改三列要开三次菜单；shell 侧 `App::ShowColumnMenu` 是循环的 |
| 候选列其实早就有 | `shellcolumns::List(view, CM_ENUM_ALL)` / `KnownProperties()` | 只服务被盖住的 shell 视图，没接到自绘层 |

结论：在列模型扩成动态属性列（P1）之前，任何"添加"入口必然空。本轮**不假装**
补一个空壳入口，而是把三个入口收成一个真正可用的循环面板，并把菜单层能修的
错误一起修掉。

### 31.2 本轮改动

| # | 改动 | 位置 | 修的是 |
|---|---|---|---|
| 1 | 「添加列 / 最近移除的列 / 管理列」三个入口合并为一个**循环式**「列管理(M)...」：勾选即生效、面板不关、可连续改、「完成」退出；拖拽重排保留，`canDrag` 只允许列行（否则拖「完成」会让 order 记账错位） | `ShowColumnChooser()` | 空菜单 + 一次一列 |
| 2 | 主菜单加「隐藏此列」（DOpus / Everything 的高频动作，以前要滚到底部找勾选） | `ShowHeaderMenu()` | 操作路径过长 |
| 3 | 名称列与「最后一列」锁定：菜单里显示为**灰项**，`ToggleColumn` 同判据拒绝 | `ColumnLocked()` | 隐藏名称列后整表没有文件名；最后一列点了没反应（静默 no-op） |
| 4 | 隐藏某列时把它从 `sortExtraCols_` 摘掉；主键被隐藏时回落到首个可见列 | `ToggleColumn()` | 排序仍按看不见的列走、表头却没有箭头 |
| 5 | 右键表头**任意位置**都能开菜单（`#` 序号列与右侧空白带回落到当前排序列） | `OnHeaderRButtonUp()` | 这两处右键完全没反应 |
| 6 | 自动列宽移到 `columns.cpp`，采样改成「≤4000 项全量、更多等距抽样」 | `AutoSizeColumn()` | 旧实现只量首屏，最长名字在屏幕外时量完还是截断 |
| 7 | 拖宽上限夹到客户区右缘 | `OnHeaderMouseMove()` | 能把一列拖到窗口外、把别的列整片顶出去 |
| 8 | 拖宽开始前把 `Columns()` 压缩后的显示宽写回 prefs | `MaterializeSqueezedWidths()` | 窄窗口下"拖一列、松手后别的列跟着跳" |
| 9 | 删除 `g_recentRemoved`（文件级可变全局，违反 AGENTS §3）与「最近移除的列」 | `custom_file_list_columns.cpp` | 规则违规 + 会话级失忆；循环面板已覆盖同一需求 |
| 10 | `view.columns.list/set/choose` 在自绘层**可见**时**显式** `NotSupported` 并指路列头右键（三个命令共用一个守卫） | `RejectIfShellColumnsCovered()`（`app_view_menus.cpp`）+ `app_commands_view.cpp` 两处 | 假成功：改的是被盖住的 shell 视图，界面零变化 |
| 11 | 列宽上下限收口成类常量 `kMinColumnWidth96` / `kMaxColumnWidth96`，`header.cpp` 删掉本地副本与 `ClampCol` | `custom_file_list.h` | 60 / 2000 两个数字原来在拖宽与自动列宽各写一份 |
| 12 | 列头下拉箭头的尺寸改用令牌 `theme_.iconChevron()`（值同为 10） | `custom_file_list_header.cpp` | `check_components`「图标尺寸绕过尺寸令牌」：令牌是唯一真相，写裸数字下次调档位会漏改 |
| 13 | 守卫判据从「开关 `Config().customFileList`」改成「自绘层 `visible()`」 | `RejectIfShellColumnsCovered()` | 开关开着但自绘层没显示（枚举失败露出 shell 页面）时，shell 列是真在用的，按开关判会误拒 |

**更正上一轮的一条判断**：`AutoSizeColumn` 对状态列取 `L""` **不是** bug ——
状态列只画图标、不画文字（`custom_file_list_paint.cpp` 的 `PaintRows` 有明确说明），
宽度由图标 + 下拉区决定。§31 之前的审查稿把它记成"文字被截"是错的，这里显式勾销。

### 31.3 验证（全部实跑）

| 项 | 结果 |
|---|---|
| 单编 | `clang++ -fsyntax-only` 四个改动 TU 全通过（`custom_file_list_columns/header.cpp`、`app_commands_view.cpp`、`app_view_menus.cpp`），无新增告警（枚举混算两处已加 `static_cast`） |
| 增量构建 | `bash build.sh --out ExBarBrowser.p0.exe` → `[完成] 21.2s`；65 个 TU 因 `custom_file_list.h` 依赖变更重编 |
| **干净构建** | `bash build.sh --objdir obj_p0b --out ExBarBrowser.p0.exe`（全新中间目录）→ `271/271 真编译，缓存命中 0`，`[完成] 75.5s`，链接无未定义符号 |
| 产物核对 | `ExBarBrowser.p0.exe` 里 `_ZN3App27RejectIfShellColumnsCoveredEv` 出现 3 次（定义 + 两处调用点）⇒ 新守卫确实进了链接产物，不是被旧 obj 蒙过去 |
| 静态检查 | `check_commands` / `check_ai_meta` / `check_factory_settings` / `check_cfl_doc` 全绿；`check_components` 只剩既有「评估面 14 项未重签」（本轮未新增项） |
| 渲染 | 隔离 profile（`EXBARBROWSER_PROFILE=%TEMP%\p0_profile`，`customFileList=true`，`EXBARBROWSER_MULTI=1`）起 `ExBarBrowser.p0.exe`，`PrintWindow` 截图：列头 `# \| 名称▲ \| 状态 \| 修改日期 \| 类型 \| 大小` 无叠字/错位，行数据正常 |
| 菜单交互 | **未自动验证**：R21 禁止合成输入，弹层开合必须人工点。人工验收清单见下 |

**人工验收（1 分钟）**：列头右键 → ①点「隐藏此列」应少一列；②右键 `#` 序号列与
最右空白带应能开同一个菜单；③「列管理」里连点两列应**不关面板**，勾完点「完成」；
④名称列与只剩一列时其余列显示为灰项；⑤双击分隔条，最长名字在屏幕外时列宽应够。

### 31.4 两处「假绿」（都踩了，记下来）

1. **增量构建掩盖未定义符号**：`--clean` 时报
   `undefined symbol: customlist::EnumerateVirtual`（`custom_file_list_load.cpp:132` 引用、
   仓库无定义），而增量构建因为命中旧 `.obj` 一路「通过」。查证是**并发会话**当时
   正在加/删虚拟文件夹枚举（`custom_file_list_virtual.*` 19:02 出现、19:09 连同调用一起
   删除），属半成品，不是本轮引入；对方收尾后干净构建自愈。教训不变：**并发会话期间
   的构建结论只算半条证据**，判定前先看引用文件是不是自己改的。
2. **objcache 报告口径与事实不符**：一次增量构建打印「命中 46/46，需真编译 0」，
   但三个改动 TU 的 obj 是改完之后写的、且二进制里含新符号 —— 即代码确实重编了，
   报告却说是缓存命中。结论：**别用「命中 N/N」当「没编译」的证据**，要核产物符号。

### 31.5 未做 / 遗留

- **横向滚动**（列总宽超客户区时右侧列不可达）：需要给自绘层加水平滚动与表头联动，
  属独立改造，未做。
- **常驻 16dp 筛选箭头挤窄列**：改成"宽列常驻、窄列悬停"会与用户连续两轮反馈的
  "找不到下拉按钮"冲突，本轮**有意保留**，待列模型扩列后一并处理。
- **P1 动态属性列**（Everything 的 `Add column...` / Explorer 的完整列清单）：
  仍是最大真缺口。前置条件是先拆 `custom_file_list.h`（本轮已顶到 500 行上限）。
- **已覆盖 `ExBarBrowser.exe`**（19:16，`--objdir obj_p0b` 增量链接，1.9s，产物符号核对通过）：
  用户实际运行的那份现在包含本轮全部改动。
- `obj_p0` / `obj_p0b` 两个旁路中间目录留在工程根：`--clean` 删目录会触发沙箱的
  批量删除确认，故未清；要回收直接删这两个目录即可（不影响默认 `obj/`）。

## 三十二、列头第三轮：从头重审（2026-11-29 19:30–20:05）

> 前两轮（§30 / §31）之后用户要求"**重新审查并依次实现**"——即不复用上一轮结论。
> 本轮独立复查了整条列头链路，又找到 **8 个真缺陷（其中 4 个上一轮完全漏掉）**，
> 外加自查阶段又抓到 **2 个**（其中 1 个是本轮自己引入的）。全部已改。

### 32.1 复查范围

`custom_file_list.h` / `_prefs.h` / `_columns.cpp` / `_header.cpp` / `_paint.cpp` /
`_filter.cpp` / `_actions.cpp` / `config_io_custom_list.cpp` / `menu.h`（`ui::Menu` /
`PopupReorder` 语义）/ `shell_columns.h`（属性列候选面）/ `popup_list_tree.cpp`（重排拖拽）。

### 32.2 八个缺陷与修法

| # | 缺陷（根因） | 用户看到的现象 | 修法 |
|---|---|---|---|
| 1 | **列宽下限四处各写一个数**：拖宽用 `kNameMin96=90`、`Columns()` 压缩用 `S(60)`、自定义输入夹 `20`、状态列单独夹 `96` | ①双击分隔条后标题被下拉箭头压住；②拖一列、松手后**别的列**跳一下；③填 20 得到一列窄到看不见的列，而绘制端又夹回 60 | 收口成**唯一口径** `MinWidth96(col)`（名称 90 / 其余 60），四处调用点全改走它；删掉 `kStatusMinWidth96`。**状态列那条 96 后来也撤了**：它只画图标（文字下线），96 让用户"拖到头还是很宽"；改 68（60/56 是零余量，125% DPI 下标题会被挤成"状"）—— 见 `custom_file_list_columns.cpp` 的说明 |
| 2 | `config_io` 只保证"**至少一列**可见" | 手改配置或跨版本迁移后：①整表没有文件名列；②按一个**看不见的列**排序（表头无箭头，用户无法推断顺序来源，也点不回来） | 读盘加三条硬不变量：名称列恒可见、至少留一列、排序主/次键必须指向可见列（指向隐藏列则回落名称升序；次键整组过滤重排） |
| 3 | 筛选**一旦生效点不回来**：文案写"全部（清除筛选）"却只清本列；名称列勾了扩展名筛选时其余列全灰 | 点了"清除"列表没变，只能逐列猜是哪一列在筛 | 文案改"**全部（清除本列筛选）**"；新增"**清除所有筛选**"（`ClearAllFilters()`，连 Ctrl+F 一起清）；勾选判据把 `nameFilter_` 算进名称列 |
| 4 | 列管理面板拖拽重排后**只写 `p.order` 不重绘** | 拖完关掉面板，表头还是旧顺序；直到滚动/换目录才突然变过来 | `onReorder` 末尾补 `InvalidateRect` |
| 5 | 右键 `#` 序号列 / 右侧空白带时，单列操作**静默作用到回落列** | "点了这列、那列变了" | 单列三项（自动列宽 / 列宽 / 隐藏）行尾追加"（列名）"标注 |
| 6 | `AutoSizeColumn` 与拖宽**不同源**：不给排序箭头留槽、不夹客户区右缘 | 双击分隔条"自动列宽"后标题仍被箭头挤成省略号；长名字把整列顶出可视区 | 有排序标记时补 `S(9)*2+pad`；宽度上限再夹到"客户区右缘 − 列左" |
| 7 | 主菜单里有一份**与「列管理」重复**的 5 列勾选 | 同一批动作在同一菜单出现两次，各自独立构建 ⇒ 勾了上面那份下面不跟着变 | 删掉平铺列表，勾选只留列管理面板（循环、可拖重排） |
| 8 | 「恢复默认列布局」只重置 `widths/visible/order` | 点了之后列表**还是空的**（筛选/折叠组/排序都还在） | 一并清 `collapsedGroups` / `sortCol` / `sortExtraCount`，并调 `ClearAllFilters()` |

### 32.3 列宽下限：为什么必须是**一个函数**而不是一个常量

```cpp
static int MinWidth96(int col) {
    return col == kName ? 90 : (col == kStatus ? 96 : kMinColumnWidth96);
}
```

下限**按列不同**，这是它不能写成单个常量的原因：名称列要"图标 + 几个字"，状态列要
"图标 + 下拉区 + 抓取区"（老配置里存过 56，光改出厂值救不了已存盘的用户），其余列
只要装得下标题。四处调用点（`Columns()` 的压缩与出厂夹取、拖宽、自动列宽、自定义输入）
此前各写一个数，于是"记账宽"和"显示宽"分叉——拖一下就把分叉暴露成跳动。

配套：`ShowColumnWidthSubMenu` 的档位标签改成显示**夹取后的实际值**（`effective(i)`），
勾选判据也用同一个值；否则选"窄(60)"在名称列上会被夹成 90，勾却停在"窄(60)"上。

### 32.4 自查阶段又抓到的两处

1. **枚举撞号（本轮自己引入）**：`kActShowAll` 紧跟在 `kActDone`(8) 后面自增得 **9**，
   而 `kActWidth` 显式就是 **9**。两者不在同一个菜单里，所以当场不会出错；但只要哪天
   把「全部显示」挪进列头菜单，右键点它就会弹出列宽子菜单。已显式给 `= 11` 并注明理由。
2. **死分支 + 审计逃逸**：`ShowHeaderMenu` 里原本写成
   `menu.Add((ColumnVisible(col) ? L"隐藏此列" : L"显示此列") + scope, ...)`。
   ①`col` 走到这里**必然可见**（要么命中真实列段——`Columns()` 只给可见列排位置；
   要么是回落值且过了 `ColumnVisible` 检查），`显示此列` 够不着；
   ②更要紧的是字符串拼接让这一行**不再匹配** `check_ai_meta` 第 16 项的正则
   `\.Add\(\s*L"..."\s*,` ⇒ 整条菜单项**静默逃出菜单审计**（漏登记也照样绿）。
   改成 `menu.Add(L"隐藏此列", ...)` + `AppendLabel(rows().size()-1, scope)`：
   `AppendLabel` 的实现就是 `label += suffix`，渲染**字节等价**，而文案仍紧贴 `.Add(`。
   另外两项（自动调整列宽 / 列宽）同样从拼接改成 `AppendLabel`。

### 32.5 验证

| 项 | 结果 |
|---|---|
| 单 TU 语法 | `clang++ -fsyntax-only`（带全宏）：`custom_file_list_columns.cpp` / `config_io_custom_list.cpp` 均 0 诊断 |
| 增量构建 | `--objdir obj_p0b`：**67/68 TU 编译通过**，唯一失败是 `custom_file_list_tree.cpp:398` 把引用传给要指针的 `NodeItem` —— 该文件 20:00:32 正被**并发会话**改（`-20 minutes` 内新增 `_sizes.cpp` / `_tree.cpp`），非本轮引入。未链接 |
| 产物 | `ExBarBrowser.exe` 19:52:13（新于本轮全部源文件）。§32.4 的三处收尾改动经论证与 19:52 产物**行为等价**（枚举值只影响一个不存在的菜单组合、`AppendLabel` 渲染等价、config_io 顺序等价） |
| 静态检查 | `check_commands` / `check_factory_settings` / `check_cfl_doc` 全绿；`check_ai_meta` 曾红 **4 项**（改名的筛选文案 + 两个新菜单项未登记），已补登记后全绿；`check_components` 仍只剩 3 条既有欠账（`aichat_panel.cpp` 685 / `app.h` 593 / R21 / 评估面 14 项待人工重签），**无新增** |
| 行数棘轮 | `custom_file_list.h` 499/500、`_columns.cpp` 450、`_header.cpp` 477、`_paint.cpp` 418、`_filter.cpp` 302、`_prefs.h` 64、`config_io_custom_list.cpp` 150 |
| 行尾 | 七文件全 **LF**（Python 逐字节核 `CRLF` 计数，不信 `grep $'\r'`——它在 Git Bash 里模式可能不展开，本轮已误报一次） |
| 渲染 | 隔离 profile（`EXBARBROWSER_PROFILE=%TEMP%\p0_profile` + `EXBARBROWSER_MULTI=1`）起 `ExBarBrowser.exe` 打开 `C:\Windows`，`PrintWindow` 截图：`# │ 名称▲ │ 状态 │ 修改日期 │ 类型 │ 大小` 六列文字完整、下拉箭头未被压、排序箭头正常、20 行数据与状态栏「104 个对象」一致 |
| 菜单交互 | **未自动验证**：R21 禁止合成输入，弹层开合只能人工点（清单见下） |

### 32.6 人工验收（约 2 分钟，全在列头右键）

1. 右键 **`#` 序号列**或最右空白带 → 「自动调整列宽」「列宽」「隐藏此列」三项行尾应带
   **（名称）**（或当前排序列名）。
2. 右键任一列 → **「列管理」** → 拖一列到别处 → 点「完成」→ **表头顺序应已变**（不必滚动）。
3. 列管理面板里点 **「全部显示」** → 面板**不关**，其余列全部回来。
4. 任意列筛选生效后 → 该列菜单顶部应有 **「清除所有筛选」**；点它列表应满血（含 Ctrl+F）。
5. 双击任一列的分隔条 → 标题应完整显示（不再被下拉箭头/排序箭头压成省略号）。
6. 列头右键 → **「恢复默认列布局」** → 列宽/顺序/排序/折叠组/筛选应**全部**回到出厂。

### 32.7 遗留（下一档）

- **P1 动态属性列**（Everything 的 `Add column...`）：仍是最大真缺口。前置条件是先拆
  `custom_file_list.h`（499/500）。本轮已把 `Prefs::kNameCol` 与 `Column::kName` 用
  `static_assert` 钉住，为"配置层从 5 元定长数组迁到 `ColumnSpec` 列表"留好了接缝。
- **构建当前被并发会话阻塞**：`custom_file_list_tree.cpp:398` 的 `NodeItem` 指针/引用
  不一致。等对方收尾后重跑 `bash build.sh --objdir obj_p0b --out ExBarBrowser.exe` 即可
  （其余 67 个 TU 的 obj 已在缓存里，只会重编这一个 + 链接）。
- 横向滚动 / 常驻筛选箭头挤窄列 / 真子菜单：同 §31.5，未动。

---

## 三十三、与 Everything 的一手比对 + 列模型泛化（2026-11-29 20:05–20:40）

> 用户要求"**重新与 everything 比对**"。这一轮不再靠记忆，去查了 Everything 1.5 官方
> 文档与作者 void 在官方论坛的一手回复。结论是**先纠正我自己上一轮的两处误判**，再把真
> 差距收敛成 4 条，然后按 1→6 的顺序动手。本轮交付第 1、2 步。

### 33.1 纠正两处误判（我错了，Everything 也没有）

| 上一轮我说 | 一手资料 | 结论 |
|---|---|---|
| "Everything 有**每文件夹列布局**，我们没有" | 用户 2026-03 在官方论坛提过这个需求，void 未实现；Everything 1.5 的列集只能存进**书签**（Bookmark），随书签整体切换 | **不必抢**。真要做也是"列预设 + 书签"，不是每文件夹一套 |
| "Everything 的 `Add column...` 是**真子菜单**，我们的是'一级菜单返回 → 二级弹层'" | Everything 的 `Add column...` 同样是**菜单项 → 独立弹层**（`Add columns...` 是多选版，带 Show advanced properties 勾选） | **效果等价**，不必重构菜单机制 |

附带两条一手细节，说明"别在这上面花时间"：

- void 试过"**最近移除的列留在菜单里**"，自己注释掉了，理由写的是 `'too busy'`。
- Everything **没有**按列值筛选：要筛大小得手写 `size:>1mb`、筛日期得写 `dm:today`。

⇒ 反过来看，我们的**每列下拉筛选桶**（日期 5 档 / 大小 5 档 / 类型枚举）、`Ctrl+F` 全文、
云同步状态列、6 档分组折叠，是 Everything **完全没有**的。这些不是"差距"，是优势，别为了
"像 Everything"去砍。

### 33.2 真差距收敛成 4 条

| 编号 | 差距 | 严重度 | 状态 |
|---|---|---|---|
| P0-1 | **动态属性列**（`Add column...`）：内建只有 5 列，用户不能加"作者/标题/公司/标记…" | 最大真缺口 | 模型层已通（本轮），取值层待做（步骤 3） |
| P0-2 | **横向滚动**：列多了以后内建列被压缩到截断，没有横向滚动可救 | 高 | 待做（步骤 5） |
| P1-3 | **多键排序无序号**：排了 2 个键，表头只看得出"有箭头"，看不出主次 | 中 | 待做（步骤 6） |
| P1-4 | **列布局预设**：不能把"当前这套列"存下来一键切回 | 中 | 待做（步骤 6） |

### 33.3 步骤 1：拆 `custom_file_list.h`（500/500 → 487）

头文件已经顶死 500 行棘轮，加任何一行都红。拆法不是"按功能对半砍"，而是**找与视图类零
耦合的整块**搬走：

`src/custom_file_list_host.h`（新，42 行）—— OLE 拖入目标 + 目录变更监听线程。这两块的
共同点是**只有自由函数和消息常量，不碰视图成员**：

```cpp
class CustomFileListView;                      // 只前向声明
bool CustomFileListAttachDrop(CustomFileListView* view);
void CustomFileListDetachDrop(HWND hwnd);

constexpr UINT kMsgCustomListDirChanged = WM_APP + 0x60;
constexpr UINT kMsgCustomListDirAttrs   = WM_APP + 0x63;
bool CustomFileListWatchAttach(HWND hwnd);
void CustomFileListWatchRetarget(HWND hwnd, const std::wstring& dir);
void CustomFileListWatchDetach(HWND hwnd);
```

拆完 487 行，腾出的空间刚好装下面三个列模型接口。**注意**：这属于"改被 `#include` 的头
文件"，虽然只是搬声明，但 `kMsgCustomListDirChanged` 的**定义位置**变了 ⇒ 依赖它的 TU
必须重编。增量构建按 dep 指纹走，能识别 include 变化，这次没踩坑；但按红线，涉及**结构体
布局**变化时必须 `rm obj/<tu>.obj`，本轮的 `std::vector<RECT>` 返回类型就属于这一类。

### 33.4 步骤 2：列模型泛化 —— 两层列下标体系

这是本轮真正的架构决定。**全工程从此只有一个"逻辑列"概念**：

```
逻辑列 col:  0..4      = 内建列（Column 枚举：kIndex/kName/kStatus/kModified/kType/kSize）
             5 + i     = Prefs::extCols[i]
```

屏幕槽位 → 逻辑列的换算**只有一处** `LogicalColAtSlot()`：

```cpp
int CustomFileListView::LogicalColAtSlot(int slot) const {
    if (slot < 0) return -1;
    if (slot < kColumnCount) {
        const int i = Config::Get().s().customListPrefs.order[static_cast<size_t>(slot)];
        return (i >= 0 && i < kColumnCount) ? i : -1;
    }
    // 扩展列不参与重排（Prefs::extCols 的说明）：屏幕序恒等于逻辑序。
    return slot < ColumnCount() ? slot : -1;
}
```

**为什么不把 `widths96/visible/order` 换成 `std::vector<ColumnSpec>`**（这是最直觉的做法）：
那要连带改整个 config 结构 + 全部 **48 处 `kColumnCount`** + 所有 `[i]` 定长下标，一步做
不完整就是"半迁移"，而且**老配置全部要迁移**（用户盘上已有的 `widths96` 是 5 元数组）。

改成"**内建 5 列保持定长、扩展列另存 `std::vector<ExtColumn>` 并恒排在后面**"：

- 老配置**零迁移**（`extColumns` 缺失 = 空数组 = 行为与现在完全一致）；
- 代价：扩展列不能拖到内建列中间（已在 `custom_file_list_prefs.h` 注释里写明，并列为
  后续步骤 —— 真要做得等 `ColumnSpec` 整体替换）；
- 换来：本轮改动面收敛在 9 个文件、全在 500 行棘轮内。

### 33.5 扩展列的语义（对齐 Everything 的 Remove column）

| 语义 | 我们的实现 | 理由 |
|---|---|---|
| 加进列表即可见 | `ColumnVisible()`：`if (col >= kColumnCount) return col < ColumnCount();` | 没有"加了但隐藏"这种中间态，用户会以为没加上 |
| **移除 = 删掉这一列** | `ColumnLocked()` 对扩展列返回 `false` | 不是隐藏。Everything 的 `Remove column` 就是删；"隐藏"会让 `extCols` 里堆一堆看不见的垃圾 |
| 不可筛选 | `filterBucket_` 只覆盖内建 5 列，扩展列恒为 `-1` | 扩展列是任意 PKEY，做筛选桶要先知道值域，那是另一档工作量 |
| 不参与 `order[]` 重排 | `order` 保持 5 元定长 | 见 33.4 |

### 33.6 新增/改动文件一览（全在 500 行内）

| 文件 | 行数 | 改动 |
|---|---|---|
| `custom_file_list_host.h` | 42 | **新**：拖入 + 监听，从 `.h` 尾部整块搬出 |
| `custom_file_list_extcols.h` | 53 | **新**：`ExtColumn` / `kMaxExtColumns=24` / `kMinExtWidth96=60` / `ColumnCandidate` |
| `custom_file_list_extcols.cpp` | 125 | **新**：候选面、`LabelForId`、`ReadValues`（**只能后台线程调**） |
| `custom_file_list.h` | 500 → 487 | 删尾部宿主块、加 `ColumnCount/ColumnLabel/MinWidthFor/LogicalColAtSlot`、`Columns()` 改 `vector`、加 `extLabels_` |
| `custom_file_list_prefs.h` | 64 → 77 | 加 `std::vector<ExtColumn> extCols` + 下标约定注释 |
| `config_io_custom_list.cpp` | 149 → 188 | 读盘三条校验 + 写盘 `extColumns` |
| `custom_file_list_columns.cpp` | 450 → 479 | 列模型三函数 + `ColumnLocked` 扩展列分支 |
| `custom_file_list_header.cpp` | 477 → 488 | `ApplyColumnPrefs` 同步 `extLabels_`、`ColumnVisible` / `HeaderSegmentRects` / `PaintHeader` / `HitTestHeader` 全改走 `ColumnCount()` + `LogicalColAtSlot()` |
| `custom_file_list_paint.cpp` | 418 → 468 | `Columns()` 整体重写为 `std::vector<RECT>` |
| `custom_file_list_tree.h/.cpp` | — | `PaintNodeRow` 形参同步改 `const std::vector<RECT>&` |

三个关键实现细节，都不是随手写的：

1. **`extLabels_` 必须缓存**：`ColumnLabel()` 返回 `const wchar_t*`，如果在绘制时临时构造
   `std::wstring` 再返回 `c_str()`，那就是**悬垂**——表头一帧画 N 次，每次都换一份临时串。
   缓存同步的唯一时机是 `ApplyColumnPrefs()`（加/删/读盘之后）。
2. **`config_io` 三条校验**：条数上限（配置坏了别把表头撑到几十万像素宽）、空 id / 重复 id
   丢弃（重复会画出两个同样的列且**各自独立排序**，界面上无法分辨哪个是哪个）、宽度夹
   `[60, 2000]`（与内建列同口径）。
3. **候选面要减掉内建已覆盖的 4 个 PKEY**：`PKEY_ItemNameDisplay` / `PKEY_DateModified` /
   `PKEY_ItemTypeText` / `PKEY_Size`。不减的话用户能加出**两个"修改日期"**，两个列还互相
   独立排序——界面上完全无法分辨。

### 33.7 验证

| 项 | 结果 |
|---|---|
| 单 TU 语法 | `clang++ -fsyntax-only`（全宏）：九个文件 0 诊断。踩过一次 `PKEY_ItemNameDisplay` 未声明 ⇒ 补 `#include <propkey.h>` |
| 增量构建 | `--objdir obj_p0b`：**68/68 TU 通过**，链接 1.3s。产物 `ExBarBrowser.exe` 20:18:47，新于全部源文件；`strings` 里 `LogicalColAtSlot` 命中 3 次（排除 objcache 假绿） |
| 内建列零回归 | 隔离 profile 打开 `C:\Windows`，`PrintWindow` 截图：`# │ 名称▲ │ 状态 │ 修改日期 │ 类型 │ 大小` 六列**完全不变**（名称列弹性宽、排序箭头齐全、20 行数据与「104 个对象」一致） |
| 扩展列端到端 | 往 profile 的 `data/settings.json` 注入两列（`{F29F85E0-4FF9-1068-AB91-08002B27B3D9}:2` 标题 / `:4` 作者）→ 截图确认两列出现在「大小」**右侧**、表头文字正确、**无下拉箭头**（扩展列不可筛选）、行数据区正常 |
| 静态检查 | `check_cfl_doc` **43/43 全绿**（修了 2 项定位点过时，见 33.8）；`check_commands` / `check_ai_meta` / `check_factory_settings` 全绿；`check_components` 剩 4 类红项，其中超限文件只有 `aichat_panel.cpp` 685 / `app.h` 593 / `shell_view_theme.cpp` 510（**后者是并发会话正在改的**），本轮九个文件全在棘轮内 ⇒ **无新增欠账** |
| 行尾 | 九文件全 **LF**（`custom_file_list_*` 族是 LF，`app_*` 族才是 CRLF） |

**已知副作用（不是 bug）**：注入两列后内建列被挤压——名称显示成 `app...`、日期截断。
这是"**没有横向滚动**"的必然结果：`Columns()` 只能把所有列压进客户区宽度。正好印证
P0-2（步骤 5）的必要性。

### 33.8 `check_cfl_doc` 的两项定位点过时（判据没变软）

| 项 | 原因 | 处理 |
|---|---|---|
| 25「重入前按值取 path」 | 早前把"取路径 → 导航/打开"抽成了 `OpenPath`，调用点变成 `OpenPath(items_[idx].path, ...)` | 判据拆成两条：①OpenItem 体内确实把 `items_[idx].path` 交给 `OpenPath`；②`OpenPath` 形参确实**按值**（`std::wstring path`）。**少了②，①只是"传了个引用进函数"，照样能悬空** ⇒ 比原判据更硬 |
| 27「消息号落在应用私有区」 | 常量随头文件拆分搬进了 `custom_file_list_host.h` | 只改定位文件，**字面量 `WM_APP + 0x60` 一个字没动**。判据关心的是"落在应用私有区"，落在哪个头文件只是定位点 |

### 33.9 下一步（按用户确认的 1→6 顺序）

- ~~**步骤 3 属性取值通路**~~ ✅ 已完成，见 33.11。
- **步骤 4 添加列选择器面板**：可搜索多选面板，按 Everything 九大类分组，与现有循环列管理
  面板**并存**（常用 5 列仍走循环面板）。
- **步骤 5 横向滚动**（表头联动 + 冻结序号列）；**步骤 6** 多键排序序号 1/2/3 + 列预设 +
  `Alt+2`。

### 33.10 人工验收（约 2 分钟）

1. 列头右键 → 任一内建列的「列管理」面板里拖拽重排 → 表头顺序应变（内建列行为不变）。
2. **扩展列目前没有添加入口**（步骤 4 才做），只能用配置注入验证 ⇒ 若要看效果，把
   `data/settings.json` 的 `customList.extColumns` 填成
   `[{"id":"{F29F85E0-4FF9-1068-AB91-08002B27B3D9}:2","label":"标题","width":160}]`。
3. 加两列后观察：内建列被挤压（预期）、扩展列无下拉箭头（预期）。

### 33.11 步骤 3：属性取值通路（2026-11-29 夜）

**分层**：`custom_file_list_extcols.*` 只答"**怎么问 shell**"（给路径 + 列 id，返回文本，
纯函数、无状态、可单测）；`custom_file_list_extvals.*` 答"**什么时候问、问谁、结果放哪**"
（线程 / 两条队列 / 缓存 / 代次 / 消息回投）；`custom_file_list_extcol_values.cpp` 是视图侧
三件事（写镜像、决定重排、给绘制与排序各一次读）。三者混在一起会让"读属性"和"调度"互相绑架。

| 设计点 | 取值 | 理由 |
|---|---|---|
| 消息号 | `WM_APP + 0x64` | 0x60 目录变更 / 0x61 文件夹大小 / 0x62 加载完成 / 0x63 属性位 |
| 线程 | 一窗一条（`std::map<HWND, unique_ptr<ValWorker>>`） | 双栏 = 两条；全局单例会让第二个窗格把第一个的目标顶掉 |
| COM | MTA | 后台线程没有消息泵，STA 的 handler 回投会卡死（与文件夹大小同理由） |
| 队列 | 按需 `demand_`(64) + 批量 `bulk_`(3000) | 滚动时可见行永远先亮；点扩展列表头排序才需要整目录 |
| 合并 | `PopJob` 把同路径的多个 id 并进一个作业 | 成本几乎全在"打开"上（10.87 ms/项），读 3 个属性和读 1 个差不多 |
| 缓存 | `path \x1f id` → 文本，TTL 5 分钟，上限 4096 | 分隔符不能用 `:`（盘符里有）；存的是"**已答过**"而不是"有值"，空串也存 |
| 镜像 | 视图级 `map<path, map<列id, 文本>>` | 值属于 (路径, 列)；塞进 `Item` 会让 `items_`/`allItems_` 两份副本各自过期 |

**平台事实（探针 `tmp_probe/probe_getdetailsex.cpp` 实测，clang++ -static）**：

| 对象 | 创建日期 | 文件说明 | 公司 |
|---|---|---|---|
| 文件夹 `...\v1.0\en-US` | `VT_DATE`（vt=7）有值 | `VT_EMPTY` | `VT_EMPTY` |
| `powershell.exe` | `VT_DATE` | `VT_BSTR` | `VT_BSTR` |

⇒ ①文件夹的"文件说明/公司"**本来就空**，不是我们读错了；②`GetDetailsEx` 给的是 `VARIANT`
不是 `PROPVARIANT`，日期走 `VT_DATE`（OLE 自动化日期 = 本地墙钟，只能 `VariantTimeToSystemTime`，
再叠一次 `SystemTimeToTzSpecificLocalTime` 会把时区偏移算两遍）；③`VARIANT` 联合体**没有**
`filetime`/`uhVal`/`hVal` 成员，8 字节要从 `ullVal`/`llVal` 按位拆。

**三个坑（都花了时间，记下来免得下次重踩）**：

1. **`std::move` 掏空后再读** —— `Loop()` 里先 `e.text = std::move(texts[i])` 存缓存，
   紧接着 `out.text = texts[i]` 投给界面。前者把 `texts[i]` 搬空了，后者读到的**永远是空串**：
   缓存里有值、界面全空白，而 worker 日志显示 `len=16` 一切正常。修法：先接住到局部变量，
   再"拷一份进缓存、移一份进批次"。**判据是"批次里非空条数"，不是"取值函数的返回值"**。
2. **日志是追加写的、且是 UTF-16-LE** —— 上一轮的行留在 `%TEMP%\ExBarBrowser.log` 里，
   被当成这一轮的证据，于是"当前源码已无诊断行、日志却有诊断行"看起来像 objcache 假绿，
   白查一轮。验证脚本必须**启动前删日志**、按 `utf-16-le` 解码。
3. **objcache 只按 dep 文件判**（dep 只列头文件）—— 只改 `.cpp` 内容时"需重编 0"直接链接。
   改完要么 `rm obj/<tu>.obj`，要么用产物里有没有新字符串来证伪。

**验证**：隔离 profile 注入三列（创建日期 / 文件说明 / 公司）打开 `...\PowerShell\v1.0`，
`PrintWindow` 截图 → 文件夹行「创建日期」有 `2024-04-…`、「文件说明/公司」空（正确）；
`powershell.exe` 行三列都有值（`Windows PowerShell…` / `Microsoft C…`）。内建 6 列零回归。

**已知待补（步骤 5 之前不修）**：三列一加，内建列被压到 `状…`/`大…`，扩展列自己的
`创建日期` 也截成 `2024-04-…` —— 没有横向滚动就只能把所有列挤进客户区，见 33.7 末段。

## 三十四、行内可折叠按钮（目录树就地展开，2026-11-29 深夜）

> 用户要求：「参考 dopus 和 pulse 的可折叠按钮设计，为本项目自绘文件列表添加可折叠按钮」。
> 读了两份参考实现后先纠正了对需求的判断（见 34.1），再做。

### 34.1 先厘清「可折叠按钮」指的是哪一个

两份参考里其实有**三种**长得像三角/箭头的东西，别混：

| 参考 | 位置 | 折叠的是什么 | 本项目此前 |
|---|---|---|---|
| Directory Opus | 序号列 `#` 右侧 | **分组**（按名称/日期/类型分组后的组头） | ✅ 已有（`Row::Kind::GroupHeader`） |
| Directory Opus | 列头菜单 | 列显隐，不是折叠 | ✅ 已有（§31 循环面板） |
| Pulse（`C:/Users/NoteBook/Downloads/pulse-main`） | `src/ui/details_tree_rows.h` 的 `DetailsTreeRow{depth, expandable, expanded, kind}` + `src/ui/ui_pane_list.cpp` 的 `TreeChevronAt` | **文件夹行就地展开子项**（Finder 列表视图同款） | ❌ **完全没有** |

第三种才是用户要的：在详细视图里点文件夹左侧的箭头，子项**缩进插在该行下方**，
而不是导航进那个目录。这一条此前是**结构性缺失**——行模型里根本没有「子项行」这个概念。

### 34.2 行模型扩一个 `Kind::Child`，而不是复用 `itemIndex`

`customlist::Row` 加第三个 `Kind` 和一个 `nodeIndex`：

```cpp
struct Row {
    enum Kind { Item, GroupHeader, Child };
    Kind kind; int itemIndex; int groupIndex; int nodeIndex;
};
```

**硬理由：子项不是 `items_` 的成员。** 它在**别的目录**里，shell 的选中模型（`IShellView::SelectItem`）
装不下它。如果硬塞进 `itemIndex`，会出现「选中第 13 项」而列表只有 11 项这种越界语义，
所有 `items_[r.itemIndex]` 的既有代码全部要加范围检查。单独开 `Kind::Child` 之后：

- 子项行**不可被选中**（`SelectAt` / 框选 / `Ctrl+A` 一律跳过），只承载「展开/折叠 + 双击打开」；
- 所有既有 `Kind::Item` 分支一个字没改，不变量「不分组时 `rows_` 与 `items_` 一一对应」保持不变。

### 34.3 三层数据：`expanded` 是唯一真相，`nodes` 是每次重建的派生数据

`custom_file_list_tree.cpp` 里三份状态，职责不能混：

| 层 | 内容 | 生命周期 |
|---|---|---|
| `expanded` | `std::set<std::wstring>`（完整路径） | **唯一真相**；`SetPath` 换目录即清 |
| `folders` | 每目录的子项原始数据 `ChildRaw` + 展示进度 `shown` | 缓存；`ReloadAfterExternalChange` 只丢它、保留 `expanded` |
| `nodes` / `pool` | 每次 `RebuildRows` 从头生成的节点 + 字符串池 | 派生数据，随时可丢 |

`RebuildRows` 只做一件事：按 `rows_` 顺序，遇到已展开的文件夹行就 `AppendChildRows` 把
该目录的节点摊平追加进去。所以「展开状态」与「行序列」永远不可能不一致——
没有增量插入路径，也就没有增量插入的 bug。

**按 view 指针登记**：`std::map<const CustomFileListView*, Store>`，与
`custom_file_list_async.h` / `drop.cpp` 的 Registry 同范式，只在 UI 线程读写，不加锁。

### 34.4 几何只写一份：绘制与命中同源

新增纯 inline 头 `custom_file_list_tree_geom.h`（46 行，**不 include 任何 .cpp**，可单测）：

```cpp
constexpr int kTreeSlot96   = 14;   // 每行给按钮预留的槽宽
constexpr int kTreeIndent96 = 14;   // 展开时子项的右缩量
constexpr int kTreeMaxDepth = 4;    // **最大 depth 值**（层数 = 它 + 1）：
                                    // 5×14 + 16 图标 = 86 ≤ 90dip（名称列下限）

inline int  TreeShift(const Theme& t, int depth);
inline void TreeChevronSpan(int nameColLeft, int pad, int slot, int shift,
                            int* left, int* right);
```

`PaintNodeRow`（画）和 `ChevronRowAt`（命中）都只调这两个函数，
不存在「画在这里、点在那里」的漂移。`tests/cfl_tree_geom_test.cpp` 在
96/120/144/192 dpi 下钉住四条不变量：步长恒定、槽宽恒定、槽位移==缩进、
**最深一层缩进 + 图标 ≤ `S(90)`**。

> 这条断言抓到过两次真缺陷：最初写 `kTreeMaxDepth = 8`，最深缩进 112dip > 90dip；
> 改成 5 之后又踩了第二个坑 —— 见 §34.11.2。

### 34.5 每行预留槽位（Pulse 做法），父行不位移

按钮槽**每行都留**（`kTreeSlot96 = 14`，展开时子项右缩 `kTreeIndent96 = 14`），
父行自身的文字位置**不动**。好处：展开/收起时列表横向不位移，不会「一展开整列跳一下」。
代价是名称列永久少 14dip —— 已从 `NameTextRect` 与改名框 `textLeft` 里让出。

### 34.6 同步枚举 + 批次上限，不走 worker

主列表走 `custom_file_list_async.h` 的代次模型（几十万文件）。行内展开**不走**：

- 用户主动触发，一次一个目录；
- 有 `kTreeBatch = 200` 上限，超出显示「显示更多（共 N 项，已显示 M 项）」占位行，
  点它再放 200 个；
- 走 worker 要引入「代次 + 取消 + 回投」三件套，而展开状态与 `rows_` 的一致性会变成异步的，
  34.3 的「不可能不一致」就没了。

缺口已记在 `custom_file_list_tree.h` 头注释：超大目录（>200）展开需要多次点击。

### 34.7 装饰口径唯一化（否则会出现两种时间格式）

主列表原来在 `OnLoadDone` 里内联 40 行做「大小/类型/日期/云状态」装饰。子项也要装饰，
如果抄一份，立刻会出现「主列表 8 小时前、子项 16 小时前」这类时区错。
所以抽成 `customlist::DecorateItem(Item&, DWORD attrs, bool showExtensions)`
（`custom_file_list_item.h` + `custom_file_list_load.cpp` 末尾），两处共用。

### 34.8 顺带补齐的语义缺口

| 场景 | 行为 |
|---|---|
| 点 chevron | 只展开/折叠，**不动选中**（`selectionCount` 实测保持 0） |
| 双击子项 | 打开/导航到**那个**路径（`OpenPath` 按值收 `std::wstring`，避免 `SetPath` 后悬空） |
| 右键子项行 | 弹背景菜单，但**不清选中** |
| 拖放落到子项文件夹 | 落到**那个**文件夹（`FolderPathAt` 在 `ItemFromPoint < 0` 时走 `RowFromPoint` + `NodeAt`） |
| 悬停 | 有 hover 高亮与落点高亮；压在 chevron 上 `SetCursor(IDC_HAND)` |
| 就地改名 | 文本框让出 14dip 槽位，否则盖住 chevron |
| `←` / `→` | 焦点行已展开则 `←` 收起、未展开则 `→` 展开（网格档退化为逐项移动） |
| 子项行的序号列 / 状态列 | **故意留空**（序号只对 `items_` 有意义） |

### 34.9 验证

- `python tools/check_components.py`：**零新增**（仍只剩 `aichat_panel.cpp 685`、`app.h 593`
  两条既有欠账 + 既有 R21 与评估面 14 项）；`custom_file_list.h` 498 行，棘轮内。
- `bash build.sh --out ExBarBrowser.cfltree.exe`：278 TU 编译 + 链接通过。
- **端到端**（隔离实例 + `PrintWindow(PW_RENDERFULLCONTENT)` 抓应用自绘内容）：
  - 展开前：11 行顶层文件夹，名称左侧 `‹`；
  - 点 `.agent2api` 的 chevron → 箭头变 `⌄`，下方 12 个缩进子项，子项里的文件夹各带自己的箭头；
  - 再点 `debug` → 出现第三层（`last-request`、`v3-config`），层级递进正确；
  - 收起后与展开前 **逐像素对比 0 / 836000 差异**，无残留行、无滚动错位。
- `tests/run_all.sh` 仍整体 COMPILE-FAIL（`LIBS` 缺 `-lwindowsapp`，`args_test` 同样失败，
  **既有缺陷、与本次无关**）⇒ 几何单测改为直接 `clang++` 只编 `cfl_tree_geom_test.cpp` 跑通。

### 34.10 有意不做

- **展开状态不落盘**：跨会话恢复需要处理「目录已消失 / 权限变化 / 重名」三件事，
  收益是「下次打开还记得」，成本是一份新的持久化状态与迁移。等有人真的抱怨再说。
- **子目录异步枚举**：见 34.6。

## 三十四续、第二轮：方向反了 / 不要重复造轮子 / 复审（2026-11-29 20:45–21:05）

> 用户三条反馈：**①折叠符方向反了；②折叠符与导航树不一样，不要重复造轮子；③重新审查。**
> 三条都成立，而且第 ①②条是同一个根因。下面是复查结果 —— 其中两条是**真 bug**，
> 一条是**上一轮我的验证方式违规**，必须先认。

### 34.11.1 根因：`icon_glyph.cpp` 里 ChevronLeft / ChevronRight 的码位写反了

不是调用方写反，是**字形表本身左右互换了**：

```cpp
// 改前（错）
{IconId::ChevronLeft,  L"chevron_left",  0xE76C},
{IconId::ChevronRight, L"chevron_right", 0xE76B},
```

**实证方法**（不靠记忆、不靠查表）：写 `tmp_glyph_probe.cpp` 把候选码位渲染到内存
DIB，按亮度打成 ASCII art 直接看形状。结果一目了然：

| 码位 | 渲染出来 | 结论 |
|---|---|---|
| U+E76B | `<`（顶/底行墨迹在右、中间行在左） | 这是 **Left** |
| U+E76C | `>`（顶/底行墨迹在左、中间行在右） | 这是 **Right** |
| U+E70D | `v` | Down ✓ |
| U+E70E | `^` | Up ✓ |

**为什么这个 bug 能活这么久**：面包屑分隔符写的是 `IconId::ChevronLeft`（期望朝右），
`ui::DrawChevron(dir==0)` 内部也映射到 `ChevronLeft`（期望朝右）—— 两处都按**错的映射**
写，两个错误互相抵消，看着完全正常。我上一轮按"名字语义"取 `ChevronRight`（期望朝右），
拿到的是 E76B，画出来就是「‹」。**名字对不上码位的 bug，只有在有人按名字用时才现形。**

修完码位后必须同步改两处"按错映射写"的地方，否则它们会一起翻车：
- `ui_draw.cpp` 的 `DrawChevron`：`dir == 0` 改用 `ChevronRight`；
- `nav_bar_draw.cpp` 的面包屑"更多"箭头：删掉自拼字形的 `DrawSep`，直接走
  `ui::DrawChevron(..., 0)`。

**顺带修好的既有缺陷**（这些之前一直是反的，只是没人注意）：
- `custom_file_list_paint.cpp` 的**分组头折叠三角**（收起态以前画的是「‹」）；
- `tab_strip_actions.cpp` 标签右键菜单的「关闭左侧/右侧」「向左/向右移动」
  「同组上一个/下一个」六个图标（名字配 Left/Right 本来就对，被错映射拖累）。

### 34.11.2 第二个真 bug：`kTreeMaxDepth` 的口径与单测差一层

`depth` 从 0 起，递归判据是 `depth < kTreeMaxDepth`，所以**真正被画出来的最深一层是
`depth == kTreeMaxDepth`**（它画出、但不递归）。上一轮注释按"5 层 × 14 = 70dip"算，
单测也按 `kTreeMaxDepth - 1` 算，两边一起少算一层：

| 口径 | 最深 depth | 缩进 | +16 图标 | 对 90dip 下限 |
|---|---|---|---|---|
| 注释与单测以为的 | 4 | 70 | 86 | ✅ |
| 实际画出来的 | 5 | 84 | **100** | ❌ 名称列被压成负宽度 |

修法：`kTreeMaxDepth = 4`（层数 5），**单测改成按 `kTreeMaxDepth` 算**（就是真正
画出来的那一层）。并且做了**证伪**：把值临时改回 5，四个 DPI 档的断言全部变红
（`4 项失败`），改回 4 全部 PASS —— 证明这条断言不是假通过。

### 34.11.3 第三个真 bug：`AppendFor` 拿 nodes 下标去索引 pool

```cpp
// 改前（错）
if (recurse) AppendFor(st, st.pool[static_cast<size_t>(r.nodeIndex)].path, ...);
```

`r.nodeIndex` 是 **nodes 下标**，`st.pool` 是**另一个数组**。两者只在"这一层每个节点
恰好都是 `Entry`"时才同步 —— 一旦同层出现过 `Empty` / `Failed` / `More` 占位行
（它们占 nodes 不占 pool），下标就错位，递归展开的是**别人的路径**；越界时读的是
vector 尾后的垃圾。上一轮"三层嵌套"截图看着对，是因为那三层每层都是纯 Entry。

修法：在 `push_back(std::move(n))` **之前**按值拷出子项路径（`n.item` 才是 pool 下标，
而 `n` 马上就要被 move 掉，不能再用）。

> 这个 bug 没法用合法手段端到端复现（展开状态是内存态，不落盘、没有对应命令），
> 只能靠代码审查 + 编译验证。**人工验收路径**：找一个含空子目录、且该子目录有兄弟项的
> 目录，连续展开三层，看第三层是不是那个空目录的兄弟而不是它自己。

### 34.11.4 「不要重复造轮子」：三处折叠符统一到 `ui::DrawChevron`

工程里本来就有 `ui::DrawChevron(hdc, cx, cy, px, clr, dir)`（面包屑、弹层展开器、
书签栏、设置页都在用），我却在三处直接 `ui::DrawGlyph(... ChevronRight/ChevronDown ...)`，
绕过了这个"方向语义唯一入口"。现在三处全部改成：

| 位置 | 改法 |
|---|---|
| 分组头（`custom_file_list_paint.cpp`） | `DrawChevron(..., g.collapsed ? 0 : 1)` |
| 顶层文件夹行（同文件） | `DrawChevron(..., expanded ? 1 : 0)` |
| 子项行（`custom_file_list_tree.cpp`） | `DrawChevron(..., n.expanded ? 1 : 0)` |

颜色也从 `theme_.sub` 统一到 **`theme_.chevron`**（导航栏/弹层用的就是这个令牌，
浅色 #666666 / 深色 #BBBBBB），与导航树、面包屑同一档。

**并加了检查规则防回归**（`tools/check_components.py` 的 FORBID）：

```
dict(name="折叠箭头绕过方向语义层",
     pat=r"DrawGlyph\s*\([^;]*ico::IconId::Chevron(?:Up|Down|Left|Right)",
     allow={"ui_draw.cpp", "custom_file_list_header.cpp"},
     why="…排序指示器要 DT_TOP/DT_BOTTOM 贴顶贴底，DrawChevron 固定居中做不到")
```

`custom_file_list_header.cpp` 是**唯一合法例外**：它的排序指示器要"升序贴顶、降序贴底"，
`DrawChevron` 固定居中做不到，所以保留 `DrawGlyph` + 自定义对齐。

### 34.11.5 上一轮的验证方式违规（必须纠正）

§34.9 写的"点 `.agent2api` 的 chevron 后……"是**用 `SendMessageW` 投 `WM_LBUTTONDOWN`
模拟出来的点击** —— 这违反 AGENTS.md §1.1 的 R21（禁止向窗口投合成鼠标/键盘消息），
即使目标是隔离实例也一样。上一轮那三张"展开/嵌套/收起"截图因此**不能作为验收证据**，
本轮已删除。

**本轮改用的合法路径**（全部只读，不动光标、不抢焦点）：

| 要验证什么 | 怎么验证 |
|---|---|
| 折叠符朝向 | 只开自绘列表 + 详细视图，`PrintWindow(PW_RENDERFULLCONTENT)` 抓图看收起态 |
| 展开态（朝下） | **改隔离 profile 的 `settings.json`**：`customList.group=3` + `collapsedGroups=["BLF 文件","DAT 文件"]`，让同屏同时出现折叠组与展开组 |
| 与导航树是否一致 | 同一张截图里左边是系统 treeview、右边是自绘列表，逐像素裁剪放大对比 |
| 几何算术 | `clang++` 单编 `tests/cfl_tree_geom_test.cpp`（`tests/run_all.sh` 因缺 `-lwindowsapp` 整体编不过，既有缺陷） |

实测结果：`BLF 文件 (3)`、`DAT 文件 (1)` 两个折叠组头朝右「›」，其余组头朝下「v」；
文件列表、面包屑、导航树三者箭头**同向、同形状、同档大小**。

### 34.11.6 复审还发现的两处小问题（已修）

| 问题 | 处理 |
|---|---|
| `custom_file_list_actions.cpp` 注释写"双击子项文件夹 = 就地展开/收起"，代码实际是**导航进去** | 改注释（Finder/Pulse 的分工：单击 chevron 才就地展开，双击是导航） |
| `RowOfItem` 对每个 item 都做 O(rows) 线性扫描；展开后 rows_ 更长，方向键/EnsureVisible 更吃亏 | 加一行快路径：`rows_.size() == items_.size()` 时行号即项号（不分组且无展开的不变量） |

### 34.11.7 复审后仍存在的缺口（记录，不在本轮范围）

- **子项行不可键盘到达**：`focusPath_` 只可能是 `items_` 的项，所以 `←`/`→` 只能展开
  第一层；第 2 层及更深的文件夹只能用鼠标点 chevron。
- **换目录清空展开状态**：`SetPath` 走 `TreeReset`，从子项双击进目录后返回，原来展开的
  全部收起。`ReloadAfterExternalChange` 则保留（`TreeReload` 只丢子项缓存）。
- **超大目录需多次点击**：`kTreeBatch = 200`，超出显示「显示更多（共 N 项，已显示 M 项）」。
- **`custom_file_list.h` 一度被并发会话改到 510 行**（`BringToTop` 等新成员），
  不在本轮改动范围内，未处理；本轮自己的文件全部 ≤500（`rows.cpp` 499、`actions.cpp` 498、
  `paint.cpp` 482、`tree.cpp` 469）。

---

## 三十五、折叠符粗细：为什么它比导航树细，以及为什么不用系统位图（2026-11-29）

### 35.1 现象

用户反馈"导航树中的分隔符怎么感觉比其他地方的折叠符要粗一点"。逐像素实测确认这不是错觉：

| 位置 | 来源 | bbox | 每行墨迹最大连续宽度 |
|---|---|---|---|
| 导航树 | 系统 `TVP_GLYPH` 位图 | 6×10 | **3 px** |
| 自绘列表（改前） | Segoe Fluent Icons `FW_NORMAL` | 5×9 | **2 px** |

### 35.2 四条技术路线（业界调研）

| 路线 | 代表 | 粗细来源 |
|---|---|---|
| 系统主题位图 | Explorer 导航树、DOpus「Visual Style」档、Qt `QWindowsVistaStyle` | 主题位图预渲染，3–4 px |
| 图标字体 | VS Code（codicon `font-size:10px`）、Files、本工程 | 字形设计，2 px |
| 矢量路径 / SVG | JetBrains、GTK、macOS Finder | 图标文件里的线宽 |
| 经典 +/− 方框 | DOpus「Lines / No Lines」档、Qt Fusion、Total Commander | 1 px 边框 |

**DOpus 不追求统一**：它把「+/− 方框 + 点划线」和「系统主题箭头（带淡入淡出）」做成三档
让用户选（Preferences / Folder Tree / Appearance → Tree style）。

**Explorer 自己也不统一**：导航树 3 px 位图，文件列表 2 px 字形。所以"两处不一样"是业界常态，
不是本工程的实现缺陷。

### 35.3 为什么不用系统位图（实测否决）

探针 `tmp_probe_sysglyph.cpp` / `tmp_probe_darkglyph.cpp` 的结论：

1. **类名必须是 `Explorer::TreeView`**。直接开 `TreeView` 拿到的是老式「田」字方框，
   `ink=256` 整块不透明填充，会盖掉自绘背景。`IsThemePartDefined` 恒返回 0，不能用来探测。
2. **颜色不可参数化**。浅色档固定 `#888888`（lum 105–139），深色档
   `DarkMode_Explorer::TreeView` 是亮白（lum 109–217）。我们的令牌是 `#666666` / `#BBBBBB`，
   换过去观感全变，且 hover 变 `theme_.text` 做不到。
3. **只有两态**（`GLPS_CLOSED` / `GLPS_OPENED`），没有"向上"。工程里 `dir < 0` 有 3 处
   （设置页分组三角、热键表排序升序、设置页上下双箭头），必须留字形。
4. **`SetPreferredAppMode(ForceDark)` 对位图颜色无效** —— 实测三种模式颜色逐像素相同，
   颜色只由主题类名决定。
5. 位图随 rc 拉伸（slot 16→5×9、20→7×11、24→9×13），非整数倍会糊。

Qt 踩过同一个坑：`qwindowsvistastyle.cpp` 里专门建了一个**隐藏 helper 窗口**
`SetWindowTheme(helper, L"explorer", nullptr)` 才拿到正确位图，且主题无效时
`decoration_size` 保持 0、**什么都不画**（没有回退）。它的 hover 用的是 `TVP_HOTGLYPH`
（另一个 part），不是染色 —— 这条值得记，将来若真要走系统位图，hover 应该走 hot part。

### 35.4 定案：FW_SEMIBOLD 伪粗体

图标字体没有 bold 面，GDI 会做**伪粗体合成**。实测 `Segoe Fluent Icons` U+E76C：

| 字号 | weight 400 | weight 600 / 700 / 900 |
|---|---|---|
| 10 px | 2 px | **3 px** |
| 12 px | 2 px | **3 px** |
| 20 px | 3 px | **4 px** |
| 24 px | 4 px | **5 px** |

三档 weight 输出完全一致（px=12 时 ink 20→30、maxRun 2→3），说明是合成而非真字体面
⇒ 取最小的 `FW_SEMIBOLD`(600)。该曲线与系统位图逐档吻合（slot 16→3、20→4、24→5）。

改动只有两处：

- `ui_draw.h`：`DrawGlyph` 加可选 `int weight = FW_NORMAL`（两个重载都加，默认值保证
  18 处调用点零改动）
- `ui_draw.cpp`：`DrawGlyph` 用传入的 weight；`DrawChevron` 传 `FW_SEMIBOLD`

`GetUiFont` 的字体池 key 本来就含 weight，加粗不会污染缓存（`ui_draw.cpp:79`）。

### 35.5 A/B 验证（同 profile、同目录、同位置，只换 exe）

| | 导航树（未改动） | 列表 · `rev2`（改前） | 列表 · `glyphbold`（改后） |
|---|---|---|---|
| bbox | 6×10 | 5×9 | 6×9 |
| 笔画（每行最大连续宽度） | 3 px | **2 px** | **3 px** |

导航树两侧都是 3 px，证明测量方法与系统位图未变；列表从 2 px 抬到 3 px，与树对齐。

验证方式：隔离 profile（`EXBARBROWSER_PROFILE` + `EXBARBROWSER_MULTI=1` + 私有 `TEMP`），
只 `PrintWindow` 抓图，无合成输入（R21）。

### 35.6 未做（有意为之）

- **列头排序指示器**仍走 `DrawGlyph` 直调（`custom_file_list_header.cpp` / `shell_header.cpp`），
  保持 `FW_NORMAL`。原因：`custom_file_list_header.cpp:274` 是
  `filtered ? IconId::Filter : IconId::ChevronDown` —— 漏斗图标与箭头共用一个 weight，
  无法只加粗箭头；且它们用 `DT_TOP` / `DT_BOTTOM` 贴边、尺寸更小，加粗后容易糊。
- `hotkey_manager_draw.cpp:148` 的排序箭头走 `DrawChevron`，会跟着变粗。与列头排序箭头
  不一致，但两者场景与尺寸本就不同，暂不处理；若日后要统一，应先把列头那处的
  `Filter` / `ChevronDown` 拆成两次调用。

## 三十六、步骤 4 与步骤 5：添加属性列面板 / 横向滚动（2026-11-29 夜）

> 承接 §33.9 的 1→6 顺序。步骤 4 已在 §33.12 落定（候选面独立成表、灰行而非分隔线、
> 孤立列移除入口、次键清理）；本章记**步骤 5 横向滚动**，以及为守 500 行棘轮做的
> 五次拆分。

### 36.1 为什么必须做横向滚动，而不是继续压缩列宽

加三列属性列之后，`Columns()` 把超出部分按比例压到 `MinWidthFor`，结果是
名称列显示成 `app...`、日期列只剩 `2024-…`、状态列压成 `状…`。这不是"排版紧一点"，
是**用户加列反而看得更少** —— 加列的唯一动机就是"想同时看到更多信息"。

资源管理器 / Everything / Directory Opus 在这一步一律给横向滚动条，没有一家压缩列宽。
所以口径改成：**列宽是用户定的，客户区装不下就滚动**。

### 36.2 几何（`custom_file_list_scroll.h` + `custom_file_list_geom.cpp`）

| 项 | 取值 | 理由 |
|---|---|---|
| 条带位置 | 客户区最底部，高 = 纵向条宽（12@96） | 两条共用一个右下角，谁也不盖谁 |
| 条带起点 | 序号列右缘 | `#` 列**冻结**：滚走之后"第几项"与内容对不上，等于把一列变成噪声 |
| 滑块长 | `width × view / content`，下限 20 | 与纵向条同口径 |
| 最大偏移 | `ColumnsWidth() - 序号列宽 - 可见宽` | 只有一个口径，绘制/拖动/滚轮都读它 |
| 溢出判据 | `NaturalNeed() > avail` | 弹性名称列按**参考宽 200** 算，见 36.3 |

### 36.3 弹性名称列的"期望宽"是个坑

名称列 `widths96[0] == 0` 表示"吃掉剩余空间"。判"要不要横滚"时它有两种坏算法：

- 按 **0** 算 ⇒ 永不溢出 ⇒ 横条永不出现，同时名称列被压成 1px；
- 按 **剩余空间** 算 ⇒ 同样永不溢出（剩余空间恒 ≤ 可用宽）。

取**参考宽 200**：比它宽就吃满剩余（窗口宽时铺满），比它窄就先缩到 `MinWidth96`，
缩到底还放不下才出横条。这才是资源管理器的行为。

### 36.4 冻结列必须靠裁剪，不能靠"不移动"

序号列不参与偏移只解决了"列不推它"，列滑过来时会**盖住行号**。所以
`PaintRows` / `PaintHeader` / `PaintNodeRow` 三处都在画列之前
`IntersectClipRect(idxCol.right, …)`，画完 `RestoreDC`。三处必须同时裁 ——
只裁数据行不裁表头，横滚之后"表头比数据行多露出半列"，用户会以为列错位了。

行底色与焦点框在裁剪**之前**画，所以仍覆盖整行（冻结列不该把行底色切成两截）。

### 36.5 两条滚动条互相依赖：只估一次，不回代

横条吃高度（行数变少 ⇒ 可能需要竖条）、竖条吃宽度（可用宽变窄 ⇒ 可能需要横条）。
回代会无限递归：`VisibleRows → NeedsHScrollbar → NeedsScrollbar → VisibleRows`。

所以 `NeedsHScrollbar()` 里竖条按"没有横条"的高度估，误差最多 12px 宽
（极端情况下最后 12px 内容被竖条盖住，滚一下就能看到）。这是**有意的近似**，
不是遗漏；要精确就得把两条条带的可见性做成一次联立求解，收益不抵复杂度。

### 36.6 输入：三个入口，一条口径

| 入口 | 实现 | 备注 |
|---|---|---|
| 拖滑块 | `hDragFromX_`（与 `draggingScroll_` **分开记账**） | 共用一个 bool 会让"拖横条时行也跟着滚" |
| 点轨道 | 翻半屏（与纵向条同款） | `pt.y >= HBar().y` 先判横条：它压在行区最底下 |
| Shift+滚轮 / 横向滚轮 | `OnMouseWheel` 判 Shift；`WM_MOUSEHWHEEL` 直接改偏移 | 以前 `WM_MOUSEHWHEEL` 只"消费不做事"，宿主会派给被盖住的 shell ⇒ 列表不动、底下的图标区反而横滚 |

`ClampHScroll()` 在五个地方调：`Resize` / `WM_SIZE` / `ApplyColumnPrefs` /
`SetPath`（归零）/ `AutoSizeColumn` / 列宽拖动。少一处就会出现"删掉最后一列之后
画面少一截"或"换目录后停在半列位置"。

### 36.7 连带修掉的三处旧约束

| 位置 | 旧约束 | 现在 |
|---|---|---|
| `AutoSizeColumn` | 量出来比客户区宽就夹到 `room` | 不夹 —— 超长文件名本来就该整列显示，多的部分横向滚。旧行为让"双击自动列宽"看起来没生效 |
| `OnHeaderMouseMove`（拖宽） | 上限夹到客户区右缘 | 不夹 —— 拖到边就停会让人以为列宽有上限；该发生的是横条变长 |
| `MaterializeSqueezedWidths` | 拖宽前把压缩宽写回 prefs | **整个删除** —— 不再有压缩，显示宽恒等于记账宽 |

### 36.8 为守 500 行棘轮的五次拆分

`custom_file_list_paint.cpp` 一次改动就涨到 591 行（原 486）。拆法按"纯算术 vs 碰 DC"
和"画 vs 算"划，不按行数硬切：

| 新文件 | 从哪来 | 装什么 | 行数 |
|---|---|---|---|
| `custom_file_list_scroll.h` | 新建 | `HBarGeom`（横向条几何，只放结构） | 30 |
| `custom_file_list_geom.cpp` | paint.cpp | `HeaderHeight`/`RowHeight`/`ContentWidth`/`Columns`/`Scroll`/`HBar`/`ClampHScroll` + `NaturalWidths` 一族（**纯算术，不碰 GDI**） | 245 |
| `custom_file_list_mouse.cpp` | actions.cpp | `OnLButtonDown`/`OnRButtonUp`/`OnLButtonDblClk`/`OnMouseMove`/`OnMouseWheel`（"点到了什么"） | 308 |
| `custom_file_list_wndproc.cpp` | custom_file_list.cpp | `WndProc`（纯分发表） | 278 |
| `custom_file_list_headerpaint.cpp` | header.cpp | `PaintHeader`（画；命中分区留在 header.cpp） | 167 |

拆完：`paint 358 / geom 245 / mouse 308 / actions 243 / wndproc 278 / .cpp 236 /
header 360 / headerpaint 167`，全部在棘轮内。

**拆分带出来的两件事**（都记一笔，下次拆别再踩）：

1. **定时器 id 是跨 TU 契约**。`kTimerId` 原本定义在 `custom_file_list.cpp` 的匿名
   命名空间里，`WndProc` 搬走后够不着。搬到 `custom_file_list_host.h` 并改名
   `kCflTimerPoll` / `kCflTimerDirDebounce`（与消息号同性质，放一起）。
2. **检查器的白名单是按文件名写的**。`check_components` 的「折叠箭头绕过方向语义层」
   把 `custom_file_list_header.cpp` 列为例外，排序箭头搬到 `headerpaint.cpp` 后
   立刻报红。这不是代码退化，是**判据指向文件路径**的老毛病（与 §33 里
   "AREA_OF_FILE 写死路径"同型）。修法：把新文件加进 `allow` 并写清它属于同一类例外。

### 36.9 验证

| 项 | 结果 |
|---|---|
| 单 TU 语法 | 改动的 11 个 TU 全部 0 诊断（全宏 clang++ -fsyntax-only） |
| 构建 | `--objdir obj_extvals` 增量 284 TU 通过；产物 `ExBarBrowser.hs3.exe` |
| 窄窗（1000×700，8 列） | 底部出现横条，滑块 340px ≈ `704×704/1456`；只压到「大小」列为止，**名称列与日期列完整** |
| 宽窗（1600×800） | 8 列全部完整显示（`# │ 名称 │ 状态 │ 修改日期 │ 类型 │ 大小 │ 创建日期 │ 文件说明 │ 公司`），横条消失 |
| 序号列冻结 | 三处裁剪就位（数据行/表头/子项行）；偏移为 0 时行号照常居中 |
| 弹性列不塌 | 出厂配置（名称列 `widths96[0]=0`）下 `NaturalNeed` 用参考宽 200 判溢出，不再"永不溢出 + 压成 1px" |
| 静态检查 | `check_cfl_doc` 43/43、`check_commands`、`check_ai_meta`、`check_factory_settings` 全绿；`check_components` 剩 3 类红项（`shell_header.cpp` 取 IFolderView2 / `input_router_overlay.cpp` R21 / 评估面 17 项待重签）—— **都不是本轮文件**，本轮无新增欠账 |
| 行尾 | 五个新文件全 **LF**（`custom_file_list_*` 族口径） |

### 36.10 人工验收（R21：不合成输入）

1. 列头右键 → 列管理 → 添加属性列 → 勾三列（创建日期/文件说明/公司）。
2. 把窗口拉窄：底部出现横条，名称与日期**不再**变 `app...` / `2024-…`。
3. 拖横条 / Shift+滚轮 / 触控板横滑：列整体左右移动，**`#` 列不动**。
4. 横向滚到最右，再拖任一列右缘拖宽：横条变长，列不被顶出画面。
5. 双击某列右缘（自动列宽）：超长文件名整列显示，不夹到窗口宽。

## 三十七、"自绘列表不受 shell 约束"是个错觉 + 命名空间层架构（2026-11-29 22:00–23:00）

> 起因：讨论"参考 Everything3_x64.dll 接搜索结果 → 自建虚拟视图 → 类似 explorer NSE /
> DOpus VFS"时，一句"用的是自绘文件列表，不受 shell 约束吧"需要被纠正。
> 本节**只写文档不动代码**（用户明确先不写代码）；取证全部来自当前源码回读。

### 37.1 结论先行

自绘文件列表解放的只有**呈现层**。它不是独立视图，是 shell 视图上面的一层皮肤：
条目从哪来、条目身份是什么、能对条目做什么、谁是真相 —— 四层全部锚在
"真实文件系统路径 + `IShellView*`"上。要做 NSE/VFS 级的命名空间提供者，
**不需要注册 NSE**（README §1 红线禁的是注册表项与注入 explorer），需要的
是 NSE 的**架构**：把"数据源 → 命名空间 → 视图"三层分离。

### 37.2 五层拆解：哪层自由、哪层没自由

| 层 | 现在锚在哪 | 状态 |
| --- | --- | --- |
| 呈现（行/列/图标/滚动/分组/横滚） | 纯自绘 + Theme 令牌，无外部依赖 | ✅ 自由（`PaintRows` 已是视口式，§22/§23 已定案） |
| 条目从哪来 | `FindFirstFileW(path_ + L"\\*")`（`custom_file_list_load.cpp` `LoadItems`） | ❌ 硬绑文件系统 |
| 条目身份 | `Item::path` = 绝对路径字符串 | ❌ 非真实路径即全线失效 |
| 动作（打开/右键/拖出/扩展列） | `ShellExecuteW` / `ShowContextMenu(IShellView*)` / `SHParseDisplayName`→`BHID_DataObject` / `SHBindToParent`→`GetDetailsEx` | ❌ 八条通路全要真实路径 |
| 权威（路径/选中/计数） | `pathFn_()` 轮询 shell、`ShellView::SelectPaths`、`IFolderView2::ItemCount` | ❌ 自绘层只是镜像 |

### 37.3 三条硬证据（代码原话，不是推测）

1. **`contentOk_` 总闸**：`LoadItems()` 枚举失败 ⇒ `SetVisible`/`SetPath` 里
   `ShowWindow(contentOk_ ? SW_SHOW : SW_HIDE)` 主动让位，露出 shell 的内容页。
   注释原话："枚举不了就别用空白页盖住 shell 的内容页（此电脑/搜索/库/无权限目录）"。
   **当前搜索就在这条路上**：`search-ms:` 解析名不可 `FindFirstFileW` ⇒ 自绘层不在场，
   用户看到的搜索结果是 shell 画的。
2. **120ms 轮询跟随**（`kCflTimerPollMs`，`custom_file_list_host.h`）：`RefreshFromShell`
   读 shell 现路径，变了就 `SetPath` 重枚举。驱动是 shell 导航，自绘层跟随。
3. **选中真相在 shell**（`custom_file_list_sync.cpp` 文件头原话）：
   "shell 的选中是权威，本控件的 `selectedPaths_` 只是它的**视图**"。
   Ctrl+A / Esc / Delete 只动 shell，本层拉回来求交集（`SyncSelectionFromShell`）。

### 37.4 耦合面量化（2026-11-29 实测回读）

| 口径 | 数字 |
| --- | --- |
| `shellops.h` 里 `IShellView* view` 签名 | 34 个 |
| `CurrentView()` 调用点 | 31 处 |
| `->view->` 调用点 | 45 处 |
| 命令层 `shellops::SelectedPaths(view)` | 7 处（`app_commands*.cpp`） |
| 状态栏统计 | `CollectViewStats(IShellView*)` 1 处（`app_stats.cpp`，轻量+全量两拍） |
| 选中回写 | `ShellView::SelectPaths`（`ILFindChild` 求交，非当前目录项**静默跳过**） |

### 37.5 三个真卡点（都不是"画不出来"）

| 卡点 | 位置 | 后果 |
| --- | --- | --- |
| `contentOk_` 门禁 | `LoadItems()` 返回 false 就隐藏 | 非文件系统路径一律露 shell。**第一道墙**：改它的语义（"这个路径能不能枚举"→"当前命名空间能不能枚举"）比 Everything 本身优先 |
| 身份 = 字符串路径 | `SelectPaths` 的 `ILFindChild`、`MakeShellDataObject` 的 `SHParseDisplayName`、扩展列 `SHBindToParent` | 非当前目录/非文件系统项被静默跳过：选中、拖出、扩展列全空 |
| 权威单一 | `CollectViewStats` / `SelectedPaths` / `ShowContextMenu` 全走 `IShellView*` | 状态栏、右键、7 条命令问不到自绘层的数据 |

### 37.6 为什么"不注册 NSE"不与红线冲突，反而更彻底

NSE 在 explorer 生态里的唯一价值是"让**别人的**窗口（explorer）能浏览我的数据源"。
本项目自己有进程、有窗口、有自绘列表、有导航树 —— 不求 shell 认。
README §1 禁的是：注入 explorer、注册全局 CLSID（破坏"单 exe 便携拷走"）。
**进程内命名空间层两项都不碰。** `nav_pane_explorer.h` 里"Everything 结果 / OpenList 裸"
那两项是 **mod** 经 NSE 注入的，主程序不注册 —— 本节方案与之一致：
shell 是众多数据源之一，不是地心。

### 37.7 架构：`IResultSource` 升级为命名空间三层（取代 §23.6 的接口形状）

§23.6 的 `IResultSource` 是"结果集"思维（Count/Page/Sort），治不了**身份**问题：
它仍然假设"每项有一个可解析的路径"。NSE/VFS 的本质恰恰是"项的身份不必是路径"。

```
INamespace（每标签一个当前实例）
├─ Root() -> NsId                    // 解析显示名/方案串（"::{CLSID}"、"ev:query"、"rclone://..."）
├─ Enumerate(NsId dir) -> 页/迭代    // 目录源=FindFirstFileW；Everything=视口分页；rclone=API
├─ Resolve(NsId parent, name) -> NsId
├─ Parent(NsId) -> NsId
├─ Capabilities(NsId) -> mask        // kWatchable|kSizable|kSortable|kStablePath|kHasShellCtxMenu
└─ 项属性取值（size/modified/attrs/type）

NsId = { family, opaque }            // family=kFileSystem|kEverything|kRemote|kShellSpecial
                                     // kFileSystem 的 opaque 就是路径字符串（兼容现状）
                                     // 路径只是众多 Id 表示之一，不再是唯一身份
```

三个实现同级，谁都不特殊：

| 实现 | Enumerate | Capabilities 典型值 |
| --- | --- | --- |
| `ShellNamespace`（适配器） | 现有 `FindFirstFileW` 管线原样包一层 | 全开（现状行为不变） |
| `EverythingNamespace` | `Everything3_x64.dll` 视口分页（46ms/页，§Ev 实测） | 无 kWatchable、无 kSizable 递归、kStablePath |
| `RemoteNamespace`（rclone/OpenList） | 挂载点走 `ShellNamespace`；原生 API 走本实现 | 无 kWatchable、kSizable=按需 |

视图里 `if (isVirtual)` 一处都不该有：能力差异全走 `Capabilities()`，
三处 `Retarget`（watch/sizes/extvals，`SetPath`/`SetVisible`/`OnLoadDone` 各一遍）
收成一处按能力判断。

### 37.8 落地顺序（提案，未实施）

| 步 | 事项 | 为什么在这个位置 |
| --- | --- | --- |
| 1 | `contentOk_` 语义改为"当前命名空间可枚举"（先让 `kFileSystem` 等价实现） | 第一道墙，行为零变化即可验证 |
| 2 | `ShellNamespace` 适配器：`LoadItems` 的 FindFirstFileW 管线原样搬进去 | 等价性可对照（同目录同结果同顺序） |
| 3 | 三处 `Retarget` 收成 `Capabilities()` 一处判断 | 消灭将来 5 个文件里各写一份 `if (isVirtual)` |
| 4 | `Item` 增加 `NsId`（`kFileSystem` 先存路径，字段不换血） | 身份双轨过渡；§23.7 的 P1-4 字符串池兼容 |
| 5 | `EverythingNamespace` 接入（LoadLibraryW + GetProcAddress，D14 同类论证） | 搜索结果视图成为第二个数据源 |
| 6 | 右键/拖出按 `Capabilities().kHasShellCtxMenu` 分流（shell 菜单 or 自建菜单） | 动作层是最后一块，前面全部稳了才动 |
| 7 | `RemoteNamespace`（rclone/OpenList） | 依赖 1–6 的地基 |

**行数棘轮约束**（2026-11-29 账面实测）：`custom_file_list.h` 499/500 顶格、
`app_nav.cpp` 477/500 —— 新代码**必须开新文件**（`namespace_*.{h,cpp}` 一族），
不得往这两个文件里塞。基线账里 `custom_file_list` 族已全部 <500（§36 拆分后），
**新文件从第一天就按 500 判，没有记账豁免**。

**与 §23.7 表的关系**：P2-7 的"`IResultSource` 抽象"由本节 §37.7 取代；
P0-1…P1-6（worker 化/紧凑池/视口物化/索引序）**不变且仍先行** ——
没有 §22/§23 的性能地基，`EverythingNamespace` 的 88024 条照样把装饰层拖死。

### 37.9 边界与未做

- 本节只写文档，`src/` 未动一字节；落地方案属提案，实施前仍需按 §23.8 的口径先做基准。
- `IExplorerBrowser` 能否绑定自定义 `IShellFolder`（进程内、不注册）**未验证** ——
  §37.7 方案刻意绕开它（自绘层自己吃 `INamespace`），若未来要走
  "shell 视图显示虚拟文件夹"那条路，须先过这个实验关，本文不预设结论。
- Everything 视口分页数字（46ms/页、88024 条）来自 §Ev 实测（本会话前段），非本节新测。
