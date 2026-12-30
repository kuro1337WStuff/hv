/** @file Build configuration of the stock board (`build.cmd l1-stock-uefi`):
 * which diagnostic components are compiled into an image.
 *
 * One define per component, each 0 or 1. HV_BUILD_DEBUG only chooses the
 * defaults; every define can be set on its own on the compiler command
 * line, which is what `firmware\build.cmd` does (its `+name` / `-name`
 * arguments). With nothing defined everything is on: a host test that
 * includes a firmware header alone sees every line the debug image prints.
 *
 * | define                | build.cmd | switches                                                  |
 * |-----------------------|-----------|-----------------------------------------------------------|
 * | HV_DBG_NPT            | npt       | nested paging observations: shadow, PEI and DXE           |
 * |                       |           | admission, operand walks, classifier retries              |
 * | HV_DBG_EVENT          | event     | event delivery, xAPIC, HLT and exception observations     |
 * | HV_DBG_CPU            | cpu       | accepted same-value MSR writes; markers of injected #UD   |
 * |                       |           | and #GP and of CPUID leaves answered with zero; each MSR  |
 * |                       |           | refused for the first time; the run loop's exit trace;    |
 * |                       |           | the admitted intercept vector 5                           |
 * | HV_DBG_FWCFG          | fwcfg     | fw_cfg selection, ramfb and scanout, the port trace       |
 * | HV_DBG_DISK           | disk      | outer disk and NVMe discovery, with its probe reads       |
 * | HV_DBG_BOOT           | boot      | once-per-boot receipts: nested page table plan, SMP       |
 * |                       |           | roster, the CPUID of the machine and of the guest         |
 * | HV_DBG_COUNTERS       | counters  | per-run IOIO / NPF / retired-instruction counters         |
 * | HV_WITH_EXIT_PROFILE  | profile   | exit-cost profile (stock_exit_profile.h)                  |
 *
 * Release selects no components. Bench is release with just the exit
 * profile enabled; both have HV_BUILD_DEBUG=0.
 *
 * HV_FAULT_CLOCK (build.cmd word `clock-fault`) is not a component. It is a
 * test fixture that changes what the guest reads: the image hands a guest
 * that reads the TSC in a tight loop at CPL 3 one value below the one
 * before it (stock_clock_fault.h). It has no MASK bit and HV_BUILD_DEBUG
 * does not select it: it is 0 unless the build sets it, also with nothing
 * defined. With 0 the image holds no code, no state and no string of it. With 2
 * (`clock-fault-cross`, HV_STOCK_SMP = 2 only) the TSC that programs read on
 * vCPU 1 is behind that of the other vCPUs instead.
 *
 * HV_FAULT_DISK (build.cmd word `disk-lost`) is the second such fixture: the
 * first disk command issued after the board starts to run is never handed to
 * the device, so the image must stop with DISK TIMEOUT (outer_nvme.h). The
 * same rules hold: no MASK bit, 0 unless the build sets it, no code and no
 * state with 0. It has no string of its own.
 *
 * HV_FAULT_DXE_CORE (build.cmd word `dxe-core-changed`) is the third: one
 * code byte of the loaded DXE core is changed before its content is compared,
 * so the image must stop with DXE CORE CONTENT (stock_pei_admit.h). The rules
 * of HV_FAULT_DISK hold. No two of the three are built together.
 *
 * HV_FORCED_EXIT (build.cmd words `+forced-exit`, `-forced-exit`) is not a
 * component either: it changes what the board does (stock_forced_exit.h). Of
 * its HV:FEXIT lines SETUP and ON belong to `boot`, and N, SAMERIP=<number>
 * and TOTAL to `counters`. The others report that something is wrong, and no
 * component gates them.
 * HV_BUILD_DEBUG does not select it: build.cmd sets it for the images named at
 * HV_FORCED_EXIT_DEFAULT below, and it is 0 with nothing defined. With 0 the
 * image holds no code, no object and no string of it.
 * HV_SMP_FIXTURE (build.cmd words `smp-fixture` = 1, `smp-fixture-absent` =
 * 2) puts vCPU 0 of the multiprocessor board (HV_STOCK_SMP = 2) into a
 * fixture guest (smp_fixture.h), HV_SMP_STRESS (`smp-stress`) into the stress
 * guest (smp_stress.h). HV_FAULT_SMP (build.cmd words `nokick` = 1,
 * `editlive` = 2, `noflush` = 3, with HV_SMP_FIXTURE = 1 or HV_SMP_STRESS only)
 * makes the board break one step of its nested-table protocol, so that it must
 * stop by name. With HV_SMP_STRESS only, 4 (`dropevent`) makes the board lose an
 * injected event when a kick is outstanding, 5 (`keepvector`) keep a requested
 * interrupt across an INIT, and 6 (`nearflush`) flush only one other vCPU after a
 * change of the nested table. The guest has to name 4 and 5; it names 6 on the
 * replay, but passed on VMware nested SVM (lab/README.md). All are 0 or absent
 * unless the build sets them, and none has a MASK bit.
 *
 * HV_SMP_FIXTURE = 3, 4, 5 and 6 (`apstart-high`, `apstart-pages`,
 * `apstart-io`, `apstart-real`) are negative images of the owner that admits
 * a started vCPU's first pages (stock_apstart.h): the guest of 1, whose last
 * part starts vCPU 1 on pages the unchanged board must refuse by name.
 *
 * HV_FAULT_REG (build.cmd word `wrongfault`, with HV_EVENT_FIXTURE = 1 or
 * HV_SMP_FIXTURE = 1 only) is a negative image of the faults the board injects
 * for a refused register access. It gives three wrong answers: a refused write
 * of EFER keeps the SCE bit it carries and a refused write of APIC_BASE raises
 * nothing (both stock_exit_msr), and an exception in real mode gets an error
 * code (stock_event_exception). The event fixture's guest has to name the first
 * two, the multiprocessor fixture's the third. Both writes are WRMSR because the
 * checks of a value come after that intercept (AMD APM vol. 2 section 15.11, p.
 * 1003): no processor and no outer hypervisor can raise the fault in the
 * board's place. An error code in real mode is an event that is impossible for
 * the mode: by the manual VMRUN may refuse it (section 15.20, p. 1016), and the
 * image then stops with INVALID VMCB in place of the guest's line. 0 unless the
 * build sets it; with 0 the image holds no code of it. It has no string of its
 * own.
 *
 * HV_APSTART_OBSERVE (build.cmd word `apstart-observe`) is the observation
 * image of the start of the other processors (stock_apstart.h): the board that
 * starts at the reset vector, with HV_STOCK_SMP = 2, prints every step a
 * started vCPU takes before 64-bit mode, serves its port accesses and counts
 * its pages and writes without a limit. It is no production board: the FIX
 * field marks it, it needs HV_BUILD_DEBUG = 1, and it has no MASK bit. 0 unless
 * the build sets it; with 0 the image holds no code, no state and no string of
 * it.
 *
 * Never switched: stop lines (`HV:STOCK:STOP`, `HV:STOCK:FAIL`, `HV:NPF`,
 * `HV:UNH`, `HV:IOFAIL`, `HV:CC`, `HV:XSTATE`, `HV:NPT:REFUSED`,
 * `HV:FWIMAGE:REFUSED`, `HV:MEMTYPE:REFUSED`, and `HV:REPEXE`, which a board
 * with several virtual processors never prints), `HV:FWIMAGE:VOID`,
 * `HV:NPT:LOOP`, which only such a board prints and which is no stop,
 * `HV:SMP:LEFTOUT` (a processor of the machine runs no vCPU), the disk
 * lines `HV:NVME:LOST`, `HV:NVME:SLOW`, `HV:NVME:ERROR`,
 * `HV:NVME:FLUSHERROR` and `HV:NVME:FORMAT`, `HV:STOCK:RUN` and the
 * configuration line `HV:CFG`; and the wire receipt `HV:WIRE`, except with
 * HV_WIRE = 0. Evidence and the bench's completion and stop rules depend on
 * them.
 *
 * Nor is `HV:RTC:NODATE`, printed when the machine's clock chip gives no date
 * (stock_uefi.h: stock_rtc_take_date), nor, with HV_GUEST_RESET, the lines
 * `HV:STOCK:BOOTCURRENT`, `HV:STOCK:FIRMWARE`, `HV:STOCK:RESET` and
 * `HV:STOCK:POWEROFF` (stock_machine_end.h).
 *
 * A component that is off leaves no code and no string in the image: its
 * HV_LOG_<NAME>() body is removed by the preprocessor, at any optimisation
 * level. Rules for a body:
 *  - statements only, executed in a block of their own; a local that only
 *    the body uses is declared inside it, or the off build has an unused
 *    variable;
 *  - the macro expands to a plain block followed by the caller's `;`, so it
 *    cannot stand between `if (c)` and `else` without braces (a compile
 *    error, not a silent change), and `break` / `continue` in a body act
 *    on the caller's loop. It is not `do { } while (0)` on purpose: with a
 *    loop or an `if` around the body the compiler lays out read-only data
 *    in another order, and the debug image stops being byte-identical to
 *    the same source without the macros;
 *  - no preprocessor directive inside the parentheses;
 *  - no effect the board depends on: the image must behave the same with
 *    the body removed.
 * lab/tests/stock_image_strings_test.py holds the table of `HV:` families
 * per component and checks an image against it.
 *
 * No dependency: usable before any other header and from host tests. */
#ifndef HV_CONFIG_H
#define HV_CONFIG_H

#ifndef HV_BUILD_DEBUG
#define HV_BUILD_DEBUG 1
#endif

#ifndef HV_DBG_NPT
#define HV_DBG_NPT HV_BUILD_DEBUG
#endif
#ifndef HV_DBG_EVENT
#define HV_DBG_EVENT HV_BUILD_DEBUG
#endif
#ifndef HV_DBG_CPU
#define HV_DBG_CPU HV_BUILD_DEBUG
#endif
#ifndef HV_DBG_FWCFG
#define HV_DBG_FWCFG HV_BUILD_DEBUG
#endif
#ifndef HV_DBG_DISK
#define HV_DBG_DISK HV_BUILD_DEBUG
#endif
#ifndef HV_DBG_BOOT
#define HV_DBG_BOOT HV_BUILD_DEBUG
#endif
#ifndef HV_DBG_COUNTERS
#define HV_DBG_COUNTERS HV_BUILD_DEBUG
#endif
#ifndef HV_WITH_EXIT_PROFILE
#define HV_WITH_EXIT_PROFILE HV_BUILD_DEBUG
#endif

#if (HV_BUILD_DEBUG | HV_DBG_NPT | HV_DBG_EVENT | HV_DBG_CPU | HV_DBG_FWCFG | HV_DBG_DISK | \
     HV_DBG_BOOT | HV_DBG_COUNTERS | HV_WITH_EXIT_PROFILE) & ~1
#error hv_config.h: HV_BUILD_DEBUG, every HV_DBG_ switch and HV_WITH_EXIT_PROFILE are 0 or 1
#endif

