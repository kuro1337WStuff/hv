/** @file Guest interprocessor interrupts and AP start for a multi-vCPU guest
 * (capability-map row "Guest LAPIC, IPIs and AP start").
 *
 * AMD APM vol. 2 §16.5 (ICR, Figure 16-18, Table 16-4), §16.6.1 (physical
 * and logical destination), §14.1.3 Table 14-1 and Table 14-2 (processor
 * state after INIT), §14.1.5 (real-mode start). SVM has no wait-for-SIPI
 * activity state: AP start is emulated from the guest's ICR writes.
 *
 * Pure state machine over the per-vCPU `StockXapic` models. A "vCPU" is a
 * guest processor; its xAPIC id equals its index (0 = guest BSP). Nothing
 * here touches a physical APIC, a VMCB that is being executed, or a clock.
 * The owner (one dispatcher thread) applies the pending masks to the vCPUs.
 */
#ifndef HV_STOCK_SMP_IPI_H
#define HV_STOCK_SMP_IPI_H
#include <stdint.h>
#include "stock_xapic.h"

#define STOCK_SMP_MAX_VCPUS 8u

/** AP-start state of one vCPU. */
typedef enum {
    StockVcpuAbsent = 0,   /* index >= provided count */
    StockVcpuWaitSipi,     /* INIT state: responsive only to STARTUP (§16.5) */
    StockVcpuStarted       /* executing (or halted) guest code */
} StockVcpuStart;

/** Outcome of one ICR-low write. Only StockIpiDelivered and
 * StockIpiDeassert are silent; every other value is a named observation
 * the owner must report (serial marker) and count. */
typedef enum {
    StockIpiDelivered = 0,
    StockIpiDeassert,     /* INIT level de-assert: no processor effect */
    StockIpiNoTarget,     /* destination matches no provided vCPU */
    StockIpiBadType,      /* SMI, remote read, ExtINT: not modelled */
    StockIpiBadVector,    /* fixed/lowest-priority vector 0..15 (§16.4.6) */
    StockIpiInitSelf,     /* INIT whose only target is the sender */
    StockIpiInitBsp,      /* INIT whose only target is vCPU 0 */
    StockIpiSipiIgnored,  /* no STARTUP target was waiting for SIPI */
    StockIpiNotAccepted,  /* fixed vector: every target LAPIC is disabled */
    StockIpiVerdictCount
} StockIpiVerdict;

static inline const char *stock_smp_ipi_name(StockIpiVerdict v)
{
    static const char *const names[StockIpiVerdictCount] = {
        "DELIVERED", "INIT DEASSERT", "NO SUCH VCPU", "MESSAGE TYPE", "VECTOR",
        "INIT TO SELF", "INIT TO BSP", "SIPI IGNORED", "APIC DISABLED"
    };
    return (unsigned)v < StockIpiVerdictCount ? names[v] : "UNKNOWN";
}

/** Router state. Pending masks are indexed by vCPU (bit n = vCPU n) and are
 * cleared by the owner when it has applied them:
 *  - reset_pending:   load the INIT register state (stock_smp_vmcb_init_state)
 *  - startup_pending: then load the SIPI start state for sipi_vector[n]
 *  - nmi_pending:     inject one NMI at the vCPU's next entry
 *  - wake:            pending state of the vCPU changed (kick or un-halt it)
 */
typedef struct {
    unsigned count;
    StockXapic *apic[STOCK_SMP_MAX_VCPUS];
    uint8_t start[STOCK_SMP_MAX_VCPUS];
    uint8_t sipi_vector[STOCK_SMP_MAX_VCPUS];
    uint32_t reset_pending, startup_pending, nmi_pending, wake;
    uint64_t sent, dropped, sipi_ignored, sipi_accepted, init_accepted;
} StockSmpIpi;

/** Cold state: vCPU 0 runs, every other provided vCPU waits for SIPI.
 * @return 0 (state untouched) unless 1 <= count <= STOCK_SMP_MAX_VCPUS and
 *         every apics[i] is non-NULL. */
