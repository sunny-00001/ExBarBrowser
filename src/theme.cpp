#include "theme.h"

#include "config.h"       // ThemePrefersDark：深浅色档位的唯一判据来源
#include "log.h"          // ApplyProcessDarkMode 诊断
#include "ui_palette.h"

namespace {

HMODULE UxTheme() {
    static HMODULE m = LoadLibraryW(L"uxtheme.dll");
    return m;
}

// ordinal 135: SetPreferredAppMode(int) 0=Default 1=AllowDark 2=ForceDark 3=ForceLight
int(WINAPI*PreferredMode())(int) {
    static auto fn = reinterpret_cast<int(WINAPI*)(int)>(
        GetProcAddress(UxTheme(), MAKEINTRESOURCEA(135)));
    return fn;
}

// ordinal 133: AllowDarkModeForWindow(HWND, BOOL)
BOOL(WINAPI*AllowDark())(HWND, BOOL) {
    static auto fn = reinterpret_cast<BOOL(WINAPI*)(HWND, BOOL)>(
        GetProcAddress(UxTheme(), MAKEINTRESOURCEA(133)));
    return fn;
}


// ordinal 132: ShouldAppsUseDarkMode() —— 诊断用。
bool(WINAPI*ShouldAppsUseDarkMode())() {
    static auto fn = reinterpret_cast<bool(WINAPI*)()>(
        GetProcAddress(UxTheme(), MAKEINTRESOURCEA(132)));
    return fn;
}

// ordinal 104: RefreshImmersiveColorPolicyState() —— 让 uxtheme 重取当前进程模式。
// 实测 ForceDark 之后再改回浅色，只调 135 不够，新 EBC 仍按深色建。
void(WINAPI*RefreshImmersiveColorPolicyState())() {
    static auto fn = reinterpret_cast<void(WINAPI*)()>(
        GetProcAddress(UxTheme(), MAKEINTRESOURCEA(104)));
    return fn;
}

// ordinal 136: FlushMenuThemes()。菜单/控件主题缓存与颜色策略一起刷。
void(WINAPI*FlushMenuThemes())() {
    static auto fn = reinterpret_cast<void(WINAPI*)()>(
        GetProcAddress(UxTheme(), MAKEINTRESOURCEA(136)));
    return fn;
}

// 不在运行时广播 WM_SETTINGCHANGE("ImmersiveColorSet")：
// HWND_BROADCAST 会逐个等所有顶层窗口，实测每次 2.7~3.5s，是主题切换的
// 主要延迟。真正的修复是"先拆 EBC 再切模式最后重建"（见 app_layout.cpp），
// 旧 DirectUI 不存在时 shell 不需要这条通知；各控件也已有 ReloadTheme。

}  // namespace

void ApplyProcessDarkMode(bool dark) {
    // ordinal 135: SetPreferredAppMode(int) 0=Default 1=AllowDark 2=ForceDark 3=ForceLight
    //
    // 【切换顺序比模式值本身更关键】早期实现是"先切进程模式，再拆 EBC"：
    // 切到浅色时旧 DirectUI 深色窗口还活着，shell 会按它们的颜色策略创建
    // 新 EBC，于是文件区粘在深色（用户报的"只有双栏不变，必须重启"）。
    // 现在 App::ApplyTheme 先让所有 ShellView 拆掉浏览器，再调用这里，最后
    // 重建；因此这里只负责把进程模式明确压到目标档位。
    if (auto fn = PreferredMode()) {
        const int mode = dark ? 2 : 3;  // 2=ForceDark, 3=ForceLight
        const int prev = fn(mode);
        LogDbg(L"[theme] ApplyProcessDarkMode pid=%lu target=%d mode=%d prevMode=%d shouldNow=%d",
               GetCurrentProcessId(), dark ? 1 : 0, mode, prev,
               ShouldAppsUseDarkMode() ? 1 : 0);
    }
    if (auto refresh = RefreshImmersiveColorPolicyState()) refresh();
    if (auto flush = FlushMenuThemes()) flush();
}

void AllowDarkForWindow(HWND hwnd, bool dark) {
    if (!hwnd) return;
    if (auto fn = AllowDark()) fn(hwnd, dark ? TRUE : FALSE);
}

// 档位 -> 深浅色（见 theme.h：三处调用点共用的唯一判据）。
bool ModePrefersDark(const std::wstring& mode) {
    if (mode == thememode::kDark) return true;
    if (mode == thememode::kLight) return false;
    // system（含认不出的值）：跟随系统。认不出时不静默固定某一档 ——
    // 配置被手改坏时，"跟随系统"是最不可能让人以为程序坏了的行为。
    return SystemIsDark();
}

