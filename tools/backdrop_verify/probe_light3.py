# -*- coding: utf-8 -*-
"""主程序浅色三档（off/mica/micaalt）逐栏位取证 —— 读窗口自身 DC。

【为什么读窗口 DC 而不是屏幕】
  1. 屏幕采样会被别的置顶窗口遮挡（实测 Chrome 抢在最前，读数全是它的白）。
  2. 浅色下自绘栏位的底色是 **GDI 画上去的材质位图**（backdrop_paint），
     所以"这个栏位画了什么"用 GetDC(hwnd) + BitBlt 读它自己的表面就是准的。

【判据】
  · 栏位内 5×5 网格颜色全同 ⇒ 实色（材质没画上/被实色刷盖住）
  · 有差异（渐变/纹理）    ⇒ 自绘材质生效
  · off 档应全同；mica/micaalt 档应出现差异，且均值明显偏离 off

不发合成输入，只读；不动光标、不抢焦点。
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(r"E:\ExBarBrowser")
EXE = ROOT / "ExBarBrowser.exe"

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))


class BMIH(ctypes.Structure):
    _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
                ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG),
                ("biYPelsPerMeter", wt.LONG), ("biClrUsed", wt.DWORD),
                ("biClrImportant", wt.DWORD)]


def window_pixels(hwnd, max_side=2000):
    """读窗口自身 DC 的像素，返回 (w, h, getter) 或 None。"""
    r = wt.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(r))
    w, h = r.right, r.bottom
    if w <= 0 or h <= 0 or w > max_side or h > max_side:
        return None
    dc = user32.GetDC(hwnd)
    if not dc:
        return None
    mem = gdi32.CreateCompatibleDC(dc)
    bmp = gdi32.CreateCompatibleBitmap(dc, w, h)
    if not bmp:
        user32.ReleaseDC(hwnd, dc)
        gdi32.DeleteDC(mem)
        return None
    old = gdi32.SelectObject(mem, bmp)
    gdi32.BitBlt(mem, 0, 0, w, h, dc, 0, 0, 0x00CC0020)
    bi = BMIH()
    bi.biSize = ctypes.sizeof(BMIH)
    bi.biWidth = w
    bi.biHeight = -h
    bi.biPlanes = 1
    bi.biBitCount = 32
    buf = ctypes.create_string_buffer(w * h * 4)
    got = gdi32.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
    gdi32.SelectObject(mem, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(hwnd, dc)
    if not got:
        return None
    raw = buf.raw

    def at(x, y):
        x = min(max(x, 0), w - 1)
        y = min(max(y, 0), h - 1)
        o = (y * w + x) * 4
        return (raw[o + 2], raw[o + 1], raw[o])

    return w, h, at


def cls_of(h):
    c = ctypes.create_unicode_buffer(256)
    user32.GetClassNameW(h, c, 256)
    return c.value


def wnd_pid(h):
    p = wt.DWORD()
    user32.GetWindowThreadProcessId(h, ctypes.byref(p))
    return p.value


def find_main(pid):
    res = []
    CB = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(h, _):
        if wnd_pid(h) == pid and user32.IsWindowVisible(h):
            r = wt.RECT()
            user32.GetWindowRect(h, ctypes.byref(r))
            if (r.right - r.left) > 500 and (r.bottom - r.top) > 400:
                res.append(h)
        return True

    user32.EnumWindows(CB(cb), 0)
    return res


def kids(hwnd):
    out = []
    CB = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(h, _):
        out.append((h, cls_of(h)))
        return True

    user32.EnumChildWindows(hwnd, CB(cb), 0)
    return out


INTEREST = ("ExBarBrowser_TabStrip", "ExBarBrowser_NavBar", "ExBarBrowser_BookmarkBar",
            "ExBarBrowser_StatusBar", "ExBarBrowser_ZoomSlider", "ExBarBrowser_ViewArea",
            "ExBarBrowser_NavPaneHost", "SysTreeView32")


def sample_mode(mode):
    profile = ROOT / ".probe" / ("pl3_%s" % mode)
    data = profile / "data"
    data.mkdir(parents=True, exist_ok=True)
    sf = data / "settings.json"
    cfg = {}
    if sf.exists():
        try:
            cfg = json.loads(sf.read_text(encoding="utf-8"))
        except Exception:
            cfg = {}
    cfg["backdropMode"] = mode
    cfg["themeMode"] = "light"
    sf.write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding="utf-8")

    env = dict(os.environ)
    env["EXBARBROWSER_PROFILE"] = str(profile)
    env["EXBARBROWSER_MULTI"] = "1"
    proc = subprocess.Popen([str(EXE)], env=env, cwd=str(ROOT),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(6.5)
        hs = find_main(proc.pid)
        if not hs:
            print("  [%s] NO WINDOW" % mode)
            return
        h = hs[0]
        print("\n===== mode=%-8s" % mode)
        for hh, cls in kids(h):
            if cls not in INTEREST:
                continue
            got = window_pixels(hh)
            if not got:
                print("  %-22s <no dc / bad size>" % cls.replace("ExBarBrowser_", ""))
                continue
            w, hgt, at = got
            pts = []
            for gy in (1, hgt // 2, hgt - 2):
                for gx in (2, w // 4, w // 2, 3 * w // 4, w - 3):
                    pts.append(at(gx, gy))
            uniq = set(pts)
            mr = sum(p[0] for p in pts) // len(pts)
            mg = sum(p[1] for p in pts) // len(pts)
            mb = sum(p[2] for p in pts) // len(pts)
            print("  %-22s %4dx%-4d mean=%3d,%3d,%3d uniq=%2d %s" %
                  (cls.replace("ExBarBrowser_", ""), w, hgt, mr, mg, mb, len(uniq),
                   "【实色】" if len(uniq) == 1 else "【有渐变】"))
    finally:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
        time.sleep(1.2)


for m in (sys.argv[1:] or ["off", "mica", "micaalt"]):
    sample_mode(m)
