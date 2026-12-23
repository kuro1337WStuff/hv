/** @file State of the stock board, sorted by owner.
 *
 * The run loop used to find everything through one pointer: the address of
 * the VMCB, which is also the base of the control arena. The records here
 * give each owner its own name, so that a function is handed what it may
 * touch:
 *  - StockVcpu: what one processor of the guest owns;
 *  - StockBoard: what the one emulated board owns, shared by its vCPUs;
 *  - StockCpu: what one physical processor of the machine owns while it
 *    runs a guest.
 * One processor runs one vCPU for the life of the board. The board has one
 * vCPU, or with HV_STOCK_SMP = 2 one for each processor that can run one
 * (stock_board_join.h). Every address in the records of vCPU 0 and of the
 * first processor is the address the run loop derived from the arena base
 * before there were records; lab/tests/stock_vcpu_layout_test.c compares the
 * two for arbitrary bases.
 *
 * Include after the fixed VMCB and the stock memory layout (fixed_vmcb.h,
 * w01_memory.h), like stock_switch.h. */
#ifndef HV_STOCK_VCPU_H
#define HV_STOCK_VCPU_H
#include "stock_switch.h"
#include "stock_exit_msr.h"
#include "stock_npt_fault.h"
#include "stock_event.h"
#include "stock_xapic.h"
#include "stock_pei_ports.h"
#include "stock_exit_dispatch.h"
#include "stock_exit_profile.h"
#include "stock_last_call.h"
#if HV_FORCED_EXIT
#include "stock_forced_exit.h"
#endif
#include "hv_config.h"
#include "stock_clock.h"
#include "stock_board_lock.h"
#include "stock_board_stop.h"
#include "stock_smp_ipi.h"
#include "stock_event_kicks.h"
#if HV_STOCK_SMP >= 2
#include "stock_vcpu_words.h"
#include "stock_kick.h"
#include "stock_smp_npt.h" /* STOCK_SMP_SHOOT_NEVER */
#endif
#if HV_FAULT_CLOCK
#include "stock_clock_fault.h" /* StockClockFault: rule state of the clock-fault images */
#endif

/** Counters and the last-exit snapshot of one vCPU's run loop. All zero at
 * the cold state. Written by the run loop of that vCPU only; read after
 * the loop returned to report the stop. */
typedef struct {
    UINT64 entries; /**< VMRUNs of this vCPU; a count, not a bound */
    /** The last #VMEXIT, taken before any emulation: EXITCODE, EXITINFO1,
     * EXITINFO2, guest RIP, CS base, and RCX from the register frame. */
    UINT64 exitcode, info1, info2, rip, cs_base, rcx;
#if HV_DBG_COUNTERS
    UINT64 io, cpu, npf;
#endif
#if STOCK_EVENT_KICKS
    StockEventKicks event_kicks; /**< entries with an injected event, and those a kick ended */
#endif
#if HV_FAULT_CLOCK
    StockClockFault clock_fault; /* rule state of this run; zero at its start */
#endif
} StockRun;

/** With the forced exit and HV_DBG_COUNTERS: who holds the board lock for how
 * long (stock_hold_begin() to stock_hold_line(), stock_uefi.h). Only the end of
 * a wire session prints it, so there is none with HV_WIRE = 0. */
#define STOCK_HOLD_LINES (HV_FORCED_EXIT && HV_DBG_COUNTERS && HV_WIRE)
#if STOCK_HOLD_LINES
/** The longest hold of the board lock by one vCPU's processor since the record
 * was last printed, in ticks of the host's TSC: all of it, the part spent in
 * disk commands and the part spent copying the guest's picture. Then the exit
 * that processor had last taken, or ~0 before the first, and the guest RIP at
 * it. Written inside the lock: by that processor, and `tsc` is cleared by the
 * one that prints it. Cold: zero. */
typedef struct {
    UINT64 tsc, disk, picture, exitcode, rip;
} StockHold;
#endif

#if HV_STOCK_SMP >= 2
/** The last device access of one vCPU that was resumed because the guest's own
 * page tables no longer led to the reported address (stock_mmio_rewalk(),
 * stock_uefi.h). It counts for the next exit only: `at` is StockRun.entries of
 * the exit that was resumed. An INIT leaves it: the start state is real mode,
 * where stock_mmio_mov_exit() refuses before it walks. Cold: all zero. */
typedef struct {
    UINT64 at, gpa, info, rip; /**< that exit: its number, EXITINFO2, EXITINFO1, RIP */
    UINT64 va, wgpa;           /**< operand address; where the tables led, 0: nowhere */
} StockMmioRewalk;
#endif

