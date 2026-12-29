/** @file The loader's way out of x2APIC mode, for the images that take the table IVRS away (ASK_MODES of ip_ask.h):
 * all processors go to xAPIC mode, or none. Included by ip_loader.c only, for the look program writes no MSR.
 *
 *   x2_leave()  behind every question, in front of the loader's first allocation. The first processor goes out and back
 *               again, alone: that shows whether this machine allows it. Then the others go, and the first one last,
 *               for it sends the calls. Then every processor is asked once more, over calls in the new mode.
 *   x2_back()   for refuse(). Only the processors that were changed, each from the state it is in, and the first one
 *               last again. Behind a stop halfway the first one goes out once more in front of that, if there is one
 *               to call. Only a processor in xAPIC mode is called; another one is NOTBACK.
 *
 * So x2_back() calls no processor that its record shows in another mode. No page that was read says that such a message
 * arrives. For Family 1Ah Model 44h a disabled APIC, as at reset, takes "only SMI, NMI, INIT, and ExtInt" (PPR 57896
 * Rev. 3.00, physical p. 55). EDK II (edk2-stable202502, MpLib.c) waits for the called one without a limit, in
 * WaitApWakeup(). Calls between two modes that remain: those of ask_processors() in the negative iommu-one-stays; those
 * on a machine that the firmware left in both modes, where ask_processors() has had an answer to the same calls before;
 * and one that EDK II makes itself when a processor gives no answer in time, in front of its return
 * (ResetProcessorToIdleState()). A call that hangs has no line in the log. The loader's last text on the screen is then
 * the one about leaving the mode, or about setting back what was changed.
 *
 * "p." is a physical page of AMD APM vol. 2, 24593 Rev. 3.46. The way out leads through the disabled APIC; the way back
 * is one write from xAPIC mode and two from the disabled APIC (pp. 1149, 1150). Not every processor allows the first
 * write: for Family 19h Model 61h it "results in a #GP" (PPR 56713 Rev. 3.05, physical p. 120), for Family 1Ah Model 44h
 * it is allowed (PPR 57896 Rev. 3.00, physical p. 121). No list of models decides here, the try does. Each processor
 * has the #GP gate of probe_begin() meanwhile, one after the other, for there is one IDT for it.
 *
 * No page that was read says what the registers hold behind the disabled APIC: only that all local interrupts are off
 * (p. 1123), and what the way from xAPIC to x2APIC mode keeps (p. 1150). So they are written back and compared.
 * Not kept: the logical ID, which the hardware sets with each change to x2APIC mode (pp. 1150, 1155); the last message
 * and the error status. An interrupt that arrives while the APIC is disabled is lost; with one that waits already
 * nothing is changed. The one that would be missed is the tick of the firmware's timer: see x2_ticks().
 *
 * Four bits or eight: with 410h bit 2 clear a physical destination of xAPIC mode is compared in four bits only, and one
 * that ends in Fh is a broadcast, by PPR 57896, physical p. 64 (APM p. 1128 says of the ID that it has four bits then). A
 * message to ID 10h would also reach ID 0, and an INIT to ID 0Fh also the processor that sends it. So ask_leave() refuses
 * with APIC ID WIDTH, in front of any change, if one ID is above 14 and one processor does not show the bit set. It is not
 * settled that a processor does as that page says: APM p. 1139 compares with "the unique APIC ID value", and Linux v6.6
 * takes the ID for eight bits wide on every family behind 16h (arch/x86/kernel/cpu/amd.c). The bit stays as the firmware
 * has it. A possible later step is to set it on each processor before the first call in xAPIC mode; but by APM p. 1125 an
 * INIT clears it. EDK II sends one in front of each call if its processors wait in HLT, and the hypervisor sends one to
 * each processor that the system starts, so a bit that was found set is no proof for the time behind the start either.
 *
 * Lines, none of them on a machine in xAPIC mode:
 *   HV:IP:CPUS:X2APIC:CONTROL=  register 410h of the first processor, and of each one with another answer, or why it was not
 *                               read, in front of any change (ask_astray() of ip_ask.h)
 *   HV:IP:CPUS:X2APIC:STAYS=    why the mode was not left, in front of X2APIC MODE WITHOUT IVRS (also ask_leave()); APIC
 *                               is the processor. FAULT: a write raised #GP. MODE: MSR 1Bh IS not what was written, WAS.
 *                               APIC ID: another one in xAPIC mode. REGISTERS: the MSR of one that is not as it WAS, and
 *                               what it IS. OTHER MAP: CR3 (MSR=0) or the PAT is not the first processor's. INTERRUPT
 *                               WAITS, NO ANSWER, NO WAY BACK (the first one's try), NO MEMORY, or a name of
 *                               probe_begin(). NO TICK: the firmware's timer events do not come, in front of the
 *                               change or, with LEFT in front of it, behind it. A second line STAYS: why the first one
 *                               could not go out once more for x2_back()
 *   HV:IP:CPUS:X2APIC:LEFT=     how many processors were changed; BASE, MSR 1Bh of the first one now
 *   HV:IP:CPUS:X2APIC:TIMER=    SET ANEW: a tick was lost, and the firmware's timer was given its period again
 *   HV:IP:CPUS:X2APIC:BACK=     how many of them (OF) are in x2APIC mode again, behind a refusal
 *   HV:IP:CPUS:X2APIC:NOTBACK=  one that is not, by its APIC ID; its MSR 1Bh was BASE and is NOW. TIMER: they all are, but
 *                               the firmware's timer events do not come any more
 *
 * Host test: lab/tests/ip_ask_test.c. */
