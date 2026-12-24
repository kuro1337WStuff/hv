/** @file Host check of the hypervisor's own clock (firmware/ip_clock.h). The
 * header runs as it is; the machine under it is played here: a TSC and a PM timer
 * that follow one simulated time, what a reading costs, and moments at which the
 * processor is held up, as by an SMI. The true rate is known, so every accepted
 * measurement is held against it and against the error it claims.
 *
 *  - the FADT: both address fields, every refusal;
 *  - rates from 11 MHz to 6 GHz, both widths, right and wrong in the table, wraps
 *    of the timer and of the TSC in the measurement, thousands of holds;
 *  - two simpler measurements on two of these machines, which they get wrong: the
 *    machines are hard enough to tell;
 *  - every refusal, each at a machine that differs in one thing;
 *  - ticks and units over the whole range, against 128-bit products;
 *  - deadlines, across a wrap too; the wait loop of stock_smp_wait.h, whose budget
 *    a plain reading would use up early;
 *  - two processors on two fibers: bounds around the true difference, each
 *    refusal of the join, and joins in which the processors change places inside
 *    the readings, so that the order of what one writes and the other reads shows.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_clock_test.c */
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
/* windows.h is not needed for four functions. */
__declspec(dllimport) void *__stdcall ConvertThreadToFiber(void *parameter);
__declspec(dllimport) void *__stdcall CreateFiber(size_t stack, void (__stdcall *entry)(void *), void *parameter);
__declspec(dllimport) void __stdcall DeleteFiber(void *fiber);
__declspec(dllimport) void __stdcall SwitchToFiber(void *fiber);

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)

/* ---- the machine; times in picoseconds ---- */
#define SECOND UINT64_C(1000000000000)
#define MS (SECOND / 1000)
#define US (SECOND / 1000000)
#define NS (SECOND / 1000000000)
#define PM_TRUE UINT64_C(3579545)
enum { Holds = 4096 };
static struct {
    uint64_t now;
    uint64_t hz, tsc0;               /* the TSC's rate and its value at time 0 */
    uint64_t grain;                  /* nonzero: the TSC moves in steps of this many ticks */
    uint64_t pm0, phase;             /* the count at time 0, and how long it has stood */
    unsigned bits;                   /* bits of the timer; the others read 0 */
    uint64_t tsc_cost, pm_cost;      /* time of one reading */
    int steady;                      /* the register is read in the middle of the access, else anywhere in it */
    uint64_t pm_stops, tsc_stops;    /* 0: never */
    uint64_t back_at, back;          /* from then on the TSC is this much lower */
    uint64_t hold_at[Holds], hold[Holds];
    unsigned holds, next;
    int top, invariant[2], ordered;
    uint64_t skew[2];                /* added to the TSC of each processor */
    unsigned cpu;                    /* which one runs */
} m;

static uint64_t seed = UINT64_C(0x9e3779b97f4a7c15);
static uint64_t next_random(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; }

