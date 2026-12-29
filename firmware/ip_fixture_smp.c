/** @file The guest of ip_fixture_smp.h: all processors of the machine at work together.
 *
 * Every processor runs the same code, run(), and meets the others at barriers. One that
 * finds a fault leaves its record on the board and halts; the first one looks there in each
 * wait, prints and stops. So nobody else needs a way to print. Each wait has a bound, by the
 * TSC, whose rate the first processor takes from the PM timer; a halted one is woken by its
 * own APIC timer when nothing else comes. What arrives behind the bound counts as lost, but
 * for a fixed message, where overdue() tells late from lost.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46; "MP" is the
 * MultiProcessor Specification 1.4. */
#include <Uefi.h>
#include <stddef.h>
#include <intrin.h>
#include "hv_config.h"
#include "ip_fixture_smp.h"
#include "ip_start_page.h"
#include "ip_tables.h"
#pragma intrinsic(_disable, _enable)

/** The stack of a gate, from RSP up. */
typedef struct {
    uint64_t rax, rcx, rdx, r8, r9, r10, r11;
    uint64_t vector, error; /**< error is 0 where the processor pushes none */
    uint64_t rip, cs, rflags, rsp, ss;
} SgTrap;

/** One processor. The first fields are read by ip_fixture_smp.asm. Written by its owner,
 * but for what sg_prepare() sets up before a start. */
typedef struct SgCpu {
    struct SgCpu *self;         /**< at GS:0 */
    uint64_t top;
    uint8_t gdtr[16], idtr[16]; /**< limit in bytes 0-1, base in 2-9 */
    volatile uint32_t arrived;  /**< how often it came through the start page */
    uint32_t index;
    volatile uint32_t here;     /**< its APIC is enabled, interrupts are on */
    volatile uint32_t step;     /**< the last barrier it reached */
    volatile uint32_t ready;    /**< the last turn in which it began to wait for a message */
    volatile uint32_t nmis, ticks, foreign;
    volatile uint32_t total;    /**< fixed messages that arrived */
    volatile uint32_t sent[2];  /**< messages it sent, one for each target: fixed, NMI */
    volatile uint32_t old_seen[2]; /**< rounds in which it still read the old page right before
                                    *   its INVLPG: asked by a message, through memory */
    volatile uint32_t beat;     /**< it runs: raised in the loops that nothing interrupts */
    volatile uint64_t gap;      /**< the longest time between two of them, in TSC ticks */
    uint32_t wanted;            /**< and that were sent to it */
    uint32_t turn;              /**< its count of turns; the same everywhere */
    volatile uint32_t got[SgWindow];
    uint32_t want[SgWindow];
    uint64_t gdt[IpGdtBytes / 8];
    uint8_t tss[IpTssBytes];
} SgCpu;
_Static_assert(sizeof(SgCpu) <= 0x1000, "the interrupt stacks begin in the second page");

typedef struct {
    uint64_t blocks;             /**< the block of index 0 */
    volatile uint32_t strangers; /**< processors with an ID that nobody named */
    uint8_t index[256];          /**< by APIC ID */
    uint8_t id[256];
    uint32_t cpus;
    volatile uint32_t step;      /**< the last barrier that all have reached */
    volatile uint32_t go;        /**< the starts are over */
    volatile long failed;        /**< taken by the first processor that finds a fault */
    volatile uint32_t told;      /**< the record below is complete */
    const char *name;
    uint32_t cpu, other;
    uint64_t want, got;
    int x2;
    uint64_t apic, tsc_ms;       /**< base of the registers; TSC ticks in 1 ms */
    uint32_t watchdog;           /**< count of the APIC timer for a halted wait */
    const IpFixtureSmp *with;
    volatile long long counter;  /**< raised by everybody with LOCK */
    uint64_t window;             /**< the linear address of the page that changes */
    volatile uint64_t *entry;    /**< its page table entry */
    uint64_t page[2];            /**< what it leads to in turn */
    volatile long answers;       /**< processors that have invalidated it */
    volatile uint32_t asked;     /**< the last round in which it was asked for through memory */
    volatile uint32_t changed;   /**< the last round in which all had */
    volatile uint32_t written;   /**< the first processor has changed an MTRR */
    volatile long readers;       /**< writers that have read the MTRRs */
    volatile uint32_t over;      /**< the loop beside the MTRR, or beside the restarts, can end */
    volatile uint32_t again;     /**< who comes through the start page now was restarted alone */
    volatile long overdue;       /**< a fixed message is: index of its target << 8 | vector. Nobody
                                  *   sends another one then */
    volatile uint32_t noted;     /**< the target has written the next two */
    uint32_t irr, isr;
} SgBoard;

#define SG_AT(type, field, at) _Static_assert(offsetof(type, field) == (at), #type "." #field " moved: ip_fixture_smp.asm")
SG_AT(SgBoard, blocks, 0);
SG_AT(SgBoard, strangers, 8);
SG_AT(SgBoard, index, 12);
SG_AT(SgCpu, top, 8);
SG_AT(SgCpu, gdtr, 16);
SG_AT(SgCpu, idtr, 32);
SG_AT(SgCpu, arrived, 48);

extern void sg_gates(void), sg_enter(void);
extern void sg_load(const uint8_t *gdtr, const uint8_t *idtr, uint64_t tss);
extern void sg_halt(const volatile uint32_t *count, uint32_t old);
extern void sg_halt_at(void), sg_halt_out(void);

enum {
    SgRounds = 1000,
    SgMessageMs = 2000,  /**< a message that takes longer is lost, a fixed one overdue */
    SgAgainMs = 10,      /**< start(): between two STARTUPs behind the first two */
    SgStartMs = 20000,   /**< start(): for all of them together. Not measured; a good start does not wait for it */
    SgEachUs = 50,       /**< check_restart(): the target gets one message in this time */
    SgBarrierMs = 10000, /**< longer: the one that misses a message names it first */
    SgSettleUs = 20      /**< for a message that must not come, and until a HLT is reached */
};
static SgBoard board;

static SgCpu *cpu_of(uint32_t index) { return (SgCpu *)(board.blocks + (uint64_t)index * SgCpuBytes); }

static void note_registers(const SgCpu *me); /* below: it needs apic_read() */

/* ---- a fault ---- */
/** Leave the record if there is none, and stop. A processor other than the first halts;
 * the first one waits for the record of whoever came before it. */
