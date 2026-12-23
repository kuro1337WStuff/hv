/** @file Exit-cost profile of the stock single-BSP run loop: per-EXITCODE
 * count and host TSC cycles from #VMEXIT to the next VMRUN, in fixed static
 * memory. AMD APM vol. 2 §15.6 (#VMEXIT stores EXITCODE at VMCB 070h) and
 * Appendix C Table C-1 (code ranges); vol. 3 RDTSC.
 *
 * What is measured. The run loop calls stock_xprof_exit() once per exit it
 * dispatches and stock_xprof_enter() immediately before each
 * stock_switch_enter(). One TSC sample ends an interval and starts the next,
 * so host + guest + serial cycles equal the elapsed TSC of the window.
 *  - "host cycles" of an exit = C dispatch time between those two calls. It
 *    excludes the entry stub (XSAVE/XRSTOR, VMSAVE/VMLOAD, VMRUN itself),
 *    which lands in "guest cycles".
 *  - HLT (78h) includes the idle wait for the next interrupt, and a kind
 *    whose handler prints on the serial port includes that output.
 *  - The fast-path row is empty. Every #VMEXIT reaches C and has a kind[]
 *    cell: the entry stub (stock_switch.asm) retires none itself. It used
 *    to retire CR8 exits in a loop and reported them as fast_count /
 *    fast_cycles. A CR8 write intercepted for a nonzero TPR sub-class
 *    now counts in row 18h (stock_event.h). The wire layout and the
 *    serial table keep both fast-path fields, always zero, so that
 *    guest clients and the result scripts built for layout 2 read on
 *    unchanged (stock_exit_profile_wire.h).
 * The profile reads no guest state and writes none; it only samples the TSC.
 *
 * Several vCPUs. Each has a timeline of its own, on its processor's TSC; no
 * sample of one processor is ever subtracted from another's. The board lock
 * is held while a timeline is updated, and while the wire or a dump the guest
 * asked for reads them; the stop dump reads them without it
 * (stock_xprof_dump). Time from a #VMEXIT to the lock take is lock_cycles,
 * neither guest nor host, so per vCPU host + guest + lock + serial equal its
 * elapsed TSC. A window is the sum over the vCPUs, and the wire and serial
 * layout is 4 instead of 2.
 *
 * Compile with HV_WITH_EXIT_PROFILE=0 to remove the table, the hooks and the
 * wire handler (slot 33 then stays REJECTED). Layout 2 is unchanged.
 * stock_switch.asm has no part in the profile: both builds use the same
 * stub. The includer supplies UINT8, UINT32 and UINT64; no CRT, intrinsic
 * or allocation is used outside the STOCK_XPROF_* hook macros. */
#ifndef HV_STOCK_EXIT_PROFILE_H
#define HV_STOCK_EXIT_PROFILE_H
#include "stock_exit_profile_wire.h"

#include "hv_config.h" /* HV_WITH_EXIT_PROFILE: debug and bench on, release off */

#if HV_WITH_EXIT_PROFILE
/* Table C-1, APM 24593 r3.46: 000h-0A6h (CR/DR access .. IDLE_HLT),
 * 400h-407h (NPF .. PML_FULL) and -1 (VMEXIT_INVALID). Every other value,
 * including the SEV-only -2..-4 and codes a later revision may add, is
 * counted in the overflow bucket; it is never used as an index. */
#define STOCK_XPROF_LOW_LAST   0xa6ull
#define STOCK_XPROF_NPF_FIRST  0x400ull
#define STOCK_XPROF_NPF_LAST   0x407ull
#define STOCK_XPROF_INVALID    (~0ull)
#define STOCK_XPROF_LOW_KINDS  ((unsigned)STOCK_XPROF_LOW_LAST + 1u)
#define STOCK_XPROF_NPF_KINDS  ((unsigned)(STOCK_XPROF_NPF_LAST - STOCK_XPROF_NPF_FIRST) + 1u)
/** In-table kinds; index STOCK_XPROF_KINDS is the overflow bucket. */
#define STOCK_XPROF_KINDS      (STOCK_XPROF_LOW_KINDS + STOCK_XPROF_NPF_KINDS + 1u)
/** The cell of entries given up before VMRUN. It is behind the overflow
 * bucket, stock_xprof_kind() never returns it, and an aborted entry is not a
 * #VMEXIT: it is in no exit count. */
#define STOCK_XPROF_ABORTED    (STOCK_XPROF_KINDS + 1u)
#define STOCK_XPROF_CELLS      (STOCK_XPROF_KINDS + 2u)
#define STOCK_XPROF_REQ_NOTE   1u
#define STOCK_XPROF_REQ_DUMP   2u
/** Most tables and most NOTE lines a run prints on the guest's request; later
 * requests are refused. hvbench asks for one table, and for one line for each
 * of its workloads. The stop dump is not counted. */
#define STOCK_XPROF_DUMPS      64u
#define STOCK_XPROF_NOTES      1024u

typedef struct { UINT64 count, cycles; } StockXprofCell;

/** Monotonic accumulators; every field is a UINT64 (copied word-wise). */
typedef struct {
    StockXprofCell kind[STOCK_XPROF_CELLS];
    UINT64 host_cycles, guest_cycles, serial_cycles, tsc_backward;
    UINT64 lock_cycles; /**< #VMEXIT or abort -> board lock held */
} StockXprofTable;

/** The exit profile is two records with two owners. */

/** One vCPU's timeline of #VMEXIT / VMRUN intervals (StockVcpu.xprof),
 * sampled by the loop that runs that vCPU. All zero is the cold state. */