/* t * rate / 1e12, for any t of these runs. */
static uint64_t counted(uint64_t t, uint64_t rate)
{
    uint64_t high, rest;
    const uint64_t low = _umul128(t, rate, &high);
    return _udiv128(high, low, SECOND, &rest);
}
static void *side[2];           /* the fibers of the two processors; none: one processor alone */
static int interleave;          /* the processors change places inside a reading */
/* Now and then, the other processor goes on first. */
static void overtaken(void)
{
    if (!interleave || !side[1] || next_random() % 4) return;
    m.cpu ^= 1;
    SwitchToFiber(side[m.cpu]);
}
static void advance(uint64_t time)
{
    m.now += time;
    while (m.next < m.holds && m.now >= m.hold_at[m.next]) m.now += m.hold[m.next++];
}
static uint64_t machine_tsc(void)
{
    overtaken();
    advance(m.tsc_cost);
    const uint64_t t = m.tsc_stops && m.now > m.tsc_stops ? m.tsc_stops : m.now;
    const uint64_t ticks = counted(t, m.hz);
    return m.tsc0 + ticks - (m.grain ? ticks % m.grain : 0) + m.skew[m.cpu] - (m.back && m.now >= m.back_at ? m.back : 0);
}
static unsigned long pm_reads;
static uint32_t machine_pm(void)
{
    const uint64_t first = m.steady ? m.pm_cost / 2 : next_random() % m.pm_cost;
    advance(first);
    ++pm_reads;
    const uint64_t t = m.pm_stops && m.now > m.pm_stops ? m.pm_stops : m.now;
    const uint64_t count = m.pm0 + counted(t + m.phase, PM_TRUE);
    advance(m.pm_cost - first);
    return (uint32_t)(count & ((UINT64_C(1) << m.bits) - 1));
}
static void machine_cpuid(int r[4], unsigned leaf)
{
    overtaken();
    r[0] = r[1] = r[2] = r[3] = -1; /* a bit that is read by mistake is set */
    if (leaf == 0x80000000u) r[0] = m.top;
    else if (leaf == 0x80000007u) r[3] = m.invariant[m.cpu] ? -1 : ~(1 << 8);
    else if (leaf == 0x80000021u) r[0] = m.ordered ? -1 : ~(1 << 2);
}
static uint64_t message = 100 * NS;
/* A processor that waits lets the other one run. */
static void machine_pause(void)
{
    advance(message);
    if (!side[1]) return;
    m.cpu ^= 1;
    SwitchToFiber(side[m.cpu]);
}
#define IP_CLOCK_TSC() machine_tsc()
#define IP_CLOCK_PM(timer) ((void)(timer), machine_pm())
#define IP_CLOCK_CPUID(regs, leaf) machine_cpuid((regs), (unsigned)(leaf))
#define _mm_pause() machine_pause()
#include "../../firmware/ip_clock.h"
#include "../../firmware/stock_smp_wait.h"

/* 3.7 GHz, a timer of 24 bits, readings as on a real port, nobody interferes. */
static void machine(void)
{
    memset(&m, 0, sizeof m);
    m.hz = UINT64_C(3700012345); m.tsc0 = UINT64_C(123456789012);
    m.pm0 = 1000; m.phase = 100 * NS; m.bits = 24;
    m.tsc_cost = 10 * NS; m.pm_cost = 700 * NS;
    m.top = (int)0x80000026u; m.invariant[0] = m.invariant[1] = m.ordered = 1;
}
static const IpPmTimer port = { 0x808, 0, 24 };
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

/** A refusal by this name that leaves the clock alone. */
static int refused(const char *name)
{
    IpClock clock, before;
    memset(&clock, 0x5a, sizeof clock);
    before = clock;
    const char *stop = ip_clock_measure(&port, &clock);
    if (!is(stop, name)) { fprintf(stderr, "%s instead of %s\n", stop ? stop : "accepted", name); return 0; }
    return !memcmp(&clock, &before, sizeof clock);
}
/** Is the true rate within the error that the clock claims? */
static int true_rate(uint64_t hz, uint64_t error_ppb)
{
    const uint64_t off = hz > m.hz ? hz - m.hz : m.hz - hz;
    return off <= UINT64_C(10000000000) && off * 1000000000u <= error_ppb * hz;
}
/** Accepted, true, and in the time the header promises beside the holds. */
static int accepted(IpClock *clock)
{
    uint64_t held = 0;
    const uint64_t from = m.now;
    const char *stop = ip_clock_measure(&port, clock);
    if (stop) { fprintf(stderr, "refused: %s\n", stop); return 0; }
    for (unsigned i = 0; i < m.next; ++i) held += m.hold[i];
    return clock->error_ppb <= IP_CLOCK_MOST_PPB && true_rate(clock->hz, clock->error_ppb) &&
           m.now - from >= SECOND / 4 - MS && m.now - from <= held + 2 * SECOND + SECOND / 10;
}

