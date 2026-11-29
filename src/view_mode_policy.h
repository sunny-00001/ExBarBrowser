// 视图模式策略：给定"当前路径 + 配置偏好"，决定该路径该用哪一档视图。
//
// 【为什么独立成纯逻辑模块】历史上视图档位只有"一个全局 viewMode"，导航到
// 不同目录时 shell 会按自己的每目录记忆改视图，而本程序不重套 —— 两套真相
// 打架，表现为"有时详细、有时平铺、此电脑又变了"。本模块把"该用哪档"变成
// 一个可单测的纯函数：输入路径与偏好，输出档位下标，不碰 shell、不碰 UI。
//
// 优先级瀑布（首个命中即胜，对齐 Directory Opus 的 Folder Formats）：
//   ① 每目录显式覆盖（用户"记住此目录"写入）
//   ② 系统文件夹专属档（此电脑/回收站/网络等命名空间）
//   ③ 全局默认档（Settings::viewMode）
//
// 【2026-11-28 二次定案：默认跟随系统，只有手动设置才记住】
// 上一版让③恒兜底（普通目录一律强制套成全局档），与 shell 的 DefView 在导航
// 瞬间按"文件夹类型模板 + ShellBag"显示的初始视图（常见平铺）打架，用户看到
// "先平铺 → 后变详细"的跳变。用户诉求：默认交给系统，只有手动设置过的目录才
// 记住。定案：
//   · followSystemDefault=true（出厂）：①未命中一律返回 -1，不调用
//     SetViewModeAndIconSize，让 DefView 按系统默认决定 —— 不重套，就没有跳变。
//   · 手动点档位 → 写①规则（"记住此目录"）；点"清除此目录的视图记忆" → 删规则，
//     回到系统默认。
//   · followSystemDefault=false 是逃生门，恢复旧的②③瀑布（显式全局模式，
//     "设为全局默认视图"会走这条）。
//
// 特殊视图豁免：搜索结果有自己的固定样式（详细信息），不参与本策略 ——
// 由调用方传入 is_search_view=true，本函数返回 -1 表示"不要动视图"。
#pragma once
#include <string>
#include <vector>

namespace viewmodepolicy {

// 每目录覆盖条目：path 是规范化后的目录树根（作用于该目录及其所有子目录）。
// 多条规则都命中时取最长前缀（更具体的胜出），与规则表顺序无关。
struct DirRule {
    std::wstring path;
    int mode = 0;  // 档位下标 0..7
};

// 视图模式策略偏好（持久化进 Config::Settings）。
//
// 与 Input 分开：Input 是"解析这次导航"的临时输入（含 isSearchView 等运行态），
// Prefs 是用户可调、写进 settings.json 的偏好。接线层把 Prefs + 全局档 + 运行态
// 组装成 Input 再调 Resolve。
struct Prefs {
    // 导航成功后是否应用策略。关掉 = 导航完全不套用（纯 shell 行为）。
    // 注意：followSystemDefault=true 时本项对"有没有档位可套"不起决定作用，
    // 只有①规则命中才会有档位；本项主要管定时器清理与逃生门组合。
    bool reapplyOnNavigate = true;
    // 出厂 true：除①每目录覆盖外全部返回 -1（不重套，交给系统默认）。
    // 关掉则恢复旧瀑布：②系统文件夹档 → ③全局默认档。
    bool followSystemDefault = true;
    // 系统文件夹（此电脑/回收站/网络等命名空间）专属档。-1 = 跟随全局；
    // 默认 6（平铺）对齐此电脑在资源管理器里的原生样式（仅逃生门模式下生效）。
    int systemFolderMode = 6;
    // 每目录覆盖表（"记住此目录"写入）。
    std::vector<DirRule> rules;
    // 一次性迁移标记：旧出厂组合（viewMode=3 / systemFolderMode=-1 / 无规则）
    // 的已有配置升级到新默认。缺省 false = 未迁移；迁移后由 Config::Save
    // 持久化，避免反复迁移或覆盖用户后续主动改回的选择。
    bool migrated = false;
};

// 策略输入。刻意做成值类型而非直接读 Config::Settings：
// 这样单测能构造任意组合，且不会把配置层的耦合带进解析逻辑。
struct Input {
    int globalMode = 5;              // 全局默认档（逃生门模式下③的兜底）
    std::vector<DirRule> rules;      // 每目录覆盖表
    int systemFolderMode = -1;       // 系统文件夹专属档，-1 = 未设置（跟随全局）
    bool isSearchView = false;       // 搜索结果：豁免，返回 -1
    int modeCount = 8;               // 合法档位数（来自 viewmode::kCount）
    bool followSystemDefault = true; // true = ①未命中就不套用（系统默认）
};

// 判断路径是否为虚拟命名空间（此电脑/回收站/网络/控制面板等 ::{GUID}）。
// 判据：以 "::{" 开头且有完整的 8-4-4-4-12 GUID 收尾的 }。
bool IsNamespacePath(const std::wstring& path);

// 路径规范化：转小写 + 去尾部反斜杠（盘符根保留）。用于覆盖表匹配。
std::wstring NormalizeKey(const std::wstring& path);

// 判断一次"挂起的档位重套"是否还应该落到当前视图。
//
// 【为什么需要这个函数】导航后重套用短定时器等视图就位（ShellView::EnsureViewMode）。
// 若在等待期间用户又导航到了搜索视图，旧定时器仍可能在搜索结果视图就位时触发，
// 把普通目录的档位套到搜索视图上，冲掉搜索视图固定的详细信息。因此重套定时器
// 触发时必须重新确认目标仍不是搜索视图 —— 这条判据抽成纯函数，可被单测覆盖。
// pendingMode<0 表示没有挂起的重套（已取消或已套过）。
bool ShouldApplyPendingMode(int pendingMode, bool isSearchView);

// 优先级解析。返回目标档位下标（0..modeCount-1）；
// 返回 -1 表示"本次不套用"（搜索视图豁免 / 未手动设置且跟随系统默认）。
int Resolve(const std::wstring& path, const Input& in);

}  // namespace viewmodepolicy
