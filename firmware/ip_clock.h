/** @file The hypervisor's own clock where Windows runs on the machine's own
 * devices: the processor's time stamp counter (TSC), its rate measured once at
 * the start against the ACPI power management timer (PM timer).
 *
 * Why it is measured. AMD APM vol. 3 (24594 Rev. 3.39) Appendix E lists no
 * CPUID function that holds a frequency, and vol. 2 (24593 Rev. 3.46) §13.2.4,
 * physical p. 887, says only that the TSC counts at "the baseline frequency of
 * the processor". The PM timer's rate is a promise of the platform: 3.579545 MHz
 * (ACPI 6.6, physical pp. 139 and 154). The timer is optional (p. 139); a
 * machine without one is refused.
 *
 * Why once is enough. CPUID Fn8000_0007_EDX[8], TscInvariant: the rate is
 * "invariant across all P-States, C-States, and stop grant transitions" and the
 * TSC "is suitable for use as a source of time" (vol. 3 p. 1983). Without the
 * bit the clock is refused.
 *
 * The measurement. One sample is three readings: TSC, timer, TSC. The count was
 * read at some moment between the two TSC values, whatever held the processor up
 * in between. For two samples i and j, with D the counts between them, that gives
 *   (before_j - after_i - 1) / (D + 1)  <  TSC ticks per count  <  (after_j - before_i + 1) / (D - 1)
 * where the 1 is the part of a tick or a count that a reading does not show. An SMI, or a
 * hypervisor underneath that takes the processor away, makes a sample wide and
 * never wrong. The rate lies in every pair's interval, so in their intersection.
 *
 * The error bound. With w_i and w_j the widths of the two samples and T the time
 * between them the rate is known at least to
 *   (w_i + w_j + 2 counts) / 2T,  2 counts being 0.56 us.
 * IP_CLOCK_MOST_PPB is met after 1/4 s when the widths add up to 24 us, and after
 * 2 s, the longest measurement, with 199 us. What was reached is
 * IpClock.error_ppb. If that is not enough the clock is refused.
 * The bound is against the timer. The pages above give the timer no tolerance,
 * so the deviation of its crystal comes on top and is not known here.
 *
 * What the bound rests on:
 *  - one rate during the whole measurement. A rate that changes in it can be
 *    accepted, with the later rate far outside error_ppb: by tens of ppm with
 *    readings of 1 us, by hundreds with readings of 12 us. That is harmless for
 *    bounds of waits, and ip_msr.h names a guest's write of the P0 definition
 *    afterwards;
 *  - firmware does not take the time of an SMI out of the TSC. Where it does, so
 *    little as 1 us can be accepted with the rate some ppm outside error_ppb;
 *    with longer ones the clock is refused;
 *  - the readings of a sample are taken in program order. RDTSC is not
 *    serializing (vol. 2 p. 887); LFENCE before and after it orders it where
 *    LFENCE is dispatch serializing, which it is for certain where CPUID
 *    Fn8000_0021_EAX[2] = 1 (vol. 2 p. 674). IpClock.facts says so; without
 *    the bit the order is not shown;
 *  - the TSC counts one by one. If it moves in larger steps, one step more is
 *    open: nanoseconds, against the microseconds of a reading;
 *  - nobody writes the TSC. A step back is refused as TSC WENT BACK. A step
 *    forward during the measurement shows only if it is larger than the samples
 *    are wide. Afterwards nothing here would notice either;
 *  - no two readings of the timer are 4.69 s apart, one round of 24 bits. A
 *    longer hold loses a round. The samples then contradict each other and the
 *    clock is refused, as long as the others are narrow.
 *
 * The owner has to keep the guest from writing the TSC (MSR 10h, and the
 * adjustment MSR 3Bh where the processor has it, as Family 1Ah Model 44h does: PPR
 * 57896 Rev. 3.00, p. 121), for the write would move this clock. What the guest
 * writes to MSR 10h goes into its offset instead (ip_msr.h). The TSC ratio
 * does not touch readings of the host (vol. 2 p. 1072), and #VMEXIT clears the
 * offset (p. 991).
 *
 * Every refusal is a returned name; NULL is success. The three readings of the
 * machine are the macros IP_CLOCK_TSC, IP_CLOCK_PM and IP_CLOCK_CPUID, so that a
 * host test can be the machine: lab/tests/ip_clock_test.c. */
