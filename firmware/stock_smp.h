/** @file Bring-up of every logical processor for the stock UEFI profile:
 * roster, per-processor memory, AP start, per-processor SVM admission and
 * a one-instruction guest launched on each processor's own VMCB and host
 * save area (capability-map rows "Enable SVM on each logical processor" and
 * "BSP, then every AP: capability admission and launch").
 *
 * Naming: "processor" = logical processor of the machine this hypervisor
 * (L1 in the code's naming) runs on; slot 0 is the BSP, slot n >= 1 the
 * n-th other enabled processor of the firmware MADT. Guest vCPUs are not
 * touched here: the Windows guest still runs as one vCPU on the BSP.
 *
 * Selection: HV_STOCK_SMP = 0 (default) compiles three empty hooks and the
 * image behaves as before. HV_STOCK_SMP = 1 enables everything in this
 * file. Larger values are refused at compile time: the multi-vCPU guest is
 * designed (working note) but not implemented.
 *
 * Control flow with HV_STOCK_SMP = 1:
 *  - stock_smp_reserve()   BSP, boot services live: parse MADT, allocate.
 *  - stock_smp_map_check() BSP, on each final-memory-map attempt.
 *  - stock_smp_start()     BSP, after ExitBootServices, SVM already enabled
 *    on the BSP: BSP row + launch, then INIT-SIPI-SIPI to each AP in turn
 *    and a bounded wait for its record. Prints one line per processor.
 *  - StockSmpApMain()      each AP, on its own stack, called from
 *    stock_ap_entry.asm. An AP never prints: the BSP reports its record.
 * A refused, failed or silent AP changes nothing for the BSP except the
 * line that names it. A silent AP is not a stopped AP: the BSP closes its
 * record and goes on, but cannot halt it. Such a processor may still be
 * running, and may after its TIMEOUT line adopt CR4/XCR0, set EFER.SVME,
 * run its one-instruction guest and park, also while the stock guest runs
 * on the BSP. What it can still write: in the tsc-probe image its
 * StockTscBox; its own pages; its closed record;
 * its claim bit in StockApTable if it arrives only then; and, set by the
 * processor on its behalf, Accessed bits in the descriptors it loads and
 * in the shared launch-test NPT ("Dirty/Accessed bits are set as needed
 * in the nested page table", APM vol. 2 §15.25.7; the probe guest writes
 * nothing). The BSP uses none of these once it has printed that
 * processor's TIMEOUT line, and the shared NPT not after its own probe.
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
#if HV_STOCK_SMP > 1
#error HV_STOCK_SMP: only 0 (off) and 1 (per-processor admission and launch) are implemented
#endif

#if !HV_STOCK_SMP
/** Disabled build: no allocation, no ACPI access, no IPI, no output. */
static void stock_smp_reserve(EFI_BOOT_SERVICES *bs, EFI_SYSTEM_TABLE *st) { (void)bs; (void)st; }
static void stock_smp_map_check(const UINT8 *map, UINTN bytes, UINTN stride, UINT32 version)
{ (void)map; (void)bytes; (void)stride; (void)version; }
static const char *stock_smp_start(UINT8 *guest_vmcb, StockArena *arena) { (void)guest_vmcb; (void)arena; return NULL; }
#else
#include "stock_smp_admit.h"
#include "stock_smp_madt.h"
#include "stock_smp_host.h"
#include "stock_smp_tramp.h"
#include "stock_smp_wait.h"

extern void RunGprGuest(UINTN vmcb_pa, UINT64 frame[14]);
extern void StockApEntry(void);
extern void StockApFault(void);
extern void StockApLoadTables(const UINT8 *gdtr, const UINT8 *idtr, UINT16 tss);
__declspec(noreturn) extern void StockApPark(void);
/* stock_ap_entry.asm data: see the layout comment there. */
extern struct { UINT32 apic_id, claimed; UINT64 stack_top; } StockApTable[];
extern UINT32 StockApRows, StockApCount;
extern UINT8 StockApEarlyIdtr[10];

/** Page indices inside one processor's private block (host-physical,
 * identity mapped, EfiLoaderData). */
enum { StockSmpStack = 0, StockSmpStackPages = 4, StockSmpIst = 4, StockSmpGdt, StockSmpIdt,
       StockSmpVmcb, StockSmpHsave, StockSmpFrame, StockSmpCpuPages };
