/** @file Forced exits that meet events (build.cmd l1-stock-uefi <preset>
 * fexit-events[-negative|-lost] [+forced-exit]): the board's side of
 * fexit_guest.asm.
 *
 * A fixture image, not a board to run an operating system on. The board is
 * unchanged except that its one vCPU starts in fexit_guest.asm, that VMMCALL
 * answers that guest, and that an entry can be held back (below). The guest
 * judges each of its six parts; this file prints the verdict and counts the
 * exits 60h of the part (stock_forced_exit.h).
 *
 * Holding an entry back. Whether a forced exit falls on the entry that
 * completes an event would be luck. The guest therefore asks for it
 * (StockFevtCallPass): the board arms its timer as always and then waits, in
 * L1 with GIF = 0, until the timer's vector is requested in L1's own local
 * APIC. The entry then starts with an event to deliver and a physical
 * interrupt pending. By APM vol. 2 (24593 Rev. 3.46) §15.20, physical p. 1016,
 * the event is taken before the first guest instruction; the manual does not
 * say whether the interrupt may cut its delivery. Either is allowed here:
 * the event has to arrive once. Nor does a requested interrupt have to end
 * the entry at once: on VMware nested SVM (journal/trials/291.md) no held
 * entry of STEP ended with 60h while the #DB handler could exit first. So a
 * held entry that ends with 60h (MET) does not say how far the guest ran
 * behind the event. AT and CUT do.
 *
 * HV_FEXIT_EVENTS = 2, the negative image, makes the board do one thing wrong
 * in each part, so that each part has to fail by its own name:
 *   LOOP    the 4th tick's request is dropped                    LOST
 *   INJECT  the 2nd interrupted INT 41h is skipped, not repeated EVENT
 *   STEP    the 20th single-step trap is not injected            RIP
 *   CLI     a forced exit with IF = 0 comes back with IF = 1     INSIDE
 *   SHADOW  a forced exit in a shadow comes back without it      INSIDE
 *   TPR     a forced exit under a raised TPR comes back with 0   INSIDE
 * The last three need a forced exit, so they need +forced-exit too. The one of
 * SHADOW needs it on the one instruction behind an STI or a MOV SS, where
 * interrupts are not recognized (APM vol. 2 §15.21.5, physical p. 1019). When
 * none falls there, the negative prints NOTSHOWN for SHADOW like the other
 * image.
 *
 * HV_FEXIT_EVENTS = 3, the image fexit-events-lost, needs +forced-exit: the
 * board's own timer is dead behind its self-test (stock_fexit_start,
 * stock_uefi.h), so that a boot shows what lost interrupts look like. No forced
 * exit comes, each part fails with LOST at its first tick, and HV:FEXIT:TOTAL
 * (an image with `counters`) counts one LOST for each. No entry is held back:
 * the vector it would wait for never comes.
 *
 * Serial lines, one per part and never switched:
 *   HV:FEVT:<LOOP|INJECT|STEP|CLI|SHADOW|TPR>:<PASS|NOTSHOWN|FAIL:<reason>>
 *     :ARMS=<ticks armed>:TICKS=<taken>:EVENTS=<handler entries of events>
 *     <counts>[:FOUND=..:WANT=..]                   the last two with FAIL only
 *   <counts>:
 *     :FORCED= exits 60h
 *     :MET=    of these: in the guest's wait for the tick (LOOP), in the
 *              stretch with IF = 0 (CLI) or with a V_TPR of the timer's class or
 *              above (TPR), in an interrupt shadow (SHADOW); the end of a held
 *              entry or of a delivery (INJECT, STEP) or with RFLAGS.TF set (STEP)
 *     :HELD=   entries held back until the vector was requested
 *     :CUT=    exits 60h that interrupted a delivery (EXITINTINFO.V)
 *     :SH=     exits 60h in an interrupt shadow
 *     :AT=     exits 60h of held entries at the first instruction of the
 *              event's handler
 *     :TF=     exits 60h that found RFLAGS.TF set
 *   NOTSHOWN: the guest found nothing wrong, but no forced exit fell on what
 *   the part is about, so it shows nothing about forced exits: INJECT with
 *   AT and CUT 0 in the kinds PF and UD, the only ones that inject an event,
 *   STEP with AT, CUT and TF 0, the others with MET 0. MET is not
 *   enough for INJECT and STEP. A held entry only says that the interrupt was
 *   requested when the event was delivered; the guest may have run on for long.
 *   HV:FEVT:KIND:<name><counts>, behind the line of INJECT, STEP and SHADOW, one
 *   for each kind of pass, so that one kind does not hide that another met
 *   nothing. INJECT: INT:REPEATED, BP:REPEATED, PF:INJECTED, UD:INJECTED; STEP:
 *   DR6, WAIT, QUIET; SHADOW: STI, SS.
 *   REPEATED: nothing is injected. The board lets the guest execute the INT 41h
 *   or INT3 again, and the processor delivers it. AT says there that the
 *   interrupt was taken directly behind that instruction, CUT that it ended the
 *   processor's own delivery; neither says anything about EVENTINJ. It may also
 *   be taken ahead of the instruction: then RIP is FROM below, and AT and CUT
 *   stay 0.
 *   Reasons: LOST a tick did not come, EXTRA more ticks than armed, INSIDE a
 *   tick where none may be taken (FOUND = its RIP), EARLY a tick before the
 *   count was 0, EVENT a handler ran too often or not at all, and the RIP,
 *   RSP, ERROR code or CR2 of an event or DR6 of a single-step trap was wrong.
 *   HV:FEVT:HELD:<kind>:EVENT=<EVENTINJ, 0 = the instruction is repeated>:FROM=
 *     <RIP at the entry>:EXIT=<EXITCODE that ended it>:RIP=..:FLAGS=<RFLAGS at
 *     that exit>[:BEHIND=<exits from there to the next 60h, 0 = this one>
 *     :RIP60=..:FLAGS60=<RFLAGS at that 60h>]
 *   behind these, for the first StockFevtHeldLines held entries of the part.
 *   Without the bracket no 60h came before the next held entry or the end of
 *   the part.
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
enum { StockFevtCallBegin = 1, StockFevtCallPass, StockFevtCallEnd, StockFevtCallDone, StockFevtCallTrap };
enum { StockFevtLoop = 1, StockFevtInject, StockFevtStep, StockFevtCli, StockFevtShadow, StockFevtTpr,
       StockFevtParts = StockFevtTpr };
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
/** Held entries of a part that get a line. INJECT holds its four kinds in the
 * first four, STEP its three in the first three. */
