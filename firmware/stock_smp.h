/** @file Bring-up of every logical processor for the stock UEFI profile:
 * roster, per-processor memory, AP start, per-processor SVM admission and
 * a one-instruction guest launched on each processor's own VMCB and host
 * save area (capability-map rows "Enable SVM on each logical processor" and
 * "BSP, then every AP: capability admission and launch").
 *
 * Naming: "processor" = logical processor of the machine this hypervisor
 * (L1 in the code's naming) runs on; slot 0 is the BSP, slot n >= 1 the
 * n-th other enabled processor of the firmware MADT. No guest vCPU is run
 * here: with HV_STOCK_SMP = 2 this file only holds the APs until the first
 * processor hands them over.
 *
 * Selection: HV_STOCK_SMP = 0 (build.cmd word `-smp`, and a compilation that
 * does not name it) compiles three empty hooks: the board has one vCPU and
 * starts no other processor. HV_STOCK_SMP = 1 admits and probes every
 * processor, then parks each AP. HV_STOCK_SMP = 2 does the same, but an
 * admitted and probed AP does not park: it holds until the first processor
 * hands it to the run loop (the join, below); build.cmd builds the board that
 * starts at the reset vector this way. Larger values are refused at compile
 * time.
 *
 * Control flow with HV_STOCK_SMP non-zero:
 *  - stock_smp_reserve()   BSP, boot services live: parse MADT, allocate.
 *  - stock_smp_map_check() BSP, on each final-memory-map attempt.
 *  - stock_smp_start()     BSP, after ExitBootServices, SVM already enabled
 *    on the BSP: BSP row + launch, then INIT-SIPI-SIPI to each AP in turn
 *    and a bounded wait for its record. Prints one line per processor.
 *  - StockSmpApMain()      each AP, on its own stack, called from
 *    stock_ap_entry.asm. An AP never prints: the BSP reports its record.
 *
 * The join (HV_STOCK_SMP = 2). The first processor builds whatever a second
 * one will read, asks stock_smp_bindable() for each slot, releases the ones
 * it binds with stock_smp_join() and waits in stock_smp_join_wait(). A
 * released AP software-enables its local APIC and calls StockSmpRunAp(),
 * which reports with stock_smp_arrived() and never returns. On its way out
 * the first processor calls stock_smp_leave(). No processor count is a
 * constant: the roster's count sizes every record, table and page. It cannot
 * exceed 255, the number of addressable 8-bit APIC ids (0..254), which is
 * also what a guest's xAPIC can address.
 *
 * A refused, failed or silent AP changes nothing for the BSP except the
 * line that names it. A silent AP is not a stopped AP: the BSP closes its
 * record and goes on, but cannot halt it. Such a processor may still be
 * running, and may after its TIMEOUT line adopt CR4/XCR0, set EFER.SVME,
 * run its one-instruction guest and park, also while the stock guest runs
 * on the BSP. It never joins: its publishing exchange fails on a closed
 * record. What it can still write: its own pages; its closed record;
 * its claim bit in the start table if it arrives only then; and, set by the
 * processor on its behalf, Accessed bits in the descriptors it loads and
 * in the shared launch-test NPT ("Dirty/Accessed bits are set as needed
 * in the nested page table", APM vol. 2 §15.25.7; the probe guest writes
 * nothing). The BSP uses none of these once it has printed that
 * processor's TIMEOUT line (in the tsc-probe image it still reads the facts
 * word of the closed record, for the HV:TSCP:SMP line that follows), and the
 * shared NPT not after its own probe.
 * The STAGE in a TIMEOUT line is a snapshot, not a final state.
 * Failure to restore the BSP's own VM_HSAVE_PA stops the boot before AP
 * startup or entry to the stock guest.
 *
 * Every BSP wait is bounded twice (stock_smp_wait.h): by the reference
 * clock and by a poll count that ends the wait when that clock does not
 * advance. The second case is reported as TIMEOUT:REFERENCE CLOCK and
 * ends AP start; the remaining processors are counted as skipped.
 *
 * AMD APM vol. 2: §15.4 and §15.30.4 (EFER.SVME, VM_HSAVE_PA), §15.5
 * (VMRUN), §15.17 (GIF), §16.5 (INIT and STARTUP messages), §14.1.3 Table
 * 14-1 (after INIT: CR0 "CD and NW are unchanged, Bit 4 (reserved) = 1,
 * All others = 0"; CR2/CR3/CR4 and EFER 0; MTRRs and XCR0 "Not modified";
 * other MSRs "Not modified, except IbsBufferBase[IbsBufferEn] = 0").
 */
#ifndef HV_STOCK_SMP_H
#define HV_STOCK_SMP_H
#include "hv_config.h"
#ifndef HV_STOCK_SMP
#define HV_STOCK_SMP 0
#endif
#if HV_STOCK_SMP > 2
#error HV_STOCK_SMP: only 0 (off), 1 (per-processor admission and launch) and 2 (hold for the run loop) exist
#endif

#if !HV_STOCK_SMP
/** Disabled build: no allocation, no ACPI access, no IPI, no output. */
static void stock_smp_reserve(EFI_BOOT_SERVICES *bs, EFI_SYSTEM_TABLE *st) { (void)bs; (void)st; }
static void stock_smp_map_check(const UINT8 *map, UINTN bytes, UINTN stride, UINT32 version)
{ (void)map; (void)bytes; (void)stride; (void)version; }
static const char *stock_smp_start(UINT8 *guest_vmcb, StockArena *arena) { (void)guest_vmcb; (void)arena; return NULL; }
static inline void stock_smp_leave(void) { }
#else
#include "stock_smp_admit.h"
#include "stock_smp_roster.h"
#include "stock_smp_host.h"
#include "stock_memory_type.h"
#include "stock_smp_tramp.h"
#include "stock_smp_wait.h"
#if HV_STOCK_SMP >= 2
#include "stock_kick.h" /* StockNmiGate, StockNmiBoardStop */
#include "stock_vcpu.h" /* StockCpu, StockVcpu: their pages are in the block */
#endif

extern void RunGprGuest(UINTN vmcb_pa, UINT64 frame[14]);
extern void StockApEntry(void);
extern void StockApFault(void);
extern void StockApLoadTables(const UINT8 *gdtr, const UINT8 *idtr, UINT16 tss);
__declspec(noreturn) extern void StockApPark(void);
/** One row of the start table: row n describes slot n + 1. */
typedef struct { UINT32 apic_id, claimed; UINT64 stack_top; } StockSmpApRow;
_Static_assert(sizeof(StockSmpApRow) == 16, "stock_ap_entry.asm steps 16 bytes per row");
/* stock_ap_entry.asm data: see the layout comment there. */
extern StockSmpApRow *StockApTable;
extern UINT32 StockApCount;
extern volatile UINT32 *StockApMarks[256];
extern UINT8 StockApEarlyIdtr[10];
#if HV_STOCK_SMP >= 2
/** The run loop of an application processor, defined by the caller of the
 * join, not in this file. Called once per released AP, on that AP, from
 * StockSmpApMain(). Never returns.
 * @param slot  the processor's slot, >= 1.
 * State at the call: GIF = 0 and RFLAGS.IF = 0; long mode on the first
 * processor's CR3 and CR0, with its CR4; XCR0 its XCR0; EFER with LME, NXE,
 * SCE from the start page and SVME; VM_HSAVE_PA = the slot's host save
 * page; VM_CR.R_INIT = 1; GDTR, IDTR, TR = the slot's own GDT, IDT
 * (vector 2 = StockNmiGate on IST1, every other vector the marking
 * fail-stop on IST1) and TSS; CS = 18h, DS = ES = SS = 10h, FS = GS = 0;
 * RSP on the slot's own stack; local APIC software enabled with no local
 * source able to deliver (stock_smp_apic_enable). The slot's VMCB and frame
 * pages hold the finished
 * probe and are free; its VMSAVE page, XSAVE pair and StockVcpu pages are
 * zero.
 * Obligation: the first guest entry on this processor requests a TLB flush
 * (TLB_CONTROL), as the first processor's does: its TLB may still hold what
 * the probe cached under ASID 1.
 * Obligation: call stock_smp_arrived(slot) once the processor is in the
 * first wait of the loop, or the first processor stops with PROCESSOR NO
 * ANSWER. */
