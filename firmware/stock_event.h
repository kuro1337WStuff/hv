/** @file Guest event delivery for the single-vCPU stock board.
 * AMD APM vol. 2 (24593 r3.46) §15.7.2-15.7.3 (EXITINTINFO), §15.13.5
 * (VINTR intercept), §15.20 (EVENTINJ), §15.21.1-15.21.6 (V_INTR_MASKING,
 * V_TPR, V_IRQ, V_IGN_TPR, interrupt shadow), §15.21.9-15.21.10 (NMI,
 * vNMI), Appendix B Table B-1 (VMCB 00Ch, 060h, 068h, 088h, 0A8h, 0C8h).
 *
 * This file is the only writer of EVENTINJ (VMCB 0A8h), of the virtual
 * interrupt bits of VMCB 060h, of the VINTR (bit 4) and IRET (bit 20)
 * intercept bits of VMCB 00Ch and of the CR8-write intercept (bit 24) of
 * VMCB 000h. An INIT of the vCPU (stock_vcpu_start.h) is the one other
 * writer of EVENTINJ and VMCB 060h, and resets this state with them.
 * All state belongs to one stopped vCPU; call only between
 * #VMEXIT and the next VMRUN. `vmcb` is the host-virtual address of the
 * L1-owned VMCB page, never a guest address. No function here touches the
 * host APIC or sleeps; one, stock_event_insn_done(), retires an
 * instruction, for every owner that completes one.
 *
 * Task priority without CR8 exits (§15.21.2, §15.21.4, §16.6.4).
 * With V_INTR_MASKING set, a guest MOV to or from CR8 (and its LOCK MOV
 * CR0 form, §15.21.3) normally accesses V_TPR directly. The only intercept
 * is a write with a nonzero TPR sub-class, as described below.
 * §15.21 names no separate feature flag for V_TPR. The board's SVM
 * admission is the only gate, and a host that runs this
 * board nested has to be shown to honour §15.21.2 and §15.21.4 by the
 * fixture cases TPR and TPR-NPF (event_guest.asm) before a guest that
 * depends on it is trusted there.
 *  - One owner at a time. While the vCPU is stopped the owner is the xAPIC
 *    model's TPR (stock_xapic.h, 8 bits). While the guest runs, the owner
 *    of TPR[7:4] is V_TPR in the processor and nothing in L1 reads the
 *    model: every reader (delivery decision, PPR, APR and TPR reads of the
 *    emulated xAPIC page, the HLT wait) runs between a #VMEXIT and the next
 *    VMRUN.
 *  - To the processor: stock_event_enter() writes V_TPR = TPR[7:4] on
 *    every entry, so an emulated store to the xAPIC TPR (offset 80h, always
 *    an exit) is in force at the next instruction the guest executes.
 *  - From the processor: stock_event_exited() is the first thing after
 *    every #VMEXIT that looks at the model. If V_TPR differs from TPR[7:4]
 *    the guest wrote CR8, and the model becomes V_TPR << 4: a CR8 write
 *    clears the sub-class TPR[3:0] (§16.6.4).
 *  - The sub-class is the one thing V_TPR cannot carry: a CR8 write of the
 *    class TPR already has would have to clear a nonzero TPR[3:0], and
 *    leaves V_TPR as it was. So while TPR[3:0] is nonzero (only an xAPIC
 *    store can make it so) the entry intercepts CR8 writes, the write is
 *    emulated (stock_exit_cr, EXITCODE 18h) and the intercept is gone again
 *    with the sub-class. CR8 reads need no such help: they return the
 *    class.
 *  - Delivery of a request that TPR masks. A request whose class is above
 *    the in-service class but not above TPR[7:4] is offered to the
 *    processor as V_IRQ with its vector and V_INTR_PRIO, V_IGN_TPR clear,
 *    and stays in IRR. The processor compares V_INTR_PRIO with the live
 *    V_TPR (§15.21.4) and takes the interrupt at the first boundary at
 *    which the guest's CR8 allows it, with IF set and outside an interrupt
 *    shadow, without any #VMEXIT. V_IRQ is cleared when it is taken and
 *    written back at the next #VMEXIT (§15.21.4); stock_event_exited() then
 *    moves the vector from IRR to ISR, before any xAPIC access of that exit
 *    is emulated. Until then the model lacks an in-service bit the guest
 *    cannot observe: every xAPIC access, the EOI included, is an exit.
 *    Nothing else can be delivered in between (one V_IRQ, and EVENTINJ only
 *    acts at VMRUN), so the in-service class the offer was made under still
 *    holds when it is taken. An offer the processor has not taken is
 *    withdrawn and decided again at every entry.
 *  - No stale value decides a delivery. A vector is accepted at entry only
 *    with the TPR of that entry, which the processor uses unchanged for its
 *    first boundary; an offered vector is not decided here at all.
 *  - Interrupt shadow. At entry a vector is accepted only outside a shadow
 *    (inside one the window is requested, rule 3 of stock_event_enter):
 *    acceptance moves it to ISR, and the shadowed instruction may still be
 *    a CLI or a MOV that raises CR8. A vector the processor has taken is
 *    accepted at the exit that reports it, whatever shadow that exit
 *    carries: it has been delivered. An offer accepts nothing, so it is
 *    made inside a shadow too, for instance on the entry after a lazy page
 *    owner has restarted the instruction behind an STI
 *    (stock_lazy_long_profile). The processor holds a virtual interrupt
 *    back for the shadow as it does for V_TPR (§15.21.4), so a request
 *    offered there cannot be taken before the shadowed instruction ends.
 *    If a MOV lowers CR8 without an exit, the offer is still in V_IRQ at
 *    that boundary. If the MOV exits for a nonzero TPR sub-class,
 *    stock_event_insn_done() ends the shadow with the instruction, so the
 *    next entry decides the now eligible vector like any other.
 *  - A completed instruction ends the shadow (stock_event_insn_done). A
 *    vector, or an NMI without vNMI, that waited behind it is accepted or
 *    injected at the next entry, unless that entry carries the #DB of a
 *    single step or breakpoint; then the window is requested with it.
 * What a guest can newly observe:
 *  - Time. The board samples its reference clock only at a #VMEXIT, and
 *    physical interrupts do not end a guest run (with HV_FORCED_EXIT the
 *    board's own timer does, stock_forced_exit.h), so the xAPIC timer raises
 *    its request at the first exit after its deadline. The old CR8 path
 *    sampled every 256th C entry, not every 256th MOV: the stub could
 *    retire 1,023 CR8 exits before returning one to C. Ordinary CR8 moves
 *    no longer exit. Code that executes only those moves and non-exiting
 *    instructions now waits for its timer interrupt until its next exit of
 *    any kind (port, MSR, RDTSC, CPUID, HLT, an emulated device access, a
 *    nested page fault), as code without CR8 moves always did. Only
 *    HV_FORCED_EXIT bounds that wait: it makes an exit when the edge is due.
 *  - Outside 64-bit mode the LOCK MOV CR0 form used to end the run ("CR8
 *    OUTSIDE LONG MODE"); it now executes as on any AMD processor, and
 *    still stops when it is a write that the sub-class rule intercepts.
 *
 * Per entry the caller runs: stock_event_exited() once after #VMEXIT,
 * then stock_event_int1() when stock_event_int1_due() (the firmware does
 * both through stock_event_int1_exit(), stock_event_int1.h), then its exit
 * dispatch (stock_event_exit(), stock_event_exception()), then
 * stock_event_enter() once immediately before VMRUN, then the per-entry
 * gates stock_event_entry_legal() and stock_event_cr_legal(). A caller that
 * gives an entry up before VMRUN calls stock_event_enter() and the gates
 * again (the function's contract has the rule).
 *
 * Known limits (no single-step is used; every case but the last two is a
 * delay or an early end of NMI blocking, never a lost event):
 *  - without vNMI, an NMI latched while the guest is NMI-blocked is
 *    injected at the first exit after the intercepted IRET has retired, not
 *    at the IRET boundary itself; likewise after a MOV SS shadow with IF=0;
 *  - NMI blocking ends at the first exit whose RIP differs from the
 *    intercepted IRET, also when that IRET faulted instead of retiring;
 *  - a reflected INT3 followed, without any exit, by a second INT3 at the
 *    return address whose own delivery is interrupted is taken for the
 *    first one (possible only for a caller that intercepts #BP and clears
 *    that intercept for the entry that injects it; the stock policy does
 *    not intercept #BP or #OF, so its INT3 and INTO are always native);
 *  - INT1 (ICEBP, opcode F1h) is not intercepted, so its #DB is delivered by
 *    the processor, and an interrupted delivery is reported as an
 *    exception, type 3 vector 1 (§15.7.2). The manual has no sentence for
 *    the RIP saved with it. §8.2.2 makes INT1 trap-like and §15.12.2 puts
 *    the saved rIP of a trap-type #DB after the instruction; §15.12.2
 *    writes "whether indicated in EXITCODE or EXITINTINFO" only for the
 *    fault type. Observed on a nested SVM implementation (not an AMD
 *    processor) with the fixture of event_fixture.h, journal/trials/229.md
 *    run 4: the saved RIP was the INT1 itself, and injecting the event
 *    again at that RIP ran the handler twice. stock_event_int1() therefore
 *    decides per exit from the two code bytes around the saved RIP; its
 *    comment has the rule, and the run with the rule is recorded in
 *    journal/trials/230.md. What stays as before, re-injected at the saved
 *    RIP, which is one #DB too many if the instruction had not retired and
 *    loses none when a nested page fault interrupted the delivery:
 *      - F1h both before and at the saved RIP (two INT1 in a row, or an
 *        INT1 after an instruction whose last byte is F1h): the two
 *        readings cannot be told apart;
 *      - an INT1 with prefixes that had not retired (F1h is not the byte
 *        at the saved RIP);
 *      - code bytes that cannot be read (not long mode, not mapped, not
 *        DRAM);
 *  - a guest #PF is not intercepted (stock_exit_policy.h), so one that
 *    occurs inside the delivery of another event never reaches this file:
 *    the processor combines the two itself (§8.2.9 Table 8-3, §15.12). It
 *    delivers the #PF and the first event is gone, as on a processor
 *    without a hypervisor: an external or virtual interrupt stays in
 *    service in the board's xAPIC although its handler never ran (V_IRQ is
 *    cleared before the IDT is accessed, §15.21.4), and an NMI is not
 *    latched again. While #PF was intercepted, stock_event_exception() put
 *    that vector back from ISR to IRR and latched that NMI again, which no
 *    processor does; it still does so for the exceptions that remain
 *    intercepted. A #PF during the delivery of a #PF is a #DF, which is
 *    intercepted (EXITCODE 48h) and injected; a #PF while that #DF is
 *    delivered is a shutdown, which the board stops on as GUEST SHUTDOWN
 *    (EXITCODE 7Fh) and no longer as GUEST TRIPLE FAULT;
 *  - open, not observed: a delivery interrupted by an intercepted exception
 *    (EXITCODE 40h + vector with EXITINTINFO valid) rather than by a nested
 *    page fault. stock_event_exception() delivers the new exception and
 *    drops the queued first event as regenerated by re-execution. That
 *    holds for a fault and for an instruction that has not retired. It
 *    does not hold for a trap saved with the RIP after its instruction: an
 *    INT1 that stock_event_int1() found retired, or left queued without
 *    knowing, and a single-step trap. That #DB is lost. The same loss
 *    happens inside the processor when the second exception is a #PF.
 */
