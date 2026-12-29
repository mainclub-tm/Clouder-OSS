@echo off
rem Builds clouderc.exe (native compiler). Needs 64-bit MinGW-w64 gcc in PATH.
setlocal
cd /d "%~dp0"
where gcc >nul 2>nul || (echo gcc not found. Install MinGW-w64, open a new window and run this again. & exit /b 1)
set FLAGS=-O2 -std=gnu11 -fno-strict-aliasing -w -D__USE_MINGW_ANSI_STDIO=1
for %%m in (clouder_ext clouder_ui clouder_gfx clouder_gc clouder_http clouder_crypto clouder_files clouder_std) do (
    gcc %FLAGS% -c %%m.c -o %%m.o || exit /b 1
)
g++ -O2 -w -c clouder_gpu.cpp -o clouder_gpu.o || exit /b 1
if exist libclouder.a del libclouder.a
ar rcs libclouder.a clouder_ext.o clouder_ui.o clouder_gfx.o clouder_gc.o clouder_http.o clouder_crypto.o clouder_files.o clouder_std.o clouder_gpu.o || exit /b 1
windres manifest.rc -o manifest.o || exit /b 1
gcc %FLAGS% clouderc.c manifest.o libclouder.a -o clouderc.exe -static -Wl,--stack,67108864 -lstdc++ -lbcrypt -lws2_32 -lgdiplus -ldwmapi -lwinhttp -luser32 -lgdi32 -lcomctl32 -lcomdlg32 -lshell32 -lwinmm -ld2d1 -ldwrite -ldxguid -lole32 -luuid -lpthread || exit /b 1
del clouder_*.o
del libclouder.a manifest.o
echo OK: clouderc.exe