typedef struct {
    StockXprofTable live; /**< since first guest entry */
    StockXprofTable base; /**< copy of live taken by MARK */
    UINT64 overflow_last; /**< EXITCODE of the most recent overflow exit */
    UINT64 enter_tsc, exit_tsc, first_tsc, first_ref, base_tsc, base_ref, base_total;
    /** L1 pointer to the run loop's latest reference-clock sample (100 ns
     * ticks); null until the first entry. Never a guest pointer. */
    const UINT64 *ref_now;
    unsigned pending_kind; /**< kind of the exit being dispatched */
    UINT8 started, running, pending, marked, mark_pending;
    UINT8 lock_due; /**< the pending exit has not been through the lock */
    StockXprofVcpuRow latched; /**< this vCPU's row of the wire client's latch */
} StockXprofTimeline;

/** The timelines of a board's vCPUs, as the caller keeps them: timeline[i]
 * is vCPU i's. A count below 2 means one vCPU, the one that asks; the table
 * is not read then. All zero is that case. */
typedef struct {
    StockXprofTimeline *const *timeline;
    unsigned count; /**< at most STOCK_XPROF_VCPUS_MAX */
} StockXprofSet;

/** What the wire client latched and asked to have printed, and the board's
 * timelines. The client is one per board. All zero is the cold state. */
typedef struct {
    StockXprofSet board;
    UINT8 latched, serial_request;
    UINT32 dumps, notes;   /**< granted so far (STOCK_XPROF_DUMPS, STOCK_XPROF_NOTES) */
    UINT32 rows;           /**< valid entries of row[] */
    UINT32 vcpu_rows;      /**< latched vCPU rows (timeline->latched); 0 in layout 2 */
    StockXprofRow row[STOCK_XPROF_KINDS + 1u];
    UINT64 meta[STOCK_XPROF_META_SMP_COUNT];
    UINT64 dump_mark, note_mark, note_value;
    /** While fewer than two timelines are registered: the first one that
     * entered a guest, and whether another one has been reported. */
    const StockXprofTimeline *lone;
    UINT8 unregistered;
} StockXprofLatch;

/** Map an EXITCODE to its table index. Total function: any 64-bit input
 * returns an index in [0, STOCK_XPROF_KINDS]; STOCK_XPROF_KINDS means
 * "outside Table C-1 as transcribed above" (overflow bucket). */
static inline unsigned stock_xprof_kind(UINT64 exitcode)
{
    if (exitcode <= STOCK_XPROF_LOW_LAST) return (unsigned)exitcode;
    if (exitcode >= STOCK_XPROF_NPF_FIRST && exitcode <= STOCK_XPROF_NPF_LAST)
        return STOCK_XPROF_LOW_KINDS + (unsigned)(exitcode - STOCK_XPROF_NPF_FIRST);
    if (exitcode == STOCK_XPROF_INVALID) return STOCK_XPROF_LOW_KINDS + STOCK_XPROF_NPF_KINDS;
    return STOCK_XPROF_KINDS;
}

/** The key of a row: the inverse of stock_xprof_kind for kind <
 * STOCK_XPROF_KINDS, and STOCK_XPROF_KEY_ABORTED for STOCK_XPROF_ABORTED. */
static inline UINT64 stock_xprof_key(unsigned kind)
{
    if (kind == STOCK_XPROF_ABORTED) return STOCK_XPROF_KEY_ABORTED;
    if (kind < STOCK_XPROF_LOW_KINDS) return kind;
    if (kind < STOCK_XPROF_LOW_KINDS + STOCK_XPROF_NPF_KINDS)
        return STOCK_XPROF_NPF_FIRST + (kind - STOCK_XPROF_LOW_KINDS);
    return STOCK_XPROF_INVALID;
}

/** The cell listed at position @p at (0 .. STOCK_XPROF_KINDS) of a table, so
 * that keys ascend: the aborted-entry key lies between the nested-paging
 * codes and VMEXIT_INVALID. The overflow bucket has no position. */
static inline unsigned stock_xprof_listed(unsigned at)
{
    if (at < STOCK_XPROF_KINDS - 1u) return at;
    return at == STOCK_XPROF_KINDS - 1u ? STOCK_XPROF_ABORTED : STOCK_XPROF_KINDS - 1u;
}

/** a + b, clamped to 2^64-1 instead of wrapping. */
static inline UINT64 stock_xprof_add(UINT64 a, UINT64 b)
{
    UINT64 s = a + b;
    return s < a ? ~0ull : s;
}

/** a - b, clamped to 0 (a saturated minuend can fall behind its base). */
static inline UINT64 stock_xprof_sub(UINT64 a, UINT64 b)
{
    return a > b ? a - b : 0;
}

/** TSC ticks from @p from to @p to. A counter that ran backwards yields 0
 * and is counted in tsc_backward; it is never added as a huge interval. */
static inline UINT64 stock_xprof_span(StockXprofTimeline *p, UINT64 from, UINT64 to)
{
    if (to >= from) return to - from;
    p->live.tsc_backward = stock_xprof_add(p->live.tsc_backward, 1);
    return 0;
}

/** Call immediately before every guest entry.
 * @param tsc host TSC now. @param ref_now L1 address of the run loop's
 * reference-clock sample, valid for the lifetime of the loop.
 * Charges the interval since the pending exit to that exit's kind and to
 * host_cycles, then starts a guest interval. After a MARK it also charges
 * the same interval to the base, so the delta window starts at this entry. */
