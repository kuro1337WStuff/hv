/** @file Making another processor leave guest mode or leave its wait: the
 * kick, a physical NMI message, and the accounting that keeps it from hiding
 * an NMI nobody here sent.
 *
 * Who calls what. A sender has written the state its request refers to
 * (inside the board lock) and calls stock_kick() or stock_kick_running().
 * The target calls stock_kick_enter_guest() before VMRUN,
 * stock_kick_exited() after #VMEXIT and stock_kick_sleep() to halt. The
 * last two open one of two windows with GIF = 1 (stock_kick.asm) and then
 * call stock_kick_check(). After an exit that is not 61h no window is opened
 * and nothing is checked, whatever `pending` says: a kick still on its way
 * is taken at the next 61h exit or in the next sleep.
 *
 * Why the NMI is not lost (AMD APM vol. 2, 24593 Rev. 3.46). In guest mode
 * the NMI intercept ends the guest and the NMI stays pending (§15.21.9 p.
 * 1021). In host mode GIF = 0 holds it until a window or the next VMRUN
 * sets GIF (§15.17 Table 15-10 p. 1015). The agreement about who has to
 * send is that of stock_vcpu_words.h.
 *
 * One kick outstanding. A sender sends only if it turned `pending` from
 * clear to set, and only the target clears it, in stock_kick_check(), after
 * it has counted an NMI. So two kicks are never pending in the target's one
 * NMI latch, `sent - taken` is 0 or 1 at every check, and an NMI beyond
 * that is not one of ours.
 *
 * Limit of the check. A foreign NMI is not seen in two cases: it is pending
 * at the target together with a kick (one latch, the two are taken as one),
 * or it is taken after the sender counted its kick and before the sender
 * wrote the ICR. It is then accepted as that kick, and the sender's own NMI
 * is still to come. That one is not necessarily reported: it may merge with
 * a further kick, or be accepted, unmerged, as a further kick that is
 * counted but not yet written, and the surplus moves on to that kick's NMI.
 * It is reported when an NMI arrives with no kick counted for it.
 */
#ifndef HV_STOCK_KICK_H
#define HV_STOCK_KICK_H
#include <stdint.h>
#include <intrin.h>
#include "stock_vcpu_words.h"
#include "stock_smp_host.h" /* stock_smp_x2apic_icr, STOCK_SMP_X2APIC_ICR_MSR */
#include "stock_smp_wait.h" /* stock_smp_wait_until */

/** The kick accounting of one physical processor. All zero is the cold
 * value. `taken` is written by the NMI gate through the address the target
 * hands to its window, so the record must not move while the processor runs.
 */
typedef struct {
    volatile long pending; /**< a kick is outstanding. Set by a sender (atomic test-and-set); cleared by the
                            *   target only, with one locked store in stock_kick_check() */
    volatile int64_t sent; /**< kicks sent to this processor. Written by the sender that set `pending`, with
                            *   a locked increment before its ICR write */
    volatile int64_t taken; /**< NMIs this processor took in a window. Written by this processor only: by
                             *   StockNmiGate with a locked increment, and with GIF = 0 by the run loop, which
                             *   adds those of the forced exit's window (stock_forced_exit.h) */
    uint64_t taken_seen; /**< value of `taken` at the last accepted check. Private to the target */
} StockKick;

/** NMI message (message type 100b) with a physical destination, no
 * shorthand, edge triggered, level asserted: APM vol. 2 §16.5 p. 1137 "The
 * Vector field is ignored", Table 16-4 p. 1138. */
#define STOCK_KICK_ICR_NMI UINT32_C(0x00004400)