bool ThemePrefersDark() { return ModePrefersDark(Config::Get().s().themeMode); }

BackdropKind CurrentBackdropKind() {
    // 【只剩亚克力一档 + 布尔开关】云母与云母（浓）先后下线，材质收成
    // "要不要亚克力"这一个勾选框（config.h 的 acrylicBackdrop，出厂 false）。
    if (!Config::Get().s().acrylicBackdrop) return BackdropKind::kNone;
    // 【浅色主题不启用材质】在这里挡掉而不是只挡 SurfaceBackgroundFill：
    // ApplyBackdrop 的调用点有十几处（含标题栏、各类弹层），若只在"客户区底色"
    // 那一层判浅色，浅色下会变成"标题栏有材质、客户区没有"的半吊子状态 ——
    // 用户看到的是"只有标题栏变了"，比完全不开更难解释。
    // 平台原因：浅色材质 243 ⇒ 框延伸动态范围只有 12 级，深色文字必被洗没。
    if (!ThemePrefersDark()) return BackdropKind::kNone;
    return BackdropKind::kAcrylic;
}

bool BackdropVisible() {
    // 深浅色已在 CurrentBackdropKind 里排除，这里只判"系统能不能画"。
    return CurrentBackdropKind() != BackdropKind::kNone && BackdropSupported() &&
           !HighContrastActive();
}

// 自绘栏位（标签/导航/书签/状态栏/缩放滑块）的底色。
//
// 【两条路线，出口不同】
//  ① 框延伸路线（DwmExtendFrameIntoClientArea）：延伸区的客户区像素是**遮罩**
//     而不是颜色。实测公式（逐通道）：
//         result = min(255, 材质 + 内容)
//     由此：黑(0,0,0) = 完全透明（透出材质）；白(255,255,255) = 完全不透明。
//     栏位刷纯黑 ⇒ 材质透出栏位背景；栏位里的文字/图标照常画在黑底上。
//     **这条路只有深色主题能用**：同一公式意味着内容只能比材质更亮才看得见。
//       深色材质 32  -> 动态范围 223 级，白字对比度接近 14:1（实测）；
//       浅色材质 243 -> 动态范围只有 12 级，深色文字必被洗没（实测被映射到
//       208 而底是 255，几乎不可见）。这是平台层限制，不是"没做"。
//
//  ② DirectComposition 宿主材质（host_backdrop.cpp）：材质**能挂上**
//     （实测日志 "MATERIAL ATTACHED"，且属性 17 = 宿主材质硬开关已设）。
//     但**客户区里看不到它**：主窗口带 WS_CLIPCHILDREN，GDI 子窗口在 DC tree
//     **之上**（探针 probe_dc_gdi 的 clip=1 组：绿色子窗口读数 00c800 精确；
//     clip=0 组同一子窗口变成 f8f8f8 被盖住）。而 GDI 子窗口即使**完全不填底**
//     也不透底 —— 它有自己的 redirection surface，未绘制的像素读出来是白
//     （同一探针的 clear_child）。所以"材质挂在窗口上"与"栏位看得见材质"
//     是两件事：只要那一块是 GDI 子窗口，材质就出不来。
//     ⇒ 客户区材质只能靠 ① 的框延伸，别想绕过（让内容进 DC child visual
//     等于重写整个 chrome，不做）。
//
// 【浅色主题没有材质】① 与 ② 都在浅色下失效（① 文字被洗没、② 被 GDI 挡住），
// 曾经补过一条 ③ 自绘近似（backdrop_paint.cpp：取壁纸 -> 缩略 -> 叠锚色），
// 现已**整条删除**：它不随窗口位置、不采样身后窗口，本质是"壁纸纹理 + 一个
// 锚色"，与真材质并排时看得出两回事，浅色下动态范围又只有 12 级 —— 观感上限
// 太低，不如不做。⇒ CurrentBackdropKind() 里直接排除浅色。
//
// 【为什么两条路线不叠加】① 的遮罩公式会把子窗口内容与材质做重映射，
// ② 是整窗 alpha 合成；同时开会互相干扰（实测深色主题下 ② 单独就够，
// ① 与 ② 同开会看到 ① 的黑底把材质盖回去）。
//
// 【与 BarBackgroundFill 的关系】栏位底色是"材质是否可见"的唯一判据出口，
// 五根栏一律调它，不要各自判断。
//
// 【材质下返回 t.bg 而不是纯黑 —— 2026-11-29 定案，别改回去】
// 框延伸遮罩是**加法饱和**：result = min(255, 材质 + 内容)。实测材质强度
// 处处相同（同一帧都是 84），所以"谁亮"完全取决于**各表面自己画了什么**：
//     文件列表底（shell 画的 #191919 = 25）  ⇒ 84 + 25 = 109
//     我们栏位（纯黑 = 0）                  ⇒ 84 +  0 =  84
// 差 25 级 ⇒ 用户报的"文件列表的亚克力与其他部分有色差"。
//
// 为什么不把 shell 那层 25 改掉（四条路全试过，全失败）：
//   1. 子类化 SHELLDLL_DefView / ExplorerBrowserControl 的 WM_ERASEBKGND
//      → 读数一点没变（那层底不走擦除消息，在 WM_PAINT 里直接 FillRect）；
//   2. 跨进程 PatBlt(BLACKNESS) 直接刷三个候选窗口的 DC → 屏幕不变
//      （不改 DC 的 dirty 状态就不会触发重绘）；
//   3. SetClassLongPtr(GCLP_HBRBACKGROUND) → err=5（跨进程改类刷被拒）；
//   4. SetWindowTheme 三种模式（关样式 / DarkMode_Explorer / 还原）→ 全无效。
// ⇒ 那层 25 改不掉，只能让**我们这边**跟它对齐：材质下返回 `t.bg`
//   （深色 = #191919 = 25，与 shell 同值）。
//
// 代价：通透度从 84 降到 109（材质仍在，只是底不再"完全透明"）。
// 收益：整窗浑然一体 —— 栏位 / 列标题 / 滚动条 / 文件列表全是 109。
// 浅色不受影响（浅色没有材质，本来就走 opaque）。
COLORREF SurfaceBackgroundFill(const Theme& t, COLORREF opaque) {
    // 材质可见 ⇒ 一定是深色 + 框延伸（CurrentBackdropKind 已排除浅色）。
    // 填 `t.bg`：与 shell 文件列表底同值，遮罩后两边才一样亮（见上）。
    if (!BackdropVisible()) return opaque;
    return t.bg;
}
COLORREF BarBackgroundFill(const Theme& t) {
    return SurfaceBackgroundFill(t, t.bg);
}

