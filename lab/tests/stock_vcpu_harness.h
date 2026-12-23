/* Host harness for the run loop of the stock board: firmware/stock_uefi.h
 * compiled as it is, with the processor replaced by a script.
 *
 * The firmware's own stock_board_cold(), stock_vcpu_cold_first(),
 * stock_cpu_bind_first(), stock_vcpu_ready() and stock_run_vcpu() run here
 * unchanged. What a
 * host process cannot do is replaced at four seams:
 *  - StockSwitch (the entry stub, stock_switch.asm) is harness_switch
 *    below: it records its four arguments, calls the test's entry hook and
 *    writes the next scripted #VMEXIT into the VMCB it was given;
 *  - __readmsr reads the reference counter 40000020h and EFER from the
 *    harness, and CR0, CR4 and XCR0 are harness values;
 *  - CPUID and the MTRRs behind the nested-page-table plan are the two
 *    seams the other nested-page-table tests use;
 *  - serial output and the outer display are captured or dropped.
 * No guest instruction runs and nothing privileged is executed:
 * run_standalone_l2 (admission, GDT, HSAVE, CLGI) is compiled and never
 * called.
 *
 * With HV_FORCED_EXIT=1 there are two more seams: the run loop's STI and CLI
 * set a flag a test reads, and the processor's own local APIC is
 * harness_apic behind harness_fexit_ops (harness_fexit_start).
 *
 * Like the firmware image itself this needs the staged build inputs: the
 * edk2 headers under build\tools, build\w01_pin.h, and stock_pei_pins.h of
 * one built configuration (any `firmware\build.cmd l1-stock-uefi ...`).
 * The includer's compile line gives the three include directories; see
 * stock_vcpu_state_test.c. Windows host only: guest DRAM is 2 GiB of
 * reserved address space, committed where touched. */
#ifndef STOCK_VCPU_HARNESS_H
#define STOCK_VCPU_HARNESS_H
#include <Uefi.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <setjmp.h>
/* windows.h is not included: its BOOLEAN is not the firmware's. */
__declspec(dllimport) void *__stdcall VirtualAlloc(void *address, size_t bytes,
                                                   unsigned long type, unsigned long protect);
enum { HARNESS_MEM_COMMIT=0x1000, HARNESS_MEM_RESERVE=0x2000, HARNESS_PAGE_NOACCESS=1, HARNESS_PAGE_READWRITE=4 };

#ifndef HV_STANDALONE_L2
#define HV_STANDALONE_L2 1
#endif
#ifndef HV_STOCK_UEFI
#define HV_STOCK_UEFI 1
#endif
#ifndef HV_STOCK_DRAM
#define HV_STOCK_DRAM 1
#endif

/* ---- seams: the host processor as the firmware reads it ---- */
static UINT64 harness_clock=1000000; /* reference counter 40000020h, 100 ns ticks; advances by 7 per read */
static UINT64 harness_clock_reads;   /* how often it was read */
static UINT64 harness_cr0=0x80050033ull, harness_cr4=(1u<<5)|(1u<<9)|(1u<<18), harness_xcr0=7;
/** Called before every reading of the reference counter. */
static void (*harness_on_clock)(void);
static UINT64 harness_apic_base; /* MSR 1Bh when nonzero; else harness_on_msr answers it */
static UINT64 harness_pat=0x0007040600070406ull; /* the host's PAT, MSR 277h */
/** L1's page tables with CR3 = 1000h: every address mapped to itself by 1 GiB
 * leaves of PAT index 0. */
