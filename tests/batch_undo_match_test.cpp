// 批量文件操作的"逐项结果回填"自测（src/shell_ops_path.h 的 MatchDoneToOps）。
//
// 【为什么这条判据值得单测】批量撤销/重做把 N 项合成一次 IFileOperation 之后，
// 只剩一个整体成败；而撤销记录必须**逐项**记账：
//   · 把没做成的项当成功 → 从记录里剔掉，用户以为撤回了，文件其实没回去；
//   · 把做成的项当失败 → 记录永久卡在栈顶，每次撤销都在重试同一批。
// 两个方向的错都不会报错、不会崩，只会让"撤销"这个功能悄悄失真 ——
// 所以匹配规则必须是纯函数、必须被钉住。
//
// 匹配是**相等**而不是前缀/父目录推断：推断会在"同名不同目录"时把
// C:\a\x.txt 的成功记到 C:\b\x.txt 头上。这条下面专门有用例。
//
// 编译（在 ExBarBrowser/ 下，或直接 bash tests/run_all.sh batch_undo）：
//   clang++ -std=c++20 -O1 -DUNICODE -D_UNICODE -DWINVER=0x0A00 \
//     -D_WIN32_WINNT=0x0A00 -D_WIN32_IE=0x0A00 -Isrc tests/batch_undo_match_test.cpp \
//     src/shell_ops_path.cpp src/shell_op_exec.cpp ... （依赖见 tests/run_all.sh）
#include <cstdio>
#include <string>
#include <vector>

#include "shell_ops_path.h"

namespace {

int g_fail = 0;

void Check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

std::vector<bool> Match(const std::vector<std::wstring>& srcs,
                        const std::vector<std::wstring>& done) {
    return shellops::MatchDoneToOps(srcs, done);
}

}  // namespace

int main() {
    std::printf("精确命中\n");
    {
        const auto ok = Match({L"C:\\a\\x.txt", L"C:\\a\\y.txt"}, {L"C:\\a\\y.txt"});
        Check(ok.size() == 2, "结果长度与源清单一致");
        Check(!ok[0], "没出现在完成清单里的项 = 失败");
        Check(ok[1], "出现在完成清单里的项 = 成功");
    }

    std::printf("\n大小写与尾斜杠不构成差异\n");
    {
        const auto ok = Match({L"C:\\A\\X.TXT"}, {L"c:\\a\\x.txt"});
        Check(ok[0], "大小写不同仍算同一项");

        const auto ok2 = Match({L"C:\\dir\\"}, {L"C:\\dir"});
        Check(ok2[0], "尾斜杠不同仍算同一项");
    }

    std::printf("\n只认相等，不做父目录/前缀推断\n");
    {
        // 同名不同目录：绝不能让 A 的成功算到 B 头上。
        const auto ok = Match({L"C:\\a\\x.txt", L"C:\\b\\x.txt"}, {L"C:\\a\\x.txt"});
        Check(ok[0], "真正完成的那一项算成功");
        Check(!ok[1], "同名不同目录的另一项**不能**被算成功");

        // 前缀相同但名字更长：长度不同直接排除。
        const auto ok2 = Match({L"C:\\a\\x.txt"}, {L"C:\\a\\x.txt.bak"});
        Check(!ok2[0], "前缀相同但名字不同 = 不匹配");
    }

    std::printf("\n空名不参与匹配\n");
    {
        // shell 某些实现不给 IShellItem，解析名会退化成空串。
        // 空串若参与比较，就成了"通配"——所有项都会被记成成功。
        const auto ok = Match({L"C:\\a\\x.txt"}, {L""});
        Check(!ok[0], "完成清单里的空名不会把任何项算成功");

        const auto ok2 = Match({L""}, {L""});
        Check(!ok2[0], "源路径为空时不判成功（该由调用方提前跳过）");
    }

    std::printf("\n完成清单更长/更短都不影响下标对应\n");
    {
        const auto ok = Match({L"C:\\a", L"C:\\b"}, {L"C:\\zzz", L"C:\\b", L"C:\\a"});
        Check(ok.size() == 2, "结果长度只看源清单");
        Check(ok[0] && ok[1], "两项都在完成清单里（顺序无关）");
    }

    std::printf("\n空源清单\n");
    {
        const auto ok = Match({}, {L"C:\\a"});
        Check(ok.empty(), "没有源项就没有逐项结果");
    }

    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 项失败\n", g_fail);
    return 1;
}
