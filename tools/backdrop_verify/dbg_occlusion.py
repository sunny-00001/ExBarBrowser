#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""调试 occluded() 判据：打印 WindowFromPoint 命中什么、GA_ROOT 是谁。"""
import ctypes
import ctypes.wintypes as wt
import subprocess
import time

ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
u = ctypes.windll.user32
u.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u.EnumWindows.argtypes = [ctypes.c_void_p, wt.LPARAM]
u.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.ClientToScreen.argtypes = [wt.HWND, ctypes.POINTER(wt.POINT)]
u.WindowFromPoint.argtypes = [wt.POINT]
u.WindowFromPoint.restype = wt.HWND
u.GetAncestor.argtypes = [wt.HWND, wt.UINT]
u.GetAncestor.restype = wt.HWND
u.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int,
                            ctypes.c_int, ctypes.c_int, wt.UINT]
u.SetWindowPos.restype = wt.BOOL
WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
GA_ROOT = 2
CLASS = "ExBarProbeBd2Wnd"


def cls(h):
    b = ctypes.create_unicode_buffer(256)
    u.GetClassNameW(h, b, 256)
    return b.value


def find(pid):
    out = []

    def cb(hwnd, _):
        p = wt.DWORD()
        u.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid:
            out.append(hwnd)
        return True
    u.EnumWindows(WNDENUMPROC(cb), 0)
    return out


EXE = r"E:\ExBarBrowser\tools\backdrop_verify\probe_backdrop2.exe"
p = subprocess.Popen([EXE, "0", "0", "0", "0", "0", "0", "1", "0", "0", "0"],
                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
time.sleep(2.0)
hs = find(p.pid)
print("tops:", [(h, cls(h)) for h in hs])
if hs:
    h = hs[0]
    u.SetWindowPos(h, ctypes.c_void_p(-1), 60, 60, 420, 340, 0x0040)
    time.sleep(1.0)
    cr = wt.RECT()
    u.GetClientRect(h, ctypes.byref(cr))
    pt = wt.POINT(0, 0)
    u.ClientToScreen(h, ctypes.byref(pt))
    print("hwnd=", h, "client origin=", pt.x, pt.y, "size=", cr.right, cr.bottom)
    for name, (lx, ly) in {"p1": (40, 140), "p2": (200, 140), "p3": (360, 140)}.items():
        sx, sy = pt.x + lx, pt.y + ly
        hit = u.WindowFromPoint(wt.POINT(sx, sy))
        root = u.GetAncestor(hit, GA_ROOT) if hit else 0
        print(f"  {name} screen=({sx},{sy}) hit={hit} hitclass={cls(hit) if hit else None} "
              f"root={root} rootclass={cls(root) if root else None} equal={root == h}")
    print("  GetForegroundWindow=", u.GetForegroundWindow(),
          "fgclass=", cls(u.GetForegroundWindow()))
p.terminate()
