/** @file The guest of ip_fixture_trap.h: pages full of hidden breakpoints in a watched process on every processor,
 * beneath the in-place hypervisor only.
 *
 * Processor 0 gives the orders, compares the hypervisor's counts with those of the programs, and prints; another
 * one prints only when it fails. Page numbers are those of ip_fixture_trap.h. */
#ifndef HV_NPT_HOST_TYPES /* its host test has no EDK II */
#include <Uefi.h>
#endif
#include "hv_config.h"
#include "ip_fixture_blocks.h"
#include "ip_fixture_trap.h"
#include "ip_track.h"
#include "ip_view.h" /* IpViewSeen */

/** One processor, at the start of its block. */
typedef struct {
    DlHead head;
    uint64_t stack[8];                 /**< of the programs: PtCall calls */
    volatile uint64_t passes[PtEach];  /**< PtPlaces */
    volatile uint64_t left, hole;
    volatile uint64_t next;            /**< the frame that pt_fault() puts behind PtOlder, or 0 */
    volatile uint64_t own, ticks;      /**< its #DB, its timer interrupts */
    uint64_t exits, changes;           /**< of its last part: all, and those that the watch makes */
    volatile uint32_t again;           /**< the timer goes on */
    volatile uint32_t go;              /**< PtGo; 0 again when it is done */
} PtCpu;
_Static_assert(sizeof(PtCpu) <= DlIdtAt, "the IDT has a page of its own");
_Static_assert(offsetof(PtCpu, head) == 0, "ip_fixture_delivery.asm finds the head at the start of the block");
_Static_assert(PtOlders + 2 <= SgRegions, "each try has a region of its own behind the one of PtFrames");

/** The stack of pt_gate, from the error code up. */
typedef struct { uint64_t error, rip, cs, rflags, rsp, ss; } PtFault;
extern void pt_gate(void); /* ip_fixture_trap.asm */
void pt_fault(PtFault *f);

static const PtPlaces places = {offsetof(PtCpu, passes), offsetof(PtCpu, left), offsetof(PtCpu, hole)};
static const DlKind pt_flags[2] = {{.flags = 0}, {.flags = DlIf}};
static uint64_t base, region, own; /* the blocks; the region of PtFrames; the fixture's top table */
static uint32_t cpus;
static uint64_t number[PtSites];   /* of each site, by pt_site(); 0: it is not armed */
static const char *part;

static PtCpu *cpu_of(uint32_t index) { return (PtCpu *)dl_block(base, index + 1); }
static uint64_t page_at(unsigned page) { return region + 0x1000 * (uint64_t)page; }
static uint64_t top_of(unsigned process) { return page_at(PtTables * process); }
/** The entry of the page table of a process, by the place of the page in it. */
static volatile uint64_t *entry_of(unsigned process, unsigned place)
{
    return (volatile uint64_t *)page_at(PtTables * process + 3) + place;
}

/** The first processor to fail stops the machine; its line does not mix with that of another.
 * @param s what was counted at a site, or NULL. */
__declspec(noreturn) static void fail(uint32_t cpu, const char *name, const PtSeen *s, uint64_t a, uint64_t b)
{
    static volatile long failed;
    if (_InterlockedExchange(&failed, 1)) for (;;) { _disable(); __halt(); }
    ip_say("IP:TRAP:FAIL:PART="); ip_say(part); field(":CPU=", cpu); field(":A=", a); field(":B=", b);
    if (s) {
        field(":PASSES=", s->passes); field(":HITS=", s->hits); field(":INTERRUPTED=", s->interrupted);
        field(":VISITS=", s->visits); field(":RESUMED=", s->resumed); field(":SILENT=", s->silent); field(":WAITS=", s->waits);
    }
    ip_say("\r\n");
    stop(name);
}