static inline void stock_xprof_enter(StockXprofTimeline *p, UINT64 tsc, const UINT64 *ref_now)
{
    p->ref_now = ref_now;
    if (!p->started) { p->started = 1; p->first_tsc = tsc; p->first_ref = ref_now ? *ref_now : 0; }
    if (p->pending) {
        UINT64 d = stock_xprof_span(p, p->exit_tsc, tsc);
        StockXprofCell *cell = &p->live.kind[p->pending_kind];
        cell->cycles = stock_xprof_add(cell->cycles, d);
        p->live.host_cycles = stock_xprof_add(p->live.host_cycles, d);
        if (p->mark_pending) {
            cell = &p->base.kind[p->pending_kind];
            cell->cycles = stock_xprof_add(cell->cycles, d);
            p->base.host_cycles = stock_xprof_add(p->base.host_cycles, d);
            p->base.tsc_backward = p->live.tsc_backward;
        }
        p->pending = 0;
    }
    if (p->mark_pending) { p->base_tsc = tsc; p->mark_pending = 0; }
    p->enter_tsc = tsc;
    p->running = 1;
    p->lock_due = 0;
}

/** Call once per dispatched #VMEXIT, beside the run loop's own exit counter.
 * @param exitcode VMCB 070h as written by the processor. @param tsc host TSC
 * now.
 * Ends the guest interval, counts the exit (saturating) and leaves it
 * pending until the next stock_xprof_enter(). An entry whose exit is never
 * dispatched (the run loop stopped) contributes no time: the window ends at
 * that entry. */
static inline void stock_xprof_exit(StockXprofTimeline *p, UINT64 exitcode, UINT64 tsc)
{
    unsigned k = stock_xprof_kind(exitcode);
    if (p->running) {
        p->live.guest_cycles = stock_xprof_add(p->live.guest_cycles, stock_xprof_span(p, p->enter_tsc, tsc));
        p->running = 0;
    }
    if (k == STOCK_XPROF_KINDS) p->overflow_last = exitcode;
    p->live.kind[k].count = stock_xprof_add(p->live.kind[k].count, 1);
    p->pending_kind = k;
    p->exit_tsc = tsc;
    p->pending = 1;
    p->lock_due = 1;
}

/** Call once per aborted entry: the entry announced by the last
 * stock_xprof_enter() is given up before VMRUN because another processor
 * posted a request. @param tsc host TSC at the abort.
 * No guest interval passed. The entry is counted in the aborted-entry cell,
 * whose cycles are host time from that entry sample to the next one, without
 * the lock wait that stock_xprof_locked() books; it is pending like an exit,
 * so a wait before the next entry is in its cell too. */
static inline void stock_xprof_abort(StockXprofTimeline *p, UINT64 tsc)
{
    StockXprofCell *cell = &p->live.kind[STOCK_XPROF_ABORTED];
    UINT64 d = stock_xprof_span(p, p->enter_tsc, tsc);
    cell->count = stock_xprof_add(cell->count, 1);
    cell->cycles = stock_xprof_add(cell->cycles, d);
    p->live.host_cycles = stock_xprof_add(p->live.host_cycles, d);
    p->running = 0;
    p->pending_kind = STOCK_XPROF_ABORTED;
    p->exit_tsc = tsc;
    p->pending = 1;
    p->lock_due = 1;
}

/** Call once the processor holds the board lock, after stock_xprof_exit() or
 * stock_xprof_abort(), on a board with more than one vCPU.
 * @param tsc host TSC taken with the lock held.
 * The time from the #VMEXIT (or the abort) to here is neither guest time nor
 * the exit's work: it goes to lock_cycles, and the exit's host interval
 * starts at @p tsc. Only the first call after an exit books: a wait that
 * releases the lock and takes it again inside one exit stays whole in that
 * exit's cell. That is row 78h after HLT; a wait that an INIT starts is in
 * the row of the exit or the abort it follows. */
static inline void stock_xprof_locked(StockXprofTimeline *p, UINT64 tsc)
{
    if (!p->lock_due) return;
    p->live.lock_cycles = stock_xprof_add(p->live.lock_cycles, stock_xprof_span(p, p->exit_tsc, tsc));
    p->exit_tsc = tsc;
    p->lock_due = 0;
}

#if HV_FORCED_EXIT
/** Call after stock_xprof_exit() and before stock_xprof_locked(), for an exit
 * 60h. @param tsc host TSC behind the window that took its interrupt, where
 * the wait for the lock begins. The time from the #VMEXIT to here is the
 * exit's own work, and only the rest up to the lock is a wait. */
static inline void stock_xprof_window(StockXprofTimeline *p, UINT64 tsc)
{
    const UINT64 d = stock_xprof_span(p, p->exit_tsc, tsc);
    StockXprofCell *cell = &p->live.kind[p->pending_kind];
    cell->cycles = stock_xprof_add(cell->cycles, d);
    p->live.host_cycles = stock_xprof_add(p->live.host_cycles, d);
    p->exit_tsc = tsc;
}
#endif

/** After serial output requested through the wire: restart the guest
 * interval at @p tsc and book the gap as serial_cycles. */
static inline void stock_xprof_resume(StockXprofTimeline *p, UINT64 tsc)
{
    p->live.serial_cycles = stock_xprof_add(p->live.serial_cycles, stock_xprof_span(p, p->enter_tsc, tsc));
    p->enter_tsc = tsc;
}

/** The layout the board speaks: its vCPU count decides. */
static inline unsigned stock_xprof_layout(const StockXprofSet *s)
{
    return s->count > 1u ? STOCK_XPROF_LAYOUT_SMP : STOCK_XPROF_LAYOUT;
}

/** How many timelines a window sums. */
static inline unsigned stock_xprof_vcpus(const StockXprofSet *s)
{
    return s->count > 1u ? s->count : 1u;
}

/** Timeline @p i of a window: the table's, or on a one-vCPU board @p self,
 * the timeline of the vCPU that asks. */
static inline StockXprofTimeline *stock_xprof_vcpu(const StockXprofSet *s, StockXprofTimeline *self, unsigned i)
{
    return s->count > 1u ? s->timeline[i] : self;
}

