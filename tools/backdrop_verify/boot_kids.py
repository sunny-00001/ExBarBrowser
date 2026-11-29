# -*- coding: utf-8 -*-
"""列出主窗口全部子窗口（类名/矩形/可见性），定位状态栏为何缺席。"""
import ctypes
import ctypes.wintypes as wt
import json
import os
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
user32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.EnumChildWindows.argtypes = [wt.HWND, ctypes.c_void_p, wt.LPARAM]
user32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]

user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))


def main():
    exe_name = sys.argv[1] if len(sys.argv) > 1 else "ExBarBrowser.exe"
    profile = ROOT / ".probe" / "kids"
    tmpdir = profile / "tmp"
    data = profile / "data"
    data.mkdir(parents=True, exist_ok=True)
    tmpdir.mkdir(parents=True, exist_ok=True)
    sfile = data / "settings.json"
    cfg = {"customFileList": True, "acrylicBackdrop": True, "themeMode": "dark"}
    sfile.write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding="utf-8")

    env = dict(os.environ)
    env["EXBARBROWSER_PROFILE"] = str(profile)
    env["EXBARBROWSER_MULTI"] = "1"
    env["TEMP"] = str(tmpdir)
    env["TMP"] = str(tmpdir)

    proc = subprocess.Popen([str(ROOT / exe_name)], env=env, cwd=str(ROOT),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    CB = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    hwnd = 0
    t0 = time.perf_counter()
    try:
        while time.perf_counter() - t0 < 15:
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
                hwnd = hit[0]
                break
            time.sleep(0.01)
        if not hwnd:
            print("no main window")
            return 1
        time.sleep(1.5)

        cr = wt.RECT()
        user32.GetClientRect(hwnd, ctypes.byref(cr))
        user32.ClientToScreen.argtypes = [wt.HWND, ctypes.POINTER(wt.POINT)]
        org = wt.POINT(0, 0)
        user32.ClientToScreen(hwnd, ctypes.byref(org))
        wr = wt.RECT()
        user32.GetWindowRect(hwnd, ctypes.byref(wr))
        print("主窗口窗口矩形 = (%d,%d)-(%d,%d)  %dx%d"
              % (wr.left, wr.top, wr.right, wr.bottom,
                 wr.right - wr.left, wr.bottom - wr.top))
        print("客户区 = %dx%d  客户区屏幕起点 = (%d,%d)  客户区底 = %d"
              % (cr.right, cr.bottom, org.x, org.y, org.y + cr.bottom))

        user32.GetParent.argtypes = [wt.HWND]
        user32.GetParent.restype = wt.HWND
        rows = []

        def each(h, _):
            b = ctypes.create_unicode_buffer(128)
            user32.GetClassNameW(h, b, 128)
            r = wt.RECT()
            user32.GetWindowRect(h, ctypes.byref(r))
            rows.append((b.value, r.left - org.x, r.top - org.y, r.right - r.left,
                         r.bottom - r.top, user32.IsWindowVisible(h),
                         user32.GetParent(h) == hwnd))
            return True

        user32.EnumChildWindows(hwnd, CB(each), 0)
        print("\n%-34s %6s %6s %6s %6s %4s %s" % ("类名(客户区坐标)", "x", "y", "w", "h", "可见", "直属"))
        for cls, x, y, w, h, v, direct in rows:
            print("%-34s %6d %6d %6d %6d %4d %s" % (cls, x, y, w, h, v,
                                                    "是" if direct else "否"))

        # 直接读配置里的 statusbar
        try:
            txt = sfile.read_text(encoding="utf-8")
            print("\nsettings.json:", txt.replace("\n", " "))
        except OSError:
            pass
        # 程序可能回写了配置
        try:
            print("data 目录:", sorted(p.name for p in data.iterdir()))
        except OSError:
            pass
    finally:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