/* ---- the FADT ---- */
static uint8_t fadt[276];
static void put(unsigned at, uint64_t value, unsigned bytes) { for (unsigned i = 0; i < bytes; ++i) fadt[at + i] = (uint8_t)(value >> 8 * i); }
static void sum(uint32_t len) { uint8_t s = 0; fadt[9] = 0; for (uint32_t i = 0; i < len; ++i) s = (uint8_t)(s + fadt[i]); fadt[9] = (uint8_t)(0u - s); }
/* Port 808h in the 32-bit field, `address` in `space` in the 64-bit one. */
static void table(uint32_t len, uint32_t flags, uint8_t space, uint64_t address)
{
    memset(fadt, 0, sizeof fadt);
    memcpy(fadt, "FACP", 4); put(4, len, 4); put(76, 0x808, 4); fadt[91] = 4; put(112, flags, 4);
    if (len >= 220) { fadt[208] = space; fadt[209] = 32; fadt[211] = 3; put(212, address, 8); }
    sum(len);
}
static int finds(uint64_t address, int memory, int bits)
{
    IpPmTimer t;
    memset(&t, 0x5a, sizeof t);
    return !ip_pm_timer_from_fadt(fadt, sizeof fadt, &t) && t.address == address && t.memory == memory && t.bits == bits;
}
static int finds_none(const char *name, uint32_t bytes)
{
    IpPmTimer t, before;
    memset(&t, 0x5a, sizeof t); before = t;
    return is(ip_pm_timer_from_fadt(fadt, bytes, &t), name) && !memcmp(&t, &before, sizeof t);
}
static int check_fadt(void)
{
    enum { Wide = 1 << 8, Reduced = 1 << 20 };
    table(276, 0, 1, 0x408);                   CHECK(finds(0x408, 0, 24)); /* the 64-bit field first */
    table(276, Wide, 1, 0x408);                CHECK(finds(0x408, 0, 32));
    table(276, ~(uint32_t)(Wide | Reduced), 1, 0x408); CHECK(finds(0x408, 0, 24));
    table(276, 0, 0, UINT64_C(0xfed80808));    CHECK(finds(UINT64_C(0xfed80808), 1, 24));
    table(276, 0, 0, UINT64_C(0x1fed80808));   CHECK(finds(UINT64_C(0x1fed80808), 1, 24));
    table(276, 0, 1, 0);                       CHECK(finds(0x808, 0, 24)); /* zero, or of no use: the 32-bit field */
    table(276, 0, 0, 0);                       CHECK(finds(0x808, 0, 24));
    table(276, 0, 2, 0x408);                   CHECK(finds(0x808, 0, 24)); /* PCI configuration space */
    table(276, 0, 1, 0xfffd);                  CHECK(finds(0x808, 0, 24)); /* no 32-bit read fits */
    table(276, 0, 1, 0xfffc);                  CHECK(finds(0xfffc, 0, 24));
    table(116, Wide, 0, 0);                    CHECK(finds(0x808, 0, 32)); /* ACPI 1.0 */
    table(219, 0, 1, 0); fadt[208] = 1; put(212, 0x408, 7); sum(219); CHECK(finds(0x808, 0, 24)); /* ends inside the field */
    table(276, 0, 0, 0); put(76, 0, 4); sum(276);        CHECK(finds_none("NO PM TIMER", 276));
    table(276, 0, 0, 0); put(76, 0x10808, 4); sum(276);  CHECK(finds_none("NO PM TIMER", 276));
    table(276, 0, 1, 0x408); fadt[91] = 0; sum(276);     CHECK(finds_none("NO PM TIMER", 276));
    table(276, Reduced, 1, 0x408);                       CHECK(finds_none("NO PM TIMER", 276));
    table(276, 0, 1, 0x408); fadt[100] ^= 1;             CHECK(finds_none("FADT CHECKSUM", 276));
    for (unsigned i = 0; i < 4; ++i) { table(276, 0, 1, 0x408); fadt[i] ^= 0x20; sum(276); CHECK(finds_none("NO FADT", 276)); }
    table(115, 0, 0, 0);                                 CHECK(finds_none("NO FADT", 276));
    table(276, 0, 1, 0x408);                             CHECK(finds_none("NO FADT", 275)); /* more than is readable */
    CHECK(finds_none("NO FADT", 0) && is(ip_pm_timer_from_fadt(0, 276, 0), "NO FADT"));
    return 0;
}

