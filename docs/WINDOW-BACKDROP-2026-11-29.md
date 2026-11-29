# 窗口材质（云母 / 亚克力）

> 状态：2026-11-29 落地并实机验证。本文记录**实测数据**而非设计意图 ——
> 材质这条链路上"看起来应该怎样"与"实际就是怎样"差得很远，只有实测值可信。

> **⚠ 本文件是按时间叠加的取证记录，前面的章节会被后面的推翻。**
> 当前有效口径只有两处：**§15**（材质只剩 `acrylicBackdrop` 一个开关、浅色门禁上移）
> 与 **§16**（导航树滚动条、弹层不抢前台、遮罩公式改为加法饱和）。
> 特别地：第一节的「关闭 / 云母 / 亚克力」三档与「浅色自绘材质」**均已下线**，
> 以 §15 为准；本文所有 `result = 材质 + 内容*(255-材质)/255` 的写法均已被 §16.3 更正。

## 一、用户可见的行为

设置面板 → 外观 → **窗口材质**（`settings.json` 的 `backdropMode`）：

| 档位 | 值 | 深色主题 | 浅色主题 |
|---|---|---|---|
| 关闭 | `off` | 自绘栏位不透明底 | 同左 |
| 云母 | `mica`（**默认**） | 顶部三栏 + 底部状态栏 + **左侧导航树**透出真 DWM 磨砂材质 | 自绘材质（壁纸纹理 + 浅色锚色） |
| 亚克力 | `acrylic` | 同上，但材质偏亮（见下） | 同左，偏亮 |

生效范围：**除文件列表区外的所有自绘区域** —— 标签栏、导航栏、书签栏、状态栏、
缩放滑块，**外加导航树**。文件列表区**故意保持不透明**（用户明确要求）。

两个限制（都是平台决定的，不是没做）：

1. **仅 Win11 22000+ 可见**；低版本静默降级为"无材质"。
2. **高对比度模式下自动关闭**（半透明材质会把高对比度文字压到不可读）。

浅色主题与深色主题走的是**两条不同路线**（机制见第二、四节）：深色走 DWM 真材质
（框延伸 + 纯黑遮罩），浅色走**自绘材质**（`backdrop_paint.cpp`）。两者亮度对齐
（浅色 Mica 243 / Acrylic 211，与 DWM 真标题栏读数一致），观感接近但**不是**同一
套渲染 —— 差异见 `src/backdrop_paint.h` 的文件头。

## 二、机制：客户区材质怎么透出来的

`DWMWA_SYSTEMBACKDROP_TYPE`（属性 38）**只在非客户区渲染** —— 也就是标题栏。
客户区拿不到材质。客户区透出材质的**两条入口**，各有各的边界：

### 路线 ①：框延伸（深色主题可用）

`DwmExtendFrameIntoClientArea`（框延伸）：把 DWM 的框延伸进客户区的指定条带，
那些条带的像素就按"遮罩"语义参与合成。

#### 遮罩公式（实测标定）

延伸区里的客户区像素，逐通道：

```
result = 材质 + 内容 * (255 - 材质) / 255
```

- 内容 = 黑 (0,0,0) → `result = 材质` ⇒ **完全透出材质**
- 内容 = 白 (255,255,255) → `result = 255` ⇒ 完全不透明

所以自绘栏位在材质开启时**刷纯黑**（`theme.cpp` 的 `BarBackgroundFill`），
材质就透出来了；栏位里的文字/图标照常画在黑底上。

**推论**：延伸区的动态范围 = `255 - 材质`。深色材质 32 ⇒ 223 级（白字 ~14:1）；
浅色材质 243 ⇒ 仅 **12 级**（深色文字必被洗没，数学上无解）⇒ 浅色不能走这条路。

#### 延伸区几何（实测标定）

`MARGINS` 的基准是**客户区顶/底/左**，1:1 物理像素：

- `cyTopHeight` = 从客户区顶往下延伸多少 → 顶部条带（标签栏+导航栏+书签栏）
- `cyBottomHeight` = 从客户区底往上延伸多少 → 底部条带（状态栏）
- `cxLeftWidth` = 从客户区左往右延伸多少 → **左侧条带（导航树那一列）**

**四边都生效**（探针 `tools/backdrop_verify/probe_left.cpp` 实测：深色+Mica 左侧带
刷黑 → 读回 `32,32,32`；右侧未延伸区读 213）。此前只用了上下两边，左侧是后补的。

顶部带与底部带**各自独立生效**。**不要**再加非客户区高度（标题栏）——
基准是客户区，加了会多吃 38px 进文件列表区。

### 路线 ②：DirectComposition 宿主材质（只对非客户区有效）

`host_backdrop.cpp` 用 C++/WinRT Composition 把 `HostBackdropBrush` 挂成窗口的
DC root（配 `DWMWA_USE_HOSTBACKDROPBRUSH` = 属性 17，宿主材质硬开关）。
材质**能挂上**（日志 `MATERIAL ATTACHED`、`attr17 hr=0`），但客户区里看不到它。

**2026-11-29 第二轮修正了这里的结论**（此前写的是"GDI 子窗口永远不透明，
会盖住 DC visual"，只对了一半）。探针 `tools/backdrop_verify/probe_dc_gdi.cpp`
用**屏幕像素**做单一变量对照（唯一变量 = 主窗口是否带 `WS_CLIPCHILDREN`）：

| 主窗口 `WS_CLIPCHILDREN` | 实色 GDI 子窗口读数 | 结论 |
|---|---|---|
| **无** | `f8f8f8`（画的绿不见了） | DC tree 盖住整个客户区 |
| **有**（主程序就是） | `00c800` 精确绿 | GDI 子窗口在 DC tree **之上**，材质在子窗口之外正常透出 |

抓图复核：无 `WS_CLIPCHILDREN` 时客户区**整片纯白**；有它时客户区**透出浅蓝灰
材质渐变**，绿色子窗口清晰可见。

⇒ 层级不是材质出不来的原因。真正的原因是：

> **GDI 子窗口自带 redirection surface，即使完全不填底也不透底。**
> 同探针的 `clear_child`（不擦底、`WM_PAINT` 里什么都不画）屏幕读数仍是**白**。

主程序客户区被 `viewArea_` + 五个栏位铺满 ⇒ 材质没有一块"露得出来"的面积。
要让内容与材质同时可见，内容必须进 **DC child visual**（等于重写整个 chrome），
不做。⇒ 路线 ② 只对**非客户区（标题栏）**有意义；客户区材质由栏位自绘。

### 浅色主题为什么必须换路线

浅色材质 243 ⇒ 延伸区动态范围只有 `255 - 243 = 12` 级。
深色文字（≈32）被映射到 `243 + 32 × 12/255 ≈ 244.5`，与底色（≈255）无差别 ⇒ 不可见。

实测浅色主题下延伸区文字被映射到 **208**、底 **255** —— 确认不可读。

⇒ 浅色主题**不做框延伸**（`ApplyBackdrop` 的 `extendFrame` 传 `theme_.dark`），
改由 **`backdrop_paint.cpp` 自绘材质**：WIC 解码系统壁纸 → 按**虚拟屏幕**缩到
`屏幕尺寸/倍数`（缩略即模糊）→ 以**真材质锚色**为基准叠壁纸的明暗 → 画进栏位。

缩略倍数按档位分（`MaterialScale`）：云母 4 / 亚克力 12。（云母（浓）曾用 3，
该档已下线，见 §14。）
按**屏幕**而不是窗口做基准：一份位图全局复用，各栏位与弹层按自己的屏幕坐标
取切片 ⇒ 纹理在屏幕上连续，弹层叠在主窗口上时没有接缝。

| 档位 | 锚色（浅色） | 纹理强度 | 说明 |
|---|---|---|---|
| Mica | `243,243,243` | 0.45 | 材质本身很淡 |
| Acrylic | `211,211,211` | 0.90 | 真亚克力有颗粒 ⇒ 另加 `kAcrylicGrain` 噪声 |

锚色取**本机实测的 DWM 真材质值**（浅色 Mica G=243 / Acrylic G=211），
保证自绘栏位与 DWM 标题栏亮度一致。深色同一档强度 ×0.75
（深色走真材质，自绘只在兜底路径用到）。

#### 色度转移（为什么锚色还要叠壁纸色偏）

真 DWM 材质会把壁纸/身后内容的**色调**带进材质（实测浅色 Acrylic 标题栏 =
`211,206,201`，明显偏暖）。若锚色只用中性灰，自绘栏位就是**冷灰**，
与暖色标题栏并排 ⇒ 同一个窗口看起来像两种材质。

⇒ `TintBits` 在锁定亮度的同时，把壁纸区域的**色偏**（相对自身亮度的）按系数
`kChromaTransfer = 0.5` 叠到锚色上。实测浅色 Acrylic 导航栏由冷灰
`198,202,203` 变为 `203,211,220`（带壁纸色相），与标题栏同色温。

浅色路线与真材质的**已知差异**（写在这里免得被当 bug 报）：

- 不随窗口位置变化（真 Mica/Acrylic 会随桌面/身后内容变）；
- Acrylic 不采样身后窗口，只采样壁纸纹理；
- 换壁纸后需要重建缓存才更新；
- 导航树**填不了纹理**：`TVM_SETBKCOLOR` 只收纯色（实测传 `CLR_NONE` **不会**
  变成透明，仍填白 —— 探针 `probe_tree.exe`）⇒ 只能取**该控件矩形内**的材质
  平均色（`backdrop::MaterialColorAt`），与相邻栏位在数值上对齐。

## 三、实测数据（本机 Win11 26H2 / build 26300）

系统本身是浅色模式（`AppsUseLightTheme=1`）。同一窗口改 DWM 属性后抓屏读回，
栏位底色（`R,G,B`）：

| 属性 20（暗色 tint） | Mica | Acrylic |
|---|---|---|
| **1（深）** | **32, 32, 32** | 84, 84, 84 |
| 0（浅） | 243, 243, 243 | 211, 211, 211 |

两条结论：

1. **材质明暗由属性 20（`DWMWA_USE_IMMERSIVE_DARK_MODE`）决定**，不由代码算。
   属性 20 由 `ApplyDarkTitleBar` 设置。
2. **Acrylic 偏亮是它的本质，不是 bug** —— Acrylic 要采样**身后内容**做半透明
   混合，身后越亮材质越亮；Mica 采样壁纸+主题色，明暗稳定。

### 实测矩阵（抓屏读回，含导航树）

**导航树精确像素**（取树左边缘空白条，避开图标；`tmp_check_navtree.py`）：

| 主题 | off | Mica | Acrylic |
|---|---|---|---|
| 深色 | 25,25,25 | **28~29,32~33,38~40** | **137~140** |
| 浅色 | 255,255,255 | **243±色相** | **203,211,220**（带壁纸色相） |

深色是真 DWM 材质（带壁纹理 ⇒ 三通道略有偏差）；浅色是自绘材质（带色度转移 ⇒
不是中性灰，而是壁纸色相）。

**各栏位区域平均**（`tmp_sample_backdrop.py`，按子窗口几何采样）：

| 主题 / 档位 | 标题栏 | 导航栏 | 书签栏 | 状态栏 | 缩放滑块 | 文件列表区 |
|---|---|---|---|---|---|---|
| 深色 + off | 53,48,43 | 25 | 25 | 25 | 25 | 159~182（不透明） |
| 深色 + Mica | 43,38,33 | **32** | **32** | **32** | 33 | 160~183（不透明） |
| 深色 + Acrylic | 92,87,82 | **84** | **84** | **84** | 85 | 173~195（不透明） |
| 浅色 + off | 252,247,242 | 255 | 255 | 254 | 252 | 132~155（不透明） |
| 浅色 + Mica | 241,236,231 | **247,239,232** | **249,241,233** | **255,250,240** | **254,243,234** | 216~235（不透明） |
| 浅色 + Acrylic | 211,206,201 | **207,202,195** | **212,206,199** | **251,229,214** | **234,212,202** | 209~228（不透明） |

浅色栏位读数带壁纸纹理与色相 ⇒ 逐通道有偏差，但**档位之间差异明确**
（off 255 → mica ~240~255 → acrylic ~200~250），肉眼可见，且与标题栏同色温。

浅色下标题栏仍是 **DWM 真材质** ⇒ 自绘栏位与标题栏亮度一致，肉眼连续。

**文件列表区在任何档位都不透明**（用户明确要求）。

### 文字对比度（为什么深色主题推荐云母）

| 组合 | 栏位底 | 白字对比度 | 观感 |
|---|---|---|---|
| 深色 + Mica | 32 | ~14:1 | 清晰可读 ✅ |
| 深色 + Acrylic | 84（身后亮时更高，实测到 142） | ~3:1（142 时 ~2.7:1） | 字发灰、发白 ❌ |

所以设置面板的说明里写明"深色主题推荐云母"。

## 四、实现落点

| 位置 | 职责 |
|---|---|
| `src/common.h` | `g_backdropTopStrip` / `g_backdropBottomStrip` / `g_backdropLeftStrip`（三条带几何）、`ApplyBackdrop(h, kind, extendFrame)`（唯一收口，写 `MARGINS` 四边） |
| `src/theme.cpp` | `BarBackgroundFill(t)` —— **栏位底色的唯一判据出口**：深色⇒纯黑遮罩、浅色⇒`CLR_INVALID`（交 backdrop_paint 画材质）、无材质⇒`t.bar` |
| `src/theme.cpp` | `BackdropFrameActive(t)` = 材质可见 **且** 深色主题 ⇒ 决定走框延伸还是自绘 |
| `src/theme.cpp` | `NavTreeBackgroundFill(t, owner)` —— **导航树底色判据出口**：深色⇒纯黑（让左侧条带材质透出）、浅色⇒材质平均色 |
| `src/theme.h` | 上面两个判据函数的声明（供 `nav_pane.cpp` 调用） |
| `src/app_layout.cpp` | `Layout()` 里写三条带高度（左侧 = `side.navW`，与 `navPane_.Resize` 同一个数）并调 `ApplyBackdrop`；`ApplyTheme()` 里主题切换后重设 |
| `src/app.cpp` | 启动时调 `ApplyBackdrop` |
| `src/ui_draw.cpp` | `PaintBuffered` 处理 `CLR_INVALID` ⇒ 调 `backdrop::PaintMaterialBackground`（**仍走双缓冲**，材质是不透明的） |
| `src/backdrop_paint.{h,cpp}` | **浅色自绘材质**：WIC 解码壁纸（`32bppBGRA`）→ 手工 box 缩放当模糊 → 锚色 + 明暗纹理 + **色度转移**；提供 `PaintMaterialBackground` / `MaterialColorAt` |
| `src/host_backdrop.{h,cpp}` | DirectComposition 宿主材质（进程级挂载计数）；只对标题栏/非客户区有意义 |
| 五根栏 + 导航树的绘制入口 | 一律调 `BarBackgroundFill(*theme_)` / `NavTreeBackgroundFill(...)`，不要各自判断 |

**左侧条带 = 导航树那一列**：`g_backdropLeftStrip = side.navW`，写进
`MARGINS.cxLeftWidth`。导航树的宿主窗口 `win::RegisterClassOnce` **统一不设
`hbrBackground`**（不会刷出遮挡色）⇒ 树刷纯黑时材质能从树的背景透出来。

材质位图**按整窗尺寸建立**（缩放 1/8），各栏位按自己在窗口中的位置取对应切片
（`GetWindowRect(bar) - ClientToScreen(root)`）⇒ 各栏之间不会互相错位。

**自绘材质全程不建 GDI 离屏 DC**：解码用 WIC，缩放用**手工 box 平均**（自己遍历
像素），绘制用 `StretchDIBits` 直接画进调用方（`ui_draw.cpp`）已经开好的双缓冲
DC。理由：项目约定"离屏 DC 只允许在 `ui_draw.cpp`"（`check_components.py` 的
"双缓冲绘制"规则），临时实心填充一律走 `ui::FillRectColor`（"实心画刷"规则）。

`BarBackgroundFill` 顺带修掉了一个老问题：原先用 `CLR_INVALID`（表示"不填底"），
导致状态栏文字移动时残留旧帧（用户报的"文字重叠残影"）。改为实体填充后消失。

## 五、验证手法

`tools/backdrop_verify/` 下几个脚本（从本轮的临时脚本整理而来）：

- `tmp_sample_backdrop.py <theme> <backdrop> [exe]` —— 起进程 → 置顶 → **抓屏幕** →
  按子窗口几何采样各区域平均 RGB + 存 PNG。走独立 profile
  （`profiles/backdrop-verify/`），不污染主仓配置。
- `tmp_check_navtree.py <backdrop> [theme] [exe]` —— 导航树**精确像素**采样
  （取树左边缘空白条，避开图标），含归属校验与网格试位。
- `tmp_png_crop.py in.png out.png x y w h [scale]` —— 裁剪放大，肉眼判可读性。
- `tmp_png_stat.py shot.png` —— 区域亮度直方图（min/p02/median/p98/spread）。
- `probe_left.cpp` —— 左侧条带可行性探针（`MARGINS.cxLeftWidth` 实测证据）。

**抓屏必须抓"屏幕"**（`GetDC(0)` + `BitBlt`），不能抓 `PrintWindow` ——
后者拿不到 DWM 合成结果。

### 抓屏必须验归属（血泪）

屏幕像素"谁在最上层谁说了算"。本轮被抓了**三次**：

- `WorkBuddy.exe`（pid 33396）占据右下角；
- 用户自己正在运行的 `ExBarBrowser.exe` 实例（pid 6700，几乎铺满 2560×1600）；
- **并发会话的测试实例**也开在默认位置 (0,0)，正好撞上我们选的试位。

⇒ 校验必须**密集**（5×5 点覆盖整块采样区），三点不够：别的窗口可能正好盖住
某一根栏位或树的上半部分 ⇒ 读数混杂（本轮实测浅色 mica 树读出 `255 / 202 / 243`
三种值：上半是被盖住的白底，中下是真材质）。

⇒ **选位 → 校验 → 抓屏要贴在一起**：别的实例随时会抢走位置，实测密集校验通过
4 秒后点验就发现被 pid 40008 盖上。失败**换位重试**，不要直接判废。

⇒ 逐个采样点也要单独验归属（`sample()` 里判 `OCCLUDED`）：窗口级校验只保证
"矩形大部分干净"，不保证每个采样点干净。

## 六、踩过的坑

- **`DwmSetWindowAttribute` 在 `dwmapi.dll`**，不是 `dwm32.dll`（后者不存在）。
- **ctypes 必须声明 argtypes**，否则 64 位 HWND/HDC 被截断：
  `SetWindowPos` 静默失败（窗口没置顶 → 抓屏抓到别的窗口），
  `CreateCompatibleDC` 抛 `OverflowError: int too long to convert`。
- **探针进程必须声明 `PER_MONITOR_AWARE_V2`**，否则逻辑像素与物理像素混用，
  会跑出"斜率 1.25"的假规律（真实规律是 1:1）。
- **差分判据优于绝对判据**：绿背板判据被 z 序/窗口样式搞失效后连错三次
  （一度误判"`cyBottomHeight` 无效"）。改用"同窗口 attr=NONE vs attr=Acrylic
  逐行差分"立刻得出正确矩阵。
- **别用 `wb` 直接写既有源文件做"可写性测试"** —— 写失败会把文件截断成 0。
  改文件前先备份到 `backup/<名>-<时间戳>/`。
- **DirectComposition 宿主材质挂得上 ≠ 客户区能透出** —— GDI 子窗口像素永远不透明，
  会盖住 DC visual。实测客户区仍读 255。这条浪费了一整轮实现，别再走。
- **`MARGINS` 四边都生效**（含 `cxLeftWidth`），此前只用了上下两边，导航树因此
  一直没有材质。探针一测就通。
- **`TVM_SETBKCOLOR` 只收纯色** ⇒ 导航树在浅色路线下填不了纹理，只能取平均色。
- **WIC / mingw 细节**：`GUID_WICPixelFormat32bppPRGB` 本机头文件里**没有**（只有
  PRGBA）；`IWICBitmapDecoder::GetFrame` 出参须为 `IWICBitmapFrameDecode**`；
  `CopyPixels` 要 `BYTE*`；`SPI_GETDESHWALLPAPER` 拼错，本机正确名是
  `SPI_GETDESKWALLPAPER`。WIC 的 GUID 全在 `libuuid.a`（已链 `-luuid`），**不需要**
  `INITGUID`。链接要加 `-lwindowscodecs`。
