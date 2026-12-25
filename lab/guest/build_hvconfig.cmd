@echo off
rem Builds build\hvconfig.sys (Windows x64 kernel driver) from lab\guest\hvconfig.c
rem and firmware\ip_pci_access.asm. Toolchain lookup matches lab\guest\build_hvwire.cmd.
rem No driver kit is needed: the import library of ntoskrnl.exe is made here from the
rem names that the driver uses. The file is not signed; Windows loads it only with a
rem signature, and with a test signature only after bcdedit /set testsigning on.
rem link /Brepro records no build time, so two builds of one commit are the same file.
setlocal
pushd "%~dp0..\.." || exit /b 1
if not exist build mkdir build || exit /b 1
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%v in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%v\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo x64 MSVC build tools not found. & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
(echo LIBRARY ntoskrnl.exe& echo EXPORTS) > build\hvconfig_kernel.def
for %%f in (KeIpiGenericCall MmMapIoSpaceEx MmUnmapIoSpace ZwQuerySystemInformation ZwCreateFile ZwWriteFile ZwClose) do echo %%f>> build\hvconfig_kernel.def
lib /nologo /machine:x64 /def:build\hvconfig_kernel.def /out:build\hvconfig_kernel.lib >nul || exit /b 1
ml64 /nologo /c /Fobuild\hvconfig_access.obj firmware\ip_pci_access.asm || exit /b 1
cl /nologo /c /TC /std:c11 /O1 /GS- /kernel /W4 /WX /Fobuild\hvconfig.obj lab\guest\hvconfig.c || exit /b 1
link /nologo /incremental:no /Brepro /machine:x64 /driver /subsystem:native /entry:DriverEntry /nodefaultlib /release /out:build\hvconfig.sys build\hvconfig.obj build\hvconfig_access.obj build\hvconfig_kernel.lib || exit /b 1
echo Built build\hvconfig.sys
popd
exit /b 0
