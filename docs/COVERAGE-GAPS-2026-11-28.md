---
status: current
baseline: 2026-11-28 08:35
scope: 结构化交互覆盖缺口（独立复审，不沿用 11-26 清单）
method: 五线重扫 —— 界面回调注册点 / WndProc 消息分支 / 组件内部菜单弹层 / 输入路由 / 命令表对照
related:
  - docs/COVERAGE-GAPS-2026-11-26.md
  - docs/FULL-COVERAGE.md
  - docs/REVIEW-SUMMARY-2026-11-26.md
---

# 结构化交互覆盖缺口（独立复审，2026-11-28）

> 本文是**在 11-26 那轮修复全部落地之后**从零重扫的结果，不沿用旧清单。
> 判据不是「有没有命令」，而是「同一动作是否只有一条强度不同的路径」：
> 人点一下有审计、AI 调一次没有（或反过来），就是缺口。
>
> 本轮扫出的两族（A1 文件视图右键、A2 快捷键管理器）**上一轮完全没覆盖到**：
> 前者动作不在我们的回调体里，后者不调 App 方法而是直调 InputRouter —— 两种都绕过了
> `check_ai_meta.py` 第 16f 项的扫描面。

---

## 0. 扫描方法

| 线 | 扫什么 | 为什么不可省 |
|---|---|---|
| 1 | `Set*Fn` 界面回调注册点 | 组件把动作交给 App 的唯一出口 |
| 2 | `WndProc` 的 `case` 分支 | 子控件用 `PostMessage(WM_APP_*)` 回主窗口，不经回调 |
| 3 | 组件内部 `ui::Menu` / `TrackPopupMenu` / shell `IContextMenu` | 弹层自己组装菜单时，动作号可能不进总线 |
| 4 | `InputRouter`（键位 / 鼠标 / 序列） | 输入层是「意图 → 命令名」的翻译层 |
| 5 | 命令表反查 | 前四条找「有动作」，这条确认「有没有结构化名字」 |

---

## 1. A 级：同一动作两条强度

### A1. 文件视图右键菜单的动词全部不进总线 —— 【重新评估：有意豁免，不改】

> **实施阶段的更正（2026-11-28）**：初稿把这条列为 A 级缺口并建议转投，深入核查后
> 判定**不该改**。理由三条，每条都指向"改了会回归"：
>
> 1. `AGENTS.md` §0 明确规定「右键菜单/拖放/重命名/排序分组/导航窗格全部由系统 shell
>    提供，不自绘」——这是项目的硬约束，不是疏漏。
> 2. **普通鼠标右键我们根本拦不到**：DefView 自己处理 `WM_RBUTTONUP` 并弹菜单。
>    只有 Shift+F10 走 `FileContextMenu` 命令 → `IContextMenu`。因此并不是"人点一下
>    有审计、AI 调一次没有"——人用鼠标时两边都不进总线。
> 3. `IContextMenu::InvokeCommand` 执行的是 **shell 动词**，带 shell 扩展的原生数据
>    格式（云盘的 CFSTR_*、压缩为 ZIP 的扩展动词等）。命令表里的 file.* 只覆盖
>    6-8 个动词且语义更窄；转投这几条、其余交 shell，会让**同一个菜单里一半走总线
>    一半不走**（正是上一轮记录的"半覆盖"盲区），且 `file.delete` 转投后会多一道
>    确认框——Explorer 右键删除不确认，这是行为回归。
>
> **结论**：登记为有意豁免。机器侧已有等价命令（file.copy/delete/rename/properties），
> 人侧沿用 shell 原生语义。判据不应扫这里——扫了会诱导后来者制造回归。

- **位置**：`shellops::ShowContextMenu`（`src/shell_ops_ctxmenu.cpp`）
  → `cm->QueryContextMenu()` → `TrackPopupMenuEx()` → `cm->InvokeCommand()`。
- **现状**：菜单由 shell 创建、动作由 shell 执行。本程序只负责弹菜单与转发 owner-draw
  消息，`FileCopy/FileDelete/FileRename/Properties/New` 等常见动词全部不经过
  `CommandBus`：`ConfirmIfDestructive` 不生效、审计无痕、AI 侧看不到人刚做过什么。
- **对应的命令其实都有**：`file.copy` / `file.cut` / `file.delete` / `file.rename` /
  `file.properties` / `file.new.folder` / `file.new.text` / `file.open.with`。
  两条路互不相交。
