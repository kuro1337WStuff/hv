@echo off
rem Builds build\userprobe.exe (Windows x64 user mode, static CRT) from
rem lab\guest\userprobe.asm and lab\guest\userprobe.c. Toolchain lookup and
rem flags match lab\guest\build_hvbench.cmd. The program prints the commit it
rem was built from (REV=, at least 12 hex digits; "-dirty" when lab\guest
rem differs from that commit; "unknown" outside a git checkout). link /Brepro
rem records no build time, so two builds of one commit are the same file.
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
ml64 /nologo /c /Fobuild\userprobe_asm.obj lab\guest\userprobe.asm || exit /b 1
cl /nologo /c /TC /std:c11 /O1 /MT /W4 /WX /D_CRT_SECURE_NO_WARNINGS /DUSERPROBE_REV=\"%REV%\" /Fobuild\userprobe.obj lab\guest\userprobe.c || exit /b 1
link /nologo /incremental:no /Brepro /machine:x64 /subsystem:console /out:build\userprobe.exe build\userprobe.obj build\userprobe_asm.obj advapi32.lib || exit /b 1
echo Built build\userprobe.exe rev=%REV%
popd
exit /b 0
