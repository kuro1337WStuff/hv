/* Host test of firmware/ip_fixture_call.c as it is: all parts in their order, on one, two, four and eight processors.
 *
 * The programs run in a small interpreter over the page tables that the fixture has made. What is a call, what it counts
 * and when the view is paused is decided by the real ip_calls.h and ip_trap.h; which frame runs in which root is a few
 * lines here (the real ones have their tests in ip_trapping_test.c and ip_track_roots_test.c). The kernel's own pages are
 * left out, as they run in both roots. Each processor is a fiber, and the next one goes on every few instructions and at
 * each call. The time is made here and says nothing about a machine: one clock for all, so the exits of all processors
 * come one after the other. Each machine runs with quick exits and with slow ones. With the slow ones, a fixture that does
 * not rest behind its parts has its view paused in FULL, on one processor already.
 *
 * Then one processor runs with a defect each time, and the fixture has to end in the stop that has its name: `wrong`.
 * The first two are those of the images call-one-way and call-unasked.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_call_run_test.c */
#include <intrin.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_INPLACE 1 /* the image `call`: hv_config.h makes HV_CALLS of these */
#define HV_WIRE 1
#define HV_IP_CALLS 1
#include "../../firmware/hv_config.h"
#include "../../firmware/ip_call.h"
#include "../../firmware/ip_fixture_call.h"
#include "../../firmware/ip_orders.h"
#include "../../firmware/ip_start_page.h"
#include "../../firmware/ip_track.h"
#pragma warning(disable : 4702) /* dl_main() has no way back, and the compiler sees it */
__declspec(dllimport) void *__stdcall ConvertThreadToFiber(void *parameter);
__declspec(dllimport) void *__stdcall CreateFiber(size_t stack, void (__stdcall *entry)(void *), void *parameter);
__declspec(dllimport) void __stdcall DeleteFiber(void *fiber);
__declspec(dllimport) void __stdcall SwitchToFiber(void *fiber);

/* ---- what the processor gives to the fixture ---- */
static uint64_t cr3_read(void), msr_read(uint32_t msr);
static void cr3_write(uint64_t value), msr_write(uint32_t msr, uint64_t value), others(void);
static void id_read(int r[4]) { r[0] = r[1] = r[2] = r[3] = 0; } /* APIC ID 0 */
#define __readcr3() cr3_read()
#define __writecr3(value) cr3_write(value)
#define __readcr4() UINT64_C(0)
#define __writecr4(value) ((void)(value))
#define __readmsr(msr) msr_read(msr)
#define __writemsr(msr, value) msr_write(msr, value)
#define __cpuid(r, leaf) id_read(r)
#define _sgdt(at) ((void)(at))
#define __sidt(at) ((void)(at))
#define __halt() exit(1)
#define _disable() ((void)0)
#define _mm_pause() others()
#define _InterlockedExchange(at, value) (*(at) = 0) /* fail(): here the fixture fails more than once */
#define ip_start_build(page, at, root, entry, argument) ((void)(entry), (void)(argument), (const char *)0)
#include "../../firmware/ip_fixture_call.c"

/* ---- the machine ---- */
enum {
    Most = 8, Hz = 10000000,
    QuickExit = 500, SlowExit = 2500, CallTicks = 100, /* 0.05 and 0.25 ms; an instruction is one */
    Between = 97,                     /* instructions until the next processor goes on */
    Start = 0x8000
};
typedef enum {
    None,
    OneWay,  /* the program runs in the root of the libraries too */
    Unasked, /* the tracking gets a fetch from the other side */
    Endless, /* the view is never paused */
    Folded,  /* the way back from the kernel counts at the place of the program */
    Rounds,  /* a page that an instruction reaches into does not get into both roots */
    Busy,    /* the tracking ends by itself in HOT */
    Extra    /* ways back that nobody has made, in the part `in` */
} Defect;
typedef struct {
    uint64_t cr3, exits;
    uint64_t syscall[5]; /* MSRs C000_0080h to C000_0084h */
    unsigned cpl, turns, again;
    int in;              /* in W or L */
    IpCallCpu calls;
    IpTrapCpu trap;
    void *fiber;         /* NULL: it waits for a STARTUP */
} Cpu;
typedef struct { uint64_t linear; uint8_t ran, both; } Frame;
static struct {
    IpCalls calls;
    IpTraps traps;
    Cpu cpu[Most];
    uint64_t tsc, exit_ticks, watched, over;
    uint32_t cpus, now;
    int on; /* tracking */
    Defect defect;
    const char *in;
    size_t used;
    char log[0x2000];
} mc;
static jmp_buf stopped; /* with one processor only: its fiber is that of main() */
static char stop_name[33];
static __declspec(align(4096)) uint64_t root[512], below_root[512]; /* in pages of 1 GiB */
static __declspec(align(4096)) uint8_t memory[24 << 20];
static Frame frames[sizeof memory >> 12];