/* ---- on each processor ---- */
void dl_trap(DlTrap *t)
{
    PtCpu *me = (PtCpu *)((uint64_t)t & ~(uint64_t)(DlCpuBytes - 1));
    if (t->vector == DlVector) {
        if (++me->ticks < PtTicks && me->again) apic_write(0x380, PtCount * (uint32_t)(1 + me->ticks));
        apic_write(0xb0, 0);
        return;
    }
    const uint64_t dr6 = __readdr(6);
    __writedr(6, IP_DR6_NONE); /* as a debugger does: the processor never clears it */
    if (t->vector != 1 || (dr6 & 0xe00f) != 1 || t->rip != pt_linear(PtLoop) || (t->rflags & DlRf))
        fail(me->head.index, "TRAP VECTOR", 0, t->vector, t->rip);
    ++me->own;
    t->rflags |= DlRf; /* the instruction runs now (p. 713) */
}
/** A write from CPL 3 to the hole of this processor, which is there from now on. In OLDER the page of the program gets
 * another frame too. There is no INVLPG for it: whether the processor goes on in the old one is what the part asks. */
void pt_fault(PtFault *f)
{
    PtCpu *me = (PtCpu *)((uint64_t)f & ~(uint64_t)(DlCpuBytes - 1));
    const uint32_t index = me->head.index;
    if ((f->error & 7) != 6 || __readcr2() != pt_hole(index)) fail(index, "TRAP VECTOR", 0, 14, f->rip);
    *entry_of(PtWatched, PtHoleAt + index) = page_at(PtHoles + index) | 7;
    if (me->next) *entry_of(PtWatched, pt_place(PtOlder)) = me->next | 7;
}

/** Run a page of a process at CPL 3 until `left` is used up. Each CR3 here empties the TLB of these pages, as no
 * entry for them is global (pp. 620, 622): all are made with bits 11:0 = 7. */
static void enter(PtCpu *me, unsigned process, unsigned page, uint64_t left)
{
    uint64_t frame[5];
    me->left = left;
    dl_enter_frame(frame, &pt_flags[me->again], DlUser, pt_linear(page), (uint64_t)(me->stack + 8));
    __writecr3(top_of(process));
    dl_go(&me->head, frame);
    __writecr3(own);
}
/** enter() in the watched process, with the timer of the processor (pp. 1130-1132). */
static void timer(PtCpu *me, unsigned page, uint64_t left)
{
    me->again = 1;
    apic_write(0xf0, 0x100 | SgSpurious);
    apic_write(0x3e0, 0xb);
    apic_write(0x320, DlVector);
    apic_write(0x380, PtCount);
    enter(me, PtWatched, page, left);
    apic_write(0x320, 0x10000 | DlVector);
    /* One may have come behind the program: let it in, in the process that has no site. */
    me->ticks = PtTicks;
    enter(me, PtUnwatched, PtLoop, 1);
    --me->passes[PtLoop];
    me->again = 0;
}
/** The first pass changes nothing: it lets every page run once, as a first run is an exit that empties the TLB. */
static void older(PtCpu *me)
{
    const uint64_t frame = page_at(pt_frame(PtWatched, PtOlder));
    me->hole = pt_hole(0);
    for (uint32_t n = 0; n <= PtOlders; ++n) {
        *entry_of(PtWatched, PtHoleAt) = 0;
        *entry_of(PtWatched, pt_place(PtOlder)) = frame | 7;
        me->next = n ? sg_region_at(base, cpus, n + 1) : frame;
        enter(me, PtWatched, PtOlder, 1);
    }
    me->next = 0;
}
/** SYSCALL and SYSRET with EFER.SCE (p. 519). STAR has the selectors: SYSRET makes CS its bits 63:48 + 16 and SS + 8
 * (p. 639), which are those of dl_enter_frame(). SFMASK clears IF (p. 640): the entry has no stack.
 * SYSCALL makes SS bits 47:32 + 8, and that is the TSS in this GDT. The manual asks for a descriptor that matches the
 * values SYSCALL forces (24594 Rev. 3.39, physical pp. 1813-1814). SYSCALL does not read it, but an IRET back to the
 * entry would (physical p. 1732). None comes: IF is 0, and an NMI, which IF does not hold back (p. 708), ends in
 * FIXTURE TRAP. */
