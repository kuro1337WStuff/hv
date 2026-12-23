/** @file Diagnostic wire v5: CPUID-routed session/operation interface for
 * the stock x64 guest. The guest issues CPUID with EAX=1, sends the
 * sentinel in R10 and a nonzero caller tag in R11, and packs {slot:6,
 * seq_lo:11, seq_hi:11, data:36} into RCX. This replaces the earlier
 * VMMCALL checker; CPUID with the sentinel is a wire request even when
 * caller-supplied RCX happens to be 0 (per diagnostic-wire.svg).
 *
 * L0 consumes every session-shaped request and replies in R10 with
 * HV_WIRE_ACCEPTED or HV_WIRE_REJECTED. Session establishment (slot 12,
 * op 0) returns ACK in RAX and creates a one-class context bound to
 * (CR3, CPL, class, tag, R11). Operations increment the 22-bit sequence
 * atomically only after acceptance. Unknown/stale/cross-context requests
 * are rejected with HV_WIRE_FAILURE in RAX and no unrelated state change.
 * No guest memory is touched on this path. */
#ifndef HV_STOCK_HYPERCALL_H
#define HV_STOCK_HYPERCALL_H

#define HV_WIRE_SENTINEL   0x4856523353454e54ull /* "HVR3SENT" */
#define HV_WIRE_ACCEPTED   0x4856523341435054ull /* "HVR3ACPT" */
#define HV_WIRE_REJECTED   0x4856523352454a54ull /* "HVR3REJT" */
#define HV_WIRE_ACK        0x32535348ull         /* "HSS2" */
#define HV_WIRE_VERSION    5ull
#define HV_WIRE_FAILURE    0xfffffffffffffe00ull
#define HV_WIRE_MAX_SEQ    0x3fffffull
#define HV_WIRE_SLOT_SESSION 12u
#define HV_WIRE_SLOT_DIAG    32u
#define HV_WIRE_SLOT_CR3VIEW 34u
/** Board total of the entries with an injected event. The op data selects the
 * count: 0 all of them, 1 those a kick ended, 2 those of 1 whose delivery was
 * reported as interrupted (stock_event_kicks.h). RAX only, class DIAG. Refused
 * like an unassigned slot, without advancing the sequence, where
 * STOCK_EVENT_KICKS is 0. */
#define HV_WIRE_SLOT_EVENT_KICKS 35u
#define HV_WIRE_CLASS_QUERY  0x01u
#define HV_WIRE_CLASS_MEMRD  0x02u
#define HV_WIRE_CLASS_MEMWR  0x04u
#define HV_WIRE_CLASS_DIAG   0x10u
#include "stock_exit_profile.h" /* slot 33 handler; needs only UINT8/32/64 */
#include "stock_event_kicks.h"

/** Tiny read-only state backing the diagnostic class (slot 32). */
typedef struct {
    UINT64 exits, last_exit, last_rip, last_info1;
    UINT32 session_gen;
    /** Count of consumed wire requests (accepted or rejected) and the
     * packed RCX of the most recent one; L0 uses the count to emit one
     * serial receipt per request. */
    UINT64 wire_requests, wire_last_rcx;
    UINT32 receipts[2]; /**< receipts printed: [0] of refused, [1] of accepted requests (stock_wire_receipt) */
#if STOCK_EVENT_KICKS
    StockEventKicks event_kicks; /**< sum over the vCPUs, for HV_WIRE_SLOT_EVENT_KICKS */
#endif
} StockHvStats;

typedef struct {
    UINT8 valid;
    UINT64 cr3, tag;
    UINT8 cpl, cls;
    UINT32 next_seq;
    UINT32 gen;
} StockHvSession;

#if HV_WIRE /* hv_config.h: 0 in an image built with -wire, which counts exits and has nothing else of this file */
/** Most receipts of a run, for refused and for accepted requests. Any program
 * of the guest can ask, so the serial log must not grow with its requests. The
 * two are counted apart: refusals cannot use up a benchmark's receipts. One run
 * of lab/guest/hvbench.c stays below the second number even with 31 batches and
 * every exit kind in every profile window: 33 windows of at most 1 + 3 * 176 +
 * 17 + 6 * 8 + 2 requests on eight vCPUs, and 2111 of hypercall_ping. */
enum { StockWireRefusedLines = 256, StockWireAcceptedLines = 32768 };
typedef enum { StockWireQuiet, StockWirePrint, StockWirePrintLast } StockWireReceipt;

/** Book the receipt of one consumed request. @return whether to print it;
 * PrintLast: it is the last of its kind, and the log has to say so. */
static inline StockWireReceipt stock_wire_receipt(StockHvStats *stats, int accepted)
{
    UINT32 *n = &stats->receipts[accepted != 0];
    const UINT32 most = accepted ? StockWireAcceptedLines : StockWireRefusedLines;
    if (*n >= most) return StockWireQuiet;
    return ++*n == most ? StockWirePrintLast : StockWirePrint;
}

/** Parse the packed RCX header. Seq is seq_hi:seq_lo (22 bits), slot is
 * the top 6 bits, and data is the low 36 bits. */
