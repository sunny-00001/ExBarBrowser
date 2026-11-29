# 自绘文件列表视图模式：第三轮审查 + 优秀项目横向比对

日期：2026-11-29。范围：`src/view_modes.h`、`custom_file_list_grid.{h,cpp}`、`custom_file_list_{icon,paint,actions,rows,input,marquee,sync,tree}.cpp`、`app_commands.cpp` / `app_commands_view.cpp` / `app_custom_file_list.cpp`。方法：独立代理逐行审查 + Windows Explorer / Files / Directory Opus / Finder 的公开实现研究。**本报告不改任何代码。**

---

## 一、总体结论

几何同源性（`GridLayout` 一套算账）与近两轮修复（`SurfaceBackgroundFill` 高亮、hover 按列反算、焦点边框）**质量高，无回归**。但没有 P0 之外的干净通行证：**2 个 P1、6 个 P2、5 个 P3**。最需要优先处理的是「网格档 F2 改名框错位」和「`view.mode` 广播越界 + 假成功」。

| 级别 | 数量 | 性质 |
|---|---|---|
| P0 | 0 | 无崩溃 / 数据丢失 |
| P1 | 2 | 用户可感知的功能错位、命令语义错误 |
| P2 | 6 | 状态不一致、假成功、竞态 |
| P3 | 5 | 边界、一致性、可维护性 |

---

## 二、P1 缺陷（必修）

### P1-1　网格档 F2 就地改名框用详细信息档列几何，改的未必是看到的那一项

- 位置：`custom_file_list_rename.cpp:166-186` / `220-270`，入口 `app_commands_files.cpp:103-107`。
- `BeginRename` 不检查 `viewMode_`，任意非详细档下按 F2 都由自绘层接手；`LayoutRenameEdit` 的横向锚点是 `cols[kName].left + pad*2 + iconPx + kTreeSlot96`，纵向锚点是 `HeaderHeight() + (row-scroll_)*RowHeight()`。而网格档名称实际画在格子内图标下方居中（`icon.cpp:109-118`），两套几何完全不同源。
- 后果：编辑框飘到窗口左侧或盖在别的格子上，提交时 `fs.rename` 改的却是焦点项——**所见非所得**。
- 修法：`LayoutRenameEdit` 按 `viewMode_` 分支，非详细档用 `GridCellRect(g, RowOfItem(idx), idx%g.perRow, ...)` 反推名称矩形；短期至少让 `BeginRename` 对非详细档返回 `false` 并给明确提示（不能静默回落 shell 编辑框——自绘层盖着看不见）。

### P1-2　`ApplyViewMode` 越界广播给所有标签 + 所有窗格，却只给当前目录写规则

- 位置：`app_commands.cpp:91-120`（尤其 `:100-107` 广播、`:115-119` 只写当前 `host->path()`）。`Scope::CurrentTab` 声明见 `commands_table.cpp:192`。
- handler 声明作用域是「当前标签」，实现却遍历 `tabs_` 全部标签、全部窗格调用 `SetViewMode`。其它标签/窗格下一拍按各自目录规则被拉回，产生「切档 → 120ms 后跳回」闪烁 + `scroll_` 两次归零。
- 复现：Tab A 在 `C:\Photos`（记忆超大图标），Tab B 在 `D:\Docs`，在 B 执行 `view.mode:3` → A 立刻变小图标，120ms 后跳回，滚动位置被重置。
- 修法：只推给当前活动标签的窗格（双栏若同步则两个窗格各自写规则），去掉全表遍历。

---

## 三、P2 缺陷（应修）

| 编号 | 位置 | 问题 | 后果 | 修法 |
|---|---|---|---|---|
| P2-1 | `app_commands.cpp:266-275` vs `view_modes.h:78-91` | `App::ViewModeIndexFor`（按 fvm 取第一个）与 `viewmode::ModeIndexFor`（按 iconPx 最近匹配）两套反查口径 | `FVM_THUMBNAIL` 被 0/1/2 共用；缩放后导航栏菜单认成 0，状态栏认成 1 | 删前者，全工程统一 `ModeIndexFor` |
| P2-2 | `app_commands_view.cpp:240-252` | `view.mode`/`view.next`/`view.prev` 无条件 `return true` | `!host` / 越界时静默失败但记「成功」= 假成功 | `ApplyViewMode` 改返回 `bool`，失败 `NoteFailure` |
| P2-3 | `app_commands.cpp:125-154` | `mode<0`（跟随系统默认）分支不推 `customView` | 导航到无记忆目录后自绘层靠 120ms 收敛；读不到 shell 档位就长期停在详细档 | `mode<0` 也现读 shell 档位并即时推 |
| P2-4 | `custom_file_list.cpp:92-108`、`theme.cpp:340-352` | DPI 变化后 `rows_` 不重建（`Resize` 在像素尺寸不变时短路） | 跨 DPI 屏拖动且窗口像素不变时，`RowCount()` 与绘制行数不同源 → 滚动到底空白、点击错位 | `ReloadTheme` 比对 `dpi` 变化则强制 `RebuildRows()` |
| P2-5 | `custom_file_list_sync.cpp:12-22,30-36` | 200ms 写后抑制窗口在连续操作下不断顺延 | 连续框选/连点后立即 `Ctrl+A`，界面高亮与 shell 真相分叉，Delete 删错集 | 改「指纹抑制」：写出时记指纹，拉到相同指纹才跳过 |
| P2-6 | `custom_file_list_icon.cpp:194-202` | `SetViewMode` 不清 `marquee_`/`dragPending_`/`hoverPath_`，不保持焦点可见 | 框选未松手切档 → 选中集按新格子跳变；焦点项切档后可能不可见 | 切档时释放捕获、清手势状态、恢复焦点可见 |
| P2-7 | `custom_file_list_actions.cpp:168-199` | 网格档 Shift 扩选按 `items_` 一维区间，切档不清锚点 | 二维格子跨行选择时选中斜对角项，视觉不连续 | 网格档按 `(row,col)` 矩形选；切档清 `anchorPath_` |