enum { StockFevtHeldLines = 4 };
/** Rows of the counts: one per kind of pass, then the part's sum. */
enum { StockFevtKinds = 4, StockFevtAll = StockFevtKinds };
/** Counts of a row, in the order of stock_fevt_keys. */
enum { StockFevtCntForced, StockFevtCntMet, StockFevtCntHeld, StockFevtCntCut, StockFevtCntSh, StockFevtCntAt,
       StockFevtCntTf, StockFevtCounts };
static const char *const stock_fevt_keys[StockFevtCounts] = { ":FORCED=", ":MET=", ":HELD=", ":CUT=", ":SH=", ":AT=", ":TF=" };
/** The kinds of INJECT whose event the board injects. */
enum { StockFevtKindPf = 2, StockFevtKindUd = 3 };
/** Kinds of the passes of a part; none for a part whose passes are alike. */
static const char *const stock_fevt_kinds[StockFevtParts + 1][StockFevtKinds] = {
    [StockFevtInject] = { "INT:REPEATED", "BP:REPEATED", [StockFevtKindPf] = "PF:INJECTED", [StockFevtKindUd] = "UD:INJECTED" },
    [StockFevtStep] = { "DR6", "WAIT", "QUIET" },
    [StockFevtShadow] = { "STI", "SS" } };

/** One held entry as its line prints it. */
typedef struct {
    UINT32 kind;
    UINT64 event, from;        /**< EVENTINJ and RIP at the entry */
    UINT64 code, rip, flags;   /**< the exit that ended it */
    UINT64 behind, rip60, flags60; /**< the next exit 60h; only with `taken` */
    UINT32 taken;
} StockFevtHeld;

typedef struct {
    UINT32 part;         /**< the part that runs; 0 between parts */
    UINT32 completing;   /**< the entry in progress has an event to deliver or repeat */
    UINT32 cut;          /**< the last exit interrupted a delivery */
    UINT32 waited;       /**< the entry in progress was held back until the vector was requested */
    UINT64 hold;         /**< hold back the entry with the n-th event from now; 0 = none */
    UINT64 handler;      /**< first instruction of the handler of the event asked for */
    UINT64 low, high;    /**< the stretch the part is about (LOOP, CLI, TPR) */
    UINT64 event, from;  /**< EVENTINJ and RIP of the entry in progress */
    UINT32 kind;         /**< of the pass that runs */
    UINT64 n[StockFevtAll + 1][StockFevtCounts]; /**< of this part, as in the lines */
    UINT32 lines;        /**< entries of `first` in use */
    UINT32 following;    /**< the last of them has not seen its 60h yet */
    StockFevtHeld first[StockFevtHeldLines];
    UINT32 failed, unshown;
    UINT64 planted;      /**< negative image: cases of this part's defect so far */
} StockFevt;
static StockFevt stock_fevt;

