@echo off
rem Builds build\hvsite.exe (Windows x64 user mode, static CRT) from
rem lab\guest\hvsite.c and firmware\ip_order_call.asm. Toolchain lookup and
rem flags match lab\guest\build_hvwire.cmd.
setlocal
pushd "%~dp0..\.." || exit /b 1
if not exist build mkdir build || exit /b 1
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%v in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%v\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo x64 MSVC build tools not found. & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
ml64 /nologo /c /Fobuild\hvsite_call.obj firmware\ip_order_call.asm || exit /b 1
cl /nologo /c /TC /std:c11 /O1 /MT /W4 /WX /D_CRT_SECURE_NO_WARNINGS /Fobuild\hvsite.obj lab\guest\hvsite.c || exit /b 1
link /nologo /incremental:no /machine:x64 /subsystem:console /out:build\hvsite.exe build\hvsite.obj build\hvsite_call.obj || exit /b 1
echo Built build\hvsite.exe
popd
exit /b 0