// 框延伸路线是否生效（见 theme.h）。判据只有一处，别处都调它。
// 材质可见本身就意味着深色，这里再与 t.dark 取一次与是给"主题刚切换、配置还没
// 重读"的瞬间兜底：那一帧 BackdropVisible() 可能已按新配置为真，而 t 还是旧值。
bool BackdropFrameActive(const Theme& t) {
    return BackdropVisible() && t.dark;
}

// 导航树的背景色（见 theme.h）。
//
// 【深色为什么是纯黑】框延伸区的客户区像素是**遮罩**而不是颜色：
// result = min(255, 材质 + 内容)（逐通道）⇒ 黑 = 完全透明（透出材质）。
// 树的背景色是我们自己设的（TVM_SETBKCOLOR），刷黑 ⇒ 材质从树的背景透出来。
// 文字色不动：白字压在 ~84 的亚克力底上约 3:1（实测），够看但不算高对比 ——
// 这是"亚克力可选、默认关"的另一半理由。
//
// 【浅色为什么没有材质】浅色主题不做框延伸（材质很亮，深色文字必被洗没），
// 自绘近似路径也已整条删除 ⇒ 树照常填 t.bg。曾经这里要取"材质在该位置的色"
// （backdrop::MaterialColorAt）来对齐相邻栏位的纹理切片，现在没有纹理要对齐了。
// 顺带记一条平台事实：TVM_SETBKCOLOR 传 CLR_NONE **不会**变透明（仍填白），
// 所以树永远是纯色，做不到纹理 —— 这也是当初需要 MaterialColorAt 的原因。
//
// 【为什么不写在 nav_pane 里】"材质可见没有"有两个出口（BackdropVisible 与
// BackdropFrameActive），写在那边就得再抄一遍判据 —— 两套真相迟早分叉。
COLORREF NavTreeBackgroundFill(const Theme& t, HWND owner) {
    (void)owner;
    // 与 SurfaceBackgroundFill 同源（2026-11-29）：材质下也填 `t.bg` 而不是纯黑，
    // 否则导航树比文件列表暗 25 级。推导与四条失败路径见 SurfaceBackgroundFill。
    return t.bg;
}

