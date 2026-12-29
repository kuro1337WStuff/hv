/** @file The guest of ip_fixture_call.h: programs in a watched process that call into libraries, on every processor,
 * beneath the in-place hypervisor only.
 *
 * Processor 0 gives the orders, compares the hypervisor's counts with those of the programs, and prints; another
 * one prints only when it fails. Page numbers are those of ip_fixture_call.h. */
#ifndef HV_NPT_HOST_TYPES /* its host test has no EDK II */
#include <Uefi.h>
#endif
#include "hv_config.h"
#include "ip_fixture_blocks.h"
#include "ip_fixture_call.h"
#include "ip_track.h"

/** One processor, at the start of its block. */
typedef struct {
    DlHead head;
    uint64_t stack[8];                /**< of the programs. None needs more than three */
    volatile uint64_t passes[CfEach]; /**< CfPlaces */
    volatile uint64_t left, word, home, away;
    uint64_t exits;                   /**< of its last part */
    uint32_t many;                    /**< calls that it makes in CfGoMany */
    volatile uint32_t go;             /**< CfGo; 0 again when it is done */
} CfCpu;
_Static_assert(sizeof(CfCpu) <= DlIdtAt, "the IDT has a page of its own");
_Static_assert(offsetof(CfCpu, head) == 0, "ip_fixture_delivery.asm finds the head at the start of the block");
_Static_assert(CfRegion * 0x1000 <= SgRegionBytes, "both processes lie in one region");

static const CfPlaces places = {offsetof(CfCpu, passes), offsetof(CfCpu, left), offsetof(CfCpu, word), offsetof(CfCpu, home),
                                offsetof(CfCpu, away)};
static const DlKind quiet = {.flags = 0}; /* no interrupt */
static uint64_t base, region, own; /* the blocks; the tables and pages of both processes; the fixture's top table */
static uint32_t cpus;
static const char *part;

#define SEEN(field) ip_call(IpCallCallsSeen, offsetof(IpCallsSeen, field) / 8, 0, 0, 0)
#define PLACE(which, field) ip_call(IpCallCallsPlace, which, 1 + offsetof(IpCallPlace, field) / 8, 0, 0)
#define COST(which) ip_call(IpCallCallsCost, which, 0, 0, 0)
#define JUDGED(field) COST(IpTrapCostSeen + offsetof(IpTrapSeen, field) / 8)

static CfCpu *cpu_of(uint32_t index) { return (CfCpu *)dl_block(base, index + 1); }
static uint64_t page_at(unsigned page) { return region + 0x1000 * (uint64_t)page; }
static uint64_t top_of(unsigned process) { return page_at(CfTables * process); }

/** The first processor to fail stops the machine; its line does not mix with that of another.
 * @param s what was counted in the part, or NULL. */
__declspec(noreturn) static void fail(uint32_t cpu, const char *name, const CfSeen *s, uint64_t a, uint64_t b)
{
    static volatile long failed;
    if (_InterlockedExchange(&failed, 1)) for (;;) { _disable(); __halt(); }
    ip_say("IP:CALL:FAIL:PART="); ip_say(part); field(":CPU=", cpu); field(":A=", a); field(":B=", b);
    field(":OVER=", ip_call(IpCallTold, IpTrackTellNow, 2, 0, 0));
    if (s) {
        field(":PASSES=", s->passes); field(":CALLS=", s->calls); field(":RETURNS=", s->returns); field(":UNPLACED=", s->unplaced);
        field(":STRANGE=", s->strange);
        for (unsigned n = 0; n < CfWays; ++n) field(n ? "," : ":WAYS=", s->way[n]);
    }
    ip_say("\r\n");
    stop(name);
}

/* ---- on each processor ---- */
void dl_trap(DlTrap *t)
{
    const CfCpu *me = (const CfCpu *)((uint64_t)t & ~(uint64_t)(DlCpuBytes - 1));
    fail(me->head.index, "CALL VECTOR", 0, t->vector, t->rip);
}
/** Run a page of a process at CPL 3 until `left` is used up. Each CR3 here empties the TLB of these pages, as
 * cf_tables() makes none of them global (p. 622). */
static void enter(CfCpu *me, unsigned process, unsigned page, uint64_t left)
{
    uint64_t frame[5];
    me->left = left;
    me->home = top_of(process);
    me->away = top_of(process == CfWatched ? CfUnwatched : CfWatched);
    dl_enter_frame(frame, &quiet, DlUser, cf_linear(page), (uint64_t)(me->stack + 8));
    __writecr3(top_of(process));
    dl_go(&me->head, frame);
    __writecr3(own);
}
/** WAIT, with SYSCALL and SYSRET set up as in syscalls() of ip_fixture_trap.c, which says why these selectors do
 * (vol. 2 pp. 639-640; vol. 3 pp. 1814-1815, 1821-1823). CfKernel uses no stack, and no interrupt comes. */
