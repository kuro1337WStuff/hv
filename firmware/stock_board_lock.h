/** @file The board lock of a multi-processor board: a ticket lock whose time
 * bound is per hold.
 *
 * Who takes it, and when. Every processor that runs the board's loop (one
 * per vCPU), in host mode with GIF = 0, for the host side of an exit: from
 * the return of VMRUN until just before the next VMRUN, and again after
 * each pass of a wait for a halted vCPU. It is free while the processor is
 * in guest mode or sleeps. Never taken by the NMI handler. Not recursive:
 * a processor has at most one ticket outstanding.
 *
 * What it protects. The emulated machine (device models, message routing,
 * the local APIC models that other processors write, the nested page table
 * and its policy state, the board clock) and the serial line. Not the
 * per-processor request and state words, the kick counters and the stop
 * flag: those are changed with single atomic instructions and are never
 * guarded by the lock.
 *
 * Lock order. There is one lock, so there is no order between locks. What
 * keeps waits from forming a cycle: a holder never waits for a processor
 * that needs the lock in order to answer.
 *
 * Bound. A waiter measures how long the ticket now served has stood still,
 * and starts again whenever that ticket changes. The unit is that of the
 * clock the caller passes (100 ns for the partition reference counter);
 * STOCK_BOARD_LOCK_HOLD_TICKS is the proposed value. The measurement starts
 * with the first clock reading taken after the waiter saw the ticket, and
 * each later reading is taken before the ticket is looked at again. On a
 * clock that runs forward at the true rate it therefore never exceeds the
 * real duration of the hold, also when the waiter itself was not running for
 * a while: a waiter behind any number of holds that each stay inside the
 * bound is never reported; a hold that does not is reported with the
 * holder's slot. A clock that steps forward reads as time passed and can end
 * a healthy wait; so can one reading that is far too low when it is the one a
 * measurement starts with.
 *
 * Steps (HV_STOCK_SMP = 2). A hold may consist of several parts that each have
 * a bound of their own, as a guest disk request that is served with many disk
 * commands. The holder reports the end of each part
 * (stock_board_lock_step()), and a waiter starts its measurement again when it
 * sees that: the bound is then per part, and has to exceed the longest one. The
 * number of parts is the holder's to bound; a waiter is not told how many are
 * left.
 *
 * Assumed, not checked in the manual: the clock read completes before the
 * ticket load that follows it. RDTSC is not serializing (AMD APM vol. 2
 * §13.2.4 p. 887); the ordering of an MSR read was not checked. An early load
 * could count at most that overlap, nanoseconds, towards a hold.
 *
 * A second bound per hold counts polls (stock_smp_wait.h) and ends the wait
 * when the clock stands still. A reading below the start of the measurement
 * counts as no time passed, so a clock that runs backwards is ended by the
 * poll bound too. A wait ends after at most about (holds ahead) * (poll
 * budget) polls, whatever the clock does. The poll budget assumes that one
 * poll takes at least 50 ns (STOCK_SMP_WAIT_SPINS_PER_TICK with a 100 ns
 * clock); a much cheaper clock would end a healthy wait as
 * StockBoardLockSpun.
 *
 * Stop. A waiter reads the board's stop flag at every poll and leaves the
 * queue when it is set; its ticket is then never served, so nobody behind it
 * can get the lock and each must see the flag too. Callers do not use the
 * lock again after a stop (the stop path prints without it), nor after a
 * timeout, which the caller turns into the board stop. A processor that
 * holds the lock and raises the flag before it releases is certain that no
 * waiter gets the lock afterwards. A flag raised by a processor that does
 * not hold the lock is seen at a waiter's next poll, if there is one: a
 * waiter that read the flag just before and finds its turn in the same poll
 * takes the lock. A caller that must not run after a stop reads the flag
 * again once it holds the lock.
 *
 * Memory ordering (AMD APM vol. 2, 24593 Rev. 3.46). The ticket is drawn
 * with a locked XADD (§7.3.3 p. 659: locked read-modify-write operations are
 * atomic). The served ticket is read with plain loads and advanced with a
 * plain store by the holder alone; naturally aligned accesses up to a
 * quadword are atomic (§7.3.2 p. 659). §7.2 pp. 653-654, for normal
 * cacheable accesses on naturally aligned boundaries to WB memory: loads are
 * not reordered with loads, stores not with stores, and a store does not
 * pass an earlier load. So every such access of one hold is complete before
 * the store that releases is visible, and the next holder reads the board
 * only after it has seen that store. The same rules make the flag raised
 * before a release visible to the waiter that reads the flag after the
 * ticket. With more than two processors, holder C sees the writes of holder A
 * through B's release: "Dependent stores between different processors appear
 * to occur in program order" (§7.2 p. 655). No fence instruction is needed
 * for this; the compiler barriers keep the compiler from moving board
 * accesses across the two points. A hold that writes other memory types or
 * uses non-temporal stores, and needs them seen before the release, has to
 * fence itself (§7.1.3 p. 653).
 *
 * Pure: the caller supplies the clock and the stop flag as callbacks. No
 * MSR or port access; the only instructions of its own are XADD and PAUSE.
 */
