---
status: current
baseline: 2026-11-28 16:40（第 3 批后重新取证：A-1 降级为假缺口/能力边界，A-7 收窄为"批量操作进度"）
scope: 当前项目 vs Windows 11 资源管理器的**交互**比对（非命令层对账）
method: 五路取证 —— ① 命令表/处理器对账脚本实跑 ② 键位表 + 系统兜底表逐条核 ③ 源码符号级检索（拖放/选择/预览/筛选/命令栏/垂直标签/缩略图…） ④ 既有基线文档交叉核对 ⑤ 记忆结论反向复核
related:
  - docs/EXPLORER-GAP-AUDIT.md      （2026-11-21 的命令/功能层审计）
  - docs/PARITY.md                  （mod vs 本工程命令层对账）
  - docs/COVERAGE-GAPS-2026-11-28.md（结构化交互覆盖缺口，A1-A5/B1-B6 已收口）
  - docs/DUAL-PANE-GAP.md           （双栏族）
  - docs/SETTINGS-GAPS-2026-11-27.md（设置项缺口）
---

# 与资源管理器的交互比对（2026-11-28）

> **与既有文档的分工**：本仓已有 `EXPLORER-GAP-AUDIT.md`（命令/功能层）与
> `COVERAGE-GAPS-2026-11-28.md`（结构化双路径）。那两份查的是"**命令有没有、**
> **同一动作是不是两条强度**"。本文查的是另一层——**Explorer 有哪些交互手势，
> 本项目有没有对应的落点**，包括那些根本不该变成命令的（纯手势、纯 shell 白送）。
>
> 结论口径：**每条都带源码符号级证据或脚本实跑数字**，不写"据说"。
> 凡与既有文档冲突处，本文标注了**冲突与更正**（既有文档已过时的部分照样指出）。

---

## 0. 结论速览

| 维度 | 状态 | 一句话 |
|---|---|---|
| 导航 / 面包屑 / 地址栏 / 搜索 | ✅ 可替代 | 地址栏编辑、Tab 补全、系统自动补全、历史下拉齐备；搜索走原生搜索文件夹 |
| 文件列表区（视图/排序/分组/列/缩放） | ✅ 可替代 | 8 档视图 + 任意属性排序分组 + `IColumnManager` 详情列 + Ctrl+滚轮缩放 |
| 右键菜单 / 拖放 / 重命名 / 缩略图 | ✅ shell 白送 | 文件区全部由 `IExplorerBrowser` 提供，不自绘 |
| 标签栏 | ✅ **超集** | 溢出、中键关、拖拽重排、拖出成窗、颜色、锁定、垂直分栏 —— 多项强于 Explorer |
| 状态栏 | ✅ **超集** | 10 段 + **图标大小滑块**（Explorer 只有底部计数条） |
| 双栏 | ✅ **超集** | 槽位化双栏 + 对侧即目标 + 交换/镜像，Explorer 无此概念 |
| 选择手势（多选/反选/按类型/按模式） | ✅ 可替代 | 4 类选择命令齐备；Shift+方向键走 shell 原生 |
| 书签栏 | ✅ **超集** | 分类树 + 拖放 + 拖拽重排 + 解散分类 |
| **命令栏（Win11 ribbon）** | ❌ **刻意关闭** | `GetPaneState` 对 `EP_Commands`/`EP_Ribbon` 回 `EPS_FORCE` 关掉 |
| **磁贴 / 紧凑模式** | ⚠️ 一半是假缺口 | **磁贴 = 第 6 档「平铺」`FVM_TILE`，本来就有**；「紧凑视图」是 shell 新版视图的内部布局，`IExplorerBrowser` 宿主无开关（见 §3 X-4） |
| **垂直标签** | ❌ 缺失 | Explorer 有，本项目只有水平 |
| **Peek（空格快速查看）** | ❌ 缺失 | 需自建预览窗，成本高 |
| **类型前缀跳转** | ❌ 缺失 | Explorer 按字母跳到匹配项，本项目无 |
| **文件拖入标签栏** | ✅ **已补（2026-11-28）** | `src/tab_drop.cpp`（OLE）+ `WM_DROPFILES` 双通道，落点语义在 `src/tab_strip_drop.cpp` |
| **列头点击排序** | ⚠️ 依赖 shell | 系统列头自带，但项目自绘视图菜单的排序是另一套入口 |
| **搜索筛选（按日期/类型）** | ❌ 缺失 | 只有 current/subtree/custom/thispc 四档范围，无属性筛选 |
| **文件操作进度 UI** | ✅ **已补（2026-11-28）** | 系统进度框本来就有（复制/移动/删除都不带 `FOF_SILENT`）；真缺口是**批量撤销逐项各起一次操作 → N 个进度框**，已合成为一次（`shellops::ApplyPathOps`） |
| **详情窗格（属性面板）** | ❌ 缺失 | 只有预览窗格，无详细信息面板 |
| **导航树右键节点菜单** | ✅ **已补（2026-11-28）** | `NavPane::ShowNodeMenu`：新标签/新窗口/终端/复制路径/加书签/属性/刷新/展开全部 |