/** 1 only in the clock-fault image: `stock_handle_rdtsc` (stock_uefi.h)
 * passes every RDTSC value through `stock_clock_fault_tsc`. 2 only in the
 * clock-fault-cross image, where it is `stock_clock_lag_tsc`. 0 in every
 * other image. A fixture guest replaces the guest that starts at the reset
 * vector, the one the fault is for: the two are not built together. */
#ifndef HV_FAULT_CLOCK
#define HV_FAULT_CLOCK 0
#endif
#if HV_FAULT_CLOCK < 0 || HV_FAULT_CLOCK > 2
#error hv_config.h: HV_FAULT_CLOCK is 0, 1 or 2
#endif
#if HV_FAULT_CLOCK == 2 && (!defined(HV_STOCK_SMP) || HV_STOCK_SMP != 2)
#error hv_config.h: HV_FAULT_CLOCK = 2 is built with HV_STOCK_SMP = 2 only
#endif
#if HV_FAULT_CLOCK && defined(HV_EVENT_FIXTURE)
#error hv_config.h: HV_FAULT_CLOCK is not built together with HV_EVENT_FIXTURE
#endif

/** 1 in the tsc-probe image, 2 in its negative, 0 in every other image
 * (stock_tsc_probe.h): the board's one vCPU starts in tsc_probe_guest.asm.
 * It is a guest of its own, so it is not built together with a fixture guest
 * or a fault word; with HV_STOCK_SMP = 1 it also measures every processor's
 * TSC against the first's. It is not built with HV_STOCK_SMP = 2, where the
 * other processors enter the run loop instead of answering it. */
#ifndef HV_TSC_PROBE
#define HV_TSC_PROBE 0
#endif
#if HV_TSC_PROBE < 0 || HV_TSC_PROBE > 2
#error hv_config.h: HV_TSC_PROBE is 0, 1 or 2
#endif
#if HV_TSC_PROBE && defined(HV_STOCK_SMP) && HV_STOCK_SMP >= 2
#error hv_config.h: HV_TSC_PROBE is not built with HV_STOCK_SMP = 2
#endif
#if HV_TSC_PROBE && (defined(HV_EVENT_FIXTURE) || HV_FAULT_CLOCK)
#error hv_config.h: HV_TSC_PROBE is not built together with HV_EVENT_FIXTURE or a fault
#endif

/** 1 in the fexit-events image, 2 in its negative, 3 in fexit-events-lost, 0 in
 * every other image (fexit_fixture.h): the board's one vCPU starts in
 * fexit_guest.asm, whose timer ticks meet events, single steps, interrupt
 * shadows and a raised TPR; with 3 the board's own timer is dead.
 * A guest of its own for one processor: not built together with another guest,
 * a fault word or per-processor bring-up. */
#ifndef HV_FEXIT_EVENTS
#define HV_FEXIT_EVENTS 0
#endif
#if HV_FEXIT_EVENTS < 0 || HV_FEXIT_EVENTS > 3
#error hv_config.h: HV_FEXIT_EVENTS is 0 to 3
#endif
#if HV_FEXIT_EVENTS && defined(HV_STOCK_SMP) && HV_STOCK_SMP >= 1
#error hv_config.h: HV_FEXIT_EVENTS is not built with HV_STOCK_SMP = 1 or 2
#endif
#if HV_FEXIT_EVENTS && (defined(HV_EVENT_FIXTURE) || HV_FAULT_CLOCK || HV_TSC_PROBE)
#error hv_config.h: HV_FEXIT_EVENTS is not built together with another guest or a fault
#endif

/** 1 only in the disk-lost image: the board owner arms `onvme_fault_armed`
 * (outer_nvme.h) when the board starts, and the next disk command gets no
 * doorbell. 0 in every other image. */
#ifndef HV_FAULT_DISK
#define HV_FAULT_DISK 0
#endif
#if HV_FAULT_DISK != 0 && HV_FAULT_DISK != 1
#error hv_config.h: HV_FAULT_DISK is 0 or 1
#endif
#if HV_FAULT_DISK && defined(HV_EVENT_FIXTURE)
#error hv_config.h: HV_FAULT_DISK is not built together with HV_EVENT_FIXTURE
#endif
#if HV_FAULT_DISK && HV_FAULT_CLOCK
#error hv_config.h: HV_FAULT_DISK is not built together with HV_FAULT_CLOCK
#endif
#if HV_FAULT_DISK && HV_TSC_PROBE
#error hv_config.h: HV_TSC_PROBE is not built together with HV_EVENT_FIXTURE or a fault
#endif
#if HV_FAULT_DISK && HV_FEXIT_EVENTS
#error hv_config.h: HV_FEXIT_EVENTS is not built together with another guest or a fault
#endif

/** 0 only in an image built with the word `-wire`: the board has no diagnostic
 * wire (stock_hypercall.h). A request is then the CPUID it is written as, and
 * the image holds no code and no string of the wire. A product image is built
 * so: the wire answers every program of the guest and gives the board away.
 * Its MASK bit is HvCfgNoWire, set when the wire is absent; DEF never has it.
 * An in-place image with 0 takes no orders from its guest (ip_orders.h). It has
 * hidden breakpoints only with HV_IP_ORDERS, whose orders come by the serial
 * port, and else nothing of ip_breakpoint.h (HV_SITES). */
#ifndef HV_WIRE
#define HV_WIRE 1
#endif
#if HV_WIRE != 0 && HV_WIRE != 1
#error hv_config.h: HV_WIRE is 0 or 1
#endif
#if !HV_WIRE && defined(HV_SMP_STRESS) && HV_SMP_STRESS
#error hv_config.h: HV_SMP_STRESS needs HV_WIRE = 1, its guest reads the exit count
#endif

/** 1: the board ends a guest's run when its next emulated timer is due, by
 * arming the processor's own local APIC timer and taking it as #VMEXIT(INTR)
 * (stock_forced_exit.h). Its bit in MASK and DEF is HvCfgForcedExit. The
 * default is in build.cmd (HV_FORCED_EXIT_DEFAULT); a compilation without it,
 * a host test, has to ask. It combines with every preset, component, event
 * fixture guest, probe and fault word and with HV_STOCK_SMP = 1 and 2, but not
 * with HV_APSTART_OBSERVE. With 2 every processor that runs a vCPU has a timer
 * of its own. */
#ifndef HV_FORCED_EXIT
#define HV_FORCED_EXIT 0
#endif
#if HV_FORCED_EXIT != 0 && HV_FORCED_EXIT != 1
#error hv_config.h: HV_FORCED_EXIT is 0 or 1
#endif

/** 1 only in an image built with the word `+disk-cache`: the board treats the
 * outer drive as one with a volatile write cache whatever the drive says
 * (outer_nvme.h: onvme_has_cache), so the guest is told of a cache and its
 * flushes reach the drive. For a machine whose drive has none: it shows the way
 * of a flush, not that data is safe. `HV:NVME:INIT` keeps the drive's own VWC.
 * Its MASK bit is HvCfgDiskCache; DEF never has it. It combines with every other
 * word. */
#ifndef HV_DISK_CACHE
#define HV_DISK_CACHE 0
#endif
#if HV_DISK_CACHE != 0 && HV_DISK_CACHE != 1
#error hv_config.h: HV_DISK_CACHE is 0 or 1
#endif

/** 1 only in the dxe-core-changed image: stock_firmware_judge
 * (stock_pei_admit.h) changes one code byte of the DXE core before it compares
 * the content. 0 in every other image. */
#ifndef HV_FAULT_DXE_CORE
#define HV_FAULT_DXE_CORE 0
#endif
#if HV_FAULT_DXE_CORE != 0 && HV_FAULT_DXE_CORE != 1
#error hv_config.h: HV_FAULT_DXE_CORE is 0 or 1
#endif
#if HV_FAULT_DXE_CORE && defined(HV_EVENT_FIXTURE)
#error hv_config.h: HV_FAULT_DXE_CORE is not built together with HV_EVENT_FIXTURE
#endif
#if HV_FAULT_DXE_CORE && (HV_FAULT_CLOCK || HV_FAULT_DISK)
#error hv_config.h: HV_FAULT_DXE_CORE is not built together with another fault
#endif
#if HV_FAULT_DXE_CORE && HV_FEXIT_EVENTS
#error hv_config.h: HV_FEXIT_EVENTS is not built together with another guest or a fault
#endif
#if HV_FAULT_DXE_CORE && HV_TSC_PROBE
#error hv_config.h: HV_TSC_PROBE is not built together with HV_EVENT_FIXTURE or a fault
#endif

/** Defined only in the multiprocessor fixture images: 1 the guest, 2 its
 * absent-processor variant, 3 to 6 the four whose start pages must be refused,
 * 7 the #DB storm (the guest differs, the board does not; SF_MODE_ in
 * smp_fixture.h). */
#ifdef HV_SMP_FIXTURE
#if HV_SMP_FIXTURE < 1 || HV_SMP_FIXTURE > 7
#error hv_config.h: HV_SMP_FIXTURE is 1 to 7
#endif
#if !defined(HV_STOCK_SMP) || HV_STOCK_SMP != 2
#error hv_config.h: HV_SMP_FIXTURE is built with HV_STOCK_SMP = 2 only
#endif
#ifdef HV_EVENT_FIXTURE
#error hv_config.h: HV_SMP_FIXTURE is not built together with HV_EVENT_FIXTURE
#endif
#if HV_FAULT_CLOCK || HV_FAULT_DISK || HV_FAULT_DXE_CORE
#error hv_config.h: HV_SMP_FIXTURE is not built together with a fault of the one-processor board
#endif
#endif

/** 1 only in the images of the stress guest for several vCPUs. */
#ifndef HV_SMP_STRESS
#define HV_SMP_STRESS 0
#endif
#if HV_SMP_STRESS != 0 && HV_SMP_STRESS != 1
#error hv_config.h: HV_SMP_STRESS is 0 or 1
#endif
#if HV_SMP_STRESS && (!defined(HV_STOCK_SMP) || HV_STOCK_SMP != 2)
#error hv_config.h: HV_SMP_STRESS is built with HV_STOCK_SMP = 2 only
#endif
#if HV_SMP_STRESS && (defined(HV_SMP_FIXTURE) || defined(HV_EVENT_FIXTURE) || HV_FAULT_CLOCK || HV_FAULT_DISK || HV_FAULT_DXE_CORE)
#error hv_config.h: HV_SMP_STRESS is not built together with another guest or a fault of the one-processor board
#endif

/** Non-zero only in a negative image of a board with several vCPUs. Of the
 * nested-table protocol: 1 a table change kicks nobody, 2 it edits while a
 * processor is in the guest, 3 an entry misses the flush another vCPU's change
 * asked for. Of the events: 4 an injected exception or NMI is lost when a kick
 * is outstanding at the entry. Of the start: 5 an INIT leaves the interrupt
 * requests as they are (stock_vcpu_start.h). Of the table again: 6 only the vCPU
 * behind the one that changed it flushes, and the board's own check is blind to
 * it. The run loop has the others (stock_uefi.h); another value or another guest
 * is refused below. */