- **修法（根本）**：在 `InvokeCommand` 之前把动词串映射到既有命令并转投；
  映射不到的（第三方 shell 扩展动词）仍交 shell。映射表集中一处，
  **不重写任何文件操作**——handler 仍是唯一实现。
- **行为差异需评估**：`file.delete` 是 destructive，转投后会多一道确认
  （Explorer 右键删除不确认）。这是「两条强度统一」的必然结果，不是补丁。

### A2. 快捷键管理器窗口的写入直调 InputRouter —— 【重新评估：保留直调，补能力入口】

> **实施阶段的更正（2026-11-28）**：初稿建议把窗口全部写入转投命令，核查后判定
> **窗口的直调应当保留**。理由：`InputRouter` 已经是**唯一落盘实现**（命令 handler
> 内部也调它），这里没有重复造轮子；而窗口自带的撤销/重做栈、`BatchScope` 批量原子性、
> 逐条状态提示是命令总线**不提供**的编辑器语义——强行转投会丢掉这些功能，属于
> "为了覆盖而覆盖"的回归。
>
> **真正缺的是能力入口**（机器侧完全做不到的事），见 B2/B3/B4：序列编辑、鼠标规则
> 编辑、单项还原、键位表导入导出。补命令即可，handler 复用同一个 InputRouter。

- **位置**：`HotkeyManager::CommitCapture` / `ClearSelected` / `ResetSelected` /
  `ResetAll` / `ApplyUndoStep` / `ApplyImportText`（`src/hotkey_manager_*.cpp`）。
- **现状**：直接调 `InputRouter::SetKeyForSetting` / `ResetKeyForSetting` /
  `ResetDefaults` / `SetSequence` / `RemoveSequence` / `RemoveMouseRule`。
- **结构化侧只有**：`hotkey.set` / `hotkey.clear` / `hotkey.reset`（键盘单键，
  `src/app_commands_misc.cpp`）；处理器内部也调同一套 InputRouter —— 底层同源，
  **入口不同**，窗口那条没有审计。
- **硬缺口**（命令根本不存在）：
  - 单项还原（`reset` 只有全量）
  - 序列编辑（`hotkey.set` 明确拒绝序列，提示「去改 keymap.json」）
  - 鼠标规则增删改（mouse.json）
  - 键位表导入/导出（`config.export` 只管 settings.json）
- **修法（根本）**：补齐上述命令族，窗口所有写操作（含撤销/重做回放）转投命令，
  InputRouter 仍是唯一落盘实现——不新写第二套写盘逻辑。

### A3. 导航到任意 shell 命名空间路径没有结构化入口

- **位置**：`App::NavigateActive`（`src/app_nav.cpp`）。
- **入口（六处）**：地址栏回车（`navBar_.SetNavFn`）、面包屑段左键
  （`NavBar::ShowPathMenu` 的 `onNavigate_`）、历史/最近下拉、导航树点击
  （`navPane_.SetPickFn`）、书签点击（`BookmarkBar::Navigate`）、分类弹层。
- **现状**：六处直调 `NavigateActive`。结构化侧的 `fs.open` 先用 `tf::Exists`
  判存在，`::{GUID}`（回收站/网络/控制面板等命名空间项）会被判「不存在」而拒绝。
  ⇒ 人能进去的地方，机器进不去。
- **修法（根本）**：补 `nav.go {path}`，允许命名空间路径，复用 `NavigateActive`
  的人/机失败分流；`fs.open` 保持「必须是真实文件系统路径」的语义不变。
  六处入口转投 `nav.go`。
- **附带**：导航本身不进审计（高频、无破坏，历史栈已是它的状态记录），
  这里只解决「机器能不能做同一件事」，不制造审计噪音。

### A4. 标题栏 X / Alt+F4 不经过 win.quit

- **位置**：`WM_CLOSE` → `ConfirmExit()` + `OnDestroy()`（`src/app_wnd.cpp`）。
- **现状**：`win.quit` 存在，handler 与它同源，但按钮那条路无审计。
- **修法**：转投 `win.quit`；注意 handler 里的 `DestroyWindow` 不会再发 `WM_CLOSE`
  （`DestroyWindow` 只发 `WM_DESTROY`），且 `win.quit` 已在
  `kNoConfirmDestructive` 里、handler 自带 `ConfirmExit`，不会双重确认。

### A5. 导航栏「视图」按钮不经过 nav.viewmenu

- **位置**：`NavBar::Handle` 的 `else if (btn == kView) ShowViewMenu(pt);`
  （`src/nav_bar_input.cpp`）。
