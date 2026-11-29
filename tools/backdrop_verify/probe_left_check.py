"""抓探针窗口的屏幕像素，验证 DWM 框延伸的**左侧延伸**（cxLeftWidth）。

不发合成输入，只读；不动光标、不抢焦点。
"""
import ctypes
import ctypes.wintypes as wt
import subprocess
import sys
import time

ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
u = ctypes.windll.user32
g = ctypes.windll.gdi32
u.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.ClientToScreen.argtypes = [wt.HWND, ctypes.POINTER(wt.POINT)]
u.GetDC.argtypes = [wt.HWND]
u.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
u.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int,
                            ctypes.c_int, ctypes.c_int, wt.UINT]
u.SetWindowPos.restype = wt.BOOL
u.WindowFromPoint.argtypes = [wt.POINT]
u.WindowFromPoint.restype = wt.HWND
u.GetAncestor.argtypes = [wt.HWND, wt.UINT]
u.GetAncestor.restype = wt.HWND
u.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u.EnumWindows.argtypes = [ctypes.c_void_p, wt.LPARAM]
u.IsWindowVisible.argtypes = [wt.HWND]
u.GetSystemMetrics.argtypes = [ctypes.c_int]
u.GetSystemMetrics.restype = ctypes.c_int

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


class BMI(ctypes.Structure):
    _fields_ = [('biSize', wt.DWORD), ('biWidth', wt.LONG), ('biHeight', wt.LONG),
                ('biPlanes', wt.WORD), ('biBitCount', wt.WORD), ('biCompression', wt.DWORD),
                ('biSizeImage', wt.DWORD), ('biXPelsPerMeter', wt.LONG),
                ('biYPelsPerMeter', wt.LONG), ('biClrUsed', wt.DWORD),
                ('biClrImportant', wt.DWORD)]


WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)


def find_by_class(pid, cls_want):
    out = []

    def cb(hwnd, _):
        buf = ctypes.create_unicode_buffer(256)
        u.GetClassNameW(hwnd, buf, 256)
        if buf.value == cls_want:
            p = wt.DWORD()
            u.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
            if p.value == pid:
                out.append(hwnd)
        return True
    u.EnumWindows(WNDENUMPROC(cb), 0)
    return out


def grab(x, y, w, h):
    screen = u.GetDC(0)
    mem = g.CreateCompatibleDC(screen)
    bmp = g.CreateCompatibleBitmap(screen, w, h)
    old = g.SelectObject(mem, bmp)
    g.BitBlt(mem, 0, 0, w, h, screen, x, y, 0x00CC0020)
    bi = BMI()
    bi.biSize = ctypes.sizeof(BMI)
    bi.biWidth = w
    bi.biHeight = -h
    bi.biPlanes = 1
    bi.biBitCount = 32
    bi.biCompression = 0
    buf = ctypes.create_string_buffer(w * h * 4)
    g.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
    data = bytes(buf)
    g.SelectObject(mem, old)
    g.DeleteObject(bmp)
    g.DeleteDC(mem)
    u.ReleaseDC(0, screen)
    return data, w, h


def avg(data, w, x0, y0, rw, rh):
    sr = sg = sb = 0
    n = 0
    for y in range(y0, y0 + rh):
        for x in range(x0, x0 + rw):
            if 0 <= x < w and 0 <= y:
                o = (y * w + x) * 4
                sb += data[o + 2]
                sg += data[o + 1]
                sr += data[o]
                n += 1
    return None if not n else (round(sr / n, 1), round(sg / n, 1), round(sb / n, 1))