static inline int stock_smp_ipi_cold(StockSmpIpi *s, unsigned count, StockXapic *const apics[])
{
    if (!s || !apics || !count || count > STOCK_SMP_MAX_VCPUS) return 0;
    for (unsigned i = 0; i < count; ++i) if (!apics[i]) return 0;
    static const StockSmpIpi zero = {0};
    *s = zero;
    s->count = count;
    for (unsigned i = 0; i < count; ++i) {
        s->apic[i] = apics[i];
        s->start[i] = i ? StockVcpuWaitSipi : StockVcpuStarted;
    }
    return 1;
}

/** Processor priority of a LAPIC: max(TPR class, in-service class). */
static inline unsigned stock_smp_apic_ppr(const StockXapic *a)
{
    unsigned isv = stock_apic_highest(a->isr) & 0xf0u, tp = a->tpr & 0xf0u;
    return isv > tp ? isv : tp;
}

/** Resolve the destination of an ICR write to a vCPU mask (§16.5, §16.6.1).
 * Shorthand wins over the destination field. Physical FFh is broadcast.
 * Logical mode uses each target's own DFR model: Fh flat (bitwise AND with
 * the LDR logical id), 0h cluster (equal cluster, AND of the low nibble). */
static inline uint32_t stock_smp_ipi_targets(const StockSmpIpi *s, unsigned from,
                                             uint32_t icr_low, uint32_t icr_high)
{
    const uint32_t all = (s->count >= 32 ? 0xffffffffu : (UINT32_C(1) << s->count) - 1u);
    const uint32_t self = from < s->count ? UINT32_C(1) << from : 0;
    switch ((icr_low >> 18) & 3u) {
    case 1: return self;
    case 2: return all;
    case 3: return all & ~self;
    default: break;
    }
    uint32_t dest = icr_high >> 24, mask = 0;
    if (!(icr_low & (1u << 11))) {
        if (dest == 0xffu) return all;
        return dest < s->count ? UINT32_C(1) << dest : 0;
    }
    for (unsigned i = 0; i < s->count; ++i) {
        uint32_t id = s->apic[i]->ldr >> 24, model = s->apic[i]->dfr >> 28;
        int hit = model == 0xfu ? (id & dest) != 0 :
                  model == 0u ? (id >> 4) == (dest >> 4) && (id & dest & 0xfu) != 0 : 0;
        if (dest == 0xffu && id) hit = 1;
        if (hit) mask |= UINT32_C(1) << i;
    }
    return mask;
}

/** Apply one guest write to ICR-low by vCPU `from` (ICR-high already holds
 * the destination). Fixed and lowest-priority set IRR in accepting LAPICs;
 * NMI/INIT/STARTUP set the pending masks. A STARTUP is accepted only by a
 * vCPU that is waiting for SIPI; the second SIPI of the usual INIT-SIPI-SIPI
 * sequence and a SIPI to a running vCPU change nothing.
 * @param targets_out optional: vCPUs the message was resolved to.
 * @return verdict; state is unchanged for every verdict except
 *         StockIpiDelivered (counters aside).
 */