/** What one processor of the guest (vCPU) owns.
 *
 * Ownership: the physical processor that runs this vCPU. That processor is
 * the only writer of the pages the pointers name and of every member, with two
 * exceptions on a board with several vCPUs: any processor sets bits of
 * `words.request` (stock_vcpu_words.h), and the holder of the board lock
 * latches an NMI message in `apic` (stock_smp_ipi.h). The guest reaches none
 * of it except through VMRUN and the entry stub.
 * Filled before the first entry by stock_vcpu_cold_first() (vCPU 0) or
 * stock_vcpu_cold_waiting() (the others, stock_vcpu_start.h). An INIT the
 * guest sends resets the members stock_vcpu_apply_init() names.
 *
 * Invariants: `vmcb` and `frame` are distinct 4 KiB aligned pages of the L1
 * reservation and stay bound for the life of the boot. */
typedef struct {
    /** VMCB page of this vCPU: control area and state save area (APM
     * vol. 2 §15.5.1: "a 4-Kbyte-aligned page that describes a virtual
     * machine to be executed"). FIELD() reads it through a local of this
     * name. */
    UINT8 *vmcb;
    /** The 14 general registers VMRUN does not switch (RBX, RCX, RDX, RBP,
     * RSI, RDI, R8-R15), in the order of the entry stub (vcpu_gpr.asm);
     * valid while the vCPU is stopped. */
    UINT64 *frame;
    /** Number of this vCPU, 0 up to the board's count (StockPeiPorts.vcpus)
     * minus one. It is also the vCPU's guest APIC ID, so `apic.id` holds the
     * same value. Decides what CPUID and APIC_BASE tell this vCPU. Fixed
     * before the first entry. Cold: 0. */
    unsigned index;
    /** Software storage of the MSRs the contract emulates from memory
     * (stock_msr_rows, backing Slot): MTRR, MCG_CTL, VM_CR, the C001_00xx
     * rows, TSC_AUX, DebugCtl, and the TSC bias (StockMsrSlotTscBias: guest
     * TSC minus the reference-derived TSC, set by a guest write of MSR 10h).
     * Written by stock_exit_msr() on this vCPU's own MSR exits, and DebugCtl
     * also by stock_msr_event_entered(), which clears it at an entry that
     * injects a #DB. Cold: all zero, so the guest TSC starts at the
     * reference-derived value; stock_vcpu_ready() then puts the processor
     * name into C001_0030h-C001_0035h and the LFENCE bit into C001_1029h. */
    StockMsrBank msr;
    /** Retry record of the nested-page-fault classifier (stock_npt_fault.h):
     * the address and RIP of the one spurious or unexplained fault of this
     * vCPU that was resumed and not yet superseded. Read and written by
     * stock_npf_gate() on this vCPU's own faults only. Cold: all zero (no
     * retry pending). On a board with several vCPUs the vCPU's own processor
     * also brings it up to date before every entry (stock_npf_look()), inside
     * the board lock. */
    StockNpfRetry npf_retry;
    /** Event state between two VMRUNs (stock_event.h): the EVENTINJ queue,
     * NMI pending and blocked, the VINTR and IRET windows and the V_IRQ
     * offer of this vCPU. stock_vcpu_ready() (stock_uefi.h) gives it its cold
     * state with stock_event_init() before the first entry; afterwards only
     * the event layer writes it, on this vCPU's own entries and exits. */
    StockEvents events;
    /** The six intercept vectors (VMCB 000h-014h) as the entry just left
     * ran with them: the policy rows (stock_policy_vectors) plus, in words
     * 0 and 3, the CR8-write and VINTR / IRET bits the event layer
     * requested for that entry. stock_vcpu_ready() (stock_uefi.h) fills it
     * before the first entry and the run loop rewrites words 0 and 3 after
     * every exit; the dispatcher reads it to decide whether an exit was
     * requested. */
    UINT32 policy[6];
    /** Local APIC of this vCPU (stock_xapic.h): timer, IRR/ISR, TPR, LDR/DFR,
     * ICR and the NMI latch. Written by this vCPU's own exits (xAPIC MMIO,
     * CR8, the event layer) and by the board devices those exits drive
     * (RTC edge, AHCI interrupt), which latch a vector in its IRR.
     * Cold: STOCK_XAPIC_COLD. */
    StockXapic apic;
    /** Entry count, last-exit snapshot and counters of this vCPU's loop. */
    StockRun run;
    /** Repeat detector of stock_page_exit (stock_uefi.h): `last_ep` is the
     * page of the last execute fault of this vCPU that an admission took,
     * `rep` how often in a row that page came back. Some of the repeats
     * print `HV:REPEXE`, which the result tools treat as a stop marker; on a
     * board with several vCPUs, where a repeat can be legal, they do not
     * (stock_repexe_head()). Cold: both zero. */
    UINT64 last_ep;
    unsigned rep;
#if HV_STOCK_SMP >= 2
    /** Nonzero once this vCPU's `HV:NPT:LOOP` line is out: one per boot, so an
     * INIT leaves it. Cold: 0. */
    UINT8 loop_told;
#endif
    /** What the MMIO owner did with this vCPU's last nested page fault
     * (stock_last_call.h). Cold: all zero. */
    StockMmioLast mmio;
#if HV_STOCK_SMP >= 2
    /** The one resume of a device access whose guest translation changed. */
    StockMmioRewalk rewalk;
#endif
    /** What the port owner did with this vCPU's last IOIO exit
     * (stock_last_call.h). Cold: all zero. */
    StockPortLast port;
    /** What the lazy page owners did last for this vCPU (stock_last_call.h).
     * Cold: all zero. */
    StockLazyLast lazy;
    /** Nonzero while this vCPU has retired a HLT and nothing has woken it.
     * Written by its own processor inside the board lock only: set when the
     * HLT is retired, cleared when the wait returns with a wake and by an
     * INIT (stock_vcpu_start.h). Another processor may read it inside the
     * lock, to decide whether any vCPU can still run. Cold: 0. */
    UINT8 halted;
#if HV_STOCK_SMP >= 2
    /** The request word and run state of this vCPU (stock_vcpu_words.h). Cold:
     * no request, host mode. */
    StockVcpuWords words;
    /** Epoch of the nested tables at this vCPU's last flush request
     * (stock_npt_world.h). stock_board_join_vcpu() makes it "never". */
    UINT64 flush_seen;
    /** Timer deadline in board ns this vCPU published while it waits; 0 = none
     * (stock_vcpu_wait.h). Cold: 0. */
    UINT64 deadline_ns;
    uint64_t lock_holder;   /**< 0, or 1 + the vCPU that held the board lock when this
                             * one gave up waiting for it (STOCK_BOARD_LOCK_NOBODY when unknown). */
    /** 1 from an applied STARTUP to the first #VMEXIT that shows 64-bit code,
     * or to an INIT: only then does stock_apstart_page() (stock_apstart.h) admit
     * anything for this vCPU. vCPU 0 never gets a STARTUP. Written by its own
     * processor inside the board lock. Cold: 0. */
    UINT8 pre_long;
    /** Writes stock_apstart_page() has admitted since the last STARTUP. Cold: 0. */
    UINT32 start_flips;
#if HV_APSTART_OBSERVE
    /** Steps of this start and those that got a line (stock_apstart_step).
     * Cold: 0. */
    UINT32 start_steps, start_lines;
#endif
#endif
#if STOCK_HOLD_LINES
    StockHold hold;
#endif
#if HV_WITH_EXIT_PROFILE
    /** Exit-cost timeline of this vCPU (stock_exit_profile.h). Cold: all
     * zero. */
    StockXprofTimeline xprof;
#endif
} StockVcpu;