#ifndef HV_FAULT_SMP
#define HV_FAULT_SMP 0
#endif
#if HV_FAULT_SMP < 0 || HV_FAULT_SMP > 6
#error hv_config.h: HV_FAULT_SMP is 0 to 6
#endif
#if HV_FAULT_SMP >= 4 && !HV_SMP_STRESS
#error hv_config.h: HV_FAULT_SMP = 4 to 6 is built with the guest HV_SMP_STRESS only
#endif
#if HV_FAULT_SMP && !HV_SMP_STRESS && (!defined(HV_SMP_FIXTURE) || HV_SMP_FIXTURE != 1)
#error hv_config.h: HV_FAULT_SMP is built with the guest HV_SMP_FIXTURE = 1 or HV_SMP_STRESS only
#endif

/** 1 in the breakpoints image, 2 in its negative, whose
 * stock_breakpoint_hits() finds nothing (stock_breakpoint.h), 0 in every other
 * image: the board's one vCPU starts in breakpoint_guest.asm. */
#ifndef HV_BREAKPOINTS
#define HV_BREAKPOINTS 0
#endif
#if HV_BREAKPOINTS < 0 || HV_BREAKPOINTS > 2
#error hv_config.h: HV_BREAKPOINTS is 0, 1 or 2
#endif
#if HV_BREAKPOINTS && defined(HV_STOCK_SMP) && HV_STOCK_SMP >= 1
#error hv_config.h: HV_BREAKPOINTS is not built with HV_STOCK_SMP = 1 or 2
#endif
#if HV_BREAKPOINTS && (defined(HV_EVENT_FIXTURE) || HV_TSC_PROBE || HV_FEXIT_EVENTS || HV_FAULT_CLOCK || HV_FAULT_DISK || HV_FAULT_DXE_CORE)
#error hv_config.h: HV_BREAKPOINTS is not built together with another guest or a fault
#endif
/** 1 only in the two `wrongfault` images: three wrong answers to a refused
 * register access (the head of this file). */
#ifndef HV_FAULT_REG
#define HV_FAULT_REG 0
#endif
#if HV_FAULT_REG != 0 && HV_FAULT_REG != 1
#error hv_config.h: HV_FAULT_REG is 0 or 1
#endif
#if HV_FAULT_REG && !(defined(HV_EVENT_FIXTURE) && HV_EVENT_FIXTURE == 1) && !(defined(HV_SMP_FIXTURE) && HV_SMP_FIXTURE == 1)
#error hv_config.h: HV_FAULT_REG is built with the guest HV_EVENT_FIXTURE = 1 or HV_SMP_FIXTURE = 1 only
#endif
#if HV_FAULT_REG && HV_FAULT_SMP
#error hv_config.h: HV_FAULT_REG is not built together with HV_FAULT_SMP
#endif

/** 1 only in the observation image of the processor start (stock_apstart.h).
 * It watches the start code of the guest at the reset vector, so it is not
 * built with a guest or a fault of another image. */
#ifndef HV_APSTART_OBSERVE
#define HV_APSTART_OBSERVE 0
#endif
#if HV_APSTART_OBSERVE != 0 && HV_APSTART_OBSERVE != 1
#error hv_config.h: HV_APSTART_OBSERVE is 0 or 1
#endif
#if HV_APSTART_OBSERVE && (!defined(HV_STOCK_SMP) || HV_STOCK_SMP != 2)
#error hv_config.h: HV_APSTART_OBSERVE is built with HV_STOCK_SMP = 2 only
#endif
#if HV_APSTART_OBSERVE && !HV_BUILD_DEBUG
#error hv_config.h: HV_APSTART_OBSERVE is built with HV_BUILD_DEBUG = 1 only
#endif
#if HV_APSTART_OBSERVE && (defined(HV_EVENT_FIXTURE) || defined(HV_SMP_FIXTURE) || HV_SMP_STRESS || HV_FAULT_CLOCK || HV_FAULT_DISK || HV_FAULT_DXE_CORE || HV_TSC_PROBE || HV_FORCED_EXIT)
#error hv_config.h: HV_APSTART_OBSERVE is not built together with a fixture guest, a fault, the TSC probe or the forced exit
#endif

/** 1 to 5 in the images reset-fixture, -kbc, -port92, -shutdown and -poweroff, 0
 * in every other one: the board's one vCPU starts in reset_guest.asm, which asks
 * for a reset or a power-off that way at every start. The one fixture guest with
 * HV_GUEST_RESET = 1. */
#ifndef HV_RESET_FIXTURE
#define HV_RESET_FIXTURE 0
#endif
#if HV_RESET_FIXTURE < 0 || HV_RESET_FIXTURE > 5
#error hv_config.h: HV_RESET_FIXTURE is 0 to 5
#endif
#if HV_RESET_FIXTURE && defined(HV_STOCK_SMP) && HV_STOCK_SMP >= 1
#error hv_config.h: HV_RESET_FIXTURE is not built with HV_STOCK_SMP = 1 or 2
#endif
#if HV_RESET_FIXTURE && (defined(HV_EVENT_FIXTURE) || HV_TSC_PROBE || HV_FEXIT_EVENTS || HV_BREAKPOINTS || HV_FAULT_CLOCK || HV_FAULT_DISK || HV_FAULT_DXE_CORE)
#error hv_config.h: HV_RESET_FIXTURE is not built together with another guest or a fault
#endif

/** 1 in the images of the in-place hypervisor (`build.cmd inplace`, ip_loader.c),
 * which is not the stock board: none of the components above is in it. */
#ifndef HV_INPLACE
#define HV_INPLACE 0
#endif
#if HV_INPLACE != 0 && HV_INPLACE != 1
#error hv_config.h: HV_INPLACE is 0 or 1
#endif
/** Non-zero only in a negative image of it, which has to stop by name:
 * 1 the block is loader data (MEMORY TYPE), 2 its first page is visible to the guest
 * (HV MEMORY VISIBLE), 3 EFER reads with SVME (SAME), 4 the clock's rate is wrong by an
 * eighth (CLOCK), 5 V_INTR_MASKING is set (ENTRY INTR MASKING), 6 the firmware's GDT is
 * kept (HOST GDT), 7 the fixture shuts its processor down (GUEST SHUTDOWN), 8 the hidden
 * ports answer IN with ones (FIXTURE LOG PORT), 9 the fixture does not send IpCallKeep and
 * shuts its processor down when its request is #UD after boot services (GUEST SHUTDOWN with
 * RCX = 6; FIXTURE CALLS OPEN if it is answered), 10 the fixture makes the hypervisor's own
 * block UC by an MTRR (MTRR OVER BLOCK).
 * With two processors or more: 11 the STARTUP with the hypervisor's page is not sent
 * (PROCESSOR NOT OURS), 12 no kick is sent (KICK LOST), 13 a processor does not flush after
 * a change of the nested map (ENTRY STALE MAP), 14 the real INIT is not sent (INIT LOST),
 * 15 an NMI for the guest does not reach it (SMP NMI LOST).
 * With any number: 16 every stop faults in its own output (HOST FAULT, behind two lines
 * HV:IP:FAULT). 17 so does every output behind the first fault: the one that has no name to stop
 * by, for behind HV:IP:STOP= comes no line, and the machine starts again at once. 18 the third
 * accepted receipt of the wire is a stop (WIRE STOP), to leave the machine alone behind the logon
 * of an operating system that calls the wire there: the loader alone, without the fixture. 19 the
 * machine is not switched off where the guest asks for it, but stops (LINK OFF SEEN,
 * ip_link_sleeps()): it stays on for a minute and is reset then, so that the exit shows also where
 * the log's port is gone. With HV_IP_LINK 1 or 11 only. */
#ifndef HV_FAULT_IP
#define HV_FAULT_IP 0
#endif
#if HV_FAULT_IP < 0 || HV_FAULT_IP > 19
#error hv_config.h: HV_FAULT_IP is 0 to 19
#endif
#if HV_FAULT_IP && !HV_INPLACE
#error hv_config.h: HV_FAULT_IP is built with HV_INPLACE = 1 only
#endif

/** 1 in a fixture (`build.cmd inplace x2apic`) that switches every processor to x2APIC mode
 * before it does anything with an APIC. The hypervisor is the same one. A machine whose CPUID
 * does not offer the mode ends in FIXTURE NO X2APIC. */
#ifndef HV_IP_X2APIC
#define HV_IP_X2APIC 0
#endif
#if HV_IP_X2APIC && (!HV_INPLACE || HV_FAULT_IP)
#error hv_config.h: HV_IP_X2APIC is built with HV_INPLACE = 1 and without HV_FAULT_IP
#endif

/** Non-zero only in a negative image of the xAPIC page that the guest writes itself
 * (ip_smp_page()). Both have to stop with APIC PAGE OPEN: 1 the page is not closed when a
 * processor leaves, 2 it is opened without a look at the states, which needs three processors
 * or more: with two, the one that opens it is the last one to come. */
#ifndef HV_IP_PAGE_FAULT
#define HV_IP_PAGE_FAULT 0
#endif
#if HV_IP_PAGE_FAULT < 0 || HV_IP_PAGE_FAULT > 2
#error hv_config.h: HV_IP_PAGE_FAULT is 0 to 2
#endif
#if HV_IP_PAGE_FAULT && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC)
#error hv_config.h: HV_IP_PAGE_FAULT is built with HV_INPLACE = 1 and without HV_FAULT_IP or HV_IP_X2APIC
#endif

/** Non-zero only in a test image of it (`build.cmd inplace [fixture] hide-<class>`), for a
 * machine without the serial card: class << 8 | subclass of the PCI device that is hidden from
 * the guest in the card's stead (ip_pci_hide.h). The log is at 3F8h then. */
#ifndef HV_IP_HIDE_CLASS
#define HV_IP_HIDE_CLASS 0
#endif
#if HV_IP_HIDE_CLASS < 0 || HV_IP_HIDE_CLASS > 0xffff
#error hv_config.h: HV_IP_HIDE_CLASS is 0 to FFFFh
#endif
#if HV_IP_HIDE_CLASS && (!HV_INPLACE || (HV_FAULT_IP && HV_FAULT_IP != 19) || HV_IP_X2APIC || HV_IP_PAGE_FAULT)
#error hv_config.h: HV_IP_HIDE_CLASS is built with HV_INPLACE = 1 and without HV_FAULT_IP, HV_IP_X2APIC or HV_IP_PAGE_FAULT
#endif
/** Non-zero only in a negative image of that, which has to stop by name: 1 the device's pages
 * are still its own (FIXTURE PCI MEMORY), 2 the ports CF8h and CFCh do not exit (FIXTURE PCI
 * PORT). */
