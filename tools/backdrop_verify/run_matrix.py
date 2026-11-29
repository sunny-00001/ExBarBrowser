# -*- coding: utf-8 -*-
"""探针矩阵跑批（PrintWindow 路径）。

为什么不用屏幕抓屏：本机会话处于锁屏态时，LockScreenBackstopFrame 盖住全屏，
屏幕抓屏读到的是锁屏壁纸（实测品红哨兵扫描 0 像素）⇒ 读数全不可信。
改用 PrintWindow(PW_CLIENTONLY|PW_RENDERFULLCONTENT) 在**探针进程内**读回
DWM 合成结果：不依赖屏幕可见性、不依赖 z 序、不受 DPI 虚拟化影响。

用法：python run_matrix.py
输出：文本表格（stdout 解析探针的 SELFTEST 段）
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
EXE = HERE / "probe_backdrop2.exe"

# (标签, 参数组)
# 参数：dark bd attr17 host accent alpha paint extend frameless child selfTest
CASES = [
    # ── 基线：无材质 ─────────────────────────────────────────────
    ("light-off-paint",        (0, 0, 0, 0, 0, 128, 1, 0, 0, 0, 1)),
    ("dark-off-paint",         (1, 0, 0, 0, 0, 128, 1, 0, 0, 0, 1)),
    # ── 缺口 1：属性 17（USE_HOSTBACKDROPBRUSH）────────────────────
    ("light-host-noattr17",    (0, 0, 0, 1, 0, 128, 0, 0, 0, 0, 1)),
    ("light-host-attr17",      (0, 0, 1, 1, 0, 128, 0, 0, 0, 0, 1)),
    ("dark-host-noattr17",     (1, 0, 0, 1, 0, 128, 0, 0, 0, 0, 1)),
    ("dark-host-attr17",       (1, 0, 1, 1, 0, 128, 0, 0, 0, 0, 1)),
    # ── 缺口 2：Mica(2) vs MicaAlt(4) vs Acrylic(3) ───────────────
    ("light-mica-extend",      (0, 2, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("light-micaalt-extend",   (0, 4, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("light-acrylic-extend",   (0, 3, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("dark-mica-extend",       (1, 2, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("dark-micaalt-extend",    (1, 4, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    ("dark-acrylic-extend",    (1, 3, 0, 0, 0, 128, 1, 1, 0, 0, 1)),
    # ── 缺口 3：旧 API SetWindowCompositionAttribute ───────────────
    ("light-accent-a90",       (0, 0, 0, 0, 1, 90,  1, 0, 0, 0, 1)),
    ("light-accent-a128",      (0, 0, 0, 0, 1, 128, 1, 0, 0, 1, 1)),
    ("light-accent-a255",      (0, 0, 0, 0, 1, 255, 1, 0, 0, 0, 1)),
    ("dark-accent-a128",       (1, 0, 0, 0, 1, 128, 1, 0, 0, 0, 1)),
    # ── 宿主材质 + GDI 子窗口（路线③ 的硬限制）────────────────────
    ("light-host-attr17-child",(0, 0, 1, 1, 0, 128, 1, 0, 0, 1, 1)),
    # ── frameless 变体 ──────────────────────────────────────────
    ("light-frameless-base",   (0, 0, 0, 0, 0, 128, 0, 0, 1, 0, 1)),
    ("light-frameless-accent", (0, 0, 0, 0, 1, 128, 0, 0, 1, 0, 1)),
    # ── 纯材质锚色：extend + 不画底色（客户区保持未绘制）──────────
    # PrintWindow 读到的是"遮罩重映射后的中间结果"；不画底色时等价于材质原色
    ("light-mica-ext-nopaint",    (0, 2, 0, 0, 0, 128, 0, 1, 0, 0, 1)),
    ("light-micaalt-ext-nopaint", (0, 4, 0, 0, 0, 128, 0, 1, 0, 0, 1)),
    ("light-acrylic-ext-nopaint", (0, 3, 0, 0, 0, 128, 0, 1, 0, 0, 1)),
    ("dark-mica-ext-nopaint",     (1, 2, 0, 0, 0, 128, 0, 1, 0, 0, 1)),
    ("dark-micaalt-ext-nopaint",  (1, 4, 0, 0, 0, 128, 0, 1, 0, 0, 1)),
    ("dark-acrylic-ext-nopaint",  (1, 3, 0, 0, 0, 128, 0, 1, 0, 0, 1)),
    # ── 旧 API 复核：干净版（不带 child），Alpha 三档 ───────────────
    ("light-accent-a0-clean",   (0, 0, 0, 0, 1, 0,   1, 0, 0, 0, 1)),
    ("light-accent-a90-clean",  (0, 0, 0, 0, 1, 90,  1, 0, 0, 0, 1)),
    ("light-accent-a128-clean", (0, 0, 0, 0, 1, 128, 1, 0, 0, 0, 1)),
    ("light-accent-a255-clean", (0, 0, 0, 0, 1, 255, 1, 0, 0, 0, 1)),
    ("dark-accent-a128-clean",  (1, 0, 0, 0, 1, 128, 1, 0, 0, 0, 1)),
    # ── 旧 API + 框延伸（旧 API 要求框延伸 = 0）─────────────────
    ("light-accent-a128-ext",   (0, 0, 0, 0, 1, 128, 1, 1, 0, 0, 1)),
    # ── 宿主材质：属性 17 有/无（干净对照）──────────────────────
    ("light-host-attr17-np",  (0, 0, 1, 1, 0, 128, 0, 0, 0, 0, 1)),
    ("light-host-noattr17-np",(0, 0, 0, 1, 0, 128, 0, 0, 0, 0, 1)),
    ("dark-host-attr17-np",   (1, 0, 1, 1, 0, 128, 0, 0, 0, 0, 1)),
    ("dark-host-noattr17-np", (1, 0, 0, 1, 0, 128, 0, 0, 0, 0, 1)),
    # ── 宿主材质 + 属性 17 + 框延伸（组合）──────────────────────
    ("light-host-attr17-ext", (0, 0, 1, 1, 0, 128, 1, 1, 0, 0, 1)),
]


def run_case(label, args):
    cmd = [str(EXE)] + [str(a) for a in args]
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    except subprocess.TimeoutExpired:
        return label, {"error": "timeout"}
    out = p.stdout
    rec = {"label": label}
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("SELFTEST"):
            rec["printWindow"] = s.split("=")[1].split()[0]
        elif s.startswith("q1_sentinel="):
            for part in s.split():
                k, _, v = part.partition("=")
                rec[k] = v
        elif s.startswith("child_center="):
            rec["child"] = s
        elif s.startswith("  hrDark"):
            rec["hr"] = s.strip()
    if "q1_sentinel" not in rec:
        rec["error"] = (out[-300:] + p.stderr[-300:]).strip()
    return label, rec


def hexrgb(h):
    """0xRRGGBB 字符串 → (r,g,b)"""
    try:
        v = int(h, 16)
    except Exception:
        return None
    return (v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF)


def main():
    if not EXE.exists():
        print("probe_backdrop2.exe 不存在，先跑 build_probe2.py")
        return 1
    rows = []
    for label, args in CASES:
        _, rec = run_case(label, args)
        rows.append((label, rec))
        print(f"[done] {label}", flush=True)

    print()
    print("=" * 108)
    print(f"{'CASE':<26}{'PW':<4}{'q1哨兵':<10}{'q2黑':<10}{'q3灰':<10}{'q4白':<10}{'备注'}")
    print("=" * 108)
    for label, rec in rows:
        if "error" in rec:
            print(f"{label:<26}{'ERR':<4}{rec['error'][:70]}")
            continue
        q1 = rec.get("q1_sentinel", "")
        note = ""
        if q1 and q1.lower() != "ff00ff":
            note = "⚠哨兵不符(读到的不是探针自身)"
        ch = rec.get("child", "")
        if ch:
            note = (note + " " + ch).strip()
        print(f"{label:<26}{rec.get('printWindow','?'):<4}"
              f"{q1:<10}{rec.get('q2_black',''):<10}{rec.get('q3_gray',''):<10}"
              f"{rec.get('q4_white',''):<10}{note}")
    print("=" * 108)
    return 0


if __name__ == "__main__":
    sys.exit(main())