/** Give the local APIC model of vCPU `index` its state after reset and INIT
 * (STOCK_XAPIC_COLD; APM vol. 2 Table 16-2, p. 1125). `index` is the vCPU's
 * number and its APIC ID (§16.3.3, p. 1126: the initial ID is the value of
 * CPUID Fn0000_0001_EBX[31:24]), which the constant initialiser cannot
 * carry. Every byte of the model is written, the NMI latch included.
 * Writes the model only. */
static inline void stock_vcpu_apic_cold(StockXapic *apic, unsigned index)
{
    static const StockXapic cold=STOCK_XAPIC_COLD;
    const UINT8 *from=(const UINT8 *)&cold;
    volatile UINT8 *to=(volatile UINT8 *)apic; /* freestanding image: no memcpy call */
    for (unsigned i=0;i<sizeof(*apic);++i) to[i]=from[i];
    apic->id=index;
}

/** Give the first vCPU its cold state and bind it to the pages the run
 * loop has always used for it: page Vmcb (the first page) of the control
 * arena as VMCB and page Code as register frame.
 * @param v     record to fill; every byte is written: zero first, so the
 *              cold state does not depend on what the storage held, then
 *              the members whose cold value is not zero.
 * @param arena base of the control arena (the L1 reservation).
 * Computes addresses and writes the record only: no page of the arena is
 * read or written, so the call may precede the cold reset of the arena. */
