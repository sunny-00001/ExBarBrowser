# -*- coding: utf-8 -*-
"""锁屏降级取证：PrintWindow 抓窗口自绘内容。

【语义边界，必须记住】PrintWindow 向窗口（及子窗口）发 WM_PRINT/WM_PRINTCLIENT
= 强制重画。拍到的不是"屏幕上那一瞬是什么"，而是"窗口现在会画成什么样"。
所以：
  · 能证明 —— 数据齐不齐、布局对不对、有没有空白区块。
  · 不能证明 —— 第一帧是否已完整（重画必然完整，会掩盖分块渲染）。
真正的启动分块取证必须等屏幕解锁后用 boot_probe.py 的屏幕 BitBlt。
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

ROOT = Path(r"E:\ExBarBrowser")
OUT = ROOT / "tools" / "backdrop_verify"
user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32

user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
user32.SetProcessDpiAwarenessContext.restype = wt.BOOL
user32.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetDC.argtypes = [wt.HWND]
user32.GetDC.restype = wt.HDC
user32.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.PrintWindow.argtypes = [wt.HWND, wt.HDC, wt.UINT]
user32.PrintWindow.restype = wt.BOOL
user32.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
gdi32.CreateCompatibleDC.argtypes = [wt.HDC]
gdi32.CreateCompatibleDC.restype = wt.HDC
gdi32.CreateCompatibleBitmap.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
gdi32.CreateCompatibleBitmap.restype = wt.HBITMAP
gdi32.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
gdi32.SelectObject.restype = wt.HGDIOBJ
gdi32.DeleteObject.argtypes = [wt.HGDIOBJ]
gdi32.DeleteDC.argtypes = [wt.HDC]
gdi32.GetDIBits.argtypes = [wt.HDC, wt.HBITMAP, wt.UINT, wt.UINT,
                            ctypes.c_void_p, ctypes.c_void_p, wt.UINT]
gdi32.GetDIBits.restype = ctypes.c_int

user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
PW_RENDERFULLCONTENT = 2


class BMIH(ctypes.Structure):
    _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
                ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG),
                ("biYPelsPerMeter", wt.LONG), ("biClrUsed", wt.DWORD),
                ("biClrImportant", wt.DWORD)]


def print_window(hwnd, w, h):
    hdc = user32.GetDC(None)
    mem = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, h)
    old = gdi32.SelectObject(mem, bmp)
    ok = user32.PrintWindow(hwnd, mem, PW_RENDERFULLCONTENT)
    bi = BMIH()
    bi.biSize = ctypes.sizeof(BMIH)
    bi.biWidth = w
    bi.biHeight = -h
    bi.biPlanes = 1
    bi.biBitCount = 32
    bi.biCompression = 0
    buf = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
    gdi32.SelectObject(mem, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(None, hdc)
    return ok, buf.raw


def save_png(raw, w, h, dst):
    rows = []
    for y in range(h):
        base = y * w * 4
        out = bytearray(w * 3)
        for x in range(w):
            out[x * 3] = raw[base + x * 4 + 2]
            out[x * 3 + 1] = raw[base + x * 4 + 1]
            out[x * 3 + 2] = raw[base + x * 4]
        rows.append(bytes(out))

    def chunk(t, d):
        c = t + d
        return struct.pack(">I", len(d)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(b"".join(b"\x00" + r for r in rows), 6))
    png += chunk(b"IEND", b"")
    dst.write_bytes(png)


def content_matrix(raw, w, h, nx=8, ny=8):
    from collections import Counter
    mat = []
    for gy in range(ny):
        row = []
        y0, y1 = h * gy // ny, h * (gy + 1) // ny
        for gx in range(nx):
            x0, x1 = w * gx // nx, w * (gx + 1) // nx
            cnt = Counter()
            for y in range(y0, y1, 2):
                base = y * w * 4
                for x in range(x0, x1, 2):
                    i = base + x * 4
                    cnt[(raw[i + 2] >> 4, raw[i + 1] >> 4, raw[i] >> 4)] += 1
            if not cnt:
                row.append(0.0)
                continue
            _, bgn = cnt.most_common(1)[0]
            total = sum(cnt.values())
            row.append(round(100.0 * (total - bgn) / total, 1))
        mat.append(row)
    return mat


def main():
    profile = ROOT / ".probe" / "boot_pw"
    tmpdir = profile / "tmp"
    data = profile / "data"
    data.mkdir(parents=True, exist_ok=True)
    tmpdir.mkdir(parents=True, exist_ok=True)
    log = tmpdir / "ExBarBrowser.log"
    if log.exists():
        log.unlink()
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

    proc = subprocess.Popen([str(ROOT / (sys.argv[1] if len(sys.argv) > 1 else "ExBarBrowser.exe"))], env=env, cwd=str(ROOT),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t0 = time.perf_counter()
    CB = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    hwnd = 0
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
            print("!! 没等到主窗口")
            return 1
        print("主窗口出现于 +%.0f ms" % ((time.perf_counter() - t0) * 1000))

        cr = wt.RECT()
        user32.GetClientRect(hwnd, ctypes.byref(cr))
        w, h = cr.right, cr.bottom

        frames = []
        for i, delay in enumerate([0.0, 0.05, 0.1, 0.2, 0.4, 0.8, 1.5]):
            if delay:
                time.sleep(delay)
            ok, raw = print_window(hwnd, w, h)
            ts = (time.perf_counter() - t0) * 1000
            mat = content_matrix(raw, w, h)
            frames.append((i, ts, mat, raw, ok))
            print("  PrintWindow#%d +%.0fms ok=%d" % (i, ts, ok))
            if i in (0, len(frames) - 1):
                save_png(raw, w, h, OUT / ("boot_pw_f%d.png" % i))
    finally:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
        time.sleep(0.6)

    final = frames[-1][2]
    print("\n=== 各帧未就绪块（对比最后一次 PrintWindow）===")
    for i, ts, mat, _, ok in frames:
        miss = [(gy, gx, mat[gy][gx], final[gy][gx])
                for gy in range(8) for gx in range(8) if abs(mat[gy][gx] - final[gy][gx]) > 8]
        print("  #%d +%7.0fms 未就绪=%2d/64 ok=%d  %s"
              % (i, ts, len(miss), ok,
                 " ".join("[r%dc%d %0.1f->%0.1f]" % (a, b, c, d) for a, b, c, d in miss)))
    print("\n终态矩阵:")
    for row in final:
        print("  " + " ".join("%5.1f" % v for v in row))

    try:
        txt = log.read_bytes().decode("utf-16-le", "replace")
    except OSError:
        txt = ""
    print("\n=== 日志 ===")
    for ln in txt.splitlines():
        if "[boot]" in ln or "[customlist]" in ln:
            print("  " + ln.strip())
    return 0


if __name__ == "__main__":
    sys.exit(main())
