// 标签栏的拖放落点语义：外部拖入的路径 → "在新标签中打开"。
//
// 【为什么单独成文件】tab_strip.cpp 是控件生命周期与模型装配，tab_strip_input.cpp
// 是消息分发与命中。这里回答的是"拖进来的东西该变成哪条命令"，与两者都不同
// （ARCHITECTURE-RULES N2：按改动理由拆片）。
//
// 【为什么走命令总线而不是直接 NewTab】与书签栏拖放同一条理由：拖放是用户动作，
// 必须和命令面板/快捷键走同一条执行路径，否则审计（谁开了标签）与断言回读
// 都会漏掉这一路；也避免"拖放绕过了命令前置检查"这类半覆盖。
#include "tab_strip.h"

#include "commands.h"
#include "drop_paths.h"   // CF_HDROP → 路径（与书签栏共用同一份解析）
#include "json.h"
#include "log.h"
#include "nav_path.h"     // nav::IsNamespace：命名空间项不能作为 fs.copy.to 的 to
#include "text_file.h"   // tf::IsDirectory

namespace {

// 拖入项 → 要打开的目标目录。
//
// 文件 → 它所在的目录；目录 → 它自己；命名空间项 → 原样（没有父级语义）。
// 盘根/UNC 根的父目录为空，此时保持原样（拖 C:\ 就该去 C:\）。
std::wstring TargetForDropped(const std::wstring& path) {
    if (path.empty()) return std::wstring();
    if (nav::IsNamespace(path)) return path;      // ::{GUID} / shell:xxx
    if (tf::IsDirectory(path)) return path;
    const std::wstring parent = nav::ParentOf(path);
    return parent.empty() ? path : parent;
}

}  // namespace

void TabStrip::SetDropHot(bool on) {
    if (dropHot_ == on) return;
    dropHot_ = on;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void TabStrip::OnDropFiles(HDROP drop) {
    // 老式 CF_HDROP 通道（OLE 通道在 tab_drop.cpp）。两通道共用落点判定：
    // 落在具体标签 → 放进那格目录；落在空白/+/» → 开新标签。
    POINT client{};
    DragQueryPoint(drop, &client);
    POINT screen = client;
    if (hwnd_) ClientToScreen(hwnd_, &screen);
    const int tab = TabAtScreenPoint(screen);

    const std::vector<std::wstring> paths = PathsFromHDrop(drop);
    ::DragFinish(drop);   // 路径与落点都已读出，先还数据对象
    SetDropHot(false);
    SetDropTargetTab(-1);

    // CF_HDROP 不带 effect 信息，按复制处理（保守：绝不默默把用户文件移走）。
    if (tab >= 0 && DropPathsIntoTab(tab, paths, false) > 0) return;
    ApplyDroppedPaths(paths);
}

int TabStrip::DropPathsIntoTab(int index, const std::vector<std::wstring>& paths, bool move) {
    if (index < 0 || paths.empty()) return 0;
    const std::wstring to = PathAt(index);
    // 命名空间项（此电脑/网络…）没有"把文件放进去"的语义，交给开新标签那条路。
    if (to.empty() || nav::IsNamespace(to)) return 0;

    json::Value args = json::Value::MakeObject();
    json::Value arr = json::Value::MakeArray();
    for (const auto& p : paths) arr.arr.push_back(json::Value::MakeStr(p));
    args.Set(L"targets", arr);
    args.Set(L"to", json::Value::MakeStr(to));
    // 走命令总线：拖放是用户动作，审计（谁放进来的）与断言回读必须与面板/快捷键同源。
    if (!CommandBus::Get().Invoke(move ? CmdId::FsMoveTo : CmdId::FsCopyTo,
                                  Args::FromJson(args), Actor::Drop()))
        return 0;
    return static_cast<int>(paths.size());
}

int TabStrip::ApplyDroppedPaths(const std::vector<std::wstring>& paths) {
    int opened = 0;
    for (const std::wstring& raw : paths) {
        const std::wstring target = TargetForDropped(raw);
        if (target.empty()) continue;
        json::Value args = json::Value::MakeObject();
        args.Set(L"path", json::Value::MakeStr(target));
        // tab.new 的路径预检会拒绝不存在的文件系统路径（PathOpenable），
        // 命名空间项放行 —— 所以这里不需要再判一次存在性。
        if (!CommandBus::Get().Invoke(CmdId::TabNew, Args::FromJson(args), Actor::Drop())) {
            LogDbg(L"[tab] 拖放打开失败：%s", target.c_str());
            continue;
        }
        ++opened;
    }
    return opened;
}
