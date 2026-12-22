/** @file Forced exits that meet events (build.cmd l1-stock-uefi <preset>
 * fexit-events[-negative] [+forced-exit]): the board's side of
 * fexit_guest.asm.
 *
 * A fixture image, not a board to run an operating system on. The board is
 * unchanged except that its one vCPU starts in fexit_guest.asm, that VMMCALL
 * answers that guest, and that an entry can be held back (below). The guest
 * judges each of its five parts; this file prints the verdict and counts the
 * exits 60h of the part (stock_forced_exit.h).
 *
 * Holding an entry back. Whether a forced exit falls on the entry that
 * completes an event would be luck. The guest therefore asks for it
 * (StockFevtCallStall): the board arms its timer as always and then waits, in
 * L1 with GIF = 0, until the timer's vector is requested in L1's own local
 * APIC. The entry then starts with an event to deliver and a physical
 * interrupt pending. By APM vol. 2 (24593 Rev. 3.46) §15.20, physical p. 1016,
 * the event is taken before the first guest instruction; the manual does not
 * say whether the interrupt may cut its delivery. Either is allowed here:
 * the event has to arrive once.
 *
 * HV_FEXIT_EVENTS = 2, the negative image, makes the board do one thing wrong
 * in each part, so that each part has to fail by its own name:
 *   LOOP    the 4th tick's request is dropped                    LOST
 *   INJECT  the 2nd interrupted INT 41h is skipped, not repeated EVENT
 *   STEP    the 20th single-step trap is not injected            RIP
 *   SHADOW  a forced exit in the CLI stretch comes back with IF  INSIDE
 *   TPR     a forced exit under a raised TPR comes back with 0   INSIDE
 * The last two need a forced exit, so they need +forced-exit too.
 *
 * Serial lines, one per part and never switched:
 *   HV:FEVT:<LOOP|INJECT|STEP|SHADOW|TPR>:<PASS|NOTSHOWN|FAIL:<reason>>
 *     :ARMS=<ticks armed>:TICKS=<taken>:EVENTS=<handler entries of events>
 *     :FORCED=<exits 60h>:MET=<those at what the part is about>:HELD=<entries
 *     held back until the vector was requested>:CUT=<exits 60h that
 *     interrupted a delivery>:SH=<exits 60h in an interrupt shadow>
 *     [:FOUND=..:WANT=..]                           with FAIL only
 *   MET counts the exits 60h of held entries and those that interrupted a
 *   delivery (INJECT, STEP), those that found RFLAGS.TF (STEP), IF = 0 or a
 *   shadow (SHADOW), a V_TPR of the timer's class or above (TPR), and all of
 *   them (LOOP). An entry that only carried an event does not count: the guest
 *   may have run on for long behind it.
 *   NOTSHOWN: the guest found nothing wrong, but MET is 0, so the part shows
 *   nothing about forced exits.
 *   Reasons: LOST a tick did not come, EXTRA more ticks than armed, INSIDE a
 *   tick where none may be taken (FOUND = its RIP), EARLY a tick before the
 *   count was 0, EVENT a handler ran too often or not at all, and the RIP,
 *   RSP, ERROR code or CR2 of an event or DR6 of a single-step trap was wrong.
 *   HV:FEVT:DONE:FAIL=<parts failed>:NOTSHOWN=<parts>, then the stop FEXIT
 *   EVENTS COMPLETE
 *   HV:FEVT:TRAP:FRAME=<quadword at the handler's RSP>, then the stop FEXIT
 *   EVENTS TRAP: a vector the guest has no case for
 * All values are hexadecimal.
 *
 * Needs from the includer: fixed_vmcb.h, stock_cpu_exit.h, stock_uart(),
 * stock_uart_hex(), hv_config.h and, with HV_FORCED_EXIT, stock_forced_exit.h.
 * Host tests: lab/tests/fexit_fixture_test.c (this file), fexit_guest_test.py
 * (the guest) and fexit_fixture_loop_test.c (the run loop's hooks). */
#ifndef HV_FEXIT_FIXTURE_H
#define HV_FEXIT_FIXTURE_H
#include <stdint.h>

/** VMMCALL commands of the guest, in RAX; registers beside CALL_* in
 * fexit_guest.asm. */
enum { StockFevtCallBegin = 1, StockFevtCallStall, StockFevtCallEnd, StockFevtCallDone, StockFevtCallTrap };
enum { StockFevtLoop = 1, StockFevtInject, StockFevtStep, StockFevtShadow, StockFevtTpr, StockFevtParts = StockFevtTpr };
enum { StockFevtTimerVector = 0x42 };

/** Turns of a guest wait before its tick counts as lost: about 0.8 s. The same
 * loop took 0.19 s for 2^30 turns in the boots of journal trial 281. */