/** Where stock_kick_send_nmi() sends. */
typedef struct {
    volatile uint32_t *mmio; /**< the sender's local APIC register page (identity mapped, uncached), or NULL
                              *   when the sender's APIC is in x2APIC mode */
    uint32_t apic_id;        /**< the target's APIC ID; in xAPIC mode below 255 */
    uint64_t (*clock)(void *ctx); /**< reference counter in 100 ns units, as stock_smp_wait_until() takes
                                   *   it; must not block. Called in xAPIC mode only */
    void *clock_ctx;         /**< argument of `clock` */
} StockKickIpi;

/** How a sender writes the NMI message to one processor. `ctx` is the
 * argument that stock_kick() and its siblings were given. */
typedef struct {
    int (*ready)(void *ctx); /**< 1: a message can be written now, after a bounded wait; 0: it cannot.
                              *   Writes nothing */
    void (*send)(void *ctx); /**< writes the message; cannot fail after ready() returned 1 */
} StockKickOps;

/** Longest wait for an idle xAPIC ICR, in the units of StockKickIpi.clock:
 * 100 ms, what stock_smp_ipi() (stock_smp.h) allows a message to stay
 * pending. */
#define STOCK_KICK_IPI_TICKS UINT64_C(1000000)

/** Wait condition: xAPIC ICR-low Delivery Status (bit 12) reads idle. */
static inline int stock_kick_icr_idle(void *mmio)
{
    return !(((volatile uint32_t *)mmio)[0x300 / 4] & (1u << 12));
}

/** StockKickOps.ready for a StockKickIpi.
 *
 * xAPIC mode: 1 once Delivery Status reads idle. It is tested once before the
 * wait starts, so an idle ICR costs one read and no clock reading; a busy one
 * is polled for at most STOCK_KICK_IPI_TICKS, on the clock, or on the poll
 * count if the clock stands still. APM vol. 2 §16.5 p. 1137: "The DS bit is
 * set to 1 when the local APIC has sent the IPI and is waiting for it to be
 * accepted by another local APIC (the ICR is not idle)", and "Code may
 * repeatedly write ICRL without polling the DS bit; all requested IPIs will
 * be delivered." The second sentence is about ICR low. Waiting for an idle
 * ICR is what makes a new destination in ICR high safe without relying on
 * more than that sentence and the definition of DS.
 *
 * x2APIC mode: always 1. The mode has no Delivery Status (§16.13 p. 1155).
 *
 * An ICR found idle stays idle until this processor writes it: nothing else
 * writes it, and GIF = 0 holds INTR, NMI, SMI and INIT pending (Table 15-10
 * p. 1015), so no handler runs in between.
 *
 * Preconditions: the sender's local APIC can send (software enabled on an
 * AP), and GIF = 0. */
static inline int stock_kick_ipi_ready(void *ctx)
{
    const StockKickIpi *ipi = (const StockKickIpi *)ctx;
    if (!ipi->mmio || stock_kick_icr_idle((void *)ipi->mmio)) return 1;
    return stock_smp_wait_until(ipi->clock, ipi->clock_ctx, STOCK_KICK_IPI_TICKS, stock_kick_icr_idle,
                                (void *)ipi->mmio) == StockSmpWaitMet;
}

/** StockKickOps.send for a StockKickIpi: write the sender's ICR once. xAPIC
 * mode: ICR high, then ICR low. x2APIC mode: one WRMSR 830h (Table 16-6 p.
 * 1152), which is not serializing (§16.11.2 p. 1153): the caller fences after
 * its last store, as stock_kick_send() does.
 *
 * Precondition: stock_kick_ipi_ready() returned 1 and this processor has not
 * written its ICR since; GIF = 0. */
static inline void stock_kick_send_nmi(void *ctx)
{
    const StockKickIpi *ipi = (const StockKickIpi *)ctx;
    if (!ipi->mmio) {
        __writemsr(STOCK_SMP_X2APIC_ICR_MSR, stock_smp_x2apic_icr(STOCK_KICK_ICR_NMI, ipi->apic_id));
        return;
    }
    ipi->mmio[0x310 / 4] = ipi->apic_id << 24;
    ipi->mmio[0x300 / 4] = STOCK_KICK_ICR_NMI; /* this store sends */
}