/* ---- the rate ---- */
/* Holds of up to `longest`, one each `every` on the average, for four seconds. */
static void interfere(uint64_t every, uint64_t longest)
{
    uint64_t at = 0;
    for (m.holds = 0; m.holds < Holds && at < 4 * SECOND; ++m.holds) {
        at += 1 + next_random() % (2 * every);
        m.hold_at[m.holds] = at;
        m.hold[m.holds] = 1 + next_random() % longest;
        at += m.hold[m.holds];
    }
}
static int check_rates(void)
{
    static const uint64_t rate[] = { 11000000, 100000000, UINT64_C(1996250000), UINT64_C(2445406250), UINT64_C(3700012345),
                                     UINT64_C(4300170000), UINT64_C(5999999999) };
    unsigned long runs = 0, held = 0, pm_wraps = 0, tsc_wraps = 0;
    IpClock clock;
    for (unsigned r = 0; r < sizeof rate / sizeof rate[0]; ++r) for (unsigned run = 0; run < 60; ++run) {
        machine();
        m.hz = rate[r];
        m.bits = run & 1 ? 32 : 24;
        m.phase = next_random() % (279 * NS);
        /* Every third run each: the timer wraps, or the TSC does, within the first quarter of a second. */
        m.pm0 = run % 3 ? next_random() : UINT64_C(0x5ffffff) - next_random() % (PM_TRUE / 4);
        m.tsc0 = run % 3 == 1 ? 0 - next_random() % (m.hz / 4) : next_random() >> 1;
        m.tsc_cost = 1 * NS + next_random() % (40 * NS);
        m.pm_cost = 5 * NS + next_random() % (5 * US);
        if (run % 4 == 1) interfere(20 * MS, 300 * US);  /* SMIs */
        if (run % 4 == 2) interfere(200 * US, 100 * US); /* a fifth of the time is gone */
        if (run % 4 == 3) interfere(400 * MS, 900 * MS); /* taken away for long */
        const uint64_t tsc0 = m.tsc0, pm0 = m.pm0;
        CHECK(accepted(&clock));
        CHECK(clock.start == tsc0 + counted(m.tsc_cost, m.hz) && clock.facts == (IpTscInvariant | IpTscOrdered));
        ++runs; held += m.next;
        tsc_wraps += tsc0 + counted(m.now, m.hz) < tsc0;
        pm_wraps += (pm0 & 0xffffff) + counted(m.now, PM_TRUE) > 0xffffff;
    }
    CHECK(runs == 420 && held > 10000 && pm_wraps > 100 && tsc_wraps > 100);
    /* Readings that cost nearly nothing: only the count's own step is left. */
    for (unsigned run = 0; run < 8; ++run) {
        machine();
        m.phase = next_random() % (279 * NS); m.tsc_cost = NS; m.pm_cost = 6 * NS;
        CHECK(accepted(&clock) && clock.error_ppb < 1200);
    }
    /* A processor without the last leaf: the clock runs and says what is not shown. */
    machine(); m.top = (int)0x80000008u; CHECK(accepted(&clock) && clock.facts == IpTscInvariant);
    machine(); m.ordered = 0;            CHECK(accepted(&clock) && clock.facts == IpTscInvariant);
    return 0;
}

/* Two measurements that look sufficient. Each reads both counters once, waits a
 * quarter of a second and reads them again. One uses as many bits as the table
 * says; the other takes the two readings of an end for one moment. */
static uint64_t simple_rate(unsigned bits)
{
    const uint64_t t0 = machine_tsc();
    const uint32_t c0 = machine_pm();
    advance(SECOND / 4);
    const uint64_t t1 = machine_tsc();
    const uint32_t c1 = machine_pm();
    const uint32_t counts = (c1 - c0) & (bits == 32 ? 0xffffffffu : 0xffffffu);
    return ip_scale(t1 - t0, PM_TRUE, counts, 0);
}
static void wrapping_machine(void) { machine(); m.pm0 = 0xffffff - PM_TRUE / 8; } /* 24 bits wrap after 1/8 s */
static void smi_machine(void)                                                      /* one between the first two readings */
{
    machine();
    m.holds = 1; m.hold_at[0] = m.tsc_cost + 1; m.hold[0] = 2 * MS;
}
static int check_simple(void)
{
    IpClock clock;
    machine();          CHECK(true_rate(simple_rate(24), IP_CLOCK_MOST_PPB)); /* both are right where nothing happens */
    machine();          CHECK(true_rate(simple_rate(32), IP_CLOCK_MOST_PPB));
    wrapping_machine(); CHECK(!true_rate(simple_rate(32), IP_CLOCK_MOST_PPB));
    wrapping_machine(); CHECK(accepted(&clock));
    smi_machine();      CHECK(!true_rate(simple_rate(24), IP_CLOCK_MOST_PPB));
    smi_machine();      CHECK(accepted(&clock));
    return 0;
}

