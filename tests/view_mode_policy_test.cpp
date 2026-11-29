// 视图模式优先级解析的纯函数自测：不碰窗口，只验证策略瀑布。
#include <cstdio>

#include "view_mode_policy.h"

static int g_fail = 0;
static void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL  %s\n", what);
        ++g_fail;
    }
}

int main() {
    using namespace viewmodepolicy;

    const wchar_t kThisPc[] = L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
    const wchar_t kRecycleBin[] = L"::{645FF040-5081-101B-9F08-00AA002F954E}";

    // --- 出厂默认：跟随系统，只有手动设置才记住（2026-11-28 二次定案）---
    Input base;  // followSystemDefault = true
    Check(Resolve(L"C:\\Users", base) == -1, "无规则：不套用（交给系统默认）");
    Check(Resolve(L"C:\\Windows", base) == -1, "普通目录：不套用");
    Check(Resolve(kThisPc, base) == -1, "命名空间：默认也不套用（避免平铺跳变）");

    // --- ① 每目录覆盖命中才返回档位 ---
    Input withRule = base;
    withRule.rules.push_back({L"D:\\Photos\\", 1});
    Check(Resolve(L"D:\\Photos", withRule) == 1, "每目录覆盖命中");
    Check(Resolve(L"D:\\Other", withRule) == -1, "未命中目录仍跟随系统默认");
    // 大小写与尾斜杠不敏感
    Check(Resolve(L"d:\\photos", withRule) == 1, "匹配忽略大小写");
    // 中文路径（非 ASCII 码点）：规范化不能改坏，匹配仍成立
    Input cn = base;
    cn.rules.push_back({L"D:\\文档\\", 2});
    Check(Resolve(L"D:\\文档", cn) == 2, "中文目录命中每目录档");
    Check(Resolve(L"D:\\文档\\子目录", cn) == 2, "中文目录子树继承");
    Check(Resolve(L"d:\\文档", cn) == 2, "中文目录盘符大小写不敏感");
    Check(Resolve(L"D:\\文档2", cn) == -1, "中文同前缀非子目录不误命中");
    Check(NormalizeKey(L"D:\\文档\\") == L"d:\\文档", "中文路径规范化原样保留非 ASCII");
    // 子树继承：规则作用于该目录及所有后代，但要在分隔符边界上
    Check(Resolve(L"D:\\Photos\\2024\\img", withRule) == 1, "子目录继承每目录档");
    Check(Resolve(L"D:\\Photoshop", withRule) == -1, "同前缀但非子目录不误命中");
    // 多条命中时最长前缀胜出，与规则表顺序无关
    Input nested = base;
    nested.rules.push_back({L"D:\\Photos", 1});
    nested.rules.push_back({L"D:\\Photos\\2024", 7});
    Check(Resolve(L"D:\\Photos\\2024\\a", nested) == 7, "更具体的子目录规则胜出");
    Check(Resolve(L"D:\\Photos\\2023\\a", nested) == 1, "未命中更具体规则时用父规则");
    // 命名空间也能被手动记住
    Input nsRule = base;
    nsRule.rules.push_back({kThisPc, 2});
    Check(Resolve(kThisPc, nsRule) == 2, "此电脑手动记住的档位生效");

    // --- 搜索视图豁免 ---
    Input search = base;
    search.isSearchView = true;
    Check(Resolve(L"C:\\Any", search) == -1, "搜索视图豁免，返回 -1 不动视图");

    // --- 建视图与导航共用同一份 Resolve，不存在两条分叉口径 ---
    Check(Resolve(L"C:\\Users", base) == -1, "导航：未记住的目录不重套");
    Check(Resolve(L"D:\\Photos", withRule) == 1, "导航：每目录记忆仍然优先");

    // --- 逃生门：关闭跟随系统后恢复 ②系统文件夹档 → ③全局默认档 ---
    Input classic = base;
    classic.followSystemDefault = false;
    classic.globalMode = 5;
    Check(Resolve(L"C:\\Users", classic) == 5, "关闭跟随：普通目录回退全局默认档");
    Input classicSys = classic;
    classicSys.systemFolderMode = 6;
    Check(Resolve(kThisPc, classicSys) == 6, "关闭跟随：此电脑命中系统文件夹档(平铺)");
    Check(Resolve(kRecycleBin, classicSys) == 6, "关闭跟随：回收站命中系统文件夹档");
    Check(Resolve(L"C:\\Windows", classicSys) == 5, "关闭跟随：普通目录不吃系统文件夹档");
    // -1 = "跟随全局"：此电脑/回收站等跟随全局默认档
    Input follow = classic;
    follow.systemFolderMode = -1;
    Check(Resolve(kThisPc, follow) == 5, "关闭跟随且系统档=-1：此电脑跟随全局");
    Check(Resolve(L"C:\\Users", follow) == 5, "关闭跟随且系统档=-1：不牵连普通目录");
    // 覆盖表优先于系统文件夹档
    Input both = classicSys;
    both.rules.push_back({kThisPc, 2});
    Check(Resolve(kThisPc, both) == 2, "每目录覆盖优先于系统文件夹档");
    // 搜索视图在逃生门模式下仍豁免
    Input classicSearch = classic;
    classicSearch.isSearchView = true;
    Check(Resolve(L"C:\\Any", classicSearch) == -1, "关闭跟随：搜索视图仍豁免");

    // --- 命名空间识别 ---
    Check(IsNamespacePath(kThisPc), "此电脑是命名空间");
    Check(IsNamespacePath(L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\子项"),
          "命名空间带子项仍识别");
    Check(!IsNamespacePath(L"C:\\Windows"), "普通路径不是命名空间");
    Check(!IsNamespacePath(L"::{not-a-guid}"), "伪 GUID 不误判");

    // --- 挂起重套的二次判据（P0 竞态）---
    Check(ShouldApplyPendingMode(5, false), "普通目录：挂起的档位应套用");
    Check(ShouldApplyPendingMode(0, false), "普通目录：档 0 也应套用（不是看真值）");
    Check(!ShouldApplyPendingMode(5, true), "搜索视图：挂起档位不得套用（竞态判据）");
    Check(!ShouldApplyPendingMode(-1, false), "无挂起档位：不套用");

    // --- 越界防御 ---
    Input bad = classic;
    bad.globalMode = 99;
    Check(Resolve(L"C:\\", bad) == 5, "全局档越界回退到 5（逃生门模式）");
    Input badRule = base;
    badRule.rules.push_back({L"C:\\", 99});
    Check(Resolve(L"C:\\", badRule) == -1, "覆盖档越界忽略：默认模式回到系统默认");
    Input badSys = classic;
    badSys.systemFolderMode = 99;
    Check(Resolve(kThisPc, badSys) == 5, "系统档越界忽略，回落全局（逃生门模式）");

    std::printf(g_fail ? "有失败（失败 %d 项）\n" : "全部通过\n", g_fail);
    return g_fail ? 1 : 0;
}