---

## 四、P3 缺陷（顺手处理）

1. **焦点边框判据两档分叉**（`paint.cpp:344` vs `icon.cpp:97,150`）：详细档选中项无边框，网格档有。若有意请补注释，否则统一。
2. **`ModeIndexFor` 并列取先者**（`view_modes.h:83-87`）：`iconPx=72` 到大图标 96 与中图标 48 各差 24，误判为 1。并列时按更稳语义选（如优先较小档）。
3. **键盘唤起右键菜单固定第一列 x**（`actions.cpp:332-337`）：网格档焦点项在第 N 列时菜单错位。用 `idx % g.perRow` 反算列中点。
4. **`GridItemAt` 无 `availW` 参数**（`grid.h:68`）：几何同源靠 `perRow = availW/cellW` 隐式保证；日后改 `perRow` 算法易回归「画出最后一格点不中」。签名补 `availW` 显式裁边界。
5. **超窄窗口图标槽可能为负**（`icon.cpp:110-116`）：`iconW = min(iconPx, cellW - pad*2)`，极窄窗口为负 → 非法矩形。`std::max(1, ...)` 钳制。

---

## 五、与优秀项目的全面比对

### 5.1 档位模型

| 项目 | 档位 | 状态粒度 | 值得借鉴 |
|---|---|---|---|
| **Windows Explorer** | 8 档 `FVM_*`（含 `FVM_AUTO=-1`） | 每文件夹 Bag + 四级继承（本层→上层→用户默认→全局默认），MRU 长期不用会丢弃 | 本项目「每目录覆盖→系统文件夹档→全局」与之同构，方向正确 |
| **Directory Opus** | 大图标/小图标/列表/详细信息/详情+缩略图/Power/缩略图/平铺 | **文件夹格式（Folder Format）**：路径/通配符/正则自动套用视图+列+排序+分组 | 「详情+缩略图」是详细信息 + 缩略图**列**，不是独立档； folder format 比本项目规则更强 |
| **Files (files-community)** | 详情/列表/卡片/网格/分栏 + **自适应布局** | 每种视图可自定义项目尺寸；双窗格各自独立视图 | 跨视图缩略图尺寸同步；选中项强调色边框；图标按屏幕缩放比渲染 |
| **Finder** | 图标/列表/分栏/画廊（`Cmd+1..4`） | 每文件夹记忆视图，重启保留 | 键盘直达档位；画廊档用大预览 + 底部缩略图条 |
| **本项目** | 8 档（对齐 `view.mode` 契约） | 每目录覆盖→系统文件夹档→全局 | 已具备三级策略；但档位是静态表，无「每种视图自定义尺寸」 |

### 5.2 关键能力差距

| 能力 | Explorer | DOpus | Files | Finder | 本项目 | 差距性质 |
|---|---|---|---|---|---|---|
| 真缩略图 | ✅ `IShellItemImageFactory` | ✅ 多格式、可调尺寸 | ✅ 按屏幕缩放渲染 | ✅ 画廊大预览 | ❌ 仅 16/32px 系统缓存 | **功能缺口**，此前已声明不在范围 |
| 跨视图缩略图尺寸同步 | ✅ | ✅ | ✅（3.9 主打） | — | ❌ `kViewStyles` 各档固定 iconPx | 观感不一致 |
| 选中强调色边框 | ✅ 焦点框 | ✅ | ✅（3.9 增强） | ✅ | ⚠️ 本轮刚补网格档 | 已追平网格档 |
| 每目录视图规则 | ✅ Bag 继承 | ✅ Folder Format 正则 | ✅ | ✅ | ✅ 三级策略 | 已具备，规则表达力弱于 DOpus |
| 视图切换即时生效 | ✅ | ✅ | ✅ | ✅ | ⚠️ 靠 120ms 收敛（P2-3） | 竞态 |
| 就地改名（所有档） | ✅ | ✅ | ✅ | ✅ | ❌ 网格档错位（P1-1） | **必修** |
| 网格 Shift 矩形选 | ✅ | ✅ | ✅ | ✅ | ❌ 一维区间（P2-7） | 交互不一致 |
| Ctrl+滚轮调尺寸 | ✅ 详细信息字号 | ✅ 缩略图/字号 | ✅ | ✅ 图标大小 | ❌ 只改 shell iconPx，自绘层无感 | 功能缺口 |
| 列表档布局 | 横向 | **垂直列 + 水平滚动** | 横向 | 分栏纵列 | 横向（`cellW=180`） | 与 DOpus 不同，可接受 |
| 详情+缩略图混合档 | ✅ | ✅ 独立概念 | 卡片档 | 画廊档 | ❌ | 可后续规划 |
| 自适应布局 | 文件夹模板 | Folder Format | ✅ | — | 仅系统文件夹档 | 部分具备 |

