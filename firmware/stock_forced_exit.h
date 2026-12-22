/** @file The forced exit: the board ends a guest's run when its next emulated
 * timer is due, by arming the processor's own local APIC timer and taking it
 * as #VMEXIT(INTR). Built into an image only with HV_FORCED_EXIT=1
 * (hv_config.h); this header itself is pure and compiles on the host
 * (lab/tests/stock_forced_exit_test.c).
 *
 * Two clocks: the board's time, in ns since its epoch, which moves in steps
 * of 100 ns (the reference counter the run loop samples); and the APIC
 * timer's count, whose rate the manual leaves to the BKDG or PPR (AMD APM
 * vol. 2, 24593 Rev. 3.46, §16.4.1, physical p. 1130), so each run measures
 * it.
 *
 * Physical page numbers below are of APM vol. 2 (24593 Rev. 3.46) unless
 * they say vol. 3 (24594 Rev. 3.39). */
#ifndef HV_STOCK_FORCED_EXIT_H
#define HV_STOCK_FORCED_EXIT_H
#include <stdint.h>
#include "q35_low_ram.h"
#include "stock_ioapic.h"
#include "stock_xapic.h"

/** Floor F of an armed delay, ns: a guest with a tiny timer period must not
 * end every entry before it runs. A starting value, not a measurement
 * (manager decision 2, 2026-12-22); revised from the boots' MAXLATE and
 * EARLY. */
#define STOCK_FEXIT_FLOOR_NS UINT64_C(200000)
/** Slice S, the longest armed delay, ns: a rate that changes after it was
 * measured costs at most this much. A starting value, not a measurement
 * (manager decision 2, 2026-12-22). A deadline further away is reached in
 * slices, one empty exit each. */
#define STOCK_FEXIT_SLICE_NS UINT64_C(100000000)

/** The deadline the guest's next emulated timer edge sets, in board ns, or 0
 * for none. The earliest of:
 *  - the guest's local APIC timer (stock_apic_deadline: 0 when stopped,
 *    masked, software-disabled or a spent one-shot);
 *  - the RTC periodic interrupt, only if PIE is set, the rate is 1..15 and
 *    the I/O APIC entry of IRQ8 is unmasked with a vector of 16 or above,
 *    the conditions under which stock_rtc_tick (stock_uefi.h) raises it.
 *    An RTC enabled by this exit and not yet sampled (rtc_next_ns = 0) is
 *    due now: the next sample starts its period.
 * Pure query: nothing is sampled or raised. */
static inline uint64_t stock_fexit_deadline(const StockXapic *apic, const Q35LowRam *ram, const StockIoapic *io,
                                            uint64_t rtc_next_ns, uint64_t now_ns)
{
    uint64_t deadline = stock_apic_deadline(apic);
    const uint8_t rb = ram->cmos_written[0x0b] ? ram->cmos[0x0b] : 0x02u;
    const uint8_t ra = ram->cmos_written[0x0a] ? ram->cmos[0x0a] : 0x26u;
    const uint32_t irq8 = io->redir[16];
    if ((rb & 0x40u) && (ra & 0x0fu) && !(irq8 & 0x10000u) && (irq8 & 0xffu) >= 16u) {
        const uint64_t rtc = rtc_next_ns ? rtc_next_ns : now_ns;
        if (!deadline || rtc < deadline) deadline = rtc;
    }
    return deadline;
}

/** Bounds of the APIC timer's rate, counts per 100 ns in 32.32 fixed point. */
typedef struct { uint64_t lo, hi; } StockFexitRate;

/** One measurement of the rate. The reference counter (100 ns units) is read
 * before (a) and after (b) each of two reads (c) of the down-counting current
 * count register: a0 c0 b0, a wait, a1 c1 b1. The counter's step is one
 * unit, so the time between c0 and c1 is between a1-b0-1 and b1-a0+1 units:
 * lo is rounded down, hi is rounded up.
 * @return 1 and the bracket; 0 when the count did not fall, reached 0 (the
 * timer stopped), the two readings are too close, or hi exceeds lo by more
 * than 1 %. */
static inline int stock_fexit_rate(uint64_t a0, uint32_t c0, uint64_t b0, uint64_t a1, uint32_t c1, uint64_t b1,
                                   StockFexitRate *out)
{
    if (c1 >= c0 || !c1 || a1 <= b0 + 1) return 0;
    const uint64_t counts = (uint64_t)(c0 - c1) << 32;
    const uint64_t shortest = a1 - b0 - 1, longest = b1 - a0 + 1;
    const uint64_t lo = counts / longest, hi = counts / shortest + (counts % shortest != 0);
    if (hi - lo > lo / 100u) return 0;
    out->lo = lo;
    out->hi = hi;
    return 1;
}

/** The delay to arm for `deadline` when the board's time reads `now`, ns: up
 * to the first 100 ns step at which the reference counter can show the
 * deadline as reached, held within F and S. */
static inline uint64_t stock_fexit_delay(uint64_t deadline, uint64_t now)
{
    const uint64_t target = (deadline + 99u) / 100u * 100u;
    const uint64_t delay = target > now ? target - now : 0;
    return delay < STOCK_FEXIT_FLOOR_NS ? STOCK_FEXIT_FLOOR_NS :
           delay > STOCK_FEXIT_SLICE_NS ? STOCK_FEXIT_SLICE_NS : delay;
}