static void waits(CfCpu *me)
{
    static const uint32_t msr[] = {0xc0000080u, 0xc0000081u, 0xc0000082u, 0xc0000084u};
    uint64_t was[4];
    for (unsigned i = 0; i < 4; ++i) was[i] = __readmsr(msr[i]);
    __writemsr(msr[0], was[0] | 1);
    __writemsr(msr[1], (uint64_t)(DlSelData - 8) << 48 | (uint64_t)IpSelCode << 32);
    __writemsr(msr[2], cf_linear(CfKernel));
    __writemsr(msr[3], DlIf);
    enter(me, CfWatched, CfWaits, CfRounds);
    for (unsigned i = 4; i--;) __writemsr(msr[i], was[i]);
}
static void step(CfCpu *me, CfGo what)
{
    switch (what) {
    case CfGoMain: enter(me, CfWatched, CfMain, CfRounds); break;
    case CfGoBack: enter(me, CfWatched, CfBack, CfRounds); break;
    case CfGoJump: enter(me, CfWatched, CfJump, CfRounds); break;
    case CfGoWait: waits(me); break;
    case CfGoLate: enter(me, CfWatched, CfCallsLate, CfRounds); break;
    case CfGoOther: enter(me, CfUnwatched, CfMain, CfRounds); break;
    case CfGoEdge: enter(me, CfWatched, CfEdge, CfEdges); break;
    case CfGoMany: if (me->many) enter(me, CfWatched, CfMany, me->many); break;
    case CfGoTurn: enter(me, CfWatched, CfMain, CfTurn); break;
    }
}
static void run(CfCpu *me, CfGo what)
{
    const uint64_t before = ask(IpAskExits);
    step(me, what);
    me->exits = ask(IpAskExits) - before - 1; /* the question is one */
}
void dl_main(DlHead *head)
{
    CfCpu *me = (CfCpu *)head;
    sg_load(head->gdtr, head->idtr, IpSelTss);
    head->here = 1;
    for (;;) {
        while (!me->go) _mm_pause();
        run(me, (CfGo)me->go);
        me->go = 0;
    }
}

/* ---- on processor 0 ---- */
static void anew_all(void)
{
    for (uint32_t i = 0; i < cpus; ++i)
        for (unsigned p = 0; p < CfEach; ++p) cpu_of(i)->passes[p] = 0;
}
static void wait_for(uint32_t i)
{
    for (const uint64_t begin = ask(IpAskClock); cpu_of(i)->go; wait_us(50))
        if (ask(IpAskClock) - begin > ms(CfStuckMs)) fail(i, "CALL STUCK", 0, cpu_of(i)->go, 0);
}
/** Nobody makes a call for `units` of the clock. */
static void rest(uint64_t units)
{
    for (const uint64_t begin = ask(IpAskClock); ask(IpAskClock) - begin < units;) _mm_pause();
}
/** @return the exits of all processors. */
static uint64_t all(CfGo what)
{
    const uint64_t begin = ask(IpAskClock);
    uint64_t exits = 0;
    anew_all();
    for (uint32_t i = 1; i < cpus; ++i) cpu_of(i)->go = (uint32_t)what;
    run(cpu_of(0), what);
    for (uint32_t i = 1; i < cpus; ++i) wait_for(i);
    for (uint32_t i = 0; i < cpus; ++i) exits += cpu_of(i)->exits;
    rest(ask(IpAskClock) - begin);
    return exits;
}
/** The n-th turn: one processor runs MAIN, and the others wait. */
static uint64_t turn(uint64_t n)
{
    const uint32_t i = (uint32_t)(n % cpus);
    if (!i) run(cpu_of(0), CfGoTurn);
    else {
        cpu_of(i)->go = CfGoTurn;
        wait_for(i);
    }
    return cpu_of(i)->exits;
}
static uint64_t passes_of(unsigned page)
{
    uint64_t sum = 0;
    for (uint32_t i = 0; i < cpus; ++i) sum += cpu_of(i)->passes[page];
    return sum;
}
/** The view has to be in this state. If the tracking has ended by itself, that is why it is not. */
static void in_state(uint64_t state)
{
    const uint64_t now = SEEN(state);
    if (now == state) return;
    if (!ip_call(IpCallTold, IpTrackTellNow, 0, 0, 0)) fail(0, "CALL TRACK OVER", 0, now, state);
    fail(0, now == IpCallsHot ? "CALL PAUSED" : "CALL TOLD", 0, now, state);
}
/** What the hypervisor has counted so far. No processor makes a call meanwhile. */
static void take(CfSeen *to)
{
    __stosq((unsigned long long *)to, 0, sizeof *to / 8); /* a loop could become a call of memset */
    to->calls = SEEN(calls);
    to->returns = SEEN(returns);
    to->unplaced = SEEN(unplaced);
    for (uint64_t which = 0; (which = ip_call(IpCallCallsPlace, which, 0, 0, 0)) != ~UINT64_C(0); ++which) {
        const unsigned way = cf_way_of(PLACE(which, function), PLACE(which, back));
        *(way < CfWays ? &to->way[way] : &to->strange) += PLACE(which, count);
    }
}
static void line(uint64_t passes, uint64_t calls, uint64_t returns, uint64_t exits)
{
    ip_say("IP:CALL:"); ip_say(part); field(":PASSES=", passes); field(":CALLS=", calls); field(":RETURNS=", returns);
    field(":PLACES=", SEEN(places)); field(":EXITS=", exits); ip_say("\r\n");
}
/** @param page that counts the passes. @param named as for cf_verdict(). */
static void check(const char *name, CfGo go, unsigned page, int named)
{
    static CfSeen before, s;
    part = name;
    take(&before);
    const uint64_t exits = all(go);
    in_state(IpCallsOn);
    take(&s);
    s.passes = passes_of(page);
    s.calls -= before.calls;
    s.returns -= before.returns;
    s.unplaced -= before.unplaced;
    s.strange -= before.strange;
    for (unsigned n = 0; n < CfWays; ++n) s.way[n] -= before.way[n];
    const char *why = cf_verdict(go, (uint64_t)cpus * (go == CfGoEdge ? CfEdges : CfRounds), named, &s);
    if (why) fail(0, why, &s, page, exits);
    line(s.passes, s.calls, s.returns, exits);
}
/** @param before SEEN(returns) then. @param calls counted since. @param open as for cf_returns().
 * @return the ways back since then */