/** Page indices of the block shared by all processors: launch-test NPT
 * (fixed_npt.h), its code page, all-ones IOPM (3) + MSRPM (2), early IDT. */
enum { StockSmpNpt = 0, StockSmpCode = NptTableCount, StockSmpMaps, StockSmpEarlyIdt = StockSmpMaps + 5,
       StockSmpSharedPages };
enum { StockSmpWaiting = 0, StockSmpStarted, StockSmpDone, StockSmpAbandoned };
enum { StockSmpTestMarker = 0x5350 }; /* guest: mov ax, 5350h; hlt */

/** One processor's record. `state` is the only word both the BSP and the
 * AP write (interlocked); every other field is written by its owner
 * processor before it publishes StockSmpDone and read by the BSP after. */
typedef struct {
    volatile long state;
    volatile UINT32 stage;       /* 1 claimed, 2 own tables, 3 admitted, 4 SVM on, 5 guest entered, 6 done */
    UINT32 apic_id;
    StockSmpAdmit verdict;
    BOOLEAN launched, pass;
    UINT64 efer, hsave, exitcode, rip, next_rip, rax;
    UINT8 gdtr[10], idtr[10];
    StockSmpRow row;
} StockSmpCpu;

static struct {
    const char *refusal;             /* non-NULL: SMP is off for this boot, with this reason */
    StockSmpRoster roster;
    UINT32 bsp_apic, cpus;           /* cpus = slots in use, BSP included */
    EFI_PHYSICAL_ADDRESS low, block; /* start page (< 1 MiB) and the page block */
    UINTN block_pages;
    BOOLEAN covered;                 /* both allocations found in the final memory map */
    UINT64 cr0, cr3, cr4, efer;      /* BSP values every AP adopts */
    UINT64 xcr0;                     /* BSP XCR0 every AP adopts; 0 = BSP has CR4.OSXSAVE clear, no XSETBV */
    UINT64 table_limit;              /* paging-structure pages at or above this are never read (stock_smp_host.h) */
    StockSmpCpu cpu[STOCK_SMP_MAX_CPUS];
} stock_smp;

#if HV_TSC_PROBE
/** tsc-probe image: the words each AP and the BSP exchange (stock_tsc_probe.h). */
static StockTscBox stock_tsc_box[STOCK_SMP_MAX_CPUS];
#endif

static UINT8 *stock_smp_shared(UINTN page) { return (UINT8 *)(UINTN)stock_smp.block + page * EFI_PAGE_SIZE; }
static UINT8 *stock_smp_page(UINTN slot, UINTN page)
{
    return stock_smp_shared(StockSmpSharedPages + slot * StockSmpCpuPages + page);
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

/** Hook in EfiMain, boot services live, BSP only. Builds the processor
 * roster from the firmware's MADT and allocates the start page below 1 MiB
 * plus one block for the shared and per-processor pages (EfiLoaderData).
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
    StockMadtVerdict v = stock_smp_roster(rsdp, stock_smp_acpi_map, NULL, &stock_smp.roster);
    if (v != StockMadtOk) { stock_smp.refusal = stock_smp_madt_name(v); return; }
    int r[4]; __cpuid(r, 1);
    stock_smp.bsp_apic = (UINT32)r[1] >> 24;
    /* Slot 0 = BSP; the others keep MADT order. */
    BOOLEAN bsp_listed = FALSE; UINT32 n = 1;
    for (UINT32 i = 0; i < stock_smp.roster.count; ++i) {
        if (stock_smp.roster.ids[i] == stock_smp.bsp_apic) { bsp_listed = TRUE; continue; }
        if (n < STOCK_SMP_MAX_CPUS) stock_smp.cpu[n++].apic_id = stock_smp.roster.ids[i];
    }
    if (!bsp_listed) { stock_smp.refusal = "BSP NOT IN MADT"; return; }
    stock_smp.cpu[0].apic_id = stock_smp.bsp_apic;
    stock_smp.cpus = n;
    if (n - 1 > StockApRows) { stock_smp.refusal = "AP TABLE CAPACITY"; return; }
    EFI_PHYSICAL_ADDRESS low = 0xfffff, block = 0;
    if (bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, 1, &low) != EFI_SUCCESS ||
        !stock_smp_tramp_vector(low)) { stock_smp.refusal = "NO PAGE BELOW 1 MIB"; return; }
    UINTN pages = StockSmpSharedPages + (UINTN)n * StockSmpCpuPages;
    if (bs->AllocatePages(AllocateAnyPages, EfiLoaderData, pages, &block) != EFI_SUCCESS ||
        !stock_span_valid(block, pages)) { stock_smp.refusal = "NO PROCESSOR PAGES"; return; }
    stock_smp.low = low; stock_smp.block = block; stock_smp.block_pages = pages;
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

