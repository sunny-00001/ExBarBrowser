#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""定位：为什么抓屏抓到的不是探针窗口。检查 SetWindowPos 返回值与 z 序。"""
import ctypes
import ctypes.wintypes as wt
import subprocess
import time

ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
u = ctypes.windll.user32
u.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u.EnumWindows.argtypes = [ctypes.c_void_p, wt.LPARAM]
u.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int,
                            ctypes.c_int, ctypes.c_int, wt.UINT]
u.SetWindowPos.restype = wt.BOOL
u.IsWindowVisible.argtypes = [wt.HWND]
u.IsIconic.argtypes = [wt.HWND]
u.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.GetWindow.argtypes = [wt.HWND, wt.UINT]
u.GetWindow.restype = wt.HWND
u.WindowFromPoint.argtypes = [wt.POINT]
u.WindowFromPoint.restype = wt.HWND
WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
HWND_TOPMOST = -1
GW_HWNDNEXT = 2


def cls(h):
    b = ctypes.create_unicode_buffer(256)
    u.GetClassNameW(h, b, 256)
    return b.value


p = subprocess.Popen([r"E:\ExBarBrowser\tools\backdrop_verify\probe_backdrop2.exe",
                      "0", "0", "0", "0", "0", "0", "1", "0", "0", "0"])
time.sleep(2.0)
tops = []

def cb(h, _):
    pr = wt.DWORD()
    u.GetWindowThreadProcessId(h, ctypes.byref(pr))
    if pr.value == p.pid:
        tops.append(h)
    return True

u.EnumWindows(WNDENUMPROC(cb), 0)
print("probe tops:", [(h, cls(h)) for h in tops])
h = tops[0]
print("visible:", u.IsWindowVisible(h), "iconic:", u.IsIconic(h))
r = wt.RECT()
u.GetWindowRect(h, ctypes.byref(r))
print("rect before:", r.left, r.top, r.right, r.bottom)

ok = u.SetWindowPos(h, ctypes.c_void_p(HWND_TOPMOST), 60, 60, 420, 340, 0x0040)
print("SetWindowPos TOPMOST ->", ok, "err", ctypes.get_last_error())
time.sleep(0.8)
u.GetWindowRect(h, ctypes.byref(r))
print("rect after:", r.left, r.top, r.right, r.bottom)

# 枚举 z 序（EnumWindows 是从顶到底）
allw = []
def cb2(hh, _):
    allw.append(hh)
    return True
u.EnumWindows(WNDENUMPROC(cb2), 0)
print("--- 前 12 个 z 序窗口 ---")
for i, hh in enumerate(allw[:12]):
    ex = 0
    print(f"  {i}: {hh} {cls(hh)}")
print("probe index in z-order:", allw.index(h) if h in allw else "NOT FOUND")
p.terminate()