__declspec(noreturn) static void fail(const SgCpu *me, const char *name, uint32_t other, uint64_t want, uint64_t got)
{
    _disable();
    if (!_InterlockedCompareExchange(&board.failed, 1, 0)) {
        board.name = name;
        board.cpu = me->index;
        board.other = other;
        board.want = want;
        board.got = got;
        board.told = 1;
    }
    if (!me->index) {
        SgLine l;
        l.used = 0;
        while (!board.told) _mm_pause();
        note_registers(me);
        sg_text(&l, "SMP:FAIL:"); sg_text(&l, board.name); sg_field(&l, ":CPU=", board.cpu);
        sg_field(&l, ":OTHER=", board.other); sg_field(&l, ":WANT=", board.want); sg_field(&l, ":GOT=", board.got);
        if (board.noted) { sg_field(&l, ":IRR=", board.irr); sg_field(&l, ":ISR=", board.isr); }
        board.with->say(sg_end(&l));
        board.with->stop(board.name);
    }
    for (;;) { _disable(); __halt(); }
}

/* ---- time ---- */
static uint64_t since(uint64_t begin) { return __rdtsc() - begin; }
static void spin_us(uint64_t us)
{
    for (const uint64_t begin = __rdtsc(); since(begin) < us * board.tsc_ms / 1000;) _mm_pause();
}
/** One look of a wait: has somebody failed, or is the time over? */
static void patience(const SgCpu *me, uint64_t begin, uint64_t ms, const char *name, uint32_t other, uint64_t want,
                     uint64_t got)
{
    if (board.told || since(begin) > ms * board.tsc_ms) fail(me, name, other, want, got);
    note_registers(me);
    _mm_pause();
}

/* ---- the APIC ---- */
/** In xAPIC mode an aligned 32-bit MOV (p. 1125); else the MSR 800h + offset / 16 (p. 1151). */
static uint32_t apic_read(uint32_t offset)
{
    return board.x2 ? (uint32_t)__readmsr(0x800 + (offset >> 4)) : *(const volatile uint32_t *)(board.apic + offset);
}
static void apic_write(uint32_t offset, uint32_t value)
{
    if (board.x2) __writemsr(0x800 + (offset >> 4), value);
    else *(volatile uint32_t *)(board.apic + offset) = value;
}
/** The target of an overdue message writes down where it is, once: nobody else can read these
 * registers. Called in each wait and in each handler, for the loop that waits may not get to
 * run between the handlers. */
static void note_registers(const SgCpu *me)
{
    const uint32_t overdue = (uint32_t)board.overdue;
    if (!overdue || overdue >> 8 != me->index) return;
    const uint64_t flags = __readeflags();
    _disable();
    if (!board.noted) {
        board.irr = apic_read(sg_irr_at(overdue & 0xff));
        board.isr = apic_read(sg_isr_at(overdue & 0xff));
        board.noted = 1;
    }
    __writeeflags(flags);
}
/** Send one message. `to` does not count with SgAllButSelf. What was written before is
 * visible to the target: MFENCE (p. 1153). No handler sends, so the two halves of the ICR
 * stay together with interrupts on. */
static void send(SgCpu *me, uint32_t low, uint32_t to)
{
    const uint32_t id = low & SgAllButSelf ? 0 : board.id[to], type = low >> 8 & 7;
    if (type == 0 || type == 4) me->sent[type >> 2] += low & SgAllButSelf ? board.cpus - 1 : 1;
    _mm_mfence();
    if (board.x2) { __writemsr(0x830, (uint64_t)id << 32 | low); return; }
    apic_write(0x310, id << 24);
    apic_write(0x300, low);
    for (const uint64_t begin = __rdtsc(); apic_read(0x300) >> 12 & 1;)
        patience(me, begin, SgMessageMs, "SMP ICR BUSY", to, 0, low);
}
/** After an INIT the APIC takes no fixed messages and masks its timer (p. 1123). */
static void apic_enable(void)
{
    apic_write(0xf0, 0x100 | SgSpurious);
    apic_write(0x80, 0);
    apic_write(0x320, 0x10000 | SgTimer);
    apic_write(0x380, 0);
    apic_write(0x3e0, 0xa); /* divide by 128 (p. 1132) */
    apic_write(0x320, SgTimer); /* one-shot (p. 1130) */
}

static const uint64_t tag[2] = {UINT64_C(0x5ad0a11ce0000001), UINT64_C(0x5ad0b0b000000002)};
/** Let go of the translation of the window and say so.
 * @param form 0 asked by a message, 1 through memory. */
static void invalidate(SgCpu *me, unsigned form)
{
    if (*(const volatile uint64_t *)board.window == tag[board.changed & 1]) ++me->old_seen[form];
    if (!(HV_FAULT_GUEST == 3 && me->index == board.cpus - 1)) __invlpg((void *)board.window);
    _InterlockedIncrement(&board.answers);
}

void sg_trap(SgTrap *t)
{
    SgCpu *me = (SgCpu *)__readgsqword(0);
    const uint32_t vector = (uint32_t)t->vector;
    if (vector == 2) {
        ++me->nmis;
        if (t->rip >= (uint64_t)sg_halt && t->rip <= (uint64_t)sg_halt_at) t->rip = (uint64_t)sg_halt_out;
        return;
    }
    if (vector < 32) fail(me, "SMP TRAP", vector, t->rip, vector == 14 ? __readcr2() : t->error);
    if (vector == SgSpurious) return; /* no EOI for it */
    note_registers(me);
    if (vector - SgFirst < SgWindow) { ++me->got[vector - SgFirst]; ++me->total; }
    else if (vector == SgInvalidate) invalidate(me, 0);
    else if (vector == SgTimer) ++me->ticks;
    else ++me->foreign;
    apic_write(0xb0, 0);
}

/* ---- together ---- */
/** Everybody has reached this place. Interrupts stay as they are. */
static void barrier(SgCpu *me)
{
    const uint32_t step = me->step + 1;
    const uint64_t begin = __rdtsc();
    me->step = step;
    if (!me->index) {
        for (uint32_t i = 1; i < board.cpus; ++i)
            while (cpu_of(i)->step != step) patience(me, begin, SgBarrierMs, "SMP BARRIER", i, step, cpu_of(i)->step);
        board.step = step;
    } else {
        while (board.step != step) patience(me, begin, 2 * SgBarrierMs, "SMP BARRIER", 0, step, board.step);
    }
}
/** Something with a known result, for the registers of the interrupted code. */
static void compute(const SgCpu *me)
{
    uint64_t x = 1;
    for (volatile uint32_t i = 0; i < 16; ++i) x = x * 6364136223846793005u + 1442695040888963407u;
    if (x != UINT64_C(0xbffae0196a526891)) fail(me, "SMP COMPUTE", 0, UINT64_C(0xbffae0196a526891), x);
}

