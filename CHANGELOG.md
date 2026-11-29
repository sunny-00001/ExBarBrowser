## [0.3.4] - 2026-11-29 · 自绘文件列表 + 亚克力材质 + 视图八档

> 符号:`+` 新增 · `~` 变更 · `!` 修复(含数据/崩溃级)· `-` 移除;逐条根因与实测判据见 `docs/CHANGELOG-0.3.4-detail.md`，自绘列表专项见 `docs/CUSTOM-FILE-LIST-2026-11-29.md`，材质机制见 `docs/WINDOW-BACKDROP-2026-11-29.md`。

### + 新增
- **自绘文件列表(`customFileList`,默认关)**:盖在 shell 视图之上的可见层,底层 `IExplorerBrowser` 仍负责导航/选中/右键/文件操作,选中双向同步。本次补齐 **8 档视图**(超大/大/中/小图标、列表、平铺、内容 + 详细信息;网格几何是纯函数,绘制与命中共用 `GridLayout`)、**UIA 无障碍**(根 `List`/项 `ListItem`,`UIA_ItemStatus` 拼类型·大小·修改时间,2000 行 `FindAll` 不再 O(n²) 超时)、**异步枚举**(worker 流式 `FindNextFileW`,UI 线程不阻塞,代次作废)、**自行接拖放**(`IDropTarget`/`IDropDragSource`)、**F2 就地改名**(`EDIT` 贴行,落盘仍走 `fs.rename`)、**目录变更监听**(`FindFirstChangeNotification` + 150ms 防抖整表重枚举)、**选中集拉取式同步**(廉价指纹:数量 + PIDL 哈希 + 焦点项)。
- **窗口材质:亚克力(`acrylicBackdrop`,默认关,仅深色生效)**:DWM 属性 38 + 客户区框延伸,五根栏 + 导航树都能透材质;只剩「亚克力 / 不用」两态,云母与自绘近似材质全部下线;旧 `backdropMode` 字符串存档迁移一次(只有 `acrylic` 算启用);弹层走 `DWMSBT_TRANSIENTWINDOW`;深浅色判据只在 `CurrentBackdropKind()` 一处。
- **圆角矩形全局开关(`roundedCorners`,默认开)**:栏内元素统一到 `Theme::R()` 半径令牌,关掉后 `FillRound`/`FrameRoundColor` 退化成直角;扩展到弹层/右键菜单/建议列表/命令面板/序列气泡的窗口区圆角裁剪(`ui::ApplyRoundRegion`)。
- **标签栏**:空白处右键菜单、拖文件悬停激活并落进该标签目录、悬停目录内容预览(不抢焦点穿透浮层)、标签组 `tab.group.*`、新标签默认目录 `tabNewDefaultPath`、溢出菜单策略 `tabOverflowMenu`、命名 token(`%P`/`%N`/`%R`)、接收外部文件拖放(`tab.new` 派发)。
- **地址栏输入收口**:裸命令/URL 交 `ShellExecuteW`;废弃 `SHAutoComplete`,改自绘非模态建议列表(历史/最近/子目录/命名空间,与地址栏等宽);`%VAR%` 展开、相对写法词法解析、Ctrl+Enter 新标签 / Shift+Enter 新窗口、粘贴并前往、拖文件夹即导航。
- **快捷键管理器**:`data/mouse.json` 成为第三张表(鼠标规则可编辑);文件式导入导出(`IFileDialog`);序列键可编辑(文本录入 + `seqov::TokenChar` 同口径校验)。
- **结构化覆盖补齐**:`nav.go` / `bmk.open.all` / `hotkey.reset.one` / `seq.set|remove` / `mouse.rule.set|remove`;导航树节点右键菜单八条动作;键位补齐 `tool.hash`/`tool.compare`/`session.save`/`session.restore`。
- **批量文件操作合成一次**:撤销/重做一整条记录时 N 个文件只起**一次** `IFileOperation`(一个进度框、一次取消全停),逐项成败由 `shellopexec::ItemOutcome` 回填,记录只留真正没做成的项。

