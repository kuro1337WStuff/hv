/** @file Wire ABI of the exit-cost profile: diagnostic wire v5 slot 33
 * ("exit_profile", diagnostic class, replies in RAX only; slot number and
 * operand roles from diagnostic-wire.svg panel C). Shared by the L1 handler
 * (stock_exit_profile.h), the Windows guest client (lab/guest/hvbench.c) and
 * the host test, so the three cannot drift. No CRT, no intrinsics, no
 * allocation; the includer supplies UINT32 and UINT64.
 *
 * Request: CPUID with EAX=1, R10=sentinel, R11=tag (stock_hypercall.h),
 * RCX = pack(slot 33, next sequence, op data = sub-op), operands in RDX/R8.
 * Layout version 2 is defined here. Version 1 had no fast-path fields;
 * version 2 added them for exits an entry stub retired without reaching
 * the run loop. No exit is retired there now, so both fields read zero;
 * the layout is kept for the programs that read it. The figure names a
 * "layout v3" of another project without specifying it, so that number is
 * not claimed.
 *
 * Sub-op   RDX               R8              RAX on ACCEPTED
 * 0 MARK   layout version    -               tagged(status, kinds in table)
 * 1 LATCH_TOTAL  version     row capacity    tagged(status, rows)
 * 2 LATCH_DELTA  version     row capacity    tagged(status, rows)
 * 3 READ   row | ROW_META    field | meta    raw 64-bit cell of the latch
 * 4 NOTE   caller value M    caller value V  tagged(OK, 0); one serial line
 * 5 DUMP   caller mark       -               tagged(OK, 0); serial table
 *
 * The transport answers REJECTED (RAX = HV_WIRE_FAILURE, sequence not
 * consumed) for an unknown sub-op, a READ before any successful latch, and
 * a READ whose row or field is out of range. A tagged status other than OK
 * is an ACCEPTED reply and consumes its sequence number.
 *
 * Windows: LATCH_TOTAL covers first guest entry .. this request's #VMEXIT
 * and counts the request's own exit (its cycles are still pending).
 * LATCH_DELTA covers the VMRUN that resumed the guest after MARK .. this
 * request's #VMEXIT and excludes both wire requests, so every counted exit
 * has its cycles. Rows are the EXITCODEs with a nonzero count in the window,
 * ascending; the overflow bucket is reported through the meta fields.
 * The FAST_COUNT / FAST_CYCLES meta fields are for exits retired without
 * reaching the run loop, which are in no row and in neither TOTAL_EXITS nor
 * SUM_COUNTS. Both read zero now that the stub retires no exits. An
 * intercepted CR8 write (nonzero TPR sub-class) counts in row 18h, not
 * FAST_COUNT. Layout 2 retains both fields. A window satisfies
 *   HOST_CYCLES + GUEST_CYCLES + SERIAL_CYCLES + FAST_CYCLES == TSC_ELAPSED
 * unless TSC_BACKWARD is nonzero or a counter saturated.
 * Cycles are host TSC ticks (RDTSC in the hypervisor); under VMware that is
 * VMware's virtual TSC, not a bare-metal counter. */
#ifndef HV_STOCK_EXIT_PROFILE_WIRE_H
#define HV_STOCK_EXIT_PROFILE_WIRE_H

#define HV_WIRE_SLOT_EXIT_PROFILE 33u
#define STOCK_XPROF_LAYOUT        2u /* one vCPU */
#define STOCK_XPROF_LAYOUT_SMP    4u /* more than one vCPU */
/** Owner tag of a tagged reply: RAX = tag:24 | status:8 | value:32. The
 * tag is "XP" and the layout in force. */
#define STOCK_XPROF_TAG           0x585002ull /* "XP", layout 2 */
#define STOCK_XPROF_TAG_OF(layout) (0x585000ull | (layout))

#define STOCK_XPROF_OP_MARK        0u
#define STOCK_XPROF_OP_LATCH_TOTAL 1u
#define STOCK_XPROF_OP_LATCH_DELTA 2u
#define STOCK_XPROF_OP_READ        3u
#define STOCK_XPROF_OP_NOTE        4u
#define STOCK_XPROF_OP_DUMP        5u

