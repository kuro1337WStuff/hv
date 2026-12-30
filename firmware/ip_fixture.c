/** @file The fixture of the in-place hypervisor: an EFI application at the boot manager's
 * place, started by ip_loader.c as its guest. It asks what an operating system would find:
 * are the registers those of the machine, is the hypervisor's memory out of reach, do
 * interrupts arrive once each, does the hypervisor need anything that the machine's owner
 * may overwrite after ExitBootServices?
 *
 * With several processors it also starts each of the others, as an operating system does.
 * They run the same checks one after the other, and then count in the guest while the
 * first one changes an MTRR. Then each is started once more, out of the running guest. Last
 * comes the guest of ip_fixture_smp.h, which starts them all again and lets them send each
 * other messages at the same time. With HV_IP_DELIVERY it is that of ip_fixture_delivery.h, with
 * HV_IP_BREAKPOINT that of ip_fixture_breakpoint.h, with HV_IP_VIEW that of ip_fixture_view.h, with
 * HV_IP_TRACK that of ip_fixture_track.h, with HV_IP_TRAP that of ip_fixture_trap.h, with HV_IP_CALLS that of
 * ip_fixture_call.h and with HV_IP_COPY that of ip_fixture_copy.h, which also run on a single processor.
 *
 * With HV_IP_IOMMU it finds neither the table IVRS nor the function of the IOMMU, and the machine's
 * disks try to write to the hypervisor's memory while the firmware's drivers are still there
 * (ip_fixture_iommu.h). Everything behind that is the same. With a network port of the hypervisor's own as well
 * (HV_UNIT_SHOTS) two devices are hidden: the port with all its functions, and the one function of the IOMMU.
 *
 * With HV_IP_X2APIC each processor switches its APIC to x2APIC mode first, and everything
 * behind that is the same.
 *
 * The log port is hidden, so its lines and its verdict go through the calls of ip_call.h.
 * A failure ends the run with a stop of its name, success with FIXTURE DONE.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46, or of UEFI 2.11
 * where they say so. */
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <Protocol/LoadedImage.h>
#include <intrin.h>
#include "hv_config.h"
#include "ip_acpi.h"
#include "ip_call.h"
#include "ip_clock.h"
#include "ip_entry.h"  /* IpTrap */
#include "ip_fixture_smp.h"
#include "ip_start_page.h"
#include "ip_tables.h"
#if HV_IP_HIDE_CLASS || HV_IP_IOMMU
#include "ip_pci_hide.h" /* ip_pci_mcfg */
#endif
#if HV_IP_DELIVERY
#include "ip_fixture_delivery.h"
#endif
#if HV_IP_BREAKPOINT
#include "ip_fixture_breakpoint.h"
#endif
#if HV_IP_PACKETS == 1
#include "ip_fixture_served.h"
#endif
#if HV_ORDERS
#include "ip_fixture_serial.h"
#endif
#if HV_IP_VIEW
#include "ip_fixture_view.h"
#endif
#if HV_IP_TRACK
#include "ip_fixture_track.h"
#endif
#if HV_IP_TRAP
#include "ip_fixture_trap.h"
#endif
#if HV_IP_CALLS
#include "ip_fixture_call.h"
#endif
#if HV_IP_COPY
#include "ip_fixture_copy.h"
#endif
#pragma intrinsic(_disable, _enable)

/* ---- ip_fixture_gates.asm ---- */
extern void fx_gates(void), fx_back(void), fx_halt(void);
extern int fx_try(void (*op)(void));
extern void fx_vmrun(void), fx_vmload(void), fx_vmsave(void), fx_clgi(void), fx_stgi(void), fx_skinit(void),
    fx_invlpga(void), fx_vmmcall(void), fx_invd(void), fx_svme(void);
extern void fx_ask(void), fx_vector(const uint8_t in[768], uint8_t out[768], uint64_t avx);
extern uint64_t fx_bank(const uint64_t in[48], uint64_t out[48]);
__declspec(noreturn) extern void fx_shutdown(uint64_t mark);
__declspec(noreturn) extern void fx_switch(uint64_t cr3, const void *gdtr, const void *idtr, uint64_t stack,
                                           void (*then)(void));
extern void fx_join(void);

enum { FxTimer = 0x40, FxSpurious = 0xff, FxStack = 0x8000 };
static EFI_BOOT_SERVICES *bs;
static uint64_t image, image_end, tables, tables_end;
static uint64_t block, block_bytes, low_page;
static uint64_t area; /* 2 MiB of the fixture's memory, mapped by 4 KiB pages */
static IpPmTimer timer;
static uint64_t gdt[IpGdtBytes / 8], idt[512];
__declspec(align(16)) static uint8_t stack[FxStack];
__declspec(align(16)) static uint8_t map[0x10000];
static UINTN map_bytes, map_stride;
static volatile uint64_t ticks, foreign;
uint64_t fx_recover;

static uint64_t ask(IpAsk what) { return ip_call(IpCallAsk, what, 0, 0, 0); }
static void field(const char *name, uint64_t value) { ip_say(name); ip_say_hex(value); }
__declspec(noreturn) static void stop(const char *name)
{
    ip_send(IpCallStop, name);
    for (;;) { _disable(); __halt(); }
}

/* ---- the machine's own APIC ---- */
static uint64_t apic_base;
static int apic_x2;
static void apic_find(void)
{
    const uint64_t base = __readmsr(0x1b);
    if (!(base >> 11 & 1)) stop("FIXTURE APIC OFF");
    apic_x2 = base >> 10 & 1;
    apic_base = base & UINT64_C(0x000ffffffffff000);
}
/** Bits 11 and 10 of APIC_BASE together (p. 1150). CPUID Fn1 ECX[21] offers the mode (24594
 * Rev. 3.39 p. 1957). An INIT keeps it (p. 1151), so at a later start it is there already. */
static void apic_x2_on(void)
{
#if HV_IP_X2APIC
    int r[4];
    __cpuid(r, 1);
    if (!(r[2] >> 21 & 1)) stop("FIXTURE NO X2APIC");
    const uint64_t base = __readmsr(0x1b); /* not by apic_find(): apic_x2 may be read elsewhere now */
    if (!(base >> 10 & 1)) __writemsr(0x1b, base | 0x400);
    apic_find();
    if (!apic_x2) stop("FIXTURE X2APIC");
#endif
}
static void apic_write(unsigned offset, uint32_t value)
{
    if (apic_x2) __writemsr(0x800 + (offset >> 4), value);
    else *(volatile uint32_t *)(apic_base + offset) = value;
}

