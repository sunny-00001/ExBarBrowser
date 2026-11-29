# -*- coding: utf-8 -*-
"""端到端验证 Mica Alt 档位在主程序里的生效链路（零模拟输入）。

【纪律】
  · 不发合成输入、不动光标、不抢焦点（AGENTS.md R21）
  · 独占 profile（EXBARBROWSER_PROFILE 绝对路径 + EXBARBROWSER_MULTI=1）
  · 只读截图（PrintWindow）+ ebbctl 通道
  · 启动+操作+取证写同一脚本，finally 里 taskkill（父进程退出会带走进程树）

【验什么】
  1. config.set backdropMode=micaalt 能被接受（不被校验回退成 off）
  2. config.list 读回的值仍是 micaalt（没被静默改写）
  3. 主窗口客户区的材质读数随档位变化（Mica Alt 浅色锚色 220 vs Mica 243）
"""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(r"E:\ExBarBrowser")
EXE = ROOT / "ExBarBrowser.verify_material.exe"
PROFILE = Path(r"E:\ExBarBrowser\.probe\micaalt_verify")
BBCTL = ROOT / "tools" / "ebbctl.py"

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
dwmapi = ctypes.windll.dwmapi

user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))

WS_EX_LAYERED = 0x00080000


def find_exe_windows(pid):
    """列出目标进程的所有顶层窗口（不抢焦点）。"""
    found = []
    WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(hwnd, _):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    user32.EnumWindows(WNDENUMPROC(cb), 0)
    return found


def sample_client(hwnd):
    """PrintWindow 读客户区，返回若干采样点的 (r,g,b)。"""
    r = wt.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(r))
    w, h = r.right, r.bottom
    if w <= 0 or h <= 0:
        return None, []
    hdc = user32.GetDC(hwnd)
    mem = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, h)
    old = gdi32.SelectObject(mem, bmp)
    # PW_CLIENTONLY(1) | PW_RENDERFULLCONTENT(2)
    user32.PrintWindow(hwnd, mem, 3)
    class BITMAPINFOHEADER(ctypes.Structure):
        _fields_ = [("biSize", wt.DWORD), ("biWidth", ctypes.c_long),
                    ("biHeight", ctypes.c_long), ("biPlanes", wt.WORD),
                    ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                    ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", ctypes.c_long),
                    ("biYPelsPerMeter", ctypes.c_long),
                    ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD)]

    class BITMAPINFO(ctypes.Structure):
        _fields_ = [("bmiHeader", BITMAPINFOHEADER), ("bmiColors", wt.DWORD * 3)]

    bi = BITMAPINFO()
    bi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bi.bmiHeader.biWidth = w
    bi.bmiHeader.biHeight = -h
    bi.bmiHeader.biPlanes = 1
    bi.bmiHeader.biBitCount = 32
    buf = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)

    def at(x, y):
        o = (y * w + x) * 4
        b = buf[o][0] if isinstance(buf[o], bytes) else buf[o]
        g = buf[o + 1][0] if isinstance(buf[o + 1], bytes) else buf[o + 1]
        rr = buf[o + 2][0] if isinstance(buf[o + 2], bytes) else buf[o + 2]
        return (rr, g, b)

    pts = [("中", at(w // 2, h // 2)),
           ("左上", at(6, 6)),
           ("右上", at(w - 6, 6))]
    gdi32.SelectObject(mem, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(hwnd, hdc)
    return (w, h), pts


def call(cmd, args_json):
    p = subprocess.run([sys.executable, str(BBCTL), "--profile", str(PROFILE),
                        "call", cmd, args_json],
                       capture_output=True, timeout=60, cwd=str(ROOT))
    return p.stdout.decode("gbk", "replace") + p.stderr.decode("gbk", "replace")


def read_backdrop_mode():
    p = subprocess.run([sys.executable, str(BBCTL), "--profile", str(PROFILE),
                        "call", "config.list", "{}"],
                       capture_output=True, timeout=60, cwd=str(ROOT))
    out = p.stdout.decode("gbk", "replace") + p.stderr.decode("gbk", "replace")
    # 找 "backdropMode" 后面紧跟的 value 字段
    import re
    m = re.search(r'"backdropMode".{0,40}?"value"\s*:\s*"([^"]*)"', out, re.S)
    if m:
        return "value=" + m.group(1)
    for line in out.splitlines():
        if "backdropMode" in line:
            return line.strip()
    return out[:400]


def main():
    if not EXE.exists():
        print("验证 exe 不存在")
        return 1
    PROFILE.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env["EXBARBROWSER_PROFILE"] = str(PROFILE)
    env["EXBARBROWSER_MULTI"] = "1"

    print("=== 启动隔离实例 ===")
    proc = subprocess.Popen([str(EXE), "--ai"], env=env, cwd=str(ROOT),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(4.0)
    try:
        hwnds = find_exe_windows(proc.pid)
        if not hwnds:
            print("未找到主窗口")
            return 2
        hwnd = hwnds[0]
        print(f"主窗口 hwnd={hwnd}")

        for mode in ("mica", "micaalt", "acrylic", "off"):
            r = call("config.set", '{"key":"backdropMode","value":"%s"}' % mode)
            ok = "verdict" in r or "true" in r.lower()
            time.sleep(1.6)
            back = read_backdrop_mode()
            size, pts = sample_client(hwnd)
            print(f"\n--- 档位 {mode} ---")
            print(f"  config.set 返回: {'有响应' if ok else '空'}")
            print(f"  读回: {back[:160]}")
            if size:
                print(f"  客户区 {size[0]}x{size[1]} 采样: " +
                      "  ".join(f"{n}={rgb}" for n, rgb in pts))
    finally:
        print("\n=== 关闭隔离实例 ===")
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                       capture_output=True, text=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