#define STOCK_FEVT_BOUND UINT64_C(0x100000000)
/** Turns that stand for one tick until part 1 has measured it: about 0.7 ms,
 * and a stretch without ticks is four times as long. */
#define STOCK_FEVT_SPIN  UINT64_C(0x400000)
/** Longest time an entry is held back past the armed deadline, in reference
 * counter units, and in polls should the counter stand still. */
#define STOCK_FEVT_HOLD_UNITS UINT64_C(100000)
#ifndef STOCK_FEVT_HOLD_POLLS
#define STOCK_FEVT_HOLD_POLLS (UINT64_C(1) << 24)
#endif

typedef struct {
    UINT32 part;         /**< the part that runs; 0 between parts */
    UINT32 completing;   /**< the entry in progress has an event to deliver or repeat */
    UINT32 cut;          /**< the last exit interrupted a delivery */
    UINT32 waited;       /**< the entry in progress was held back until the vector was requested */
    UINT64 hold;         /**< hold back the entry with the n-th event from now; 0 = none */
    UINT64 forced, met, held, cuts, shadows; /**< of this part, as in the lines */
    UINT32 failed, unshown;
    UINT64 planted;      /**< negative image: cases of this part's defect so far */
} StockFevt;
static StockFevt stock_fevt;

static inline void stock_fevt_kv(const char *key, UINT64 value) { stock_uart(key); stock_uart_hex(value); }

#if HV_FORCED_EXIT
/** Wait until the armed one-shot has expired and its vector is requested in
 * L1's own local APIC (IRR, register 200h + 10h * (vector / 32); APM vol. 2
 * Table 16-2, physical p. 1125). GIF = 0 and IF = 0: nothing is taken here.
 * @param epoch the reference counter's value at board time 0.
 * @return 1 when it is requested, 0 when nothing is armed or it did not come. */
static inline int stock_fevt_hold(const StockFexit *f, UINT64 epoch)
{
    if (!f->armed) return 0;
    void *const c = f->ops->context;
    const UINT64 limit = epoch + f->armed / 100u + STOCK_FEVT_HOLD_UNITS;
    for (UINT64 polls = 0; polls < STOCK_FEVT_HOLD_POLLS; ++polls) {
        if (f->ops->read(c, 0x200u + (StockFexitTimerVector >> 5) * 0x10u) & (1u << (StockFexitTimerVector & 31))) return 1;
        if (f->ops->clock(c) > limit) break;
    }
    return 0;
}
#endif

/** Directly before VMRUN, after the per-entry gate and, in a forced-exit
 * image, after the timer has been armed.
 * @return 1 when this entry is one the guest asked to hold back: the caller
 * then calls stock_fevt_hold() and hands its result to stock_fevt_waited(). */
static inline int stock_fevt_enter(StockFevt *p, UINT8 *vmcb)
{
    p->waited = 0;
    p->completing = p->part && (p->cut || (FIELD(UINT64, 0xa8) & (1u << 31)));
#if HV_FEXIT_EVENTS == 2
    if (p->part == StockFevtStep && (FIELD(UINT64, 0xa8) & 0x800007ffu) == 0x80000301u && ++p->planted == 20)
        FIELD(UINT64, 0xa8) = 0;
#endif
    return p->completing && p->hold && !--p->hold;
}

/** The entry in progress was held back; `requested`: until its vector was. */
static inline void stock_fevt_waited(StockFevt *p, int requested)
{
    p->waited = requested != 0;
    p->held += p->waited;
}

/** Directly after #VMEXIT, before the event layer looks at the VMCB. */
static inline void stock_fevt_exit(StockFevt *p, UINT8 *vmcb)
{
    p->cut = (FIELD(UINT32, 0x88) >> 31) & 1u;
    if (!p->part) return;
#if HV_FEXIT_EVENTS == 2
    if (p->part == StockFevtInject && p->cut && ((FIELD(UINT32, 0x88) >> 8) & 7u) == 4 && ++p->planted == 2) {
        FIELD(UINT64, Rip) += 2; /* past the INT 41h, as if it had been delivered */
        FIELD(UINT64, 0x88) = 0;
    }
#endif
    if (FIELD(UINT64, ExitCode) != 0x60) return;
    const UINT64 flags = FIELD(UINT64, Flags);
    const UINT32 shadow = FIELD(UINT32, 0x68) & 1u;
    ++p->forced;
    p->cuts += p->cut;
    p->shadows += shadow;
    switch (p->part) {
    case StockFevtInject: p->met += p->waited || p->cut; break;
    case StockFevtStep:   p->met += p->waited || p->cut || (flags & 0x100u); break;
    case StockFevtShadow: p->met += shadow || !(flags & 0x200u); break;
    case StockFevtTpr:    p->met += (FIELD(UINT32, IntControl) & 0xfu) >= (StockFevtTimerVector >> 4); break;
    default:              ++p->met;
    }
}

