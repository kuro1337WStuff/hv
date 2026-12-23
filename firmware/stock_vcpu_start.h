/** @file INIT and STARTUP of one vCPU, done by the vCPU's own processor.
 *
 * SVM has no INIT state and no wait for STARTUP, so both are emulated from
 * the guest's ICR writes: the router (stock_smp_ipi.h) only records an
 * accepted message in the target's record, and the target's processor acts on
 * it here. A vCPU in the INIT state is one whose router record says
 * StockVcpuWaitSipi; its processor does not enter it until a STARTUP.
 *
 * AMD APM vol. 2 §16.5 (p. 1137), §14.1.3 Table 14-1 (pp. 965-966) and
 * Table 14-2 (p. 967) for the processor state, Table 16-2 (p. 1125) for the
 * local APIC, §15.16 (p. 1013) for the flush.
 *
 * Order in the run loop: inside the board lock, after the last exit has been
 * booked (stock_event_exited()) or after an entry given up before VMRUN, and
 * never between a VMRUN and that booking. The reason: the booking reads the
 * event state and the APIC model of before the INIT. A model reset before it,
 * by whoever sends the message for instance, leaves an offered vector that
 * the guest has taken without its request, and the booking stops with
 * "VIRTUAL INTERRUPT NOT REQUESTED". An event state reset before it takes an
 * interrupted delivery (EXITINTINFO) into the new state, and the event is
 * injected after the STARTUP.
 *
 * Include after stock_vcpu.h's requirements, like stock_vcpu.h. */
#ifndef HV_STOCK_VCPU_START_H
#define HV_STOCK_VCPU_START_H
#include "stock_vcpu.h"
#include "stock_smp_ipi.h"
#include "stock_npt_invalidate.h"
#include "stock_cpu_exit.h" /* stock_cpuid_image: the signature in RDX */
#include "stock_exit_policy.h"

/** G_PAT of a vCPU before its guest writes MSR 277h: the reset value of the
 * PAT register, which gives the types PCD and PWT give without PAT (APM
 * vol. 2 §7.8.2, Table 7-10, p. 693). */
#define STOCK_VCPU_RESET_PAT UINT64_C(0x0007040600070406)

/** Whether an EVENTINJ image, or 0 for none, is an NMI. */
static inline int stock_vcpu_nmi_image(UINT64 image) { return ((image>>8)&7u)==StockEvtNmi; }

/** Apply the accepted INIT of `record` to vCPU `v`.
 *
 * The NMI latch survives: "All other interrupts (including SMI and NMI) are
 * held pending until the STARTUP IPI has been accepted" (§16.5). It counts as
 * set wherever an NMI that no handler has seen can be: the model's latch, the
 * event layer's pending NMI, a queued image (an interrupted delivery), an
 * image still submitted (an entry given up) and V_NMI in VMCB 060h. An NMI
 * that was pending before the INIT is kept as well; the manual has no rule
 * for it.
 *
 * Settled here, besides the processor state of stock_smp_vmcb_init_state()
 * (which clears the interrupt shadow and EVENTINJ):
 *  - apic: the reset model of `index`, with the latch;
 *  - events: cold, so no queued or submitted event, NMI blocking or window;
 *  - VMCB 060h: V_INTR_MASKING alone, so CR8 is 0 and no V_IRQ or V_NMI of
 *    before is left, which the next entry would read back as armed;
 *  - inject_vec and the exception intercepts: the policy value;
 *  - a TLB flush, because the paging mode changes (§15.16);
 *  - npf_retry, last_ep, rep: they compare the next fault with the last one,
 *    and execution does not go on from there;
 *  - halted, pre_long, and the record's init_req.
 * Left as they are: the software MSRs with the TSC bias, G_PAT and the MSRs
 * the VMCB holds, and the extended-state image (Table 14-1: not modified);
 * the VINTR, IRET and CR8-write intercepts and `policy`, which every entry
 * and exit writes anew; EXITINTINFO, which every #VMEXIT writes before
 * anything reads it; run, loop_told, mmio, port, lazy and the profile, which
 * are diagnostics; the pages granted to this vCPU before 64-bit mode
 * (stock_apstart_pages.h), which count for the whole boot.
 * v->events has had its stock_event_init(): the feature word is taken from
 * it. */
