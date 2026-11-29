// 地址栏输入的"命令 / 程序"语义识别（Explorer / Opus 同口径）。
//
// 【为什么要单独成文件】app_nav.cpp 已到 500 行硬规则边界，解析逻辑是一段
// 独立的纯函数（不碰窗口、不碰 shell），放这里既能单测，又不让导航编排文件
// 再涨行。调用方只有 App::NavigateInPane 一处。
//
// Explorer / Opus 地址栏里敲 cmd、notepad、https://... 回车是**执行**，不是
// "导航到一个叫 cmd 的目录"。项目原来只有"磁盘上存在的文件"才交给
// ShellExecuteW，裸命令名落到 BrowseToObject 必然失败 —— 用户输入 cmd 报
// "无法打开"的根因就在这里。
//
// 判据（宁可漏判，不可误判）：
//   · 命名空间（::{GUID} / shell:）不是命令 —— 必须排除，否则 "::{...}" 会
//     被当成程序名丢给 shell；
//   · URL（含 ://）整体作为 file 交给 ShellExecuteW；
//   · 含路径分隔符 / 盘符冒号 → 是路径，仍走目录/文件语义（不能把
//     C:\Windows 这类输入误当成命令）；
//   · 其余"首字母开头、可带空格分隔参数"的裸 token → 命令。
// 误判代价："不存在的目录名"（不含分隔符）会被当命令执行，ShellExecuteW 失败
// 后仍是"无法打开"，与现状相同 —— 不会误执行到用户的真实程序。
#pragma once
#include "common.h"
#include "nav_path.h"

namespace shellcmd {

struct Command {
    bool isCommand = false;
    std::wstring file;
    std::wstring args;
};

inline Command Parse(const std::wstring& s) {
    if (s.empty()) return {};
    if (nav::IsNamespace(s) || s.rfind(L"shell:", 0) == 0) return {};
    if (s.find(L"://") != std::wstring::npos) return {true, s, L""};
    const size_t sp = s.find_first_of(L" \t");
    const std::wstring exe = s.substr(0, sp);
    const std::wstring args = sp == std::wstring::npos ? L"" : s.substr(sp + 1);
    if (exe.empty()) return {};
    const wchar_t c = exe.front();
    const bool alpha = (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
    if (!alpha) return {};
    if (exe.find(L'\\') != std::wstring::npos || exe.find(L'/') != std::wstring::npos ||
        exe.find(L':') != std::wstring::npos)
        return {};
    return {true, exe, args};
}

}  // namespace shellcmd