/** One vCPU's share of one cell of a window. @p delta nonzero: live minus the
 * MARK base. @p mine nonzero: this vCPU asks, and the request being
 * dispatched (pending), which belongs to the reader, is left out. */
static inline void stock_xprof_share(const StockXprofTimeline *t, int delta, int mine, unsigned k,
                                     UINT64 *count, UINT64 *cycles)
{
    UINT64 n = t->live.kind[k].count, c = t->live.kind[k].cycles;
    if (delta) {
        n = stock_xprof_sub(n, t->base.kind[k].count);
        c = stock_xprof_sub(c, t->base.kind[k].cycles);
        if (mine && t->pending && k == t->pending_kind && n) --n;
    }
    *count = n; *cycles = c;
}

/** One cell of a window: the sum of the vCPUs' shares.
 * @param self timeline of the vCPU that asks. */
static inline void stock_xprof_cell(const StockXprofSet *s, StockXprofTimeline *self, int delta, unsigned k,
                                    UINT64 *count, UINT64 *cycles)
{
    UINT64 n = 0, c = 0;
    for (unsigned i = 0; i < stock_xprof_vcpus(s); ++i) {
        const StockXprofTimeline *t = stock_xprof_vcpu(s, self, i);
        UINT64 tn, tc;
        stock_xprof_share(t, delta, t == self, k, &tn, &tc);
        n = stock_xprof_add(n, tn);
        c = stock_xprof_add(c, tc);
    }
    *count = n; *cycles = c;
}

/** One vCPU's totals of a window, indexed by STOCK_XPROF_VCPU_*. Its TSC
 * span ends at the last sample the vCPU booked: the entry while it is in
 * guest mode, the lock take while an exit is pending. @p delta and @p mine as
 * in stock_xprof_share. */
static inline void stock_xprof_vcpu_row(const StockXprofTimeline *t, int delta, int mine, UINT64 *field)
{
    UINT64 exits = 0, n, c;
    UINT64 now = t->pending ? t->exit_tsc : t->enter_tsc;
    for (unsigned k = 0; k <= STOCK_XPROF_KINDS; ++k) { /* not the aborted entries: they are no #VMEXIT */
        stock_xprof_share(t, delta, mine, k, &n, &c);
        exits = stock_xprof_add(exits, n);
    }
    field[STOCK_XPROF_VCPU_EXITS] = exits;
    field[STOCK_XPROF_VCPU_HOST] = stock_xprof_sub(t->live.host_cycles, delta ? t->base.host_cycles : 0);
    field[STOCK_XPROF_VCPU_GUEST] = stock_xprof_sub(t->live.guest_cycles, delta ? t->base.guest_cycles : 0);
    field[STOCK_XPROF_VCPU_LOCK] = stock_xprof_sub(t->live.lock_cycles, delta ? t->base.lock_cycles : 0);
    field[STOCK_XPROF_VCPU_ELAPSED] = stock_xprof_sub(now, delta ? t->base_tsc : t->first_tsc);
    field[STOCK_XPROF_VCPU_BACKWARD] = stock_xprof_sub(t->live.tsc_backward, delta ? t->base.tsc_backward : 0);
}

/** Fill the STOCK_XPROF_META_* totals of a window: META_COUNT values, and on
 * a board with more than one vCPU META_SMP_COUNT. @p total_exits is the run
 * loop's own exit counter (StockHvStats.exits) at this moment, @p self the
 * timeline of the vCPU that asks: TSC_ELAPSED and REF_ELAPSED are its own.
 * OVF_LAST is that of the lowest-numbered vCPU that had an overflow exit: no
 * timeline records which of two vCPUs exited last. */
static inline void stock_xprof_window_meta(const StockXprofSet *s, StockXprofTimeline *self, int delta,
                                           UINT64 total_exits, UINT64 *meta)
{
    UINT64 field[STOCK_XPROF_VCPU_FIELDS], all[STOCK_XPROF_VCPU_FIELDS];
    UINT64 printed = 0, ovf_count = 0, ovf_cycles = 0, ovf_last = 0, mine = 0, n, c;
    UINT64 ref = self->ref_now ? *self->ref_now : 0;
    for (unsigned f = 0; f < STOCK_XPROF_VCPU_FIELDS; ++f) all[f] = 0;
    for (unsigned i = 0; i < stock_xprof_vcpus(s); ++i) {
        const StockXprofTimeline *t = stock_xprof_vcpu(s, self, i);
        stock_xprof_vcpu_row(t, delta, t == self, field);
        for (unsigned f = 0; f < STOCK_XPROF_VCPU_FIELDS; ++f) all[f] = stock_xprof_add(all[f], field[f]);
        if (t == self) mine = field[STOCK_XPROF_VCPU_ELAPSED];
        printed = stock_xprof_add(printed, stock_xprof_sub(t->live.serial_cycles, delta ? t->base.serial_cycles : 0));
        stock_xprof_share(t, delta, t == self, STOCK_XPROF_KINDS, &n, &c);
        ovf_count = stock_xprof_add(ovf_count, n);
        ovf_cycles = stock_xprof_add(ovf_cycles, c);
        if (!ovf_last) ovf_last = t->overflow_last; /* no overflow code is 0 */
    }
    meta[STOCK_XPROF_META_TOTAL_EXITS] = delta ?
        stock_xprof_sub(stock_xprof_sub(total_exits, self->base_total), self->pending ? 1u : 0u) : total_exits;
    meta[STOCK_XPROF_META_SUM_COUNTS] = all[STOCK_XPROF_VCPU_EXITS];
    meta[STOCK_XPROF_META_OVF_COUNT] = ovf_count;
    meta[STOCK_XPROF_META_OVF_CYCLES] = ovf_cycles;
    meta[STOCK_XPROF_META_OVF_LAST] = ovf_last;
    meta[STOCK_XPROF_META_HOST_CYCLES] = all[STOCK_XPROF_VCPU_HOST];
    meta[STOCK_XPROF_META_GUEST_CYCLES] = all[STOCK_XPROF_VCPU_GUEST];
    meta[STOCK_XPROF_META_SERIAL_CYCLES] = printed;
    meta[STOCK_XPROF_META_TSC_ELAPSED] = mine;
    meta[STOCK_XPROF_META_REF_ELAPSED] = stock_xprof_sub(ref, delta ? self->base_ref : self->first_ref);
    meta[STOCK_XPROF_META_TSC_BACKWARD] = all[STOCK_XPROF_VCPU_BACKWARD];
    meta[STOCK_XPROF_META_WINDOW] = delta ? 1u : 0u;
    meta[STOCK_XPROF_META_FAST_COUNT] = 0;  /* no exit is retired below the run loop */
    meta[STOCK_XPROF_META_FAST_CYCLES] = 0;
    if (s->count > 1u) {
        meta[STOCK_XPROF_META_VCPUS] = s->count;
        meta[STOCK_XPROF_META_LOCK_CYCLES] = all[STOCK_XPROF_VCPU_LOCK];
        meta[STOCK_XPROF_META_ELAPSED_SUM] = all[STOCK_XPROF_VCPU_ELAPSED];
    }
}