typedef enum { SgCompute, SgHalted, SgHeld, SgWays } SgWay;
static const char *const way_name[SgWays] = {"COMPUTE", "HALTED", "HELD"};

/** Wait until *count is `want`, halted between two looks or computing. Interrupts are off
 * before and after in the first case and stay as they are in the second.
 * @return 0 if it was not so within SgMessageMs. */
static int wait_count(SgCpu *me, int halted, const volatile uint32_t *count, uint32_t want)
{
    const uint64_t begin = __rdtsc();
    if (!halted) {
        while (*count != want) {
            compute(me);
            if (board.told) fail(me, "", 0, 0, 0);
            if (since(begin) > SgMessageMs * board.tsc_ms) return 0;
        }
        return 1;
    }
    const uint32_t ticks = me->ticks;
    apic_write(0x380, board.watchdog);
    for (uint32_t now; (now = *count) != want && me->ticks == ticks;) sg_halt(count, now);
    apic_write(0x380, 0);
    return me->ticks == ticks;
}

/** Each sender's messages against what it sent. A message too many can come late and is
 * then seen with the next call: the counts are never put back. */
static void compare(const SgCpu *me)
{
    for (uint32_t s = 0; s < SgWindow; ++s) {
        const char *why = sg_fixed_verdict(me->got[s], me->want[s]);
        if (why) fail(me, why, s, me->want[s], me->got[s]);
    }
}
static void expect(SgCpu *me, uint32_t sender)
{
    if (sender == me->index) return;
    ++me->want[sg_slot(sender)];
    ++me->wanted;
}
/** The fixed message `want` of this slot has not come to its target within SgMessageMs. The
 * highest pending vector is taken first (p. 1144), so a stream of others can hold it back
 * without an end. Therefore nobody sends from now on, and it gets the same time again: if it
 * comes, it was late, and if not, it is lost. One processor finds that out, the others wait
 * for its record.
 * @param me the target itself, or the sender. */
__declspec(noreturn) static void overdue(const SgCpu *me, const SgCpu *target, uint32_t slot, uint32_t want)
{
    const uint64_t begin = __rdtsc();
    if (!_InterlockedCompareExchange(&board.overdue, (long)(target->index << 8 | (SgFirst + slot)), 0)) {
        note_registers(me);
        if (me == target) _enable(); /* it may have waited halted */
        while (target->got[slot] < want && since(begin) <= SgMessageMs * board.tsc_ms) _mm_pause();
        const uint32_t got = target->got[slot];
        const char *why = sg_fixed_verdict(got, want);
        fail(me, why ? why : "SMP MESSAGE LATE", me == target ? slot : target->index, want, got);
    }
    for (;;) patience(me, begin, SgBarrierMs, "SMP BARRIER", target->index, want, target->got[slot]);
}
static void await_messages(SgCpu *me, int halted)
{
    if (wait_count(me, halted, &me->total, me->wanted)) return;
    for (uint32_t s = 0; s < SgWindow; ++s) if (me->got[s] < me->want[s]) overdue(me, me, s, me->want[s]);
    compare(me);
    fail(me, "SMP MESSAGE LATE", me->index, me->wanted, me->total); /* all came since that look */
}

/** One message to each of the others: to each by its ID, or to all but the sender. */
static void send_others(SgCpu *me, SgType type, int all, uint32_t vector, int drop)
{
    if (all) { send(me, sg_icr(type, 1, vector), 0); return; }
    for (uint32_t t = 0; t < board.cpus; ++t)
        if (t != me->index && !(drop && !t)) send(me, sg_icr(type, 0, vector), t);
}

/** All send at the same time, and with SgHeld nobody takes anything until all have sent. */
static void fixed_together(SgCpu *me, SgWay way, int all, uint32_t round)
{
    for (uint32_t w = 0; w < sg_windows(board.cpus); ++w) {
        const uint32_t before = me->total;
        const int drop = HV_FAULT_GUEST == 2 && way == SgCompute && round == SgRounds / 2 && me->index == 1;
        for (uint32_t s = w * SgWindow; s < board.cpus && sg_sends(s, w); ++s) expect(me, s);
        if (way == SgHeld) _disable();
        barrier(me);
        if (sg_sends(me->index, w)) send_others(me, SgFixed, all, SgFirst + sg_slot(me->index), drop);
        if (way == SgHeld) {
            barrier(me);
            spin_us(SgSettleUs);
            if (me->total != before) fail(me, "SMP MESSAGE NOT HELD", me->index, before, me->total);
            _enable();
        }
        await_messages(me, 0);
        barrier(me);
        compare(me);
    }
}

/** Wait until a processor has begun to wait in this turn, and long enough for its HLT. */
static void await_ready(SgCpu *me, uint32_t of)
{
    const SgCpu *c = cpu_of(of);
    for (const uint64_t begin = __rdtsc(); c->ready != me->turn;)
        patience(me, begin, SgBarrierMs, "SMP BARRIER", of, me->turn, c->ready);
}
static void await_others(SgCpu *me)
{
    for (uint32_t i = 0; i < board.cpus; ++i) if (i != me->index) await_ready(me, i);
    spin_us(SgSettleUs);
}

/** One after the other sends to all the others, which are halted, halts itself, and is
 * woken by their answers. */
static void fixed_halted(SgCpu *me, int all)
{
    for (uint32_t s = 0; s < board.cpus; ++s) {
        for (uint32_t w = 0; w < sg_windows(board.cpus); ++w) {
            ++me->turn;
            _disable();
            if (me->index == s) {
                await_others(me);
                for (uint32_t t = w * SgWindow; t < board.cpus && sg_sends(t, w); ++t) expect(me, t);
                send_others(me, SgFixed, all, SgFirst + sg_slot(s), 0);
                me->ready = me->turn;
                await_messages(me, 1);
            } else {
                expect(me, s);
                me->ready = me->turn;
                await_messages(me, 1);
                if (sg_sends(me->index, w)) {
                    await_ready(me, s);
                    spin_us(SgSettleUs);
                    send(me, sg_icr(SgFixed, 0, SgFirst + sg_slot(me->index)), s);
                }
            }
            _enable();
            barrier(me);
            compare(me);
        }
    }
}

