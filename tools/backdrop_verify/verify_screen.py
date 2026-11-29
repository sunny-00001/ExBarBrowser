# -*- coding: utf-8 -*-
"""实跑主程序，用**屏幕像素**判定宿主材质是否真的上屏。

【为什么必须用屏幕像素】PrintWindow 对带 DC target 的窗口只返回 DC tree
内容、不含 GDI 层 ⇒ 用它判"材质有没有出现"会读到自己造出来的假象。
屏幕像素是真实合成结果。

【判据】
  · 客户区**空白处**（无子窗口覆盖）读数随档位变化 ⇒ 材质上屏了
  · 栏位文字还在 ⇒ DC tree 没吞掉 GDI

【纪律】
  · 不发合成输入、不抢焦点
  · 独占 profile（EXBARBROWSER_PROFILE 绝对路径 + EXBARBROWSER_MULTI=1）
  · 启动+操作+取证同脚本，finally 里 taskkill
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
EXE = ROOT / "ExBarBrowser.bdtest.exe"
PROFILE = Path(r"E:\ExBarBrowser\.probe\bd_screen")
BBCTL = ROOT / "tools" / "ebbctl.py"

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
dwmapi = ctypes.windll.dwmapi
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))


def find_exe_windows(pid):
    found = []
    WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(hwnd, _):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    user32.EnumWindows(WNDENUMPROC(cb), 0)
    return found


def screen_px(x, y):
    dc = user32.GetDC(None)
    c = gdi32.GetPixel(dc, int(x), int(y))
    user32.ReleaseDC(None, dc)
    if c == 0xFFFFFFFF:
        return None
    return (c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF)


def child_rects(hwnd):
    """枚举子窗口的屏幕矩形（用来找"空白处"）。"""
    out = []
    WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(h, _):
        r = wt.RECT()
        user32.GetWindowRect(h, ctypes.byref(r))
        cls = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(h, cls, 256)
        out.append((h, cls.value, (r.left, r.top, r.right, r.bottom)))
        return True

    user32.EnumChildWindows(hwnd, WNDENUMPROC(cb), 0)
    return out


def pick_blank_points(hwnd):
    """在客户区里找若干**不被任何子窗口覆盖**的点（材质若上屏必在此显形）。"""
    r = wt.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(r))
    w, h = r.right, r.bottom
    if w <= 0 or h <= 0:
        return [], (w, h)
    cl = wt.POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(cl))
    ox, oy = cl.x, cl.y
    kids = child_rects(hwnd)
    # 栅格采样
    grid = []
    for gy in range(20, h - 20, 40):
        for gx in range(20, w - 20, 40):
            sx, sy = ox + gx, oy + gy
            covered = any(k[2][0] <= sx < k[2][2] and k[2][1] <= sy < k[2][3] for k in kids)
            if not covered:
                grid.append((gx, gy, sx, sy))
    return grid, (w, h)


def sample_screen(hwnd, n=6):
    """在客户区固定栅格取样（不管有没有子窗口覆盖），并标注是否被覆盖。
    【为什么不用"找空白点"】主程序客户区几乎被 viewArea_ 等子窗口铺满，
    找不到空白点 ⇒ 采样集为空 ⇒ 什么也测不到。改成固定栅格 + 覆盖标注。"""
    r = wt.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(r))
    w, h = r.right, r.bottom
    if w <= 0 or h <= 0:
        return (w, h), []
    cl = wt.POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(cl))
    ox, oy = cl.x, cl.y
    kids = child_rects(hwnd)
    picks = []
    for gy in (6, 24, 60, h // 2, h - 60, h - 24, h - 6):
        for gx in (6, 40, w // 2, w - 40, w - 6):
            sx, sy = ox + gx, oy + gy
            covered = any(k[2][0] <= sx < k[2][2] and k[2][1] <= sy < k[2][3] for k in kids)
            picks.append(("(%d,%d)%s" % (gx, gy, "*" if covered else " "),
                          screen_px(sx, sy)))
    return (w, h), picks


def call(cmd, args_json):
    p = subprocess.run([sys.executable, str(BBCTL), "--profile", str(PROFILE),
                        "call", cmd, args_json],
                       capture_output=True, timeout=60, cwd=str(ROOT))
    return (p.stdout or b"").decode("gbk", "replace") + (p.stderr or b"").decode("gbk", "replace")


def read_config(key):
    p = subprocess.run([sys.executable, str(BBCTL), "--profile", str(PROFILE),
                        "call", "config.list", "{}"],
                       capture_output=True, timeout=60, cwd=str(ROOT))
    out = (p.stdout or b"").decode("gbk", "replace") + (p.stderr or b"").decode("gbk", "replace")
    m = re.search(r'"%s"\s*:\s*\{[^}]*?"value"\s*:\s*"([^"]*)"' % key, out, re.S)
    if m:
        return m.group(1)
    m = re.search(r'"%s"\s*:\s*"([^"]*)"' % key, out)
    if m:
        return m.group(1)
    for line in out.splitlines():
        if key in line:
            return line.strip()[:120]
    return out[:200]


def main():
    if not EXE.exists():
        print("exe 不存在:", EXE)
        return 1
    PROFILE.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env["EXBARBROWSER_PROFILE"] = str(PROFILE)
    env["EXBARBROWSER_MULTI"] = "1"

    print("=== 启动隔离实例 ===")
    proc = subprocess.Popen([str(EXE), "--ai"], env=env, cwd=str(ROOT),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(5.0)
    try:
        hwnds = find_exe_windows(proc.pid)
        hwnds = [h for h in hwnds if True]
        if not hwnds:
            print("未找到窗口")
            return 2
        hwnd = hwnds[0]
        r = wt.RECT()
        user32.GetWindowRect(hwnd, ctypes.byref(r))
        print("主窗口 hwnd=0x%X rect=(%d,%d,%d,%d)" % (hwnd, r.left, r.top, r.right, r.bottom))

        for dark in ("0", "1"):
            print("\n############ dark=%s ############" % dark)
            r2 = call("config.set", '{"key":"themeMode","value":"%s"}' % ("dark" if dark == "1" else "light"))
            print("  themeMode set ->", r2.strip()[:120])
            time.sleep(1.2)
            for mode in ("off", "mica", "micaalt", "acrylic"):
                call("config.set", '{"key":"backdropMode","value":"%s"}' % mode)
                time.sleep(1.8)
                back = read_config("backdropMode")
                v = wt.DWORD()
                hr = dwmapi.DwmGetWindowAttribute(hwnd, 38, ctypes.byref(v), ctypes.sizeof(v))
                attr_line = "attr38=%d" % v.value
                size, pts = sample_screen(hwnd)
                print("  [%s] 读回=%s  %s  客户区 %dx%d" % (mode, back, attr_line,
                                                            size[0], size[1]))
                for name, px in pts:
                    print("        %-14s %s" % (name, px))
    finally:
        print("\n=== 关闭隔离实例 ===")
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                       capture_output=True, text=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