### 5.3 从优秀项目提炼的三条设计原则

1. **视图档位是「文件夹状态」而非「全局模式」**。Explorer 的 Bag 继承、DOpus 的 Folder Format、Finder 的每文件夹记忆都指向这一点。本项目的三级策略方向正确，P1-2 的越界广播正是违背这一原则。
2. **跨视图的尺寸语义要一致**。Files 3.9 专门做「同步缩略图大小」、4.3 做「按屏幕缩放比渲染」；本项目 `kViewStyles` 每档硬编码 iconPx 且只取系统缓存，是观感割裂的根源。
3. **选中反馈必须显式且不依赖材质底色**。Files 3.9 用强调色边框增强网格对比度——与本轮 `SurfaceBackgroundFill` 冲黑修复是同一诉求。DOpus 还把「缩略图列紧贴名称列时视为一列」用于选择/高亮，避免视觉与语义分叉。

---

## 六、建议处理顺序

1. **P1-1、P1-2**：所见非所得 + 命令越界，影响最常见场景。
2. **P2-2、P2-1、P2-3**：假成功与档位反查统一，修复面小、收益高。
3. **P2-6、P2-7、P3-1**：切档手势清理与边框判据统一，属交互一致性。
4. **P2-4、P2-5**：DPI 与选中竞态，建议配合一轮 8 档切换回归（含跨 DPI、连续框选）。
5. **功能缺口（真缩略图 / 跨视图尺寸同步 / Ctrl+滚轮）**：独立立项，不在本次范围。

## 七、验证边界

上述 P1/P2/P3 均由静态代码审查得出，未做运行时复现（R21 禁止合成输入）。人工验收需覆盖：8 档 × 深浅色 × 100%/150% DPI、材质开关、多标签双栏切档、框选未松手切档、极窄窗口。

---

## 八、修复状态（2026-11-29 本轮落地）

| 编号 | 状态 | 落点 | 做法 |
|---|---|---|---|
| P1-1 | 已修 | `custom_file_list_rename.cpp` | `LayoutRenameEdit` 按 `viewMode_` 分支，非详细档用 `GridCellRect` 反推名称区（列表档横排、其余图标下方） |
| P1-2 | 已修 | `app_commands.cpp` / `app_commands_view.cpp` / `app.h` | `ApplyViewMode` 返回 `bool`、失败 `NoteFailure`；广播收窄到 `FindPane(host,...)` 命中的当前窗格 |
| P2-1 | 已修 | `app.cpp` / `app_commands.cpp` / `app.h` | 删 `App::ViewModeIndexFor`（按 fvm 取第一个的 fallback），全工程统一 `viewmode::ModeIndexFor` |
| P2-2 | 已修 | `app_commands_view.cpp` | `ViewMode`/`ViewNext`/`ViewPrev` 改 `return ApplyViewMode(...)` |
| P2-3 | 已修 | `app_commands.cpp` | `mode<0` 分支现读 shell 档位，`resolved>=0` 时即时 `customView->SetViewMode` |
| P2-4 | 已修 | `custom_file_list.cpp` | `ReloadTheme` 比「现在该有几行」vs `rows_.size()`，不等则 `RebuildRows()`（不新增成员，避开 500 行棘轮） |
| P2-5 | 已修 | `custom_file_list_sync.cpp` / `custom_file_list.h` | 固定 200ms 窗口改「写入前指纹」抑制：指纹没变=还没落地，一变立刻放行；2s 兜底 |
| P2-6 | 已修 | `custom_file_list_icon.cpp` | `SetViewMode` 清 `marquee_`/`dragPending_`/`hoverPath_`，并把焦点项 `ScrollRowIntoView` |
| P2-7 | 已修（半） | `custom_file_list_grid.cpp` / `custom_file_list_actions.cpp` | 新增 `RangeIndices`：网格档按 `(row,col)` 矩形扩选，详细档线性 |
| P3-1 | 已修 | `custom_file_list_paint.cpp` | 详细档焦点边框去掉 `&& !selected`，与网格档同判据 |
| P3-2 | 已修 | `view_modes.h` | `ModeIndexFor` 并列时取较小档（iconPx=72 → 中图标） |
| P3-3 | 已修 | `custom_file_list_grid.cpp` / `_actions.cpp` | 新增 `CellCenterOfItem`，键盘右键锚点落在焦点项自己的格子中心 |
| P3-4 | 已修 | `custom_file_list_grid.{h,cpp}` | `GridItemAt` 补 `availW` 参数并显式裁末列右侧余量 |
| P3-5 | 已修 | `custom_file_list_icon.cpp` | `iconW = max(1, min(...))`，横排/竖排共用，杜绝负宽矩形 |

**P2-7 的「切档清 `anchorPath_`」未采纳**：锚点是**路径**，切档后仍然有效；清掉会让「切档后再 Shift+点击」退化成单选，比原缺陷更烦人。该建议本来是线性区间缺陷的廉价补丁 —— 矩形选已按几何层实现，补丁不再需要。