#ifndef HV_STOCK_EVENT_H
#define HV_STOCK_EVENT_H
#include <stdint.h>
#include "hv_config.h"
#include "stock_xapic.h"

/** VMCB byte offsets used here (APM vol. 2 Appendix B). */
enum {
    StockEvtCrIntercepts=0x000, StockEvtExceptions=0x008, StockEvtIntercepts3=0x00c, StockEvtIntCtl=0x060, StockEvtIntVector=0x064,
    StockEvtShadow=0x068, StockEvtExitIntInfo=0x088, StockEvtInject=0x0a8, StockEvtNextRip=0x0c8,
    StockEvtCr0=0x558, StockEvtDr7=0x560, StockEvtDr6=0x568, StockEvtRflags=0x570, StockEvtRip=0x578
};
/** EVENTINJ / EXITINTINFO TYPE values (APM Tables 15-1 and 15-11). 1 and 5..7 are reserved. */
enum { StockEvtIntr=0, StockEvtNmi=2, StockEvtException=3, StockEvtSoft=4 };
/** Bits of VMCB 060h[31:0] and of the intercept vector at VMCB 00Ch. */
enum {
    StockEvtVTpr=0xfu, StockEvtVIrq=1u<<8, StockEvtVNmi=1u<<11, StockEvtVNmiMask=1u<<12,
    StockEvtVPrio=0xfu<<16, StockEvtVIgnTpr=1u<<20, StockEvtVIntrMasking=1u<<24, StockEvtVNmiEnable=1u<<26,
    StockEvtVintrIntercept=1u<<4, StockEvtIretIntercept=1u<<20,
    StockEvtCr8ReadIntercept=1u<<8, StockEvtCr8WriteIntercept=1u<<24
};
/** Intercept bits of VMCB 00Ch that this file sets and clears per entry. */
#define STOCK_EVENT_DYNAMIC_INTERCEPTS ((uint32_t)(StockEvtVintrIntercept|StockEvtIretIntercept))
/** Intercept bit of VMCB 000h that this file sets and clears per entry. */
#define STOCK_EVENT_DYNAMIC_CR_INTERCEPTS ((uint32_t)StockEvtCr8WriteIntercept)
/** CPUID Fn8000_000A_EDX bits read here: NRIPS, AVIC, vNMI, x2AVIC. */
enum { StockEvtCpuNrips=1u<<3, StockEvtCpuAvic=1u<<13, StockEvtCpuX2Avic=1u<<18, StockEvtCpuVNmi=1u<<25 };
#define STOCK_EVENT_VALID (UINT64_C(1)<<31)
#define STOCK_EVT(type,offset) (*(volatile type *)(vmcb+(offset)))

/** One vCPU's event state between two VMRUNs. Zero-initialise, then
 * stock_event_init(). Counters are diagnostics only. */
