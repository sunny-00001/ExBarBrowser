#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""probe_backdrop2.exe 的批量配置矩阵取样器。

【目的】把全网调研发现的三个缺口在**真实 DWM** 下各跑一遍，读出客户区
三段底色（黑/灰/白）经 DWM 合成后的**实际像素值**，用数值判断：
  · 属性 17 + 宿主材质 是否让客户区透出真材质（浅色下文字能否保住）
  · Mica(2) vs MicaAlt(4) 的锚色与动态范围差异
  · SetWindowCompositionAttribute（框延伸=0）在各 Alpha 下的底色

【为什么必须抓屏读像素，不能靠肉眼】
遮罩合成发生在 DWM 合成器里，GetWindowDC 读不到合成结果，只能抓屏幕。

【纪律】
  · SetProcessDpiAwarenessContext 必须先声明，否则 GetWindowRect 是虚拟化坐标、
    BitBlt 用物理像素 ⇒ 抓到旁边的窗口。
  · GetDC(0) 用完必须 ReleaseDC，否则句柄泄漏。
  · 置顶要声明 argtypes，否则 HWND 被截断 ⇒ 静默失败 ⇒ 抓到前面的窗口。
"""
import ctypes
import ctypes.wintypes as wt
import json
import subprocess
import sys
import time
from pathlib import Path

ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))

u = ctypes.windll.user32
g = ctypes.windll.gdi32

u.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u.EnumWindows.argtypes = [ctypes.c_void_p, wt.LPARAM]
u.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.ClientToScreen.argtypes = [wt.HWND, ctypes.POINTER(wt.POINT)]
u.GetDC.argtypes = [wt.HDC]
u.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
u.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int,
                            ctypes.c_int, ctypes.c_int, wt.UINT]
u.SetWindowPos.restype = wt.BOOL
u.IsWindowVisible.argtypes = [wt.HWND]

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

EXE = Path(r"E:\ExBarBrowser\tools\backdrop_verify\probe_backdrop2.exe")
CLASS = "ExBarProbeBd2Wnd"


class BMI(ctypes.Structure):
    _fields_ = [('biSize', wt.DWORD), ('biWidth', wt.LONG), ('biHeight', wt.LONG),
                ('biPlanes', wt.WORD), ('biBitCount', wt.WORD), ('biCompression', wt.DWORD),
                ('biSizeImage', wt.DWORD), ('biXPelsPerMeter', wt.LONG),
                ('biYPelsPerMeter', wt.LONG), ('biClrUsed', wt.DWORD),
                ('biClrImportant', wt.DWORD)]


def find_probe(pid):
    out = []

    def cb(hwnd, _):
        buf = ctypes.create_unicode_buffer(256)
        u.GetClassNameW(hwnd, buf, 256)
        if buf.value == CLASS:
            p = wt.DWORD()
            u.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
            if p.value == pid:
                out.append(hwnd)
        return True
    u.EnumWindows(WNDENUMPROC(cb), 0)
    return out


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
                bi.biHeight = -h          # 负高 = 自上而下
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


def px(buf, w, x, y):
    o = (y * w + x) * 4
    b, gg, r = buf[o], buf[o + 1], buf[o + 2]
    return (r, gg, b)


u.WindowFromPoint.argtypes = [wt.POINT]
u.WindowFromPoint.restype = wt.HWND
u.GetAncestor.argtypes = [wt.HWND, wt.UINT]
u.GetAncestor.restype = wt.HWND
u.IsWindowVisible.argtypes = [wt.HWND]
u.IsWindowVisible.restype = wt.BOOL
u.GetWindowLongW.argtypes = [wt.HWND, ctypes.c_int]
u.GetWindowLongW.restype = wt.LONG
u.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
GA_ROOT = 2
WS_EX_LAYERED = 0x00080000
WS_EX_TRANSPARENT = 0x00000020
GWL_EXSTYLE = -20

# 【系统常驻的「视觉透明」全屏窗口】它们枚举得到、WindowFromPoint 也命中，
# 但屏幕上根本没有它们。实测本机有 LockScreenBackstopFrame（2560×1600 覆盖全屏，
# exstyle = WS_EX_TOPMOST|WS_EX_NOACTIVATE，非分层）。判据只比"根窗口 != 目标窗"
# 就会把整矩阵误报 OCCLUDED（基线 light-off 实测能读到 0/128/255 三段底色，
# 证明屏幕内容就是探针本身）。⇒ 显式白名单。
INVISIBLE_SYSTEM_CLASSES = {
    "LockScreenBackstopFrame",
    "Windows.UI.Core.CoreWindow",   # 某些系统的空壳宿主
}


def occluded(hwnd, sx, sy):
    """返回 True 表示该屏幕点被**别的可见且不透明**顶层窗口盖住（不能作为读数）。"""
    hit = u.WindowFromPoint(wt.POINT(sx, sy))
    if not hit:
        return True
    root = u.GetAncestor(hit, GA_ROOT)
    if root == hwnd:
        return False
    if not u.IsWindowVisible(root):
        return False
    ex = u.GetWindowLongW(root, GWL_EXSTYLE) & 0xFFFFFFFF
    if ex & WS_EX_LAYERED:
        return False   # 分层窗口通常透明覆盖
    if ex & WS_EX_TRANSPARENT:
        return False
    b = ctypes.create_unicode_buffer(256)
    u.GetClassNameW(root, b, 256)
    if b.value in INVISIBLE_SYSTEM_CLASSES:
        return False
    return True


def raise_top(hwnd):
    """只置顶，**不抢前台**（R21：自动化脚本不得改变用户的前台窗口）。
    需要前台才能测的场景一律改成"没前台就跳过"，而不是自己抢过来。
    SWP_SHOWWINDOW=0x40；HWND_TOPMOST=-1。"""
    u.SetWindowPos(hwnd, ctypes.c_void_p(-1), 60, 60, 420, 340, 0x0040)
    u.SetWindowPos(hwnd, ctypes.c_void_p(-1), 60, 60, 420, 340, 0x0040)


def save_png(path, buf, w, h):
    """BGRA top-down → PNG（不依赖 Pillow）。"""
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
    path.write_bytes(png)


def run_case(dark, bd, attr17, host, accent, alpha, paint, extend, label,
             frameless=0, child=0):
    args = [str(EXE), str(dark), str(bd), str(attr17), str(host), str(accent),
            str(alpha), str(paint), str(extend), str(frameless), str(child)]
    p = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         text=True, errors="replace")
    try:
        hwnds = []
        for _ in range(40):
            time.sleep(0.15)
            hwnds = find_probe(p.pid)
            if hwnds:
                break
        if not hwnds:
            return {"label": label, "error": "no window"}
        h = hwnds[0]
        raise_top(h)
        time.sleep(1.2)

        cr = wt.RECT()
        u.GetClientRect(h, ctypes.byref(cr))
        pt = wt.POINT(0, 0)
        u.ClientToScreen(h, ctypes.byref(pt))
        cw, ch = cr.right, cr.bottom

        ymid = ch // 2
        w4 = cw // 4
        pts = {
            "sentinel": (w4 // 2, ymid),      # 品红：链路自校验
            "black": (w4 + w4 // 2, ymid),    # 纯黑遮罩：完全透材质
            "gray": (2 * w4 + w4 // 2, ymid),  # 中灰遮罩
            "white": (3 * w4 + w4 // 2, ymid),  # 纯白遮罩
        }
        if child:
            pts["child_center"] = (cw // 2, ch // 2)

        # 【遮挡重试 + 哨兵校验】
        # 读数必须满足：sentinel 段读到品红 (255,0,255)。
        # 不满足 ⇒ 抓到的是别的窗口（实测本机有 8 个系统 topmost 窗口排在探针之前）
        # ⇒ 该轮无效，重试；仍不满足就标 INVALID，不许把别的窗口的像素当读数。
        samples = None
        valid = False
        for _try in range(4):
            raise_top(h)
            time.sleep(0.7)
            buf = grab(pt.x, pt.y, cw, ch)
            samples = {}
            for k, (lx, ly) in pts.items():
                if occluded(h, pt.x + lx, pt.y + ly):
                    samples[k] = "OCCLUDED"
                else:
                    samples[k] = px(buf, cw, lx, ly)
            s = samples.get("sentinel")
            if isinstance(s, tuple) and s[0] > 200 and s[1] < 60 and s[2] > 200:
                valid = True
                break
            # 哨兵没读到：把窗口真正提到最前（去掉 topmost 再加一次）
            u.SetWindowPos(h, ctypes.c_void_p(-2), 60, 60, 420, 340, 0x0040)  # HWND_NOTOPMOST
            time.sleep(0.3)
        # 存 PNG 供人工核对
        save_png(Path(r"E:\ExBarBrowser\tools\backdrop_verify") / f"probe2_{label}.png",
                 buf, cw, ch)
        return {"label": label, "args": args[1:], "samples": samples, "valid": valid,
                "client": [pt.x, pt.y, cw, ch]}
    finally:
        try:
            p.terminate()
            p.wait(timeout=5)
        except Exception:
            p.kill()


CASES = [
    # 基线：不设任何新东西
    (0, 0, 0, 0, 0, 0, 1, 0, "light-off"),
    (1, 0, 0, 0, 0, 0, 1, 0, "dark-off"),
    # 缺口 1：属性 17 + 宿主材质（不刷底，让材质自己透）
    (0, 2, 1, 1, 0, 0, 0, 0, "light-host-attr17-nopaint"),
    (0, 2, 0, 1, 0, 0, 0, 0, "light-host-noattr17-nopaint"),
    (1, 2, 1, 1, 0, 0, 0, 0, "dark-host-attr17-nopaint"),
    (1, 2, 0, 1, 0, 0, 0, 0, "dark-host-noattr17-nopaint"),
    # 缺口 2：Mica Alt(4) vs Mica(2)，用框延伸路线读锚色
    (0, 2, 0, 0, 0, 0, 1, 1, "light-mica-extend"),
    (0, 4, 0, 0, 0, 0, 1, 1, "light-micaalt-extend"),
    (1, 2, 0, 0, 0, 0, 1, 1, "dark-mica-extend"),
    (1, 4, 0, 0, 0, 0, 1, 1, "dark-micaalt-extend"),
    # 缺口 3：旧 API 亚克力（框延伸=0）
    (0, 0, 0, 0, 1, 128, 1, 0, "light-accent-oldapi-a128"),
    (0, 0, 0, 0, 1, 255, 1, 0, "light-accent-oldapi-a255"),
    (0, 0, 0, 0, 1, 90, 1, 0, "light-accent-oldapi-a90"),
    (1, 0, 0, 0, 1, 128, 1, 0, "dark-accent-oldapi-a128"),
    # 缺口 3 补充：frameless + 不刷底（微软说旧 API 需要"框延伸=0 + 背景透明"）
    (0, 0, 0, 0, 1, 128, 0, 0, "light-accent-frameless-nopaint-a128", 1),
    (0, 0, 0, 0, 1, 255, 0, 0, "light-accent-frameless-nopaint-a255", 1),
    (0, 0, 0, 0, 1, 90, 0, 0, "light-accent-frameless-nopaint-a90", 1),
    (1, 0, 0, 0, 1, 128, 0, 0, "dark-accent-frameless-nopaint-a128", 1),
    (0, 0, 0, 0, 0, 0, 0, 0, "light-frameless-nopaint-baseline", 1),
    # 属性 17 + 宿主材质 + frameless（纯客户区，避开 GDI 边框）
    (0, 2, 1, 1, 0, 0, 0, 0, "light-host-attr17-frameless", 1),
    (1, 2, 1, 1, 0, 0, 0, 0, "dark-host-attr17-frameless", 1),
    # 属性 17 + 宿主材质 + 刷底（证明"客户区刷不透明底就盖住材质"）
    (0, 2, 1, 1, 0, 0, 1, 0, "light-host-attr17-paint"),
    # 决定性测试：宿主材质 + **纯色 GDI 子窗口** —— 子窗口像素能否画在材质之上？
    (0, 2, 1, 1, 0, 0, 1, 0, "light-host-attr17-child", 0, 1),
    (1, 2, 1, 1, 0, 0, 1, 0, "dark-host-attr17-child", 0, 1),
    (0, 2, 0, 1, 0, 0, 1, 0, "light-host-noattr17-child", 0, 1),
    # 只用属性 17 + 材质类型，不挂 DC brush：看纯 DWM 路线浅色锚色
    (0, 2, 1, 0, 0, 0, 1, 0, "light-attr17-only-paint"),
    (0, 4, 1, 0, 0, 0, 1, 0, "light-attr17-micaalt-paint"),
]

if __name__ == "__main__":
    out = []
    for c in CASES:
        r = run_case(*c)
        out.append(r)
        print(json.dumps(r, ensure_ascii=False))
    Path(r"E:\ExBarBrowser\tools\backdrop_verify\probe2_result.json").write_text(
        json.dumps(out, ensure_ascii=False, indent=1), encoding="utf-8")