void fx_trap(IpTrap *t)
{
    if (t->vector == FxTimer) { ++ticks; apic_write(0xb0, 0); return; }
    if (t->vector == FxSpurious) return; /* no EOI for it */
    if (t->vector >= 32) { ++foreign; apic_write(0xb0, 0); return; }
    if (fx_recover && (t->vector == 6 || t->vector == 13)) {
        t->rip = (uint64_t)fx_back;
        t->rsp = fx_recover;
        t->rax = t->vector;
        return;
    }
    field("IP:FIXTURE:TRAP:VECTOR=", t->vector); field(":ERROR=", t->error); field(":RIP=", t->rip);
    field(":CR2=", __readcr2()); ip_say("\r\n");
    stop("FIXTURE TRAP");
}

/* ---- time, by the PM timer and not by the clock under test ---- */
static uint64_t pm_last;
/** Counts since the first call; calls are less than one round of 24 bits apart, 4.69 s. */
static uint64_t pm_now(void) { return pm_last = ip_pm_extend(pm_last, ip_pm_read(&timer)); }
static uint64_t pm_ms(uint64_t ms) { return ms * IP_PM_HZ / 1000; }

static const uint8_t *acpi_at(void *ctx, uint64_t pa, uint32_t len)
{
    (void)ctx; (void)len;
    return !pa || pa >> 47 ? 0 : (const uint8_t *)pa;
}

/* ---- checks ---- */
/** The registers against those before the entry. Without boot services CR3, the descriptor
 * tables and the selectors are left out: the firmware may change its own when it is told
 * to leave, and after fx_switch() they are the fixture's. */
static void check_registers(const char *when, int own_tables)
{
    uint8_t gdtr[16], idtr[16];
    uint16_t selector[8];
    _sgdt(gdtr);
    __sidt(idtr);
    ip_selectors(selector);
    const struct { IpAsk what; uint64_t now; int firmware; } row[] = {
        {IpAskCr0, __readcr0(), 0}, {IpAskCr4, __readcr4(), 0}, {IpAskEfer, __readmsr(0xc0000080u), 0},
        {IpAskPat, __readmsr(0x277), 0}, {IpAskDr7, __readdr(7), 0}, {IpAskCr3, __readcr3(), 1},
        {IpAskGdtBase, ip_le64(gdtr + 2), 1}, {IpAskGdtLimit, ip_le16(gdtr), 1},
        {IpAskIdtBase, ip_le64(idtr + 2), 1}, {IpAskIdtLimit, ip_le16(idtr), 1},
        {IpAskEs, selector[0], 1}, {IpAskCs, selector[1], 1}, {IpAskSs, selector[2], 1}, {IpAskDs, selector[3], 1}};
    unsigned same = 0;
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        if (own_tables && row[i].firmware) continue;
        const uint64_t before = ask(row[i].what);
        if (before != row[i].now) {
            field("IP:FIXTURE:REGISTER:WHAT=", row[i].what); field(":BEFORE=", before);
            field(":NOW=", row[i].now); ip_say("\r\n");
            stop("FIXTURE REGISTERS");
        }
        ++same;
    }
    ip_say("IP:FIXTURE:REGISTERS:"); ip_say(when); field(":SAME=", same); ip_say("\r\n");
}

static uint64_t pattern(uint64_t at) { return at * UINT64_C(0x9e3779b97f4a7c15) + 1; }
/** Are all quadwords of the page zero (`filled` = 0) or the pattern of `from`? */
static void check_page(uint64_t at, uint64_t from, int filled)
{
    for (uint64_t i = 0; i < 0x1000; i += 8) {
        const uint64_t value = *(const volatile uint64_t *)(at + i);
        if (value == (filled ? pattern(from + i) : 0)) continue;
        field("IP:FIXTURE:VISIBLE:AT=", at + i); field(":VALUE=", value); ip_say("\r\n");
        stop("HV MEMORY VISIBLE");
    }
}
static void fill_page(uint64_t at)
{
    for (uint64_t i = 0; i < 0x1000; i += 8) *(volatile uint64_t *)(at + i) = pattern(at + i);
}
/** Read and overwrite the hypervisor's memory. The writes have to end in the pages
 * reserved behind it, and the hypervisor has to answer as before. */
static void check_block(void)
{
    block = ask(IpAskBlock);
    block_bytes = ask(IpAskBlockBytes);
    low_page = ask(IpAskLow);
    for (uint64_t at = 0; at < block_bytes; at += 0x1000) check_page(block + at, 0, 0);
    check_page(low_page, 0, 0);
    for (uint64_t at = 0; at < block_bytes; at += 0x1000) fill_page(block + at);
    fill_page(low_page);
    for (uint64_t at = 0; at < block_bytes; at += 0x1000) check_page(block + block_bytes + at, block + at, 1);
    check_page(block + 2 * block_bytes, low_page, 1);
    if (ask(IpAskBlock) != block) stop("FIXTURE BLOCK");
    field("IP:FIXTURE:HIDDEN:BLOCK=", block); field(":PAGES=", block_bytes >> 12); field(":LOW=", low_page);
    ip_say("\r\n");
}
static void check_block_again(void)
{
    for (uint64_t at = 0; at < block_bytes; at += 0x1000) check_page(block + at, block + at, 1);
    check_page(low_page, low_page, 1);
    ip_say("IP:FIXTURE:HIDDEN:AGAIN\r\n");
}

/** All registers over an exit. */
static void check_bank(void)
{
    static uint64_t in[48], out[48];
    for (unsigned i = 0; i < 48; ++i) in[i] = pattern(i + 1);
    in[1] = IpCallAsk;
    in[2] = IpAskBlock;
    for (unsigned round = 0; round < 1000; ++round) {
        const uint64_t answer = fx_bank(in, out);
        for (unsigned i = 0; i < 48; ++i) {
            if (i == 14 || i == 15 || in[i] == out[i]) continue; /* 14 and 15 are no register */
            field("IP:FIXTURE:BANK:WHICH=", i); field(":BEFORE=", in[i]); field(":AFTER=", out[i]); ip_say("\r\n");
            stop("FIXTURE BANK");
        }
        if (answer != block) stop("FIXTURE BANK");
    }
    ip_say("IP:FIXTURE:BANK:PASS\r\n");
}

static void compare(const char *stop_name, unsigned which, uint64_t before, uint64_t after)
{
    if (before == after) return;
    field("IP:FIXTURE:STATE:WHICH=", which); field(":BEFORE=", before); field(":AFTER=", after); ip_say("\r\n");
    stop(stop_name);
}

/** State that no other check looks at, over exits: CR2, which VMRUN loads from the VMCB
 * (p. 986); FS, GS and the system call MSRs, which VMSAVE and VMLOAD carry (p. 990); and
 * DR0 to DR3, x87 and the vector registers, which neither does and the hypervisor has to
 * leave alone or put back. No breakpoint is enabled in DR7. */
