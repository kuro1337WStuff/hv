/** @file The guest of ip_fixture_breakpoint.h: one small program on all processors, with a hidden
 * breakpoint in it, beneath the in-place hypervisor only.
 *
 * Processor 0 sends all orders and prints; another one prints only when it fails. Page numbers are
 * physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#include <Uefi.h>
#include "hv_config.h"
#include "ip_fixture_blocks.h"
#include "ip_fixture_breakpoint.h"
#include "ip_orders.h"

/** One processor, at the start of its block. */
typedef struct {
    DlHead head;
    uint64_t words[IpDebugWords];    /**< the stack of the program, which uses none */
    volatile uint64_t passes, left;  /**< counted by the program */
    volatile uint64_t own, ticks;    /**< its #DB and #BP, its timer interrupts */
    uint64_t exits;
    uint64_t dr[4], dr7;             /**< the guest's own, as they have to be read back */
    volatile uint32_t go;            /**< 1: run `phase`; 0 again when it is done */
} BpCpu;
_Static_assert(sizeof(BpCpu) <= DlIdtAt, "the IDT has a page of its own");
_Static_assert(offsetof(BpCpu, head) == 0, "ip_fixture_delivery.asm finds the head at the start of the block");

static const DlKind bp_flags[2] = {{.flags = 0}, {.flags = DlIf}};
static const BpPhase *phase;
static uint64_t base, process, second; /* the blocks; CR3 of the two processes */
static uint32_t cpus;
static IpOrderClient client = {ip_order_call, 0x42504649 /* "BPFI" */, 0};
static uint64_t lost; /* records so far */

static BpCpu *cpu_of(uint32_t index) { return (BpCpu *)dl_block(base, index + 1); }
static uint64_t program(const BpPhase *p) { return dl_block(base, 0) + (p->int3 ? BpProgramAt : 0); }
static uint64_t site_of(const BpPhase *p) { return program(p) + (p->int3 ? BpNop : BpInc); }

/** The first processor to fail stops the machine; its line does not mix with that of another.
 * @param t NULL behind a phase. */
__declspec(noreturn) static void fail(const BpCpu *me, const char *name, const DlTrap *t, uint64_t a, uint64_t b)
{
    static volatile long failed;
    if (_InterlockedExchange(&failed, 1)) for (;;) { _disable(); __halt(); }
    ip_say("IP:BREAKPOINT:FAIL:PHASE="); ip_say(phase->name);
    field(":CPU=", me->head.index); field(":PASSES=", me->passes); field(":OWN=", me->own); field(":TICKS=", me->ticks);
    field(":A=", a); field(":B=", b);
    if (t) { field(":VECTOR=", t->vector); field(":RIP=", t->rip); field(":RFLAGS=", t->rflags); }
    ip_say("\r\n");
    stop(name);
}

/* ---- on each processor ---- */
static void apic_write(unsigned offset, uint32_t value)
{
    const uint64_t apic = __readmsr(0x1b);
    if (apic >> 10 & 1) __writemsr(0x800 + (offset >> 4), value); /* x2APIC mode (pp. 1150-1151) */
    else *(volatile uint32_t *)((apic & UINT64_C(0x000ffffffffff000)) + offset) = value;
}
/** One interrupt, by the timer of the processor (pp. 1130-1132). */
static void timer(int on)
{
    apic_write(0xf0, 0x100 | SgSpurious);
    apic_write(0x3e0, 0xb);
    apic_write(0x320, (on ? 0 : 0x10000) | DlVector);
    apic_write(0x380, on ? 20000 : 0);
}

void dl_trap(DlTrap *t)
{
    BpCpu *me = (BpCpu *)((uint64_t)t & ~(uint64_t)(DlCpuBytes - 1));
    if (t->vector == DlVector) {
        /* No REP runs, and with the timer the guest has no breakpoint of its own: nothing but the
         * hypervisor sets RF (p. 713). */
        if (t->rflags & DlRf) fail(me, "RESUME FLAG SEEN", t, 0, 0);
        if (++me->ticks < BpTicks) apic_write(0x380, 20000);
        apic_write(0xb0, 0);
        return;
    }
    ++me->own;
    if (t->vector == 3 && phase->int3 && t->rip == site_of(phase) + 1) return;
    if (t->vector == 1) {
        const uint64_t dr6 = __readdr(6), cause = dr6 & 0xe00f; /* BT, BS, BD, B3-B0 (p. 857) */
        __writedr(6, IP_DR6_NONE); /* as a debugger does: the processor never clears it */
        for (unsigned n = 0; n < 4; ++n)
            if (cause == UINT64_C(1) << n && t->rip == me->dr[n] && (me->dr7 >> 2 * n & 1) && !(t->rflags & DlRf)) {
                t->rflags |= DlRf; /* the instruction runs now (p. 713) */
                return;
            }
        fail(me, "BREAKPOINT TRAP", t, dr6, me->dr7);
    }
    fail(me, "BREAKPOINT TRAP", t, 0, 0);
}

