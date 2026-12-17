/** @file Exit-cost profile of the stock single-BSP run loop: per-EXITCODE
 * count and host TSC cycles from #VMEXIT to the next VMRUN, in fixed static
 * memory. AMD APM vol. 2 §15.6 (#VMEXIT stores EXITCODE at VMCB 070h) and
 * Appendix C Table C-1 (code ranges); vol. 3 RDTSC.
 *
 * What is measured. The run loop calls stock_xprof_exit() once per exit it
 * dispatches and stock_xprof_enter() immediately before each
 * stock_switch_enter(). One TSC sample ends an interval and starts the next,
 * so host + guest + serial + fast-path cycles equal the elapsed TSC of the
 * window.
 *  - "host cycles" of an exit = C dispatch time between those two calls. It
 *    excludes the entry stub (XSAVE/XRSTOR, VMSAVE/VMLOAD, VMRUN itself),
 *    which lands in "guest cycles".
 *  - HLT (78h) includes the idle wait for the next interrupt, and a kind
 *    whose handler prints on the serial port includes that output.
 *  - The fast-path row. CR8 exits (08h/18h) that the entry stub retires in
 *    its own loop never reach C. They are in no kind[] cell and not in
 *    StockHvStats.exits, so the per-kind sum still equals that counter. The
 *    stub (stock_switch.asm, StockSwitchProfiled) counts them and times each
 *    one with a pair of TSC samples; stock_xprof_exit() books the batch of
 *    the entry it closes as fast_count / fast_cycles and takes the cycles
 *    out of that entry's guest interval. The stub's three tests that
 *    classify the exit, the unbooked first sample of a CR8 exit it hands to
 *    C, and the latency of its two RDTSC stay in "guest cycles".
 *    A CR8 exit is in kind[] only when the stub hands it to C: the 1024th of
 *    an uninterrupted run, one taken while the stub's fast path is off for
 *    that entry, or one outside 64-bit code.
 * The profile reads no guest state and writes none; it only samples the TSC.
 *
 * Compile with HV_WITH_EXIT_PROFILE=0 to remove the table, the hooks and the
 * wire handler (slot 33 then stays REJECTED as before; the firmware image is
 * then byte-identical to one built without this header, link stamp aside).
 * stock_switch.asm takes the same macro on the ml64 command line and must be
 * assembled with the same value (firmware\build.cmd passes it to both; a
 * mixed pair does not link). The includer supplies UINT8, UINT32 and UINT64;
 * no CRT, intrinsic or allocation is used outside the STOCK_XPROF_* hook
 * macros. */
#ifndef HV_STOCK_EXIT_PROFILE_H
#define HV_STOCK_EXIT_PROFILE_H
#include "stock_exit_profile_wire.h"

#ifndef HV_WITH_EXIT_PROFILE
#define HV_WITH_EXIT_PROFILE 1
#endif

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
#define STOCK_XPROF_REQ_NOTE   1u
#define STOCK_XPROF_REQ_DUMP   2u
/** MARK value of the dump printed when the run loop stops. */
#define STOCK_XPROF_MARK_STOP  0x53544f50ull /* "STOP" */

typedef struct { UINT64 count, cycles; } StockXprofCell;

/** Report of one StockSwitchProfiled call (stock_switch.asm), written by the
 * stub: it zeroes the object on entry and fills it while it retires CR8
 * exits without returning to C. The field offsets 0, 8 and 10h are the
 * stub's ABI. Always a private L1 object, never guest memory. */
typedef struct {
    UINT64 retired;  /**< CR8 exits retired in the stub during this call, 0..1023 */
    UINT64 cycles;   /**< summed TSC ticks, stub's first sample after such an exit .. its sample before the re-entry */
    UINT64 backward; /**< of those exits, pairs whose second sample was lower than the first (nothing added) */
} StockSwitchFast;
_Static_assert(sizeof(StockSwitchFast) == 24, "StockSwitchProfiled writes three qwords");

/** Monotonic accumulators; every field is a UINT64 (copied word-wise). */
typedef struct {
    StockXprofCell kind[STOCK_XPROF_KINDS + 1u];
    UINT64 host_cycles, guest_cycles, serial_cycles, tsc_backward;
    UINT64 fast_count, fast_cycles; /**< stub-retired CR8 exits: the row of their own */
} StockXprofTable;