static inline StockIpiVerdict stock_smp_ipi_send(StockSmpIpi *s, unsigned from, uint32_t icr_low,
                                                 uint32_t icr_high, uint32_t *targets_out)
{
    unsigned vec = icr_low & 0xffu, type = (icr_low >> 8) & 7u;
    uint32_t targets = stock_smp_ipi_targets(s, from, icr_low, icr_high), done = 0;
    const uint32_t self = from < s->count ? UINT32_C(1) << from : 0;
    StockIpiVerdict verdict = StockIpiDelivered;
    if (targets_out) *targets_out = targets;
    ++s->sent;
    if (type == 5u && (icr_low & (1u << 15)) && !(icr_low & (1u << 14))) return StockIpiDeassert;
    if (type == 2u || type == 3u || type == 7u) verdict = StockIpiBadType;
    else if (!targets) verdict = StockIpiNoTarget;
    else if (type <= 1u && vec < 16u) {
        if (from < s->count) s->apic[from]->errors |= 1u << 5; /* send illegal vector */
        verdict = StockIpiBadVector;
    } else if (type <= 1u) {
        if (type == 1u) { /* lowest priority: one enabled target, lowest PPR, then lowest id */
            uint32_t best = 0; unsigned best_ppr = 0x100u;
            for (unsigned i = 0; i < s->count; ++i)
                if ((targets >> i & 1u) && (s->apic[i]->svr & StockApicEnable) &&
                    stock_smp_apic_ppr(s->apic[i]) < best_ppr) {
                    best_ppr = stock_smp_apic_ppr(s->apic[i]); best = UINT32_C(1) << i;
                }
            targets = best;
        }
        for (unsigned i = 0; i < s->count; ++i)
            if ((targets >> i & 1u) && (s->apic[i]->svr & StockApicEnable)) {
                s->apic[i]->irr[vec >> 5] |= UINT32_C(1) << (vec & 31);
                done |= UINT32_C(1) << i;
            }
        if (!done) verdict = StockIpiNotAccepted;
    } else if (type == 4u) {
        done = targets; s->nmi_pending |= targets;
    } else if (type == 5u) {
        done = targets & ~self & ~UINT32_C(1);
        if (!done) verdict = (targets & ~self) ? StockIpiInitBsp : StockIpiInitSelf;
        for (unsigned i = 1; i < s->count; ++i) if (done >> i & 1u) {
            static const StockXapic cold = STOCK_XAPIC_COLD;
            *s->apic[i] = cold; /* INIT resets the local APIC; the APIC id is the index */
            s->start[i] = StockVcpuWaitSipi;
            ++s->init_accepted;
        }
        s->reset_pending |= done; s->startup_pending &= ~done; s->nmi_pending &= ~done;
    } else { /* STARTUP */
        for (unsigned i = 0; i < s->count; ++i) if ((targets & ~self) >> i & 1u) {
            if (s->start[i] != StockVcpuWaitSipi) { ++s->sipi_ignored; continue; }
            s->start[i] = StockVcpuStarted; s->sipi_vector[i] = (uint8_t)vec;
            done |= UINT32_C(1) << i; ++s->sipi_accepted;
        }
        s->startup_pending |= done;
        if (!done) verdict = StockIpiSipiIgnored;
    }
    s->wake |= done;
    if (verdict != StockIpiDelivered) ++s->dropped;
    return verdict;
}

/* ---- VMCB register state for INIT and STARTUP (APM vol. 2 Appendix B) ---- */
static inline void stock_smp_put16(uint8_t *p, unsigned off, uint16_t v)
{ p[off] = (uint8_t)v; p[off + 1] = (uint8_t)(v >> 8); }
static inline void stock_smp_put32(uint8_t *p, unsigned off, uint32_t v)
{ stock_smp_put16(p, off, (uint16_t)v); stock_smp_put16(p, off + 2, (uint16_t)(v >> 16)); }
static inline void stock_smp_put64(uint8_t *p, unsigned off, uint64_t v)
{ stock_smp_put32(p, off, (uint32_t)v); stock_smp_put32(p, off + 4, (uint32_t)(v >> 32)); }
static inline uint64_t stock_smp_get64(const uint8_t *p, unsigned off)
{ uint64_t v = 0; for (unsigned i = 8; i--;) v = v << 8 | p[off + i]; return v; }
/** One VMCB segment register: selector, attributes, limit, base (16 bytes). */
static inline void stock_smp_vmcb_seg(uint8_t *vmcb, unsigned off, uint16_t sel, uint16_t attrib,
                                      uint32_t limit, uint64_t base)
{
    stock_smp_put16(vmcb, off, sel); stock_smp_put16(vmcb, off + 2, attrib);
    stock_smp_put32(vmcb, off + 4, limit); stock_smp_put64(vmcb, off + 8, base);
}

