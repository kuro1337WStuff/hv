/** @file Host control for the per-processor block, the gates, INIT
 * redirection and the join of firmware/stock_smp.h.
 *
 * The header is compiled as it is: stock_smp_reserve(), stock_smp_map_check(),
 * stock_smp_start(), StockSmpApMain() and the join functions are the
 * firmware's own. The processor is replaced at these seams: CPUID, MSRs,
 * control registers, CLGI, SIDT and PAUSE are fake; the probe guest
 * (RunGprGuest) only writes its exit; the start code and the mapping walk
 * (tested by their own tests) answer yes; the assembly of stock_ap_entry.asm
 * is replaced by C (its bytes are run by stock_smp_entry_test.py). Each AP
 * runs on a fiber of its own, so that it can be left in the middle of its
 * code and continued after the first processor has acted: one step of a
 * holding AP is one poll of `join`.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 lab\tests\stock_smp_join_test.c
 * Add /DHV_STOCK_SMP=1 for the image without the join: ten pages for a
 * processor, and the first processor's IDT and VM_CR left alone.
 */
#include <Uefi.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
/* The firmware's AP code never returns; the compiler sees that and reports
 * the fiber's own closing loop as unreachable. */
#pragma warning(disable : 4702)
/* windows.h is not included: its BOOLEAN is not the firmware's. */
__declspec(dllimport) void *__stdcall VirtualAlloc(void *address, size_t bytes, unsigned long type, unsigned long protect);
__declspec(dllimport) int __stdcall VirtualProtect(void *address, size_t bytes, unsigned long protect, unsigned long *old);
__declspec(dllimport) void *__stdcall ConvertThreadToFiber(void *parameter);
__declspec(dllimport) void *__stdcall CreateFiber(size_t stack, void (__stdcall *entry)(void *), void *parameter);
__declspec(dllimport) void __stdcall DeleteFiber(void *fiber);
__declspec(dllimport) void __stdcall SwitchToFiber(void *fiber);

#ifndef HV_STOCK_SMP
#define HV_STOCK_SMP 2
#endif
#define HV_STANDALONE_L2 1
#define HV_STOCK_UEFI 1
#define HV_STOCK_DRAM 1

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)

/* ---- the fake machine ---- */
typedef struct {
    UINT64 efer, hsave, vm_cr, svr;
    UINT32 xsave_bytes;
    int vm_cr_stuck, probe_fails, stall_in_probe, absent; /* absent: ignores STARTUP */
} FakeProcessor;
enum { MaxSlots = 256 };
enum { ApNotRun = 0, ApStalled, ApHeld, ApParked, ApRan };
static FakeProcessor processor[MaxSlots];
static unsigned current;              /* slot of the processor that executes */
static UINT32 apic_of[MaxSlots];      /* APIC id of each slot */
static int ap_state[MaxSlots];
static unsigned ap_polls[MaxSlots];
static void *fiber[MaxSlots], *main_fiber;
static UINT64 reference_clock, clock_step = 1000, apic_base_msr = 0xfee00c00ull; /* x2APIC */
static unsigned ipis, vm_cr_writes, unknown_msrs;
static int bsp_vm_cr_stuck;
static char serial[1 << 16];
/* A scripted event of the other side: `clock_hook` runs at the
 * `clock_hook_reads`-th reading of the reference clock from now. With
 * `publish_after`, a STARTUP message to a processor that is stalled in its
 * probe arms the counter with that number. */
static void (*clock_hook)(void);
static unsigned clock_hook_reads, publish_after, hook_slot;

static unsigned bad_intercepts; /* probe VMCBs with an undefined exception intercept or without the NMI's */

static void ap_yield(int state)
{
    ap_state[current] = state;
    SwitchToFiber(main_fiber);
}
/** Run the AP of `slot` until it next gives up the processor. */
static void ap_step(unsigned slot)
{
    const unsigned before = current;
    current = slot;
    SwitchToFiber(fiber[slot]);
    current = before;
}

static void fake_cpuid(int r[4], int leaf, int subleaf)
{
    (void)subleaf;
    r[0] = r[1] = r[2] = r[3] = 0;
    switch ((unsigned)leaf) {
    case 0: r[0] = 0x10; r[1] = 0x68747541; r[3] = 0x69746e65; r[2] = 0x444d4163; break;
    case 1: r[1] = (int)(apic_of[current] << 24); r[2] = (int)(1u << 26); break;
    case 0xd: r[0] = 7; r[1] = (int)processor[current].xsave_bytes; break;
    case 0x80000000u: r[0] = (int)0x8000000au; break;
    case 0x80000001u: r[2] = 4; break;
    case 0x80000008u: r[0] = 48; break;
    case 0x8000000au: r[0] = 1; r[1] = 8; r[3] = 1 | (1 << 3); break;
    default: break;
    }
}
static UINT64 fake_rdmsr(unsigned msr)
{
    const FakeProcessor *p = &processor[current];
    switch (msr) {
    case 0x40000020u:
        if (clock_hook_reads && !--clock_hook_reads) clock_hook();
        return reference_clock += clock_step;
    case 0xc0000080u: return p->efer;
    case 0xc0010117u: return p->hsave;
    case 0xc0010114u: return p->vm_cr;
    case 0x1bu: return apic_base_msr;
    case 0x802u: return apic_of[current];
    case 0x80fu: return p->svr;
    case 0x277u: return 0x0007040600070406ull;
    case 0x1d9u: return 0;
    default: ++unknown_msrs; return 0;
    }
}
static void fake_wrmsr(unsigned msr, UINT64 value);