**验证**：8 个改动 TU 单 TU `-fsyntax-only` 全通过；`build.sh --objdir obj_p3fix` 279 TU / 101.4s / `[完成]` → `ExBarBrowser.p3fix.exe`；五项静态检查无新增欠账（`app.h` 顺手从 593 压回记账 589）。运行时验收仍未做（R21 禁合成输入），需人工覆盖 8 档 × 深浅色 × 100%/150% DPI × 材质开关 × 双栏多标签。

---

## 九、真尺寸图标（用户实测反馈"还是不对"后的根因与修法）

前八节的修复都停在"自绘层有没有跟上档位"这一层。用户实测后仍报"还是不对"，
说明问题不在接线，而在**图标本身没有被画大**。

### 9.1 真根因

`custom_file_list_grid.h` 旧注释写着"系统图标缓存只有 16/32 两档，`DrawIconCentered`
的槽是**上限、不放大**"。于是：

| 档位 | 格子 | 图标实际像素 | 用户看到 |
|---|---|---|---|
| 超大图标 | 256 | 32 | 只有格子变大 |
| 大图标 | 96 | 32 | 只有格子变大 |
| 中图标 | 48 | 32 | 几乎没变化 |
| 小图标 | 16 | 16 | 正常 |

"切档有反应"的分界恰好落在 32px 以下 —— 所以小图标档看起来是对的，往上全是假的。

### 9.2 参考实现对照

**Pulse**（`src/ui/view_layout.cpp`，C++/Direct2D）：

```cpp
constexpr int kIconGridInsetDip = 4;
constexpr int kIconGridNameGapDip = 4;
constexpr int kIconGridNameLineDip = 18;
constexpr int kIconGridMinCellDip = 90;
constexpr int kIconGridMaxFillDip = 16;
constexpr int kIconGridGapX = 6, kIconGridGapY = 2;
// 槽宽 48 / 96 / 240（超大 240 是设备像素不缩放），超大槽高 180（4:3 适配横构图）
```

本项目档位表的 `cellH` 就是按这条公式反推的：
`cellH = inset(4) + iconPx + nameGap(4) + 名字块(lines*18+2) + 2`。

**Files**（`LayoutSizeKindHelper.cs`，C#/WinUI）的尺寸阶梯：

| 视图 | 图标像素 | 行高 |
|---|---|---|
| Details / List / Columns | 16 / 20 / 24 / 32 | 28 / 36 / 40 / 44 / 48 |
| Cards | 64 / 64 / 80 / 96 | — |
| Grid | 96 / 128 / 256 | — |

两家的共同点：**图标像素是"画多大"的输入，不是"槽上限"**。这正是本项目缺的那一环。

### 9.3 修法：三层

**第一层 `ui::DrawBitmapAlpha`（`ui_draw.cpp`）** —— 全仓唯一的位图绘制原语。
`CreateCompatibleDC` 按 `check_components` 规则只许出现在这个文件，所以位图绘制
必须收在这一处。用 `GdiAlphaBlend`（gdi32，不是 msimg32 的 `AlphaBlend`，不新增链接库），
配 `HALFTONE` + `SetBrushOrgEx(0,0)` 对齐（否则同一张图在不同位置有一像素相位差，
相邻格子看起来"抖"），用完还原。

**第二层 `ico::Sized`（`icon_resolve_sized.cpp`，独立文件）** ——
`SHCreateItemFromParsingName` → `IShellItemImageFactory::GetImage(px, SIIGBF_ICONONLY
| SIIGBF_BIGGERSIZEOK)`。`ICONONLY` 明确排除缩略图解码，不会在大目录里触发解码风暴。
实测 16/32/48/96/256 全部精确命中，0~31ms/项。

**第三层 `ico::SizedFrame`** —— 分帧取图。实测 4.4ms/项（96px）、4.8ms/项（256px），
一屏 30 项同步取要 130ms，滚动必卡。改为"每帧 20ms 预算 + 120ms 轮询补帧"，
视觉上是图标逐张变清晰。

### 9.4 两种缓存契约必须物理隔离

| | `ico::Cached`（HICON） | `ico::Sized`（HBITMAP） |
|---|---|---|
| 借用期 | 跨帧（导航栏/状态栏持有） | 一次绘制 |
| 淘汰 | 永不 | LRU 192 项（256KB × 192 ≈ 48MB 峰值） |
| 销毁 | 进程退出 | 淘汰时 `DeleteObject` |

写在一个文件里，读的人很容易照着上面给下面也加"永不淘汰" = 256KB × 几万项。
所以拆成 `icon_resolve.cpp`（428 行）+ `icon_resolve_sized.cpp`（216 行）。

失败项必须**负缓存**（`failTick`，30s 后允许重试），否则无权限/虚拟项会按帧数重放
shell 查询。

### 9.5 顺带修掉的 `ModeIndexFor` 真 bug

日志原文 `[view] set 5/256 -> 1/256`：请求 `FVM_THUMBNAIL(5)+256px`，shell 回读
**`FVM_ICON(1)+256px`** —— 两者是同一个"图标网格"族，只是尺寸不同。旧的
`ModeIndexFor` 按 fvm **严格相等**匹配，而表里唯一的 `FVM_ICON` 是下标 3（16px 小图标），
于是 256px 的超大图标被判成小图标 ⇒ 视图菜单打勾错位、"跟随系统默认"的目录被自绘层
画成 16px（与 shell 的 256px 打架）。