static inline void stock_vcpu_cold_first(StockVcpu *v, StockArena *arena)
{
    volatile UINT8 *bytes=(volatile UINT8 *)v; /* freestanding image: no memset call */
    for (unsigned i=0;i<sizeof(*v);++i) bytes[i]=0;
    v->vmcb=w01_page(arena,Vmcb);
    v->frame=w01_table(arena,Code);
    stock_vcpu_apic_cold(&v->apic,0);
}

/** Give the guest's DR0-DR3 their value after RESET and INIT, 0 (APM vol. 2
 * Table 14-1, p. 966). They live in the processor, not in the VMCB, so call
 * this on the vCPU's own processor only: before its first entry and when it
 * takes an INIT. */
static inline void stock_vcpu_debug_addresses_cold(void)
{
    __writedr(0,0); __writedr(1,0); __writedr(2,0); __writedr(3,0);
}

/** What the one emulated Q35 board owns: state every vCPU of the board
 * shares.
 *
 * Ownership: the board. Given its cold state once by stock_board_cold()
 * (stock_uefi.h) on the first processor, before the first entry. From the
 * start of the run loop to the board's stop, every member that still changes
 * is read and written by the holder of `lock` only, except `lock` and `stop`
 * themselves.
 *
 * The vCPU count is `ports.vcpus` (stock_pei_ports.h), cold 1; the board
 * keeps no second copy.
 *
 * Invariants: `arena`, `features` and `vector5` do not change after the cold
 * call. */
typedef struct {
    /** The board's control arena (StockArena, w01_memory.h). */
    StockArena *arena;
    /** The board lock (stock_board_lock.h) and the board's one stop
     * (stock_board_stop.h). Cold: free, running. */
    StockBoardLock lock;
    StockBoardStop stop;
#if STOCK_HOLD_LINES
    /** The vCPU that took the lock last, the TSC then, and the TSC at the first
     * take of all. Written by the holder. Cold: zero. */
    StockVcpu *holder;
    UINT64 hold_from, hold_epoch;
#endif
    /** The message router (stock_smp_ipi.h): one record per vCPU, in storage
     * the caller of stock_board_cold() supplies. A record holds the inbox
     * through which anything but the vCPU's own processor requests a vector;
     * stock_vcpu_ready() (stock_uefi.h) binds it to the vCPU's local APIC.
     * With one vCPU nothing posts to it. */
    StockSmpIpi router;
#if HV_STOCK_SMP >= 2
    /** What the processors of several vCPUs share (stock_board_join.h). Set
     * before the first entry when the board has more than one vCPU; else NULL. */
    struct StockBoardSmp *smp;
#endif
    /** The devices: PCI configuration, fw_cfg cursor, ramfb latch, PIC,
     * I/O APIC, HPET, UART, PM1, AHCI (stock_pei_ports.h). The local APIC
     * is not a board device: it is StockVcpu.apic. */
    StockPeiPorts ports;
    /** CPUID Fn8000_000A_EDX of the first processor, as admitted. */
    UINT32 features;
    /** Intercept vector 5 (VMCB 014h) as admitted by
     * stock_cpu_host_ready(); the per-entry gate compares the VMCB with it. */
    UINT32 vector5;
    /** Next periodic edge of the board's RTC, in ns since the board's
     * epoch, also while its interrupt is off; 0 = no beat yet, or rate 0.
     * Written by stock_rtc_tick() only. Cold: 0. */
    UINT64 rtc_next_ns;
#if HV_FORCED_EXIT && HV_STOCK_SMP >= 2
    /** Which vCPU's processor has armed its own timer for that edge
     * (stock_forced_exit.h). Cold: nobody. */
    StockFexitCover rtc_cover;
#endif
    /** The board clock (stock_clock.h), started by stock_board_cold() and
     * sampled by the run loop once per exit, and on each pass while the vCPU
     * is halted. The devices read "now" as the latest value minus the epoch
     * (stock_elapsed_ns) and the guest TSC is derived from the same two
     * (stock_tsc_base). With one vCPU the latest value is that vCPU's sample
     * of the current exit. */
    StockBoardClock clock;
    /** First observations of the firmware phase, zero until made: the PC
     * of the first port exit inside the SEC image, and the address of the
     * first admitted fetch fault in the PEI firmware volume. */
    UINT64 sec_ip, pei_fault;
#if HV_DBG_CPU
    /** Log throttle of the markers of resumable outcomes, one slot per
     * marker name (stock_exit_mark_due). One per board, so that a marker
     * is throttled once however many vCPUs raise it. Cold: all zero. */
    StockMarkLog marks;
    /** The refused MSR accesses that have had their line. One per board, for
     * the same reason. Cold: all zero. */
    StockMsrRefusedLog msr_refused;
#endif
} StockBoard;
/* The cold copy of the devices used to size itself by the run loop's local
 * StockPeiPorts; it sizes itself by this member now. Same bytes. */