/* ---- seams into the firmware headers ---- */
#define __readmsr(index) fake_rdmsr((unsigned)(index))
#define __writemsr(index, value) fake_wrmsr((unsigned)(index), (UINT64)(value))
#define __cpuid(r, leaf) fake_cpuid((r), (int)(leaf), 0)
#define __cpuidex(r, leaf, subleaf) fake_cpuid((r), (int)(leaf), (int)(subleaf))
#define __readcr0() ((UINT64)0x80050033u)
#define __readcr2() ((UINT64)0)
#define __readcr3() ((UINT64)0x1000u)
#define __readcr4() ((UINT64)((1u << 5) | (1u << 18)))
#define __writecr2(value) ((void)(value))
#define __writecr4(value) ((void)(value))
#define __readdr(index) ((UINT64)0)
#define __writedr(index, value) ((void)(value))
#define _xgetbv(index) ((UINT64)7)
#define _xsetbv(index, value) ((void)(value))
#define __svm_clgi() ((void)0)
static UINT8 first_idt[4096];
static void fake_sidt(void *pseudo)
{
    const UINT16 limit = 4095;
    const UINT64 base = (UINT64)(UINTN)first_idt;
    memcpy(pseudo, &limit, 2);
    memcpy((UINT8 *)pseudo + 2, &base, 8);
}
#define __sidt(pseudo) fake_sidt(pseudo)
/* One pause of a holding AP is one poll; the first processor's waits use
 * PAUSE too and go on. */
static void fake_pause(void)
{
    if (current) { ++ap_polls[current]; ap_yield(ApHeld); }
}
#define _mm_pause() fake_pause()

/* Memory types: each processor has writeback as the default MTRR type unless
 * uc_page names a page it holds as uncacheable. L1's tables map every address
 * to itself by 1 GiB leaves of PAT index 0. */
static UINT64 uc_page[MaxSlots];
static void test_cpuid(int r[4], int leaf)
{
    r[0] = r[1] = r[2] = r[3] = 0;
    if (leaf == 1) r[3] = 1 << 12;
    if ((unsigned)leaf == 0x80000008u) r[0] = 48;
}
static UINT64 test_mtrr(unsigned index)
{
    switch (index) {
    case 0xfe: return 8;
    case 0x2ff: return 0x806;
    case 0x200: return uc_page[current];
    case 0x201: return uc_page[current] ? 0x0000fffffffff800ull : 0;
    default: return 0;
    }
}
static UINT64 test_table(UINT64 table, unsigned index)
{
    if (table == 0x1000) return (0x100000 + (UINT64)index * 0x1000) | 7;
    return ((table - 0x100000) >> 12 << 39) | ((UINT64)index << 30) | 0x83;
}
#define STOCK_NPT_RDMSR(index) test_mtrr((unsigned)(index))
#define STOCK_NPT_CPUID(regs, leaf) test_cpuid(regs, leaf)
#define STOCK_HOST_TABLE_READ(table_pa, index) test_table((table_pa), (index))

static void stock_uart(const char *s);
static void stock_uart_hex(UINT64 v);

/* ---- the firmware, as firmware/l1_handoff.c includes it ---- */
#include "../../firmware/hv_config.h"
#include "../../firmware/stock_dram.h"
static Q35LowRam stock_ram;
#include "../../firmware/fixed_vmcb.h"
#include "../../firmware/hv_sha256.h"
#include "../../firmware/w01_memory.h"
#include "../../firmware/stock_cpu_exit.h"
#include "../../firmware/stock_vcpu.h"
#include "../../firmware/stock_smp_host.h"
#include "../../firmware/stock_smp_tramp.h"
#define stock_smp_tramp_build(page, args) ((void)(page), (void)(args), 1)
#define stock_smp_host_range(read, ctx, cr3, cr4, efer, limit, base, bytes, need) \
    ((void)(read), (void)(base), (void)(bytes), (void)(need), 1)
#include "../../firmware/stock_smp.h"

static void stock_uart(const char *s)
{
    const size_t used = strlen(serial), more = strlen(s);
    if (used + more < sizeof serial) memcpy(serial + used, s, more + 1);
}
static void stock_uart_hex(UINT64 v)
{
    char b[17];
    b[16] = 0;
    for (unsigned i = 16; i; v >>= 4) b[--i] = "0123456789ABCDEF"[v & 15];
    stock_uart(b);
}