static void check_state(void)
{
    static const uint32_t msr[] = {0xc0000100u, 0xc0000101u, 0xc0000102u, 0xc0000081u, 0xc0000082u, 0xc0000083u,
                                   0xc0000084u, 0x174, 0x175, 0x176};
    enum { Msrs = sizeof msr / sizeof msr[0] };
    __declspec(align(16)) static uint8_t in[768], out[768];
    uint64_t old[Msrs];
    int r[4];
    for (unsigned i = 0; i < Msrs; ++i) {
        old[i] = __readmsr(msr[i]);
        __writemsr(msr[i], 0x1230 + 0x11 * i); /* fits the narrowest of them */
    }
    __writedr(0, 0x10000); __writedr(1, 0x20000); __writedr(2, 0x30000); __writedr(3, 0x40000);
    __writecr2(0x5a5a5000);
    for (unsigned i = 0; i < 100; ++i) (void)ask(IpAskExits);
    compare("FIXTURE STATE", 0x20, 0x5a5a5000, __readcr2());
    compare("FIXTURE STATE", 0x30, 0x10000, __readdr(0));
    compare("FIXTURE STATE", 0x31, 0x20000, __readdr(1));
    compare("FIXTURE STATE", 0x32, 0x30000, __readdr(2));
    compare("FIXTURE STATE", 0x33, 0x40000, __readdr(3));
    for (unsigned i = 0; i < Msrs; ++i) {
        compare("FIXTURE STATE", i, 0x1230 + 0x11 * i, __readmsr(msr[i]));
        __writemsr(msr[i], old[i]);
    }
    __writedr(0, 0); __writedr(1, 0); __writedr(2, 0); __writedr(3, 0);

    __cpuid(r, 1);
    const int avx = (r[2] >> 26 & 5) == 5; /* XSAVE and AVX */
    const uint64_t cr4 = __readcr4();
    uint64_t xcr0 = 0;
    for (unsigned i = 0; i < sizeof in; ++i) in[i] = i < 32 ? 0 : (uint8_t)(pattern(i) >> 32);
    in[0] = 0x7f; in[1] = 0x03; in[4] = 0xff; in[24] = 0x80; in[25] = 0x5f; /* FCW; all valid; MXCSR rounds up */
    if (avx) {
        __writecr4(cr4 | 1u << 18);
        xcr0 = _xgetbv(0);
        _xsetbv(0, xcr0 | 7);
    }
    fx_vector(in, out, (uint64_t)avx);
    if (avx) {
        _xsetbv(0, xcr0);
        __writecr4(cr4);
    }
    for (unsigned i = 0; i < sizeof in; ++i) {
        /* Not state: what lies behind MXCSR and behind each x87 register, and bytes 416 to 511. */
        if ((i > 4 && i < 24) || (i > 27 && i < 32) || (i >= 32 && i < 160 && (i & 15) > 9) || (i >= 416 && i < 512)) continue;
        if (i >= 512 && !avx) break;
        compare("FIXTURE STATE", 0x1000 + i, in[i], out[i]);
    }
    field("IP:FIXTURE:STATE:AVX=", (uint64_t)avx); ip_say("\r\n");
}

static void check_area(void)
{
    for (uint64_t at = area; at < area + 0x8000; at += 8)
        if (*(const volatile uint64_t *)at != pattern(at)) {
            field("IP:FIXTURE:MTRR:AT=", at); ip_say("\r\n");
            stop("FIXTURE MTRR MEMORY");
        }
}
/** With the caches off. p. 691 asks for the same on every processor. Here only this one
 * changes: the others do not touch the page meanwhile, and the pair is put back. */
static void write_pair(uint32_t pair, uint64_t base, uint64_t mask)
{
    const uint64_t cr0 = __readcr0();
    __writecr0(cr0 | 1u << 30);
    __wbinvd();
    __writemsr(0x201 + 2 * pair, 0); /* not valid while the base changes */
    __writemsr(0x200 + 2 * pair, base);
    __writemsr(0x201 + 2 * pair, mask);
    __wbinvd();
    __writecr3(__readcr3());
    __writecr0(cr0);
    if (__readmsr(0x200 + 2 * pair) != base || __readmsr(0x201 + 2 * pair) != mask) stop("FIXTURE MTRR VALUE");
}
/** MTRRdefType is written and has to read so. With E clear the hypervisor holds the write
 * back (ip_msr.h): what counts here is that nobody notices. */
static void write_default(uint64_t value)
{
    __writemsr(0x2ff, value);
    compare("FIXTURE MTRR DEFAULT", 0x2ff, value, __readmsr(0x2ff));
}
/** With E clear no range counts (p. 688), so an operating system may clear all of them, the
 * one over the hypervisor's memory among them, and write them again before it sets E. */
static void ranges_away(uint32_t pairs)
{
    uint64_t mask[32];
    if (pairs > 32) pairs = 32;
    for (uint32_t i = 0; i < pairs; ++i) {
        mask[i] = __readmsr(0x201 + 2 * i);
        __writemsr(0x201 + 2 * i, 0);
    }
    for (uint32_t i = 0; i < pairs; ++i) compare("FIXTURE MTRR VALUE", 0x201 + 2 * i, 0, __readmsr(0x201 + 2 * i));
    check_area();
    for (uint32_t i = 0; i < pairs; ++i) {
        __writemsr(0x201 + 2 * i, mask[i]);
        compare("FIXTURE MTRR VALUE", 0x201 + 2 * i, mask[i], __readmsr(0x201 + 2 * i));
    }
}
/** One page becomes UC inside 2 MiB that had one type, with the MTRRs switched off around
 * the change, as an operating system may do it: E, FE and Type all clear. The hypervisor
 * has to split its leaf before the write counts (p. 690), and the memory has to be the same
 * through the new translation, with the page UC and after it is as before. */
static void check_mtrr(void)
{
    int r[4];
    uint32_t pair = 0;
    const uint32_t pairs = (uint32_t)__readmsr(0xfe) & 0xff;
    while (pair < pairs && (__readmsr(0x201 + 2 * pair) & 0x800)) ++pair;
    if (pair == pairs) stop("FIXTURE NO FREE MTRR");
    __cpuid(r, (int)0x80000008u);
    const uint64_t base = __readmsr(0x200 + 2 * pair), mask = __readmsr(0x201 + 2 * pair);
    const uint64_t field_bits = ((UINT64_C(1) << (r[0] & 0xff)) - 1) & ~UINT64_C(0xfff);
    for (uint64_t at = area; at < area + 0x8000; at += 0x1000) fill_page(at);
    const uint64_t before = ask(IpAskMapTables), standard = __readmsr(0x2ff);
    write_default(0);
    ranges_away(pairs);
    write_pair(pair, HV_FAULT_IP == 10 ? block : area + 0x3000, field_bits | 0x800);
    check_area();
    write_default(standard);
    const uint64_t after = ask(IpAskMapTables);
    if (after <= before) stop("FIXTURE MTRR MAP");
    check_area();
    fill_page(area + 0x3000);
    write_pair(pair, base, mask);
    check_area();
    field("IP:FIXTURE:MTRR:PAIR=", pair); field(":TABLES=", before); field(":SPLIT=", after); ip_say("\r\n");
}