#define STOCK_XPROF_ST_OK           0u
#define STOCK_XPROF_ST_SHORT_BUFFER 1u /* value = rows the caller must hold */
#define STOCK_XPROF_ST_BAD_VERSION  2u /* value = supported layout version */
#define STOCK_XPROF_ST_NO_MARK      3u /* LATCH_DELTA without a prior MARK */

/** READ fields of an ordinary row (R8). */
#define STOCK_XPROF_FIELD_KEY    0u /* EXITCODE, VMCB 070h */
#define STOCK_XPROF_FIELD_COUNT  1u /* exits of this kind in the window */
#define STOCK_XPROF_FIELD_CYCLES 2u /* summed #VMEXIT -> next VMRUN TSC ticks, saturating */
#define STOCK_XPROF_FIELDS       3u
/** Key of the aborted-entry row (layout 4). APM 24593 r3.46 Appendix C
 * Table C-1 reserves F000_0000h for the host: no #VMEXIT stores it. */
#define STOCK_XPROF_KEY_ABORTED  0xf0000000ull

/** Layout 4: READ with RDX = ROW_VCPU + k returns one field, selected by
 * R8, of vCPU k's share of the latched window. */
#define STOCK_XPROF_ROW_VCPU       0x100000000ull
#define STOCK_XPROF_VCPU_EXITS     0u /* #VMEXITs; aborted entries are not among them */
#define STOCK_XPROF_VCPU_HOST      1u
#define STOCK_XPROF_VCPU_GUEST     2u
#define STOCK_XPROF_VCPU_LOCK      3u
#define STOCK_XPROF_VCPU_ELAPSED   4u /* TSC span of this vCPU's share */
#define STOCK_XPROF_VCPU_BACKWARD  5u
#define STOCK_XPROF_VCPU_FIELDS    6u

/** READ with RDX = ROW_META returns one window total selected by R8. */
#define STOCK_XPROF_ROW_META          0xffffffffull
#define STOCK_XPROF_META_TOTAL_EXITS  0u  /* run loop's independent exit counter */
#define STOCK_XPROF_META_SUM_COUNTS   1u  /* all row counts + overflow count */
#define STOCK_XPROF_META_OVF_COUNT    2u  /* exits whose EXITCODE is outside the table */
#define STOCK_XPROF_META_OVF_CYCLES   3u
#define STOCK_XPROF_META_OVF_LAST     4u  /* most recent such EXITCODE since boot */
#define STOCK_XPROF_META_HOST_CYCLES  5u  /* all #VMEXIT -> VMRUN intervals */
#define STOCK_XPROF_META_GUEST_CYCLES 6u  /* VMRUN call -> #VMEXIT: guest + world switch */
#define STOCK_XPROF_META_SERIAL_CYCLES 7u /* NOTE/DUMP serial output, in neither of the above */
#define STOCK_XPROF_META_TSC_ELAPSED  8u  /* window length in TSC ticks */
/* REF is sampled at a request's #VMEXIT: a delta window's REF span starts at
 * the MARK request's exit, its TSC span at the VMRUN after it, so REF also
 * covers the MARK's own dispatch. Derive a tick rate from a total window. */
#define STOCK_XPROF_META_REF_ELAPSED  9u  /* window length, 100 ns reference-clock ticks */
#define STOCK_XPROF_META_TSC_BACKWARD 10u /* intervals dropped or cut: TSC ran backwards */
#define STOCK_XPROF_META_WINDOW       11u /* 0 total, 1 delta */
#define STOCK_XPROF_META_FAST_COUNT   12u /* exits retired below the run loop: always 0 */
#define STOCK_XPROF_META_FAST_CYCLES  13u /* their cycles: always 0 */
#define STOCK_XPROF_META_COUNT        14u /* totals of layout 2 */
/* layout 4 only, after the totals above */
#define STOCK_XPROF_META_VCPUS        14u /* vCPUs of the board */
#define STOCK_XPROF_META_LOCK_CYCLES  15u /* #VMEXIT or abort -> board lock held */
#define STOCK_XPROF_META_ELAPSED_SUM  16u /* summed TSC spans of the vCPUs */
#define STOCK_XPROF_META_SMP_COUNT    17u

