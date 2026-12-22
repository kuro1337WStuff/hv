/** @file The wait of a vCPU that cannot run: it executed HLT, or it waits for
 * STARTUP. The wake condition, the "no vCPU can ever run" stop (GUEST HLT),
 * the timekeeper role and the wait loop.
 *
 * Who calls. The processor of the vCPU, one per vCPU. The loop is entered and
 * left with the board lock held (stock_board_lock.h). What it cannot decide
 * itself comes through StockVcpuWaitOps, so that the loop the firmware runs
 * is the loop lab/tests/stock_vcpu_wait_test.c runs. No MSR, port, APIC or
 * SVM instruction here; the words shared without the lock are those of
 * stock_vcpu_words.h.
 *
 * Wake condition (stock_vcpu_can_run), from state only:
 *  - an accepted INIT or STARTUP that the owner has not applied yet;
 *  - a vCPU that waits for STARTUP wakes by nothing else. APM vol. 2 (24593
 *    Rev. 3.46) §16.5 p. 1137: "In the INIT state, the target APIC is
 *    responsive only to the STARTUP IPI. All other interrupts (including SMI
 *    and NMI) are held pending until the STARTUP IPI has been accepted";
 *  - a halted vCPU wakes by an NMI that is not blocked, or, when the saved
 *    RFLAGS.IF is 1, by an interrupt: a vector above the processor priority,
 *    requested in the local APIC's IRR or still in the vCPU's inbox
 *    (stock_smp_ipi_pending), or a vector the local APIC has already handed
 *    to the processor and the guest has not taken. stock_event_enter() keeps
 *    such a vector armed as V_IRQ (V_IRQ set with neither a window request
 *    nor an offer); it is in ISR, no longer in IRR. APM vol. 2 §15.21.4
 *    p. 1019: the processor takes it when its V_INTR_PRIO is above V_TPR and
 *    EFLAGS.IF is 1; the next entry writes V_TPR from the local APIC's TPR.
 *    APM vol. 3 (24594
 *    Rev. 3.39) HLT p. 1714: execution resumes on an unmasked INTR, an NMI,
 *    an SMI, RESET or INIT, and "If rFLAGS.IF = 0, the system will remain in
 *    a HALT state until an NMI, SMI, RESET, or INIT occurs". An NMI is
 *    blocked from the recognition of an earlier one until IRET (vol. 2 §8.2.3
 *    p. 713). The interrupt shadow has no part: it covers the one instruction
 *    after STI (§15.21.5 p. 1019), and that instruction was the HLT.
 *
 * Timekeeper. A processor that sleeps cannot read the clock, so while a vCPU
 * in the wait has a timer deadline, or the RTC periodic interrupt is on, one
 * processor in the wait polls instead of sleeping (StockVcpuWaitBoard
 * .timekeeper, changed inside the lock only). Its pass samples the clock and
 * rings and kicks every sleeper whose published deadline has passed
 * (stock_vcpu_wait_wake_due). When its own vCPU wakes it hands the role to
 * the lowest sleeping vCPU for which one is still wanted and waits, with the
 * lock held and for a bounded time, until that processor has left its sleep;
 * leaving needs no lock.
 *
 * Inbox. A vCPU's IRR is written by its own processor only; messages and
 * device routes of other processors go to the inbox of the router's record.
 * The loop merges its own inbox at the top of every pass, inside the lock and
 * outside any VMRUN, and judges other vCPUs without writing them.
 *
 * No wake is lost: the waiter stores its run state, unlocks, fences and loads
 * its request word; a sender stores a request bit, fences and loads the
 * state (stock_vcpu_words.h). A sender that sees the vCPU asleep sends an NMI,
 * which is held until the sleep window opens. The request word is cleared at
 * the top of every pass, before any state behind it is read.
 */