/** What a request for a kick came to.
 *
 * StockKickBlocked: the sender's ICR did not become ready. The caller turns it
 * into the named board stop "IPI PENDING". Nothing was counted or marked:
 * `pending` and `sent` of the target are as they were. The blocked ICR belongs
 * to the sender, not to the target: after the first Blocked that processor
 * sends no further kick, the stop's own included (each would wait out the
 * bound again); the stop's bounded waits cover whoever it did not reach. It is
 * a result, and not just a message left unwritten, because a wake kick has
 * nobody waiting for an answer: a lost one would be a silent hang. */
typedef enum {
    StockKickNotNeeded = 0, /* no message: the processor looks by itself, or a kick is outstanding */
    StockKickSent,          /* the NMI message was written */
    StockKickBlocked        /* the message could not be written: stop the board */
} StockKickSendResult;

/** Send one kick unless one is outstanding, after the request was posted
 * (stock_vcpu_post). `ops` and `ctx` as for stock_kick().
 *
 * Order: read `pending`; ask ops->ready; test-and-set `pending`, which
 * decides; count; fence; ops->send. Only the fence lies between the count and
 * the write, so the gap in which a foreign NMI passes for this kick does not
 * contain the wait. The first read only spares the wait. Reading `pending`
 * set is as good as a failed test-and-set: the read follows the request's
 * locked OR and MFENCE, so the target's clear comes later, and the target
 * loads the request word after that clear. Reading it clear decides
 * nothing. */
static inline StockKickSendResult stock_kick_send(StockKick *target, const StockKickOps *ops, void *ctx)
{
    if (target->pending) return StockKickNotNeeded;
    if (!ops->ready(ctx)) return StockKickBlocked;
    if (_InterlockedCompareExchange(&target->pending, 1, 0) != 0) return StockKickNotNeeded;
    _InterlockedIncrement64(&target->sent);
    /* Before the ICR write, after the last store: a WRMSR to the x2APIC ICR
     * may otherwise complete before the increment is visible, and the target
     * would count an NMI that `sent` does not include. The xAPIC store needs
     * no fence; both modes use one sequence. */
    _mm_mfence();
    ops->send(ctx);
    return StockKickSent;
}

/** Post doorbells to a vCPU and make its processor look, if it cannot by
 * itself: in guest mode or asleep. In every other state the processor reads
 * the request word before it enters the guest or sleeps.
 *
 * The caller has written the state behind `bits`, inside the board lock.
 * @param target_words  request word and run state of the target vCPU.
 * @param target        kick accounting of the processor that runs it.
 * @param bits          one or more STOCK_REQ_*.
 * @param ops           writes the NMI message to that processor
 *                      (stock_kick_ipi_ready, stock_kick_send_nmi); each is
 *                      called at most once.
 * @param ctx           argument of both (a StockKickIpi).
 * @return StockKickSent, StockKickNotNeeded (none was needed or one is
 *   outstanding) or StockKickBlocked (stop the board). */
static inline StockKickSendResult stock_kick(StockVcpuWords *target_words, StockKick *target, uint64_t bits,
                                             const StockKickOps *ops, void *ctx)
{
    const StockVcpuState state = stock_vcpu_post(target_words, bits);
    if (state != StockVcpuInGuest && state != StockVcpuAsleep) return StockKickNotNeeded;
    return stock_kick_send(target, ops, ctx);
}

/** stock_kick() that leaves a sleeper asleep: kicks only a vCPU in guest
 * mode. For a request a sleeper may find at its next wake, such as the world
 * stop before a nested-table edit, which waits only for guest mode. */
static inline StockKickSendResult stock_kick_running(StockVcpuWords *target_words, StockKick *target, uint64_t bits,
                                                     const StockKickOps *ops, void *ctx)
{
    if (stock_vcpu_post(target_words, bits) != StockVcpuInGuest) return StockKickNotNeeded;
    return stock_kick_send(target, ops, ctx);
}

