// customList（自绘文件列表的列头偏好）的读写：settings.json 里的一个对象。
//
// 【为什么单独成文件】这一块有十几个字段，每个都有自己的校验规则（order 必须是
// 0..N-1 的置换、sortExtra 不能与主键或彼此重复、至少要留一列可见），塞在
// config_io.cpp 里会把那个文件顶过 500 行记账线。而它的改动节奏也和"通用偏好"
// 不同：加一个自绘列设置只动这里，settings.json 的其余读盘契约不受影响。
//
// 【口径与 config_io.cpp 一致】键名逐字相同（手改文件 / 命令 / 界面三条路写出来
// 是同一份东西）、越界一律夹取、坏项保留出厂默认、认不出的键静默忽略。
#include "config_io_internal.h"

#include "custom_file_list_rows.h"  // customlist::kGroupKeyMax

namespace configio {

void ReadCustomList(const json::Value& cl, customlist::Prefs& p) {
    const auto cw = ReadIntArray(cl, L"widths");
    const auto cv = ReadIntArray(cl, L"visible");
    const auto co = ReadIntArray(cl, L"order");
    // order 是 slot->逻辑列的排列，必须是 0..N-1 的一个置换；
    // 坏配置宁可回出厂顺序，也不能让两列叠在同一屏幕位置。
    if (co.size() == static_cast<size_t>(customlist::Prefs::kColCount)) {
        int seen[customlist::Prefs::kColCount] = {};
        bool valid = true;
        for (size_t i = 0; i < co.size(); ++i) {
            if (co[i] < 0 || co[i] >= customlist::Prefs::kColCount || seen[co[i]]) {
                valid = false;
                break;
            }
            seen[co[i]] = 1;
        }
        if (valid)
            for (size_t i = 0; i < co.size(); ++i) p.order[i] = co[i];
    }
    for (size_t i = 0; i < static_cast<size_t>(customlist::Prefs::kColCount); ++i) {
        if (i < cw.size()) p.widths96[i] = ClampInt(cw[i], 0, 2000);
        if (i < cv.size()) p.visible[i] = cv[i] ? 1 : 0;
    }
    p.sortCol = ClampInt(cl.GetInt(L"sortCol", p.sortCol), 0, customlist::Prefs::kColCount - 1);
    p.sortAsc = cl.GetBool(L"sortAsc", p.sortAsc);
    // 多列排序次键：必须是合法列号、不与主键重复、彼此不重复。
    const auto sec = ReadIntArray(cl, L"sortExtraCols");
    const auto sea = ReadIntArray(cl, L"sortExtraAsc");
    if (sec.size() == 3 && sea.size() == 3) {
        const int cnt = ClampInt(cl.GetInt(L"sortExtraCount", 0), 0, 3);
        bool valid = true;
        for (int k = 0; k < cnt && valid; ++k) {
            if (sec[static_cast<size_t>(k)] < 0 ||
                sec[static_cast<size_t>(k)] >= customlist::Prefs::kColCount ||
                sec[static_cast<size_t>(k)] == p.sortCol) {
                valid = false;
                break;
            }
            for (int j = 0; j < k; ++j)
                if (sec[static_cast<size_t>(j)] == sec[static_cast<size_t>(k)]) {
                    valid = false;
                    break;
                }
        }
        if (valid) {
            p.sortExtraCount = cnt;
            for (int k = 0; k < cnt; ++k) {
                p.sortExtraCols[static_cast<size_t>(k)] = sec[static_cast<size_t>(k)];
                p.sortExtraAsc[static_cast<size_t>(k)] = sea[static_cast<size_t>(k)] ? 1 : 0;
            }
        }
    }
    // 筛选状态：桶值越界夹回 -1（不限），文本值逐项读；全列文本筛选是单串。
    const auto fb = ReadIntArray(cl, L"filterBucket");
    for (size_t i = 0; i < static_cast<size_t>(customlist::Prefs::kColCount); ++i) {
        if (i < fb.size()) p.filterBucket[i] = ClampInt(fb[i], -1, 64);
    }
    if (const json::Value* ft = cl.Find(L"filterText")) {
        if (ft->IsArray()) {
            for (size_t i = 0;
                 i < static_cast<size_t>(customlist::Prefs::kColCount) && i < ft->arr.size(); ++i)
                if (ft->arr[i].IsString()) p.filterText[i] = ft->arr[i].str;
        }
    }
    p.nameFilter = cl.GetStr(L"nameFilter");
    // 分组：本层档位 + 折叠集，**必须自己存**。config.groupBy 只有 shell 的四档，
    // 名称/状态两档会被写回 0 —— 只靠它，重启后用户选的分组就没了。
    p.group = ClampInt(cl.GetInt(L"group", p.group), 0, customlist::kGroupKeyMax);
    p.groupAsc = cl.GetBool(L"groupAsc", p.groupAsc);
    if (const json::Value* cg = cl.Find(L"collapsedGroups")) {
        if (cg->IsArray()) {
            p.collapsedGroups.clear();
            // 空串不是合法组标签（"无状态"组用的是字面量，不是空串），丢掉。
            for (const auto& v : cg->arr)
                if (v.IsString() && !v.str.empty()) p.collapsedGroups.push_back(v.str);
        }
    }
    // ---- 可见性的三条硬不变量（菜单侧有 ColumnLocked 拦着，但手改配置文件绕得过）----
    // ② 至少留一列：全隐藏时只剩一条表头，界面里没有任何入口能恢复。
    // 放在 ① 之前：① 会把名称列置 1，之后 any 恒真，这条检查就再也不会触发了。
    bool any = false;
    for (int v : p.visible) any = any || v != 0;
    if (!any) p.visible.fill(1);
    // ① 名称列恒可见：它是"这一行是什么"的唯一载体，藏掉之后整表只剩日期/大小，
    //    列表变成一堆无法辨认的行 —— 这不是"用户偏好"，是坏配置。
    p.visible[customlist::Prefs::kNameCol] = 1;
    // ③ 排序主键与次键必须指向**可见**列：指向隐藏列时顺序照旧按它走，表头上却
    //    没有箭头 —— 用户无法从界面推断"为什么这些行是这个顺序"，也点不回来。
    if (!p.visible[p.sortCol]) {
        p.sortCol = customlist::Prefs::kNameCol;
        p.sortAsc = true;
    }
    {
        int kept = 0;
        for (int k = 0; k < p.sortExtraCount; ++k) {
            const int c = p.sortExtraCols[static_cast<size_t>(k)];
            if (c < 0 || c >= customlist::Prefs::kColCount || !p.visible[c] || c == p.sortCol)
                continue;
            p.sortExtraCols[static_cast<size_t>(kept)] = c;
            p.sortExtraAsc[static_cast<size_t>(kept)] = p.sortExtraAsc[static_cast<size_t>(k)];
            ++kept;
        }
        p.sortExtraCount = kept;
    }
    // ---- 扩展列（内建 5 列之外的属性列）----
    // 三条校验，与可见性那三条同性质（手改配置绕得过界面）：
    //   ① 条数上限：配置坏了别把表头撑到几十万像素宽；
    //   ② 空 id / 重复 id 丢弃：重复会画出两个同样的列且各自独立排序，界面无法分辨；
    //   ③ 宽度夹进 [60, 2000]：与内建列同一口径。
    if (const json::Value* ec = cl.Find(L"extColumns")) {
        if (ec->IsArray()) {
            for (const auto& v : ec->arr) {
                if (!v.IsObject()) continue;
                if (static_cast<int>(p.extCols.size()) >= customlist::kMaxExtColumns) break;
                const std::wstring id = v.GetStr(L"id");
                if (id.empty()) continue;
                bool dup = false;
                for (const auto& e : p.extCols) dup = dup || e.id == id;
                if (dup) continue;
                customlist::ExtColumn c;
                c.id = id;
                c.label = v.GetStr(L"label");
                // 标签是**缓存**：配置里存一份是为了"属性描述暂时取不到"时标题不空。
                if (c.label.empty()) c.label = customlist::LabelForId(id);
                c.width96 = ClampInt(v.GetInt(L"width", 96), customlist::kMinExtWidth96,
                                     customlist::kMaxExtWidth96);
                p.extCols.push_back(std::move(c));
            }
        }
    }
}

json::Value WriteCustomList(const customlist::Prefs& p) {
    json::Value cl = json::Value::MakeObject();
    cl.Set(L"widths", MakeIntArray(std::vector<int>(p.widths96.begin(), p.widths96.end())));
    cl.Set(L"visible", MakeIntArray(std::vector<int>(p.visible.begin(), p.visible.end())));
    cl.Set(L"order", MakeIntArray(std::vector<int>(p.order.begin(), p.order.end())));
    cl.Set(L"sortCol", json::Value::MakeInt(p.sortCol));
    cl.Set(L"sortAsc", json::Value::MakeBool(p.sortAsc));
    cl.Set(L"sortExtraCols",
           MakeIntArray(std::vector<int>(p.sortExtraCols.begin(), p.sortExtraCols.end())));
    cl.Set(L"sortExtraAsc",
           MakeIntArray(std::vector<int>(p.sortExtraAsc.begin(), p.sortExtraAsc.end())));
    cl.Set(L"sortExtraCount", json::Value::MakeInt(p.sortExtraCount));
    cl.Set(L"filterBucket",
           MakeIntArray(std::vector<int>(p.filterBucket.begin(), p.filterBucket.end())));
    {
        // filterText 是 std::array（定长、按下标对齐列），MakeStringArray 收 vector，
        // 这里逐项写 —— 顺带保证每列都有一项（空串保位，读端按下标对齐）。
        json::Value arr = json::Value::MakeArray();
        for (const auto& s : p.filterText) arr.arr.push_back(json::Value::MakeStr(s));
        cl.Set(L"filterText", arr);
    }
    cl.Set(L"nameFilter", json::Value::MakeStr(p.nameFilter));
    cl.Set(L"group", json::Value::MakeInt(p.group));
    cl.Set(L"groupAsc", json::Value::MakeBool(p.groupAsc));
    cl.Set(L"collapsedGroups", MakeStringArray(p.collapsedGroups));
    {
        // 扩展列：对象数组（id + 标签缓存 + 宽度）。空数组也写，读端不必判存在。
        json::Value arr = json::Value::MakeArray();
        for (const auto& c : p.extCols) {
            json::Value o = json::Value::MakeObject();
            o.Set(L"id", json::Value::MakeStr(c.id));
            o.Set(L"label", json::Value::MakeStr(c.label));
            o.Set(L"width", json::Value::MakeInt(c.width96));
            arr.arr.push_back(std::move(o));
        }
        cl.Set(L"extColumns", arr);
    }
    return cl;
}

}  // namespace configio
