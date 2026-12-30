@echo off
rem Builds build\hvnotice.exe (Windows x64 user mode, static CRT) from
rem lab\guest\hvnotice.c and hvnotice.asm, and its negatives:
rem   build\hvnotice-one-byte.exe  one byte of its code is not that of its file
rem   build\hvnotice-old-code.exe  a change of its code is not read and not run
rem   build\hvnotice-three.exe     sets three breakpoints where it says four
rem   build\hvnotice-address.exe   has an address of its own in a debug register
rem                                that it does not use
rem   build\hvnotice-slow.exe      each timed read of one page is slow
rem The reader of their lines is lab\hvnotice_rows.py.
rem Toolchain lookup and flags match lab\guest\build_hvcalls.cmd.
setlocal
pushd "%~dp0..\.." || exit /b 1
if not exist build mkdir build || exit /b 1
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%v in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%v\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo x64 MSVC build tools not found. & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
ml64 /nologo /c /Fobuild\hvnotice_asm.obj lab\guest\hvnotice.asm || exit /b 1
call :one hvnotice || exit /b 1
call :one hvnotice-one-byte /DHVNOTICE_ONE_BYTE || exit /b 1
call :one hvnotice-old-code /DHVNOTICE_OLD_CODE || exit /b 1
call :one hvnotice-three /DHVNOTICE_THREE || exit /b 1
call :one hvnotice-address /DHVNOTICE_ADDRESS || exit /b 1
call :one hvnotice-slow /DHVNOTICE_SLOW || exit /b 1
popd
exit /b 0

:one
cl /nologo /c /TC /std:c11 /O1 /MT /W4 /WX /D_CRT_SECURE_NO_WARNINGS %2 /Fobuild\%1.obj lab\guest\hvnotice.c || exit /b 1
link /nologo /incremental:no /Brepro /machine:x64 /subsystem:console /out:build\%1.exe build\%1.obj build\hvnotice_asm.obj || exit /b 1
echo Built build\%1.exe
exit /b 0