static inline void stock_wire_unpack(UINT64 rcx, unsigned *slot, UINT32 *seq, UINT64 *data)
{
    *slot = (unsigned)((rcx >> 58) & 0x3full);
    *seq = (UINT32)(((rcx >> 47) & 0x7ffull) << 11) | (UINT32)((rcx >> 36) & 0x7ffull);
    *data = (rcx & ((1ull << 36) - 1ull));
}

static inline UINT64 stock_wire_pack(unsigned slot, UINT32 seq, UINT64 data)
{
    UINT64 v = (UINT64)(slot & 0x3fu) << 58;
    v |= (UINT64)((seq >> 11) & 0x7ffu) << 47;
    v |= (UINT64)(seq & 0x7ffu) << 36;
    v |= data & ((1ull << 36) - 1ull);
    return v;
}

/** One CPUID VM-exit wire request. @rax is CPUID leaf (must be 1), @rcx
 * the packed request, @rdx the class for session control, @r10 the
 * sentinel (also receives ACCEPTED/REJECTED), @r11 the caller tag, @r8
 * the wire version for session control. @session is L0-private.
 * Returns nonzero when the exit was a wire request and was consumed.
 * @xprof is the timeline of the vCPU that asks, for slot 33. */
static inline int stock_wire_dispatch(volatile UINT64 *rax, volatile UINT64 *rcx, volatile UINT64 *rdx,
        volatile UINT64 *r8, volatile UINT64 *r10, volatile UINT64 *r11, UINT8 cpl,
        StockHvSession *session, StockHvStats *stats, StockXprofTimeline *xprof)
{
    (void)xprof; /* unused when the profile is compiled out */
    if (!rax || !rcx || !rdx || !r8 || !r10 || !r11 || !session) return 0;
    if (*rax != 1ull || *r10 != HV_WIRE_SENTINEL || *r11 == 0) return 0;
    unsigned slot; UINT32 seq; UINT64 data;
    stock_wire_unpack(*rcx, &slot, &seq, &data);
    if (stats) { ++stats->wire_requests; stats->wire_last_rcx = *rcx; }
    *r10 = HV_WIRE_REJECTED;
    *rax = HV_WIRE_FAILURE;
    if (slot == HV_WIRE_SLOT_SESSION) {
        /* establish (data 0) or retire (data 1); seq must be 0 and RDX
         * carries the class (version 5 is R8). */
        if (seq != 0 || data > 1 || *r8 != HV_WIRE_VERSION) return 1;
        if (data == 1) {
            if (!session->valid || session->tag != *r11 || session->cpl != cpl ||
                session->cls != (UINT8)*rdx) return 1;
            session->valid = 0;
            *r10 = HV_WIRE_ACCEPTED; *rax = HV_WIRE_ACK;
            return 1;
        }
        if (*rdx != HV_WIRE_CLASS_QUERY && *rdx != HV_WIRE_CLASS_MEMRD &&
            *rdx != HV_WIRE_CLASS_MEMWR && *rdx != HV_WIRE_CLASS_DIAG) return 1;
        session->valid = 1; session->cr3 = 0; session->tag = *r11;
        session->cpl = cpl; session->cls = (UINT8)*rdx; session->next_seq = 1;
        session->gen = ++stats->session_gen;
        *r10 = HV_WIRE_ACCEPTED; *rax = HV_WIRE_ACK;
        return 1;
    }
    if (slot >= 35 && !(STOCK_EVENT_KICKS && slot == HV_WIRE_SLOT_EVENT_KICKS)) return 1; /* unassigned */
    if (slot == 4 || slot == 5 || slot == 6 || slot == 7 || slot == 8 ||
        slot == 9 || slot == 10 || slot == 11 || (slot >= 16 && slot <= 30))
        return 1; /* retired */
    if (!session->valid) return 1;
    if (session->tag != *r11 || session->cpl != cpl) return 1;
    if (seq != session->next_seq || seq > HV_WIRE_MAX_SEQ) return 1;
    if (slot == HV_WIRE_SLOT_DIAG) {
        if (session->cls != HV_WIRE_CLASS_DIAG) return 1;
        *r10 = HV_WIRE_ACCEPTED;
        *rax = stats ? stats->exits : 0;
        session->next_seq = seq + 1;
        return 1;
    }
#if HV_WITH_EXIT_PROFILE
    if (slot == HV_WIRE_SLOT_EXIT_PROFILE) { /* stock_exit_profile_wire.h; RAX only */
        UINT64 reply = 0;
        if (session->cls != HV_WIRE_CLASS_DIAG ||
            !stock_xprof_wire(data, *rdx, *r8, stats ? stats->exits : 0, &reply,xprof)) return 1;
        *r10 = HV_WIRE_ACCEPTED; *rax = reply;
        session->next_seq = seq + 1;
        return 1;
    }
#endif
#if STOCK_EVENT_KICKS
    if (slot == HV_WIRE_SLOT_EVENT_KICKS) {
        if (session->cls != HV_WIRE_CLASS_DIAG || data > 2 || !stats) return 1;
        const StockEventKicks *c = &stats->event_kicks;
        *r10 = HV_WIRE_ACCEPTED; *rax = data == 0 ? c->injected : data == 1 ? c->kicked : c->cut;
        session->next_seq = seq + 1;
        return 1;
    }
#endif
    if (slot == HV_WIRE_SLOT_CR3VIEW) return 1; /* L2 unsupported */
    return 1; /* other admitted slots not implemented in this profile */
}
#endif
#endif