#ifndef HV_IP_HIDE_OPEN
#define HV_IP_HIDE_OPEN 0
#endif
#if HV_IP_HIDE_OPEN < 0 || HV_IP_HIDE_OPEN > 2
#error hv_config.h: HV_IP_HIDE_OPEN is 0 to 2
#endif
#if HV_IP_HIDE_OPEN && !HV_IP_HIDE_CLASS
#error hv_config.h: HV_IP_HIDE_OPEN is built with HV_IP_HIDE_CLASS only
#endif
/** Non-zero only in a negative image of the loader (`build.cmd inplace refuse-<word>`), in which
 * one answer of the machine is false. It has to refuse by name before it takes anything, and
 * the firmware then starts the operating system: 1 memory encryption is on (MEMORY ENCRYPTION
 * ON), 4 a value moves between two looks (VALUE MOVES BY ITSELF), 6 two volumes have a boot
 * manager and neither is our own (BOOT MANAGER ON TWO VOLUMES), 7 there is a
 * serial card that cannot be reached (LOG CARD CLOSED), 8 the memory it was given has another
 * caching (CONTROL MEMORY TYPE): the one that refuses behind the allocation and has to give the
 * memory back. With two processors or more: 2 the second one has other memory types (PROCESSOR
 * MEMORY TYPES), 3 its TSC is ahead (PROCESSOR TSC), 5 one of them did not run (PROCESSORS NOT
 * ALL HERE). */
#ifndef HV_IP_REFUSE
#define HV_IP_REFUSE 0
#endif
#if HV_IP_REFUSE < 0 || HV_IP_REFUSE > 8
#error hv_config.h: HV_IP_REFUSE is 0 to 8
#endif
#if HV_IP_REFUSE && (!HV_INPLACE || HV_FAULT_IP || HV_IP_HIDE_CLASS || HV_IP_X2APIC || HV_IP_PAGE_FAULT)
#error hv_config.h: HV_IP_REFUSE is built with HV_INPLACE = 1 and no other negative
#endif

/** Non-zero only in a test image of what becomes of an interrupted delivery (ip_event.h): the
 * fixture ends in the guest of ip_fixture_delivery.h, for two processors or more, and the
 * hypervisor has the request IpCallArm. 1 it has to pass (`build.cmd inplace delivery`). The
 * others have to stop by name at an event of an INT instruction: 2 with the stop that was there
 * before ip_event.h (EXIT IN SOFTWARE INTERRUPT), 3 it is injected and the instruction runs
 * again (DELIVERY TWICE), 4 neither (DELIVERY LOST). */
#ifndef HV_IP_DELIVERY
#define HV_IP_DELIVERY 0
#endif
#if HV_IP_DELIVERY < 0 || HV_IP_DELIVERY > 4
#error hv_config.h: HV_IP_DELIVERY is 0 to 4
#endif
#if HV_IP_DELIVERY && (!HV_INPLACE || HV_FAULT_IP || HV_IP_HIDE_CLASS || HV_IP_REFUSE || HV_IP_X2APIC || HV_IP_PAGE_FAULT)
#error hv_config.h: HV_IP_DELIVERY is built with HV_INPLACE = 1 and no other variant
#endif

/** 1 in the images of `build.cmd inplace delivery-screen` and its negatives, the same as those of
 * HV_IP_DELIVERY for a machine without a serial line: the hypervisor draws its log and the end on the
 * screen (ip_screen.h). They run without a port for the log, and let the firmware connect no further
 * drivers, for one of them could change the mode of the screen. They start the test guest of their own
 * medium or refuse before the entry (ip_volume_guest()), and test INT1 last (ip_fixture_delivery.h). */
#ifndef HV_IP_SCREEN
#define HV_IP_SCREEN 0
#endif
#if HV_IP_SCREEN != 0 && HV_IP_SCREEN != 1
#error hv_config.h: HV_IP_SCREEN is 0 or 1
#endif
#if HV_IP_SCREEN && !HV_IP_DELIVERY
#error hv_config.h: HV_IP_SCREEN is built with HV_IP_DELIVERY = 1 to 4
#endif

/** 1 in the look program of the same machine (`build.cmd inplace look`, ip_look.c),
 * which takes nothing: it reads, prints and returns. */
#ifndef HV_IP_LOOK
#define HV_IP_LOOK 0
#endif
#if HV_IP_LOOK != 0 && HV_IP_LOOK != 1
#error hv_config.h: HV_IP_LOOK is 0 or 1
#endif
#if HV_IP_LOOK && (!HV_INPLACE || HV_FAULT_IP)
#error hv_config.h: HV_IP_LOOK is built with HV_INPLACE = 1 and without HV_FAULT_IP
#endif

/** 1 in the guest for all processors without a hypervisor (`build.cmd inplace guest-alone`,
 * ip_guest_alone.c). */
#ifndef HV_GUEST_ALONE
#define HV_GUEST_ALONE 0
#endif
#if HV_GUEST_ALONE != 0 && HV_GUEST_ALONE != 1
#error hv_config.h: HV_GUEST_ALONE is 0 or 1
#endif
#if HV_GUEST_ALONE && (!HV_INPLACE || HV_FAULT_IP || HV_IP_LOOK)
#error hv_config.h: HV_GUEST_ALONE is built with HV_INPLACE = 1 and without HV_FAULT_IP or HV_IP_LOOK
#endif
/** Non-zero only in a negative image of it, whose fault is in the guest and has to stop it by
 * name: 1 the last processor gets no STARTUP (SMP NOT STARTED), 2 one message is not sent
 * (SMP MESSAGE LOST), 3 the last processor answers without INVLPG (SMP OLD PAGE), 4 the last
 * processor halts when the memory type has changed (SMP MTRR STUCK), 5 the second of two that
 * write an MTRR at the same time halts half-way (SMP MTRR STUCK too). */
#ifndef HV_FAULT_GUEST
#define HV_FAULT_GUEST 0
#endif
#if HV_FAULT_GUEST < 0 || HV_FAULT_GUEST > 5
#error hv_config.h: HV_FAULT_GUEST is 0 to 5
#endif
#if HV_FAULT_GUEST && !HV_GUEST_ALONE
#error hv_config.h: HV_FAULT_GUEST is built with HV_GUEST_ALONE = 1 only
#endif

/** 1 in a fixture (`build.cmd inplace starve`) whose processors send without a pause while the
 * last one is restarted, as up to trial 438 (check_restart() in ip_fixture_smp.c). With eight
 * processors it may end in SMP MESSAGE LATE, or pass, and never in SMP MESSAGE LOST. */
#ifndef HV_IP_STARVE
#define HV_IP_STARVE 0
#endif
#if HV_IP_STARVE != 0 && HV_IP_STARVE != 1
#error hv_config.h: HV_IP_STARVE is 0 or 1
#endif
#if HV_IP_STARVE && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                     HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE)
#error hv_config.h: HV_IP_STARVE is built with HV_INPLACE = 1 and no other variant
#endif

/** The in-place hypervisor beneath the guest of ip_fixture_breakpoint.h, which arms hidden
 * breakpoints by the wire's orders and counts its own passes. 1: as it is. The negatives, each with
 * the stop that it has to end in:
 *   2  dbg-hit-norf    a hit is resumed without RF: BREAKPOINT REPEATED
 *   3  dbg-b-intr      no INTR intercept at the entry that resumes a hit: RESUME FLAG SEEN
 *   4  dbg-shadow-raw  the guest reads the processor's debug registers: DEBUG REGISTER SEEN
 *   5  dbg-smp-init    a processor does not load the list again behind an INIT: BREAKPOINT LOST */
#ifndef HV_IP_BREAKPOINT
#define HV_IP_BREAKPOINT 0
#endif
#if HV_IP_BREAKPOINT < 0 || HV_IP_BREAKPOINT > 5
#error hv_config.h: HV_IP_BREAKPOINT is 0 to 5
#endif
#if HV_IP_BREAKPOINT && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                         HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE)
#error hv_config.h: HV_IP_BREAKPOINT is built with HV_INPLACE = 1 and no other variant
#endif
#if HV_IP_BREAKPOINT && !HV_WIRE
#error hv_config.h: HV_IP_BREAKPOINT needs HV_WIRE = 1, its guest sends orders
#endif

/** The in-place hypervisor that takes orders by the serial port (ip_order.h, ip_serial.h) and none
 * from its guest. It listens from the start, at the price of at most two exits for each interrupt of
 * processor 0. 1: for the system on the disk. 2: beneath the guest of ip_fixture_serial.h, which
 * is the PC at the other end as well. The negatives, each with the stop that it has to end in:
 *   3  order-hidden  the hypervisor's own memory is read for an order: HIDDEN PAGE READ
 *   4  order-sum     the checksum of a frame is not compared: ORDER DAMAGED
 *   5  order-outside a window does not begin the time with GIF = 0 anew: ORDERS OUTSIDE. With one processor there
 *                    is no window, and the image ends as 2 does
 *   6  order-late    a silent line is looked at once in 300 ms: ORDERS TOO LATE
 *   7  order-often   every exit of a session looks at the port: ORDERS LOOKS */
#ifndef HV_IP_ORDERS
#define HV_IP_ORDERS 0
#endif
#if HV_IP_ORDERS < 0 || HV_IP_ORDERS > 7
#error hv_config.h: HV_IP_ORDERS is 0 to 7
#endif
#if HV_IP_ORDERS && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                     HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT)
#error hv_config.h: HV_IP_ORDERS is built with HV_INPLACE = 1 and no other variant
#endif
#if HV_IP_ORDERS && HV_WIRE
#error hv_config.h: HV_IP_ORDERS is built with HV_WIRE = 0, its guest sends no orders
#endif
/** The in-place hypervisor that takes the same orders as packets (ip_link.h) over a network port of its own,
 * and none from its guest. 1: over the chip of HV_IP_PORT_ID, or beneath a fixture that of HV_IP_HIDE_CLASS,
 * which HV_IP_LINK closes to the guest. 2: beneath a guest that is the cable and the PC at its other end. The
 * negatives, each with the stop that it has to end in:
 *   3  packet-forged  the HMAC of a packet is not compared: FIXTURE LINK FORGED
 *   4  packet-old     the counter of an order is not compared: FIXTURE LINK OLD
 *   5  packet-key     the key stays in memory that the guest gets: FIXTURE LINK KEY
 *   6  packet-outside as order-outside: ORDERS OUTSIDE
 * The guest of 1 in a fixture only runs while a real PC gives its orders: ip_fixture_served.h. */
#ifndef HV_IP_PACKETS
#define HV_IP_PACKETS 0
#endif
#if HV_IP_PACKETS < 0 || HV_IP_PACKETS > 6
#error hv_config.h: HV_IP_PACKETS is 0 to 6
#endif
#if HV_IP_PACKETS && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_REFUSE || HV_IP_DELIVERY || \
                      HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT || HV_IP_ORDERS)