修法：`FVM_THUMBNAIL` 与 `FVM_ICON` 算同一族，族内按 iconPx 取最近档。
回归用例已补进 `tests/view_modes_test.cpp`（`ModeIndexFor(FVM_ICON, 256) == 0` 等 3 条）。

### 9.6 档位表（按真图标像素重写）

```cpp
inline constexpr ViewStyle kViewStyles[] = {
    {ViewKind::Grid,   256, 288, 304, 2},  // 0 超大图标（shell 上限 256）
    {ViewKind::Grid,    96, 120, 144, 2},  // 1 大图标
    {ViewKind::Grid,    48, 106,  96, 2},  // 2 中图标
    {ViewKind::Grid,    16,  68,  46, 1},  // 3 小图标
    {ViewKind::List,    16, 180,  24, 1},  // 4 列表
    {ViewKind::Details, 16,   0,  22, 1},  // 5 详细信息
    {ViewKind::Tile,    48,   0,  64, 2},  // 6 平铺
    {ViewKind::Content, 32,   0,  36, 1},  // 7 内容
};
```

`kMaxShellIconPx = 256`：`IShellItemImageFactory` 能给的最大就是 256（jumbo），
再往上只是把 256 位图拉大（糊且白费内存）。150%/200% DPI 下 96 DIP 会超 256，
所以钳制对每个档位都生效。

### 9.7 实测证据

隔离实例 + `view.mode` 逐档切换 + 只读截图（`owner=SELF` 归属校验），
四个图标档的"非背景像素数"单调递减，证明图标真的变小了：

| 档位 | 断言 | 截图归属 | 第一格非背景像素 |
|---|---|---|---|
| 0 超大图标 | `ok: true` | SELF | 39093 |
| 1 大图标 | `ok: true` | SELF | 33307 |
| 2 中图标 | `ok: true` | SELF | 19840 |
| 3 小图标 | `ok: true` | SELF | 15914 |
| 5 详细信息 | `ok: true` | SELF | 18959 |

视觉确认：mode0 一行 2 个 256px 图标、mode1 一行 4 个 96px、mode2 一行 6 个 48px、
mode3 一行 8 个 16px。

### 9.8 本轮顺带处理的既有欠账

| 文件 | 处理 |
|---|---|
| `shell_view_theme.cpp` | 527 → 450 行：`ScheduleScrollbarPaint`/`OnScrollbarPaintTimer` 移到新文件 `shell_view_overlay.cpp`（47 行）；`RestoreThemeState` 移到 `shell_view_theme_restore.cpp`（71 行） |
| `aichat_panel.cpp` | 685 → 683 行（记账值）：压缩两处冗余注释 |

**验证**：14 个改动 TU 单 TU `-fsyntax-only` 全绿；`tests/view_modes_test.cpp` 全部通过
（含 3 条新增回归）；`build.sh --out ExBarBrowser.vm2.exe --objdir obj_vm2` 285 TU /
`[完成]`；五项静态检查：**单文件 ≤500 行已转绿**，剩余 3 项（`shell_header.cpp` 手写 QI、
R21、评估面 17 项待重签）全是既有欠账，本轮零新增。

**已知遗留**：`Ctrl+滚轮` 调尺寸对自绘层仍无效（`view.zoom` 只改 shell iconPx，自绘层
按档位离散取图）；跨视图缩略图尺寸同步未做；人工 UI 验收（8 档 × 深浅色 × DPI × 材质）
仍未覆盖。

---

## 十、再比对：几何排布与 Pulse/Files 的逐项差距（2026-11-29 第二轮）

§九 修好了"图标画多大"，四档实测确实逐级变小。但用户仍要求"重新比对"，说明还有一层
没被检查：**格子怎么排**。§九 只保证了 iconPx 是"画多大"的输入，格子本身仍是
`perRow = width / cellW` 的朴素除法 —— 没有行边距、没有格子间距、没有余量吸收、
没有行居中。这一节把 Pulse 的 `icon_grid` 与本项目实测逐项对齐。

### 10.1 取证方式（与 §九 不同）

§九 用"非背景像素数"证明图标变大了。这一轮要证明的是**位置**，所以改成量像素：

- 8 档全量截图（隔离实例 + `view.mode` 逐档 + `owner=SELF` 归属校验）；
- 自写 PNG 解码 + 前景带扫描，量每档第一行的图标 bbox、左留白、上留白、
  相邻图标的 pitch（中心距）与 gap（右缘到左缘）、右侧余量；
- Pulse 的 `icon_grid` 用同一内容宽度（819px）与同一 DPI（125%）重算，逐项对比。

### 10.2 量出来的数字

内容区宽 819px、DPI 125%（`scale = 1.25`）。

| 档位 | 本项目 列数 | Pulse 列数 | 本项目 左留白 | Pulse 左留白 | 本项目 pitch | Pulse pitch | 本项目 格子间距 | Pulse gapX |
|---|---|---|---|---|---|---|---|---|
| 0 超大图标 | **2** | **3** | 63 | 10 | 360 | 269 | **0** | 7.5 |
| 1 大图标 | 5 | 5 | 17 | 19.5 | 150 | 157.5 | 0 | 7.5 |
| 2 中图标 | 6 | 6 | 34 | 10 | 133 | 134.4 | 0 | 7.5 |
| 3 小图标 | 8 | 4（144×28 左图右文） | 28 | 8 | 85 | 204.8 | 0 | 0 |

