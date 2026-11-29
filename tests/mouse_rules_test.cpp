// 鼠标规则内置默认 / 侧键解析自测。
//
// 断言来自本轮真实修掉的断线：
//   · 侧键无默认规则 → 前进/后退在文件视图与四栏全部失效；
//   · 四栏不解析 WM_XBUTTON 的 wParam → 规则引擎拿不到按钮编号；
//   · 覆盖 target 必须含空白/标签/导航/状态/预览等所有可达区域，
//     否则出现"在文件上能用、在标签栏没反应"的割裂。
//
// 编译：由 tests/run_all.sh 复用主构建 obj 自动完成。
#include <cstdio>

#include "mouse_rules.h"
#include "text_file.h"
#include "json.h"

namespace {

int g_fail = 0;

void Check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

// 产物落点：run_all.sh 导出的 $EXBAR_TEST_OUT（每个会话独立目录），没设就退到
// 系统临时区。**不能用相对路径** —— 那会落在工程根，而以前的做法是"写完之后
// 清空成 0 字节"，于是每次跑完测试 `git status` 都多一个未跟踪的垃圾文件。
std::wstring TempJsonPath() {
    std::wstring dir;
    wchar_t buf[MAX_PATH] = L"";
    const DWORD n = GetEnvironmentVariableW(L"EXBAR_TEST_OUT", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) dir.assign(buf, n);
    if (dir.empty()) {
        wchar_t tmp[MAX_PATH] = L"";
        const DWORD m = GetTempPathW(MAX_PATH, tmp);
        if (m > 0 && m < MAX_PATH) dir.assign(tmp, m);
    }
    if (dir.empty()) return L"mouse_rules_test_out.json";
    if (dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    return dir + L"mouse_rules_test_out.json";
}

}  // namespace

int main() {
    std::printf("鼠标默认规则 / 侧键解析\n");

    // 内置默认必须含侧键：X1=后退、X2=前进，覆盖全部可达 target。
    static const int kTargets[] = {MT_EMPTY, MT_UNKNOWN, MT_VIEW,   MT_TAB,
                                   MT_NAV,   MT_ADDRESS, MT_TREE,   MT_STATUS,
                                   MT_STATUS_SEG, MT_PREVIEW, MT_BOOKMARK,
                                   MT_BOOKMARK_FOLDER, MT_BOOKMARK_EMPTY};
    MouseRules& rules = MouseRules::Get();
    rules.LoadDefaults();  // 不吃用户配置，纯验内置表

    for (int t : kTargets) {
        const MouseRule* back = rules.Find(t, MBTN_X1, TR_SINGLE, 0);
        const MouseRule* fwd = rules.Find(t, MBTN_X2, TR_SINGLE, 0);
        Check(back && back->action == L"command" && back->command == L"NavBack",
              "X1 默认后退存在（target 覆盖）");
        Check(fwd && fwd->action == L"command" && fwd->command == L"NavForward",
              "X2 默认前进存在（target 覆盖）");
    }

    // 方向不能反：这是修复里最容易写错的一处。
    const MouseRule* emptyBack = rules.Find(MT_EMPTY, MBTN_X1, TR_SINGLE, 0);
    const MouseRule* emptyFwd = rules.Find(MT_EMPTY, MBTN_X2, TR_SINGLE, 0);
    Check(emptyBack && emptyBack->command == L"NavBack", "空白区 X1 = 后退（方向校验）");
    Check(emptyFwd && emptyFwd->command == L"NavForward", "空白区 X2 = 前进（方向校验）");

    // 原有三条内置默认（双击空白上一级 / 书签栏 / 状态栏）不能丢。
    Check(rules.Find(MT_EMPTY, MBTN_LEFT, TR_DOUBLE, 0) != nullptr, "双击空白 -> NavUp 仍在");
    Check(rules.Find(MT_BOOKMARK_EMPTY, MBTN_LEFT, TR_DOUBLE, 0) != nullptr,
          "双击书签栏空白 -> BmkToggleBar 仍在");
    Check(rules.Find(MT_STATUS, MBTN_LEFT, TR_DOUBLE, 0) != nullptr, "双击状态栏 -> PathCopyDir 仍在");

    // 侧键默认不应吞掉文件/文件夹项（留给用户自配）：这两类没有内置侧键规则。
    Check(rules.Find(MT_FILE, MBTN_X1, TR_SINGLE, 0) == nullptr, "文件项 X1 无内置默认（留给用户）");
    Check(rules.Find(MT_FOLDER, MBTN_X2, TR_SINGLE, 0) == nullptr,
          "文件夹项 X2 无内置默认（留给用户）");

    // wParam HIWORD 直解析（WM_XBUTTONDOWN/UP 携带 XBUTTON1/2）。
    Check(XButtonFromWParam(MAKELONG(0, XBUTTON1)) == MBTN_X1, "wParam XBUTTON1 -> MBTN_X1");
    Check(XButtonFromWParam(MAKELONG(0, XBUTTON2)) == MBTN_X2, "wParam XBUTTON2 -> MBTN_X2");
    Check(XButtonFromWParam(0) == -1, "无编号且无物理按下 -> -1（放行）");

    // ---- 写回契约（鼠标快捷键管理视图）----
    std::printf("写回契约\n");

    // GestureId 稳定且可回指：同一四元组两次生成一致，FindById 找得到。
    const std::wstring id = MouseRules::GestureId(MT_EMPTY, MBTN_LEFT, TR_DOUBLE, 0);
    Check(id == L"mouse:empty+left+double+0", "GestureId 格式正确");
    rules.LoadDefaults();
    Check(rules.FindById(id) != nullptr, "FindById 命中内置双击空白规则");
    Check(MouseRules::GestureId(*rules.FindById(id)) == id, "GestureId(规则) 与生成一致");
    Check(rules.FindById(L"mouse:file+right+single+0") == nullptr, "不存在的手势返回空");

    // AddOrReplace：新规则追加，同四元组再写则覆盖而非重复。
    MouseRule r;
    r.target = MT_FILE; r.button = MBTN_RIGHT; r.trigger = TR_SINGLE; r.mods = 0;
    r.action = L"command"; r.command = L"ctx.menu";
    const size_t before = rules.all().size();
    Check(rules.AddOrReplace(r), "AddOrReplace 新增成功");
    Check(rules.all().size() == before + 1, "新增使规则数 +1");
    MouseRule r2 = r;
    r2.command = L"file.delete";
    Check(rules.AddOrReplace(r2), "AddOrReplace 覆盖成功");
    Check(rules.all().size() == before + 1, "覆盖不增加规则数");
    Check(rules.Find(MT_FILE, MBTN_RIGHT, TR_SINGLE, 0)->command == L"file.delete",
          "覆盖后命令已更新");

    // 非法规则被拒：command 动作缺命令 / 越界枚举。
    MouseRule bad = r; bad.command.clear();
    Check(!rules.AddOrReplace(bad), "action=command 缺命令被拒");
    MouseRule oob = r; oob.target = MT_COUNT;
    Check(!rules.AddOrReplace(oob), "越界 target 被拒");

    // UpdateGesture：四元组本身变了 = 删旧 + 增新。
    MouseRule moved = r;
    moved.target = MT_FOLDER;
    moved.command = L"file.copy";
    Check(rules.UpdateGesture(MT_FILE, MBTN_RIGHT, TR_SINGLE, 0, moved), "UpdateGesture 改手势成功");
    Check(rules.Find(MT_FILE, MBTN_RIGHT, TR_SINGLE, 0) == nullptr, "旧手势已删除");
    Check(rules.Find(MT_FOLDER, MBTN_RIGHT, TR_SINGLE, 0) != nullptr, "新手势已生效");
    // 目标四元组已被**另一条**占用时拒绝（不静默吃掉用户规则）。
    // 第 104 步已把 MT_FILE 挪走，先加回一条占住它。
    MouseRule occupant = r;
    occupant.command = L"nav.up";
    Check(rules.AddOrReplace(occupant), "占用规则就位");
    MouseRule collide = r;
    collide.command = L"file.delete";
    // 旧四元组 = MT_FOLDER（存在），新四元组 = MT_FILE（被 occupant 占用）→ 应拒绝。
    Check(!rules.UpdateGesture(MT_FOLDER, MBTN_RIGHT, TR_SINGLE, 0, collide),
          "目标被另一条占用时 UpdateGesture 拒绝");

    // Remove：删除成功 / 重复删除返回 false。
    Check(rules.Remove(MT_FOLDER, MBTN_RIGHT, TR_SINGLE, 0), "Remove 成功");
    Check(!rules.Remove(MT_FOLDER, MBTN_RIGHT, TR_SINGLE, 0), "重复 Remove 返回 false");

    // Save：写回临时文件，保住 version/note 与 rules，重载后规则一致。
    const std::wstring tmp = TempJsonPath();
    MouseRules fresh;
    fresh.LoadDefaults();
    MouseRule added;
    added.target = MT_EMPTY; added.button = MBTN_RIGHT; added.trigger = TR_SINGLE; added.mods = 2;
    added.action = L"command"; added.command = L"view.toggle";
    Check(fresh.AddOrReplace(added), "Save 前新增一条");
    Check(fresh.Save(tmp), "Save 返回成功");
    std::wstring text;
    Check(tf::ReadText(tmp, &text), "Save 产物可读");
    json::Value root; std::wstring err;
    Check(json::Parse(text, root, &err) && root.IsObject(), "Save 产物是合法 JSON 对象");
    Check(root.Find(L"version") != nullptr, "Save 保留 version");
    Check(root.Find(L"note") != nullptr, "Save 保留 note");
    const json::Value* arr = root.Find(L"rules");
    Check(arr && arr->IsArray(), "Save 保留 rules 数组");
    MouseRules reloaded;
    reloaded.Load(tmp);
    const MouseRule* got = reloaded.Find(MT_EMPTY, MBTN_RIGHT, TR_SINGLE, 2);
    Check(got && got->command == L"view.toggle", "Save->Load 往返：新增规则存活");
    DeleteFileW(tmp.c_str());   // 删掉产物（不是清空成 0 字节 —— 那还是垃圾）

    std::printf("\n结果：%s（失败 %d）\n", g_fail == 0 ? "全通过" : "有失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
