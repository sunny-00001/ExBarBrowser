#include "shell_ops_path.h"

#include "path_util.h"
#include "shell_op_exec.h"

namespace shellops {
namespace {

// 判两个解析名是不是同一个文件。
//
// 只消除 Windows 路径上**不构成差异**的两处：大小写、尾斜杠。
// 不做 ../ 折叠、不做 8.3 短名展开 —— 那些要靠 shell 的规范化，
// 而这里两边都是 shell 自己给出的解析名，本来就是同一套规范形式。
bool SameParsingName(const std::wstring& a, const std::wstring& b) {
    size_t na = a.size();
    while (na > 0 && (a[na - 1] == L'\\' || a[na - 1] == L'/')) --na;
    size_t nb = b.size();
    while (nb > 0 && (b[nb - 1] == L'\\' || b[nb - 1] == L'/')) --nb;
    if (na == 0 || nb == 0) return false;  // 空名不参与匹配（不拿它当通配）
    if (na != nb) return false;
    return CompareStringOrdinal(a.c_str(), static_cast<int>(na), b.c_str(), static_cast<int>(nb),
                                TRUE) == CSTR_EQUAL;
}

}  // namespace

std::vector<bool> MatchDoneToOps(const std::vector<std::wstring>& srcs,
                                 const std::vector<std::wstring>& done) {
    std::vector<bool> ok(srcs.size(), false);
    for (size_t i = 0; i < srcs.size(); ++i)
        for (const auto& d : done)
            if (SameParsingName(srcs[i], d)) {
                ok[i] = true;
                break;
            }
    return ok;
}

bool ApplyPathOps(HWND owner, const std::vector<PathOp>& ops, std::vector<bool>* okFlags,
                  std::wstring* why) {
    if (okFlags) okFlags->assign(ops.size(), false);
    if (ops.empty()) return true;

    // 整批共用一套标志。两条是**故意不写**的：
    //   · 不带 FOF_SILENT —— 大批量要让用户看到系统进度框并能取消
    //     （这正是本函数存在的理由）；
    //   · 不带 FOF_NOCONFIRMATION —— 它会替用户对所有对话框点"是"，
    //     连 FOF_WANTNUKEWARNING 的"无法进回收站，确认永久删除？"也一起吞掉。
    //     rename/move 正常情况下本来就不弹确认，冲突由 RENAMEONCOLLISION 处理。
    shellopexec::Op op;
    if (!op.Begin(owner, FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR | FOF_RENAMEONCOLLISION |
                             FOF_WANTNUKEWARNING,
                  why))
        return false;

    for (const auto& o : ops) {
        const std::wstring src = pathutil::ToShellPath(o.src);
        if (src.empty()) continue;
        ComPtr<IShellItem> item;
        if (FAILED(SHCreateItemFromParsingName(src.c_str(), nullptr, IID_IShellItem,
                                               reinterpret_cast<void**>(&item))) ||
            !item) {
            // 排不进队列的项**不中止整批**：其余项照做，这一项由 okFlags 记失败
            //（Commit 之后按"不在完成清单里"回落成 false）。
            LogDbg(L"[shellops] 批量操作跳过（取不到项）：%s", src.c_str());
            continue;
        }
        if (o.kind == PathOp::Kind::Delete) {
            op.QueueDelete(item.get(), src);
            continue;
        }
        if (o.kind == PathOp::Kind::Rename) {
            if (!o.newName.empty()) op.QueueRename(item.get(), o.newName.c_str(), src);
            continue;
        }
        const std::wstring dstDir = pathutil::ToShellPath(o.dstDir);
        ComPtr<IShellItem> dest;
        if (dstDir.empty() ||
            FAILED(SHCreateItemFromParsingName(dstDir.c_str(), nullptr, IID_IShellItem,
                                               reinterpret_cast<void**>(&dest))) ||
            !dest) {
            LogDbg(L"[shellops] 批量操作跳过（取不到目标目录）：%s -> %s", src.c_str(),
                   dstDir.c_str());
            continue;
        }
        const wchar_t* name = o.newName.empty() ? nullptr : o.newName.c_str();
        if (o.kind == PathOp::Kind::Move)
            op.QueueMove(item.get(), dest.get(), name, src);
        else
            op.QueueCopy(item.get(), dest.get(), name, src);
    }

    shellopexec::ItemOutcome outcome;
    const bool allOk = op.Commit(why, &outcome);
    if (okFlags) {
        // 用**归一化后**的路径去比：排进队列时用的就是它，shell 回传的解析名
        // 与它同源。拿原始串比，超长路径（带 \\?\ 前缀）会对不上。
        std::vector<std::wstring> srcs;
        srcs.reserve(ops.size());
        for (const auto& o : ops) srcs.push_back(pathutil::ToShellPath(o.src));
        *okFlags = MatchDoneToOps(srcs, outcome.done);
    }
    if (!allOk)
        LogDbg(L"[shellops] 批量操作未全成功：完成 %zu / 失败 %zu / 共 %zu", outcome.done.size(),
               outcome.failed.size(), ops.size());
    return allOk;
}

}  // namespace shellops
