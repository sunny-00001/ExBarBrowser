# -*- coding: utf-8 -*-
"""抓屏归属诊断：为什么 IsWindowVisible 为真、BitBlt 却抓到壁纸。"""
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
gdi32 = ctypes.windll.gdi32

user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
user32.SetProcessDpiAwarenessContext.restype = wt.BOOL
user32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.ClientToScreen.argtypes = [wt.HWND, ctypes.POINTER(wt.POINT)]
user32.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.IsIconic.argtypes = [wt.HWND]
user32.IsZoomed.argtypes = [wt.HWND]
user32.WindowFromPoint.argtypes = [wt.POINT]
user32.WindowFromPoint.restype = wt.HWND
user32.GetAncestor.argtypes = [wt.HWND, ctypes.c_uint]
user32.GetAncestor.restype = wt.HWND
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.GetForegroundWindow.restype = wt.HWND
user32.GetDesktopWindow.restype = wt.HWND
user32.GetDC.argtypes = [wt.HWND]
user32.GetDC.restype = wt.HDC
user32.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
gdi32.GetPixel.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
gdi32.GetPixel.restype = wt.DWORD

ok = user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
print("SetProcessDpiAwarenessContext(-4) =", ok, "err=", ctypes.get_last_error())


def info(h, label):
    cls = ctypes.create_unicode_buffer(256)
    ttl = ctypes.create_unicode_buffer(512)
    user32.GetClassNameW(h, cls, 256)
    user32.GetWindowTextW(h, ttl, 512)
    r = wt.RECT()
    user32.GetWindowRect(h, ctypes.byref(r))
    cr = wt.RECT()
    user32.GetClientRect(h, ctypes.byref(cr))
    pt = wt.POINT(0, 0)
    user32.ClientToScreen(h, ctypes.byref(pt))
    pid = wt.DWORD()
    user32.GetWindowThreadProcessId(h, ctypes.byref(pid))
    print("%s hwnd=%d pid=%d cls=%r title=%r" % (label, h, pid.value, cls.value, ttl.value))
    print("   windowrect=(%d,%d,%d,%d) client=(%dx%d) clientOrigin=(%d,%d)"
          % (r.left, r.top, r.right, r.bottom, cr.right, cr.bottom, pt.x, pt.y))
    print("   visible=%d iconic=%d zoomed=%d"
          % (user32.IsWindowVisible(h), user32.IsIconic(h), user32.IsZoomed(h)))
    return r, pt, cr


def who(h, x, y):
    p = wt.POINT(x, y)
    w = user32.WindowFromPoint(p)
    root = user32.GetAncestor(w, 2) if w else 0
    cls = ctypes.create_unicode_buffer(256)
    if w:
        user32.GetClassNameW(w, cls, 256)
    print("   WindowFromPoint(%d,%d) -> %d cls=%r  root=%d  ==main? %s"
          % (x, y, w, cls.value, root, "YES" if root == h else "NO"))


def main():
    tag = "diag"
    profile = ROOT / ".probe" / ("boot_" + tag)
    tmpdir = profile / "tmp"
    data = profile / "data"
    data.mkdir(parents=True, exist_ok=True)
    tmpdir.mkdir(parents=True, exist_ok=True)
    sfile = data / "settings.json"
    cfg = {}
    if sfile.exists():
        try:
            cfg = json.loads(sfile.read_text(encoding="utf-8"))
        except Exception:
            cfg = {}
    cfg["customFileList"] = True
    cfg["acrylicBackdrop"] = True
    cfg["themeMode"] = "dark"
    sfile.write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding="utf-8")

    env = dict(os.environ)
    env["EXBARBROWSER_PROFILE"] = str(profile)
    env["EXBARBROWSER_MULTI"] = "1"
    env["TEMP"] = str(tmpdir)
    env["TMP"] = str(tmpdir)

    proc = subprocess.Popen([str(ROOT / "ExBarBrowser.rv3.exe")], env=env, cwd=str(ROOT),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t0 = time.perf_counter()
    CB = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    found = []
    try:
        while time.perf_counter() - t0 < 15:
            found.clear()

            def cb(h, _):
                p = wt.DWORD()
                user32.GetWindowThreadProcessId(h, ctypes.byref(p))
                if p.value == proc.pid:
                    found.append(h)
                return True

            user32.EnumWindows(CB(cb), 0)
            vis = [h for h in found if user32.IsWindowVisible(h)]
            if vis:
                break
            time.sleep(0.01)
        dt = (time.perf_counter() - t0) * 1000
        print("\n=== 首次出现可见顶层窗口: +%.0f ms，共 %d 个顶层窗口 ===" % (dt, len(found)))
        for h in found:
            info(h, "  top")
        if not vis:
            print("!! 没找到可见窗口")
            return 1
        h = vis[0]
        r, pt, cr = info(h, "\n主窗口")

        cx, cy = pt.x + cr.right // 2, pt.y + cr.bottom // 2
        print("\n--- 归属确认（客户区中心 %d,%d）---" % (cx, cy))
        who(h, cx, cy)

        hdc = user32.GetDC(None)
        print("\n--- 屏幕像素采样（GetPixel，屏幕坐标）---")
        for name, (sx, sy) in {
            "客户区中心": (cx, cy),
            "客户区左上+40": (pt.x + 40, pt.y + 40),
            "客户区右下-40": (pt.x + cr.right - 40, pt.y + cr.bottom - 40),
            "窗口标题栏": (r.left + 200, r.top + 10),
        }.items():
            px = gdi32.GetPixel(hdc, sx, sy)
            print("   %-14s (%d,%d) = #%06X" % (name, sx, sy, px & 0xFFFFFF))
        user32.ReleaseDC(None, hdc)

        print("\n--- 1.5s 后复查 ---")
        time.sleep(1.5)
        info(h, "主窗口")
        who(h, cx, cy)
        hdc = user32.GetDC(None)
        px = gdi32.GetPixel(hdc, cx, cy)
        print("   客户区中心 = #%06X" % (px & 0xFFFFFF))
        user32.ReleaseDC(None, hdc)

        print("\n前台窗口 =", user32.GetForegroundWindow(), " 主窗口 =", h)
    finally:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
