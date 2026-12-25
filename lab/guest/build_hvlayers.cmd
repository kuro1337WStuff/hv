@echo off
rem Builds build\hvlayers.exe (Windows x64 user mode, static CRT) from
rem lab\guest\hvlayers.c. Toolchain lookup and flags match
rem lab\guest\build_hvcalls.cmd.
setlocal
pushd "%~dp0..\.." || exit /b 1
if not exist build mkdir build || exit /b 1
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%v in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%v\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo x64 MSVC build tools not found. & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
cl /nologo /c /TC /std:c11 /O1 /MT /W4 /WX /D_CRT_SECURE_NO_WARNINGS /Fobuild\hvlayers.obj lab\guest\hvlayers.c || exit /b 1
link /nologo /incremental:no /machine:x64 /subsystem:console /out:build\hvlayers.exe build\hvlayers.obj || exit /b 1
echo Built build\hvlayers.exe
popd
exit /b 0