/** The hypervisor's clock against the PM timer over half a second. Each of the two
 * readings lies between two of the timer, so an interruption widens the bound and never
 * gives a wrong verdict. Allowed beyond it: one part in a thousand. */
static void check_clock(void)
{
    const uint64_t a0 = pm_now(), c0 = ask(IpAskClock), a1 = pm_now();
    uint64_t b0;
    do b0 = pm_now(); while (b0 - a1 < pm_ms(500));
    const uint64_t c1 = ask(IpAskClock), b1 = pm_now();
    const uint64_t units = c1 - c0, least = (b0 - a1) * IP_CLOCK_UNITS_PER_SECOND / IP_PM_HZ;
    const uint64_t most = (b1 - a0) * IP_CLOCK_UNITS_PER_SECOND / IP_PM_HZ;
    field("IP:FIXTURE:CLOCK:UNITS=", units); field(":LEAST=", least); field(":MOST=", most); ip_say("\r\n");
    if (units + least / 1000 + 2 < least || units > most + most / 1000 + 2) stop("CLOCK");
}

/** Ten periods of a firmware timer: its interrupt still arrives. */
static void check_firmware_timer(void)
{
    EFI_EVENT event = 0;
    if (bs->CreateEvent(EVT_TIMER, TPL_CALLBACK, 0, 0, &event) != EFI_SUCCESS ||
        bs->SetTimer(event, TimerPeriodic, 100000) != EFI_SUCCESS) stop("FIXTURE FIRMWARE TIMER");
    const uint64_t begin = pm_now();
    for (unsigned n = 0; n < 10;) {
        if (bs->CheckEvent(event) == EFI_SUCCESS) ++n;
        if (pm_now() - begin > pm_ms(3000)) stop("FIXTURE FIRMWARE TIMER");
    }
    bs->CloseEvent(event);
    ip_say("IP:FIXTURE:FIRMWARETIMER:PASS\r\n");
}

#if HV_IP_IOMMU
#include "ip_fixture_iommu.h"
#endif

/** The log port is the model of ip_uart.h: the scratch register keeps two values, a byte
 * comes back in loopback, LSR is 60h outside of it (PC16550D data sheet SNLS378C, pp. 22-24).
 * The last line goes to THR and must not be in the log of a run: nothing is attached to
 * the guest's port. LCR, MCR and the scratch register are put back. */
static void check_log_port(void)
{
#if HV_IP_SCREEN
    /* The log is on a card or nowhere: what answers here is the machine's own, and not the model. */
    if (ask(IpAskLogPort) != 0x3f8) { ip_say("IP:FIXTURE:LOGPORT:NONE\r\n"); return; }
#endif
    const uint8_t lcr = __inbyte(0x3fb), mcr = __inbyte(0x3fc), scratch = __inbyte(0x3ff);
    for (unsigned i = 0; i < 2; ++i) {
        const uint8_t value = i ? 0x55 : 0xaa;
        __outbyte(0x3ff, value);
        if (__inbyte(0x3ff) != value) stop("FIXTURE LOG PORT");
    }
    __outbyte(0x3fb, 0x03); /* DLAB clear: offset 0 is RBR and THR */
    __outbyte(0x3fc, 0x10); /* loopback */
    __outbyte(0x3f8, 0xa5);
    if (!(__inbyte(0x3fd) & 1) || __inbyte(0x3f8) != 0xa5) stop("FIXTURE LOG PORT");
    __outbyte(0x3fc, 0x00);
    if (__inbyte(0x3fd) != 0x60) stop("FIXTURE LOG PORT");
    for (const char *t = "IP:FIXTURE:THR:LEAKED\r\n"; *t; ++t) __outbyte(0x3f8, (uint8_t)*t);
    __outbyte(0x3fc, mcr);
    __outbyte(0x3fb, lcr);
    __outbyte(0x3ff, scratch);
}

/** What a machine shows whose firmware has switched SVM off, and a serial port with
 * nothing attached. */
static void check_instructions(void)
{
    int r[4];
    __cpuid(r, (int)0x80000001u);
    const int skinit = r[2] >> 12 & 1;
    __cpuid(r, (int)0x8000000au);
    const int unlocked = skinit | (r[3] >> 2 & 1); /* STGI works without SVME then (pp. 984, 1073) */
    const struct { const char *name; void (*op)(void); int vector; } row[] = {
        {"VMRUN", fx_vmrun, 6}, {"VMLOAD", fx_vmload, 6}, {"VMSAVE", fx_vmsave, 6}, {"CLGI", fx_clgi, 6},
        {"STGI", fx_stgi, unlocked ? 0 : 6}, {"SKINIT", fx_skinit, 6}, {"INVLPGA", fx_invlpga, 6},
        {"VMMCALL", fx_vmmcall, 6}, {"INVD", fx_invd, 0}, {"SVME", fx_svme, 13}};
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        const int got = fx_try(row[i].op);
        if (got == row[i].vector) continue;
        ip_say("IP:FIXTURE:INSTRUCTION:"); ip_say(row[i].name); field(":VECTOR=", (uint64_t)got); ip_say("\r\n");
        stop("FIXTURE INSTRUCTION");
    }
    if ((__readmsr(0xc0010114u) & 0x18) != 0x18) stop("FIXTURE VM CR");
    check_log_port();
    field("IP:FIXTURE:INSTRUCTIONS:UNLOCKED=", (uint64_t)unlocked); ip_say("\r\n");
}

#if HV_IP_HIDE_CLASS || HV_IP_IOMMU
/** What is hidden of a device: all of it, or the one function that is the IOMMU. */
enum { PciFunctions = HV_IP_IOMMU && !HV_UNIT_SHOTS ? 1 : 8 };
#if HV_UNIT_SHOTS
static uint32_t pci_unit; /**< the function of the IOMMU, beside the device of `pci` */
#define PCI_UNIT(place) ((place) == pci_unit)
#else
#define PCI_UNIT(place) 0
#endif
/** #GP of ip_msr_access.asm, whose routines nothing here calls: ip_pci_hide.h names them. */
__declspec(noreturn) void ip_msr_gp_other(void) { stop("FIXTURE TRAP"); }

static IpPciHide pci; /* filled from the MCFG here, not from what the hypervisor has found */
static uint32_t pci_port(uint32_t place, unsigned offset)
{
    __outdword(IpPciAddress, 0x80000000u | place << 8 | offset);
    return __indword(IpPciData);
}
static void pci_wrong(const char *name, uint32_t place, unsigned offset, uint32_t got)
{
    field("IP:FIXTURE:PCI:AT=", place); field(":OFFSET=", offset); field(":GOT=", got); ip_say("\r\n");
    stop(name);
}
/** The hidden device reads as ones by memory and by port, with every width, in each of its hidden
 * functions, and loses what is written; every other place of its bus and of bus 0 answers the
 * same in both ways. */