static void syscalls(PtCpu *me)
{
    static const uint32_t msr[] = {0xc0000080u, 0xc0000081u, 0xc0000082u, 0xc0000084u};
    uint64_t was[4];
    for (unsigned i = 0; i < 4; ++i) was[i] = __readmsr(msr[i]);
    __writemsr(msr[0], was[0] | 1);
    __writemsr(msr[1], (uint64_t)(DlSelData - 8) << 48 | (uint64_t)IpSelCode << 32);
    __writemsr(msr[2], pt_linear(PtKernel));
    __writemsr(msr[3], DlIf);
    enter(me, PtWatched, PtUser, PtSyscalls);
    for (unsigned i = 4; i--;) __writemsr(msr[i], was[i]);
}
static void step(PtCpu *me, PtGo what)
{
    const uint32_t index = me->head.index;
    const unsigned first = index % PtRing;
    switch (what) {
    case PtGoRing: enter(me, PtWatched, first, PtRing * PtRounds); break;
    case PtGoLoop: enter(me, PtWatched, PtLoop, PtLoops); break;
    case PtGoCall: enter(me, PtWatched, PtCall, PtCalls); break;
    case PtGoEdge: enter(me, PtWatched, PtEdge, PtEdges); break;
    case PtGoTimer: timer(me, first, PtRing * PtRounds); break;
    case PtGoBetween: timer(me, PtLoop, PtLoops); break;
    case PtGoOther: enter(me, PtUnwatched, first, PtRing * PtRounds); break;
    case PtGoFault:
        me->hole = pt_hole(index);
        for (unsigned n = 0; n < PtFaults; ++n) {
            *entry_of(PtWatched, PtHoleAt + index) = 0;
            enter(me, PtWatched, PtFaulty, 1);
        }
        break;
    case PtGoOrder:
        __writedr(0, pt_linear(PtLoop));
        __writedr(6, IP_DR6_NONE);
        __writedr(7, 0x401); /* L0, for an instruction (pp. 859-861) */
        for (unsigned n = 0; n < PtOrders; ++n) enter(me, PtWatched, PtLoop, 1);
        __writedr(7, 0x400);
        break;
    case PtGoOlder: if (!index) older(me); break;
    case PtGoSyscall: syscalls(me); break;
    case PtGoTurn: enter(me, PtWatched, PtCall, PtTurn); break;
    }
}
static uint64_t changes(void)
{
    return ip_call(IpCallSeen, offsetof(IpViewSeen, in) / 8, 0, 0, 0) + ip_call(IpCallSeen, offsetof(IpViewSeen, out) / 8, 0, 0, 0);
}
static void run(PtCpu *me, PtGo what)
{
    const uint64_t begin = changes(), before = ask(IpAskExits);
    step(me, what);
    me->exits = ask(IpAskExits) - before - 1; /* the question is one */
    me->changes = changes() - begin;
}
/** The tables of this processor, with the gate of the page fault, on the stack that no other gate uses meanwhile. */
static void load(DlHead *head)
{
    ip_idt_gate((uint64_t *)((uint64_t)head + DlIdtAt), 14, (uint64_t)pt_gate, IpSelCode, 2);
    sg_load(head->gdtr, head->idtr, IpSelTss);
}
void dl_main(DlHead *head)
{
    PtCpu *me = (PtCpu *)head;
    load(head);
    head->here = 1;
    for (;;) {
        while (!me->go) _mm_pause();
        run(me, (PtGo)me->go);
        me->go = 0;
    }
}

/* ---- on processor 0 ---- */
static void anew_all(void)
{
    for (uint32_t i = 0; i < cpus; ++i) {
        PtCpu *c = cpu_of(i);
        for (unsigned p = 0; p < PtEach; ++p) c->passes[p] = 0;
        c->own = c->ticks = 0;
    }
}
static void wait_for(uint32_t i)
{
    for (const uint64_t begin = ask(IpAskClock); cpu_of(i)->go; wait_us(50))
        if (ask(IpAskClock) - begin > ms(60000)) fail(i, "TRAP STUCK", 0, cpu_of(i)->go, 0);
}
/** Nobody has a trap for `units` of the clock. */
static void rest(uint64_t units)
{
    for (const uint64_t begin = ask(IpAskClock); ask(IpAskClock) - begin < units;) _mm_pause();
}
static void all(PtGo what)
{
    const uint64_t begin = ask(IpAskClock);
    anew_all();
    for (uint32_t i = 1; i < cpus; ++i) cpu_of(i)->go = (uint32_t)what;
    run(cpu_of(0), what);
    for (uint32_t i = 1; i < cpus; ++i) wait_for(i);
    rest(ask(IpAskClock) - begin);
}
/** The n-th turn: one processor runs CALL, and the others wait. */
static void turn(uint64_t n)
{
    const uint32_t i = (uint32_t)(n % cpus);
    if (!i) { run(cpu_of(0), PtGoTurn); return; }
    cpu_of(i)->go = PtGoTurn;
    wait_for(i);
}
static uint64_t passes_of(unsigned page)
{
    uint64_t sum = 0;
    for (uint32_t i = 0; i < cpus; ++i) sum += cpu_of(i)->passes[page];
    return sum;
}