typedef struct {
    uint32_t features;        /**< CPUID Fn8000_000A_EDX of the CPU that runs this vCPU. */
    uint64_t queued;          /**< EVENTINJ image for the next entry; 0 = none. */
    uint64_t queued_next_rip; /**< nRIP to load with a queued INT3/INTO/INTn event. */
    uint64_t queued_rewind;   /**< Guest-virtual RIP of the instruction that raised it. */
    uint64_t submitted;       /**< Image written for the entry in progress or just exited. */
    uint64_t submitted_next_rip, submitted_rewind;
    uint64_t submitted_rip;   /**< Guest-virtual RIP the image was injected at. */
    uint64_t exit_rip;        /**< Guest-virtual RIP saved by the last #VMEXIT. */
    uint64_t iret_rip;        /**< RIP of the intercepted IRET that ends NMI blocking. */
    uint8_t queued_soft, submitted_soft;
    uint8_t nmi_pending;      /**< NMI requested and not yet injected. */
    uint8_t nmi_blocked;      /**< NMI handler entered; its IRET has not retired. */
    uint8_t iret_wait;        /**< IRET was intercepted; waiting for RIP to move. */
    uint8_t window;           /**< VINTR window (V_IRQ + V_IGN_TPR, no vector) armed. */
    uint8_t armed;            /**< V_IRQ carries an accepted vector the guest has not taken. */
    uint8_t deferred;         /**< V_IRQ offers `offered`: requested, masked by TPR at entry, not accepted. */
    uint8_t offered;          /**< Vector of that offer. */
#if HV_DBG_EVENT
    uint8_t took;             /**< Offered vector the last exit reported taken; 0 = none. Per exit. */
#endif
    uint8_t cr8_trap;         /**< The entry intercepts CR8 writes: TPR[3:0] is nonzero. */
    uint8_t vnmi;             /**< V_NMI_ENABLE in use (CPUID gate passed). */
    uint8_t int1;             /**< The last exit queued an INT1's #DB that stock_event_int1() has to decide. */
#if HV_DBG_EVENT
    uint64_t injected, reinjected, reexecuted, requeued, double_faults, windows, nmis;
    uint64_t offers, taken;   /**< Offers made (one per run of entries) and offers the processor took. */
    uint64_t int1_exits;      /**< Decisions stock_event_int1() has made. */
#endif
} StockEvents;

/** Bind the state to the SVM feature word read with CPUID Fn8000_000A on
 * the running CPU (EDX). vNMI is used only when EDX[25] reports it; AVIC
 * (EDX[13], EDX[18]) is recorded and never enabled. */
static inline void stock_event_init(StockEvents *e, uint32_t svm_edx)
{
    volatile uint8_t *bytes=(volatile uint8_t *)e; /* freestanding image: no memset call */
    for (unsigned i=0;i<sizeof(*e);++i) bytes[i]=0;
    e->features=svm_edx;
    e->vnmi=(svm_edx&StockEvtCpuVNmi)!=0;
}

/** AVIC gate (APM vol. 2 §15.29.7): 0 none, 1 AVIC, 3 AVIC and x2AVIC as
 * reported by CPUID Fn8000_000A_EDX. This board never sets AVIC_ENABLE
 * (VMCB 060h bit 31): the APIC page stays not-present in NPT and every
 * access is emulated by stock_xapic.h. */
static inline unsigned stock_event_avic_reported(const StockEvents *e)
{
    return ((e->features&StockEvtCpuAvic)?1u:0u)|((e->features&StockEvtCpuX2Avic)?2u:0u);
}

/** Protected/long-mode exceptions that push an error code: #DF, #TS, #NP,
 * #SS, #GP, #PF, #AC, #CP, #VC, #SX (APM vol. 2 §8.2). */
static inline int stock_event_has_error(unsigned vector)
{
    return vector<32 && ((UINT32_C(0x60227d00)>>vector)&1);
}

/** Structural legality of an EVENTINJ / EXITINTINFO image (APM §15.20):
 * valid bit set, TYPE one of 0, 2, 3, 4, bits 30:12 zero, TYPE 3 only with
 * an exception vector (0..31, not 2), EV only with TYPE 3. A zero result
 * means VMRUN would exit with VMEXIT_INVALID or the image is not an event. */
static inline int stock_event_image_legal(uint64_t image)
{
    unsigned type=(unsigned)(image>>8)&7u, vector=(unsigned)image&0xffu;
    if (!(image&STOCK_EVENT_VALID) || (image&UINT64_C(0x7ffff000))) return 0;
    if (type==StockEvtException) return vector<32 && vector!=2;
    return (type==StockEvtIntr || type==StockEvtNmi || type==StockEvtSoft) && !(image&0x800u);
}

/** Build an EVENTINJ image. type: StockEvtIntr / Nmi / Exception / Soft.
 * NMI ignores `vector` (stored as 2). An exception must carry an error code
 * exactly when the architecture pushes one; no other type may.
 * @return One and *image on success; zero and *image unchanged when the
 * request is reserved or impossible (never written to a VMCB). */
static inline int stock_event_encode(unsigned type, unsigned vector, int has_error, uint32_t error, uint64_t *image)
{
    if (!image || vector>255) return 0;
    if (type==StockEvtNmi) vector=2;
    if (type==StockEvtException) {
        if (vector>31 || vector==2 || (has_error!=0)!=stock_event_has_error(vector)) return 0;
    } else if ((type!=StockEvtIntr && type!=StockEvtNmi && type!=StockEvtSoft) || has_error) return 0;
    *image=vector|((uint64_t)type<<8)|(has_error?0x800u:0u)|STOCK_EVENT_VALID|(has_error?(uint64_t)error<<32:0);
    return 1;
}

/** Same event: vector, type, EV and V equal; error code compared only when EV. */
static inline int stock_event_same(uint64_t a, uint64_t b)
{
    uint64_t mask=UINT64_C(0x80000fff)|((a&0x800u)?UINT64_C(0xffffffff00000000):0);
    return ((a^b)&mask)==0;
}

/** Legal shapes of VMCB 060h for this board: V_INTR_MASKING set; V_TPR in
 * bits 3:0; no VGIF, AVIC or x2AVIC; V_NMI bits only under V_NMI_ENABLE;
 * V_IRQ clear with no priority/vector, or a fixed vector 16..255 with
 * PRIO = vector>>4 and V_IGN_TPR clear (accepted, or offered under TPR),
 * or the vector-less window request (V_IGN_TPR, PRIO 15). Stateless:
 * usable as the per-entry control gate. */
static inline int stock_event_int_ctl_legal(uint64_t int_ctl)
{
    uint32_t low=(uint32_t)int_ctl, vector=(uint32_t)(int_ctl>>32), prio=(low>>16)&0xfu;
    const uint32_t known=StockEvtVTpr|StockEvtVIrq|StockEvtVNmi|StockEvtVNmiMask|StockEvtVPrio|
                         StockEvtVIgnTpr|StockEvtVIntrMasking|StockEvtVNmiEnable;
    if ((low&~known) || !(low&StockEvtVIntrMasking) || vector>255) return 0;
    if (!(low&StockEvtVNmiEnable) && (low&(StockEvtVNmi|StockEvtVNmiMask))) return 0;
    if (!(low&StockEvtVIrq)) return !prio && !vector && !(low&StockEvtVIgnTpr);
    if (low&StockEvtVIgnTpr) return prio==0xf && !vector;
    return vector>=16 && prio==(vector>>4);
}

/** Per-entry gate for the two control fields this file owns. `fixed3` is
 * the board's static intercept vector 3 (bits 4 and 20 clear). The VINTR
 * intercept is legal only together with the window request, and the window
 * request only together with the intercept. */
static inline int stock_event_controls_legal(uint64_t int_ctl, uint32_t intercepts3, uint32_t fixed3)
{
    int window=((uint32_t)int_ctl&(StockEvtVIrq|StockEvtVIgnTpr))==(StockEvtVIrq|StockEvtVIgnTpr);
    return !(fixed3&STOCK_EVENT_DYNAMIC_INTERCEPTS) && (intercepts3&~STOCK_EVENT_DYNAMIC_INTERCEPTS)==fixed3 &&
           stock_event_int_ctl_legal(int_ctl) && window==((intercepts3&StockEvtVintrIntercept)!=0);
}

/** IRET intercept request of the state `e` under VMCB 060h[31:0] `ctl`:
 * an EVENTINJ NMI is being handled (NMI-blocked), its IRET has not been
 * intercepted yet, and vNMI (which tracks the blocking in hardware) is off. */