#ifndef HV_IP_X2_LEAVE_H
#define HV_IP_X2_LEAVE_H
#include "ip_ask.h"

#ifndef X2_LOAD
#define X2_LOAD(at) (*(const volatile uint32_t *)(uintptr_t)(at))
#define X2_STORE(at, value) (*(volatile uint32_t *)(uintptr_t)(at) = (value))
#endif

enum { X2Base = 0x1b, X2Extd = 1 << 10, X2Ae = 1 << 11 };
/** The registers by their MSR; in the page each is at (MSR - 800h) * 16 (p. 1151). In the order of writing: the spurious
 * interrupt register first, for while its bit 8 is 0 no mask of an LVT entry can be cleared (p. 1135); the timer's initial
 * count last, for it starts the timer (p. 1130). 841h comes twice: the eight interrupt enable registers can be written
 * only while its bit 0 is set (p. 1128), and x2_put() sets that the first time. */
static const uint16_t x2_kept[] = {
    0x80f, 0x808, 0x833, 0x834, 0x835, 0x836, 0x837,
    0x841, 0x848, 0x849, 0x84a, 0x84b, 0x84c, 0x84d, 0x84e, 0x84f, 0x841,
    0x850, 0x851, 0x852, 0x853, 0x854, 0x855, 0x856, 0x857, 0x83e, 0x832, 0x838};
enum { X2Kept = sizeof x2_kept / sizeof x2_kept[0], X2Open = 7, /* 841h for the first time */
       X2Timer = X2Kept - 2, X2Count = X2Kept - 1 };            /* 832h and 838h */

/** X2Same: as the firmware left it. X2Begun: somewhere on the way. X2Left: in xAPIC mode, and all was found good. */
typedef enum { X2Same, X2Begun, X2Left } X2State;
typedef struct {
    uint64_t base, now;     /**< MSR 1Bh as found, and behind the way back; now is 0 while it has gone no way back */
    UINTN number;           /**< the firmware's for this processor */
    const char *why;
    volatile uint32_t state; /**< X2State. The processor itself sets it, in front of its first write */
    uint32_t id, has;       /**< has: bit i, x2_kept[i] is there */
    uint32_t value[X2Kept];
    uint32_t msr;           /**< the first register that is not as it was */
    uint64_t was, is;
} X2Cpu;
static X2Cpu *x2_cpu; /* the first processor, then the others; NULL: nobody was asked to change */
static uint32_t x2_count;
static uint64_t x2_cr3; /* of the first processor: ask_leave() has looked at the page through it */
static EFI_MP_SERVICES_PROTOCOL *x2_mp;
static const char x2_waits[] = "INTERRUPT WAITS";

