# -*- coding: utf-8 -*-
"""启动期帧序列探针：窗口一可见就连拍，量化"分块渲染"。

判据来自用户观察："导航树最先渲染，其他地方陆续渲染"。要证伪/证实它，
不能只看一张终态图 —— 必须在 ShowWindow 之后的头几十毫秒里连续采样，
并且把客户区分成网格逐块算"内容密度"（非背景像素占比）。

· 只做屏幕 BitBlt（"屏幕上是什么"），不用 PrintWindow（那是"重画会长什么样"）。
· 抓屏前 SetProcessDpiAwarenessContext(-4)，否则 GetWindowRect 被 DPI 虚拟化，
  坐标与 BitBlt 的物理像素错位。
· 私有 profile + 私有 TEMP：日志固定写 %TEMP%\\ExBarBrowser.log，不隔离就被
  并行实例污染。
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import shutil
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

# ── 必须声明 argtypes/restype：64 位句柄不声明会被静默截断成 32 位 ──────
user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
user32.SetProcessDpiAwarenessContext.restype = wt.BOOL
user32.GetDC.argtypes = [wt.HWND]
user32.GetDC.restype = wt.HDC
user32.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
user32.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.ClientToScreen.argtypes = [wt.HWND, ctypes.POINTER(wt.POINT)]
user32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
gdi32.CreateCompatibleDC.argtypes = [wt.HDC]
gdi32.CreateCompatibleDC.restype = wt.HDC
gdi32.CreateCompatibleBitmap.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
gdi32.CreateCompatibleBitmap.restype = wt.HBITMAP
gdi32.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
gdi32.SelectObject.restype = wt.HGDIOBJ
gdi32.BitBlt.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                         wt.HDC, ctypes.c_int, ctypes.c_int, wt.DWORD]
gdi32.DeleteObject.argtypes = [wt.HGDIOBJ]
gdi32.DeleteDC.argtypes = [wt.HDC]
gdi32.GetDIBits.argtypes = [wt.HDC, wt.HBITMAP, wt.UINT, wt.UINT,
                            ctypes.c_void_p, ctypes.c_void_p, wt.UINT]
gdi32.GetDIBits.restype = ctypes.c_int

user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
SRCCOPY = 0x00CC0020


class BMIH(ctypes.Structure):
    _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
                ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG),
                ("biYPelsPerMeter", wt.LONG), ("biClrUsed", wt.DWORD),
                ("biClrImportant", wt.DWORD)]


class Grabber:
    """复用一块 DIB，避免每帧重建 DC/位图。"""

    def __init__(self):
        self.hdc = user32.GetDC(None)
        self.mem = None
        self.bmp = None
        self.old = None
        self.w = 0
        self.h = 0

    def _ensure(self, w, h):
        if w == self.w and h == self.h and self.mem:
            return
        if self.mem:
            gdi32.SelectObject(self.mem, self.old)
            gdi32.DeleteObject(self.bmp)
            gdi32.DeleteDC(self.mem)
        self.mem = gdi32.CreateCompatibleDC(self.hdc)
        self.bmp = gdi32.CreateCompatibleBitmap(self.hdc, w, h)
        self.old = gdi32.SelectObject(self.mem, self.bmp)
        self.w, self.h = w, h

    def pixels(self, l, t, w, h):
        """返回 top-down BGRA 字节串（只抓 (l,t,w,h) 这一块）。"""
        self._ensure(w, h)
        gdi32.BitBlt(self.mem, 0, 0, w, h, self.hdc, l, t, SRCCOPY)
        bi = BMIH()
        bi.biSize = ctypes.sizeof(BMIH)
        bi.biWidth = w
        bi.biHeight = -h
        bi.biPlanes = 1
        bi.biBitCount = 32
        bi.biCompression = 0
        buf = ctypes.create_string_buffer(w * h * 4)
        gdi32.GetDIBits(self.mem, self.bmp, 0, h, buf, ctypes.byref(bi), 0)
        return buf.raw

    def close(self):
        if self.mem:
            gdi32.SelectObject(self.mem, self.old)
            gdi32.DeleteObject(self.bmp)
            gdi32.DeleteDC(self.mem)
            self.mem = None
        user32.ReleaseDC(None, self.hdc)


def save_png(raw, w, h, dst):
    rows = []
    for y in range(h):
        base = y * w * 4
        out = bytearray(w * 3)
        for x in range(w):
            b, g, r = raw[base + x * 4], raw[base + x * 4 + 1], raw[base + x * 4 + 2]
            out[x * 3] = r
            out[x * 3 + 1] = g
            out[x * 3 + 2] = b
        rows.append(bytes(out))

    def chunk(t, data):
        c = t + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(b"".join(b"\x00" + r for r in rows), 6))
    png += chunk(b"IEND", b"")
    dst.write_bytes(png)


def content_matrix(raw, w, h, nx=8, ny=8, tol=40):
    """把区域切成 nx×ny 块，每块算"与块内众数色差异 > tol 的像素占比"。

    众数色量化到每通道 16 级（>>4），抗抗锯齿噪声。返回 0~100 的百分比矩阵。
    背景块（纯色）≈0；有图标/文字的块明显 >5。
    """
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
            bg, bgn = cnt.most_common(1)[0]
            total = sum(cnt.values())
            diff = total - bgn
            row.append(round(100.0 * diff / total, 1))
        mat.append(row)
    return mat


def find_main(pid, minw=500, minh=400):
    res = []
    CB = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(h, _):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(h):
            r = wt.RECT()
            user32.GetWindowRect(h, ctypes.byref(r))
            if (r.right - r.left) >= minw and (r.bottom - r.top) >= minh:
                res.append(h)
        return True

    user32.EnumWindows(CB(cb), 0)
    return res


def read_log(log_path, offset):
    """读日志新增部分（UTF-16 LE）。返回 (文本行列表, 新偏移)。"""
    try:
        data = log_path.read_bytes()
    except OSError:
        return [], offset
    if len(data) <= offset:
        return [], offset
    chunk = data[offset:]
    if len(chunk) % 2:
        chunk = chunk[:-1]
    txt = chunk.decode("utf-16-le", "replace")
    return txt.splitlines(), len(data)


def main():
    tag = sys.argv[1] if len(sys.argv) > 1 else "rv3"
    exe = ROOT / (sys.argv[2] if len(sys.argv) > 2 else "ExBarBrowser.rv3.exe")
    if not exe.exists():
        print("缺少 exe:", exe)
        return 1

    profile = ROOT / ".probe" / ("boot_" + tag)
    tmpdir = profile / "tmp"
    data = profile / "data"
    data.mkdir(parents=True, exist_ok=True)
    tmpdir.mkdir(parents=True, exist_ok=True)
    log_path = tmpdir / "ExBarBrowser.log"
    if log_path.exists():
        log_path.unlink()
    for old in (log_path.parent / (log_path.name + ".1"),):
        if old.exists():
            old.unlink()

    sfile = data / "settings.json"
    cfg = {}
    if sfile.exists():
        try:
            cfg = json.loads(sfile.read_text(encoding="utf-8"))
        except Exception:
            cfg = {}
    cfg["customFileList"] = True      # 自绘文件列表：本探针的被测对象
    cfg["acrylicBackdrop"] = True     # 亚克力：用户说这种材质下最明显
    cfg["themeMode"] = "dark"
    # 【必须固定视图档位】否则新 profile 的 viewPrefsMigrated=false 会触发迁移 +
    # "导航后 120ms×25 重套"，几百毫秒内把视图从"详细信息"换成"大图标"。
    # 那会让"首帧 vs 终态"的矩阵对比变成**两种视图模式的对比**（实测踩过：
    # 12/64 块差异全是这个，不是内容缺失），也会给启动计时掺进 25 次重套的开销。
    cfg["viewMode"] = 5               # 5 = 详细信息
    cfg["viewSysFolderMode"] = 5
    cfg["viewPrefsMigrated"] = True
    sfile.write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding="utf-8")

    env = dict(os.environ)
    env["EXBARBROWSER_PROFILE"] = str(profile)
    env["EXBARBROWSER_MULTI"] = "1"
    env["TEMP"] = str(tmpdir)
    env["TMP"] = str(tmpdir)

    print("profile:", profile)
    print("log    :", log_path)
    proc = subprocess.Popen([str(exe)], env=env, cwd=str(ROOT),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    g = Grabber()
    frames = []
    try:
        # ── 高频轮询：窗口一可见立刻记 t0 ──────────────────────────────
        t_start = time.perf_counter()
        hwnd = 0
        deadline = t_start + 20.0
        while time.perf_counter() < deadline:
            hs = find_main(proc.pid)
            if hs:
                hwnd = hs[0]
                break
            time.sleep(0.002)
        if not hwnd:
            print("!! 20s 内没等到窗口")
            return 1
        t_vis = time.perf_counter()
        print("窗口可见于启动后 %.0f ms  hwnd=%d" % ((t_vis - t_start) * 1000, hwnd))

        # ── 置顶 + 挪到屏幕右下角 ────────────────────────────────────────
        # 屏幕 BitBlt 拍的是"屏幕上是什么"，被用户的前台窗口盖住就拍到别人
        # （实测抓到过 WorkBuddy 自己的界面）。而 PrintWindow 对**自绘列表**
        # 不可靠 —— 自绘层不响应 WM_PRINT，拍出来是父窗口底色。
        # 所以只能让窗口真的露出来：HWND_TOPMOST + SWP_NOACTIVATE。
        # **不抢焦点**（NOACTIVATE），不模拟任何输入，符合 R21 的判据。
        user32.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int,
                                        ctypes.c_int, ctypes.c_int, wt.UINT]
        user32.SetWindowPos.restype = wt.BOOL
        wr = wt.RECT()
        user32.GetWindowRect(hwnd, ctypes.byref(wr))
        ww, wh = wr.right - wr.left, wr.bottom - wr.top
        sw, sh = user32.GetSystemMetrics(0), user32.GetSystemMetrics(1)
        user32.SetWindowPos(hwnd, wt.HWND(-1), max(0, sw - ww - 20), max(0, sh - wh - 70),
                            0, 0, 0x0010 | 0x0001)  # SWP_NOACTIVATE | SWP_NOSIZE
        time.sleep(0.03)

        cr = wt.RECT()
        user32.GetClientRect(hwnd, ctypes.byref(cr))
        pt = wt.POINT(0, 0)
        user32.ClientToScreen(hwnd, ctypes.byref(pt))
        cw, ch = cr.right - cr.left, cr.bottom - cr.top
        cl, ct = pt.x, pt.y
        print("客户区: (%d,%d) %dx%d" % (cl, ct, cw, ch))

        # ── 归属判据（红线，别跳过）──────────────────────────────────────
        # 屏幕上那一点必须属于被测窗口。否则 BitBlt 读到的是别人的像素，
        # 矩阵却照样能算出"首帧=终态"这种漂亮结论 —— 那是假的。
        user32.WindowFromPoint.argtypes = [wt.POINT]
        user32.WindowFromPoint.restype = wt.HWND
        user32.GetAncestor.argtypes = [wt.HWND, wt.UINT]
        user32.GetAncestor.restype = wt.HWND
        owner = user32.GetAncestor(
            user32.WindowFromPoint(wt.POINT(cl + cw // 2, ct + ch // 2)), 2)  # GA_ROOT
        if owner != hwnd:
            print("!! 归属判据不成立：中心点属于 hwnd=%d，被测窗口=%d" % (owner, hwnd))
            print("!! 屏幕取证无效（被遮挡/锁屏），下面的矩阵不可信")
            return 2
        print("归属 OK：中心点属于被测窗口")

        # ── 连拍：首帧 + 每 ~30ms 一帧，共 10 帧 ────────────────────────
        for i in range(10):
            raw = g.pixels(cl, ct, cw, ch)
            ts = (time.perf_counter() - t_vis) * 1000
            mat = content_matrix(raw, cw, ch)
            frames.append((i, ts, mat, raw))
            print("  帧%02d +%6.1fms" % (i, ts))
            if i == 0:
                save_png(raw, cw, ch, OUT / ("boot_%s_f00.png" % tag))
            time.sleep(0.03)

        # ── 终态 ─────────────────────────────────────────────────────
        time.sleep(1.5)
        raw = g.pixels(cl, ct, cw, ch)
        mat = content_matrix(raw, cw, ch)
        frames.append(("final", (time.perf_counter() - t_vis) * 1000, mat, raw))
        save_png(raw, cw, ch, OUT / ("boot_%s_final.png" % tag))
    finally:
        g.close()
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                       capture_output=True)
        time.sleep(0.8)

    # ── 矩阵报告 ─────────────────────────────────────────────────────
    final_mat = frames[-1][2]
    print("\n=== 内容密度矩阵（8x8，百分比；终态 vs 首帧）===")
    print("终态:")
    for row in final_mat:
        print("  " + " ".join("%5.1f" % v for v in row))
    print("首帧:")
    for row in frames[0][2]:
        print("  " + " ".join("%5.1f" % v for v in row))

    # 逐帧"与终态的差距"：每块差 >8 个百分点算"还没画出来"
    print("\n=== 逐帧未就绪块数（|首帧-终态|>8 的块）===")
    for i, ts, mat, _ in frames:
        miss = sum(1 for gy in range(8) for gx in range(8)
                   if abs(mat[gy][gx] - final_mat[gy][gx]) > 8)
        print("  帧%-5s +%7.1fms  未就绪块=%2d/64" % (str(i), ts, miss))

    # ── 日志时间轴 ────────────────────────────────────────────────────
    lines, _ = read_log(log_path, 0)
    print("\n=== 日志 [boot]/[customlist] ===")
    for ln in lines:
        if "[boot]" in ln or "[customlist]" in ln:
            print("  " + ln.strip())
    return 0


if __name__ == "__main__":
    sys.exit(main())