static inline int stock_event_iret_wanted(const StockEvents *e, uint32_t ctl)
{
    return e->nmi_blocked && !e->iret_wait && !(ctl&StockEvtVNmiEnable);
}

/** Per-entry gate with the state: stock_event_controls_legal(), and the two
 * dynamic intercept bits are exactly the ones stock_event_enter() requests
 * for `e` (VINTR with the window, IRET per stock_event_iret_wanted), so a
 * VINTR or IRET intercept nobody requested refuses the entry like any other
 * changed intercept bit. V_IRQ carries a vector exactly when the state
 * says so: `armed` (accepted; which vector is not recorded outside the
 * VMCB, so any vector of a legal shape passes) or `deferred` (the offer),
 * and the offer must be the recorded vector with a priority that V_TPR
 * masks at this entry, so that it cannot be taken before the guest lowers
 * CR8. Call between stock_event_enter() and VMRUN. Pure query. */
static inline int stock_event_entry_legal(const StockEvents *e, uint64_t int_ctl, uint32_t intercepts3, uint32_t fixed3)
{
    uint32_t low=(uint32_t)int_ctl, vector=(uint32_t)(int_ctl>>32);
    uint32_t wanted=(e->window?(uint32_t)StockEvtVintrIntercept:0u)|
                    (stock_event_iret_wanted(e,low)?(uint32_t)StockEvtIretIntercept:0u);
    int carried=(low&StockEvtVIrq) && !(low&StockEvtVIgnTpr); /* V_IRQ with a vector */
    if (!stock_event_controls_legal(int_ctl,intercepts3,fixed3) ||
        (intercepts3&STOCK_EVENT_DYNAMIC_INTERCEPTS)!=wanted) return 0;
    if (e->deferred) return carried && !e->armed && vector==e->offered && ((low>>16)&0xfu)<=(low&StockEvtVTpr);
    return carried==(e->armed!=0);
}

/** Per-entry gate for VMCB 000h. `fixed0` is the board's static CR
 * intercept vector, which requests neither CR8 intercept: reads are never
 * intercepted, and writes exactly while `e` recorded a nonzero TPR
 * sub-class at stock_event_enter() (the file comment has the rule). Pure
 * query. */
static inline int stock_event_cr_legal(const StockEvents *e, uint32_t cr_intercepts, uint32_t fixed0)
{
    return !(fixed0&(StockEvtCr8ReadIntercept|StockEvtCr8WriteIntercept)) &&
           cr_intercepts==(fixed0|(e->cr8_trap?(uint32_t)StockEvtCr8WriteIntercept:0u));
}

/** Exception classes of the double-fault rule (APM vol. 2 §8.2.9). */
enum { StockEvtBenign, StockEvtContributory, StockEvtPageFault };
static inline int stock_event_class(unsigned vector)
{
    if (vector==14) return StockEvtPageFault;
    return (vector==0 || vector==10 || vector==11 || vector==12 || vector==13) ? StockEvtContributory : StockEvtBenign;
}

/** Latch one NMI for the guest (for callers without an APIC message). */
static inline void stock_event_raise_nmi(StockEvents *e) { e->nmi_pending=1; }

/** Call once after every #VMEXIT, before any device or APIC state changes
 * and before anything reads the xAPIC model. Consumes the submitted
 * EVENTINJ; makes the model's TPR the owner again (V_TPR << 4 when the
 * guest changed it through CR8, which it can only where CR8 writes were
 * not intercepted); accepts an offered vector the processor reports taken
 * (V_IRQ clear, §15.21.4: IRR to ISR, `took`); ends NMI blocking once the
 * intercepted IRET has retired (RIP moved) and records an interrupted
 * delivery (EXITINTINFO.V = 1):
 *  - an event this file injected (same image, RIP unchanged since that
 *    entry): the identical image is queued again with its nRIP; guest state
 *    is still the state it was injected into;
 *  - a native INTn, INT3 or INTO (type 4, or type 3 vector 3/4): nothing is
 *    queued, RIP still addresses the instruction and it re-executes
 *    (nRIP is zero on such exits, so the event cannot be rebuilt). The
 *    stock policy intercepts neither #BP nor #OF, so every interrupted
 *    INT3 delivery takes this branch. The manual has no sentence for the
 *    RIP saved with it: §15.12 stores the rIP of the instruction when an
 *    interrupt-based instruction causes an intercept, which is not a
 *    delivery cut short by a nested page fault. Observed on a nested SVM
 *    implementation (not an AMD processor) with the fixture of
 *    event_fixture.h, journal/trials/233.md: the saved RIP was the INT3,
 *    nothing was queued and the handler ran once. INTO was not observed;
 *  - any other event (external or virtual interrupt, NMI, fault, trap): the
 *    recorded type, vector and error code are queued for the next entry.
 *    If it is an exception with vector 1 it is the #DB of an INT1. The
 *    caller intercepts #DB in every entry, so every other vector 1
 *    exception would have caused that intercept instead of being
 *    delivered (§15.12.2, §15.9 Table 15-7), and INT n is type 4
 *    (§15.12). stock_event_int1_due() then reports it and
 *    stock_event_int1() may still cancel the queued event.
 * @return Null, or a terminal stop name when EXITINTINFO is not a legal
 * event (nothing queued, state otherwise updated), or when the processor
 * and the model disagree about an offer and nothing can be accepted or
 * queued safely: it took an offered vector that this xAPIC no longer
 * requests above its in-service class ("VIRTUAL INTERRUPT NOT REQUESTED"),
 * or EXITINTINFO reports the delivery of the offered vector while V_IRQ is
 * still set ("VIRTUAL INTERRUPT DELIVERED WITH V_IRQ SET"; §15.21.4 clears
 * V_IRQ before the IDT is accessed, and no other source delivers that
 * vector as an external interrupt: an EVENTINJ of type 0 re-injects a
 * vector that is in service, which the offered one is not). */
static inline const char *stock_event_exited(StockEvents *e, uint8_t *vmcb, StockXapic *apic)
{
    uint64_t submitted=e->submitted, info=STOCK_EVT(uint64_t,StockEvtExitIntInfo);
    uint64_t rip=STOCK_EVT(uint64_t,StockEvtRip);
    uint32_t ctl=STOCK_EVT(uint32_t,StockEvtIntCtl);
    e->submitted=0; e->exit_rip=rip; e->int1=0; HV_LOG_EVENT( e->took=0; );
    STOCK_EVT(uint64_t,StockEvtInject)=0; /* taken by VMRUN: delivered, or reported below */
    if (!(STOCK_EVT(uint32_t,StockEvtCrIntercepts)&StockEvtCr8WriteIntercept) && (ctl&StockEvtVTpr)!=((apic->tpr>>4)&0xfu))
        apic->tpr=(ctl&StockEvtVTpr)<<4; /* a CR8 write clears the sub-class (APM §16.6.4) */
    if (e->deferred && !(ctl&StockEvtVIrq)) {
        /* The offer was taken while the guest ran: the acknowledge the
         * model owes. An offer still in V_IRQ stays recorded and
         * stock_event_enter() decides it again. */
        e->deferred=0;
        if (!stock_apic_take(apic,e->offered)) return "VIRTUAL INTERRUPT NOT REQUESTED";
        HV_LOG_EVENT( e->took=e->offered; ++e->taken; );
    }
    if (e->vnmi && (ctl&StockEvtVNmiEnable)) e->nmi_blocked=(ctl&StockEvtVNmiMask)!=0;
    else if (e->iret_wait && rip!=e->iret_rip) e->iret_wait=e->nmi_blocked=0;
    if (!(info&STOCK_EVENT_VALID)) return 0;
    if (!stock_event_image_legal(info)) return "EXITINTINFO RESERVED";
    unsigned type=(unsigned)(info>>8)&7u, vector=(unsigned)info&0xffu;
    if (e->deferred && type==StockEvtIntr && vector==e->offered) return "VIRTUAL INTERRUPT DELIVERED WITH V_IRQ SET";
    if (submitted && rip==e->submitted_rip && stock_event_same(submitted,info)) {
        e->queued=submitted; e->queued_soft=e->submitted_soft;
        e->queued_next_rip=e->submitted_next_rip; e->queued_rewind=e->submitted_rewind;
        HV_LOG_EVENT( ++e->reinjected; );
    } else if (type==StockEvtSoft || (type==StockEvtException && (vector==3 || vector==4))) {
        HV_LOG_EVENT( ++e->reexecuted; );
    } else {
        e->queued=(info&0x800u)?info:(info&UINT64_C(0xffffffff));
        e->queued_soft=0; e->queued_next_rip=e->queued_rewind=0;
        HV_LOG_EVENT( ++e->reinjected; );
        e->int1=(uint8_t)(type==StockEvtException && vector==1);
    }
    return 0;
}