// 色值全部来自本机实测（ExBar 换栈阶段的教训：不能抄标准值）：
//   深色文件区 #141414、工具栏 #1e1e1e；浅色文件区 #ffffff、工具栏 #f3f3f3。
void Theme::Init(HWND hwnd, int dpiOverride, bool skipFonts) {
    dpi = dpiOverride > 0 ? dpiOverride : (hwnd ? DpiOf(hwnd) : 96);
    // 深浅色由配置档位决定（system / dark / light）：以前只有 SystemIsDark()，
    // 于是"晚上想用深色"必须把整个 Windows 一起调。
    dark = ThemePrefersDark();
    // 圆角总开关：与深浅色一样是偏好，由 Config 持有；Theme 只在 Reload 时
    // 取一次快照，绘制处一律走 R()/radius*()，开关关掉时半径全部归零。
    rounded = Config::Get().s().roundedCorners;

    const UiPalette& T = PaletteFor(dark);
    // 深色/浅色的视图底与工具栏底也来自 UiPalette —— 色值单一来源，
    // 不在 Theme 里写第二份 RGB（2026-11-21 收编；此前这里硬编码且浅色
    // 取 GetSysColor(COLOR_WINDOW)=纯白，与注释实测的 #f3f3f3 不符）。
    bg = T.viewBg;
    // 所有自绘栏（标签/导航/书签/状态栏）的底 = Shell 文件列表的底 = viewBg。
    // 以前这里取 T.bar（浅 #f3f3f3 / 深 #1e1e1e），与文件列表不同色 —— 深浅两套
    // 下都能看到一条明显的色差分界。底不该有第二来源，直接复用 viewBg。
    // 独立的 bar / barAlt 令牌已删除（barAlt 曾与 editBg 恒等，只多一个名字）：
    // 栏位底统一走 BarBackgroundFill，输入框底统一走 editBg。
    // 标签激活态不靠底色区分：brBg 同为 viewBg，靠通栏 accent 色条 + text/sub 文字色差。
    // 其余令牌一律取 UiPalette，禁止自造
    hover = T.hover;
    line = T.separator;
    navSep = T.navSep;   // 导航树分组线（explorer 实测 0x383838，与 separator 不同档）
    paneSep = T.paneSep; // 与 Shell 视图边框同色（AI 面板左边缘等"贴着视图的分界线"用）
    text = T.text;
    sub = T.dimText;
    inert = T.inert;
    accent = T.accent;
    pressed = T.pressed;
    disabled = T.disabled;
    chevron = T.chevron;
    editBg = T.editBg;
    editBorder = T.editBorder;
    listBg = T.listBg;
    listHot = T.listHotBg;
    listSel = T.listSelBg;
    // 表头列悬停底：深浅两档的取舍（浅淡蓝 / 深灰）已经在调色板里定好，
    // 绘制层不再写 `dark ? listHot : listSel`。
    headerHover = T.headerHover;
    selSolid = T.selSolidBg;
    selSolidFg = T.selSolidFg;
    panelBorder = T.panelBorder;
    // 非激活标签底（斜切标签样式用）：与其它令牌同源，不在 Theme 里写 RGB。
    tabFill = T.tabFill;
    // 设置对话框的四档底（说明面板 / 页签选中 / 当前行 / 行悬停）。
    panelBg = T.panelBg;
    softSel = T.softSel;
    wash = T.wash;
    rowHover = T.rowHover;
    danger = T.danger;

    brBg = CreateSolidBrush(bg);
    brHover = CreateSolidBrush(hover);
    brPressed = CreateSolidBrush(pressed);
    brEdit = CreateSolidBrush(editBg);
    brList = CreateSolidBrush(listBg);
    brListHot = CreateSolidBrush(listHot);
    brListSel = CreateSolidBrush(listSel);
    brSelSolid = CreateSolidBrush(selSolid);
    brAccent = CreateSolidBrush(accent);
    // 视图区容器窗口类的背景刷：独立于 brBg，避免 GCLP_HBRBACKGROUND 指向
    // 一个随 Reload 被删的对象（曾经就是"切主题瞬间闪白框"的成因）。
    // 【深色+材质刷纯黑】配合框延伸的遮罩语义透出真 DWM 材质（见 common.h）；
    // 此前一直刷实色 bg，是"全客户区透材质"定案下漏改的容器。cover 带复用
    // 这个刷子盖 Shell 边框，刷黑仍在框外——cover 在上层，边框像素不参与合成。
    // 【与 SurfaceBackgroundFill 同源】材质下也用 `bg`（= #191919）而不是纯黑，
    // 否则 ViewArea 比文件列表暗 25 级（见 SurfaceBackgroundFill 的推导）。
    brViewBg = CreateSolidBrush(bg);

    // 字体只跟 DPI 与系统消息字体有关，与深/浅色无关。切主题时 DPI 没变，
    // 保留原句柄可避免每次 WM_SETFONT 触发 SHAutoComplete 重建（见 Reload）。
    if (skipFonts) return;

    // 正文/加粗：系统 message font（中文 = Microsoft YaHei UI），与 mod 同源。
    // 字形不再自持 HFONT —— 一律走 ui::DrawGlyph 的字体池。
    LOGFONTW lf{};
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
        lf = ncm.lfMessageFont;
    lf.lfHeight = -MulDiv(9, dpi, 72);
    lf.lfWeight = FW_NORMAL;
    lf.lfQuality = CLEARTYPE_QUALITY;
    if (lf.lfFaceName[0] == 0) lstrcpynW(lf.lfFaceName, L"Segoe UI", LF_FACESIZE);
    font = CreateFontIndirectW(&lf);
    lf.lfWeight = FW_SEMIBOLD;
    fontBold = CreateFontIndirectW(&lf);
    // 幽灵面包屑用同一号字的斜体（Opus「使用斜体绘制虚影组件」）。
    // 必须把 lfWeight 改回 FW_NORMAL、并在建完后把 lfItalic 复位 ——
    // 下面 lfMono = lf 会继承这两个字段，漏复位会让整列等宽字变成粗斜体。
    lf.lfWeight = FW_NORMAL;
    lf.lfItalic = TRUE;
    fontItalic = CreateFontIndirectW(&lf);
    lf.lfItalic = FALSE;
    // 等宽：Consolas 优先（Windows 自带），GDI 找不到时自动回落不影响排版。
    // 列表用与正文同号，输入区缓冲大一号 —— 与参考 mod 的 SeqFontSeq/SeqFontBuf 同口径。
    LOGFONTW lfMono = lf;
    lfMono.lfWeight = FW_NORMAL;
    lfMono.lfFaceName[0] = 0;
    lstrcpynW(lfMono.lfFaceName, L"Consolas", LF_FACESIZE);
    // 等宽用**像素**高度（13/14），不用磅值：磅值换算出来是 12px，
    // 而等宽字符宽要按 13px 算才与参考 mod 的列位一致（原版 SeqFontSeq = SX(13)）。
    lfMono.lfHeight = -MulDiv(13, dpi, 96);
    fontMono = CreateFontIndirectW(&lfMono);
    lfMono.lfHeight = -MulDiv(14, dpi, 96);
    fontMonoBig = CreateFontIndirectW(&lfMono);
    // 只有真正新建了字体才进代次。skipFonts 分支在前面已 return，切主题不会走到这里。
    ++fontGeneration;
}

