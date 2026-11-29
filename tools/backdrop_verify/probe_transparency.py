# -*- coding: utf-8 -*-
"""probe_transparency.py —— 判定"窗口颜色是否随身后背景变化"（= 有没有透光）。

【为什么要问】用户反馈："深色亚克力窗口放在白色或黑色背景上方，窗口颜色没变化，
似乎不透光"。

真材质有两种采样源：
  · DWM 系统材质（DWMWA_SYSTEMBACKDROP_TYPE）：采样**壁纸**，与身后的窗口无关；
  · HostBackdropBrush（合成层）：采样**窗口身后的内容**，这才是"透光"。
所以判据是：把一块纯色背板插到窗口正后方，看窗口颜色是否跟着变。

【做法】起一个隔离实例（独立 profile），在它正后方插一块比窗口大一圈的背板，
依次刷洋红 / 白 / 黑，每次抓屏读窗口同一批点 + 读一个**窗口外**的点做背板自证。

判据：
  · 背板自证 != 背板色 ⇒ 实验无效（背板没显示 / 被遮挡 / 句柄截断），读数作废；
  · 窗口读数随背板变 ⇒ 材质采样身后内容（透光）；
  · 窗口读数恒定     ⇒ 材质只采样壁纸（或不透明平涂）。

【本脚本踩过的坑（别重犯）】
  1. ctypes 不声明 argtypes 时，HWND/HDC 按 32 位截断 ⇒ FillRect 画到垃圾句柄，
     背板显示成 126 灰，整组读数无效。所有 user32/gdi32 调用必须显式 argtypes。
  2. 背板只铺窗口矩形时没法自证"背板到底显示了没有" ⇒ 必须比窗口大一圈并读窗口外。
  3. 窗口可能贴在屏幕左上角 ⇒ 自证点取**右侧**并夹到屏幕内。

用法：python probe_transparency.py [dark|light] [mica|acrylic|micaalt] [exe]
只读屏幕、不抢前台、不投合成输入；跑完杀进程树。
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
u = ctypes.windll.user32
g = ctypes.windll.gdi32
k = ctypes.windll.kernel32

# ---------- 句柄必须按 64 位声明，否则一切读数无效 ----------
u.GetDC.argtypes = [wt.HWND]
u.GetDC.restype = wt.HDC
u.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
u.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.IsWindowVisible.argtypes = [wt.HWND]
u.IsWindowVisible.restype = wt.BOOL
u.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u.GetWindowThreadProcessId.restype = wt.DWORD
u.GetSystemMetrics.argtypes = [ctypes.c_int]
u.GetSystemMetrics.restype = ctypes.c_int
u.ShowWindow.argtypes = [wt.HWND, ctypes.c_int]
u.UpdateWindow.argtypes = [wt.HWND]
u.InvalidateRect.argtypes = [wt.HWND, ctypes.c_void_p, wt.BOOL]
u.DestroyWindow.argtypes = [wt.HWND]
u.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int,
                           ctypes.c_int, ctypes.c_int, wt.UINT]
u.GetWindow.argtypes = [wt.HWND, wt.UINT]
u.GetWindow.restype = wt.HWND
u.SetWindowPos.restype = wt.BOOL
u.DefWindowProcW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
u.DefWindowProcW.restype = ctypes.c_ssize_t
k.GetModuleHandleW.argtypes = [wt.LPCWSTR]
k.GetModuleHandleW.restype = wt.HMODULE
g.CreateCompatibleDC.argtypes = [wt.HDC]
g.CreateCompatibleDC.restype = wt.HDC
g.CreateCompatibleBitmap.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
g.CreateCompatibleBitmap.restype = wt.HBITMAP
g.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
g.SelectObject.restype = wt.HGDIOBJ
g.BitBlt.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                     wt.HDC, ctypes.c_int, ctypes.c_int, wt.DWORD]
g.BitBlt.restype = wt.BOOL
g.DeleteObject.argtypes = [wt.HGDIOBJ]
g.DeleteDC.argtypes = [wt.HDC]
g.CreateSolidBrush.argtypes = [wt.DWORD]
g.CreateSolidBrush.restype = wt.HBRUSH
# FillRect 在 user32 里，不在 gdi32（ctypes 找不到会报 'function FillRect not found'）
u.FillRect.argtypes = [wt.HDC, ctypes.POINTER(wt.RECT), wt.HBRUSH]
u.FillRect.restype = ctypes.c_int

WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM)
# EnumWindows 的回调是 2 个参数，别拿 WNDPROC（4 个）去套
ENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
u.EnumWindows.argtypes = [ENUMPROC, wt.LPARAM]
u.RegisterClassExW.argtypes = [ctypes.c_void_p]
u.CreateWindowExW.argtypes = [wt.DWORD, wt.LPCWSTR, wt.LPCWSTR, wt.DWORD,
                              ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                              wt.HWND, wt.HMENU, wt.HINSTANCE, ctypes.c_void_p]
u.CreateWindowExW.restype = wt.HWND


class BMIH(ctypes.Structure):
    _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
                ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG),
                ("biYPelsPerMeter", wt.LONG), ("biClrUsed", wt.DWORD),
                ("biClrImportant", wt.DWORD)]


g.GetDIBits.argtypes = [wt.HDC, wt.HBITMAP, wt.UINT, wt.UINT, ctypes.c_void_p,
                        ctypes.POINTER(BMIH), wt.UINT]


def grab(rect):
    """抓屏幕 rect=(l,t,r,b)，返回 (w,h,buf)，buf 为 BGRA 自上而下。"""
    l, t, r, b = rect
    w, h = r - l, b - t
    if w <= 0 or h <= 0:
        return 0, 0, b''
    sdc = u.GetDC(None)
    if not sdc:
        return 0, 0, b''
    mem = g.CreateCompatibleDC(sdc)
    bmp = g.CreateCompatibleBitmap(sdc, w, h)
    old = g.SelectObject(mem, bmp)
    ok = g.BitBlt(mem, 0, 0, w, h, sdc, l, t, 0x00CC0020)
    bi = BMIH()
    bi.biSize = ctypes.sizeof(BMIH)
    bi.biWidth = w
    bi.biHeight = -h
    bi.biPlanes = 1
    bi.biBitCount = 32
    buf = ctypes.create_string_buffer(w * h * 4)
    g.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
    g.SelectObject(mem, old)
    g.DeleteObject(bmp)
    g.DeleteDC(mem)
    u.ReleaseDC(None, sdc)
    return (w, h, buf.raw) if ok else (0, 0, b'')


def px(buf, w, x, y):
    o = (y * w + x) * 4
    return buf[o + 2], buf[o + 1], buf[o]


# ---------- 背板窗口 ----------
g_color = ctypes.c_uint32(0x00FF00FF)


@WNDPROC
def panel_proc(h, m, w, l):
    if m == 0x0014:  # WM_ERASEBKGND
        rc = wt.RECT()
        u.GetClientRect(h, ctypes.byref(rc))
        br = g.CreateSolidBrush(g_color.value)
        u.FillRect(w, ctypes.byref(rc), br)
        g.DeleteObject(br)
        return 1
    return u.DefWindowProcW(h, m, w, l)


class WNDCLASSEXW(ctypes.Structure):
    _fields_ = [("cbSize", wt.UINT), ("style", wt.UINT), ("lpfnWndProc", WNDPROC),
                ("cbClsExtra", ctypes.c_int), ("cbWndExtra", ctypes.c_int),
                ("hInstance", wt.HINSTANCE), ("hIcon", wt.HICON),
                ("hCursor", wt.HANDLE), ("hbrBackground", wt.HBRUSH),
                ("lpszMenuName", wt.LPCWSTR), ("lpszClassName", wt.LPCWSTR),
                ("hIconSm", wt.HICON)]


def make_panel(rect):
    hinst = k.GetModuleHandleW(None)
    wc = WNDCLASSEXW()
    wc.cbSize = ctypes.sizeof(WNDCLASSEXW)
    wc.lpfnWndProc = panel_proc
    wc.hInstance = hinst
    wc.lpszClassName = "ExBarTransPanel"
    if not u.RegisterClassExW(ctypes.byref(wc)):
        print('  (RegisterClass err=%d，可能已注册)' % k.GetLastError())
    h = u.CreateWindowExW(0x00000080 | 0x08000000, "ExBarTransPanel", "panel",
                          0x80000000, rect[0], rect[1], rect[2] - rect[0],
                          rect[3] - rect[1], None, None, hinst, None)
    print('  panel hwnd', hex(h) if h else None)
    u.ShowWindow(h, 8)  # SW_SHOWNA
    return h


def set_panel(h, color):
    g_color.value = color
    u.InvalidateRect(h, None, True)
    u.UpdateWindow(h)


# ---------- 产品实例 ----------
def prepare_profile(mode_theme, mode_backdrop):
    prof = os.path.join(ROOT, 'data', 'test-profile-trans')
    tpl = os.path.join(ROOT, 'data', 'test-profile-sel-dark')
    if os.path.isdir(prof):
        shutil.rmtree(prof)
    shutil.copytree(tpl, prof)
    sp = os.path.join(prof, 'data', 'settings.json')
    with open(sp, 'r', encoding='utf-8') as f:
        d = json.load(f)
    d['themeMode'] = mode_theme
    d['backdropMode'] = mode_backdrop
    d['confirmCloseTabs'] = False
    with open(sp, 'w', encoding='utf-8') as f:
        json.dump(d, f, ensure_ascii=False, indent=2)
    return prof


def find_main(pid, timeout=25.0):
    found = []

    def cb(h, l):
        p = wt.DWORD()
        u.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and u.IsWindowVisible(h):
            rc = wt.RECT()
            u.GetWindowRect(h, ctypes.byref(rc))
            if rc.right - rc.left > 700 and rc.bottom - rc.top > 400:
                found.append((h, (rc.left, rc.top, rc.right, rc.bottom)))
        return True

    t0 = time.time()
    while time.time() - t0 < timeout:
        found.clear()
        u.EnumWindows(ENUMPROC(cb), 0)
        if found:
            return found[0]
        time.sleep(0.4)
    return None, None


def main():
    theme = sys.argv[1] if len(sys.argv) > 1 else 'dark'
    bd = sys.argv[2] if len(sys.argv) > 2 else 'acrylic'
    exe = sys.argv[3] if len(sys.argv) > 3 else 'ExBarBrowser.cloud.exe'
    prof = prepare_profile(theme, bd)
    env = dict(os.environ)
    env['EXBARBROWSER_PROFILE'] = prof
    env['EXBARBROWSER_MULTI'] = '1'
    p = subprocess.Popen([os.path.join(ROOT, exe)], cwd=ROOT, env=env)
    print('launched pid', p.pid, 'theme', theme, 'backdrop', bd)
    panel = None
    try:
        hwnd, rect = find_main(p.pid)
        if not hwnd:
            print('!! 没等到主窗口')
            return
        print('main hwnd', hex(hwnd), 'rect', rect)
        time.sleep(1.2)
        M = 120
        panel = make_panel((rect[0] - M, rect[1] - M, rect[2] + M, rect[3] + M))
        if not panel:
            print('!! 背板创建失败')
            return
        # 【只传 SWP_NOACTIVATE】第一版多传了 SWP_NOZORDER(0x0004) ⇒ z 序根本没动，
        # 背板留在原地，读数全是被别的窗口挡住的桌面。要"插到 app 紧下面"就必须
        # 让 hWndInsertAfter 生效。
        u.SetWindowPos(panel, hwnd, rect[0] - M, rect[1] - M,
                       rect[2] - rect[0] + 2 * M, rect[3] - rect[1] + 2 * M, 0x0010)
        # 【z 序自证】GW_HWNDNEXT(2) = 紧下面那个窗口。比"读像素猜有没有显示"可靠：
        # 像素会被别的窗口遮挡，z 序不会说谎。
        below = u.GetWindow(hwnd, 2)
        print('  z 序自证: app 紧下面 =', hex(below) if below else None,
              'panel =', hex(panel), 'MATCH' if below == panel else '!! 不匹配')
        sw, sh = u.GetSystemMetrics(0), u.GetSystemMetrics(1)
        cx = min(rect[2] + 60, sw - 10)
        cy = min(rect[1] + 100, sh - 10)
        colors = [('magenta', 0x00FF00FF), ('white', 0x00FFFFFF), ('black', 0x00000000)]
        samples = {}
        panel_seen = {}
        for name, col in colors:
            set_panel(panel, col)
            time.sleep(0.35)
            pw2, ph2, pbuf = grab((cx - 10, cy - 10, cx + 10, cy + 10))
            panel_seen[name] = px(pbuf, pw2, 10, 10) if pbuf else None
            w, h, buf = grab(rect)
            if not buf:
                print('抓屏失败')
                return
            pts = {'title': (w // 2, 8)}
            for y in range(60, h - 40, 60):
                pts['y%d_x100' % y] = (min(100, w - 1), y)
                pts['y%d_cx' % y] = (w // 2, y)
                pts['y%d_xr' % y] = (max(w - 120, 0), y)
            samples[name] = {k2: px(buf, w, x, y) for k2, (x, y) in pts.items()}

        print('\n==== 背板自证（窗口右侧 60px @%d,%d，应等于背板色）====' % (cx, cy))
        ok_panel = True
        want = {'magenta': (255, 0, 255), 'white': (255, 255, 255), 'black': (0, 0, 0)}
        for name, _ in colors:
            got = panel_seen[name]
            hit = got is not None and max(abs(got[i] - want[name][i]) for i in range(3)) <= 8
            ok_panel = ok_panel and hit
            print('  %-8s %s  %s' % (name, got, 'OK' if hit else '!! 不符'))
        if not ok_panel:
            print('  ⇒ 背板没显示/被遮挡，下面的读数**作废**')

        print('\n==== 同一采样点在三种背板下的差异 ====')
        for k2 in samples['magenta'].keys():
            a = samples['magenta'][k2]
            b = samples['white'][k2]
            c = samples['black'][k2]
            d = max(abs(a[i] - b[i]) for i in range(3))
            d2 = max(abs(a[i] - c[i]) for i in range(3))
            flag = '  <== 随背景变' if max(d, d2) >= 6 else ''
            print('  %-12s 洋红%-16s 白%-16s 黑%-16s Δ=%d%s' % (k2, a, b, c, max(d, d2), flag))
    finally:
        if panel:
            u.DestroyWindow(panel)
        subprocess.run(['taskkill', '/F', '/T', '/PID', str(p.pid)], capture_output=True)


main()