/** Whether the last stock_event_exited() queued the #DB of an INT1 that
 * stock_event_int1() has to decide. Pure query. */
static inline int stock_event_int1_due(const StockEvents *e) { return e->int1; }

/** What stock_event_int1() decided. Only Reexecute cancels the queued #DB. */
enum { StockInt1None, StockInt1Reexecute, StockInt1Retired, StockInt1Ambiguous, StockInt1Neither, StockInt1Unread };

/** Decide whether the INT1 whose delivery was interrupted had retired.
 * Call right after stock_event_exited(), before the exit dispatch, when
 * stock_event_int1_due(). Not calling it leaves the #DB queued for
 * re-injection at the saved RIP.
 *
 * The manual does not say which RIP is saved (see the file comment), so
 * the two code bytes decide, and only an unambiguous pair changes anything:
 *  - saved RIP after the INT1 (it retired): the byte before RIP is the
 *    opcode F1h, also with prefixes, which precede it. The #DB is injected
 *    again at RIP, as for any trap.
 *  - saved RIP at the INT1 (it did not retire): the byte at RIP is F1h.
 *    Nothing is injected and the instruction executes again, as for INTn.
 * @param readable zero when either byte could not be read.
 * @param before   the code byte at saved RIP - 1.
 * @param at       the code byte at the saved RIP.
 * @return StockInt1None when nothing was due (no change);
 *   Reexecute  `at` is F1h and `before` is not: the queued #DB is dropped;
 *   Retired    `before` is F1h and `at` is not: the #DB stays queued;
 *   Ambiguous  both are F1h: stays queued (one #DB too many if the INT1
 *              had not retired; dropping it would lose one if it had);
 *   Neither    neither is F1h: stays queued;
 *   Unread     `readable` is zero: stays queued. */
static inline int stock_event_int1(StockEvents *e, int readable, unsigned before, unsigned at)
{
    if (!e->int1) return StockInt1None;
    e->int1=0; HV_LOG_EVENT( ++e->int1_exits; );
    if (!readable) return StockInt1Unread;
    if (at==0xf1u && before!=0xf1u) {
        e->queued=0; HV_LOG_EVENT( --e->reinjected; ++e->reexecuted; );
        return StockInt1Reexecute;
    }
    if (at==0xf1u) return StockInt1Ambiguous;
    return before==0xf1u ? StockInt1Retired : StockInt1Neither;
}

/** Reflect one intercepted exception (EXITCODE 40h + vector, error code
 * from EXITINFO1) to the guest. If a delivery was interrupted (queued by
 * stock_event_exited) the two are combined by the x86 rule, APM §15.7.2:
 *  - first #DF: shutdown, returned as the stop "GUEST TRIPLE FAULT";
 *  - contributory + contributory, or #PF + (#PF or contributory): #DF(0);
 *  - otherwise the new exception is delivered and the first is dropped: an
 *    external interrupt returns from ISR to IRR, an NMI is latched again,
 *    and a fault, or a trap whose instruction has not retired, is
 *    regenerated by re-execution (RIP of an INT3/INTO this file had
 *    advanced is rewound first). A trap saved with the RIP after its
 *    instruction is not regenerated and is lost: the open limit in the
 *    file comment.
 * For #BP/#OF the return RIP comes from the exit's nRIP (VMCB 0C8h); the
 * caller may already have advanced RIP by the same amount. The stock policy
 * intercepts neither of them nor #PF, so on that board `vector` is never 3,
 * 4 or 14; a #PF can still be the interrupted first event (EXITINTINFO).
 * In real mode (CR0.PE = 0) no vector pushes an error code: the processor
 * pushes FLAGS, CS and IP (§8.6, pp. 733-734), and EV is set only for an
 * exception that pushes one (§15.20, p. 1017). An event impossible for the
 * guest's mode ends VMRUN with VMEXIT_INVALID (p. 1016); the manual does not
 * say whether EV in real mode is one.
 * The interrupt shadow (VMCB 068h bit 0) ends with the queued exception: it is
 * "a single-instruction window" (§15.21.5, p. 1019), and what runs next is the
 * handler. The manual does not name this case; that it ends here is inferred,
 * and not tried on a processor. Two sentences can be read against it: after
 * MOV SS or POP SS nothing is taken until the next instruction "completes
 * execution" (§8.1.4, p. 708), after STI not until "after the instruction
 * following STI" (Vol. 3, p. 1807), and an instruction that faults does not
 * complete.
 * A shadow kept would cover the handler's first instruction, and a page fault
 * of the injected delivery would be refused (stock_lazy_long_profile).
 * @param error Used only when the exception pushes an error code; #DF always pushes zero.
 * @return Null with the event queued for stock_event_enter(), or a terminal
 * stop name (vector 2 or above 31, triple fault, an interrupted external
 * interrupt that is not in service in this APIC, #BP/#OF without a usable
 * return RIP); the run must not be resumed after a stop. */
static inline const char *stock_event_exception(StockEvents *e, uint8_t *vmcb, StockXapic *apic,
                                                unsigned vector, uint32_t error)
{
    uint64_t image, first=e->queued;
    if (vector>31 || vector==2) return "EXCEPTION VECTOR";
    if (first) {
        unsigned ftype=(unsigned)(first>>8)&7u, fvec=(unsigned)first&0xffu;
        if (ftype==StockEvtException) {
            if (fvec==8) return "GUEST TRIPLE FAULT";
            int c1=stock_event_class(fvec), c2=stock_event_class(vector);
            if (vector!=8 && ((c1==StockEvtContributory && c2==StockEvtContributory) ||
                              (c1==StockEvtPageFault && c2!=StockEvtBenign))) {
                vector=8; error=0; HV_LOG_EVENT( ++e->double_faults; );
            }
        } else if (ftype==StockEvtIntr) {
            /* Not in service means the vector did not come from this APIC:
             * stop rather than drop it silently. */
            if (!stock_apic_requeue(apic,fvec)) return "INTERRUPT REQUEUE";
            HV_LOG_EVENT( ++e->requeued; );
        } else if (ftype==StockEvtNmi) {
            e->nmi_pending=1; e->nmi_blocked=e->iret_wait=0;
        }
        if (e->queued_soft) STOCK_EVT(uint64_t,StockEvtRip)=e->queued_rewind;
        e->queued=0; e->queued_soft=0;
    }
    if (vector==8) error=0; /* the #DF error code is always zero (APM vol. 2 §8.2.9) */
    int soft=(vector==3 || vector==4);
    uint64_t next=0, rewind=0;
    if (soft) {
        uint64_t nrip=STOCK_EVT(uint64_t,StockEvtNextRip), rip=STOCK_EVT(uint64_t,StockEvtRip);
        rewind=e->exit_rip;
        if (nrip>rewind && nrip-rewind<=15) next=nrip;
        else if (rip>rewind && rip-rewind<=15) next=rip;
        else return "SOFT EXCEPTION WITHOUT NRIP";
        STOCK_EVT(uint64_t,StockEvtRip)=next;
    }
    if (!stock_event_encode(StockEvtException,vector,stock_event_has_error(vector),error,&image)) return "EVENT ENCODE";
    if (!(STOCK_EVT(uint64_t,StockEvtCr0)&1)) image&=UINT64_C(0xfffff7ff); /* real mode: no EV, no error code */
    e->queued=image; e->queued_soft=(uint8_t)soft; e->queued_next_rip=next; e->queued_rewind=rewind;
    STOCK_EVT(uint32_t,StockEvtShadow)&=~1u;
    return 0;
}