#define TOLD(n, field) ip_call(IpCallTrapTold, number[n] - IpTrapFirst, offsetof(IpTrapTold, field) / 8, 0, 0)
/** What the hypervisor has counted at each site so far. */
static void take(PtSeen *to)
{
    for (unsigned n = 0; n < PtSites; ++n) {
        if (!number[n]) continue;
        if (TOLD(n, number) != number[n] || TOLD(n, hot)) fail(0, "TRAP TOLD", 0, n, TOLD(n, hot));
        to[n].hits = TOLD(n, hits); to[n].interrupted = TOLD(n, interrupted); to[n].waits = TOLD(n, waits);
        to[n].visits = TOLD(n, visits); to[n].resumed = TOLD(n, resumed); to[n].silent = TOLD(n, silent);
    }
}
/** Arm the sites of these pages. Each may make one record, so the ring has room for all. */
static void arm(unsigned from, unsigned to)
{
    for (unsigned n = 0; n < PtSites; ++n) {
        const PtSite s = pt_site(n);
        if (s.page >= from && s.page < to)
            number[n] = ip_call(IpCallTrap, IpTrapArm, pt_linear(s.page) + s.at, (s.page == PtKernel ? 0 : 3) | 1 << 8, 0);
    }
}
static void disarm(unsigned page)
{
    for (unsigned n = 0; n < PtSites; ++n) {
        if (pt_site(n).page != page) continue;
        ip_call(IpCallTrap, IpTrapDisarm, number[n], 0, 0);
        number[n] = 0;
    }
}
static void check(const char *name, PtGo go)
{
    static PtSeen before[PtSites], after[PtSites];
    uint64_t passes = 0, hits = 0, interrupted = 0, visits = 0, resumed = 0, waits = 0, silent = 0, exits = 0, breaks = 0;
    unsigned last = PtEach;
    int first = 0;
    part = name;
    take(before);
    all(go);
    take(after);
    for (uint32_t i = 0; i < cpus; ++i) {
        exits += cpu_of(i)->exits;
        breaks += cpu_of(i)->own;
    }
    for (unsigned p = 0; p < PtEach; ++p) {
        const uint64_t ran = passes_of(p);
        if (ran != pt_want(go, p, cpus).passes) fail(0, "TRAP PASSES", 0, p, ran);
        passes += ran;
    }
    for (unsigned n = 0; n < PtSites; ++n) {
        if (!number[n]) continue;
        const unsigned page = pt_site(n).page;
        const PtWant want = pt_want(go, page, cpus);
        PtSeen s;
        s.passes = passes_of(page);
        s.hits = after[n].hits - before[n].hits;
        s.interrupted = after[n].interrupted - before[n].interrupted;
        s.waits = after[n].waits - before[n].waits;
        s.visits = after[n].visits - before[n].visits;
        s.resumed = after[n].resumed - before[n].resumed;
        s.silent = after[n].silent - before[n].silent;
        const char *why = go == PtGoOrder && page == PtLoop ? pt_order(want.passes, breaks, &s, &first) : pt_verdict(&want, &s);
        if (why) fail(0, why, &s, page, pt_site(n).at);
        hits += s.hits;
        interrupted += s.interrupted;
        waits += s.waits;
        silent += s.silent;
        if (page == last) continue; /* the visits are those of the page */
        last = page;
        visits += s.visits;
        resumed += s.resumed;
    }
    ip_say("IP:TRAP:"); ip_say(name); field(":PASSES=", passes); field(":HITS=", hits); field(":INTERRUPTED=", interrupted);
    field(":VISITS=", visits); field(":RESUMED=", resumed); field(":SILENT=", silent); field(":WAITS=", waits);
    field(":EXITS=", exits);
    if (go == PtGoOrder) field(":FIRST=", (uint64_t)first);
    if (go == PtGoOlder) field(":MET=", visits - passes);
    ip_say("\r\n");
}
static void turns_line(uint64_t hits, uint64_t turns, uint64_t time)
{
    ip_say("IP:TRAP:"); ip_say(part); field(":PASSES=", passes_of(PtCall)); field(":HITS=", hits); field(":TURNS=", turns);
    field(":TIME=", time); ip_say("\r\n");
}
/** HOT and COOL begin with a window of their own.
 * @return the site of PtCall. */