/** Slot-33 handler body (ABI: stock_exit_profile_wire.h). Operands are
 * guest register values and are only compared or stored, never
 * dereferenced. @return nonzero: ACCEPTED with *reply as RAX; zero:
 * the caller answers REJECTED and consumes no sequence number. A latch
 * that does not fit the caller's stated capacity changes nothing and
 * keeps the previous latch readable.
 *
 * MARK and both LATCH operations read and write every vCPU's timeline: the
 * caller holds the board lock, under which every timeline is updated, so the
 * tables are at rest. MARK takes each vCPU as it stands:
 *   running (in guest mode, or out of it and not yet through the lock): the
 *     window starts at its last entry, so the exit that follows is wholly
 *     inside;
 *   exit pending (the vCPU that asks, one that waits): the window starts at
 *     its next entry, which books that exit's cycles to the base too;
 *   never entered: the window starts at its first entry.
 * @param p the board's latch. @param t timeline of the vCPU that asks, on a
 * board with more than one vCPU one of p->board's. */
static inline int stock_xprof_wire_op(StockXprofLatch *p, UINT64 data, UINT64 rdx, UINT64 r8,
                                      UINT64 total_exits, UINT64 *reply, StockXprofTimeline *t)
{
    unsigned layout;
    if (!p || !reply) return 0;
    layout = stock_xprof_layout(&p->board);
    if (data == STOCK_XPROF_OP_MARK || data == STOCK_XPROF_OP_LATCH_TOTAL ||
        data == STOCK_XPROF_OP_LATCH_DELTA) {
        if (rdx != layout) {
            *reply = stock_xprof_tagged_as(layout, STOCK_XPROF_ST_BAD_VERSION, layout);
            return 1;
        }
    }
    if (data == STOCK_XPROF_OP_MARK) {
        UINT64 ref = t->ref_now ? *t->ref_now : 0;
        for (unsigned v = 0; v < stock_xprof_vcpus(&p->board); ++v) {
            StockXprofTimeline *m = stock_xprof_vcpu(&p->board, t, v);
            /* word-wise through a volatile destination: no memcpy in firmware */
            volatile UINT64 *dst = (volatile UINT64 *)&m->base;
            const UINT64 *src = (const UINT64 *)&m->live;
            for (unsigned i = 0; i < sizeof(m->live) / sizeof(UINT64); ++i) dst[i] = src[i];
            m->base_total = total_exits;
            m->base_ref = ref;
            m->base_tsc = m->pending ? m->exit_tsc : m->enter_tsc;
            m->marked = 1; m->mark_pending = !m->running;
        }
        /* the most rows a window of this layout holds */
        *reply = stock_xprof_tagged_as(layout, STOCK_XPROF_ST_OK,
                                       STOCK_XPROF_KINDS + (p->board.count > 1u ? 1u : 0u));
        return 1;
    }
    if (data == STOCK_XPROF_OP_LATCH_TOTAL || data == STOCK_XPROF_OP_LATCH_DELTA) {
        int delta = data == STOCK_XPROF_OP_LATCH_DELTA;
        UINT32 rows = 0;
        UINT64 n, c;
        if (delta && !t->marked) { *reply = stock_xprof_tagged_as(layout, STOCK_XPROF_ST_NO_MARK, 0); return 1; }
        for (unsigned at = 0; at <= STOCK_XPROF_KINDS; ++at) {
            stock_xprof_cell(&p->board, t, delta, stock_xprof_listed(at), &n, &c);
            if (n) ++rows;
        }
        if (r8 < rows) { *reply = stock_xprof_tagged_as(layout, STOCK_XPROF_ST_SHORT_BUFFER, rows); return 1; }
        rows = 0;
        for (unsigned at = 0; at <= STOCK_XPROF_KINDS; ++at) {
            unsigned k = stock_xprof_listed(at);
            stock_xprof_cell(&p->board, t, delta, k, &n, &c);
            if (!n) continue;
            p->row[rows].key = stock_xprof_key(k);
            p->row[rows].count = n;
            p->row[rows].cycles = c;
            ++rows;
        }
        p->rows = rows;
        stock_xprof_window_meta(&p->board, t, delta, total_exits, p->meta);
        p->vcpu_rows = p->board.count > 1u ? p->board.count : 0u;
        for (unsigned v = 0; v < p->vcpu_rows; ++v) {
            StockXprofTimeline *m = p->board.timeline[v];
            stock_xprof_vcpu_row(m, delta, m == t, m->latched.field);
        }
        p->latched = 1;
        *reply = stock_xprof_tagged_as(layout, STOCK_XPROF_ST_OK, rows);
        return 1;
    }
    if (data == STOCK_XPROF_OP_READ) {
        if (!p->latched) return 0;
        if (rdx == STOCK_XPROF_ROW_META) {
            if (r8 >= (p->vcpu_rows ? STOCK_XPROF_META_SMP_COUNT : STOCK_XPROF_META_COUNT)) return 0;
            *reply = p->meta[r8];
            return 1;
        }
        if (rdx >= STOCK_XPROF_ROW_VCPU && rdx - STOCK_XPROF_ROW_VCPU < p->vcpu_rows) {
            if (r8 >= STOCK_XPROF_VCPU_FIELDS) return 0;
            *reply = p->board.timeline[rdx - STOCK_XPROF_ROW_VCPU]->latched.field[r8];
            return 1;
        }
        if (rdx >= p->rows || r8 >= STOCK_XPROF_FIELDS) return 0;
        *reply = r8 == STOCK_XPROF_FIELD_KEY ? p->row[rdx].key :
                 r8 == STOCK_XPROF_FIELD_COUNT ? p->row[rdx].count : p->row[rdx].cycles;
        return 1;
    }
    if (data == STOCK_XPROF_OP_NOTE) {
        if (p->notes >= STOCK_XPROF_NOTES) return 0;
        ++p->notes;
        p->note_mark = rdx; p->note_value = r8;
        p->serial_request |= STOCK_XPROF_REQ_NOTE;
        *reply = stock_xprof_tagged_as(layout, STOCK_XPROF_ST_OK, 0);
        return 1;
    }
    if (data == STOCK_XPROF_OP_DUMP) {
        /* the stop dump's mark selects its form (stock_xprof_dump) */
        if (layout == STOCK_XPROF_LAYOUT_SMP && rdx == STOCK_XPROF_MARK_STOP) return 0;
        if (p->dumps >= STOCK_XPROF_DUMPS) return 0;
        ++p->dumps;
        p->dump_mark = rdx;
        p->serial_request |= STOCK_XPROF_REQ_DUMP;
        *reply = stock_xprof_tagged_as(layout, STOCK_XPROF_ST_OK, 0);
        return 1;
    }
    return 0;
}