static void await_nmi(SgCpu *me, SgWay way, uint32_t before, uint32_t sender)
{
    if (!wait_count(me, way == SgHalted, &me->nmis, before + 1))
        fail(me, me->nmis == before ? "SMP NMI LOST" : "SMP NMI TWICE", sender, before + 1, me->nmis);
}
/** One after the other sends an NMI to all the others, and one of them answers. Everybody
 * gets one in each turn, and none is under way when the next is sent: exactly one arrives,
 * whether the target computes, halts or holds interrupts back. */
static void nmi_turns(SgCpu *me, SgWay way, int all, uint32_t round)
{
    for (uint32_t s = 0; s < board.cpus; ++s) {
        const uint32_t answers = (s + 1 + round % (board.cpus - 1)) % board.cpus, before = me->nmis;
        ++me->turn;
        if (way != SgCompute) _disable();
        if (me->index == s) {
            await_others(me);
            send_others(me, SgNmi, all, 0, 0);
            me->ready = me->turn;
            await_nmi(me, way, before, answers);
        } else {
            me->ready = me->turn;
            await_nmi(me, way, before, s);
            if (me->index == answers) {
                await_ready(me, s);
                spin_us(SgSettleUs);
                send(me, sg_icr(SgNmi, 0, 0), s);
            }
        }
        _enable();
        barrier(me);
        if (me->nmis != before + 1) fail(me, "SMP NMI TWICE", s, before + 1, me->nmis);
    }
}
/** Everybody sends to all the others at once. One at least arrives in each round; the most
 * is counted from the first round on, because one of the last round can come in this one.
 * @param first the count of NMIs before the first round. */
static void nmi_together(SgCpu *me, uint32_t first, uint32_t round)
{
    const uint32_t before = me->nmis;
    barrier(me);
    send(me, sg_icr(SgNmi, 1, 0), 0);
    const uint64_t begin = __rdtsc();
    while (me->nmis == before) patience(me, begin, SgMessageMs, "SMP NMI LOST", me->index, before + 1, before);
    barrier(me);
    spin_us(round + 1 < SgRounds ? SgSettleUs : 1000); /* the last ones */
    const uint32_t sent = (round + 1) * (board.cpus - 1);
    const char *why = sg_nmi_verdict(me->nmis - first, sent);
    if (why) fail(me, why, me->index, sent, me->nmis - first);
    barrier(me);
}

/** The sums over all processors, taken while nothing is under way. */
typedef struct { uint64_t sent, arrived; } SgSum;
static SgSum sum_of(SgCpu *me, int nmi)
{
    SgSum sum = {0, 0};
    barrier(me);
    for (uint32_t i = 0; i < board.cpus; ++i) {
        const SgCpu *c = cpu_of(i);
        sum.sent += c->sent[nmi];
        sum.arrived += nmi ? c->nmis : c->total;
    }
    barrier(me);
    return sum;
}
/** One line with what was sent and what arrived since `before`. */
static void report(SgCpu *me, int nmi, const char *way, const char *form, SgSum before)
{
    const SgSum now = sum_of(me, nmi);
    if (me->index) return;
    SgLine l;
    l.used = 0;
    sg_text(&l, nmi ? "SMP:MESSAGE:NMI:" : "SMP:MESSAGE:FIXED:"); sg_text(&l, way); sg_text(&l, ":"); sg_text(&l, form);
    sg_field(&l, ":ROUNDS=", SgRounds); sg_field(&l, ":SENT=", now.sent - before.sent);
    sg_field(&l, ":ARRIVED=", now.arrived - before.arrived);
    board.with->say(sg_end(&l));
}

/** Messages between all processors: fixed and NMI, to each and to all but the sender, in
 * the three states of a target. */
static void check_messages(SgCpu *me)
{
    static const char *const form[2] = {"EACH", "ALL"};
    for (unsigned way = 0; way < SgWays; ++way)
        for (int all = 0; all < 2; ++all) {
            const SgSum before = sum_of(me, 0);
            for (uint32_t r = 0; r < SgRounds; ++r) {
                if (way == SgHalted) fixed_halted(me, all);
                else fixed_together(me, (SgWay)way, all, r);
            }
            report(me, 0, way_name[way], form[all], before);
        }
    for (unsigned way = 0; way < SgWays; ++way)
        for (int all = 0; all < 2; ++all) {
            const SgSum before = sum_of(me, 1);
            for (uint32_t r = 0; r < SgRounds; ++r) nmi_turns(me, (SgWay)way, all, r);
            report(me, 1, way_name[way], form[all], before);
        }
    const SgSum before = sum_of(me, 1);
    const uint32_t first = me->nmis;
    for (uint32_t r = 0; r < SgRounds; ++r) nmi_together(me, first, r);
    report(me, 1, "TOGETHER", "ALL", before);
}

/* ---- shared memory ---- */
enum { SgCounts = 100000 };

static void check_counter(SgCpu *me)
{
    barrier(me);
    for (uint32_t i = 0; i < SgCounts; ++i) _InterlockedIncrement64(&board.counter);
    barrier(me);
    const uint64_t want = (uint64_t)SgCounts * board.cpus;
    if ((uint64_t)board.counter != want) fail(me, "SMP COUNTER", me->index, want, (uint64_t)board.counter);
    if (me->index) return;
    SgLine l;
    l.used = 0;
    sg_text(&l, "SMP:SHARED:COUNTER"); sg_field(&l, ":WANT=", want); sg_field(&l, ":GOT=", (uint64_t)board.counter);
    board.with->say(sg_end(&l));
}

/** One processor after the other leads the window to the other page, invalidates its own
 * translation and asks the others to do the same: by a message to each, by one to all, and
 * through memory. Until a processor has invalidated it, either page is right (p. 624),
 * afterwards only the new one. The others read the window all the time, so that the old
 * translation is in use when they are asked. A processor may drop it by itself, and an
 * interrupt can be a reason to: through memory it is asked with interrupts off, and reads
 * the window right after its INVLPG. old_seen tells how often there was something to
 * invalidate; where it is 0 the check has shown nothing. */