_Static_assert(sizeof(((StockBoard *)0)->ports)==sizeof(StockPeiPorts),"the board's devices are one StockPeiPorts");

/** What one physical processor owns while it runs a guest: the pages its
 * own host state is saved in, and the extended-state facts admitted for it.
 *
 * Ownership: the processor the record describes. The first processor fills
 * every record once, its own with stock_cpu_bind_first() and the others' with
 * stock_smp_bind_cpu() (stock_smp.h), before the described processor's first
 * VMRUN. Afterwards that processor writes `clock` and, with several vCPUs,
 * `kick_blocked`; `kick` is written by it and by every processor that sends it
 * a kick (stock_kick.h); nothing else changes. The pages are never reachable
 * from the guest.
 *
 * Invariants: the four pages are distinct, 4 KiB aligned and private to
 * this processor; `banks` is two consecutive pages (StockXstatePair). */
typedef struct {
    /** Host save area: the page whose address this processor's VM_HSAVE_PA
     * MSR holds while a guest may run. "The 64-bit read/write VM_HSAVE_PA
     * MSR holds the physical address of a 4KB block of memory where VMRUN
     * saves host state, and from which #VMEXIT reloads host state" (AMD64
     * Architecture Programmer's Manual Volume 2, publication 24593
     * Rev. 3.46, §15.30.4). Written by the processor only. */
    UINT8 *hsave;
    /** Page that receives this processor's copy of the host GDT
     * (W01PrepareHostGdt); GDTR points into it while a guest may run. */
    UINT8 *host_gdt;
    /** Page the entry stub stores the host's VMSAVE state in before VMRUN
     * and reloads it from after #VMEXIT (StockSwitch; the register list is
     * that of APM vol. 2 §15.5.2). */
    UINT8 *ext_host;
    /** Extended-state images the entry stub switches: the host image of
     * this processor first, then the guest image of the vCPU bound to it.
     * One pointer, because StockSwitch takes one and finds the guest image
     * one page behind the host image. */
    StockXstatePair *banks;
    /** XSAVE area size of this processor (stock_xstate_cpu_bytes) and its
     * XCR0, both as read at admission. stock_switch_enter compares the
     * live XCR0 with `xcr0` before every entry. */
    unsigned xstate_bytes;
    UINT64 xcr0;
    /** This processor's side of the board clock (stock_clock.h): its latest
     * reading of the source, written by it at every sample. Cold: zero. */
    StockCpuClock clock;
#if HV_STOCK_SMP >= 2
    /** Kicks sent to this processor and NMIs it took (stock_kick.h): the one
     * part of the record other processors write. */
    StockKick kick;
    /** This processor's slot (stock_smp.h); the vCPU numbers have no gaps,
     * the slots do. */
    UINT32 slot;
    /** Nonzero once this processor's ICR did not become ready: it sends no
     * further kick. */
    UINT8 kick_blocked;
#endif
#if HV_FORCED_EXIT
    /** The forced exit of this processor: its timer's rate, what is armed
     * and what to put back (stock_forced_exit.h). Cold: all zero, from the
     * static storage of the record; filled by stock_fexit_start()
     * (stock_uefi.h). */
    StockFexit fexit;
#endif
} StockCpu;

/** Bind the record of the first processor (the one that runs vCPU 0) to the
 * pages it has always used: HostSave, W01HostGdt, W01ExtHost and the
 * StockHostX/StockGuestX pair of the control arena.
 * @param cpu          record to fill; every member is written (`fexit` of a
 *                     forced-exit image is not: stock_fexit_start fills it).
 * @param arena        base of the control arena (the L1 reservation).
 * @param xstate_bytes successful result of stock_xstate_cpu_bytes() on this
 *                     processor.
 * @param xcr0         XCR0 of this processor at the same moment.
 * Computes addresses only: no page is read or written. */
static inline void stock_cpu_bind_first(StockCpu *cpu, StockArena *arena, unsigned xstate_bytes, UINT64 xcr0)
{
    cpu->hsave=w01_page(arena,HostSave);
    cpu->host_gdt=w01_page(arena,W01HostGdt);
    cpu->ext_host=w01_page(arena,W01ExtHost);
    cpu->banks=stock_cpu_banks(arena);
    cpu->xstate_bytes=xstate_bytes;
    cpu->xcr0=xcr0;
    cpu->clock.last_raw=0;
}
#endif