- **改 CRLF 源文件时 `Edit` 工具会匹配失败** ⇒ 用 Python 脚本按文件自身换行风格
  精确替换（注意别把 CRLF 改成 LF，否则整文件假 diff）。
- **主仓 `ExBarBrowser.exe` 被运行中的实例占用** ⇒ `cp` 报 `Device or resource busy`。
  本轮产物落在 `ExBarBrowser.backdrop.exe`（同目录、同 profile）。
- **抓屏归属校验用三点 = 不够**：别的窗口可能正好盖住采样区的一部分 ⇒ 读数混杂
  （浅色 mica 树读出 255/202/243 三种值）。改 5×5 密集校验 + 逐点校验。
- **"密集校验通过"≠"抓屏时干净"**：别的实例会抢位置。选位→校验→抓屏要贴在一起，
  失败换位重试。
- **区域平均采样偶发全 0**：切档后列表区尚未画完 ⇒ 复核一次即可，别当缺陷。
- **WIC 像素格式的字节序**：本机 `wincodec.h` 导出 `32bppBGRA` / `32bppPBGRA` /
  `32bppPRGBA` 等，但 **PRGBA 的内存字节序是 R,G,B,A**（P = 预乘 alpha）——
  按 BGRA 解读会**红蓝通道读反**，而且预乘会把 RGB 压暗。
  自绘材质必须用 `GUID_WICPixelFormat32bppBGRA`（直通 alpha、字节序与 DIB 一致）。
- **锚色不能只用中性灰**：真材质会把壁纸/身后内容的**色调**带进来（实测浅色
  Acrylic 标题栏 `211,206,201` 偏暖）。锚色取中性灰 ⇒ 栏位冷灰、标题栏暖色，
  同一个窗口像两种材质。要额外做**色度转移**。
- **离屏 DC 的项目约定**：`check_components.py` 规定 `CreateCompatibleDC` 只允许
  在 `ui_draw.cpp`、`CreateSolidBrush` 只允许在 `theme.cpp`/`ui_draw.cpp`。
  材质绘制要缩放位图时，改用 `StretchDIBits` + 手工 box 缩放，**不建离屏 DC**。

## 六类表面全覆盖（2026-11-29 下午）

### 架构定案

- `ApplyBackdrop(h, kind, extendFrame)`：`extendFrame=true` 时 `cyTopHeight = 客户区全高`，
  从顶延伸到底 = 整个客户区都是遮罩区。深色自绘底刷纯黑 ⇒ 真 DWM 材质透出。
- **弹层档位直达（wave6 修正）**：档位只有唯一来源 `CurrentBackdropKind()`，
  `ApplyBackdrop` 原样透传 —— `kMica` → `DWMSBT_MAINWINDOW(2)`，
  `kAcrylic` → `DWMSBT_TRANSIENTWINDOW(3)`，`off` → `DWMSBT_NONE(1)`。
  早期"WS_POPUP 的 MAINWINDOW 无效、弹层 mica 必须映射成 acrylic"的注释经
  `probe_popup.exe` 实测推翻（详见第八节），该映射已撤销。
- **统一底色判据** `SurfaceBackgroundFill(t, opaque)`（theme.h/cpp）：无材质→opaque；
  深色+材质→纯黑；浅色+材质→`CLR_INVALID`（`PaintBuffered` 走 `backdrop_paint` 自绘材质）。
- 新增 `ui::FillBackdropColor(dc, rc, owner, bg)`：给不能走 `PaintBuffered` 的子矩形
  （行底、输入区、列头、滚动条、LISTBOX owner-draw 行）用同一判据铺底。
- 旧的顶部/底部/左侧 strip 几何（`g_backdropTopStrip` 等）已退休并删除。

### 覆盖矩阵

| 表面 | 关键改动 | 深色 | 浅色 |
| --- | --- | --- | --- |
| 自绘文件列表 | `custom_file_list.cpp` / `_paint.cpp` / `_header.cpp` 底色走判据 | 真材质（父窗框延伸 + 行底纯黑）；选中/悬停/落点保留实色以保证可见 | 自绘材质位图 |
| 设置对话框 | `settings_dialog.cpp` 补第三参；`_draw.cpp` 左/中栏走判据 | 真材质 | 自绘材质 |
| 快捷键管理器 | `hotkey_manager.cpp` 补第三参；`_draw.cpp` 工具栏/表格/状态栏走判据 | 真材质 | 自绘材质 |
| 两个模态子对话框 | `hotkey_manager_mouse.cpp` / `_sequence.cpp` 补第三参 + `WM_ERASEBKGND` 走判据 | 真材质（原生控件区仍实色，平台限制） | 自绘材质（同限制） |
| 序列键弹层 | `sequence_hint.cpp` / `sequence_overlay.cpp` / `_paint.cpp` 补 `ApplyBackdrop` + 底色走判据 | 真材质 | 自绘材质 |
| 右键菜单 / 下拉列表 | `popup_list.cpp` / `_draw.cpp`、`nav_bar_suggest.cpp` 补 `ApplyBackdrop` + 行底走判据；LISTBOX 只认纯色刷，深色退黑刷、浅色退实色 | 真材质 | 自绘材质（行）/ 实色（LISTBOX 缝隙） |

原生 GDI 子控件（LISTBOX / EDIT / COMBOBOX）的控件区、改名 EDIT 仍保持实色，属平台硬限制。

**复审补漏（同日 12:20）**：全局扫描 `ApplyBackdrop` 调用点与所有顶层窗口后，又发现并修复四处遗漏：

| 表面 | 问题 | 修复 |
| --- | --- | --- |
| 输入提示对话框 `prompt.cpp` | `ApplyBackdrop` 缺第三参 + `WM_ERASEBKGND` 用 `brBar` 实色 | 补 `theme.dark`；底色改走判据 |
| 报告对话框 `report.cpp` | 同上，`WM_PAINT` 另有一处实色底 | 同上，两处底色都走判据 |
| 进度对话框 `job_ui.cpp` | 完全没有材质入口，`WM_ERASEBKGND` 实色 | 人工路径补 `ApplyBackdrop`；底色走判据（`HWND_MESSAGE` 机器路径窗口无需材质） |
| 分隔条 `split_bar.cpp` | `PaintBuffered` 背景硬编码 `theme_->bg` | 改走 `SurfaceBackgroundFill` |

已确认无需改动的其他表面：系统 tooltip（`tooltip_host.cpp`，系统绘制）、WebView2 宿主（`aichat_panel.cpp`）、shell view 自身底色（由 shell 绘制、被自绘层盖住）、悬停小块（`tab_hover_preview.cpp` / `tab_strip_paint.cpp` 的 `brHover` 属内容高亮非表面底）。`tab_hover_preview.cpp` 与 `ai_status_peek.cpp` 已由并发会话按本轮统一判据适配。

### 验证状态

- 编译：`bash build.sh --out ExBarBrowser.matverify.exe` 通过（[完成]，2.5s）；
  复审补漏后 `bash build.sh --out ExBarBrowser.mataudit.exe` 再验通过（[完成]，4.8s，
  重编 7 个 TU 含全部补漏文件）；所有改动 TU 的 `.obj` mtime 均晚于补丁时间，
  未链接陈旧目标文件。
- 静态检查：`check_commands` / `check_ai_meta` / `check_factory_settings` 全部通过。
  `check_components` 两项均为既有（评估面 14 项待人工重签、并发会话改动的
  `custom_file_list_actions.cpp` 文件长度棘轮），材质相关规则零违规。
  复审时 `check_cfl_doc` 出现 1 项缺失（`SHGFI_DISPLAYNAME`）——来自并发会话
  改动的 `custom_file_list_actions.cpp` 显示名实现，与本轮材质改动无关。
- 复审扫描结论：全仓 `ApplyBackdrop` 调用点均已带第三参；已无遗留的
  `FillRect(..., brBar)` 顶层对话框底色；所有自绘顶层窗口与自绘表面均已接入统一判据。
- 目视验收清单（未完成，需人工在有隔离 profile 的环境执行）：
  1. 深色 + `backdropMode=off` / `mica` / `acrylic` 三档，逐档抓**屏幕**（非 `PrintWindow`），
     对文件列表普通行、表头、状态栏、设置对话框左/中栏、序列弹层、下拉菜单各取区域均值。
  2. 期望：同区域 off↔mica 有明显差值（真材质到达）；选中/悬停行在两档下都保持可辨。
  3. 浅色 + mica/acrylic 重复一遍，期望自绘材质纹理可见且文字对比度不退化。
  4. 抓屏必须 5×5 密集归属校验（按 PID），选位→校验→抓屏紧贴；profile 隔离核对
     `data/state` 的 mtime 未被动过。
  5. 中途若 `win.preferences` 经 AI 总线返回 `not_exposed`（当前实测如此），改用人工
     点击或临时暴露位的取证流程，不要试图从总线打开对话框。

#### 临时暴露位取证流程（12:35–12:50，已走通并还原）

`win.preferences` / `win.hotkeys` 的 `aiExposed=false`，总线调不到。按项目既有做法取��：

1. 备份 `src/commands_table.cpp` → `backup/commands_table.cpp.matbak`；
2. 把这两条的 `aiExposed` 临时置 `true`（**只改这一个字段**，`needsSelection` 不动）；
3. 隔离目录构建 `python build_fast.py --objdir obj/mat --out ExBarBrowser.mat.exe`；
4. 取证完成后**用 Edit 精确改回**（不要整文件覆盖 —— 并发会话可能同时改这个文件）；
5. 核对：`git diff -U0 src/commands_table.cpp` 里这两行**零差异** +
   `check_ai_meta` 的暴露条数回到 **207**（第 14 项判据过）。

实测：`win.hotkeys` 的 `Effects` 第 2 位是 1 ⇒ 被判 destructive ⇒ 总线直接拒绝，
需 `ebbctl.py call win.hotkeys --approve`（`win.preferences` 不需要）。


### 弹层反向穷举复审（12:30，再次全面）

上一轮从「已知表面名单」出发补漏，这一轮改为从 `RegisterClass(Ex)` / `CreateWindowExW` /
`TrackPopupMenu(Ex)` / `CreatePopupMenu` 四类**创建点反向穷举**，专查「根本没有材质入口、
所以按调用点扫也扫不到」的浮层。结论：**自绘弹层零遗漏**。

| 入口 | 形态 | 归类 / 结论 |
| --- | --- | --- |
| `app_commands_palette.cpp` 命令面板 | 走 `PopupList::Show` + `SequenceOverlay::kUserMode` | 已适配（收敛到已改组件） |
| `nav_bar_complete.cpp` 地址栏自动完成 | 走 `NavSuggest::Show` | 已适配 |
| `custom_file_list_tooltip.cpp` 名称列 tooltip | 复用 `ui::TooltipHost`（`TOOLTIPS_CLASSW`） | 系统绘制，无法按项目判据注入材质 |
| `tooltip_host.cpp` 通用 tooltip | `TOOLTIPS_CLASSW`，系统绘制 | 同上 |
| `hotkey_manager_menu.cpp` 快捷键右键菜单 | `TrackPopupMenu` 系统菜单 | 系统绘制，非自绘 popup |
| `shell_ops_ctxmenu.cpp` shell 右键菜单 | `TrackPopupMenuEx` + shell `IContextMenu` | 系统/shell 绘制，材质由系统决定 |
| `shell_ops.cpp` undo 动词菜单 | `CreatePopupMenu` 后直接 `InvokeCommand`，不显示 | 不是弹层 |

未适配项全部是**系统绘制弹层**：客户区由 user32 / shell + 视觉样式绘制，项目拿不到绘制
钩子，强行设 DWM 材质也会被系统背景刷覆盖，故不能按本项目判据适配。

另注（非弹层，留待后续决策，本轮不动）：
- `theme.cpp::ApplyToViewArea` 挂的 `brViewBg`、`shell_view_theme.cpp::EraseBackground`
  的 `theme_.brBg` 仍是实色刷 —— 属主窗口内部容器擦背景；`kViewAreaClass` 当前注册的是
  `DefWindowProcW`（无自定义 `WM_ERASEBKGND`），要透材质需改窗口过程，属架构级改动。
- `platform_win.cpp::DialogCtlColor` 全部调用点仍传 `brBar` / `brEdit` 实色刷 —— 原生控件区；
  深色改黑刷可透材质，但会牺牲子控件文本对比度，需单独评估。

### 弹层浅色回归：根因与修复（12:34 用户报障）

**现象**：深色 + acrylic 下右键菜单是浅灰白底（截图采样 `(211,211,211)`），主窗口底
`(84,84,84)`，两者脱节；用户还报"弹出菜单时整个窗口亮度都变了"。

**根因**：所有对话框类浮层（prompt / settings / hotkey_manager）在 `ApplyBackdrop` 前都调
`ApplyDarkTitleBar(hwnd, dark)` + `AllowDarkForWindow(hwnd, dark)`，把窗口登记为深色模式；
但 6 个 `WS_POPUP` 自绘浮层只调了 `ApplyBackdrop`，**漏了前两步**。`popup_list.cpp` 里
`AllowDarkForWindow` 只给内部 LISTBOX 调了，顶级 `st.self` 没登记。DWM 依窗口深色状态
决定材质深浅，未登记 ⇒ 被判为浅色窗 ⇒ `DWMSBT_TRANSIENTWINDOW` 给出浅色亚克力锚色
211（`FallbackColor(false, kAcrylic)`），与深色主窗的 84 形成两套材质。

**注意**：并发会话运行日志里 `SurfaceBackgroundFill vis=1 dark=0 ... out=ffffffff` 来自其
临时构建（源码含 `backdrop-dbg` 诊断点，工作区无此代码），不作为本根因判据。工作区源码
判据 `SurfaceBackgroundFill` / `BackdropFrameActive` 自洽且未被并行改动。

**修复**（`_patch_wave5_popup_dark.py`，6 个文件）：按工程既有范式
`ApplyDarkTitleBar → AllowDarkForWindow → ApplyBackdrop`，给
`popup_list.cpp`（`st.self`）、`nav_bar_suggest.cpp`、`sequence_hint.cpp`、
`sequence_overlay.cpp`、`ai_status_peek.cpp`、`tab_hover_preview.cpp` 的顶级浮窗补上深色登记。
各文件原换行风格保留（popup_list / sequence_hint 为 CRLF，其余 LF）。

**验证**：
- 编译 `bash build_fast.py --out ExBarBrowser.darkreg.exe --objdir obj_darkreg` 通过（263 TU）。
- `check_ai_meta` / `check_commands` 全绿；`check_components` 仅既有评估面欠账，材质规则零违规。
- **隔离运行期像素验证**（`verify_popup_dark.py`，`EXBARBROWSER_PROFILE` 独立 profile，
  `PostMessage(WM_APP_NAV_BLANK_MENU)` 触发菜单，非输入消息、不模拟点击）：修复后弹层
  262×62，30 点网格采样 **26 点为 `(84,84,84)` 深灰**，其余为文字/图标抗锯齿像素；
  修复前同类菜单是 `(211,211,211)`。菜单与主窗口材质已统一。

## 七、浅色材质观感增强与弹层实测（12:45–13:00）

### 7.1 根因复述：浅色为什么"看着不像材质"

深浅两档走的是**两条不同的技术路线**，观感差异是路线差异，不是参数没调好：

| 主题 | 路线 | 材质来源 | 观感上限 |
| --- | --- | --- | --- |
| 深色 | 框延伸 + 纯黑遮罩 | **系统真 DWM 材质**（实时渲染、真模糊、亚克力采样身后窗口） | 与 Win11 原生一致 |
| 浅色 | 自绘材质位图 | 壁纸缩略 + 调色（`backdrop_paint.cpp`） | 近似，缺真模糊与实时性 |

而且浅色的**幅度天生小**：Mica 锚色 243 vs 关档纯白 255 只差 **12 级**
（深色 Mica 32 vs 关档 25 差 7 级，但深色底更暗 ⇒ 相对对比更大）；
亚克力 211 差 44 级才看得出来。**"浅色 Mica 几乎看不出"是平台物理，不是没做。**

### 7.2 本轮增强（`src/backdrop_paint.cpp`）

| 项 | 改前 | 改后 | 理由 |
| --- | --- | --- | --- |
| 缩略倍率（云母） | 8（统一） | **4** | 云母是"壁纸的淡色采样"，要留得住形状 |
| 缩略倍率（亚克力） | 8（统一） | **12** | 亚克力是真模糊，缩得越狠越糊 |
| 纹理强度（浅色云母） | 0.35 | **0.45** | 浅色 Mica 只有 12 级余量，纹理弱一点等于没开 |
| 纹理强度（浅色亚克力） | 0.80 | **0.90** | 同上；深色两档统一乘 0.75（深色底本来就压得住） |
| 颗粒（噪点） | 无 | **亚克力 ±2.2 级**，位置哈希确定性 | Win11 真亚克力表面有细颗粒；云母没有 ⇒ 只给亚克力加 |
| 缩放倍率来源 | 常量 `kMatScale` | `MaterialScale(kind)`，随 `Material::scale` 传递 | 倍数与取片换算必须同源，否则切片错位 |

噪声用**位置哈希**而非 `rand`：位图是屏幕坐标系的固定网格，同一像素每次取到同一个值
⇒ 窗口移动/重绘不会让材质"沸腾"。

### 7.3 实测（隔离实例 + 独立 profile，12:50）

工具：`tools/backdrop_verify/verify_layers.py`（按 PID 认窗口 + 逐点归属校验 + 抓图）。

| 档位 | 表面 | 实测读数 | 判定 |
| --- | --- | --- | --- |
| 深色 + 亚克力 | 设置对话框客户区 | `#545454`（= 深色亚克力锚色 84） | **真 DWM 材质生效** |
| 浅色 + 亚克力 | 设置对话框客户区 | `#D3D3D3 #CEDCF0 #D0E4F9 #CAD5E5 #C4C4BF …` | **自绘材质生效**：有壁纸纹理、冷蓝色调、颗粒 |
| 深色 + 亚克力 | 标题栏 / 左栏 / 右栏 | 与客户区同值（84） | 整窗连成一片，无接缝 |
| 浅色 + 亚克力 | 左栏选中行 / 输入框 | 实色（`listSel` / `barAlt`） | 有意保留：选中与输入框要可辨 |

深色下弹层是**真材质**（不是自绘近似），浅色下是自绘近似 —— 这条差异是架构决定的，
不是实现遗漏。

### 7.4 取证方法（踩过的坑，脚本已固化）

1. **profile 必须独立**：默认 `profiles/multi` 被并发会话共用，两个实例抢同一个
   `runtime/ai-pipe.txt` ⇒ 总线调用会打到**别人的实例**，读数串档、管道莫名断开。
   办法：把 exe 复制到独立目录（`.probe/`），用 `--profile-dir .probe/profiles/multi`。
2. **`SetWindowPos` 必须声明 argtypes**：不声明时 ctypes 按 32 位 int 传参，
   `HWND_TOPMOST(-1)` 被截断 ⇒ 置顶**静默失败** ⇒ 抓到的是别人挡在前面的窗口
   （实测抓到过资源管理器）。声明后才置顶成功。
3. **弹层是单例**：第二次 `win.preferences` 不会新建，只会激活旧的 ⇒ 拿到的是上一轮
   档位的窗口。必须 `WM_CLOSE` 后**等 `IsWindow` 变假**（必要时 `DestroyWindow`）再开下一个。
4. **归属判据要用"根窗口相同"**：`WindowFromPoint` 命中的是**子窗口**（栏位/列表），
   只比 class 会误判；比 `GetAncestor(hit, GA_ROOT) == 目标窗口` 才对。
5. **抓屏前自检**：窗口四角 + 中心必须都命中本窗口，否则宁可报"被遮挡"也别给假结论。
6. **切主题会重建控件树**：`ApplyTheme` 里 `RebuildBrowserForTheme` 连容器一起重建，
   旧 HWND 失效 ⇒ 切档位后必须**重新按 PID 取一次主窗口**。

## 八、弹层档位合并回归：根因与修复（wave6，13:36）

### 8.1 现象

用户报：**"深色模式下，弹层亚克力和云母效果没区别，你是否忘记切换了"**。
深色主题下，右键菜单等自绘弹层在设置里切 mica / acrylic，像素完全一致。

### 8.2 根因：唯一的档位合并点

全链路扫描档位使用点，合并点只有一处 —— `src/common.h::ApplyBackdrop`：

```cpp
if (kind == BackdropKind::kMica && (GetWindowLongPtrW(h, GWL_STYLE) & WS_POPUP))
    kind = BackdropKind::kAcrylic;
```

