/** @file The world stop around a change of the shared nested page table: what
 * the processor that changes the tables does around the change, and what every
 * processor does before it enters the guest again.
 *
 * All vCPUs of a board run on one nested root, so a change concerns the
 * translations every processor has cached, and the processor does not tell the
 * others: AMD APM vol. 2 (24593 Rev. 3.46) §5.5 p. 622, "A change to any
 * paging data-structure entry is not automatically reflected in the TLB".
 * INVLPGA cannot invalidate a nested translation by guest-physical address
 * (§15.16.2 p. 1014), so each processor flushes its guest translations with
 * TLB_CONTROL of its own next VMRUN (§15.16.1 p. 1014). Code that decides from
 * guest memory content also needs that no other vCPU executes while it
 * decides.
 *
 * The processor that changes the tables, holding the board lock from the first
 * call to the last:
 *   1 end, without a world stop, the faults that need none and change no
 *     table: those stock_npf_gate() settles itself (done = TRUE, among them a
 *     spurious, an unexplained and a terminal fault), a device access that
 *     stock_mmio_mov_exit() retires, and a write that
 *     stock_shadow_write_stop() refuses. The gate alone does not sort them: it
 *     returns done = FALSE for a device fault as for a missing page;
 *   2 stock_npt_world_stop(), after those checks and before the first handler
 *     that may store to a table: afterwards no other vCPU is in guest mode,
 *     and none can get there while the lock is held. Every fault still open
 *     takes it, whether it ends in a table change or not. One of them is a
 *     device access: a write to read-only CODE flash, which
 *     stock_flash_noop_write() retires among the later handlers without a
 *     table change. It stops the others without need, which costs time and is
 *     safe;
 *   3 stock_npt_world_edit_check(), then the handlers, which request a flush
 *     in the editor's VMCB with every change they make;
 *   4 stock_npt_world_release(): the epoch of the tables moves when they
 *     changed.
 * Every processor, at every entry, inside the lock:
 *   C stock_npt_world_flush(), and stock_npt_world_entry_check() before VMRUN.
 *
 * The editor clears no request bit. STOCK_REQ_PAUSE is cleared by its owner
 * with the rest of the word, after it took the lock again; by then the change
 * is complete, and step C is what concerns the owner.
 *
 * One vCPU: nobody is posted or kicked, the clock is not read, and step C and
 * the entry check do nothing, so no VMCB byte differs from a board without
 * this header. The flush after a change is the one the editor's handlers
 * requested.
 *
 * Pure: time and the NMI message come in through callbacks.
 * lab/tests/stock_smp_npt_test.c explores the interleavings of these
 * functions on two and on three processors.
 */
#ifndef HV_STOCK_NPT_WORLD_H
#define HV_STOCK_NPT_WORLD_H
#include <stdint.h>
#include "stock_kick.h"
#include "stock_npt_invalidate.h"
#include "stock_smp_npt.h"
#include "stock_smp_wait.h"
#include "stock_vcpu_words.h"

/** Longest wait for the other vCPUs to leave guest mode, in units of the
 * clock of StockNptWorldOps (100 ns): 1 s. Proposed value, not measured. It
 * is part of one hold of the board lock, so it must stay below that bound
 * (STOCK_BOARD_LOCK_HOLD_TICKS). */
#define STOCK_NPT_WORLD_ANSWER_TICKS UINT64_C(10000000)

/** What a world stop uses of one vCPU. */
typedef struct {
    StockVcpuWords *words; /**< its request word and run state */
    StockKick *kick;       /**< kick accounting of the processor that runs it */
    void *ipi;             /**< argument of the kick operations from the calling processor to that one */
} StockNptWorldVcpu;

/** The board as one processor sees it. The index is the vCPU number, not the
 * slot of the processor that runs the vCPU. The two words are the board's and
 * are written only by the holder of the board lock; all zero is their cold
 * value. */
typedef struct {
    const StockNptWorldVcpu *vcpu; /**< `count` entries */
    uint32_t count;                /**< vCPUs of the board, at least 1 */
    volatile uint32_t *editor;     /**< number + 1 of the vCPU that is changing the tables, 0: none */
    StockSmpShoot *shoot;          /**< epoch of the tables */
} StockNptWorld;

/** What the calling processor supplies. */
typedef struct {
    const StockKickOps *kick;       /**< ready and send of the NMI message; get StockNptWorldVcpu.ipi */
    uint64_t (*clock)(void *ctx);   /**< 100 ns units, as stock_smp_wait_until() takes it; must not block */
    void *clock_ctx;                /**< argument of `clock` */
} StockNptWorldOps;

/** Result of stock_npt_world_stop() and stock_npt_world_edit_check(). */
typedef struct {
    const char *stop; /**< NULL: no other vCPU is in guest mode; else the board stop */
    uint32_t vcpu;    /**< "PROCESSOR NO ANSWER": the lowest vCPU still in guest mode, whose processor did
                       *   not answer. "IPI PENDING": the vCPU the message was for. "NPT EDIT WITH
                       *   PROCESSOR IN GUEST": the lowest vCPU found there. Else unused */
} StockNptWorldResult;

/** The lowest vCPU other than `self` whose state is in guest mode, or
 * `count`. */
static inline uint32_t stock_npt_world_guest(const StockNptWorld *w, uint32_t self)
{
    for (uint32_t i = 0; i < w->count; ++i)
        if (i != self && w->vcpu[i].words->state == StockVcpuInGuest) return i;
    return w->count;
}