static int check_refusals(void)
{
    IpClock clock;
    machine(); m.invariant[0] = 0;               CHECK(refused("TSC NOT INVARIANT"));
    machine(); m.top = (int)0x80000006u;         CHECK(refused("TSC NOT INVARIANT"));
    /* The timer stands still from the start, or from the middle on. */
    machine(); m.pm_stops = 1; pm_reads = 0;     CHECK(refused("PM TIMER STOPPED") && pm_reads < 70000);
    machine(); m.pm_stops = 150 * MS;            CHECK(refused("PM TIMER STOPPED"));
    machine(); m.tsc_stops = 1;                  CHECK(refused("TSC RATE"));
    machine(); m.hz = 9900000;                   CHECK(refused("TSC RATE"));
    /* The TSC is set back, by more and by less than a reading takes. */
    machine(); m.back_at = 100 * MS; m.back = UINT64_C(1) << 40; CHECK(refused("TSC WENT BACK"));
    machine(); m.back_at = 100 * MS; m.back = 3000;              CHECK(refused("TSC WENT BACK"));
    /* A timer with fewer bits than any timer has. Found because its first round is not a whole one. */
    machine(); m.bits = 16;                      CHECK(refused("CLOCK SAMPLES DISAGREE"));
    /* Held longer than the timer's round, and just not so long. */
    for (uint64_t at = 10 * MS; at < 240 * MS; at += 23 * MS) {
        machine(); m.holds = 1; m.hold_at[0] = at; m.hold[0] = 4800 * MS; CHECK(refused("CLOCK SAMPLES DISAGREE"));
        machine(); m.holds = 1; m.hold_at[0] = at; m.hold[0] = 4650 * MS; CHECK(accepted(&clock));
    }
    /* Readings that take too long for the bound, and those that need the time. */
    machine(); m.steady = 1; m.pm_cost = 110 * US; CHECK(refused("CLOCK ERROR BOUND") && m.now >= 2 * SECOND - MS);
    machine(); m.steady = 1; m.pm_cost = 80 * US;  CHECK(accepted(&clock) && m.now > SECOND);
    machine(); m.steady = 1; m.pm_cost = 5 * US;   CHECK(accepted(&clock) && m.now < SECOND / 3);
    return 0;
}

/* Samples by hand: 1000 ticks a count, each count read at its very end and then at
 * its very beginning, and the other way round. */