#ifndef HV_STOCK_BOARD_LOCK_H
#define HV_STOCK_BOARD_LOCK_H
#include <stdint.h>
#include <intrin.h>
#include "stock_smp_wait.h"

/** Proposed bound of one hold: 5 s of the 100 ns reference counter. Not
 * measured. It has to exceed the longest single hold, including the holder's
 * own bounded wait for other processors. */
#define STOCK_BOARD_LOCK_HOLD_TICKS UINT64_C(50000000)

/** Holder slot reported when the ticket that outlasted the bound has no
 * published holder: the processor that drew it has not taken the lock, or it
 * released and the next one published between the last poll and the report.
 * The report is diagnostic only. */
#define STOCK_BOARD_LOCK_NOBODY UINT32_MAX

/** All zero is the free lock. */
typedef struct {
    volatile long next;      /* next ticket to draw */
    volatile long serving;   /* ticket that may hold the lock; written by the holder only */
    volatile uint64_t held;  /* ticket << 32 | holder slot + 1; written by the holder only */
#if HV_STOCK_SMP >= 2
    volatile long steps;     /* parts of holds that have ended; written by the holder only */
#endif
} StockBoardLock;

typedef enum {
    StockBoardLockWaiting = 0, /* not this waiter's turn: poll again */
    StockBoardLockHeld,        /* the caller holds the lock */
    StockBoardLockStopped,     /* the stop flag is set: the caller left the queue */
    StockBoardLockTimeout,     /* one hold outlasted the bound on the clock */
    StockBoardLockSpun         /* one hold used up the poll budget first: the clock did not advance */
} StockBoardLockResult;

/** One waiter's state, private to it. */
typedef struct {
    uint32_t ticket, seen, slot; /* own ticket; served ticket being measured; own slot */
    int measuring;               /* `hold` has started for `seen` */
#if HV_STOCK_SMP >= 2
    long steps;                  /* StockBoardLock.steps as `hold` measures from it */
#endif
    uint64_t ticks;              /* bound of one hold */
    StockSmpWait hold;           /* measurement of the hold of `seen` */
} StockBoardLockWaiter;

/** Ticket now served. */
static inline uint32_t stock_board_lock_serving(const StockBoardLock *l)
{
    const uint32_t serving = (uint32_t)l->serving;
    _ReadWriteBarrier();
    return serving;
}

/** Join the queue. `slot` identifies the caller in another waiter's report
 * and is below STOCK_BOARD_LOCK_NOBODY; `ticks` is the bound of one hold in
 * the units of the clock. */
static inline void stock_board_lock_draw(StockBoardLock *l, StockBoardLockWaiter *w, uint32_t slot,
                                         uint64_t ticks)
{
    w->ticket = (uint32_t)_InterlockedExchangeAdd(&l->next, 1);
    w->seen = stock_board_lock_serving(l);
    w->slot = slot;
    w->measuring = 0;
    w->ticks = ticks;
#if HV_STOCK_SMP >= 2
    w->steps = l->steps;
#endif
}

#if HV_STOCK_SMP >= 2
/** Holder: one part of this hold has ended and what follows has the whole
 * bound again. A plain store: only the holder writes the word, and a waiter
 * needs nothing but that it changes. */
static inline void stock_board_lock_step(StockBoardLock *l)
{
    l->steps = (long)((uint32_t)l->steps + 1u);
}
#endif

