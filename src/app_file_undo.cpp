// 文件操作撤销栈的接线：记一条（NoteFileOp）与撤一条（ApplyFileUndo）。
//
// 单独成文件而不是塞进 app_commands_files.cpp：那个文件已经 1200+ 行，
// 再往里堆会让"撤销"这条链路淹没在命令注册里 —— 而撤销恰恰是最需要
// 能一口气读完的部分（它横跨 改名/移动/复制 三种逆操作 + 一个边界规则）。
//
// 机制见 src/file_undo.h；命令侧的记栈点见 app_commands_files.cpp。
#include "app.h"

#include "file_undo.h"
#include "nav_path.h"  // nav::Leaf：重做改名时取 afterPath 的末段作新名
#include "shell_ops_path.h"
#include "text_file.h"

void App::NoteFileOp(fileundo::Op op, std::vector<fileundo::Item> items,
                     const std::wstring& label) {
    if (items.empty()) return;
    fileundo::Entry e;
    e.op = op;
    e.items = std::move(items);
    // byMachine 取自**本次调用**的 actor —— 人工做的与机器做的必须分得开，
    // 否则机器一次批量撤销能把用户的手工整理全部滚掉（同 bmk.* 的口径）。
    e.byMachine = CommandBus::Get().fromMachine();
    e.label = label;
    fileUndo_.Push(std::move(e));
    // 状态栏的撤销 chip 要跟着走（多一步可撤 = 多一行历史）。
    SyncUndoChip();
}

// 状态栏「可撤销 N 步」chip 的文案。
//
// 【为什么要单独一个方法】撤销栈的深浅与当前目录无关，而 RefreshStats 里有
// 一堆"目录没变就不重算"的短路 —— 挂在那边会被漏掉。挂在记栈/撤栈的四个点
// 上（NoteFileOp / Undo / UndoTo / Redo）才是**真正会变**的时刻。
//
// 空文本的段不占位（见 status_bar.cpp 的排版），所以没东西可撤时
// chip 自然消失，不会在状态栏上留一个"可撤销 0 步"的废话。
void App::SyncUndoChip() {
    const size_t n = fileUndo_.Size();
    std::wstring text;
    std::wstring tip = L"撤销历史（点击可查看每一步，并直接跳转到某一步）";
    if (n > 0) {
        text = L"可撤销 " + std::to_wstring(n) + L" 步";
        const size_t r = fileUndo_.RedoSize();
        if (r > 0) tip += L"；另有 " + std::to_wstring(r) + L" 步可重做";
    }
    statusBar_.SetSegmentText(Seg_Undo, text, tip);
}

namespace {

// 一整条记录 → 一批 PathOp，**一次** IFileOperation 跑完。
//
// 【为什么要合成一批，而不是逐项调 RenamePath/MovePathTo/DeletePath】
// 那三个函数各自 CoCreateInstance + PerformOperations，等于"每个文件一次
// 独立 shell 操作"：撤销一条影响 30 个文件的记录会依次弹 30 个系统进度框，
// 而且取消只对其中一个生效（前 6 个已经做完，后面照样继续弹）。
// 资源管理器撤销一整批只弹一个框、一次取消全停 —— 这里以前不是。
//
// 【逐项结果怎么回填】shell 的 Post*Item 给出每项的 hrResult，由
// shellopexec 抄成"完成清单"，这里按路径对号入座（MatchDoneToOps）。
// 只按整体成败处理的话，两条路都错：整条保留会让已撤掉的项永久重试失败，
// 整条丢弃会把真正没撤成的项一起丢掉撤销机会。
bool ApplyBatch(HWND owner, const std::vector<shellops::PathOp>& ops,
                std::vector<fileundo::Item>& items, const wchar_t* verb, std::wstring* why) {
    std::vector<bool> ok;
    std::wstring detail;
    const bool allOk = shellops::ApplyPathOps(owner, ops, &ok, &detail);

    std::vector<fileundo::Item> failed;
    for (size_t i = 0; i < items.size() && i < ok.size(); ++i)
        if (!ok[i]) failed.push_back(items[i]);

    if (failed.empty()) {
        // 逐项全成。整体判据仍可能报失败（例如取消发生在最后一项做完之后、
        // 或队列里一项都没排上但 items 本身是空的）—— 以**逐项结果**为准，
        // 否则已经做完的项会永远卡在栈顶，用户每次撤销都在重试同一批。
        items.clear();
        if (!allOk && !detail.empty()) LogDbg(L"[fileundo] %s", detail.c_str());
        return true;
    }
    items = std::move(failed);
    if (why)
        *why = std::wstring(verb) + L"未完全成功（" + std::to_wstring(items.size()) +
               L" 项失败，可能是目标已被占用或已不存在）";
    if (!detail.empty()) LogDbg(L"[fileundo] %s：%s", verb, detail.c_str());
    return false;
}

}  // namespace