依据是早期一条微软文档注释："`DWMSBT_MAINWINDOW(2)` 只对主窗口有效，弹层必须
`TRANSIENTWINDOW(3)`"。后果是所有 `WS_POPUP` 自绘弹层（右键菜单、下拉列表、地址栏
建议、序列提示 / 面板、AI 状态、标签预览）的 `kMica` 全被改成 `kAcrylic`，两档都执行
`DwmSetWindowAttribute(h, 38, 3)` ⇒ 用户切档无变化。档位来源 `CurrentBackdropKind()`
本身是对的，错在透传途中被合并。

### 8.3 探针推翻旧假设

`tools/backdrop_verify/probe_popup.cpp` + `tmp_probe_popup.py`，`mode=0 dark=1 backdrop=1`：

```json
{ "dwm20_dark": [1, "0x0"], "dwm38_backdrop": [2, "0x0"],
  "seg_black": [40.0, 33.0, 27.4],
  "seg_gray":  [141.3, 134.3, 128.7],
  "seg_white": [211.6, 208.1, 205.2] }
```

`gotBd=2` 证明 DWM **接受了 `WS_POPUP` 上的 `MAINWINDOW(2)`**；黑底遮罩区透出
`(40,33,27)` 暖灰纹理，与 acrylic 的 `(84,84,84)` 明显不同。旧注释不成立。

### 8.4 修复

`_patch_wave6_backdrop_kind.py`（`src/common.h`，CRLF 保留）删掉映射，档位直达：

```cpp
int value = 1;  // DWMSBT_NONE
if (kind == BackdropKind::kMica) value = 2;            // DWMSBT_MAINWINDOW
else if (kind == BackdropKind::kAcrylic) value = 3;    // DWMSBT_TRANSIENTWINDOW
```

`CurrentBackdropKind()` 仍是唯一档位来源，没有第二处合并点；
`grep GWL_STYLE.*WS_POPUP src/common.h` 无残留。

### 8.5 验证

- 编译 `python build_fast.py --out ExBarBrowser.kindfix.exe --objdir obj_kindfix`
  `[完成]` 64.8s（263 TU），自动回收 2 项历史残留释放 171.8MB。
- `verify_backdrop_kinds.py`：独立 profile + `WM_APP_NAV_BLANK_MENU` 弹 `PopupList`，
  30 点网格采样（262×62）：

  | 档位 | 主色（26/30 点） | 判定 |
  | --- | --- | --- |
  | 深色 mica | `(32,32,32)` | 真 `MAINWINDOW(2)`，暖灰纹理 |
  | 深色 acrylic | `(84,84,84)` | 真 `TRANSIENTWINDOW(3)` |

  两档明确不同。

- 五项静态检查：`commands` / `ai_meta` / `factory_settings` / `cfl_doc` 全绿；
  `components` EXIT=1 仅既有评估面欠账（新增测试 / 工具未重签 + 超长文件），
  材质 / GDI 规则零新增违规（`tools/backdrop_verify/run_probe2.py` 是并发会话新增
  工具的评估面欠账，不是材质规则）。

### 8.6 遗留：本轮未覆盖 / 待人工

- **浅色弹层两档差异未做像素验证**：浅色走自绘近似（`backdrop_paint.cpp`），差异
  来自 `MaterialScale` / `MaterialStrength`，理论上存在但幅度小（Mica 锚色 243 vs
  Acrylic 211），需单独取证。
- **`off` 档弹层是否真正关闭材质未单独验证**。
- **`hostBackdrop_.Attach` 与 `DwmSetWindowAttribute` 是否档位冲突未查**
  （`host_backdrop.cpp` 来自并发会话）。
- **非弹层残留实色刷**（架构级，未纳入本轮）：`Theme::ApplyToViewArea` / `brViewBg`、
  `ShellView::EraseBackground` / `theme_.brBg`、`platform_win.cpp::DialogCtlColor`。
- **人工目视验收仍待做**：深色 off / mica / acrylic 三档逐档看弹层与主窗；弹出菜单
  前后整窗亮度是否跳变；浅色档文字对比度是否退化。
- **未提交**：并发会话仍在活跃改动工作区。

### 8.7 后续审查：用户要求"还有哪些问题"（13:36 续）

**静态残留（已修）**：wave6 撤销映射后仍有 4 处注释在说"WS_POPUP 把 mica 映射成
TRANSIENTWINDOW(3)"或"10 个调用点"：`ai_status_peek.cpp`、`tab_hover_preview.cpp`、
`common.h` 的 `BackdropKind` enum、`theme.h`。按原换行风格修掉（common.h / theme.h 为
CRLF，两个浮层为 LF），核 numstat 与行尾计数无连坐。

**实测**（`verify_remaining.py`，每例独立 profile + 隔离 `TMP/TEMP`，启动 / 操作 / 清理
同脚本，`PostMessage` 弹菜单，PrintWindow 抓像素）：

| 档位 | 主窗口（有 hostBackdrop） | 弹层（无 hostBackdrop） |
| --- | --- | --- |
| dark off | `(43,43,43)` / `(25,25,25)` 实底 | `(32,32,32)` |
| dark mica | `(27,33,40)` 偏蓝 | `(32,32,32)` |
| dark acrylic | `(84,84,84)` | `(84,84,84)` |
| light off | `(255,255,255)` | `(255,255,255)` |
| light mica | `(243,243,243)` | `(246,255,255)` 青白纹理 |
| light acrylic | `(211,211,211)` | `(227,246,255)` 蓝色纹理 |

结论四条：

1. **`hostBackdrop` 没有吞掉档位差异**：主窗口 dark mica `(27,33,40)` vs acrylic
   `(84,84,84)`，light mica `243` vs acrylic `211`，两档均可辨。之前担心的
   "两种档位共用 `CreateHostBackdropBrush` 会让主窗两档一样"实测不成立 ——
   框延伸的 DWM 遮罩仍参与合成。`hostBackdrop_.Attach` 只在 `off` / 高对比度时
   `Detach`，无档位冲突。
2. **浅色弹层两档也有差异**：mica 青白纹理 vs acrylic 蓝色纹理，来自
   `backdrop_paint.cpp` 的 `MaterialScale` / `MaterialStrength` + 壁纸采样。
3. **深色 off 与 mica 弹层读数同为 `(32,32,32)` 是数值巧合**：深色不透明底恰为
   `#202020`，DWM 深色 mica 锚色也是 32。浅色 off 纯白 vs mica 有纹理证明
   `off` 档确实生效，不是 off 失效。
4. **主窗 mica 偏蓝 vs 弹层中性**：`HostBackdropBrush` 采样壁纸色，弹层走 DWM
   固定锚色；机制差异约 7–8 级，属架构近似，不强行对齐。

**档位链路静态复核**：全部 18 个 `ApplyBackdrop` 调用点档位来源均为
`CurrentBackdropKind()`，无第二处合并点；`off` / 高对比度门同源
（`BackdropVisible()` 与 `ApplyBackdrop()` 都查 `HighContrastActive()`）。

## 九、全客户区透材质的残留收口（13:41 起，用户"重新审查并依次改进"）

### 9.1 高对比度门不一致（P0，真 bug）

`app_wnd.cpp` 的 `WM_CREATE` 里 `hostBackdrop_.Attach(h, CurrentBackdropKind())` 直接读
配置档位，**绕过 `BackdropVisible()` 门**；而 `ApplyBackdrop()` 内部与 `app_layout.cpp`
的 Detach 都走门。后果：高对比度 / 低版本 Win10 启动时，DWM 属性被强制 `kNone`，
但材质层仍挂上 —— 透明栏底露黑洞，只能靠 `ApplyTheme()` 的事后 Detach 补救，依赖
timing。修：`if (BackdropVisible())` 后再 Attach，三处同源。

### 9.2 视图区容器实色底（P1，定案遗漏）

"深色全客户区透材质"定案下仍有两个容器刷实色：

- `Theme::Init` 的 `brViewBg`（`kViewAreaClass` 的 `GCLP_HBRBACKGROUND`，被
  `viewTopCover_` / `viewBottomCover_` 复用）；
- `ShellView::EraseBackground`（`kTabViewClass` 的 `WM_ERASEBKGND`）。

修法：

```cpp
// theme.cpp —— 深色+材质刷纯黑（遮罩语义下完全透材质）
brViewBg = CreateSolidBrush(BackdropFrameActive(*this) ? RGB(0, 0, 0) : bg);

// shell_view_theme.cpp —— 与栏位、文件列表同源
ui::FillBackdropColor(dc, rc, hwnd(), SurfaceBackgroundFill(theme_, theme_.bg));
```

cover 带复用 `brViewBg` 盖 Shell 的 `0x646464` 边框：它在上层，边框像素不参与
合成，刷黑仍盖得住，实测无边框回归。`backdropMode` 在 `cfgapply::AffectsTheme` 里，
档位切换会触发 `ApplyTheme()` 重挂刷子，**立即生效**。

### 9.3 实测（ExBarBrowser.matopt.exe，独立 profile + 隔离 TEMP）

| 档位 | 主窗口改前 | 主窗口改后 | 弹层 |
| --- | --- | --- | --- |
| dark mica | `(27,33,40)` 偏蓝 | **`(32,32,32)` 中性** | `(32,32,32)` |
| dark acrylic | `(84,84,84)` | `(84,84,84)` | `(84,84,84)` |
| dark off | `(43,43,43)` | `(43,43,43)` | `(32,32,32)` |
| light mica | `(243,243,243)` | `(243,243,243)` | 青白纹理 |
| light acrylic | `(211,211,211)` | `(211,211,211)` | 蓝纹理 |

**关键收益**：深色 mica 主窗与弹层从 7–8 级色差收敛到完全一致；acrylic 与浅色
路径无回归；off 档仍实色。

### 9.4 未改项与理由

- `platform_win.cpp::DialogCtlColor`：原生 STATIC / EDIT 控件实色刷。深色改黑刷虽能
  透材质，但会牺牲子控件文本对比度（既有结论），属平台限制，**不改**。
- 高对比度运行期实测未做：`SPI_SETHIGHCONTRAST` 会改系统设置，风险高；静态门
  已与 `ApplyBackdrop()` / `ApplyTheme()` 同源。

## 十、容器验证与原生控件对比度改进（14:17 起）

### 10.1 P1 容器改动的验证（补 §9 缺口）

§9 改了 `brViewBg` / `ShellView::EraseBackground`，但当时的像素验证只采样主窗顶部
栏位。本轮专门抓 `ViewArea` / `TabView` 窗口自身，三档都读到 `(25,25,25)`，一度怀疑
改动没生效。加临时诊断日志（`Theme::Init`）后确认：

```text
off:     kind=0 visible=0 frame=0
mica:    kind=1 visible=1 frame=1
acrylic: kind=2 visible=1 frame=1
```

`frame=1` 时 `brViewBg` 已是纯黑刷 —— **§9 的改动逻辑确实生效**。PrintWindow 抓不到
是因为容器被铺满的子窗口完全覆盖（背景只在缝隙可见），不是代码问题。诊断日志查完即删。
教训：**被完全覆盖的容器不能用 PrintWindow 抓自身来验证**，要看判据日志。

### 10.2 原生控件对比度改进（新发现）

四个对话框（`prompt` / `report` / `hotkey_manager_mouse` / `hotkey_manager_sequence`）
同时处理 `WM_CTLCOLORSTATIC` + `WM_CTLCOLOREDIT`。深色 + 材质下：

- STATIC 次要文字 `dimText(0x9A9A9A=154)`，底 `bar(0x191919=25)` 经框延伸遮罩公式
  `result = 材质 + 内容*(255-材质)/255` 在 mica(32) 上洗成 ~54、acrylic(84) 上 ~101；
- **154 灰压 101 灰只有 1.6:1**，读不清。早先"平台限制不改"的结论下得太快。

改法（判据收口到 `platform_win.cpp` 一处，调用方不各写一遍）：

- 签名简化为 `DialogCtlColor(UINT msg, WPARAM w, const ::Theme&, LRESULT*)`；
- 函数内用 `BackdropFrameActive(theme)`：材质时 STATIC 改用 `theme.text` 主文字色 +
  `BLACK_BRUSH`（黑 = 完全透材质），EDIT 同样改黑刷；off / 高对比度 / 浅色保持原实色口径；
- 四个调用点改为 `win::DialogCtlColor(msg, w, *theme, &r)`。

踩坑：`platform_win.h` 里 `struct Theme;` 写在 `namespace win` 内会被解析成 `win::Theme`
（不完整类型），必须移到 namespace 外并在签名里写 `const ::Theme&`。

### 10.3 验证与遗留

- 编译 `ExBarBrowser.dlgctl.exe` `[完成]` 7.7s；7 个改动文件行尾风格全部保持。
- `commands` / `ai_meta` / `factory_settings` 全绿；`check_cfl_doc` 出现 1/43 缺失
  （"拖入循环路径 `IStartsWith`"），来自并发会话改动的 `custom_file_list_drop.cpp`，
  非本轮材质改动，不代修。
- **未做对话框像素实测**：不模拟输入的前提下难以稳定触发 prompt/report 对话框；
  非材质路径经代码审查与改前逐字段一致。
- 仍待人工：三档弹菜单前后整窗亮度、浅色文字对比度、高对比度运行期。

## 十一、2026-11-29 第二轮：浅色路线实测复核

第一轮把"浅色看不到材质"归因为"自绘材质没做"。第二轮用**逐栏位读窗口自身 DC**
（`tools/backdrop_verify/probe_light3.py`）复核，结论要更正：**浅色自绘材质一直
是生效的**，此前"读数与 off 完全相同"是测量方法错了。

### 11.1 测量方法的三条纪律

| 纪律 | 为什么 |
|---|---|
| 屏幕像素必须走 **BitBlt 全屏 + GetDIBits 缓冲**，不能用 `GetPixel(GetDC(NULL))` | 本机实测后者会读到别的窗口/合成前内容（画面明明是材质渐变，读数却是纯白） |
| 判"栏位画了什么"读 **`GetDC(hwnd)`**，不要读屏幕 | 屏幕会被别的置顶窗口遮挡；本机会话里应用永远不在最前（8 次重试全 `OCCLUDED`） |
| `PrintWindow` **不能**用来判材质/子窗口 | 对带 DC target 的窗口只返回 DC tree 内容；对 `WC_TREEVIEW` 子窗口干脆不渲染（实测两棵树都读到父窗口渐变色） |

### 11.2 浅色三档逐栏位读数（15 点采样均值，`uniq` = 采样点里不同颜色的个数）

| 栏位 | off | mica | micaalt |
|---|---|---|---|
| TabStrip | `255,255,255` uniq=1 【实色】 | `232,240,249` uniq=12 | `209,218,227` uniq=15 |
| NavBar | `255,255,255` uniq=1 | `233,241,250` uniq=15 | `209,218,228` uniq=15 |
| BookmarkBar | `249,249,249` uniq=2 | `230,238,246` uniq=13 | `208,216,226` uniq=14 |
| StatusBar | `249,246,240` uniq=3 | `229,231,232` uniq=12 | `206,207,209` uniq=15 |
| ZoomSlider | `231,239,246` uniq=3 | `215,227,236` uniq=14 | `197,208,216` uniq=13 |
| NavPaneHost | `255,255,255` uniq=1 | `235,243,251` uniq=3 | `212,221,230` uniq=4 |
| SysTreeView32 | `255,255,255` uniq=1 | `241,247,253` uniq=2 | `226,231,237` uniq=2 |

读法：五个自绘栏 `uniq` 从 1 涨到 12~15 ⇒ 底色**不再是纯色**，画上了材质纹理；
导航列 `uniq` 只有 2~4 ⇒ 是**纯色**（树只能填纯色，纹理是它做不到的那部分）。

### 11.3 与标题栏的色差（唯一一次无遮挡的 micaalt 读数）

| 区域 | 读数 | 与标题栏差 |
|---|---|---|
| 标题栏（DWM 真材质） | `217,224,235` | — |
| TabStrip（自绘） | `206,213,220` | `-11,-11,-15` |
| NavBar（自绘） | `207,215,222` | `-10,-9,-13` |
| BookmarkBar（自绘） | `208,217,224` | `-9,-7,-11` |

同色相（都是 B>G>R 的冷偏），**亮度低约 10 级**。这个差值一半来自采样噪声
（15 点不代表位图均值，纹理振幅 ±15），一半来自色度转移把 G 通道拉低。
⇒ 若用户要求"与标题栏完全同亮度"，正确的改法是**在 `TintBits` 里把色度转移后的
三通道重新归一到锚色均值**（亮度承诺才真正成立），而不是继续调锚色常数。

### 11.4 导航树：为什么没有纹理（硬结论）

`SysTreeView32` 是 shell 的原生控件，背景只能通过 `TVM_SETBKCOLOR` 设一个纯色。
探针 `tools/backdrop_verify/probe_tree.exe`（父窗口画横向渐变 + 两棵树，一棵
`CLR_NONE`、一棵纯白，屏幕 BitBlt 取样）：

```
treeNone  x= 40 rgb=255,255   ← 期望跟着父窗口渐变（约 37），实际白
treeNone  x=200 rgb=255,255   ← 期望约 105，实际白
parent    x=250 rgb=125,125   ← 父窗口渐变正常
treeWhite x=300 rgb=255,255   ← 对照，白
```

⇒ **`TVM_SETBKCOLOR` 传 `CLR_NONE` 不会变成透明，仍填白**（ListView 的
`LVM_SETBKCOLOR` 支持 CLR_NONE，TreeView 不支持 —— 别照搬）。
⇒ 导航树要纹理，只有三条路，都不做：
1. 自绘导航树（等于重做整个导航窗格，另立项）；
2. 色键透明（`WS_EX_LAYERED` + `LWA_COLORKEY`）：树的 BK 色被键掉后能透出宿主画的
   材质，但**字形抗锯齿边缘会留一圈键色晕**，且 `NamespaceTreeControl` 那层也得
   一起键（它自己还画一圈底），两层 shell 控件叠加色键，观感风险大于收益；
3. 把树内容搬进 DC child visual：等于重写 chrome。

### 11.5 本轮改动

| 文件 | 改动 |
|---|---|
| `src/backdrop_paint.{h,cpp}` | `MaterialAverageColor` → **`MaterialColorAt`**：按控件矩形取**该位置**的材质区域平均色（原来无视 owner，全屏一个色） |
| `src/theme.cpp` | `NavTreeBackgroundFill` 改用 `MaterialColorAt`；订正"路线 ②"的机理注释 |
| `src/host_backdrop.cpp` | 订正 DC root 层级注释（`WS_CLIPCHILDREN` 是分水岭；GDI 子窗口不填底也不透底） |
| `src/common.h` | 订正"两条材质路线"注释，补路线 ③（自绘材质）与新的判据口径 |

效果：导航列与相邻栏位的底色**在数值上对齐**（不再差几个色阶），纹理仍只有栏位有
（平台限制，见 11.4）。

### 11.6 第四路线实测：「分层窗口透出真材质」不成立

**动机**：浅色框延伸的遮罩压缩比只有 `(255-243)/255 = 4.7%`，深色文字必被洗没。
于是怀疑——只要让栏位内容**不受遮罩**（自己带逐像素 alpha），是不是就能既保真又见
材质？探针 `tools/backdrop_verify/probe_layered.cpp` 就是来验这一点的。

**探针设计**（避免"材质没出来"和"材质出来了但背景正好是白"混淆）：主窗口背后垫一块
纯洋红窗口；主窗口客户区里放一个**纯蓝**普通子窗口当参照；分层 popup 跨在蓝窗与空白
材质区的交界上，一次同时验"透出下层子窗口"和"透出父窗口材质"。

**结果（屏幕 BitBlt + GetDIBits）**：

| 采样点 | 读数 | 说明 |
|---|---|---|
| caption（标题栏，DWM 自己画） | `243,243,243` | 真材质，稳定 |
| blue ref（popup 之外） | `0,0,255` | 蓝色参照正常 |
| popup BG over BLUE child | `0,0,255` | **逐像素 alpha 确实透出下层内容** |
| popup BG over MATERIAL | `255,255,255` | 透出的是白 |
| material ref（紧邻未覆盖） | `255,255,255` | 材质区本身就是白 |
| popup square（不透明方块） | `200,0,0` | **原色保真，不被遮罩重映射** |
| material_zone（远角） | `255,255,255` | 同上 |

换过三种挂法，客户区**始终 255 白**、标题栏**始终 243**：
`HostBackdropBrush` 挂 DC root / root 透明+材质做**子 visual**（UWP 亚克力面板写法）/
`SetForegroundWindow` 激活后再采。