__declspec(noreturn) extern void StockSmpRunAp(UINTN slot);
#endif

/** 4 KiB pages that hold `bytes`. */
#define STOCK_SMP_PAGES_OF(bytes) (((bytes) + EFI_PAGE_SIZE - 1) / EFI_PAGE_SIZE)

/** Page indices inside one processor's private pages (host-physical,
 * identity mapped, EfiLoaderData). The pages behind StockSmpFrame exist only
 * with HV_STOCK_SMP = 2: the page the entry stub keeps the host's VMSAVE
 * state in, the StockXstatePair of the processor and its vCPU, and the
 * StockVcpu and StockCpu records. */
enum {
    StockSmpStack = 0, StockSmpStackPages = 4, StockSmpIst = 4, StockSmpGdt, StockSmpIdt,
    StockSmpVmcb, StockSmpHsave, StockSmpFrame,
#if HV_STOCK_SMP >= 2
    StockSmpExtHost, StockSmpBanks,
    StockSmpVcpu = StockSmpBanks + 2,
    StockSmpCpuRecord = StockSmpVcpu + (int)STOCK_SMP_PAGES_OF(sizeof(StockVcpu)),
    StockSmpCpuPages = StockSmpCpuRecord + (int)STOCK_SMP_PAGES_OF(sizeof(StockCpu))
#else
    StockSmpCpuPages
#endif
};
/** Page indices of the block shared by all processors: launch-test NPT
 * (fixed_npt.h), its code page, all-ones IOPM (3) + MSRPM (2), early IDT. */
enum { StockSmpNpt = 0, StockSmpCode = NptTableCount, StockSmpMaps, StockSmpEarlyIdt = StockSmpMaps + 5,
       StockSmpSharedPages };
enum { StockSmpWaiting = 0, StockSmpStarted, StockSmpDone, StockSmpAbandoned };
enum { StockSmpTestMarker = 0x5350 }; /* guest: mov ax, 5350h; hlt */
#define STOCK_SMP_X2APIC_SVR_MSR UINT32_C(0x80f)
#define STOCK_SMP_SVR_ENABLE UINT32_C(0x100) /* APIC Software Enable */

/** What the first fail-stop of a processor left in its record; a later one
 * does not replace it (stock_ap_entry.asm, which writes these numbers). */
enum { StockSmpMarkNone = 0, StockSmpMarkHostFault = 1, StockSmpMarkForeignNmi = 2 };

/** One processor's record. `state` is the only word both the BSP and the
 * AP write (interlocked). `join` is written by the BSP only; `arrived` by
 * the owner only; `mark` by the owner's fail-stops only (StockSmpMark*), at
 * any time and once; `tsc` by both, also after StockSmpDone, by the turns of
 * stock_tsc_probe.h. Every other field is written by its owner processor
 * before it publishes StockSmpDone and read by the BSP after. */
typedef struct {
    volatile long state;
    volatile UINT32 stage;       /* 1 claimed, 2 own tables, 3 admitted, 4 SVM on, 5 guest entered, 6 done */
    UINT32 apic_id;
    StockSmpAdmit verdict;
    BOOLEAN launched, pass;
    volatile long join, arrived; /* HV_STOCK_SMP = 2 */
    volatile UINT32 mark;
#if HV_TSC_PROBE
    StockTscBox tsc;             /* tsc-probe image */
#endif
    UINT64 efer, hsave, exitcode, rip, next_rip, rax;
    StockMemoryRefusal memory;   /* set with the verdict StockSmpMemoryType */
    UINT8 gdtr[10], idtr[10];
    StockSmpRow row;
} StockSmpCpu;

/** Page offsets of the parts of the one block, behind the shared pages. */
typedef struct {
    UINTN records; /* StockSmpCpu[cpus] */
    UINTN ids;     /* UINT32[cpus]: the roster's APIC ids in MADT order */
    UINTN rows;    /* StockSmpApRow[cpus]; the first cpus - 1 are used */
    UINTN slots;   /* StockSmpCpuPages pages for each processor */
    UINTN pages;   /* size of the whole block */
} StockSmpLayout;

/** The block's layout for `cpus` processors (1..255, the count of the
 * roster). Pure. */
static StockSmpLayout stock_smp_layout(UINT32 cpus)
{
    StockSmpLayout l;
    l.records = StockSmpSharedPages;
    l.ids = l.records + STOCK_SMP_PAGES_OF((UINTN)cpus * sizeof(StockSmpCpu));
    l.rows = l.ids + STOCK_SMP_PAGES_OF((UINTN)cpus * sizeof(UINT32));
    l.slots = l.rows + STOCK_SMP_PAGES_OF((UINTN)cpus * sizeof(StockSmpApRow));
    l.pages = l.slots + (UINTN)cpus * StockSmpCpuPages;
    return l;
}

static struct {
    const char *refusal;             /* non-NULL: SMP is off for this boot, with this reason */
    StockSmpCensus census;
    UINT32 bsp_apic, cpus;           /* cpus = slots in use, BSP included */
    EFI_PHYSICAL_ADDRESS low, block; /* start page (< 1 MiB) and the page block */
    UINTN block_pages, slot_pages;   /* size of the block; page offset of slot 0 */
    BOOLEAN covered;                 /* both allocations found in the final memory map */
    UINT64 cr0, cr3, cr4, efer;      /* BSP values every AP adopts */
    UINT64 xcr0;                     /* BSP XCR0 every AP adopts; 0 = BSP has CR4.OSXSAVE clear, no XSETBV */
    UINT64 table_limit;              /* paging-structure pages at or above this are never read (stock_smp_host.h) */
    StockSmpCpu *cpu;                /* cpus records, in the block */
    StockArena *arena;               /* the board's control arena */
#if HV_STOCK_SMP >= 2
    UINT32 xsave_bytes;              /* BSP's XSAVE area size under xcr0; 0 with xcr0 = 0 */
    UINT64 vm_cr;                    /* BSP VM_CR before INIT redirection, valid while vm_cr_changed */
    BOOLEAN vm_cr_changed;
#endif
} stock_smp;

static UINT8 *stock_smp_shared(UINTN page) { return (UINT8 *)(UINTN)stock_smp.block + page * EFI_PAGE_SIZE; }
static UINT8 *stock_smp_page(UINTN slot, UINTN page)
{
    return stock_smp_shared(stock_smp.slot_pages + slot * StockSmpCpuPages + page);
}

static void stock_smp_real_cpuid(void *ctx, uint32_t leaf, uint32_t subleaf, uint32_t out[4])
{
    int r[4]; (void)ctx;
    __cpuidex(r, (int)leaf, (int)subleaf);
    for (unsigned i = 0; i < 4; ++i) out[i] = (uint32_t)r[i];
}
static uint64_t stock_smp_real_rdmsr(void *ctx, uint32_t msr) { (void)ctx; return __readmsr(msr); }
static void stock_smp_real_wrmsr(void *ctx, uint32_t msr, uint64_t value) { (void)ctx; __writemsr(msr, value); }
static const StockSmpCpuOps stock_smp_ops = { stock_smp_real_cpuid, stock_smp_real_rdmsr, stock_smp_real_wrmsr, NULL };

/** ACPI memory is identity mapped while boot services are live (UEFI 2.11
 * §2.3.4). Refuse null, non-canonical and wrapping ranges. */
static const uint8_t *stock_smp_acpi_map(void *ctx, uint64_t pa, uint32_t len)
{
    (void)ctx;
    return !pa || pa >= STOCK_IDENTITY_LIMIT || len > STOCK_IDENTITY_LIMIT - pa ? NULL : (const uint8_t *)(UINTN)pa;
}