__declspec(noreturn) static void lost(const char *why)
{
    printf("%.*sfailed: on %u processors, defect %d: %s\n", (int)mc.used, mc.log, mc.cpus, (int)mc.defect, why);
    exit(1);
}
/** Let the next processor go on. */
static void others(void)
{
    for (uint32_t n = 1; n < mc.cpus; ++n) {
        const uint32_t next = (mc.now + n) % mc.cpus;
        if (!mc.cpu[next].fiber) continue;
        mc.now = next;
        SwitchToFiber(mc.cpu[next].fiber);
        return;
    }
}
/** Where a user's linear address of the fixture's own pages is. */
static uint8_t *mem(uint64_t top, uint64_t linear)
{
    const uint64_t *table = (const uint64_t *)top;
    for (unsigned shift = 39;; shift -= 9) {
        const uint64_t e = table[linear >> shift & 511];
        if ((e & 7) != 7 || (shift != 12 && (e >> 7 & 1))) return 0;
        if (shift == 12) return (uint8_t *)((e & UINT64_C(0x000ffffffffff000)) | (linear & 0xfff));
        table = (const uint64_t *)(e & UINT64_C(0x000ffffffffff000));
    }
}
static Frame *frame_of(const uint8_t *at)
{
    if ((uint64_t)at - (uint64_t)memory >= sizeof memory) lost("a program beside the memory");
    return &frames[(at - memory) >> 12];
}

/* ---- exits ---- */
static IpCallSide side_of(const Frame *f) { return ip_calls_side(&mc.calls, f->linear, f->both); }
static void track_over(IpTrackOver why)
{
    mc.on = 0;
    mc.over = why;
    (void)ip_calls_end(&mc.calls, IpCallsOverTrack, mc.tsc);
}
/** May this processor not fetch from there in its root? */
static int blocked(const Cpu *me, const Frame *f)
{
    if (!mc.on || !me->in) return 0;
    if (!f->ran) return 1;
    const IpCallSide side = side_of(f);
    if (side == IpCallBoth || (mc.defect == OneWay && side == IpCallProgram)) return 0;
    return me->calls.library != (side == IpCallLibrary);
}
/** ip_calls_cost(), and ip_calls_hot(). */
static void cost(Cpu *me)
{
    ip_trap_seen(&mc.traps, &me->trap, me->calls.library, mc.tsc);
    const long hot = ip_trap_many_calls(&mc.traps, &me->trap, mc.tsc, Hz);
    if (mc.defect == Busy && !strcmp(part, "HOT")) { track_over(IpTrackOverBusy); return; }
    if (!hot || mc.defect == Endless) return;
    if (hot != IpTrapOfCalls) lost("a page is paused, and there is none");
    (void)ip_calls_pause(&mc.calls, mc.tsc);
}
/** Exit 400h at a fetch. The access is made again behind it.
 * @param first the frame in which the instruction begins. */
static void fault(Cpu *me, Frame *f, uint64_t linear, const Frame *first, uint64_t rip, uint64_t top)
{
    ++me->exits;
    mc.tsc += mc.exit_ticks;
    if (!f->ran) {
        f->ran = 1;
        f->linear = linear;
        f->both = me->cpl != 3;
        return;
    }
    if (mc.defect == Unasked) {
        if (++me->again == IpTrackAgainMost) track_over(IpTrackOverFlips);
        return;
    }
    const IpCallSide side = side_of(f), begins = side_of(first);
    if (f != first && begins != IpCallBoth && begins != side && mc.defect != Rounds) f->both = 1;
    else if (ip_calls_go(&mc.calls, &me->calls, side, f == first ? me->cpl : 0) == IpCallComes)
        ip_calls_count(&mc.calls, mc.defect == Folded && (rip & 0xfff) == CfWait + 2 ? rip - 2 : rip, top, mc.tsc);
    cost(me);
}

