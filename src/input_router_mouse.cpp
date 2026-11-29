// 鼠标规则的**行投影与写回**：与 input_router_keys.cpp（键盘写回）对称的冷路径。
//
// 【为什么单独成文件】鼠标规则的内存真相在 MouseRules 单例（不是 InputRouter），
// 而且它的"键"不是 chord 而是 目标×按钮×触发×修饰键 四元组。投影成 BindingRow
// 是为了让快捷键管理器的筛选/搜索/排序/详情面板能复用同一套 UI —— 这些 UI 只认
// setting/command/title/group/scope/key 这几个字段，不关心 key 是键盘还是鼠标手势。
// 写回则统一走单例 + Save mouse.json + Reload，绝不在这里缓存第二份真相。
#include "input_router.h"

#include "commands.h"
#include "mouse_rules.h"
#include "str.h"

namespace {

// 修饰键位掩码（1 Ctrl / 2 Shift / 4 Alt）→ 中文文案。与 MouseRule::mods 同编码。
std::wstring ModsText(int mods) {
    std::wstring s;
    if (mods & 1) s += L"Ctrl+";
    if (mods & 2) s += L"Shift+";
    if (mods & 4) s += L"Alt+";
    return s;
}

// 触发方式的中文文案（滚轮与单击/双击/长按措辞不同）。
const wchar_t* TriggerText(int trigger) {
    switch (trigger) {
    case TR_SINGLE:     return L"单击";
    case TR_DOUBLE:     return L"双击";
    case TR_HOLD:       return L"长按";
    case TR_WHEEL_UP:   return L"滚轮上";
    case TR_WHEEL_DOWN: return L"滚轮下";
    case TR_WHEEL_LEFT: return L"滚轮左";
    case TR_WHEEL_RIGHT:return L"滚轮右";
    default:            return L"?";
    }
}

const wchar_t* ButtonText(int button) {
    switch (button) {
    case MBTN_LEFT:   return L"左键";
    case MBTN_RIGHT:  return L"右键";
    case MBTN_MIDDLE: return L"中键";
    case MBTN_X1:     return L"侧键1";
    case MBTN_X2:     return L"侧键2";
    default:          return L"?";
    }
}

// 目标区 id → 中文范围名（左栏筛选按它分组）。优先用命令的 scopeUi 语义，
// 但鼠标规则按"落在哪个区域"分组更直观（与 exbar mod 的 HkMouseAreaOf 一致）。
std::wstring TargetScope(int target) {
    switch (target) {
    case MT_EMPTY:   return L"文件空白";
    case MT_FILE:    return L"文件项";
    case MT_FOLDER:  return L"文件夹";
    case MT_VIEW:    return L"视图区";
    case MT_TAB:     return L"标签栏";
    case MT_TAB_CLOSE: return L"标签关闭";
    case MT_NEW_TAB: return L"新建标签";
    case MT_BOOKMARK: return L"书签";
    case MT_BOOKMARK_FOLDER: return L"书签分类";
    case MT_BOOKMARK_EMPTY:  return L"书签栏";
    case MT_NAV:     return L"导航栏";
    case MT_ADDRESS: return L"地址框";
    case MT_SEARCH:  return L"搜索框";
    case MT_STATUS:  return L"状态栏";
    case MT_STATUS_SEG: return L"状态栏段";
    case MT_TITLE:   return L"标题栏";
    case MT_TOOLBAR: return L"工具栏";
    case MT_TREE:    return L"导航树";
    case MT_GROUP:   return L"分组头";
    case MT_COLUMN:  return L"列标题";
    case MT_PREVIEW: return L"预览窗格";
    case MT_OVERFLOW:return L"溢出按钮";
    default:         return L"其它";
    }
}

}  // namespace

std::vector<BindingRow> InputRouter::BuildMouseRows() const {
    std::vector<BindingRow> out;
    const auto& rules = MouseRules::Get().all();
    out.reserve(rules.size());
    for (const auto& r : rules) {
        BindingRow row;
        row.isMouse = true;
        row.mouseTarget = r.target;
        row.mouseButton = r.button;
        row.mouseTrigger = r.trigger;
        row.mouseMods = r.mods;
        row.mouseBuiltin = r.builtin;
        row.setting = MouseRules::GestureId(r);

        std::wstring cmdName, cmdArg;
        SplitCommandSpec(r.command, &cmdName, &cmdArg);
        const CommandDef* def = FindCommand(cmdName);
        row.command = r.command;
        row.title = def ? def->title : cmdName;
        if (def && !cmdArg.empty()) row.title += L" (" + cmdArg + L")";
        row.group = def ? def->group : L"?";
        row.scope = TargetScope(r.target);
        row.implemented = def && def->implemented;
        row.actionReady = r.action == L"command";
        if (r.action == L"none") row.title = L"（吞掉默认行为）";
        // key = 手势摘要："空白 + Ctrl + 中键 单击"。与绘制的键位芯片同一份。
        row.key = row.scope + L" + " + ModsText(r.mods) + ButtonText(r.button) + L" " +
                  TriggerText(r.trigger);
        out.push_back(std::move(row));
    }
    return out;
}

bool InputRouter::AddMouseRule(const MouseRule& r) {
    lastWriteFailed_ = false;
    if (!MouseRules::Get().AddOrReplace(r)) return false;
    if (!MouseRules::Get().Save(cfg_->MousePath())) {
        lastWriteFailed_ = true;
        return false;
    }
    Reload();
    return true;
}

bool InputRouter::UpdateMouseRule(int oldTarget, int oldButton, int oldTrigger, int oldMods,
                                  const MouseRule& r) {
    lastWriteFailed_ = false;
    if (!MouseRules::Get().UpdateGesture(oldTarget, oldButton, oldTrigger, oldMods, r)) return false;
    if (!MouseRules::Get().Save(cfg_->MousePath())) {
        lastWriteFailed_ = true;
        return false;
    }
    Reload();
    return true;
}

bool InputRouter::RemoveMouseRule(int target, int button, int trigger, int mods) {
    lastWriteFailed_ = false;
    if (!MouseRules::Get().Remove(target, button, trigger, mods)) return false;
    if (!MouseRules::Get().Save(cfg_->MousePath())) {
        lastWriteFailed_ = true;
        return false;
    }
    Reload();
    return true;
}
