// 设置键表里的**外观三项**：深浅色 / 亚克力材质开关 / 圆角。
//
// 三项都是"改一下立刻看得见"的项，也都只改调色板或窗口属性、不碰任何运行时状态，
// 所以它们的 doc 一律写"立即生效"。分段理由见 settings_reg_table_appearance.h。
#include "settings_reg_table_appearance.h"

#include "config.h"
#include "settings_reg_valid.h"   // BoolSet / StrSpec / OptionValues / MakeStrOptions
#include "str.h"                  // str::Lower（规范形）
#include "theme.h"                // thememode::kSystem / kDark / kLight（档位标识唯一来源）

namespace settings_reg {
namespace detail {

void AppendAppearanceEntries(std::vector<Entry>& v, Settings& m) {
    // 深浅色档位：强制档是文件管理器标配。取值与显示名同表；小写规范形由 norm 定义。
    const std::vector<Option> themeModeOptions =
        MakeStrOptions({{thememode::kSystem, L"跟随系统"}, {thememode::kDark, L"深色"},
                        {thememode::kLight, L"浅色"}});
    const settings_reg::StrSpec themeModeSpec{
        L"themeMode", OptionValues(themeModeOptions),
        [](std::wstring s) { return str::Lower(std::move(s)); }};
    v.push_back({L"themeMode", Kind::Str,
                 [](const Settings& s) { return json::Value::MakeStr(s.themeMode); },
                 themeModeSpec.SetterFor(&m.themeMode),
                 L"深浅色：system 跟随系统 / dark 强制深色 / light 强制浅色（立即生效）",
                 L"appearance", themeModeOptions, 0, 0, themeModeSpec.CanonFor()});

    // 亚克力材质效果：**布尔开关**，出厂关，且只在深色主题下生效。
    //
    // 【为什么从三档下拉变成勾选框】云母（云母（浓）更早）已下线，材质只剩
    // "亚克力 / 不用"两种状态 —— 一个只有两个取值的下拉不如一个勾选框直白，
    // 而且"是否启用"正是用户的说法。浅色下这个开关不生效（见 theme.cpp 的
    // CurrentBackdropKind：浅色直接返回 kNone —— 框延伸会洗没深色文字、自绘近似已删）。
    //
    // 【doc 里必须写清"仅深色"】否则浅色用户勾上之后看不到任何变化，会当成 bug
    // —— 这正是之前"切换没反应"投诉的来源。
    v.push_back({L"acrylicBackdrop", Kind::Bool,
                 [](const Settings& s) { return json::Value::MakeBool(s.acrylicBackdrop); },
                 BoolSet(&m.acrylicBackdrop, L"acrylicBackdrop"),
                 L"亚克力材质效果：开=窗口背景用 Win11 亚克力材质（半透明磨砂，会采样"
                 L"身后内容）／关=普通不透明背景。**仅深色主题生效**（浅色主题下材质会把"
                 L"深色文字洗没，故不启用），Win11 以下静默降级，立即生效",
                 L"appearance"});

    // 圆角总开关：开=栏内元素圆角描边（地址栏同款）/ 关=半径归零退化直角。与深浅色同走 ApplyTheme。
    v.push_back({L"roundedCorners", Kind::Bool,
                 [](const Settings& s) { return json::Value::MakeBool(s.roundedCorners); },
                 BoolSet(&m.roundedCorners, L"roundedCorners"),
                 L"圆角矩形：开=栏内元素圆角描边（地址栏同款）/ 关=全部回到直角（立即生效）",
                 L"appearance"});
}

}  // namespace detail
}  // namespace settings_reg