static uint64_t cr3_read(void) { return mc.cpu[mc.now].cr3; }
/** W from a CR3 that names the watched table to one that does not, with an exit at each. In O a processor forgets on
 * which side it was: ip_enter(). */
static void cr3_write(uint64_t value)
{
    Cpu *me = &mc.cpu[mc.now];
    const int in = mc.watched && value == mc.watched;
    me->cr3 = value;
    if (in || me->in) { ++me->exits; mc.tsc += mc.exit_ticks; }
    if (mc.defect == Extra && !strncmp(mc.in, part, strlen(part))) ++mc.calls.seen.returns;
    me->in = in;
    if (!in) me->calls.library = 0;
}
static uint64_t msr_read(uint32_t msr)
{
    if (msr - 0xc0000080u >= 5) lost("an MSR that nobody reads");
    return mc.cpu[mc.now].syscall[msr - 0xc0000080u];
}
static void msr_write(uint32_t msr, uint64_t value)
{
    if (msr - 0xc0000080u >= 5) lost("an MSR that nobody writes");
    mc.cpu[mc.now].syscall[msr - 0xc0000080u] = value;
}

/* ---- a program ---- */
static uint64_t *word(DlHead *head, const uint8_t *disp)
{
    int32_t at;
    memcpy(&at, disp, 4);
    return (uint64_t *)((uint8_t *)head + at);
}
static uint64_t jump(uint64_t next, const uint8_t *rel)
{
    int32_t by;
    memcpy(&by, rel, 4);
    return next + (int64_t)by;
}
void dl_go(DlHead *head, const uint64_t entry[5])
{
    Cpu *me = &mc.cpu[mc.now];
    const uint64_t *const highest = (const uint64_t *)entry[3];
    uint64_t rip = entry[0], *sp = (uint64_t *)entry[3], rax = 0, rcx = 0;
    int zero = 0;
    if ((entry[1] & 3) != 3 || (entry[2] & DlIf)) lost("a program below CPL 3, or with interrupts");
    me->cpl = 3;
    for (;;) {
        if (++me->turns % Between == 0) others();
        uint8_t i[8];
        const uint8_t *first = mem(me->cr3, rip);
        if (!first) lost("a program left its way");
        for (unsigned b = 0; b < sizeof i; ++b) {
            const uint8_t *p = mem(me->cr3, rip + b);
            i[b] = p ? *p : 0;
        }
        const int enters = i[0] == 0x0f && i[1] == 5, returns = !memcmp(i, "\x48\x0f\x07", 3), loads = !memcmp(i, "\x0f\x22\xd8", 3);
        const unsigned size = i[0] == 0xc3 || i[0] == 0x58 ? 1 : enters || i[0] == 0xcd ? 2 : returns || loads ? 3 :
                              i[0] == 0xe8 || i[0] == 0xe9 ? 5 : i[0] == 0x0f || i[0] == 0xff ? 6 : 7;
        const uint64_t next = rip + size, end = next - 1, top = sp < highest ? *sp : 0;
        Frame *const f = frame_of(first);
        if (blocked(me, f)) { fault(me, f, rip, f, rip, top); continue; }
        if (end >> 12 != rip >> 12) {
            const uint8_t *behind = mem(me->cr3, end & ~UINT64_C(0xfff));
            if (!behind) lost("a program left its way");
            Frame *const g = frame_of(behind);
            if (blocked(me, g)) { fault(me, g, end & ~UINT64_C(0xfff), f, rip, top); continue; }
        }
        me->again = 0;
        ++mc.tsc;
        if (i[0] == 0xcd && i[1] == DlEnd) break;
        const uint64_t star = me->syscall[1];
        if (enters) { /* vol. 3 pp. 1814-1815 */
            if (me->cpl != 3 || !(me->syscall[0] & 1) || (star >> 32 & 0xffff) != IpSelCode || !(me->syscall[4] & DlIf))
                lost("a SYSCALL without its registers");
            rcx = next;
            rip = me->syscall[2];
            me->cpl = 0;
        } else if (returns) { /* p. 1823 */
            if (me->cpl || (star >> 48) + 16 != DlSelCode || (star >> 48) + 8 != DlSelData) lost("a SYSRET to other selectors");
            rip = rcx;
            me->cpl = 3;
        } else if (loads) {
            if (me->cpl) lost("a write of CR3 at CPL 3");
            cr3_write(rax);
            rip = next;
        } else if (i[0] == 0xe8) { *--sp = next; rip = jump(next, i + 1); }
        else if (i[0] == 0xe9) rip = jump(next, i + 1);
        else if (i[0] == 0xc3 && sp < highest) rip = *sp++;
        else if (i[0] == 0x58 && sp < highest) { rax = *sp++; rip = next; }
        else if (i[0] == 0xff && i[1] == 0xb3) { *--sp = *word(head, i + 2); rip = next; }
        else if (i[0] == 0x0f && i[1] == 0x85) rip = zero ? next : jump(next, i + 2);
        else if (!memcmp(i, "\x48\xff\x83", 3)) { ++*word(head, i + 3); rip = next; }
        else if (!memcmp(i, "\x48\xff\x8b", 3)) { zero = !--*word(head, i + 3); rip = next; }
        else if (!memcmp(i, "\x48\x8b\x83", 3)) { rax = *word(head, i + 3); rip = next; }
        else lost("an instruction that nobody knows");
        if (highest - sp > 8) lost("a program has left its stack");
    }
    if (sp != highest || me->cpl != 3) lost("a program ends with something on its stack");
}
void dl_gates(void) {}
void dl_end(void) {}
void dl_enter(void) {}
void fx_gates(void) {}
void sg_load(const uint8_t *gdtr, const uint8_t *idtr, uint64_t tss) { (void)gdtr; (void)idtr; (void)tss; }

