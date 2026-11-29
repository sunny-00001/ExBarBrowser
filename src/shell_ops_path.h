// 按**完整路径**的文件操作（撤销/重做专用）。
//
// 【为什么与视图作用域的那组分开】
// 撤销时，目标**已经不在当前视图里**了（移动过的文件到了别的目录，
// 复制出来的副本在别处）。于是：
//   · "Selection" 语义（作用于用户碰巧选中的东西）用不了；
//   · RenameTo 的"目标必须在当前视图里"校验也过不了 ——
//     而那条校验的用意是"不要凭空操作视图外的目录"，撤销恰恰必须操作视图外。
//
// 所以这里另开一组**按完整路径**的文件操作，只被撤销栈调用，
// 不参与命令路径 —— 命令路径（file.* / fs.*）仍然只有一份实现。
//
// 共同点：都走 IFileOperation、冲突时**改名**而不是覆盖
//（FOF_RENAMEONCOLLISION），绝不静默覆盖用户文件。
//
// 【2026-11-28：单条 API 已并入批量】
// 以前这里有 RenamePath / MovePathTo / CopyPathTo / DeletePath 四个单条函数，
// 撤销栈逐项循环调用它们。那等于"每个文件一次独立的 shell 操作"：撤销一条
// 影响 30 个文件的记录会依次弹出 30 个系统进度框，取消只对其中一个生效。
// 现在只剩 ApplyPathOps（整批一次 IFileOperation），单条版本没有调用方，
// 已删除 —— 留着就是第二份实现，迟早与批量版行为分叉。
//
// 放在独立文件而不是 shell_ops.cpp 里：shell_ops.cpp 的其余部分是
// "视图作用域"的 shell 操作（选中/排序/分组/隐藏/新建…）。两种作用域
// 混在一个文件里，读的人要一路翻到文件末尾才知道还有另一套语义。
#pragma once
#include <string>
#include <vector>

#include "common.h"

namespace shellops {

// 批量（撤销/重做专用）：整批合成**一次** IFileOperation。
//
// 【为什么必须合成一次】逐项各起一次 IFileOperation 时，进度框的数量与
// "文件操作次数"绑死；想少弹框就只能 FOF_SILENT 把进度全关掉 ——
// 那对大批量复制更糟（几十分钟没有任何反馈、也无法取消）。
// 资源管理器撤销一整批只弹一个框、一次取消全停，这里以前与它不同。
struct PathOp {
    enum class Kind { Rename, Move, Copy, Delete };
    Kind kind = Kind::Delete;
    std::wstring src;      // 被操作的项（Delete 就是被删的那个）
    std::wstring dstDir;   // Move/Copy 的目标目录
    std::wstring newName;  // Rename/Move/Copy 的新名字（空 = 保留原名）
};

// 整批执行。返回 true = **全部**成功。
//
// okFlags（可空）按 ops 下标回填逐项成败；判据是"这一项是否出现在 shell 的
// 完成清单里"—— 不在就是失败（用户中途取消时，未轮到的项正是这种情形）。
// 调用方据此只保留真正没做成的项，避免"已撤掉的项以后每次重试都失败"。
bool ApplyPathOps(HWND owner, const std::vector<PathOp>& ops, std::vector<bool>* okFlags = nullptr,
                  std::wstring* why = nullptr);

// 纯函数：把"完成清单"映射成逐项成败（不碰 COM，可单测）。
//
// 【判据只能是**解析名相等**】shell 回传的是项的解析名，与我们排进队列的路径
// 同源；不做"父目录/前缀"推断 —— 推断会在"同名不同目录"时把 A 的成功
// 记到 B 头上，那等于把没撤成的项从记录里剔掉（用户以为撤回了）。
// 忽略大小写与尾斜杠：这两处差异在 Windows 路径上不构成不同文件。
std::vector<bool> MatchDoneToOps(const std::vector<std::wstring>& srcs,
                                 const std::vector<std::wstring>& done);

}  // namespace shellops