static UINT64 harness_table_read(UINT64 table, unsigned index)
{
    if (table==0x1000) return (0x100000+(UINT64)index*0x1000)|7;
    return ((table-0x100000)>>12<<39)|((UINT64)index<<30)|0x83;
}
#define STOCK_HOST_TABLE_READ(table_pa,index) harness_table_read((table_pa),(index))
/** Answers every MSR the harness has no value for; without it they read 0. */
static UINT64 (*harness_on_msr)(unsigned index);
static UINT64 harness_efer=0x1d01; /* SCE, LME, LMA, NXE, SVME; no FFXSR */
static UINT64 harness_msr(unsigned index)
{
    if (index==0x40000020u) { ++harness_clock_reads; if (harness_on_clock) harness_on_clock(); return harness_clock+=7; }
    if (index==0xc0000080u) return harness_efer;
    if (index==0x1bu && harness_apic_base) return harness_apic_base;
    if (index==0x277u) return harness_pat;
    return harness_on_msr ? harness_on_msr(index) : 0;
}
#define __readmsr(index) harness_msr((unsigned)(index))
#define __readcr0() harness_cr0
#define __readcr4() harness_cr4
#define _xgetbv(index) harness_xcr0
#ifndef __writedr
/** The processor's debug registers, as the firmware writes them. */
static UINT64 harness_dr[8];
#define __writedr(index,value) ((void)(harness_dr[index]=(UINT64)(value)))
#define __readdr(index) (harness_dr[index])
#endif
static void harness_cpuid(int r[4], int leaf)
{
    r[0]=r[1]=r[2]=r[3]=0;
    if (leaf==1) r[3]=1<<12;
    if ((unsigned)leaf==0x80000008u) r[0]=48;
    if ((unsigned)leaf==0x8000000au) { r[1]=0x8000; r[3]=1|(1<<6); }
    if ((unsigned)leaf==0x80000001u) r[3]=1<<26;
}
static UINT64 harness_mtrr(UINT32 index) /* one write-back range over everything */
{
    switch (index) {
    case 0xfe: return 0x508;
    case 0x2ff: return 0xc00;
    case 0x200: return 6;
    case 0x201: return 0x800;
    default: return 0;
    }
}
#define STOCK_NPT_RDMSR(index) harness_mtrr((UINT32)(index))
#define STOCK_NPT_CPUID(regs,leaf) harness_cpuid(regs,leaf)

/* ---- the firmware, as firmware/l1_handoff.c includes it ---- */
#include "../../firmware/hv_config.h"
#ifdef HV_OUTER_NVME /* as firmware/l1_handoff.c: the disk backend before the board */
#include "../../firmware/outer_nvme.h"
#endif
#include "../../firmware/stock_dram.h"
static Q35LowRam stock_ram;
#include "../../firmware/fixed_vmcb.h"
static void pkg_observe(const char *label, UINT64 value);
#if HV_FORCED_EXIT
static unsigned harness_if, harness_stis; /* host RFLAGS.IF as the run loop leaves it; STIs executed */
#define _enable() (harness_if=1, ++harness_stis)
#define _disable() (harness_if=0)
#if HV_STOCK_SMP >= 2 /* StockSmpRunAp() sets up the timer of its processor */
static const void *harness_other_ops(void);
static UINT8 *harness_other_idt(void);
#define STOCK_FEXIT_OTHER_OPS harness_other_ops()
#define STOCK_FEXIT_OTHER_IDT harness_other_idt()
#endif
#endif
#include "../../firmware/stock_uefi.h"

#if HV_FORCED_EXIT
/* stock_forced_exit.asm: only run_standalone_l2 names these. Its window finds
 * what the one of harness_fexit_ops finds. */
const UINT64 StockDlGateTargets[StockFexitGates]={1};
static void harness_window(void *context, StockFexitCounts *counts);
void StockDlWindow(StockFexitCounts *counts) { harness_window(NULL,counts); }
#if HV_STOCK_SMP >= 2
UINT64 StockDlNmiNext, StockDlFaultNext;
#endif

/** The local APIC of each processor: an xAPIC with six LVT entries whose timer
 * counts 5 per 100 ns of the harness clock. A test sets `pending` for an
 * expired timer and the other switches for what the window finds. A test that
 * runs several processors says in harness_processor which one runs. */