static inline void stock_fevt_kv(const char *key, UINT64 value) { stock_uart(key); stock_uart_hex(value); }

/** Add 0 or 1 to a count of the pass's kind and of the part. */
static inline void stock_fevt_count(StockFevt *p, unsigned what, int yes)
{
    p->n[p->kind][what] += yes != 0;
    p->n[StockFevtAll][what] += yes != 0;
}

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
    p->event = FIELD(UINT64, 0xa8);
    p->from = FIELD(UINT64, Rip);
#if HV_FEXIT_EVENTS == 3
    return 0;
#else
    return p->completing && p->hold && !--p->hold;
#endif
}

/** The entry in progress was held back; `requested`: until its vector was. */
static inline void stock_fevt_waited(StockFevt *p, int requested)
{
    p->waited = requested != 0;
    stock_fevt_count(p, StockFevtCntHeld, requested);
}

/** Keep how a held entry ended, and where the next exit 60h came. */
static inline void stock_fevt_follow(StockFevt *p, UINT8 *vmcb)
{
    if (p->waited) {
        p->following = p->lines < StockFevtHeldLines;
        if (!p->following) return;
        StockFevtHeld *h = &p->first[p->lines++];
        h->kind = p->kind; h->event = p->event; h->from = p->from;
        h->code = FIELD(UINT64, ExitCode); h->rip = FIELD(UINT64, Rip); h->flags = FIELD(UINT64, Flags);
        h->behind = 0; h->taken = 0;
    } else if (p->following) ++p->first[p->lines - 1].behind;
    if (!p->following || FIELD(UINT64, ExitCode) != 0x60) return;
    StockFevtHeld *h = &p->first[p->lines - 1];
    h->rip60 = FIELD(UINT64, Rip); h->flags60 = FIELD(UINT64, Flags); h->taken = 1;
    p->following = 0;
}

/** Directly after #VMEXIT, before the event layer looks at the VMCB. */
static inline void stock_fevt_exit(StockFevt *p, UINT8 *vmcb)
{
    p->cut = (FIELD(UINT32, 0x88) >> 31) & 1u;
    if (!p->part) return;
    stock_fevt_follow(p, vmcb);
#if HV_FEXIT_EVENTS == 2
    if (p->part == StockFevtInject && p->cut && ((FIELD(UINT32, 0x88) >> 8) & 7u) == 4 && ++p->planted == 2) {
        FIELD(UINT64, Rip) += 2; /* past the INT 41h, as if it had been delivered */
        FIELD(UINT64, 0x88) = 0;
    }
#endif
    if (FIELD(UINT64, ExitCode) != 0x60) return;
    const UINT64 rip = FIELD(UINT64, Rip);
    const int stepped = (FIELD(UINT64, Flags) & 0x100u) != 0, off = !(FIELD(UINT64, Flags) & 0x200u);
    const int shadow = (FIELD(UINT32, 0x68) & 1u) != 0, there = rip >= p->low && rip <= p->high;
    int met = 0;
    switch (p->part) {
    case StockFevtLoop:   met = there; break;
    case StockFevtInject: met = p->waited || p->cut; break;
    case StockFevtStep:   met = p->waited || p->cut || stepped; break;
    case StockFevtCli:    met = there && off; break;
    case StockFevtShadow: met = shadow; break;
    case StockFevtTpr:    met = there && (FIELD(UINT32, IntControl) & 0xfu) >= (StockFevtTimerVector >> 4); break;
    }
    stock_fevt_count(p, StockFevtCntForced, 1);
    stock_fevt_count(p, StockFevtCntMet, met);
    stock_fevt_count(p, StockFevtCntCut, p->cut != 0);
    stock_fevt_count(p, StockFevtCntSh, shadow);
    stock_fevt_count(p, StockFevtCntAt, p->waited && !p->cut && rip == p->handler);
    stock_fevt_count(p, StockFevtCntTf, stepped);
}

