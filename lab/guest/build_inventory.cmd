@echo off
rem Builds build\inventory.exe (Windows x64 user mode, static CRT) from
rem lab\guest\inventory. Toolchain lookup and flags match
rem lab\guest\build_hvbench.cmd. The program writes the commit it was built
rem from (meta rev=, at least 12 hex digits; "-dirty" when lab\guest differs
rem from that commit; "unknown" outside a git checkout). link /Brepro records
rem no build time, so two builds of one commit are the same file.
setlocal
pushd "%~dp0..\.." || exit /b 1
if not exist build mkdir build || exit /b 1
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%v in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%v\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo x64 MSVC build tools not found. & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
set "REV=unknown"
for /f "usebackq delims=" %%r in (`git rev-parse --short^=12 HEAD 2^>nul`) do set "REV=%%r"
if not "%REV%"=="unknown" (
    git diff --quiet HEAD -- lab/guest 2>nul || set "REV=%REV%-dirty"
)
ml64 /nologo /c /Fobuild\inventory_asm.obj lab\guest\inventory\inventory.asm || exit /b 1
cl /nologo /c /TC /std:c11 /O1 /MT /W4 /WX /D_CRT_SECURE_NO_WARNINGS /DINVENTORY_REV=\"%REV%\" /Fobuild\ lab\guest\inventory\inventory.c lab\guest\inventory\inv_cpu.c lab\guest\inventory\inv_windows.c lab\guest\inventory\inv_time.c || exit /b 1
link /nologo /incremental:no /Brepro /machine:x64 /subsystem:console /out:build\inventory.exe build\inventory.obj build\inv_cpu.obj build\inv_windows.obj build\inv_time.obj build\inventory_asm.obj advapi32.lib bcrypt.lib ole32.lib oleaut32.lib wbemuuid.lib setupapi.lib cfgmgr32.lib powrprof.lib wevtapi.lib || exit /b 1
echo Built build\inventory.exe rev=%REV%
popd
exit /b 0
