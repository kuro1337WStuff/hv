@echo off
rem Builds build\hvonecall.exe (Windows x64 user mode, static CRT) from
rem lab\guest\hvonecall.c and hvonecall.asm. The reader of its lines is
rem lab\trap_parts.py. Toolchain lookup and flags match
rem lab\guest\build_hvcalls.cmd; /Brepro makes two builds the same.
setlocal
pushd "%~dp0..\.." || exit /b 1
if not exist build mkdir build || exit /b 1
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%v in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%v\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo x64 MSVC build tools not found. & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
ml64 /nologo /c /Fobuild\hvonecall_asm.obj lab\guest\hvonecall.asm || exit /b 1
cl /nologo /c /TC /std:c11 /O1 /MT /W4 /WX /D_CRT_SECURE_NO_WARNINGS /Fobuild\hvonecall.obj lab\guest\hvonecall.c || exit /b 1
link /nologo /incremental:no /Brepro /machine:x64 /subsystem:console /out:build\hvonecall.exe build\hvonecall.obj build\hvonecall_asm.obj || exit /b 1
echo Built build\hvonecall.exe
popd
exit /b 0
