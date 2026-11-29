# -*- coding: utf-8 -*-
"""一键启动列头测试实例（隔离 profile，不改用户配置）。
- 双击/运行：python tools/try_header.py
- 会自动打开 E:\ExBarBrowser 目录，自绘列表已开启
- 关掉这个窗口即可退出测试实例；你的日常 ExBarBrowser.exe 不受影响
"""
import os
import subprocess
import sys

ROOT = r'E:\ExBarBrowser'
EXE = os.path.join(ROOT, 'ExBarBrowser.header.exe')
PROFILE = os.path.join(ROOT, 'data', 'test-profile-header')
DATA = os.path.join(PROFILE, 'data')


def main():
    if not os.path.isfile(EXE):
        print('找不到', EXE)
        return 1
    os.makedirs(DATA, exist_ok=True)
    settings = os.path.join(DATA, 'settings.json')
    if not os.path.isfile(settings):
        with open(settings, 'w', encoding='utf-8') as f:
            f.write('{"customFileList": true, "viewMode": 5}')
    env = os.environ.copy()
    env['EXBARBROWSER_PROFILE'] = PROFILE
    env['EXBARBROWSER_MULTI'] = '1'
    print('启动测试实例（隔离 profile），打开目录:', ROOT)
    print('测试完关掉窗口即可；日常实例不受影响。')
    p = subprocess.Popen([EXE, ROOT], env=env)
    print('pid =', p.pid)
    p.wait()
    return 0


if __name__ == '__main__':
    sys.exit(main())