/** All profile state. Zero-initialized static storage is the cold state. */
typedef struct {
    StockXprofTable live; /**< since first guest entry */
    StockXprofTable base; /**< copy of live taken by MARK */
    UINT64 overflow_last; /**< EXITCODE of the most recent overflow exit */
    UINT64 enter_tsc, exit_tsc, first_tsc, first_ref, base_tsc, base_ref, base_total;
    /** L1 pointer to the run loop's latest reference-clock sample (100 ns
     * ticks); null until the first entry. Never a guest pointer. */
    const UINT64 *ref_now;
    unsigned pending_kind; /**< kind of the exit being dispatched */
    UINT8 started, running, pending, marked, mark_pending, latched, serial_request;
    UINT32 rows;           /**< valid entries of row[] */
    StockXprofRow row[STOCK_XPROF_KINDS];
    UINT64 meta[STOCK_XPROF_META_COUNT];
    UINT64 dump_mark, note_mark, note_value;
} StockExitProfile;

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

/** Inverse of stock_xprof_kind for kind < STOCK_XPROF_KINDS. */
static inline UINT64 stock_xprof_key(unsigned kind)
{
    if (kind < STOCK_XPROF_LOW_KINDS) return kind;
    if (kind < STOCK_XPROF_LOW_KINDS + STOCK_XPROF_NPF_KINDS)
        return STOCK_XPROF_NPF_FIRST + (kind - STOCK_XPROF_LOW_KINDS);
    return STOCK_XPROF_INVALID;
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
static inline UINT64 stock_xprof_span(StockExitProfile *p, UINT64 from, UINT64 to)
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
static inline void stock_xprof_enter(StockExitProfile *p, UINT64 tsc, const UINT64 *ref_now)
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
}

/** Call once per dispatched #VMEXIT, beside the run loop's own exit counter.
 * @param exitcode VMCB 070h as written by the processor. @param tsc host TSC
 * now. @param fast the stub's report for the entry that ended in this exit,
 * or null when the entry was not made through StockSwitchProfiled.
 * Ends the guest interval, counts the exit (saturating) and leaves it
 * pending until the next stock_xprof_enter(). The stub's batch is booked
 * to the fast-path row and its cycles are taken out of this guest interval,
 * so the two never count the same tick. The batch lies inside the interval;
 * a report larger than the interval can only come from a TSC that did not
 * run forward, is cut to the interval and counted in tsc_backward. An entry
 * whose exit is never dispatched (the run loop stopped) contributes neither
 * its time nor its batch: the window ends at that entry. */
static inline void stock_xprof_exit(StockExitProfile *p, UINT64 exitcode, UINT64 tsc, const StockSwitchFast *fast)
{
    unsigned k = stock_xprof_kind(exitcode);
    if (p->running) {
        UINT64 span = stock_xprof_span(p, p->enter_tsc, tsc), in_stub = 0;
        if (fast) {
            in_stub = fast->cycles;
            if (in_stub > span) {
                in_stub = span;
                p->live.tsc_backward = stock_xprof_add(p->live.tsc_backward, 1);
            }
            p->live.tsc_backward = stock_xprof_add(p->live.tsc_backward, fast->backward);
            p->live.fast_count = stock_xprof_add(p->live.fast_count, fast->retired);
            p->live.fast_cycles = stock_xprof_add(p->live.fast_cycles, in_stub);
        }
        p->live.guest_cycles = stock_xprof_add(p->live.guest_cycles, span - in_stub);
        p->running = 0;
    }
    if (k == STOCK_XPROF_KINDS) p->overflow_last = exitcode;
    p->live.kind[k].count = stock_xprof_add(p->live.kind[k].count, 1);
    p->pending_kind = k;
    p->exit_tsc = tsc;
    p->pending = 1;
}

/** After serial output requested through the wire: restart the guest
 * interval at @p tsc and book the gap as serial_cycles. */
static inline void stock_xprof_resume(StockExitProfile *p, UINT64 tsc)
{
    p->live.serial_cycles = stock_xprof_add(p->live.serial_cycles, stock_xprof_span(p, p->enter_tsc, tsc));
    p->enter_tsc = tsc;
}

/** One cell of a window. @p delta nonzero: live minus the MARK base, minus
 * the request being dispatched (pending), which belongs to the reader. */