**一句话**：日常浏览/文件操作/视图/快捷键层面本项目已**可替代甚至超过** Explorer；
剩下的缺口集中在**四类**——① 纯手势类（类型跳转、Peek）②
**Win11 新特性类**（垂直标签、命令栏；「紧凑视图」属**能力边界**不是没做）③ **大列表体验类**（详情面板）④
**搜索能力类**（属性筛选、整机搜索）。「拖入标签」「树节点右键」「批量操作进度」已在本轮补掉（见 §2）。

---

## 1. 已充分覆盖（不再重复审计的层）

以下能力在既有文档已收口、本轮源码复核**确认仍然成立**，不再算缺口：

| 层 | 覆盖内容 | 证据 |
|---|---|---|
| 命令层 | 251 条 / 已实现 244 / 处理器 244 / keymap 引用 243，**三方一致** | `tools/check_commands.py` 实跑 |
| 能力声明 | 29 项判据全过（含"未实现必须显式声明废弃理由"） | `tools/check_ai_meta.py` 实跑 |
| 键位 | Explorer 常用键位全部到位（`Ctrl+T/W/N/L/A/C/X/V/Z`、`F2/F5`、`Alt+←/→/↑`、`Alt+Enter`、`Alt+D`、`Ctrl+E`、`Ctrl+Shift+N/E/1..8` 等） | `data/keymap.json` + `src/keymap.cpp` 的 `kSysKeys` 20 条兜底表逐条核 |
| 结构化覆盖 | A1-A5 / B1-B6 全部收口（`nav.go`/`win.quit`/`nav.viewmenu`/`bmk.open.all`/`hotkey.reset.one`/`seq.*`/`mouse.rule.*`） | `COVERAGE-GAPS-2026-11-28.md` §5 已勾 |
| 详情列 / 缩放 | `IColumnManager` + `view.columns.*` + `view.zoom.*` + 状态栏滑块 | `src/shell_columns.cpp`、`src/status_zoom_slider.cpp` |
| 视图档位同步 | 档位/排序/分组/方向四项全从 shell 现读 | `view_modes.h::ModeIndexFor` |

**7 条未实现命令**（`tab.merge` / `view.toggle.checkboxes` / `ext.run` / `ext.sendkeys` /
`search.everything` / `win.ai.toggle` / `win.ai.stop`）已带显式废弃理由，判据第 29 项覆盖，**不是缺口**。

---

## 2. 缺口清单（按"能不能不做"分层）

### A 级：Explorer 有、成本可控、建议补