#ifndef HV_IP_CLOCK_H
#define HV_IP_CLOCK_H
#include <stdint.h>
#include <intrin.h>
#include "stock_smp_madt.h" /* stock_smp_le32, stock_smp_le64, stock_smp_sum_ok */
#include "stock_smp_wait.h" /* the budget that ip_clock_poll() has to fit */

#define IP_PM_HZ UINT64_C(3579545)
/** Bits of the count that are used. A timer has 24 or 32 bits, and the low 24
 * are the same count in both (ACPI pp. 139, 154). So a table that names the
 * wrong width does no harm. */
#define IP_PM_MASK UINT64_C(0xffffff)
/** A unit of this clock is 100 ns, as in stock_clock.h and stock_smp_wait.h. */
#define IP_CLOCK_UNITS_PER_SECOND UINT64_C(10000000)

/** Where the PM timer is, as the FADT says. */
typedef struct {
    uint64_t address; /**< I/O port, or physical address of the register */
    uint8_t memory;   /**< 1: a register in memory; 0: a port */
    uint8_t bits;     /**< 24 or 32; for the log, nothing here depends on it */
} IpPmTimer;

/** Find the PM timer in the FADT.
 *
 * ACPI 6.6 §5.2.9 Table 5.9, physical pages: signature "FACP", length at 4 (p.
 * 182), the table sums to zero (p. 183); PM_TMR_BLK at 76 and PM_TMR_LEN at 91, 4
 * or 0 for none (p. 185); Flags at 112 (p. 187): bit 8 is TMR_VAL_EXT, 32 bits
 * (p. 192), bit 20 HW_REDUCED_ACPI (p. 194), which voids the fields at 46 to 108
 * and 148 to 232 (p. 182). X_PM_TMR_BLK at 208 (p. 189) is a Generic Address
 * Structure: space at +0, 0 memory and 1 I/O, address at +4 (pp. 172-173). It is
 * taken when it is not zero and can be used, else the 32-bit field, a port
 * (p. 182). A table that ends before X_PM_TMR_BLK does not have it.
 * @param fadt  the table, `bytes` of it readable; the caller found and mapped it.
 *              A register in memory has to be mapped, uncached, as well before
 *              ip_clock_measure().
 * @param timer written on success only.
 * @return NULL, "NO FADT" (signature or length), "FADT CHECKSUM" or "NO PM TIMER". */
static inline const char *ip_pm_timer_from_fadt(const uint8_t *fadt, uint32_t bytes, IpPmTimer *timer)
{
    if (!fadt || bytes < 116 || fadt[0] != 'F' || fadt[1] != 'A' || fadt[2] != 'C' || fadt[3] != 'P') return "NO FADT";
    const uint32_t len = stock_smp_le32(fadt + 4);
    if (len < 116 || len > bytes) return "NO FADT";
    if (!stock_smp_sum_ok(fadt, len)) return "FADT CHECKSUM";
    const uint32_t flags = stock_smp_le32(fadt + 112);
    if ((flags >> 20 & 1u) || fadt[91] != 4) return "NO PM TIMER";
    uint64_t address = len >= 220 ? stock_smp_le64(fadt + 212) : 0;
    uint8_t memory = address && fadt[208] == 0;
    if (!memory && !(address && fadt[208] == 1 && address <= 0xfffcu)) address = stock_smp_le32(fadt + 76);
    if (!address || (!memory && address > 0xfffcu)) return "NO PM TIMER";
    timer->address = address;
    timer->memory = memory;
    timer->bits = flags >> 8 & 1u ? 32 : 24;
    return 0;
}