#ifndef HV_STOCK_VCPU_WAIT_H
#define HV_STOCK_VCPU_WAIT_H
#include <stdint.h>
#include <intrin.h>
#include "stock_event.h"
#include "stock_smp_ipi.h"
#include "stock_smp_wait.h"
#include "stock_vcpu_words.h"

/** Value of StockVcpuWaitBoard.timekeeper when no processor has the role. */
#define STOCK_VCPU_WAIT_NOBODY UINT32_MAX
/** Bound of the hand-over: 1 s of the 100 ns reference counter. Not
 * measured. It has to stay below STOCK_BOARD_LOCK_HOLD_TICKS, because the
 * lock is held while it runs. */
#define STOCK_VCPU_WAIT_ANSWER_TICKS UINT64_C(10000000)

/** The facts about one vCPU that the wait reads, its own and every other one.
 * All pointers stay valid for the life of the board. Everything but `words`
 * is read and written inside the board lock only; while `*halted` is set, or
 * the vCPU waits for STARTUP, it is not in guest mode, so its VMCB, event
 * state and local APIC model are at rest. */
typedef struct {
    StockVcpuWords *words;      /**< request word and run state */
    StockSmpIpiVcpu *ipi;       /**< start state, INIT and STARTUP requests, inbox, local APIC model.
                                 * The wait writes its own record only (the merge) */
    const StockEvents *events;  /**< NMI pending and blocked */
    const uint8_t *vmcb;        /**< saved RFLAGS (570h) and virtual NMI bits (060h) */
    uint8_t *halted;            /**< set when HLT is retired, cleared by stock_vcpu_wait_due() */
    uint64_t *deadline_ns;      /**< published timer deadline in board ns; 0 = none. Written by the
                                 * owner's wait, read by the other processors */
} StockVcpuWaitView;

/** What the waits of one board share. */
typedef struct {
    const StockVcpuWaitView *vcpu; /**< `count` views; vCPU k is run by processor k */
    uint32_t count;                /**< 1 .. STOCK_SMP_IPI_MAX_VCPUS */
    uint32_t timekeeper;           /**< vCPU whose processor has the role, or STOCK_VCPU_WAIT_NOBODY */
} StockVcpuWaitBoard;

/** What the loop cannot decide. `ctx` is per processor. A returned stop name
 * is a static string and ends the run of the board. */
typedef struct {
    void *ctx;
    /** Take the board lock. NULL: held. A name: not held, also when the
     * waiter left the lock's queue because the board stop flag is set
     * (StockBoardLockStopped). */
    const char *(*lock)(void *ctx);
    void (*unlock)(void *ctx);
    /** The sleep window (STGI, HLT, CLGI) and the check of the kick counters
     * after it, without the lock. Returns after an NMI, or a name. */
    const char *(*sleep)(void *ctx);
    /** With the lock held: sample the board clock, advance the own local APIC
     * model, tick the RTC, run the scanout. An interrupt the sample raises for
     * a vCPU is sent like a message: its inbox, then EVENT and a kick as
     * `kick` does them. `*now_ns` receives the board time of the sample in the
     * unit of stock_apic_deadline(). */
    const char *(*sample)(void *ctx, uint64_t *now_ns);
    /** A sender's sequence on vCPU `vcpu`, the lock held: set the doorbells
     * (stock_vcpu_post), and kick the processor if it is in guest mode or
     * asleep. NULL, or the name of a board stop when the kick could not be
     * sent (the sender's ICR stays busy: "IPI PENDING"). The caller of kick
     * rings nobody after a name. */
    const char *(*kick)(void *ctx, unsigned vcpu, uint64_t bits);
    /** The board stop flag. Does not block. */
    int (*stopped)(void *ctx);
    /** Whether the RTC periodic interrupt is on (stock_vcpu_wait_rtc_on). */
    int (*rtc_on)(void *ctx);
    /** Reference counter, 100 ns units: bounds the hand-over. */
    uint64_t (*clock)(void *ctx);
} StockVcpuWaitOps;