enum { HarnessProcessors=8 };
static unsigned harness_processor;
#define harness_apic harness_apics[harness_processor]
static struct {
    UINT32 reg[0x60];
    UINT64 loaded_at, vm_cr;
    int pending, take_nothing, spurious, stray, nmi;
    int lost;         /* a count that ends requests nothing */
    unsigned post_in; /* unless this many reads of IRR later */
    unsigned windows, eois, writes, reads;
    unsigned open_if; /* windows opened with host IF still 1; the window's contract is IF = 0 */
    struct { unsigned offset; UINT32 value; UINT64 clock_reads; } log[64];
    int refuse;       /* the count never ends: the setup refuses with "HOST TIMER" */
    int setting_up;   /* until the first entry: see harness_apic_clock */
    int clock_read;   /* the clock was read since the last register access */
} harness_apics[HarnessProcessors];
static uint32_t harness_apic_read(void *context, unsigned offset)
{
    (void)context;
    ++harness_apic.reads; harness_apic.clock_read=0;
    if (offset==StockFexitIrr+0x70) {
        if (harness_apic.post_in && !--harness_apic.post_in) harness_apic.pending=1;
        return harness_apic.reg[offset/16]|(UINT32)(harness_apic.pending!=0)<<(StockFexitTimerVector&31);
    }
    if (offset!=StockFexitCurrentCount) return harness_apic.reg[offset/16];
    harness_clock+=10; /* time passes while a count is polled */
    const UINT64 gone=(harness_clock-harness_apic.loaded_at)*5;
    const UINT32 initial=harness_apic.reg[StockFexitInitialCount/16];
    if (harness_apic.refuse && !(harness_apic.reg[StockFexitTimerLvt/16]&0x10000u)) return initial;
    if (gone<initial) return initial-(UINT32)gone;
    if (initial && !(harness_apic.reg[StockFexitTimerLvt/16]&0x10000u) && !harness_apic.lost) harness_apic.pending=1;
    return 0;
}
/** Called at each write to the local APIC, before it takes effect. */
static void (*harness_on_apic_write)(unsigned offset, UINT32 value);
static void harness_apic_write(void *context, unsigned offset, uint32_t value)
{
    (void)context;
    if (harness_on_apic_write) harness_on_apic_write(offset,value);
    const unsigned n=harness_apic.writes++;
    harness_apic.clock_read=0;
    if (n<64) {
        harness_apic.log[n].offset=offset; harness_apic.log[n].value=value;
        harness_apic.log[n].clock_reads=harness_clock_reads;
    }
    if (offset==StockFexitEoi) { ++harness_apic.eois; return; }
    harness_apic.reg[offset/16]=value;
    if (offset==StockFexitInitialCount) harness_apic.loaded_at=harness_clock;
}
/** While a processor other than the first sets its timer up, the readings that
 * bracket a register access are undisturbed: a rate measured across another
 * processor's turn is refused. Every further reading in a row is a wait: time
 * passes in large steps, and the hook lets others run. */
static uint64_t harness_apic_clock(void *context)
{
    (void)context;
    if (harness_apic.setting_up) {
        if (!harness_apic.clock_read) { harness_apic.clock_read=1; ++harness_clock_reads; return harness_clock+=7; }
        harness_clock+=20000;
    }
    return harness_msr(0x40000020u);
}
static uint8_t harness_in8(void *context, uint16_t port) { (void)context; (void)port; return 0; }
static void harness_out8(void *context, uint16_t port, uint8_t value) { (void)context; (void)port; (void)value; }
static uint64_t harness_vm_cr_read(void *context) { (void)context; return harness_apic.vm_cr; }
static void harness_vm_cr_write(void *context, uint64_t value) { (void)context; harness_apic.vm_cr=value; }
#if HV_STOCK_SMP >= 2
static int harness_nmi_pending; /* described with the other seams of several processors */
/** Has the count of the running processor ended? Then its interrupt waits and
 * ends the guest's run with exit 60h. A test whose guest runs until something
 * happens asks at each step; reading does not let time pass. */