/* ---- the readings of the machine ---- */
#ifndef IP_CLOCK_TSC
static inline uint64_t ip_tsc_fenced(void)
{
    _ReadWriteBarrier();
    _mm_lfence();
    const uint64_t tsc = __rdtsc();
    _mm_lfence();
    _ReadWriteBarrier();
    return tsc;
}
/** The TSC of the calling processor, in program order with what stands around it. */
#define IP_CLOCK_TSC() ip_tsc_fenced()
#endif
#ifndef IP_CLOCK_PM
/** The timer's register is read as 32 bits (ACPI p. 154). */
static inline uint32_t ip_pm_read(const IpPmTimer *timer)
{
    return timer->memory ? *(const volatile uint32_t *)(uintptr_t)timer->address
                         : (uint32_t)__indword((uint16_t)timer->address);
}
#define IP_CLOCK_PM(timer) ip_pm_read(timer)
#endif
#ifndef IP_CLOCK_CPUID
#define IP_CLOCK_CPUID(regs, leaf) __cpuid((regs), (int)(leaf))
#endif

/** What CPUID says of the calling processor's TSC. */
enum { IpTscInvariant = 1, IpTscOrdered = 2 /**< LFENCE is always dispatch serializing */ };
static inline uint32_t ip_tsc_facts(void)
{
    int r[4];
    uint32_t facts = 0;
    IP_CLOCK_CPUID(r, 0x80000000u);
    const uint32_t top = (uint32_t)r[0];
    if (top >= 0x80000007u) { IP_CLOCK_CPUID(r, 0x80000007u); if (r[3] & 1 << 8) facts |= IpTscInvariant; }
    if (top >= 0x80000021u) { IP_CLOCK_CPUID(r, 0x80000021u); if (r[0] & 1 << 2) facts |= IpTscOrdered; }
    return facts;
}

/** value * mul / div with a 128-bit product, rounded down, or up with `up`. A
 * quotient beyond 64 bits is held at UINT64_MAX. `div` is not 0. */
static inline uint64_t ip_scale(uint64_t value, uint64_t mul, uint64_t div, int up)
{
    uint64_t high, rest;
    const uint64_t low = _umul128(value, mul, &high);
    if (high >= div) return ~UINT64_C(0);
    const uint64_t quotient = _udiv128(high, low, div, &rest);
    return quotient + (up && rest && quotient != ~UINT64_C(0));
}

/* ---- the rate ---- */
/** One sample. `count` was the timer's at some moment between the two. */
typedef struct {
    uint64_t before, after; /**< TSC */
    uint64_t count;         /**< continued past the wrap of 24 bits (ip_pm_extend) */
} IpPmSample;

typedef struct {
    uint64_t hz;        /**< TSC ticks per second */
    uint64_t error_ppb; /**< the true rate is within this many 1e-9 of it, by the timer */
} IpRate;

enum {
    IP_CLOCK_MOST_PPB = 50000, /**< a wider error is refused. A starting value: what needs this clock
                                    are bounds of waits, not measurements */
    IP_PM_STEP = 223721,       /**< counts between two samples that are kept: 1/16 s */
    IP_CLOCK_LEAST = 4,        /**< steps before the first look at the rate */
    IP_CLOCK_STEPS = 32,       /**< steps at most */
    IP_CLOCK_TRIES = 16,       /**< samples at each step, of which the narrowest is kept */
    IP_PM_STILL = 65536        /**< samples in a row with one count: it stands still. A count lasts 279 ns,
                                    in which no processor reads that often */
};
_Static_assert(IP_PM_STEP == IP_PM_HZ / 16, "a step is 1/16 s");

/** The count that `raw` continues, when `count` was the one before it and less
 * than one round of 24 bits has passed. */
static inline uint64_t ip_pm_extend(uint64_t count, uint32_t raw) { return count + ((raw - count) & IP_PM_MASK); }

/** The rate that all samples together allow. Differences of the TSC are modulo
 * 2^64, so a wrap of it does not matter.
 * @param sample n samples in the order they were taken, TSC and count not falling.
 * @param rate   written on success only. Its error is not judged here.
 * @return NULL, "CLOCK SAMPLES DISAGREE" when no rate fits all of them, or "TSC
 *         RATE" for a TSC that stands still or ticks no faster than this clock's
 *         unit. */