static inline void stock_xprof_cell(const StockExitProfile *p, int delta, unsigned k,
                                    UINT64 *count, UINT64 *cycles)
{
    UINT64 n = p->live.kind[k].count, c = p->live.kind[k].cycles;
    if (delta) {
        n = stock_xprof_sub(n, p->base.kind[k].count);
        c = stock_xprof_sub(c, p->base.kind[k].cycles);
        if (p->pending && k == p->pending_kind && n) --n;
    }
    *count = n; *cycles = c;
}

/** Fill the STOCK_XPROF_META_* totals of a window. @p total_exits is the
 * run loop's own exit counter (StockHvStats.exits) at this moment. */
static inline void stock_xprof_window_meta(const StockExitProfile *p, int delta, UINT64 total_exits,
                                           UINT64 *meta)
{
    UINT64 sum = 0, n = 0, c = 0;
    UINT64 now = p->pending ? p->exit_tsc : p->enter_tsc;
    UINT64 ref = p->ref_now ? *p->ref_now : 0;
    for (unsigned k = 0; k <= STOCK_XPROF_KINDS; ++k) {
        stock_xprof_cell(p, delta, k, &n, &c);
        sum = stock_xprof_add(sum, n);
    }
    /* the loop ends on the overflow bucket: n and c are its cell */
    meta[STOCK_XPROF_META_TOTAL_EXITS] = delta ?
        stock_xprof_sub(stock_xprof_sub(total_exits, p->base_total), p->pending ? 1u : 0u) : total_exits;
    meta[STOCK_XPROF_META_SUM_COUNTS] = sum;
    meta[STOCK_XPROF_META_OVF_COUNT] = n;
    meta[STOCK_XPROF_META_OVF_CYCLES] = c;
    meta[STOCK_XPROF_META_OVF_LAST] = p->overflow_last;
    meta[STOCK_XPROF_META_HOST_CYCLES] = stock_xprof_sub(p->live.host_cycles, delta ? p->base.host_cycles : 0);
    meta[STOCK_XPROF_META_GUEST_CYCLES] = stock_xprof_sub(p->live.guest_cycles, delta ? p->base.guest_cycles : 0);
    meta[STOCK_XPROF_META_SERIAL_CYCLES] = stock_xprof_sub(p->live.serial_cycles, delta ? p->base.serial_cycles : 0);
    meta[STOCK_XPROF_META_TSC_ELAPSED] = stock_xprof_sub(now, delta ? p->base_tsc : p->first_tsc);
    meta[STOCK_XPROF_META_REF_ELAPSED] = stock_xprof_sub(ref, delta ? p->base_ref : p->first_ref);
    meta[STOCK_XPROF_META_TSC_BACKWARD] = stock_xprof_sub(p->live.tsc_backward, delta ? p->base.tsc_backward : 0);
    meta[STOCK_XPROF_META_WINDOW] = delta ? 1u : 0u;
    meta[STOCK_XPROF_META_FAST_COUNT] = stock_xprof_sub(p->live.fast_count, delta ? p->base.fast_count : 0);
    meta[STOCK_XPROF_META_FAST_CYCLES] = stock_xprof_sub(p->live.fast_cycles, delta ? p->base.fast_cycles : 0);
}

/** Slot-33 handler body (ABI: stock_exit_profile_wire.h). Operands are
 * guest register values and are only compared or stored, never
 * dereferenced. @return nonzero: ACCEPTED with *reply as RAX; zero:
 * the caller answers REJECTED and consumes no sequence number. A latch
 * that does not fit the caller's stated capacity changes nothing and
 * keeps the previous latch readable. */
