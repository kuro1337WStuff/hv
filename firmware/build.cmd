@echo off
setlocal
pushd "%~dp0.." || exit /b 1
set "SRC=boot_probe"
set "EFI=BOOTX64"
set "ISO=hv-probe"
set "CASE_FLAGS="
set "ASM_OBJ="
set "ASM_SRC="
set "CPUID_OBJ="
set "CROSS_PROFILE="
set "EXTRA_ASM="
set "EXTRA_C="
set "EXTRA_OBJS="
set "EXTRA_ASM_FLAGS="
set "LINUX_MEDIA="
set "W01_MEDIA="
set "STOCK_MODE="
set "STOCK_TAG="
set "STOCK_FLAGS="
set "STOCK_FIXTURE="
set "STOCK_EXTRA_ASM="
set "OPT=/O1"
set "EXTRA_OBJ_PREFIX=build\pkg_"
set "IP_FAULT="
set "IP_TAG="
set "HIDE_WORD="
set "HIDE_OPEN="
set "IP_LINK="
set "IP_LOOK="
set "IP_NET="
set "GUEST_FAULT="
set "IP_REFUSE="
set "DELIVERY="
set "IP_SCREEN="
set "BREAKPOINT="
set "ORDERS="
set "PACKETS="
set "VIEW="
set "TRACK="
set "TRAP="
set "CALLS="
set "COPY="
set "IOMMU="
set "IP_COST="
set "ASK_CPU="
set "BOOT_MANAGER="
set "BOOT_NAME=bootmgfw.efi"
set "LINK_START="
set "STARTER="
set "TWO_NAMES="
rem inplace: the in-place hypervisor and its fixture (:inplace_config below).
if /i "%~1"=="inplace" (call :inplace_config %* || exit /b 1)
rem l1-stock-uefi: preset, fixture and component switches (:stock_config below).
if /i "%~1"=="l1-stock-uefi" (call :stock_config %* || exit /b 1)
if /i "%~1"=="l1-w01" set "W01_MEDIA=1"
if /i "%~1"=="l1-stock-dram" set "W01_MEDIA=1"
if /i "%~1"=="l1-linux-admission" set "LINUX_MEDIA=1"
if /i "%~1"=="l1-linux-inputs" set "LINUX_MEDIA=1"
if /i "%~1"=="l1-entry-guard" set "LINUX_MEDIA=1"
if /i "%~1"=="l1-acpi-map" set "LINUX_MEDIA=1"
if /i "%~1"=="l1-range-audit" set "LINUX_MEDIA=1"
if /i "%~1"=="l2" (
  set "SRC=l2_smoke"
  set "EFI=L2SMOKE"
  set "ISO=hv-l2-smoke"
) else if /i "%~1"=="l1-handoff" (
  set "SRC=l1_handoff"
  set "EFI=L1HANDOFF"
  set "ISO=hv-l1-handoff"
  set "ASM_OBJ=build\l1_handoff_asm.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
) else if /i "%~1"=="l1-l2" (
  set "SRC=l1_handoff"
  set "EFI=L1L2"
  set "ISO=hv-l1-l2"
  set "CASE_FLAGS=/DHV_STANDALONE_L2"
  set "ASM_OBJ=build\l1_l2_asm.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
) else if /i "%~1"=="l1-nested-svm" (
  set "SRC=l1_handoff"
  set "EFI=L1NESTEDSVM"
  set "ISO=hv-l1-nested-svm"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_NESTED_FIXTURE"
  set "ASM_OBJ=build\l1_nested_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr w01_switch nested_guest"
  set "EXTRA_OBJ_PREFIX=build\nf_"
) else if defined STOCK_MODE (
  set "SRC=l1_handoff"
  set "EFI=L1STOCKUEFI-%STOCK_TAG%"
  set "ISO=hv-l1-stock-uefi-%STOCK_TAG%"
  set "ASM_OBJ=build\stock-uefi-%STOCK_TAG%\l1_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  rem w01_switch also provides the private host GDT prepare/load helpers.
  rem Exit accounting is C-only. Both profile settings use the same entry stub.
  set "EXTRA_ASM=vcpu_gpr stock_switch w01_switch%STOCK_EXTRA_ASM%"
  set "EXTRA_OBJ_PREFIX=build\stock-uefi-%STOCK_TAG%\"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_STOCK_DRAM /DHV_STOCK_UEFI %STOCK_FLAGS% /Ibuild\stock-uefi-%STOCK_TAG%"
) else if defined W01_MEDIA (
  set "SRC=l1_handoff"
  set "EFI=L1W01"
  set "ISO=hv-l1-w01"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_W01"
  set "ASM_OBJ=build\w01_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr w01_switch"
  if /i "%~1"=="l1-stock-dram" (
    set "EFI=L1STOCKRAM"
    set "ISO=hv-l1-stock-dram"
    set "ASM_OBJ=build\stock_dram_handoff.obj"
    set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_W01 /DHV_STOCK_DRAM"
  )
  if not exist build\w01_pin.h (echo Missing prepared W01 pin. & exit /b 1)
) else if /i "%~1"=="l1-cpuid" (
  set "SRC=l1_handoff"
  set "EFI=L1CPUID"
  set "ISO=hv-l1-cpuid"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_CPUID_RESUME"
  set "ASM_OBJ=build\l1_cpuid_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "CPUID_OBJ=build\l1_cpuid_guest.obj"
) else if /i "%~1"=="l1-npt-write" (
  set "SRC=l1_handoff"
  set "EFI=L1NPTWRITE"
  set "ISO=hv-l1-npt-write"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_NPT_WRITE"
  set "ASM_OBJ=build\l1_npt_write_asm.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
) else if /i "%~1"=="l1-npt-remap" (
  set "SRC=l1_handoff"
  set "EFI=L1NPTREMAP"
  set "ISO=hv-l1-npt-remap"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_NPT_REMAP"
  set "ASM_OBJ=build\l1_npt_remap_asm.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
) else if /i "%~1"=="l1-package" (
  set "SRC=l1_handoff"
  set "EFI=L1PACKAGE"
  set "ISO=hv-l1-package"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE"
  set "ASM_OBJ=build\l1_package_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_fpstate cpuid_resume exception_ud vcpu_gpr pkg_devices"
) else if /i "%~1"=="l1-cpu-contract" (
  set "SRC=l1_handoff"
  set "EFI=L1CPUCONTRACT"
  set "ISO=hv-l1-cpu-contract"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE /DHV_CPU_CONTRACT"
  set "ASM_OBJ=build\l1_cpu_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_fpstate cpu_contract"
  set "EXTRA_ASM_FLAGS=/DHV_CPU_CONTRACT"
) else if /i "%~1"=="l1-cpu-floor" (
  set "SRC=l1_handoff"
  set "EFI=L1CPUFLOOR"
  set "ISO=hv-l1-cpu-floor"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE /DHV_CPU_CONTRACT /DHV_FLOOR_CONTRACT"
  set "ASM_OBJ=build\l1_floor_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_fpstate floor_guest"
  set "EXTRA_ASM_FLAGS=/DHV_CPU_CONTRACT"
) else if /i "%~1"=="l1-page-pair" (
  set "SRC=l1_handoff"
  set "EFI=L1PAGEPAIR"
  set "ISO=hv-l1-page-pair"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE /DHV_PAGE_PAIR"
  set "ASM_OBJ=build\l1_page_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr page_pair"
  set "EXTRA_ASM_FLAGS=/DHV_COUNT_ENTRIES"
) else if /i "%~1"=="l1-page-transition" (
  set "SRC=l1_handoff"
  set "EFI=L1PAGETRANSITION"
  set "ISO=hv-l1-page-transition"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE /DHV_PAGE_TRANSITION"
  set "ASM_OBJ=build\l1_page_transition_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr page_transition"
  set "EXTRA_ASM_FLAGS=/DHV_COUNT_ENTRIES"
) else if /i "%~1"=="l1-cr4-guard" (
  set "SRC=l1_handoff"
  set "EFI=L1CR4GUARD"
  set "ISO=hv-l1-cr4-guard"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE /DHV_CR4_GUARD"
  set "ASM_OBJ=build\l1_cr4_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr cr4_guard"
  set "EXTRA_ASM_FLAGS=/DHV_COUNT_ENTRIES"
) else if /i "%~1"=="l1-cr4-gp" (
  set "SRC=l1_handoff"
  set "EFI=L1CR4GP"
  set "ISO=hv-l1-cr4-gp"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE /DHV_CR4_GP"
  set "ASM_OBJ=build\l1_gp_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr cr4_gp"
  set "EXTRA_ASM_FLAGS=/DHV_COUNT_ENTRIES"
) else if /i "%~1"=="l1-serial-8250" (
  set "SRC=l1_handoff"
  set "EFI=L1SERIAL8250"
  set "ISO=hv-l1-serial-8250"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE /DHV_SERIAL_CONTRACT"
  set "ASM_OBJ=build\l1_serial_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr uart8250_guest"
) else if /i "%~1"=="l1-pit-irq0" (
  set "SRC=l1_handoff"
  set "EFI=L1PITIRQ0"
  set "ISO=hv-l1-pit-irq0"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE /DHV_TICK_CONTRACT"
  set "ASM_OBJ=build\l1_pit_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr tick_guest"
) else if /i "%~1"=="l1-console-tx" (
  set "SRC=l1_handoff"
  set "EFI=L1CONSOLETX"
  set "ISO=hv-l1-console-tx"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE /DHV_TX_CONTRACT"
  set "ASM_OBJ=build\l1_tx_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr tx_guest"
) else if /i "%~1"=="l1-power-s5" (
  set "SRC=l1_handoff"
  set "EFI=L1POWERS5"
  set "ISO=hv-l1-power-s5"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_PACKAGE /DHV_POWER_CONTRACT"
  set "ASM_OBJ=build\l1_power_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr power_guest"
) else if defined IP_LOOK (
  set "SRC=ip_look"
  set "EXTRA_ASM=ip_msr_access ip_selectors ip_pci_access"
  set "EXTRA_OBJ_PREFIX=build\ipk_"
) else if defined IP_NET (
  set "SRC=ip_net_echo"
  set "EXTRA_ASM=ip_msr_access ip_selectors ip_pci_access"
  set "EXTRA_OBJ_PREFIX=build\ipn_"
) else if defined GUEST_FAULT (
  set "SRC=ip_guest_alone"
  set "EXTRA_C=ip_fixture_smp"
  set "EXTRA_ASM=ip_fixture_smp"
  set "EXTRA_OBJ_PREFIX=build\ipg_"
) else if defined IP_FAULT (
  set "SRC=ip_loader"
  set "EXTRA_ASM=ip_entry ip_msr_access ip_call ip_selectors ip_pci_access"
  if defined IP_COST set "EXTRA_ASM=ip_entry ip_msr_access ip_call ip_selectors ip_pci_access ip_cost"
  if defined ASK_CPU set "EXTRA_ASM=ip_entry ip_msr_access ip_call ip_selectors ip_pci_access ip_ask_cpu"
  set "EXTRA_OBJ_PREFIX=build\ipl_"
) else if defined LINUX_MEDIA (
  set "SRC=l1_handoff"
  set "EFI=L1LXADMIT"
  set "ISO=hv-l1-linux-admission"
  set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_LINUX_ADMISSION"
  set "ASM_OBJ=build\linux_handoff.obj"
  set "ASM_SRC=firmware\l1_handoff.asm"
  set "EXTRA_ASM=vcpu_gpr"
  if /i "%~1"=="l1-linux-inputs" (
    set "EFI=L1LXINPUT"
    set "ISO=hv-l1-linux-inputs"
    set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_LINUX_ADMISSION /DHV_INPUT_TEST"
    set "EXTRA_ASM_FLAGS=/DHV_COUNT_ENTRIES"
  ) else if /i "%~1"=="l1-entry-guard" (
    set "EFI=L1ENTRYGUARD"
    set "ISO=hv-l1-entry-guard"
    set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_LINUX_ADMISSION /DHV_ENTRY_TEST"
    set "EXTRA_ASM_FLAGS=/DHV_COUNT_ENTRIES"
  ) else if /i "%~1"=="l1-range-audit" (
    set "EFI=L1RANGEAUDIT"
    set "ISO=hv-l1-range-audit"
    set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_LINUX_ADMISSION /DHV_RANGE_AUDIT"
    set "EXTRA_ASM_FLAGS=/DHV_COUNT_ENTRIES"
  ) else if /i "%~1"=="l1-acpi-map" (
    set "EFI=L1ACPIMAP"
    set "ISO=hv-l1-acpi-map"
    set "CASE_FLAGS=/DHV_STANDALONE_L2 /DHV_LINUX_ADMISSION /DHV_ACPI_MAP"
    set "EXTRA_ASM_FLAGS=/DHV_COUNT_ENTRIES"
  )
) else if /i "%~1"=="cpuid" (
  set "SRC=l2_smoke"
  set "EFI=CPUIDRES"
  set "ISO=hv-cpuid-resume"
  set "CASE_FLAGS=/DHV_CPUID_RESUME"
  set "ASM_OBJ=build\cpuid_resume.obj"
  set "ASM_SRC=firmware\cpuid_resume.asm"
) else if /i "%~1"=="vcpu-gpr" (
  set "SRC=l2_smoke"
  set "EFI=VCPUGPR"
  set "ISO=hv-vcpu-gpr"
  set "CASE_FLAGS=/DHV_VCPU_GPR"
  set "ASM_OBJ=build\vcpu_gpr.obj"
  set "ASM_SRC=firmware\vcpu_gpr.asm"
) else if /i "%~1"=="vcpu-xmm" (
  set "SRC=l2_smoke"
  set "EFI=VCPUXMM"
  set "ISO=hv-vcpu-xmm"
  set "CASE_FLAGS=/DHV_VCPU_XMM"
  set "ASM_OBJ=build\vcpu_xmm.obj"
  set "ASM_SRC=firmware\vcpu_xmm.asm"
) else if /i "%~1"=="vcpu-fpstate" (
  set "SRC=l2_smoke"
  set "EFI=VCPUFP"
  set "ISO=hv-vcpu-fpstate"
  set "CASE_FLAGS=/DHV_VCPU_FPSTATE"
  set "ASM_OBJ=build\vcpu_fpstate.obj"
  set "ASM_SRC=firmware\vcpu_fpstate.asm"
) else if /i "%~1"=="vcpu-mxcsr" (
  set "SRC=l2_smoke"
  set "EFI=VCPUMXCS"
  set "ISO=hv-vcpu-mxcsr"
  set "CASE_FLAGS=/DHV_VCPU_MXCSR"
  set "ASM_OBJ=build\vcpu_mxcsr.obj"
  set "ASM_SRC=firmware\vcpu_mxcsr.asm"
) else if /i "%~1"=="exception-ud" (
  set "SRC=l2_smoke"
  set "EFI=EXCEPTUD"
  set "ISO=hv-exception-ud"
  set "CASE_FLAGS=/DHV_EXCEPTION_UD"
  set "ASM_OBJ=build\exception_ud.obj"
  set "ASM_SRC=firmware\exception_ud.asm"
) else if /i "%~1"=="irq-priority" (
  set "SRC=l2_smoke"
  set "EFI=IRQPRIORITY"
  set "ISO=hv-irq-priority"
  set "CASE_FLAGS=/DHV_IRQ_WAKE /DHV_IRQ_PRIORITY"
  set "ASM_OBJ=build\irq_priority.obj"
  set "ASM_SRC=firmware\irq_priority.asm"
) else if /i "%~1"=="irq-shadow" (
  set "SRC=l2_smoke"
  set "EFI=IRQSHADOW"
  set "ISO=hv-irq-shadow"
  set "CASE_FLAGS=/DHV_IRQ_WAKE /DHV_IRQ_SHADOW"
  set "ASM_OBJ=build\irq_shadow.obj"
  set "ASM_SRC=firmware\irq_shadow.asm"
) else if /i "%~1"=="irq-wake" (
  set "SRC=l2_smoke"
  set "EFI=IRQWAKE"
  set "ISO=hv-irq-wake"
  set "CASE_FLAGS=/DHV_IRQ_WAKE"
  set "ASM_OBJ=build\irq_wake.obj"
  set "ASM_SRC=firmware\irq_wake.asm"
) else if /i "%~1"=="npt-write" (
  set "SRC=l2_smoke"
  set "EFI=NPTWRITE"
  set "ISO=hv-npt-write"
  set "CASE_FLAGS=/DHV_NPT_WRITE"
) else if /i "%~1"=="forensic-write" (
  set "SRC=l2_smoke"
  set "EFI=FORENSIC"
  set "ISO=hv-forensic-write"
  set "CASE_FLAGS=/DHV_NPT_WRITE /DHV_FORENSIC_WRITE"
) else if /i "%~1"=="npt-remap" (
  set "SRC=l2_smoke"
  set "EFI=NPTREMAP"
  set "ISO=hv-npt-remap"
  set "CASE_FLAGS=/DHV_NPT_REMAP"
) else if /i "%~1"=="npt-cross" (
  rem The cross profile uses Limine and a freestanding ELF, not EDK II.
  set "ISO=hv-npt-cross"
  set "CROSS_PROFILE=npt-cross"
) else if /i "%~1"=="npt-broadcast" (
  set "ISO=hv-npt-broadcast"
  set "CROSS_PROFILE=npt-broadcast"
) else if not "%~1"=="" (echo Unknown firmware profile: %~1 & exit /b 1)
set "TOOLS=build\tools"
set "INC_EDK=%TOOLS%\edk2\MdePkg\Include"
set "PACK=%TOOLS%\packenv\Scripts\python.exe"
if defined CROSS_PROFILE goto :packenv
rem A failed stock rebuild must not leave an earlier image under the
rem requested tag. Do this after argument validation, before staging.
if defined STOCK_MODE for %%f in (build\%ISO%.iso.build.txt build\%ISO%.iso build\%EFI%.EFI build\%EFI%.map) do (
  if exist "%%f" del "%%f"
  if exist "%%f" (echo Cannot remove previous stock output: %%f & exit /b 1)
)
if defined STOCK_MODE if not exist build\w01_pin.h (echo Missing prepared W01 flash pin. & exit /b 1)
if not exist "%INC_EDK%\Uefi.h" (
  if defined STOCK_MODE (echo Missing staged edk2 headers for stock build. & exit /b 1)
  git clone --depth 1 --branch edk2-stable202502 --filter=blob:none --sparse https://github.com/tianocore/edk2.git "%TOOLS%\edk2" || exit /b 1
  git -C "%TOOLS%\edk2" sparse-checkout set MdePkg/Include || exit /b 1
)
:packenv
if not exist "%PACK%" (
  python -m venv "%TOOLS%\packenv" || exit /b 1
)
"%PACK%" -m pip --disable-pip-version-check install -r firmware\pack-requirements.txt || exit /b 1
if defined CROSS_PROFILE goto :cross
if defined STOCK_MODE (
  if not exist "build\stock-uefi-%STOCK_TAG%" mkdir "build\stock-uefi-%STOCK_TAG%" || exit /b 1
  "%PACK%" firmware\stock_pei_layout.py build\w01\W01CODE.FD --format c >"build\stock-uefi-%STOCK_TAG%\stock_pei_pins.h" || exit /b 1
)
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%v in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%v\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo x64 MSVC build tools not found. & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
rem Reproducible images. link /Brepro records no build time: the COFF
rem TimeDateStamp of the EFI and the stamps and record of its debug directory
rem are computed from what is linked, so the same sources, inputs and
rem toolchain give the same EFI bytes from any checkout directory at any
rem time. cl and ml64 take no such option here: their objects hold a time
rem stamp and their absolute path, and neither reaches the EFI, the map or
rem the ISO. /map writes the link map build\<EFI>.map beside the image; it
rem changes no image byte. pack_iso.py packs the EFI with one fixed time, so
rem the ISO repeats too. Check: python lab\tests\reproducible_image_test.py
rem The hashes repeat for one toolchain version only, and no version is
rem required here: build_record.py prints the cl, link and ml64 that ran, the
rem packer's library versions and the input hashes, and writes them to
rem build\<ISO>.iso.build.txt. A developer prompt's tools, if this is run from
rem one, come before the ones vcvars64.bat adds above. The record of an
rem earlier build is removed first: a build that fails leaves none.
if not defined STOCK_MODE if exist build\%ISO%.iso.build.txt del build\%ISO%.iso.build.txt || exit /b 1
if defined ASM_OBJ (
  ml64 /nologo /c /I"%~dp0." /Fo"%ASM_OBJ%" "%ASM_SRC%" || exit /b 1
)
if defined CPUID_OBJ (
  ml64 /nologo /c /Fo"%CPUID_OBJ%" firmware\cpuid_resume.asm || exit /b 1
)
for %%s in (%EXTRA_ASM%) do call :extra_asm %%s || exit /b 1
for %%s in (%EXTRA_C%) do call :extra_c %%s || exit /b 1
cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\%EFI%.obj firmware\%SRC%.c || exit /b 1
link /nologo /nodefaultlib /incremental:no /machine:x64 /subsystem:efi_application /entry:EfiMain /Brepro /map:build\%EFI%.map /out:build\%EFI%.EFI build\%EFI%.obj %ASM_OBJ% %CPUID_OBJ% %EXTRA_OBJS% || exit /b 1
if defined BOOT_MANAGER (call :inplace_fixture || exit /b 1)
set "MEDIUM_FIRST=build\%EFI%.EFI"
set "MEDIUM_MORE="
if defined BOOT_MANAGER set "MEDIUM_MORE=EFI/Microsoft/Boot/%BOOT_NAME%=%BOOT_MANAGER%"
if defined TWO_NAMES set "MEDIUM_MORE=%MEDIUM_MORE% EFI/Microsoft/Boot/bootmgfw.efi=%BOOT_MANAGER%"
if defined PACKETS set "MEDIUM_MORE=%MEDIUM_MORE% hvlink.txt=%PACKETS_TEXT%"
if defined STARTER (call :inplace_starter || exit /b 1)
if defined STOCK_MODE (
  "%PACK%" firmware\w01_media.py pack build\%EFI%.EFI build\%ISO%.iso --inputs build\w01 --require-stock-pair || exit /b 1
) else if defined W01_MEDIA (
  "%PACK%" firmware\w01_media.py pack build\%EFI%.EFI build\%ISO%.iso --inputs build\w01 || exit /b 1
) else if defined LINUX_MEDIA (
  "%PACK%" firmware\linux_media.py build\%EFI%.EFI build\%ISO%.iso || exit /b 1
) else (
  "%PACK%" firmware\pack_iso.py %MEDIUM_FIRST% build\%ISO%.iso %MEDIUM_MORE% || exit /b 1
)
set "RECORD_INPUTS="
if defined BOOT_MANAGER set "RECORD_INPUTS=--image %BOOT_MANAGER%"
if defined STARTER set "RECORD_INPUTS=--image %MEDIUM_FIRST%"
if defined PACKETS set "RECORD_INPUTS=%RECORD_INPUTS% --input %PACKETS_TEXT%"
if defined W01_MEDIA set "RECORD_INPUTS=--input build\w01\W01CODE.FD --input build\w01\W01VARS.FD --input build\w01_pin.h"
if defined STOCK_MODE set "RECORD_INPUTS=--input build\w01\W01CODE.FD --input build\w01\W01VARS.FD --input build\w01_pin.h"
if defined LINUX_MEDIA set "RECORD_INPUTS=--input build\linux-inputs\vmlinuz-virt --input build\linux-inputs\initramfs.cpio --input build\linux-inputs\cmdline.bin"
set "RECORD_SMP="
if defined STOCK_MODE if "%HV_STOCK_SMP%"=="0" set "RECORD_SMP=--env HV_STOCK_SMP"
if defined STOCK_MODE if "%HV_STOCK_SMP%"=="1" set "RECORD_SMP=--env HV_STOCK_SMP"
if defined STOCK_MODE if "%HV_STOCK_SMP%"=="2" set "RECORD_SMP=--env HV_STOCK_SMP"
"%PACK%" firmware\build_record.py --out build\%ISO%.iso.build.txt --command "firmware\build.cmd %*" %RECORD_SMP% --image build\%EFI%.EFI --image build\%ISO%.iso %RECORD_INPUTS% || exit /b 1
goto :done
:cross
"%PACK%" firmware\cross\build.py %CROSS_PROFILE% || exit /b 1
:done
echo Built build\%ISO%.iso
popd
exit /b 0
:extra_asm
ml64 /nologo /c %EXTRA_ASM_FLAGS% /I"%~dp0." /Fo"%EXTRA_OBJ_PREFIX%%1.obj" "firmware\%1.asm" || exit /b 1
set "EXTRA_OBJS=%EXTRA_OBJS% %EXTRA_OBJ_PREFIX%%1.obj"
exit /b 0