static inline const char *ip_rate_of(const IpPmSample *sample, unsigned n, IpRate *rate)
{
    uint64_t lo = 0, hi = ~UINT64_C(0);
    for (unsigned j = 1; j < n; ++j) {
        for (unsigned i = 0; i < j; ++i) {
            const uint64_t counts = sample[j].count - sample[i].count;
            if (counts < 2) continue;
            const uint64_t inner = sample[j].before - sample[i].after, outer = sample[j].after - sample[i].before;
            const uint64_t least = ip_scale(inner ? inner - 1 : 0, IP_PM_HZ, counts + 1, 0);
            const uint64_t most = ip_scale(outer + 1, IP_PM_HZ, counts - 1, 1);
            if (least > lo) lo = least;
            if (most < hi) hi = most;
        }
    }
    if (lo > hi) return "CLOCK SAMPLES DISAGREE";
    const uint64_t hz = lo + (hi - lo) / 2;
    if (hz <= IP_CLOCK_UNITS_PER_SECOND) return "TSC RATE";
    rate->hz = hz;
    rate->error_ppb = ip_scale(hi - hz, 1000000000u, hz, 1);
    return 0;
}

/** The readings so far, for the step from one sample to the next. */
typedef struct { uint64_t tsc, count; } IpPmReader;

/** Sample until the count is `target`, then take IP_CLOCK_TRIES more and keep the
 * narrowest: one that an SMI fell into loses against one that it did not.
 * @return NULL with *best written, "PM TIMER STOPPED" or "TSC WENT BACK". */
static inline const char *ip_pm_sample(const IpPmTimer *timer, IpPmReader *last, uint64_t target, IpPmSample *best)
{
    unsigned kept = 0, still = 0;
    while (kept < IP_CLOCK_TRIES) {
        IpPmSample s;
        s.before = IP_CLOCK_TSC();
        const uint32_t raw = IP_CLOCK_PM(timer);
        s.after = IP_CLOCK_TSC();
        s.count = ip_pm_extend(last->count, raw);
        if ((int64_t)(s.before - last->tsc) < 0 || (int64_t)(s.after - s.before) < 0) return "TSC WENT BACK";
        still = s.count == last->count ? still + 1 : 0;
        if (still == IP_PM_STILL) return "PM TIMER STOPPED";
        last->tsc = s.after;
        last->count = s.count;
        if (s.count < target) continue;
        if (!kept++ || s.after - s.before < best->after - best->before) *best = s;
    }
    return 0;
}

/* ---- the clock ---- */
/** Written once by ip_clock_measure() on the first processor, before any other
 * one uses it, and only read afterwards. */
typedef struct {
    uint64_t hz;        /**< TSC ticks per second, above IP_CLOCK_UNITS_PER_SECOND */
    uint64_t start;     /**< the TSC when the measurement began: time 0 of ip_clock_now() */
    uint64_t error_ppb; /**< IpRate.error_ppb */
    uint32_t facts;     /**< ip_tsc_facts() of the first processor */
} IpClock;

/** Measure the rate on the calling processor and start the clock. Takes 1/4 s to
 * 2 s and what the processor is held up. Interrupts may be on.
 * @param clock written on success only.
 * @return NULL, or the stop name: "TSC NOT INVARIANT", "CLOCK ERROR BOUND" when
 *         the error is above IP_CLOCK_MOST_PPB after the longest measurement, or
 *         one of ip_pm_sample() and ip_rate_of(). */
static inline const char *ip_clock_measure(const IpPmTimer *timer, IpClock *clock)
{
    IpPmSample kept[IP_CLOCK_STEPS + 1];
    IpPmReader last;
    IpRate rate;
    const uint32_t facts = ip_tsc_facts();
    if (!(facts & IpTscInvariant)) return "TSC NOT INVARIANT";
    const uint64_t start = last.tsc = IP_CLOCK_TSC();
    last.count = IP_CLOCK_PM(timer) & IP_PM_MASK;
    for (unsigned n = 0; n <= IP_CLOCK_STEPS; ++n) {
        const char *stop = ip_pm_sample(timer, &last, n ? kept[n - 1].count + IP_PM_STEP : 0, &kept[n]);
        if (stop) return stop;
        if (n < IP_CLOCK_LEAST) continue;
        stop = ip_rate_of(kept, n + 1, &rate);
        if (stop) return stop;
        if (rate.error_ppb > IP_CLOCK_MOST_PPB) continue;
        clock->hz = rate.hz;
        clock->start = start;
        clock->error_ppb = rate.error_ppb;
        clock->facts = facts;
        return 0;
    }
    return "CLOCK ERROR BOUND";
}