static int check_samples(void)
{
    IpRate rate = { 7, 7 };
    const uint64_t hz = 1000 * PM_TRUE;
    IpPmSample s[3] = { { 999, 999, 0 }, { 1000000, 1000000, 1000 } };
    CHECK(!ip_rate_of(s, 2, &rate));
    m.hz = hz; CHECK(true_rate(rate.hz, rate.error_ppb) && rate.error_ppb < 1100000);
    s[0].before = s[0].after = 0; s[1].before = s[1].after = 1000999;
    CHECK(!ip_rate_of(s, 2, &rate) && true_rate(rate.hz, rate.error_ppb));
    /* A third one that fits the first two, and one that does not. */
    s[2].before = s[2].after = 2000500; s[2].count = 2000;
    CHECK(!ip_rate_of(s, 3, &rate) && true_rate(rate.hz, rate.error_ppb));
    s[2].count = 2010; rate.hz = 7;
    CHECK(is(ip_rate_of(s, 3, &rate), "CLOCK SAMPLES DISAGREE") && rate.hz == 7);
    /* Of the samples at a step the narrowest is kept, whichever of them an SMI falls into. */
    for (unsigned i = 0; i < IP_CLOCK_TRIES; ++i) {
        machine(); m.steady = 1;
        const uint64_t one = 2 * m.tsc_cost + m.pm_cost; /* time of one sample */
        IpPmReader last = { m.tsc0, m.pm0 };
        IpPmSample kept;
        m.holds = 1; m.hold_at[0] = i * one + m.tsc_cost + 1; m.hold[0] = MS;
        CHECK(!ip_pm_sample(&port, &last, 0, &kept) && m.next == 1);
        CHECK(kept.after - kept.before <= counted(one, m.hz));
    }
    /* The count goes on through the wrap of 24 bits, whatever the other 8 say. */
    /* A sample goes on from the count before it, not from the register alone. */
    machine(); m.steady = 1;
    {
        IpPmReader last = { m.tsc0, UINT64_C(0x5000000) + m.pm0 };
        IpPmSample kept;
        CHECK(!ip_pm_sample(&port, &last, 0, &kept) && kept.count >= UINT64_C(0x5000000) + m.pm0);
    }
    CHECK(ip_pm_extend(0xfffff0, 0x10) == 0x1000010 && ip_pm_extend(0x1000010, 0xab000010u) == 0x1000010 &&
          ip_pm_extend(UINT64_C(0x5000001), 0) == UINT64_C(0x6000000));
    return 0;
}

/* ---- ticks and units ---- */
/* a * b <= c * d, by the 128-bit products. */
static int not_above(uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    uint64_t high1, high2;
    const uint64_t low1 = _umul128(a, b, &high1), low2 = _umul128(c, d, &high2);
    return high1 < high2 || (high1 == high2 && low1 <= low2);
}
static int check_conversions(void)
{
    static const uint64_t rate[] = { 10000001, 14318180, UINT64_C(3700012345), UINT64_C(4294967296), UINT64_C(5999999999) };
    static const uint64_t special[] = { 0, 1, 2, 9999999, 10000000, 10000001, UINT32_MAX, INT64_MAX, UINT64_MAX - 1, UINT64_MAX };
    enum { Special = sizeof special / sizeof special[0] };
    unsigned long ends = 0;
    for (unsigned r = 0; r < sizeof rate / sizeof rate[0]; ++r) {
        const IpClock clock = { rate[r], 0, 0, 0 };
        for (unsigned n = 0; n < 20000; ++n) {
            const uint64_t x = n < Special ? special[n] : next_random() >> next_random() % 64;
            /* units * hz <= ticks * 1e7 < (units + 1) * hz */
            const uint64_t units = ip_clock_units(&clock, x);
            CHECK(not_above(units, clock.hz, x, IP_CLOCK_UNITS_PER_SECOND));
            CHECK(!not_above(units + 1, clock.hz, x, IP_CLOCK_UNITS_PER_SECOND));
            /* the fewest ticks that are x units, or the end of 64 bits */
            const uint64_t ticks = ip_clock_ticks(&clock, x);
            if (!not_above(x, clock.hz, UINT64_MAX, IP_CLOCK_UNITS_PER_SECOND)) { CHECK(ticks == UINT64_MAX); ++ends; continue; }
            CHECK(ip_clock_units(&clock, ticks) == x && (!ticks || ip_clock_units(&clock, ticks - 1) == x - 1));
        }
    }
    CHECK(ends > 1000);
    return 0;
}

