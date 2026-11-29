from pathlib import Path
import subprocess
CLANG = Path(r"C:/Program Files/Windhawk/Compiler/bin/clang++.exe")
HERE = Path(__file__).resolve().parent
SRC = HERE / "probe_dc_layer.cpp"
EXE = HERE / "probe_dc_layer.exe"
FLAGS = ["-std=c++20","-O1","-target","x86_64-w64-mingw32",
         "-DUNICODE","-D_UNICODE","-DWINVER=0x0A00","-D_WIN32_WINNT=0x0A00",
         "-D_WIN32_IE=0x0A00","-DNTDDI_VERSION=0x0A000008",
         "-static-libstdc++","-static-libgcc","-municode",
         "-lole32","-loleaut32","-luuid","-luser32","-lgdi32","-ldwmapi","-lwindowsapp"]
cmd = [str(CLANG),*FLAGS,str(SRC),"-o",str(EXE),"-fuse-ld=lld"]
p = subprocess.run(cmd, capture_output=True, text=True)
print(p.stdout[-3000:]); print(p.stderr[-4000:])
print("rc=",p.returncode)