/** How a wait ended. After a failed lock the caller reads the board stop flag
 * before it treats `stop` as a new stop: a waiter leaves the lock's queue for
 * a stop another processor took. */
typedef struct {
    const char *stop;  /**< NULL: the vCPU can run, or the board stop flag is set */
    uint32_t silent;   /**< with "PROCESSOR NO ANSWER": the vCPU whose processor did not answer */
    uint8_t locked;    /**< the board lock is held; 0 only after a failed lock */
} StockVcpuWaitResult;

/** Whether vCPU `v` can run: the wake condition of a halted vCPU and of one
 * that waits for STARTUP (file comment), and 1 for a started vCPU that is not
 * halted. Caller holds the board lock. Pure query. */
static inline int stock_vcpu_can_run(const StockVcpuWaitView *v)
{
    const StockSmpIpiVcpu *s = v->ipi;
    if (s->init_req || s->startup_req) return 1;
    if (s->life != StockVcpuStarted) return 0;
    if (!*v->halted) return 1;
    const uint32_t ctl = *(const volatile uint32_t *)(v->vmcb + StockEvtIntCtl);
    if ((s->apic->nmi || v->events->nmi_pending || (ctl & StockEvtVNmi)) && !v->events->nmi_blocked) return 1;
    const uint64_t rflags = *(const volatile uint64_t *)(v->vmcb + StockEvtRflags);
    if (!((rflags >> 9) & 1u)) return 0;
    /* Armed, by the test of stock_event_enter(): accepted, not yet taken. */
    if ((ctl & StockEvtVIrq) && !v->events->window && !v->events->deferred &&
        ((ctl & StockEvtVPrio) >> 16) > (s->apic->tpr >> 4)) return 1;
    return stock_smp_ipi_pending(s) != 0;
}

/** Step B of the loop, after an INIT or STARTUP has been applied: whether the
 * vCPU has to wait. Clears `*halted` when a halted vCPU has a wake. Caller
 * holds the board lock. */
static inline int stock_vcpu_wait_due(const StockVcpuWaitView *v)
{
    if (!stock_vcpu_can_run(v)) return 1;
    *v->halted = 0;
    return 0;
}

/** Whether the RTC periodic interrupt is on: PIE (register B bit 6) and a
 * rate 1..15 (register A bits 3:0), with the board's defaults for registers
 * the guest has not written. `cmos` and `written` are the guest's register
 * file (Q35LowRam). Pure query. */
static inline int stock_vcpu_wait_rtc_on(const uint8_t *cmos, const uint8_t *written)
{
    const uint8_t rb = written[0x0b] ? cmos[0x0b] : 0x02u;
    const uint8_t ra = written[0x0a] ? cmos[0x0a] : 0x26u;
    return (rb & 0x40u) && (ra & 0x0fu);
}

/** GUEST HLT: no vCPU can run and none has anything that could let it. The
 * RTC periodic interrupt is off; no vCPU has an unapplied INIT or STARTUP;
 * every started vCPU is halted, has no wake and no timer deadline. A vCPU in
 * guest mode, or between an exit and the lock, is not halted. A deadline or
 * the RTC keeps the board alive also when the interrupt it raises could not
 * wake anyone. Caller holds the board lock. Pure query. */
static inline int stock_vcpu_wait_board_dead(const StockVcpuWaitBoard *b, int rtc_on)
{
    if (rtc_on) return 0;
    for (unsigned k = 0; k < b->count; ++k) {
        const StockVcpuWaitView *v = &b->vcpu[k];
        if (stock_vcpu_can_run(v) || (v->ipi->life == StockVcpuStarted && stock_apic_deadline(v->ipi->apic))) return 0;
    }
    return 1;
}

/** Whether a timekeeper is wanted for vCPU `v`: it is in the wait, and it has
 * a published deadline or the RTC periodic interrupt is on. Caller holds the
 * board lock. Pure query. */
static inline int stock_vcpu_wait_timed(const StockVcpuWaitView *v, int rtc_on)
{
    return (rtc_on || *v->deadline_ns) && !stock_vcpu_can_run(v);
}