/** An LVT entry has two bits that only the APIC writes: delivery status 12 and remote IRR 14 (pp. 1129, 1130). */
static uint32_t x2_bits(uint32_t msr) { return (msr >= 0x832 && msr <= 0x837) || msr >= 0x850 ? ~0x5000u : ~0u; }

/** Read what is to be kept. The extended registers are there with bit 31 of the version; 840h then has the number of
 * extended LVT entries in 23:16 and the interrupt enable registers in bit 0 (pp. 1126, 1127). In x2APIC mode. */
static void x2_read(X2Cpu *c)
{
    uint64_t version = 0, more = 0, value = 0;
    (void)ip_msr_read(0x803, &version);
    if (version >> 31 & 1) (void)ip_msr_read(0x840, &more);
    (void)ip_msr_read(0x802, &value);
    c->id = (uint32_t)value;
    c->has = 0;
    for (unsigned i = 0; i < X2Kept; ++i) {
        const uint32_t msr = x2_kept[i];
        if (msr == 0x841 ? !(version >> 31 & 1) : msr >= 0x850 ? msr - 0x850 >= (more >> 16 & 0xff) : msr > 0x841 && !(more & 1)) continue;
        if (ip_msr_read(msr, &value)) continue;
        c->has |= 1u << i;
        c->value[i] = (uint32_t)value & x2_bits(msr);
    }
    /* A one-shot timer that has run out would start again with its initial count (p. 1130). */
    value = 0;
    (void)ip_msr_read(0x839, &value);
    if (!(c->value[X2Timer] >> 17 & 1) && !(uint32_t)value) c->has &= ~(1u << X2Count);
}
/** @param page the APIC's page; 0: by MSR, in x2APIC mode. */
static void x2_put(const X2Cpu *c, uint64_t page)
{
    for (unsigned i = 0; i < X2Kept; ++i) {
        if (!(c->has >> i & 1)) continue;
        /* The next bit of `has` is the first interrupt enable register: is there one? */
        const uint32_t value = c->value[i] | (i == X2Open ? c->has >> (i + 1) & 1 : 0);
        if (page) X2_STORE(page + ((uint64_t)(x2_kept[i] - 0x800) << 4), value);
        else (void)ip_msr_write(x2_kept[i], value);
    }
}
static int x2_differs(X2Cpu *c, uint64_t page)
{
    for (unsigned i = 0; i < X2Kept; ++i) {
        const uint32_t msr = x2_kept[i];
        uint64_t is = 0;
        if (!(c->has >> i & 1)) continue;
        if (page) is = X2_LOAD(page + ((uint64_t)(msr - 0x800) << 4));
        else if (ip_msr_read(msr, &is)) is = ~c->value[i];
        if (!(((uint32_t)is ^ c->value[i]) & x2_bits(msr))) continue;
        c->msr = msr;
        c->was = c->value[i];
        c->is = (uint32_t)is;
        return 1;
    }
    return 0;
}
/** Is an interrupt in service (ISR, 810h to 817h) or requested (IRR, 820h to 827h; p. 1152)? */
static int x2_busy(void)
{
    uint64_t any = 0, value;
    for (uint32_t msr = 0x810; msr < 0x828; ++msr)
        if ((msr & 0x18) != 0x18 && !ip_msr_read(msr, &value)) any |= value;
    return any != 0;
}

static const char *x2_other(X2Cpu *c, uint32_t msr, uint64_t was, uint64_t is, const char *why)
{
    c->msr = msr;
    c->was = was;
    c->is = is;
    return why;
}
/** This processor leaves x2APIC mode. Behind probe_begin(), which has the interrupts off.
 * @return NULL, also if it was in xAPIC mode already: then nothing is changed. Else why not; with the state X2Begun the
 *         processor is on the way, and x2_in() has to follow. */
