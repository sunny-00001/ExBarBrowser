# -*- coding: utf-8 -*-
"""主程序三档位干净截图（不带 --ai ⇒ 无 AI 面板遮挡）。
切档位靠直接写 profile 的 settings.json 再启动（改文件不影响已运行实例，
所以每档一次独立进程）。"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import grab as G

ROOT = Path(r"E:\ExBarBrowser")
EXE = ROOT / "ExBarBrowser.bdtest.exe"
OUT = Path(__file__).resolve().parent

user32 = ctypes.windll.user32
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))


def find_main(pid):
    res = []
    WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(h, _):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(h):
            r = wt.RECT()
            user32.GetWindowRect(h, ctypes.byref(r))
            if (r.right - r.left) > 500 and (r.bottom - r.top) > 400:
                res.append((h, (r.left, r.top, r.right, r.bottom)))
        return True

    user32.EnumWindows(WNDENUMPROC(cb), 0)
    return res


def run_mode(mode, tag):
    profile = ROOT / ".probe" / ("clean_%s" % tag)
    data = profile / "data"
    data.mkdir(parents=True, exist_ok=True)
    sfile = data / "settings.json"
    cfg = {}
    if sfile.exists():
        try:
            cfg = json.loads(sfile.read_text(encoding="utf-8"))
        except Exception:
            cfg = {}
    cfg["backdropMode"] = mode
    cfg["themeMode"] = "light"
    sfile.write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding="utf-8")

    env = dict(os.environ)
    env["EXBARBROWSER_PROFILE"] = str(profile)
    env["EXBARBROWSER_MULTI"] = "1"
    proc = subprocess.Popen([str(EXE)], env=env, cwd=str(ROOT),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(6.0)
        hs = find_main(proc.pid)
        if not hs:
            print("  no window")
            return
        h, rect = hs[0]
        # 置顶但不抢焦点（不抢前台，避免影响用户）
        user32.SetWindowPos(h, ctypes.c_void_p(-1), 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0010)
        time.sleep(1.2)
        print("  [%s] rect=%s" % (mode, rect))
        bmp = OUT / ("c_%s" % mode)
        G.grab(bmp, rect)
        # 分区裁剪：左缘（标签栏/书签栏/状态栏区）与内容区
        l, t, r, b = rect
        full = OUT / ("c_%s_full.bmp" % mode)
        G._crop_bmp(str(full), str(OUT / ("c_%s_left.png" % mode)), (l, t, l + 150, b))
        G._crop_bmp(str(full), str(OUT / ("c_%s_bottom.png" % mode)), (l, b - 60, r, b))
        G._crop_bmp(str(full), str(OUT / ("c_%s_top.png" % mode)), (l, t, r, t + 90))
    finally:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
        time.sleep(1.0)


if __name__ == "__main__":
    for m in sys.argv[1:] or ["off", "mica", "micaalt"]:
        run_mode(m, m)
