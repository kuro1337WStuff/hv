/** @file Bounded waits of the BSP while it starts application processors,
 * and its side of the per-processor record handoff.
 *
 * Every wait of stock_smp.h measures time on one clock (the Hv#1 partition
 * reference counter, 100 ns units). A wait that trusts only that clock
 * never ends if the clock stops advancing, and the BSP is the processor
 * that boots the guest. Each wait therefore carries a second bound that
 * does not depend on the clock: a count of polls. The clock decides in
 * normal operation; the poll count only decides when the clock failed, and
 * then the caller is told so (StockSmpWaitSpun) and must not treat the
 * wait as a completed delay.
 *
 * Pure: the caller supplies the clock and the condition as callbacks, so
 * the loop that runs in firmware is the loop lab/tests/stock_smp_wait_test.c
 * drives with a stalled clock. No hardware access except PAUSE.
 */
#ifndef HV_STOCK_SMP_WAIT_H
#define HV_STOCK_SMP_WAIT_H
#include <stdint.h>
#include <intrin.h>

/** Polls granted per requested 100 ns tick, and on top of any request.
 * One poll in stock_smp.h is one RDMSR of the synthetic reference counter
 * plus PAUSE. The MSR exists only as an intercept of the hypervisor
 * underneath, so a poll takes at least one exit and re-entry; two polls
 * per tick assume no such round trip completes in under 50 ns. This is a
 * design assumption, not a measured or documented figure. If it is wrong
 * the wait ends on the poll count early, which is reported by name and
 * stops AP start; it is never taken for elapsed time. */
#define STOCK_SMP_WAIT_SPINS_PER_TICK UINT64_C(2)
#define STOCK_SMP_WAIT_SPIN_FLOOR UINT64_C(4096)

typedef enum {
    StockSmpWaitRunning = 0, /* neither bound reached: poll again */
    StockSmpWaitMet,         /* the awaited condition became true */
    StockSmpWaitElapsed,     /* the clock advanced by the requested ticks */
    StockSmpWaitSpun         /* poll budget used up first: the clock did not advance as required */
} StockSmpWaitState;

/** One wait in progress. Owned by the waiting processor. */
typedef struct {
    uint64_t start; /* clock reading when the wait began */
    uint64_t ticks; /* requested duration in clock units */
    uint64_t spins; /* polls still allowed to answer StockSmpWaitRunning */
} StockSmpWait;

/** Poll budget for a wait of `ticks`; saturates instead of wrapping. */
static inline uint64_t stock_smp_wait_spins(uint64_t ticks)
{
    return ticks > (~UINT64_C(0) - STOCK_SMP_WAIT_SPIN_FLOOR) / STOCK_SMP_WAIT_SPINS_PER_TICK
        ? ~UINT64_C(0) : ticks * STOCK_SMP_WAIT_SPINS_PER_TICK + STOCK_SMP_WAIT_SPIN_FLOOR;
}

/** Begin a wait of `ticks` at clock reading `now` with `spins` polls. */
static inline StockSmpWait stock_smp_wait_begin(uint64_t now, uint64_t ticks, uint64_t spins)
{
    StockSmpWait w = { now, ticks, spins };
    return w;
}

/** One poll with a fresh clock reading `now`.
 * @return StockSmpWaitElapsed once `now - start >= ticks` (modulo 2^64, so
 *   a counter that wraps during the wait is handled; a counter that jumps
 *   backwards reads as a very large advance and ends the wait as elapsed,
 *   which this function cannot tell from real time). Otherwise
 *   StockSmpWaitRunning for at most `spins` calls, then StockSmpWaitSpun.
 *   The caller stops at the first answer other than StockSmpWaitRunning,
 *   so a wait ends after at most spins + 1 polls whatever the clock does. */
static inline StockSmpWaitState stock_smp_wait_poll(StockSmpWait *w, uint64_t now)
{
    if (now - w->start >= w->ticks) return StockSmpWaitElapsed;
    if (!w->spins) return StockSmpWaitSpun;
    --w->spins;
    return StockSmpWaitRunning;
}

/** The one wait loop of stock_smp.h: until `met(arg)` is non-zero, or
 * `ticks` of `clock(ctx)` have passed, or stock_smp_wait_spins(ticks)
 * polls were made.
 * @param clock  monotonic counter in the units of `ticks`; called once at
 *               the start and once per poll.
 * @param met    condition, evaluated before each poll; NULL for a plain
 *               delay. It must not block.
 * @return StockSmpWaitMet, StockSmpWaitElapsed or StockSmpWaitSpun; never
 *   StockSmpWaitRunning. For a delay, only StockSmpWaitElapsed means the
 *   time has passed. Terminates after at most stock_smp_wait_spins(ticks)
 *   + 2 calls of `clock` for any clock and any condition. */
static inline StockSmpWaitState stock_smp_wait_until(uint64_t (*clock)(void *ctx), void *ctx, uint64_t ticks,
                                                     int (*met)(void *arg), void *arg)
{
    StockSmpWait w = stock_smp_wait_begin(clock(ctx), ticks, stock_smp_wait_spins(ticks));
    for (;;) {
        if (met && met(arg)) return StockSmpWaitMet;
        const StockSmpWaitState s = stock_smp_wait_poll(&w, clock(ctx));
        if (s != StockSmpWaitRunning) return s;
        _mm_pause();
    }
}

/** BSP side of the record handoff, called once its wait for a processor
 * has ended: move the record's state word to `abandoned` unless the owner
 * has already published `done`.
 *
 * The owner moves the word forward at most twice (waiting -> started ->
 * done), each time with one interlocked compare-exchange that fails once
 * the word is `abandoned`. So at most two exchanges here can lose a race,
 * and the third attempt is the bound of this loop.
 * @return `done` if the record was published: its other fields are
 *   complete and stay unchanged. Any other value is the state that was
 *   replaced by `abandoned`: the owner can no longer publish and the
 *   fields must not be read as a result. */
static inline long stock_smp_record_close(volatile long *state, long done, long abandoned)
{
    long seen = *state;
    for (unsigned tries = 0; tries < 3 && seen != done; ++tries) {
        const long before = _InterlockedCompareExchange(state, abandoned, seen);
        if (before == seen) break;
        seen = before;
    }
    return seen;
}
#endif