#error hv_config.h: HV_IP_PACKETS is built with HV_INPLACE = 1 and no other variant but the hidden device
#endif
#if HV_IP_PACKETS && HV_WIRE
#error hv_config.h: HV_IP_PACKETS is built with HV_WIRE = 0, its guest sends no orders
#endif
/** Orders come from a PC, by either way. */
#define HV_ORDERS (HV_IP_ORDERS || HV_IP_PACKETS)
/** Hidden breakpoints (ip_breakpoint.h) are in the image: somebody can arm one. */
#define HV_SITES (HV_WIRE || HV_ORDERS)

/** The in-place hypervisor with a second nested root for one process (ip_view.h), beneath the guest
 * of ip_fixture_view.h, which names the process itself. VMMCALL at CPL 3 is no #UD in this image: it
 * counts in which root it ran. 1: as it is. The negatives, each with the stop that it has to end in:
 *   2  view-open      the process's top table stays writable for all others: VIEW MISSED
 *   3  view-no-flush  no flush at the change to the second root: VIEW STALE
 *   4  view-kept      a write of CR3 does not leave the second root: VIEW NOT LEFT
 *   5  view-old       the second root gets no change of the first one during a watch: VIEW DIFFERS */
#ifndef HV_IP_VIEW
#define HV_IP_VIEW 0
#endif
#if HV_IP_VIEW < 0 || HV_IP_VIEW > 5
#error hv_config.h: HV_IP_VIEW is 0 to 5
#endif
#if HV_IP_VIEW && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                   HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT || \
                   HV_ORDERS)
#error hv_config.h: HV_IP_VIEW is built with HV_INPLACE = 1 and no other variant
#endif
#if HV_IP_VIEW && !HV_WIRE
#error hv_config.h: HV_IP_VIEW needs HV_WIRE = 1, its guest sends orders
#endif
/** The in-place hypervisor that copies the pages which a watched process has written and then runs
 * (ip_track.h), beneath the guest of ip_fixture_track.h, a packer with three layers. 1: as it is. The
 * negatives, each with the stop that it has to end in:
 *   2  track-one-root  a page that has run stays writable for all others, and what comparing finds is
 *                      not acted on: WRITE MISSED
 *   3  track-no-open   a page never has both rights, so code that writes into its own page gets nowhere:
 *                      FRAME FLIP LIMIT
 *   4  track-no-flush  no flush when a right is taken away: TRACK STALE
 *   5  track-no-compare  what a device has written into a page that has run is not acted on: WRITE MISSED */
#ifndef HV_IP_TRACK
#define HV_IP_TRACK 0
#endif
#if HV_IP_TRACK < 0 || HV_IP_TRACK > 5
#error hv_config.h: HV_IP_TRACK is 0 to 5
#endif
#if HV_IP_TRACK && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                    HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT || \
                    HV_ORDERS || HV_IP_VIEW)
#error hv_config.h: HV_IP_TRACK is built with HV_INPLACE = 1 and no other variant
#endif
#if HV_IP_TRACK && !HV_WIRE
#error hv_config.h: HV_IP_TRACK needs HV_WIRE = 1, as every image with a watch has HV_SITES
#endif
/** The in-place hypervisor that copies the memory of a process as it is at one moment (ip_copy.h), beneath the
 * guest of ip_fixture_copy.h, whose processors keep pages of a process equal. 1: as it is. The negatives, each
 * with the stop that it has to end in:
 *   2  copy-open  the other processors run on during a copy: COPY TORN
 *   3  copy-held  a hold does not end by itself: HOLD TOO LONG */
#ifndef HV_IP_COPY
#define HV_IP_COPY 0
#endif
#if HV_IP_COPY < 0 || HV_IP_COPY > 3
#error hv_config.h: HV_IP_COPY is 0 to 3
#endif
#if HV_IP_COPY && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                   HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT || \
                   HV_ORDERS || HV_IP_VIEW || HV_IP_TRACK)
#error hv_config.h: HV_IP_COPY is built with HV_INPLACE = 1 and no other variant
#endif
#if HV_IP_COPY && !HV_WIRE
#error hv_config.h: HV_IP_COPY needs HV_WIRE = 1, as every image with a copy has HV_SITES
#endif
/** The in-place hypervisor with page traps (ip_trap.h), beneath the guest of ip_fixture_trap.h, whose
 * processors run through more sites than there are registers. 1: as it is. The negatives, each with the stop
 * that it has to end in:
 *   2  trap-late  the registers of a page are loaded one exit too late: TRAP MISSED
 *   3  trap-kept  whatever runs in W runs in the root of a trap too, so nobody leaves it: TRAP NOT LEFT
 *   4  trap-endless  no page is paused, however much its traps cost: TRAP NOT PAUSED */
#ifndef HV_IP_TRAP
#define HV_IP_TRAP 0
#endif
#if HV_IP_TRAP < 0 || HV_IP_TRAP > 4
#error hv_config.h: HV_IP_TRAP is 0 to 4
#endif
#if HV_IP_TRAP && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                   HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT || \
                   HV_ORDERS || HV_IP_VIEW || HV_IP_TRACK || HV_IP_COPY)
#error hv_config.h: HV_IP_TRAP is built with HV_INPLACE = 1 and no other variant
#endif
#if HV_IP_TRAP && !HV_WIRE
#error hv_config.h: HV_IP_TRAP needs HV_WIRE = 1, as every image with a trap has HV_SITES
#endif
/** The in-place hypervisor with the call view (ip_calls.h), beneath the guest of ip_fixture_call.h, whose programs
 * call into libraries. 1: as it is. The negatives, each with the stop that it has to end in:
 *   2  call-one-way  the program runs in the root of the libraries too, so nobody leaves it: CALL MISSED
 *   3  call-unasked  the tracking gets a fetch from the other side, and not the view: CALL TRACK OVER */
#ifndef HV_IP_CALLS
#define HV_IP_CALLS 0
#endif
#if HV_IP_CALLS < 0 || HV_IP_CALLS > 3
#error hv_config.h: HV_IP_CALLS is 0 to 3
#endif
#if HV_IP_CALLS && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                    HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT || \
                    HV_ORDERS || HV_IP_VIEW || HV_IP_TRACK || HV_IP_COPY || HV_IP_TRAP)
#error hv_config.h: HV_IP_CALLS is built with HV_INPLACE = 1 and no other variant
#endif
#if HV_IP_CALLS && !HV_WIRE
#error hv_config.h: HV_IP_CALLS needs HV_WIRE = 1, as every image with a trap has HV_SITES
#endif
/** The second root is in the image: somebody can begin a watch. Each such image has HV_SITES. */
#define HV_VIEWS (HV_IP_VIEW || HV_IP_TRACK || HV_IP_COPY || HV_IP_TRAP || HV_IP_CALLS || HV_ORDERS)
/** So is the tracking of written pages (ip_tracking.h). Each such image has HV_VIEWS. */
#define HV_TRACKS (HV_IP_TRACK || HV_IP_COPY || HV_IP_TRAP || HV_IP_CALLS || HV_ORDERS)
/** And page traps (ip_trapping.h). Each such image has HV_TRACKS. */
#define HV_TRAPS (HV_IP_TRAP || HV_IP_CALLS || HV_ORDERS)
/** And the call view (ip_calling.h), with a second root of the watched process (ip_track_map.h): somebody can name a
 * library. Host tests set it by themselves. */
#ifndef HV_CALLS
#define HV_CALLS (HV_IP_CALLS || HV_ORDERS)
#endif
#if HV_CALLS && !HV_TRAPS
#error hv_config.h: HV_CALLS needs HV_TRAPS, as both have one judge
#endif
/** The debug define of the page traps (`build.cmd inplace serial-parts`). 1: each exit of a trap reads the TSC between its
 * parts, and the order `traps` prints the sums in the log (ip_trap_parts.h). For measurements: an image for work has 0, and
 * then no code, no state and no string of it. It adds 10000h to MASK. */
#ifndef HV_TRAP_PARTS
#define HV_TRAP_PARTS 0
#endif
#if HV_TRAP_PARTS != 0 && HV_TRAP_PARTS != 1
#error hv_config.h: HV_TRAP_PARTS is 0 or 1
#endif
#if HV_TRAP_PARTS && !HV_IP_ORDERS
#error hv_config.h: HV_TRAP_PARTS needs HV_IP_ORDERS, whose order traps prints the parts
#endif
/** And the copy of a process (ip_copying.h). Each such image has HV_TRACKS. */
#define HV_COPIES (HV_IP_COPY || HV_ORDERS)

/** 1 in the image of `build.cmd inplace cost`: its loader starts nothing, times instructions and
 * pieces of a kernel's entry before and behind its own entry, and stops (ip_cost_run.h). */
#ifndef HV_IP_COST
#define HV_IP_COST 0
#endif
#if HV_IP_COST != 0 && HV_IP_COST != 1
#error hv_config.h: HV_IP_COST is 0 or 1
#endif
#if HV_IP_COST && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                   HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT || \
                   HV_ORDERS || HV_IP_VIEW || HV_IP_TRACK || HV_IP_COPY || HV_IP_TRAP || HV_IP_CALLS)
#error hv_config.h: HV_IP_COST is built with HV_INPLACE = 1 and no other variant
#endif

/** The network port of a real machine that belongs to the hypervisor (`build.cmd inplace port-<ID> link`):
 * device ID << 16 | vendor ID, as in register 0 and as the look program prints it. In place of
 * HV_IP_HIDE_CLASS, which takes the first device of a class and is for the bench. */
#ifndef HV_IP_PORT_ID
#define HV_IP_PORT_ID 0
#endif
/** The program for the network port alone (`build.cmd inplace net`, ip_net_echo.c): no hypervisor. It takes
 * the port from the firmware, answers ARP and UDP for a time and gives it back. 1: as it is. 2: the
 * negative `net-in-use`: nobody asks the firmware's driver to go, and it has to stop with LINK IN USE.
 * 3: the negative `net-spoilt`: now and then an echo has a wrong byte, and lab/net_echo.py has to say so.
 * 4: `inplace aq-look`: the same for a Marvell AQtion port; it reads and prints first, and takes the port only
 * when it is told to. */
#ifndef HV_IP_NET
#define HV_IP_NET 0
#endif
#if HV_IP_NET < 0 || HV_IP_NET > 4
#error hv_config.h: HV_IP_NET is 0 to 4
#endif
#if HV_IP_NET && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                  HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT || \
                  HV_ORDERS || HV_IP_VIEW || HV_IP_TRACK || HV_IP_COPY || HV_IP_TRAP || HV_IP_CALLS || HV_IP_COST)