static unsigned begin_turns(const char *name)
{
    unsigned n = 0;
    while (pt_site(n).page != PtCall) ++n;
    part = name;
    rest(ms(1000 * IpTrapWindow));
    anew_all();
    return n;
}
static void check_hot(void)
{
    const unsigned n = begin_turns("HOT");
    uint64_t turns = 0, time = 0;
    const uint64_t before = TOLD(n, hits), begin = ask(IpAskClock);
    while (!TOLD(n, hot)) {
        if (time > ms(PtHotMs)) fail(0, "TRAP NOT PAUSED", 0, TOLD(n, hits) - before, turns);
        turn(turns++);
        time = ask(IpAskClock) - begin;
    }
    if (TOLD(n, number) != number[n]) fail(0, "TRAP TOLD", 0, n, turns); /* the tracking has ended: all answers are ones */
    const uint64_t hits = TOLD(n, hits) - before;
    const char *why = pt_hot(passes_of(PtCall), hits, turns);
    if (why) fail(0, why, 0, hits, passes_of(PtCall));
    turns_line(hits, turns, time);
    turn(turns); /* paused, and it runs */
    if (TOLD(n, hits) != before + hits || !TOLD(n, hot)) fail(0, "TRAP TOLD", 0, TOLD(n, hits), before + hits);
    ip_call(IpCallTrap, IpTrapAgain, number[n], 0, 0);
    turn(turns);
    if (TOLD(n, hits) != before + hits + PtTurn || TOLD(n, hot)) fail(0, "TRAP MISSED", 0, TOLD(n, hits), before + hits + PtTurn);
    if (passes_of(PtCall) != (turns + 2) * PtTurn) fail(0, "TRAP PASSES", 0, passes_of(PtCall), turns);
}
static void check_cool(void)
{
    const unsigned n = begin_turns("COOL");
    uint64_t turns = 0, time = 0;
    const uint64_t before = TOLD(n, hits), begin = ask(IpAskClock);
    while (time < ms(PtCoolMs)) {
        const uint64_t from = ask(IpAskClock);
        turn(turns++);
        rest((ask(IpAskClock) - from) * 3 / 4);
        time = ask(IpAskClock) - begin;
        if (TOLD(n, number) != number[n]) fail(0, "TRAP TOLD", 0, n, turns); /* as in HOT */
        if (TOLD(n, hot)) fail(0, "TRAP PAUSED", 0, TOLD(n, hits) - before, turns);
    }
    const uint64_t hits = TOLD(n, hits) - before;
    if (passes_of(PtCall) != turns * PtTurn) fail(0, "TRAP PASSES", 0, passes_of(PtCall), turns);
    if (hits != passes_of(PtCall)) fail(0, hits < passes_of(PtCall) ? "TRAP MISSED" : "TRAP TWICE", 0, hits, passes_of(PtCall));
    turns_line(hits, turns, time);
}
/** The tracking ends while the sites are armed: none is left, and the ring costs what the watch costs. */
static void check_end(void)
{
    uint64_t exits = 0;
    part = "END";
    ip_call(IpCallTrack, 0, 0, 0, 0);
    if (ip_call(IpCallTrapTold, 0, 0, 0, 0) != ~UINT64_C(0)) fail(0, "TRAP TOLD", 0, 0, 0);
    all(PtGoRing);
    for (uint32_t i = 0; i < cpus; ++i) {
        const PtCpu *c = cpu_of(i);
        if (c->exits != c->changes) fail(i, "TRAP VISITS", 0, c->exits, c->changes);
        exits += c->exits;
    }
    for (unsigned p = 0; p < PtRing; ++p)
        if (passes_of(p) != (uint64_t)cpus * PtRounds) fail(0, "TRAP PASSES", 0, p, passes_of(p));
    field("IP:TRAP:END:EXITS=", exits); ip_say("\r\n");
}