static int harness_timer_due(void)
{
    const UINT32 initial=harness_apic.reg[StockFexitInitialCount/16];
    if (initial && !(harness_apic.reg[StockFexitTimerLvt/16]&0x10000u) && !harness_apic.lost &&
        (harness_clock-harness_apic.loaded_at)*5>=initial) {
        harness_apic.reg[StockFexitInitialCount/16]=0; /* a one-shot: once */
        harness_apic.pending=1;
    }
    return harness_apic.pending;
}
#endif
/** Called at each pass of the window, before it takes anything. */
static void (*harness_on_window)(void);
static void harness_window(void *context, StockFexitCounts *counts)
{
    (void)context;
    if (harness_on_window) harness_on_window();
    ++harness_apic.windows;
    harness_apic.open_if+=harness_if;
    if (harness_apic.spurious) ++counts->spurious;
    if (harness_apic.stray) { ++counts->stray; counts->vector=0xf5; }
    if (harness_apic.nmi) ++counts->nmi;
#if HV_STOCK_SMP >= 2
    if (harness_nmi_pending) { harness_nmi_pending=0; ++counts->nmi; } /* a kick that arrived behind step F's look */
#endif
    if (harness_apic.pending && !harness_apic.take_nothing) { ++counts->taken; harness_apic.pending=0; }
}
#if HV_DBG_BOOT
static void harness_mark(void *context, const char *line) { (void)context; stock_uart(line); }
#endif
static const StockFexitOps harness_fexit_ops={
    NULL, harness_apic_read, harness_apic_write, harness_apic_clock, harness_in8, harness_out8,
    harness_vm_cr_read, harness_vm_cr_write, harness_window,
#if HV_DBG_BOOT
    harness_mark
#endif
};
static UINT8 harness_idt[HarnessProcessors][4096];
static void harness_apic_cold(void)
{
    memset(&harness_apic,0,sizeof harness_apic);
    harness_apic.reg[StockFexitVersion/16]=0x00050010u;
    harness_apic.reg[StockFexitSvr/16]=0x1ffu;
}
#if HV_STOCK_SMP >= 2
static const StockFexitOps harness_fexit_other={
    NULL, harness_apic_read, harness_apic_write, harness_apic_clock, NULL, NULL,
    harness_vm_cr_read, harness_vm_cr_write, harness_window,
#if HV_DBG_BOOT
    NULL
#endif
};
/** The setup of the running processor begins: its APIC as an INIT left it, but
 * for what the test asked for. */
static const void *harness_other_ops(void)
{
    const int refuse=harness_apic.refuse;
    harness_apic_cold();
    harness_apic.refuse=refuse; harness_apic.setting_up=1; harness_apic.vm_cr=2; /* R_INIT is set at bring-up */
    return &harness_fexit_other;
}
static UINT8 *harness_other_idt(void) { return harness_idt[harness_processor]; }
#endif
/** A cold APIC and a cold forced-exit state on `cpu`, set up as
 * run_standalone_l2 does it; the log starts empty afterwards. Returns the
 * stop name of the setup, NULL when it succeeded. */
static const char *harness_fexit_start(StockCpu *cpu)
{
    UINT8 *const idt=harness_idt[harness_processor];
    harness_apic_cold();
    memset(&cpu->fexit,0,sizeof cpu->fexit);
    const char *stop=stock_fexit_start(&cpu->fexit,&harness_fexit_ops,idt,StockDlGateTargets,0);
    harness_apic.writes=0; harness_apic.eois=0; harness_apic.windows=0;
    return stop;
}
#endif

