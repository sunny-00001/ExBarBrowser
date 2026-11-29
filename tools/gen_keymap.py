#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""gen_keymap.py —— 键位默认表「数据 -> 代码」生成器（ExBarBrowser）

单一真相：`data/keymap.json`（与 ExBar mod 的 data/defaults/keymap.json 同格式）。
本脚本由它生成 `src/keymap.gen.h`，供 keymap.cpp 在「配置文件缺失/损坏」时兜底。

为什么不再手抄一份到 C++：
    src/keymap.cpp 原来的 kDefaultHotkeys[] / kDefaultSeqs[] 是 json 的逐条副本
    （70 + 38 行）。改默认键要同时改 json 与 C++ 两处，漏一处就出现"装了 mod 的
    默认键、但本程序兜底还是旧键"的静默不一致。生成后只有一处真相。

用法：
    python tools/gen_keymap.py            # 由 json 重新生成 src/keymap.gen.h
    python tools/gen_keymap.py --check    # 只校验：生成物是否与**已提交**的 json 一致（CI 用）
退出码：0 = 一致/已写入；1 = --check 且过期；2 = 输入错误。

【--check 为什么比 HEAD 不比工作区】`data/keymap.json` 现在是运行期配置（改键直接
写它），同时又是本脚本的生成源。开发时在程序里改一个键，工作区那份就与出厂默认不同
—— 那是正常状态，不该判红。详见 load_committed()。
"""
import io
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KEYMAP = os.path.join(ROOT, "data", "keymap.json")
OUT = os.path.join(ROOT, "src", "keymap.gen.h")

BANNER = """// 由 tools/gen_keymap.py 从 data/keymap.json 生成 —— 不要手改本文件。
// 改默认键：编辑 data/keymap.json，再跑 python tools/gen_keymap.py。
// --check 会在 CI 里校验两者一致（过期即失败）。
"""


def cstr(s):
    """C++ 宽字符串字面量：转义反斜杠与引号。"""
    return 'L"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def render(data):
    hot = data.get("hotkeys", [])
    seq = data.get("sequences", [])
    lines = [BANNER, "#pragma once", "", "namespace keymap_gen {", ""]

    lines.append("// setting / command / 默认组合键（空串 = 用系统原生键，不占组合键）")
    lines.append("struct DefHotkey {")
    lines.append("    const wchar_t* setting;")
    lines.append("    const wchar_t* command;")
    lines.append("    const wchar_t* key;")
    lines.append("};")
    lines.append("")
    lines.append(f"inline constexpr DefHotkey kHotkeys[] = {{")
    for h in hot:
        lines.append("    {%s, %s, %s}," % (cstr(h["setting"]), cstr(h["command"]),
                                            cstr(h.get("key", ""))))
    lines.append("};")
    lines.append("")

    lines.append("struct DefSeq {")
    lines.append("    const wchar_t* seq;")
    lines.append("    const wchar_t* command;")
    lines.append("};")
    lines.append("")
    lines.append("inline constexpr DefSeq kSeqs[] = {")
    for s in seq:
        lines.append("    {%s, %s}," % (cstr(s["seq"]), cstr(s["command"])))
    lines.append("};")
    lines.append("")
    lines.append("}  // namespace keymap_gen")
    lines.append("")
    return "\n".join(lines)


def load():
    with io.open(KEYMAP, "r", encoding="utf-8-sig") as f:
        data = json.load(f)
    if not isinstance(data.get("hotkeys"), list) or not isinstance(data.get("sequences"), list):
        raise SystemExit("data/keymap.json 缺少 hotkeys/sequences 数组")
    return data


def load_committed():
    """--check 专用：读**已提交**的那份 data/keymap.json（HEAD 版本）。

    为什么不拿工作区那份比：`data/keymap.json` 现在是**运行期配置** —— 管理器改键、
    `hotkey.set` / `hotkey.clear` / `hotkey.reset` 都直接改写它；而它同时又是"出厂
    默认表"的生成源。于是开发时在跑着的程序里改一个键，工作区那份就变了，拿它跟
    `keymap.gen.h` 比必然红 —— 可那正是**该有的状态**（出厂默认本来就不该等于你
    自己的改动）。出厂默认 = 仓库里那一份，所以校验要比 HEAD。

    故意改默认键的流程不变：改工作区 → 跑 `python tools/gen_keymap.py` → 两份一起
    提交；提交后 HEAD 与 gen 又一致，`--check` 转绿。反过来说，只提交了
    data/keymap.json 却忘了重生成 gen，`--check` 照样红 —— 判据没变弱。

    拿不到 HEAD（导出源码包、无 git、浅克隆）时返回 None，调用方退回工作区那份。
    """
    try:
        out = subprocess.run(["git", "-C", ROOT, "show", "HEAD:data/keymap.json"],
                             capture_output=True, check=True)
        data = json.loads(out.stdout.decode("utf-8-sig"))
    except Exception:                                   # noqa: BLE001 —— 拿不到就退回工作区
        return None
    if not isinstance(data.get("hotkeys"), list) or not isinstance(data.get("sequences"), list):
        return None
    return data


def main():
    check = "--check" in sys.argv[1:]
    try:
        data = load()
    except SystemExit:
        raise
    except Exception as e:
        print("读取 data/keymap.json 失败:", e)
        return 2

    # --check 拿 HEAD 那份当"出厂默认"（见 load_committed 的说明）；生成用工作区那份。
    basis, basis_name = data, "data/keymap.json"
    if check:
        committed = load_committed()
        if committed is not None:
            basis, basis_name = committed, "HEAD:data/keymap.json"

    text = render(basis)
    old = None
    if os.path.exists(OUT):
        with io.open(OUT, "r", encoding="utf-8") as f:
            old = f.read()

    same = (old == text)
    if check:
        if same:
            print(f"OK keymap.gen.h 与 {basis_name} 一致"
                  f"（{len(basis['hotkeys'])} 热键 / {len(basis['sequences'])} 序列）")
            return 0
        print(f"FAIL src/keymap.gen.h 已过期：{basis_name} 里的出厂键改过但没重新生成。")
        print("     修：python tools/gen_keymap.py")
        return 1

    if same:
        print(f"OK 无变化（{len(data['hotkeys'])} 热键 / {len(data['sequences'])} 序列）")
        return 0
    with io.open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print(f"写入 src/keymap.gen.h（{len(data['hotkeys'])} 热键 / "
          f"{len(data['sequences'])} 序列）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