#if HV_DBG_BOOT /* the HV:SMP lines are boot receipts (hv_config.h) */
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
    FIELD(UINT32,Exceptions) = 0xffffffffu;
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

/** C entry of an application processor (called by StockApEntry with
 * RCX = slot >= 1 on the slot's private stack; never returns).
 * Entry state: long mode on the BSP's CR3/CR0/EFER(LME,NXE,SCE), start-page
 * GDT, shared fail-stop IDT, interrupts off, GIF = 1.
 * Order: claim the record (an abandoned record parks silently) -> own
 * GDT/TSS/IDT -> read-only admission against the BSP row, on the start
 * page's CR4 (CR4.OSXSAVE still 0, so CPUID Fn0000_0001_ECX[27] reads 0
 * here whatever the BSP row says; stock_smp_admit masks it) -> BSP's CR4,
 * then XCR0 (XSETBV needs CR4.OSXSAVE; admission has checked that this
 * processor has XSAVE and every XCR0 component) -> EFER.SVME and own
 * VM_HSAVE_PA -> CLGI -> one-instruction guest -> publish StockSmpDone
 * -> park.
 * No refused processor executes CLGI or VMRUN. Every arriving processor
 * has written EFER once in the start page (LME, NXE, SCE). Beyond that:
 * stock_smp_admit writes no MSR and a processor it refuses never set
 * EFER.SVME and keeps the start page's CR4. A processor refused by
 * stock_smp_enable has already adopted the BSP's CR4 and XCR0, and:
 * HSAVE RANGE wrote no MSR; EFER SVME STUCK wrote EFER and read SVME back
 * as 0; HSAVE STUCK set EFER.SVME, wrote VM_HSAVE_PA, then cleared SVME
 * again. For the two STUCK cases the record's `efer` is the last EFER
 * read-back and the BSP prints it. No serial output from here. */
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
        c->hsave = (UINTN)stock_smp_page(slot, StockSmpHsave);
        c->verdict = stock_smp_enable(&stock_smp_ops, c->hsave, &c->row, &c->efer);
    }
    if (c->verdict == StockSmpAdmitted) {
        c->stage = 4;
        __svm_clgi();
        stock_smp_launch(slot);
    }
    c->stage = 6;
    (void)_InterlockedCompareExchange(&c->state, StockSmpDone, StockSmpStarted);
#if HV_TSC_PROBE
    stock_tsc_probe_respond(&stock_tsc_box[slot]);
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

/** Fill one AP's private GDT (null, 32-bit code, flat data 10h, 64-bit code
 * 18h, 64-bit TSS 20h), its TSS (IST1 = top of its IST page) and its IDT
 * (every vector -> StockApFault through IST1), and its start-table row. */