static void check_page(SgCpu *me)
{
    const volatile uint64_t *window = (const volatile uint64_t *)board.window;
    for (uint32_t r = 0; r < SgRounds; ++r) {
        const uint32_t changer = r % board.cpus, form = r / board.cpus % 3;
        const uint64_t old = tag[r & 1], new = tag[~r & 1];
        uint64_t seen = *window;
        if (seen != old) fail(me, "SMP PAGE WRONG", changer, old, seen);
        ++me->turn;
        barrier(me);
        const uint64_t begin = __rdtsc();
        if (me->index == changer) {
            await_others(me);
            board.answers = 0;
            *board.entry = board.page[~r & 1] | 3;
            __invlpg((void *)board.window);
            if (form == 2) board.asked = r + 1;
            else send_others(me, SgFixed, form == 1, SgInvalidate, 0);
            while ((uint32_t)board.answers != board.cpus - 1)
                patience(me, begin, SgMessageMs, "SMP MESSAGE LOST", changer, board.cpus - 1, (uint64_t)board.answers);
            board.changed = r + 1;
        } else {
            if (form == 2) {
                _disable();
                seen = *window;
                me->ready = me->turn;
                for (uint32_t n = 1; board.asked != r + 1; ++n) {
                    seen = *window;
                    if (!(n & 0xfffff)) patience(me, begin, SgBarrierMs, "SMP BARRIER", changer, r + 1, board.asked);
                }
                invalidate(me, 1);
                seen = *window;
                _enable();
                if (seen != new) fail(me, seen == old ? "SMP OLD PAGE" : "SMP PAGE WRONG", changer, new, seen);
            }
            me->ready = me->turn;
            while (board.changed != r + 1) {
                seen = *window;
                if (seen != old && seen != new) fail(me, "SMP PAGE WRONG", changer, new, seen);
                patience(me, begin, SgBarrierMs, "SMP BARRIER", changer, r + 1, board.changed);
            }
        }
        seen = *window;
        if (seen != new) fail(me, seen == old ? "SMP OLD PAGE" : "SMP PAGE WRONG", changer, new, seen);
        barrier(me);
    }
    if (me->index) return;
    uint64_t old_seen[2] = {0, 0};
    for (uint32_t i = 0; i < board.cpus; ++i)
        for (unsigned f = 0; f < 2; ++f) old_seen[f] += cpu_of(i)->old_seen[f];
    SgLine l;
    l.used = 0;
    sg_text(&l, "SMP:SHARED:PAGE"); sg_field(&l, ":ROUNDS=", board.changed);
    sg_field(&l, ":OLDBYMESSAGE=", old_seen[0]); sg_field(&l, ":OLDBYMEMORY=", old_seen[1]);
    board.with->say(sg_end(&l));
}

/* ---- a memory type that changes ---- */
/** Every processor from `from` on goes on. */
static void all_beat(SgCpu *me, uint32_t from, const char *name)
{
    for (uint32_t i = from; i < board.cpus; ++i) {
        const uint32_t before = cpu_of(i)->beat;
        for (const uint64_t begin = __rdtsc(); cpu_of(i)->beat == before;) patience(me, begin, SgMessageMs, name, i, 1, 0);
    }
}

/** What this processor's MTRRs say, but for the fixed ones and TOP_MEM2: IpFixtureSmp.memory. */
static void mtrr_read(StockMtrr *m)
{
    int r[4];
    __cpuid(r, (int)0x80000008u);
    const uint64_t type = __readmsr(0x2ff), pairs = __readmsr(0xfe) & 0xff;
    m->phys_bits = (UINT8)r[0];
    m->enabled = (BOOLEAN)(type >> 11 & 1);
    m->fixed_enabled = 0;
    m->default_type = (UINT8)type;
    m->tom2 = 0;
    m->count = pairs < STOCK_MTRR_MAX_VARIABLE ? (UINT32)pairs : STOCK_MTRR_MAX_VARIABLE;
    for (UINT32 i = 0; i < m->count; ++i) {
        m->base[i] = __readmsr(0x200 + 2 * i);
        m->mask[i] = __readmsr(0x201 + 2 * i);
    }
}
static void msr_write(const SgCpu *me, uint32_t msr, uint64_t value)
{
    __writemsr(msr, value);
    const uint64_t got = __readmsr(msr);
    if (got != value) fail(me, "SMP MTRR VALUE", msr, value, got);
}
/** After a WBINVD. The caller does not touch the page while the pair is valid, so CR0.CD stays
 * clear: it has to be the same on all processors (p. 691). The pair is not valid while its
 * base changes. */
static void mtrr_write(const SgCpu *me, uint32_t pair, uint64_t base, uint64_t mask)
{
    msr_write(me, 0x201 + 2 * pair, 0);
    msr_write(me, 0x200 + 2 * pair, base);
    msr_write(me, 0x201 + 2 * pair, mask);
    __writecr3(__readcr3());
}

/** A processor's own word in the pages before, in and behind the border. */
static volatile uint64_t *word_at(uint32_t region, unsigned page, uint32_t index)
{
    return (volatile uint64_t *)(sg_region_at(board.with->memory, board.cpus, region) + SgBorder - 0x1000 + page * 0x1000 + 8 * index);
}
/** Raise the own words and look at those of the next processor, which only ever rise. The
 * words share cache lines. No instruction of this loop is one that a hypervisor needs to
 * intercept, and interrupts are off: only an NMI reaches it.
 * @param regions they are used in turn, from `first`. */
static void work_beside(SgCpu *me, uint32_t first, uint32_t regions)
{
    uint64_t own[SgRegions], next[SgRegions][3];
    const uint32_t beside = me->index + 1 < board.cpus ? me->index + 1 : 1;
    for (uint32_t i = 0; i < regions; ++i) {
        own[i] = *word_at(first + i, 0, me->index);
        for (unsigned p = 0; p < 3; ++p) next[i][p] = *word_at(first + i, p, beside);
    }
    me->gap = 0;
    _disable();
    const uint64_t begin = __rdtsc();
    uint64_t last = begin;
    for (uint32_t turn = 0; !board.over; ++turn) {
        const uint32_t i = turn % regions;
        if (HV_FAULT_GUEST == 4 && board.written && me->index == board.cpus - 1) for (;;) __halt();
        for (unsigned p = 0; p < 3; ++p) {
            volatile uint64_t *word = word_at(first + i, p, me->index);
            const uint64_t mine = *word, seen = *word_at(first + i, p, beside);
            if (mine != own[i]) fail(me, "SMP MTRR MEMORY", p, own[i], mine);
            if (seen < next[i][p]) fail(me, "SMP MTRR MEMORY", p, next[i][p], seen);
            *word = own[i] + 1;
            next[i][p] = seen;
        }
        ++own[i];
        ++me->beat;
        const uint64_t now = __rdtsc();
        if (now - last > me->gap) me->gap = now - last;
        last = now;
        patience(me, begin, 2 * SgBarrierMs, "SMP BARRIER", 0, 1, 0);
    }
    _enable();
}