/** Ring TIMER and kick every sleeping vCPU whose published deadline is at or
 * before `now_ns`. The work of the timekeeper, and of step 5 of every exit.
 * Caller holds the board lock. A sleeper is rung again by the next sample
 * only while its state still reads Asleep (one that has left its sleep is on
 * its way to the lock); kicks do not accumulate.
 * @return NULL, or the stop name of a kick that failed; nobody after it was
 *   rung. */
static inline const char *stock_vcpu_wait_wake_due(const StockVcpuWaitBoard *b, uint64_t now_ns,
                                                   const StockVcpuWaitOps *ops)
{
    for (unsigned k = 0; k < b->count; ++k) {
        const StockVcpuWaitView *v = &b->vcpu[k];
        if (v->words->state == StockVcpuAsleep && *v->deadline_ns && now_ns >= *v->deadline_ns) {
            const char *stop = ops->kick(ops->ctx, k, STOCK_REQ_TIMER);
            if (stop) return stop;
        }
    }
    return 0;
}

/** The lowest sleeping vCPU for which a timekeeper is wanted, or
 * STOCK_VCPU_WAIT_NOBODY. A waiter that is not asleep is left out: it is on
 * its way to the lock and takes a free role itself. Caller holds the board
 * lock. */
static inline uint32_t stock_vcpu_wait_successor(const StockVcpuWaitBoard *b, int rtc_on)
{
    for (unsigned k = 0; k < b->count; ++k)
        if (b->vcpu[k].words->state == StockVcpuAsleep && stock_vcpu_wait_timed(&b->vcpu[k], rtc_on)) return k;
    return STOCK_VCPU_WAIT_NOBODY;
}

/** Write the role to vCPU `k` and ring its processor. A processor that could
 * not be rung is not left named. Caller holds the board lock.
 * @return NULL, or the stop name of the failed kick. */
static inline const char *stock_vcpu_wait_give(StockVcpuWaitBoard *b, uint32_t k, const StockVcpuWaitOps *ops)
{
    b->timekeeper = k;
    const char *stop = ops->kick(ops->ctx, k, STOCK_REQ_TIMEKEEP);
    if (stop) b->timekeeper = STOCK_VCPU_WAIT_NOBODY;
    return stop;
}

/** A processor that is about to enter the guest: give a free role to a
 * sleeper that needs one. A sleeper with a deadline takes a free role by
 * itself when it goes to sleep. What it cannot see is the RTC periodic
 * interrupt being switched on afterwards by a running vCPU: if that one then
 * never exits, nobody else samples the clock. No wait: the caller keeps
 * running and the named processor polls once it has the lock. Caller holds
 * the board lock.
 * @return NULL, or the stop name of a kick that failed. */
static inline const char *stock_vcpu_wait_cover(StockVcpuWaitBoard *b, const StockVcpuWaitOps *ops)
{
    if (b->timekeeper != STOCK_VCPU_WAIT_NOBODY || !ops->rtc_on(ops->ctx)) return 0;
    const uint32_t k = stock_vcpu_wait_successor(b, 1);
    return k == STOCK_VCPU_WAIT_NOBODY ? 0 : stock_vcpu_wait_give(b, k, ops);
}

/** Position in the loop. Each step touches what is shared without the lock at
 * most once, or runs under the lock. */
typedef enum {
    StockVcpuWaitTake = 0, /* lock held: clear the request word, merge the own inbox */
    StockVcpuWaitDecide,   /* lock held: stop, wake, hand-over, GUEST HLT */
    StockVcpuWaitPublish,  /* lock held: deadline, role, run state */
    StockVcpuWaitUnlock,
    StockVcpuWaitPause,    /* timekeeper only */
    StockVcpuWaitCheck,    /* the request word again, before sleeping */
    StockVcpuWaitSleep,
    StockVcpuWaitRouse,    /* run state back to host */
    StockVcpuWaitLock,     /* lock, sample, ring expired sleepers */
    StockVcpuWaitHandKick, /* lock held: ring the new timekeeper */
    StockVcpuWaitHandWait, /* lock held: until it has left its sleep */
    StockVcpuWaitDone
} StockVcpuWaitPhase;