static const char *x2_out(X2Cpu *c)
{
    uint64_t now = 0, pat = 0;
    (void)ip_msr_read(X2Base, &c->base);
    if (!(c->base & X2Extd)) return 0;
    const uint64_t page = c->base & UINT64_C(0x000ffffffffff000), out = (c->base & ~(uint64_t)X2Extd) | X2Ae;
    (void)ip_msr_read(0x277, &pat);
    if (__readcr3() != x2_cr3) return x2_other(c, 0, x2_cr3, __readcr3(), "OTHER MAP");
    if (pat != ask_first.msr[IpAlikePat]) return x2_other(c, 0x277, ask_first.msr[IpAlikePat], pat, "OTHER MAP");
    x2_read(c);
    if (x2_busy()) return x2_waits;
    c->state = X2Begun;
    if (ip_msr_write(X2Base, c->base & ~(uint64_t)(X2Ae | X2Extd))) {
        c->state = X2Same; /* a fault leaves the register as it was (p. 707) */
        return "FAULT";
    }
    if (ip_msr_write(X2Base, out)) return "FAULT";
    (void)ip_msr_read(X2Base, &now);
    if (now != out) return x2_other(c, X2Base, out, now, "MODE"); /* a disabled APIC's page is memory (PPR 57896, physical p. 52) */
    x2_put(c, page);
    const uint32_t id = X2_LOAD(page + 0x20) >> 24; /* the messages of xAPIC mode go by this one */
    if (id != c->id) return x2_other(c, 0x802, c->id, id, "APIC ID");
    if (x2_differs(c, page)) return "REGISTERS";
    c->state = X2Left;
    return 0;
}
/** This processor goes back to x2APIC mode from where it is. Behind probe_begin(). With the state X2Same it is back. */
static void x2_in(X2Cpu *c)
{
    uint64_t now = 0;
    (void)ip_msr_read(X2Base, &now);
    if (!(now & X2Ae) && !ip_msr_write(X2Base, now | X2Ae)) now |= X2Ae;
    if (!(now & X2Extd)) (void)ip_msr_write(X2Base, now | X2Extd);
    (void)ip_msr_read(X2Base, &c->now);
    if (c->now != c->base) return;
    x2_put(c, 0);
    if (!x2_differs(c, 0)) c->state = X2Same;
}
static VOID EFIAPI x2_out_there(VOID *at)
{
    X2Cpu *c = at;
    Probe probe;
    c->why = probe_begin(&probe);
    if (c->why) return;
    c->why = x2_out(c);
    if (c->state == X2Begun) x2_in(c);
    probe_end(&probe);
}
static VOID EFIAPI x2_in_there(VOID *at)
{
    Probe probe;
    if (probe_begin(&probe)) return;
    x2_in(at);
    probe_end(&probe);
}
/** @return 0: it did not come back within a second, and the firmware has ended it. */
static int x2_run(EFI_AP_PROCEDURE what, X2Cpu *c)
{
    if (c != x2_cpu) return x2_mp->StartupThisAP(x2_mp, what, c->number, 0, 1000000, c, 0) == EFI_SUCCESS;
    what(c);
    return 1;
}

static const char *x2_stays(const X2Cpu *c, const char *why)
{
    ASK_TEXT(ASK_HEAD "CPUS:X2APIC:STAYS="); ASK_TEXT(why);
    if (c) { ASK_FIELD(":APIC=", c->id); ASK_FIELD(":MSR=", c->msr); ASK_FIELD(":WAS=", c->was); ASK_FIELD(":IS=", c->is); }
    ASK_END();
    return "X2APIC MODE WITHOUT IVRS";
}
/** Do the firmware's timer events come? A tick that arrives while the APIC is disabled is lost, and then there may be no
 * other one: HpetTimer.c of EDK II sets the next one only in the handler of the last. Without them the watchdog is dead
 * too, and whoever waits for an event waits for ever. Two ticks, for the second one shows that the handler has ended the
 * first one (EOI), in the mode that is set now.
 * The timer's protocol is not meant for a loader: by PI 1.9, volume 2, it "may only be consumed by the DXE Foundation or
 * DXE drivers that produce other DXE Architectural Protocols". It is used only if an event did not come within a second.
 * @param anew if they do not come, give the timer its own period again and look once more: that starts it in EDK II. */
