# -*- coding: utf-8 -*-
"""启动期完整日志采集：跑满 N 秒，输出全部日志行（不筛选）。

用于找"首屏之后还在跑什么"——那才是用户感知的"陆续渲染"。
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(r"E:\ExBarBrowser")
user32 = ctypes.windll.user32
user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
user32.SetProcessDpiAwarenessContext.restype = wt.BOOL
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))


def main():
    exe_name = sys.argv[1] if len(sys.argv) > 1 else "ExBarBrowser.exe"
    wait_s = float(sys.argv[2]) if len(sys.argv) > 2 else 6.0
    tag = sys.argv[3] if len(sys.argv) > 3 else "full"
    acrylic = (sys.argv[4] != "0") if len(sys.argv) > 4 else True
    noprefetch = (sys.argv[5] == "1") if len(sys.argv) > 5 else False

    profile = ROOT / ".probe" / ("log_" + tag)
    tmpdir = profile / "tmp"
    data = profile / "data"
    data.mkdir(parents=True, exist_ok=True)
    tmpdir.mkdir(parents=True, exist_ok=True)
    log = tmpdir / "ExBarBrowser.log"
    for p in (log, tmpdir / "ExBarBrowser.log.1"):
        if p.exists():
            p.unlink()
    sfile = data / "settings.json"
    cfg = {"customFileList": True, "acrylicBackdrop": acrylic, "themeMode": "dark",
           # 固定视图档位：新 profile 的 viewPrefsMigrated=false 会触发迁移 +
           # "导航后 120ms×25 重套"，既改视图又给启动计时掺入 25 次重套开销。
           "viewMode": 5, "viewSysFolderMode": 5, "viewPrefsMigrated": True}
    sfile.write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding="utf-8")

    env = dict(os.environ)
    env["EXBARBROWSER_PROFILE"] = str(profile)
    env["EXBARBROWSER_MULTI"] = "1"
    env["TEMP"] = str(tmpdir)
    env["TMP"] = str(tmpdir)
    if noprefetch:
        env["EXBARBROWSER_NO_PREFETCH"] = "1"

    proc = subprocess.Popen([str(ROOT / exe_name)], env=env, cwd=str(ROOT),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    CB = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    t0 = time.perf_counter()
    shown_at = None
    try:
        while time.perf_counter() - t0 < wait_s:
            if shown_at is None:
                hit = []

                def cb(h, _):
                    p = wt.DWORD()
                    user32.GetWindowThreadProcessId(h, ctypes.byref(p))
                    if p.value == proc.pid and user32.IsWindowVisible(h):
                        b = ctypes.create_unicode_buffer(64)
                        user32.GetClassNameW(h, b, 64)
                        if b.value == "ExBarBrowser_Main":
                            hit.append(h)
                    return True

                user32.EnumWindows(CB(cb), 0)
                if hit:
                    shown_at = (time.perf_counter() - t0) * 1000
                    print("窗口可见于探针计时 +%.0f ms" % shown_at)
            time.sleep(0.02)
    finally:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
        time.sleep(0.5)

    txt = log.read_bytes().decode("utf-16-le", "replace") if log.exists() else ""
    lines = txt.splitlines()
    print("日志共 %d 行\n" % len(lines))

    # 按时间戳聚合：每行的 [+ N ms] 是距第一条日志的毫秒
    pat = re.compile(r"^\[\+\s*(\d+)\s*ms\]\s*(.*)$")
    prev = 0
    print("%-9s %-7s %s" % ("累计ms", "间隔ms", "内容"))
    for ln in lines:
        m = pat.match(ln.strip())
        if not m:
            continue
        ms = int(m.group(1))
        body = m.group(2)
        print("%-9d %-7d %s" % (ms, ms - prev, body[:150]))
        prev = ms


if __name__ == "__main__":
    main()