/** Slot that published itself as holder of ticket `serving`. */
static inline uint32_t stock_board_lock_holder(const StockBoardLock *l, uint32_t serving)
{
    const uint64_t held = l->held;
    return (uint32_t)(held >> 32) == serving && (uint32_t)held ? (uint32_t)held - 1u
                                                               : STOCK_BOARD_LOCK_NOBODY;
}

/** One poll. The order of the three readings matters: `now` first, then
 * `serving`, then `stopped`. `now` before `serving` keeps the measured time
 * inside the hold; `serving` before `stopped` makes a flag that a holder
 * raised before its release visible together with the release. On
 * StockBoardLockHeld the caller's slot is published. */
static inline StockBoardLockResult stock_board_lock_poll(StockBoardLock *l, StockBoardLockWaiter *w,
                                                         uint64_t now, uint32_t serving, int stopped)
{
    if (stopped) return StockBoardLockStopped;
    if (serving == w->ticket) {
        l->held = (uint64_t)w->ticket << 32 | (uint64_t)(w->slot + 1u);
        return StockBoardLockHeld;
    }
    if (serving != w->seen) { /* another hold: `now` is older than this sight of it */
        w->seen = serving;
        w->measuring = 0;
        return StockBoardLockWaiting;
    }
#if HV_STOCK_SMP >= 2
    const long steps = l->steps; /* read after `now`, like `serving` */
    if (steps != w->steps) {
        w->steps = steps;
        w->measuring = 0;
        return StockBoardLockWaiting;
    }
#endif
    if (!w->measuring) {
        w->measuring = 1;
        w->hold = stock_smp_wait_begin(now, w->ticks, stock_smp_wait_spins(w->ticks));
    }
    const StockSmpWaitState s = stock_smp_wait_poll(&w->hold, now < w->hold.start ? w->hold.start : now);
    return s == StockSmpWaitRunning ? StockBoardLockWaiting
         : s == StockSmpWaitElapsed ? StockBoardLockTimeout : StockBoardLockSpun;
}

/** Take the lock in order of arrival. A lock that is free when the ticket is
 * drawn is taken without a clock reading: there is no hold to measure. The
 * stop flag is read after the served ticket there too, so a flag a holder
 * raised before its release is seen.
 * @param slot     number that names the caller in another waiter's `holder`.
 *                 The run loop passes the vCPU number, not the processor slot.
 * @param ticks    bound of one hold, in the units of `clock`.
 * @param clock    reference counter; read once per poll of a waiter.
 * @param stopped  the board's stop flag; read once per poll. Must not block.
 * @param holder   written on Timeout and Spun only: the `slot` of the caller
 *                 that holds the lock, or STOCK_BOARD_LOCK_NOBODY.
 * @return Held, Stopped, Timeout or Spun; never Waiting. Only after Held may
 *   the caller touch the board and must it call stock_board_lock_release(). */
static inline StockBoardLockResult stock_board_lock_acquire(StockBoardLock *l, uint32_t slot, uint64_t ticks,
                                                            uint64_t (*clock)(void *ctx),
                                                            int (*stopped)(void *ctx), void *ctx,
                                                            uint32_t *holder)
{
    StockBoardLockWaiter w;
    stock_board_lock_draw(l, &w, slot, ticks);
    /* The draw has read the served ticket; poll() reads no `now` when it is
     * our turn or the board is stopped. */
    if (w.seen == w.ticket) return stock_board_lock_poll(l, &w, 0, w.seen, stopped(ctx));
    for (;;) {
        const uint64_t now = clock(ctx); /* the order of these three: see stock_board_lock_poll() */
        const uint32_t serving = stock_board_lock_serving(l);
        const int stop = stopped(ctx);
        const StockBoardLockResult r = stock_board_lock_poll(l, &w, now, serving, stop);
        if (r != StockBoardLockWaiting) {
            if (r == StockBoardLockTimeout || r == StockBoardLockSpun)
                *holder = stock_board_lock_holder(l, w.seen);
            return r;
        }
        _mm_pause();
    }
}

/** Release. Caller holds the lock. */
static inline void stock_board_lock_release(StockBoardLock *l)
{
    /* Keeps the compiler from moving a board access past the release. No host
     * test can show that it is needed: without it the test still passes. */
    _ReadWriteBarrier();
    l->serving = (long)((uint32_t)l->serving + 1u);
}
#endif