#error hv_config.h: HV_IP_NET is built with HV_INPLACE = 1 and no other variant
#endif
/** The in-place hypervisor that closes everything around a PCI device of its own, not only its pages
 * of configuration space: ip_shut.h and ip_shut_moves.h, which also say what stays open. The device
 * is the one of HV_IP_PORT_ID or HV_IP_HIDE_CLASS. 1: for the system on the disk. 2: beneath the fixture, which tries
 * each way to the device. The negatives, each without one rule, and the stop of the fixture that it
 * has to end in:
 *   3  open-range   the device's memory ranges answer: FIXTURE LINK RANGE
 *   4  open-bridge  the bridge above it answers: FIXTURE LINK BRIDGE
 *   5  open-buses   a write to a visible bridge has no exit: FIXTURE LINK BUSES
 *   6  open-base    a write of C001_0058h has no exit: FIXTURE LINK BASE
 *   7  open-sleep   a write of PM1 control has no exit: FIXTURE LINK SLEEP
 * In the others every rule is there and the guest does what is forbidden:
 *   8  move-buses   it gives a bridge another bus number: LINK BUSES MOVED
 *   9  move-base    it writes another value to C001_0058h: LINK BASE MOVED
 *   10 sleep        it asks for sleep with a waking vector: LINK SLEEP ASKED
 *   11 power-off    the same without one: the machine is switched off, and that is no stop */
#ifndef HV_IP_LINK
#define HV_IP_LINK 0
#endif
#if HV_IP_LINK < 0 || HV_IP_LINK > 11
#error hv_config.h: HV_IP_LINK is 0 to 11
#endif
#if HV_IP_LINK && (!HV_INPLACE || (!HV_IP_HIDE_CLASS && !HV_IP_PORT_ID) || HV_IP_HIDE_OPEN || HV_IP_LOOK || HV_GUEST_ALONE)
#error hv_config.h: HV_IP_LINK is built with HV_INPLACE = 1 and HV_IP_HIDE_CLASS or HV_IP_PORT_ID and no other variant
#endif
#if HV_FAULT_IP == 19 && HV_IP_LINK != 1 && HV_IP_LINK != 11
#error hv_config.h: HV_FAULT_IP = 19 is built with HV_IP_LINK = 1 or 11 only
#endif
#if HV_IP_LINK && HV_WIRE
#error hv_config.h: HV_IP_LINK is built with HV_WIRE = 0, its guest sends no orders
#endif
/** 1 in a test image of it for a device that shares the bridge above it with others: that bridge
 * stays visible, where the rule would refuse with LINK NOT ALONE. */
#ifndef HV_IP_LINK_SHARED
#define HV_IP_LINK_SHARED 0
#endif
#if HV_IP_LINK_SHARED != 0 && HV_IP_LINK_SHARED != 1
#error hv_config.h: HV_IP_LINK_SHARED is 0 or 1
#endif
#if HV_IP_LINK_SHARED && (!HV_IP_LINK || HV_IP_LINK == 4)
#error hv_config.h: HV_IP_LINK_SHARED is built with HV_IP_LINK, but not with the negative of the bridge
#endif
/** Non-zero in the negatives of what the loader does before the entry (ip_shut_start.h):
 *   1  refuse-returns  a refusal goes back to its caller: REFUSE RETURNED, by the program that started it
 *   2  driver-kept     the firmware's driver is not asked to leave the device: LINK IN USE
 *   3  open-ports      the device's I/O ports stay switched on, beneath the fixture: FIXTURE LINK PORT */
#ifndef HV_IP_LINK_START
#define HV_IP_LINK_START 0
#endif
#if HV_IP_LINK_START < 0 || HV_IP_LINK_START > 3
#error hv_config.h: HV_IP_LINK_START is 0 to 3
#endif
#if HV_IP_LINK_START && (HV_IP_LINK != (HV_IP_LINK_START == 3 ? 2 : 1) || HV_FAULT_IP)
#error hv_config.h: HV_IP_LINK_START is built with HV_IP_LINK = 1, or 3 with the fixture, 2, and no fault
#endif
#if HV_IP_PORT_ID && (HV_IP_LINK != 1 || HV_IP_HIDE_CLASS || HV_IP_LINK_SHARED || HV_IP_LINK_START || HV_FAULT_IP || \
                      HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_STARVE || \
                      HV_IP_BREAKPOINT || HV_IP_ORDERS || HV_IP_VIEW || HV_IP_TRACK || HV_IP_COPY || \
                      HV_IP_TRAP || HV_IP_CALLS || \
                      HV_IP_COST || HV_IP_NET)
#error hv_config.h: HV_IP_PORT_ID is built with HV_IP_LINK = 1 and nothing that is for the bench
#endif
/** 1 in packets-card alone: the chip that takes the orders is hidden, but nothing closes it (HV_IP_LINK = 0), so
 * a guest that knows where its memory ranges are can reach it. For that fixture only, whose guest does not try. */
#ifndef HV_IP_PORT_OPEN
#define HV_IP_PORT_OPEN 0
#endif
#if HV_IP_PORT_OPEN != 0 && HV_IP_PORT_OPEN != 1
#error hv_config.h: HV_IP_PORT_OPEN is 0 or 1
#endif
#if HV_IP_PACKETS && (HV_IP_PACKETS == 1) != (HV_IP_HIDE_CLASS || HV_IP_PORT_ID)
#error hv_config.h: HV_IP_PACKETS = 1 needs HV_IP_HIDE_CLASS or HV_IP_PORT_ID, its chip, and the others have no chip
#endif
#if HV_IP_PORT_OPEN != (HV_IP_PACKETS == 1 && !HV_IP_LINK)
#error hv_config.h: HV_IP_PORT_OPEN = 1 is HV_IP_PACKETS = 1 without HV_IP_LINK, which closes the chip in every other image
#endif
#if HV_IP_PACKETS && (HV_IP_LINK > 2 || HV_IP_LINK_SHARED || HV_IP_LINK_START)
#error hv_config.h: HV_IP_PACKETS is built with HV_IP_LINK = 1 or 2 and nothing that opens the port
#endif
#if HV_IP_PACKETS && HV_IP_LINK == 1 && !HV_IP_PORT_ID
#error hv_config.h: HV_IP_PACKETS for the system on the disk needs HV_IP_PORT_ID, which names the port
#endif
/* The only driver is that of ip_net_82574.h. For another chip the loader could only refuse, with NET CARD. */
#if HV_IP_PACKETS && HV_IP_PORT_ID && HV_IP_PORT_ID != 0x10d38086
#error hv_config.h: HV_IP_PACKETS has a driver for HV_IP_PORT_ID = 0x10d38086 only, the Intel 82574L
#endif
/** The in-place hypervisor that takes the machine's IOMMU for itself, so that no device reaches its memory
 * (ip_iommu_start.h). The guest does not find the unit: its registers and its PCI function are closed (ip_iommu_take.h),
 * and the table IVRS is taken out (ip_ivrs.h).
 *   1  iommu      beneath a fixture that looks for the unit and has a disk controller try to reach the hypervisor
 *                 (ip_fixture_iommu.h)
 *   4  own-iommu  the same for the system on the disk. If the firmware has set x2APIC mode, it leaves that mode first, or
 *                 refuses (ip_x2_leave.h). With HV_IP_PORT_ID, HV_IP_LINK = 1 and HV_IP_PACKETS = 1 it is the image for
 *                 real use whose own network port reaches its rings and nothing else
 *   6  iommu-xapic  1, but it leaves x2APIC mode as 4 does
 * The negatives of 1 have to end in FIXTURE IOMMU MARK:
 *   2  unit-off   the unit is not switched on
 *   3  hole-open  behind the start, which checks the tables a second time, one page of the hypervisor leads to
 *                 itself
 * that of 4 has to show the system an IOMMU:
 *   5  ivrs-left  the table IVRS stays
 * and that of 6 has to refuse with X2APIC MODE WITHOUT IVRS and set the others back:
 *   7  iommu-one-stays  one processor is left in x2APIC mode
 * 6 with HV_IP_HIDE_CLASS = 0x0200, HV_IP_LINK = 2 and HV_IP_PACKETS = 1 is the fixture of the image for real use: the
 * hypervisor sends its own port outside its rings once (ip_iommu_shots.h). Its negatives:
 *   8  port-wide   the port's map has the target page too: FIXTURE IOMMU PORT, and the PC gets what stands there
 *   9  rings-shut  the port's map has the target page and not the rings: LINK NO PC, with a record of the port
 *  10  rings-open  behind the start the map of all other devices leads to the last page of the rings itself: FIXTURE
 *                  IOMMU SPARE
 * and that of the image for real use:
 *  11  port-common  the port has no map of its own, so its rings are spare pages for it: LINK NO PC, without a record */
#ifndef HV_IP_IOMMU
#define HV_IP_IOMMU 0
#endif
#if HV_IP_IOMMU < 0 || HV_IP_IOMMU > 11
#error hv_config.h: HV_IP_IOMMU is 0 to 11
#endif
#if (HV_IP_IOMMU == 4 || HV_IP_IOMMU == 5) && HV_WIRE
#error hv_config.h: HV_IP_IOMMU for the system on the disk is built with HV_WIRE = 0, that system sends no orders
#endif
#if HV_IP_IOMMU && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || \
                    HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT || \
                    HV_IP_ORDERS || HV_IP_VIEW || HV_IP_TRACK || HV_IP_COPY || HV_IP_TRAP || HV_IP_CALLS || HV_IP_COST || \
                    HV_IP_NET)
#error hv_config.h: HV_IP_IOMMU is built with HV_INPLACE = 1 and no other variant
#endif
/* A port that is only hidden, or closed and without orders, has no map of its own (HV_UNIT_PORT). */
#if HV_IP_IOMMU && (HV_IP_IOMMU > 7 || HV_IP_HIDE_CLASS || HV_IP_PORT_ID || HV_IP_LINK || HV_IP_PACKETS) && \
    !((HV_IP_IOMMU == 4 || HV_IP_IOMMU == 11) && HV_IP_PORT_ID && HV_IP_LINK == 1 && HV_IP_PACKETS == 1) && \
    !((HV_IP_IOMMU == 6 || HV_IP_IOMMU == 8 || HV_IP_IOMMU == 9 || HV_IP_IOMMU == 10) && HV_IP_HIDE_CLASS == 0x0200 && \
      HV_IP_LINK == 2 && HV_IP_PACKETS == 1)
#error hv_config.h: HV_IP_IOMMU with a device of its own is 4 or 11 for HV_IP_PORT_ID, or 6, 8, 9 or 10 for the fixture of hide-0200, with link and packets
#endif

/** 1 in an image that has that unit and a network port of the hypervisor's own: the port gets a map of its own then, its
 * rings and nothing else (ip_iommu_map.h). What only such an image needs stands under this, so the images with a unit and no
 * port, and the look program, keep their bytes. A host test may set it by itself. */
#ifndef HV_UNIT_PORT
#define HV_UNIT_PORT (HV_IP_IOMMU && HV_IP_LINK && HV_IP_PACKETS == 1)
#endif
/** 1 in those of them that run beneath the fixture: a page more behind the rings, and two transfers of the port that the
 * unit has to block (ip_iommu_shots.h). A host test may set it by itself. */
#ifndef HV_UNIT_SHOTS
#define HV_UNIT_SHOTS (HV_UNIT_PORT && HV_IP_LINK == 2)
#endif