> 「左留白」= 第一枚图标可见像素到内容区左边界；「格子间距」= 相邻格子边到边。
> 本项目格子间距恒 0（`cellW` 就是 pitch），所以余量全变成**格子内部**的空白：
> 超大档实测相邻图标可见像素之间空 **137px**，Pulse 同档只空 28.75px（pitch 269 − 槽 240）。

三处一眼可辨的偏差：

1. **超大图标档少一列**（2 vs 3）。**但根因不是算术，是槽尺寸的选择**：Pulse 的超大槽
   写死 `240` **设备像素、不随 DPI 缩放**（`IconGridSlotWidth` 里 ExtraLarge 直接
   `return 240.0f`，注释写明 "stays 240 device pixels"），`cell0 = max(240+10, 112) = 250`，
   `(819-20+7.5)/(250+7.5) = 3` 列。本项目取 shell 的 jumbo 上限 256，`cell0 = 266`，
   `(799+7.5)/(266+7.5) = 2` 列。**把 Pulse 的槽也换成 256，它同样只排 2 列**（已验算）。
   所以这一项是"要不要为了多排一列把超大图标缩到 240"的产品选择，不是 bug。
   真正的 bug 是同一档里 `cellW=288×1.25=360` 比 `icon+2×inset=266` **多出 94px**，
   那 94px 全变成格子内部的空白（相邻图标空 137px）—— 这是下面第 2 条。
2. **gapX 大 6~18 倍**（137 vs 7.5、45 vs 7.5、80 vs 7.5）。本项目把余量全变成格子右侧的
   空白（`cellW` 固定，余数丢弃），视觉上就是"图标稀疏、右边一大片空"。Pulse 的余量
   优先给格子吸收（上限 16 DIP），剩余才平分成 gap，最后还有余就整行居中。
3. **小图标档形态不同**。Pulse 的 SmallIcons 是 `grid(144, 28, 16)` —— **左图右文、
   4 列**；本项目是"16px 图标在上、名称在下"的 8 列小格子。资源管理器的小图标档
   也是左图右文，本项目这一档形态是错的。

### 10.3 Pulse 的 `icon_grid` 与本项目的算术差异

Pulse（`src/ui/view_layout.cpp:284-315`）：

```cpp
const float pad   = 8 * scale;      // 行左右留白
const float gap_x = 6 * scale;      // 格子间距
const float gap_y = 2 * scale;
const float avail = max(1, width - 2*pad);
const float cell0 = min(avail, max(slot_w + 2*inset*scale, 90*scale));
const int   cols  = max(1, int((avail + gap_x) / (cell0 + gap_x)));   // 含 gap 的除法
const float spare = max(0, avail - n*cell0 - (n-1)*gap_x);
const float cell_w = cell0 + min(16*scale, spare/n);                  // 余量吸收
const float used = n*cell_w + (n-1)*gap_x;
pitch_x  = cell_w + gap_x;
origin_x = pad + max(0, (avail - used)*0.5);                          // 行居中
```

本项目（`src/custom_file_list_grid.cpp:6-32`）：

```cpp
g.cellW  = max(1, MulDiv(st.cellW96, d, 96));   // 固定值
g.perRow = max(1, width / g.cellW);             // 未含 gap
// 无 pad / 无 gap / 无 maxFill / 无 origin_x
```

五项全缺，且 `perRow` 的除法形式不同（`width/cellW` 会把本可容纳的最后一列算丢）。

### 10.4 逐项差距清单

| # | 差距 | Pulse 原值 | 本项目现值 | 用户可见后果 | 优先级 |
|---|---|---|---|---|---|
| G1 | 行左右留白 `marginDip` | 8 DIP | 0（`TextPadding` 只作用于名称） | 图标贴左边界，第一列几乎顶到边框 | **P1** |
| G2 | 格子水平间距 `gapX` | 6 DIP | 0 | 余量全堆在右侧 ⇒ 稀疏、右边大片空 | **P1** |
| G3 | 格子垂直间距 `gapY` | 2 DIP | 0 | 相邻行名称与下一行图标贴死 | **P1** |
| G4 | 余量吸收上限 `maxFill` | 16 DIP/格 | 无 | 宽窗口下格子宽固定，右侧空 | **P1** |
| G5 | 行居中 `origin_x` | `pad + (avail-used)/2` | 无 | 末列右侧余量不对称 | **P1** |
| G6 | `perRow` 含 gap 的除法 | `(avail+gapX)/(cell0+gapX)` | `width/cellW` | 窗口宽度恰好卡在临界值时少排一列（余量足够放第 N 列，但 `width/cellW` 算不到） | **P1** |
| G6b | 格子宽比图标+边多出 94px | `cell0 = icon + 2×inset` | `cellW96=288`（= 256+32） | 相邻图标空 137px（Pulse 28.75px），整行看着稀疏 | **P1** |
| G7 | 超大图标槽 4:3 | 240×**180** | 256×256 | 横构图缩略图上下被切 | P2 |
| G8 | 图标贴槽底 | `slot.bottom - side` | 槽内居中 | 名称与图标之间留白不均 | P2 |
| G9 | 小图标档形态 | 144×28 左图右文 4 列 | 68×46 上图标下名称 8 列 | 与资源管理器/DOpus 不一致 | P2 |
| G10 | 平铺档尺寸 | 280×72（多列） | 铺满整行（1 列） | 平铺档退化成"内容档" | P2 |
| G11 | 列表档 column_major | 竖向优先填充 | 横向 | 项目多时横向排到很宽 | P3 |
| G12 | 名称水平居中 | `DWRITE_TEXT_ALIGNMENT_CENTER` | `DT_LEFT` | 名称左对齐、与居中图标错位 | **P1** |