static inline int stock_xprof_wire_op(StockExitProfile *p, UINT64 data, UINT64 rdx, UINT64 r8,
                                      UINT64 total_exits, UINT64 *reply)
{
    if (!p || !reply) return 0;
    if (data == STOCK_XPROF_OP_MARK || data == STOCK_XPROF_OP_LATCH_TOTAL ||
        data == STOCK_XPROF_OP_LATCH_DELTA) {
        if (rdx != STOCK_XPROF_LAYOUT) {
            *reply = stock_xprof_tagged(STOCK_XPROF_ST_BAD_VERSION, STOCK_XPROF_LAYOUT);
            return 1;
        }
    }
    if (data == STOCK_XPROF_OP_MARK) {
        /* word-wise through a volatile destination: no memcpy in firmware */
        volatile UINT64 *dst = (volatile UINT64 *)&p->base;
        const UINT64 *src = (const UINT64 *)&p->live;
        for (unsigned i = 0; i < sizeof(p->live) / sizeof(UINT64); ++i) dst[i] = src[i];
        p->base_total = total_exits;
        p->base_ref = p->ref_now ? *p->ref_now : 0;
        p->base_tsc = p->pending ? p->exit_tsc : p->enter_tsc;
        p->marked = 1; p->mark_pending = 1;
        *reply = stock_xprof_tagged(STOCK_XPROF_ST_OK, STOCK_XPROF_KINDS);
        return 1;
    }
    if (data == STOCK_XPROF_OP_LATCH_TOTAL || data == STOCK_XPROF_OP_LATCH_DELTA) {
        int delta = data == STOCK_XPROF_OP_LATCH_DELTA;
        UINT32 rows = 0;
        UINT64 n, c;
        if (delta && !p->marked) { *reply = stock_xprof_tagged(STOCK_XPROF_ST_NO_MARK, 0); return 1; }
        for (unsigned k = 0; k < STOCK_XPROF_KINDS; ++k) {
            stock_xprof_cell(p, delta, k, &n, &c);
            if (n) ++rows;
        }
        if (r8 < rows) { *reply = stock_xprof_tagged(STOCK_XPROF_ST_SHORT_BUFFER, rows); return 1; }
        rows = 0;
        for (unsigned k = 0; k < STOCK_XPROF_KINDS; ++k) {
            stock_xprof_cell(p, delta, k, &n, &c);
            if (!n) continue;
            p->row[rows].key = stock_xprof_key(k);
            p->row[rows].count = n;
            p->row[rows].cycles = c;
            ++rows;
        }
        p->rows = rows;
        stock_xprof_window_meta(p, delta, total_exits, p->meta);
        p->latched = 1;
        *reply = stock_xprof_tagged(STOCK_XPROF_ST_OK, rows);
        return 1;
    }
    if (data == STOCK_XPROF_OP_READ) {
        if (!p->latched) return 0;
        if (rdx == STOCK_XPROF_ROW_META) {
            if (r8 >= STOCK_XPROF_META_COUNT) return 0;
            *reply = p->meta[r8];
            return 1;
        }
        if (rdx >= p->rows || r8 >= STOCK_XPROF_FIELDS) return 0;
        *reply = r8 == STOCK_XPROF_FIELD_KEY ? p->row[rdx].key :
                 r8 == STOCK_XPROF_FIELD_COUNT ? p->row[rdx].count : p->row[rdx].cycles;
        return 1;
    }
    if (data == STOCK_XPROF_OP_NOTE) {
        p->note_mark = rdx; p->note_value = r8;
        p->serial_request |= STOCK_XPROF_REQ_NOTE;
        *reply = stock_xprof_tagged(STOCK_XPROF_ST_OK, 0);
        return 1;
    }
    if (data == STOCK_XPROF_OP_DUMP) {
        p->dump_mark = rdx;
        p->serial_request |= STOCK_XPROF_REQ_DUMP;
        *reply = stock_xprof_tagged(STOCK_XPROF_ST_OK, 0);
        return 1;
    }
    return 0;
}

/** Print the whole-run table (never the latch, which stays untouched):
 *   HV:XPROF:BEGIN:V=:MARK=:TOTAL=:SUM=:HOST=:GUEST=:SERIAL=:TSC=:REF=:BACK=
 *   HV:XPROF:K=<EXITCODE>:N=<count>:C=<cycles>      one per nonzero kind
 *   HV:XPROF:OVF:N=:C=:LAST=                        overflow bucket, always
 *   HV:XPROF:FAST:N=<count>:C=<cycles>              stub-retired CR8 exits, always
 *   HV:XPROF:END:ROWS=
 * @p text and @p hex are the L1 serial writers (hex prints one UINT64).
 * TOTAL is the run loop's counter, SUM the table's; they must be equal, and
 * neither includes the FAST count. HOST + GUEST + SERIAL + the FAST cycles
 * equal TSC unless BACK is nonzero. */