/** Hook in EfiMain, boot services live, BSP only. Counts the processors of
 * the firmware's MADT, allocates the start page below 1 MiB plus one block
 * sized by that count (stock_smp_layout: shared pages, records, ids, start
 * table, per-processor pages; EfiLoaderData), then fills the roster into it.
 * Any failure records a named refusal; the boot continues without SMP.
 * No processor is touched and nothing is printed here. */
static void stock_smp_reserve(EFI_BOOT_SERVICES *bs, EFI_SYSTEM_TABLE *st)
{
    static const UINT8 acpi20[16] = { 0x71, 0xe8, 0x68, 0x88, 0xf1, 0xe4, 0xd3, 0x11,
                                      0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 };
    UINT64 rsdp = 0;
    for (UINTN i = 0; i < st->NumberOfTableEntries && !rsdp; ++i) {
        const UINT8 *g = (const UINT8 *)&st->ConfigurationTable[i].VendorGuid;
        UINTN same = 0;
        while (same < 16 && g[same] == acpi20[same]) ++same;
        if (same == 16) rsdp = (UINT64)(UINTN)st->ConfigurationTable[i].VendorTable;
    }
    if (!rsdp) { stock_smp.refusal = "NO ACPI 2.0 RSDP"; return; }
    StockMadtVerdict v = stock_smp_roster_count(rsdp, stock_smp_acpi_map, NULL, &stock_smp.census);
    if (v != StockMadtOk) { stock_smp.refusal = stock_smp_madt_name(v); return; }
    const UINT32 n = stock_smp.census.count;
    EFI_PHYSICAL_ADDRESS low = 0xfffff, block = 0;
    if (bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, 1, &low) != EFI_SUCCESS ||
        !stock_smp_tramp_vector(low)) { stock_smp.refusal = "NO PAGE BELOW 1 MIB"; return; }
    const StockSmpLayout l = stock_smp_layout(n);
    if (bs->AllocatePages(AllocateAnyPages, EfiLoaderData, l.pages, &block) != EFI_SUCCESS ||
        !stock_span_valid(block, l.pages)) { stock_smp.refusal = "NO PROCESSOR PAGES"; return; }
    stock_smp.low = low; stock_smp.block = block; stock_smp.block_pages = l.pages;
    stock_smp.slot_pages = l.slots;
    /* Records, ids and start table: all zero before anything is filled in. */
    __stosb(stock_smp_shared(l.records), 0, (l.slots - l.records) * EFI_PAGE_SIZE);
    stock_smp.cpu = (StockSmpCpu *)stock_smp_shared(l.records);
    StockApTable = (StockSmpApRow *)stock_smp_shared(l.rows);
    UINT32 *ids = (UINT32 *)stock_smp_shared(l.ids);
    const char *refusal = stock_smp_roster_fill(rsdp, stock_smp_acpi_map, NULL, &stock_smp.census, ids, n);
    if (refusal) { stock_smp.refusal = refusal; return; }
    int r[4]; __cpuid(r, 1);
    stock_smp.bsp_apic = (UINT32)r[1] >> 24;
    /* Slot 0 = BSP; the others keep MADT order. The ids are distinct. */
    BOOLEAN bsp_listed = FALSE; UINT32 slot = 1;
    for (UINT32 i = 0; i < n; ++i) {
        if (ids[i] == stock_smp.bsp_apic) { bsp_listed = TRUE; continue; }
        if (slot < n) stock_smp.cpu[slot++].apic_id = ids[i];
    }
    if (!bsp_listed) { stock_smp.refusal = "BSP NOT IN MADT"; return; }
    stock_smp.cpu[0].apic_id = stock_smp.bsp_apic;
    stock_smp.cpus = n;
}

/** Hook in map_covers_reservation, once per GetMemoryMap attempt (the last
 * call sees the map ExitBootServices accepted). Records whether both SMP
 * allocations are whole EfiLoaderData extents of that map, by the same rule
 * as the arena (loader_reservation.h). It never affects the caller's
 * verdict: a missing extent turns SMP off, not the boot. */
static void stock_smp_map_check(const UINT8 *map, UINTN bytes, UINTN stride, UINT32 version)
{
    stock_smp.covered = !stock_smp.refusal && stock_smp.block &&
        loader_reservation_covered(map, bytes, stride, version, stock_smp.low, 1) &&
        loader_reservation_covered(map, bytes, stride, version, stock_smp.block, stock_smp.block_pages);
}

#if HV_DBG_BOOT /* the HV:SMP lines of this file are boot receipts (hv_config.h) */
static void stock_smp_kv(const char *key, UINT64 value) { stock_uart(key); stock_uart_hex(value); }
#endif

/** Name of the stop when a wait ended on its poll count: the reference
 * clock did not advance as stock_smp_wait.h requires. Compared by address. */
static const char stock_smp_clock_stop[] = "TIMEOUT:REFERENCE CLOCK";

/** Hv#1 partition reference counter, 100 ns units (TLFS). The caller of
 * stock_smp_start has already required it (stock_ref_clock_available).
 * Clock callback of every stock_smp_wait_until in this file. */
static uint64_t stock_smp_clock(void *ctx) { (void)ctx; return __readmsr(0x40000020); }

/** Wait `ticks` (100 ns units).
 * @return NULL after the time has passed, stock_smp_clock_stop if the wait
 * ended on its poll count instead; the delay was then not honoured. */
static const char *stock_smp_delay(UINT64 ticks)
{
    return stock_smp_wait_until(stock_smp_clock, NULL, ticks, NULL, NULL) == StockSmpWaitElapsed
        ? NULL : stock_smp_clock_stop;
}

/** Table reader for stock_smp_host_identity: the BSP reads a paging-
 * structure page through its own identity mapping. The walk calls it only
 * for pages below stock_smp.table_limit (never a non-canonical pointer,
 * never above MAXPHYADDR). That such a page is itself mapped 1:1 is the
 * firmware's contract (UEFI 2.11 §2.3.4), not something checked here: a
 * table outside the firmware's own map would fault the BSP into its
 * fail-stop IDT. */
static uint64_t stock_smp_host_read(void *ctx, uint64_t table_pa, unsigned index)
{
    (void)ctx;
    return ((const volatile UINT64 *)(UINTN)table_pa)[index];
}
static int stock_smp_mapped(UINT64 base, UINT64 bytes, unsigned need)
{
    return stock_smp_host_range(stock_smp_host_read, NULL, stock_smp.cr3, stock_smp.cr4, stock_smp.efer,
                                stock_smp.table_limit, base, bytes, need);
}

/** Are all pages that VMRUN uses on the executing processor in writeback
 * memory by its own MTRRs and PAT: the control arena, the launch test's maps
 * and tables, and the pages of `slot`, which is this processor's? Admission
 * compares the MTRRs and the PAT with the first processor's, but not TOP_MEM2
 * and SYS_CFG, which also decide the type. Writes *bad only. */
static int stock_smp_memory_ready(UINTN slot, StockMemoryRefusal *bad)
{
    StockMtrr mtrr;
    const StockMemorySpan span[] = {
        { "VMCB", (UINTN)stock_smp_page(slot, StockSmpVmcb), 1, 0 },
        { "HOST SAVE", (UINTN)stock_smp_page(slot, StockSmpHsave), 1, 0 },
#if HV_STOCK_SMP >= 2
        { "HOST VMSAVE", (UINTN)stock_smp_page(slot, StockSmpExtHost), 1, 0 },
#endif
        { "IOPM", (UINTN)stock_smp_shared(StockSmpMaps), 3, 0 },
        { "MSRPM", (UINTN)stock_smp_shared(StockSmpMaps + 3), 2, 0 },
        { "NESTED TABLES", (UINTN)stock_smp_shared(StockSmpNpt), NptTableCount, 1 } };
    bad->name = "MTRRS"; bad->pa = 0; bad->mtrr = bad->pat = 0xff; /* no MTRRs to judge by */
    return stock_npt_read_mtrr(&mtrr) && stock_memory_arena(&mtrr, stock_smp.arena, bad) &&
           stock_memory_here(&mtrr, span, sizeof(span) / sizeof(span[0]), bad);
}