/** Print the whole-run table (never the latch, which stays untouched):
 *   HV:XPROF:BEGIN:V=:MARK=:TOTAL=:SUM=:HOST=:GUEST=:SERIAL=:TSC=:REF=:BACK=
 *   HV:XPROF:K=<EXITCODE>:N=<count>:C=<cycles>      one per nonzero kind
 *   HV:XPROF:OVF:N=:C=:LAST=                        overflow bucket, always
 *   HV:XPROF:FAST:N=<0>:C=<0>                       fast-path row, always, always zero
 *   HV:XPROF:END:ROWS=
 * @p text and @p hex are the L1 serial writers (hex prints one UINT64).
 * TOTAL is the run loop's counter, SUM the table's; they must be equal, and
 * neither includes the FAST count. HOST + GUEST + SERIAL + the FAST cycles
 * equal TSC unless BACK is nonzero.
 *
 * A board with more than one vCPU prints layout 4, the window summed over
 * the vCPUs, in this order; every value is 16 upper-case hex digits and no
 * other HV:XPROF line is part of a table:
 *   HV:XPROF:BEGIN:V=:MARK=:TOTAL=:SUM=:HOST=:GUEST=:SERIAL=:TSC=:REF=:BACK=:VCPUS=:LOCK=:ELAPSED=
 *   HV:XPROF:K=:N=:C=                               keys ascending, F0000000h = aborted entries
 *   HV:XPROF:OVF:N=:C=:LAST=
 *   HV:XPROF:FAST:N=:C=
 *   HV:XPROF:VCPU:ID=:EXITS=:HOST=:GUEST=:LOCK=:TSC=:BACK=   stop dump only: VCPUS lines, ID 0 upwards
 *   HV:XPROF:END:ROWS=                              the K lines
 * The BEGIN line's MARK says which form follows. STOCK_XPROF_MARK_STOP
 * (0000000053544F50) is the stop dump, with the VCPU lines; any other MARK
 * is a dump the guest asked for, with none (a guest cannot name the stop's
 * MARK on such a board). That dump is printed inside one hold of the board
 * lock, so its length is bounded by the rows and not by the vCPU count; the
 * guest reads the vCPU rows through READ with STOCK_XPROF_ROW_VCPU.
 * TSC and REF are those of the vCPU that prints (@p self), for a dump the
 * guest asked for the next to enter a guest: the requester, unless its next
 * pass waits. SUM counts the K rows but the aborted one, plus OVF. HOST +
 * GUEST + LOCK + SERIAL + the FAST cycles equal ELAPSED unless BACK is
 * nonzero.
 *
 * A dump the guest asked for is printed with the board lock held. The stop
 * dump is printed without it: a processor that did not stop may still change
 * its timeline, and the numbers of such a dump then need not agree.
 *
 * TSC / REF is a tick rate where @p self's part ends at the latest clock
 * sample, as in a dump the guest asked for. It is not one in the stop dump
 * of a vCPU that had been waiting while others ran: REF is the board's and
 * went on. */