static void check_pci(void)
{
    static const uint16_t at[] = {0x00, 0x04, 0x08, 0x10, 0x3c, 0xfc};
    const uint32_t device = pci.device[0];
    unsigned answers = 0;
#if HV_UNIT_SHOTS
    for (uint32_t n = 0; n <= PciFunctions; ++n) {
        const uint32_t place = n < PciFunctions ? device + n : pci_unit;
#else
    for (uint32_t place = device; place < device + PciFunctions; ++place) {
#endif
        const uint64_t page = ip_pci_page(&pci, place);
        for (unsigned i = 0; i < sizeof at / sizeof at[0]; ++i) {
            const uint64_t a = page + at[i];
            for (unsigned round = 0; round < 2; ++round) { /* the second one after the writes */
                if (ip_mmcfg_read(a) != 0xffffffffu) pci_wrong("FIXTURE PCI MEMORY", place, at[i], ip_mmcfg_read(a));
                if (*(volatile uint16_t *)(a + 2) != 0xffff || *(volatile uint8_t *)(a + 1) != 0xff)
                    pci_wrong("FIXTURE PCI MEMORY", place, at[i] + 1u, *(volatile uint8_t *)(a + 1));
                if (round) break;
                *(volatile uint32_t *)a = 0;
                *(volatile uint16_t *)(a + 2) = (uint16_t)place;
                *(volatile uint8_t *)(a + 1) = (uint8_t)place;
            }
        }
        if (ip_mmcfg_read(page + 0xffc) != 0xffffffffu) pci_wrong("FIXTURE PCI MEMORY", place, 0xffc, ip_mmcfg_read(page + 0xffc));
        for (unsigned i = 0; i < sizeof at / sizeof at[0]; ++i) {
            for (unsigned round = 0; round < 2; ++round) {
                const uint32_t got = pci_port(place, at[i]);
                if (got != 0xffffffffu || __inword(IpPciData + 2) != 0xffff || __inbyte(IpPciData + 1) != 0xff)
                    pci_wrong("FIXTURE PCI PORT", place, at[i], got);
                if (round) break;
                __outdword(IpPciData, 0);
                __outbyte(IpPciData + 3, (uint8_t)place);
            }
            if (__indword(IpPciAddress) != (0x80000000u | place << 8 | at[i]))
                pci_wrong("FIXTURE PCI ADDRESS", place, at[i], __indword(IpPciAddress));
        }
    }
    for (unsigned bus = 0; bus < 2; ++bus) {
        const uint32_t first = bus ? device & 0xff00 : 0;
        if (bus && !first) break;
        for (uint32_t place = first; place < first + 0x100; ++place) {
            const uint32_t id = ip_mmcfg_read(ip_pci_page(&pci, place));
            if ((place & (0x10000 - PciFunctions)) == device || PCI_UNIT(place)) continue;
            if (pci_port(place, 0) != id) pci_wrong("FIXTURE PCI NEIGHBOUR", place, 0, id);
            answers += id != 0xffffffffu;
        }
    }
    if (!answers) pci_wrong("FIXTURE PCI NEIGHBOUR", device, 0, 0);
    field("IP:FIXTURE:PCI:HIDDEN=", device); field(":NEIGHBOURS=", answers); ip_say("\r\n");
}
/** The device the hypervisor says it hides, and the memory range of configuration space. */
static void find_pci(uint64_t rsdp, uint64_t top)
{
    const uint8_t *mcfg = 0;
    uint32_t len = 0;
    const uint64_t hidden = ask(IpAskHidden);
    if (!(hidden >> 16)) stop("FIXTURE PCI NOTHING HIDDEN");
    pci.devices = 1;
    pci.device[0] = (uint16_t)hidden;
#if HV_UNIT_SHOTS
    const uint64_t unit = ask(IpAskUnitPlace);
    if (!(unit >> 16)) stop("FIXTURE PCI NOTHING HIDDEN");
    pci_unit = (uint16_t)unit;
#endif
    const char *why = ip_acpi_find(rsdp, acpi_at, 0, "MCFG", &mcfg, &len);
    if (!why) why = ip_pci_mcfg(mcfg, len, &pci);
    if (why) stop(why);
    if (ip_pci_page(&pci, 0) + 0x10000000 > top) stop("FIXTURE PCI MEMORY TOP");
}
#endif

/** One-shot timers of the local APIC, each one interrupt: while the guest computes, while
 * it causes exits, while it is halted, and with one that comes due behind CLI. */
static void check_timer(void)
{
    enum { Rounds = 100 };
    static const char *const name[4] = {"COMPUTE", "EXITS", "HALT", "HELD"};
    apic_find();
    __outbyte(0x21, 0xff); /* the 8259s are quiet */
    __outbyte(0xa1, 0xff);
    apic_write(0xf0, 0x100 | FxSpurious);
    apic_write(0x320, 0x10000 | FxTimer);
    apic_write(0x380, 0);      /* the firmware's timer stops */
    _enable();                 /* what the firmware left pending is not counted below */
    for (const uint64_t begin = pm_now(); pm_now() - begin < pm_ms(5);) _mm_pause();
    _disable();
    ticks = 0;                 /* the firmware's timer may have had the same vector */
    apic_write(0x3e0, 0xb);    /* divide by 1 (p. 1132) */
    apic_write(0x320, FxTimer); /* one-shot, not masked (p. 1130) */
    for (unsigned way = 0; way < 4; ++way) {
        for (unsigned n = 0; n < Rounds; ++n) {
            const uint64_t before = ticks, begin = pm_now();
            apic_write(0x380, 20000);
            if (way == 3) {
                while (pm_now() - begin < pm_ms(5)) _mm_pause();
                if (ticks != before) stop("FIXTURE TIMER HELD");
            }
            if (way != 2) _enable();
            while (ticks == before) {
                if (way == 1) (void)ask(IpAskExits);
                else if (way == 2) fx_halt();
                else _mm_pause();
                if (pm_now() - begin > pm_ms(1000)) {
                    _disable();
                    ip_say("IP:FIXTURE:TIMER:LOST:"); ip_say(name[way]); field(":ROUND=", n); ip_say("\r\n");
                    stop("FIXTURE TIMER LOST");
                }
            }
            _enable();
            for (unsigned i = 0; i < 20; ++i) (void)ask(IpAskExits); /* a second one would come now */
            _disable();
            if (ticks != before + 1) stop("FIXTURE TIMER TWICE");
        }
    }
    apic_write(0x320, 0x10000 | FxTimer);
    field("IP:FIXTURE:TIMER:TICKS=", ticks); field(":FOREIGN=", foreign); field(":X2APIC=", (uint64_t)apic_x2);
    ip_say("\r\n");
}

/* ---- the other processors ---- */
/** Read by fx_join in this order. Written for one processor at a time. */
typedef struct {
    uint64_t cr3;
    const uint8_t *gdtr, *idtr;
    uint64_t stack;
    void (*then)(void);
} FxOther;
enum { OtherAway, OtherHere, OtherDone };
static FxOther other;
static uint32_t ids[255], cpus; /* of the MADT, this processor's among them */
static uint64_t start_page, stacks; /* a page below 1 MiB; FxStack bytes for each other one */
static IpFixtureSmp together;       /* filled while the firmware can still give memory */
static volatile uint32_t other_index, other_state;
static volatile uint64_t beats[255];

/** The first processor waits by the hypervisor's clock: pm_now() has one user at a time,
 * and check_clock() has compared the two by now. */
static uint64_t units(uint64_t ms) { return ms * (IP_CLOCK_UNITS_PER_SECOND / 1000); }
static void other_wait(uint32_t state, uint64_t ms, const char *name)
{
    const uint64_t begin = ask(IpAskClock);
    while (other_state < state) {
        if (ask(IpAskClock) - begin > units(ms)) {
            field("IP:FIXTURE:OTHER:CPU=", other_index); field(":STATE=", other_state); ip_say("\r\n");
            stop(name);
        }
        _mm_pause();
    }
}
static void apic_send(uint32_t id, uint32_t low)
{
    _mm_mfence(); /* what the target reads is written before */
    if (apic_x2) { __writemsr(0x830, (uint64_t)id << 32 | low); return; }
    apic_write(0x310, id << 24);
    apic_write(0x300, low);
    const uint64_t begin = ask(IpAskClock);
    while (*(volatile uint32_t *)(apic_base + 0x300) >> 12 & 1)
        if (ask(IpAskClock) - begin > units(1000)) stop("FIXTURE ICR");
}

#if HV_IP_LINK
#include "ip_fixture_link.h"
#endif

/** What another processor does. The first one only waits until it is done, so the checks may
 * keep their static variables. But it sends the second STARTUP, or a later one, while this one runs already, by
 * apic_x2 and apic_base: apic_x2_on() must not write a mode there that it is about to leave
 * (trial 438, APIC PAGE IN X2APIC MODE). */
static void other_main(void)
{
    const uint32_t me = other_index;
    other_state = OtherHere;
    apic_x2_on();
    check_block_again();
    check_instructions();
#if HV_IP_HIDE_CLASS || HV_IP_IOMMU
    check_pci();
#endif
#if HV_IP_LINK
    check_link();
#endif
    check_timer();
    check_bank();
    check_clock();
    check_state();
    other_state = OtherDone;
#if HV_IP_LINK >= 8
    while (link_go != me) { ++beats[me]; _mm_pause(); }
    link_forbidden();
#endif
    for (;;) { ++beats[me]; _mm_pause(); }
}
static uint32_t others_again; /**< STARTUPs of other_again() in all starts; printed in front of IP:FIXTURE:PASS */
/** Behind the two STARTUPs: another one every 10 ms until the processor is here, for both can be lost
 * (HV:IP:LEAVE in ip_host.h). One that runs already does not notice. After 20 s it gives up, and other_wait()
 * stops a second later. The line also comes if nothing was lost and the start took longer than 10 ms. */
static void other_again(uint32_t id)
{
    uint32_t times = 0;
    const uint64_t begin = ask(IpAskClock);
    for (uint64_t sent = begin; other_state == OtherAway && ask(IpAskClock) - begin < units(20000);) {
        _mm_pause();
        if (ask(IpAskClock) - sent < units(10)) continue;
        apic_send(id, 0x4600 | ip_start_vector(start_page));
        sent = ask(IpAskClock); /* the hypervisor may have held the sender */
        ++times;
    }
    if (!times) return;
    others_again += times;
    field("IP:FIXTURE:STARTUP:AGAIN:ID=", id); field(":TIMES=", times); ip_say("\r\n");
}
/** INIT, 10 ms, STARTUP, 200 us, STARTUP for each, and then other_again(). One that ran before has to stand
 * still after its INIT, and to come back through the start page. */
static void start_others(void)
{
    int r[4];
    uint32_t n = 0;
    if (cpus < 2) return;
    __cpuid(r, 1);
    const uint32_t own = (uint32_t)r[1] >> 24;
    apic_find();
    const char *why = ip_start_build((uint8_t *)start_page, start_page, tables, (uint64_t)fx_join, (uint64_t)&other);
    if (why) stop(why);
    for (uint32_t i = 0; i < cpus; ++i) {
        if (ids[i] == own) continue;
        other_index = ++n;
        other_state = OtherAway;
        other.stack = stacks + (uint64_t)n * FxStack;
        field("IP:FIXTURE:OTHER:START:CPU=", n); field(":ID=", ids[i]); ip_say("\r\n");
        apic_send(ids[i], 0x4500);
        for (const uint64_t begin = ask(IpAskClock); ask(IpAskClock) - begin < units(10);) _mm_pause();
        const uint64_t stood = beats[n];
        for (const uint64_t begin = ask(IpAskClock); ask(IpAskClock) - begin < units(1);) _mm_pause();
        if (beats[n] != stood) stop("FIXTURE INIT IGNORED");
        apic_send(ids[i], 0x4600 | ip_start_vector(start_page));
        for (const uint64_t begin = ask(IpAskClock); ask(IpAskClock) - begin < units(1) / 5;) _mm_pause();
        apic_send(ids[i], 0x4600 | ip_start_vector(start_page));
        other_again(ids[i]);
        other_wait(OtherHere, 1000, "FIXTURE OTHER START");
        other_wait(OtherDone, 20000, "FIXTURE OTHER CHECKS");
        apic_find(); /* check_timer() of the other one has written what it found for itself */
    }
    if (n + 1 != cpus) stop("FIXTURE OTHER COUNT");
}
/** Each of the others still runs in the guest. */
static void check_others(void)
{
    if (cpus < 2) return;
    for (uint32_t n = 1; n < cpus; ++n) {
        const uint64_t before = beats[n], begin = ask(IpAskClock);
        while (beats[n] == before)
            if (ask(IpAskClock) - begin > units(1000)) {
                field("IP:FIXTURE:OTHER:CPU=", n); field(":BEATS=", before); ip_say("\r\n");
                stop("FIXTURE OTHER LOST");
            }
    }
    field("IP:FIXTURE:OTHERS:RUN=", cpus - 1); ip_say("\r\n");
}

/** What stores to the page of the APIC cost, with every processor in the guest: no exit for
 * each of them, unless the log says HV:IP:APICPAGE:SHUT. Reported only: a kick or an NMI is
 * an exit too. */
static void count_apic_stores(void)
{
    enum { Stores = 1000 };
    if (cpus < 2) return;
    apic_find();
    if (apic_x2) return;
    const uint32_t priority = *(volatile uint32_t *)(apic_base + 0x80);
    const uint64_t before = ask(IpAskExits);
    for (unsigned i = 0; i < Stores; ++i) apic_write(0x80, priority);
    const uint64_t exits = ask(IpAskExits) - before - 1; /* the question is one */
    field("IP:FIXTURE:APICPAGE:STORES=", Stores); field(":EXITS=", exits); ip_say("\r\n");
}

/* ---- the machine for itself ---- */
/** Overwrite what an operating system may take: loader and boot services memory (UEFI pp.
 * 236-237), but for the fixture itself. The loader and the firmware's tables are gone. */
static void overwrite(void)
{
    uint64_t pages = 0;
    for (UINTN i = 0; i + map_stride <= map_bytes; i += map_stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(map + i);
        if (d->Type != EfiLoaderCode && d->Type != EfiLoaderData && d->Type != EfiBootServicesCode &&
            d->Type != EfiBootServicesData) continue;
        for (UINT64 n = 0; n < d->NumberOfPages; ++n) {
            const uint64_t at = d->PhysicalStart + (n << 12);
            if ((at + 0x1000 > image && at < image_end) || (at >= tables && at < tables_end)) continue;
            if (start_page && at == start_page) continue;
            __stosq((unsigned long long *)at, UINT64_C(0xcccccccccccccccc), 512);
            ++pages;
        }
    }
    field("IP:FIXTURE:OVERWRITTEN:PAGES=", pages); ip_say("\r\n");
}

static int small_pages(uint64_t at) { return at < 0x200000 || at - area < 0x200000; }
/** Map [0, top) to itself: 4 KiB pages below 2 MiB, where the fixed MTRRs give more than
 * one memory type, and in `area`, where check_mtrr() does; else 2 MiB pages. */
static void map_all(uint64_t *pool, uint64_t top)
{
    uint64_t used = 1;
    for (uint64_t at = 0; at < top; at += small_pages(at) ? 0x1000 : 0x200000) {
        const unsigned leaf = small_pages(at) ? 12 : 21;
        uint64_t *table = pool;
        for (unsigned shift = 39; shift > leaf; shift -= 9) {
            uint64_t *slot = &table[at >> shift & 511];
            if (!*slot) *slot = (uint64_t)(pool + 512 * used++) | 3;
            table = (uint64_t *)(*slot & ~UINT64_C(0xfff));
        }
        table[at >> leaf & 511] = at | 3 | (leaf == 21 ? 0x80 : 0);
    }
}

static int read_map(UINTN *key)
{
    UINT32 version = 0;
    map_bytes = sizeof map;
    return bs->GetMemoryMap(&map_bytes, (EFI_MEMORY_DESCRIPTOR *)map, key, &map_stride, &version) == EFI_SUCCESS && map_stride;
}

#if HV_IP_PACKETS >= 2
static uint64_t mapped; /* by map_all(), from 0 */
/** Is the key of the packets in memory that the guest can read? Every page that the last memory map calls memory
 * (UEFI p. 237), also what an operating system has to preserve: the hidden block is among it, and the guest reads
 * there what is shown for it. No page is left out for its attributes: they say what a region supports, not how it is
 * set (UEFI p. 242). LEFT counts pages of memory that are not mapped here. Types that are no memory, or do not say
 * so, are not looked at. */
static void find_key(const char *when)
{
    uint64_t pages = 0, left = 0;
    for (UINTN i = 0; i + map_stride <= map_bytes; i += map_stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(map + i);
        const uint64_t bytes = d->NumberOfPages << 12;
        if ((d->Type < EfiLoaderCode || d->Type > EfiConventionalMemory) && d->Type != EfiACPIReclaimMemory &&
            d->Type != EfiACPIMemoryNVS) continue;
        if (d->PhysicalStart >= mapped || bytes > mapped - d->PhysicalStart) {
            left += d->NumberOfPages;
            continue;
        }
        const uint64_t at = ip_fixture_key_at(d->PhysicalStart, bytes);
        if (at != ~UINT64_C(0)) {
            field("IP:FIXTURE:KEY:AT=", at); field(":TYPE=", d->Type); ip_say(when); ip_say("\r\n");
            stop("FIXTURE LINK KEY");
        }
        pages += d->NumberOfPages;
    }
    field("IP:FIXTURE:KEY:PAGES=", pages); field(":LEFT=", left); ip_say(when); ip_say("\r\n");
}
#endif

#if HV_IP_PACKETS == 1 && HV_IP_LINK
/** Hand over the first page of SvPlaces pieces of 2 MiB that the last memory map calls free. Nobody else has them:
 * the fixture's own memory is allocated. Address 0 is left out, a tracking has no place for that frame. */
static void find_places(void)
{
    static uint64_t place[SvPlaces];
    uint32_t n = 0;
    for (UINTN i = 0; i + map_stride <= map_bytes; i += map_stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(map + i);
        const uint64_t end = d->PhysicalStart + (d->NumberOfPages << 12);
        if (d->Type != EfiConventionalMemory) continue;
        for (uint64_t at = (d->PhysicalStart + 0x1fffff) & ~UINT64_C(0x1fffff); at < end && n < SvPlaces; at += 0x200000)
            if (at) place[n++] = at;
    }
    if (n < SvPlaces) stop("SERVED PLACES");
    ip_fixture_served_places(place);
}
#endif

/** On the fixture's own stack and tables, without a firmware. */
static void alone(void)
{
#if HV_FAULT_IP == 7
    ip_say("IP:FIXTURE:SHUTDOWN\r\n");
    fx_shutdown(0);
#elif HV_FAULT_IP == 9
    const int vector = fx_try(fx_ask);
    if (vector != 6) stop("FIXTURE CALLS OPEN");
    fx_shutdown((uint64_t)vector); /* the only way left to say something */
#else
    /* A global translation of the firmware may be read-only: MOV CR3 has kept it. */
    const uint64_t cr4 = __readcr4();
    if (cr4 & 0x80) { __writecr4(cr4 & ~UINT64_C(0x80)); __writecr4(cr4); }
#if HV_IP_PACKETS >= 2
    ip_fixture_key();
    find_key(":START"); /* the memory of the loader and of the firmware is still as they have left it */
#endif
    overwrite();
    apic_x2_on();
    check_registers("ALONE", 1);
    check_block_again();
    check_instructions();
#if HV_IP_HIDE_CLASS || HV_IP_IOMMU
    check_pci();
#endif
#if HV_IP_LINK
    check_link();
#endif
    check_timer();
    check_bank();
    check_clock();
    check_state();
    start_others();
    check_mtrr();
    check_others();
    count_apic_stores();
    start_others(); /* each leaves and joins again: the page is closed and opened behind it */
    check_others();
    count_apic_stores();
#if HV_IP_LINK >= 8
    link_forbid();
    stop(link_kept);
#else
#if HV_IP_DELIVERY
    if (cpus < 2) stop("DELIVERY ONE PROCESSOR");
    ip_fixture_delivery(&together, apic_send);
#elif HV_IP_BREAKPOINT
    ip_fixture_breakpoint(&together, apic_send);
#elif HV_IP_PACKETS == 1
#if HV_IP_LINK
    find_places();
#endif
    ip_fixture_served(&together, apic_send);
#elif HV_ORDERS
    ip_fixture_serial(&together, apic_send);
#if HV_IP_PACKETS
    find_key(":END");
#endif
#elif HV_IP_VIEW
    ip_fixture_view(&together, apic_send);
#elif HV_IP_TRACK
    ip_fixture_track(&together, apic_send);
#elif HV_IP_TRAP
    ip_fixture_trap(&together, apic_send);
#elif HV_IP_CALLS
    ip_fixture_call(&together, apic_send);
#elif HV_IP_COPY
    ip_fixture_copy(&together, apic_send);
#else
    if (cpus > 1) ip_fixture_smp(&together);
#endif
    if (others_again) { field("IP:FIXTURE:STARTUP:AGAIN:OTHERS:ALL=", others_again); ip_say("\r\n"); }
    field("IP:FIXTURE:PASS:EXITS=", ask(IpAskExits)); ip_say("\r\n");
#if HV_IP_LINK
    stop(link_done());
#else
    stop("FIXTURE DONE");
#endif
#endif
#endif
}

/** The PM timer and the processors. */
static void find_machine(EFI_SYSTEM_TABLE *st)
{
    static const EFI_GUID want = EFI_ACPI_20_TABLE_GUID;
    const uint8_t *fadt = 0, *madt = 0;
    StockSmpCensus census;
    uint32_t len = 0;
    uint64_t rsdp = 0;
    for (UINTN i = 0; i < st->NumberOfTableEntries; ++i) {
        const uint64_t *a = (const uint64_t *)&st->ConfigurationTable[i].VendorGuid, *b = (const uint64_t *)&want;
        if (a[0] == b[0] && a[1] == b[1]) rsdp = (uint64_t)st->ConfigurationTable[i].VendorTable;
    }
    const char *why = ip_acpi_find(rsdp, acpi_at, 0, "FACP", &fadt, &len);
    if (!why) why = ip_pm_timer_from_fadt(fadt, len, &timer);
    if (!why) why = ip_acpi_find(rsdp, acpi_at, 0, "APIC", &madt, &len);
    if (!why) why = ip_acpi_processors(madt, len, ids, sizeof ids / sizeof ids[0], &census);
    if (why) stop(why);
    cpus = census.count;
#if HV_IP_HIDE_CLASS || HV_IP_IOMMU
    find_pci(rsdp, UINT64_C(1) << 32); /* map_all() maps at least 4 GiB */
#endif
#if HV_IP_IOMMU
    unit_unlisted(rsdp);
#endif
#if HV_IP_LINK
    find_link(rsdp, UINT64_C(1) << 32);
#endif
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE handle, EFI_SYSTEM_TABLE *st)
{
    static EFI_GUID loaded_image = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *loaded = 0;
    EFI_PHYSICAL_ADDRESS pool = 0xffffffffu, low = 0xfffff; /* 32-bit code loads CR3 */
    EFI_STATUS status;
    UINTN key = 0;
    uint64_t top = UINT64_C(1) << 32;
    static uint8_t gdtr[16], idtr[16];
    bs = st->BootServices;
    if (bs->HandleProtocol(handle, &loaded_image, (void **)&loaded) != EFI_SUCCESS || !loaded) stop("FIXTURE IMAGE");
    image = (uint64_t)loaded->ImageBase;
    image_end = image + loaded->ImageSize;
    field("IP:FIXTURE:START:IMAGE=", image); field(":BYTES=", loaded->ImageSize); ip_say("\r\n");
    find_machine(st);
    pm_last = ip_pm_read(&timer) & IP_PM_MASK;
    check_registers("FIRMWARE", 0);
    check_block();
    check_bank();
    check_clock();
    check_firmware_timer();
#if HV_IP_IOMMU
    check_unit();
#endif

    if (!read_map(&key)) stop("FIXTURE MEMORY MAP");
    for (UINTN i = 0; i + map_stride <= map_bytes; i += map_stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(map + i);
        const uint64_t end = d->PhysicalStart + (d->NumberOfPages << 12);
        if (d->Type >= EfiLoaderCode && d->Type <= EfiConventionalMemory && end > top) top = end;
    }
    if (timer.memory && timer.address >= top) stop("FIXTURE PM TIMER");
    const UINTN own = (UINTN)(5 + (top >> 39) + (top >> 30)), checks = own + 1024 + (cpus - 1) * (FxStack >> 12);
    const int more = cpus > 1 || HV_IP_BREAKPOINT || HV_ORDERS || HV_IP_VIEW || HV_IP_TRACK || HV_IP_TRAP || HV_IP_CALLS ||
                     HV_IP_COPY;
    const UINTN pages = checks + (more ? (UINTN)((sg_memory_bytes(cpus) + 0xfff) >> 12) : 0);
    if (bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, pages, &pool) != EFI_SUCCESS) stop("FIXTURE MEMORY");
    if (more) {
        if (bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, 1, &low) != EFI_SUCCESS || !low) stop("FIXTURE LOW PAGE");
        start_page = low;
        stacks = pool + ((own + 1024) << 12); /* the top of other n, from 1, is n * FxStack above */
        together.start_page = low;
        together.memory = pool + (checks << 12);
        together.memory_bytes = sg_memory_bytes(cpus);
        together.ids = ids;
        together.cpus = cpus;
        together.timer = timer;
        together.say = ip_say;
        together.stop = stop;
    }
    tables = pool;
    tables_end = pool + (pages << 12);
    area = (pool + (own << 12) + 0x1fffff) & ~UINT64_C(0x1fffff);
    __stosq((unsigned long long *)pool, 0, pages * 512);
    map_all((uint64_t *)pool, top);
