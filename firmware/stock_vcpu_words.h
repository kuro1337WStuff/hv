/** @file The two words per vCPU that processors of one board exchange without
 * the board lock: a request word ("look at your state") and a run state
 * ("where is this vCPU now").
 *
 * Request word. Every bit is a doorbell and carries nothing else. What it
 * refers to is a field of the board or of the vCPU, written inside the board
 * lock before the bit is set; that field is the only source of truth.
 * Whoever wants attention sets bits. Only the vCPU's own processor clears,
 * the whole word at once, inside the board lock, and reads the state behind
 * all bits afterwards. So a bit set before the clear refers to state the
 * owner reads after it, and a bit set later is still set when the owner looks
 * again with stock_vcpu_requested().
 *
 * Run state. Written by the vCPU's own processor only.
 *
 * The agreement without the lock. The owner stores its state, fences, then
 * loads the request word (stock_vcpu_set_state, stock_vcpu_requested). A
 * sender sets the bit, fences, then loads the state (stock_vcpu_post). AMD APM
 * vol. 2 (24593 Rev. 3.46) §7.2 p. 654: "Where sequential consistency is
 * needed (for example in Dekker's algorithm for mutual exclusion), an MFENCE
 * instruction should be used between the store and the subsequent load, or a
 * locked access, such as XCHG, should be used for the store." At least one of
 * the two therefore sees the other: the owner does not enter the guest or
 * sleep, or the sender learns that it has to kick. Both words are naturally
 * aligned in normal WB memory (§7.3.2 p. 659).
 *
 * This header decides nothing: when to kick is stock_kick.h, when to wait is
 * stock_vcpu_wait.h. No MSR, port or APIC access; its only special
 * instructions are LOCK OR, XCHG and MFENCE.
 */
#ifndef HV_STOCK_VCPU_WORDS_H
#define HV_STOCK_VCPU_WORDS_H
#include <stdint.h>
#include <intrin.h>

/** Doorbells, with the state each refers to. */
#define STOCK_REQ_EVENT    (UINT64_C(1) << 0) /* local APIC model: IRR bits, NMI latch */
#define STOCK_REQ_INIT     (UINT64_C(1) << 1) /* StockSmpIpiVcpu.init_req */
#define STOCK_REQ_STARTUP  (UINT64_C(1) << 2) /* StockSmpIpiVcpu.startup_req, startup_vector */
#define STOCK_REQ_PAUSE    (UINT64_C(1) << 3) /* a processor changes the nested tables */
#define STOCK_REQ_TIMER    (UINT64_C(1) << 4) /* the board clock passed this vCPU's deadline */
#define STOCK_REQ_TIMEKEEP (UINT64_C(1) << 5) /* the timekeeper slot of the board */
#define STOCK_REQ_STOP     (UINT64_C(1) << 6) /* the stop record of the board */

typedef enum {
    StockVcpuHost = 0, /* host mode: takes or holds the board lock before it acts */
    StockVcpuInGuest,  /* set before VMRUN, left after #VMEXIT */
    StockVcpuAsleep,   /* waits in HLT; a kick ends it, an SMI may too: the wait goes round */
    StockVcpuPolling,  /* waits as the timekeeper; reads its request word by itself */
    StockVcpuParked    /* after the board stop; never runs again */
} StockVcpuState;

/** All zero is the cold value: no request, host mode. */
typedef struct {
    volatile int64_t request;
    volatile long state; /* StockVcpuState */
} StockVcpuWords;

/** Sender: set doorbells, then report where the vCPU is. The caller has
 * written the state behind the bits, inside the board lock.
 * @param bits  one or more STOCK_REQ_*.
 * @return the run state as loaded after the bits were visible. */
static inline StockVcpuState stock_vcpu_post(StockVcpuWords *w, uint64_t bits)
{
    _InterlockedOr64(&w->request, (int64_t)bits);
    _mm_mfence();
    return (StockVcpuState)w->state;
}

/** Owner, inside the board lock: take and clear every doorbell. Read the
 * state behind them after this call, never before. */
static inline uint64_t stock_vcpu_take(StockVcpuWords *w)
{
    return (uint64_t)_InterlockedExchange64(&w->request, 0);
}

/** Owner: publish the run state. A plain store; what the owner wrote before
 * is visible first (APM vol. 2 §7.2 p. 653: stores are not reordered). */
static inline void stock_vcpu_set_state(StockVcpuWords *w, StockVcpuState state)
{
    _ReadWriteBarrier();
    w->state = (long)state;
    _ReadWriteBarrier();
}

/** Owner, after stock_vcpu_set_state() and outside the board lock: whether a
 * doorbell is set. Contains the fence of the agreement above. Nonzero means
 * do not enter the guest and do not sleep. Clears nothing. */
static inline int stock_vcpu_requested(const StockVcpuWords *w)
{
    _mm_mfence();
    return w->request != 0;
}
#endif
