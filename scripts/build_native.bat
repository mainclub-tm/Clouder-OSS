@echo off
setlocal EnableDelayedExpansion

cd /d "%~dp0\.."

set "INC=-Isrc\compiler -Isrc\runtime -Isrc\platform\win32"
set "CFLAGS=-O2 -std=gnu11 -fno-strict-aliasing -w %INC%"
set "CXXFLAGS=-O2 -std=c++17 -w %INC%"
set "LIBS=-lstdc++ -lws2_32 -lbcrypt -luser32 -lgdi32 -lcomctl32 -lcomdlg32 -lshell32 -lwinmm -lwinhttp -lgdiplus -ldwmapi -ld2d1 -ldwrite -ld3d11 -ldxgi -luuid -lole32 -loleaut32"

if not exist build mkdir build
del /q build\*.o build\libclouder.a 2>nul

set "RT_MODS=clouder_ext clouder_gc clouder_http clouder_crypto clouder_files"
for %%m in (%RT_MODS%) do (
    if exist "src\runtime\%%m.c" (
        gcc %CFLAGS% -c "src\runtime\%%m.c" -o "build\%%m.o" || exit /b 1
    )
)

> build\cld_compat.c (
    echo #include "clouder_ext.h"
    echo int cld_argc = 0;
    echo char **cld_argv = 0;
    echo const CldEntry std_functions[] = { { 0, 0, 0, 0 } };
)
gcc %CFLAGS% -c build\cld_compat.c -o build\cld_compat.o || exit /b 1

gcc %CFLAGS% -c "src\platform\win32\clouder_ui.c" -o "build\clouder_ui.o" || exit /b 1
gcc %CFLAGS% -c "src\platform\win32\clouder_gfx.c" -o "build\clouder_gfx.o" || exit /b 1
g++ %CXXFLAGS% -c "src\platform\win32\clouder_gpu.cpp" -o "build\clouder_gpu.o" || exit /b 1

for %%f in (build\*.o) do (
    ar rcs build\libclouder.a "%%f" || exit /b 1
)

gcc %CFLAGS% "src\compiler\clouderc.c" build\libclouder.a -o "build\clouderc.exe" %LIBS% || exit /b 1

copy /y "build\clouderc.exe" "clouderc.exe" >nul 2>&1

del /q build\*.o build\libclouder.a build\cld_compat.c 2>nul
echo OK: build\clouderc.exe
endlocal