/* ---- what stock_ap_entry.asm and vcpu_gpr.asm define ---- */
StockSmpApRow *StockApTable;
UINT32 StockApCount;
volatile UINT32 *StockApMarks[256];
UINT8 StockApEarlyIdtr[10];
volatile long StockNmiBoardStop;
/* Bodies differ so that the linker cannot fold the handlers into one address. */
static volatile int which_handler;
void StockApEntry(void) { which_handler = 1; }
void StockApFault(void) { which_handler = 2; }
void StockNmiGate(void) { which_handler = 3; }
void StockApLoadTables(const UINT8 *gdtr, const UINT8 *idtr, UINT16 tss) { (void)gdtr; (void)idtr; (void)tss; }
__declspec(noreturn) void StockApPark(void) { for (;;) ap_yield(ApParked); }
void RunGprGuest(UINTN vmcb_pa, UINT64 frame[14])
{
    UINT8 *vmcb = (UINT8 *)vmcb_pa;
    (void)frame;
    /* Exception intercepts 2 and 9 are undefined (APM vol. 2 physical pp. 1004, 1005). */
    bad_intercepts += FIELD(UINT32, Exceptions) != 0xfffffdfbu || !(FIELD(UINT32, Intercepts) & (1u << 1));
    if (current && processor[current].stall_in_probe) { processor[current].stall_in_probe = 0; ap_yield(ApStalled); }
    FIELD(UINT64, ExitCode) = processor[current].probe_fails ? 0x400 : 0x78;
    FIELD(UINT64, Rip) = FixedGuestGpa + 3;
    FIELD(UINT64, NextRip) = FixedGuestGpa + 4;
    FIELD(UINT64, Rax) = (FIELD(UINT64, Rax) & ~0xffffull) | StockSmpTestMarker;
}
#if HV_STOCK_SMP >= 2
/* Bytes that were not zero, when an AP reached its loop, in the pages the
 * contract of StockSmpRunAp() hands over as zero. */
static UINTN dirty_bytes;
__declspec(noreturn) void StockSmpRunAp(UINTN slot)
{
    if (slot != current) ++unknown_msrs; /* called with another processor's slot */
    const struct { UINTN first, pages; } zero[] = {
        { StockSmpExtHost, 1 }, { StockSmpBanks, 2 }, { StockSmpVcpu, STOCK_SMP_PAGES_OF(sizeof(StockVcpu)) } };
    for (unsigned i = 0; i < 3; ++i) {
        const UINT8 *bytes = stock_smp_page(slot, zero[i].first);
        for (UINTN n = 0; n < zero[i].pages * EFI_PAGE_SIZE; ++n) dirty_bytes += bytes[n] != 0;
    }
    for (;;) ap_yield(ApRan);
}
#endif

static void __stdcall ap_fiber(void *parameter)
{
    StockSmpApMain((UINTN)parameter);
    for (;;) ap_yield(ApNotRun); /* StockSmpApMain never returns */
}

/* A STARTUP message runs the addressed processor, once, as far as it goes. */
static void fake_wrmsr(unsigned msr, UINT64 value)
{
    FakeProcessor *p = &processor[current];
    switch (msr) {
    case 0xc0000080u: p->efer = value; break;
    case 0xc0010117u: p->hsave = value; break;
    case 0xc0010114u:
        ++vm_cr_writes;
        if (!(current ? p->vm_cr_stuck : bsp_vm_cr_stuck)) p->vm_cr = value;
        break;
    case 0x80fu: p->svr = value; break;
    case 0x830u: {
        ++ipis;
        const UINT32 low = (UINT32)value, id = (UINT32)(value >> 32);
        if ((low & 0x700u) != 0x600u) break;
        for (unsigned row = 0; row < StockApCount; ++row) {
            const unsigned slot = row + 1;
            if (StockApTable[row].apic_id != id || processor[slot].absent) continue;
            if (ap_state[slot] == ApStalled && publish_after) clock_hook_reads = publish_after;
            if (ap_state[slot] != ApNotRun) continue;
            ap_step(slot);
        }
        break;
    }
    default: ++unknown_msrs; break;
    }
}

/* ---- firmware tables and boot services ---- */
static UINT8 rsdp[36], xsdt[44], madt[44 + 8 * 300];
static void checksum(UINT8 *table, unsigned bytes, unsigned at)
{
    UINT8 sum = 0;
    table[at] = 0;
    for (unsigned i = 0; i < bytes; ++i) sum = (UINT8)(sum + table[i]);
    table[at] = (UINT8)(0 - sum);
}
static void put32(UINT8 *p, UINT32 v) { memcpy(p, &v, 4); }
static void put64(UINT8 *p, UINT64 v) { memcpy(p, &v, 8); }
static void acpi_build(const UINT32 *ids, unsigned count)
{
    const unsigned mlen = 44 + 8 * count;
    memset(rsdp, 0, sizeof rsdp); memset(xsdt, 0, sizeof xsdt); memset(madt, 0, sizeof madt);
    memcpy(madt, "APIC", 4); put32(madt + 4, mlen); put32(madt + 36, 0xfee00000u);
    for (unsigned i = 0; i < count; ++i) {
        UINT8 *e = madt + 44 + 8 * i;
        e[1] = 8; e[3] = (UINT8)ids[i]; e[4] = 1;
    }
    checksum(madt, mlen, 9);
    memcpy(xsdt, "XSDT", 4); put32(xsdt + 4, 44); put64(xsdt + 36, (UINT64)(UINTN)madt); checksum(xsdt, 44, 9);
    memcpy(rsdp, "RSD PTR ", 8); rsdp[15] = 2; put32(rsdp + 20, 36); put64(rsdp + 24, (UINT64)(UINTN)xsdt);
    checksum(rsdp, 20, 8); checksum(rsdp, 36, 32);
}