void Theme::ApplyToViewArea(HWND area) {
    if (!area) return;
    viewArea_ = area;   // 记住它：Shutdown 删 brViewBg 前要先摘掉类背景刷
    SetClassLongPtrW(area, GCLP_HBRBACKGROUND, reinterpret_cast<LONG_PTR>(brViewBg));
}

void Theme::Shutdown(bool keepFonts) {
    if (brBg) DeleteObject(brBg);
    if (brHover) DeleteObject(brHover);
    if (brPressed) DeleteObject(brPressed);
    if (brEdit) DeleteObject(brEdit);
    if (brList) DeleteObject(brList);
    if (brListHot) DeleteObject(brListHot);
    if (brListSel) DeleteObject(brListSel);
    if (brSelSolid) DeleteObject(brSelSolid);
    if (brAccent) DeleteObject(brAccent);
    // 【删 brViewBg 之前必须把窗口类的背景刷摘掉】ApplyToViewArea 把它挂到了
    // kViewAreaClass 的 GCLP_HBRBACKGROUND 上。类里的句柄比 Theme 对象活得久：
    // 这里删完、ApplyToViewArea 还没被重新调用之前，任何 WM_ERASEBKGND 走到
    // DefWindowProc 都会拿一个已删除（可能已被复用）的 HBRUSH 去填充。
    // Reload 的顺序是 Shutdown → Init → 调用方 ApplyToViewArea，中间这段就是
    // 危险窗口。复位成 NULL 后类背景刷变成"无"，DefWindowProc 只是不擦背景。
    if (brViewBg) {
        if (viewArea_ && IsWindow(viewArea_))
            SetClassLongPtrW(viewArea_, GCLP_HBRBACKGROUND, 0);
        DeleteObject(brViewBg);
    }
    if (!keepFonts) {
        if (font) DeleteObject(font);
        if (fontBold) DeleteObject(fontBold);
        if (fontItalic) DeleteObject(fontItalic);
        if (fontMono) DeleteObject(fontMono);
        if (fontMonoBig) DeleteObject(fontMonoBig);
    }
    brBg = brHover = brPressed = brEdit = brList = brListHot = brListSel =
        brAccent = nullptr;
    brSelSolid = nullptr;
    brViewBg = nullptr;
    if (!keepFonts) font = fontBold = fontItalic = fontMono = fontMonoBig = nullptr;
}