/** Everything the guest has written reads back as that, and DR6 names no cause. */
static void check_registers(const BpCpu *me)
{
    const uint64_t dr[4] = {__readdr(0), __readdr(1), __readdr(2), __readdr(3)}, dr6 = __readdr(6), dr7 = __readdr(7);
    for (unsigned n = 0; n < 4; ++n) if (dr[n] != me->dr[n]) fail(me, "DEBUG REGISTER SEEN", 0, n, dr[n]);
    if (dr6 & 0xe00f) fail(me, "DEBUG REGISTER SEEN", 0, 6, dr6);
    if (dr7 != me->dr7) fail(me, "DEBUG REGISTER SEEN", 0, 7, dr7);
}
/** @param own bit n: enable DRn, by Ln for an instruction (pp. 859-861). */
static void own_registers(BpCpu *me, const BpPhase *p, unsigned own)
{
    me->dr7 = 0x400;
    for (unsigned n = 0; n < 4; ++n) {
        me->dr[n] = !n && p->same ? site_of(p) : program(p) + BpNop + n;
        me->dr7 |= (uint64_t)(own >> n & 1) << 2 * n;
    }
    __writedr(7, 0x400);
    __writedr(0, me->dr[0]); __writedr(1, me->dr[1]); __writedr(2, me->dr[2]); __writedr(3, me->dr[3]);
    __writedr(6, IP_DR6_NONE);
    __writedr(7, me->dr7);
}

static void run(BpCpu *me, const BpPhase *p)
{
    uint64_t frame[5];
    for (unsigned i = 0; i < IpDebugWords; ++i) me->words[i] = (uint64_t)me + i;
    for (unsigned round = 0; round < bp_rounds(p); ++round) {
        own_registers(me, p, round ? 0 : p->own);
        check_registers(me);
        me->left = BpPasses;
        if (p->timer) timer(1);
        dl_enter_frame(frame, &bp_flags[p->timer], p->user ? DlUser : DlKernel, program(p), (uint64_t)me->words);
        if (p->second) __writecr3(second);
        const uint64_t before = ask(IpAskExits);
        dl_go(&me->head, frame);
        if (!p->armed) { /* what a site intercepts must not exit without one */
            check_registers(me);
            __writemsr(0x1d9, __readmsr(0x1d9));
        }
        me->exits += ask(IpAskExits) - before - 1; /* the question is one */
        if (p->second) __writecr3(process);
        if (p->timer) timer(0);
        check_registers(me);
    }
    __writedr(7, 0x400);
}

void dl_main(DlHead *head)
{
    BpCpu *me = (BpCpu *)head;
    sg_load(head->gdtr, head->idtr, IpSelTss);
    head->here = 1;
    for (;;) {
        while (!me->go) _mm_pause();
        run(me, phase);
        me->go = 0;
    }
}

/* ---- on processor 0 ---- */
static void order(IpOrderCall *call, IpOrderKind kind, unsigned site, unsigned cpl, unsigned index, uint64_t rdx, uint64_t r8)
{
    char why[17];
    const IpOrderResult got = ip_order_send(&client, call, kind, site, cpl, index, rdx, r8);
    if (got == IpOrderDone) return;
    if (got != IpOrderRefused) stop("BREAKPOINT REJECTED");
    ip_order_text(call, why);
    stop(why);
}

static int others_run(void)
{
    for (uint32_t i = 1; i < cpus; ++i) if (cpu_of(i)->go) return 1;
    return 0;
}
/** Run a phase on every processor. With `int3` this one comes last: until then it arms and disarms
 * a site that nobody reaches, and each of these orders takes the others out of the guest.
 * @param begin of the phase, whose repeats share one bound. */