G12 是量出来的：mode0 第一格图标中点 x=408.5，名称中点 x=263.5，**偏左 145px**；
mode1 偏左 40px、mode2 偏左 31px。Pulse 的 `DrawCenteredIconName` 明确
`SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER)` —— 图标居中而名称左对齐，
是"看起来乱"的直接来源。

### 10.5 各档完整对照

| 档位 | 本项目（`kViewStyles`） | Pulse | Files（Grid 档） |
|---|---|---|---|
| 超大图标 | 256 图标 / 288×304 格 / 2 行文字 | 240×180 槽 / 4:3 / 2 行 | 256 |
| 大图标 | 96 / 120×144 | 96×96 槽 | 128 |
| 中图标 | 48 / 106×96 | 48×48 槽 | 96 |
| 小图标 | 16 / 68×46（上图标下名） | **144×28 左图右文** | 16（Details/List 族） |
| 列表 | 16 / 180×24 横向 | 220×24 **column_major** | 行高 24 |
| 详细信息 | 16 / 行高 22 | 16 / 行高 28 | 16 / 行高 28 |
| 平铺 | 48 / 铺满整行 | **280×72 多列** | —（Cards 64/80/96） |
| 内容 | 32 / 铺满整行 | 宽×76 / icon 32 | — |

### 10.6 建议修复顺序

**P1（G1/G2/G3/G4/G5/G6/G6b/G12）—— 一组改动，一次做完**。这几项是同一段算术
（`LayoutForMode` 的网格分支）与同一处绘制（`PaintGridCells` 的名称格式），
拆开做会互相打架（改了 gap 不改 perRow，列数会跳）。

具体做法：把 Pulse 的 `icon_grid` 逐行搬进 `LayoutForMode`，`GridLayout` 增
`padX`/`gapX`/`gapY`/`originX`/`originY`/`boxH` 六个字段（`cellH` 改语义为**行距** =
`boxH + gapY`，因为 `RowHeight()`/滚动/`VisibleRows()` 全都拿它当行距用）；
`GridCellRect` 用 `pitch` 而不是 `cellW` 推进；`GridItemAt` 同步用 pitch 反算列并
**判掉 gap 与行留白**（否则"看到的格子"和"点到的项"错位，这正是本文件 §5 记过的
同型坑）；名称改 `DT_CENTER`。

**G6b 的关键取舍**：网格族里 `cellW96` 不再参与算宽度。它的历史语义是"格子宽"
（超大档 288 = 256+32），而新模型里格宽由 `iconPx + 2×inset` 与 `minCell` 决定，
再按可用宽度吸收余量。把 288 当下限会让每格白白多出 94px —— 这正是"图标稀疏"
的直接来源。

**P2（G7/G8/G9/G10）—— 档位表与图标矩形**。G7 需要给 `ViewStyle` 加
`slotH96`（超大档 180）；G8 改 `DrawItemIcon` 的 y 为 `slot.bottom - side`；
G9 把 `ViewKind::List` 拆出 `SmallIcon` 族（左图右文）；G10 把 `cellW96` 从 0
改成 280。

**P3（G11）**：`column_major` 需要给 `GridLayout` 加字段并改
`GridRowOfItem`/`GridItemAt`/滚动三处，收益（少横向滚动）低于改动面，放最后。

### 10.7 本轮验证边界

- 只读截图 + `view.mode` 命令，零合成输入（R21）。
- 8 档全部 `owner=SELF`；几何数字由 PNG 像素扫描得出，不是目测。
- 未做：深浅色 × DPI × 材质的全矩阵（P1 修完后需补）；`Ctrl+滚轮` 仍对自绘层无效。

---

## 十一、P1 落地：网格几何按 Pulse 对齐（2026-11-29 第二轮修复）

§十 列了 12 项差距，这一节只做 P1 那一组（G1/G2/G3/G4/G5/G6/G6b/G12），
因为它们共用同一段算术，拆开做会互相打架。

### 11.1 改了什么

**`custom_file_list_grid.{h,cpp}`** —— `LayoutForMode` 的网格分支整体重写：

| 字段 | 语义 |
|---|---|
| `padX` | 行左右留白（8 DIP） |
| `gapX` / `gapY` | 格子水平/垂直间距（6 / 2 DIP） |
| `originX` | 首列左缘（行居中的结果） |
| `originY` | 首行上缘（4 DIP） |
| `boxH` | **可见格子高** |
| `cellH` | **行距** = `boxH + gapY`（语义变了，见下） |