#if HV_STOCK_SMP >= 2
/* ---- seams of several processors: what the assembly of value 2 provides ---- */
/** An NMI message is pending at the processor under test. */
static int harness_nmi_pending;
/** Called where the processor under test sleeps, before the pending NMI is taken. */
static void (*harness_on_sleep)(void);
#if HV_FORCED_EXIT
static unsigned harness_absorb_if; /* absorb and sleep windows opened with host IF still 1 */
#endif
void StockAbsorbWindow(volatile int64_t *taken)
{
#if HV_FORCED_EXIT
    harness_absorb_if+=harness_if;
#endif
    if (harness_nmi_pending) { harness_nmi_pending=0; (void)_InterlockedIncrement64(taken); }
}
void StockSleepWindow(volatile int64_t *taken)
{
    if (harness_on_sleep) harness_on_sleep();
    StockAbsorbWindow(taken);
}
/** Where a processor that halts for good ends up: the test's setjmp, unless
 * the hook keeps it (a test that runs the processor on a fiber of its own). */
static jmp_buf harness_parked;
static void (*harness_on_park)(void);
__declspec(noreturn) void StockApPark(void) { if (harness_on_park) harness_on_park(); longjmp(harness_parked,1); }
void RunGprGuest(UINTN vmcb_pa, UINT64 frame[14]) { (void)vmcb_pa; (void)frame; }
void StockApLoadTables(const UINT8 *gdtr, const UINT8 *idtr, UINT16 tss) { (void)gdtr; (void)idtr; (void)tss; }
void StockApEntry(void) {}
/* Counted, and so two functions: the linker may fold equal ones into one. */
static unsigned harness_fault_marks, harness_nmi_gates;
void StockApFault(void) { ++harness_fault_marks; }
void StockNmiGate(void) { ++harness_nmi_gates; }
volatile long StockNmiBoardStop;
StockSmpApRow *StockApTable;
UINT32 StockApCount;
volatile UINT32 *StockApMarks[256];
UINT8 StockApEarlyIdtr[10];
#endif

/* ---- seams: output ---- */
static char harness_serial[1<<16];
/** Called with each piece of serial output before it is stored: another
 * processor may act between two pieces of one line, or time may pass. */
static void (*harness_on_uart)(const char *s);
static void stock_uart(const char *s)
{
    if (harness_on_uart) harness_on_uart(s);
    const size_t used=strlen(harness_serial), more=strlen(s);
    if (used+more<sizeof harness_serial) memcpy(harness_serial+used,s,more+1);
}
static void stock_uart_hex(UINT64 v)
{
    char b[17];
    b[16]=0;
    for (unsigned i=16;i;v>>=4) b[--i]="0123456789ABCDEF"[v&15];
    stock_uart(b);
}
static void pkg_observe(const char *label, UINT64 value) { (void)label; (void)value; }
static void stock_observe(const char *label, UINT64 value) { (void)label; (void)value; }
static unsigned harness_ramfb_binds;
static const StockPeiPorts *harness_ramfb_ports; /* the device record the loop handed to the display binding */
/** Called where the loop binds the display: after the clock sample of an exit
 * and after each sample of the halted vCPU's poll. */
static void (*harness_on_ramfb)(void);
static void stock_ramfb_bind(StockPeiPorts *board)
{
    ++harness_ramfb_binds; harness_ramfb_ports=board;
    if (harness_on_ramfb) harness_on_ramfb();
}
static void stock_scanout(uint64_t now_ns) { (void)now_ns; }
/* Host-table helpers of w01_switch.asm; only run_standalone_l2 names them. */
static int harness_host_gdt; /* the answer: 0 refuses the launch */
int W01PrepareHostGdt(UINT8 *page, UINT8 *gdtrs) { (void)page; (void)gdtrs; return harness_host_gdt; }
void W01LoadGdtr(const UINT8 *gdtr) { (void)gdtr; }

/* ---- the scripted processor ---- */
/** One #VMEXIT: `prepare` (may be null) changes guest state the way the
 * guest or the processor would before the exit, then the codes are stored
 * and nRIP is set `length` bytes behind RIP. */