static void run_all(const BpPhase *p, uint64_t begin)
{
    IpOrderCall call;
    for (uint32_t i = 1; i < cpus; ++i) cpu_of(i)->go = 1;
    if (!p->int3) run(cpu_of(0), p);
    while (others_run()) {
        if (p->int3) {
            order(&call, IpOrderArm, 0, 0, 0, dl_block(base, 0) + BpSpare, process);
            order(&call, IpOrderDisarm, (unsigned)call.rdx, 0, 0, 0, 0);
        }
        wait_us(50);
        if (ask(IpAskClock) - begin > ms(60000)) stop("BREAKPOINT STUCK");
    }
    if (p->int3) run(cpu_of(0), p);
}

/** The fewest kicks that one of the others has met in the program of INT3. */
static uint64_t fewest_kicks(void)
{
    uint64_t fewest = ~UINT64_C(0);
    for (uint32_t i = 1; i < cpus; ++i) {
        const uint64_t kicks = bp_kicks(cpu_of(i)->passes, cpu_of(i)->exits);
        if (kicks < fewest) fewest = kicks;
    }
    return fewest;
}

/** The kicks of all processors between a hit and its instruction, since the site was armed. */
static uint64_t kicks_at(unsigned site)
{
    IpOrderCall call;
    uint64_t all = 0;
    for (uint32_t i = 0; i < cpus; ++i) {
        order(&call, IpOrderWaits, site, 0, i, 0, 0);
        all += call.r9;
    }
    return all;
}

/** Take the records of a phase and compare each with what the program had at the site.
 * @return how many. */
static uint64_t take_records(const BpPhase *p, unsigned site, uint64_t id)
{
    union { IpDebugRecord record; uint64_t word[IpRecordWords + 2]; } r;
    IpOrderCall call;
    for (uint64_t n = 0;; ++n) {
        order(&call, IpOrderTake, 0, 0, 0, 0, 0);
        if (!call.rdx) { lost = call.r8; return n; }
        for (unsigned i = 0; i < IpRecordWords; i += 3) {
            order(&call, IpOrderWords, 0, 0, i, 0, 0);
            r.word[i] = call.rdx; r.word[i + 1] = call.r8; r.word[i + 2] = call.r9;
        }
        const IpDebugRecord *got = &r.record;
        const uint64_t block = got->reg[3], number = (block - dl_block(base, 1)) / DlCpuBytes; /* RBX */
        int same = number < cpus && block == (uint64_t)cpu_of((uint32_t)number) && got->reg[4] == block + offsetof(BpCpu, words);
        same &= got->rip == site_of(p) && got->cr3 == process && got->cpl == p->cpl && got->cpu < cpus;
        same &= got->site == site && (uint64_t)got->id == id && got->words == IpDebugWords;
        same &= (got->state & IpDebugWhole) && !(got->state & IpDebugGuestFirst) == !p->same;
        same &= !(got->rflags & DlIf) == !p->timer;
        for (unsigned i = 0; i < IpDebugWords; ++i) same &= got->stack[i] == block + i;
        if (!same) {
            field("IP:BREAKPOINT:RECORD:RIP=", got->rip); field(":RBX=", block); field(":RSP=", got->reg[4]);
            field(":CR3=", got->cr3); field(":RFLAGS=", got->rflags); field(":STATE=", (uint32_t)got->state);
            field(":CPL=", got->cpl); field(":WORDS=", got->words); field(":STACK=", got->stack[0]); ip_say("\r\n");
            stop("BREAKPOINT RECORD");
        }
    }
}