static int x2_ticks(EFI_BOOT_SERVICES *bs, int anew)
{
    static EFI_GUID guid = EFI_TIMER_ARCH_PROTOCOL_GUID;
    EFI_TIMER_ARCH_PROTOCOL *timer = 0;
    EFI_EVENT event = 0;
    UINT64 period = 0;
    unsigned came;
    if (bs->CreateEvent(EVT_TIMER, TPL_CALLBACK, 0, 0, &event) != EFI_SUCCESS) return 0;
    for (;; anew = 0) {
        /* 100 ns and not 0: for 0 EDK II signals the event at once, without a tick (CoreSetTimer()). */
        for (came = 0; came < 2 && bs->SetTimer(event, TimerRelative, 1) == EFI_SUCCESS; ++came) {
            unsigned ms = 0;
            while (bs->CheckEvent(event) != EFI_SUCCESS && ++ms <= 1000) bs->Stall(1000);
            if (ms > 1000) break;
        }
        if (came == 2 || !anew) break;
        if (bs->LocateProtocol(&guid, 0, (void **)&timer) != EFI_SUCCESS || !timer ||
            timer->GetTimerPeriod(timer, &period) != EFI_SUCCESS || !period || timer->SetTimerPeriod(timer, period) != EFI_SUCCESS) break;
        ASK_TEXT(ASK_HEAD "CPUS:X2APIC:TIMER=SET ANEW"); ASK_END();
    }
    bs->CloseEvent(event);
    return came == 2;
}

/** One processor leaves the mode. If an interrupt waits on the first one, the firmware gets 10 ms to take it. The others
 * wait in EDK II with their interrupts off, so there it stays, and that ends in a refusal.
 * @return NULL; "X2APIC MODE WITHOUT IVRS" behind its line. */
static const char *x2_change(EFI_BOOT_SERVICES *bs, X2Cpu *c)
{
    for (unsigned i = 0; ; ++i) {
        if (!x2_run(x2_out_there, c)) c->why = "NO ANSWER";
        if (c->why != x2_waits || i == 100) break;
        bs->Stall(100);
    }
    return c->why ? x2_stays(c, c->why) : 0;
}

/** All processors leave x2APIC mode. Behind ask_leave() with the answer ask_try. Behind a refusal refuse() has to call
 * x2_back().
 * @param m, ids, count as for ask_processors(), which has found every processor of the MADT.
 * @return NULL: all are in xAPIC mode. "X2APIC MODE WITHOUT IVRS"; behind the change a name of ask_processors(). */