- **现状**：直调；系统菜单那条走的是 `nav.viewmenu` 命令。同一菜单两种强度。
- **修法**：改成 `Invoke(CmdId::NavViewMenu, ...)`，handler 已调 `ShowViewMenuAt()`。

---

## 2. B 级：能力缺口（动作没有名字）

| # | 动作 | 位置 | 说明 |
|---|---|---|---|
| B1 | 书签「打开全部（N 项）」 | `BookmarkBar::OpenFolderChildrenInTabs` | 内部逐项走 `fs.open.tab`，但「整组」意图无命令；AI 只能 list + 循环。补 `bmk.open.all {id,background}` 复用同一函数 |
| B2 | 键位表导入/导出 | `ExportToFile` / `ImportFromFile` / `ExportToClipboard` / `ApplyImportText` | `config.export` 只覆盖 settings.json；并入 A2 的命令族 |
| B3 | 鼠标规则增删改（mouse.json） | `InputRouter::RemoveMouseRule` 等 | 只有管理器窗口可达；并入 A2 |
| B4 | 序列增删改（keymap.json `sequences`） | `InputRouter::SetSequence / RemoveSequence` | `hotkey.set` 明确拒绝序列；并入 A2 |
| B5 | 停止 AI 生成 | `win.ai.stop` 声明未实现 | 面板里的停止在 Node/WebView 侧，宿主无命令。要么实现（接 aichat 服务的取消），要么删条目 |
| B6 | 7 条死条目 | `tab.merge`（不适用）、`view.toggle.checkboxes`、`search.everything`、`ext.run`、`ext.sendkeys`、`win.ai.toggle`（与 `ai.panel.toggle` 重复）、`win.ai.stop` | `check_commands.py` 报 244/237「三方一致」，但它只查「有没有 handler」，不查「声明了却没人实现」。CmdId 枚举保留项标废弃，不重排 |

---

## 3. C 级：已确认合规（下次不用重扫）

| 面 | 结论 |
|---|---|
| 标签条全族（点击/中键关/右键菜单/拖拽重排/拖出新窗口/溢出/颜色） | ✅ 全部转投命令，消息传 id 不传下标 |
| 书签栏全族（左键四态/中键/两套右键/WM_DROPFILES/OLE 拖放/键盘/菜单键） | ✅ 除 B1 外全部走总线 |
| 状态栏（10 个段点击/右键勾选/隐藏/图标大小滑块） | ✅ |
| 导航栏按钮、搜索框两条带、面包屑右键、列菜单、图标菜单 | ✅ 搜索族 5 条命令齐全 |
| 双栏族（视图菜单/chip/分割条拖动落盘/双击/右键菜单） | ✅ 拖动过程内存直写，松手经 `config.set` 落盘 |
| 设置面板全部写入（含「恢复默认值」） | ✅ 全走 `config.set` |
| 标题栏系统菜单、AI 面板 WebMessage 窗口动作 | ✅ 走总线 |
| 输入路由（键位/鼠标规则/序列/chord/序列执行） | ✅ 翻译层全部 `InvokeByNameLegacy` |
| 书签栏/导航树的拖放 | ✅ `bmk.add` / shell 拖放 |

---

## 4. 判据盲区（本轮真正的新增价值）

| 盲区 | 例子 | 为什么判据抓不到 | 补法 |
|---|---|---|---|
| 动作不在我们的回调体里 | A1：shell `IContextMenu::InvokeCommand` | 16f 只扫「回调体里有没有 CmdId」；这里根本没有我们的回调 | 动词映射登记为判据：扫 `shell_ops_ctxmenu.cpp` 里映射表存在 + `Invoke` 分支 |
| 写操作不调 App 方法 | A2：`router_->SetKeyForSetting` | 16f 找的是 App 方法直调；这里直调的是下层 InputRouter | 判据扫管理器写方法体内不允许出现 `router_->`，只允许出现 `CommandBus::Get().Invoke` |
| 声明了但没人实现 | B6：`implemented=false` 仍留在表里 | `check_commands.py` 只做表/keymap/处理器三方对账 | `check_ai_meta.py` 加一条：`implemented=false` 必须有显式废弃理由注释，否则红 |
| 重复命令 | `win.ai.toggle` vs `ai.panel.toggle` | 对账按名字，不按语义 | 同上条的人工判定 |