static inline void stock_xprof_dump(const StockXprofSet *s, StockXprofTimeline *self, UINT64 total_exits,
                                    UINT64 mark, void (*text)(const char *), void (*hex)(UINT64))
{
    UINT64 meta[STOCK_XPROF_META_SMP_COUNT], n, c, rows = 0;
    stock_xprof_window_meta(s, self, 0, total_exits, meta);
    text("HV:XPROF:BEGIN:V="); hex(stock_xprof_layout(s));
    text(":MARK="); hex(mark);
    text(":TOTAL="); hex(meta[STOCK_XPROF_META_TOTAL_EXITS]);
    text(":SUM="); hex(meta[STOCK_XPROF_META_SUM_COUNTS]);
    text(":HOST="); hex(meta[STOCK_XPROF_META_HOST_CYCLES]);
    text(":GUEST="); hex(meta[STOCK_XPROF_META_GUEST_CYCLES]);
    text(":SERIAL="); hex(meta[STOCK_XPROF_META_SERIAL_CYCLES]);
    text(":TSC="); hex(meta[STOCK_XPROF_META_TSC_ELAPSED]);
    text(":REF="); hex(meta[STOCK_XPROF_META_REF_ELAPSED]);
    text(":BACK="); hex(meta[STOCK_XPROF_META_TSC_BACKWARD]);
    if (s->count > 1u) {
        text(":VCPUS="); hex(meta[STOCK_XPROF_META_VCPUS]);
        text(":LOCK="); hex(meta[STOCK_XPROF_META_LOCK_CYCLES]);
        text(":ELAPSED="); hex(meta[STOCK_XPROF_META_ELAPSED_SUM]);
    }
    text("\r\n");
    for (unsigned at = 0; at <= STOCK_XPROF_KINDS; ++at) {
        unsigned k = stock_xprof_listed(at);
        stock_xprof_cell(s, self, 0, k, &n, &c);
        if (!n) continue;
        text("HV:XPROF:K="); hex(stock_xprof_key(k));
        text(":N="); hex(n); text(":C="); hex(c); text("\r\n");
        ++rows;
    }
    text("HV:XPROF:OVF:N="); hex(meta[STOCK_XPROF_META_OVF_COUNT]);
    text(":C="); hex(meta[STOCK_XPROF_META_OVF_CYCLES]);
    text(":LAST="); hex(meta[STOCK_XPROF_META_OVF_LAST]);
    text("\r\n");
    text("HV:XPROF:FAST:N="); hex(meta[STOCK_XPROF_META_FAST_COUNT]);
    text(":C="); hex(meta[STOCK_XPROF_META_FAST_CYCLES]);
    text("\r\n");
    for (unsigned v = 0; mark == STOCK_XPROF_MARK_STOP && s->count > 1u && v < s->count; ++v) {
        UINT64 field[STOCK_XPROF_VCPU_FIELDS];
        stock_xprof_vcpu_row(s->timeline[v], 0, 0, field);
        text("HV:XPROF:VCPU:ID="); hex(v);
        text(":EXITS="); hex(field[STOCK_XPROF_VCPU_EXITS]);
        text(":HOST="); hex(field[STOCK_XPROF_VCPU_HOST]);
        text(":GUEST="); hex(field[STOCK_XPROF_VCPU_GUEST]);
        text(":LOCK="); hex(field[STOCK_XPROF_VCPU_LOCK]);
        text(":TSC="); hex(field[STOCK_XPROF_VCPU_ELAPSED]);
        text(":BACK="); hex(field[STOCK_XPROF_VCPU_BACKWARD]);
        text("\r\n");
    }
    text("HV:XPROF:END:ROWS="); hex(rows); text("\r\n");
}

/** Emit what the wire requested since the last entry (NOTE line, DUMP
 * table) and clear the request. Call only between exit and entry. */
static inline void stock_xprof_serial(StockXprofLatch *p, UINT64 total_exits,
                                      void (*text)(const char *), void (*hex)(UINT64), StockXprofTimeline *t)
{
    if (p->serial_request & STOCK_XPROF_REQ_NOTE) {
        text("HV:XPROF:NOTE:M="); hex(p->note_mark);
        text(":V="); hex(p->note_value); text("\r\n");
    }
    if (p->serial_request & STOCK_XPROF_REQ_DUMP)
        stock_xprof_dump(&p->board, t, total_exits, p->dump_mark, text, hex);
    p->serial_request = 0;
}

/** The latch of the one board. The timelines are in the vCPU records. */
static StockXprofLatch stock_xprof_latch;

/** Give the profile the board's timelines, before the first guest entry:
 * timeline[i] is vCPU i's, cold or running, and @p count at most
 * STOCK_XPROF_VCPUS_MAX. The table and the records stay valid for the run.
 * A one-vCPU board needs no call. */
static inline void stock_xprof_board(StockXprofTimeline *const *timeline, unsigned count)
{
    stock_xprof_latch.board.timeline = timeline;
    stock_xprof_latch.board.count = count;
}

/** Call for a timeline that has not entered a guest yet. Without a table the
 * board is taken to have one vCPU, and every window would silently hold the
 * asker's alone. @return nonzero, once per run: @p t is a second timeline and
 * fewer than two are registered. */
static inline int stock_xprof_unregistered(StockXprofLatch *p, const StockXprofTimeline *t)
{
    if (p->board.count > 1u) return 0;
    if (!p->lone) p->lone = t;
    if (p->lone == t || p->unregistered) return 0;
    p->unregistered = 1;
    return 1;
}

/** Hook target of stock_wire_dispatch for slot 33; see stock_xprof_wire_op. */
static inline int stock_xprof_wire(UINT64 data, UINT64 rdx, UINT64 r8, UINT64 total_exits, UINT64 *reply,
                                   StockXprofTimeline *t)
{
    return stock_xprof_wire_op(&stock_xprof_latch, data, rdx, r8, total_exits, reply, t);
}