void Theme::Reload(HWND hwnd, int dpiOverride) {
    // 字体只跟 DPI 和系统消息字体有关，与深/浅色无关。切主题（DPI 未变）时保留
    // 字体句柄：地址栏 EDIT 挂了 SHAutoComplete，每次收到新的 WM_SETFONT 都会
    // 重建自动完成列表，实测单控件 110~170ms，是切换主题最大的一块 UI 开销。
    // 只有 DPI 真的变了才连字体一起重建（否则绘制坐标会按旧 DPI 算）。
    const int prevDpi = dpi;
    const int newDpi = dpiOverride > 0 ? dpiOverride : (hwnd ? DpiOf(hwnd) : 96);
    const bool keepFonts = (newDpi == prevDpi && font != nullptr);
    Shutdown(/*keepFonts=*/keepFonts);
    // 传 newDpi 而不是原始 dpiOverride：Init 里不必再探测一次 DpiOf(hwnd)，
    // 避免两次探测之间窗口已移到不同 DPI 屏幕导致 keepFonts 判断与实际 dpi 不一致。
    Init(hwnd, newDpi, /*skipFonts=*/keepFonts);
}

// ---------------------------------------------------------------- 标签颜色
//
// 色板是"分类标记"，不是设计工具：固定 7 档 + 1 个"无颜色"，不做取色器。
// （自由取色会让每个标签都是近似色，既认不出分组，深色底下还看不清 —— 与
//  VS Code / Chrome 标签组同一取舍：颜色只用来分区，不用来表达审美。）
//
// 两套色值（深/浅）而不是一套：同一份 RGB(0,120,215) 在浅色标签上过重、
// 在深色标签上过暗，压到"看得见但不抢文字"的强度必须按主题分别算。
namespace {

// 把 color 按 pct% 混进 base（pct=0 -> base，100 -> color）。
// 标签底色用它做低强度着色：文字色不变，靠色相区分，不靠明度对抗。
COLORREF Mix(COLORREF base, COLORREF color, int pct) {
    const int r = GetRValue(base) + (GetRValue(color) - GetRValue(base)) * pct / 100;
    const int g = GetGValue(base) + (GetGValue(color) - GetGValue(base)) * pct / 100;
    const int b = GetBValue(base) + (GetBValue(color) - GetBValue(base)) * pct / 100;
    return RGB(r, g, b);
}

}  // namespace

// 下标 0 = 无颜色；1..7 = 红/橙/黄/绿/蓝/紫/灰。
// 色值表已收进 ui_palette.h 的 TabColorsFor —— 这里不再有硬编码 RGB。

COLORREF Theme::TabColorFill(int idx) const {
    if (idx <= 0 || idx >= kTabColorCount) return CLR_INVALID;
    const COLORREF c = TabColorsFor(dark).colors[idx];
    // 填充只上 22%：再重就会与文字争对比度（实测深色 30% 时 sub 色标题已看不清）。
    // 混入基准是标签底 = 栏底 = bg（bar 令牌已删，两者恒等）。
    return Mix(bg, c, dark ? 26 : 18);
}

COLORREF Theme::TabColorBar(int idx) const {
    if (idx <= 0 || idx >= kTabColorCount) return CLR_INVALID;
    return TabColorsFor(dark).colors[idx];
}

const wchar_t* Theme::TabColorName(int idx) {
    static const wchar_t* names[kTabColorCount] = {
        L"无颜色", L"红", L"橙", L"黄", L"绿", L"蓝", L"紫", L"灰",
    };
    if (idx < 0 || idx >= kTabColorCount) return names[0];
    return names[idx];
}