/** Why the instruction at guest RIP cannot be completed like a processor
 * would: a debug trap is due (RFLAGS.TF, or the breakpoints `hits` of its
 * access, stock_breakpoint.h) and another event already waits for the next
 * entry. One EVENTINJ cannot carry both and neither may be overwritten. NULL
 * otherwise. Reads only. An owner with effects of its own asks before the
 * first of them. */
static inline const char *stock_event_step_refused(const StockEvents *e, uint8_t *vmcb, unsigned hits)
{
    return (hits || (STOCK_EVT(uint64_t,StockEvtRflags)&0x100u)) && e->queued ? "SINGLE STEP WITH EVENT QUEUED" : 0;
}

/** Queue the debug trap that is due behind an instruction, or behind one
 * element of a REP string instruction, at guest RIP as it stands: one #DB
 * (exception, vector 1, no error code) for the single step and the
 * breakpoints `hits` (DR6.B3-B0) together. Nothing when neither is due. The
 * caller has asked stock_event_step_refused().
 *  - DR6.BS is set for RFLAGS.TF, and B3-B0 become `hits`; no other DR6 bit
 *    changes. BD, BS and BT are never cleared by the processor, BLD changes
 *    only for a bus lock, and B3-B0 are updated on every debug breakpoint
 *    or general-detect condition (§13.1.1.3, pp. 857-858);
 *  - DR7.GD is cleared, as the processor does when it enters the #DB handler
 *    (p. 860); otherwise the handler's first MOV DR would raise a second #DB;
 *  - the interrupt shadow ends. Behind an element of a REP this is a limit:
 *    after MOV SS a processor holds the trap until the instruction is
 *    complete (§8.1.4, p. 708). */
static inline void stock_event_debug_trap(StockEvents *e, uint8_t *vmcb, unsigned hits)
{
    const uint64_t step=(STOCK_EVT(uint64_t,StockEvtRflags)&0x100u) ? 0x4000u : 0;
    if (!step && !hits) return;
    STOCK_EVT(uint64_t,StockEvtDr6)=(STOCK_EVT(uint64_t,StockEvtDr6)&~UINT64_C(0xf))|step|hits;
    STOCK_EVT(uint64_t,StockEvtDr7)&=~UINT64_C(0x2000);
    STOCK_EVT(uint32_t,StockEvtShadow)&=~1u;
    (void)stock_event_encode(StockEvtException,1,0,0,&e->queued); /* a legal image by construction */
    e->queued_soft=0;
}

/** Complete an instruction the board performed for the guest, so that it
 * ends like one the processor completed. The only place that moves guest RIP
 * past such an instruction. Call once, after every effect of the
 * instruction and every check that can refuse it; never for an exit that
 * completes nothing (an injected fault, a refusal, a restart of the
 * faulting instruction, a REP element with more to go).
 *
 * @param next RIP of the following instruction.
 * @param hits breakpoints its access hit (stock_breakpoint_hits()); 0 for an
 *             instruction without a memory or port operand.
 * @return NULL, or the reason of stock_event_step_refused() with nothing
 *         changed.
 *
 * Effects (AMD64 APM physical pages of the combined PDF):
 *  - RIP = `next`;
 *  - the interrupt shadow (VMCB 068h bit 0) is cleared: it covers one
 *    instruction, and that was this one (Vol. 2 §15.21.5, p. 1019);
 *  - RFLAGS.RF is cleared, as after every instruction that executes
 *    successfully (p. 517);
 *  - with RFLAGS.TF set or a breakpoint hit, one #DB is queued
 *    (stock_event_debug_trap); both come after the instruction (Table 13-2,
 *    p. 869).
 * TF is the value at the start of the instruction (p. 516): no instruction
 * the board completes writes RFLAGS.
 *
 * The queued #DB is injected, and an injected event is not checked against
 * the #DB intercept (§15.20, p. 1016). It goes before a waiting NMI or
 * maskable interrupt, which is the processor's order (§8.5 Table 8-9,
 * pp. 728-729; §13.1.4, p. 872); stock_event_enter() asks for a window for
 * the interrupt, which is taken at the first boundary of the handler that
 * has RFLAGS.IF set.
 *
 * Not modelled here: DebugCtl.BTF. The guest can set it, but it is storage
 * only (stock_exit_msr.h): the trap is queued after every completed
 * instruction, not after control transfers alone, as the processor does for
 * the instructions it runs itself with the host's DebugCtl of 0, which
 * admission requires. HLT with TF stays a stop in its owner: the manual does
 * not say when its trap is taken. */
static inline const char *stock_event_insn_done(StockEvents *e, uint8_t *vmcb, uint64_t next, unsigned hits)
{
    const char *stop=stock_event_step_refused(e,vmcb,hits);
    if (stop) return stop;
    const uint64_t flags=STOCK_EVT(uint64_t,StockEvtRflags);
    STOCK_EVT(uint64_t,StockEvtRip)=next;
    STOCK_EVT(uint32_t,StockEvtShadow)&=~1u;
    STOCK_EVT(uint64_t,StockEvtRflags)=flags&~UINT64_C(0x10000);
    stock_event_debug_trap(e,vmcb,hits);
    return 0;
}

/** Queue a software interrupt (INTn emulation, EVENTINJ type 4). Needs
 * NRIPS (APM §15.20): `next_rip` is the guest-virtual return address the
 * CPU pushes; RIP must still address the INTn instruction so that a
 * cancelled delivery re-executes it.
 * @return One when queued; zero (no change) without NRIPS, with another
 * event already queued, or with next_rip not within 15 bytes after RIP. */
static inline int stock_event_soft_interrupt(StockEvents *e, uint8_t *vmcb, unsigned vector, uint64_t next_rip)
{
    uint64_t image, rip=STOCK_EVT(uint64_t,StockEvtRip);
    if (!(e->features&StockEvtCpuNrips) || e->queued || next_rip<=rip || next_rip-rip>15 ||
        !stock_event_encode(StockEvtSoft,vector,0,0,&image)) return 0;
    e->queued=image; e->queued_soft=1; e->queued_next_rip=next_rip; e->queued_rewind=rip;
    return 1;
}