typedef struct {
    UINT64 exitcode, info1, info2;
    unsigned length;
    void (*prepare)(UINT8 *vmcb, UINT64 *frame);
} HarnessExit;
static const HarnessExit *harness_script;
static unsigned harness_exits, harness_entries;
/** Arguments of the last StockSwitch call. */
static struct { UINTN vmcb_pa, ext_host_pa; UINT64 *frame; StockXstatePair *banks; } harness_seen;
/** Called at every entry with its ordinal (0 = first VMRUN), before the
 * scripted exit is written: what it reads is the state the entry runs with. */
static void (*harness_on_entry)(unsigned entry);
/** The board of the run in progress, and whether the run is due to have a take
 * of its lock refused: somebody else raised the stop before the loop ran, or in
 * the entry hook while the guest did. */
static const StockBoard *harness_board;
static int harness_refused;

void StockSwitch(UINTN vmcb_pa, UINT64 frame[14], UINTN ext_host_pa, StockXstatePair *banks)
{
    UINT8 *vmcb=(UINT8 *)vmcb_pa;
    harness_seen.vmcb_pa=vmcb_pa; harness_seen.frame=frame; harness_seen.ext_host_pa=ext_host_pa; harness_seen.banks=banks;
    const unsigned entry=harness_entries++;
#if HV_FORCED_EXIT
    harness_apic.setting_up=0;
#endif
    if (harness_on_entry) harness_on_entry(entry);
    if (harness_board && stock_board_stop_raised(&harness_board->stop)) harness_refused=1;
    if (entry>=harness_exits) { FIELD(UINT64,ExitCode)=~0ull; return; } /* script over: VMEXIT_INVALID ends the loop */
    const HarnessExit *e=&harness_script[entry];
    FIELD(UINT64,0x88)=0; /* EXITINTINFO: no delivery was interrupted */
    if (e->prepare) e->prepare(vmcb,frame);
    FIELD(UINT64,ExitCode)=e->exitcode; FIELD(UINT64,Info1)=e->info1; FIELD(UINT64,Info2)=e->info2;
    FIELD(UINT64,NextRip)=FIELD(UINT64,Rip)+e->length;
}

/* ---- one cold board with its memory ---- */
enum { HarnessVector5=0x15, HarnessXstateBytes=832 };
#define HARNESS_FEATURES ((UINT32)((1u<<3)|(1u<<7))) /* NRIPS, decode assists; no vNMI, no AVIC */

/** Host address of guest-physical 0: 2 GiB reserved once at the alignment
 * the board requires, nothing committed. */
static UINT8 *harness_dram(void)
{
    static UINT8 *dram;
    if (!dram) {
        UINT8 *reserve=VirtualAlloc(0,(size_t)(Q35_LOW_DRAM_BYTES+Q35_LOW_DRAM_ALIGNMENT),HARNESS_MEM_RESERVE,HARNESS_PAGE_NOACCESS);
        if (reserve) dram=(UINT8 *)(((UINTN)reserve+Q35_LOW_DRAM_ALIGNMENT-1)&~(UINTN)(Q35_LOW_DRAM_ALIGNMENT-1));
    }
    return dram;
}
/** Commit the host bytes behind a guest-physical range. */
static UINT8 *harness_ram(UINT64 gpa, UINT64 bytes)
{
    return VirtualAlloc(harness_dram()+gpa,bytes,HARNESS_MEM_COMMIT,HARNESS_PAGE_READWRITE);
}

/** Byte that fills arena page Vmcb of a harness arena: the vCPU under test
 * has its VMCB elsewhere, so nothing may use or change that page. */
enum { HarnessPoison=0xe7 };
static int harness_poison_kept(StockArena *arena)
{
    /* size_t: cl 19.50 at /O2 can take a register of which only the low half
     * was just tested for zero as a 32-bit index, high half and all. */
    for (size_t i=0;i<W01Page;++i) if (w01_page(arena,Vmcb)[i]!=HarnessPoison) return 0;
    return 1;
}

/** Cold control arena and the VMCB of a vCPU that is not a page of it.
 * The arena is cleared, page Vmcb poisoned, and gets the board's nested page
 * table over the DRAM model and the permission maps. The VMCB page is cleared
 * and gets the intercept policy, the addresses of those maps and of the
 * table, and a 64-bit CPL 0 guest at RIP 0xfffff80000001000 with interrupts
 * enabled and CR3 = 0. Returns 0 on success. */