static UINT8 *block;
static UINTN block_pages;
/* The page block is exactly as large as asked for, with an inaccessible page
 * behind it: a write past the end is a crash of this test. */
static EFI_STATUS EFIAPI fake_allocate(EFI_ALLOCATE_TYPE type, EFI_MEMORY_TYPE kind, UINTN pages, EFI_PHYSICAL_ADDRESS *at)
{
    (void)kind;
    if (type == AllocateMaxAddress) { *at = 0x9000; return EFI_SUCCESS; }
    unsigned long old;
    block = VirtualAlloc(0, (pages + 1) * EFI_PAGE_SIZE, 0x3000, 4);
    if (!block || !VirtualProtect(block + pages * EFI_PAGE_SIZE, EFI_PAGE_SIZE, 1, &old)) return EFI_OUT_OF_RESOURCES;
    memset(block, 0xa5, pages * EFI_PAGE_SIZE);
    block_pages = pages;
    *at = (EFI_PHYSICAL_ADDRESS)(UINTN)block;
    return EFI_SUCCESS;
}

/** A machine of `count` processors with APIC ids 0..count-1, of which `bsp`
 * is the first one; all alike and admissible. Then the firmware's reserve. */
static void machine(unsigned count, UINT32 bsp)
{
    static UINT32 ids[300];
    for (unsigned s = 0; s < MaxSlots; ++s) if (fiber[s]) { DeleteFiber(fiber[s]); fiber[s] = 0; }
    memset(&stock_smp, 0, sizeof stock_smp);
    memset(uc_page, 0, sizeof uc_page);
    memset(processor, 0, sizeof processor); memset(ap_state, 0, sizeof ap_state); memset(ap_polls, 0, sizeof ap_polls);
    memset((void *)StockApMarks, 0, sizeof StockApMarks);
    StockApTable = 0; StockApCount = 0; serial[0] = 0; current = 0;
    ipis = vm_cr_writes = unknown_msrs = 0; bsp_vm_cr_stuck = 0; clock_step = 1000; apic_base_msr = 0xfee00c00ull;
#if HV_STOCK_SMP >= 2
    dirty_bytes = 0;
#endif
    clock_hook_reads = publish_after = 0;
    for (unsigned i = 0; i < count; ++i) ids[i] = i;
    apic_of[0] = bsp;
    for (unsigned i = 0, slot = 1; i < count; ++i) if (i != bsp) apic_of[slot++] = i;
    for (unsigned s = 0; s < count; ++s) {
        processor[s].efer = 0xd01; processor[s].vm_cr = 8; /* LOCK: a bit that must survive */
        processor[s].xsave_bytes = 832; processor[s].svr = 0xff;
        if (s) fiber[s] = CreateFiber(0, ap_fiber, (void *)(UINTN)s);
    }
    processor[0].efer |= SVME;
    acpi_build(ids, count);
    static EFI_BOOT_SERVICES services;
    static EFI_CONFIGURATION_TABLE configuration;
    static EFI_SYSTEM_TABLE system;
    static const EFI_GUID acpi20 = { 0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 } };
    services.AllocatePages = fake_allocate;
    configuration.VendorGuid = acpi20; configuration.VendorTable = rsdp;
    system.ConfigurationTable = &configuration; system.NumberOfTableEntries = 1;
    block = 0; block_pages = 0;
    stock_smp_reserve(&services, &system);
}

static _Alignas(4096) UINT8 arena_bytes[2 * 4096];
/* The control arena: only addresses of its pages are used, never the pages. */
static StockArena *const arena = (StockArena *)arena_bytes;

/** The firmware's bring-up on the first processor, with the guest VMCB's
 * full TLB flush requested as at the cold state. */
static const char *bring_up(void)
{
    static _Alignas(4096) UINT8 guest_vmcb[4096];
    guest_vmcb[TlbControl] = 1;
    processor[0].hsave = 0;
    stock_smp.covered = TRUE; /* the final memory map is loader_reservation.h's subject */
    for (unsigned v = 0; v < 256; ++v) stock_smp_gate(first_idt, v, 0x38, StockApEntry, 0); /* stands for L1Halt */
    return stock_smp_start(guest_vmcb, arena);
}

typedef struct { UINT64 target; UINT16 selector; UINT8 ist, type; } Gate;
static Gate gate_of(const UINT8 *idt, unsigned vector)
{
    const UINT8 *g = idt + 16 * vector;
    UINT16 low, mid, selector; UINT32 high;
    memcpy(&low, g, 2); memcpy(&selector, g + 2, 2); memcpy(&mid, g + 6, 2); memcpy(&high, g + 8, 4);
    const Gate r = { (UINT64)high << 32 | (UINT64)mid << 16 | low, selector, g[4], g[5] };
    return r;
}
#define GATE_TO(g, fn) ((g).target == (UINT64)(UINTN)(fn) && (g).type == 0x8e)

