# -*- coding: utf-8 -*-
"""材质实测：隔离实例 + 切档位 + 打开弹层 + 读屏幕像素 + 归属校验。

【为什么自己抓屏而不是用现成脚本】
  · scripts/shot.py 按**类名**取第一个窗口 —— 会抓到用户自己正在跑的那个实例。
    这里一律**按 pid**（GetWindowThreadProcessId）认窗口。
  · 屏幕像素"谁在最上层谁说了算"。每个采样点都用 WindowFromPoint 反查
    归属进程，不是本进程就记 OCCLUDED —— 不用"看起来像"作数。
  · 不用 PIL（环境没有）：直接 GetPixel 读屏幕，省掉截图文件与解码。

【零模拟输入】只发结构化命令（config.set / win.preferences）+ 只读采样。
不发鼠标键盘；关弹层用 WM_CLOSE（允许的非输入消息）。

用法：
  python tools/backdrop_verify/verify_layers.py            # 默认矩阵
  python tools/backdrop_verify/verify_layers.py --keep     # 保留实例（调试用）
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import glob
import json
import os
import struct
import subprocess
import sys
import time

u = ctypes.windll.user32
g = ctypes.windll.gdi32

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
EXE = os.path.join(ROOT, "ExBarBrowser.mat.exe")
PROFILE = os.path.join(ROOT, "profiles", "multi")

WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
SWP_NOSIZE = 0x0001
SWP_NOMOVE = 0x0002
SWP_NOACTIVATE = 0x0010
WM_CLOSE = 0x0010

u.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u.EnumWindows.argtypes = [ctypes.c_void_p, wt.LPARAM]
u.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u.ClientToScreen.argtypes = [wt.HWND, ctypes.POINTER(wt.POINT)]
u.WindowFromPoint.argtypes = [wt.POINT]
u.WindowFromPoint.restype = wt.HWND
# 【必须声明 argtypes】不声明时 ctypes 按 32 位 int 传参，HWND_TOPMOST(-1)
# 会被截断 ⇒ 置顶静默失败 ⇒ 抓到的是别人挡在前面的窗口。
u.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int,
                            ctypes.c_int, ctypes.c_int, wt.UINT]
u.SetWindowPos.restype = wt.BOOL
u.IsWindowVisible.argtypes = [wt.HWND]
u.IsWindowVisible.restype = wt.BOOL
g.GetPixel.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
g.GetPixel.restype = wt.DWORD


_DC = None


def screen_dc():
    """屏幕 DC 取一次就用（每点 GetDC 会漏 DC）。"""
    global _DC
    if _DC is None:
        _DC = u.GetDC(0)
    return _DC


def log(msg):
    print(msg, flush=True)


def pid_of(hwnd):
    p = wt.DWORD()
    u.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
    return p.value


def class_of(hwnd):
    buf = ctypes.create_unicode_buffer(256)
    u.GetClassNameW(hwnd, buf, 256)
    return buf.value


def windows_of(pid):
    """本进程的所有顶层窗口（含 WS_POPUP 弹层）。"""
    out = []

    def cb(hwnd, _):
        if pid_of(hwnd) == pid:
            out.append(hwnd)
        return True

    u.EnumWindows(WNDENUMPROC(cb), 0)
    return out


def find_window(pid, cls):
    for h in windows_of(pid):
        if class_of(h) == cls:
            return h
    return None


def topmost(hwnd):
    """置顶但不抢前台（R21：只允许置顶，不许抢前台/模拟输入）。

    返回是否成功 —— 失败时抓屏会抓到别人挡在前面的窗口，读数直接作废。
    """
    for _ in range(3):
        ok = u.SetWindowPos(hwnd, wt.HWND(-1), 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)
        if ok:
            return True
        time.sleep(0.15)
    return False


def client_box(hwnd):
    """客户区在屏幕上的矩形 (x, y, w, h)。"""
    rc = wt.RECT()
    u.GetClientRect(hwnd, ctypes.byref(rc))
    org = wt.POINT(0, 0)
    u.ClientToScreen(hwnd, ctypes.byref(org))
    return org.x, org.y, rc.right, rc.bottom


def window_box(hwnd):
    """整个窗口在屏幕上的矩形 (x, y, w, h)（含标题栏与边框）。"""
    rc = wt.RECT()
    u.GetWindowRect(hwnd, ctypes.byref(rc))
    return rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top


def child_window(root, cls):
    """按类名找子窗口（栏位都是独立的子窗口，按类名定位比按坐标猜准）。"""
    found = []

    def cb(h, _):
        if class_of(h) == cls:
            found.append(h)
        return False

    u.EnumChildWindows(root, WNDENUMPROC(cb), 0)
    return found[0] if found else None


def descendants(root):
    """枚举所有子孙窗口（class + 是否可见）。"""
    out = []

    def cb(h, _):
        out.append((class_of(h), bool(u.IsWindowVisible(h))))
        return True

    u.EnumChildWindows(root, WNDENUMPROC(cb), 0)
    return out


def strip_points(root, cls, pid, fracs=(0.25, 0.5, 0.8)):
    """在指定子窗口（栏位）客户区上取若干点；找不到该子窗口返回空。"""
    h = child_window(root, cls)
    if not h:
        return [], None
    x, y, w, hh = client_box(h)
    pts = [(x + int(w * f), y + int(hh * 0.5)) for f in fracs]
    return sample(h, pid, pts), cls


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [('biSize', wt.DWORD), ('biWidth', wt.LONG), ('biHeight', wt.LONG),
                ('biPlanes', wt.WORD), ('biBitCount', wt.WORD), ('biCompression', wt.DWORD),
                ('biSizeImage', wt.DWORD), ('biXPelsPerMeter', wt.LONG),
                ('biYPelsPerMeter', wt.LONG), ('biClrUsed', wt.DWORD),
                ('biClrImportant', wt.DWORD)]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [('bmiHeader', BITMAPINFOHEADER), ('bmiColors', wt.DWORD * 3)]


def capture_ok(hwnd):
    """抓屏前自检：窗口的四个角 + 中心是否都命中本窗口（没被别人挡住）。

    挡住的抓屏 = 抓到别人的窗口 = 读数作废。宁可报"被遮挡"也别给假结论。
    """
    x, y, w, h = window_box(hwnd)
    pts = [(x + 4, y + 4), (x + w - 4, y + 4), (x + 4, y + h - 4),
           (x + w - 4, y + h - 4), (x + w // 2, y + h // 2)]
    for (px, py) in pts:
        hit = u.WindowFromPoint(wt.POINT(int(px), int(py)))
        if not hit or root_of(hit) != hwnd:
            return False
    return True


def grab_bmp(path, x, y, w, h):
    """把屏幕矩形抓成 32bpp BGRA 的 BMP（top-down）。

    【为什么自己抓而不是用现成脚本】环境没有 PIL；且抓屏必须**比 pid**
    （屏幕像素谁在最上层谁说了算），目视图与像素读数互为佐证。
    """
    screen = screen_dc()
    mem = g.CreateCompatibleDC(screen)
    bmp = g.CreateCompatibleBitmap(screen, w, h)
    old = g.SelectObject(mem, bmp)
    g.BitBlt(mem, 0, 0, w, h, screen, x, y, 0x00CC0020)  # SRCCOPY
    bi = BITMAPINFO()
    bi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bi.bmiHeader.biWidth = w
    bi.bmiHeader.biHeight = -h          # 负 = 自上而下
    bi.bmiHeader.biPlanes = 1
    bi.bmiHeader.biBitCount = 32
    bi.bmiHeader.biCompression = 0     # BI_RGB
    buf = ctypes.create_string_buffer(w * h * 4)
    g.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
    g.SelectObject(mem, old)
    g.DeleteObject(bmp)
    g.DeleteDC(mem)
    row = w * 4
    data = buf.raw
    off = 54
    with open(path, 'wb') as f:
        f.write(b'BM')
        f.write(struct.pack('<IHHI', off + row * h, 0, 0, off))
        f.write(struct.pack('<IiiHHIIiiII', 40, w, -h, 1, 32, 0, row * h, 0, 0, 0, 0))
        f.write(data)
    return path


def close_layer(hwnd):
    """关掉一个弹层并等它**真的消失**。

    【为什么要等消失】弹层（设置/快捷键）多半是单例：第二次 win.preferences
    不会新建，只会激活旧的 ⇒ 拿到的是上一轮档位的窗口（主题没跟着切），
    读数会串档甚至读到半成品窗口（纯白）。所以必须确认销毁后再开下一个。
    """
    if not hwnd:
        return True
    u.PostMessageW(hwnd, WM_CLOSE, 0, 0)
    for _ in range(20):
        if not u.IsWindow(hwnd):
            return True
        time.sleep(0.1)
    # 关不掉就直接销毁（取证脚本，允许强制收尾）。
    u.DestroyWindow(hwnd)
    time.sleep(0.3)
    return not u.IsWindow(hwnd)


def root_of(hwnd):
    """取顶层根窗口。采样点命中的是**子窗口**（栏位/列表），
    只有根窗口相同才算是"这个窗口上的像素"。"""
    GA_ROOT = 2
    r = u.GetAncestor(hwnd, GA_ROOT)
    return r if r else hwnd


def sample(hwnd, pid, pts, expect_class=None):
    """读屏幕像素 + 逐点校验归属（不是本窗口 ⇒ OCCLUDED，不报读数）。

    归属判据 = 命中点的根窗口就是被测窗口（同一 pid 还不够：
    上一轮弹层没销毁干净时，它盖在主窗口上，命中窗口仍是本进程，
    但读到的是**弹层**的像素 ⇒ 结论会串）。
    """
    rows = []
    for (x, y) in pts:
        hit = u.WindowFromPoint(wt.POINT(int(x), int(y)))
        own = bool(hit) and pid_of(hit) == pid and root_of(hit) == hwnd
        if not own:
            rows.append({'x': x, 'y': y, 'rgb': None, 'state': 'OCCLUDED',
                         'top': class_of(hit) if hit else ''})
            continue
        c = g.GetPixel(screen_dc(), int(x), int(y))
        rows.append({'x': x, 'y': y,
                     'rgb': '#%02X%02X%02X' % (c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF),
                     'state': 'OK', 'top': class_of(hit)})
    return rows


def ctl(name, args=None, timeout=90, approve=False):
    cmd = [sys.executable, os.path.join(ROOT, 'tools', 'ebbctl.py'), '--profile', PROFILE,
           'call', name]
    if approve:
        cmd.append('--approve')
    if args is not None:
        cmd.append(json.dumps(args, ensure_ascii=False))
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout,
                       cwd=ROOT, encoding='utf-8', errors='replace')
    return (r.stdout or '').strip(), (r.stderr or '').strip()


def wait_for(fn, timeout=25.0, step=0.25):
    t0 = time.time()
    while time.time() - t0 < timeout:
        v = fn()
        if v:
            return v
        time.sleep(step)
    return None


def state_mtimes():
    """用户 profile 的 data/state mtime（用于验证隔离：不该被动过）。"""
    out = {}
    base = os.path.join(ROOT, 'data', 'state')
    if not os.path.isdir(base):
        return out
    for f in os.listdir(base):
        p = os.path.join(base, f)
        try:
            out[f] = os.path.getmtime(p)
        except OSError:
            pass
    return out


def main():
    global PROFILE
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', default=EXE)
    ap.add_argument('--profile-dir', default=PROFILE,
                    help='隔离 profile 根。默认 profiles/multi —— 但**并发会话也用它**，'
                         '两边同时跑会互相抢 AI 管道（读数串档）。要并行取证就换一个。')
    ap.add_argument('--keep', action='store_true')
    ap.add_argument('--only', default='', help='逗号分隔的 themeMode:backdropMode 组合')
    args = ap.parse_args()

    PROFILE = args.profile_dir

    if not os.path.exists(args.exe):
        log('找不到 exe：%s' % args.exe)
        return 2

    before = state_mtimes()

    env = dict(os.environ, EXBARBROWSER_MULTI='1')
    log('[启动] %s（EXBARBROWSER_MULTI=1，profile=%s）' % (args.exe, PROFILE))
    proc = subprocess.Popen([args.exe], env=env, cwd=ROOT)

    try:
        pid = proc.pid
        main_hwnd = wait_for(lambda: find_window(pid, 'ExBarBrowser_Main'))
        if not main_hwnd:
            log('[失败] 主窗口没出现')
            return 3
        log('[就绪] pid=%d hwnd=%s' % (pid, hex(main_hwnd)))
        time.sleep(1.2)

        combos = []
        if args.only:
            combos = [c for c in args.only.split(',') if c]
        else:
            combos = ['dark:acrylic', 'light:acrylic', 'light:mica', 'dark:off']

        report = []
        for combo in combos:
            theme, bd = combo.split(':')
            out, err = ctl('config.set', {'key': 'themeMode', 'value': theme})
            out2, err2 = ctl('config.set', {'key': 'backdropMode', 'value': bd})
            # 回读：确认档位真的落到位（config.set 成功 ≠ 值被应用）。
            g1, _ = ctl('config.get', {'key': 'themeMode'})
            g2, _ = ctl('config.get', {'key': 'backdropMode'})
            log('[档位] %s <- theme=%s backdrop=%s | 回读 theme=%s backdrop=%s' %
                (combo, theme, bd, g1.replace('\n', ' ')[:70], g2.replace('\n', ' ')[:70]))
            time.sleep(1.6)
            # 【切主题会重建控件树】ApplyTheme 里 RebuildBrowserForTheme 连容器一起重建，
            # 旧句柄已失效 —— 必须重新按 pid 取一次主窗口，否则后面全采到死句柄。
            main_hwnd = wait_for(lambda: find_window(pid, 'ExBarBrowser_Main'), timeout=8)
            if not main_hwnd:
                log('[警告] 切档位后主窗口没找到，跳过本轮')
                continue
            # 上一轮弹层若没销毁干净，会盖住主窗口采样点 → 归属 class 校验能挡住，
            # 但更稳的是先确认没有残留弹层（弹层是单例，残留会让下一轮拿到旧窗口）。
            for cls in ('ExBarBrowser_Settings', 'ExBarBrowser_Hotkeys'):
                leftover = find_window(pid, cls)
                if leftover:
                    log('[清理] 残留弹层 %s hwnd=%s' % (cls, hex(leftover)))
                    close_layer(leftover)

            topmost(main_hwnd)
            time.sleep(0.4)
            # 按**栏位子窗口**取样（标签栏/地址栏/书签栏/状态栏）——
            # 按客户区顶部坐标猜会落到文件列表（纯白）上，读数会误判成"没材质"。
            bars = []
            for cls in ('ExBarBrowser_TabStrip', 'ExBarBrowser_NavBar',
                        'ExBarBrowser_BookmarkBar', 'ExBarBrowser_StatusBar'):
                rows, _ = strip_points(main_hwnd, cls, pid)
                if rows:
                    bars.append((cls, rows))
            main_rows = [r for _, rows in bars for r in rows]
            if not main_rows:
                log('[诊断] 主窗口子孙窗口：%s' % ', '.join(
                    '%s%s' % (c, '' if v else '(隐藏)') for c, v in descendants(main_hwnd)))
            # 主窗口整窗抓图（含栏位与文件列表）
            wx, wy, ww, wh = window_box(main_hwnd)
            grab_bmp(os.path.join(HERE, 'shot_%s_main.bmp' % combo.replace(':', '_')),
                     wx, wy, ww, wh)

            # 打开设置对话框（结构化命令，非模态）
            out3, err3 = ctl('win.preferences')
            dlg = wait_for(lambda: find_window(pid, 'ExBarBrowser_Settings'), timeout=8)
            dlg_rows = []
            if dlg:
                topmost(dlg)
                time.sleep(0.8)
                dx, dy_, dw, dh = client_box(dlg)
                dlg_pts = [(dx + int(dw * f), dy_ + int(dh * g))
                           for f in (0.12, 0.4, 0.7, 0.9) for g in (0.08, 0.3, 0.6, 0.85)]
                dlg_rows = sample(dlg, pid, dlg_pts)
                # 抓图（目视佐证）：整窗（含标题栏）
                wx, wy, ww, wh = window_box(dlg)
                if capture_ok(dlg):
                    bmp = os.path.join(HERE, 'shot_%s_settings.bmp' % combo.replace(':', '_'))
                    grab_bmp(bmp, wx, wy, ww, wh)
                else:
                    log('[截图跳过] 设置框被别的窗口挡住（%s）' % combo)
                log('[设置框] hwnd=%s 客户区=%dx%d' % (hex(dlg), dw, dh))
                close_layer(dlg)
            else:
                log('[警告] 设置对话框没出现：%s %s' % (out3[:80], err3[:80]))

            # 快捷键管理器（同类弹层）
            out4, err4 = ctl('win.hotkeys', approve=True)
            hk = wait_for(lambda: find_window(pid, 'ExBarBrowser_Hotkeys'), timeout=8)
            hk_rows = []
            if hk:
                topmost(hk)
                time.sleep(0.6)
                hx, hy, hw, hh = client_box(hk)
                hk_pts = [(hx + int(hw * f), hy + int(hh * g))
                          for f in (0.12, 0.4, 0.7, 0.9) for g in (0.08, 0.3, 0.6, 0.85)]
                hk_rows = sample(hk, pid, hk_pts)
                wx2, wy2, ww2, wh2 = window_box(hk)
                if capture_ok(hk):
                    grab_bmp(os.path.join(HERE, 'shot_%s_hotkeys.bmp' % combo.replace(':', '_')),
                             wx2, wy2, ww2, wh2)
                log('[快捷键] hwnd=%s 客户区=%dx%d' % (hex(hk), hw, hh))
                close_layer(hk)
            else:
                log('[警告] 快捷键管理器没出现：%s %s' % (out4[:80], err4[:80]))

            report.append({'combo': combo, 'bars': {c: rows for c, rows in bars},
                           'main': main_rows, 'dialog': dlg_rows,
                           'hotkeys': hk_rows})
            log('  主窗口: %s' % ' '.join(
                ('%s[%s]' % (r['rgb'] or r['state'], r['top'])
                 for r in main_rows)))
            if dlg_rows:
                log('  设置框: %s' % ' '.join(
                    ('%s%s' % (r['rgb'] or r['state'], '' if r['state'] == 'OK' else '@%d,%d' % (r['x'], r['y'])))
                    for r in dlg_rows))
            if hk_rows:
                log('  快捷键: %s' % ' '.join(
                    ('%s%s' % (r['rgb'] or r['state'], '' if r['state'] == 'OK' else '@%d,%d' % (r['x'], r['y'])))
                    for r in hk_rows))

        log('')
        log('=== 汇总（OK 读数）===')
        for rec in report:
            log('%-16s' % rec['combo'])
            for cls, rows in rec['bars'].items():
                log('    %-26s %s' % (cls, ' '.join(
                    (r['rgb'] or r['state']) for r in rows)))
            dlg_ok = [r['rgb'] for r in rec['dialog'] if r['state'] == 'OK']
            hk_ok = [r['rgb'] for r in rec['hotkeys'] if r['state'] == 'OK']
            log('    %-26s %s' % ('设置对话框', ' '.join(dlg_ok)))
            log('    %-26s %s' % ('快捷键管理器', ' '.join(hk_ok)))

        after = state_mtimes()
        touched = [k for k in before if k in after and after[k] != before[k]]
        log('')
        log('[隔离校验] 用户 profile data/state 被改动的文件：%s' % (touched or '无'))
        out_path = os.path.join(HERE, 'verify_layers_result.json')
        with open(out_path, 'w', encoding='utf-8') as f:
            json.dump(report, f, ensure_ascii=False, indent=1)
        log('[结果] %s' % out_path)
        # 抓的 BMP 转 PNG（目视佐证用）
        for bmp in sorted(glob.glob(os.path.join(HERE, 'shot_*.bmp'))):
            png = bmp[:-4] + '.png'
            subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'bmp2png.py'), bmp],
                           capture_output=True, text=True, encoding='utf-8', errors='replace')
            if os.path.exists(png):
                os.remove(bmp)
                log('[截图] %s' % png)
        return 0
    finally:
        if not args.keep:
            subprocess.run(['taskkill', '/PID', str(proc.pid), '/F'],
                           capture_output=True, text=True,
                           encoding='utf-8', errors='replace')
            time.sleep(0.5)


if __name__ == '__main__':
    sys.exit(main())
