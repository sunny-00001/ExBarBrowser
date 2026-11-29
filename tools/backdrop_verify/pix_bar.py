# -*- coding: utf-8 -*-
"""逐栏位判读：主程序 mica 档位下，每个自绘栏位的底色到底是"实色"还是"透材质"。

【为什么不用屏幕像素】GetPixel(GetDC(NULL)) 在本机会读到**别的窗口**的内容
（桌面合成层），实测与实际画面不符（画面明明是材质渐变，读数却是纯白）。
GetWindowDC(hwnd) 拿的是**该窗口自己**的 DC，读数可靠。

【判据】
  · 栏位底色 == theme 纯色（viewBg/f7f7f7 等）⇒ 实色，材质没透出来
  · 栏位底色随位置变化（渐变）⇒ 材质透出来了
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import subprocess
import sys
import time
from pathlib import Path

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))

ROOT = Path(r"E:\ExBarBrowser")
EXE = ROOT / "ExBarBrowser.bdtest.exe"


def read_window_dc(hwnd):
    """用 GetWindowDC 读窗口自身像素，返回 [(x,y,rgb)...] 采样。"""
    r = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    w, h = r.right - r.left, r.bottom - r.top
    if w <= 0 or h <= 0:
        return [], (w, h)
    hdc = user32.GetDC(hwnd)
    if not hdc:
        return [], (w, h)
    mem = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, h)
    old = gdi32.SelectObject(mem, bmp)
    gdi32.BitBlt(mem, 0, 0, w, h, hdc, 0, 0, 0x00CC0020)

    class BMIH(ctypes.Structure):
        _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
                    ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                    ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG),
                    ("biYPelsPerMeter", wt.LONG), ("biClrUsed", wt.DWORD),
                    ("biClrImportant", wt.DWORD)]

    bi = BMIH()
    bi.biSize = ctypes.sizeof(BMIH)
    bi.biWidth = w
    bi.biHeight = -h
    bi.biPlanes = 1
    bi.biBitCount = 32
    buf = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
    gdi32.SelectObject(mem, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(hwnd, hdc)

    def at(x, y):
        o = (y * w + x) * 4
        b = buf[o] if isinstance(buf[o], int) else buf[o][0]
        g = buf[o + 1] if isinstance(buf[o + 1], int) else buf[o + 1][0]
        rr = buf[o + 2] if isinstance(buf[o + 2], int) else buf[o + 2][0]
        return (rr, g, b)

    pts = []
    for y in (2, h // 2, h - 3):
        for x in (2, w // 4, w // 2, (3 * w) // 4, w - 3):
            pts.append(((x, y), at(x, y)))
    return pts, (w, h)


def find_children(pid):
    """返回该进程所有可见顶层窗口 + 全部子窗口（类名 + hwnd）。"""
    tops = []
    WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(h, _):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(h):
            r = wt.RECT()
            user32.GetWindowRect(h, ctypes.byref(r))
            if (r.right - r.left) > 500 and (r.bottom - r.top) > 400:
                tops.append(h)
        return True

    user32.EnumWindows(WNDENUMPROC(cb), 0)
    return tops


def children_of(hwnd):
    out = []
    WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(h, _):
        cls = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(h, cls, 256)
        r = wt.RECT()
        user32.GetWindowRect(h, ctypes.byref(r))
        out.append((h, cls.value, (r.left, r.top, r.right, r.bottom)))
        return True

    user32.EnumChildWindows(hwnd, WNDENUMPROC(cb), 0)
    return out


INTEREST = ("ExBarBrowser_TabStrip", "ExBarBrowser_NavBar", "ExBarBrowser_BookmarkBar",
            "ExBarBrowser_StatusBar", "SysTreeView32", "NamespaceTreeControl",
            "ExBarBrowser_NavPaneHost", "ExBarBrowser_ViewArea")


def main():
    profile = ROOT / ".probe" / "pix2"
    (profile / "data").mkdir(parents=True, exist_ok=True)
    for mode in ("off", "mica", "micaalt"):
        (profile / "data" / "settings.json").write_text(
            json.dumps({"backdropMode": mode, "themeMode": "light"}), encoding="utf-8")
        env = dict(os.environ)
        env["EXBARBROWSER_PROFILE"] = str(profile)
        env["EXBARBROWSER_MULTI"] = "1"
        proc = subprocess.Popen([str(EXE)], env=env, cwd=str(ROOT),
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(6.0)
        try:
            tops = find_children(proc.pid)
            if not tops:
                print("no main window", mode)
                continue
            main_h = tops[0]
            print("\n===== mode=%s main=0x%X =====" % (mode, main_h))
            for h, cls, rect in children_of(main_h):
                if cls not in INTEREST:
                    continue
                pts, size = read_window_dc(h)
                if not pts:
                    continue
                # 底色判断：看第一行(2px 处)的采样点是否同色
                row0 = [p for p in pts if p[0][1] == 2]
                uniq = set(c for _, c in row0)
                print("  %-28s %4dx%-4d 顶行采样: %s  %s" % (
                    cls, size[0], size[1],
                    " ".join("%d,%d,%d" % c for _, c in row0),
                    "【实色】" if len(uniq) == 1 else "【有渐变⇒材质透出】"))
        finally:
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
            time.sleep(1.0)


main()