/** One wait in progress, private to the waiting processor. */
typedef struct {
    StockVcpuWaitBoard *board;
    const StockVcpuWaitOps *ops;
    uint32_t self;           /**< own vCPU */
    uint32_t target;         /**< vCPU the role is handed to */
    StockVcpuWaitPhase phase;
    int rtc;                 /**< RTC periodic interrupt on, as read by this pass under the lock */
    const char *sleep_stop;  /**< stop name from the sleep, reported once the lock is back */
    StockSmpWait answer;     /**< bound of the hand-over */
    StockVcpuWaitResult result;
} StockVcpuWaitRun;

/** Start a wait of vCPU `self`. Caller holds the board lock. */
static inline void stock_vcpu_wait_begin(StockVcpuWaitRun *r, StockVcpuWaitBoard *board, unsigned self,
                                         const StockVcpuWaitOps *ops)
{
    r->board = board;
    r->ops = ops;
    r->self = self;
    r->target = STOCK_VCPU_WAIT_NOBODY;
    r->phase = StockVcpuWaitTake;
    r->rtc = 0;
    r->sleep_stop = 0;
    r->answer.start = r->answer.ticks = r->answer.spins = 0;
    r->result.stop = 0;
    r->result.silent = STOCK_VCPU_WAIT_NOBODY;
    r->result.locked = 1;
}

static inline int stock_vcpu_wait_finish(StockVcpuWaitRun *r, const char *stop, int locked)
{
    r->phase = StockVcpuWaitDone;
    r->result.stop = stop;
    r->result.locked = (uint8_t)locked;
    return 1;
}

/** Run one step of the loop. @return nonzero when the wait has ended and
 * r->result is valid. stock_vcpu_wait() is this until it ends. */