### ~ 变更
- **视图档位口径**:出厂 `viewFollowSystem=true`,未手动设置过的目录返回 -1 不重套,视图交给系统默认;点档位只写「记住此目录」覆盖表(含子目录),「设为全局默认视图」会自动关掉 `viewFollowSystem`。
- **自绘列表细节**:状态列下限 96 → 68、大小列改左对齐(窄列特例:标记贴字段段右缘、标题不让位);筛选新增「已禁用」组;序列表提示改「回车编辑 / Delete 删除」。
- **按职责拆分**:`custom_file_list_actions` → `_load`;`app_tabs` → `app_tabs_identity`;`tab_uia` → `tab_uia_item`(540 → 293 行);行数欠账逐条销账。
- **流程**:去掉"每次改动必跑全量单测"的硬要求,验证以编译 + 三个静态检查为准(测试集保留,可 `bash tests/run_all.sh <过滤名>` 单项跑)。
- **`check_ai_meta` 第 16 项补扫描面**:热键管理器命令下拉与地址栏右键菜单登记进 `AREA_OF_FILE`,菜单项覆盖 93 → 100 项;「（暂无其它分类）」等禁用提示行归 `MENU_DISABLED_HINTS`。

### ! 修复
- **导航树滚动条是唯一一块不透材质的地方**:原生 `SysTreeView32` 滚动条走 uxtheme 深色配色(亚克力下暗 61 级)。**保留 `WS_VSCROLL`**(它是滚轮开关),在 `WM_NCCALCSIZE` 把客户区右边界推过去 ⇒ 非客户区宽度 0、系统那条滚动条无像素可画;滑块仍自绘。17 条判据 × 屏幕/`PrintWindow` × 深浅四组合全 17/17。
- **弹出菜单时主窗口整块变暗**:`RunModal` 的 `SetForegroundWindow` 让 Win11 把亚克力降级成不透明回退;改 `WS_EX_NOACTIVATE` + `SW_SHOWNOACTIVATE`,焦点留在原处、键盘由模态循环改投,前台看门狗 150ms 替代 `WM_ACTIVATE`。
- **框延伸遮罩公式错了 40+ 级**:实测是 `min(255, 材质 + 内容)`(**加法饱和**),不是 alpha 混合;内容被整体抬升而非衰减,九处注释/实现改正,浅色因此更不可行。
- **浅色主题栏位文字被材质洗没**:`ApplyBackdrop` 是否延伸进客户区改由 `theme_.dark` 决定 —— 浅色不延伸框,保持不透明客户区。
- **UIA 多选与焦点**:`AddToSelection` 因客户端先 `SetFocus` 而永远只选中一项(新增 `uia::kMsgFocus` 只移焦点行);`UIA_HasKeyboardFocus` 恒 FALSE(改 `GetGUIThreadInfo`,跨线程 `SetFocus` 改回 UI 线程)。
- **自绘列表日期少 8 小时**(`FindNextFileW` 给 UTC,改 `SystemTimeToTzSpecificLocalTime` 不用 `FileTimeToLocalFileTime`);**类型列恒为「文件」/显示名不剥扩展名**(`SHGetFileInfoW` 不认 `\\?\`,改裸路径,并按扩展名缓存 name/type:350 项 shell 调用 350 → 5 次);**F2 改名盲打**(编辑框建在 DefView 被自绘层盖住,改自绘层自己开框);**滚轮无效/反向/触摸板不累计**、**右键无反应**、**点进列表键盘不响应**、**导航闪烁**、**进此电脑只剩空白**、**取消选中后 shell 留旧选中**、**深色选中行对比度不足**、**Ctrl+Shift 点丢前批选中**、**开列表后拖放整体失效/拖不出**、**隐藏项口径不一致**、**外部改动列表陈旧**、**文字全部错位**、**切主题后列表消失**。
- **新建标签页文件列表空白**:`NewTab` 前台分支丢 `Layout()`(布局指纹含 `activeId_`),前台/后台统一重排。
- **标签栏**:pinned 单击切两次、中键/右键/滚轮 target 退化、tear-off 后 `skipNextAnim_` 残留、动画期间命中用未偏移矩形、UIA 用下标做身份切错标签(改稳定 id)。
- **Win+E 被序列弹窗吞掉**:钩子不认 Win 键,补 `VK_LWIN`/`VK_RWIN` 跟踪,带 Win 的组合一律放行。
- **序列表「还原全部」误重置组合键**:改按当前表分派,新增 `ResetAllSequences`。


## [0.3.3] - 2026-11-27 · P3 体验与稳定性批次

> 符号:`+` 新增 · `~` 变更 · `!` 修复(含数据/崩溃级)· `-` 移除;严重程度看正文。

### + 新增

- **书签栏打开语义**:中键后台开标签(分类则整组)、Ctrl/Shift 修饰反向覆盖「固定新标签」开关、「打开全部(N 项)」;栏上/溢出菜单/分类弹层三入口统一走命令总线。同批修 Delete 键穿透误删背后文件。
- **快捷键管理器**:整窗自绘三栏 + 非模态,顶部工具栏(组合键/序列键两张表开关 + 改键/清除/还原/撤销/重做/复制 id/导出/导入,右端搜索框与录制按钮)、列排序、多选、撤销/重做、右键菜单;冲突分硬/软两级并说明与谁冲突;搜索框可录制按键。
- **键位补齐**:`file.context.menu`(Shift+F10)打开文件区 shell 右键菜单;`win.focus.next/prev`(F6/Shift+F6)在地址栏→搜索框→文件视图→各栏循环,原 `view.pane.next` 迁至 Alt+F6。
- **命令自省与配置迁移**:`cmd.help {name?}` 运行期列出命令的 schema / risk / 参数 / 断言;`config.export {path?}` / `config.import {path}` 导出还原全部可写设置,逐项走 `config.set` 校验。
- **撤销历史弹层**:状态栏撤销 chip 弹出「撤销 N 步 · 操作」清单,点哪行经 `file.undo.to {index}` 撤到那步;redo 非空时末尾有「重做」。
- **拖拽与导航交互**:标签栏让位动画(按稳定 tab id 配对,不按下标)、浮层跟手、垂直越阈磁吸成窗;锁定标签拦下双击子目录导航(仅真子目录,同目录刷新放行);书签栏拖拽自动滚动独立开关。
- **六项写死行为改为可配置**:AI 终态气泡总开关、审计总开关、弹层拖拽阈值、书签栏滚轮步进、单标签隐藏标签栏、分割条粗细。设置项 65 → 71。
- **结构化入口**:`tab.move.to`、hotkey.set/clear/reset、`win.ai.peek` / `win.undo.history`;拖动栏边界落盘改走 `config.set`(失败如实告警,与设置面板同源)。

### ~ 变更

- **快捷键管理器布局**:表切换进工具栏,搜索框入工具栏右端,行高统一 28px;序列键与组合键分成两张表(原混排使只读行埋掉可编辑行);工具栏高度不再独立,随行高推导。
- **设置面板对标复核**:源码实测推翻「25 条改进项」清单假设(三栏、真实 EDIT 搜索、全走 config.set、单项恢复默认、外部刷新、最小尺寸、键盘导航均已实现);只修一处真缺陷——搜索词超 127 字符被 `wchar_t buf[128]` 静默截断。
- **按职责拆分**(单文件 ≤500 行门禁):`app_commands` / `bookmark_bar` / `app_panes` / `hotkey_manager` / `settings_reg_table` / `shell_input` 各拆出新文件,按语义切而非按行数硬切。
- **双栏协同入口**:活动侧指示条改画在窗口外缘(贴中线时与拖动指示同形,看起来像一直按在分割条上);新增「复制到/移动到对侧」状态栏 chip。
- **键位规则单一真相**:`data/keymap.json` 从"出厂默认"升为**唯一真相**——管理器改键/清除/还原、导入、`hotkey.set` 全部直接改写文件里那条的 `key`;原先落在 `state/tabs.json` 的 `hotkeys` 覆盖表整块删除。手改文件即刻生效(不再被隐藏的覆盖层压着),删掉文件即恢复出厂。`hotkeyOverrides` 回读面保留(改为从运行期键位表取,解绑出 `-` 哨兵)。
- **文档对账**:命令表搬家后订正所有指旧位置的文档与手抄编译命令(实测链接不过);命令表 243 / 已实现 236 / AI 暴露 196,序列数订正为 169;历史条目不改。
- **测试与静态检查**:全量单测 75/75(并发跑必须各设 `EXBAR_TEST_OUT`,否则日志互踩结论不可信);`check_ai_meta` 新增「界面回调必须真转投对应命令」检查。

### ! 修复

- **文件操作假成功(数据安全)**:IFileOperation 收成唯一执行点 `shellopexec::Op` + 四路判据(整体 HRESULT / 用户取消 / 逐项失败 / 排队全失败);`SetOperationFlags` 失败即中止,不再静默绕过回收站永久删除;复制/移动的撤销记录在冲突时不再记错落点——原会把用户原有同名文件当成副本删掉。
- **写入失败污染内存**:`AsInt` 拒收小数;`settings_reg::Set` 写后回读不一致时回滚旧值——「没生效」等于「状态没变」。
- **崩溃与越界**:状态栏右键菜单段名表漏项导致从 `nullptr` 构造字符串崩溃(加 static_assert 挡在编译期);标签栏 UIA 与拖拽落点下标越界;「移到分类」递归加 32 层上限;`IContextMenu::QueryContextMenu` 的 hmenu 误当输出参数导致菜单 100% 弹不出。
- **句柄与生命周期**:`Theme::Shutdown` 删了仍挂在窗口类上的背景刷;图标缓存只增不减(每进程 1 万 USER 对象上限);UIA `Root()` 锁内取裸指针、锁外 AddRef 的 UAF;状态栏拿已释放的 COM 指针做身份比较(改比视图 HWND)。
- **AI 通道**:`interrupted_` 粘滞导致关开一次后所有请求超时(补 `Queue::Reset`);tools/list 声明 90s 而管道实际 10s(改读传输层唯一真源);拒绝审计的 reason 落机器码(改读 `r.error`);停止时先 Interrupt 再 join,避免最长等 `aiTimeoutMs`。
- **界面静默失效**:滑块悬停态永久残留(缺 `TrackMouseEvent(TME_LEAVE)`);窄窗口书签栏倒置矩形与写死的假键位提示;`WM_APP_TAB_SELECT` 把标签 id 当下标(入队后集合可能已变);深色下主题重建失败留空白视图。
- **UI 线程卡死**:盘符路径递归枚举 `PKEY_Size` 会同步扫整棵子树(实测 D:\ 卡几分钟),盘符与虚拟根跳过。
- **偶发写盘失败**:杀软/索引服务短暂占用文件导致原子替换约 1.75% 失败且零重试,表现为配置回环随机失败;占用类错误有限次重试(10/30/70ms)后全部救回。
- **其它**:`hotkey.reset` 自断言方向反了;`fs.copy.pane`/`fs.move.pane` 违反 `fs.*` 组约定改名 `file.*`;书签栏新菜单文件漏登记致 8 条检查假报错;`win.quit` 双重确认合并为一问。

### - 移除与清理

- 删 `CommandDef::LegacyRisk()`、`settings.json` 只写不读的 `"version": 1`;订正 4 处与实现相反的注释/承诺(书签栏路径、ROADMAP 迁移、DECISIONS D5 等)。废弃 CmdId / `legacyName` / `audit.log` 镜像等按规则有意保留。
- 删 `data/keymap_presets.json`、`key_preset.h/.cpp`、`hotkey_manager_preset.cpp`、`Settings::hotkeyOverrides` 与 `InputConfig` 的整套覆盖表接口——同一件事(哪个键绑给谁)不再有两个答案。

> 本批的详细技术记录与各轮审查的逐条结论见 docs/ 下对应专项报告。

## [0.3.2] - 2026-11-25 · 配置分层收尾 + 文件操作补齐 + 发布治理

> 符号:`+` 新增 · `~` 变更 · `!` 修复 · `-` 移除;逐条记录见 `docs/CHANGELOG-0.3.2-detail.md`。

### + 新增
- **文件操作补齐**:`file.redo`/`file.undo` 对称(双栈分离、失败不弹栈、机器不穿透人工);文件属性写入整批预检 + 写后回读;`path.copy.link` 做 .lnk 虚拟文件进剪贴板(不落盘);打开去向补齐新标签/另一窗格/新窗口。
- **界面**:书签栏横向滚轮(宿主按光标位置转交焦点窗口);状态栏图标大小自绘滑块(离散档位、与 Ctrl+滚轮双向同步)。
- **书签栏**:「移到分类…」二级菜单(不列被移动项自己的子树);`cmd.help` 自省命令(运行期查命令契约)。

### ~ 变更
- **配置分层**:单文件 `settings.json` → `data/` 偏好 + `state/` 四份状态 + `logs/` 日志;AI 面板服务 C++ 与 Node 两侧同源根(`EXBAR_DATA_DIR` / `EXBAR_LOGS_DIR` / `EXBAR_RUNTIME_DIR`),模型配置优先级 = 环境变量 > models.json > aichat.json > 内置默认。
- **版本号**:`VERSION` 作唯一真相源,exe 版本资源/发布包目录/manifest/校验脚本全部派生;README 不再硬编码。
- **发布治理**:新增 MIT LICENSE / SECURITY.md / CODE_OF_CONDUCT.md / 第三方声明与 issue 模板;仓库转 public + Discussions + 分支保护;release job 拆 build(只读)与 publish( Write ),先建 draft 供人工复核,notes 从 CHANGELOG 抽取;manifest schema 2(完整 SHA、commit time、工具链指纹),同 commit 两次打包 hash 一致;`verify_release.py` 固化为门禁(本地 15/15 PASS)。

### ! 修复
- 对标 Opus 的 ContextMenu 缺口实为不存在(菜单行逐行绑命令总线,AI 调命令即等价);"在指定文件上弹菜单"刻意不做(模态会把 AI 管道卡超时)。

### - 移除与清理
- 配置分层迁移代码作为一次性过渡手段彻底删除(旧格式检测、备份、兼容读、拆分分支、死 helper、旧配置备份);文档布局口径按新分层同步。

## [0.3.1] - 2026-11-25 · 发布流程完善

> 符号:`+` 新增 · `~` 变更 · `!` 修复(含数据/崩溃级)· `-` 移除;严重程度看正文。
> 逐条开发记录见 `docs/CHANGELOG-0.3.1-detail.md`。

### + 新增
- **发布体系**:`VERSION` 作唯一版本真相源注入 exe 版本资源;打包脚本产出便携 zip + sha256 + manifest,自动扫描并拒绝真实 API key;GitHub Actions 按 tag 发布。
- **设置对话框**:三栏式(导航/设置项/说明)落地,每栏一个导航项;首选项面板接上命令总线,人机同源。
- **AI 面板**:WebView2 就绪前显示原生启动态,收起期间新结果有未读标记与状态栏 chip;工具桥忙时受控回退;活动流与回答台账共享权威回合号,支持重试分叉与旧版本切换、父链收窄上下文;结构化活动内嵌为执行台账,Web UI 补对应视图。
- **AI 接口**:失败可机器分类、能力面自述;会话列表与删除、文件工具集(hash/dupfinder/compare)、`search.find` 接命令总线。
- **导航与窗口**:导航栏搜索框分裂按钮(范围菜单/历史下拉)+ 5 条搜索域命令;面包屑/最近访问/复制内容回读;窗口管理命令体系 11 条;文件视图自动刷新(shell 变更不再手动 F5)。
- **双栏**:最小双栏(一个标签两窗格)、垂直双栏、分界可拖(左右/上下);活动窗格由焦点驱动。
- **交互补齐**:拖放/撤销承诺/序列键三类结构化缺口;批量收藏与复制、批量重命名、按类型选择;序列键全量覆盖 + 模式总览弹窗;双击标签正文关闭、右键菜单补 7 项;书签分类可解散、分类内拖动排序。
- **撤销与安全**:`file.undo` 真能撤销(独立撤销栈)、`dev.snapshot` / `dev.rollback` 可逆;AI 聊天面板真安全边界(修两个"配置了但没人读"的假开关)、生命周期加固。
- **开发期**:MCP over stdio 入口、`AGENTS.md`、`tools/agentctl.py` 进程生命周期;一键跑全量单测(复用主构建 obj);构建并行度自适应 + 跨会话 obj 缓存;测试产物搬进工程内、跑完即删。
- **静态关卡**:快捷键冲突检查、单文件 500 行棘轮、命令闭环强门与组件检查。

### ~ 变更
- **大规模按职责拆分**(行数棘轮):导航栏 / 设置对话框 / AI 通道 / 弹层 / 书签 store / shell_ops / 书签栏 / 弹层绘制各拆出新 TU;两个超长文件按职责切开。
- **命令契约结构化**:主名全部迁到点分名(137/137),`legacyName` 反查;契约补 risk / argsSchema / aiExposed / needsSelection;AI 暴露面 45 → 78;"被拦住"拆成四类 + 一类超时;五条长任务命令作业化(工作线程 + 进度 + 取消)。
- **主题切换**:双栏文件视图即时换色,单次耗时 4s → 0.4~0.8s;AI 面板跟随深浅主题;导航窗格按 Explorer 配置源自动换根。
- **多实例与 AI 通道形态调整**;命令全量覆盖反向检查器修正(过去假绿)。
- **输入纪律**:架构规则 R21 禁止自动化脚本模拟真实输入(SendInput/SetCursorPos 等),全仓改用 PostMessage 等消息层手法。
- **观测面**:新增选中与焦点回读;右键菜单勾选态改系统标准画法;状态栏图标改系统默认、宽度按位数口径;导航树组间分隔线。

### ! 修复
- **AI 管道**:写已释放栈、超时响应协议格式错、模态框开着仍派发命令、并发串线;管道链路 4 处断点全通;无参命令从 AI 调会卡死管道。
- **文件操作**:`/select,<文件>` 真选中;外部路径未归一化(`fs.*` 收正斜杠失败);重命名失败原因细分;撤销失败不再"改撤别的操作";`undoable` 不许说谎。
- **搜索**:改走原生搜索文件夹才真能跑,结果视图默认详细信息。
- **导航**:盘符根双击空白"上一级"失效(三套判定打架);"上一级"在盘符根失效;历史/最近访问下拉显示裸 `::{CLSID}`;导航树展开符像素搬移消除悬浮闪烁。
- **标签栏**:单击 `+` 没反应(DOWN/UP 命中不一致);溢出时 » 按钮点不动;拖拽改画插入竖线不再整格刷底色;双击关闭钮"关两个"。
- **静态检查与审计**:`check_ai_meta` 条目正则只命中 21/140(静默失效,比报错更危险);反向检查器过去假绿;审计改结构化 JSONL,被拒调用也留痕;命令存在但 UI 绕开总线;`dev.build` / `dev.test` 超时真杀进程。
- **性能**:`ReapplyPreviewPane` 里 ~160 行诊断代码被 120ms 定时器反复调用;作业与导航历史无界增长;绘制原语 GDI 句柄复用。
- **其它**:`tool.hash` 无时间预算大文件按死界面;`FailKindCode` 落在匿名 namespace 链接不上;`WM_COPYDATA` 魔数;命名大小写不对称;文档数字过期。

### - 移除与清理
- 移除 6 条假能力命令;`eb::FontPx` / `eb::Scale` / `eb::IconSize` 三个零调用 DPI 入口(统一走 `Theme::S()`);两个死配置 `layout` / `mouseRules`;测试不再把"没测成"报成"测不过"。

## [0.2.2] - 2026-11-21 · 命令命名与标签栏打磨

> 符号:`+` 新增 · `~` 变更 · `!` 修复 · `-` 移除;逐条记录见 `docs/CHANGELOG-0.2.2-detail.md`。

### + 新增
- 面包屑段右键菜单(在新标签/新窗口打开、复制此路径、终端、属性,作用于右键那一段);标签右键菜单补 7 项(重命名/改色/左右移动/移到首尾/关重复)。
- `tests/run_all.sh` 一键跑全部 32 个单测(复用主构建 obj,不手推依赖表);双击标签正文关闭(Chrome 惯例)。

### ~ 变更
- 命令主名全部迁到点分名(137/137),`legacyName` 反查;架构规则 R21 输入纪律(禁 SendInput/SetCursorPos 等,自动化脚本另禁 SetForegroundWindow)。
- 标签栏跨项目对标(Chromium/VS Code/Mozilla/Windows Terminal):拖拽改画插入竖线、连续关闭不点空;弹层绘制拆独立 TU。
- 文档全量对账:所有规模数字重新实测,跑不通的单测命令改为 `bash tests/run_all.sh <过滤>`。

### ! 修复
- 历史/最近访问下拉不再显示裸 `::{CLSID}`;单击 `+` 没反应、双击才开此电脑(DOWN/UP 命中不一致);标签栏溢出时 » 按钮点不动(命中判据跨裁切线)。
- 四轮审查:命名收尾校验器补硬约束;第二轮 7 个问题(`WM_COPYDATA` 魔数、C1 规则漏报中间插入等);第三轮生产路径诊断代码(`ReapplyPreviewPane` ~160 行诊断被 120ms 定时器反复调用);第四轮静态检查器本身失效(`check_ai_meta` 正则只命中 21/140)。

### - 移除与清理
- `eb::FontPx` / `eb::Scale` / `eb::IconSize` 三个零调用 DPI 入口,统一走 `Theme::S()`。

## [0.2.1] - 2026-11-20 · 仓库独立与命令契约

> 符号:`+` 新增 · `~` 变更 · `!` 修复 · `-` 移除;逐条记录见 `docs/CHANGELOG-0.2.1-detail.md`。

### + 新增
- AI 操作接口(人机同源):命令表补 risk / argsSchema / aiExposed / needsSelection,新增 AI 工具投影与命名管道服务;输入端脚手架补齐 Shell 文件视图(Win10 SysListView32 / Win11 UIA 命中);`shell_input` 存在性早退与重复 DOWN 去重。

### ~ 变更
- 仓库独立:`E:\ExBarBrowser` 成为独立 git 仓库(此前寄生在 Windhawk 主仓);导航收口为组件全局复用,路径语义只留一份。
- 存储改便携模式:配置从 `%APPDATA%\ExBar` 迁到 `<exe>\data`,整目录可拷走、不写注册表。
- 命令契约结构化 10 步:AI 暴露面 45 → 78,219 项断言 + 14 组静态检查;默认键位表改"数据 → 代码"生成,消除第二副本。
- 分隔符行高 24px → 2px(`PopupList` 改自绘变高逐行设高)。

### ! 修复
- `closedTabs` 只写不读(重启后 Ctrl+Shift+T 永远空);盘符根双击空白"上一级"失效;双击文件列表空白无返回上一级(新增 `shell_input` 把命中目标喂给 InputRouter)。
- AI 令牌只在运行时有效:停服即删 `ai-token.txt` / `ai-pipe.txt`。

### - 移除与清理
- 两个死配置 `Settings::layout` / `Settings::mouseRules`(只读写无使用点),字段与 Load/Save 对应行一并删除。

## [0.2.0] - 2026-11-19 · ExBar mod 能力迁入独立进程

> 符号:`+` 新增 · `!` 修复 · `~` 已知问题;逐条记录见 `docs/CHANGELOG-0.2.0-detail.md`。

### + 新增
- **命令管线**:127 条命令目录(90 已实现 / 36 占位),统一 `Invoke(id, arg, actor)`,`audit.log` 记 actor 来源。
- **输入**:键盘快捷键 70 条(读 mod 的 keymap.json)、序列键 38 条(前缀状态机 + 提示 + 超时 + Esc)、鼠标规则(目标区 × 按钮 × 触发 × 修饰键)。
- **各栏**:标签栏(拖拽排序/锁定/关闭历史/MRU/溢出菜单/克隆/中键关)、导航栏(自动补全/最近访问/视图排序分组/隐藏三态)、书签栏(与 mod 共用 bookmarks.html)、状态栏 9 段、命令面板、快捷键管理器、文本输入对话框。
- **配置与会话**:`%APPDATA%\ExBar\browser.json`,首次运行复制 keymap/mouse/bookmarks;命名标签组保存/恢复。

### ! 修复
- 构建脚本文件清单/库列表同步(补 `-lpropsys`);标签栏 Shift+←/→ 不再抢文件视图 Shift 选择,编辑框内组合键让给 EDIT;配置写 `.tmp` + 原子替换;`ShellView::Sink` 补虚析构;退出顺序修正(字体图标在 WM_DESTROY 释放);用户键位文件与 mod 分离不再互相覆盖;窗口几何启动夹回工作区;弹层宽度严格等于地址框(超屏左边缘对齐);状态栏取数按后台/目录大小分档节流;audit.log 轮转;`tabNewPos` 生效。

### ~ 已知问题(当时)
- 日志同步写有可测开销;多文件超 300 行;代码为平铺结构待分层;未实现搜索/工具集/预览窗格/AI 面板/批量操作。

## [0.1.0] - 2026-11-19 · P1 骨架

> 符号:`+` 新增 · `!` 修复 · `~` 已知问题;逐条记录见 `docs/CHANGELOG-0.1.0-detail.md`。

### + 新增
- **进程骨架**:Per-Monitor V2 DPI 感知逐级降级;STA COM + 进程深色模式;命名互斥量单实例 + `WM_COPYDATA` 转发路径开新标签;命令行 `/select` `/select,<文件>`。
- **窗口与标签**:主窗口四段布局(标签栏/导航栏/视图区/状态栏),视图区作为所有标签容器父窗口,切标签只 ShowWindow;标签持 ShellView + 线性历史;关最后标签退出。
- **自绘各栏**:标签栏(自适应宽度/accent 下划线/悬停关闭钮/中键关,只绘制命中不持状态);导航栏五按钮 + 面包屑(折叠层级/上级顶层列表)+ 地址框内 `⌄` 合并历史下拉 + Ctrl+L 编辑与 Tab 前缀补全 + 8 档视图菜单;自绘下拉弹层(owner-draw LISTBOX + 自带模态循环);状态栏两段。
- **Shell 与主题**:每标签一个 `IExplorerBrowser`(隔离 PropertyBag)+ 导航事件接收器;主题令牌单一来源、跟随系统深浅切换、uxtheme 未文档化导出进程深色 + DwmSetWindowAttribute 深色标题栏。
- **配套**:解析名/命名空间双口径导航模型;诊断日志五步 HRESULT;注册/卸载脚本(只写 HKCU、Takeover 前备份);截图脚本;真多 TU 构建(clang++ 20 / C++20 / 静态链接,单 exe ≈3.2 MB)。

### ! 修复
- `WM_COPYDATA` 解错一层(应先解 COPYDATASTRUCT 再校验 magic);同级下拉列成同级(`SHBindToParent` 后还需 `BindToObject` 拿目标文件夹);正斜杠路径导航失败(`E_INVALIDARG`,统一转反斜杠);首屏路径不规范化(优先取 shell 回填的 path)。

### ~ 已知问题(当时)
- 标签栏不处理溢出;盘根仍画无效 chevron;弹层 folder 行无二级;视图菜单不标当前档位;`app.cpp` 438 行待拆;日志两份实现待合并;`/select,<文件>` 不选中;无配置持久化;日志无轮转;每标签一个 IExplorerBrowser 内存线性增长。

### 安全
- 注册脚本只写 HKCU 不提权,Takeover 前导出备份、卸载只删自己写的键;不注入 explorer、不装全局钩子、不注册 shell 扩展 DLL。

## 版本号约定

`0.x` 阶段：`0.1.0` 为 P1 骨架；`0.2.x` 起按 P2 功能递增（`0.2.1` = P2 收口 + 操作契约 + AI 接口），
`0.3.x` 对应 P3，`1.0.0` 留给"可作为系统默认文件夹处理器日常使用"的里程碑
（P2 全绿 + 连续一周无崩溃）。

一个版本号对应一次**可回退的交付**，不对应一次提交。版本内允许多次提交，
但 `[Unreleased]` 只能在版本发布时整段下移，不要边做边改已发布的段落。