/** The in-place loader that asks the processors a list of questions before the entry and as guests,
 * and compares the answers (ip_ask_cpu.h); for the VM only:
 *   1  ask-cpu
 *   2  ask-cpu-changed  one answer behind the entry is changed before the comparison */
#ifndef HV_IP_ASK_CPU
#define HV_IP_ASK_CPU 0
#endif
#if HV_IP_ASK_CPU < 0 || HV_IP_ASK_CPU > 2
#error hv_config.h: HV_IP_ASK_CPU is 0 to 2
#endif
#if HV_IP_ASK_CPU && (!HV_INPLACE || HV_FAULT_IP || HV_IP_X2APIC || HV_IP_PAGE_FAULT || HV_IP_HIDE_CLASS || \
                      HV_IP_REFUSE || HV_IP_DELIVERY || HV_IP_LOOK || HV_GUEST_ALONE || HV_IP_STARVE || HV_IP_BREAKPOINT || \
                      HV_ORDERS || HV_IP_VIEW || HV_IP_TRACK || HV_IP_COPY || HV_IP_TRAP || HV_IP_CALLS || HV_IP_COST || \
                      HV_IP_NET || HV_IP_PACKETS || HV_IP_LINK || HV_IP_PORT_ID || HV_IP_SCREEN || HV_IP_IOMMU)
#error hv_config.h: HV_IP_ASK_CPU is built with HV_INPLACE = 1 and no other variant
#endif

/** What build.cmd sets HV_FORCED_EXIT to when no word names it: 1 for the
 * board that starts at the reset vector, 0 with a guest of our own, a probe or
 * the observation of the processor start. Only the DEF field uses it here. It
 * stands behind the definition of everything it names: before it a name would
 * count as 0 without a word. */
#if defined(HV_EVENT_FIXTURE) || defined(HV_SMP_FIXTURE) || HV_SMP_STRESS || HV_TSC_PROBE || HV_FEXIT_EVENTS || \
    HV_BREAKPOINTS || HV_RESET_FIXTURE || HV_APSTART_OBSERVE || HV_INPLACE
#define HV_FORCED_EXIT_DEFAULT 0
#else
#define HV_FORCED_EXIT_DEFAULT 1
#endif

/** 1: a reset or a power-off by the guest is carried out on the machine
 * (stock_machine_end.h); a triple fault only with HV_TRIPLE_FAULT_RESET as well.
 * 0: each of them ends the run with a stop of its own. A fixture guest never
 * resets on purpose, and a machine that started again would hide its failure, so
 * 0 is the default there. Its MASK bit is HvCfgGuestReset. */
#ifndef HV_GUEST_RESET
#if defined(HV_EVENT_FIXTURE) || defined(HV_SMP_FIXTURE) || HV_SMP_STRESS || HV_TSC_PROBE || HV_FEXIT_EVENTS || HV_BREAKPOINTS || \
    HV_INPLACE
#define HV_GUEST_RESET 0
#else
#define HV_GUEST_RESET 1
#endif
#endif
#if HV_GUEST_RESET != 0 && HV_GUEST_RESET != 1
#error hv_config.h: HV_GUEST_RESET is 0 or 1
#endif

/** 1: a triple fault of the guest resets the machine too. 0: it ends the run as
 * GUEST SHUTDOWN or GUEST TRIPLE FAULT. The board can cause one itself, by a
 * wrong exception for example, and a machine that started again would repeat it
 * without an end, with BootNext renewed each time. So 0 is the default; only the
 * image reset-fixture-shutdown has 1. Its MASK bit is HvCfgTripleFaultReset. */
#ifndef HV_TRIPLE_FAULT_RESET
#define HV_TRIPLE_FAULT_RESET (HV_RESET_FIXTURE == 4)
#endif
#if HV_TRIPLE_FAULT_RESET != 0 && HV_TRIPLE_FAULT_RESET != 1
#error hv_config.h: HV_TRIPLE_FAULT_RESET is 0 or 1
#endif
#if HV_TRIPLE_FAULT_RESET && !HV_GUEST_RESET
#error hv_config.h: HV_TRIPLE_FAULT_RESET is built with HV_GUEST_RESET = 1 only
#endif

/** Bit of each component in the MASK and DEF fields of the `HV:CFG` line.
 * A new component takes the next free bit; a bit is never reused. The next free
 * bit is 17 (20000h). */
enum {
    HvCfgNpt      = 1 << 0,
    HvCfgEvent    = 1 << 1,
    HvCfgCpu      = 1 << 2,
    HvCfgFwcfg    = 1 << 3,
    HvCfgDisk     = 1 << 4,
    HvCfgBoot     = 1 << 5,
    HvCfgCounters = 1 << 6,
    HvCfgProfile  = 1 << 7,
    HvCfgAll      = (1 << 8) - 1,
    HvCfgForcedExit = 1 << 8,  /* not a component: not in HvCfgAll */
    HvCfgGuestReset = 1 << 9,  /* nor is this one, and never in DEF */
    HvCfgDiskCache  = 1 << 10, /* the same */
    HvCfgTripleFaultReset = 1 << 11, /* the same */
    HvCfgNoWire     = 1 << 12, /* the same; set when HV_WIRE is 0 */
#if HV_IP_LINK /* two more names change the order in which cl lays out the constants of other images */
    HvCfgLink       = 1 << 13, /* the same; HV_IP_LINK */
    HvCfgLinkShared = 1 << 14, /* the same; HV_IP_LINK_SHARED */
#endif
#if HV_IP_PACKETS
    HvCfgPackets    = 1 << 15, /* the same; HV_IP_PACKETS */
#endif
#if HV_TRAP_PARTS
    HvCfgTrapParts  = 1 << 16  /* the same; HV_TRAP_PARTS */
#endif
};
#if HV_TRAP_PARTS
#define HV_CFG_TRAP_PARTS HvCfgTrapParts
#else
#define HV_CFG_TRAP_PARTS 0
#endif
#if HV_IP_PACKETS
#define HV_CFG_PACKETS HvCfgPackets
#else
#define HV_CFG_PACKETS 0
#endif
#if HV_IP_LINK
#define HV_CFG_LINK (HvCfgLink | HV_IP_LINK_SHARED * HvCfgLinkShared)
#else
#define HV_CFG_LINK 0
#endif
/** Components compiled into this image. */
#define HV_CFG_MASK (HV_DBG_NPT * HvCfgNpt | HV_DBG_EVENT * HvCfgEvent | HV_DBG_CPU * HvCfgCpu | \
                     HV_DBG_FWCFG * HvCfgFwcfg | HV_DBG_DISK * HvCfgDisk | HV_DBG_BOOT * HvCfgBoot | \
                     HV_DBG_COUNTERS * HvCfgCounters | HV_WITH_EXIT_PROFILE * HvCfgProfile | \
                     HV_FORCED_EXIT * HvCfgForcedExit | HV_GUEST_RESET * HvCfgGuestReset | \
                     HV_DISK_CACHE * HvCfgDiskCache | HV_TRIPLE_FAULT_RESET * HvCfgTripleFaultReset | \
                     !HV_WIRE * HvCfgNoWire | HV_CFG_LINK | HV_CFG_PACKETS | HV_CFG_TRAP_PARTS)
/** What HV_BUILD_DEBUG alone selects, and the forced exit where it is on by
 * default. MASK ^ DEF includes the profile bit in bench, whether selected by
 * name or by `release +profile`. */
#define HV_CFG_DEFAULT_MASK ((HV_BUILD_DEBUG ? HvCfgAll : 0) | HV_FORCED_EXIT_DEFAULT * HvCfgForcedExit)

/** Fields of the `HV:CFG` line that the build supplies. HV_CFG_OPT is the
 * compiler's optimisation level as build.cmd chose it (1 = /O1, 2 = /O2;
 * 0 = not stated). HV_CFG_FIXTURE is the FIX field: 0 for the board that
 * starts at the reset vector and is otherwise unchanged; 1 to 3 the mode of
 * an event fixture guest (HV_EVENT_FIXTURE); 4 and 5 the multiprocessor
 * fixture and its absent-processor variant (HV_SMP_FIXTURE); 10h the clock
 * fault and 11h that of one of several vCPUs (HV_FAULT_CLOCK 1 and 2), 20h the
 * disk fault (HV_FAULT_DISK) and 80h the
 * changed DXE core (HV_FAULT_DXE_CORE), all on the board that starts at the
 * reset vector; 31h the TSC probe and 32h its negative (HV_TSC_PROBE); 41h to
 * 43h the multiprocessor fixture with HV_FAULT_SMP 1 to 3; 51h the forced-exit
 * guest, 52h its negative and 53h the same guest with the board's own timer
 * dead (HV_FEXIT_EVENTS); 61h the stress guest (HV_SMP_STRESS), 62h to 67h the
 * same with HV_FAULT_SMP 1 to 6; 70h the observation image of the processor
 * start (HV_APSTART_OBSERVE); 71h to 74h the multiprocessor fixture with start
 * pages the board must refuse (HV_SMP_FIXTURE 3 to 6), 75h its #DB storm
 * (HV_SMP_FIXTURE 7); 91h the event fixture and 94h the multiprocessor fixture
 * with HV_FAULT_REG, 90h more than without it; A1h the breakpoint guest and A2h
 * its negative (HV_BREAKPOINTS); B1h to B5h the reset fixture
 * (HV_RESET_FIXTURE 1 to 5); D0h the in-place hypervisor and D1h to E0h its
 * negatives (HV_FAULT_IP 1 to 16); E1h the look program (HV_IP_LOOK); E2h the guest for all
 * processors alone (HV_GUEST_ALONE), E3h to E7h its negatives (HV_FAULT_GUEST 1 to 5); E8h the
 * in-place hypervisor with a hidden PCI device (HV_IP_HIDE_CLASS), E9h and EAh its negatives
 * (HV_IP_HIDE_OPEN 1 and 2); EBh the in-place hypervisor that interrupts deliveries, ECh to EEh
 * its negatives (HV_IP_DELIVERY 1 to 4), 89h to 8Ch the same four with HV_IP_SCREEN; EFh the image
 * that times instructions (HV_IP_COST); 79h the one that asks the processors, 7Ah its negative (HV_IP_ASK_CPU 1 and 2);
 * F1h to F7h the loader that refuses (HV_IP_REFUSE 1 to
 * 7); F8h the in-place fixture in x2APIC mode (HV_IP_X2APIC), F9h and FAh the negatives of the
 * xAPIC page (HV_IP_PAGE_FAULT 1 and 2); FBh and FCh the in-place hypervisor with HV_FAULT_IP 17
 * and 18; FDh the loader with HV_IP_REFUSE 8; FEh the in-place fixture that sends without a
 * pause (HV_IP_STARVE); C3h the in-place hypervisor with hidden breakpoints armed by its guest, C4h
 * to C7h its negatives (HV_IP_BREAKPOINT 1 to 5); C8h the one that takes orders by the serial port,
 * C9h the same beneath its fixture, CAh, CBh, 9Ch, 7Bh and 7Ch the negatives (HV_IP_ORDERS 1 to 7); CCh the one
 * with a second nested root, CDh to CFh and C2h its negatives (HV_IP_VIEW 1 to 5); B9h the one that
 * copies written pages, BAh to BCh and 9Fh its negatives (HV_IP_TRACK 1 to 5); B6h the one that copies a
 * process, B7h and B8h its negatives (HV_IP_COPY 1 to 3); 99h the one with page traps, 9Ah, 9Bh and 9Eh its
 * negatives (HV_IP_TRAP 1 to 4); 76h the one with the call view, 77h and 78h its negatives (HV_IP_CALLS 1 to 3);
 * C0h the program for the network port alone, C1h and BFh its negatives, 95h the one for an AQtion port
 * (HV_IP_NET 1 to 4);
 * A3h the in-place hypervisor that closes everything around its device, A4h the same beneath its
 * fixture, A5h to A9h the negatives and AAh to ADh the guests that do what is forbidden
 * (HV_IP_LINK 1 to 11); AEh and AFh A3h and ADh with HV_FAULT_IP 19; BDh and BEh A3h with
 * HV_IP_LINK_START 1 and 2, 86h A4h with HV_IP_LINK_START 3;
 * 81h the in-place hypervisor that takes orders as packets over a chip that is not closed, 82h the one whose
 * guest is the cable, 83h to 85h and 9Dh the negatives (HV_IP_PACKETS 1 to 6); 87h the one for real use, with its port
 * closed, 88h the same beneath its fixture (HV_IP_PACKETS 1 with HV_IP_LINK 1 and 2);
 * 8Dh the one with an IOMMU of its own beneath its fixture, 8Eh and 8Fh the negatives (HV_IP_IOMMU 1 to 3), 97h the one
 * for the system on the disk, 98h its negative (HV_IP_IOMMU 4 and 5), 7Eh 8Dh with the way out of x2APIC mode, 7Fh its
 * negative (HV_IP_IOMMU 6 and 7); 6Ch and 6Dh 87h and 88h with an IOMMU of their own, 68h to 6Bh the negatives
 * (HV_UNIT_PORT with HV_IP_LINK 1 and 2, and with HV_IP_IOMMU 8 to 11). */