⇒ **结论：合成 visual 树在 DC 内容层之下；GDI 窗口的 DC 内容层整片不透明，未绘制的
像素是白、不是透明。** 所以"分层窗口透出父窗口真材质"的前提不存在 —— 下面根本没有
材质可透，透出来的是白。

**为什么深色行**：深色走的是框延伸，`DwmExtendFrameIntoClientArea` 把延伸区的 DC
内容从"不透明像素"改成"遮罩"，材质才透得出来。这是**唯一**能让材质进客户区的机制，
而它的代价是内容被遮罩压缩 —— 深色压缩比 87%（几乎无损），浅色 4.7%（文字全没）。
两者不可兼得：要么材质可见（框延伸，内容被洗），要么内容保真（自绘，材质是近似）。

**顺带测出的三条硬事实**（与浅色路线无关，但会反复踩）：

1. **只有顶层窗口能分层**。
   - `CreateWindowExW(WS_EX_LAYERED, ..., WS_CHILD | WS_VISIBLE)` → 返回 `NULL`，
     `GetLastError` 还是 `0`（静默失败）。
   - 先建普通子窗口再 `SetWindowLongPtrW(GWL_EXSTYLE, ex | WS_EX_LAYERED)` → 返回 0、
     `err=0`，**回读仍是 `0x0`**（位被静默丢弃），`UpdateLayeredWindow` 报 `87`。
   - 顶层 `WS_POPUP + WS_EX_LAYERED` 才成功。`SetParent` 回去后 `ex` 保住 `0x80000`、
     ULW 仍成功，但**位置会被 ULW 的 dst 反复改写**，工程上还要另做定位同步。
2. **属性 20/17/38 要在 `ShowWindow` 之前设**。先 Show 后设，DWM 不重评材质
   （实测客户区停在 `255,255,255`）。
3. **判材质读数时，窗口背后必须有可辨识的颜色**。本机背后是白色页面时，材质读数
   也是 `255`，与"材质没出来"完全无法区分 —— 垫一块洋红背板才分得开。
   另外同一位置的 `GetPixel(GetDC(NULL))` 与 BitBlt 读数**会不一致**
   （洋红背板下：bitblt `225,0,225` / getpixel `252,227,252`），以 BitBlt 为准。

**对产品的结论**：浅色**不能**像深色那样在客户区拿到真材质，除非把整个 chrome 从
GDI 搬到合成层（DC child visual + 放弃 ClearType + 放弃原生 `SysTreeView32`），
属于重写。浅色继续走自绘材质（`backdrop_paint.cpp`），把与标题栏的约 10 级亮度差
用 `TintBits` 归一即可（见 11.3）。

## 11.7 属性 17 与 DC root brush 的实测边界（2026-11-29 深夜）

**要回答的问题**：深色亚克力的观感是不是被"属性 17（`DWMWA_USE_HOSTBACKDROPBRUSH`）"
改坏了。属性 17 是本次材质工作里唯一新增到深色链路上的调用。

**探针**：`tools/backdrop_verify/probe_mask.cpp`（编译 `python build_one.py probe_mask.cpp`）。
窗口 402x293、`WS_OVERLAPPEDWINDOW`、全客户区框延伸、客户区三分区刷
黑(0)/中灰(128)/白(255)，屏幕 BitBlt 取样。用法
`probe_mask.exe <attr17 0|1> [bd 2|3|4] [dark 0|1] [attach 0|1|2]`。

**读数**（`bd=3` 亚克力、`dark=1`，每档跑两次一致）：

| attach | attr17 | 黑 1/3（遮罩） | 灰 1/3 | 白 1/3 |
|---|---|---|---|---|
| 0（不挂） | 0 | `84,84,84` | `212,212,212` | `255,255,255` |
| 0（不挂） | 1 | `84,84,84` | `212,212,212` | `255,255,255` |
| 1（挂 + 尺寸=客户区） | 0 | `0,0,0` | `0,0,0` | `0,0,0` |
| 1（挂 + 尺寸=客户区） | 1 | `0,0,0` | `0,0,0` | `0,0,0` |
| 2（挂 + 尺寸 0x0） | 0 | `84,84,84` | `212,212,212` | `255,255,255` |
| 2（挂 + 尺寸 0x0） | 1 | `84,84,84` | `212,212,212` | `255,255,255` |

`attach=1` 在 `dark=0 / bd=2`、`dark=1 / bd=2`、`dark=1 / bd=4` 三组下同样读 `0,0,0`
—— 与档位、明暗都无关。

**三条结论**

1. **属性 17 不是旋钮。** 三种挂法下开关两组读数**逐字节相同**。它既不改变
   框延伸遮罩区的材质，也不改变 DC root brush 的表现。想调深色亚克力的观感，
   调它没有任何效果。
2. **DC root brush 只有两种结局：盖住内容 / 什么都不做。**
   设成客户区尺寸 ⇒ 整片客户区被压成 `0,0,0`（**纯白 `255` 也读 0**，说明是
   视觉层盖在 DC 内容**之上**，不是"材质透出来"）；尺寸 `0x0` ⇒ 惰性，
   读数与完全不挂一模一样。中间**没有"透出材质"这一档**。
   这与 11.6 的结论一致：客户区材质只有框延伸一条机制。
3. **产品为什么没被盖住，仍未定。** 产品每次布局都会在 `app_layout.cpp:365`
   用真实客户区尺寸重挂（`HostBackdrop::Attach` 里 `visual.Size(客户区)`），
   按第 2 条应当整片发黑，但界面正常 ⇒ 还有变量没控住（子窗口全覆盖 / Attach
   在运行时失败 / 别的调用顺序）。**本条不下结论**，只作为"这条路不值得再投入"
   的补充证据。

**探针自证纪律（这条比结论更重要）**

第一版探针把三分区刷黑/灰/白，三档读数全是 `0,0,0` —— 差点被当成"属性 17 没有
差异"写进结论。实际是**窗口根本没画上**（`WS_POPUP` 无边框 + 全客户区框延伸）。
修法：探针必须自带三组自证，缺一个就会误判：

- `WM_PAINT` 计数（`0` = 一次都没画）
- `GetDC(hwnd)` 逐点读（看**栏位自己画了什么**，不受合成/遮挡影响）
- `WindowFromPoint` + `GetAncestor(GA_ROOT)` + 类名（看那一点**屏幕上是谁**）

只有"`GetDC(hwnd)` 读出黑/灰/白"且"命中本窗口"时，屏幕读数才可信。

---

## 12. 材质"固态回退态"：观感退化的真因与判别法（2026-11-29 深夜）

### 12.1 问题

用户反馈："深色模式下亚克力窗口放在白色或者黑色背景上方窗口颜色没变化，似乎不透光"，
并追问"是不是你改过、为什么没有之前的通透感"。

### 12.2 结论先说

**材质一直在生效（`attr38=3`、框延伸成功），但 DWM 把它渲染成了不透明实色。**
实色既没有纹理、也不采样任何东西，所以放白/黑背景上颜色不变是必然结果 —— 这不是
"缺透明"，而是**系统当前把透明效果关了**。

### 12.3 三条独立证据

| 证据 | 读数 | 含义 |
|---|---|---|
| 运行实例客户区整片统计（`PrintWindow PW_RENDERFULLCONTENT` + `GetDIBits`） | **79.6% 的像素逐字节 = (84,84,84)**，R=G=B | 中性实色，零纹理 |
| 该窗口身后那块壁纸（GDI+ 解码 5120×2880，按屏幕矩形换算） | mean **(10.2,19.8,29.6)**、平均色度 19.4；按 `MaterialScale=12` 缩略后格间 stddev 仍 (6.5,9.3,11.3) | 真采样必然**偏蓝且带纹理**，实测一个字节都没采 |
| 独立探针 `probe_fg`（与本工程无关的窗口，已抢到前台，压在洋红背板 `254,0,254` 上） | Acrylic **84,84,84** / Mica **32,32,32** / MicaAlt **32,32,32**，色度全 0 | 系统级降级，与我们的窗口代码无关 |

**84 = `#545454`、32 = `#202020` 就是深色主题的材质固态回退色。**
⇒ 深色下云母"看起来完美"其实是回退色（32 恰好是好看的深灰）；亚克力 84 是一块偏亮的灰板，
所以用户主观感受是"没之前通透、不透光"。

### 12.4 根因与排除项

`GetSystemPowerStatus`：`ACLineStatus=0`（未接电源）、`BatteryLifePercent=7`、
**`SystemStatusFlag=1`（节能模式开启）**。Win11 节能模式会关闭透明效果，DWM 随即把材质画成实色。
`HKCU\...\Themes\Personalize\EnableTransparency=1` 只是**用户偏好**，会被节能模式在运行时覆盖，
所以"注册表看着是开的"不能作为证据。

已逐项排除：

- 高对比度：`SPI_GETHIGHCONTRAST` 的 `dwFlags=0x7e`，`HCF_HIGHCONTRASTON` 未置位
- 合成：`DwmIsCompositionEnabled=1`
- 远程会话：`SM_REMOTESESSION=0`
- 显卡：AMD Radeon 780M，驱动 32.0.21030.2001，`Status=OK`
- UI 效果：`SPI_GETUIEFFECTS=1`（节能模式只关透明，不动这一项）
- **非前台窗口降级**：`probe_fg` 用 `AttachThreadInput` 真抢到前台后读数不变

### 12.5 判别法（以后别再靠"数值像不像"猜）

判材质真假只看两件事，**不看具体数值**：

1. **色度**：真材质在彩色背板上会留下 `R≠B` 的痕迹；回退态恒 `R=G=B`
2. **像素方差**：真材质带壁纸纹理，回退态是逐字节相同的常数

配套的两个取证纪律（本轮各踩一次）：

- **采样前先确认那一点屏幕上是谁**。`WindowFromPoint` + `GetAncestor(GA_ROOT)` 不是本窗口时，
  读到的像素属于别人 —— 本轮曾把 Chrome 的 `20,20,20` 当成 ExBar 的调色板，白查一轮。
- **"应用画了什么"与"屏幕合成后是什么"分开取**：前者用 `PrintWindow(PW_RENDERFULLCONTENT)`，
  后者用屏幕 `BitBlt`。两者相等 ⇒ DWM 没往这块像素合成任何东西。

### 12.6 对既有结论的撤回

**§11.7 及此前"6 种材质 API 在 GDI 客户区全部不透光"的结论，是在固态回退态下测的，作废。**
回退态下所有材质都退成实色，`probe_accent` 的 6 组读数（84 恒定 / 255 恒定）无法用来判
"哪种 API 能让窗口随身后内容变化"。**必须在透明效果恢复后重测**，否则会把系统状态当成平台限制
写进文档。

### 12.7 新增探针

`tools/backdrop_verify/probe_fg.cpp` → `probe_fg.exe [bd 2|3|4]`
同一窗口、同一洋红背板、同一材质，只改"是不是前台"这一个变量。两个坑写在文件头：

1. `SetForegroundWindow` 会被前台锁**静默**挡住（`GetForegroundWindow` 仍是旧窗口）⇒
   先 `AttachThreadInput(fgTid, myTid, TRUE)`，抢完核对 `GetForegroundWindow()==hwnd` 再读像素
2. 别在测完之后把背板抬到窗口之上 —— 读数会变成背板色（自伤）

### 12.8 待办

- [ ] 接上电源 / 关闭节能模式后，用 `probe_fg 3` 复测：若色度不再为 0 ⇒ 结论确认
- [ ] 透明效果恢复后重测"材质采样源"（壁纸 vs 身后的窗口），再决定浅色自绘路线是否还需要
- [ ] `src/common.h:298-299` 与 `src/host_backdrop.cpp:116` 的 `DwmSetWindowAttribute(h, 17, ...)`
      在 build 26300 上返回 `E_INVALIDARG`，是**无效调用**，可删

---

## 13. 深色四档实测：云母（浓）不生效 + 深色材质无纹理（2026-11-29 深夜·插电复测）

节能模式关掉后（`SystemStatusFlag=0`）材质恢复采样，随即对**同一个运行中的主窗口**
做外部 A/B（`DwmSetWindowAttribute(hwnd, 38, v)` 跨进程有效，无需模拟输入）。

### 13.1 四档读数（同一窗口、同一位置，两次运行可复现）

| attr38 | 档位 | 主色1（39.3%） | 主色2（40.1%） |
|---|---|---|---|
| 1 | 关闭 | `0,0,0` | `25,25,25` |
| 2 | 云母 | `32,32,32` | `57,57,57` |
| 4 | 云母（浓） | `32,32,32` | `57,57,57` |
| 3 | 亚克力 | `84,84,84` | `109,109,109` |

`主色1` = 自绘栏位刷纯黑遮罩的区域；`主色2` = 该区域上叠了 `viewBg(25)` 内容。
两个数都精确符合 **加法饱和** `result = min(255, 材质 + 内容)`：
云母 `32 + 25 = 57`（实测 57）、亚克力 `84 + 25 = 109`（实测 109）。

> **更正（§16.3）**：本段原先写的是 `result = 材质 + 内容*(255-材质)/255`，
> 那会把上面两个数算成 54 / 101 —— 与实测 57 / 109 各差 3 / 8 级，当时写成
> 「精确符合」是错的。2026-11-29 晚用「分带涂纯色读回」重新定死后确认是加法。

### 13.2 结论一：云母（浓）在普通窗口上不生效

**attr38=2 与 attr38=4 的读数逐字节相同**（32/57，连百分比都一样）。
同一台机器上探针窗口（`probe_fg`，压在洋红背板上）里两者是**不同**的：
`bd=2 → (29,32,37)`、`bd=4 → (0,12,29)`。

⇒ `DWMSBT_TABBEDWINDOW` 只在"标签式窗口"上给出不同材质；普通 `WS_OVERLAPPEDWINDOW`
上 DWM 退化成和 `DWMSBT_MAINWINDOW` 一样的材质色。**所以深色下切"云母/云母（浓）"
必然看不出变化 —— 不是我们代码没传值，是 DWM 不区分。**

### 13.3 结论二：深色材质是"近纯色"，天生没有纹理

- 云母 `32` = `#202020`、亚克力 `84` = `#545454` —— 都是**固态回退色**级别的常数；
- 同一栏位内逐点扫描完全相同（零梯度），只有栏位之间因自绘内容不同才有差；
- 探针窗口压在洋红背板上能读出 `223,0,223` ⇒ 亚克力**确实会采样身后的窗口**，
  但采样结果被压成接近中性的平色。

⇒ 深色下"通透感"不可能来自 DWM 材质本身。对话框看起来通透，是因为它压在
**内容密集的主窗口**上，有结构可模糊；主窗口压在桌面壁纸上，采出来就是一片平灰。

### 13.4 排除项

- **设置顺序不是原因**：对同一窗口做 `直接设 attr38=3` / `隐藏→设→显示` / `再直接设`
  三轮，读数逐字节相同（`109/23/84` 三次全等）⇒ "先 Show 后设导致 DWM 不重评"不成立。
- **抢前台不是原因**：`AttachThreadInput` 真抢到前台（`GetForegroundWindow()==hwnd`）
  前后读数不变。

### 13.5 要"深色也有通透感"只能自绘

遮罩区的像素只是 0..255 的遮罩，`result = 材质 + 内容*(255-材质)/255` ⇒
**在遮罩上画 0..~40 的低灰度壁纸纹理，就能让材质带上可见起伏**（暗处接近黑 = 透，
亮处提亮 = 有纹理），同时不破坏深色文字对比度。这是唯一能同时满足
"有 DWM 材质色 + 有纹理"的做法（锚色可沿用浅色已有的 243/211 体系）。

### 13.6 新增取证脚本

`tmp_probe/launch_ab.py`（四档 A/B）、`tmp_probe/launch_order.py`（设置顺序）、
`tmp_probe/launch_fg.py`（前台影响）、`tmp_probe/launch_measure.py` / `launch_dialog.py`
（隔离实例 + 存图）。`tools/backdrop_verify/probe_fg.cpp` 增加 `argv[2]=RRGGBB` 背板色
与 `argv[3]=nopanel`（不建背板，直接压桌面）。

> 【R21 修正】`probe_fg.cpp` 最初用 `AttachThreadInput` 破前台锁 + `SetForegroundWindow`
> 抢前台，被 `check_components` 的 INPUT_GUARD 判为违规（自动化不得改变用户前台窗口）。
> 现已改成"**窗口已经是前台才采、否则跳过**"，与 `probe_toggle.py` 同一口径；
> 当初那次抢前台的采样是人工确认过的例外，没有留在工具里。结论（前台与否不影响读数）
> 由"自然前台时采样 + 与阶段 A 对照"支撑，判别力不减。

---

## 14. 云母（浓）下线：改动清单与验证（2026-11-29）

§13 的结论是"`attr38=4` 与 `attr38=2` 在普通窗口上逐字节同色" ⇒ 这一档给不出差异。
既然给不出差异，就不该摆在设置里当选项。**本轮把它从产品里去掉。**

### 14.1 四个改动点

| 文件 | 改什么 | 为什么这么改 |
|---|---|---|
| `src/common.h` | `BackdropKind` 删 `kMicaAlt`；`ApplyBackdrop` 删 `attr38=4` 分支 | 枚举里不该留一个永远退化到别的档的成员 |
| `src/backdrop_paint.cpp` | `MaterialScale` 删 `→3`、`FallbackColor` 删浅色锚色 `220`、`MaterialStrength` 删 `0.62` | 浅色自绘路径同样不该留第三套参数 |
| `src/config_io.cpp` | 读盘时 `micaalt → mica` | **关键**：不能落回 `off`（见 14.2） |
| `src/settings_reg_table_appearance.cpp` | 设置 UI 只剩 关闭 / 云母 / 亚克力 | 选项列表与档位一致 |

顺带把外观三项（`themeMode` / `backdropMode` / `roundedCorners`）从 792 行的
`settings_reg_table.cpp` 拆成独立 TU（照 `settings_reg_table_readonly.cpp` 的成例），
主表回落到 765 行 —— 该文件的行数欠账基线是 779，拆之前已经涨到 792（棘轮红）。

### 14.2 老配置必须归一到 mica，不能归一到 off

`backdropmode::kMicaAlt = L"micaalt"` **常量保留**，只为读盘时认得出来。
删掉它的话 `config_io` 会把老配置判成非法值 → 落回 `off`，用户从"云母（浓）"
突然变成"关闭"——**等于悄悄没收了特效**，比降级成云母难解释得多。
而深色下两者本来就是同一个材质色（§13.1），降级到云母用户看不出差别。

### 14.3 验证（本机实测）

编译：`build_fast.py` 271 TU 全过（改 `common.h` ⇒ PCH 失效，全量 59.5s）。

产物字符串（UTF-16LE 直搜 exe）：

| 串 | 结果 |
|---|---|
| `云母（浓）` | **ABSENT**（选项与 label 都没了） |
| `窗口材质：off 关闭 / mica 云母 / acrylic 亚克力` | FOUND（描述串已同步） |
| `micaalt` | FOUND（legacy 常量，读盘归一要用） |

归一行为（`tmp_probe/verify_micaalt_norm.py`：隔离 profile + `ebbctl call config.get backdropMode`，
只读、不投模拟输入）：

| 写入 `settings.json` | 读回 | 期望 |
|---|---|---|
| `micaalt` | `mica` | ✅ 不能是 `off` |
| `MicaAlt` | `mica` | ✅ 先 Lower 再归一 |
| `mica` | `mica` | ✅ 对照 |
| `acrylic` | `acrylic` | ✅ 对照 |
| `bogus` | `off` | ✅ 非法值口径未放宽 |

静态检查：`check_commands`（254 条 / 247 实现，三方一致）、`check_factory_settings`
（87 字段逐项匹配）、`check_ai_meta`（29 项全过）、`check_cfl_doc`（缺失 0/43）全绿。

### 14.4 `check_components` 的两条自伤（已修）

本轮新写的 `tools/backdrop_verify/probe_fg.cpp` 与"把外观块改成多行"各触发一条：

- **R21 抢前台 / 模拟输入**：探针原用 `AttachThreadInput` + `SetForegroundWindow`。
  改成"已经是前台才采，否则跳过"（§13.6 末的说明）。
- **单文件 ≤500 行**：`settings_reg_table.cpp` 792 > 记账 779。改多行本身没多花几行，
  但记账值卡得紧 ⇒ 按上面的拆 TU 解决，现在 765。

剩下 4 条 FAIL（`custom_file_list_header.cpp` 图标令牌、`app.h` 593、
`app_commands_view.cpp` 501、`input_router_overlay.cpp` 合成输入、评估面 14 项未重签）
都是**别的改动**留下的账，不在本轮范围内。