static int harness_arena_cold(UINT8 *vmcb, StockArena *arena)
{
    if (!harness_dram()) return 1;
    __stosb(w01_page(arena,0),0,(size_t)W01Flash*W01Page);
    __stosb(w01_page(arena,Vmcb),HarnessPoison,W01Page);
    __stosb(vmcb,0,W01Page);
    if (!q35_low_ram_bind(&stock_ram,(UINTN)harness_dram(),Q35_LOW_DRAM_BYTES)) return 2;
    w01_memory(arena);
    /* Guest CR3 is 0: commit the page a diagnostic walk of the guest's own
     * tables reads first. It is zero, so every such walk ends there. */
    if (!harness_ram(0,W01Page)) return 4;
    FIELD(UINT32,Cs+4)=0xffffffffu; FIELD(UINT16,Cs+2)=0x29b;
    FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT64,Cr0)=0x80000033u; FIELD(UINT64,Cr4)=0x6f8;
    FIELD(UINT64,Dr7)=0x400; FIELD(UINT64,Flags)=0x202; FIELD(UINT64,Rip)=0xfffff80000001000ull;
    FIELD(UINT64,IopmPa)=(UINTN)w01_page(arena,Iopm);
    FIELD(UINT64,MsrpmPa)=(UINTN)w01_page(arena,Msrpm);
    FIELD(UINT64,NpEnable)=1; FIELD(UINT32,Asid)=1;
    FIELD(UINT64,NestedCr3)=(UINTN)w01_page(arena,Pml4);
    FIELD(UINT32,IntControl)=1u<<24;
    return stock_cpu_controls(vmcb,arena,HarnessVector5) ? 0 : 3;
}

/** Router records for stock_board_cold(): enough for the vCPUs a test numbers. */
static StockSmpIpiVcpu harness_records[4];
/** The board's lock and stop record as the last run left them. */
static StockBoardLock harness_lock_after;
static StockBoardStop harness_stop_after;

/** Run `count` scripted exits on vCPU `v`; returns the loop's stop reason.
 * The firmware runs a board once; a test runs one several times, so the
 * board's lock and stop record are cold again afterwards. */
static const char *harness_run(StockBoard *board, StockCpu *cpu, StockVcpu *v, const HarnessExit *script, unsigned count)
{
    harness_script=script; harness_exits=count; harness_entries=0;
#if HV_FORCED_EXIT
    /* A test that is not about the forced exit gets it set up here. As in
     * run_standalone_l2, the setup costs the board no time. `ops` and not
     * `installed` tells: a test may hand over a record filled with a pattern. */
    if (cpu->fexit.ops!=&harness_fexit_ops) {
        const UINT64 clock=harness_clock, reads=harness_clock_reads;
        if (harness_fexit_start(cpu)) return "HARNESS FORCED EXIT";
        harness_clock=clock; harness_clock_reads=reads;
    }
#endif
    harness_board=board; harness_refused=stock_board_stop_raised(&board->stop);
    const char *stop=stock_vcpu_ready(board,v);
    if (!stop) stop=stock_run_vcpu(board,cpu,v);
    harness_board=0;
    /* A run takes and releases the lock in pairs. A take that a stopped board
     * refuses leaves its ticket drawn and never served: one, and no more. */
    const long drawn=(long)((uint32_t)board->lock.next-(uint32_t)board->lock.serving);
    if (drawn!=harness_refused) {
        fprintf(stderr,"harness: the run left %ld tickets of the board lock outstanding, not %d (stop %s)\n",
                drawn,harness_refused,stop);
        exit(1);
    }
    harness_lock_after=board->lock; harness_stop_after=board->stop;
    memset(&board->lock,0,sizeof board->lock); memset(&board->stop,0,sizeof board->stop);
    return stop;
}
#endif