static int near_to(uint64_t got, uint64_t want, uint64_t off) { return got + off >= want && got <= want + off; }
static uint64_t plain_reading(void *clock) { return ip_clock_now(clock); }
#define FITS_A_WAIT(function) _Generic(&(function), uint64_t (*)(void *): 1, default: 0)
static int check_deadlines(void)
{
    IpClock clock;
    machine(); CHECK(accepted(&clock));
    m.tsc_cost = 0; /* readings of one moment */
    for (unsigned wrap = 0; wrap < 2; ++wrap) {
        if (wrap) { m.tsc0 = 0 - counted(m.now, m.hz) - 1000; clock.start = m.tsc0; } /* 1000 ticks before the wrap */
        const uint64_t now = machine_tsc(), end = ip_clock_deadline(&clock, 25000), since = ip_clock_now(&clock);
        CHECK(end == now + ip_clock_ticks(&clock, 25000) && (end < now) == (wrap != 0));
        CHECK(!ip_clock_due(end) && ip_clock_due(now) && !ip_clock_due(now + 1));
        advance(2499 * US); CHECK(!ip_clock_due(end) && near_to(ip_clock_now(&clock) - since, 24990, 2));
        advance(2 * US);    CHECK(ip_clock_due(end) && near_to(ip_clock_now(&clock) - since, 25010, 2));
        /* No wait: due at once. A wait without an end is not. */
        CHECK(ip_clock_due(ip_clock_deadline(&clock, 0)));
        const uint64_t never = ip_clock_deadline(&clock, UINT64_MAX);
        CHECK(never == machine_tsc() + INT64_MAX && !ip_clock_due(never));
    }
    /* The clock starts at zero with the measurement: a quarter of a second, to 50 ppm. */
    machine(); CHECK(accepted(&clock) && near_to(ip_clock_now(&clock), m.now / (100 * NS), 130));
    return 0;
}

/* The wait loop with readings of 1 ns and pauses of 2 ns: 200 us, and 100 ms. */
static int check_wait(void)
{
    static const uint64_t units[] = { 2000, 1000000 };
    IpClock clock;
    machine(); CHECK(accepted(&clock));
    m.tsc_cost = NS; message = 2 * NS;
    CHECK(FITS_A_WAIT(ip_clock_poll) && !FITS_A_WAIT(ip_clock_now));
    for (unsigned i = 0; i < 2; ++i) {
        const uint64_t time = units[i] * 100 * NS;
        uint64_t from = m.now;
        CHECK(stock_smp_wait_until(plain_reading, &clock, units[i], 0, 0) == StockSmpWaitSpun && m.now - from < time / 4);
        from = m.now;
        CHECK(stock_smp_wait_until(ip_clock_poll, &clock, units[i], 0, 0) == StockSmpWaitElapsed);
        CHECK(near_to(m.now - from, time, time / 10000 + US));
    }
    /* Each call lasts a unit and its value is that of its end, also where the TSC moves in steps of 10 ns. */
    for (unsigned i = 0; i < 200; ++i) {
        m.grain = i < 100 ? 0 : 37;
        const uint64_t from = m.now, value = ip_clock_poll(&clock);
        CHECK(m.now - from >= 89 * NS && m.now - from < 120 * NS);
        m.tsc_cost = 0; CHECK(value == ip_clock_now(&clock)); m.tsc_cost = NS;
    }
    m.grain = 0;
    /* The TSC stands still: the budget ends the wait, and each poll is a few readings. */
    m.tsc_stops = m.now;
    const uint64_t from = m.now, polls = stock_smp_wait_spins(2000) + 2;
    CHECK(stock_smp_wait_until(ip_clock_poll, &clock, 2000, 0, 0) == StockSmpWaitSpun && m.now - from <= polls * 60 * NS);
    message = 100 * NS;
    return 0;
}