| # | 缺口 | Explorer 行为 | 本项目现状 | 证据 | 补法与成本 |
|---|---|---|---|---|---|
| **A-1** | ~~**紧凑模式 / 磁贴模式**~~ → **假缺口 + 能力边界** | 「查看」里有「紧凑视图」；「磁贴」布局 | **磁贴已有**：第 6 档「平铺」就是 `FVM_TILE`；**紧凑不可达**：shell 没暴露行距/内边距开关 | `src/view_modes.h:38`（`{FVM_TILE, 48, L"平铺"}`）；SDK `ShObjIdl.h` 的 `FOLDERVIEWOPTIONS` 只有 DEFAULT/VISTALAYOUT/CUSTOMPOSITION/CUSTOMORDERING/SUPPORTHYPERLINKS/NOANIMATIONS/NOSCROLLTIPS，**无行距项**；`IFolderView2::SetViewModeAndIconSize` 只有 (mode, iconPx) | **不补**（见 §3 X-4）。加一条"按了没反应"的菜单项比没有更糟；AGENTS.md §0「视图不自绘」又不允许自画紧凑列表 |
| **A-2** | **垂直标签** | Win11 支持垂直标签栏 | 只有水平标签条；`paneVertical` 是**双栏上下堆叠**，不是垂直标签 | `src/tab_strip.*` 全为水平布局；`config.h` 的 `paneVertical` 语义是双栏方向 | 需标签条改竖排 + 命中/绘制/拖拽全套改竖直。工作量**大**，但与项目"标签栏自绘"定位一致 |
| **A-3** | **文件拖入标签栏开新标签** | 可把文件拖到标签上/标签栏 | ✅ **已补**：`tab_drop.cpp` 挂 OLE `IDropTarget`，`WM_DROPFILES` 走同一落点；拖入高亮是底部 accent 线 | `src/tab_drop.cpp`、`src/tab_strip_drop.cpp`、`src/drop_paths.cpp` | 完成。语义：目录 → 新标签；文件 → 它所在的目录；命名空间项原样。派发走 `tab.new`（`Actor::Drop()`），审计同源 |
| **A-4** | **类型前缀跳转** | 在列表按字母跳到下一个以该字母开头的项 | 无 | 全仓无 typeahead 符号；`src/sequence_overlay.cpp` 的「快速跳转」是**序列模式**（`/` 前缀跳书签/历史/标签），不是列表内首字母跳转 | 需在 shell 视图上截获 WM_KEYDOWN 做首字母匹配 + `IFolderView2::SelectItem` |
| **A-5** | **4 条命令无任何键位** | — | ✅ **已补**：`Ctrl+Alt+H` / `Ctrl+Alt+F` / `Ctrl+Alt+Shift+S` / `Ctrl+Alt+Shift+R` | `data/keymap.json` + `src/keymap.gen.h`（重生成） | 完成。字母助记 H/F/S/R，与全部已占用键（含 `kSysKeys` 20 条）无冲突 |
| **A-6** | **导航树右键只有 shell 默认项** | 树节点右键有该文件夹的 shell 动词 | ✅ **已补**：`NavPane::ShowNodeMenu`，走与空白区同一条"延后到正常消息循环 + `ui::Menu::Show`"路径 | `src/nav_pane_events.cpp`（节点分支）、`src/nav_pane_shell.cpp`（菜单内容） | 完成。内容 = 新标签/新窗口/终端/复制路径/加书签/属性/刷新/展开全部；`MENU_ACTIONS` 已登记 6 条 |
| **A-7** | **批量操作进度与取消** | 大批量复制弹**一个**系统进度条，一次取消全停 | ✅ **已补**：整批合成一次 `IFileOperation`。原证据（"未挂 `IFileOperationProgressSink`"）**是看错了函数** —— `Commit` 早就 `Advise`，单条操作的进度框本来就有；真缺陷是**撤销栈逐项各起一次操作** | `src/shell_ops_path.{h,cpp}`（`ApplyPathOps` / `MatchDoneToOps`）、`src/shell_op_exec.{h,cpp}`（`ItemOutcome`）、`src/app_file_undo.cpp` | 完成。判据：逐项结果按**解析名相等**回填（不按父目录推断，否则同名不同目录会串）；`tests/batch_undo_match_test.cpp` 钉住 6 组边界 |

### B 级：Explorer 有、依赖新组件或新架构

| # | 缺口 | 说明 | 判断 |
|---|---|---|---|
| **B-1** | **详情窗格 / 属性面板** | Explorer 右侧可展开「详细信息」多栏面板 | 需新组件。项目的**预览窗格**已覆盖 80% 使用场景，预览 ≠ 详情。**建议低优先** |
| **B-2** | **Peek（空格快速查看）** | 选中文件按空格弹浮层预览 | PowerToys 式实现，成本较高。项目已有 `shell_view_preview.cpp` 可作参考但语义不同（Peek 是临时浮层）。**建议低优先** |
| **B-3** | **搜索的属性筛选** | Explorer 搜索可按「日期修改」「类型」等二次筛 | 本项目 `searchscope::Resolve` 只有 current/subtree/custom/thispc 四档**范围**，无属性筛选 | 范围与筛选是两层，不冲突；可在原生搜索文件夹视图上加 shell 的筛选器。**中等价值** |
| **B-4** | **整机搜索（此电脑）** | 已知边界：`ISearchFolderItemFactory` 作用域只能是单个普通目录 | 已在 `docs/EXPLORER-GAP-AUDIT.md` §2.1 如实登记为"明确报错"而非假绿。**不算新缺口**，但仍是能力差距 |
| **B-5** | **列表内多行/分组跨页选择** | Explorer 详情视图可跨文件夹边界选择 | 依赖 shell，`IFolderView2::SelectItem` 已够。**不适用** |
| **B-6** | **压缩为 ZIP / 发送到 / 还原旧版本 / 共享** | Explorer 右键有这些动词 | 走 shell 右键菜单（`IContextMenu`）→ 白送。**但**右键动词**不进命令总线**（`COVERAGE-GAPS` A1 已定性为**有意豁免**） | 不算功能缺口，但**审计可见性**有缺口 |