typedef struct { UINT64 key, count, cycles; } StockXprofRow;
/** One vCPU's share of a window, indexed by STOCK_XPROF_VCPU_*. */
typedef struct { UINT64 field[STOCK_XPROF_VCPU_FIELDS]; } StockXprofVcpuRow;

/** A tagged reply of a board that speaks @p layout. */
static inline UINT64 stock_xprof_tagged_as(unsigned layout, unsigned status, UINT32 value)
{
    return (STOCK_XPROF_TAG_OF(layout) << 40) | ((UINT64)(status & 0xffu) << 32) | value;
}

/** A tagged layout 2 reply. */
static inline UINT64 stock_xprof_tagged(unsigned status, UINT32 value)
{
    return stock_xprof_tagged_as(STOCK_XPROF_LAYOUT, status, value);
}

/** Client results; SHORT/BAD_VERSION/NO_MARK mirror the tagged statuses. */
enum {
    StockXprofClientOk, StockXprofClientRejected, StockXprofClientProtocol,
    StockXprofClientShort, StockXprofClientBadVersion, StockXprofClientNoMark
};

/** One slot-33 request. Returns nonzero only when the transport answered
 * ACCEPTED and stored the reply in *rax. The callee owns session
 * establishment and sequence numbers. */
typedef int (*StockXprofCall)(void *context, UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax);

/** Latch one window and read it into caller memory.
 * @param delta nonzero: LATCH_DELTA (since MARK); zero: LATCH_TOTAL.
 * @param rows caller buffer of @p capacity entries; never written past it.
 * @param row_count out: rows stored on Ok; rows REQUIRED on Short; else 0.
 * @param meta out: STOCK_XPROF_META_COUNT values, complete only on Ok.
 * @return StockXprofClient*. Rejected means the transport refused (no
 * hypervisor, no established diagnostic session, stale sequence); nothing
 * is latched and the caller's buffers hold no valid table. A reply whose
 * tag, status or row count is not one this layout defines is Protocol and
 * stops the read. Performs 1 + 3*rows + META_COUNT requests on Ok. */
static inline int stock_xprof_client_read(StockXprofCall call, void *context, int delta,
        StockXprofRow *rows, UINT32 capacity, UINT32 *row_count, UINT64 *meta)
{
    UINT64 rax = 0;
    UINT32 n, i;
    unsigned status;
    if (!call || !rows || !row_count || !meta) return StockXprofClientProtocol;
    *row_count = 0;
    if (!call(context, delta ? STOCK_XPROF_OP_LATCH_DELTA : STOCK_XPROF_OP_LATCH_TOTAL,
              STOCK_XPROF_LAYOUT, capacity, &rax)) return StockXprofClientRejected;
    if ((rax >> 40) != STOCK_XPROF_TAG) return StockXprofClientProtocol;
    status = (unsigned)((rax >> 32) & 0xffu);
    n = (UINT32)rax;
    if (status == STOCK_XPROF_ST_SHORT_BUFFER) { *row_count = n; return StockXprofClientShort; }
    if (status == STOCK_XPROF_ST_BAD_VERSION) return StockXprofClientBadVersion;
    if (status == STOCK_XPROF_ST_NO_MARK) return StockXprofClientNoMark;
    if (status != STOCK_XPROF_ST_OK || n > capacity) return StockXprofClientProtocol;
    for (i = 0; i < n; ++i) {
        if (!call(context, STOCK_XPROF_OP_READ, i, STOCK_XPROF_FIELD_KEY, &rows[i].key) ||
            !call(context, STOCK_XPROF_OP_READ, i, STOCK_XPROF_FIELD_COUNT, &rows[i].count) ||
            !call(context, STOCK_XPROF_OP_READ, i, STOCK_XPROF_FIELD_CYCLES, &rows[i].cycles))
            return StockXprofClientRejected;
    }
    for (i = 0; i < STOCK_XPROF_META_COUNT; ++i)
        if (!call(context, STOCK_XPROF_OP_READ, STOCK_XPROF_ROW_META, i, &meta[i]))
            return StockXprofClientRejected;
    *row_count = n;
    return StockXprofClientOk;
}
#endif