/** Whether a forced exit fell on what the part is about (NOTSHOWN above). */
static inline int stock_fevt_shown(const StockFevt *p)
{
    const UINT64 *n = p->n[StockFevtAll], *pf = p->n[StockFevtKindPf], *ud = p->n[StockFevtKindUd];
    if (p->part == StockFevtInject)
        return pf[StockFevtCntAt] || pf[StockFevtCntCut] || ud[StockFevtCntAt] || ud[StockFevtCntCut];
    if (p->part == StockFevtStep) return n[StockFevtCntAt] || n[StockFevtCntCut] || n[StockFevtCntTf];
    return n[StockFevtCntMet] != 0;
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
    if (p->part == StockFevtCli && !(FIELD(UINT64, Flags) & 0x200u)) { FIELD(UINT64, Flags) |= 0x200u; p->planted = 1; }
    if (p->part == StockFevtShadow && (FIELD(UINT32, 0x68) & 1u)) { FIELD(UINT32, 0x68) &= ~1u; p->planted = 1; }
    if (p->part == StockFevtTpr && apic->tpr) { apic->tpr = 0; p->planted = 1; }
}
#endif

static inline void stock_fevt_counts(const UINT64 n[StockFevtCounts])
{
    for (unsigned i = 0; i < StockFevtCounts; ++i) stock_fevt_kv(stock_fevt_keys[i], n[i]);
}

/** The lines of a part that ended. `reason` indexes `why`; 0 = nothing wrong. */
static inline void stock_fevt_report(StockFevt *p, UINT8 *vmcb, UINT64 frame[14], UINT64 reason)
{
    static const char *const part[] = { "", "LOOP", "INJECT", "STEP", "CLI", "SHADOW", "TPR" };
    static const char *const why[] = { ":PASS", ":FAIL:LOST", ":FAIL:EXTRA", ":FAIL:INSIDE", ":FAIL:EARLY", ":FAIL:EVENT",
                                       ":FAIL:RIP", ":FAIL:RSP", ":FAIL:ERROR", ":FAIL:CR2", ":FAIL:DR6" };
    const char *const *kind = stock_fevt_kinds[p->part];
    const int unshown = !reason && !stock_fevt_shown(p);
    p->failed += reason != 0;
    p->unshown += (UINT32)unshown;
    stock_uart("HV:FEVT:"); stock_uart(part[p->part]); stock_uart(unshown ? ":NOTSHOWN" : why[reason]);
    stock_fevt_kv(":ARMS=", *stock_cpu_gpr(vmcb, frame, 8)); stock_fevt_kv(":TICKS=", *stock_cpu_gpr(vmcb, frame, 9));
    stock_fevt_kv(":EVENTS=", *stock_cpu_gpr(vmcb, frame, 10));
    stock_fevt_counts(p->n[StockFevtAll]);
    if (reason) {
        stock_fevt_kv(":FOUND=", *stock_cpu_gpr(vmcb, frame, 11));
        stock_fevt_kv(":WANT=", *stock_cpu_gpr(vmcb, frame, 6));
    }
    stock_uart("\r\n");
    for (UINT32 i = 0; i < StockFevtKinds && kind[i]; ++i) {
        stock_uart("HV:FEVT:KIND:"); stock_uart(kind[i]); stock_fevt_counts(p->n[i]); stock_uart("\r\n");
    }
    for (UINT32 i = 0; i < p->lines; ++i) {
        const StockFevtHeld *h = &p->first[i];
        stock_uart("HV:FEVT:HELD:"); stock_uart(kind[h->kind]);
        stock_fevt_kv(":EVENT=", h->event); stock_fevt_kv(":FROM=", h->from);
        stock_fevt_kv(":EXIT=", h->code); stock_fevt_kv(":RIP=", h->rip); stock_fevt_kv(":FLAGS=", h->flags);
        if (h->taken) {
            stock_fevt_kv(":BEHIND=", h->behind); stock_fevt_kv(":RIP60=", h->rip60);
            stock_fevt_kv(":FLAGS60=", h->flags60);
        }
        stock_uart("\r\n");
    }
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
        p->low = *stock_cpu_gpr(vmcb, frame, 2);
        p->high = *stock_cpu_gpr(vmcb, frame, 8);
        p->hold = p->planted = 0;
        p->kind = p->lines = p->following = 0;
        __stosb((UINT8 *)p->n, 0, sizeof p->n);
        *stock_cpu_gpr(vmcb, frame, 2) = STOCK_FEVT_BOUND;
        *stock_cpu_gpr(vmcb, frame, 8) = STOCK_FEVT_SPIN;
        return stock_exit_advance();
    case StockFevtCallPass:
        if (rcx >= StockFevtKinds || !stock_fevt_kinds[p->part][rcx] || *stock_cpu_gpr(vmcb, frame, 2) > 0xffu) break;
        p->kind = (UINT32)rcx;
        p->hold = *stock_cpu_gpr(vmcb, frame, 2);
        p->handler = *stock_cpu_gpr(vmcb, frame, 8);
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
