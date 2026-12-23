@echo off
rem Builds build\hvbench.exe (Windows x64 user mode, static CRT) from
rem lab\guest\hvbench.asm, hvbench_state.asm and hvbench.c. Toolchain lookup and
rem flags match lab\guest\build_hvwire.cmd. The program prints the commit it
rem was built from (rev=, at least 12 hex digits; "-dirty" when lab\guest or the wire
rem header differs from that commit; "unknown" outside a git checkout), so
rem the result tools can refuse to pool runs of different builds.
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
    git diff --quiet HEAD -- lab/guest firmware/stock_exit_profile_wire.h 2>nul || set "REV=%REV%-dirty"
)
ml64 /nologo /c /Fobuild\hvbench_asm.obj lab\guest\hvbench.asm || exit /b 1
ml64 /nologo /c /Fobuild\hvbench_state.obj lab\guest\hvbench_state.asm || exit /b 1
cl /nologo /c /TC /std:c11 /O1 /MT /W4 /WX /D_CRT_SECURE_NO_WARNINGS /DHVBENCH_REV=\"%REV%\" /Fobuild\hvbench.obj lab\guest\hvbench.c || exit /b 1
link /nologo /incremental:no /machine:x64 /subsystem:console /out:build\hvbench.exe build\hvbench.obj build\hvbench_asm.obj build\hvbench_state.obj || exit /b 1
echo Built build\hvbench.exe rev=%REV%
popd
exit /b 0