/* ---- 1. the block: layout and roster for every size ---- */
typedef struct { UINTN first, count; } Span;
static int layout_case(unsigned count)
{
    const UINT32 bsp = count > 1 ? 1 : 0; /* not the first MADT entry */
    machine(count, bsp);
    CHECK(!stock_smp.refusal && stock_smp.cpus == count && stock_smp.bsp_apic == bsp);
    const StockSmpLayout l = stock_smp_layout(count);
    CHECK(l.pages == block_pages && stock_smp.block_pages == block_pages && stock_smp.slot_pages == l.slots);
    CHECK((UINT8 *)stock_smp.cpu == stock_smp_shared(l.records) && (UINT8 *)StockApTable == stock_smp_shared(l.rows));
    /* Every part lies in the block, page aligned, behind its predecessor, and large enough. */
    const Span parts[] = { { 0, StockSmpSharedPages },
                           { l.records, l.ids - l.records }, { l.ids, l.rows - l.ids },
                           { l.rows, l.slots - l.rows }, { l.slots, l.pages - l.slots } };
    for (unsigned i = 0; i < 4; ++i) CHECK(parts[i].first + parts[i].count == parts[i + 1].first);
    CHECK(parts[4].first + parts[4].count == l.pages);
    CHECK(parts[1].count * 4096 >= count * sizeof(StockSmpCpu) && parts[2].count * 4096 >= count * sizeof(UINT32) &&
          parts[3].count * 4096 >= count * sizeof(StockSmpApRow) && parts[4].count == (UINTN)count * StockSmpCpuPages);
    CHECK(stock_smp.cpu[0].apic_id == bsp);
    for (unsigned s = 0; s < count; ++s) CHECK(stock_smp.cpu[s].apic_id == apic_of[s] && !stock_smp.cpu[s].mark && !stock_smp.cpu[s].join);
    return 0;
}

#if HV_STOCK_SMP >= 2
/* The pages of one processor do not overlap and hold what is put in them. */
static int pages_case(void)
{
    const Span page[] = {
        { StockSmpStack, StockSmpStackPages }, { StockSmpIst, 1 }, { StockSmpGdt, 1 }, { StockSmpIdt, 1 },
        { StockSmpVmcb, 1 }, { StockSmpHsave, 1 }, { StockSmpFrame, 1 }, { StockSmpExtHost, 1 }, { StockSmpBanks, 2 },
        { StockSmpVcpu, (sizeof(StockVcpu) + 4095) / 4096 }, { StockSmpCpuRecord, (sizeof(StockCpu) + 4095) / 4096 } };
    const unsigned n = sizeof page / sizeof page[0];
    for (unsigned i = 0; i < n; ++i) {
        CHECK(page[i].count && page[i].first + page[i].count <= StockSmpCpuPages);
        for (unsigned j = i + 1; j < n; ++j)
            CHECK(page[i].first + page[i].count <= page[j].first || page[j].first + page[j].count <= page[i].first);
    }
    CHECK(sizeof(StockXstatePair) == 2 * 4096);
    return 0;
}
#endif

/* ---- 2. gates, tops of stacks, INIT redirection after a bring-up ---- */
static int bring_up_case(unsigned count)
{
    machine(count, count > 1 ? 1 : 0);
    CHECK(!bring_up() && !stock_smp.refusal && StockApCount == count - 1 && !unknown_msrs && !bad_intercepts);
    /* The probe hands the first processor its host save area back: the page of
     * the control arena, whatever the guest VMCB's address is. */
    CHECK(processor[0].hsave == (UINTN)w01_page(arena, HostSave));
    for (unsigned v = 0; v < 256; ++v) {
        const Gate g = gate_of(stock_smp_shared(StockSmpEarlyIdt), v);
        CHECK(GATE_TO(g, StockApFault) && !g.ist && g.selector == 0x18);
    }
    for (unsigned s = 1; s < count; ++s) {
        const UINT8 *idt = stock_smp_page(s, StockSmpIdt), *gdt = stock_smp_page(s, StockSmpGdt);
        for (unsigned v = 0; v < 256; ++v) {
            const Gate g = gate_of(idt, v);
            CHECK(g.ist == 1 && g.selector == 0x18);
            if (HV_STOCK_SMP >= 2 && v == 2) CHECK(GATE_TO(g, StockNmiGate));
            else CHECK(GATE_TO(g, StockApFault));
        }
        UINT64 ist1, idt_base, gdt_base;
        memcpy(&ist1, gdt + 0x100 + 0x24, 8);
        memcpy(&idt_base, stock_smp.cpu[s].idtr + 2, 8);
        memcpy(&gdt_base, stock_smp.cpu[s].gdtr + 2, 8);
        CHECK(ist1 == (UINTN)stock_smp_page(s, StockSmpIst) + 4096);
        CHECK(idt_base == (UINTN)idt && gdt_base == (UINTN)gdt);
        CHECK(StockApTable[s - 1].apic_id == apic_of[s] && !(StockApTable[s - 1].stack_top & 15) &&
              StockApTable[s - 1].stack_top == (UINTN)stock_smp_page(s, StockSmpStack) + 4 * 4096);
        CHECK(stock_smp.cpu[s].state == StockSmpDone && stock_smp.cpu[s].pass && processor[s].hsave ==
              (UINTN)stock_smp_page(s, StockSmpHsave));
    }
    /* The first processor's own IDT: with the join every exception vector marks
     * its record or takes a kick; without it no gate changes. */
    for (unsigned v = 0; v < 256; ++v) {
        const Gate g = gate_of(first_idt, v);
        CHECK(g.selector == 0x38 && !g.ist);
        if (HV_STOCK_SMP >= 2 && v == 2) CHECK(GATE_TO(g, StockNmiGate));
        else if (HV_STOCK_SMP >= 2 && v < 32) CHECK(GATE_TO(g, StockApFault));
        else CHECK(GATE_TO(g, StockApEntry));
    }
    unsigned marks = 0;
    for (unsigned id = 0; id < 256; ++id) marks += StockApMarks[id] != 0;
#if HV_STOCK_SMP >= 2
    CHECK(marks == count);
    for (unsigned s = 0; s < count; ++s)
        CHECK(StockApMarks[apic_of[s]] == &stock_smp.cpu[s].mark && processor[s].vm_cr == (8 | 2));
    for (unsigned s = 1; s < count; ++s) CHECK(ap_state[s] == ApHeld);
#else
    CHECK(!marks && !vm_cr_writes);
    for (unsigned s = 1; s < count; ++s) CHECK(ap_state[s] == ApParked);
#endif
    return 0;
}

