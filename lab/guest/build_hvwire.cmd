@echo off
rem Builds build\hvwire.exe (Windows x64 user mode, static CRT) from
rem lab\guest\hvwire.asm and lab\guest\hvwire.c. Toolchain lookup matches
rem firmware\build.cmd.
setlocal
pushd "%~dp0..\.." || exit /b 1
if not exist build mkdir build || exit /b 1
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%v in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%v\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo x64 MSVC build tools not found. & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
ml64 /nologo /c /Fobuild\hvwire_asm.obj lab\guest\hvwire.asm || exit /b 1
cl /nologo /c /TC /std:c11 /O1 /MT /W4 /WX /D_CRT_SECURE_NO_WARNINGS /Fobuild\hvwire.obj lab\guest\hvwire.c || exit /b 1
link /nologo /incremental:no /machine:x64 /subsystem:console /out:build\hvwire.exe build\hvwire.obj build\hvwire_asm.obj || exit /b 1
echo Built build\hvwire.exe
popd
exit /b 0