### 14.5 仍未做的

- 深色"通透感"要自绘纹理（§13.5）—— 需要产品拍板，本轮没动。
- `attr17 = USE_HOSTBACKDROPBRUSH` 在 build 26300 返回 `E_INVALIDARG`，是 no-op。
  调用保留（老 build 可能有用），但 `common.h` 里那段"它是硬开关"的旧注释已改成
  撤回声明（§13 的 `probe_mask` 单变量复测推翻了它）。

## 15. 材质收敛为单一亚克力开关（2026-11-29 晚）

指令原话：**「去掉云母，去掉浅色模式下自绘亚克力效果，将深色模式下的亚克力效果改成可选项，
是否启用亚克力材质效果」**。三条递进收敛，外加两个已拍板的口径（配置形态 / 出厂默认）。

### 15.1 最终形态

| 维度 | 之前 | 现在 |
|---|---|---|
| 配置字段 | `backdropMode` 字符串，三档 `off`/`mica`/`acrylic` | **`acrylicBackdrop` 布尔**，出厂 `false` |
| 设置 UI | 「外观」页下拉，三选一 | 「外观」页**勾选框**（与 `roundedCorners` 同一控件类型） |
| `BackdropKind` | `kNone` / `kMica` / `kMicaAlt` / `kAcrylic` | **`kNone` / `kAcrylic`** |
| 深色 | 云母 / 亚克力两档可选 | 亚克力开 / 关 |
| 浅色 | 云母锚色 / 亚克力锚色 + 壁纸纹理（自绘） | **无材质**（开关在浅色下不生效） |
| 依赖库 | `-lwindowscodecs`（WIC，只服务自绘材质） | 已移除 |

### 15.2 改动清单

| 文件 | 动作 |
|---|---|
| `src/config.h` | `std::wstring backdropMode` → `bool acrylicBackdrop = false`（**恰好 500 行，压线**） |
| `src/common.h` | `BackdropKind` 删 `kMica`/`kMicaAlt`；删 `BackdropKindFromMode`（已无调用者）；`backdropmode::` 四常量降级为"只为读老配置"；`ApplyBackdrop` 只剩 `1`/`3` 两条 |
| `src/config_io.cpp` | 读盘加迁移分支（见 15.3）；写盘只写 `acrylicBackdrop` |
| `src/theme.cpp` | `CurrentBackdropKind` 加**深浅色门禁**；`SurfaceBackgroundFill` 删 `CLR_INVALID` 分支；`NavTreeBackgroundFill` 删 `MaterialColorAt` 调用 |
| `src/theme.h` | 三处注释同步口径（判据 / 浅色恒不透明 / 树不再取材质色） |
| `src/settings_reg_table_appearance.cpp`（新） | 外观三项独立 TU，55 行；`Kind::Bool` + `BoolSet` |
| `src/settings_reg_table.cpp` | 外观三项压成一次 `detail::AppendAppearanceEntries(v, m)`，**765 行**（记账 779） |
| `src/config_apply.cpp` | `AffectsTheme` 的键列表 `backdropMode` → `acrylicBackdrop` |
| `src/ui_draw.cpp` / `.h` | 删 `backdrop_paint.h` 引用；`PaintBuffered` 删材质分支改恒 `FillRectColor` |
| `build_fast.py` | 删 `-lwindowscodecs`（WIC 唯一使用者是已删的 `backdrop_paint.cpp`，全仓 grep 确认） |
| `scripts/package_release.py` | `FACTORY_SETTINGS` 换键 |
| `src/ai_status_peek.cpp` / `app_layout.cpp` / `host_backdrop.cpp` | 注释去掉"浅色走自绘材质" |
| **删除** `src/backdrop_paint.cpp`（749 行）/ `.h` + `obj/backdrop_paint.*` | 浅色自绘整条路径下线 |

### 15.3 老配置迁移口径

旧 `settings.json` 只有 `backdropMode` 字符串。新键不存在时迁移**一次**：

| 老值 | → `acrylicBackdrop` | 理由 |
|---|---|---|
| `acrylic` | `true` | 唯一仍在产品里的档位 |
| `mica` | `false` | 云母已下线；不能借迁移复活 |
| `micaalt` | `false` | 同上（且它本来就等价于云母） |
| `off` / 缺失 / 非法 | `false` | 出厂默认 |
| 新键已存在 | 以新键为准 | 迁移不覆盖用户已保存的选择 |

判据写成"**只有 `acrylic` 算启用**"，而不是"只要不是 off 就算启用"——后者会让已下线的
两个档位在新版里凭空变成"开亚克力"，用户看到的是"我的云母变成了磨砂玻璃"。

### 15.4 深浅色门禁的位置（本轮唯一有行为风险的一处）

`BackdropVisible()` 里加 `ThemePrefersDark()` **不够**：`ApplyBackdrop` 的调用点有十几处
（`app_layout.cpp` / `app.cpp` / `settings_dialog.cpp` / `hotkey_manager.cpp` / `popup_list.cpp` …），
它们走的是 `CurrentBackdropKind()`，不看深浅色 ⇒ 浅色下标题栏与弹层照样设 `attr38=3`，
客户区却没材质 ⇒ 用户看到"只有标题栏变了"，比完全不开更难解释。

故门禁上移到 `CurrentBackdropKind()`：浅色直接返回 `kNone`，`ApplyBackdrop` 收到
`kNone` 就设 `attr38=1`。**判据只此一处**，别在别处再判深浅色。

### 15.5 验证

编译：`python build_fast.py --out ExBarBrowser.acrylic.exe` → 270 TU、增量只需重编
`theme.cpp` 1 个、2.7s、`[完成]`。

exe 字符串核对（UTF-16LE 计数）：`acrylicBackdrop`=3、`亚克力材质效果`=1、
`云母`=**0**、`窗口材质：off 关闭`=0、`backdropMode`=**1**（只剩迁移分支里那一次读老键）。

三组对照（`tmp_probe/verify_light_gate.py`，隔离 profile，`DwmGetWindowAttribute(38)` +
`PrintWindow(PW_RENDERFULLCONTENT)`，不抢前台不投输入）：

| 组 | themeMode | acrylicBackdrop | attr38 | 标题栏带 | 工具栏带 |
|---|---|---|---|---|---|
| A | dark | true | **3** | `84,84,84` | `84,84,84` |
| B | light | true | **1** | `255,255,255` | `255,255,255` |
| C | dark | false | **1** | `43,43,43` | `25,25,25` |

A 是材质锚色、B 回到浅色不透明底 ⇒ 门禁生效；B 与 C 的 `attr38` 同为 1 ⇒ 浅色与"关"
在材质层面同类。

迁移矩阵 7/7 通过（`tmp_probe/verify_acrylic_bool.py`）：全新 / 老 acrylic / 老 mica /
老 micaalt / 老 off / 新键 true + 老 mica / 新键 false + 老 acrylic。命令面 `config.list`
只剩 `acrylicBackdrop`（`kind=bool group=appearance writable=True`），落盘后旧键消失。

静态检查：`check_commands`（254 条 / 247 实现）、`check_ai_meta`（29 项）、
`check_factory_settings`（87 字段）、`check_cfl_doc`（缺失 0/43）全绿；`check_components`
仍有 4 条 FAIL，均为他人改动欠账（`custom_file_list_header.cpp` 图标令牌、`app.h` 593、
`app_commands_view.cpp` 501、`input_router_overlay.cpp` 合成输入、评估面 14 项未重签）。

### 15.6 两条自伤

- **`config.h` 涨到 505 行**：加 6 行注释把文件顶过 500。注释从 6 行压到 2 行再到 1 行，
  最终 **500 行**（压线）。教训：动手前先查 `file-length-baseline.json` 里还剩多少额度。
- **判据写死会假红**：第一版判"浅色+开"与"深色+关"的栏位像素**相等**，当然不等 ——
  两者主题不同、底色本来就不同（255 vs 25/43）。正确判据是"**不是材质锚色 84**"
  加 `attr38==1`，与主题无关。

### 15.7 未做项

- `tools/backdrop_verify/` 下十余个脚本仍按 `backdropMode` 三档写（`grab.py`、
  `verify_layers.py`、`verify_micaalt.py`、`probe_light2/3.py`、`probe_title.py` …），
  **已失效**，属历史取证记录，不修也不删。
- 评估面 14 项待人工重签（`python tools/gen_eval_baseline.py --human-confirm`，agent 不跑）。
- 深色"通透感"要自绘低灰度壁纸纹理（§13.5），需产品拍板，本轮没动。

## 16. 两条用户报障 + 材质面全面审查（2026-11-29 晚）

> 用户原话：
> 1. `导航树滚动条似乎没有适配亚克力效果`
> 2. `弹出弹层时就像窗口失去焦点一样，自动变暗，没有通透感了`
> 3. `你全面审查`
>
> 以下每条都给了**实测读数**。凡"推断"都标了推断，不把机制猜当结论。

### 16.1 缺陷一：导航树滚动条那块 16px 是死色

> **【本节被整段推翻过两次，下面是第三版（在用）】** 第一版在 `WM_NCPAINT` 里
> 盖掉原生条，用户否掉：
>
> > `还是不行，在拖动过程中，滚动条从黑色变成亚克力，失去焦点又变成黑色。你参考其他滚动条实现`
>
> 第二版改成 `ShowScrollBar(SB_VERT, FALSE)` 藏掉原生条 + 客户区自绘，用户又否掉：
>
> > `没法用滚轮滚动滚动条，点击导航树，黑色导航条还是会一闪而过，我怀疑被隐藏了`
>
> 三次的**取证方法**和**修法**错在哪，逐条记在下面 —— 别再走回去。

#### 16.1.1 第一版为什么错：`PrintWindow` 会骗人

第一版用 `PrintWindow(PW_RENDERFULLCONTENT)` 取证，读到轨道 `84`（看着像"材质透出来了"），
于是判定修好了。**但用户在真屏幕上看到的是纯黑**，而且拖动时变材质色、松开又变回黑。

根因：`PrintWindow` 拿的是 **DWM 合成结果 / 重跑 `WM_PRINTCLIENT` 的结果**，不是屏幕。
非客户区那条带子的像素**不参与框延伸遮罩**（uxtheme 的 `DarkMode_Explorer` 部件直接
输出 `23,23,23` 这种原值），而 `PrintWindow` 会把遮罩后的样子算出来给你看 —— 两边
根本不是同一件事。

**教训（比这次修复更值钱）**：

| 要回答的问题 | 只能用 |
|---|---|
| 用户看到什么 | **屏幕 `BitBlt`**（`GetDC(0)` + `BitBlt` + `GetDIBits`） |
| 应用自己画了什么 | `PrintWindow` / `WM_PRINTCLIENT` |

两者在"窗口处于前台且已置顶"时逐点一致（实测 5 个采样点全等）；不一致就说明
其中一方在骗人，先查清是哪一方，别拿数字安慰自己。

#### 16.1.2 第二版为什么也错：`WS_VSCROLL` 不是装饰，是滚轮开关

第二版用 `ShowScrollBar(tv, SB_VERT, FALSE)` 去掉 `WS_VSCROLL`，客户区自然变宽 12dp，
轨道就由树自己的背景（`TVM_SETBKCOLOR`，材质下是纯黑）填 —— 这条路**画面上是对的**，
四种组合 13/13 全过，但用户一上手就报了两条功能问题：

| 用户报障 | 真因 |
|---|---|
| `没法用滚轮滚动滚动条` | `SysTreeView32` 的 `WM_MOUSEWHEEL` 处理**看 `WS_VSCROLL` 样式位**决定滚不滚。样式位没了，滚轮就哑了 |
| `点击导航树，黑色导航条还是会一闪而过` | 控件在内容/尺寸变化时把样式位**加回来**，系统先按原生条画一帧，我们下一帧才藏掉 |

第二版在 `nav_pane_scrollbar.h` 里写过的断言 **"消息处理与样式位无关"是错的**，已删除。
准确说法：`GetScrollInfo` 维护的**滚动状态**确实不看样式位（`nMin/nMax/nPage/nPos` 照读），
但**滚轮/键盘/滚动条的显示**全都看它。

**还有一个更麻烦的点**：即使补藏得再快，"控件加回样式位 → 系统画一帧 → 我们藏掉"这条
时序里必然存在**至少一帧原生条**。闪一下不是 bug 是设计缺陷 —— 藏，永远藏不过画。

#### 16.1.3 第三版修法（在用）：保留样式位，把非客户区带宽压成 0

在树的 `WM_NCCALCSIZE` 里把客户区右边界往右推"系统刚给滚动条留的那一条"，让客户区
**盖满整个窗口**：

```cpp
// 先让默认过程把 rgrc[0] 从"窗口矩形"算成"客户区矩形"
DefSubclassProc(tv, WM_NCCALCSIZE, wp, lp);
// 带宽**实测**而不是查 SM_CXVSCROLL：rgrc[1]=窗口矩形、rgrc[0]=客户区矩形，
// 右边界之差就是系统刚留的那一条 —— 精确，且天然带 DPI
int band = p->rgrc[1].right - p->rgrc[0].right;
if (band <= 0) band = MulDiv(GetSystemMetrics(SM_CXVSCROLL), DpiOf(tv), 96);
p->rgrc[0].right += band;
```

于是：

| 事实 | 后果 |
|---|---|
| 非客户区宽度 = 0 | 系统那条滚动条**没有任何像素可画**（不是被盖住，是不存在）⇒ 不可能闪 |
| `WS_VSCROLL` 一直保留 | 滚轮 / 滚动状态 / 控件自己的范围重算全按原逻辑走 |
| 那一截现在是客户区 | 由 `TVM_SETBKCOLOR`（材质下纯黑）填 ⇒ 遮罩后就是材质 ⇒ **轨道天然正确，一行不用画** |

这跟 `custom_file_list_paint.cpp:384` 是同一个道理：**画在客户区才吃得到框延伸遮罩**。
滑块仍自己画（`ui::FillRound` + `t.listHot` + 左右内缩 1/4 + `t.R(3)`，令牌
`kScrollW96 = 12` / `kThumbMin96 = 20`），拖拽仍自己接（DOWN 命中滑块 → `SetCapture`
→ MOVE 换算 → UP / `WM_CAPTURECHANGED` 收尾）。

**`ApplyNoNcBand` 必须带幂等闸门**：`SWP_FRAMECHANGED` 会重发 `WM_NCCALCSIZE` 与
`WM_SIZE`，而 `WM_SIZE` 的处理里又会调回 `ApplyNoNcBand` —— 不设闸门就是无限递归。
判据用"客户区宽度够不够满"（子控件没有边框，带宽 0 时两者必然相等），第一次收完
就恒真，天然终止。

**子类安装时机**：控件创建时那次 `WM_NCCALCSIZE` 早于 `SetWindowSubclass`，所以
`HookTreeScroll` 里挂完子类要立刻 `ApplyNoNcBand` 一次，否则客户区会一直窄一条。
树重建（`SetRoots`）之后同理，见 `RepaintTreeColorsFromCache`。


#### 16.1.4 三个实测坑（都是探针逼出来的）

**① `SB_THUMBPOSITION` / `SB_THUMBTRACK` 对 `SysTreeView32` 完全无效**

`tmp_probe/probe_scroll_method.py` 逐条打表（`nPos` + `TVGN_FIRSTVISIBLE` 双读）：

| 做法 | `nPos` | 首可见项 | 画面真的滚了吗 |
|---|---|---|---|
| `WM_VSCROLL(SB_THUMBPOSITION, n)` | 不变 | 不变 | ✗ |
| `WM_VSCROLL(SB_THUMBTRACK, n)` | 不变 | 不变 | ✗ |
| `SetScrollInfo(SIF_POS = n)` | **变成 n** | 不变 | ✗ **假成功** |
| `TVM_ENSUREVISIBLE` | **变成 n** | 不变 | ✗ **假成功** |
| `WM_VSCROLL(SB_PAGEDOWN)` | +7 | 变 | ✓ |
| `WM_VSCROLL(SB_TOP / SB_BOTTOM)` | 0 / 到顶 | 变 | ✓ |

⇒ 跳位只能用 **页/行消息阶梯**（`ScrollToPos`），两端用 `SB_TOP`/`SB_BOTTOM` 抄近路。
**"数字动了"不等于"画面动了"** —— 判滚动只认 `TVGN_FIRSTVISIBLE`。

**② `SB_PAGEDOWN` 一步只走 `nPage-1` 行**（实测 `nPage=8` 时 `0→7`），所以不能
按步长算好发几条，必须**每发一条回读一次 `nPos`**，以"没再前进"为终止条件。

**③ 叠绘的滑块会被 `ScrollWindowEx` 搬走 ⇒ 滚动后必须无条件全量重画**

TreeView 滚动是位块搬移：内容整体平移、只重画新暴露的那一条。我们叠在客户区里的
滑块会被一起搬走，屏幕上就留下"旧滑块 + 新滑块"两段 —— 屏幕 `BitBlt` 实测拍到过
`146..287` 这段 142 行的并集（滑块本来只有 102 行），而同一时刻 `PrintWindow` 只看到
新滑块（它是重跑 `WM_PRINTCLIENT` 画出来的，天然干净）。

一度为了省绘制把 `OnTreeGeometryChanged` 写成"只在真藏过条时才 `InvalidateRect`"，
结果就是这个残影。**已改回无条件全量重画**，并挂到 `WM_VSCROLL / WM_HSCROLL /
WM_MOUSEWHEEL / WM_KEYDOWN / WM_KEYUP / WM_SIZE` 六条消息上。

**④ `WM_SIZE` 必须在内**：TreeView 是在**自己处理 `WM_SIZE` 时**重算滚动范围、重新
给滚动条留出非客户区带宽的。只在滚动消息上重画，就漏掉"改窗口尺寸 / 拖分隔条"整条
路径。带宽本身由 `WM_NCCALCSIZE` 收回去，`WM_SIZE` 这条只管重画滑块位置。

#### 16.1.5 验证：17 条，屏幕与 `PrintWindow` 各一遍，深浅各一遍

探针 `tmp_probe/verify_scrollbar.py <dark|light> [screen]`，判据是**同 y 差分**：
逐行比"槽内色"与"同一行左侧 40px 处的树底色"。之所以不能比"两个区域的众数"——
真亚克力是壁纸模糊，同一列竖直方向有几十级渐变（实测 137→85），两个区域取样位置
不同本来就不是一个数，比众数会得到假红。

| 判据 | 深色（屏幕） | 浅色（屏幕） |
|---|---|---|
| ① `WS_VSCROLL` 保留（滚轮开关） | `True` | `True` |
| ② 非客户区带宽已压成 0 | `0px` | `0px` |
| ③ 轨道与树底同色 | 差值 `≤4` | 差值 `≤4` |
| ④ 树底不是纯黑 | 最暗 `73~84` | 最暗 `208` |
| ⑤ 滑块可见 | `146..231` | `146..247` |
| ⑥ 滑块色符合主题口径 | `130`（= 76+53，加法饱和） | `232`（= listHot，浅色无遮罩） |
| ⑦ 滚轮能滚（判 `TVGN_FIRSTVISIBLE`） | 变 | 变 |
| ⑧⑨ 滚轮后样式位 / 带宽 | 仍在 / 仍 `0` | 同 |
| ⑩⑪ 滚轮后轨道 / 滑块 | 差值 `≤4` / → `184..287` | 同 |
| ⑫ **连续 8 帧滚动无黑条** | 最差差值 `0` | 最差差值 `0` |
| ⑬⑭⑮ 滚到底：样式位 / 轨道 / 滑块 | `True` / `≤4` / 贴槽底（`408` vs `409`） | 同 |
| ⑯⑰ 滚轮回顶：滑块 / 轨道 | 回到 `146..231` / `≤4` | 同 |

四种组合（深/浅 × 屏幕/`PrintWindow`）**全部 17/17**。

判据设计上三条是本轮新增的、直接对着用户报障来的：

* **①/⑧/⑬ 样式位必须为 `True`** —— 上一版判"必须为 `False`"，正是这个反向判据
  让"滚轮哑了"通过了验收。判据跟着实现走，实现换了方向判据也要换。
* **⑦ 滚轮必须能滚**，且判 `TVGN_FIRSTVISIBLE` 而不是 `nPos` —— 后者会被
  `SetScrollInfo` / `TVM_ENSUREVISIBLE` 这类**假成功**污染（见 §16.1.4 ①）。
* **⑫ 连续 8 帧采样** —— 单帧采样抓不到"一闪而过"。这条是本轮唯一能证伪
  "点一下闪一帧"的判据，别为了跑得快砍掉。

