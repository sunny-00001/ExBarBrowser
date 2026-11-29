# -*- coding: utf-8 -*-
"""探针矩阵跑批（PrintWindow 路径，N 次采样取众数）。

【为什么必须多次采样】同一配置连续 5 次运行，读数在两个值之间跳动
（浅色 Mica Alt: ecdcd0 / e8e8e8）⇒ DWM 材质层是否已带上壁纸色调存在时序差异，
单次读数不可信 ⇒ 所有 case 跑 N 次取**众数**。

【读数的语义（已验证）】PrintWindow(PW_CLIENTONLY|PW_RENDERFULLCONTENT)
返回的是**框延伸遮罩重映射后的最终值**，即 result = 材质 + 内容×(255−材质)/255。
由此：
  · q2（黑段，内容=0）  ⇒ 读数 **就是材质亮度本身**
  · q1（品红哨兵，G=0）  ⇒ 读数的 **G 通道 = 材质亮度**（R/B 恒 255）
两条互相印证，可交叉校验。

用法：python run_matrix2.py [repeat]
"""
import subprocess
import sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
EXE = HERE / "probe_backdrop2.exe"

# 参数：dark bd attr17 host accent alpha paint extend frameless child selfTest
CASES = [
    ("light-mica-ext",        (0, 2, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("light-micaalt-ext",     (0, 4, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("light-acrylic-ext",     (0, 3, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("dark-mica-ext",         (1, 2, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("dark-micaalt-ext",      (1, 4, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("dark-acrylic-ext",      (1, 3, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("light-host-noattr17",   (0, 0, 0, 1, 0, 128, 1, 0, 0, 0, 1)),
    ("light-host-attr17",     (0, 0, 1, 1, 0, 128, 1, 0, 0, 0, 1)),
    ("dark-host-noattr17",    (1, 0, 0, 1, 0, 128, 1, 0, 0, 0, 1)),
    ("dark-host-attr17",      (1, 0, 1, 1, 0, 128, 1, 0, 0, 0, 1)),
    ("light-accent-a0",       (0, 0, 0, 0, 1, 0,   1, 0, 0, 0, 1)),
    ("light-accent-a90",      (0, 0, 0, 0, 1, 90,  1, 0, 0, 0, 1)),
    ("light-accent-a128",     (0, 0, 0, 0, 1, 128, 1, 0, 0, 0, 1)),
    ("light-accent-a255",     (0, 0, 0, 0, 1, 255, 1, 0, 0, 0, 1)),
    ("dark-accent-a128",      (1, 0, 0, 0, 1, 128, 1, 0, 0, 0, 1)),
    ("light-off",             (0, 0, 0, 0, 0, 128, 1, 0, 0, 0, 1)),
]


def parse(out):
    rec = {}
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("SELFTEST"):
            rec["pw"] = s.split("=")[1].split()[0]
        elif s.startswith("q1_sentinel="):
            for part in s.split():
                k, _, v = part.partition("=")
                rec[k] = v
        elif s.startswith("child_center="):
            rec["child"] = s.split("=", 1)[1].split()[0]
    return rec


def run_case(args, repeat):
    runs = []
    for _ in range(repeat):
        cmd = [str(EXE)] + [str(a) for a in args]
        try:
            p = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
            runs.append(parse(p.stdout))
        except subprocess.TimeoutExpired:
            pass
    if not runs:
        return None
    agg = {}
    for key in ("q1_sentinel", "q2_black", "q3_gray", "q4_white"):
        vals = [r[key] for r in runs if key in r]
        agg[key] = Counter(vals).most_common(1)[0][0] if vals else ""
        agg[key + "_n"] = f"{Counter(vals).most_common(1)[0][1]}/{len(vals)}"
    ch = [r["child"] for r in runs if "child" in r]
    agg["child"] = Counter(ch).most_common(1)[0][0] if ch else ""
    return agg


def main():
    repeat = int(sys.argv[1]) if len(sys.argv) > 1 else 5
    if not EXE.exists():
        print("probe_backdrop2.exe 不存在，先跑 build_probe2.py")
        return 1
    rows = []
    for label, args in CASES:
        agg = run_case(args, repeat)
        rows.append((label, agg))
        print(f"[done] {label}", flush=True)

    print()
    print("=" * 112)
    print(f"{'CASE':<22}{'q1哨兵':<9}{'G':<5}{'q2黑(材质)':<13}{'众数':<7}{'q3灰':<9}{'q4白':<9}child")
    print("=" * 112)
    for label, a in rows:
        if not a:
            print(f"{label:<22}ERR")
            continue
        q1 = a.get("q1_sentinel", "")
        g = ""
        if len(q1) == 6:
            try:
                g = str(int(q1[2:4], 16))
            except ValueError:
                g = ""
        q2 = a.get("q2_black", "")
        rgb = ""
        if len(q2) == 6:
            try:
                v = int(q2, 16)
                rgb = f"({v & 0xFF},{(v >> 8) & 0xFF},{(v >> 16) & 0xFF})"
            except ValueError:
                pass
        print(f"{label:<22}{q1:<9}{g:<5}{q2:<9}{rgb:<14}{a.get('q2_black_n',''):<7}"
              f"{a.get('q3_gray',''):<9}{a.get('q4_white',''):<9}{a.get('child','')}")
    print("=" * 112)
    return 0


if __name__ == "__main__":
    sys.exit(main())