#ifndef HV_CFG_OPT
#define HV_CFG_OPT 0
#endif
#if HV_FAULT_REG && defined(HV_EVENT_FIXTURE)
#define HV_CFG_FIXTURE (0x90 + HV_EVENT_FIXTURE)
#elif HV_FAULT_REG
#define HV_CFG_FIXTURE (0x93 + HV_SMP_FIXTURE)
#elif defined(HV_EVENT_FIXTURE)
#define HV_CFG_FIXTURE HV_EVENT_FIXTURE
#elif HV_SMP_STRESS
#define HV_CFG_FIXTURE (0x61 + HV_FAULT_SMP)
#elif HV_FAULT_SMP
#define HV_CFG_FIXTURE (0x40 + HV_FAULT_SMP)
#elif defined(HV_SMP_FIXTURE) && HV_SMP_FIXTURE > 2
#define HV_CFG_FIXTURE (0x6e + HV_SMP_FIXTURE)
#elif defined(HV_SMP_FIXTURE)
#define HV_CFG_FIXTURE (3 + HV_SMP_FIXTURE)
#elif HV_FAULT_CLOCK == 2
#define HV_CFG_FIXTURE 0x11
#elif HV_FAULT_CLOCK
#define HV_CFG_FIXTURE 0x10
#elif HV_FAULT_DISK
#define HV_CFG_FIXTURE 0x20
#elif HV_FAULT_DXE_CORE
#define HV_CFG_FIXTURE 0x80
#elif HV_TSC_PROBE
#define HV_CFG_FIXTURE (0x30 + HV_TSC_PROBE)
#elif HV_FEXIT_EVENTS
#define HV_CFG_FIXTURE (0x50 + HV_FEXIT_EVENTS)
#elif HV_BREAKPOINTS
#define HV_CFG_FIXTURE (0xa0 + HV_BREAKPOINTS)
#elif HV_RESET_FIXTURE
#define HV_CFG_FIXTURE (0xb0 + HV_RESET_FIXTURE)
#elif HV_APSTART_OBSERVE
#define HV_CFG_FIXTURE 0x70
#elif HV_IP_REFUSE == 8
#define HV_CFG_FIXTURE 0xfd
#elif HV_IP_REFUSE
#define HV_CFG_FIXTURE (0xf0 + HV_IP_REFUSE)
#elif HV_IP_LOOK
#define HV_CFG_FIXTURE 0xe1
#elif HV_GUEST_ALONE
#define HV_CFG_FIXTURE (0xe2 + HV_FAULT_GUEST)
#elif HV_IP_X2APIC
#define HV_CFG_FIXTURE 0xf8
#elif HV_IP_PAGE_FAULT
#define HV_CFG_FIXTURE (0xf8 + HV_IP_PAGE_FAULT)
#elif HV_IP_STARVE
#define HV_CFG_FIXTURE 0xfe
#elif HV_UNIT_PORT && HV_IP_IOMMU > 7
#define HV_CFG_FIXTURE (0x60 + HV_IP_IOMMU)
#elif HV_UNIT_PORT
#define HV_CFG_FIXTURE (0x6b + HV_IP_LINK)
#elif HV_IP_PACKETS && HV_IP_LINK
#define HV_CFG_FIXTURE (0x86 + HV_IP_LINK)
#elif HV_IP_PACKETS == 6
#define HV_CFG_FIXTURE 0x9d
#elif HV_IP_PACKETS
#define HV_CFG_FIXTURE (0x80 + HV_IP_PACKETS)
#elif HV_IP_LINK_START == 3
#define HV_CFG_FIXTURE 0x86
#elif HV_IP_LINK_START
#define HV_CFG_FIXTURE (0xbc + HV_IP_LINK_START)
#elif HV_FAULT_IP == 19 && HV_IP_LINK == 1
#define HV_CFG_FIXTURE 0xae
#elif HV_FAULT_IP == 19
#define HV_CFG_FIXTURE 0xaf
#elif HV_IP_LINK
#define HV_CFG_FIXTURE (0xa2 + HV_IP_LINK)
#elif HV_IP_HIDE_CLASS
#define HV_CFG_FIXTURE (0xe8 + HV_IP_HIDE_OPEN)
#elif HV_FAULT_IP > 16
#define HV_CFG_FIXTURE (0xea + HV_FAULT_IP)
#elif HV_IP_SCREEN
#define HV_CFG_FIXTURE (0x88 + HV_IP_DELIVERY)
#elif HV_IP_DELIVERY
#define HV_CFG_FIXTURE (0xea + HV_IP_DELIVERY)
#elif HV_IP_BREAKPOINT
#define HV_CFG_FIXTURE (0xc2 + HV_IP_BREAKPOINT)
#elif HV_IP_ORDERS > 5
#define HV_CFG_FIXTURE (0x75 + HV_IP_ORDERS)
#elif HV_IP_ORDERS == 5
#define HV_CFG_FIXTURE 0x9c
#elif HV_IP_ORDERS
#define HV_CFG_FIXTURE (0xc7 + HV_IP_ORDERS)
#elif HV_IP_VIEW == 5
#define HV_CFG_FIXTURE 0xc2
#elif HV_IP_VIEW
#define HV_CFG_FIXTURE (0xcb + HV_IP_VIEW)
#elif HV_IP_TRACK == 5
#define HV_CFG_FIXTURE 0x9f
#elif HV_IP_TRACK
#define HV_CFG_FIXTURE (0xb8 + HV_IP_TRACK)
#elif HV_IP_COPY
#define HV_CFG_FIXTURE (0xb5 + HV_IP_COPY)
#elif HV_IP_TRAP == 4
#define HV_CFG_FIXTURE 0x9e
#elif HV_IP_TRAP
#define HV_CFG_FIXTURE (0x98 + HV_IP_TRAP)
#elif HV_IP_CALLS
#define HV_CFG_FIXTURE (0x75 + HV_IP_CALLS)
#elif HV_IP_NET == 4
#define HV_CFG_FIXTURE 0x95
#elif HV_IP_NET == 3
#define HV_CFG_FIXTURE 0xbf
#elif HV_IP_NET
#define HV_CFG_FIXTURE (0xbf + HV_IP_NET)
#elif HV_IP_IOMMU > 5
#define HV_CFG_FIXTURE (0x78 + HV_IP_IOMMU)
#elif HV_IP_IOMMU > 3
#define HV_CFG_FIXTURE (0x93 + HV_IP_IOMMU)
#elif HV_IP_IOMMU
#define HV_CFG_FIXTURE (0x8c + HV_IP_IOMMU)
#elif HV_IP_COST
#define HV_CFG_FIXTURE 0xef
#elif HV_IP_ASK_CPU
#define HV_CFG_FIXTURE (0x78 + HV_IP_ASK_CPU)
#elif HV_INPLACE
#define HV_CFG_FIXTURE (0xd0 + HV_FAULT_IP)
#else
#define HV_CFG_FIXTURE 0
#endif
/** Layout version of the `HV:CFG` line (l1_handoff.c: stock_config_line). */
#define HV_CFG_LINE_VERSION 1

#if HV_DBG_NPT
#define HV_LOG_NPT(...) { __VA_ARGS__ }
#else
#define HV_LOG_NPT(...) ((void)0)
#endif
#if HV_DBG_EVENT
#define HV_LOG_EVENT(...) { __VA_ARGS__ }
#else
#define HV_LOG_EVENT(...) ((void)0)
#endif
#if HV_DBG_CPU
#define HV_LOG_CPU(...) { __VA_ARGS__ }
/** Marker name of a resumable outcome (an injected #UD or #GP, a CPUID leaf
 * answered with zero), logged as `HV:<name>`; null, and so never logged, when
 * the component is off. */
#define HV_CPU_MARK(name) (name)
#else
#define HV_LOG_CPU(...) ((void)0)
#define HV_CPU_MARK(name) ((const char *)0)
#endif
#if HV_DBG_FWCFG
#define HV_LOG_FWCFG(...) { __VA_ARGS__ }
#else
#define HV_LOG_FWCFG(...) ((void)0)
#endif
#if HV_DBG_DISK
#define HV_LOG_DISK(...) { __VA_ARGS__ }
#else
#define HV_LOG_DISK(...) ((void)0)
#endif
#if HV_DBG_BOOT
#define HV_LOG_BOOT(...) { __VA_ARGS__ }
#else
#define HV_LOG_BOOT(...) ((void)0)
#endif
#if HV_TRAP_PARTS
#define HV_LOG_PARTS(...) { __VA_ARGS__ }
#else
#define HV_LOG_PARTS(...) /* nothing, not even ((void)0): with that cl lays out the constants of one image in another order */
#endif
#endif