/** Load the processor state after INIT (Table 14-1, Table 14-2) into the
 * state-save area of a vCPU that is not executing. The control area
 * (intercepts, ASID, nCR3, permission maps) and every MSR-backed save field
 * (STAR, LSTAR, SYSENTER, KernelGsBase, PAT) are left alone: INIT does not
 * modify MSRs. EFER is the exception (Table 14-1: 0); the VMCB copy keeps
 * the SVME bit VMRUN requires (§15.5.1), which the guest never sees.
 * CR0.CD/NW are preserved, bit 4 set, all others cleared.
 * @param frame      the vCPU's software GPR bank (RBX,RCX,RDX,RBP,RSI,RDI,
 *                   R8..R15 in vcpu_gpr.asm order); RAX and RSP are VMCB fields.
 * @param signature  CPUID Fn0000_0001_EAX the guest is shown (goes to RDX).
 */
static inline void stock_smp_vmcb_init_state(uint8_t *vmcb, uint64_t frame[14], uint32_t signature)
{
    for (unsigned seg = 0x400; seg <= 0x450; seg += 16)
        stock_smp_vmcb_seg(vmcb, seg, 0, seg == 0x410 ? 0x9b : 0x93, 0xffff, 0);
    stock_smp_vmcb_seg(vmcb, 0x410, 0xf000, 0x9b, 0xffff, UINT64_C(0xffff0000));
    stock_smp_vmcb_seg(vmcb, 0x460, 0, 0, 0xffff, 0);       /* GDTR */
    stock_smp_vmcb_seg(vmcb, 0x470, 0, 0x82, 0xffff, 0);    /* LDTR */
    stock_smp_vmcb_seg(vmcb, 0x480, 0, 0, 0xffff, 0);       /* IDTR */
    stock_smp_vmcb_seg(vmcb, 0x490, 0, 0x8b, 0xffff, 0);    /* TR */
    vmcb[0x4cb] = 0;                                         /* CPL */
    stock_smp_put64(vmcb, 0x4d0, UINT64_C(1) << 12);        /* EFER = 0 (+SVME) */
    stock_smp_put64(vmcb, 0x548, 0);                         /* CR4 */
    stock_smp_put64(vmcb, 0x550, 0);                         /* CR3 */
    stock_smp_put64(vmcb, 0x558, (stock_smp_get64(vmcb, 0x558) & UINT64_C(0x60000000)) | 0x10u);
    stock_smp_put64(vmcb, 0x560, 0x400);                     /* DR7 */
    stock_smp_put64(vmcb, 0x568, UINT64_C(0xffff0ff0));      /* DR6 */
    stock_smp_put64(vmcb, 0x570, 2);                         /* RFLAGS */
    stock_smp_put64(vmcb, 0x578, 0xfff0);                    /* RIP */
    stock_smp_put64(vmcb, 0x5d8, 0);                         /* RSP */
    stock_smp_put64(vmcb, 0x5f8, 0);                         /* RAX */
    stock_smp_put64(vmcb, 0x640, 0);                         /* CR2 */
    stock_smp_put64(vmcb, 0x068, 0);                         /* interrupt shadow */
    stock_smp_put64(vmcb, 0x0a8, 0);                         /* EVENTINJ */
    for (unsigned i = 0; i < 14; ++i) frame[i] = 0;
    frame[2] = signature;                                    /* RDX */
}

/** Start state of a STARTUP IPI with the given vector on a vCPU in the INIT
 * state: real mode, CS selector = vector << 8, CS base = vector << 12,
 * RIP = 0 (the "start-up routine" address of §16.5: vector × 1000h). */
static inline void stock_smp_vmcb_sipi_state(uint8_t *vmcb, unsigned vector)
{
    stock_smp_vmcb_seg(vmcb, 0x410, (uint16_t)((vector & 0xffu) << 8), 0x9b, 0xffff,
                       (uint64_t)(vector & 0xffu) << 12);
    stock_smp_put64(vmcb, 0x578, 0);
}
#endif