def main():
    dark = sys.argv[1]
    mica = sys.argv[2]
    exe = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'probe_left.exe')
    proc = subprocess.Popen([exe, dark, mica], close_fds=True)
    hwnd = 0
    try:
        deadline = time.time() + 20
        while time.time() < deadline:
            hs = find_by_class(proc.pid, 'ExBarProbeLeftWnd')
            if hs:
                hwnd = hs[0]
                break
            time.sleep(0.3)
        if not hwnd:
            print('no window')
            return 1
        time.sleep(1.2)
        # 挪到屏幕右下空白处，避免撞上用户自己开着的窗口
        sw = u.GetSystemMetrics(0)
        sh = u.GetSystemMetrics(1)
        # 【自动找空位】本机常跑着用户自己的多个窗口（含 TOPMOST），
        # 固定位置会被压住 —— 网格试位并逐个校验归属，取第一个能站住的。
        x = y = -1
        for gy in range(0, max(1, sh - 400), 160):
            for gx in range(0, max(1, sw - 460), 160):
                u.SetWindowPos(hwnd, -1, gx, gy, 420, 340, 0x0040 | 0x0010)
                time.sleep(0.35)
                chk = u.WindowFromPoint(wt.POINT(gx + 30, gy + 30))
                rk = u.GetAncestor(chk, 2) if chk else 0
                if rk == hwnd:
                    x, y = gx, gy
                    break
            if x >= 0:
                break
        if x < 0:
            # 诊断：探针窗口到底在不在、能不能置顶、坐标是否合理
            wr0 = wt.RECT()
            u.GetWindowRect(hwnd, ctypes.byref(wr0))
            r = u.SetWindowPos(hwnd, -1, 10, 10, 420, 340, 0x0040 | 0x0010)
            time.sleep(0.6)
            wr1 = wt.RECT()
            u.GetWindowRect(hwnd, ctypes.byref(wr1))
            chk = u.WindowFromPoint(wt.POINT(40, 40))
            rk = u.GetAncestor(chk, 2) if chk else 0
            print('DIAG setpos=%d rect0=%s rect1=%s ours=%d at(40,40)=%d visible=%d'
                  % (r, (wr0.left, wr0.top, wr0.right, wr0.bottom),
                     (wr1.left, wr1.top, wr1.right, wr1.bottom),
                     int(hwnd), int(rk or 0), int(u.IsWindowVisible(hwnd))))
            print('NO FREE SPOT')
            return 3
        # 再置顶一次并复核（置顶后可能被别人的 TOPMOST 压回去）
        for _ in range(3):
            u.SetWindowPos(hwnd, -1, x, y, 420, 340, 0x0040 | 0x0010)
            time.sleep(0.4)
            chk = u.WindowFromPoint(wt.POINT(x + 30, y + 30))
            rk = u.GetAncestor(chk, 2) if chk else 0
            if rk == hwnd:
                break
        wr = wt.RECT()
        u.GetWindowRect(hwnd, ctypes.byref(wr))
        pt = wt.POINT(0, 0)
        u.ClientToScreen(hwnd, ctypes.byref(pt))
        cx, cy = pt.x, pt.y
        cw = wr.right - wr.left
        ch = wr.bottom - wr.top
        # 归属校验：抓到的必须是我们这个窗口
        owners = []
        for (px, py) in [(cx + 30, cy + 30), (cx + cw // 2, cy + ch // 2)]:
            child = u.WindowFromPoint(wt.POINT(px, py))
            root = u.GetAncestor(child, 2) if child else 0
            owners.append(int(root or 0))
        if any(o != int(hwnd) for o in owners):
            print('WRONG WINDOW owners=%s ours=%s' % (owners, int(hwnd)))
            return 2
        data, w, h = grab(cx, cy, cw, ch)
        # 客户区内：左侧 0..200 相对客户区；右边 200.. 客户区宽
        print('dark=%s mica=%s' % (dark, mica))
        print('  左侧带(x=20..180)  =', avg(data, w, 20, 60, 160, 40))
        print('  右侧区(x=220..380) =', avg(data, w, 220, 60, 160, 40))
        print('  顶栏(x=20..380,y=2..20) =', avg(data, w, 20, 2, 360, 18))
        return 0
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except Exception:
                proc.kill()


if __name__ == '__main__':
    import os
    sys.exit(main())