/** Run `mov ax, imm16; hlt` once in real mode on this processor's own VMCB
 * under the shared fixed NPT and record the exit in its record.
 * Preconditions: executing processor = slot's processor, EFER.SVME = 1,
 * VM_HSAVE_PA = a page owned by this processor, GIF = 0, interrupts off.
 * Pass: EXITCODE 78h (HLT) with RIP at the HLT (GPA 1003h), nRIP 1004h and
 * RAX = seed with only its low word replaced by the guest's immediate, so
 * both the guest's instruction and this slot's VMCB are evidenced.
 * TLB_CONTROL = 1 flushes this processor's TLB at entry (§15.16.1). Host
 * CR2/DR6/DR7 are restored; nothing else of the host is changed. */
static void stock_smp_launch(UINTN slot)
{
    StockSmpCpu *c = &stock_smp.cpu[slot];
    UINT8 *vmcb = stock_smp_page(slot, StockSmpVmcb);
    UINT64 *frame = (UINT64 *)stock_smp_page(slot, StockSmpFrame);
    const UINT64 seed = UINT64_C(0xa5000000) | ((UINT64)slot << 16);
    __stosb(vmcb, 0, EFI_PAGE_SIZE);
    __stosb((UINT8 *)frame, 0, EFI_PAGE_SIZE);
    FIELD(UINT32,Exceptions) = VMCB_EXCEPTIONS_ALL;
    FIELD(UINT32,Intercepts) = 0x0fu | (1u << 24) | (1u << 27) | (1u << 28) | (1u << 31);
    FIELD(UINT32,SvmIntercepts) = 0x7f; /* includes the mandatory VMRUN intercept */
    FIELD(UINT64,IopmPa) = (UINTN)stock_smp_shared(StockSmpMaps);
    FIELD(UINT64,MsrpmPa) = (UINTN)stock_smp_shared(StockSmpMaps + 3);
    FIELD(UINT32,Asid) = 1;
    FIELD(UINT8,TlbControl) = 1;
    FIELD(UINT32,IntControl) = 1u << 24; /* V_INTR_MASKING */
    FIELD(UINT64,NpEnable) = 1;
    FIELD(UINT64,NestedCr3) = (UINTN)stock_smp_shared(StockSmpNpt);
    for (UINTN seg = Es; seg <= Ds; seg += 16) {
        FIELD(UINT16,seg + 2) = seg == Cs ? 0x9b : 0x93;
        FIELD(UINT32,seg + 4) = 0xffff;
    }
    FIELD(UINT64,GuestEfer) = SVME;
    FIELD(UINT64,Cr0) = 0x30;
    FIELD(UINT64,Dr6) = 0xffff0ff0u;
    FIELD(UINT64,Dr7) = 0x400;
    FIELD(UINT64,Flags) = 2;
    FIELD(UINT64,Rip) = FixedGuestGpa;
    FIELD(UINT64,Rsp) = FixedGuestGpa + EFI_PAGE_SIZE - 16;
    FIELD(UINT64,Rax) = seed;
    FIELD(UINT64,Pat) = __readmsr(0x277);
    FIELD(UINT64,ExitCode) = ~0ull;
    UINT64 cr2 = __readcr2(), dr6 = __readdr(6), dr7 = __readdr(7);
    c->stage = 5;
    RunGprGuest((UINTN)vmcb, frame);
    __writecr2(cr2); __writedr(6, dr6); __writedr(7, dr7);
    c->launched = TRUE;
    c->exitcode = FIELD(UINT64,ExitCode); c->rip = FIELD(UINT64,Rip);
    c->next_rip = FIELD(UINT64,NextRip); c->rax = FIELD(UINT64,Rax);
    c->pass = c->exitcode == 0x78 && c->rip == FixedGuestGpa + 3 && c->next_rip == FixedGuestGpa + 4 &&
              c->rax == ((seed & ~0xffffull) | StockSmpTestMarker);
}

#if HV_STOCK_SMP >= 2
/** Software-enable the executing processor's local APIC, so that it can send
 * interprocessor messages. Sets ASE, bit 8 of the Spurious Interrupt Vector
 * Register (APM vol. 2 §16.4.7: offset F0h; x2APIC mode: MSR 80Fh, Table
 * 16-6), and keeps every other bit. An AP arrives here as INIT left it:
 * the register reads 000000FFh, software disabled, and while it is so "All
 * LVT entry mask bits are set and cannot be cleared" (§16.3.1), so enabling
 * lets no local source deliver. Table 16-2 gives 00010000h (masked) for
 * offsets 320h-370h but 00000000h for the extended entries at 500h-570h;
 * unmasked, such an entry would be a fixed message with the illegal vector 0
 * (§16.4, Figure 16-7), and this host takes no maskable interrupt. INIT
 * changes neither the APIC mode (§16.10) nor the base address (§16.3.1),
 * so both are read from this processor's own MSR 1Bh. A register page that
 * the inherited tables do not map ends in the fail-stop, and the join's wait
 * names the processor. */
static void stock_smp_apic_enable(const StockSmpCpuOps *ops)
{
    const UINT64 base = ops->rdmsr(ops->ctx, STOCK_SMP_APIC_BASE_MSR);
    if (base & 0x400u) {
        ops->wrmsr(ops->ctx, STOCK_SMP_X2APIC_SVR_MSR,
                   ops->rdmsr(ops->ctx, STOCK_SMP_X2APIC_SVR_MSR) | STOCK_SMP_SVR_ENABLE);
    } else {
        volatile UINT32 *apic = (volatile UINT32 *)(UINTN)(base & 0x000ffffffffff000ull);
        apic[0xf0 / 4] |= STOCK_SMP_SVR_ENABLE;
    }
}
#endif

/** C entry of an application processor (called by StockApEntry with
 * RCX = slot >= 1 on the slot's private stack; never returns).
 * Entry state: long mode on the BSP's CR3/CR0/EFER(LME,NXE,SCE), start-page
 * GDT, shared fail-stop IDT, interrupts off, GIF = 1.
 * Order: claim the record (an abandoned record parks silently) -> own
 * GDT/TSS/IDT -> read-only admission against the BSP row, on the start
 * page's CR4 (CR4.OSXSAVE still 0, so CPUID Fn0000_0001_ECX[27] reads 0
 * here whatever the BSP row says; stock_smp_admit masks it) -> BSP's CR4,
 * then XCR0 (XSETBV needs CR4.OSXSAVE; admission has checked that this
 * processor has XSAVE and every XCR0 component) -> with HV_STOCK_SMP = 2,
 * the XSAVE area size under that XCR0 -> the memory type of the pages VMRUN
 * uses (stock_smp_memory_ready) -> EFER.SVME and own VM_HSAVE_PA ->
 * with HV_STOCK_SMP = 2, VM_CR.R_INIT -> CLGI -> one-instruction guest ->
 * publish StockSmpDone -> park, or with HV_STOCK_SMP = 2 hold for the join.
 *
 * With HV_STOCK_SMP = 2 an AP holds, GIF = 0, polling `join` of its record
 * only if all three hold: its own exchange to Done succeeded, it was
 * admitted, and its probe passed. These are the conditions of
 * stock_smp_bindable(). Every other AP parks and never reads anything the
 * first processor builds afterwards: a refused one and one whose probe
 * failed publish Done too, and one whose exchange failed was closed as
 * Abandoned and must not act on a `join` written later. The hold ends by
 * `join`, by a RESET, or by a machine check that shuts the processor down: an
 * AP that holds and is never released polls until one of the last two. With
 * GIF = 0, INIT, NMI, external SMI and INTR stay held pending, so none of them
 * stops it, and a machine check shuts it down only where the implementation
 * does not hold that pending too (APM vol. 2 §15.17 Table 15-10). The first
 * processor releases every slot that stock_smp_bindable() accepts, or accepts
 * that cost.
 *
 * No refused processor executes CLGI or VMRUN. Every arriving processor
 * has written EFER once in the start page (LME, NXE, SCE). Beyond that:
 * stock_smp_admit writes no MSR and a processor it refuses never set
 * EFER.SVME and keeps the start page's CR4. A processor refused later has
 * already adopted the BSP's CR4 and XCR0, and: XSTATE ROW, CONTROL MEMORY TYPE
 * and HSAVE RANGE wrote no MSR; EFER SVME STUCK wrote EFER and read SVME back as 0; HSAVE
 * STUCK set EFER.SVME, wrote VM_HSAVE_PA, then cleared SVME again; VM CR
 * R_INIT STUCK has EFER.SVME and VM_HSAVE_PA set and has written VM_CR. For
 * the two EFER cases the record's `efer` is the last EFER read-back and the
 * BSP prints it. No serial output from here. */
