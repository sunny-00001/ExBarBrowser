#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""抓整屏并保存 PNG，同时把探针窗口区域裁出来 —— 肉眼确认探针是否可见。"""
import ctypes
import ctypes.wintypes as wt
import subprocess
import time
from pathlib import Path

ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
u = ctypes.windll.user32
g = ctypes.windll.gdi32
u.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u.EnumWindows.argtypes = [ctypes.c_void_p, wt.LPARAM]
u.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.ClientToScreen.argtypes = [wt.HWND, ctypes.POINTER(wt.POINT)]
u.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.GetDC.argtypes = [wt.HDC]
u.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
u.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int,
                            ctypes.c_int, ctypes.c_int, wt.UINT]
u.SetWindowPos.restype = wt.BOOL
g.CreateCompatibleDC.argtypes = [wt.HDC]
g.CreateCompatibleDC.restype = wt.HDC
g.CreateCompatibleBitmap.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
g.CreateCompatibleBitmap.restype = wt.HBITMAP
g.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
g.SelectObject.restype = wt.HGDIOBJ
g.GetDIBits.argtypes = [wt.HDC, wt.HBITMAP, wt.UINT, wt.UINT, ctypes.c_void_p,
                         ctypes.c_void_p, wt.UINT]
g.DeleteObject.argtypes = [wt.HGDIOBJ]
g.DeleteDC.argtypes = [wt.HDC]
g.BitBlt.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                      wt.HDC, ctypes.c_int, ctypes.c_int, wt.DWORD]
WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)


class BMI(ctypes.Structure):
    _fields_ = [('biSize', wt.DWORD), ('biWidth', wt.LONG), ('biHeight', wt.LONG),
                ('biPlanes', wt.WORD), ('biBitCount', wt.WORD), ('biCompression', wt.DWORD),
                ('biSizeImage', wt.DWORD), ('biXPelsPerMeter', wt.LONG),
                ('biYPelsPerMeter', wt.LONG), ('biClrUsed', wt.DWORD),
                ('biClrImportant', wt.DWORD)]


def grab(x, y, w, h):
    screen = u.GetDC(0)
    try:
        mem = g.CreateCompatibleDC(screen)
        try:
            bmp = g.CreateCompatibleBitmap(screen, w, h)
            try:
                old = g.SelectObject(mem, bmp)
                g.BitBlt(mem, 0, 0, w, h, screen, x, y, 0x00CC0020)
                bi = BMI()
                bi.biSize = ctypes.sizeof(BMI)
                bi.biWidth = w
                bi.biHeight = -h
                bi.biPlanes = 1
                bi.biBitCount = 32
                bi.biCompression = 0
                buf = ctypes.create_string_buffer(w * h * 4)
                g.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
                g.SelectObject(mem, old)
                return bytes(buf)
            finally:
                g.DeleteObject(bmp)
        finally:
            g.DeleteDC(mem)
    finally:
        u.ReleaseDC(0, screen)


def save_png(path, buf, w, h):
    import struct
    import zlib
    rows = []
    for y in range(h):
        row = bytearray()
        base = y * w * 4
        for x in range(w):
            o = base + x * 4
            row += buf[o + 2:o + 3] + buf[o + 1:o + 2] + buf[o:o + 1]
        rows.append(bytes(row))
    raw = b"".join(b"\x00" + r for r in rows)

    def chunk(t, data):
        c = t + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xffffffff)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6))
    png += chunk(b"IEND", b"")
    Path(path).write_bytes(png)


D = Path(r"E:\ExBarBrowser\tools\backdrop_verify")
p = subprocess.Popen([str(D / "probe_backdrop2.exe"), "0", "0", "0", "0", "0", "0",
                      "1", "0", "0", "0"], stdout=subprocess.PIPE,
                     stderr=subprocess.STDOUT, text=True)
time.sleep(2.5)
tops = []


def cb(h, _):
    pr = wt.DWORD()
    u.GetWindowThreadProcessId(h, ctypes.byref(pr))
    if pr.value == p.pid:
        b = ctypes.create_unicode_buffer(256)
        u.GetClassNameW(h, b, 256)
        if b.value == "ExBarProbeBd2Wnd":
            tops.append(h)
    return True


u.EnumWindows(WNDENUMPROC(cb), 0)
print("probe:", tops)
h = tops[0]
u.SetWindowPos(h, ctypes.c_void_p(-1), 60, 60, 420, 340, 0x0040)
time.sleep(1.0)
r = wt.RECT()
u.GetWindowRect(h, ctypes.byref(r))
print("window rect:", r.left, r.top, r.right, r.bottom)
cr = wt.RECT()
u.GetClientRect(h, ctypes.byref(cr))
pt = wt.POINT(0, 0)
u.ClientToScreen(h, ctypes.byref(pt))
print("client origin:", pt.x, pt.y, "size:", cr.right, cr.bottom)

sw = u.GetSystemMetrics(0)
sh = u.GetSystemMetrics(1)
print("screen:", sw, sh)
full = grab(0, 0, sw, sh)
save_png(D / "probe2_fullscreen.png", full, sw, sh)
crop = grab(r.left, r.top, r.right - r.left, r.bottom - r.top)
save_png(D / "probe2_crop.png", crop, r.right - r.left, r.bottom - r.top)
print("saved full + crop")
p.terminate()