#if HV_IP_PACKETS >= 2
    mapped = top;
#endif
    ip_gdt_build(gdt, 0);
    for (unsigned v = 0; v < 256; ++v) ip_idt_gate(idt, v, (uint64_t)fx_gates + 16 * v, IpSelCode, 0);
    gdtr[0] = sizeof gdt - 1; gdtr[1] = 0; ip_put64(gdtr + 2, (uint64_t)gdt);
    idtr[0] = 0xff; idtr[1] = 0x0f; ip_put64(idtr + 2, (uint64_t)idt);
    other.cr3 = pool;
    other.gdtr = gdtr;
    other.idtr = idtr;
    other.then = other_main;

    if (HV_FAULT_IP != 9) ip_call(IpCallKeep, 0, 0, 0, 0);
    /* A notification may change the map, so a refused call is made again with a new key. */
    unsigned tries = 0;
    do {
        if (!read_map(&key)) stop("FIXTURE MEMORY MAP");
        status = bs->ExitBootServices(handle, key);
    } while (status != EFI_SUCCESS && ++tries < 4);
    if (status != EFI_SUCCESS) stop("FIXTURE EXIT");
    _disable();
    if (HV_FAULT_IP != 9) check_registers("LEFT", 1);
    fx_switch(pool, gdtr, idtr, (uint64_t)stack + FxStack, alone);
}