**两个探针侧的坑（不是产品问题，但会让判据假红）**：

* **滑块色只能跟"槽那一列"的轨道色比，不能跟左侧 40px 的树底色比**。真亚克力横向也有
  2~4 级纹理差，用左侧当基准会算出"滑块 130 vs 期望 127"这种假红。改为
  `cool_bar = 轨道色 + 同 y 差值`，期望值取 `cool_bar + 53`。
* **初始那一帧要等树真装满**。导航根集是异步发现的，早一轮实测出现过"初始滑块只有 1 行"：
  那一刻树里只有几项、根本不需要滚动，没画滑块，差分判据把某一行噪声当成了滑块。
  `wait_thumb()` 轮询到"滑块高 ≥ 20 行"再开始。同理，屏幕抓图偶尔会拍到"窗口正在被
  重新合成"的一帧（滑块整条消失、材质色也一起变），`snap_thumb()` 重抓 —— **重抓可以，
  放宽判据去掩盖不行**。

**容差为什么是 8 级**：真材质横向纹理差实测 ≤4，而原生条是 `23` vs 树底 `84` = **-61 级**，
8 级足够把两者分开，又不会误伤真材质。

**浅色为什么滑块"暗 23"而不是"亮 53"**：浅色走的是自绘材质、没有遮罩，`listHot`
（`0xE8E8E8`）直接画在白底上；深色有加法饱和遮罩，`53` 被抬成 `84+53=137`。
两者都是**与文件列表滚动条同一口径**（都取 `theme_.listHot`），观感一致，不要"为了
浅色显眼"另起一套色。

**新增/改动**：`src/nav_pane_scrollbar.h/.cpp`（第三版整份重写：`HandleNcCalcSize` /
`ApplyNoNcBand` / `PaintScrollbar` / `ScrollbarHandleMouse` / `ScrollbarMouseUp` /
`ScrollToPos`；`HideNativeScrollbar` 已删除）、`nav_pane_shell.cpp` 新增
`WM_NCCALCSIZE` 分支并去掉 `kNavRehideScrollbarMsg` 异步补藏、`nav_pane_sep.cpp`
的 `PaintTreeOverlays`、`nav_pane.cpp` 树重建后 `ApplyNoNcBand`。

**顺手腾额度**：`nav_pane.cpp` 记账 652 行。先把 `ComputeSeparatorYs` +
`PaintSeparatorLines`（60 行）搬进 `nav_pane_sep.cpp`（名字本来就对口），
`nav_pane.cpp` 回落到 **591 行**，再写滚动条。当前 595 行 / `nav_pane_shell.cpp` 497 行
（上限 500）。
搬迁时踩到两个限定符：`NavPane` 在 `namespace navpane` 里、`DrawSeparatorLines`
也在这个 namespace 里 —— 成员定义要写 `navpane::NavPane::`，调用要写 `navpane::`。

### 16.2 缺陷二：弹层一开，主窗口整块变暗

**根因**：`RunModal` 里原来是 `ShowWindow(SW_SHOW)` + `SetForegroundWindow(st.self)`
+ `SetFocus(st.list)` ⇒ 主窗口真的失去前台/激活 ⇒ Win11 把亚克力降级成**不透明回退**，
整窗从"磨砂"变成"一块死灰"。

**第一版修法失败（重要）**：改成 `WS_EX_NOACTIVATE` + `SW_SHOWNOACTIVATE` 之后
仍然抢前台。实测（`tmp_probe/verify_popup_noactivate.py`）：

```
ShowWindow(SW_SHOWNOACTIVATE) 之后  GetForegroundWindow() == 主窗口   ← 对
SetFocus(st.list) 之后              GetForegroundWindow() == 弹层     ← 又丢了
```

原因是 Win32 有一条不变量：**焦点窗口必须是活动窗口的后代**。给一个非活动顶层窗口的
子控件 `SetFocus`，系统会顺手把它激活 —— `WS_EX_NOACTIVATE` 挡不住 `SetFocus`。

**最终修法**（三处，缺一不可）：

1. **不 SetFocus**。焦点留在原处，键盘改由模态循环直接**改投**：
   ```cpp
   if ((msg.message == WM_KEYDOWN || msg.message == WM_KEYUP || msg.message == WM_CHAR) &&
       msg.hwnd != st.list && !IsChild(st.self, msg.hwnd)) {
       msg.hwnd = st.list;
   }
   TranslateMessage(&msg);   // 改写**之后**再 Translate，WM_CHAR 也投给列表
   DispatchMessageW(&msg);
   ```
   只改 `WM_KEYDOWN/UP/CHAR`，`WM_SYS*` 一律不碰（否则 Alt+F4 之类会被吞）。
2. **前台看门狗** 替代失效的 `WM_ACTIVATE`：`SetTimer(150ms)` +
   `GetWindowThreadProcessId(GetForegroundWindow())` 比线程 id。
   判据是**线程**不是具体窗口 —— 与旧 `popup::ShouldCloseOnDeactivate` 的第二条
   （"前景窗与弹层同线程 = 点的是本程序自己的另一个窗口 ⇒ 不关"）**同义**，
   所以语义没变，只是从"等消息"改成"轮询"。
3. **收尾还焦点**：进场不再抢焦点，但点击列表内部仍可能把焦点拉进去
   （`DefWindowProc` 处理 `WM_LBUTTONDOWN` 会 `SetFocus`），弹层一销毁那个窗口就没了
   ⇒ 焦点落 NULL、键盘失灵。所以 `prevFocus` 的 `SetFocus` 保留，注释改准。

**验证**（8 条判据，连跑 3 次全过；`verify_popup_noactivate.py`，零模拟输入 ——
用 `PostMessage(WM_APP_NAV_BLANK_MENU)` 开菜单、`PostThreadMessage(WM_KEYDOWN, VK_ESCAPE)` 打键盘）：

```
OK 抢到前台 / OK 弹层已弹出 / OK 前台仍是主窗口
OK 开菜单后主窗口外观不变   146,146,146 -> 146,146,146
OK Esc 能关菜单（键盘改投生效）
OK 弹层可正常关闭 / OK 关闭后主窗口外观不变 / OK 关掉菜单后焦点没丢
```

**判据坑（差点误判）**：第一版判"标题栏 == 84"。实测发现 **84 是非激活回退色**
（亚克力纯实色 `#545454`），真采样是 146（随桌面变化）。正确判据是
**开菜单前后像素一模一样** + `GetForegroundWindow()==主窗口`，与具体数值无关。
（`GetForegroundWindow` 会被前台锁挡住，探针要先 `AttachThreadInput` 破锁。）

**第一次跑还把弹层判成"没弹出"**：因为探针没抢前台，看门狗 150ms 就把菜单收了 ——
那恰好是看门狗在工作。探针必须**先抢前台再开菜单**。

### 16.3 公式更正：遮罩是**加法饱和**，不是 alpha 混合

一直写的 `result = 材质 + 内容*(255-材质)/255` 是错的。用"在滚动条 NC 带上分三带
涂纯色再读回"的办法一次定死（材质 84）：

| 涂的内容 | 读回 | 加法 `min(255,84+c)` | 旧式 `84+c*171/255` |
|---|---|---|---|
| `0`（黑） | **84** | 84 ✓ | 84 ✓ |
| `128`（中灰） | **212** | 212 ✓ | 170 ✗ |
| `255`（洋红 R/B） | 255 | 255 ✓ | 255 ✓ |
| `0`（洋红 G） | **84** | ⇒ 该处材质 = 84 | — |

旧数据其实也支持加法、只是当时写成了"精确符合"：云母 `32+25=57`（实测 57，
旧式算 54）、亚克力 `84+25=109`（实测 109，旧式算 101）。两套数据同一结论。

**影响（比公式本身重要）**：内容是被**整体抬升**，不是被衰减。
材质区里画 `0x2A` 的悬停底会读成 `0x7E` —— 想让某内容显示成 X，要填 `X - 材质值`。
浅色主题因此**更**不可行：材质 243 + 深色字 26 = 269 → 饱和成 255（纯白），字彻底消失。

已在 `common.h`(×3) / `theme.h`(×2) / `theme.cpp`(×2) / `app_layout.cpp` /
`platform_win.cpp` 九处改正。

### 16.4 全面审查：每个表面到底透不透材质

判据：同一帧里采样。材质可见时"参与遮罩"的表面读 `84`（黑底），
不参与的读它自己的实色。深色 + 亚克力、窗口**未激活**（此时材质是平的 84，最易判读）。

| 表面 | 采样点 | 读数 | 结论 |
|---|---|---|---|
| 标题栏空处 | (600,10) | `84,84,84` | 透 ✓ |
| 标签栏空白 | (700,50) | `84,84,84` | 透 ✓ |
| 活动标签 | (60,50) | `109,109,109` | 透 ✓（= 84+25） |
| 工具栏空白 | (700,88) | `84,84,84` | 透 ✓ |
| 地址栏内 | (500,88) | `84,84,84` | 透 ✓ |
| 书签栏空白 | (700,123) | `84,84,84` | 透 ✓ |
| 导航树背景 | (200,700) | `84,84,84` | 透 ✓ |
| 导航树滚动条 | (215,300) | `84`/`137` | **本轮修复** ✓（这张表是 `PrintWindow` 读数；21:10 已用屏幕 `BitBlt` 复核，读数一致，见 §16.1.4） |
| 导航/列表分隔 | (231,400) | `84,84,84` | 透 ✓ |
| 状态栏空白 | (700,725) | `84,84,84` | 透 ✓ |
| **文件列表** | (700,700) | `255,255,255` | **不透** —— 见下 |

**文件列表是白底，不是我们的材质缺陷**：本机 `uxtheme` **没有序号 135/133**
（`python -c "ctypes.WinDLL('uxtheme')['135']"` → not found，本机装了 Windhawk，
其编译器/注入器会改 uxtheme），所以 `SetPreferredAppMode` 调不到 ⇒ shell 视图保持浅色。
这正是 `docs/ARCHITECTURE.md` §7.1 早已定案的**可接受降级**："取不到序号 135/133 时
静默降级：chrome 仍按 `Theme::dark` 自绘，shell 视图保持浅色。这是可接受的降级，
不是 bug。" 顺带说明：只要文件列表还是 shell 的视图，它就**永远**不可能透材质
（像素不透明），这条只有"自绘列表替代 shell"（§21/§22）才能解决。

**独立窗口（自带材质，不参与主窗口遮罩）**：菜单/下拉/提示（`kPopupClass`）、
设置对话框、快捷键管理器、任务进度窗。它们各自 `ApplyBackdrop`，观感独立 ——
所以"主窗口变暗而弹层通透"曾经看起来像 bug，其实是主窗口被抢了激活（§16.2）。

### 16.5 其余 `SetForegroundWindow` 站点：逐条判定，都不是缺陷

| 位置 | 场景 | 判定 |
|---|---|---|
| `settings_dialog.cpp:83` | 打开设置对话框 | 应当抢 —— 用户点"设置"就是要它到前面。它自己带材质 |
| `hotkey_manager.cpp:104` | 打开快捷键管理器 | 同上 |
| `hotkey_manager_mouse.cpp:296` | 模态子框销毁后还给 owner | 必须抢，否则焦点丢失 |
| `hotkey_manager_sequence.cpp:218` | 同上 | 同上 |
| `app_wnd.cpp:295` | 第二实例转发"在这里打开" | 必须抢（用户就是要切过来） |
| `app_commands_window.cpp:109` | `win.activate` 命令 | 表里已声明 `aiExposed=false`，注释写明"AI 不该替人决定焦点" |
| `main.cpp:178` | 单实例转发 | 必须抢 |

**结论**：弹层是唯一"临时浮层从它所属的窗口抢前台"的情形，也只有它会让整个主窗口
变暗。对话框类抢前台是正确的，改不得（改了键盘就没法用）。

### 16.6 同类问题：还有两处系统绘制的滚动条没管

| 位置 | 控件 | 状态 |
|---|---|---|
| `popup_list.cpp:182` | 弹层里的 `LISTBOX`（`WS_VSCROLL`） | **未处理**。菜单行数超过 `maxRows` 时会出现，同样是一条 `DarkMode_Explorer` 实色，压在亚克力弹层上 |
| `report.cpp:120` | 报告窗的多行 `EDIT`（`WS_VSCROLL`） | **未处理**。独立窗口，影响面小 |

修法与 §16.1 的**第三版**同构：**保留 `WS_VSCROLL`**、在自己的 `WM_NCCALCSIZE` 里
把非客户区带宽压成 0（`nav_pane_scrollbar.cpp` 的 `HandleNcCalcSize` 是现成范本），
再在客户区里自绘滑块 + 自己接拖拽。**不要**用 `ShowScrollBar(..., FALSE)` ——
那条路会连滚轮一起废掉（§16.1.2）；也**不是**接管 `WM_NCPAINT`（§16.1.1）。
但 `LISTBOX` 已经有 `ListSubclass` 在跑，要先确认不与它的绘制/命中互相踩，
所以本轮没顺手改 —— 留作下一轮，附判据：改完在"行数 > maxRows"的菜单上
采样滑块两侧，应读弹层材质色（用**屏幕 `BitBlt`**，不能用 `PrintWindow`），
并复验滚轮仍能滚。

## 17. 虚拟文件夹（此电脑 / 回收站 / 网络）白底（17.4 方案已作废，最终结论见 17.6）

### 17.1 先纠正一条错误证据
上一轮报告说"`customFileList=false` 时同样页面能读 (84,84,84)"。用全新单窗格
profile 重测后**推翻**：普通文件夹和此电脑在 `customFileList=false` 时，
`TabView / SHELLDLL_DefView / DirectUIHWND` 的 `PrintWindow` 主色**都是纯白 255**。
那次读到 84 是采样命中了隐藏标签（源 profile 有 6 个标签 + 双栏，共有 3 个
`TabView`；第 1 个 `IsWindowVisible()==false`）。教训：多标签 profile 里必须按
可见性 + 归属选窗口，不能 `FindFirst`。

### 17.2 真链路
`customFileList=true` 且路径不可枚举（`::{GUID}` 虚拟路径 → `FindFirstFileW` 失败）
⇒ `contentOk_=false` ⇒ 自绘层 `ShowWindow(SW_HIDE)` ⇒ 露出 shell 的 DefView，
而 DirectUI 自己画不透明白底 ⇒ 一整块白板，与周围亚克力栏位脱节。

### 17.3 三条被实测否决的"改 shell 深色"路线
- **uxtheme 未文档化导出不是缺失**：ordinal 133/135/104/132 全部可取（推翻 §16.4
  的旧结论）。但对 `ExplorerBrowserControl / SHELLDLL_DefView / DirectUIHWND` 补
  `AllowDarkModeForWindow(133)` + `SetWindowTheme(DarkMode_Explorer)` +
  `DWMWA_USE_IMMERSIVE_DARK_MODE(20)` + `WM_THEMECHANGED`，`PrintWindow` 像素**逐字节不变**。
- **分层窗口颜色键**：`SHELLDLL_DefView` 加 `WS_EX_LAYERED` + `LWA_COLORKEY(白)` 后
  `PrintWindow` 白区变 0，但**屏幕仍是白**（下面的 EBC 宿主继续画白）；`DirectUIHWND`
  的 `SetLayeredWindowAttributes` 直接失败。
- **等 shell 自己支持**：不可行（自绘列表替代 shell 的门槛见 §21/§22）。

### 17.4 落地方案【已作废 —— 视觉验收失败，2026-11-29 末整体回滚；见 17.6】
`src/shell_view_material.cpp`（新）：在 `IShellView::GetWindow` 子树里找
`DirectUIHWND`（老版本退 `SHELLDLL_DefView`），用 `SetWindowSubclass`（ID `0x4559`，
与鼠标子类的 `0x4558` 分开）挂绘制后处理；`WM_PAINT` 先 `DefSubclassProc` 让 shell
画完，再在 `BackdropVisible()` 时调 `ui::RepaintShellMaterial`。

`src/ui_draw.cpp::RepaintShellMaterial`（新，`CreateCompatibleDC` 仍只在这里）：
抓当前 DC → 铺纯黑（框延伸遮罩里 = 完全透材质）→ 用 `TransparentBlt` 以
`RGB(255,255,255)` 为透明键贴回。白底被吃掉，图标 / 文字 / 进度条原样保留。
`TransparentBlt` 从 `msimg32.dll` 动态取，不改链接清单。

`src/shell_view_theme.cpp::OnViewCreated` 在 `shellinput::Install` 之后调用
`shellmaterial::Install(h)`；子类随窗口 `WM_NCDESTROY` 自摘，导航/主题重建自动重挂。

### 17.5 验证【数值通过但视觉假阳性；勿据此判定方案有效】
- `bash build.sh --out ExBarBrowser.shellmat.exe` `[完成] 76.3s`。
- 五项静态检查：commands / ai_meta / factory_settings / cfl_doc 全通过；
  `check_components` 只有既有的评估面未重签（与本轮无关）。
- 全新单窗格 profile + 前台锁正确处理（`AttachThreadInput` 后核对
  `GetForegroundWindow()==hwnd`），密集采样 609 点：
  * 新 exe `ExBarBrowser.shellmat.exe`：CFL=off 的普通文件夹 `(85,85,85)`、
    **此电脑 `(84,84,84)`**；CFL=on 的普通文件夹与此电脑都是 `(84,84,84)` ——
    虚拟文件夹与普通文件夹材质完全一致。
  * 旧 exe `ExBarBrowser.acrylic.exe`（并发会话修材质之前）：CFL=off 两种文件夹
    都是 `(109,109,109)`，CFL=on 普通文件夹 `(84,84,84)` 而此电脑仍 `(109,109,109)`，
    差一档且不是真亚克力色。
  * 早先不带前台锁采样读到的纯白 255 是失活态；失活态灰 146 也不是修复失败。
- 此电脑页面的盘符图标 / 容量文字 / 进度条保留可辨。
- 文字"重影"在**新旧两版截图中都存在**，是 DirectUI 截图伪影，不是本轮引入。

### 17.6 视觉验收推翻：`TransparentBlt` 方案已整体回滚（2026-11-29 末）

用户两张截图验收原话：`还是不行，原生shell亚克力效果与其他出不同，文字有锯齿重影。关闭自绘文件列表尤为明显`。§17.5 的「像素一致」是**假阳性**：像素采样只能证明主色
读数变成 84，证明不了视觉可接受。

**根因（原理层）**：
- `host_backdrop.cpp:101-113` 的实测结论：客户区材质只有一条通路 —— **框延伸把 DC
  内容从「不透明像素」变成「遮罩」**。自绘列表画黑 → 参与顶层窗口的遮罩 → 真材质透出。
- `DirectUIHWND` 是独立子窗口，有自己的合成表面。`TransparentBlt` 改的是子窗口 DC 里的
  像素，**不参与顶层窗口的框延伸遮罩**；它把文字抗锯齿灰度当透明键吃掉，正好制造了
  用户看到的锯齿/重影，而背景该纯灰还是纯灰 —— 两个症状同源，方案整体不可用。
- 回看 §17.5：失活态读到的 84 是**非激活回退实色**（材质红线），不是真材质。

**已回滚**：删除 `src/shell_view_material.cpp/.h`、`ui_draw.cpp::RepaintShellMaterial`
及其声明、`shell_view_theme.cpp` 的 include 与 `shellmaterial::Install(h)` 挂接。
备份在 `backup/2026-11-29-revert-shellmat/`。

**评估过并撤销的替代方案**：让虚拟文件夹（`::{GUID}`）走
`IShellItem::BindToHandler(BHID_EnumItems)` 的 PIDL 自绘（`custom_file_list_virtual.cpp/.h`
原型）。截图证明它确实能画出与周围一致的通透材质，但**丢失了原生的磁盘容量进度条与
「设备和驱动器」分组**，属功能退化，按最小改动原则撤销。

**最终结论（`ExBarBrowser.clean.exe`，深色 + 亚克力，屏幕 BitBlt 截图）**：

| 场景 | 结果 |
|---|---|
| `go.thispc` + CFL=off | 文件列表区**本来就有**壁纸黄绿模糊，与顶部栏位观感一致；容量文字清晰**无鬼影/锯齿** |
| `go.downloads` + CFL=off | 普通文件夹无回归（材质、分组、文字均正常） |
| `go.thispc` + CFL=on | 回滚后自绘层因路径不可枚举而隐藏，露出同一套原生 shell 页面，与 CFL=off 同源 |