/** The initial count for a delay of at most 2^32 units of 100 ns at the
 * upper rate bound, rounded up and held to 32 bits. With the upper bound a
 * constant rate does not fire early. Not 0 (which stops the timer, p. 1130)
 * for a nonzero delay and rate. */
static inline uint32_t stock_fexit_count(uint64_t delay_ns, uint64_t rate_hi)
{
    const uint64_t units = (delay_ns + 99u) / 100u;
    /* units * rate_hi / 2^32 rounded up, without a 128-bit product. */
    const uint64_t count = units * (rate_hi >> 32) + ((units * (rate_hi & 0xffffffffu) + 0xffffffffu) >> 32);
    return count > 0xffffffffu ? 0xffffffffu : (uint32_t)count;
}

/** What the gates of stock_forced_exit.asm count while the window is open.
 * The assembly addresses these fields by their offsets. */
typedef struct {
    volatile int64_t taken;    /**< +0  the timer's vector */
    volatile int64_t spurious; /**< +8  the spurious vector */
    volatile int64_t stray;    /**< +16 another vector of priority class F */
    volatile int64_t vector;   /**< +24 the last such vector */
    volatile int64_t nmi;      /**< +32 NMI */
    volatile int64_t sx;       /**< +40 #SX: a redirected INIT (p. 1050) */
} StockFexitCounts;
_Static_assert(sizeof(StockFexitCounts) == 48, "the gates of stock_forced_exit.asm use these offsets");

/** What the component reads and writes of the processor it runs on. The
 * firmware's set is in stock_uefi.h; the host tests give a fake. */
typedef struct {
    void *context;
    /** 32-bit local APIC register at MMIO offset `offset`, in xAPIC mode, or
     * the x2APIC MSR 800h + offset/16 (p. 1152). */
    uint32_t (*read)(void *context, unsigned offset);
    void (*write)(void *context, unsigned offset, uint32_t value);
    /** The reference counter, 100 ns units; the board's time is this less the
     * epoch. */
    uint64_t (*clock)(void *context);
    uint8_t (*in8)(void *context, uint16_t port);
    void (*out8)(void *context, uint16_t port, uint8_t value);
    uint64_t (*vm_cr_read)(void *context);
    void (*vm_cr_write)(void *context, uint64_t value);
    /** StockDlWindow (stock_forced_exit.asm): open GIF and IF for one
     * instruction boundary; the gates count into `counts`. */
    void (*window)(void *context, StockFexitCounts *counts);
} StockFexitOps;

/** State of the forced exit on one processor. Cold: all zero, then `ops`. */
typedef struct {
    const StockFexitOps *ops;
    StockFexitRate rate;
    /** The deadline the running count was written for, board ns; 0 = no
     * count is owed an exit. */
    uint64_t armed;
    /* Totals of the run: INTR exits, initial counts written, interrupts
     * taken before their deadline (the end of a slice of a far deadline, or
     * one left pending by an earlier count), interrupts taken with nothing
     * armed, and the largest lateness in ns. */
    uint64_t exits, arms, early, stale, maxlate;
    StockFexitCounts counts;
} StockFexit;

enum { StockFexitInitialCount = 0x380 };

/** Before VMRUN: make the running count match `deadline` (board ns, 0 = none).
 * Unchanged and not yet fired: nothing is touched. Otherwise the reference
 * counter is read once and the initial count written; with no deadline the
 * timer is stopped if it was armed.
 * @param epoch the reference counter's value at board time 0. */
static inline void stock_fexit_arm(StockFexit *s, uint64_t deadline, uint64_t epoch)
{
    if (deadline == s->armed) return;
    if (!deadline) {
        s->ops->write(s->ops->context, StockFexitInitialCount, 0);
    } else {
        const uint64_t now = (s->ops->clock(s->ops->context) - epoch) * 100u;
        s->ops->write(s->ops->context, StockFexitInitialCount,
                      stock_fexit_count(stock_fexit_delay(deadline, now), s->rate.hi));
        ++s->arms;
    }
    s->armed = deadline;
}

/** Stop the timer if it is armed, so that no exit is owed. */
static inline void stock_fexit_disarm(StockFexit *s)
{
    stock_fexit_arm(s, 0, 0);
}

/** One taken timer interrupt against what was armed, in ns. */
typedef struct {
    uint64_t deadline; /**< the armed deadline; 0: nothing was armed */
    uint64_t late;     /**< exit sample past the deadline */
    uint64_t early;    /**< deadline past the exit sample */
} StockFexitHit;

/** The timer's interrupt has been taken: the one-shot is spent, so the next
 * entry arms again, also for an unchanged deadline.
 * @param now the board's time sampled at this exit, ns. */
static inline StockFexitHit stock_fexit_fired(StockFexit *s, uint64_t now)
{
    StockFexitHit hit = { s->armed, 0, 0 };
    if (!s->armed) ++s->stale;
    else if (now < s->armed) { hit.early = s->armed - now; ++s->early; }
    else {
        hit.late = now - s->armed;
        if (hit.late > s->maxlate) s->maxlate = hit.late;
    }
    s->armed = 0;
    return hit;
}
#endif