#if HV_STOCK_SMP >= 2
static void publish_hook(void) { ap_step(hook_slot); }
static void arrive_hook(void) { stock_smp_arrived(hook_slot); }
static int said(const char *text) { return strstr(serial, text) != 0; }

/* ---- a page that is not writeback on one processor ---- */
/* Each page an AP's VMRUN uses, its own and the shared ones, refuses that AP
 * alone, before EFER.SVME; one the first processor uses turns SMP off. */
static int memory_type_case(void)
{
    static const struct { UINTN page; int shared; const char *name; } used[] = {
        { StockSmpVmcb, 0, ":VMCB:PA=" }, { StockSmpHsave, 0, ":HOST SAVE:PA=" },
        { StockSmpExtHost, 0, ":HOST VMSAVE:PA=" }, { StockSmpMaps + 2, 1, ":IOPM:PA=" },
        { StockSmpMaps + 4, 1, ":MSRPM:PA=" }, { StockSmpNpt + 3, 1, ":NESTED TABLES:PA=" } };
    for (unsigned i = 0; i < sizeof used / sizeof used[0]; ++i) {
        machine(4, 0);
        uc_page[2] = (UINTN)(used[i].shared ? stock_smp_shared(used[i].page) : stock_smp_page(2, used[i].page));
        CHECK(!bring_up() && !stock_smp.refusal && stock_smp.cpu[2].verdict == StockSmpMemoryType);
        CHECK(stock_smp.cpu[2].memory.pa == uc_page[2] && !stock_smp.cpu[2].memory.mtrr && stock_smp.cpu[2].memory.pat == 6);
        CHECK(said("HV:MEMTYPE:REFUSED:CPU=0000000000000002:") && said(used[i].name) &&
              said(":REFUSED:CONTROL MEMORY TYPE\r\n"));
        CHECK(!(processor[2].efer & SVME) && !processor[2].hsave && !stock_smp.cpu[2].launched && !stock_smp_bindable(2));
        CHECK(stock_smp_bindable(1) && stock_smp_bindable(3) && ap_state[2] == ApParked);
    }
    /* The arena's save pages, and its tables and maps, which every vCPU uses. */
    const UINTN common[] = { HostSave, W01ExtHost, Pml4, W01Pdpt, W01PdRam, W01Flash - 1, Iopm, Iopm + 2, Msrpm + 1 };
    for (unsigned i = 0; i < sizeof common / sizeof common[0]; ++i) {
        machine(3, 0);
        uc_page[1] = (UINTN)w01_page(arena, common[i]);
        CHECK(!bring_up() && stock_smp.cpu[1].verdict == StockSmpMemoryType && stock_smp.cpu[1].memory.pa == uc_page[1]);
        CHECK(stock_smp_bindable(2));
    }
    machine(3, 0);
    uc_page[0] = (UINTN)stock_smp_page(0, StockSmpVmcb);
    CHECK(!bring_up() && stock_smp.refusal && !strcmp(stock_smp.refusal, "CONTROL MEMORY TYPE") && !ipis && !vm_cr_writes);
    CHECK(said("HV:MEMTYPE:REFUSED:CPU=0000000000000000:VMCB:PA=") && said("HV:SMP:OFF:CONTROL MEMORY TYPE\r\n"));
    return 0;
}

