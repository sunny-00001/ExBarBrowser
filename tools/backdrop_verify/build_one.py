# 通用探针编译脚本：python build_one.py <源文件.cpp> [输出.exe]
# 口径与 build_gdi.py 一致（动态链接在本机 bash 会 127 静默失败，必须静态 libstdc++）。
from pathlib import Path
import subprocess
import sys

CLANG = Path(r"C:/Program Files/Windhawk/Compiler/bin/clang++.exe")
HERE = Path(__file__).resolve().parent

if len(sys.argv) < 2:
    print("usage: build_one.py <src.cpp> [out.exe]")
    raise SystemExit(2)

SRC = HERE / sys.argv[1]
EXE = HERE / (sys.argv[2] if len(sys.argv) > 2 else (SRC.stem + ".exe"))

FLAGS = ["-std=c++20", "-O1", "-target", "x86_64-w64-mingw32",
         "-DUNICODE", "-D_UNICODE", "-DWINVER=0x0A00", "-D_WIN32_WINNT=0x0A00",
         "-D_WIN32_IE=0x0A00", "-DNTDDI_VERSION=0x0A000008",
         "-static-libstdc++", "-static-libgcc", "-municode",
         "-lole32", "-loleaut32", "-luuid", "-luser32", "-lgdi32", "-ldwmapi",
         "-lwindowsapp"]
cmd = [str(CLANG), *FLAGS, str(SRC), "-o", str(EXE), "-fuse-ld=lld"]
print("src=", SRC.name, "->", EXE.name)
p = subprocess.run(cmd, capture_output=True, text=True)
print(p.stdout[-2000:])
print(p.stderr[-6000:])
print("rc=", p.returncode)