bool App::ApplyFileUndo(fileundo::Entry& e, std::wstring* why) {
    // 逆操作：改名 → 改回旧名；移动 → 移回原目录；复制 → 删掉副本。
    //
    // 【为什么用按路径的那组 shellops】
    // 撤销时目标已经不在当前视图里了（移动过的到了别的目录、复制出的副本在别处），
    // 既有的 Selection 语义与 RenameTo 的"必须在视图里"校验都用不了。
    // 见 shell_ops_path.h 里"按路径的文件操作"一段。
    //
    // 【顺序必须与 e.items 一一对应】ApplyBatch 按**下标**把逐项结果映射回
    // items，所以这里只能 push_back 一项就 push 一个 op，不能过滤、不能重排。
    std::vector<shellops::PathOp> ops;
    ops.reserve(e.items.size());
    for (const auto& it : e.items) {
        shellops::PathOp o;
        switch (e.op) {
        case fileundo::Op::Rename:
            // 改回旧名。新名字就是旧名字 —— beforeName 记的是操作前的名字。
            o.kind = shellops::PathOp::Kind::Rename;
            o.src = it.afterPath;
            o.newName = it.beforeName;
            break;
        case fileundo::Op::Move:
            // 移回原目录（beforePath 的父目录）。
            o.kind = shellops::PathOp::Kind::Move;
            o.src = it.afterPath;
            o.dstDir = ParentOf(it.beforePath);
            break;
        case fileundo::Op::Copy:
            // 副本删掉（进回收站，随时可还原）。
            o.kind = shellops::PathOp::Kind::Delete;
            o.src = it.afterPath;
            break;
        }
        ops.push_back(std::move(o));
    }
    return ApplyBatch(hwnd_, ops, e.items, L"撤销", why);
}

bool App::ApplyFileRedo(fileundo::Entry& e, std::wstring* why) {
    // 正向：改名 → 改回新名；移动 → 移到新目录；复制 → 从源再复制一份。
    //
    // 三种操作里，撤销结束后的现状都是"回到 beforePath"：
    //   · Rename 撤销后 = beforePath（旧名），redo = 改成 afterPath 的末段；
    //   · Move   撤销后 = beforePath（原目录），redo = 移到 afterPath 的父目录；
    //   · Copy   撤销后 = 副本已删、源 beforePath 还在，redo = 从源复制到目标目录。
    // 字段名与 ApplyFileUndo 完全对称，不引入第二套记录格式。
    std::vector<shellops::PathOp> ops;
    ops.reserve(e.items.size());
    for (const auto& it : e.items) {
        shellops::PathOp o;
        switch (e.op) {
        case fileundo::Op::Rename:
            o.kind = shellops::PathOp::Kind::Rename;
            o.src = it.beforePath;
            o.newName = nav::Leaf(it.afterPath);
            break;
        case fileundo::Op::Move:
            o.kind = shellops::PathOp::Kind::Move;
            o.src = it.beforePath;
            o.dstDir = ParentOf(it.afterPath);
            break;
        case fileundo::Op::Copy:
            o.kind = shellops::PathOp::Kind::Copy;
            o.src = it.beforePath;
            o.dstDir = ParentOf(it.afterPath);
            break;
        }
        ops.push_back(std::move(o));
    }
    return ApplyBatch(hwnd_, ops, e.items, L"重做", why);
}