static inline int stock_vcpu_wait_step(StockVcpuWaitRun *r)
{
    StockVcpuWaitBoard *b = r->board;
    const StockVcpuWaitOps *o = r->ops;
    const StockVcpuWaitView *me = &b->vcpu[r->self];
    switch (r->phase) {
    case StockVcpuWaitTake:
        (void)stock_vcpu_take(me->words);
        stock_smp_ipi_merge(me->ipi);
        r->phase = StockVcpuWaitDecide;
        return 0;
    case StockVcpuWaitDecide: {
        if (o->stopped(o->ctx)) return stock_vcpu_wait_finish(r, 0, 1);
        r->rtc = o->rtc_on(o->ctx);
        if (stock_vcpu_can_run(me)) {
            if (b->timekeeper != r->self) return stock_vcpu_wait_finish(r, 0, 1);
            b->timekeeper = STOCK_VCPU_WAIT_NOBODY;
            r->target = stock_vcpu_wait_successor(b, r->rtc);
            if (r->target == STOCK_VCPU_WAIT_NOBODY) return stock_vcpu_wait_finish(r, 0, 1);
            r->phase = StockVcpuWaitHandKick;
            return 0;
        }
        if (stock_vcpu_wait_board_dead(b, r->rtc)) return stock_vcpu_wait_finish(r, "GUEST HLT", 1);
        r->phase = StockVcpuWaitPublish;
        return 0;
    }
    case StockVcpuWaitPublish: {
        *me->deadline_ns = me->ipi->life == StockVcpuStarted ? stock_apic_deadline(me->ipi->apic) : 0;
        int wanted = r->rtc || *me->deadline_ns; /* this vCPU is in the wait */
        for (unsigned k = 0; k < b->count && !wanted; ++k) wanted = stock_vcpu_wait_timed(&b->vcpu[k], 0);
        if (wanted && b->timekeeper == STOCK_VCPU_WAIT_NOBODY) b->timekeeper = r->self;
        else if (!wanted && b->timekeeper == r->self) b->timekeeper = STOCK_VCPU_WAIT_NOBODY;
        stock_vcpu_set_state(me->words, b->timekeeper == r->self ? StockVcpuPolling : StockVcpuAsleep);
        r->phase = StockVcpuWaitUnlock;
        return 0;
    }
    case StockVcpuWaitUnlock:
        o->unlock(o->ctx);
        r->phase = me->words->state == StockVcpuPolling ? StockVcpuWaitPause : StockVcpuWaitCheck;
        return 0;
    case StockVcpuWaitPause:
        _mm_pause();
        r->phase = StockVcpuWaitRouse;
        return 0;
    case StockVcpuWaitCheck:
        r->phase = stock_vcpu_requested(me->words) ? StockVcpuWaitRouse : StockVcpuWaitSleep;
        return 0;
    case StockVcpuWaitSleep:
        r->sleep_stop = o->sleep(o->ctx);
        r->phase = StockVcpuWaitRouse;
        return 0;
    case StockVcpuWaitRouse:
        stock_vcpu_set_state(me->words, StockVcpuHost);
        r->phase = StockVcpuWaitLock;
        return 0;
    case StockVcpuWaitLock: {
        const char *stop = o->lock(o->ctx);
        if (stop) return stock_vcpu_wait_finish(r, r->sleep_stop ? r->sleep_stop : stop, 0);
        if (r->sleep_stop) return stock_vcpu_wait_finish(r, r->sleep_stop, 1);
        uint64_t now_ns = 0;
        stop = o->sample(o->ctx, &now_ns);
        if (stop) return stock_vcpu_wait_finish(r, stop, 1);
        stop = stock_vcpu_wait_wake_due(b, now_ns, o);
        if (stop) return stock_vcpu_wait_finish(r, stop, 1);
        r->phase = StockVcpuWaitTake;
        return 0;
    }
    case StockVcpuWaitHandKick: {
        const char *stop = stock_vcpu_wait_give(b, r->target, o);
        if (stop) return stock_vcpu_wait_finish(r, stop, 1);
        r->answer = stock_smp_wait_begin(o->clock(o->ctx), STOCK_VCPU_WAIT_ANSWER_TICKS,
                                         stock_smp_wait_spins(STOCK_VCPU_WAIT_ANSWER_TICKS));
        r->phase = StockVcpuWaitHandWait;
        return 0;
    }
    case StockVcpuWaitHandWait:
        /* It cannot go back to sleep: that needs the lock held here. */
        if (b->vcpu[r->target].words->state != StockVcpuAsleep) return stock_vcpu_wait_finish(r, 0, 1);
        if (stock_smp_wait_poll(&r->answer, o->clock(o->ctx)) != StockSmpWaitRunning) {
            r->result.silent = r->target;
            return stock_vcpu_wait_finish(r, "PROCESSOR NO ANSWER", 1);
        }
        _mm_pause();
        return 0;
    default:
        return 1;
    }
}

/** Wait until vCPU `self` can run. The caller holds the board
 * lock, has set `*halted` for an HLT it retired, and found
 * stock_vcpu_wait_due() nonzero.
 * @return with the lock held unless `locked` is 0. `stop` NULL: go to step A
 *   again; the stop flag and the request are read there. Otherwise a stop
 *   name: "GUEST HLT", "PROCESSOR NO ANSWER", or what `lock`, `sleep`,
 *   `sample` or `kick` returned. */
static inline StockVcpuWaitResult stock_vcpu_wait(StockVcpuWaitBoard *board, unsigned self,
                                                  const StockVcpuWaitOps *ops)
{
    StockVcpuWaitRun r;
    stock_vcpu_wait_begin(&r, board, self, ops);
    while (!stock_vcpu_wait_step(&r)) {}
    return r.result;
}
#endif