/** Whole units in `ticks` TSC ticks. Every tick count has one: 2^64 ticks are
 * fewer units than that. */
static inline uint64_t ip_clock_units(const IpClock *clock, uint64_t ticks)
{
    return ip_scale(ticks, IP_CLOCK_UNITS_PER_SECOND, clock->hz, 0);
}

/** The fewest ticks that are `units` units: ip_clock_units() of the result is
 * `units` again, and of one tick less it is not. Held at UINT64_MAX when 64 bits
 * do not hold them. */
static inline uint64_t ip_clock_ticks(const IpClock *clock, uint64_t units)
{
    return ip_scale(units, clock->hz, IP_CLOCK_UNITS_PER_SECOND, 1);
}

/** Units since the measurement began, on the calling processor. It never falls on
 * one processor, and a wrap of the TSC does not matter. Not a callback for
 * stock_smp_wait.h, and by its type it does not fit there: see ip_clock_poll(). */
static inline uint64_t ip_clock_now(const IpClock *clock)
{
    return ip_clock_units(clock, IP_CLOCK_TSC() - clock->start);
}

enum {
    IP_CLOCK_POLL_UNITS = 1, /**< the least time one call of ip_clock_poll() takes while the TSC counts */
    IP_TSC_STILL = 16        /**< equal readings in a row, a PAUSE before each, before it counts as stopped */
};
/* A wait of t units is then at most t / IP_CLOCK_POLL_UNITS + 1 polls. */
_Static_assert(STOCK_SMP_WAIT_SPINS_PER_TICK * IP_CLOCK_POLL_UNITS >= 1 && STOCK_SMP_WAIT_SPIN_FLOOR >= 1,
               "the poll budget of stock_smp_wait.h covers a wait on ip_clock_poll()");

/** ip_clock_now() for the clock callbacks of stock_smp_wait.h and stock_kick.h.
 * Their loops end on a count of polls when the clock stands still, and that budget
 * was made for a reading that exits to a hypervisor and so takes 50 ns or more. A
 * plain RDTSC is far cheaper: the budget would run out before the time has passed.
 * So this call itself lasts IP_CLOCK_POLL_UNITS, on every processor.
 * With a TSC that stands still it returns after IP_TSC_STILL readings, and the
 * budget of the caller ends the wait. One equal reading is not taken for that,
 * although vol. 2 p. 887 promises a larger value each time: a counter that moves
 * in coarse steps would end the call early and use up the budget.
 * @param clock the IpClock, which is not changed. */
static inline uint64_t ip_clock_poll(void *clock)
{
    const IpClock *c = clock;
    const uint64_t least = ip_clock_ticks(c, IP_CLOCK_POLL_UNITS), from = IP_CLOCK_TSC();
    uint64_t last = from, now;
    unsigned still = 0;
    do {
        _mm_pause();
        now = IP_CLOCK_TSC();
        still = now == last ? still + 1 : 0;
        last = now;
    } while (now - from < least && still < IP_TSC_STILL);
    return ip_clock_units(c, now - c->start);
}

/** The TSC at which `units` units from now have passed, for ip_clock_due(). A
 * delay above 2^63 - 1 ticks, 58 years at 5 GHz, is held there. Only the
 * comparison is left for each poll, without a division. */
static inline uint64_t ip_clock_deadline(const IpClock *clock, uint64_t units)
{
    const uint64_t ticks = ip_clock_ticks(clock, units);
    return IP_CLOCK_TSC() + (ticks > INT64_MAX ? INT64_MAX : ticks);
}

/** Has the deadline passed? Right across a wrap of the TSC, and for 2^63 ticks
 * after the deadline. */
static inline int ip_clock_due(uint64_t deadline) { return (int64_t)(IP_CLOCK_TSC() - deadline) >= 0; }

/* ---- another processor joins ---- */
/** Shared by the first processor and one that joins; zero before both begin.
 * `turn` is 2i + 1 while the first waits for the answer of round i, and 2i + 2
 * once it is there. After a refusal the other one may still write here until its
 * own bound has passed: give the next processor another box. */
