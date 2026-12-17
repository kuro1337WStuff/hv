@echo off
rem Builds build\hvbench.exe (Windows x64 user mode, static CRT) from
rem lab\guest\hvbench.asm and lab\guest\hvbench.c. Toolchain lookup and
rem flags match lab\guest\build_hvwire.cmd.
setlocal
pushd "%~dp0..\.." || exit /b 1
if not exist build mkdir build || exit /b 1
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%v in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%v\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo x64 MSVC build tools not found. & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
ml64 /nologo /c /Fobuild\hvbench_asm.obj lab\guest\hvbench.asm || exit /b 1
cl /nologo /c /TC /std:c11 /O1 /MT /W4 /WX /D_CRT_SECURE_NO_WARNINGS /Fobuild\hvbench.obj lab\guest\hvbench.c || exit /b 1
link /nologo /incremental:no /machine:x64 /subsystem:console /out:build\hvbench.exe build\hvbench.obj build\hvbench_asm.obj || exit /b 1
echo Built build\hvbench.exe
popd
exit /b 0