void StockSmpApMain(UINTN slot)
{
    StockSmpCpu *c = &stock_smp.cpu[slot];
    if (slot < 1 || slot >= stock_smp.cpus ||
        _InterlockedCompareExchange(&c->state, StockSmpStarted, StockSmpWaiting) != StockSmpWaiting) StockApPark();
    c->stage = 1;
    StockApLoadTables(c->gdtr, c->idtr, 0x20);
    c->stage = 2;
    c->verdict = stock_smp_admit(&stock_smp_ops, c->apic_id, &stock_smp.cpu[0].row, stock_smp.xcr0, &c->row);
    if (c->verdict == StockSmpAdmitted) {
        c->stage = 3;
        __writecr4(stock_smp.cr4);
        if (stock_smp.xcr0) _xsetbv(0, stock_smp.xcr0);
#if HV_STOCK_SMP >= 2
        if (stock_smp.xcr0) c->verdict = stock_smp_xstate_row(&stock_smp_ops, stock_smp.xsave_bytes);
#endif
    }
    if (c->verdict == StockSmpAdmitted && !stock_smp_memory_ready(slot, &c->memory)) c->verdict = StockSmpMemoryType;
    if (c->verdict == StockSmpAdmitted) {
        c->hsave = (UINTN)stock_smp_page(slot, StockSmpHsave);
        c->verdict = stock_smp_enable(&stock_smp_ops, c->hsave, &c->row, &c->efer);
    }
#if HV_STOCK_SMP >= 2
    if (c->verdict == StockSmpAdmitted) {
        UINT64 vm_cr; /* an AP never returns the processor, so nothing restores it */
        c->verdict = stock_smp_redirect_init(&stock_smp_ops, &vm_cr);
    }
#endif
    if (c->verdict == StockSmpAdmitted) {
        c->stage = 4;
        __svm_clgi();
        stock_smp_launch(slot);
    }
    c->stage = 6;
#if HV_STOCK_SMP >= 2
    if (_InterlockedCompareExchange(&c->state, StockSmpDone, StockSmpStarted) == StockSmpStarted &&
        c->verdict == StockSmpAdmitted && c->pass) {
        while (!c->join) _mm_pause();
        stock_smp_apic_enable(&stock_smp_ops);
        StockSmpRunAp(slot);
    }
#else
    (void)_InterlockedCompareExchange(&c->state, StockSmpDone, StockSmpStarted);
#if HV_TSC_PROBE
    stock_tsc_probe_respond(&c->tsc);
#endif
#endif
    StockApPark();
}

/** Wait condition: xAPIC ICR-low Delivery Status (bit 12) reads idle. */
static int stock_smp_icr_idle(void *mmio) { return !(((volatile UINT32 *)mmio)[0x300 / 4] & (1u << 12)); }
/** Wait condition: the processor published its record. */
static int stock_smp_record_done(void *cpu) { return ((const StockSmpCpu *)cpu)->state == StockSmpDone; }

/** Send one ICR message to xAPIC id `dest` from the BSP's local APIC.
 * x2APIC mode: one WRMSR 830h; the mode has no Delivery Status (APM vol. 2
 * §16.13). xAPIC mode: ICR-high then ICR-low through the MMIO page at
 * `mmio` (checked mapped by the caller), then a bounded wait for Delivery
 * Status to clear.
 * @return NULL when sent; "TIMEOUT:IPI PENDING" if the message still shows
 * pending after 100 ms; stock_smp_clock_stop if that wait ended on its
 * poll count. */
static const char *stock_smp_ipi(volatile UINT32 *mmio, UINT32 dest, UINT32 icr_low)
{
    if (!mmio) { __writemsr(STOCK_SMP_X2APIC_ICR_MSR, stock_smp_x2apic_icr(icr_low, dest)); return NULL; }
    mmio[0x310 / 4] = dest << 24;
    mmio[0x300 / 4] = icr_low;
    switch (stock_smp_wait_until(stock_smp_clock, NULL, 1000000u, stock_smp_icr_idle, (void *)mmio)) {
    case StockSmpWaitMet: return NULL;
    case StockSmpWaitSpun: return stock_smp_clock_stop;
    default: return "TIMEOUT:IPI PENDING";
    }
}

#if HV_DBG_BOOT
static void stock_smp_report(UINTN slot, const char *timeout)
{
    const StockSmpCpu *c = &stock_smp.cpu[slot];
    stock_smp_kv("HV:SMP:CPU=", slot); stock_smp_kv(":APIC=", c->apic_id);
    if (timeout) { stock_uart(":"); stock_uart(timeout); stock_smp_kv(":STAGE=", c->stage); }
    else if (c->verdict != StockSmpAdmitted) {
        stock_uart(":REFUSED:"); stock_uart(stock_smp_admit_name(c->verdict));
        /* Only these two refusals come after stock_smp_enable's EFER write: show whether SVME is clear. */
        if (c->verdict == StockSmpEferStuck || c->verdict == StockSmpHsaveStuck) stock_smp_kv(":EFER=", c->efer);
    }
    else {
        stock_smp_kv(":EFER=", c->efer); stock_smp_kv(":HSAVE=", c->hsave);
        stock_smp_kv(":EXIT=", c->exitcode); stock_smp_kv(":RIP=", c->rip);
        stock_smp_kv(":NRIP=", c->next_rip); stock_smp_kv(":RAX=", c->rax);
        stock_uart(c->pass ? ":OK" : ":FAIL:LAUNCH");
    }
    stock_uart("\r\n");
}
#endif

/** Write one present 64-bit interrupt gate, DPL 0 (APM vol. 2 §8.9).
 * @param idt      base of a 4 KiB IDT.
 * @param selector 64-bit code segment of the handler.
 * @param ist      IST index of the processor's TSS, or 0 for the current
 *                 stack.
 * The 16 bytes are not written atomically: no event may use the gate
 * meanwhile. */
static void stock_smp_gate(UINT8 *idt, unsigned vector, UINT16 selector, void (*handler)(void), UINT8 ist)
{
    UINT8 *g = idt + vector * 16;
    const UINT64 target = (UINT64)(UINTN)handler;
    *(UINT16 *)g = (UINT16)target; *(UINT16 *)(g + 2) = selector;
    g[4] = ist; g[5] = 0x8e;
    *(UINT16 *)(g + 6) = (UINT16)(target >> 16); *(UINT32 *)(g + 8) = (UINT32)(target >> 32);
    *(UINT32 *)(g + 12) = 0;
}

#if HV_STOCK_SMP >= 2
/** Give the first processor's IDT (L1Idt, l1_handoff.asm) the gates it needs
 * while it runs a vCPU: vector 2 -> StockNmiGate (stock_kick.h), every other
 * exception vector (0 to 31, with #SX from a redirected INIT, 30) -> the
 * fail-stop that marks the record. Until now every vector of that IDT halts
 * without a mark, which is right for the whole start-up: no NMI is expected
 * before kicks exist. IST 0: this processor has no TSS of ours. The selector
 * of each gate is kept.
 *
 * The mark reaches the log only through another processor: one that stops the
 * board, for any reason, and finds that the first one does not take the stop
 * (stock_board_stop_end). Two cases leave a mark and no line:
 *  - every other processor sleeps or runs a guest that needs nothing from the
 *    first one: nobody stops the board, and the log just ends;
 *  - the first processor has taken the stop line and faults before it has
 *    printed it. The others find the line taken and print nothing, so the
 *    HV:STOCK:STOP line is missing as well.
 * No mark is left by a fault whose handler cannot be entered (the
 * gates use the stack in use at the fault), nor by a machine check with
 * CR4.MCE clear, or with GIF = 0 where the implementation does not hold it
 * pending: each shuts the processor down (APM vol. 2, 24593 Rev. 3.46,
 * §8.2.9, physical p. 716; §9.4, physical p. 784; Table 15-10, physical
 * p. 1015).
 *
 * Call with GIF = 0, so that no NMI and no INIT meets a half-written gate
 * (APM vol. 2 Tables 15-10 and 15-12). */
