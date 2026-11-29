// 设置键表里的**外观三项**（深浅色 / 亚克力材质开关 / 圆角）所在 TU 的入口。
//
// 【为什么单独一个 TU】三项的共同点是"同一个落地层"：都由 ApplyTheme 那条路径
// 即时应用（theme.cpp 选调色板、common.h 的 ApplyBackdrop 设 DWM 属性、
// app_layout 重排），都不读别的设置项，doc 都能写"立即生效"。而材质这一项
// 反复改过（云母 / 云母（浓）先后下线，见 docs/WINDOW-BACKDROP-2026-11-29.md
// §13），改动节奏与表里其余几百项不同 —— 拆出来之后调材质不用在 800 行的表里翻。
//
// 对外仍只有 settings_reg.h 的 Entries()：这里是表本体的内部分段，
// 不是公开 API（同 settings_reg_table.h 的口径）。
#pragma once
#include <vector>

#include "settings_reg.h"

struct Settings;

namespace settings_reg {
namespace detail {

// 把外观三项（themeMode / acrylicBackdrop / roundedCorners）追加到 v 末尾。
// m 是表本体已经取好的那份可变 Settings（同一份映射既读运行值也读默认值），
// set 构造器要把字段地址绑到它上面，所以这里必须收引用而不是自己去 Get()。
void AppendAppearanceEntries(std::vector<Entry>& v, Settings& m);

}  // namespace detail
}  // namespace settings_reg