typedef enum {
    StockKickNone = 0, /* no NMI was taken since the last accepted one */
    StockKickTaken,    /* the outstanding kick was taken; `pending` is clear again */
    StockKickForeign,  /* an NMI nobody here sent: stop */
    StockKickNotTaken  /* stock_kick_absorb() only: the pending NMI was never taken: stop */
} StockKickResult;

/** Stop reason of a result, or NULL when the result is not a stop. */
static inline const char *stock_kick_stop_name(StockKickResult result)
{
    return result == StockKickForeign ? "PHYSICAL NMI" : result == StockKickNotTaken ? "NMI NOT TAKEN" : NULL;
}

/** The check that follows every window. Called by the processor that owns
 * `kick`, after the window's CLGI: before it takes the board lock, or with the
 * lock held behind the one window that opens there (stock_fexit_replace,
 * stock_uefi.h). It needs no lock. The only place that clears `pending`.
 *
 * Accepts exactly one new NMI that `sent` includes while `pending` is set.
 * Anything else that advanced `taken` is StockKickForeign and leaves the
 * record unchanged. `taken` is read first: an NMI counted there was sent
 * after its sender's stores, so the later loads see them (APM vol. 2 §7.2 p.
 * 653, loads are not reordered). */
static inline StockKickResult stock_kick_check(StockKick *kick)
{
    const uint64_t taken = (uint64_t)kick->taken;
    _ReadWriteBarrier();
    if (taken == kick->taken_seen) return StockKickNone;
    const uint64_t sent = (uint64_t)kick->sent;
    _ReadWriteBarrier();
    if (taken - kick->taken_seen != 1 || sent != taken || !kick->pending) return StockKickForeign;
    kick->taken_seen = taken;
    _InterlockedExchange(&kick->pending, 0);
    return StockKickTaken;
}

/** Window passes stock_kick_absorb() makes before it gives up. Proposed
 * value, not measured: it answers the unread rule at which instruction
 * boundary after STGI a held NMI is recognised. */
#define STOCK_KICK_ABSORB_PASSES 64u

/** Take the NMI that ended the guest. Only after a #VMEXIT with EXITCODE
 * 61h, where the NMI "is still pending" (APM vol. 2 Table 15-13 p. 1021);
 * after any other exit there may be none and this would stop the board.
 * GIF = 0 on entry and on return.
 * @param passes  STOCK_KICK_ABSORB_PASSES.
 * @param window  StockAbsorbWindow.
 * @return StockKickTaken, StockKickForeign, or StockKickNotTaken after
 *   `passes` windows in which `taken` did not advance. */
static inline StockKickResult stock_kick_absorb(StockKick *kick, unsigned passes,
                                                void (*window)(volatile int64_t *taken))
{
    while (passes--) {
        window(&kick->taken);
        const StockKickResult result = stock_kick_check(kick);
        if (result != StockKickNone) return result;
    }
    return StockKickNotTaken;
}

/* The target's three places where it is interleaved with senders without the
 * board lock. The run loop calls these, so that the order inside them is the
 * order lab/tests/stock_kick_test.c explores. `release` releases the board
 * lock (stock_board_lock_release) and must not block; the caller takes the
 * lock again itself after the function returns. */

/** Step D: publish "in guest", release the lock, look at the request word
 * once more. Called with the lock held, immediately before VMRUN.
 * @return 1: VMRUN may follow; the vCPU is StockVcpuInGuest until
 *   stock_kick_exited(). 0: a request arrived; no VMRUN may follow, the vCPU
 *   is StockVcpuHost again. `pending` is not touched in either case. */