rem A second C file of the image; its object is beside that of an ASM file of the same name.
:extra_c
cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fo"%EXTRA_OBJ_PREFIX%c_%1.obj" "firmware\%1.c" || exit /b 1
set "EXTRA_OBJS=%EXTRA_OBJS% %EXTRA_OBJ_PREFIX%c_%1.obj"
exit /b 0
rem ---- inplace [fixture | x2apic | <negative> | look | cost] [hide-<class> | port-<ID>] (firmware\ip_loader.c, HV_INPLACE=1) ----
rem With the word look it is another program, ip_look.c, which only reads the
rem machine, prints and returns: build\hv-inplace-look.iso (HV_IP_LOOK=1).
rem With net it is ip_net_echo.c: no hypervisor, only the driver of the network
rem port, which answers ARP and UDP for a time: build\hv-inplace-net.iso. With
rem net-in-use nobody asks the firmware's driver to go (HV_IP_NET=2), with
rem net-spoilt now and then an echo has a wrong byte (HV_IP_NET=3). aq-look is
rem the same program for a Marvell AQtion port (HV_IP_NET=4): it reads and prints,
rem and takes the port only behind a key: build\hv-inplace-aq-look.iso.
rem With guest-alone it is the guest for all processors (ip_fixture_smp.c) without
rem a hypervisor, started by ip_guest_alone.c: build\hv-inplace-guest-alone.iso.
rem guest-alone-no-start, guest-alone-no-message, guest-alone-old-page,
rem guest-alone-stuck and guest-alone-one-writer are its negatives
rem (HV_FAULT_GUEST).
rem Without a second word the medium holds the loader alone, which starts the
rem boot manager of the disk: build\hv-inplace.iso. With one it also holds
rem ip_fixture.c in the boot manager's place, and the loader prefers the volume
rem it came from: build\hv-inplace-fixture[-<negative>].iso. The loader is the
rem same file in both. The negatives are the values of HV_FAULT_IP
rem (hv_config.h), each of which has to end in the stop named there.
rem x2apic is the same fixture with every processor in x2APIC mode (HV_IP_X2APIC).
rem page-kept and page-early are the negatives of the xAPIC page (HV_IP_PAGE_FAULT).
rem starve is the fixture whose processors send without a pause (HV_IP_STARVE).
rem delivery is a fixture on its own medium, which interrupts the delivery of
rem events: ip_fixture_delivery.c, HV_IP_DELIVERY. delivery-stop, delivery-twice
rem and delivery-lost are its negatives. delivery-screen, delivery-screen-stop,
rem delivery-screen-twice and delivery-screen-lost are the same four for a
rem machine without a serial line: log and end are on the screen (HV_IP_SCREEN).
rem breakpoint is a fixture on its own medium too, which arms hidden breakpoints
rem and counts its own passes: ip_fixture_breakpoint.c, HV_IP_BREAKPOINT.
rem dbg-hit-norf, dbg-b-intr, dbg-shadow-raw and dbg-smp-init are its negatives;
rem the last one needs two processors.
rem serial takes its orders by the serial port and none from the guest (HV_WIRE=0,
rem HV_IP_ORDERS=1): lab\hvorder.py is the other end. It is alone on its medium,
rem build\hv-inplace-serial.iso, and starts the system on the disk. It listens from
rem the start: at most two exits for each interrupt of processor 0 (ip_order.h).
rem serial-parts is the same image with HV_TRAP_PARTS=1, for measurements: the order
rem traps also prints where the time of a page trap goes (ip_trap_parts.h).
rem orders is its fixture on a medium of its own, which is the PC at the other end
rem too: ip_fixture_serial.c. order-hidden, order-sum, order-outside, order-late
rem and order-often are its negatives; order-outside needs two processors.
rem packets is the same guest on a medium of its own, but the orders come as
rem packets, and it is the cable as well (HV_IP_PACKETS=2). packet-forged,
rem packet-old, packet-key and packet-outside are its negatives; the last one
rem needs two processors.
rem packets-card has the orders come through a network chip of class 0200, which
rem is hidden from the guest (HV_IP_PACKETS=1). The guest only runs:
rem ip_fixture_served.c. The PC is a real one with lab\hvorder.py, so the
rem addresses are no part of the repository: they have to be in
rem build\hvlink.txt, in the form of firmware\ip_link_file.h. The chip is only
rem hidden there and not closed (HV_IP_PORT_OPEN=1): a guest could reach its
rem memory ranges, so this is a fixture and never an image for a system.
rem view is a fixture on its own medium that has one of its two processes watched
rem with a second nested root: ip_fixture_view.c, HV_IP_VIEW. view-open,
rem view-no-flush, view-kept and view-old are its negatives.
rem track is a fixture on its own medium whose watched process unpacks three
rem layers, each of which has to be copied before it runs: ip_fixture_track.c,
rem HV_IP_TRACK. track-one-root, track-no-open, track-no-flush and
rem track-no-compare are its negatives.
rem trap is a fixture on its own medium whose watched process has more hidden
rem breakpoints than the processor has registers: ip_fixture_trap.c, HV_IP_TRAP.
rem trap-late, trap-kept and trap-endless are its negatives.
rem call is a fixture on its own medium whose watched process calls into libraries,
rem and each call has to be counted: ip_fixture_call.c, HV_IP_CALLS. call-one-way
rem and call-unasked are its negatives.
rem copy is a fixture on its own medium whose processors keep pages of a process
rem equal while it is copied: ip_fixture_copy.c, HV_IP_COPY. copy-open and
rem copy-held are its negatives; the last one needs two processors.
rem iommu is a fixture on its own medium whose hypervisor takes the machine's
rem IOMMU for itself: it looks for the unit, and a disk controller tries to write
rem to a page of the hypervisor (ip_fixture_iommu.h, HV_IP_IOMMU). unit-off and
rem hole-open are its negatives. own-iommu is the same hypervisor alone on its
rem medium, build\hv-inplace-own-iommu.iso, and starts the system on the disk;
rem ivrs-left is its negative, whose system still finds the table IVRS (HV_WIRE=0).
rem The bench needs a unit, vvtd.enable, or the loader refuses with NO IOMMU.
rem With it VMware's firmware sets x2APIC mode, unless the VM hides that mode
rem (CPUID 1 ECX bit 21). own-iommu then leaves the mode in front of the start
rem (ip_x2_leave.h), or refuses with X2APIC MODE WITHOUT IVRS. iommu-xapic is
rem iommu with the same step, and iommu-one-stays its negative: one processor
rem stays in the mode, so the loader has to refuse and set the others back. It
rem needs two processors. The loader calls that one from xAPIC mode, and where
rem such a call does not arrive it may hang instead: for the bench only.
rem The word hide-<class> is for a test on a machine without the serial card: the
rem first PCI device of this class and subclass, four hexadecimal digits, is
rem hidden from the guest (HV_IP_HIDE_CLASS). Alone it is build\hv-inplace-hide-
rem <class>.iso, behind fixture build\hv-inplace-fixture-hide-<class>.iso. After
rem that open-memory or open-port gives a negative (HV_IP_HIDE_OPEN).
rem Behind hide-<class> the word link closes everything around that device, its
rem memory ranges and the bridge above it too, and watches what could bring it
rem back (HV_IP_LINK, HV_WIRE=0): build\hv-inplace-hide-<class>-link.iso, and
rem behind fixture build\hv-inplace-fixture-hide-<class>-link.iso. The fixture's
rem negatives are open-range, open-bridge, open-buses, open-base and open-sleep,
rem and open-ports for a device with I/O ports (HV_IP_LINK_START=3);
rem with move-buses, move-base, sleep and power-off its guest does what is
rem forbidden. A last word shared is for a test device that shares the bridge
rem above it with others: the bridge stays visible (HV_IP_LINK_SHARED).
rem off-stop in the place of link is that image, behind fixture the one of
rem power-off, but the machine is not switched off where the guest asks for it:
rem it stops with LINK OFF SEEN (HV_FAULT_IP=19). For the bench only.
rem hide-<class> with any of these words is for the bench only: it takes the first
rem device of a class, whatever that is on another machine. The class is in the
rem name of each file, build\IPLOADM1-0403.EFI, and in the line HV:IP:LINK:FOR.
rem For a real machine port-<ID> names the network port, eight hexadecimal digits:
rem the device ID and then the vendor ID, as the look program prints them behind
rem ID= (HV_IP_PORT_ID). inplace port-10d38086 link is build\IPLINK-10d38086.EFI
rem and build\hv-inplace-port-10d38086-link.iso. It takes none of the bench's
rem words, and the loader refuses if no network port has this ID or more than one.
rem The word packets behind that is the image for real use: the hypervisor takes
rem its orders over this port (HV_IP_PACKETS=1), from the PC that hvlink.txt at
rem the root of the medium names: build\IPLINKN-10d38086.EFI and
rem build\hv-inplace-port-10d38086-link-packets.iso, with build\hvlink.txt on it.
rem Only this ID is built with packets: there is no driver for another chip.
rem fixture hide-0200 link packets is its fixture: the guest of link and then that
rem of packets-card, build\hv-inplace-fixture-hide-0200-link-packets.iso.
rem The word iommu behind port-<ID> link packets is that image with the machine's
rem IOMMU for itself, as own-iommu has it (HV_IP_IOMMU=4): the port reaches its
rem rings and nothing else. build\IPLINKI-10d38086.EFI and
rem build\hv-inplace-port-10d38086-link-packets-iommu.iso. port-common in its
rem place is its negative: the port has no map of its own, so no PC may be found.
rem build\IPLINKC-10d38086.EFI.
rem The word iommu behind fixture hide-0200 link packets is the fixture of it: the
rem hypervisor sends its own port outside its rings before the guest runs
rem (ip_iommu_shots.h). port-wide, rings-shut and rings-open are its negatives:
rem build\hv-inplace-fixture-hide-0200-link-packets-port-wide.iso.
rem An image with one of these words starts the boot manager of its own medium
rem under the name hvbootmg.efi, refuses if anything else here can start a
rem system, and does not return from a refusal (ip_shut_start.h). For the bench:
rem started is the loader of link behind a program of ours, ip_starter.c, which
rem is BOOTX64.EFI in its place and must not get control back. refuse-returns is
rem its negative, a loader that does return (HV_IP_LINK_START=1). driver-kept is
rem alone on its medium and does not ask the firmware's driver to leave the
rem device (HV_IP_LINK_START=2). two-names belongs to the fixture: the files of
rem link, and the boot manager a second time under its old name bootmgfw.efi, as
rem an update of the system leaves it. The loader has to refuse.
rem A word refuse-<what> gives a loader that gets one false answer and has to
rem refuse before it takes the machine (HV_IP_REFUSE). It is alone on its medium,
rem build\hv-inplace-refuse-<what>.iso: the system on the disk starts afterwards.
rem wire-stop is alone as well, build\hv-inplace-wire-stop.iso (HV_FAULT_IP=18).
rem cost: the loader starts nothing, times instructions before and behind the
rem entry on the first processor and stops with COST DONE (ip_cost_run.h):
rem build\hv-inplace-cost.iso.
rem ask-cpu: the loader starts nothing, asks every processor the questions of
rem ip_ask_cpu.h before and behind the entry and stops with ASK DONE:
rem build\hv-inplace-ask-cpu.iso. For the VM only. ask-cpu-changed is its negative.
:inplace_config
rem The dash in front keeps the variable defined: a substring of none is no syntax.
set "HIDE_WORD=-%~2"
if /i "%~2"=="fixture" set "HIDE_WORD=-%~3"
if /i "%HIDE_WORD:~0,6%"=="-hide-" goto :inplace_hide
rem port-ones is a negative further down and names no port.
if /i "%HIDE_WORD:~0,6%"=="-port-" if /i not "%HIDE_WORD%"=="-port-ones" goto :inplace_port
if not "%~3"=="" (echo Unexpected inplace firmware build argument: %3 & exit /b 1)
if /i "%~2"=="look" (
  set "IP_LOOK=1"
  set "EFI=IPLOOK"
  set "ISO=hv-inplace-look"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_IP_LOOK=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="net" set "IP_NET=1"
if /i "%~2"=="net-in-use" set "IP_NET=2"
if /i "%~2"=="net-spoilt" set "IP_NET=3"
if /i "%~2"=="aq-look" set "IP_NET=4"
if defined IP_NET (
  set "EFI=IPNET%IP_NET%"
  set "ISO=hv-inplace-%~2"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_IP_NET=%IP_NET% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="guest-alone" set "GUEST_FAULT=0"
if /i "%~2"=="guest-alone-no-start" set "GUEST_FAULT=1"
if /i "%~2"=="guest-alone-no-message" set "GUEST_FAULT=2"
if /i "%~2"=="guest-alone-old-page" set "GUEST_FAULT=3"
if /i "%~2"=="guest-alone-stuck" set "GUEST_FAULT=4"
if /i "%~2"=="guest-alone-one-writer" set "GUEST_FAULT=5"
if defined GUEST_FAULT (
  set "EFI=IPGUEST%GUEST_FAULT%"
  set "ISO=hv-inplace-%~2"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_GUEST_ALONE=1 /DHV_FAULT_GUEST=%GUEST_FAULT% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="refuse-encryption" set "IP_REFUSE=1"
if /i "%~2"=="refuse-types" set "IP_REFUSE=2"
if /i "%~2"=="refuse-tsc" set "IP_REFUSE=3"
if /i "%~2"=="refuse-moves" set "IP_REFUSE=4"
if /i "%~2"=="refuse-missing" set "IP_REFUSE=5"
if /i "%~2"=="refuse-volumes" set "IP_REFUSE=6"
if /i "%~2"=="refuse-card" set "IP_REFUSE=7"
if /i "%~2"=="refuse-memory" set "IP_REFUSE=8"
if defined IP_REFUSE (
  set "IP_FAULT=0"
  set "IP_TAG=R%IP_REFUSE%"
  set "EFI=IPLOADR%IP_REFUSE%"
  set "ISO=hv-inplace-%~2"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_REFUSE=%IP_REFUSE% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="wire-stop" (
  set "IP_FAULT=18"
  set "IP_TAG=18"
  set "EFI=IPLOAD18"
  set "ISO=hv-inplace-wire-stop"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=18 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="cost" goto :inplace_cost
if /i "%~2"=="ask-cpu" set "ASK_CPU=1"
if /i "%~2"=="ask-cpu-changed" set "ASK_CPU=2"
if defined ASK_CPU goto :inplace_ask_cpu
if "%~2"=="" set "IP_FAULT=0"
if /i "%~2"=="fixture" set "IP_FAULT=0"
if /i "%~2"=="loader-data" set "IP_FAULT=1"
if /i "%~2"=="visible" set "IP_FAULT=2"
if /i "%~2"=="svme" set "IP_FAULT=3"
if /i "%~2"=="clock" set "IP_FAULT=4"
if /i "%~2"=="masking" set "IP_FAULT=5"
if /i "%~2"=="gdt" set "IP_FAULT=6"
if /i "%~2"=="shutdown" set "IP_FAULT=7"
if /i "%~2"=="port-ones" set "IP_FAULT=8"
if /i "%~2"=="closed" set "IP_FAULT=9"
if /i "%~2"=="mtrr" set "IP_FAULT=10"
if /i "%~2"=="outside" set "IP_FAULT=11"
if /i "%~2"=="no-kick" set "IP_FAULT=12"
if /i "%~2"=="stale-map" set "IP_FAULT=13"
if /i "%~2"=="no-init" set "IP_FAULT=14"
if /i "%~2"=="no-nmi" set "IP_FAULT=15"
if /i "%~2"=="stop-fault" set "IP_FAULT=16"
if /i "%~2"=="mute" set "IP_FAULT=17"
if /i "%~2"=="x2apic" set "IP_FAULT=0"
if /i "%~2"=="page-kept" set "IP_FAULT=0"
if /i "%~2"=="page-early" set "IP_FAULT=0"
if /i "%~2"=="starve" set "IP_FAULT=0"
if /i "%~2"=="delivery" set "DELIVERY=1"
if /i "%~2"=="delivery-stop" set "DELIVERY=2"
if /i "%~2"=="delivery-twice" set "DELIVERY=3"
if /i "%~2"=="delivery-lost" set "DELIVERY=4"
if /i "%~2"=="delivery-screen" set "DELIVERY=1" & set "IP_SCREEN=1"
if /i "%~2"=="delivery-screen-stop" set "DELIVERY=2" & set "IP_SCREEN=1"
if /i "%~2"=="delivery-screen-twice" set "DELIVERY=3" & set "IP_SCREEN=1"
if /i "%~2"=="delivery-screen-lost" set "DELIVERY=4" & set "IP_SCREEN=1"
if defined IP_SCREEN (
  set "IP_FAULT=0"
  set "IP_TAG=E%DELIVERY%"
  set "EFI=IPLOADE%DELIVERY%"
  set "ISO=hv-inplace-fixture-%~2"
  set "BOOT_MANAGER=build\IPFIXE%DELIVERY%.EFI"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_DELIVERY=%DELIVERY% /DHV_IP_SCREEN=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if defined DELIVERY (
  set "IP_FAULT=0"
  set "IP_TAG=D%DELIVERY%"
  set "EFI=IPLOADD%DELIVERY%"
  set "ISO=hv-inplace-fixture-%~2"
  set "BOOT_MANAGER=build\IPFIXD%DELIVERY%.EFI"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_DELIVERY=%DELIVERY% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="breakpoint" set "BREAKPOINT=1"
if /i "%~2"=="dbg-hit-norf" set "BREAKPOINT=2"
if /i "%~2"=="dbg-b-intr" set "BREAKPOINT=3"
if /i "%~2"=="dbg-shadow-raw" set "BREAKPOINT=4"
if /i "%~2"=="dbg-smp-init" set "BREAKPOINT=5"
if defined BREAKPOINT (
  set "IP_FAULT=0"
  set "IP_TAG=B%BREAKPOINT%"
  set "EFI=IPLOADB%BREAKPOINT%"
  set "ISO=hv-inplace-fixture-%~2"
  set "BOOT_MANAGER=build\IPFIXB%BREAKPOINT%.EFI"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_BREAKPOINT=%BREAKPOINT% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="packets" set "PACKETS=2"
if /i "%~2"=="packet-forged" set "PACKETS=3"
if /i "%~2"=="packet-old" set "PACKETS=4"
if /i "%~2"=="packet-key" set "PACKETS=5"
if /i "%~2"=="packet-outside" set "PACKETS=6"
set "PACKETS_TEXT=firmware\ip_fixture_packets.txt"
set "PACKETS_CLASS="
if /i "%~2"=="packets-card" (
  call :inplace_cable || exit /b 1
  set "PACKETS_CLASS=/DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_PORT_OPEN=1"
  set "HIDE_OPEN=0"
)
if defined PACKETS (
  set "IP_FAULT=0"
  set "IP_TAG=N%PACKETS%"
  set "EFI=IPLOADN%PACKETS%"
  set "ISO=hv-inplace-fixture-%~2"
  set "BOOT_MANAGER=build\IPFIXN%PACKETS%.EFI"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_PACKETS=%PACKETS% %PACKETS_CLASS% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="serial-parts" (
  set "IP_FAULT=0"
  set "IP_TAG=OP"
  set "EFI=IPLOADOP"
  set "ISO=hv-inplace-%~2"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_ORDERS=1 /DHV_TRAP_PARTS=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="serial" set "ORDERS=1"
if /i "%~2"=="orders" set "ORDERS=2"
if /i "%~2"=="order-hidden" set "ORDERS=3"
if /i "%~2"=="order-sum" set "ORDERS=4"
if /i "%~2"=="order-outside" set "ORDERS=5"
if /i "%~2"=="order-late" set "ORDERS=6"
if /i "%~2"=="order-often" set "ORDERS=7"
if defined ORDERS (
  set "IP_FAULT=0"
  set "IP_TAG=O%ORDERS%"
  set "EFI=IPLOADO%ORDERS%"
  set "ISO=hv-inplace-%~2"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_ORDERS=%ORDERS% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  if not "%ORDERS%"=="1" set "ISO=hv-inplace-fixture-%~2"
  if not "%ORDERS%"=="1" set "BOOT_MANAGER=build\IPFIXO%ORDERS%.EFI"
  exit /b 0
)
if /i "%~2"=="view" set "VIEW=1"
if /i "%~2"=="view-open" set "VIEW=2"
if /i "%~2"=="view-no-flush" set "VIEW=3"
if /i "%~2"=="view-kept" set "VIEW=4"
if /i "%~2"=="view-old" set "VIEW=5"
if defined VIEW (
  set "IP_FAULT=0"
  set "IP_TAG=V%VIEW%"
  set "EFI=IPLOADV%VIEW%"
  set "ISO=hv-inplace-fixture-%~2"
  set "BOOT_MANAGER=build\IPFIXV%VIEW%.EFI"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_VIEW=%VIEW% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="track" set "TRACK=1"
if /i "%~2"=="track-one-root" set "TRACK=2"
if /i "%~2"=="track-no-open" set "TRACK=3"
if /i "%~2"=="track-no-flush" set "TRACK=4"
if /i "%~2"=="track-no-compare" set "TRACK=5"
if defined TRACK (
  set "IP_FAULT=0"
  set "IP_TAG=T%TRACK%"
  set "EFI=IPLOADT%TRACK%"
  set "ISO=hv-inplace-fixture-%~2"
  set "BOOT_MANAGER=build\IPFIXT%TRACK%.EFI"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_TRACK=%TRACK% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="trap" set "TRAP=1"
if /i "%~2"=="trap-late" set "TRAP=2"
if /i "%~2"=="trap-kept" set "TRAP=3"
if /i "%~2"=="trap-endless" set "TRAP=4"
if defined TRAP (
  set "IP_FAULT=0"
  set "IP_TAG=G%TRAP%"
  set "EFI=IPLOADG%TRAP%"
  set "ISO=hv-inplace-fixture-%~2"
  set "BOOT_MANAGER=build\IPFIXG%TRAP%.EFI"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_TRAP=%TRAP% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="call" set "CALLS=1"
if /i "%~2"=="call-one-way" set "CALLS=2"
if /i "%~2"=="call-unasked" set "CALLS=3"
if defined CALLS (
  set "IP_FAULT=0"
  set "IP_TAG=A%CALLS%"
  set "EFI=IPLOADA%CALLS%"
  set "ISO=hv-inplace-fixture-%~2"
  set "BOOT_MANAGER=build\IPFIXA%CALLS%.EFI"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_CALLS=%CALLS% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="copy" set "COPY=1"
if /i "%~2"=="copy-open" set "COPY=2"
if /i "%~2"=="copy-held" set "COPY=3"
if defined COPY (
  set "IP_FAULT=0"
  set "IP_TAG=C%COPY%"
  set "EFI=IPLOADC%COPY%"
  set "ISO=hv-inplace-fixture-%~2"
  set "BOOT_MANAGER=build\IPFIXC%COPY%.EFI"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_COPY=%COPY% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if /i "%~2"=="iommu" set "IOMMU=1"
if /i "%~2"=="unit-off" set "IOMMU=2"
if /i "%~2"=="hole-open" set "IOMMU=3"
if /i "%~2"=="own-iommu" set "IOMMU=4"
if /i "%~2"=="ivrs-left" set "IOMMU=5"
if /i "%~2"=="iommu-xapic" set "IOMMU=6"
if /i "%~2"=="iommu-one-stays" set "IOMMU=7"
if defined IOMMU (
  set "IP_FAULT=0"
  set "EFI=IPLOADI%IOMMU%"
  set "ISO=hv-inplace-%~2"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_IOMMU=%IOMMU% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  if "%IOMMU%"=="4" exit /b 0
  if "%IOMMU%"=="5" exit /b 0
  set "IP_TAG=I%IOMMU%"
  set "ISO=hv-inplace-fixture-%~2"
  set "BOOT_MANAGER=build\IPFIXI%IOMMU%.EFI"
  set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_IOMMU=%IOMMU% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
  exit /b 0
)
if not defined IP_FAULT (echo Unexpected inplace firmware build argument: %2 & exit /b 1)
set "IP_TAG=%IP_FAULT%"
if /i "%~2"=="x2apic" set "IP_TAG=X"
if /i "%~2"=="page-kept" set "IP_TAG=P1"
if /i "%~2"=="page-early" set "IP_TAG=P2"
if /i "%~2"=="starve" set "IP_TAG=S"
set "EFI=IPLOAD%IP_TAG%"
set "ISO=hv-inplace"
if not "%~2"=="" set "ISO=hv-inplace-fixture"
if not "%IP_TAG%"=="0" set "ISO=hv-inplace-fixture-%~2"
if not "%~2"=="" set "BOOT_MANAGER=build\IPFIX%IP_TAG%.EFI"
set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=%IP_FAULT% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
if /i "%~2"=="x2apic" set "CASE_FLAGS=%CASE_FLAGS% /DHV_IP_X2APIC=1"
if /i "%~2"=="page-kept" set "CASE_FLAGS=%CASE_FLAGS% /DHV_IP_PAGE_FAULT=1"
if /i "%~2"=="page-early" set "CASE_FLAGS=%CASE_FLAGS% /DHV_IP_PAGE_FAULT=2"
if /i "%~2"=="starve" set "CASE_FLAGS=%CASE_FLAGS% /DHV_IP_STARVE=1"
exit /b 0
:inplace_hide
set "HIDE_CLASS=%HIDE_WORD:~6%"
echo(%HIDE_CLASS%|findstr /r /x "[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]" >nul || (echo Four hexadecimal digits belong behind hide-: %HIDE_CLASS% & exit /b 1)
if "%HIDE_CLASS%"=="0000" (echo Class 0000 is no device to hide & exit /b 1)
set "HIDE_NEXT=%~3"
set "HIDE_REST=%~4"
if /i "%~2"=="fixture" set "HIDE_NEXT=%~4" & set "HIDE_REST=%~5"
if /i "%HIDE_NEXT%"=="link" set "IP_LINK=1"
if /i "%HIDE_NEXT%"=="link" if /i "%~2"=="fixture" set "IP_LINK=2"
if /i "%HIDE_NEXT%"=="open-range" set "IP_LINK=3"
if /i "%HIDE_NEXT%"=="open-bridge" set "IP_LINK=4"
if /i "%HIDE_NEXT%"=="open-buses" set "IP_LINK=5"
if /i "%HIDE_NEXT%"=="open-base" set "IP_LINK=6"
if /i "%HIDE_NEXT%"=="open-sleep" set "IP_LINK=7"
if /i "%HIDE_NEXT%"=="open-ports" set "IP_LINK=2"
if /i "%HIDE_NEXT%"=="move-buses" set "IP_LINK=8"
if /i "%HIDE_NEXT%"=="move-base" set "IP_LINK=9"
if /i "%HIDE_NEXT%"=="sleep" set "IP_LINK=10"
if /i "%HIDE_NEXT%"=="power-off" set "IP_LINK=11"
if /i "%HIDE_NEXT%"=="off-stop" set "IP_LINK=1"
if /i "%HIDE_NEXT%"=="off-stop" if /i "%~2"=="fixture" set "IP_LINK=11"
if /i "%HIDE_NEXT%"=="started" set "LINK_START=0" & set "STARTER=1"
if /i "%HIDE_NEXT%"=="refuse-returns" set "LINK_START=1" & set "STARTER=1"
if /i "%HIDE_NEXT%"=="driver-kept" set "LINK_START=2"
if /i "%HIDE_NEXT%"=="two-names" set "IP_LINK=2" & set "TWO_NAMES=1"
if /i "%HIDE_NEXT%"=="two-names" if /i not "%~2"=="fixture" (echo two-names belongs to the fixture & exit /b 1)
if defined LINK_START set "IP_LINK=1"
if defined LINK_START if /i "%~2"=="fixture" (echo %HIDE_NEXT% has no fixture & exit /b 1)
if defined IP_LINK goto :inplace_link
if not "%HIDE_REST%"=="" (echo Unexpected inplace firmware build argument: %HIDE_REST% & exit /b 1)
if "%HIDE_NEXT%"=="" set "HIDE_OPEN=0"
if /i "%HIDE_NEXT%"=="open-memory" set "HIDE_OPEN=1"
if /i "%HIDE_NEXT%"=="open-port" set "HIDE_OPEN=2"
if not defined HIDE_OPEN (echo Unexpected inplace firmware build argument: %HIDE_NEXT% & exit /b 1)
if not "%HIDE_OPEN%"=="0" if /i not "%~2"=="fixture" (echo %HIDE_NEXT% belongs to the fixture & exit /b 1)
set "IP_FAULT=0"
set "IP_TAG=H%HIDE_OPEN%"
set "EFI=IPLOAD%IP_TAG%"
set "ISO=hv-inplace-hide-%HIDE_CLASS%"
if /i "%~2"=="fixture" set "ISO=hv-inplace-fixture-hide-%HIDE_CLASS%" & set "BOOT_MANAGER=build\IPFIX%IP_TAG%.EFI"
if not "%HIDE_OPEN%"=="0" set "ISO=%ISO%-%HIDE_NEXT%"
set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_HIDE_CLASS=0x%HIDE_CLASS% /DHV_IP_HIDE_OPEN=%HIDE_OPEN% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
exit /b 0
:inplace_link
set "LINK_LAST=%~5"
if /i "%~2"=="fixture" set "LINK_LAST=%~6"
set "LINK_UNIT="
if /i "%~2"=="fixture" if /i "%HIDE_REST%"=="packets" (
  if /i "%LINK_LAST%"=="iommu" set "LINK_UNIT=6"
  if /i "%LINK_LAST%"=="port-wide" set "LINK_UNIT=8"
  if /i "%LINK_LAST%"=="rings-shut" set "LINK_UNIT=9"
  if /i "%LINK_LAST%"=="rings-open" set "LINK_UNIT=10"
)
if not "%LINK_LAST%"=="" if not defined LINK_UNIT (echo Unexpected inplace firmware build argument: %LINK_LAST% & exit /b 1)
if defined LINK_UNIT if not "%~7"=="" (echo Unexpected inplace firmware build argument: %7 & exit /b 1)
set "LINK_SHARED=0"
set "LINK_PACKETS=0"
if /i "%HIDE_REST%"=="shared" set "LINK_SHARED=1"
if /i "%HIDE_REST%"=="packets" set "LINK_PACKETS=1"
if "%LINK_SHARED%%LINK_PACKETS%"=="00" if not "%HIDE_REST%"=="" (echo Unexpected inplace firmware build argument: %HIDE_REST% & exit /b 1)
if "%LINK_PACKETS%"=="1" if /i not "%HIDE_NEXT%"=="link" (echo packets belongs behind link, not behind %HIDE_NEXT% & exit /b 1)
if "%LINK_PACKETS%"=="1" if /i not "%~2"=="fixture" (echo hide-%HIDE_CLASS% link packets belongs to the fixture: port-ID link packets names the port of a real machine & exit /b 1)
if "%LINK_PACKETS%"=="1" if not "%HIDE_CLASS%"=="0200" (echo packets needs a network port, hide-0200 & exit /b 1)
if not "%IP_LINK%"=="1" if /i not "%~2"=="fixture" (echo %HIDE_NEXT% belongs to the fixture & exit /b 1)
set "HIDE_OPEN=0"
set "IP_FAULT=0"
set "IP_TAG=%IP_LINK%"
if "%IP_LINK%"=="10" set "IP_TAG=A"
if "%IP_LINK%"=="11" set "IP_TAG=B"
if /i "%HIDE_NEXT%"=="off-stop" set "IP_FAULT=19" & set "IP_TAG=O"
if /i "%HIDE_NEXT%"=="started" set "IP_TAG=S"
if /i "%HIDE_NEXT%"=="refuse-returns" set "IP_TAG=R"
if /i "%HIDE_NEXT%"=="driver-kept" set "IP_TAG=K"
if /i "%HIDE_NEXT%"=="open-ports" set "IP_TAG=P" & set "LINK_START=3"
if "%LINK_PACKETS%"=="1" set "IP_TAG=N"
if "%LINK_UNIT%"=="6" set "IP_TAG=U"
if "%LINK_UNIT%"=="8" set "IP_TAG=W"
if "%LINK_UNIT%"=="9" set "IP_TAG=T"
if "%LINK_UNIT%"=="10" set "IP_TAG=G"
set "BOOT_NAME=hvbootmg.efi"
if "%LINK_SHARED%"=="0" (set "IP_TAG=L%IP_TAG%") else set "IP_TAG=M%IP_TAG%"
set "IP_TAG=%IP_TAG%-%HIDE_CLASS%"
set "EFI=IPLOAD%IP_TAG%"
set "ISO=hv-inplace-hide-%HIDE_CLASS%-%HIDE_NEXT%"
if /i "%~2"=="fixture" set "ISO=hv-inplace-fixture-hide-%HIDE_CLASS%-%HIDE_NEXT%" & set "BOOT_MANAGER=build\IPFIX%IP_TAG%.EFI"
if "%LINK_SHARED%"=="1" set "ISO=%ISO%-shared"
set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=%IP_FAULT% /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x%HIDE_CLASS% /DHV_IP_LINK=%IP_LINK% /DHV_IP_LINK_SHARED=%LINK_SHARED% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
if defined LINK_START if not "%LINK_START%"=="0" set "CASE_FLAGS=%CASE_FLAGS% /DHV_IP_LINK_START=%LINK_START%"
if "%LINK_PACKETS%"=="0" exit /b 0
set "ISO=%ISO%-packets"
set "CASE_FLAGS=%CASE_FLAGS% /DHV_IP_PACKETS=1"
if not defined LINK_UNIT goto :inplace_cable
set "ISO=%ISO%-%LINK_LAST%"
set "CASE_FLAGS=%CASE_FLAGS% /DHV_IP_IOMMU=%LINK_UNIT%"
goto :inplace_cable
:inplace_port
set "PORT_ID=%HIDE_WORD:~6%"
echo(%PORT_ID%|findstr /r /x "[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]" >nul || (echo Eight hexadecimal digits belong behind port-: %PORT_ID% & exit /b 1)
if /i "%~2"=="fixture" (echo port-%PORT_ID% is for a real machine and has no fixture & exit /b 1)
if /i not "%~3"=="link" (echo port-%PORT_ID% needs the word link behind it & exit /b 1)
if not "%~4"=="" if /i not "%~4"=="packets" (echo port-%PORT_ID% link takes no other word than packets: %4 & exit /b 1)
set "PORT_UNIT="
if /i "%~5"=="iommu" set "PORT_UNIT=4"
if /i "%~5"=="port-common" set "PORT_UNIT=11"
if not "%~5"=="" if not defined PORT_UNIT (echo Unexpected inplace firmware build argument: %5 & exit /b 1)
if not "%~6"=="" (echo Unexpected inplace firmware build argument: %6 & exit /b 1)
set "IP_LINK=1"
set "HIDE_OPEN=0"
set "IP_FAULT=0"
set "BOOT_NAME=hvbootmg.efi"
set "EFI=IPLINK-%PORT_ID%"
set "ISO=hv-inplace-port-%PORT_ID%-link"
set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_PORT_ID=0x%PORT_ID% /DHV_IP_LINK=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
if "%~4"=="" exit /b 0
set "EFI=IPLINKN-%PORT_ID%"
set "ISO=%ISO%-packets"
set "CASE_FLAGS=%CASE_FLAGS% /DHV_IP_PACKETS=1"
if not defined PORT_UNIT goto :inplace_cable
set "EFI=IPLINKI-%PORT_ID%"
if "%PORT_UNIT%"=="11" set "EFI=IPLINKC-%PORT_ID%"
set "ISO=%ISO%-%~5"
set "CASE_FLAGS=%CASE_FLAGS% /DHV_IP_IOMMU=%PORT_UNIT%"
goto :inplace_cable
rem The addresses of the cable, which hvlink.txt on the medium names.
:inplace_cable
if not exist build\hvlink.txt (echo The addresses of the cable have to be in build\hvlink.txt & exit /b 1)
set "PACKETS=1"
set "PACKETS_TEXT=build\hvlink.txt"
exit /b 0
:inplace_cost
set "IP_FAULT=0"
set "IP_COST=1"
set "EFI=IPCOST"
set "ISO=hv-inplace-cost"
set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_COST=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
exit /b 0
:inplace_ask_cpu
set "IP_FAULT=0"
set "EFI=IPASKCPU%ASK_CPU%"
set "ISO=hv-inplace-ask-cpu"
if "%ASK_CPU%"=="2" set "ISO=hv-inplace-ask-cpu-changed"
set "CASE_FLAGS=/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_ASK_CPU=%ASK_CPU% /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1"
exit /b 0
rem The program in front of the loader. It is BOOTX64.EFI of the medium, and the
rem loader is beside it under the name that ip_starter.c starts.
:inplace_starter
cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\IPSTART.obj firmware\ip_starter.c || exit /b 1
link /nologo /nodefaultlib /incremental:no /machine:x64 /subsystem:efi_application /entry:EfiMain /Brepro /map:build\IPSTART.map /out:build\IPSTART.EFI build\IPSTART.obj || exit /b 1
set "MEDIUM_FIRST=build\IPSTART.EFI"
set "MEDIUM_MORE=EFI/BOOT/HVLOADER.EFI=build\%EFI%.EFI"
exit /b 0
:inplace_fixture
ml64 /nologo /c /Fo"build\ipx_gates.obj" firmware\ip_fixture_gates.asm || exit /b 1
ml64 /nologo /c /Fo"build\ipx_smp.obj" firmware\ip_fixture_smp.asm || exit /b 1
cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\ipx_c_smp.obj firmware\ip_fixture_smp.c || exit /b 1
cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\IPFIX%IP_TAG%.obj firmware\ip_fixture.c || exit /b 1
set "IPX_PCI="
if defined HIDE_OPEN set "IPX_PCI=build\ipl_ip_pci_access.obj build\ipl_ip_msr_access.obj"
if defined IOMMU set "IPX_PCI=build\ipl_ip_pci_access.obj build\ipl_ip_msr_access.obj"
set "IPX_DELIVERY="
if defined IP_LINK (
  ml64 /nologo /c /Fo"build\ipx_link.obj" firmware\ip_fixture_link.asm || exit /b 1
  set "IPX_DELIVERY=build\ipx_link.obj"
)
if defined DELIVERY (
  ml64 /nologo /c /Fo"build\ipx_delivery.obj" firmware\ip_fixture_delivery.asm || exit /b 1
  cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\ipx_c_delivery.obj firmware\ip_fixture_delivery.c || exit /b 1
  set "IPX_DELIVERY=build\ipx_c_delivery.obj build\ipx_delivery.obj"
)
if defined BREAKPOINT (
  ml64 /nologo /c /Fo"build\ipx_delivery.obj" firmware\ip_fixture_delivery.asm || exit /b 1
  ml64 /nologo /c /Fo"build\ipx_order_call.obj" firmware\ip_order_call.asm || exit /b 1
  cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\ipx_c_breakpoint.obj firmware\ip_fixture_breakpoint.c || exit /b 1
  set "IPX_DELIVERY=build\ipx_c_breakpoint.obj build\ipx_delivery.obj build\ipx_order_call.obj"
)
if "%PACKETS%"=="1" (
  ml64 /nologo /c /Fo"build\ipx_delivery.obj" firmware\ip_fixture_delivery.asm || exit /b 1
  cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\ipx_c_served.obj firmware\ip_fixture_served.c || exit /b 1
  set "IPX_DELIVERY=%IPX_DELIVERY% build\ipx_c_served.obj build\ipx_delivery.obj"
) else if defined PACKETS set "ORDERS=%PACKETS%"
if defined ORDERS (
  ml64 /nologo /c /Fo"build\ipx_delivery.obj" firmware\ip_fixture_delivery.asm || exit /b 1
  cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\ipx_c_serial.obj firmware\ip_fixture_serial.c || exit /b 1
  set "IPX_DELIVERY=build\ipx_c_serial.obj build\ipx_delivery.obj"
)
if defined VIEW (
  ml64 /nologo /c /Fo"build\ipx_delivery.obj" firmware\ip_fixture_delivery.asm || exit /b 1
  ml64 /nologo /c /Fo"build\ipx_order_call.obj" firmware\ip_order_call.asm || exit /b 1
  cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\ipx_c_view.obj firmware\ip_fixture_view.c || exit /b 1
  set "IPX_DELIVERY=build\ipx_c_view.obj build\ipx_delivery.obj build\ipx_order_call.obj"
)
if defined TRACK (
  ml64 /nologo /c /Fo"build\ipx_delivery.obj" firmware\ip_fixture_delivery.asm || exit /b 1
  cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\ipx_c_track.obj firmware\ip_fixture_track.c || exit /b 1
  set "IPX_DELIVERY=build\ipx_c_track.obj build\ipx_delivery.obj"
)
if defined TRAP (
  ml64 /nologo /c /Fo"build\ipx_delivery.obj" firmware\ip_fixture_delivery.asm || exit /b 1
  ml64 /nologo /c /Fo"build\ipx_trap.obj" firmware\ip_fixture_trap.asm || exit /b 1
  cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\ipx_c_trap.obj firmware\ip_fixture_trap.c || exit /b 1
  set "IPX_DELIVERY=build\ipx_c_trap.obj build\ipx_trap.obj build\ipx_delivery.obj"
)
if defined CALLS (
  ml64 /nologo /c /Fo"build\ipx_delivery.obj" firmware\ip_fixture_delivery.asm || exit /b 1
  cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\ipx_c_call.obj firmware\ip_fixture_call.c || exit /b 1
  set "IPX_DELIVERY=build\ipx_c_call.obj build\ipx_delivery.obj"
)
if defined COPY (
  ml64 /nologo /c /Fo"build\ipx_delivery.obj" firmware\ip_fixture_delivery.asm || exit /b 1
  cl /nologo /c /TC /std:c11 %OPT% /GS- /Zl /W4 /WX %CASE_FLAGS% /I"%INC_EDK%\X64" /I"%INC_EDK%" /Fobuild\ipx_c_copy.obj firmware\ip_fixture_copy.c || exit /b 1
  set "IPX_DELIVERY=build\ipx_c_copy.obj build\ipx_delivery.obj"
)
link /nologo /nodefaultlib /incremental:no /machine:x64 /subsystem:efi_application /entry:EfiMain /Brepro /map:build\IPFIX%IP_TAG%.map /out:%BOOT_MANAGER% build\IPFIX%IP_TAG%.obj build\ipx_gates.obj build\ipx_c_smp.obj build\ipx_smp.obj build\ipl_ip_call.obj build\ipl_ip_selectors.obj %IPX_PCI% %IPX_DELIVERY% || exit /b 1
exit /b 0
rem ---- l1-stock-uefi configuration (firmware\hv_config.h) ----
rem   build.cmd l1-stock-uefi debug|release|bench [word]...
rem Preset: chooses the defaults only.
rem   debug    every component on, /O1
rem   release  every component off, /O2
rem   bench    release with the exit profile on
rem Words, in any order:
rem   +NAME / -NAME   one component on / off, for any preset. NAME is one of
rem                   npt event cpu fwcfg disk boot counters profile.
rem   -smp            one vCPU, however many processors the machine has
rem                   (HV_STOCK_SMP=0). Without a word the board runs one vCPU
rem                   per admitted processor (HV_STOCK_SMP=2, or +smp2).
rem   +smp            one vCPU; the other processors are admitted, probed and
rem                   parked (HV_STOCK_SMP=1).
rem   profile-off     the same as -profile
rem   event-fixture, event-fixture-negative, event-fixture-sti
rem                   the board is unchanged, but its one vCPU starts in a
rem                   fixture guest (event_fixture.h, event_guest.asm) instead
rem                   of at the OVMF reset vector. HV_EVENT_FIXTURE is the
rem                   guest's mode: 1 runs every part of the event-delivery
rem                   guest; 2 only writes APIC_BASE with the enable bit
rem                   cleared and must end in the MSR WRITE REFUSED stop; 3 is
rem                   the interrupt-shadow blob (EfStiStart), nested page
rem                   faults of the lazy page owners inside an STI shadow.
rem   clock-fault     a negative benchmark image, not a board to measure: the
rem                   board is unchanged and starts at the reset vector, but
rem                   a guest that reads the TSC in a tight loop at CPL 3
rem                   gets one value below the one before it, once for every
rem                   64 RDTSC exits in a row from one RIP
rem                   (stock_clock_fault.h, HV_FAULT_CLOCK=1). The first four
rem                   are logged as HV:FAULT:TSC lines. One vCPU.
rem   clock-fault-cross
rem                   the same for a board with several vCPUs, which the word
rem                   implies: the TSC that programs read on vCPU 1 is 1 ms
rem                   behind that of the others (HV_FAULT_CLOCK=2). The first
rem                   four are logged as HV:FAULT:LAG lines.
rem   disk-lost       a negative image of the disk backend, not a board to
rem                   measure: the first disk command issued after the board
rem                   starts is never handed to the device (HV_FAULT_DISK=1),
rem                   so after 60 s the image must print HV:NVME:LOST and stop
rem                   with DISK TIMEOUT.
rem   dxe-core-changed
rem                   a negative image of the firmware admission, not a board
rem                   to measure: one code byte of the loaded DXE core is
rem                   changed before its content is compared
rem                   (HV_FAULT_DXE_CORE=1), so the image must stop with DXE
rem                   CORE CONTENT before the core runs.
rem   smp-fixture, smp-fixture-absent
rem                   the multiprocessor board (HV_STOCK_SMP=2, implied) whose
rem                   vCPU 0 starts in a fixture guest (smp_fixture.h,
rem                   smp_guest.asm) instead of at the reset vector. The guest
rem                   starts vCPU 1 itself. The -absent variant sends INIT and
rem                   STARTUP to the APIC ID that does not exist and halts.
rem   smp-fixture-storm
rem                   the same board; vCPU 1 takes one debug exception after
rem                   the other without an end while vCPU 0 works on, and an
rem                   INIT ends it (HV_SMP_FIXTURE=7)
rem   smp-stress      the same board in a second guest (smp_stress.h,
rem                   smp_stress_guest.asm, HV_SMP_STRESS=1) for two to eight
rem                   processors: messages and changes of the nested table
rem                   from all of them at once, many times
rem   nokick, editlive, noflush
rem                   negative images of the table protocol, with smp-fixture
rem                   or smp-stress (HV_FAULT_SMP=1, 2, 3): the board does not kick for
rem                   a table change, edits while the other processor is in
rem                   the guest, or enters without the flush. Each must stop by
rem                   name. The run loop has all three (stock_uefi.h,
rem                   STOCK_SMP_FAULT_SWITCHES); refused without either guest.
rem   dropevent       a negative image of the events, with smp-stress only
rem                   (HV_FAULT_SMP=4): the board loses an injected exception
rem                   or NMI when a kick is outstanding. The guest must name
rem                   it: EVENTS, CASE=STEP-LOST.
rem   keepvector      a negative image of INIT, with smp-stress only
rem                   (HV_FAULT_SMP=5): an interrupt requested before an INIT
rem                   stays requested. The guest must name it: INIT,
rem                   CASE=OLD-VECTOR.
rem   nearflush       a negative image of the table protocol, with smp-stress
rem                   only (HV_FAULT_SMP=6): after a change only one other vCPU
rem                   flushes. With three or more vCPUs the guest names it on
rem                   the replay: TOUCH, CASE=OLD-TRANSLATION. On VMware
rem                   nested SVM it passed (lab\README.md).
rem   wrongfault      a negative image of the faults the board injects for a
rem                   refused register access, with event-fixture or
rem                   smp-fixture only (HV_FAULT_REG=1): a refused write of
rem                   EFER is taken in part, one of APIC_BASE raises nothing,
rem                   an exception in real mode gets an error code. The guest
rem                   must name it: EFER-SVME and APIC-EXTD, or REALGP,
rem                   CASE=FRAME-6-BYTES, where the processor does not refuse
rem                   the error code first (INVALID VMCB).
rem   apstart-high, apstart-pages, apstart-io, apstart-real
rem                   negative images of the owner that admits a started
rem                   processor's first pages (stock_apstart.h): the board and
rem                   the guest of smp-fixture with other start pages in the
rem                   guest's last part (HV_SMP_FIXTURE=3, 4, 5, 6). Each must
rem                   stop by name: a page in the 2 MiB block of the PEI
rem                   volume, one page more than the limit, a port write in
rem                   real mode, a page at 1 MiB in real mode.
rem   tsc-probe, tsc-probe-negative
rem                   a fixture image, not a board to run an operating system
rem                   on: the one vCPU starts in tsc_probe_guest.asm, which
rem                   reads the TSC with the RDTSC intercept clear and waits
rem                   for its timer in three kinds of loop (HV_TSC_PROBE=1|2,
rem                   stock_tsc_probe.h). With +smp it also measures every
rem                   processor's TSC against the first's. The negative must
rem                   fail by name. Not with a fixture guest, a fault word or
rem                   +smp2.
rem   apstart-observe the observation image of the processor start, not a
rem                   production board: the board that starts at the reset
rem                   vector with HV_STOCK_SMP=2 (implied) prints every step a
rem                   started processor takes before 64-bit mode as HV:APSTART
rem                   lines, serves its port accesses and does not enforce the
rem                   page and write limits (HV_APSTART_OBSERVE=1,
rem                   stock_apstart.h). With debug only; not with a fixture
rem                   guest, a fault word or a probe word.
rem   fexit-events, fexit-events-negative, fexit-events-lost
rem                   a fixture image: the one vCPU starts in fexit_guest.asm,
rem                   whose timer ticks meet injected events, single steps,
rem                   interrupt shadows and a raised TPR (HV_FEXIT_EVENTS=1|2|3,
rem                   fexit_fixture.h). Meant for +forced-exit; without it
rem                   every part must fail with LOST. The negative must fail
rem                   each part by its own name; only SHADOW may print
rem                   NOTSHOWN instead. In fexit-events-lost the board's own
rem                   timer is dead behind its self-test: every part must
rem                   fail with LOST, and HV:FEXIT:TOTAL (+counters) must
rem                   count the lost interrupts. A probe word: not with
rem                   another one, a fixture guest, a fault word or smp.
rem   reset-fixture, reset-fixture-kbc, reset-fixture-port92,
rem   reset-fixture-shutdown, reset-fixture-poweroff
rem                   a fixture image: the one vCPU starts in reset_guest.asm,
rem                   which asks for a reset by port CF9h, port 64h, port 92h
rem                   or a triple fault, or for a power-off
rem                   (HV_RESET_FIXTURE=1 to 5). The machine must start again,
rem                   or turn off. It does so at every start: end the run at
rem                   the second HV:STOCK:RUN. A probe word like the ones
rem                   above.
rem   breakpoints, breakpoints-negative
rem                   a fixture image: the one vCPU starts in
rem                   breakpoint_guest.asm, which sets hardware breakpoints and
rem                   checks each #DB (HV_BREAKPOINTS=1|2). In the negative the
rem                   board finds no breakpoint of an access it emulates; the
rem                   guest must name these cases, PORT first. A probe word,
rem                   with the rules of fexit-events.
rem The forced exit (stock_forced_exit.h, HV_FORCED_EXIT=1) is not an output
rem component. Every preset has it on for the board that starts at the reset
rem vector, also with a fault word; -forced-exit leaves it out. A fixture guest,
rem a probe and apstart-observe have it off; +forced-exit adds it there, except
rem to apstart-observe.
rem +disk-cache (outer_nvme.h, HV_DISK_CACHE=1) is not an output component
rem either: the board treats the outer drive as one with a volatile write
rem cache, so that the guest sends its flushes and they reach the drive. It
rem combines with every other word.
rem wire (stock_hypercall.h, HV_WIRE) is on in every preset and no component
rem either. -wire builds an image without the diagnostic wire, as a product
rem image is; not with smp-stress, whose guest reads the exit count over it.
rem smp is per-processor bring-up (stock_smp.h), not an output component:
rem HV_STOCK_SMP=0 (-smp) starts no other processor, HV_STOCK_SMP=1 (+smp)
rem admits and probes every processor and parks the others, HV_STOCK_SMP=2
rem (+smp2) runs a vCPU on each; the environment variable says the same as the
rem word. 2 is the default of the board that starts at the reset vector; an
rem event fixture, a probe word and a fault of the one-processor board have 0.
rem An event fixture guest is written for
rem one processor: the combination is refused. The clock fault counts the
rem exits of one processor and belongs to the board that starts at the reset
rem vector: it is refused with smp and with a fixture guest. So are the disk
rem fault and the changed DXE core, negatives of the same board.
rem Refused: an unknown word, a second fixture, a second fault word, +NAME
rem together with -NAME.
rem
rem Names. The tag states the configuration, not the command line, so one
rem configuration has one name and its own object directory:
rem   debug | release | bench          release with the profile on is bench
rem   -NAME-on / -NAME-off             each component that differs from that
rem                                    name's defaults, in the order above
rem   -event-fixture[-negative|-sti]   the event fixture
rem   -smp-fixture[-absent]            the multiprocessor fixture
rem   -apstart-high | -apstart-pages | -apstart-io | -apstart-real
rem                                    the same with start pages to refuse
rem   -smp-stress                      the multiprocessor stress guest
rem   -clock-fault | -disk-lost | -dxe-core-changed
rem                                    a fault of the one-processor board
rem   -clock-fault-cross               the clock fault of one of several vCPUs
rem   -nokick | -editlive | -noflush   a fault of the table protocol
rem   -dropevent                       the fault of the events
rem   -keepvector                      the fault of INIT
rem   -nearflush                       the fault of the flush
rem   -wrongfault                      the fault of the refused registers
rem   -tsc-probe[-negative]            the TSC probe
rem   -fexit-events[-negative|-lost]   the forced-exit guest, in its place
rem   -reset-fixture[-kbc|-port92|-shutdown|-poweroff]
rem                                    the reset fixture, in its place too
rem   -breakpoints[-negative]          the breakpoint guest, in its place
rem   -apstart-observe                 the observation of the processor start
rem   -smp0 | -smp1                    HV_STOCK_SMP of the board that starts at
rem                                    the reset vector, where it is not 2
rem   -smp1 | -smp2                    HV_STOCK_SMP of an image with a guest, a
rem                                    probe, a fault or the observation,
rem                                    where it is not 0
rem   -wire-off                        no diagnostic wire (the word -wire)
rem   -forced-exit | -forced-exit-off  the forced exit where the default is off,
rem                                    or its absence where the default is on
rem   -disk-cache                      the reported write cache, last in the name
rem Outputs: build\L1STOCKUEFI-<tag>.EFI, build\hv-l1-stock-uefi-<tag>.iso,
rem objects in build\stock-uefi-<tag>\. The image prints the same switches at
rem boot as its HV:CFG line.
rem Sets STOCK_MODE, STOCK_TAG, STOCK_FLAGS, STOCK_FIXTURE, STOCK_FAULT,
rem STOCK_PROBE, STOCK_EXTRA_ASM, SW_profile and OPT. Exit code 1 with a message on a
rem refused command.
:stock_config
if /i "%~2"=="debug" set "STOCK_MODE=debug"
if /i "%~2"=="release" set "STOCK_MODE=release"
if /i "%~2"=="bench" set "STOCK_MODE=bench"
if not defined STOCK_MODE (echo l1-stock-uefi requires debug, release or bench. & exit /b 1)
set "STOCK_COMPONENTS=npt event cpu fwcfg disk boot counters profile"
for %%c in (%STOCK_COMPONENTS% smp wire forced-exit disk-cache) do set "SW_%%c="
set "STOCK_FIXTURE_MODE="
set "STOCK_FAULT="
set "STOCK_SMP_FAULT="
set "STOCK_SMP_FAULT_MODE="
set "STOCK_PROBE="
set "STOCK_PROBE_MODE="
set "STOCK_OBSERVE="
:stock_word
if "%3"=="" goto :stock_resolve
if "%~3"=="" (echo Unexpected empty stock firmware build argument. & exit /b 1)
set "WORD=%~3"
shift /3
if /i "%WORD%"=="profile-off" set "WORD=-profile"
set "FIXTURE_MODE="
if /i "%WORD%"=="event-fixture" set "FIXTURE_MODE=1"
if /i "%WORD%"=="event-fixture-negative" set "FIXTURE_MODE=2"
if /i "%WORD%"=="event-fixture-sti" set "FIXTURE_MODE=3"
if /i "%WORD%"=="smp-fixture" set "FIXTURE_MODE=4"
if /i "%WORD%"=="smp-fixture-absent" set "FIXTURE_MODE=5"
if /i "%WORD%"=="smp-stress" set "FIXTURE_MODE=6"
if /i "%WORD%"=="apstart-high" set "FIXTURE_MODE=7"
if /i "%WORD%"=="apstart-pages" set "FIXTURE_MODE=8"
if /i "%WORD%"=="apstart-io" set "FIXTURE_MODE=9"
if /i "%WORD%"=="apstart-real" set "FIXTURE_MODE=10"
if /i "%WORD%"=="smp-fixture-storm" set "FIXTURE_MODE=11"
if defined FIXTURE_MODE goto :stock_fixture
set "SMP_FAULT="
if /i "%WORD%"=="nokick" set "SMP_FAULT=nokick" & set "SMP_FAULT_MODE=1"
if /i "%WORD%"=="editlive" set "SMP_FAULT=editlive" & set "SMP_FAULT_MODE=2"
if /i "%WORD%"=="noflush" set "SMP_FAULT=noflush" & set "SMP_FAULT_MODE=3"
if /i "%WORD%"=="dropevent" set "SMP_FAULT=dropevent" & set "SMP_FAULT_MODE=4"
if /i "%WORD%"=="keepvector" set "SMP_FAULT=keepvector" & set "SMP_FAULT_MODE=5"
if /i "%WORD%"=="nearflush" set "SMP_FAULT=nearflush" & set "SMP_FAULT_MODE=6"
rem Not a value of HV_FAULT_SMP: a fault of every board, built with either guest.
if /i "%WORD%"=="wrongfault" set "SMP_FAULT=wrongfault" & set "SMP_FAULT_MODE=reg"
if defined SMP_FAULT goto :stock_smp_fault
set "PROBE_MODE="
if /i "%WORD%"=="tsc-probe" set "PROBE_MODE=1"
if /i "%WORD%"=="tsc-probe-negative" set "PROBE_MODE=2"
if /i "%WORD%"=="fexit-events" set "PROBE_MODE=1"
if /i "%WORD%"=="fexit-events-negative" set "PROBE_MODE=2"
if /i "%WORD%"=="fexit-events-lost" set "PROBE_MODE=3"
if /i "%WORD%"=="reset-fixture" set "PROBE_MODE=1"
if /i "%WORD%"=="reset-fixture-kbc" set "PROBE_MODE=2"
if /i "%WORD%"=="reset-fixture-port92" set "PROBE_MODE=3"
if /i "%WORD%"=="reset-fixture-shutdown" set "PROBE_MODE=4"
if /i "%WORD%"=="reset-fixture-poweroff" set "PROBE_MODE=5"
if /i "%WORD%"=="breakpoints" set "PROBE_MODE=1"
if /i "%WORD%"=="breakpoints-negative" set "PROBE_MODE=2"
if defined PROBE_MODE goto :stock_probe
set "FAULT="
if /i "%WORD%"=="clock-fault" set "FAULT=clock-fault"
if /i "%WORD%"=="clock-fault-cross" set "FAULT=clock-fault-cross"
if /i "%WORD%"=="disk-lost" set "FAULT=disk-lost"
if /i "%WORD%"=="dxe-core-changed" set "FAULT=dxe-core-changed"
if defined FAULT goto :stock_fault
if /i "%WORD%"=="+smp2" goto :stock_smp2
if /i "%WORD%"=="apstart-observe" goto :stock_observe
set "VALUE="
if "%WORD:~0,1%"=="+" set "VALUE=1"
if "%WORD:~0,1%"=="-" set "VALUE=0"
set "KNOWN="
if defined VALUE for %%c in (%STOCK_COMPONENTS% smp wire forced-exit disk-cache) do if /i "%WORD:~1%"=="%%c" set "KNOWN=%%c"
if not defined KNOWN (echo Unexpected stock firmware build argument: %WORD% & exit /b 1)
call :stock_switch %KNOWN% %VALUE% || exit /b 1
goto :stock_word
:stock_fixture
if defined STOCK_FIXTURE (echo Unexpected stock firmware build argument: a second fixture, %WORD% & exit /b 1)
set "STOCK_FIXTURE=%WORD%"
set "STOCK_FIXTURE_MODE=%FIXTURE_MODE%"
goto :stock_word
:stock_fault
if defined STOCK_FAULT (echo Unexpected stock firmware build argument: a second fault word, %WORD% & exit /b 1)
set "STOCK_FAULT=%FAULT%"
goto :stock_word
:stock_smp2
call :stock_switch smp 2 || exit /b 1
goto :stock_word
:stock_smp_fault
if defined STOCK_SMP_FAULT (echo Unexpected stock firmware build argument: a second fault word, %WORD% & exit /b 1)
set "STOCK_SMP_FAULT=%SMP_FAULT%"
set "STOCK_SMP_FAULT_MODE=%SMP_FAULT_MODE%"
goto :stock_word
:stock_probe
if defined STOCK_PROBE (echo Unexpected stock firmware build argument: a second probe word, %WORD% & exit /b 1)
set "STOCK_PROBE=%WORD%"
set "STOCK_PROBE_MODE=%PROBE_MODE%"
goto :stock_word
:stock_observe
if defined STOCK_OBSERVE (echo Unexpected stock firmware build argument: a second observation word, %WORD% & exit /b 1)
set "STOCK_OBSERVE=1"
goto :stock_word
:stock_resolve
if defined HV_STOCK_SMP if not "%HV_STOCK_SMP%"=="0" if not "%HV_STOCK_SMP%"=="1" if not "%HV_STOCK_SMP%"=="2" (echo HV_STOCK_SMP must be unset, 0, 1 or 2. & exit /b 1)
if "%HV_STOCK_SMP%"=="0" (call :stock_switch smp 0 || exit /b 1)
if "%HV_STOCK_SMP%"=="1" (call :stock_switch smp 1 || exit /b 1)
if "%HV_STOCK_SMP%"=="2" (call :stock_switch smp 2 || exit /b 1)
rem Modes 1 to 3 are event fixtures, 4, 5 and 7 to 11 the multiprocessor
rem fixture, which is HV_SMP_FIXTURE 1 to 7, and 6 the stress guest,
rem HV_SMP_STRESS 1: these need the multiprocessor board.
set "SMP_GUEST="
if "%STOCK_FIXTURE_MODE%"=="4" set "SMP_GUEST=1"
if "%STOCK_FIXTURE_MODE%"=="5" set "SMP_GUEST=2"
if "%STOCK_FIXTURE_MODE%"=="6" set "SMP_GUEST=stress"
if "%STOCK_FIXTURE_MODE%"=="7" set "SMP_GUEST=3"
if "%STOCK_FIXTURE_MODE%"=="8" set "SMP_GUEST=4"
if "%STOCK_FIXTURE_MODE%"=="9" set "SMP_GUEST=5"
if "%STOCK_FIXTURE_MODE%"=="10" set "SMP_GUEST=6"
if "%STOCK_FIXTURE_MODE%"=="11" set "SMP_GUEST=7"
rem HV_STOCK_SMP where no word names it. NAME_smp is the value that the name of
rem the image leaves out.
set "DEF_smp=2"
if defined STOCK_FIXTURE set "DEF_smp=0"
if defined STOCK_PROBE set "DEF_smp=0"
if defined STOCK_FAULT if not "%STOCK_FAULT%"=="clock-fault-cross" set "DEF_smp=0"
if defined SMP_GUEST set "DEF_smp=2"
if defined STOCK_OBSERVE set "DEF_smp=2"
if not defined SW_smp set "SW_smp=%DEF_smp%"
set "NAME_smp=0"
if not defined STOCK_FIXTURE if not defined STOCK_PROBE if not defined STOCK_FAULT if not defined STOCK_OBSERVE set "NAME_smp=2"
rem The same rule is HV_FORCED_EXIT_DEFAULT in hv_config.h, for the DEF field.
set "DEF_forced-exit=1"
if defined STOCK_FIXTURE set "DEF_forced-exit=0"
if defined STOCK_PROBE set "DEF_forced-exit=0"
if defined STOCK_OBSERVE set "DEF_forced-exit=0"
if not defined SW_forced-exit set "SW_forced-exit=%DEF_forced-exit%"
if not defined SW_wire set "SW_wire=1"
if "%SMP_GUEST%%SW_wire%"=="stress0" (echo The smp-stress guest needs the diagnostic wire. & exit /b 1)
if defined SMP_GUEST if not "%SW_smp%"=="2" (echo The %STOCK_FIXTURE% guest is built with HV_STOCK_SMP = 2 only. & exit /b 1)
if defined STOCK_FIXTURE if not defined SMP_GUEST if not "%SW_smp%"=="0" (echo A fixture guest is not built with per-processor bring-up. & exit /b 1)
set "FAULT_NAME=clock"
if "%STOCK_FAULT%"=="disk-lost" set "FAULT_NAME=disk"
if "%STOCK_FAULT%"=="dxe-core-changed" set "FAULT_NAME=DXE core"
if defined STOCK_FAULT if defined STOCK_FIXTURE (echo The %FAULT_NAME% fault is not built with a fixture guest. & exit /b 1)
if defined STOCK_FAULT if not "%STOCK_FAULT%"=="clock-fault-cross" if not "%SW_smp%"=="0" (echo The %FAULT_NAME% fault is not built with per-processor bring-up. & exit /b 1)
if "%STOCK_FAULT%"=="clock-fault-cross" if not "%SW_smp%"=="2" (echo The clock-fault-cross image is built with HV_STOCK_SMP = 2 only. & exit /b 1)
if "%STOCK_SMP_FAULT_MODE%"=="4" if not "%STOCK_FIXTURE_MODE%"=="6" (echo The %STOCK_SMP_FAULT% fault is built with the smp-stress guest only. & exit /b 1)
if "%STOCK_SMP_FAULT_MODE%"=="5" if not "%STOCK_FIXTURE_MODE%"=="6" (echo The %STOCK_SMP_FAULT% fault is built with the smp-stress guest only. & exit /b 1)
if "%STOCK_SMP_FAULT_MODE%"=="6" if not "%STOCK_FIXTURE_MODE%"=="6" (echo The %STOCK_SMP_FAULT% fault is built with the smp-stress guest only. & exit /b 1)
if "%STOCK_SMP_FAULT_MODE%"=="reg" if not "%STOCK_FIXTURE_MODE%"=="1" if not "%STOCK_FIXTURE_MODE%"=="4" (echo The %STOCK_SMP_FAULT% fault is built with the event-fixture or smp-fixture guest only. & exit /b 1)
if defined STOCK_SMP_FAULT if not "%STOCK_SMP_FAULT_MODE%"=="reg" if not "%STOCK_FIXTURE_MODE%"=="4" if not "%STOCK_FIXTURE_MODE%"=="6" (echo The %STOCK_SMP_FAULT% fault is built with the smp-fixture or smp-stress guest only. & exit /b 1)
if defined STOCK_OBSERVE if not "%STOCK_MODE%"=="debug" (echo The apstart-observe image is built with debug only. & exit /b 1)
if defined STOCK_OBSERVE if not "%SW_smp%"=="2" (echo The apstart-observe image is built with HV_STOCK_SMP = 2 only. & exit /b 1)
if defined STOCK_OBSERVE if defined STOCK_FIXTURE (echo The apstart-observe image is not built with a fixture guest. & exit /b 1)
if defined STOCK_OBSERVE if defined STOCK_FAULT (echo The apstart-observe image is not built with a fault word. & exit /b 1)
if defined STOCK_OBSERVE if "%SW_forced-exit%"=="1" (echo The apstart-observe image is not built with the forced exit. & exit /b 1)
set "PROBE_NAME=TSC probe"
set "PROBE_DEFINE=HV_TSC_PROBE"
set "PROBE_ASM=tsc_probe_guest"
if defined STOCK_PROBE if /i "%STOCK_PROBE:~0,12%"=="fexit-events" (
  set "PROBE_NAME=forced-exit guest"
  set "PROBE_DEFINE=HV_FEXIT_EVENTS"
  set "PROBE_ASM=fexit_guest"
)
if defined STOCK_PROBE if /i "%STOCK_PROBE:~0,13%"=="reset-fixture" (
  set "PROBE_NAME=reset fixture"
  set "PROBE_DEFINE=HV_RESET_FIXTURE"
  set "PROBE_ASM=reset_guest"
)
if defined STOCK_PROBE if /i "%STOCK_PROBE:~0,11%"=="breakpoints" (
  set "PROBE_NAME=breakpoint guest"
  set "PROBE_DEFINE=HV_BREAKPOINTS"
  set "PROBE_ASM=breakpoint_guest"
)
if defined STOCK_PROBE if defined STOCK_FIXTURE (echo The %PROBE_NAME% is not built with a fixture guest. & exit /b 1)
if defined STOCK_PROBE if defined STOCK_FAULT (echo The %PROBE_NAME% is not built with a fault word. & exit /b 1)
if not "%PROBE_DEFINE%"=="HV_TSC_PROBE" if not "%SW_smp%"=="0" (echo The %PROBE_NAME% is not built with per-processor bring-up. & exit /b 1)
if defined STOCK_PROBE if "%SW_smp%"=="2" (echo The %PROBE_NAME% is not built with HV_STOCK_SMP = 2. & exit /b 1)
set "STOCK_DEBUG=0"
if "%STOCK_MODE%"=="debug" set "STOCK_DEBUG=1"
if "%STOCK_DEBUG%"=="0" set "OPT=/O2"
for %%c in (%STOCK_COMPONENTS%) do set "DEF_%%c=%STOCK_DEBUG%"
if "%STOCK_MODE%"=="bench" set "DEF_profile=1"
for %%c in (%STOCK_COMPONENTS%) do if not defined SW_%%c call set "SW_%%c=%%DEF_%%c%%"
rem Name the configuration: release and bench differ in the profile only.
set "STOCK_TAG=debug"
if "%STOCK_DEBUG%"=="0" set "STOCK_TAG=release"
if "%STOCK_DEBUG%"=="0" set "DEF_profile=0"
if "%STOCK_DEBUG%%SW_profile%"=="01" set "STOCK_TAG=bench"
if "%STOCK_DEBUG%%SW_profile%"=="01" set "DEF_profile=1"
for %%c in (%STOCK_COMPONENTS%) do call :stock_name %%c
set "STOCK_FLAGS=/DHV_BUILD_DEBUG=%STOCK_DEBUG% /DHV_CFG_OPT=%OPT:~2% /DHV_DBG_NPT=%SW_npt% /DHV_DBG_EVENT=%SW_event% /DHV_DBG_CPU=%SW_cpu% /DHV_DBG_FWCFG=%SW_fwcfg% /DHV_DBG_DISK=%SW_disk% /DHV_DBG_BOOT=%SW_boot% /DHV_DBG_COUNTERS=%SW_counters% /DHV_WITH_EXIT_PROFILE=%SW_profile%"
if defined STOCK_FIXTURE if not defined SMP_GUEST (
  set "STOCK_TAG=%STOCK_TAG%-%STOCK_FIXTURE%"
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_EVENT_FIXTURE=%STOCK_FIXTURE_MODE%"
  set "STOCK_EXTRA_ASM=%STOCK_EXTRA_ASM% event_guest"
)
if defined SMP_GUEST if not "%SMP_GUEST%"=="stress" (
  set "STOCK_TAG=%STOCK_TAG%-%STOCK_FIXTURE%"
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_SMP_FIXTURE=%SMP_GUEST%"
  set "STOCK_EXTRA_ASM=%STOCK_EXTRA_ASM% smp_guest"
)
if "%SMP_GUEST%"=="stress" (
  set "STOCK_TAG=%STOCK_TAG%-%STOCK_FIXTURE%"
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_SMP_STRESS=1"
  set "STOCK_EXTRA_ASM=%STOCK_EXTRA_ASM% smp_stress_guest"
)
if "%SMP_GUEST%"=="2" set "EXTRA_ASM_FLAGS=/DSMP_FIXTURE_ABSENT"
if "%SMP_GUEST%"=="7" set "EXTRA_ASM_FLAGS=/DSMP_FIXTURE_STORM"
set "SMP_FAULT_FLAG=/DHV_FAULT_SMP=%STOCK_SMP_FAULT_MODE%"
if "%STOCK_SMP_FAULT_MODE%"=="reg" set "SMP_FAULT_FLAG=/DHV_FAULT_REG=1"
if defined STOCK_SMP_FAULT (
  set "STOCK_TAG=%STOCK_TAG%-%STOCK_SMP_FAULT%"
  set "STOCK_FLAGS=%STOCK_FLAGS% %SMP_FAULT_FLAG%"
)
if "%STOCK_FAULT%"=="clock-fault" (
  set "STOCK_TAG=%STOCK_TAG%-clock-fault"
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_FAULT_CLOCK=1"
)
if "%STOCK_FAULT%"=="clock-fault-cross" (
  set "STOCK_TAG=%STOCK_TAG%-clock-fault-cross"
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_FAULT_CLOCK=2"
)
if "%STOCK_FAULT%"=="disk-lost" (
  set "STOCK_TAG=%STOCK_TAG%-disk-lost"
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_FAULT_DISK=1"
)
if "%STOCK_FAULT%"=="dxe-core-changed" (
  set "STOCK_TAG=%STOCK_TAG%-dxe-core-changed"
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_FAULT_DXE_CORE=1"
)
if defined STOCK_PROBE (
  set "STOCK_TAG=%STOCK_TAG%-%STOCK_PROBE%"
  set "STOCK_FLAGS=%STOCK_FLAGS% /D%PROBE_DEFINE%=%STOCK_PROBE_MODE%"
  set "STOCK_EXTRA_ASM= %PROBE_ASM%"
)
if defined STOCK_OBSERVE (
  set "STOCK_TAG=%STOCK_TAG%-apstart-observe"
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_APSTART_OBSERVE=1"
)
if not "%SW_smp%"=="%NAME_smp%" set "STOCK_TAG=%STOCK_TAG%-smp%SW_smp%"
if "%SW_smp%"=="1" (
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_STOCK_SMP=1"
  set "STOCK_EXTRA_ASM=%STOCK_EXTRA_ASM% stock_ap_entry"
)
if "%SW_smp%"=="2" (
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_STOCK_SMP=2"
  set "STOCK_EXTRA_ASM=%STOCK_EXTRA_ASM% stock_ap_entry stock_kick"
)
if "%SW_wire%"=="0" (
  set "STOCK_TAG=%STOCK_TAG%-wire-off"
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_WIRE=0"
)
if "%SW_forced-exit%%DEF_forced-exit%"=="10" set "STOCK_TAG=%STOCK_TAG%-forced-exit"
if "%SW_forced-exit%%DEF_forced-exit%"=="01" set "STOCK_TAG=%STOCK_TAG%-forced-exit-off"
rem Appended: the fixture, probe and smp lines above assign STOCK_EXTRA_ASM.
if "%SW_forced-exit%"=="1" (
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_FORCED_EXIT=1"
  set "STOCK_EXTRA_ASM=%STOCK_EXTRA_ASM% stock_forced_exit"
)
if "%SW_disk-cache%"=="1" (
  set "STOCK_TAG=%STOCK_TAG%-disk-cache"
  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_DISK_CACHE=1"
)
rem Two parts of smp_guest.asm need a board that ends a guest run by itself. The absent and storm guests lack them.
if "%SW_forced-exit%"=="1" if defined SMP_GUEST if not "%SMP_GUEST%"=="2" if not "%SMP_GUEST%"=="7" if not "%SMP_GUEST%"=="stress" set "EXTRA_ASM_FLAGS=/DSMP_FIXTURE_FEXIT"
exit /b 0
rem %1 = component, smp, wire, forced-exit or disk-cache, %2 = 0 or 1 as the command line asks for it.
:stock_switch
call set "ASKED=%%SW_%1%%"
if defined ASKED if not "%ASKED%"=="%2" (echo Contradictory stock firmware build arguments for %1. & exit /b 1)
set "SW_%1=%2"
exit /b 0
rem %1 = component: append its deviation from the named defaults to STOCK_TAG.
:stock_name
call set "CHOSEN=%%SW_%1%%"
call set "NAMED=%%DEF_%1%%"
if "%CHOSEN%"=="%NAMED%" exit /b 0
if "%CHOSEN%"=="1" (set "STOCK_TAG=%STOCK_TAG%-%1-on") else (set "STOCK_TAG=%STOCK_TAG%-%1-off")
exit /b 0