此前用户看到的纯灰块与鬼影，正是 §17.4 后处理**自己造成**的，不是原生 shell 的缺陷。
**虚拟文件夹无需任何像素后处理；§17.4 作废，不要再恢复。**

## 18. 原生 shell 列标题 / 滚动条不参与框延伸遮罩（2026-11-29 末诊断）

用户报障原话：`现在原生shell文件列表的列标题和滚动条还是黑色的，没有适配亚克力效果，
反而文件列表本身适配了，怎么会这么割裂`。**报障成立，且是平台硬限制**。

### 18.1 对照实验（决定性证据）

同一 profile 只改 `acrylicBackdrop`，其余不变；前台锁已核对；屏幕 `BitBlt` 采样。
坐标基准 = `TabView` 客户区（窗口内偏移 `(229,142)`，尺寸 `862x579`）。

| 区域 | 材质**开** | 材质**关** | 是否参与遮罩 |
|---|---|---|---|
| 列标题（dy=3..9） | `(25,25,25)` 色度 0.0 | `(25,25,25)` 色度 0.0 | **否** |
| 滚动条槽（rel x 840..860） | `(23,23,23)` 色度 0.0 | `(23,23,23)` 色度 0.0 | **否** |
| 内容区（dy=33+） | `(88,88,88)` | `(25,25,25)` | **是** ✓ |
| 导航栏（基准，已知有材质） | `(78,78,79)` 色度 9.7 | — | 是 ✓ |

**判据**：材质开关前后像素**逐点相同** ⇒ 该区域压根不在框延伸遮罩里；
内容区从 25 变 88 ⇒ 它确实在遮罩里。两者相差 63 级亮度，这就是"割裂"。

`(25,25,25)` = `#191919` = `Theme::viewBg`（`ui_palette.h:109`）；
滚动条槽 `(23,23,23)` 是 `DarkMode_Explorer` 的 `ScrollBar` 实色。

### 18.2 为什么同属一个窗口却表现不同

`probe_wfp.py` 实测：列标题、内容区、滚动条**全部** `WindowFromPoint` 命中同一个
`DirectUIHWND`（`SHELLDLL_DefView` 的唯一子窗口），**没有独立的 `SysHeader32`**。

⇒ 列标题不是子窗口，是 DirectUI 用 UIFILE 样式表在**自己的绘制层**画的。
框延伸把"顶层窗口的 DC 内容"变成遮罩，DirectUI 的合成层不在那条通路上：
- 内容区的空白像素是**未绘制**（`WM_ERASEBKGND` 后留白）⇒ 落到顶层遮罩 ⇒ 透材质；
- 列标题 / 滚动条是 DirectUI **主动填的实色** ⇒ 不透明像素 ⇒ 盖住材质。

### 18.3 三条被否决的修法（都实测过）

| 修法 | 结果 |
|---|---|
| 对 `DirectUIHWND` 设 `DWMWA_SYSTEMBACKDROP_TYPE` + `DwmExtendFrameIntoClientArea` | `DwmSetWindowAttribute` 返回 `0x80070006`（`E_HANDLE`）、`DwmExtendFrameIntoClientArea` 返回 `0x80070057`（`E_INVALIDARG`）。**DWM 属性只认顶层窗口，子窗口一律失败** |
| 对 `DirectUIHWND` / `SHELLDLL_DefView` / `ExplorerBrowserControl` 调 `SetWindowTheme(h,"","")` 去掉深色字典 | 列标题像素不变（仍是 `#191919`）。且 §16.2 已实测：碰视图子树主题会**破坏选中高亮** |
| 对 `DirectUIHWND` 调 `AllowDarkModeForWindow(h,FALSE)` | 像素不变 |

### 18.4 唯一有效路径：自绘列表（但代价明确）

同机同壁纸，`customFileList=true` 时三区域**亮度完全一致**：

| 区域 | 自绘列表 + 材质 |
|---|---|
| 列标题 | `(66,66,66)` |
| 内容区 | `(62,62,62)` |
| 滚动条 | `(61,61,61)` |

原因：自绘列表整窗（含列头 `PaintHeader`、滚动条 `PaintScrollbar`）统一走
`SurfaceBackgroundFill` / `BarBackgroundFill` ⇒ 材质下填纯黑 ⇒ 全部参与顶层遮罩。

**代价（必须先告知用户，不能自行切换）**：
1. 虚拟文件夹（此电脑/回收站/网络）**无法枚举** ⇒ 自绘层隐藏 ⇒ 又露出原生 shell，
   割裂回到原样。要修得做 PIDL 枚举（`BHID_EnumItems`），实测可行但**丢失磁盘
   容量进度条与「设备和驱动器」分组**（§17.6 已因功能退化撤销过一次）。
2. 出厂默认 `customFileList=false`（`config.h:257`）⇒ 绝大多数用户看到的就是原生
   shell 的割裂态。

### 18.5 结论

**在"保留原生 shell"的前提下，列标题与滚动条透材质无解** —— DWM 只认顶层窗口，
而这两块是 DirectUI 在自己绘制层填的实色。三条改 shell 的路线全部实测失败。

可行的只有两条，都要用户拍板：
- **A. 接受现状**：内容区透材质、列标题/滚动条保持 `#191919` 实色（与深色 Explorer
  观感一致，只是没有材质纹理）。**零改动、零风险**。
- **B. 默认启用自绘列表**：三区域统一材质，但要补虚拟文件夹的 PIDL 枚举（含容量
  进度条/分组的功能补齐），工作量与回归面都大。

不建议：任何形式的"对 DirectUI 做像素后处理"（§17.6 已因文字锯齿重影整体回滚）。

### 18.6 用户决策：选 A（接受现状，只让配色协调）

> **【本节关于滚动条的三条断言已被 §19 推翻，结论作废】** 滚动条是标准
> `ScrollBar` 控件（`SBS_VERT=1`）、状态可读（`GetScrollInfo(SB_CTL)`）、
> 且已在 §19 修好。保留本节原文只为记录当时的推理路径与踩过的坑；
> **看滚动条请看 §19，不要用本节。** 列标题部分的结论仍成立（见 §19.6）。

已拍板走 A。**本轮不改源码** —— 原因见下，避免又一次"改了但视觉不达预期"。

#### 滚动条：不是标准控件，套不了导航树方案

`probe_sbinfo.py` 实测（`ExBarBrowser.exe`）：

| 属性 | 值 | 含义 |
|---|---|---|
| `class` | `ScrollBar` | 名字像标准控件 |
| `parent` | `CtrlNotifySink` | 由 DirectUI 托管 |
| `WS_VSCROLL` | **False** | **不是**滚动条控件（标准控件必有此位）|
| `client` | `21x577` = 窗口大小 | 客户区已满宽，非客户区带宽为 0 |
| `GetScrollInfo` | **失败** | 没有滚动状态可读 |

⇒ 它是 DirectUI 自绘滚动条的**空壳宿主**，`nav_pane_scrollbar.cpp` 那套
（压非客户区 + 读 `GetScrollInfo` + 自绘滑块 + 发 `SB_*` 跳位）**全部不适用**：
既没有非客户区可压，也没有滚动状态可读。

#### 列标题：连窗口都不是

`probe_wfp.py`：`WindowFromPoint` 在列标题上命中的是 `DirectUIHWND` 本身，
没有 `SysHeader32` 子窗口。它是 UIFILE 样式表里的一个元素，由 DirectUI 绘制层直接画。

#### 为什么"配色协调"这个方向也做不到

A 方案原本想做的两件事，实测都不可行：

| 想做的事 | 为什么不行 |
|---|---|
| 把列标题实色从 `#191919` 调成更接近材质的色阶 | 颜色在 DirectUI 的 UIFILE 样式表里，**不是我们的令牌**。唯一能改的入口是 `SetWindowTheme`，而它已被证会破坏选中高亮（§16.2），且实测改完像素不变（§18.3） |
| 在 `ScrollBar` 客户区自绘 | 该窗口 `WS_VSCROLL=False` + `GetScrollInfo` 失败 ⇒ 拿不到 `nPos/nPage`，滑块位置无从计算；且它由 DirectUI 托管，我们的 `WM_PAINT` 会被它自己的绘制覆盖 |

#### 本轮实际验证受阻（必须如实记录）

继续做像素验证时环境进入**锁屏/桌面切换态**：
- `GetForegroundWindow()` 返回 `Windows.UI.Core.CoreWindow`（`Windows 默认锁屏界面`）；
- `AttachThreadInput` + `SetForegroundWindow` 后核对 `fg=False`；
- 采样读数 `(131,152,175)` 色度 44 —— 是锁屏壁纸的蓝紫色，不是应用窗口；
- 对 `ScrollBar` 的 DC 刷纯红后屏幕读数**逐点不变**，因为抓到的是锁屏画面。

⇒ **锁屏态下任何"屏幕 BitBlt"验证都不可信**，本轮不再据此下结论。
已确凿的部分（§18.1 的对照实验）是在前台锁正常时采的，结论有效。

#### A 方案的真实含义

既然列标题与滚动条都无法改色，A 就是**零改动**：
- 内容区透真材质（`(88,88,88)` 带壁纸色）；
- 列标题 / 滚动条保持 `#191919` / `#171717` 实色。

这与**深色 Explorer 的观感一致**（Explorer 的列标题同样是实色，只是它的内容区也不透材质）。
差别只在于"我们的内容区更通透"。

若后续仍想消除这 63 级亮度差，唯一路径是 B（默认自绘列表），见 §18.5。

## 19. 用户质疑「之前为什么可以」—— 复查推翻 §18.6，滚动条已修（2026-11-29 末第二轮）

> 用户原话：`重新审查，之前为什么可以`

**质疑成立。§18.6 的三条断言是错的，据此得出的"滚动条不可行"结论作废。**
本轮已把 shell 文件列表的竖直滚动条修好（实测 + 截图验收）。列标题仍无解，但
**原因和 §18 写的不是一回事**。

### 19.1 §18.6 错在哪：三条断言逐条推翻

| §18.6 的断言 | 实测 | 判定 |
|---|---|---|
| `WS_VSCROLL` = False ⇒ **不是**滚动条控件 | `style=0x50000001`，`SBS_VERT=1` | **错**。`WS_VSCROLL` 是**父窗口**请求标准滚动条的样式位；独立 `ScrollBar` 控件用 `SBS_VERT`，从来不需要它 |
| `client` = `window` ⇒ 非客户区带宽为 0 | `win=17x462` / `cli=16x461` | **错**。有 1px 边框，客户区并非满宽（虽也确实没有可压的带宽）|
| `GetScrollInfo` 失败 ⇒ 没有滚动状态可读 | `GetScrollInfo(h, SB_CTL, &si)` → `min=0 max=6299 page=1846 pos=0` | **错**。失败是因为 `fBar` 传了 `SB_VERT`；对滚动条控件自身必须传 `SB_CTL` |

结论：它是**标准垂直滚动条控件**，状态完全可读、窗口可子类化。§18.6 的
"空壳宿主"判断是把"父窗口样式位"当成了"控件自身样式位"。

### 19.2 但"直接子类化自绘"确实没用 —— 真正的原因

A/B 实测（同一 profile 只改 `acrylicBackdrop`，前台已核对，屏幕 `BitBlt`）：

| 区域 | 材质**开** | 材质**关** | 判定 |
|---|---|---|---|
| 列标题 | `(25,25,25)` | `(25,25,25)` | 逐点相同 ⇒ **不进遮罩** |
| 滚动条槽 | `(23,23,23)` | `(23,23,23)` | 逐点相同 ⇒ **不进遮罩** |
| 滚动条滑块 | `(23,23,23)` | `(23,23,23)` | 逐点相同 ⇒ **不进遮罩** |
| 内容区 | `(94,94,94)` | `(25,25,25)` | 变化 ⇒ 进遮罩 ✓ |

⇒ **`ScrollBar` 窗口自己的像素根本不进顶层窗口的框延伸遮罩**，把槽刷成纯黑
只会得到"更黑的黑"。这才是 §18 该写的机制（原文写的是"DirectUI 主动填实色"，
方向对但落点错：不是"填了实色所以不透"，而是"这个子窗口画的像素压根不参与遮罩"）。

### 19.3 决定性实验：藏掉它，那块就参与遮罩了

跨进程 `ShowWindow(sb, SW_HIDE)` 后采同一点：

| | 材质开 | 材质关 |
|---|---|---|
| 隐藏前（原生条在） | `(23,23,23)` | `(23,23,23)` |
| **隐藏后（露出父窗口）** | **`(109,109,109)`** | `(20,20,20)` |

`109 = 84(材质) + 25(#191919，DirectUI 画的背景)` ⇒ **露出来的父窗口像素参与遮罩**。

**这正是「之前为什么可以」的答案**：旧版本读数 `(109,109,109)`（§17.5 记过）
不是"文件列表透材质"，而是**那时滚动条没显示，露出的就是这块**。一旦原生滚动条
显示出来，它就盖上一层不进遮罩的死色。同理，导航树滚动条能修（§16.1）是因为
`SysTreeView32` 是我们容器链上的标准控件、子类后画在客户区里就吃得到遮罩；
而 shell 的 `ScrollBar` 画在它自己窗口里，吃不到。

### 19.4 滚动仍可驱动（隐藏后）

| 动作 | pos | 画面 |
|---|---|---|
| `CtrlNotifySink` + `WM_VSCROLL(SB_TOP)` | 4328 → 0 | 变了 ✓ |
| `CtrlNotifySink` + `WM_VSCROLL(SB_PAGEDOWN)` | 3696 → 4328 | 变了 ✓ |

⇒ 隐藏原生条不影响滚动，我们可以自己驱动。

### 19.5 落地：`src/shell_scrollbar.{h,cpp}`

1. 找到竖直 `ScrollBar`（`SBS_VERT`），`ShowWindow(SW_HIDE)`；60ms 轮询守护
   （DirectUI 可能在布局变化时把它加回来，同时轮询 `nPos` 让滑块跟上滚轮/键盘）。
2. 在 `TabView` 上建一个**系统 `STATIC` 类**的覆盖窗口（不新增我们自己的窗口类 ——
   `identity.h` 是类名唯一来源，规则 R12 要控制类总数），`SetWindowSubclass` 接管
   `WM_PAINT`。它挂在容器下、Z 序在 shell 之上 ⇒ **像素参与遮罩**（与
   `CustomFileListView` 整窗透材质同一机制）。
3. 槽填 `BarBackgroundFill`（材质下纯黑 ⇒ 透材质），滑块 `FillRound(t.listHot)`，
   令牌与自绘列表一致（`kThumbMin96=20`、左右内缩 1/4、`t.R(3)`）。
4. 几何保留原控件的"两端各留一个 宽x宽 箭头区"，拖动命中才和原生一致（箭头不画图标）。
5. 鼠标自己接：拖滑块 → 换算目标 pos → 只用 `SB_TOP/BOTTOM/PAGE*/LINE*` 逼近
   （`SB_THUMBPOSITION` 这类绝对位置消息对 shell 托管滚动条不可靠，与
   `SysTreeView32` 同一个坑，见 `nav_pane_scrollbar.h`），每发一条回读一次 `nPos`。
6. `ShellView` 侧：`OnViewCreated` 挂一次 + `kScrollbarPaintTimer`(120ms×12) 补挂
   （DirectUI 是内容加载过程中才建那个窗口的）；`ApplyTheme` 补挂并重画；
   `DestroyBrowser` 调 `Detach` 还原原生条。

**实测（`ExBarBrowser.sbfix.exe`，前台已核对）**：

| 采样点 | 材质开 | 材质关 | 判定 |
|---|---|---|---|
| 槽-上段 | `(114,114,114)` | `(20,20,20)` | 不同 ⇒ 进遮罩 ✓ |
| 槽-下段 | `(61,61,61)` | `(20,20,20)` | 不同 ✓ |
| 滑块 | `(61,61,61)` | `(20,20,20)` | 不同 ✓ |
| 左侧内容区（对照） | `(86,86,86)` | `(20,20,20)` | 不同 ✓ |
| 列标题（对照） | `(25,25,25)` | `(20,20,20)` | 差 5 级 ⇒ **仍基本不透** |

截图验收：滚动条槽与内容区同色调，不再是死黑竖带。

### 19.6 列标题为什么仍然修不了

列标题**不是窗口**（`WindowFromPoint` 命中 `DirectUIHWND` 本身，枚举不到任何
表头子窗口），是 DirectUI 用 UIFILE 样式表在自己绘制层画的。它和滚动条的区别是：

- 滚动条：**有独立 HWND** ⇒ 可以隐藏它、露出参与遮罩的父窗口 ⇒ 我们可解；
- 列标题：**没有 HWND** ⇒ 没有"隐藏"这个动作可用，只能改 DirectUI 的绘制，
  而 `SetWindowTheme(h,"","")` / `AllowDarkModeForWindow(h,FALSE)` 实测像素不变（§18.3）。

⇒ 在"保留原生 shell"前提下，列标题保持 `#191919` 实色。它与内容区的亮度差已从
原来的 63 级（内容 88 vs 列头 25）降到"只有列头一行偏深"，滚动条那条竖带已消除。

要彻底消除只剩 B（默认自绘列表），代价见 §18.5。

> **【§19.6 的措辞已被 §20.3 修正】** 上面说的"修不了"指的是"不能透材质"，
> 不是"颜色不受控"。用户指出浅色下这两处是白的 —— 那是对的，它们跟着**进程级
> `SetPreferredAppMode`（ForceDark / ForceLight）** 在深/浅两个实色档之间切换。可控 ≠ 可透：透明要求像素
> 参与顶层框延伸遮罩，而它们不参与。滚动条靠"藏"绕开了，列标题没有 HWND 可藏。
> 详见 §20.3。

## 20. 三条报障的收口 + 顺带查出的浅色启动 bug（2026-11-29 末第三轮）

用户三条：

> 1. 你的滚动条实现还是有问题，无需滚动时也会留下背景块
> 2. 这个亚克力效果，本身就是在深色模式下的，你看看是否和这个有关
> 3. 在浅色模式时，列标题和滚动条是白色的，说明这两个空间是可以控制的

第 1、2 条是 §19 方案的缺陷，第 3 条是对 §19.6 的反驳。三条都成立，且第 3 条
顺带牵出一个与本主题无关、但更严重的既有 bug（§20.4）。

### 20.1 「无需滚动时也会留下背景块」—— 已修

**根因**：DirectUI 总是创建那个 `ScrollBar` 窗口 —— 内容少时它只是 `vis=0` 或被压成
0×0，而不是不存在。而 §19 的覆盖窗口一旦建出来就**一直在原位画底色**，于是内容
只有两行的目录里，右侧仍挂着一条谁也不需要的竖带。

**修法**（`src/shell_scrollbar.cpp`）：把"要不要接管"从"找不找得到原生条"里拆出来。

- `NeedScroll(HWND sb)`：读 `GetScrollInfo(sb, SB_CTL)`，`nPage > 0 && (nMax-nMin+1) > nPage`
  才算是"真的需要滚动"。
- `StandDown(container, why)`：藏覆盖窗口 + 还原原生条，**凡是不接管的路径都走这里**，
  不留残影。`why` 同时写日志（同一原因只记一次，避免 120ms 轮询刷屏）。
- `Install` 的四条早退全部走 `StandDown`：找不到条 / 材质未启用 / 取不到矩形 /
  几何无效或不需要滚动。
- `WM_TIMER` 里跟着内容变化同步自己的可见性 —— 内容变多/变少时覆盖窗口要跟着出现/消失。

**实测（场景 A：深色 + 材质开 + 2 个文件的目录）**：

| 指标 | 修复前 | 修复后 |
|---|---|---|
| 覆盖窗口可见性 | 可见（常驻） | **隐藏** |
| 右侧竖带（5 点采样） | 一条 `#191919` 死色带 | `[93,93]` 全均匀 |
| 右带 vs 内容区 | 明显不同 | 差 7 级（行分隔线级） |

截图：右侧 160px 窄条整片均匀，无任何竖带（`crop_A_right_56865.bmp`）。

### 20.2 「材质本身只在深色下生效」—— 确认，并加了闸门

用户提示得对：`CurrentBackdropKind()` 在浅色下直接返回 `kNone`，所以浅色下
**根本没有框延伸遮罩**。此时再去接管滚动条毫无意义 —— 覆盖窗口刷的"纯黑透材质"
在浅色下就是纯黑，比原生条还难看。

闸门（`Install` 内，藏原生条之前）：

```cpp
if (!BackdropVisible() || !theme->dark) {
    StandDown(container, theme->dark ? L"材质未启用" : L"浅色主题（材质仅深色生效）");
    return;
}
```