typedef struct {
    volatile long turn;
    volatile uint32_t facts;  /**< ip_tsc_facts() of the one that joins */
    volatile uint64_t answer; /**< its TSC */
} IpSkewBox;

/** Bounds of (TSC of the joining processor) - (TSC of the first), in ticks. */
typedef struct { int64_t lo, hi; } IpSkew;

enum {
    IP_SKEW_ROUNDS = 1000,
    IP_SKEW_MOST_UNITS = 10,      /**< 1 us, the widest bound that is accepted. A starting value */
    IP_SKEW_WAIT_UNITS = 10000000 /**< 1 s for all rounds */
};

/** The joining processor's side of ip_skew_check(). Returns when all rounds are
 * answered or its time is over. It gets no verdict: the first processor has it,
 * and the caller passes it on by a word of its own. Both have to begin within
 * IP_SKEW_WAIT_UNITS of each other, and both with GIF = 1: they can spin for that
 * long, and with GIF = 0 an external SMI is held all the time (vol. 2 p. 1015). */
static inline void ip_skew_answer(const IpClock *clock, IpSkewBox *box)
{
    const uint64_t end = ip_clock_deadline(clock, IP_SKEW_WAIT_UNITS);
    box->facts = ip_tsc_facts();
    for (long i = 0; i < IP_SKEW_ROUNDS; ++i) {
        while (box->turn != 2 * i + 1) {
            if (ip_clock_due(end)) return;
            _mm_pause();
        }
        box->answer = IP_CLOCK_TSC();
        box->turn = 2 * i + 2;
    }
}

/** Compare the TSC of a joining processor with the first one's. In each round the
 * first reads a, the other reads b after it saw that, the first reads c after it
 * saw b. So with d = TSC_other - TSC_first: b - c <= d <= b - a, and the narrowest
 * rounds count.
 *
 * What it shows, where both processors have IpTscOrdered: d at this moment lies
 * in *skew. TSC SKEW means that a value was above one that was read after it on
 * the other processor. Without a refusal a difference is left that is smaller than
 * the time a message takes, so that no handover of a value shows it.
 * What it does not show: that d stays so. Different rates need far longer than
 * these rounds to show, and firmware can write the TSC of one processor later. The
 * manual promises nothing about two processors. The one of a model may: that of
 * Family 1Ah Model 44h does (PPR 57896 Rev. 3.00, p. 121: "a common reference for
 * all sockets, cores and threads"), which says nothing about another model.
 * Call it with GIF = 1, as ip_skew_answer() says; not from an exit before STGI.
 * @param skew written on success and on the two TSC SKEW refusals.
 * @return NULL; "PROCESSOR NO ANSWER"; "TSC NOT INVARIANT" for the one that
 *         joins; "TSC SKEW"; "TSC SKEW OPEN" when the bounds contain 0 but reach
 *         further than IP_SKEW_MOST_UNITS. */
static inline const char *ip_skew_check(const IpClock *clock, IpSkewBox *box, IpSkew *skew)
{
    const uint64_t end = ip_clock_deadline(clock, IP_SKEW_WAIT_UNITS);
    const int64_t most = (int64_t)ip_clock_ticks(clock, IP_SKEW_MOST_UNITS);
    int64_t lo = INT64_MIN, hi = INT64_MAX;
    for (long i = 0; i < IP_SKEW_ROUNDS; ++i) {
        const uint64_t a = IP_CLOCK_TSC();
        box->turn = 2 * i + 1;
        while (box->turn != 2 * i + 2) {
            if (ip_clock_due(end)) return "PROCESSOR NO ANSWER";
            _mm_pause();
        }
        const uint64_t b = box->answer, c = IP_CLOCK_TSC();
        if ((int64_t)(b - c) > lo) lo = (int64_t)(b - c);
        if ((int64_t)(b - a) < hi) hi = (int64_t)(b - a);
    }
    if (!(box->facts & IpTscInvariant)) return "TSC NOT INVARIANT";
    skew->lo = lo;
    skew->hi = hi;
    if (lo > 0 || hi < 0) return "TSC SKEW";
    return lo < -most || hi > most ? "TSC SKEW OPEN" : 0;
}
#endif