static void stock_smp_first_gates(void)
{
    UINT8 idtr[10];
    __sidt(idtr);
    UINT8 *idt = (UINT8 *)(UINTN)*(const UINT64 *)(idtr + 2);
    for (unsigned v = 0; v < 32; ++v)
        stock_smp_gate(idt, v, *(const UINT16 *)(idt + v * 16 + 2), v == 2 ? StockNmiGate : StockApFault, 0);
}
#endif

/** Fill one AP's private GDT (null, 32-bit code, flat data 10h, 64-bit code
 * 18h, 64-bit TSS 20h), its TSS (IST1 = top of its IST page), its IDT
 * (every vector through IST1 to StockApFault, except that with HV_STOCK_SMP
 * = 2 vector 2 goes to StockNmiGate), and its start-table row. Zeroes the
 * processor's pages first. */
static void stock_smp_prepare_ap(UINTN slot)
{
    StockSmpCpu *c = &stock_smp.cpu[slot];
    UINT64 *gdt = (UINT64 *)stock_smp_page(slot, StockSmpGdt);
    UINT8 *tss = (UINT8 *)gdt + 0x100, *idt = stock_smp_page(slot, StockSmpIdt);
    const UINT64 tss_pa = (UINTN)tss;
    __stosb(stock_smp_page(slot, 0), 0, StockSmpCpuPages * EFI_PAGE_SIZE);
    gdt[1] = 0x00cf9a000000ffffull; gdt[2] = 0x00cf92000000ffffull; gdt[3] = 0x00af9a000000ffffull;
    gdt[4] = 0x67ull | ((tss_pa & 0xffffffull) << 16) | (0x89ull << 40) | (((tss_pa >> 24) & 0xffull) << 56);
    gdt[5] = tss_pa >> 32;
    *(UINT64 *)(tss + 0x24) = (UINTN)stock_smp_page(slot, StockSmpIst) + EFI_PAGE_SIZE; /* IST1 */
    *(UINT16 *)(tss + 0x66) = 0x68;                                                     /* no I/O bitmap */
    for (unsigned v = 0; v < 256; ++v) stock_smp_gate(idt, v, 0x18, StockApFault, 1);
#if HV_STOCK_SMP >= 2
    stock_smp_gate(idt, 2, 0x18, StockNmiGate, 1);
#endif
    *(UINT16 *)c->gdtr = 6 * 8 - 1; *(UINT64 *)(c->gdtr + 2) = (UINTN)gdt;
    *(UINT16 *)c->idtr = 4095; *(UINT64 *)(c->idtr + 2) = (UINTN)idt;
    c->state = StockSmpWaiting; c->stage = 0;
    StockApTable[slot - 1].apic_id = c->apic_id;
    StockApTable[slot - 1].claimed = 0;
    StockApTable[slot - 1].stack_top = (UINTN)stock_smp_page(slot, StockSmpStack) + StockSmpStackPages * EFI_PAGE_SIZE;
}

/** Hook in run_standalone_l2 on the BSP: boot services are gone, the BSP
 * has EFER.SVME|NXE, CR4.OSXSAVE, GIF = 0, VM_HSAVE_PA = its guest host-save
 * page (page HostSave of the control arena `arena`), and the Hv reference
 * counter exists; the guest VMCB at `guest_vmcb`
 * has not been entered yet. Launches slot 0 first, then starts each AP in
 * MADT order. Per AP on a working clock: 10 ms + 200 us of delays, up to
 * 100 ms for each of three delivery-status waits (xAPIC mode), then at
 * most one second for its record. On a clock that stands still the wait
 * in progress ends on its poll count (stock_smp_wait_spins: 2 polls per
 * requested 100 ns tick plus 4096, so up to 20,004,098 reference-counter
 * reads for the one-second wait) and AP start ends there; that is bounded,
 * but how long it takes depends on the cost of one read, which is not
 * known here.
 * In the tsc-probe image each AP that published its record is then measured
 * (stock_tsc_probe.h), which the times above do not include: each wait for an
 * answer is bounded by STOCK_TSC_POLLS = 2^32 polls, not by time, and the
 * first one that expires ends that processor's measurement. The AP's first
 * wait for a request also spans what the BSP does in between, in a boot image
 * the printing of its HV:SMP:CPU line.
 * @return NULL to continue with the stock guest (including SMP off), or
 * a fatal reason if the BSP's VM_HSAVE_PA could not be restored. In that
 * case report only the BSP failure and return directly to host cleanup.
 * Output otherwise: `HV:SMP:OFF:<reason>`, or `HV:SMP:ROSTER`, one
 * `HV:SMP:CPU=...` line per processor that was started, and a final
 * `HV:SMP:SUMMARY` line. A wait that ended on its poll count adds
 * `HV:SMP:STOP:REFERENCE CLOCK` and ends AP start: no further processor
 * is sent INIT, and SUMMARY counts them as SKIPPED.
 * Three markers precede the steps this build adds on the BSP. Its IDT is
 * fail-stop, so if the machine underneath answers one of them with #GP or
 * #PF the boot halts without a further line, and the last marker says in
 * which step:
 *  - `HV:SMP:BSP:ROW` (only if SMP is not already refused, which includes
 *    NOT IN FINAL MEMORY MAP decided at the top of this call): the
 *    admission row, including the MTRR MSRs FEh, 2FFh, 200h.., 250h..26Fh,
 *    which the base image never reads.
 *  - `HV:SMP:BSP:MAP` (only if that row was admitted): MSR 802h in x2APIC
 *    mode or the local APIC page, the walks of the firmware's paging
 *    structures, the first write to the page below 1 MiB, and with
 *    HV_STOCK_SMP = 2 the WRMSR to VM_CR.
 *  - `HV:SMP:BSP:PROBE` (after `HV:SMP:ROSTER` and the fill of the shared
 *    pages; not on the SKIP:GUEST TLB CONTROL path): WRMSR VM_HSAVE_PA
 *    with the slot-0 host-save page and VMRUN of the slot-0 VMCB. The
 *    base image makes both kinds of access with its own pages: its
 *    VM_HSAVE_PA write before this hook, its VMRUN after it.
 * With HV_STOCK_SMP = 2 and SMP on, the BSP has VM_CR.R_INIT set on return
 * (until stock_smp_leave()), its IDT has the gates of
 * stock_smp_first_gates(), and the admitted APs hold for the join. A BSP on
 * which the bit does not stay set turns SMP off before any AP is started. */