static void __stdcall started(void *head) { dl_main((DlHead *)head); }
static void send(uint32_t id, uint32_t low)
{
    Cpu *to = &mc.cpu[id];
    if (low != sg_icr(SgStartup, 0, ip_start_vector(Start)) || to->fiber) return;
    to->cr3 = (uint64_t)root;
    to->fiber = CreateFiber(0, started, (void *)dl_block((uint64_t)memory, id + 1));
    if (!to->fiber) lost("no fiber");
}

/* ---- the calls: ip_call.h ---- */
/** ip_calls_order(). */
static void calls_order(uint64_t what, uint64_t from, uint64_t to)
{
    const uint64_t before = mc.calls.seen.number;
    const char *why = !mc.on ? "CALLS NO TRACK" : what == IpCallsName ? ip_calls_name(&mc.calls, from, to, mc.tsc) :
                      what == IpCallsAgain ? ip_calls_again(&mc.calls, mc.tsc) : "an order that the fixture does not have";
    if (why) lost(why);
    if (what == IpCallsAgain || mc.calls.seen.number != before) ip_trap_calls_begin(&mc.traps);
}
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    Cpu *me = &mc.cpu[mc.now];
    const uint64_t text[5] = {a, b, c, d, 0};
    const IpCallPlace *p;
    uint64_t value = 0;
    mc.tsc += CallTicks;
    ++me->exits;
    switch (op) {
    case IpCallText:
        if (mc.used + 33 > sizeof mc.log) lost("too many lines");
        strcpy_s(mc.log + mc.used, sizeof mc.log - mc.used, (const char *)text);
        mc.used += strlen(mc.log + mc.used);
        break;
    case IpCallStop:
        if (!mc.defect) lost((const char *)text);
        strcpy_s(stop_name, sizeof stop_name, (const char *)text);
        longjmp(stopped, 1);
    case IpCallAsk: value = a == IpAskClock ? mc.tsc : me->exits; break; /* the clock has 10 MHz too */
    case IpCallWatch: mc.watched = a; break;
    case IpCallTrack:
        if (!a == !mc.on) lost(a ? "TRACK TWICE" : "TRACK NONE");
        if (!a) { track_over(IpTrackOverOrder); break; }
        mc.on = 1;
        memset(frames, 0, sizeof frames);
        break;
    case IpCallTold:
        if (a != IpTrackTellNow || (b != 0 && b != 2)) lost("a question about the tracking that nobody answers");
        value = b ? mc.over : (uint64_t)mc.on;
        break;
    case IpCallCalls: calls_order(a, b, c); break;
    case IpCallCallsSeen:
        if (a >= sizeof mc.calls.seen / 8) lost("a quadword that is not there");
        value = ((const uint64_t *)&mc.calls.seen)[a];
        break;
    case IpCallCallsPlace:
        if (b > sizeof *p / 8) lost("a quadword that is not there");
        p = ip_calls_next(&mc.calls, &a);
        value = !p ? ~UINT64_C(0) : b ? ((const uint64_t *)p)[b - 1] : a;
        break;
    case IpCallCallsCost:
        value = ip_trap_cost_word(&mc.traps, a);
        if (value == ~UINT64_C(0)) lost("a number that is not there");
        break;
    default: lost("a call that nobody knows");
    }
    others();
    return value;
}

