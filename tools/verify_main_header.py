# -*- coding: utf-8 -*-
# 用主程序 exe + 隔离 profile 启动并抓图，验证"打开即可测"。
# 不发合成输入、不抢焦点；启动+截图+退出在同一脚本内。
import os
import subprocess
import sys
import time

sys.path.insert(0, r'E:\ebbverify_hdr')
import verify_header as v

EXE = r'E:\ExBarBrowser\ExBarBrowser.exe'
PROFILE = r'E:\ExBarBrowser\data\test-profile-header'
OUT = r'E:\ExBarBrowser\header_main_view.png'


def main():
    os.makedirs(os.path.join(PROFILE, 'data'), exist_ok=True)
    with open(os.path.join(PROFILE, 'data', 'settings.json'), 'w', encoding='utf-8') as f:
        f.write('{"customFileList": true, "viewMode": 5}')
    env = os.environ.copy()
    env['EXBARBROWSER_PROFILE'] = PROFILE
    env['EXBARBROWSER_MULTI'] = '1'
    p = subprocess.Popen([EXE, r'E:\ExBarBrowser'], env=env)
    print('pid', p.pid)
    hwnd = 0
    for _ in range(80):
        hwnd = v.find_by_pid(p.pid)
        if hwnd:
            break
        time.sleep(0.2)
    if not hwnd:
        print('window not found')
        p.terminate()
        return 1
    time.sleep(1.5)
    v.capture(hwnd, OUT)
    p.terminate()
    p.wait(timeout=10)
    return 0


if __name__ == '__main__':
    sys.exit(main())