/** @return the exits of all processors while the program ran. */
static uint64_t run_phase(const IpFixtureSmp *with, const BpPhase *p, void (*send)(uint32_t id, uint32_t low))
{
    BpSeen all = {0};
    uint64_t exits = 0, ticks = 0, records = 0, id = 0, kicked = 0;
    const uint64_t before = lost;
    unsigned site = 0, repeats = 0;
    IpOrderCall call;
    phase = p;
    if (p->armed) {
        order(&call, IpOrderArm, 0, p->cpl, 0, site_of(p), process);
        site = (unsigned)call.rdx;
        id = call.r8;
    }
    if (p->restart) dl_start(with, send, "BREAKPOINT NOT STARTED");
    for (uint32_t i = 0; i < cpus; ++i) {
        BpCpu *c = cpu_of(i);
        c->passes = c->own = c->ticks = c->exits = 0;
    }
    const uint64_t begin = ask(IpAskClock);
    do {
        run_all(p, begin);
        if (p->armed) kicked = kicks_at(site);
    } while (++repeats < BpRepeats && !bp_kicked(p, cpus, fewest_kicks(), kicked));
    if (p->armed) {
        order(&call, IpOrderSite, site, 0, 0, 0, 0);
        if (call.rdx != IpDebugUp) stop(ip_debug_down_name((IpDebugDown)call.rdx));
        if (call.r9 != cpus) stop("BREAKPOINT NOT HELD");
        records = take_records(p, site, id);
    }
    /* The hypervisor's numbers of the processors are not the fixture's, but each has to have the
     * same counts. */
    for (uint32_t i = 0; i < cpus; ++i) {
        const BpCpu *c = cpu_of(i);
        BpSeen one = {.passes = c->passes, .own = c->own};
        if (p->armed) {
            order(&call, IpOrderCount, site, 0, i, 0, 0);
            one.hits = call.rdx; one.interrupted = call.r8; one.foreign = call.r9;
            order(&call, IpOrderWaits, site, 0, i, 0, 0);
            one.waits = call.rdx;
            if (call.r8) fail(c, "BREAKPOINT WAITS", 0, call.rdx, call.r8);
        }
        const char *why = bp_verdict(p, repeats, &one);
        if (why) fail(c, why, 0, one.hits, one.interrupted);
        all.passes += one.passes; all.hits += one.hits; all.interrupted += one.interrupted;
        all.foreign += one.foreign; all.own += one.own; all.waits += one.waits;
        exits += c->exits;
        ticks += c->ticks;
    }
    ip_say("IP:BREAKPOINT:"); ip_say(p->name);
    field(":PASSES=", all.passes); field(":HITS=", all.hits); field(":INTERRUPTED=", all.interrupted);
    field(":FOREIGN=", all.foreign); field(":WAITS=", all.waits); field(":OWN=", all.own); field(":TICKS=", ticks);
    field(":RECORDS=", records); field(":LOST=", lost - before); field(":EXITS=", exits); field(":KICKED=", kicked);
    ip_say("\r\n");
    if (records + lost - before != all.hits) stop("BREAKPOINT RECORDS");
    if (p->timer && !all.interrupted) stop("BREAKPOINT NOT INTERRUPTED");
    if (!bp_kicked(p, cpus, fewest_kicks(), kicked)) stop("BREAKPOINT NOT KICKED");
    if (p->armed) order(&call, IpOrderDisarm, site, 0, 0, 0, 0);
    return exits;
}

void ip_fixture_breakpoint(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint8_t gdtr[16], idtr[16];
    IpOrderCall call;
    uint64_t first = 0, last = 0;
    base = with->memory;
    cpus = with->cpus;
    if (dl_block(base, cpus + 1) > with->memory + with->memory_bytes) stop("BREAKPOINT MEMORY");
    uint8_t *code = (uint8_t *)dl_block(base, 0);
    __stosq((unsigned long long *)code, 0, DlCpuBytes / 8);
    bp_program(code, offsetof(BpCpu, passes), offsetof(BpCpu, left), 0);
    bp_program(code + BpProgramAt, offsetof(BpCpu, passes), offsetof(BpCpu, left), 1);
    dl_prepare(&cpu_of(0)->head, 0);
    dl_user_pages((uint64_t)code, (uint64_t)(cpus + 1) * DlCpuBytes);
    process = __readcr3();
    second = (uint64_t)code + 0x1000;
    __movsq((unsigned long long *)second, (const unsigned long long *)(process & IP_CR3_BASE), 512);
    dl_start(with, send, "BREAKPOINT NOT STARTED");
    _sgdt(gdtr);
    __sidt(idtr);
    sg_load(cpu_of(0)->head.gdtr, cpu_of(0)->head.idtr, IpSelTss);
    if (ip_order_open(&client, &call) != IpOrderDone) stop("BREAKPOINT REJECTED");
    order(&call, IpOrderAsk, 0, 0, 0, 0, 0);
    if (call.rdx != process || call.r8 != cpus) stop("BREAKPOINT PROCESS");
    for (unsigned i = 0; i < BpPhases; ++i) {
        last = run_phase(with, &bp_phase[i], send);
        if (!i) first = last;
    }
    if (last > first) stop("BREAKPOINT EXITS");
    if (ip_order_close(&client, &call) != IpOrderDone) stop("BREAKPOINT REJECTED");
    sg_load(gdtr, idtr, 0);
}