/** The first processor makes one page WT while all the others work in it and on both sides
 * of it, for more than 2 s without anything that a hypervisor could wait for. Beneath one
 * that maps the region by one leaf the leaf has to be split (p. 690), and all the others
 * have to let go of it first: one that is not made to stops the first processor, whose
 * writes do not come back then. An old translation of the leaf is not seen here: it leads
 * to the same memory, with an undefined type. */
static void check_split(SgCpu *me)
{
    enum { Ms = 2500 };
    barrier(me);
    if (me->index) {
        work_beside(me, 0, 1);
        barrier(me);
        return;
    }
    StockMtrr m;
    uint32_t pair = 0;
    uint64_t base = 0, mask = 0, gap = 0;
    mtrr_read(&m);
    const char *why = sg_mtrr_choose(&m, sg_region_at(board.with->memory, board.cpus, 0), 0, &pair, &base, &mask);
    if (why) fail(me, why, 0, 0, m.count);
    all_beat(me, 1, "SMP MTRR STUCK");
    const uint64_t begin = __rdtsc();
    __wbinvd();
    mtrr_write(me, pair, base, mask);
    const uint64_t took = since(begin);
    board.written = 1;
    spin_us(1000);
    all_beat(me, 1, "SMP MTRR STUCK");
    while (since(begin) < Ms * board.tsc_ms) patience(me, begin, SgBarrierMs, "SMP BARRIER", 0, 0, 0);
    __wbinvd();
    mtrr_write(me, pair, m.base[pair], m.mask[pair]);
    all_beat(me, 1, "SMP MTRR STUCK");
    board.over = 1;
    barrier(me);
    board.over = 0;
    for (uint32_t i = 1; i < board.cpus; ++i) if (cpu_of(i)->gap > gap) gap = cpu_of(i)->gap;
    SgLine l;
    l.used = 0;
    sg_text(&l, "SMP:MTRR:SPLIT"); sg_field(&l, ":MS=", Ms); sg_field(&l, ":PAIR=", pair); sg_field(&l, ":BASE=", base);
    sg_field(&l, ":TOOK=", took); sg_field(&l, ":GAP=", gap);
    board.with->say(sg_end(&l));
}

/** The first two processors meet; the rest does not come here, so it is no barrier(). The
 * other one can be one turn ahead when this one looks. */
static void meet(SgCpu *me)
{
    const SgCpu *twin = cpu_of(me->index ^ 1);
    const uint32_t turn = ++me->turn;
    for (const uint64_t begin = __rdtsc(); twin->turn != turn && twin->turn != turn + 1;)
        patience(me, begin, SgMessageMs, "SMP MTRR STUCK", twin->index, turn, twin->turn);
}
/** The first two processors write a pair each at the same time, for a page in a region of
 * their own, while the rest works in all these regions. The pairs are different ones, because
 * the two can be threads of a core, which can share the registers. Two that make each other
 * wait for ever are seen only from outside: neither can print. */
static void check_two_writers(SgCpu *me)
{
    enum { Rounds = 100 };
    barrier(me);
    if (me->index > 1) {
        work_beside(me, 1, 2 * SgFresh);
        barrier(me);
        return;
    }
    StockMtrr m;
    mtrr_read(&m);
    _InterlockedIncrement(&board.readers); /* neither writes before both have read */
    for (const uint64_t begin = __rdtsc(); board.readers != 2;)
        patience(me, begin, SgBarrierMs, "SMP BARRIER", me->index ^ 1, 2, (uint64_t)board.readers);
    for (uint32_t r = 0; r < Rounds; ++r) {
        const uint32_t region = 1 + 2 * (r % SgFresh) + me->index;
        uint32_t pair = 0;
        uint64_t base = 0, mask = 0;
        const char *why = sg_mtrr_choose(&m, sg_region_at(board.with->memory, board.cpus, region), me->index, &pair, &base, &mask);
        if (why) fail(me, why, region, 0, m.count);
        if (HV_FAULT_GUEST == 5 && me->index && r == Rounds / 2) for (;;) { _disable(); __halt(); }
        for (unsigned back = 0; back < 2; ++back) {
            __wbinvd(); /* before they meet: it takes long, and the writes are to coincide */
            meet(me);
            mtrr_write(me, pair, back ? m.base[pair] : base, back ? m.mask[pair] : mask);
        }
    }
    meet(me);
    if (me->index) {
        barrier(me);
        return;
    }
    all_beat(me, 2, "SMP MTRR STUCK");
    board.over = 1;
    barrier(me);
    board.over = 0;
    uint64_t gap = 0;
    for (uint32_t i = 2; i < board.cpus; ++i) if (cpu_of(i)->gap > gap) gap = cpu_of(i)->gap;
    SgLine l;
    l.used = 0;
    sg_text(&l, "SMP:MTRR:TWO WRITERS"); sg_field(&l, ":ROUNDS=", Rounds); sg_field(&l, ":BESIDE=", board.cpus - 2);
    sg_field(&l, ":GAP=", gap);
    board.with->say(sg_end(&l));
}

/** What every processor does once all of them run. */
static void run(SgCpu *me)
{
    barrier(me);
    check_messages(me);
    check_counter(me);
    check_page(me);
    check_split(me);
    check_two_writers(me);
    barrier(me);
}

/* ---- the end ---- */
/** An INIT to all the others while they compute, and from then on none of them runs. */
static void check_end(SgCpu *me)
{
    all_beat(me, 1, "SMP NOT RUNNING");
    send(me, sg_icr(SgInit, 1, 0), 0);
    spin_us(10000);
    for (uint32_t i = 1; i < board.cpus; ++i) cpu_of(i)->want[0] = cpu_of(i)->beat; /* its owner is gone */
    spin_us(100000);
    for (uint32_t i = 1; i < board.cpus; ++i)
        if (cpu_of(i)->beat != cpu_of(i)->want[0]) fail(me, "SMP NOT SILENT", i, cpu_of(i)->want[0], cpu_of(i)->beat);
    SgLine l;
    l.used = 0;
    sg_text(&l, "SMP:END"); sg_field(&l, ":SILENT=", board.cpus - 1);
    board.with->say(sg_end(&l));
}

