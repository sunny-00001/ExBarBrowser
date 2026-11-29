#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""编译 probe_backdrop2.exe（用 Windhawk clang，与工程同一套 include/链接配置）。"""
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(r"E:\ExBarBrowser")
CLANG = Path(r"C:\Program Files\Windhawk\Compiler\bin\clang++.exe")
LLD = Path(r"C:\Program Files\Windhawk\Compiler\bin\ld.lld.exe")
SRC = ROOT / "tools" / "backdrop_verify" / "probe_backdrop2.cpp"
EXE = ROOT / "tools" / "backdrop_verify" / "probe_backdrop2.exe"

FLAGS = [
    "-std=c++20", "-O1", "-target", "x86_64-w64-mingw32",
    "-DUNICODE", "-D_UNICODE", "-DWINVER=0x0A00", "-D_WIN32_WINNT=0x0A00",
    "-D_WIN32_IE=0x0A00", "-DNTDDI_VERSION=0x0A000008",
    "-static-libstdc++", "-static-libgcc",
    "-municode",
    "-lole32", "-loleaut32", "-luuid", "-luser32", "-lgdi32",
    "-ldwmapi", "-lwindowsapp",
]

cmd = [str(CLANG), *FLAGS, str(SRC), "-o", str(EXE),
       "-fuse-ld=lld", "-Wl,--out-implib,probe_backdrop2.lib"]
print(" ".join(cmd))
r = subprocess.run(cmd, capture_output=True, text=True)
print(r.stdout)
print(r.stderr)
sys.exit(r.returncode)