static inline void stock_xprof_dump(const StockExitProfile *p, UINT64 total_exits, UINT64 mark,
                                    void (*text)(const char *), void (*hex)(UINT64))
{
    UINT64 meta[STOCK_XPROF_META_COUNT], n, c, rows = 0;
    stock_xprof_window_meta(p, 0, total_exits, meta);
    text("HV:XPROF:BEGIN:V="); hex(STOCK_XPROF_LAYOUT);
    text(":MARK="); hex(mark);
    text(":TOTAL="); hex(meta[STOCK_XPROF_META_TOTAL_EXITS]);
    text(":SUM="); hex(meta[STOCK_XPROF_META_SUM_COUNTS]);
    text(":HOST="); hex(meta[STOCK_XPROF_META_HOST_CYCLES]);
    text(":GUEST="); hex(meta[STOCK_XPROF_META_GUEST_CYCLES]);
    text(":SERIAL="); hex(meta[STOCK_XPROF_META_SERIAL_CYCLES]);
    text(":TSC="); hex(meta[STOCK_XPROF_META_TSC_ELAPSED]);
    text(":REF="); hex(meta[STOCK_XPROF_META_REF_ELAPSED]);
    text(":BACK="); hex(meta[STOCK_XPROF_META_TSC_BACKWARD]);
    text("\r\n");
    for (unsigned k = 0; k < STOCK_XPROF_KINDS; ++k) {
        stock_xprof_cell(p, 0, k, &n, &c);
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
    text("HV:XPROF:END:ROWS="); hex(rows); text("\r\n");
}

/** Emit what the wire requested since the last entry (NOTE line, DUMP
 * table) and clear the request. Call only between exit and entry. */
static inline void stock_xprof_serial(StockExitProfile *p, UINT64 total_exits,
                                      void (*text)(const char *), void (*hex)(UINT64))
{
    if (p->serial_request & STOCK_XPROF_REQ_NOTE) {
        text("HV:XPROF:NOTE:M="); hex(p->note_mark);
        text(":V="); hex(p->note_value); text("\r\n");
    }
    if (p->serial_request & STOCK_XPROF_REQ_DUMP) stock_xprof_dump(p, total_exits, p->dump_mark, text, hex);
    p->serial_request = 0;
}

/** The one profile of the single stock BSP. */
static StockExitProfile stock_exit_profile;
/** The stub report of that BSP's latest entry. BSP-private: the stub writes
 * it during the BSP's stock_switch_enter() and the STOCK_XPROF_EXIT that
 * follows reads it; no other processor or context uses it. */
static StockSwitchFast stock_switch_fast;

/** Hook target of stock_wire_dispatch for slot 33; see stock_xprof_wire_op. */
static inline int stock_xprof_wire(UINT64 data, UINT64 rdx, UINT64 r8, UINT64 total_exits, UINT64 *reply)
{
    return stock_xprof_wire_op(&stock_exit_profile, data, rdx, r8, total_exits, reply);
}

/* Run-loop hooks (stock_uefi.h). They expand where __rdtsc, stock_uart,
 * stock_uart_hex and stock_wire_stats are in scope. ENTER goes directly
 * before stock_switch_enter(), which hands stock_switch_fast to the stub;
 * EXIT beside ++stock_wire_stats.exits, STOP after the loop returned and
 * host state is restored. */
#define STOCK_XPROF_ENTER(run) do { \
        stock_xprof_enter(&stock_exit_profile, __rdtsc(), &(run)->last_clock); \
        if (stock_exit_profile.serial_request) { \
            stock_xprof_serial(&stock_exit_profile, stock_wire_stats.exits, stock_uart, stock_uart_hex); \
            stock_xprof_resume(&stock_exit_profile, __rdtsc()); \
        } \
    } while (0)
#define STOCK_XPROF_EXIT(exitcode) \
    stock_xprof_exit(&stock_exit_profile, (exitcode), __rdtsc(), &stock_switch_fast)
#define STOCK_XPROF_STOP() \
    stock_xprof_dump(&stock_exit_profile, stock_wire_stats.exits, STOCK_XPROF_MARK_STOP, stock_uart, stock_uart_hex)

#else /* !HV_WITH_EXIT_PROFILE: no table, no handler; the slot-33 hook is compiled out with it */
#define STOCK_XPROF_ENTER(run) ((void)0)
#define STOCK_XPROF_EXIT(exitcode) ((void)0)
#define STOCK_XPROF_STOP() ((void)0)
#endif
#endif
