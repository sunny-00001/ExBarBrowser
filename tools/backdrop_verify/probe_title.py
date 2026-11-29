# -*- coding: utf-8 -*-
"""浅色下「标题栏真材质」vs「栏位自绘材质」的色差测量。

【为什么值得单独测】用户的核心抱怨是"浅色下与标题栏效果明显不同"。
要么是自绘材质的锚色/色调与 DWM 真材质对不上（可校准），要么是纹理强度过头
（观感脏）。先量出差值，再决定改什么 —— 不靠猜。

【可信路径】屏幕 BitBlt + 从缓冲取像素（GetPixel(GetDC(NULL)) 本机不可信）；
每个采样点先用 WindowFromPoint 校验没被别的窗口挡住，挡住就重试。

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


def screen_buf():
    sw, sh = user32.GetSystemMetrics(0), user32.GetSystemMetrics(1)
    dc = user32.GetDC(None)
    mem = gdi32.CreateCompatibleDC(dc)
    bmp = gdi32.CreateCompatibleBitmap(dc, sw, sh)
    old = gdi32.SelectObject(mem, bmp)
    gdi32.BitBlt(mem, 0, 0, sw, sh, dc, 0, 0, 0x00CC0020)
    bi = BMIH()
    bi.biSize = ctypes.sizeof(BMIH)
    bi.biWidth = sw
    bi.biHeight = -sh
    bi.biPlanes = 1
    bi.biBitCount = 32
    buf = ctypes.create_string_buffer(sw * sh * 4)
    gdi32.GetDIBits(mem, bmp, 0, sh, buf, ctypes.byref(bi), 0)
    gdi32.SelectObject(mem, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(None, dc)
    return sw, sh, buf.raw


def px(b, sw, x, y):
    o = (y * sw + x) * 4
    return (b[o + 2], b[o + 1], b[o])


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


def run(mode):
    profile = ROOT / ".probe" / ("ttl_%s" % mode)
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
        user32.SetWindowPos(h, ctypes.c_void_p(-1), 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0010)
        r = wt.RECT()
        user32.GetWindowRect(h, ctypes.byref(r))
        # 标题栏采样点：窗口顶部往下 20px，横向避开标题文字与按钮
        pts = {
            "TITLEBAR": (r.left + 420, r.top + 20),
            "TABSTRIP": (r.left + 900, r.top + 78),
            "NAVBAR": (r.left + 900, r.top + 120),
            "NAVPANE": (r.left + 140, r.top + 260),
        }
        got = None
        for attempt in range(8):
            sw, sh, b = screen_buf()
            okall = True
            vals = {}
            for name, (x, y) in pts.items():
                hit = user32.WindowFromPoint(wt.POINT(x, y))
                root = user32.GetAncestor(hit, 2)
                good = wnd_pid(hit) == proc.pid or (root and wnd_pid(root) == proc.pid)
                if not good:
                    okall = False
                    break
                vals[name] = px(b, sw, x, y)
            if okall:
                got = vals
                break
            time.sleep(1.2)
        print("\n===== mode=%s rect=(%d,%d)-(%d,%d)" % (mode, r.left, r.top, r.right, r.bottom))
        if not got:
            print("  ALL OCCLUDED (8 tries)")
            return
        for name in ("TITLEBAR", "TABSTRIP", "NAVBAR", "NAVPANE"):
            c = got[name]
            print("  %-9s rgb=%3d,%3d,%3d  avg=%3d" % (name, c[0], c[1], c[2],
                                                       (c[0] + c[1] + c[2]) // 3))
        tb = got["TITLEBAR"]
        for name in ("TABSTRIP", "NAVBAR", "NAVPANE"):
            c = got[name]
            print("  Δ(%s - TITLEBAR) = %+d,%+d,%+d" %
                  (name, c[0] - tb[0], c[1] - tb[1], c[2] - tb[2]))
    finally:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
        time.sleep(1.2)


for m in (sys.argv[1:] or ["off", "mica", "micaalt"]):
    run(m)