void ip_fixture_trap(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint8_t gdtr[16], idtr[16];
    base = with->memory;
    cpus = with->cpus;
    part = "START";
    region = sg_region_at(base, cpus, 1); /* region 0 may begin inside the last block */
    if (!pt_fits(cpus) || dl_block(base, cpus + 1) > region || sg_region_at(base, cpus, PtOlders + 2) > base + with->memory_bytes)
        stop("TRAP MEMORY");
    dl_prepare(&cpu_of(0)->head, 0);
    dl_user_pages(dl_block(base, 0), (uint64_t)(cpus + 1) * DlCpuBytes);
    own = __readcr3() & IP_CR3_BASE;
    __stosq((unsigned long long *)region, 0, PtRegion * 0x1000 / 8);
    for (unsigned process = 0; process < PtProcesses; ++process) {
        pt_tables((uint64_t *)region, region, (const uint64_t *)own, process);
        for (unsigned p = 0; p < PtEach; ++p) pt_program((uint8_t *)page_at(pt_frame(process, p)), p, &places);
    }
    pt_program((uint8_t *)page_at(PtMoved), 0, &places);
    for (uint32_t n = 0; n < PtOlders; ++n) pt_program((uint8_t *)sg_region_at(base, cpus, n + 2), PtOlder, &places);
    dl_start(with, send, "TRAP NOT STARTED");
    _sgdt(gdtr);
    __sidt(idtr);
    load(&cpu_of(0)->head);

    ip_call(IpCallWatch, top_of(PtWatched), 0, 0, 0);
    ip_call(IpCallTrack, IpTrackKeepFirst, 0, 0, 0);
    arm(0, PtRing / 2);
    check("HALF", PtGoRing);
    arm(PtRing / 2, PtTraps);
    check("RING", PtGoRing);
    check("LOOP", PtGoLoop);
    check("CALL", PtGoCall);
    check("EDGE", PtGoEdge);
    check("TIMER", PtGoTimer);
    check("BETWEEN", PtGoBetween);
    *entry_of(PtWatched, pt_place(0)) = page_at(PtMoved) | 7; /* no processor is in this process */
    check("MOVED", PtGoRing);
    if (TOLD(0, frame) != page_at(PtMoved)) fail(0, "TRAP TOLD", 0, TOLD(0, frame), page_at(PtMoved));
    *entry_of(PtWatched, pt_place(0)) = page_at(pt_frame(PtWatched, 0)) | 7;
    check("BACK", PtGoRing);
    if (TOLD(0, frame) != page_at(pt_frame(PtWatched, 0))) fail(0, "TRAP TOLD", 0, TOLD(0, frame), page_at(pt_frame(PtWatched, 0)));
    check("OTHER", PtGoOther);
    disarm(1);
    check("LESS", PtGoRing);
    check("FAULT", PtGoFault);
    disarm(PtLoop);
    arm(PtLoop, PtLoop + 1); /* it has its record again, whether it hits or not */
    check("ORDER", PtGoOrder);
    for (unsigned n = 0; n < PtSites; ++n)
        if (pt_site(n).page == PtLoop && TOLD(n, made) != 1) fail(0, "TRAP TOLD", 0, n, TOLD(n, made));
    arm(PtOlderEnd, PtOlderEnd + 1); /* in the place that page 1 has left */
    check("OLDER", PtGoOlder);
    disarm(PtOlderEnd);
    arm(PtKernel, PtKernel + 1);
    check("SYSCALL", PtGoSyscall);
    check_hot();
    check_cool();
    check_end();
    ip_call(IpCallWatch, 0, 0, 0, 0);
    sg_load(gdtr, idtr, 0);
}
