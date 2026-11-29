// 标签身份与外壳同步（App 的编排分片之二）。
//
// app_tabs.cpp 管"标签怎么开、关、切"；这里管"标签现在是谁、外壳怎么跟着它变"：
//   · SyncTabIdentity —— 从活动窗格反推标签的标题 / 别名 / 颜色 / 锁定态；
//   · SyncChrome      —— 窗口标题、标签条、地址栏、导航树高亮、分割条活动侧
//     的**唯一同步点**（激活标签、切窗格、导航、后退/前进都会走到这里）。
//
// 两者共用一份"外壳指纹"（MakeChromeSignature）：指纹不变就不重画，省掉每次
// 导航都重刷标签条的代价；选中集与文件计数不在指纹里 —— 它们只影响状态栏，
// 指纹相同时照常取。
//
// 【为什么拆出来】app_tabs.cpp 已顶 500 行硬规则。这两个函数连同它们的签名
// 辅助自成一体（"身份 + 外壳"是一件事），拆开正好让两个文件各自只做一件事。
#include "app.h"

#include "icon_resolve.h"
#include "str.h"

namespace {

// SyncChrome 的指纹只记"外壳真正会画出来的输入"。字段带长度前缀，
// 避免路径/别名里出现分隔符时把两段拼成同一种签名。
void AppendChromeSigText(std::wstring& sig, const std::wstring& value) {
    sig.append(std::to_wstring(value.size()));
    sig.push_back(L':');
    sig.append(value);
    sig.push_back(L';');
}

void AppendChromeSigInt(std::wstring& sig, int value) {
    sig.append(std::to_wstring(value));
    sig.push_back(L';');
}

void AppendChromeSigBool(std::wstring& sig, bool value) {
    sig.push_back(value ? L'1' : L'0');
    sig.push_back(L';');
}

std::wstring MakeChromeSignature(const core::TabSet& tabSet, int activeId, int activeIndex,
                                 int activePane, bool activeRefFound,
                                 const std::wstring& windowTitle, const std::wstring& navPath,
                                 const std::wstring& navDisplay, const NavBar::NavState& ns,
                                 bool navPaneOk, bool tabStripReady, bool navBarReady) {
    size_t reserve = 256;
    for (const auto& ref : tabSet.items()) {
        reserve += ref.path.size() + ref.title.size() + ref.alias.size() + 64;
    }
    for (const auto& path : tabSet.closed()) reserve += path.size() + 16;
    reserve += windowTitle.size() + navPath.size() + navDisplay.size() + 64;

    std::wstring sig;
    sig.reserve(reserve);
    // 控件/导航树的就绪态也进签名：若首次 SyncChrome 早于它们创建，
    // 就绪后的那次 SyncChrome 必须再刷一次，不能被旧签名挡掉。
    AppendChromeSigBool(sig, navPaneOk);
    AppendChromeSigBool(sig, tabStripReady);
    AppendChromeSigBool(sig, navBarReady);
    AppendChromeSigBool(sig, activeRefFound);
    AppendChromeSigInt(sig, activeId);
    AppendChromeSigInt(sig, activeIndex);
    AppendChromeSigInt(sig, activePane);
    AppendChromeSigText(sig, windowTitle);
    // 标签条：标题、图标路径、锁/固定、着色与重复标记全由 TabRef 派生。
    AppendChromeSigInt(sig, static_cast<int>(tabSet.items().size()));
    for (const auto& ref : tabSet.items()) {
        AppendChromeSigInt(sig, ref.id);
        AppendChromeSigText(sig, ref.path);
        AppendChromeSigText(sig, ref.title);
        AppendChromeSigText(sig, ref.alias);
        AppendChromeSigInt(sig, ref.color);
        AppendChromeSigBool(sig, ref.locked);
        AppendChromeSigBool(sig, ref.pinned);
    }
    // 重开菜单读的是完整关闭列表，不只是"有没有"。
    AppendChromeSigInt(sig, static_cast<int>(tabSet.closed().size()));
    for (const auto& path : tabSet.closed()) AppendChromeSigText(sig, path);
    // 地址栏/面包屑与导航按钮可用态。
    AppendChromeSigText(sig, navPath);
    AppendChromeSigText(sig, navDisplay);
    AppendChromeSigBool(sig, ns.canBack);
    AppendChromeSigBool(sig, ns.canForward);
    AppendChromeSigBool(sig, ns.canUp);
    return sig;
}

}  // namespace
void App::SyncTabIdentity(Tab* t) {
    if (!t || !tabSet_.Find(t->id)) return;
    Pane* p = PaneAt(t, t->activePane);
    if (!p || p->path().empty()) return;

    const std::wstring path = p->path();
    tabSet_.SetPath(t->id, path);
    tabSet_.SetTitle(t->id, ico::DisplayName(path, p->display));

    // 改名/着色按"当前显示的路径"取，切窗格后标签显示的就是那个路径的元数据。
    std::wstring alias;
    int color = 0;
    Config::Get().GetTabMeta(path, &alias, &color);
    tabSet_.SetAlias(t->id, alias);
    tabSet_.SetColor(t->id, color);

    // 锁定是按路径持久化的：切到另一个视图后，锁图标必须反映那个视图的路径。
    // 固定态不在这里重算 —— 固定是标签本身的属性，重算会触发排序让标签跳位。
    const auto& locked = Config::Get().s().lockedPaths;
    const bool isLocked =
        std::find_if(locked.begin(), locked.end(), [&path](const std::wstring& x) {
            return str::IEquals(x, path);
        }) != locked.end();
    tabSet_.SetLocked(t->id, isLocked);
}
void App::SyncChrome() {
    Tab* t = Active();
    if (!t) return;

    // 标题三条来源的唯一口径在 core::DisplayTitle（用户改名 > Shell 名 > 路径末级）。
    // 以前窗口标题和标签栏各写一遍 "display.empty() ? LeafOf(p) : display"，
    // 改名的标签就会出现"标签栏新名、标题栏旧名"。
    const core::TabRef* ref = tabSet_.Find(activeId_);
    std::wstring title = ref ? core::DisplayTitle(*ref) : std::wstring();
    Pane* ap = ActivePane();
    if (title.empty() && ap) title = ico::DisplayName(ap->path(), ap->display);
    if (title.empty()) title = id::kBrandShort;

    // 地址栏与标签条同源：都描述活动窗格。右窗格激活时后退/前进也必须退右窗格，
    // 否则用户看到的是 A、按后退却退的是 B。
    const std::wstring navPath = ap ? ap->path() : t->path();
    const std::wstring navDisplay = ap ? ap->display : PaneAt(t, 0)->display;
    const std::wstring navDisplayName = ico::DisplayName(navPath, navDisplay);

    NavBar::NavState ns;
    ns.canBack = ap && ap->nav.canBack();
    ns.canForward = ap && ap->nav.canForward();
    ns.canUp = nav::CanNavigateUp(navPath);

    const std::wstring sig =
        MakeChromeSignature(tabSet_, activeId_, ActiveIndex(), t->activePane, ref != nullptr,
                            title, navPath, navDisplayName, ns, navPane_.ok(),
                            tabStrip_.hwnd() != nullptr, navBar_.hwnd() != nullptr);
    if (sig == lastChromeSignature_) {
        // 选中集/文件计数不在这份签名里：它们只影响状态栏，必须每次照常取。
        MarkStatsDirty();  // EXP2：只置脏，由 800ms 定时器消费
        return;
    }

    SetWindowTextW(hwnd_, (title + L" — " + id::kBrandShort).c_str());

    // 只喂模型：标题兜底、图标解析/缓存都在 TabStrip 内（App 不持有 HICON）。
    tabStrip_.SetTabs(tabSet_.items(), ActiveIndex(), !tabSet_.closed().empty(),
                      tabSet_.closed());
    navBar_.SetPath(navPath, navDisplayName);
    navBar_.SetNavState(ns);
    // 全局导航窗格的高亮跟随活动窗格路径（窗格只有一棵，与窗格数无关）。
    // 这里是唯一的同步点：激活标签、切窗格、导航、后退/前进都会走到 SyncChrome，
    // 树的高亮就不会出现"看的是 A、树还停在 B"。
    if (navPane_.ok() && !navPath.empty()) navPane_.SyncTo(navPath);
    // 双栏分割条的活动侧跟着活动窗格走（与上面同一逻辑：SyncChrome 是外壳
    // 跟随活动窗格的唯一汇聚点）。单栏分割条本来就隐藏，这里无条件通知即可。
    // 幂等：SetActiveSide 内部判同值直接返回，不产生无效重绘。
    panesBar_.SetActiveSide(t->activePane);
    lastChromeSignature_ = sig;
    MarkStatsDirty();  // EXP2：只置脏，由 800ms 定时器消费
}