/* ---- 3. a held AP joins when released; the arrival wait ---- */
static int join_case(void)
{
    machine(9, 0);
    CHECK(!bring_up());
    CHECK(!stock_smp_bindable(0) && !stock_smp_bindable(9) && !stock_smp_join(0) && !stock_smp_join(9));
    for (unsigned s = 1; s < 9; ++s) {
        CHECK(stock_smp_bindable(s) && ap_state[s] == ApHeld);
        ap_step(s);
        CHECK(ap_state[s] == ApHeld && ap_polls[s] == 2 && processor[s].svr == 0xff);
    }
    const StockCpu *cpu = stock_smp_bind_cpu(3);
    CHECK(cpu->hsave == stock_smp_page(3, StockSmpHsave) && processor[3].hsave == (UINTN)cpu->hsave);
    CHECK(cpu->host_gdt == stock_smp_page(3, StockSmpGdt) && cpu->ext_host == stock_smp_page(3, StockSmpExtHost));
    CHECK((UINT8 *)cpu->banks == stock_smp_page(3, StockSmpBanks) && cpu->xstate_bytes == 832 && cpu->xcr0 == 7);
    CHECK((UINT8 *)stock_smp_vcpu(3) == stock_smp_page(3, StockSmpVcpu) && !stock_smp_mark(3));
    /* Binding writes the StockCpu record only: the VMSAVE page, the XSAVE pair
     * and the vCPU pages stay as the bring-up zeroed them. */
    UINTN written = 0;
    for (UINTN n = 0; n < (UINTN)(StockSmpCpuRecord - StockSmpExtHost) * EFI_PAGE_SIZE; ++n)
        written += stock_smp_page(3, StockSmpExtHost)[n] != 0;
    CHECK(!written);
    /* The mark is read from the slot asked about. */
    stock_smp.cpu[0].mark = StockSmpMarkHostFault;
    stock_smp.cpu[3].mark = StockSmpMarkForeignNmi;
    CHECK(stock_smp_mark(3) == StockSmpMarkForeignNmi && stock_smp_mark(0) == StockSmpMarkHostFault);
    stock_smp.cpu[0].mark = stock_smp.cpu[3].mark = StockSmpMarkNone;
    UINTN silent = 0;
    CHECK(!stock_smp_join_wait(&silent)); /* nothing released: nothing to wait for */
    CHECK(stock_smp_join(2) && stock_smp_join(5));
    for (unsigned s = 1; s < 9; ++s) ap_step(s);
    for (unsigned s = 1; s < 9; ++s) {
        CHECK(ap_state[s] == (s == 2 || s == 5 ? ApRan : ApHeld));
        CHECK(processor[s].svr == (s == 2 || s == 5 ? 0x1ffu : 0xffu));
    }
    CHECK(!dirty_bytes); /* the released APs found their pages zero */
    /* Silent APs: one second for all of them together, and the first is named. */
    const UINT64 before = reference_clock;
    const char *stop = stock_smp_join_wait(&silent);
    CHECK(stop && !strcmp(stop, "PROCESSOR NO ANSWER") && silent == 2);
    CHECK(reference_clock - before >= 10000000 && reference_clock - before <= 10000000 + 2 * clock_step);
    stock_smp_arrived(2);
    stop = stock_smp_join_wait(&silent);
    CHECK(stop && !strcmp(stop, "PROCESSOR NO ANSWER") && silent == 5);
    /* The last one arrives while the first processor waits. */
    hook_slot = 5; clock_hook = arrive_hook; clock_hook_reads = 50;
    CHECK(!stock_smp_join_wait(&silent) && !clock_hook_reads);
    /* A clock that stands still ends the wait and is named as such. */
    stock_smp.cpu[5].arrived = 0; clock_step = 0; silent = 0;
    stop = stock_smp_join_wait(&silent);
    CHECK(stop && !strcmp(stop, "REFERENCE CLOCK") && silent == 5 && !unknown_msrs);
    /* The way out puts the first processor's VM_CR back, once. */
    CHECK(processor[0].vm_cr == (8 | 2));
    stock_smp_leave();
    CHECK(processor[0].vm_cr == 8);
    const unsigned writes = vm_cr_writes;
    stock_smp_leave();
    CHECK(vm_cr_writes == writes);
    return 0;
}

/* ---- 4. a refused or failed AP parks and cannot be released ---- */
static int refused_case(void)
{
    machine(7, 0);
    processor[1].vm_cr = 16;          /* SVMDIS: refused by admission */
    processor[2].probe_fails = 1;     /* admitted, probe failed */
    processor[3].xsave_bytes = 2432;  /* other XSAVE area size */
    processor[4].vm_cr_stuck = 1;     /* R_INIT does not stay */
    CHECK(!bring_up() && !unknown_msrs);
    CHECK(stock_smp.cpu[1].verdict == StockSmpSvmDisabled && stock_smp.cpu[2].verdict == StockSmpAdmitted &&
          !stock_smp.cpu[2].pass && stock_smp.cpu[3].verdict == StockSmpXstateRow &&
          stock_smp.cpu[4].verdict == StockSmpRInitStuck);
    CHECK(!(processor[3].efer & SVME) && !processor[3].hsave);
    CHECK(said(":REFUSED:XSTATE ROW\r\n") && said(":REFUSED:VM CR R_INIT STUCK\r\n") &&
          said("HV:SMP:ROSTER:CPUS=0000000000000007:X2ONLY=") && !said("OVERFLOW"));
    for (unsigned s = 1; s < 7; ++s) {
        const int good = s >= 5;
        CHECK(stock_smp.cpu[s].state == StockSmpDone && ap_state[s] == (good ? ApHeld : ApParked));
        CHECK(stock_smp_bindable(s) == good);
        if (good) continue;
        CHECK(!stock_smp_join(s) && !stock_smp.cpu[s].join);
        stock_smp.cpu[s].join = 1; /* a write nobody should make */
        ap_step(s);
        CHECK(ap_state[s] == ApParked && processor[s].svr == 0xff);
    }
    return 0;
}

