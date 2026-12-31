@echo off
cd /d "%~dp0"
REM Build the MK10 xinput9_1_0.dll proxy (x64). Run from this folder.
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 ( echo vcvars64 failed & exit /b 1 )

set SRC=dinput8_proxy.cpp thirdparty\imgui\imgui.cpp thirdparty\imgui\imgui_demo.cpp thirdparty\imgui\imgui_draw.cpp thirdparty\imgui\imgui_tables.cpp thirdparty\imgui\imgui_widgets.cpp thirdparty\imgui\backends\imgui_impl_dx11.cpp thirdparty\imgui\backends\imgui_impl_win32.cpp thirdparty\minhook\src\buffer.c thirdparty\minhook\src\hde\hde32.c thirdparty\minhook\src\hde\hde64.c thirdparty\minhook\src\trampoline.c thirdparty\minhook\src\hook.c
set OUTDIR=out
if not exist %OUTDIR% mkdir %OUTDIR%

rc /nologo /fo "%OUTDIR%\plugin_version.res" plugin_version.rc
if errorlevel 1 ( echo VERSION RESOURCE FAILED & exit /b 1 )

echo === Building x64 xinput9_1_0.dll ===
cl /nologo /std:c++17 /EHsc /LD /O2 /MT /D_CRT_SECURE_NO_WARNINGS /DWIN32_LEAN_AND_MEAN ^
   /I thirdparty\imgui /I thirdparty\minhook\include ^
   /Fe%OUTDIR%\xinput9_1_0.dll %SRC% "%OUTDIR%\plugin_version.res" ^
   /link /DLL /EXPORT:XInputGetState /EXPORT:XInputGetCapabilities /EXPORT:XInputSetState user32.lib d3d11.lib dxgi.lib d3dcompiler.lib ole32.lib
if errorlevel 1 ( echo BUILD FAILED & exit /b 1 )
echo === OK: %OUTDIR%\xinput9_1_0.dll ===