### C 级：有意取舍 / 不适用（**不是缺陷，别补**）

| 项 | 理由 | 证据 |
|---|---|---|
| **Win11 命令栏（ribbon）** | **刻意关闭**：本项目用自绘导航栏 + 视图菜单 + 命令面板替代 | `src/shell_view.cpp:113-131` 对 `EP_Commands`/`EP_Commands_Organize`/`EP_Commands_View`/`EP_Ribbon` 回 `EPS_DEFAULT_OFF\|EPS_INITIALSTATE\|EPS_FORCE`，注释写明"自绘导航栏/命令面板替代它" |
| **`tab.merge`** | 独立进程模型，不与 explorer 共享标签系统 | 命令表已标 `implemented=false` + 废弃理由 |
| **`view.toggle.checkboxes`** | shell 视图未暴露该接口 | 已显式声明废弃 |
| **`ext.run` / `ext.sendkeys`** | 安全边界（AGENTS.md R21 输入纪律） | 已显式声明废弃 |
| **粘贴到导航树 / 拖到树上** | 系统树控件自带 | shell 白送 |
| **文件区右键动词** | shell 自带完整动词集（含第三方扩展） | `AGENTS.md` §0"视图全部由系统 shell 提供，不自绘"是**硬约束** |

---

## 3. 与既有文档的冲突与更正（重要）

本轮**复核推翻**了三条既有记录 —— 若照抄会得出错误结论：

| # | 既有文档的说法 | 实测结论 | 证据 |
|---|---|---|---|
| **X-1** | `EXPLORER-GAP-AUDIT.md` §1.1 K2：「`TabNext`/`TabPrev` 完全无键」 | **已修**。`hotkeyTabNext`/`hotkeyTabPrev` 的 `key` 是 `"-"`（**显式解绑哨兵**，不是空），且 `Ctrl+Tab` 已由 `hotkeyTabCycleNext` 承担、`Ctrl+Shift+Tab` 由 `hotkeyTabCyclePrev` 承担 —— 这是**有意区分「顺序下一」与「MRU 循环」两套语义**，不是缺失 | `data/keymap.json`：`hotkeyTabNext="-"` / `hotkeyTabCycleNext="Ctrl+Tab"` |
| **X-2** | `EXPLORER-GAP-AUDIT.md` §1.1 K5 + §2.3：「状态栏缩放滑块未做」 | **已做**。`src/status_zoom_slider.cpp` 是完整实现（停靠点表、拖拽、贴图、`SetStopIndex`） | `src/status_zoom_slider.cpp` 全文 + `status_bar.cpp` 引用 |
| **X-3** | 项目长期记忆：「`data/keymap.json` 仍有 **49 条**序列绑定带参命令的违规」 | **实测 0 条**。169 条序列逐条比对 46 条带必填参数的命令，**无一命中**。该缺口已修复，文档/记忆过期 | 脚本实跑：序列 169 条 × 带参命令 46 条交集为空 |
| **X-4** | 本文 §2 A-1：「8 档表无紧凑/磁贴档」 | **一半是假缺口**：①「磁贴」= 第 6 档「平铺」`FVM_TILE`，`kModes` 里本来就有；②「紧凑视图」不是"没做"而是**拿不到** —— shell 的 `FOLDERVIEWOPTIONS` 只有 `FVO_VISTALAYOUT`/`CUSTOMPOSITION`/`CUSTOMORDERING`/`SUPPORTHYPERLINKS`/`NOANIMATIONS`/`NOSCROLLTIPS` 六个开关，**没有任何行距/内边距项**；`SetViewModeAndIconSize` 也只收 (mode, iconPx)。Win11 的紧凑布局在 shell 新版视图内部，`IExplorerBrowser` 宿主无从设置 | SDK `Include/10.0.26100.0/um/ShObjIdl.h` 的 `enum FOLDERVIEWOPTIONS`；`src/view_modes.h:38` |
| **X-5** | 本文 §2 A-7：「`IFileOperation` 未挂 `IFileOperationProgressSink`，大批量复制无进度」 | **证据取错了函数**：`Advise` 在 `Op::Commit` 里（`Begin` 只建对象+设标志），单条操作的系统进度框一直都在（复制/移动/删除都**不带** `FOF_SILENT`）。真缺陷在另一处：**撤销栈逐项循环调单条 API**，N 个文件 = N 次独立操作 = N 个进度框，且取消只对其中一个生效 | `src/shell_op_exec.cpp` 的 `Commit`（`op_->Advise`）；`src/shell_ops.cpp:437`（`TransferToFolder` 无 `FOF_SILENT`）|