/** Call immediately before VMRUN: once per entry, and again if the caller
 * gave that entry up without VMRUN. Writes EVENTINJ, VMCB 060h, the
 * VINTR/IRET intercept bits and the CR8-write intercept from the state, in
 * priority order:
 *  1. a queued event (re-injection or reflected exception): unconditional;
 *  2. a latched NMI when not NMI-blocked and not in an interrupt shadow:
 *     V_NMI with vNMI, else EVENTINJ type 2 plus the IRET intercept;
 *  3. the APIC vector above PPR (stock_apic_pending): with IF = 1, no
 *     shadow, nothing injected in this entry and no unmasked V_NMI pending
 *     it is accepted (IRR->ISR) and armed as V_IRQ with its vector and
 *     V_INTR_PRIO, so acceptance and delivery coincide; otherwise only a
 *     window is requested (V_IRQ + V_IGN_TPR, VINTR intercept) so the guest
 *     exits with 64h at its first interruptible boundary. The same window
 *     is requested for a latched NMI that an injected event or a shadow
 *     holds back. The window may accompany EVENTINJ (APM §15.20: the
 *     injected event is taken first, unconditionally);
 *  4. with none of the above, the APIC vector that only TPR masks
 *     (stock_apic_candidate): offered as V_IRQ with its vector and
 *     V_INTR_PRIO and not accepted. The processor takes it when the guest's
 *     CR8 drops below its class (§15.21.4) and stock_event_exited() accepts
 *     it afterwards. It may accompany EVENTINJ and a pending V_NMI: nothing
 *     is accepted here, so nothing depends on what is taken first. Every
 *     entry that leaves a candidate undelivered therefore carries a window
 *     or the offer, and a window exits no later than the offer could be
 *     taken (it needs IF and no shadow, and ignores TPR).
 * V_TPR always mirrors the APIC TPR class; V_INTR_MASKING stays set. CR8
 * writes are intercepted exactly while TPR[3:0] is nonzero. An armed
 * vector that the last entry did not take stays armed unchanged; an offer
 * it did not take is made again from the current state.
 * An entry given up: stock_event_exited() clears `submitted` at every
 * #VMEXIT, so a nonzero `submitted` here says that no VMRUN has run since
 * the last call. An event that no VMRUN has taken stays submitted
 * unchanged: EVENTINJ, its nRIP and the `submitted` members are left as they
 * are, neither rule 1 nor rule 2 is applied, and the entry counts as one
 * that injects. An event or an NMI that waits now waits behind it as behind
 * any injected event; windows, the offer and V_TPR are decided again from
 * the current state. Without anything new in between, the call changes
 * nothing. Not every new arrival is signalled. With vNMI an NMI behind the
 * kept event reaches V_NMI at the earliest at the entry after the next exit:
 * if that exit cuts the event's delivery, the event is queued again and the
 * NMI waits behind it once more. A vector requested while another is armed in
 * V_IRQ gets no window of its own and waits for an exit after the armed one
 * has been taken, not just for the next exit. Without vNMI, an NMI that a kept
 * or injected event or a shadow holds back gets no window of rule 3 while a
 * vector is armed in V_IRQ; rule 2 injects it at the first later entry at
 * which nothing holds it back, at the earliest the one after the next exit.
 * All three are delays, not losses, and one forced exit need not end any of
 * them: a sender that needs a bound cannot get it from one kick. With
 * HV_FORCED_EXIT the run loop bounds them: stock_event_hand_back() leaves no
 * vector armed that another one could wait for, and stock_event_nmi_waits()
 * says when the board has to look again for an NMI.
 * @return Null, or a terminal stop name when the queued image is not a
 * legal event (EVENTINJ is then left clear). */
static inline const char *stock_event_enter(StockEvents *e, uint8_t *vmcb, StockXapic *apic)
{
    uint32_t ctl=STOCK_EVT(uint32_t,StockEvtIntCtl), vector=STOCK_EVT(uint8_t,StockEvtIntVector);
    uint32_t intercepts=STOCK_EVT(uint32_t,StockEvtIntercepts3)&~STOCK_EVENT_DYNAMIC_INTERCEPTS;
    uint32_t cr=STOCK_EVT(uint32_t,StockEvtCrIntercepts)&~STOCK_EVENT_DYNAMIC_CR_INTERCEPTS;
    int shadow=STOCK_EVT(uint32_t,StockEvtShadow)&1, iflag=(STOCK_EVT(uint64_t,StockEvtRflags)>>9)&1;
    int armed=!e->window && !e->deferred && (ctl&StockEvtVIrq), injecting=0;
    uint64_t image;
    if (apic->nmi) { apic->nmi=0; e->nmi_pending=1; }
    if (e->submitted) injecting=1; /* no VMRUN has taken it: EVENTINJ stays */
    else if (e->queued) {
        if (!stock_event_image_legal(e->queued)) { e->queued=0; return "EVENTINJ RESERVED"; }
        if (e->queued_soft) STOCK_EVT(uint64_t,StockEvtNextRip)=e->queued_next_rip;
        STOCK_EVT(uint64_t,StockEvtInject)=e->queued;
        e->submitted=e->queued; e->submitted_soft=e->queued_soft; e->submitted_rip=STOCK_EVT(uint64_t,StockEvtRip);
        e->submitted_next_rip=e->queued_next_rip; e->submitted_rewind=e->queued_rewind;
        if (((e->queued>>8)&7u)==StockEvtNmi) { e->nmi_blocked=1; e->iret_wait=0; }
        e->queued=0; e->queued_soft=0; injecting=1; HV_LOG_EVENT( ++e->injected; );
    } else if (e->nmi_pending && e->vnmi) {
        ctl|=StockEvtVNmiEnable|StockEvtVNmi; /* hardware applies shadow and V_NMI_MASK */
        e->nmi_pending=0; HV_LOG_EVENT( ++e->nmis; );
    } else if (e->nmi_pending && !e->nmi_blocked && !shadow &&
               stock_event_encode(StockEvtNmi,2,0,0,&image)) {
        STOCK_EVT(uint64_t,StockEvtInject)=image;
        e->submitted=image; e->submitted_soft=0; e->submitted_next_rip=e->submitted_rewind=0;
        e->submitted_rip=STOCK_EVT(uint64_t,StockEvtRip);
        e->nmi_pending=0; e->nmi_blocked=1; e->iret_wait=0; injecting=1;
        HV_LOG_EVENT( ++e->nmis; ++e->injected; );
    }
    unsigned pending=stock_apic_pending(apic), offer=0;
    int vnmi_due=(ctl&StockEvtVNmi) && !(ctl&StockEvtVNmiMask); /* hardware takes it before any INTR */
    int want_window=0;
    if (!armed) {
        if (pending && !injecting && !vnmi_due && iflag && !shadow && stock_apic_accept(apic,pending)) {
            armed=1; vector=pending;
        } else if (pending || (e->nmi_pending && !e->vnmi && !e->nmi_blocked)) want_window=1;
        else offer=stock_apic_candidate(apic); /* pending is zero: only TPR holds it back */
    }
    HV_LOG_EVENT(
        if (want_window && !e->window) ++e->windows;
        if (offer && !(e->deferred && e->offered==offer)) ++e->offers;
    );
    e->window=(uint8_t)want_window; e->armed=(uint8_t)armed;
    e->deferred=(uint8_t)(offer!=0); e->offered=(uint8_t)offer;
    e->cr8_trap=(uint8_t)((apic->tpr&0xfu)!=0);
    ctl=(ctl&(StockEvtVNmiEnable|StockEvtVNmi|StockEvtVNmiMask))|StockEvtVIntrMasking|((apic->tpr>>4)&0xfu);
    if (want_window) { ctl|=StockEvtVIrq|StockEvtVIgnTpr|StockEvtVPrio; vector=0; intercepts|=StockEvtVintrIntercept; }
    else if (armed) ctl|=StockEvtVIrq|((vector>>4)<<16);
    else if (offer) { vector=offer; ctl|=StockEvtVIrq|((offer>>4)<<16); }
    else vector=0;
    if (stock_event_iret_wanted(e,ctl)) intercepts|=StockEvtIretIntercept;
    if (e->cr8_trap) cr|=StockEvtCr8WriteIntercept;
    STOCK_EVT(uint64_t,StockEvtIntCtl)=ctl|((uint64_t)vector<<32);
    STOCK_EVT(uint32_t,StockEvtIntercepts3)=intercepts;
    STOCK_EVT(uint32_t,StockEvtCrIntercepts)=cr;
    return 0;
}

