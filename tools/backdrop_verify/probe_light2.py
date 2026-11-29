# -*- coding: utf-8 -*-
"""主程序浅色三档（off/mica/micaalt）客户区像素取证 —— 可信路径版。

【为什么不用 GetPixel(GetDC(NULL))】本机实测它会读到别的窗口/合成前内容
（画面明明是材质渐变，读数却是纯白）。可信路径只有一条：
BitBlt 全屏 -> GetDIBits 到内存缓冲 -> 从缓冲按坐标取像素。

【遮挡校验】每个采样点先用 WindowFromPoint 确认命中的是本进程窗口，
否则读数无效（打 `OCCLUDED` 而不是假装有值）。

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
    """整屏 BitBlt 到内存缓冲，返回 (w,h,bytes)。"""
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


def cls_of(h):
    c = ctypes.create_unicode_buffer(256)
    user32.GetClassNameW(h, c, 256)
    return c.value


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
        r = wt.RECT()
        user32.GetWindowRect(h, ctypes.byref(r))
        out.append((h, cls_of(h), r.left, r.top, r.right, r.bottom))
        return True

    user32.EnumChildWindows(hwnd, CB(cb), 0)
    return out


INTEREST = ("ExBarBrowser_TabStrip", "ExBarBrowser_NavBar", "ExBarBrowser_BookmarkBar",
            "ExBarBrowser_StatusBar", "ExBarBrowser_ZoomSlider", "ExBarBrowser_ViewArea",
            "ExBarBrowser_NavPaneHost", "SysTreeView32", "NamespaceTreeControl")


def sample_mode(mode, pid_holder):
    profile = ROOT / ".probe" / ("pl2_%s" % mode)
    data = profile / "data"
    data.mkdir(parents=True, exist_ok=True)
    cfg = {}
    sf = data / "settings.json"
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
    pid_holder.append(proc.pid)
    try:
        time.sleep(6.5)
        hs = find_main(proc.pid)
        if not hs:
            print("  [%s] NO WINDOW" % mode)
            return
        h = hs[0]
        # 置顶但不激活：HWND_TOPMOST + SWP_NOACTIVATE
        user32.SetWindowPos(h, ctypes.c_void_p(-1), 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0010)
        time.sleep(1.0)
        r = wt.RECT()
        user32.GetWindowRect(h, ctypes.byref(r))
        print("\n===== mode=%-8s main=0x%X rect=(%d,%d)-(%d,%d)" %
              (mode, h, r.left, r.top, r.right, r.bottom))

        sw, sh, b = screen_buf()
        # 标题栏（DWM 真材质）参照点：窗口顶部 + 20
        pts = [("TITLEBAR", r.left + 300, r.top + 18)]
        for hh, cls, l, t, rr, bb in kids(h):
            if cls not in INTEREST:
                continue
            cx, cy = (l + rr) // 2, (t + bb) // 2
            # 避开文字/图标：取该栏靠右 1/4 处的上部
            sx = l + (rr - l) * 3 // 4
            sy = t + max(4, (bb - t) // 4)
            pts.append((cls.replace("ExBarBrowser_", ""), sx, sy))
        for name, x, y in pts:
            if not (0 <= x < sw and 0 <= y < sh):
                print("  %-16s OUT-OF-SCREEN (%d,%d)" % (name, x, y))
                continue
            hit = user32.WindowFromPoint(wt.POINT(x, y))
            root = user32.GetAncestor(hit, 2)  # GA_ROOT
            ok = (wnd_pid(hit) == proc.pid) or (root and wnd_pid(root) == proc.pid)
            c = px(b, sw, x, y)
            print("  %-16s (%4d,%4d) rgb=%3d,%3d,%3d %s" %
                  (name, x, y, c[0], c[1], c[2],
                   "" if ok else "<<OCCLUDED by %s>>" % cls_of(hit)))
    finally:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
        time.sleep(1.2)


def main():
    holder = []
    for m in (sys.argv[1:] or ["off", "mica", "micaalt"]):
        sample_mode(m, holder)


main()