static uint64_t ways_back(uint64_t before, uint64_t calls, uint64_t open)
{
    const uint64_t returns = SEEN(returns) - before;
    const char *why = cf_returns(calls, returns, open);
    if (why) fail(0, why, 0, returns, calls);
    return returns;
}
/** What the rule of ip_trap_many() has to judge by. No processor makes a call meanwhile. @param turns of HOT so far. */
static void say_cost(uint64_t turns)
{
    ip_say("IP:CALL:COST"); field(":TURNS=", turns); field(":WAY=", COST(IpTrapCostWay)); field(":LEAST=", COST(IpTrapCostLeast));
    field(":HIT=", COST(IpTrapCostHit)); field(":SUM=", JUDGED(sum)); field(":WINDOW=", JUDGED(window));
    field(":JUDGED=", JUDGED(judged)); field(":AT=", JUDGED(at)); ip_say("\r\n");
    for (unsigned n = 0; n < IpTrapGaps; ++n) {
        const uint64_t in = JUDGED(gap[0][n]), out = JUDGED(gap[1][n]);
        if (!in && !out) continue;
        ip_say("IP:CALL:GAPS"); field(":BITS=", n); field(":IN=", in); field(":OUT=", out); ip_say("\r\n");
    }
}
/** It begins with a window of its own, and behind it the next part does. */
static void check_hot(void)
{
    uint64_t turns = 0, exits = 0, time = 0;
    part = "HOT";
    say_cost(0);
    rest(ms(1000 * IpTrapWindow));
    anew_all();
    const uint64_t calls = SEEN(calls), returns = SEEN(returns), begin = ask(IpAskClock);
    while (SEEN(state) == IpCallsOn) {
        if (time > ms(CfHotMs)) {
            say_cost(turns);
            fail(0, "CALL NOT PAUSED", 0, SEEN(calls) - calls, turns);
        }
        exits += turn(turns++);
        time = ask(IpAskClock) - begin;
    }
    in_state(IpCallsHot);
    say_cost(turns); /* in front of IpCallsAgain, which clears it */
    const uint64_t counted = SEEN(calls) - calls;
    const char *why = cf_hot(passes_of(CfMain), counted, turns);
    if (why) fail(0, why, 0, counted, passes_of(CfMain));
    line(passes_of(CfMain), counted, ways_back(returns, counted, 1), exits);
    (void)turn(turns); /* paused, and it runs */
    if (SEEN(calls) != calls + counted) fail(0, "CALL TWICE", 0, SEEN(calls), calls + counted);
    in_state(IpCallsHot);
    ip_call(IpCallCalls, IpCallsAgain, 0, 0, 0);
    (void)turn(turns);
    in_state(IpCallsOn);
    const uint64_t again = SEEN(calls) - calls - counted;
    if (again != 3 * CfTurn) fail(0, again < 3 * CfTurn ? "CALL MISSED" : "CALL TWICE", 0, again, 3 * CfTurn);
    if (passes_of(CfMain) != (turns + 2) * CfTurn) fail(0, "CALL PASSES", 0, passes_of(CfMain), turns);
    rest(ms(1000 * IpTrapWindow));
}
static void check_full(void)
{
    const uint64_t used = SEEN(places), calls = SEEN(calls), returns = SEEN(returns), unplaced = SEEN(unplaced);
    const uint64_t most = IpCallMost - used + CfBeyond;
    uint64_t exits = 0, passes = 0;
    part = "FULL";
    for (uint32_t i = 0; i < cpus; ++i) cpu_of(i)->word = (uint64_t)(i + 1) << 32; /* no two make the same */
    for (uint64_t done = 0, piece; done < most; done += piece) {
        piece = most - done < CfPiece ? most - done : CfPiece;
        for (uint32_t i = 0; i < cpus; ++i) cpu_of(i)->many = (uint32_t)(piece / cpus + (i < piece % cpus));
        exits += all(CfGoMany);
        passes += passes_of(CfMany);
        in_state(IpCallsOn);
    }
    if (passes != most) fail(0, "CALL PASSES", 0, passes, most);
    const uint64_t counted = SEEN(calls) - calls;
    const char *why = cf_full(used, most, counted, SEEN(places), SEEN(unplaced) - unplaced);
    if (why) fail(0, why, 0, counted, SEEN(unplaced) - unplaced);
    line(passes, counted, ways_back(returns, counted, 0), exits);
}
static void check_end(void)
{
    part = "END";
    const uint64_t calls = SEEN(calls), returns = SEEN(returns);
    ip_call(IpCallTrack, 0, 0, 0, 0);
    if (SEEN(state) != IpCallsOverTrack) fail(0, "CALL TOLD", 0, SEEN(state), IpCallsOverTrack);
    const uint64_t exits = all(CfGoMain);
    if (passes_of(CfMain) != (uint64_t)cpus * CfRounds) fail(0, "CALL PASSES", 0, passes_of(CfMain), cpus);
    if (SEEN(calls) != calls) fail(0, "CALL TWICE", 0, SEEN(calls), calls);
    line(passes_of(CfMain), 0, ways_back(returns, 0, 0), exits);
}
static void name_library(unsigned page) { ip_call(IpCallCalls, IpCallsName, cf_linear(page), cf_linear(page) + 0x1000, 0); }