> 这三条共同说明一件事：**既有文档的"缺口"栏需要定期回炉** —— 修复落地后没有回写，
> 下一轮审计会把已修的当未修。本文的做法是**每条结论都重新取证**，不复用旧结论。

---

## 4. 建议的落地顺序

| 批次 | 项 | 理由 |
|---|---|---|
| **第 1 批（零/低成本）** ✅ | **A-5** 补 4 条键位 | 纯绑键，改 `data/keymap.json` + 重生成 `keymap.gen.h`。**已完成**：`Ctrl+Alt+H/F`、`Ctrl+Alt+Shift+S/R`；`keymap_test` 通过（112 热键 / 169 序列） |
| **第 2 批（小）** ✅ | **A-3** 标签栏接收拖放 · **A-6** 树右键节点菜单 | **已完成**。A-3 新增 `tab_drop.cpp` + `drop_paths.cpp`（与书签栏共用解析）；A-6 复用空白区的"延后显示"路径，菜单内容进 `MENU_ACTIONS` 登记 |
| **第 3 批（中）** ✅ | **A-7** 批量操作进度与取消 | **已完成**（重新取证后**收窄了范围**）：A-1 经 SDK 取证是"假缺口 + 能力边界"，不写无用菜单项；A-7 的真缺陷是"撤销栈逐项各起一次 `IFileOperation`"，已把整批合成一次（`shellops::ApplyPathOps` + `shellopexec::ItemOutcome`），逐项结果按解析名回填 |
| **第 4 批（大）** | **A-2** 垂直标签 | 标签条全套改竖直，与项目定位一致但工作量最大 |
| **按需** | **A-4** 类型跳转 · **B-3** 搜索属性筛选 | 都在现有骨架上加一层，无架构改动 |
| **低优先** | B-1 详情面板 · B-2 Peek | 收益-成本比最低；预览窗格已覆盖大部分场景 |
| **不做** | C 级全部 | 违反 AGENTS.md 硬约束或已显式登记废弃 |

---

## 5. 一条口径提醒

**别把"shell 白送"当成"缺失"，也别把"没进命令总线"当成"功能缺失"** —— 这是两类不同的问题，
本轮最容易踩的坑：

| 现象 | 真相 | 处理 |
|---|---|---|
| 文件区右键菜单只有 shell 那些动词 | shell 自带，**功能不缺** | 不补（A1 已定性有意豁免） |
| 右键动词不进 `CommandBus` | **审计可见性**问题，非功能问题 | 若要补 = 动词映射表，会造成"半覆盖"+ 删除确认框回归，**A1 已明确否决** |
| 4 条命令无键 | **可达性**问题 | 补键即可（A-5） |
| 「紧凑视图」缺失 | **能力边界**（shell 没给开关），**不是没做** | 不补；写了也是"按了没反应"（A-1 / X-4） |

---

## 6. 口径与复核方式

- 命令/能力数字：`python tools/check_commands.py`、`python tools/check_ai_meta.py` **实跑**（2026-11-28 14:55）。
- 键位核对：`data/keymap.json`（112 热键 / 169 序列）+ `src/keymap.cpp` 的 `kSysKeys`（20 条兜底）**逐条比对**。
- 交互面：源码**符号级检索**（拖放 / 选择 / 预览 / 筛选 / 命令栏 / 垂直标签 / 缩放 / 树菜单 / 终端 / 属性）。
- 结论冲突处一律以**本轮实跑**为准，并把被推翻的旧结论登记在 §3。
- 本文只写**交互**层面的差距；命令层对账见 `docs/PARITY.md`，结构化双路径见 `docs/COVERAGE-GAPS-2026-11-28.md`。