`cellH` 的语义变更是这次最容易踩坑的地方：`RowHeight()` 直接 `return g.cellH`，
而滚动、`VisibleRows()`、`RowFromPoint()`、`Tooltip` 全都拿它当**行距**用。
如果让它保持"可见格高"，加了 `gapY` 之后每行会矮 2px、滚到底停在半行。
所以 `cellH = boxH + gapY`，`GridCellRect` 画的是 `boxH` 高的可见格子。

**`cellW96` 退出网格族**。它的历史语义是"格子宽"（超大档 288 = 256 + 32），
而新模型里格宽由 `iconPx + 2×inset` 与 `minCell` 决定、再按可用宽度吸收余量。
把 288 当下限会让每格白白多出 94px —— 这正是"图标稀疏、右边一大片空"的直接来源。

**列表档单独分支**。第一版改动漏了它，列表档被当成图标网格走 `icon_grid`，
行高从 24 变成 54（`inset + icon + nameGap + 名字块`）—— 实测截图里列表档
从 3 行变成 1 行。列表档是"固定格宽的多列行"（180×24、左图右文），
不能按图标反算行高，现在单独 return。

**`custom_file_list_icon.cpp`** —— 名称格式 `DT_LEFT` → `DT_CENTER`；
图标槽与名称区改用 `kGridInsetDip96` / `kGridNameGapDip96` / `kGridNameInsetDip96`，
与 `LayoutForMode` 用同一组常量（此前绘制层用 `TextPadding()` = 8，
几何层用 inset = 4，两套数字）。

**`custom_file_list_rename.cpp`** —— 改名框的 `nameArea` 同步到同一组常量，
否则框比文字偏几个像素（P1-1 修过一次的同型问题）。

### 11.2 实测（同 profile、同窗口、125% DPI、内容宽 819px）

| 档位 | 列数（前→后） | pitch（前→后） | 名称中点偏差（前→后） |
|---|---|---|---|
| 0 超大图标 | **2 → 3** | 360 → 270 | −145 → **−2** |
| 1 大图标 | 5 → 5 | 150 → 139 | −40 → **−1** |
| 2 中图标 | 6 → 6 | 133 → 139 | −31 → **−1** |
| 3 小图标 | 8 → 8 | 85 → 83 | 未测（单行档） |
| 4 列表 | 3 行 → 3 行 | — | 行高 18（未回归） |

「名称中点偏差」= 名称可见像素中点 − 图标可见像素中点。居中应 ≈ 0，
左对齐应 ≈ −(图标宽/2)。这一项从 −145px 降到 −2px，是 `DT_CENTER` 生效的直接证据。

Pulse 在同一内容宽度、同一 DPI 下（槽 240）排 3 列，与本项目现在一致。
把 Pulse 的槽也换成 256 后它同样只排 2 列 —— 说明 §十 里"少一列"的差异
本质是槽尺寸选择，不是算术错误（已在 §10.2 更正）。

### 11.3 单测

`tests/run_all.sh` 在本机编不过（`undefined symbol: RoGetActivationFactory`
等三个符号，既有环境问题，与本轮改动无关），所以新增 `tests/grid_geom_test.cpp`
用最小 harness 直接验 10 条不变量，全部通过：

1. 格宽 ≥ 图标 + 2×inset
2. N 列 + gap 装得进可用宽度
3. `originX` 让整行居中（左右余量差 ≤ 1px）
4. `cellH == boxH + gapY`
5. 相邻格子间距恰为 `gapX`、相邻行恰为 `gapY`
6. 格子中心命中自己（绘制与命中同源）
7. **gap 不属于任何项**（点缝不选中）
8. 列表档行高就是 24、无 gap / 无行留白
9. 平铺/内容铺满整行
10. DPI 升高图标不变小、不超 256

### 11.4 验证

- 6 个改动 TU + 8 个依赖 TU 单 TU `-fsyntax-only` 全绿；
- `bash build.sh --out ExBarBrowser.vm6.exe --objdir obj_vm6` 289 TU / `[完成]`；
- 8 档截图全部 `owner=SELF`；
- 四项静态检查全绿（commands / ai_meta / factory_settings / cfl_doc）；
  `check_components` 只剩两条既有欠账（R21 `input_router_overlay.cpp`、
  评估面 18 项待重签 —— 其中 `tests/grid_geom_test.cpp` 是本轮新增，需人工签发）。

### 11.5 探针的两个坑（写下来免得下次重踩）

1. **`WindowFromPoint` 必须声明 `argtypes`**。不声明时 `POINT` 按**引用**传，
   函数拿到垃圾坐标，`owner` 恒判成别人的窗口 —— 表现是"8 档全部 owner=OTHER"，
   而截图内容其实是自己的。
2. **`SetWindowPos(HWND_TOPMOST)` 会被静默拒绝**（返回值 1、exstyle 没有 `0x8` 位）。
   本机有全屏的宿主窗口盖着，直接置顶无效。先 `ShowWindow(SW_MINIMIZE)` 再
   `SW_RESTORE` 把 z 序权限拿回来，之后 TOPMOST 才生效。

### 11.6 仍未做

P2（G7 超大槽 4:3 / G8 图标贴槽底 / G9 小图标档左图右文 / G10 平铺 280×72）、
P3（G11 列表 column_major）、`Ctrl+滚轮` 对自绘层无效、跨视图缩略图尺寸同步、
人工 UI 验收（深浅色 × DPI × 材质全矩阵）。