/* ---- the start ---- */
static void check_restart(SgCpu *me); /* below: it needs start() */
/** The C side of sg_enter, on the processor's own stack and tables. */
void sg_main(SgCpu *me)
{
    __writemsr(0xc0000101u, (uint64_t)me); /* GS.Base (p. 1221) */
    apic_enable();
    _enable();
    me->here = 1;
    while (!board.go) _mm_pause(); /* or until the next INIT; the first processor has the clock */
    if (board.again) {
        while (!board.over) ++me->beat; /* or until the next INIT */
        barrier(me);
    } else {
        run(me);
        check_restart(me);
    }
    for (;;) ++me->beat; /* until the INIT of check_end() */
}

/** Lead the window through a free entry of the first table to three tables of our own.
 * @return that entry, which was not present; NULL if none is free. */
static volatile uint64_t *open_window(void)
{
    volatile uint64_t *top = (volatile uint64_t *)(__readcr3() & UINT64_C(0x000ffffffffff000));
    const uint64_t at = sg_cpu_at(board.with->memory, board.cpus);
    uint32_t slot = 1;
    while (slot < 256 && top[slot] & 1) ++slot;
    if (slot == 256) return 0;
    board.page[0] = at + 0x3000;
    board.page[1] = at + 0x4000;
    *(volatile uint64_t *)board.page[0] = tag[0];
    *(volatile uint64_t *)board.page[1] = tag[1];
    *(volatile uint64_t *)at = (at + 0x1000) | 3;
    *(volatile uint64_t *)(at + 0x1000) = (at + 0x2000) | 3;
    board.entry = (volatile uint64_t *)(at + 0x2000);
    *board.entry = board.page[0] | 3;
    top[slot] = at | 3;
    board.window = (uint64_t)slot << 39;
    return &top[slot];
}

/** The tables of a processor, before it is started: LTR has marked its TSS busy. */
static void prepare(uint32_t index, const uint64_t *idt)
{
    SgCpu *c = cpu_of(index);
    const uint64_t at = (uint64_t)c, ist[IpIstCount] = {at + 2 * SgIstBytes, at + 3 * SgIstBytes, at + 4 * SgIstBytes};
    c->self = c;
    c->index = index;
    c->top = at + SgCpuBytes;
    c->here = 0;
    ip_tss_build(c->tss, ist);
    ip_gdt_build(c->gdt, (uint64_t)c->tss);
    c->gdtr[0] = IpGdtBytes - 1; c->gdtr[1] = 0; ip_put64(c->gdtr + 2, (uint64_t)c->gdt);
    c->idtr[0] = 0xff; c->idtr[1] = 0x0f; ip_put64(c->idtr + 2, (uint64_t)idt);
}

/** How the others are started. */
typedef enum {
    SgOneByOne, /**< one, and the next when it runs */
    SgAtOnce,   /**< each by its ID, without a wait between them */
    SgToAll,    /**< one message for all: they are on the start page together */
    SgStarts
} SgStart;
static void start_one(SgCpu *me, SgType type, SgStart how, uint32_t i, uint32_t vector)
{
    if (HV_FAULT_GUEST == 1 && type == SgStartup && i == board.cpus - 1) return;
    if (how == SgToAll && i > 1) return; /* the message for 1 was for all */
    send(me, sg_icr(type, how == SgToAll, vector), i);
}
/** INIT, 10 ms, STARTUP, 200 us, STARTUP (MP p. 77) for the processors `from` to `to`. Each
 * has to come through the start page once: a STARTUP counts "only one time after RESET or
 * after an INIT" (MP p. 79). Both can be lost (HV:IP:LEAVE in ip_host.h), so one that is not here gets
 * another every SgAgainMs, by its ID, and a line says so. */
static void start(SgCpu *me, SgStart how, uint32_t from, uint32_t to, uint32_t times, const uint64_t *idt)
{
    const uint32_t vector = ip_start_vector(board.with->start_page);
    for (uint32_t i = from; i < to; ++i) start_one(me, SgInit, how, i, 0);
    spin_us(10000);
    for (uint32_t i = from; i < to; ++i) prepare(i, idt);
    for (unsigned n = 0; n < 2; ++n) {
        for (uint32_t i = from; i < to; ++i) start_one(me, SgStartup, how, i, vector);
        spin_us(200);
    }
    const uint64_t begin = __rdtsc();
    for (uint32_t i = from; i < to; ++i) {
        uint32_t again = 0;
        for (uint64_t sent = __rdtsc(); !cpu_of(i)->here;) {
            patience(me, begin, SgStartMs, "SMP NOT STARTED", i, times, cpu_of(i)->arrived);
            if (since(sent) < SgAgainMs * board.tsc_ms) continue;
            start_one(me, SgStartup, SgOneByOne, i, vector);
            sent = __rdtsc();
            ++again;
        }
        if (!again) continue;
        SgLine l;
        l.used = 0;
        sg_text(&l, "SMP:STARTUP:AGAIN"); sg_field(&l, ":CPU=", i); sg_field(&l, ":TIMES=", again);
        board.with->say(sg_end(&l));
    }
    spin_us(1000);
    for (uint32_t i = from; i < to; ++i)
        if (cpu_of(i)->arrived != times) fail(me, "SMP STARTED TWICE", i, times, cpu_of(i)->arrived);
    if (board.strangers) fail(me, "SMP STRANGER", 0, 0, board.strangers);
}
static void start_all(SgCpu *me, const uint64_t *idt)
{
    static const char *const name[SgStarts] = {"ONE BY ONE", "AT ONCE", "TO ALL"};
    for (uint32_t how = 0; how < SgStarts; ++how) {
        SgLine l;
        l.used = 0;
        if (how == SgOneByOne) for (uint32_t i = 1; i < board.cpus; ++i) start(me, SgOneByOne, i, i + 1, 1, idt);
        else start(me, (SgStart)how, 1, board.cpus, how + 1, idt);
        sg_text(&l, "SMP:START:"); sg_text(&l, name[how]); sg_field(&l, ":PROCESSORS=", board.cpus - 1);
        board.with->say(sg_end(&l));
    }
}

/** The first processor restarts the last one again and again, while those in between send it
 * messages, each the next one when the last has arrived and a pause is over. Without the pause
 * six senders filled the first one's time in trial 438 (VMware nested SVM, eight processors):
 * a restart took 4 to 20 s, and the lowest vector came to its bound. HV_IP_STARVE is that way of
 * sending. First with the waits of MP p. 77; start() says so if the target was not here 10 ms behind the second STARTUP. Then with none
 * between the INIT and a single STARTUP: nothing promises that this works, so it is counted
 * only, and a processor that did not come is started with the waits. */