/* ---- two processors ---- */
static IpClock shared;
static IpSkewBox box;
static int answered; /* the joining side returned */
static void __stdcall joining(void *parameter)
{
    (void)parameter;
    ip_skew_answer(&shared, &box);
    answered = 1;
    for (;;) machine_pause();
}
/** One join with the other TSC `apart` ticks ahead and messages of `time`. */
static const char *join(int64_t apart, uint64_t time, IpSkew *skew)
{
    message = time;
    m.skew[1] = (uint64_t)apart; m.cpu = 0;
    memset(&box, 0, sizeof box); answered = 0;
    skew->lo = skew->hi = 77;
    side[1] = CreateFiber(0, joining, 0);
    const char *stop = ip_skew_check(&shared, &box, skew);
    return stop;
}
static void leave(void) { DeleteFiber(side[1]); side[1] = 0; m.cpu = 0; message = 100 * NS; }
static int check_join(void)
{
    static const int64_t apart[] = { 0, 1, -1, 50, -50, 200, -200 };
    IpSkew skew;
    side[0] = ConvertThreadToFiber(0);
    CHECK(side[0]);
    machine(); CHECK(accepted(&shared));
    /* Differences below the time of a message, which is 440 ticks here. */
    for (unsigned i = 0; i < sizeof apart / sizeof apart[0]; ++i) {
        CHECK(!join(apart[i], 100 * NS, &skew));
        CHECK(skew.lo <= apart[i] && apart[i] <= skew.hi && skew.lo <= 0 && skew.hi >= 0 && skew.hi - skew.lo < 3700);
        leave();
    }
    /* Larger ones, up to a processor that counts from another reset. */
    static const int64_t distant[] = { 2000, -2000, INT64_C(1) << 40, -(INT64_C(1) << 40), INT64_MAX, INT64_MIN + 1000000 };
    for (unsigned i = 0; i < sizeof distant / sizeof distant[0]; ++i) {
        CHECK(is(join(distant[i], 100 * NS, &skew), "TSC SKEW") && (skew.lo > 0 || skew.hi < 0));
        leave();
    }
    /* An SMI in some rounds changes nothing: the narrow ones count. */
    m.holds = m.next = 0; interfere(10 * US, 300 * US);
    for (unsigned i = 0; i < m.holds; ++i) m.hold_at[i] += m.now;
    CHECK(!join(0, 100 * NS, &skew) && m.next > 3 && skew.hi - skew.lo < 3700); leave();
    m.holds = m.next = 0;
    /* Messages so slow that a difference of a microsecond would not show, on either side. */
    CHECK(is(join(0, 2 * US, &skew), "TSC SKEW OPEN") && skew.lo < 0 && skew.hi > 0); leave();
    CHECK(is(join(5000, 2 * US, &skew), "TSC SKEW OPEN") && skew.lo <= 5000 && skew.hi >= 5000); leave();
    CHECK(is(join(-5000, 2 * US, &skew), "TSC SKEW OPEN") && skew.lo <= -5000 && skew.hi >= -5000); leave();
    /* A processor whose TSC is not invariant. */
    m.invariant[1] = 0;
    CHECK(is(join(0, 100 * NS, &skew), "TSC NOT INVARIANT") && skew.lo == 77); leave();
    m.invariant[1] = 1;
    /* Nobody answers: a second, and no more. Nobody asks: the other one gives up too. */
    uint64_t from = m.now;
    message = US; memset(&box, 0, sizeof box);
    CHECK(is(ip_skew_check(&shared, &box, &skew), "PROCESSOR NO ANSWER"));
    CHECK(m.now - from >= SECOND - MS && m.now - from <= SECOND + MS);
    from = m.now;
    memset(&box, 0, sizeof box); ip_skew_answer(&shared, &box);
    CHECK(m.now - from >= SECOND - MS && m.now - from <= SECOND + MS && !box.turn);
    message = 100 * NS;
    /* The processors change places inside their readings: every join still holds
     * the difference. It stays below the 37 ticks of one reading, so that no
     * order of two readings shows it. */
    for (unsigned n = 0; n < 200; ++n) {
        const int64_t d = (int64_t)(n % 5) * 15 - 30;
        interleave = 1;
        const char *stop = join(d, 100 * NS, &skew);
        interleave = 0;
        CHECK(!stop && skew.lo <= d && d <= skew.hi);
        leave();
    }
    /* The joining side ends by itself after the last round. */
    CHECK(!join(0, 100 * NS, &skew) && box.turn == 2 * IP_SKEW_ROUNDS);
    machine_pause(); CHECK(answered); leave();
    return 0;
}

int main(void)
{
    if (check_fadt() || check_samples() || check_rates() || check_simple() || check_refusals() ||
        check_conversions() || check_deadlines() || check_wait() || check_join()) return 1;
    puts("ip clock: PASS (FADT fields; true rate within the claimed error on 420 machines with holds and wraps, where two simpler "
         "measurements fail; each refusal; ticks and units over 64 bits; deadlines across a wrap; a wait whose polls cost nearly "
         "nothing; the join of a second processor, also with the two interleaved inside their readings)");
    return 0;
}