static inline int stock_kick_enter_guest(StockVcpuWords *words, void (*release)(void *ctx), void *ctx)
{
    stock_vcpu_set_state(words, StockVcpuInGuest);
    release(ctx);
    if (!stock_vcpu_requested(words)) return 1;
    stock_vcpu_set_state(words, StockVcpuHost);
    return 0;
}

/** EXITCODE of a physical NMI (VMEXIT_NMI, stock_exit_table.h). */
#define STOCK_KICK_EXIT_NMI UINT64_C(0x61)

/** Step F: the vCPU left the guest. Publishes StockVcpuHost and, only after
 * EXITCODE 61h, takes the pending NMI and checks it; after any other exit no
 * window is opened and `pending` stays as it is. Called without the lock,
 * GIF = 0.
 * @param passes,window  as stock_kick_absorb().
 * @return StockKickNone (every other exit), StockKickTaken, or a stop. */
static inline StockKickResult stock_kick_exited(StockVcpuWords *words, StockKick *kick, uint64_t exitcode,
                                                unsigned passes, void (*window)(volatile int64_t *taken))
{
    stock_vcpu_set_state(words, StockVcpuHost);
    return exitcode == STOCK_KICK_EXIT_NMI ? stock_kick_absorb(kick, passes, window) : StockKickNone;
}

/** The sleep of a vCPU that nothing can wake yet (not the timekeeper's
 * polling wait). Called with the lock held, returns without it.
 * @param window  StockSleepWindow.
 * @return StockKickTaken after a kick; StockKickNone when a request was
 *   already there (no sleep) or the HLT ended without an NMI (an SMI whose
 *   handler does not resume the halt, APM vol. 3 HLT p. 1714);
 *   StockKickForeign: stop. The vCPU is StockVcpuHost on return. */
static inline StockKickResult stock_kick_sleep(StockVcpuWords *words, StockKick *kick, void (*release)(void *ctx),
                                               void *ctx, void (*window)(volatile int64_t *taken))
{
    StockKickResult result = StockKickNone;
    stock_vcpu_set_state(words, StockVcpuAsleep);
    release(ctx);
    if (!stock_vcpu_requested(words)) {
        window(&kick->taken);
        result = stock_kick_check(kick);
    }
    stock_vcpu_set_state(words, StockVcpuHost);
    return result;
}

/* stock_kick.asm. The two windows are the only code of the run loop that
 * executes with GIF = 1. Both are entered with GIF = 0 and host RFLAGS.IF =
 * 0, after the entry stub has returned (the host's GDT, IDT and TR in
 * force), with StockNmiGate installed as vector 2, and return with GIF = 0. */

/** STGI, NOP, CLGI: takes an NMI that is already pending.
 * @param taken  `taken` of this processor's StockKick. */
extern void StockAbsorbWindow(volatile int64_t *taken);
/** STGI, HLT, CLGI: sleeps until an NMI arrives (an SMI may end it too).
 * The caller has published StockVcpuAsleep and found its request word zero
 * (stock_vcpu_requested).
 * @param taken  `taken` of this processor's StockKick. */
extern void StockSleepWindow(volatile int64_t *taken);
/** The vector-2 gate target of every processor's IDT (IST as that
 * processor's other gates). Never called. */
extern void StockNmiGate(void);

/* What StockNmiGate needs from the image that links it. */

/** Nonzero once the board is stopped; zero before. While it is set, an NMI
 * that arrives outside the windows is a late kick and is dropped, so that
 * the processor can go on parking or cleaning up. The stopping processor
 * sets it before it sends anything more. Defined by the image. */
extern volatile long StockNmiBoardStop;
/** The fail-stop of a processor that took an NMI outside the windows with
 * StockNmiBoardStop clear. Entered by a jump from the gate, not a call: the
 * interrupt frame is at RSP (RIP, CS, RFLAGS, RSP, SS), every register is as
 * interrupted, NMIs stay masked. Never returns and never executes IRET.
 * Defined by the image. */
extern void StockNmiStop(void);
#endif