static const char *stock_smp_start(UINT8 *guest_vmcb, StockArena *arena)
{
    if (!stock_smp.refusal && !stock_smp.covered) stock_smp.refusal = "NOT IN FINAL MEMORY MAP";
    stock_smp.arena = arena;
    stock_smp.cr0 = __readcr0(); stock_smp.cr3 = __readcr3(); stock_smp.cr4 = __readcr4();
    stock_smp.efer = __readmsr(MSR_EFER);
    stock_smp.xcr0 = stock_smp.cr4 & (1u << 18) ? _xgetbv(0) : 0; /* XGETBV is #UD without CR4.OSXSAVE */
    /* The BSP row first: read-only, and its MAXPHYADDR bounds the table
     * walks below. */
    StockSmpCpu *bsp = stock_smp.cpu; /* no records when reserve refused: only used while SMP is on */
    if (!stock_smp.refusal) {
        HV_LOG_BOOT( stock_uart("HV:SMP:BSP:ROW\r\n"); );
        bsp->verdict = stock_smp_admit(&stock_smp_ops, stock_smp.bsp_apic, NULL, stock_smp.xcr0, &bsp->row);
        if (bsp->verdict != StockSmpAdmitted) stock_smp.refusal = stock_smp_admit_name(bsp->verdict);
        stock_smp.table_limit = stock_smp_host_table_limit(bsp->row.phys_bits, STOCK_IDENTITY_LIMIT);
    }
    HV_LOG_BOOT( if (!stock_smp.refusal) stock_uart("HV:SMP:BSP:MAP\r\n"); );
    volatile UINT32 *mmio = NULL;
    const UINT64 apic_base = __readmsr(STOCK_SMP_APIC_BASE_MSR);
    UINT32 id = 0;
    if (!stock_smp.refusal) {
        if (!(apic_base & 0x800u)) stock_smp.refusal = "HOST APIC DISABLED";
        else if (apic_base & 0x400u) id = (UINT32)__readmsr(STOCK_SMP_X2APIC_ID_MSR);
        else {
            const UINT64 base = apic_base & 0x000ffffffffff000ull;
            if (base != stock_smp.census.lapic_address) stock_smp.refusal = "APIC BASE NOT MADT ADDRESS";
            else if (!stock_smp_mapped(base, EFI_PAGE_SIZE, StockHostWrite)) stock_smp.refusal = "HOST APIC UNMAPPED";
            else { mmio = (volatile UINT32 *)(UINTN)base; id = mmio[0x20 / 4] >> 24; }
        }
    }
    if (!stock_smp.refusal && id != stock_smp.bsp_apic) stock_smp.refusal = "BSP APIC ID";
    /* Every page an AP touches before it can report must be reachable on
     * the tables it inherits: start page (fetch + data), the block (data),
     * the 64-bit entry (fetch). */
    if (!stock_smp.refusal && (!stock_smp_mapped(stock_smp.low, EFI_PAGE_SIZE, StockHostWrite | StockHostExec) ||
        !stock_smp_mapped(stock_smp.block, stock_smp.block_pages * EFI_PAGE_SIZE, StockHostWrite) ||
        !stock_smp_mapped((UINT64)(UINTN)StockApEntry, 1, StockHostExec))) stock_smp.refusal = "AP PAGES NOT IDENTITY MAPPED";
    if (!stock_smp.refusal && !stock_smp_memory_ready(0, &bsp->memory)) {
        stock_memory_print(0, &bsp->memory);
        stock_smp.refusal = stock_smp_admit_name(StockSmpMemoryType);
    }
    StockSmpTrampArgs args = { stock_smp.low, stock_smp.cr3, stock_smp.cr4, stock_smp.cr0, stock_smp.efer,
                               (UINT64)(UINTN)StockApEntry };
    if (!stock_smp.refusal && !stock_smp_tramp_build((UINT8 *)(UINTN)stock_smp.low, &args))
        stock_smp.refusal = "START CODE ARGUMENTS";
#if HV_STOCK_SMP >= 2
    if (!stock_smp.refusal) {
        const StockSmpAdmit redirected = stock_smp_redirect_init(&stock_smp_ops, &stock_smp.vm_cr);
        stock_smp.vm_cr_changed = TRUE;
        if (redirected != StockSmpAdmitted) stock_smp.refusal = stock_smp_admit_name(redirected);
    }
#endif
    if (stock_smp.refusal) {
        HV_LOG_BOOT( stock_uart("HV:SMP:OFF:"); stock_uart(stock_smp.refusal); stock_uart("\r\n"); );
        /* No slot exists from here on: the join functions read no record,
         * also none of a block the final memory map does not cover. */
        stock_smp.cpus = 0;
        return NULL;
    }
    HV_LOG_BOOT(
    stock_smp_kv("HV:SMP:ROSTER:CPUS=", stock_smp.cpus);
    stock_smp_kv(":X2ONLY=", stock_smp.census.unaddressable); stock_smp_kv(":DISABLED=", stock_smp.census.disabled);
    stock_smp_kv(":X2APIC=", mmio ? 0 : 1); stock_smp_kv(":VECTOR=", stock_smp_tramp_vector(stock_smp.low));
    stock_uart("\r\n");
    );
    /* Shared launch-test pages. */
    __stosb(stock_smp_shared(0), 0, StockSmpSharedPages * EFI_PAGE_SIZE);
    build_fixed_npt((FixedNpt *)stock_smp_shared(StockSmpNpt), (UINTN)stock_smp_shared(StockSmpNpt),
                    (UINTN)stock_smp_shared(StockSmpCode));
    { UINT8 *code = stock_smp_shared(StockSmpCode);
      code[0] = 0xb8; code[1] = StockSmpTestMarker & 0xff; code[2] = StockSmpTestMarker >> 8; code[3] = 0xf4; }
    __stosb(stock_smp_shared(StockSmpMaps), 0xff, 5 * EFI_PAGE_SIZE);
    { UINT8 *idt = stock_smp_shared(StockSmpEarlyIdt);
      for (unsigned v = 0; v < 256; ++v) stock_smp_gate(idt, v, 0x18, StockApFault, 0);
      *(UINT16 *)StockApEarlyIdtr = 4095; *(UINT64 *)(StockApEarlyIdtr + 2) = (UINTN)idt; }
#if HV_STOCK_SMP >= 2
    /* Before the first STARTUP: each processor's record for its fail-stop,
     * and the XSAVE area size every AP must have. */
    for (UINTN slot = 0; slot < stock_smp.cpus; ++slot)
        StockApMarks[stock_smp.cpu[slot].apic_id] = &stock_smp.cpu[slot].mark;
    if (stock_smp.xcr0) {
        uint32_t leaf[4];
        stock_smp_ops.cpuid(stock_smp_ops.ctx, 0xd, 0, leaf);
        stock_smp.xsave_bytes = leaf[1];
    }
#endif
    /* BSP first, on its slot-0 VMCB and host save area. Its guest VMCB must
     * still request a full TLB flush for its own first entry. */
    bsp->efer = stock_smp.efer; bsp->hsave = (UINTN)stock_smp_page(0, StockSmpHsave);
    __stosb(stock_smp_page(0, 0), 0, StockSmpCpuPages * EFI_PAGE_SIZE);
    UINT32 passed = 0, refused = 0, silent = 0;
    { UINT8 *vmcb = guest_vmcb;
      if (!FIELD(UINT8,TlbControl)) {
          HV_LOG_BOOT( stock_smp_kv("HV:SMP:CPU=", 0); stock_smp_kv(":APIC=", bsp->apic_id); stock_uart(":SKIP:GUEST TLB CONTROL\r\n"); );
      } else {
          const UINT64 guest_hsave = (UINTN)w01_page(arena, HostSave);
          HV_LOG_BOOT( stock_uart("HV:SMP:BSP:PROBE\r\n"); );
          __writemsr(MSR_HSAVE, bsp->hsave);
          stock_smp_launch(0);
          const char *stop = stock_smp_finish_bsp_probe(&stock_smp_ops, guest_hsave, bsp->pass, &passed);
          if (stop) {
              bsp->pass = FALSE;
              HV_LOG_BOOT( stock_smp_report(0, stop); );
              return stop;
          }
          HV_LOG_BOOT( stock_smp_report(0, NULL); );
      } }
    StockApCount = 0;
    for (UINTN slot = 1; slot < stock_smp.cpus; ++slot) stock_smp_prepare_ap(slot);
    StockApCount = stock_smp.cpus - 1;
    _mm_mfence();
    const UINT32 vector = stock_smp_tramp_vector(stock_smp.low);
    UINTN slot = 1;
    while (slot < stock_smp.cpus) {
        StockSmpCpu *c = &stock_smp.cpu[slot];
        /* INIT, 10 ms, STARTUP, 200 us, STARTUP: the usual universal start
         * sequence; the second STARTUP is ignored by a processor that left
         * the INIT state on the first (§16.5). The first step that fails
         * ends the sequence for this processor and names why. */
        const char *cut = stock_smp_ipi(mmio, c->apic_id, STOCK_SMP_ICR_INIT);
        if (!cut) cut = stock_smp_delay(100000);
        if (!cut) cut = stock_smp_ipi(mmio, c->apic_id, STOCK_SMP_ICR_SIPI(vector));
        if (!cut) cut = stock_smp_delay(2000);
        if (!cut) cut = stock_smp_ipi(mmio, c->apic_id, STOCK_SMP_ICR_SIPI(vector));
        /* At most one second for the record. Without a clock there is
         * nothing to wait on: go straight to closing the record. */
        if (cut != stock_smp_clock_stop &&
            stock_smp_wait_until(stock_smp_clock, NULL, 10000000u, stock_smp_record_done, c) == StockSmpWaitSpun)
            cut = stock_smp_clock_stop;
        /* Close the record: after this the AP can no longer publish it. */
        const long seen = stock_smp_record_close(&c->state, StockSmpDone, StockSmpAbandoned);
        if (seen == StockSmpDone) {
            HV_LOG_BOOT( stock_smp_report(slot, NULL); );
            if (c->verdict == StockSmpMemoryType) stock_memory_print(slot, &c->memory);
            if (c->verdict != StockSmpAdmitted) ++refused; else passed += c->pass;
        } else {
            HV_LOG_BOOT( stock_smp_report(slot, cut ? cut : seen == StockSmpWaiting ? "TIMEOUT:NO START" : "TIMEOUT:STARTED"); );
            ++silent;
        }
#if HV_TSC_PROBE
        {
            StockTscSkew skew;
            stock_tsc_skew_cold(&skew); /* a processor that published no record answers nothing */
            if (seen == StockSmpDone) stock_tsc_probe_measure(&c->tsc, &skew);
            stock_tsc_probe_peer(slot, c->apic_id, c->tsc.facts, &skew);
        }
#endif
        ++slot;
        if (cut == stock_smp_clock_stop) { HV_LOG_BOOT( stock_uart("HV:SMP:STOP:REFERENCE CLOCK\r\n"); ); break; }
    }
    HV_LOG_BOOT(
    stock_smp_kv("HV:SMP:SUMMARY:CPUS=", stock_smp.cpus); stock_smp_kv(":LAUNCHED=", passed);
    stock_smp_kv(":REFUSED=", refused); stock_smp_kv(":SILENT=", silent);
    stock_smp_kv(":SKIPPED=", stock_smp.cpus - slot); stock_uart("\r\n");
    );
#if HV_STOCK_SMP >= 2
    stock_smp_first_gates();
#endif
    return NULL;
}