static const char *x2_leave(EFI_BOOT_SERVICES *bs, const IpMapCpu *m, const uint32_t *ids, uint32_t count)
{
    static EFI_GUID guid = EFI_MP_SERVICES_PROTOCOL_GUID;
    static EFI_PROCESSOR_INFORMATION info;
    UINTN total = 0, enabled = 0, self = 0;
    uint32_t left = 0;
    if (bs->LocateProtocol(&guid, 0, (void **)&x2_mp) != EFI_SUCCESS || !x2_mp ||
        x2_mp->GetNumberOfProcessors(x2_mp, &total, &enabled) != EFI_SUCCESS || x2_mp->WhoAmI(x2_mp, &self) != EFI_SUCCESS) {
        if (count > 1) return "NO MP SERVICES";
        total = 0;
    }
    if (bs->AllocatePool(EfiLoaderData, count * sizeof *x2_cpu, (void **)&x2_cpu) != EFI_SUCCESS) {
        x2_cpu = 0;
        return x2_stays(0, "NO MEMORY");
    }
    __stosb((unsigned char *)x2_cpu, 0, count * sizeof *x2_cpu); /* X2Same */
    x2_count = 1;
    for (UINTN i = 0; i < total; ++i) {
        if (i == self || x2_mp->GetProcessorInfo(x2_mp, i, &info) != EFI_SUCCESS || !(info.StatusFlag & PROCESSOR_ENABLED_BIT)) continue;
        if (x2_count == count) return "PROCESSORS NOT ALL HERE";
        x2_cpu[x2_count].id = (uint32_t)info.ProcessorId; /* for a refusal in front of x2_read() */
        x2_cpu[x2_count++].number = i;
    }
    x2_cpu->id = ask_first.apic;
    x2_cr3 = __readcr3();
    if (!x2_ticks(bs, 0)) return x2_stays(0, "NO TICK");
    const char *why = x2_change(bs, x2_cpu);
    if (why) return why;
    (void)x2_run(x2_in_there, x2_cpu);
    if (x2_cpu->state != X2Same) return x2_stays(x2_cpu, "NO WAY BACK");
    const uint32_t end = x2_count - (HV_IP_IOMMU == 7); /* the negative iommu-one-stays forgets the last one */
    for (uint32_t i = 1; !why && i < end; ++i) why = x2_change(bs, &x2_cpu[i]);
    if (!why) why = x2_change(bs, x2_cpu);
    if (why) return why;
    for (uint32_t i = 0; i < x2_count; ++i) left += x2_cpu[i].state == X2Left;
    ASK_FIELD(ASK_HEAD "CPUS:X2APIC:LEFT=", left); ASK_FIELD(":BASE=", __readmsr(X2Base)); ASK_END();
    if (!x2_ticks(bs, 1)) return x2_stays(0, "NO TICK");
    why = ask_processors(bs, m, ids, count, 1);
    return why ? why : ask_modes();
}

/** May the first processor call this one from xAPIC mode, to take it back? Only if that is the mode it is in: by its
 * record, for one that stopped on its way may be disabled, or in x2APIC mode with a register that is not as it was. */
static int x2_calls(const X2Cpu *c)
{
    return c->state == X2Left || (c->state == X2Begun && (c->now & (X2Ae | X2Extd)) == X2Ae);
}

/** Undo x2_leave(). Nothing happens and nothing is said where no processor is changed.
 * @return NULL; "X2APIC MODE NOT BACK": the machine is not as the firmware left it, and no system may start on it. */
static const char *x2_back(EFI_BOOT_SERVICES *bs)
{
    uint32_t of = 0, back = 0;
    int apart = 0; /* some that the first one has to call are in xAPIC mode, and it is not */
    for (uint32_t i = 1; x2_cpu && i < x2_count; ++i) apart |= x2_calls(&x2_cpu[i]);
    if (apart && x2_cpu->state == X2Same) (void)x2_change(bs, x2_cpu);
    if (apart) apart = (__readmsr(X2Base) & (X2Ae | X2Extd)) != X2Ae;
    for (uint32_t i = 1; x2_cpu && i <= x2_count; ++i) {
        X2Cpu *c = &x2_cpu[i % x2_count]; /* the others, then the first one */
        if (c->state == X2Same) continue;
        ++of;
        if ((c == x2_cpu || (!apart && x2_calls(c))) && x2_run(x2_in_there, c) && c->state == X2Same) { ++back; continue; }
        ASK_FIELD(ASK_HEAD "CPUS:X2APIC:NOTBACK=", c->id); ASK_FIELD(":BASE=", c->base); ASK_FIELD(":NOW=", c->now); ASK_END();
    }
    if (of) { ASK_FIELD(ASK_HEAD "CPUS:X2APIC:BACK=", back); ASK_FIELD(":OF=", of); ASK_END(); }
    int all = back == of;
    if (all && x2_cpu && x2_cpu->now && !x2_ticks(bs, 1)) { /* the first one was out, if only for its try */
        ASK_TEXT(ASK_HEAD "CPUS:X2APIC:NOTBACK=TIMER"); ASK_END();
        all = 0;
    }
    if (x2_cpu) bs->FreePool(x2_cpu);
    x2_cpu = 0;
    return all ? 0 : "X2APIC MODE NOT BACK";
}
#endif