/** Argument of stock_npt_world_quiet(). */
typedef struct {
    const StockNptWorld *world;
    uint32_t self;
} StockNptWorldWait;

/** Wait condition: no other vCPU is in guest mode. */
static inline int stock_npt_world_quiet(void *arg)
{
    const StockNptWorldWait *a = (const StockNptWorldWait *)arg;
    return stock_npt_world_guest(a->world, a->self) == a->world->count;
}

/** Stop the other vCPUs: record the editor, set STOCK_REQ_PAUSE for every
 * other vCPU, kick those in guest mode, and wait until none is. A sleeper is
 * left asleep (stock_kick_running): it is not in guest mode and reads the
 * epoch before it enters. A vCPU that is queued for the lock or running its
 * host side has left guest mode and counts as an answer.
 *
 * The caller holds the board lock, which is why no vCPU can enter the guest
 * after this returns until it releases the lock. It must not hold anything a
 * target needs to leave guest mode.
 *
 * The wait ends after STOCK_NPT_WORLD_ANSWER_TICKS, or after the poll bound
 * of stock_smp_wait.h when the clock stands still. A blocked message is the
 * sender's own ICR: nothing more is sent and nothing is waited for.
 * @param self  number of the calling processor's vCPU, below `count`.
 * @return stop NULL, or "IPI PENDING" or "PROCESSOR NO ANSWER". After a stop
 *   the editor stays recorded and the tables must not be changed. */
static inline StockNptWorldResult stock_npt_world_stop(const StockNptWorld *w, uint32_t self,
                                                       const StockNptWorldOps *ops)
{
    StockNptWorldResult r = { 0, 0 };
    *w->editor = self + 1u;
    for (uint32_t i = 0; i < w->count; ++i) {
        if (i == self) continue;
        const StockNptWorldVcpu *v = &w->vcpu[i];
        if (stock_kick_running(v->words, v->kick, STOCK_REQ_PAUSE, ops->kick, v->ipi) == StockKickBlocked) {
            r.stop = "IPI PENDING";
            r.vcpu = i;
            return r;
        }
    }
    StockNptWorldWait wait = { w, self };
    if (stock_npt_world_quiet(&wait)) return r;
    (void)stock_smp_wait_until(ops->clock, ops->clock_ctx, STOCK_NPT_WORLD_ANSWER_TICKS, stock_npt_world_quiet,
                               &wait);
    r.vcpu = stock_npt_world_guest(w, self);
    if (r.vcpu != w->count) r.stop = "PROCESSOR NO ANSWER";
    return r;
}

/** The editor's self-check, immediately before the handlers may store to a
 * table: one pass over the vCPUs, which reads each state once. The caller
 * prints `vcpu` and does not look again: the vCPU that caused the stop may
 * have left guest mode by then.
 * @return stop NULL, or "NPT EDIT WITH PROCESSOR IN GUEST". */
static inline StockNptWorldResult stock_npt_world_edit_check(const StockNptWorld *w, uint32_t self)
{
    StockNptWorldResult r = { 0, stock_npt_world_guest(w, self) };
    if (r.vcpu != w->count) r.stop = "NPT EDIT WITH PROCESSOR IN GUEST";
    return r;
}

/** End the change: move the epoch when the handlers changed a table, and
 * record that nobody is editing. No request bit is cleared. Called after a
 * successful stock_npt_world_stop(), with the lock still held.
 * @param vmcb  the editor's VMCB, as the handlers left it. */
static inline void stock_npt_world_release(const StockNptWorld *w, const UINT8 *vmcb)
{
    if (stock_smp_npt_may_have_changed(vmcb[StockVmcbTlbControl])) (void)stock_smp_shoot_begin(w->shoot);
    *w->editor = 0;
}

/** Step C of every entry, inside the lock: ask for a flush when the tables
 * changed since this vCPU last asked. With one vCPU there is no other
 * processor's change to learn of, and nothing is written.
 *
 * The record moves when the flush is requested, not when it happens, so the
 * request has to stay in the VMCB until a VMRUN has executed it: the loop
 * clears TLB_CONTROL after an exit, not after an entry it gave up.
 * @param flush_seen  the vCPU's own record; STOCK_SMP_SHOOT_NEVER before its
 *                    first entry, so that the first entry flushes: the ASID
 *                    may have been used on this processor before.
 * @param vmcb,caps   as stock_tlb_request(). */
static inline void stock_npt_world_flush(const StockNptWorld *w, uint64_t *flush_seen, UINT8 *vmcb,
                                         const StockTlbCaps *caps)
{
    if (w->count > 1 && stock_smp_shoot_publish(stock_smp_shoot_load(w->shoot), flush_seen))
        stock_tlb_request(vmcb, caps);
}

/** Before VMRUN, inside the lock: an entry either has seen the current epoch
 * or flushes. Catches a path to VMRUN that left step C out.
 * @return NULL, or the board stop "ENTRY WITH STALE EPOCH". */
static inline const char *stock_npt_world_entry_check(const StockNptWorld *w, uint64_t flush_seen,
                                                      const UINT8 *vmcb)
{
    if (w->count == 1 || flush_seen == stock_smp_shoot_load(w->shoot) || vmcb[StockVmcbTlbControl] != StockTlbNone)
        return 0;
    return "ENTRY WITH STALE EPOCH";
}
#endif