#if HV_FORCED_EXIT
/** After stock_event_enter(): whether an NMI still waits and this entry may
 * bring no exit for it. An entry that intercepts IRET does: the NMI waits for
 * that IRET. The window of rule 3 is no answer for an NMI. It opens only with
 * RFLAGS.IF set (APM vol. 2 §15.21.4, physical p. 1019), which an NMI does not
 * ask for (§8.1.4, p. 708), and the handler of an event injected at this entry
 * may run with IF clear. So this holds
 *  - behind an intercepted IRET that has not retired yet (no vNMI);
 *  - behind an injected event, with vNMI as well;
 *  - in an interrupt shadow (no vNMI).
 * The next exit of any kind ends each of these waits, unless it cut the
 * event's delivery or the IRET has still not retired: then this holds again.
 * Only a caller that can make an exit has a use for it (HV_FORCED_EXIT).
 * Pure query. */
static inline int stock_event_nmi_waits(const StockEvents *e, uint8_t *vmcb)
{
    return e->nmi_pending && !(STOCK_EVT(uint32_t,StockEvtIntercepts3)&StockEvtIretIntercept);
}

/** Between #VMEXIT and the next entry: whether an NMI waits that the guest may
 * take. It ends a HLT, whatever RFLAGS.IF says (APM vol. 3, 24594 Rev. 3.39,
 * HLT, physical p. 1714), but not while the handler of an earlier NMI runs
 * (vol. 2 §8.1.4, p. 708). V_NMI can still be set at a HLT that executed in an
 * interrupt shadow, which holds a virtual NMI back (§15.21.10, p. 1022). Pure
 * query. */
static inline int stock_event_nmi_due(const StockEvents *e, uint8_t *vmcb, const StockXapic *apic)
{
    return (apic->nmi || e->nmi_pending || (STOCK_EVT(uint32_t,StockEvtIntCtl)&StockEvtVNmi)) && !e->nmi_blocked;
}

/** After stock_event_exited(), before anything reads or changes the xAPIC: a
 * vector armed in V_IRQ that the guest has not taken goes back from ISR to
 * IRR, where a request belongs until the processor takes it (APM vol. 2
 * §16.6.3, physical p. 1141). V_IRQ still set in the VMCB says that it was not
 * taken (§15.21.4, p. 1019). The next stock_event_enter() then chooses among
 * all requests, so that one of a higher class does not wait behind it, and the
 * guest does not read it as in service. A second request of the same vector
 * that comes now is one with it, as for any request not yet taken. Its IRR bit
 * is clear here: the acceptance cleared it, and only the board sets it.
 * @return Null, or a terminal stop name when the vector is not in service. */
static inline const char *stock_event_hand_back(StockEvents *e, uint8_t *vmcb, StockXapic *apic)
{
    const uint32_t ctl=STOCK_EVT(uint32_t,StockEvtIntCtl);
    if (!e->armed || !(ctl&StockEvtVIrq)) return 0;
    if (!stock_apic_requeue(apic,STOCK_EVT(uint8_t,StockEvtIntVector))) return "INTERRUPT REQUEUE";
    STOCK_EVT(uint32_t,StockEvtIntCtl)=ctl&~(uint32_t)(StockEvtVIrq|StockEvtVPrio);
    e->armed=0;
    return 0;
}
#endif

/** Dispatch the two exits this file requests. 64h (VINTR, APM §15.13.5):
 * the guest reached an interruptible boundary; the vector-less request is
 * dropped and the next stock_event_enter() delivers the real vector. 74h
 * (IRET, intercepted before it executes): NMI blocking ends once RIP has
 * moved past this IRET. Neither retires an instruction.
 * @return Zero when `exitcode` is not one of the two (nothing changed).
 * One when consumed; *stop is then null, or a terminal stop name when the
 * exit was not requested by this state. */
static inline int stock_event_exit(StockEvents *e, uint8_t *vmcb, uint64_t exitcode, const char **stop)
{
    *stop=0;
    if (exitcode==0x64) {
        if (!e->window) *stop="UNREQUESTED VINTR";
        e->window=0;
        STOCK_EVT(uint32_t,StockEvtIntCtl)&=~(uint32_t)(StockEvtVIrq|StockEvtVIgnTpr|StockEvtVPrio);
        return 1;
    }
    if (exitcode==0x74) {
        if (!e->nmi_blocked || e->iret_wait) *stop="UNREQUESTED IRET";
        e->iret_wait=1; e->iret_rip=STOCK_EVT(uint64_t,StockEvtRip);
        return 1;
    }
    return 0;
}

#if defined(HV_STOCK_UEFI) && HV_DBG_EVENT
static void stock_uart(const char *s);
static void stock_uart_hex(UINT64 v);
/** COM1 record of the run-time feature gates, once per run: SVM feature
 * word, AVIC gate (never enabled) and whether vNMI replaces the IRET
 * intercept. Host serial output only; no guest-visible effect. */
static inline void stock_event_trace_gates(const StockEvents *e)
{
    stock_uart("HV:EVT:GATE:F="); stock_uart_hex(e->features);
    stock_uart(":AVIC="); stock_uart_hex(stock_event_avic_reported(e));
    stock_uart(":VNMI="); stock_uart_hex(e->vnmi); stock_uart("\r\n");
}
/** COM1 record of the first eight interrupted deliveries: exit code,
 * EXITINTINFO, the image queued for re-injection (zero when the instruction
 * re-executes) and guest RIP. Before that, for the first eight offered
 * vectors the processor took without an exit (`took`), one line with the
 * vector, the exit that reported it, V_TPR at that exit and guest RIP:
 *   HV:EVT:TPR:TAKEN:V=<vector>:EX=<EXITCODE>:TPR=<V_TPR>:RIP=<rip>
 * Call right after stock_event_exited(). */
static inline void stock_event_trace_exit(const StockEvents *e, uint8_t *vmcb, UINT64 exitcode)
{
    static unsigned logged, taken_logged;
    if (e->took && taken_logged<8) {
        ++taken_logged;
        stock_uart("HV:EVT:TPR:TAKEN:V="); stock_uart_hex(e->took);
        stock_uart(":EX="); stock_uart_hex(exitcode);
        stock_uart(":TPR="); stock_uart_hex(STOCK_EVT(uint32_t,StockEvtIntCtl)&StockEvtVTpr);
        stock_uart(":RIP="); stock_uart_hex(STOCK_EVT(uint64_t,StockEvtRip)); stock_uart("\r\n");
    }
    if (!(STOCK_EVT(uint64_t,StockEvtExitIntInfo)&STOCK_EVENT_VALID) || logged>=8) return;
    ++logged;
    stock_uart("HV:EVT:ID:EX="); stock_uart_hex(exitcode);
    stock_uart(":EI="); stock_uart_hex(STOCK_EVT(uint64_t,StockEvtExitIntInfo));
    stock_uart(":Q="); stock_uart_hex(e->queued);
    stock_uart(":RIP="); stock_uart_hex(STOCK_EVT(uint64_t,StockEvtRip)); stock_uart("\r\n");
}
#endif
#endif
