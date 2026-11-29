// view_mode_policy.h 的实现：纯字符串逻辑，不依赖 shell / Config / UI。
#include "view_mode_policy.h"

namespace viewmodepolicy {
namespace {

// "::{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}" 的轻量校验。
// 只判形态不查注册表 —— 命名空间的解析名就是这个形态（见 PidlName）。
bool GuidShape(const std::wstring& s, size_t begin) {
    // ::{ 起，} 收，内含 36 字符的 8-4-4-4-12 十六进制串
    static const int kGroups[] = {8, 4, 4, 4, 12};
    if (begin + 3 > s.size() || s[begin] != L':' || s[begin + 1] != L':') return false;
    size_t i = begin + 2;
    if (i >= s.size() || s[i++] != L'{') return false;
    for (int g = 0; g < 5; ++g) {
        if (g > 0) {
            if (i >= s.size() || s[i++] != L'-') return false;
        }
        for (int k = 0; k < kGroups[g]; ++k) {
            if (i >= s.size()) return false;
            const wchar_t c = s[i++];
            const bool hex = (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') ||
                             (c >= L'A' && c <= L'F');
            if (!hex) return false;
        }
    }
    return i < s.size() && s[i] == L'}';
}

bool ValidMode(int m, int count) { return m >= 0 && m < count; }

}  // namespace

bool IsNamespacePath(const std::wstring& path) {
    if (path.size() < 3) return false;
    // 命名空间解析名形如 "::{GUID}" 或 "::{GUID}\子项"，只需开头一段匹配。
    return GuidShape(path, 0);
}

std::wstring NormalizeKey(const std::wstring& path) {
    std::wstring s;
    s.reserve(path.size());
    // 只折叠 ASCII A-Z。<cctype> 的 std::tolower 参数是 int，中文等码点（>255）
    // 传进去是未定义行为；而且 Windows 路径的大小写不敏感只对 ASCII 成立，
    // 中文字符本就没有大小写。非 ASCII 原样保留，既消除 UB 又符合语义。
    for (wchar_t c : path) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        s.push_back(c);
    }
    while (s.size() > 3 && s.back() == L'\\') s.pop_back();
    return s;
}

bool ShouldApplyPendingMode(int pendingMode, bool isSearchView) {
    // 没有挂起的重套，或目标已变成搜索视图 —— 都不能套。
    // 搜索视图的样式由 EnsureSearchDetailsView 独立固定为本策略之外的值。
    return pendingMode >= 0 && !isSearchView;
}

int Resolve(const std::wstring& path, const Input& in) {
    // 搜索结果视图有自己的固定样式，豁免本策略。
    if (in.isSearchView) return -1;

    // ① 每目录显式覆盖（"记住此目录"）——作用于该目录**及其子目录**。
    // 多条规则都命中时取最长前缀（更具体的规则胜出），与规则表顺序无关。
    if (!path.empty() && !in.rules.empty()) {
        const std::wstring key = NormalizeKey(path);
        size_t bestLen = 0;
        int best = -1;
        for (const DirRule& r : in.rules) {
            if (!ValidMode(r.mode, in.modeCount)) continue;
            const std::wstring rk = NormalizeKey(r.path);
            if (rk.empty()) continue;
            // 命中条件：同目录，或是它的后代（必须在分隔符边界上，
            // 否则 C:\Doc 会错误命中 C:\Documents）。
            bool hit = key == rk;
            if (!hit && key.size() > rk.size() && key.compare(0, rk.size(), rk) == 0 &&
                (rk.back() == L'\\' || key[rk.size()] == L'\\'))
                hit = true;
            if (hit && rk.size() > bestLen) {
                best = r.mode;
                bestLen = rk.size();
            }
        }
        if (best >= 0) return best;
    }

    // 【2026-11-28 二次定案】①未命中就不套用：把决定权交还 shell 的 DefView。
    // DefView 在导航瞬间按"文件夹类型模板 + ShellBag"显示初始视图，我们上一拍
    // 再强制套全局档，正是用户报的"先平铺 → 后变详细"跳变的来源。默认只有
    // 用户手动设置过（命中①）才覆盖；要恢复旧的确定性全局档，关掉本开关。
    if (in.followSystemDefault) return -1;

    // --- 逃生门：显式全局模式（followSystemDefault=false）下的②③瀑布 ---
    // ② 系统文件夹专属档（此电脑/回收站等命名空间）。
    // -1 = "跟随全局"：语义与设置界面文案一致，解析为 globalMode。
    // 注意本条只对命名空间路径生效，不牵连普通目录。
    if (IsNamespacePath(path)) {
        const int sysMode = in.systemFolderMode < 0 ? in.globalMode : in.systemFolderMode;
        if (ValidMode(sysMode, in.modeCount)) return sysMode;
    }

    // ③ 全局默认档：普通目录的兜底，建视图与导航两条路径一致。
    return ValidMode(in.globalMode, in.modeCount) ? in.globalMode : 5;
}

}  // namespace viewmodepolicy