/* ---- 5. every order of the first processor's close and the AP's publish ---- */
static int close_publish_case(void)
{
    /* The AP publishes while the first processor waits (1), or after the wait
     * has ended and before the record is closed (2): it is counted, holds and
     * can be released. */
    for (unsigned when = 1; when <= 2; ++when) {
        machine(3, 0);
        processor[2].stall_in_probe = 1;
        clock_step = 10000000; /* the first reading after the start ends a wait */
        clock_hook = publish_hook; hook_slot = 2; publish_after = when;
        CHECK(!bring_up() && stock_smp.cpu[2].state == StockSmpDone && ap_state[2] == ApHeld);
        CHECK(stock_smp_join(2));
        ap_step(2);
        CHECK(ap_state[2] == ApRan);
    }
    /* The record is closed first: the publish fails and the AP parks, also
     * when `join` is set. */
    machine(4, 0);
    processor[2].stall_in_probe = 1;
    CHECK(!bring_up() && ap_state[2] == ApStalled && stock_smp.cpu[2].state == StockSmpAbandoned);
    CHECK(said("TIMEOUT:STARTED") && ap_state[1] == ApHeld && ap_state[3] == ApHeld);
    CHECK(!stock_smp_bindable(2) && !stock_smp_join(2));
    stock_smp.cpu[2].join = 1;
    ap_step(2);
    CHECK(ap_state[2] == ApParked && stock_smp.cpu[2].pass && processor[2].svr == 0xff &&
          stock_smp.cpu[2].state == StockSmpAbandoned);
    /* Its probe has passed now; the closed record alone keeps it out. */
    stock_smp.cpu[2].join = 0;
    CHECK(!stock_smp_bindable(2) && !stock_smp_join(2) && !stock_smp.cpu[2].join);
    /* The record is closed before the AP arrives at all. */
    machine(3, 0);
    processor[2].absent = 1;
    CHECK(!bring_up() && stock_smp.cpu[2].state == StockSmpAbandoned && said("TIMEOUT:NO START"));
    stock_smp.cpu[2].join = 1;
    ap_step(2);
    CHECK(ap_state[2] == ApParked && !stock_smp.cpu[2].stage && processor[2].efer == 0xd01 && !stock_smp_bindable(2));
    return 0;
}

/* ---- 6. SMP off, and the APIC enable in both modes ---- */
static int off_case(void)
{
    machine(3, 0);
    bsp_vm_cr_stuck = 1;
    CHECK(!bring_up() && stock_smp.refusal && !strcmp(stock_smp.refusal, "VM CR R_INIT STUCK"));
    CHECK(said("HV:SMP:OFF:VM CR R_INIT STUCK\r\n") && !ipis && !stock_smp_bindable(1));
    CHECK(GATE_TO(gate_of(first_idt, 2), StockApEntry) && processor[0].vm_cr == 8);
    /* Whatever the block then holds, no slot exists: a record that reads as
     * bindable and released is neither released nor waited for. */
    UINTN silent = 0;
    stock_smp.cpu[1].state = StockSmpDone; stock_smp.cpu[1].pass = TRUE;
    CHECK(!stock_smp_bindable(1) && !stock_smp_join(1));
    stock_smp.cpu[1].join = 1;
    CHECK(!stock_smp_join_wait(&silent));
    stock_smp_leave();
    machine(2, 7);
    silent = 0;
    CHECK(stock_smp.refusal && !strcmp(stock_smp.refusal, "BSP NOT IN MADT"));
    CHECK(!bring_up() && !ipis && !vm_cr_writes && !stock_smp_bindable(1) && !stock_smp_join_wait(&silent));
    stock_smp_leave();
    CHECK(!vm_cr_writes);
    return 0;
}

static int apic_case(void)
{
    UINT32 *registers = VirtualAlloc(0, 4096, 0x3000, 4);
    CHECK(registers);
    machine(1, 0);
    registers[0xf0 / 4] = 0x2ff; /* FCC and the spurious vector stay */
    apic_base_msr = (UINT64)(UINTN)registers | 0x800;
    stock_smp_apic_enable(&stock_smp_ops);
    for (unsigned i = 0; i < 1024; ++i) CHECK(registers[i] == (i == 0xf0 / 4 ? 0x3ffu : 0));
    apic_base_msr = 0xfee00c00ull;
    processor[0].svr = 0x2ff;
    stock_smp_apic_enable(&stock_smp_ops);
    CHECK(processor[0].svr == 0x3ff && !unknown_msrs);
    return 0;
}
#endif

int main(void)
{
    static const unsigned sizes[] = { 1, 2, 8, 9, 255 };
    main_fiber = ConvertThreadToFiber(0);
    for (unsigned i = 0; i < 5; ++i) if (layout_case(sizes[i]) || bring_up_case(sizes[i])) return 1;
    /* Without the join a processor has ten pages: no vCPU pages. */
#if HV_STOCK_SMP >= 2
    CHECK(StockSmpCpuPages > 10 && !pages_case());
    if (join_case() || refused_case() || close_publish_case() || off_case() || apic_case() || memory_type_case()) return 1;
    puts("stock SMP block, gates, INIT redirection and join for 1, 2, 8, 9 and 255 processors: PASS");
#else
    CHECK(StockSmpCpuPages == 10);
    puts("stock SMP block and gates without the join for 1, 2, 8, 9 and 255 processors: PASS");
#endif
    return 0;
}
