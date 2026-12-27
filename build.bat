@echo off
rem Run in "x64 Native Tools Command Prompt for VS" from the project folder
setlocal
cd /d "%~dp0"
if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" (echo Open "x64 Native Tools Command Prompt for VS" and run build.bat there & exit /b 1)
cl /nologo /c /O2 /MD clouder_ext.c clouder_ui.c clouder_gfx.c clouder_gc.c clouder_http.c clouder_crypto.c clouder_files.c || exit /b 1
ml64 /nologo /c clouder.asm || exit /b 1
cl /nologo /c /O2 /MD clouder_gpu.cpp || exit /b 1
link /nologo /subsystem:console /stack:16777216 clouder.obj clouder_ext.obj clouder_ui.obj clouder_gfx.obj clouder_gc.obj clouder_http.obj clouder_crypto.obj clouder_files.obj clouder_gpu.obj kernel32.lib msvcrt.lib /out:clouder.exe || exit /b 1
echo OK: clouder.exe