#if HV_STOCK_SMP >= 2
/* The first processor's side of the join. The caller runs on it, after
 * stock_smp_start() returned NULL. With SMP off no slot is bindable, the
 * IDT of this processor still halts on every vector and its VM_CR is not
 * redirected: the caller then opens no window (stock_kick.h). stock_smp.refusal
 * is NULL exactly when SMP is on.
 *
 * stock_smp_bind_cpu(), stock_smp_vcpu() and stock_smp_arrived() take only a
 * slot that stock_smp_bindable() accepted. stock_smp_mark() takes any slot
 * below stock_smp.cpus while SMP is on, bindable or not: slot 0 is never
 * bindable and has a mark, and so has a processor that faulted during
 * bring-up. None of the four checks a range, and with SMP off there may be no
 * record or page behind any slot. */

/** Whether an AP may be given a vCPU: it published its record (a closed one
 * never becomes Done), was admitted and passed its probe. These are the
 * conditions under which it holds for stock_smp_join(). */
static inline int stock_smp_bindable(UINTN slot)
{
    if (slot < 1 || slot >= stock_smp.cpus) return 0;
    const StockSmpCpu *c = &stock_smp.cpu[slot];
    return c->state == StockSmpDone && c->verdict == StockSmpAdmitted && c->pass;
}

/** The host pages of one bindable AP, filled as stock_cpu_bind_first() fills
 * the first processor's: host save area and GDT it already uses, its VMSAVE
 * page and its XSAVE pair. Writes the StockCpu record only; the caller cold
 * starts the pair (stock_xstate_cold). Call before stock_smp_join(slot).
 * `host_gdt` is the page the AP's GDTR and TR point into already (GDT and
 * TSS): it must not be passed to W01PrepareHostGdt(). */
static inline StockCpu *stock_smp_bind_cpu(UINTN slot)
{
    StockCpu *cpu = (StockCpu *)stock_smp_page(slot, StockSmpCpuRecord);
    cpu->hsave = stock_smp_page(slot, StockSmpHsave);
    cpu->host_gdt = stock_smp_page(slot, StockSmpGdt);
    cpu->ext_host = stock_smp_page(slot, StockSmpExtHost);
    cpu->banks = (StockXstatePair *)stock_smp_page(slot, StockSmpBanks);
    cpu->xstate_bytes = stock_smp.xsave_bytes;
    cpu->xcr0 = stock_smp.xcr0;
    return cpu;
}

/** Zeroed pages of one AP for the record of the vCPU bound to it. */
static inline StockVcpu *stock_smp_vcpu(UINTN slot) { return (StockVcpu *)stock_smp_page(slot, StockSmpVcpu); }

/** Release one AP to StockSmpRunAp(). Everything it will read is written
 * before this call: the exchange orders those stores ahead of `join`.
 * @return 1 if released; 0, with nothing written, if it is not bindable. */
static inline int stock_smp_join(UINTN slot)
{
    if (!stock_smp_bindable(slot)) return 0;
    (void)_InterlockedExchange(&stock_smp.cpu[slot].join, 1);
    return 1;
}

/** The released AP reports that it is in the first wait of its loop; for one
 * that gets no vCPU the first processor writes it, so that nobody waits. */
static inline void stock_smp_arrived(UINTN slot) { (void)_InterlockedExchange(&stock_smp.cpu[slot].arrived, 1); }

/** What the fail-stop of a slot's processor left: StockSmpMark*. */
static inline UINT32 stock_smp_mark(UINTN slot) { return stock_smp.cpu[slot].mark; }

/** Wait condition: move `*(UINTN *)next` past every slot that was not
 * released or has arrived; true when none is left. */
static inline int stock_smp_all_arrived(void *next)
{
    UINTN *slot = next;
    while (*slot < stock_smp.cpus && (!stock_smp.cpu[*slot].join || stock_smp.cpu[*slot].arrived)) ++*slot;
    return *slot >= stock_smp.cpus;
}

/** Wait until every released AP has called stock_smp_arrived(), for at most
 * one second of the reference clock in all.
 *
 * Call it without the board lock. A released AP takes that lock on its way
 * into the first wait of its loop, where it reports: a caller that holds the
 * lock waits for a processor that is waiting for the caller, and the wait
 * ends in PROCESSOR NO ANSWER.
 * @param silent  out, only on failure: the first slot that did not arrive.
 * @return NULL when all arrived; "PROCESSOR NO ANSWER" after the second;
 *   "REFERENCE CLOCK" if the wait ended on its poll count, which shows that
 *   the clock stood still and not that the processor is silent. Either name
 *   is a stop before the first guest entry. The caller prints the lines. */
static inline const char *stock_smp_join_wait(UINTN *silent)
{
    UINTN next = 1;
    const StockSmpWaitState state =
        stock_smp_wait_until(stock_smp_clock, NULL, 10000000u, stock_smp_all_arrived, &next);
    if (state == StockSmpWaitMet) return NULL;
    *silent = next;
    return state == StockSmpWaitSpun ? "REFERENCE CLOCK" : "PROCESSOR NO ANSWER";
}
#endif

/** The first processor's way out, after the run loop and with GIF = 0: put
 * back the VM_CR it had before INIT redirection. Does nothing otherwise. */
static inline void stock_smp_leave(void)
{
#if HV_STOCK_SMP >= 2
    if (stock_smp.vm_cr_changed) __writemsr(STOCK_SMP_MSR_VM_CR, stock_smp.vm_cr);
    stock_smp.vm_cr_changed = FALSE;
#endif
}
#endif
#endif