#if HV_FEXIT_EVENTS == 2
/** Negative image: after the exit's clock sample has raised the timer's edge
 * and before the next entry decides about it. */
static inline void stock_fevt_sampled(StockFevt *p, UINT8 *vmcb, StockXapic *apic)
{
    const uint32_t bit = 1u << (StockFevtTimerVector & 31);
    uint32_t *const irr = &apic->irr[StockFevtTimerVector >> 5];
    if (!(*irr & bit)) return;
    if (p->part == StockFevtLoop && ++p->planted == 4) *irr &= ~bit;
    if (FIELD(UINT64, ExitCode) != 0x60 || p->planted) return;
    if (p->part == StockFevtShadow && !(FIELD(UINT64, Flags) & 0x200u)) { FIELD(UINT64, Flags) |= 0x200u; p->planted = 1; }
    if (p->part == StockFevtTpr && apic->tpr) { apic->tpr = 0; p->planted = 1; }
}
#endif

/** The line of a part that ended. `reason` indexes `why`; 0 = nothing wrong. */
static inline void stock_fevt_report(StockFevt *p, UINT8 *vmcb, UINT64 frame[14], UINT64 reason)
{
    static const char *const part[] = { "", "LOOP", "INJECT", "STEP", "SHADOW", "TPR" };
    static const char *const why[] = { ":PASS", ":FAIL:LOST", ":FAIL:EXTRA", ":FAIL:INSIDE", ":FAIL:EARLY", ":FAIL:EVENT",
                                       ":FAIL:RIP", ":FAIL:RSP", ":FAIL:ERROR", ":FAIL:CR2", ":FAIL:DR6" };
    const int unshown = !reason && !p->met;
    p->failed += reason != 0;
    p->unshown += (UINT32)unshown;
    stock_uart("HV:FEVT:"); stock_uart(part[p->part]); stock_uart(unshown ? ":NOTSHOWN" : why[reason]);
    stock_fevt_kv(":ARMS=", *stock_cpu_gpr(vmcb, frame, 8)); stock_fevt_kv(":TICKS=", *stock_cpu_gpr(vmcb, frame, 9));
    stock_fevt_kv(":EVENTS=", *stock_cpu_gpr(vmcb, frame, 10));
    stock_fevt_kv(":FORCED=", p->forced); stock_fevt_kv(":MET=", p->met); stock_fevt_kv(":HELD=", p->held);
    stock_fevt_kv(":CUT=", p->cuts); stock_fevt_kv(":SH=", p->shadows);
    if (reason) {
        stock_fevt_kv(":FOUND=", *stock_cpu_gpr(vmcb, frame, 11));
        stock_fevt_kv(":WANT=", *stock_cpu_gpr(vmcb, frame, 6));
    }
    stock_uart("\r\n");
}

/** VMMCALL (81h) of the guest, CPL 0.
 * @return advance; terminal "FEXIT EVENTS COMPLETE" for the last command; the
 * board's #UD for anything that is no command here and now. */
static inline StockExitResult stock_fevt_call(StockFevt *p, UINT8 *vmcb, UINT64 frame[14])
{
    const char *gate = stock_cpu_insn_gate(vmcb, 0x81);
    if (gate) return stock_exit_terminal(gate, "UNH");
    const UINT64 rcx = *stock_cpu_gpr(vmcb, frame, 1), reason = *stock_cpu_gpr(vmcb, frame, 7);
    switch (FIELD(UINT64, Rax)) {
    case StockFevtCallBegin:
        if (p->part || !rcx || rcx > StockFevtParts) break;
        p->part = (UINT32)rcx;
        p->forced = p->met = p->held = p->cuts = p->shadows = p->hold = p->planted = 0;
        *stock_cpu_gpr(vmcb, frame, 2) = STOCK_FEVT_BOUND;
        *stock_cpu_gpr(vmcb, frame, 8) = STOCK_FEVT_SPIN;
        return stock_exit_advance();
    case StockFevtCallStall:
        if (!p->part || rcx > 0xffu) break;
        p->hold = rcx + 1;
        return stock_exit_advance();
    case StockFevtCallEnd:
        if (!p->part || rcx != p->part || reason > 10u) break;
        stock_fevt_report(p, vmcb, frame, reason);
        p->part = 0;
        return stock_exit_advance();
    case StockFevtCallDone:
        stock_fevt_kv("HV:FEVT:DONE:FAIL=", p->failed); stock_fevt_kv(":NOTSHOWN=", p->unshown); stock_uart("\r\n");
        return stock_exit_terminal("FEXIT EVENTS COMPLETE", 0);
    case StockFevtCallTrap:
        stock_fevt_kv("HV:FEVT:TRAP:FRAME=", rcx); stock_uart("\r\n");
        return stock_exit_terminal("FEXIT EVENTS TRAP", 0);
    }
    return stock_exit_vmmcall();
}
#endif