static inline void stock_vcpu_apply_init(StockVcpu *v, StockSmpIpiVcpu *record, unsigned index,
                                         const StockTlbCaps *caps)
{
    UINT8 *vmcb=v->vmcb;
    const int nmi=v->apic.nmi || v->events.nmi_pending || stock_vcpu_nmi_image(v->events.queued) ||
                  stock_vcpu_nmi_image(v->events.submitted) || (FIELD(UINT32,IntControl)&StockEvtVNmi);
#if HV_FAULT_SMP == 5
    /* The fault `keepvector`: what was requested before the INIT stays requested. */
    volatile UINT32 kept[8]; /* volatile: no memcpy call, as in stock_vcpu_apic_cold() */
    for (unsigned i=0;i<8;++i) kept[i]=v->apic.irr[i];
#endif
    stock_vcpu_apic_cold(&v->apic,index);
#if HV_FAULT_SMP == 5
    for (unsigned i=0;i<8;++i) v->apic.irr[i]=kept[i];
#endif
    v->apic.nmi=(uint32_t)nmi;
    stock_event_init(&v->events,v->events.features);
    FIELD(UINT64,IntControl)=StockEvtVIntrMasking;
    v->inject_vec=0xffffffffu;
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2;
    stock_smp_vmcb_init_state(vmcb,v->frame,stock_cpuid_image.signature);
    stock_tlb_request(vmcb,caps);
    v->npf_retry.pending=0;
    v->last_ep=0; v->rep=0;
    v->halted=0;
#if HV_STOCK_SMP >= 2
    v->pre_long=0;
#endif
    record->init_req=0;
}

/** Load the start state of the accepted STARTUP of `record` into vCPU `v`,
 * which is in the INIT state: real mode at vector << 12
 * (stock_smp_vmcb_sipi_state()), and record it as started (the router's
 * send has stored the same life already). From here to its first 64-bit code
 * the vCPU may execute pages nobody has executed (StockVcpu.pre_long); the
 * writes counted for that begin at zero, its pages do not. */
static inline void stock_vcpu_apply_startup(StockVcpu *v, StockSmpIpiVcpu *record)
{
    stock_smp_vmcb_sipi_state(v->vmcb,record->startup_vector);
#if HV_STOCK_SMP >= 2
    v->pre_long=1; v->start_flips=0;
#if HV_APSTART_OBSERVE
    v->start_steps=v->start_lines=0;
#endif
#endif
    record->life=StockVcpuStarted;
    record->startup_req=0;
}

/** What the accepted INIT and STARTUP messages ask of vCPU `v`, in that
 * order: a STARTUP accepted after an INIT that is not applied yet starts from
 * the INIT state, and a later INIT has already withdrawn an earlier STARTUP.
 * Without a request nothing is written.
 *
 * Call inside the board lock, on the processor of `v`, at the point the file
 * comment gives.
 * @param record the router's record of this vCPU; record->apic is &v->apic.
 * @param index  number of this vCPU, its APIC ID.
 * @param caps   invalidation capability of the calling processor. */
static inline void stock_vcpu_start(StockVcpu *v, StockSmpIpiVcpu *record, unsigned index,
                                    const StockTlbCaps *caps)
{
    if (record->init_req) stock_vcpu_apply_init(v,record,index,caps);
    if (record->startup_req) stock_vcpu_apply_startup(v,record);
}

/** Cold state of vCPU `index` >= 1, which starts the boot in the INIT state
 * and waits for STARTUP (stock_smp_ipi_cold() records that).
 *
 * The control area of `vmcb` (intercepts, permission maps, ASID, nested root,
 * V_INTR_MASKING, the first-entry flush) is the caller's, who writes it
 * before this call; of it, only the interrupt shadow and EVENTINJ are written
 * here, to zero. The event state and the intercept vectors of the record get
 * their cold values from stock_vcpu_ready() (stock_uefi.h), as for vCPU 0.
 * @param v     record to fill; every byte is written.
 * @param vmcb  VMCB page of this vCPU; its state-save area is written whole.
 * @param frame its 14-register bank.
 * @param banks extended-state pages of the processor it is bound to
 *              (StockCpu.banks), before that processor's first entry: the
 *              guest image gets the reset values, the host image is cleared.
 * @param index number of this vCPU, its APIC ID. */
static inline void stock_vcpu_cold_waiting(StockVcpu *v, UINT8 *vmcb, UINT64 *frame,
                                           StockXstatePair *banks, unsigned index)
{
    volatile UINT8 *bytes=(volatile UINT8 *)v; /* freestanding image: no memset call */
    for (unsigned i=0;i<sizeof(*v);++i) bytes[i]=0;
    v->vmcb=vmcb;
    v->frame=frame;
    v->index=index;
    v->inject_vec=0xffffffffu;
    stock_vcpu_apic_cold(&v->apic,index);
    /* What Table 14-1 does not set after INIT, and the MSRs the VMCB holds,
     * have their reset values: zero, except the PAT. CD and NW of CR0, which
     * INIT preserves, are set at reset. */
    for (unsigned i=Es;i<EFI_PAGE_SIZE;++i) ((volatile UINT8 *)vmcb)[i]=0;
    FIELD(UINT64,Pat)=STOCK_VCPU_RESET_PAT;
    FIELD(UINT64,Cr0)=0x60000010u;
    stock_smp_vmcb_init_state(vmcb,frame,stock_cpuid_image.signature);
    stock_xstate_cold(banks);
}
#endif