static void check_restart(SgCpu *me)
{
    enum { Restarts = 20 };
    const uint32_t last = board.cpus - 1;
    barrier(me);
    if (me->index == last) for (;;) ++me->beat; /* until the INIT; it comes back through sg_main() */
    SgCpu *first = cpu_of(0), *target = cpu_of(last);
    if (me->index) {
        const uint32_t slot = sg_slot(me->index);
        while (!board.over && !board.overdue) {
            if (me->index >= SgWindow) { _mm_pause(); continue; } /* a vector for one sender only */
            const uint32_t want = first->got[slot] + 1;
            send(me, sg_icr(SgFixed, 0, SgFirst + slot), 0);
            for (const uint64_t begin = __rdtsc(); first->got[slot] != want; _mm_pause()) {
                if (board.told) fail(me, "", 0, 0, 0);
                if (since(begin) > SgMessageMs * board.tsc_ms) overdue(me, first, slot, want);
            }
            if (!HV_IP_STARVE) spin_us((uint64_t)SgEachUs * board.cpus);
        }
        barrier(me);
        return;
    }
    const uint64_t *idt = (const uint64_t *)board.with->memory;
    const uint32_t before = me->total, vector = ip_start_vector(board.with->start_page);
    uint32_t quick = 0;
    board.again = 1;
    for (unsigned n = 0; n < Restarts; ++n) {
        all_beat(me, last, "SMP NOT RUNNING");
        start(me, SgOneByOne, last, board.cpus, target->arrived + 1, idt);
    }
    for (unsigned n = 0; n < Restarts; ++n) {
        all_beat(me, last, "SMP NOT RUNNING");
        const uint32_t times = target->arrived + 1;
        prepare(last, idt); /* the same tables again; nothing interrupts it now */
        start_one(me, SgInit, SgOneByOne, last, 0);
        start_one(me, SgStartup, SgOneByOne, last, vector);
        spin_us(100000);
        if (target->here) ++quick;
        else start(me, SgOneByOne, last, board.cpus, times, idt);
    }
    all_beat(me, last, "SMP NOT RUNNING");
    board.over = 1;
    barrier(me);
    SgLine l;
    l.used = 0;
    sg_text(&l, "SMP:RESTART:BESIDE MESSAGES"); sg_field(&l, ":TIMES=", Restarts);
    sg_field(&l, ":MESSAGES=", me->total - before); sg_field(&l, ":WITHOUT WAIT=", quick);
    board.with->say(sg_end(&l));
}

/** The TSC and the APIC timer against the PM timer, over 50 ms. */
static void measure(void)
{
    const IpPmTimer *timer = &board.with->timer;
    const uint32_t begin = ip_pm_read(timer);
    const uint64_t tsc = __rdtsc();
    uint32_t went;
    apic_write(0x380, 0xffffffffu);
    do went = (ip_pm_read(timer) - begin) & (uint32_t)IP_PM_MASK; while (went < 50 * IP_PM_HZ / 1000);
    const uint64_t ticks = since(tsc), count = 0xffffffffu - apic_read(0x390);
    apic_write(0x380, 0);
    board.tsc_ms = ticks * IP_PM_HZ / (went * UINT64_C(1000));
    const uint64_t watchdog = count * IP_PM_HZ / (went * UINT64_C(1000)) * SgMessageMs;
    board.watchdog = watchdog > 0xffffffffu ? 0xffffffffu : (uint32_t)watchdog;
}

void ip_fixture_smp(const IpFixtureSmp *with)
{
    int r[4];
    uint8_t gdtr[16], idtr[16];
    uint64_t *idt = (uint64_t *)with->memory;
    SgLine l;
    l.used = 0;
    __stosb((unsigned char *)&board, 0, sizeof board);
    board.with = with;
    board.cpus = with->cpus;
    __cpuid(r, 1);
    if (!sg_number(with->ids, with->cpus, (uint32_t)r[1] >> 24, board.index, board.id) || with->memory & 0xfff ||
        with->memory_bytes < sg_memory_bytes(with->cpus) || with->memory < 0x100000 ||
        (with->memory + with->memory_bytes) >> 32 ||
        ip_start_build((uint8_t *)with->start_page, with->start_page, __readcr3(), (uint64_t)sg_enter, (uint64_t)&board))
        with->stop("SMP PARAMETERS");
    __stosb((unsigned char *)with->memory, 0, sg_memory_bytes(with->cpus));
    board.blocks = sg_cpu_at(with->memory, 0);
    volatile uint64_t *slot = open_window();
    if (!slot) with->stop("SMP PARAMETERS");
    const uint64_t base = __readmsr(0x1b);
    if (!(base >> 11 & 1)) with->stop("SMP APIC OFF");
    board.x2 = base >> 10 & 1;
    board.apic = base & UINT64_C(0x000ffffffffff000);
    ip_idt_build(idt, (uint64_t)sg_gates, 16);

    SgCpu *me = cpu_of(0);
    const uint64_t gs = __readmsr(0xc0000101u);
    prepare(0, idt);
    _sgdt(gdtr);
    __sidt(idtr);
    __writemsr(0xc0000101u, (uint64_t)me);
    sg_load(me->gdtr, me->idtr, IpSelTss);
    apic_enable();
    measure();
    _enable(); /* what the firmware left pending comes now */
    spin_us(5000);
    sg_text(&l, "SMP:BEGIN"); sg_field(&l, ":PROCESSORS=", board.cpus); sg_field(&l, ":X2APIC=", (uint64_t)board.x2);
    sg_field(&l, ":TSCPERMS=", board.tsc_ms); sg_field(&l, ":FOREIGN=", me->foreign);
    with->say(sg_end(&l));
    if (board.cpus > 1) {
        start_all(me, idt);
        __stosd((unsigned long *)me->got, 0, SgWindow); /* a vector of the firmware may be one of these */
        me->total = me->nmis = me->foreign = 0;
        board.go = 1;
        run(me);
        check_restart(me);
        check_end(me);
    }
    _disable();
    *slot = 0;
    __invlpg((void *)board.window);
    apic_write(0x320, 0x10000 | SgTimer);
    uint64_t foreign = 0;
    for (uint32_t i = 0; i < board.cpus; ++i) foreign += cpu_of(i)->foreign;
    l.used = 0;
    sg_text(&l, "SMP:PASS"); sg_field(&l, ":PROCESSORS=", board.cpus); sg_field(&l, ":FOREIGN=", foreign);
    with->say(sg_end(&l));
    sg_load(gdtr, idtr, 0);
    __writemsr(0xc0000101u, gs);
}
