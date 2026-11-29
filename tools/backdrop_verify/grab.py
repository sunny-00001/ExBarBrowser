# -*- coding: utf-8 -*-
"""抓屏取证：探针窗口 / 主程序 mica 档位下，屏幕上到底有没有材质。
写到工程目录（ViewImage 解析不了 /tmp 路径）。"""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import time
from pathlib import Path

OUT = Path(r"E:\ExBarBrowser\tools\backdrop_verify")
user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))


def grab(path, crop=None):
    sw = user32.GetSystemMetrics(0)
    sh = user32.GetSystemMetrics(1)
    dc = user32.GetDC(None)
    mem = gdi32.CreateCompatibleDC(dc)
    bmp = gdi32.CreateCompatibleBitmap(dc, sw, sh)
    old = gdi32.SelectObject(mem, bmp)
    gdi32.BitBlt(mem, 0, 0, sw, sh, dc, 0, 0, 0x00CC0020)
    class BMIH(ctypes.Structure):
        _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
                    ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                    ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG),
                    ("biYPelsPerMeter", wt.LONG), ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD)]
    bi = BMIH()
    bi.biSize = ctypes.sizeof(BMIH)
    bi.biWidth = sw
    bi.biHeight = -sh
    bi.biPlanes = 1
    bi.biBitCount = 32
    bi.biCompression = 0
    buf = ctypes.create_string_buffer(sw * sh * 4)
    gdi32.GetDIBits(mem, bmp, 0, sh, buf, ctypes.byref(bi), 0)
    gdi32.SelectObject(mem, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(None, dc)
    # 自己写 BMP（top-down 32bpp BGRA），再用 tools/bmp2png.py 转 PNG
    # 【注意命名】源 BMP 与输出 PNG 必须不同名：源用 _full.bmp，输出用传入的 path。
    # 否则"裁剪结果覆盖源文件"，后续按全屏坐标裁剪就越界。
    stem = str(path)
    if stem.lower().endswith(".bmp"):
        stem = stem[:-4]
    bmp_path = stem + "_full.bmp"
    out_png = stem + ".png"
    data_size = sw * sh * 4
    hdr = bytearray(54)
    hdr[0:2] = b"BM"
    hdr[2:6] = (54 + data_size).to_bytes(4, "little")
    hdr[10:14] = (54).to_bytes(4, "little")
    hdr[14:18] = (40).to_bytes(4, "little")
    hdr[18:22] = sw.to_bytes(4, "little")
    hdr[22:26] = ((-sh) & 0xFFFFFFFF).to_bytes(4, "little")   # 负高度 = top-down
    hdr[26:28] = (1).to_bytes(2, "little")
    hdr[28:30] = (32).to_bytes(2, "little")
    with open(bmp_path, "wb") as f:
        f.write(bytes(hdr))
        f.write(buf.raw)
    subprocess.run([sys.executable, str(Path(r"E:\ExBarBrowser\tools\bmp2png.py")), bmp_path],
                   check=False)
    # 裁剪另存（crop 用的是**全屏坐标**，src 必须是全屏 BMP）
    if crop:
        _crop_bmp(bmp_path, stem + "_crop.png", crop)
    print("saved", out_png, "full-bmp:", bmp_path)


def _crop_bmp(src, dst, crop):
    """从 top-down 32bpp BMP 裁一块并转 PNG。"""
    import struct
    import zlib
    d = open(src, "rb").read()
    off = struct.unpack_from("<I", d, 10)[0]
    w, h = struct.unpack_from("<ii", d, 18)
    top_down = h < 0
    h = abs(h)
    x0, y0, x1, y1 = crop
    x1 = min(x1, w); y1 = min(y1, h)
    cw, ch = x1 - x0, y1 - y0
    rows = []
    for y in range(y0, y1):
        sy = y if top_down else (h - 1 - y)
        base = off + (sy * w + x0) * 4
        row = d[base:base + cw * 4]
        out = bytearray(cw * 3)
        for i in range(cw):
            b, g, r = row[i * 4], row[i * 4 + 1], row[i * 4 + 2]
            out[i * 3] = r; out[i * 3 + 1] = g; out[i * 3 + 2] = b
        rows.append(bytes(out))

    def chunk(t, data):
        c = t + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)

    raw = b"".join(b"\x00" + r for r in rows)
    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", cw, ch, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6))
    png += chunk(b"IEND", b"")
    open(dst, "wb").write(png)
    print("saved", dst, (cw, ch))


if __name__ == "__main__":
    mode = sys.argv[1] if len(sys.argv) > 1 else "probe"
    if mode == "probe":
        # 跑探针：clip=0/1，dark=1 mica
        for clip in (0, 1):
            p = subprocess.Popen([str(OUT / "probe_dc_gdi.exe"), "1", "2", "1", "1", "0", "0", "0", str(clip)],
                                 cwd=str(OUT))
            time.sleep(1.6)
            grab(OUT / ("probe_clip%d.png" % clip), (190, 190, 810, 610))
            p.wait()
    elif mode == "probe_light":
        for clip in (0, 1):
            p = subprocess.Popen([str(OUT / "probe_dc_gdi.exe"), "0", "2", "1", "1", "0", "0", "0", str(clip)],
                                 cwd=str(OUT))
            time.sleep(1.6)
            grab(OUT / ("probe_light_clip%d.png" % clip), (190, 190, 810, 610))
            p.wait()
    elif mode == "main":
        # 主程序 mica vs off 浅色：起隔离实例 → 切档位 → 抓图
        import re
        ROOT = Path(r"E:\ExBarBrowser")
        EXE = ROOT / "ExBarBrowser.bdtest.exe"
        PROFILE = ROOT / ".probe" / "bd_grab"
        BBCTL = ROOT / "tools" / "ebbctl.py"
        PROFILE.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ)
        env["EXBARBROWSER_PROFILE"] = str(PROFILE)
        env["EXBARBROWSER_MULTI"] = "1"

        def call(cmd, args):
            r = subprocess.run([sys.executable, str(BBCTL), "--profile", str(PROFILE),
                                "call", cmd, args], capture_output=True, timeout=60, cwd=str(ROOT))
            return (r.stdout or b"").decode("gbk", "replace")

        proc = subprocess.Popen([str(EXE), "--ai"], env=env, cwd=str(ROOT),
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(6.0)
        try:
            for m in ("off", "mica", "micaalt"):
                call("config.set", '{"key":"backdropMode","value":"%s"}' % m)
                time.sleep(2.0)
                grab(OUT / ("main_%s.png" % m))
        finally:
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