static void stock_smp_prepare_ap(UINTN slot)
{
    StockSmpCpu *c = &stock_smp.cpu[slot];
    UINT64 *gdt = (UINT64 *)stock_smp_page(slot, StockSmpGdt);
    UINT8 *tss = (UINT8 *)gdt + 0x100, *idt = stock_smp_page(slot, StockSmpIdt);
    const UINT64 tss_pa = (UINTN)tss, target = (UINT64)(UINTN)StockApFault;
    __stosb(stock_smp_page(slot, 0), 0, StockSmpCpuPages * EFI_PAGE_SIZE);
    gdt[1] = 0x00cf9a000000ffffull; gdt[2] = 0x00cf92000000ffffull; gdt[3] = 0x00af9a000000ffffull;
    gdt[4] = 0x67ull | ((tss_pa & 0xffffffull) << 16) | (0x89ull << 40) | (((tss_pa >> 24) & 0xffull) << 56);
    gdt[5] = tss_pa >> 32;
    *(UINT64 *)(tss + 0x24) = (UINTN)stock_smp_page(slot, StockSmpIst) + EFI_PAGE_SIZE; /* IST1 */
    *(UINT16 *)(tss + 0x66) = 0x68;                                                     /* no I/O bitmap */
    for (unsigned v = 0; v < 256; ++v) {
        UINT8 *g = idt + v * 16;
        *(UINT16 *)g = (UINT16)target; *(UINT16 *)(g + 2) = 0x18;
        g[4] = 1; g[5] = 0x8e;
        *(UINT16 *)(g + 6) = (UINT16)(target >> 16); *(UINT32 *)(g + 8) = (UINT32)(target >> 32);
    }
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
 *    structures, and the first write to the page below 1 MiB.
 *  - `HV:SMP:BSP:PROBE` (after `HV:SMP:ROSTER` and the fill of the shared
 *    pages; not on the SKIP:GUEST TLB CONTROL path): WRMSR VM_HSAVE_PA
 *    with the slot-0 host-save page and VMRUN of the slot-0 VMCB. The
 *    base image makes both kinds of access with its own pages: its
 *    VM_HSAVE_PA write before this hook, its VMRUN after it. */
static const char *stock_smp_start(UINT8 *guest_vmcb, StockArena *arena)
{
    if (!stock_smp.refusal && !stock_smp.covered) stock_smp.refusal = "NOT IN FINAL MEMORY MAP";
    stock_smp.cr0 = __readcr0(); stock_smp.cr3 = __readcr3(); stock_smp.cr4 = __readcr4();
    stock_smp.efer = __readmsr(MSR_EFER);
    stock_smp.xcr0 = stock_smp.cr4 & (1u << 18) ? _xgetbv(0) : 0; /* XGETBV is #UD without CR4.OSXSAVE */
    /* The BSP row first: read-only, and its MAXPHYADDR bounds the table
     * walks below. */
    StockSmpCpu *bsp = &stock_smp.cpu[0];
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
            if (base != stock_smp.roster.lapic_address) stock_smp.refusal = "APIC BASE NOT MADT ADDRESS";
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
    StockSmpTrampArgs args = { stock_smp.low, stock_smp.cr3, stock_smp.cr4, stock_smp.cr0, stock_smp.efer,
                               (UINT64)(UINTN)StockApEntry };
    if (!stock_smp.refusal && !stock_smp_tramp_build((UINT8 *)(UINTN)stock_smp.low, &args))
        stock_smp.refusal = "START CODE ARGUMENTS";
    if (stock_smp.refusal) {
        HV_LOG_BOOT( stock_uart("HV:SMP:OFF:"); stock_uart(stock_smp.refusal); stock_uart("\r\n"); );
        return NULL;
    }
    HV_LOG_BOOT(
    stock_smp_kv("HV:SMP:ROSTER:CPUS=", stock_smp.cpus); stock_smp_kv(":OVERFLOW=", stock_smp.roster.overflow);
    stock_smp_kv(":X2ONLY=", stock_smp.roster.unaddressable); stock_smp_kv(":DISABLED=", stock_smp.roster.disabled);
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
    { UINT8 *idt = stock_smp_shared(StockSmpEarlyIdt); const UINT64 target = (UINT64)(UINTN)StockApFault;
      for (unsigned v = 0; v < 256; ++v) {
          UINT8 *g = idt + v * 16;
          *(UINT16 *)g = (UINT16)target; *(UINT16 *)(g + 2) = 0x18; g[5] = 0x8e;
          *(UINT16 *)(g + 6) = (UINT16)(target >> 16); *(UINT32 *)(g + 8) = (UINT32)(target >> 32);
      }
      *(UINT16 *)StockApEarlyIdtr = 4095; *(UINT64 *)(StockApEarlyIdtr + 2) = (UINTN)idt; }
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
            if (c->verdict != StockSmpAdmitted) ++refused; else passed += c->pass;
        } else {
            HV_LOG_BOOT( stock_smp_report(slot, cut ? cut : seen == StockSmpWaiting ? "TIMEOUT:NO START" : "TIMEOUT:STARTED"); );
            ++silent;
        }
#if HV_TSC_PROBE
        {
            StockTscSkew skew;
            stock_tsc_skew_cold(&skew); /* a processor that published no record answers nothing */
            if (seen == StockSmpDone) stock_tsc_probe_measure(&stock_tsc_box[slot], &skew);
            stock_tsc_probe_peer(slot, c->apic_id, stock_tsc_box[slot].facts, &skew);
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
    return NULL;
}
#endif
#endif