/** The machine as the firmware leaves it to the fixture. */
static void anew(uint32_t processors, uint64_t exit_ticks, Defect defect, void *fiber)
{
    memset(&mc, 0, sizeof mc);
    memset(frames, 0, sizeof frames);
    mc.cpus = processors;
    mc.exit_ticks = exit_ticks;
    mc.defect = defect;
    mc.cpu[0].fiber = fiber;
    mc.cpu[0].cr3 = (uint64_t)root;
}
static uint64_t value_of(const char *line, const char *what)
{
    const char *at = strstr(line, what);
    if (!at || at > strchr(line, '\n')) lost(what);
    return strtoull(at + strlen(what), 0, 16);
}
/** The lines IP:CALL:COST and IP:CALL:GAPS. @param gaps the sums of IN and OUT. @param lowest the first length that any
 * gap had. @return behind them. */
static const char *cost_lines(const char *line, uint64_t gaps[2], unsigned *lowest)
{
    if (strncmp(line, "IP:CALL:COST:", 13)) lost("HOT without the numbers of the rule");
    gaps[0] = gaps[1] = 0;
    *lowest = IpTrapGaps;
    while (!strncmp(line = strchr(line, '\n') + 1, "IP:CALL:GAPS:", 13)) {
        if (*lowest == IpTrapGaps) *lowest = (unsigned)value_of(line, ":BITS=");
        gaps[0] += value_of(line, ":IN=");
        gaps[1] += value_of(line, ":OUT=");
    }
    return line;
}
int main(void)
{
    /* For each processor: the calls and the ways back of a pass, and the places that are in use behind the part. */
    static const struct { const char *name; unsigned calls, returns, places; } parts[] = {
        {"MAIN:", 3, 3, 3}, {"BACK:", 2, 2, 5}, {"JUMP:", 1, 1, 6}, {"WAIT:", 2, 1, 8}, {"EARLY:", 0, 0, 8}, {"LATE:", 1, 1, 9},
        {"OTHER:", 0, 0, 9}, {"EDGE:", 0, 0, 9}, {"HOT:", 3, 3, 9}, {"FULL:", 1, 1, IpCallMost}, {"END:", 0, 0, IpCallMost}};
    static const uint32_t machines[] = {1, 2, 4, Most};
    static const uint32_t ids[Most] = {0, 1, 2, 3, 4, 5, 6, 7};
    static const struct { Defect defect; const char *part, *stop; } wrong[] = {
        {OneWay, "MAIN:", "CALL MISSED"}, {Unasked, "MAIN:", "CALL TRACK OVER"}, {Endless, "HOT:", "CALL NOT PAUSED"},
        {Folded, "WAIT:", "CALL MISSED"}, {Rounds, "EDGE:", "CALL PAUSED"}, {Busy, "HOT:", "CALL TRACK OVER"},
        {Extra, "HOT:", "CALL RETURNS"}, {Extra, "FULL:", "CALL RETURNS"}, {Extra, "END:", "CALL RETURNS"}};
    void *const fiber = ConvertThreadToFiber(0);
    IpFixtureSmp with = {.start_page = Start, .memory = (uint64_t)memory, .memory_bytes = sizeof memory, .ids = ids};
    for (unsigned i = 0; i < 512; ++i) {
        root[i] = (uint64_t)below_root | 7;
        below_root[i] = 0x87;
    }
    root[CfEntry] = 0;
    for (unsigned n = 0; n < 2 * (sizeof machines / sizeof machines[0]); ++n) {
        with.cpus = machines[n / 2];
        anew(with.cpus, n % 2 ? SlowExit : QuickExit, None, fiber);
        ip_fixture_call(&with, send);
        const char *line_at = mc.log;
        for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; ++i) {
            uint64_t before[2] = {0}, gaps[2] = {0};
            if (!strcmp(parts[i].name, "HOT:")) {
                unsigned lowest;
                const char *const second = cost_lines(line_at, before, &lowest);
                line_at = cost_lines(second, gaps, &lowest);
                const uint64_t least = value_of(second, ":LEAST="), window = value_of(second, ":WINDOW=");
                if (!least || least >> lowest || !(least >> (lowest - 1))) lost("the shortest gap is not among the gaps");
                if (window < IpTrapWindow * Hz || value_of(second, ":SUM=") <= window - window / IpTrapFree) lost("paused below the limit");
                if (value_of(second, ":AT=") > value_of(second, ":JUDGED=")) lost("the shortest gap came behind the pause");
            }
            if (strncmp(line_at, "IP:CALL:", 8) || strncmp(line_at + 8, parts[i].name, strlen(parts[i].name))) lost(parts[i].name);
            const uint64_t passes = value_of(line_at, ":PASSES="), calls = value_of(line_at, ":CALLS="), returns = value_of(line_at, ":RETURNS=");
            const int hot = !strcmp(parts[i].name, "HOT:"), full = !strcmp(parts[i].name, "FULL:");
            const uint64_t want = full ? IpCallMost - 9 + CfBeyond : (uint64_t)with.cpus * CfRounds;
            if (value_of(line_at, ":PLACES=") != parts[i].places) lost("the places of a part");
            if (!hot && (passes != want || calls != passes * parts[i].calls || returns != passes * parts[i].returns)) lost("the numbers of a part");
            if (hot && (calls > 3 * passes || returns > calls || calls - returns > 1)) lost("the numbers of HOT");
            /* A way in ends a gap behind a way out, and the other way round. */
            if (hot && (gaps[1] - before[1] != calls || gaps[0] - before[0] != returns)) lost("the gaps of HOT");
            line_at = strchr(line_at, '\n') + 1;
        }
        if (*line_at) lost("more lines than parts");
        if (mc.calls.seen.unplaced != CfBeyond || mc.calls.seen.pauses != 1) lost("unplaced calls, or pauses");
        for (uint32_t i = 0; i < mc.cpus; ++i)
            for (unsigned m = 0; m < 5; ++m) if (mc.cpu[i].syscall[m]) lost("an MSR of SYSCALL is not as it was");
        for (uint32_t i = 1; i < mc.cpus; ++i) DeleteFiber(mc.cpu[i].fiber);
    }

    with.cpus = 1;
    for (volatile unsigned n = 0; n < sizeof wrong / sizeof wrong[0]; ++n) {
        anew(1, QuickExit, wrong[n].defect, fiber);
        mc.in = wrong[n].part;
        if (!setjmp(stopped)) {
            ip_fixture_call(&with, send);
            lost("a defect has changed nothing");
        }
        const char *line_at = strstr(mc.log, "IP:CALL:FAIL:PART=");
        if (!line_at || strncmp(line_at + 18, wrong[n].part, strlen(wrong[n].part)) || strcmp(stop_name, wrong[n].stop)) lost(stop_name);
        if (wrong[n].defect == Endless) { /* the numbers come in front of the stop, and say that the rule asked for a pause */
            uint64_t gaps[2];
            unsigned lowest;
            const char *const first = strstr(mc.log, "IP:CALL:COST:"), *const second = first ? cost_lines(first, gaps, &lowest) : 0;
            if (!second || cost_lines(second, gaps, &lowest) != line_at) lost("a stop in HOT without the numbers of the rule");
            const uint64_t window = value_of(second, ":WINDOW=");
            if (!window || value_of(second, ":SUM=") <= window - window / IpTrapFree) lost("numbers that say no pause was due");
        }
    }
    puts("ip_fixture_call_run: all parts on 1, 2, 4 and 8 processors, with quick and slow exits, and nine defects, each with its stop");
    return 0;
}