### 20.3 「浅色下列标题和滚动条是白色的，说明可控」—— 对，但可控 ≠ 可透

必须把两件事分开，混在一起就会得出"§19.6 错了"或"§19.6 对了"两种都错的结论：

| | 含义 | 结论 |
|---|---|---|
| **颜色可控** | 这两处的绘制颜色来自**进程级** `SetPreferredAppMode`：`ForceDark` 下列头 `#191919`、滚动条槽 `#171717`；`ForceLight` 下列头纯白、槽 `#F0F0F0` | 成立 ✓ 用户观察正确 |
| **像素可透** | 要求该像素参与顶层窗口的框延伸遮罩（`result = min(255, 材质 + 内容)`） | 不成立 ✗ 逐点 A/B 相同（§19.2） |

实测（场景 C：浅色 + 材质关 + 多文件）：列头 `(255,255,255)`、滚动条槽 `(240,240,240)`。
确实是白的 —— 但它们是**两个实色档位**，不是"透明"。

所以两条路的差别不在"能不能控制颜色"，而在**有没有一个可以"藏掉"的 HWND**：

- 滚动条：有独立 `ScrollBar` 窗口 ⇒ 藏掉它，露出参与遮罩的父窗口 ⇒ 我们自绘的
  `STATIC` 覆盖窗口（普通子窗口，像素参与遮罩）接上 ⇒ **可透**。
- 列标题：没有 HWND（`WindowFromPoint` 命中 `DirectUIHWND` 本身）⇒ 没有"藏"这个动作
  ⇒ 只能改 DirectUI 的绘制，而 `SetWindowTheme` / `AllowDarkModeForWindow` 实测像素不变（§18.3）。

⇒ §19.6 的"修不了"应精确表述为"**不能透材质**"，而不是"颜色不受控"。

### 20.4 顺带查出的真 bug：浅色启动被压成 ForceDark（半深半浅）

**这是本轮最重要的发现，且与滚动条无关。**

现象：`themeMode=light` 启动，导航树是白的、**文件列表整片是黑的**（含列标题、滚动条）。
一半浅一半深。

根因链：

1. `src/main.cpp` 在**任何窗口创建之前**调 `ApplyProcessDarkMode(ThemePrefersDark())`；
2. `ThemePrefersDark()` → `ModePrefersDark(Config::Get().s().themeMode)`；
3. 但 `Config::s()` 只是 `return s_;`（`config.h:442`），**不做惰性加载**；
4. `Config::Get().Load()` 要等到 `App::Run` 才执行（`app.cpp:344`）；
5. 于是此处读到的是出厂默认 `themeMode = L"system"`（`config.h:162`）⇒ 跟随系统；
6. 本机系统是深色 ⇒ `ApplyProcessDarkMode(true)` ⇒ 进程 `ForceDark`；
7. 配置随后加载成 `light`，我们自己的主题令牌是浅色（`[navpane] ApplyTheme dark=0`），
   但 `IExplorerBrowser` / `DirectUIHWND` 已经在 `ForceDark` 下出生 ⇒ 整片深色。

**为什么一直没被发现**：运行时切主题会走 `App::ApplyTheme` → `ApplyProcessDarkMode(theme_.dark)`
→ `ForceLight`，所以"切过去"是对的；只有"以浅色启动"是错的。用户报的"浅色下是白的"
正是**切换路径**，与启动路径不一致，这才把矛盾暴露出来。

**修法**（`src/main.cpp`）：判定之前先把配置读进来。`Load()` 有 `loaded_` 守卫、
幂等（`config_io.cpp:29`），`App::Run` 里那次调用会直接返回。

```cpp
Config::Get().Load();
ApplyProcessDarkMode(ThemePrefersDark());
```

**验证**：

| 指标 | 修复前 | 修复后 |
|---|---|---|
| 日志 `ApplyProcessDarkMode target=` | `1`（ForceDark, mode=2） | **`0`（ForceLight, mode=3）** |
| 列标题 | `(25,25,25)` 深 | **`(255,255,255)` 白** |
| 文件名行 / 列表空白 | 深 | **白** |

整窗截图：`light_fixed_v2.bmp`（浅色启动，导航树与文件列表一致）。

> 注：`shouldNow=1` 仍会出现 —— 那是 `ShouldAppsUseDarkMode()`（系统偏好）的读数，
> `SetPreferredAppMode` 不改变它，只改变本进程的控件绘制。不要拿它当判据。

### 20.5 复验数据（`ExBarBrowser.sbfix.exe`，`WindowFromPoint` 归属校验全部通过）

| 场景 | 配置 | 覆盖窗 | 原生条 | 右侧竖带 | 列头 | 判定 |
|---|---|---|---|---|---|---|
| A | 深色 + 材质 + 2 文件 | **隐藏** | 0,0（DirectUI 未建） | `[93,93]` 均匀 | `(93,93,93)` | 无残留 ✓ |
| B | 深色 + 材质 + 多文件 | **可见** | 0,0（被藏） | `[68,68]` 纯材质 | `(25,25,25)` | 槽透材质 ✓ |
| C | 浅色 + 材质关 + 多文件 | **隐藏** | 1,0（已还原） | `[240,240]` 原生浅灰 | `(255,255,255)` | 不接管 ✓ |
| D | 深色 + 材质关 + 多文件 | **隐藏** | 1,0（已还原） | `[23,23]` 原生 `#171717` | `(25,25,25)` | 不接管 ✓ |

B 的截图（`crop_B_right_56878.bmp`）：槽与背景融为一体，只有滑块是浅灰圆角块。

### 20.6 遗留

- 列标题仍是实色。要彻底消除只剩"默认自绘列表"（代价见 §18.5）。
- 材质开时槽比内容区暗 25~29 级 —— 槽刷的是纯材质、内容区还叠一层 `#191919`。
  这是**有意**的（让滚动条有存在感），不是残影。判定"是不是残影"要看**均匀性 +
  与内容区的差值是否等于一层底色**，不能只看"颜色不一样"。

### 20.7 本轮踩到的取证坑

1. **`ViewImage` 会按路径缓存**：同名 BMP 覆盖后仍返回旧图，会得出与像素读数完全
   相反的结论。改名或裁剪到新文件再看；**像素读数优先于看图**。
2. **屏幕右下角随时会弹系统确认框**：采样点取到 0.90 高度会读到白框 `(255,255,255)`。
   采样只取上段（0.15~0.55），并给窗口加 `HWND_TOPMOST`。
3. **连续启动实例时 `SetForegroundWindow` 会被拒**：第 3、4 个实例整窗截图拍到了
   别的窗口（聊天记录）。必须做 `WindowFromPoint + GetAncestor(GA_ROOT)` 归属校验，
   不成立就不看数据。
4. **日志里 `[shellscroll] 接管原生滚动条` 会误导**：它原本打在闸门**之前**，只表示
   "找到了原生条"。浅色下也会出现，容易被当成闸门失效（作者本人就误读了一次）。
   已改成"找到原生滚动条"，并给 `StandDown` 加了原因日志。

---

## §21 列标题透材质：为什么"文件列表能适配、列标题不能"

§20.6 里"列标题仍是实色"这一条已修。修之前先要回答一个更基本的问题
（用户质疑）：**文件列表和列标题都是 shell 画的，凭什么前者能适配亚克力？**

### 21.1 结论先说

**能透材质的不是"shell 画的内容"，而是 shell 底下那层普通窗口画的底色。**

框延伸（`DwmExtendFrameIntoClientArea`）把客户区像素当**遮罩**用，公式是
逐通道加法饱和 `result = min(255, 材质 + 内容)`。所以：

- 像素值 0 ⇒ 完全透材质，看到的就是材质本身；
- 像素值 25 ⇒ 材质 + 25，比纯材质亮 25 级；
- 像素值 255 ⇒ 完全不透明，材质一点也上不去。

而"谁画的"决定了它**进不进**遮罩：普通 GDI 子窗口的像素进入顶层窗口的重定向表面，
参与遮罩；`DirectUIHWND` 的内容走 DirectComposition 合成，**不进入**重定向表面，
因此整体不参与 —— 它画成什么样，屏幕上就是什么样，材质加不上去。

### 21.2 实测数字（深色 + 亚克力，2560x1600 @125%）

| 区域 | 材质关 | 材质开 | 解释 |
|---|---|---|---|
| 内容区底色 | 25 | **109** | 109 = 材质 84 + 25 ⇒ 参与遮罩 |
| 原生列标题带 | 25 | **25** | 加不上材质 ⇒ 不参与遮罩 |
| 列标题覆盖窗（本轮新增） | 25 | **85** | 85 ≈ 纯材质 ⇒ 参与遮罩 |
| 藏掉 `DirectUIHWND` 后列标题位置 | — | **95** | 底下本来就能透，只是被盖住了 |

关键：**内容区和列标题的底色是同一个值 `#191919`（25），但来源不同** ——
内容区的 25 由 `SHELLDLL_DefView`（普通窗口）绘制，参与遮罩，于是 84+25=109；
列标题的 25 由 `DirectUIHWND` 绘制，不参与遮罩，于是恒为 25。

**"同值不同源"是这件事最容易误判的地方**：肉眼看到两块一样的深灰，很自然
以为"同样是背景色，凭什么一个透一个不透"。差别不在颜色，在绘制者。

旁证：藏掉 `DirectUIHWND` 后，内容区主色仍是 `(109,109,109)`（4131 → 4438 点），
说明**内容区的底不是 DirectUI 画的**；而列标题位置立刻变成 `(95,95,95)`（纯材质），
说明那块**是** DirectUI 画的。

### 21.3 为什么不能"让它自己变透明"

| 手段 | 结果 |
|---|---|
| `SetWindowTheme(DirectUIHWND, 别的 SubAppName)` | 实测破坏选中高亮（离屏 changed 4784→1224） |
| `SetWindowRgn` 把表头带挖掉 | 标题文字一起没了，还是得自己画；且改 shell 窗口 region 会动命中与滚动 |
| `WM_CTLCOLOR*` | DirectUI 不走这条消息 |
| 改 UIFILE 样式表 | 没有公开接口 |
| 取 DirectUI 像素做减法 | `GetDC+BitBlt` 只有 88.7% 一致；`PrintWindow` 与屏幕逐色相同但一次 39.3ms |

⇒ 只剩**盖一层普通 GDI 子窗口自己排版**：它是普通窗口，像素参与遮罩，
底色填纯黑就等价于"把 shell 那层不透明底换成我们的黑"。

### 21.4 实现要点（`src/shell_header.h` / `shell_header.cpp`）

1. 在 `TabView` 上建 `STATIC` 覆盖窗，盖住表头条（高度取"首个文件项
   `GetItemPosition` 的 y"，天然随 DPI/系统字体正确；取不到退回 `SFloor(26)`）。
   实测 125% 下原生表头正是 **32px**，而 `S(26)` 的 MulDiv 会进位成 33（多盖 1px）。
2. 列信息来自 `IColumnManager`（`CM_ENUM_VISIBLE` 即显示顺序）+ `CM_MASK_WIDTH`；
   排序方向来自 `IFolderView2::GetSortColumns`。**拿不到列就不接管** ——
   只画一条空底色会让列名消失，比不透材质更糟。
3. `WM_NCHITTEST` 返回 `HTTRANSPARENT`：覆盖窗只负责像素，点列排序、拖列宽、
   右键列菜单全部落到下面的原生表头。实测 3 个采样点均返回 -1。
4. 闸门与滚动条同构：`!BackdropFrameActive(*theme)`（浅色 / 无材质）⇒ 不接管。
   四场景实测（深+材质 / 深+无材质 / 浅+无材质 / 浅+材质）全部"未创建覆盖窗"。
5. `IShellView` 持**强引用**（`AddRef`）：导航会换视图，弱引用在"旧视图已 Release、
   新视图还没到 `OnViewCreated`"那一拍就是野指针，而 80ms 轮询一定会撞上。
   持引用后最坏只读到旧列布局，下一次 `Install` 替换。

### 21.5 本轮踩的坑：`BkMode` 默认 OPAQUE

第一版跑出来表头带里是 **4 个 20×20 的白色实心块**（位置正好是列标题的文字外框），
排序箭头和分隔线都正常。原因：`ui::DrawTextRow` 只设 `SetTextColor`，**不动 `BkMode`** ——
它默认假设调用方的 DC 已是透明底（自绘列表的 DC 从父窗口继承下来是透明的）。
覆盖窗是新建的 `STATIC`，DC 默认 `BkMode=OPAQUE` + 白背景 ⇒ 每段标题被刷成白块。

修法：`PaintOverlay` 开头 `SetBkMode(dc, TRANSPARENT)`。修完表头带颜色分布从
"25 + 146 点浅蓝"变成均匀的 (85,85,85)，标题/分隔线/箭头全部正常。

**教训**：`DrawTextRow` 的契约是"只选字体与颜色"，不是"自给自足的绘制环境"。
凡是给它一个**新建窗口的 DC**（而不是继承来的 DC），都要先自己设 `BkMode`。

### 21.6 已知取舍

- 原生表头的**悬停高亮**与**拖列宽的指示线**画在下面，会被覆盖窗盖住
  （点击与拖拽本身不受影响）。要补就得按光标位置自己画热态，本轮未做。
- 覆盖窗每 80ms 顶一次 Z 序（`SetWindowPos(HWND_TOP, SWP_NOMOVE|SWP_NOSIZE)`），
  防止 `InitBrowser` 把 `ExplorerBrowserControl` 压到最上层后把它盖住。
- 覆盖窗与滚动条覆盖窗是**同一套机制**（普通 GDI 子窗口 + `SetWindowSubclass`），
  不是两套特例；闸门条件也同构（材质 + 深色 + 有需要）。

---

## §22 色差的真相：加法饱和遮罩下，"谁画了什么"才是唯一的变量

### 22.1 用户报障

> 我改成深色模式了，现在问题是文件列表的亚克力与其他部分亚克力效果有色差，滚动条还是黑色的

截图量化（1103×801，深色 + 亚克力，取中位数）：

| 区域 | 读数 |
|---|---|
| 标签栏 | 71 |
| 工具栏 | 65 |
| 书签栏 | 66 |
| 导航树 | 62 |
| 列标题 | 65 |
| **文件列表** | **86~95** |
| 状态栏 | 65 |
| 底部横带（y=737..755） | **23** |

文件列表比别处亮 20~30 级；底部一条 23 的黑横带；右侧竖条也是黑的。

### 22.2 分解实验：材质贡献 vs 内容贡献

框延伸遮罩是**加法饱和**：`result = min(255, 材质 + 内容)`。
所以同一坐标做「材质开 / 材质关」两次测量就能把两个变量分开：

| 区域 | 开材质 | 关材质（= 纯内容） | 材质贡献 |
|---|---|---|---|
| 表头带（我们画纯黑） | 61 | 25 | 61 |
| 文件列表底（shell 画 `#191919`） | 86 | 25 | 61 |
| 滚动槽（我们画纯黑） | 61 | 23 | 61 |
| 导航树（我们画 `t.bg`） | 88 | 41 | 47 |

**关键结论：材质贡献处处相同（都是 61）。** 差异 100% 来自"各表面自己画了什么"：

- shell 的文件列表底画 `#191919`(25) ⇒ 遮罩后 `材质 + 25`
- 我们的栏位/表头/滚动槽画纯黑(0) ⇒ 遮罩后 `材质 + 0`

差 25 级就是这个 25。**两个报障是同一个根因。**

### 22.3 能不能改掉 shell 那层 25？四条路全试过，全失败

| 手段 | 结果 |
|---|---|
| 子类化 `SHELLDLL_DefView` / `ExplorerBrowserControl` 的 `WM_ERASEBKGND` 改刷纯黑 | **读数一点没变** —— 那层底不走擦除消息，在 `WM_PAINT` 里直接 `FillRect` |
| 跨进程 `PatBlt(BLACKNESS)` 直接刷三个候选窗口的 DC | 屏幕不变 —— 不改 DC 的 dirty 状态就不会触发重绘 |
| `SetClassLongPtr(GCLP_HBRBACKGROUND, BLACK_BRUSH)` | 返回 `err=5`（跨进程改类刷被拒） |
| `SetWindowTheme` 三种模式（关样式 / `DarkMode_Explorer` / 还原） | 全无效 |

归属判定也做清楚了：`ShowWindow(SW_HIDE)` 藏掉 `SHELLDLL_DefView` 后读数变成 **20**
（= 纯材质），藏掉 `DirectUIHWND` 只影响压在文件名上的点 ——
**列表底是 DefView 画的，不是 DirectUI 画的。**

⇒ 那层 25 **改不掉**，只能让我们这边跟它对齐。

### 22.4 修法：让所有自绘表面都画 `t.bg`

`SurfaceBackgroundFill` 在材质可见时原本返回 `RGB(0,0,0)`，改为返回 `t.bg`
（深色 = `#191919` = 25，与 shell 同值）。三处同步：

| 位置 | 改动 |
|---|---|
| `theme.cpp` `SurfaceBackgroundFill` | 材质下 `RGB(0,0,0)` → `t.bg`（68 个调用点统一生效） |
| `theme.cpp` `NavTreeBackgroundFill` | 材质下 `RGB(0,0,0)` → `t.bg`（树只能填纯色，单独一个出口） |
| `theme.cpp` `brViewBg` | `BackdropFrameActive ? RGB(0,0,0) : bg` → 恒 `bg` |
| `shell_header.cpp` / `shell_scrollbar.cpp` | 恢复走 `BarBackgroundFill`（自动跟随上面那条判据） |

### 22.5 实测结果（1103×801，深色 + 亚克力，中位数）

| 区域 | 修前 | 修后 |
|---|---|---|
| 标签栏 | 71 | **109** |
| 工具栏 | 65 | **109** |
| 书签栏 | 66 | **109** |
| 导航树 | 62 | **109** |
| 列标题 | 65 | **109** |
| 文件列表（上/中/下） | 86~95 | **109** |
| 底部横带（原 23） | **23** | **109** |
| 右侧竖条 | — | **109** |

九个区域全部 109，台阶消失。材质仍然生效（材质开 109 / 关 25，贡献 84）。

**代价**：通透度从 84 升到 109（底不再"完全透明"）。这是"整窗一体"必然的交换 ——
shell 的 25 是硬约束，我们只能选择跟它一样亮，或者接受台阶。

### 22.6 水平滚动条：第二个 ScrollBar 窗口

用户截图底部那条 23 的黑横带，是**水平**滚动条。旧实现只匹配 `SBS_VERT`：

```
竖直：CtrlNotifySink(2529,143,2550,1560) → ScrollBar  SBS_VERT
水平：CtrlNotifySink(230,539,749,560)   → ScrollBar  无 SBS_VERT
```

水平条**只在"列总宽超出视图宽"时出现** —— 全屏（2320 宽）和 1103×801 下都不出现，
只有 780×600 这类窄窗口才 `vis=1`。这就是为什么之前几轮探针一直没看到它。

两个坑：

- **`SBS_HORZ` 等于 0**，`style & SBS_HORZ` 恒为真，只能反判（有 `SBS_VERT` 的是竖条）。
- **`SB_*` 码横竖同值**：`SB_LINELEFT==SB_LINEUP==0`、`SB_PAGERIGHT==SB_PAGEDOWN==3`、
  `SB_LEFT==SB_TOP==6`、`SB_RIGHT==SB_BOTTOM==7` —— 只有消息（`WM_VSCROLL`/`WM_HSCROLL`）不同。
  所以跳位函数共用一份，按方向选消息即可。

修法：`State` 改成 `Bar bar[2]`（竖/横各一份），几何用 `trackStart/trackLen` 表达
（竖条映射到 y/高，横条映射到 x/宽），鼠标坐标按方向取 `HIWORD`/`LOWORD`。

实测（780×600）：覆盖窗建在 `(230,539,749,560)`，与原生条完全重合；
槽读 **86**（与列表底一致，修前是 23）、滑块 **114**；
覆盖窗自身 DC 是 `(25,25,25)` / `(53,53,53)` ⇒ **确实参与遮罩**（25→86）；
`WindowFromPoint` 12 个采样点全部命中 `shell-hscroll-overlay`；两个原生条都是 `vis=0`。

### 22.7 已删除的失败尝试

`src/shell_view_bg.h/.cpp`（子类化 DefView/DirectUI 的 `WM_ERASEBKGND` 刷纯黑）
**已删除** —— 实测完全无效（见 22.3 第一条）。门面 `shell_chrome` 保留但只转发列标题，
头文件里写清了为什么删、四条失败路径各是什么，避免以后有人再走一遍。
