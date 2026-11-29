// 视图模式策略的接线层：把持久化偏好 + 运行态组装成策略输入。
//
// 【为什么单独成头】app.h 已顶到行数棘轮（591/591），不能再加 App 成员函数；
// 而"按路径解析档位"在两处都要用：
//   · App::ApplyPersistedViewState —— 建视图时套一次
//   · App::OnTabNav               —— 导航成功后重套
// 放这里做成 inline 函数，两处共用同一份组装逻辑，不会出现两条分叉的口径。
#pragma once

#include "config.h"
#include "view_modes.h"
#include "view_mode_policy.h"
#include "search_url.h"

#include <string>

namespace viewmodeapply {

// 解析该路径应使用的视图档位。
// 返回 -1 = 本次不套用（搜索视图豁免 / 未手动设置而跟随系统默认）。
//
// 【建视图与导航共用同一口径】两条路径都走同一份组装。
// 出厂 followSystemDefault=true：只有①每目录覆盖命中才返回档位，其余交给
// shell 的 DefView —— 这样导航时不会"先平铺、后又被我们强制改成详细信息"。
inline int ResolveForPath(const std::wstring& path, const Settings& s) {
    viewmodepolicy::Input in;
    in.globalMode = s.viewMode;
    in.rules = s.viewPrefs.rules;
    in.systemFolderMode = s.viewPrefs.systemFolderMode;
    in.isSearchView = searchurl::IsSearchTitle(path);
    in.modeCount = viewmode::kCount;
    in.followSystemDefault = s.viewPrefs.followSystemDefault;
    return viewmodepolicy::Resolve(path, in);
}

// 不含①每目录覆盖时的档位（即 ②系统文件夹档 / ③全局默认档）。
// 【2026-11-28 二次定案后】默认模式下"基线"不再是某个固定档位，而是
// "系统默认（不套用）"，因此手动点任何档位都应当写进①规则；本函数只在
// 显式关闭 followSystemDefault（逃生门模式）时才对应①的对比基线，保留供
// 该模式与将来的设置界面使用。
inline int BaselineModeForPath(const std::wstring& path, const Settings& s) {
    if (viewmodepolicy::IsNamespacePath(path)) {
        const int sys = s.viewPrefs.systemFolderMode < 0 ? s.viewMode
                                                        : s.viewPrefs.systemFolderMode;
        if (sys >= 0 && sys < viewmode::kCount) return sys;
    }
    return (s.viewMode >= 0 && s.viewMode < viewmode::kCount) ? s.viewMode : 5;
}

// 写入/移除每目录覆盖规则（只改内存，落盘由调用方做，便于命令层统一处理）。
// 匹配与 Resolve 同一套 NormalizeKey，避免"存的"与"用的"两种口径。
inline void SetDirRule(Settings* s, const std::wstring& path, int mode) {
    if (!s || path.empty() || mode < 0 || mode >= viewmode::kCount) return;
    const std::wstring key = viewmodepolicy::NormalizeKey(path);
    for (viewmodepolicy::DirRule& r : s->viewPrefs.rules) {
        if (viewmodepolicy::NormalizeKey(r.path) == key) {
            r.mode = mode;
            return;
        }
    }
    s->viewPrefs.rules.push_back({path, mode});
}

inline bool RemoveDirRule(Settings* s, const std::wstring& path, int* removedMode) {
    if (!s || path.empty()) return false;
    const std::wstring key = viewmodepolicy::NormalizeKey(path);
    for (auto it = s->viewPrefs.rules.begin(); it != s->viewPrefs.rules.end(); ++it) {
        if (viewmodepolicy::NormalizeKey(it->path) == key) {
            if (removedMode) *removedMode = it->mode;
            s->viewPrefs.rules.erase(it);
            return true;
        }
    }
    return false;
}

}  // namespace viewmodeapply