void ip_fixture_call(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint8_t gdtr[16], idtr[16];
    base = with->memory;
    cpus = with->cpus;
    part = "START";
    region = sg_region_at(base, cpus, 1); /* region 0 may begin inside the last block */
    if (dl_block(base, cpus + 1) > region || region + CfRegion * 0x1000 > base + with->memory_bytes) stop("CALL MEMORY");
    dl_prepare(&cpu_of(0)->head, 0);
    dl_user_pages(dl_block(base, 0), (uint64_t)(cpus + 1) * DlCpuBytes);
    own = __readcr3() & IP_CR3_BASE;
    __stosq((unsigned long long *)region, 0, CfRegion * 0x1000 / 8);
    for (unsigned process = 0; process < CfProcesses; ++process) {
        cf_tables((uint64_t *)region, region, (const uint64_t *)own, process);
        for (unsigned p = 0; p < CfEach; ++p) cf_program((uint8_t *)page_at(cf_frame(process, p)), p, &places);
    }
    dl_start(with, send, "CALL NOT STARTED");
    _sgdt(gdtr);
    __sidt(idtr);
    sg_load(cpu_of(0)->head.gdtr, cpu_of(0)->head.idtr, IpSelTss);

    ip_call(IpCallWatch, top_of(CfWatched), 0, 0, 0);
    ip_call(IpCallTrack, IpTrackKeepFirst, 0, 0, 0);
    name_library(CfLibrary);
    name_library(CfEdgeEnd);
    check("MAIN", CfGoMain, CfMain, 1);
    check("BACK", CfGoBack, CfBack, 1);
    check("JUMP", CfGoJump, CfJump, 1);
    check("WAIT", CfGoWait, CfWaits, 1);
    check("EARLY", CfGoLate, CfCallsLate, 0);
    name_library(CfLate);
    check("LATE", CfGoLate, CfCallsLate, 1);
    check("OTHER", CfGoOther, CfMain, 0);
    check("EDGE", CfGoEdge, CfEdge, 1);
    check_hot();
    check_full();
    check_end();
    ip_call(IpCallWatch, 0, 0, 0, 0);
    sg_load(gdtr, idtr, 0);
}