> **实施阶段的更正（2026-11-28）**：上表前两行的「补法」是初稿写的，但 A1/A2
> 重新评估后**不再适用**，切莫照着实现：
> - A1 已定为**有意豁免**（shell 右键是硬约束，动词映射会造成半覆盖 + 确认框回归），
>   因此**不加**"动词映射存在"的判据——加了反而诱导后来者制造回归。
> - A2 已定为**保留窗口直调**（编辑器语义），因此**不加**"管理器写方法体禁用
>   `router_->`"的判据——加了会把正确的直调判红。改为补机器侧能力入口（B2/B3/B4）。
> - 真正落地的是后两行：`check_ai_meta.py` 第 29 项已实现并做了负向验证。

**结论**：判据强度取决于「扫描面」而不是「条目数」；但**扫描面要跟着最终设计走**，
初稿判据若与重新评估的结论冲突，以结论为准并在此登记，别让后来者照旧补法开倒车。

---

## 5. 实施进度

未做的不打勾。每项写明验证方式。

- [x] **A1** 重新评估为**有意豁免**（不改代码；shell 右键是硬约束，转投会回归）
- [x] **A2** 重新评估为**保留窗口直调**（编辑器语义），改为补能力入口（见下）
- [x] **A3** 补 `nav.go`，三处收口回调（覆盖六处入口）转投
- [x] **A4** `WM_CLOSE` 转投 `win.quit`
- [x] **A5** 视图按钮转投 `nav.viewmenu`
- [x] **B1** 补 `bmk.open.all {id,background}` —— handler 复用 `BookmarkBar::OpenFolderChildrenInTabs`
  唯一实现（该能力从 private 提升为 public——它本就是菜单弹层与 handler 共用的打开能力，
  不是新写第二套），返回 `{"opened":N}`。命令表 251 条、三方一致。
- [x] **B2/B3/B4** 补键位编辑命令族：`hotkey.reset.one` / `seq.set` / `seq.remove` /
  `mouse.rule.set` / `mouse.rule.remove`。窗口侧保留直调（编辑器语义：撤销栈/批量事务），
  机器侧补入口，handler 与窗口共用 `InputRouter` 唯一落盘实现。
  - `hotkey.export`/`hotkey.import`：**仍未做**，如实登记。核查发现 `config.export`
    只导出 `settings_reg::Entries()` 的设置项，不覆盖 keymap.json/mouse.json，
    所以"配置导出已覆盖键位表"的说法不成立。真正的序列化核心
    （`HotkeyManager::BuildExportJsonText/ApplyImportText`）依赖 UI 行状态 `rows_`，
    handler 无法直接复用；要命令化得先把核心下沉到 InputRouter 数据层，
    属独立的键位域重构，不在本轮"入口收口"范围。AI 读写 keymap.json 已有
    `hotkey.set/clear/reset` + `seq.*` + `mouse.rule.*` 逐条命令，批量搬运暂缺。
- [x] **B5/B6** 死条目清理 —— 7 条 `implemented=false` 条目全部补显式废弃理由（含替代命令指认），
  CmdId 枚举不重排。
- [x] 判据强化：新增 `check_ai_meta.py` 第 29 项「未实现命令必须显式声明废弃理由」，
  理由含"改用 X"时校验 X 存在且已实现。**负向验证**：
  - 无标记的死条目 → 判据报 7 条红（确实能失败）；
  - 指认不存在的替代命令 → 判据报红、退出码 1；
  - 篡改后恢复，回到全部通过。
  这一条补上了 §4 表中「声明了但没人实现」与「重复命令」两个盲区——
  原来 `check_commands.py` 的三方对账抓不到它们。
- [x] 全量验证：
  - 编译 `build.sh --out /tmp/exbar_gap_final.exe` 成功（链接 0.8s，`[完成]`）。
  - `check_commands.py` 251 条 / 已实现 244 / 三方一致。
  - `check_ai_meta.py` 25 项（含新增第 29 项）全部通过。
  - 行数棘轮无新增违规（`app.cpp` 保持 849 未增长，其余改动文件 < 500）。
  - 全量单测 `EXBAR_TEST_OUT=tmp_tests_gap`：**75/75 PASS**（0 失败 / 0 编译失败）。
  - `check_components.py` 仅剩「评估面改动 7 项未重签」——本轮改了 `check_ai_meta.py`
    （判据变强），其余 6 项是其他会话既存改动；需用户 `gen_eval_baseline.py --human-confirm`
    重签，未擅自执行（重签会在 git 留痕，属人的责任动作）。