/** The timeline of a vCPU record, for code that hands it on. */
#define STOCK_XPROF_OF(vcpu) (&(vcpu)->xprof)

/* Run-loop hooks (stock_uefi.h). They expand where __rdtsc, stock_uart,
 * stock_uart_hex and stock_wire_stats are in scope. `timeline` is the
 * running vCPU's (evaluated more than once), `reference` the address of the
 * run loop's latest reference-clock value (stock_xprof_enter's `ref_now`).
 * ENTER goes directly before
 * stock_switch_enter(), with the board lock held where there is one (its
 * serial output reads every timeline); EXIT beside ++stock_wire_stats.exits,
 * STOP after the loop returned and host state is restored.
 *
 * A loop that runs a second vCPU without STOCK_XPROF_BOARD gets the line
 * HV:XPROF:NOBOARD at that vCPU's first entry. It is no record of a table, so
 * the result tools refuse the log. */
#if HV_WIRE /* only a wire request sets serial_request */
#define STOCK_XPROF_REQUESTED(timeline) do { \
        if (stock_xprof_latch.serial_request) { \
            stock_xprof_serial(&stock_xprof_latch, stock_wire_stats.exits, stock_uart, stock_uart_hex, (timeline)); \
            stock_xprof_resume((timeline), __rdtsc()); \
        } \
    } while (0)
#else
#define STOCK_XPROF_REQUESTED(timeline) ((void)0)
#endif
#define STOCK_XPROF_ENTER(timeline,reference) do { \
        if (!(timeline)->started && stock_xprof_unregistered(&stock_xprof_latch, (timeline))) \
            stock_uart("HV:XPROF:NOBOARD\r\n"); \
        stock_xprof_enter((timeline), __rdtsc(), (reference)); \
        STOCK_XPROF_REQUESTED(timeline); \
    } while (0)
#define STOCK_XPROF_EXIT(timeline,exitcode) \
    stock_xprof_exit((timeline), (exitcode), __rdtsc())
/* EXIT for an exit whose work began before the hook, at `tsc`. */
#define STOCK_XPROF_EXIT_AT(timeline,exitcode,tsc) \
    stock_xprof_exit((timeline), (exitcode), (tsc))
#define STOCK_XPROF_STOP(timeline) \
    stock_xprof_dump(&stock_xprof_latch.board, (timeline), stock_wire_stats.exits, STOCK_XPROF_MARK_STOP, \
                     stock_uart, stock_uart_hex)
/* For a loop with several vCPUs. BOARD once, before the first entry. TSC is
 * sampled right after VMRUN returns (or at an abort) and again right after
 * the lock is taken. EXIT_LOCKED replaces EXIT, under the lock. On a board
 * with one vCPU it is EXIT: it samples the TSC itself, where the hook stands,
 * and uses neither argument, so that the layout 2 numbers do not depend on
 * where the loop samples. ABORT goes under the lock too, and only a board
 * with more than one vCPU aborts an entry. A wait that drops and retakes the
 * lock inside one exit calls neither again. */
#define STOCK_XPROF_BOARD(table,count) stock_xprof_board((table), (count))
#define STOCK_XPROF_TSC() __rdtsc()
#define STOCK_XPROF_EXIT_LOCKED(timeline,exitcode,exit_tsc,lock_tsc) do { \
        if (stock_xprof_latch.board.count > 1u) { \
            stock_xprof_exit((timeline), (exitcode), (exit_tsc)); \
            stock_xprof_locked((timeline), (lock_tsc)); \
        } else STOCK_XPROF_EXIT((timeline), (exitcode)); \
    } while (0)
/* EXIT_LOCKED for an exit 60h, whose window ends at wait_tsc. */
#define STOCK_XPROF_EXIT_WINDOW(timeline,exitcode,exit_tsc,wait_tsc,lock_tsc) do { \
        stock_xprof_exit((timeline), (exitcode), (exit_tsc)); \
        if (stock_xprof_latch.board.count > 1u) { \
            stock_xprof_window((timeline), (wait_tsc)); \
            stock_xprof_locked((timeline), (lock_tsc)); \
        } \
    } while (0)
#define STOCK_XPROF_ABORT(timeline,abort_tsc,lock_tsc) do { \
        stock_xprof_abort((timeline), (abort_tsc)); \
        stock_xprof_locked((timeline), (lock_tsc)); \
    } while (0)

#else /* !HV_WITH_EXIT_PROFILE: no table, no handler; the slot-33 hook is compiled out with it */
typedef struct StockXprofTimeline StockXprofTimeline; /* never defined: only a null pointer to it exists */
#define STOCK_XPROF_OF(vcpu) ((void)(vcpu),(StockXprofTimeline *)0)
#define STOCK_XPROF_ENTER(timeline,reference) ((void)0)
#define STOCK_XPROF_EXIT(timeline,exitcode) ((void)0)
#define STOCK_XPROF_EXIT_AT(timeline,exitcode,tsc) ((void)(tsc))
#define STOCK_XPROF_STOP(timeline) ((void)0)
#define STOCK_XPROF_BOARD(table,count) ((void)(table), (void)(count))
#define STOCK_XPROF_TSC() 0ull
#define STOCK_XPROF_EXIT_LOCKED(timeline,exitcode,exit_tsc,lock_tsc) ((void)(exit_tsc), (void)(lock_tsc))
#define STOCK_XPROF_EXIT_WINDOW(timeline,exitcode,exit_tsc,wait_tsc,lock_tsc) ((void)(exit_tsc), (void)(wait_tsc), (void)(lock_tsc))
#define STOCK_XPROF_ABORT(timeline,abort_tsc,lock_tsc) ((void)(abort_tsc), (void)(lock_tsc))
#endif
#endif
