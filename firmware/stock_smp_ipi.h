/** @file Guest interprocessor interrupts and AP start for a multi-vCPU guest
 * (capability-map row "Guest LAPIC, IPIs and AP start").
 *
 * AMD APM vol. 2 §16.5 (ICR, Figure 16-18, Table 16-4), §16.6.1 (physical
 * and logical destination), §14.1.3 Table 14-1 and Table 14-2 (processor
 * state after INIT), §14.1.5 (real-mode start). SVM has no wait-for-SIPI
 * activity state: AP start is emulated from the guest's ICR writes.
 *
 * Pure state machine over the per-vCPU `StockXapic` models. A "vCPU" is a
 * guest processor; its xAPIC id equals its index (0 = guest BSP). Routing
 * touches no physical APIC, VMCB or clock; stock_smp_vmcb_init_state() and
 * stock_smp_vmcb_sipi_state() at the end write the VMCB of a vCPU that is not
 * executing.
 *
 * Ownership. The sender's processor calls stock_smp_ipi_send() inside the
 * board lock (stock_board_lock.h). The router writes the target's record
 * (`inbox`, `init_req`, `startup_req` with `startup_vector`, `life`) and the
 * NMI latch of its model, and names the targets it wrote, so that the caller
 * can tell each to look. The target's own processor applies `init_req` and
 * `startup_req`, inside the lock, and clears them. An accepted INIT therefore
 * leaves the target's local APIC model untouched here: the target may be in
 * guest mode, and its next exit still books what happened there against that
 * model. Applying INIT, the target resets the model to STOCK_XAPIC_COLD and
 * keeps its APIC ID and the NMI latch (APM vol. 2 §16.5: an NMI in the INIT
 * state is held pending; Table 16-2 p. 1125 gives the reset values).
 *
 * The IRR. A vCPU's IRR is written by its own processor only. Every message
 * and every device route of another origin sets a bit in the target's inbox
 * (stock_smp_ipi_request()); the owner moves the inbox into IRR
 * (stock_smp_ipi_merge()) inside the lock, after it has booked its last exit
 * and never between a VMRUN and that booking. The reason: the event layer may
 * offer a vector that only TPR masks (stock_event.h, V_IRQ), the vector stays
 * in IRR until the exit books the take, and the booking clears the bit. A bit
 * another processor set in between would be cleared with it, while a second
 * request for a vector in service stays pending on hardware (§16.6.3
 * p. 1142). Whoever judges another vCPU reads IRR and inbox together.
 * Consequence, accepted: a message sent before the guest took the offer can
 * be delivered a second time, because L1 cannot see that order. A second
 * delivery is possible, a lost one is not.
 */
#ifndef HV_STOCK_SMP_IPI_H
#define HV_STOCK_SMP_IPI_H
#include <stdint.h>
#include "stock_xapic.h"

/** xAPIC IDs are 8 bits and destination FFh is the broadcast (APM vol. 2
 * §16.6.1 p. 1139): 255 vCPUs can be addressed. */
#define STOCK_SMP_IPI_MAX_VCPUS 255u
/** 32-bit words of a set of `n` vCPUs: bit i of word i / 32 is vCPU i. */
#define STOCK_SMP_IPI_WORDS(n) (((n) + 31u) / 32u)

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
    StockIpiBadType,      /* SMI, remote read, ExtINT: not modelled; or a type
                           * with a shorthand or destination mode it does not
                           * have */
    StockIpiBadVector,    /* fixed/lowest-priority vector 0..15 (§16.4.6) */
    StockIpiInitSelf,     /* INIT whose only target is the sender */
    StockIpiInitBsp,      /* INIT that addressed vCPU 0, which is not reset;
                           * its other targets, the sender excepted, have the
                           * request */
    StockIpiSipiIgnored,  /* no STARTUP target was waiting for SIPI */
    StockIpiNotAccepted,  /* fixed or lowest priority: no target accepts */
    StockIpiVerdictCount
} StockIpiVerdict;

/** The verdict's name for a serial line. A switch and not a table: a static
 * table is emitted into every image that includes this header, used or not. */
static inline const char *stock_smp_ipi_name(StockIpiVerdict v)
{
    switch (v) {
    case StockIpiDelivered: return "DELIVERED";
    case StockIpiDeassert: return "INIT DEASSERT";
    case StockIpiNoTarget: return "NO SUCH VCPU";
    case StockIpiBadType: return "MESSAGE TYPE";
    case StockIpiBadVector: return "VECTOR";
    case StockIpiInitSelf: return "INIT TO SELF";
    case StockIpiInitBsp: return "INIT TO BSP";
    case StockIpiSipiIgnored: return "SIPI IGNORED";
    case StockIpiNotAccepted: return "APIC DISABLED";
    default: return "UNKNOWN";
    }
}

/** One vCPU as the router sees it. Every field is read and written inside the
 * board lock. */
typedef struct {
    StockXapic *apic;       /* its local APIC model */
    uint8_t life;           /* StockVcpuStart */
    uint8_t init_req;       /* an accepted INIT its processor has not applied yet */
    uint8_t startup_req;    /* an accepted STARTUP its processor has not applied yet */
    uint8_t startup_vector; /* of the last accepted STARTUP */
    uint32_t inbox[8];      /* requested vectors not yet in IRR, laid out as IRR */
} StockSmpIpiVcpu;

/** Router state. `vcpu` is the caller's array of `count` records. The
 * counters are per message or per target; `dropped` counts the messages with
 * a verdict other than DELIVERED or INIT DEASSERT. */
typedef struct {
    unsigned count;
    StockSmpIpiVcpu *vcpu;
    uint64_t sent, dropped, sipi_ignored, sipi_accepted, init_accepted;
} StockSmpIpi;

/** Cold state: vCPU 0 runs, every other provided vCPU waits for SIPI, no
 * request is outstanding.
 * @param vcpu  storage for `count` records, filled here.
 * @return 0 (nothing written) unless 1 <= count <= STOCK_SMP_IPI_MAX_VCPUS
 *         and every apics[i] is non-NULL. */
static inline int stock_smp_ipi_cold(StockSmpIpi *s, unsigned count, StockSmpIpiVcpu *vcpu,
                                     StockXapic *const apics[])
{
    if (!s || !vcpu || !apics || !count || count > STOCK_SMP_IPI_MAX_VCPUS) return 0;
    for (unsigned i = 0; i < count; ++i) if (!apics[i]) return 0;
    /* Field by field: a zeroed template would be a static object in every image. */
    s->count = count;
    s->vcpu = vcpu;
    s->sent = s->dropped = s->sipi_ignored = s->sipi_accepted = s->init_accepted = 0;
    for (unsigned i = 0; i < count; ++i) {
        vcpu[i].apic = apics[i];
        vcpu[i].life = i ? StockVcpuWaitSipi : StockVcpuStarted;
        vcpu[i].init_req = vcpu[i].startup_req = vcpu[i].startup_vector = 0;
        for (unsigned w = 0; w < 8; ++w) vcpu[i].inbox[w] = 0;
    }
    return 1;
}

/** Request `vector` (16..255) in vCPU v: a fixed or lowest-priority message,
 * or a device route. Any processor, inside the lock. The caller has decided
 * that v accepts it (stock_smp_ipi_accepts()). */
static inline void stock_smp_ipi_request(StockSmpIpiVcpu *v, unsigned vector)
{
    v->inbox[vector >> 5] |= UINT32_C(1) << (vector & 31);
}

/** Move the inbox of vCPU v into its IRR. v's own processor only, inside the
 * lock, never between a VMRUN and the booking of its exit
 * (stock_event_exited()). */
static inline void stock_smp_ipi_merge(StockSmpIpiVcpu *v)
{
    for (unsigned w = 0; w < 8; ++w) {
        v->apic->irr[w] |= v->inbox[w];
        v->inbox[w] = 0;
    }
}

/** What stock_apic_pending() would return for vCPU v after a merge: the
 * highest requested vector above the processor priority, or 0. Writes
 * nothing, so a processor may ask it about another vCPU, inside the lock. */
static inline unsigned stock_smp_ipi_pending(const StockSmpIpiVcpu *v)
{
    const StockXapic *a = v->apic;
    if (!(a->svr & StockApicEnable)) return 0;
    uint32_t requested[8];
    for (unsigned w = 0; w < 8; ++w) requested[w] = a->irr[w] | v->inbox[w];
    const unsigned top = stock_apic_highest(requested);
    return (top >> 4) > (stock_apic_ppr(a) >> 4) ? top : 0;
}

/** Whether an ICR write by `from` addresses vCPU `to` (< count).
 * Shorthand wins over the destination field (§16.5 pp. 1137-1138). Physical
 * mode: APIC ID `to`, or FFh for all. Logical mode uses the target's own DFR
 * model: Fh flat (bitwise AND with the LDR logical id), 0h cluster (equal
 * cluster, AND of the low nibble); FFh is accepted by all local APICs in
 * both models (§16.6.1 pp. 1139-1140). A target whose accepted INIT is not
 * applied yet has LDR 0 (Table 16-2 p. 1125), whatever its model still
 * holds: only FFh reaches it in logical mode. */
static inline int stock_smp_ipi_addressed(const StockSmpIpi *s, unsigned to, unsigned from,
                                          uint32_t icr_low, uint32_t icr_high)
{
    switch ((icr_low >> 18) & 3u) {
    case 1: return to == from;
    case 2: return 1;
    case 3: return to != from;
    default: break;
    }
    const uint32_t dest = icr_high >> 24;
    if (dest == 0xffu) return 1;
    if (!(icr_low & (1u << 11))) return dest == to;
    if (s->vcpu[to].init_req) return 0;
    const uint32_t id = s->vcpu[to].apic->ldr >> 24, model = s->vcpu[to].apic->dfr >> 28;
    return model == 0xfu ? (id & dest) != 0 :
           model == 0u ? (id >> 4) == (dest >> 4) && (id & dest & 0xfu) != 0 : 0;
}

/** Whether vCPU v accepts a fixed or lowest-priority message: its local APIC
 * is software-enabled (§16.3.1 p. 1123: "Further fixed, lowest-priority, and
 * ExtInt interrupts are not accepted"). An INIT that is accepted and not yet
 * applied counts as disabled: the reset clears the enable bit (Table 16-2). */
static inline int stock_smp_ipi_accepts(const StockSmpIpiVcpu *v)
{
    return !v->init_req && (v->apic->svr & StockApicEnable);
}

/** The one target of a lowest-priority message (§16.6.2 pp. 1140-1141), or
 * -1 if no flat-model target accepts.
 *
 * A focus processor, one that already has the vector in service or requested
 * while its spurious-vector bit 9 is 0, takes it. Otherwise the targets
 * arbitrate by the Arbitration Priority field, APR[7:4], and "if there is a
 * tie for lowest priority, the local APIC with the highest APIC ID is
 * selected". The manual names one focus processor; should several targets
 * qualify, the same arbitration picks among them (our choice). "Requested"
 * means in IRR or in the inbox, for the focus rule and for the APR.
 *
 * Spurious-vector bit 9: p. 1141 says focus checking is enabled with the bit
 * clear; p. 1135 says both that setting it disables the check and that
 * clearing it disables the check. Followed here: p. 1141, 0 = enabled. The
 * guest cannot set the bit today (stock_apic_mmio() refuses it).
 * @param flat_out  set to 1 if any addressed vCPU uses the flat model. */
static inline int stock_smp_ipi_arbitrate(const StockSmpIpi *s, unsigned from, uint32_t icr_low,
                                          uint32_t icr_high, int *flat_out)
{
    const unsigned vec = icr_low & 0xffu;
    int best = -1, best_focus = 0;
    unsigned best_priority = 0;
    *flat_out = 0;
    for (unsigned i = 0; i < s->count; ++i) {
        const StockXapic *a = s->vcpu[i].apic;
        /* A pending INIT makes the DFR read as its reset value, the flat model. */
        if (!stock_smp_ipi_addressed(s, i, from, icr_low, icr_high) ||
            (!s->vcpu[i].init_req && (a->dfr >> 28) != 0xfu)) continue;
        *flat_out = 1;
        if (!stock_smp_ipi_accepts(&s->vcpu[i])) continue;
        const uint32_t *inbox = s->vcpu[i].inbox;
        const int focus = !(a->svr & 0x200u) &&
            (((a->irr[vec >> 5] | a->isr[vec >> 5] | inbox[vec >> 5]) >> (vec & 31)) & 1u);
        /* The APR's class is the highest of TPR, in service and requested. */
        const unsigned in_irr = stock_apic_apr(a) & 0xf0u, waiting = stock_apic_highest(inbox) & 0xf0u;
        const unsigned priority = waiting > in_irr ? waiting : in_irr;
        if (best < 0 || focus > best_focus || (focus == best_focus && priority <= best_priority)) {
            best = (int)i; best_focus = focus; best_priority = priority;
        }
    }
    return best;
}

/** Record that the message was applied to vCPU i. */
static inline void stock_smp_ipi_mark(uint32_t *set, unsigned i)
{
    if (set) set[i >> 5] |= UINT32_C(1) << (i & 31);
}

/** Apply one guest write to ICR-low by vCPU `from` (ICR-high already holds
 * the destination). Caller holds the board lock.
 *
 * Fixed and lowest priority request the vector in the inbox of an accepting
 * vCPU, also of the sender itself; lowest priority in exactly one, and only
 * for a logical destination in the flat model ("not supported" in physical
 * mode, §16.6.1 p. 1139, and in cluster mode, p. 1140). NMI sets the target's
 * latch. INIT raises `init_req`, puts the target into the wait for STARTUP
 * and empties its inbox, whose content is older than the INIT; vCPU 0 is
 * never reset, and neither is the sender, also when the message addresses it
 * with others. A STARTUP is accepted only by a vCPU that waits for one: the
 * second STARTUP of the usual INIT-SIPI-SIPI sequence and a STARTUP to a
 * running vCPU change nothing.
 *
 * The message types are those of §16.5 pp. 1136-1137. A fixed or
 * lowest-priority vector below 16 is not sent: vectors 15:0 are reserved
 * (§16.6.3 p. 1141). The attempt latches Sent Illegal Vector, ESR bit 5, in
 * the sender (§16.4.6 p. 1134) only where the message has a target: with no
 * vCPU addressed, or lowest priority in the cluster model, that verdict comes
 * first and nothing is latched, as in stock_apic_mmio(). A level-triggered
 * INIT with the level bit clear (de-assert) is not a valid combination of
 * Table 16-4 and does nothing. Fixed, lowest priority and NMI with that
 * trigger and level are not listed in Table 16-4 either; they are delivered,
 * as stock_apic_mmio() delivers them. SMI, remote read and external interrupt
 * are not modelled.
 * That vCPU 0 is never reset, and that a STARTUP to a started vCPU changes
 * nothing, are choices of this board: §16.5 says who answers a STARTUP in
 * the INIT state, not what a running processor does with one.
 *
 * Lowest priority, NMI, INIT and STARTUP exist only with an explicit
 * destination or "all excluding self" (Table 16-4 p. 1138). Lowest priority
 * with that shorthand is refused all the same: p. 1138 says a shorthand of
 * 1xb uses physical mode, and p. 1139 that physical mode has no lowest
 * priority. The manual contradicts itself here (the table lists the
 * combination, and p. 1138 notes that such a message can come back to the
 * sender); refusing by name is our choice until a use of it is seen.
 *
 * @param changed_out optional, STOCK_SMP_IPI_WORDS(count) words: cleared,
 *        then the vCPUs this message was applied to. The caller tells each
 *        of them to look at its state.
 * @return verdict. No vCPU is written for any verdict other than
 *         StockIpiDelivered and StockIpiInitBsp; StockIpiBadVector latches
 *         the send error in the sender's model.
 */
static inline StockIpiVerdict stock_smp_ipi_send(StockSmpIpi *s, unsigned from, uint32_t icr_low,
                                                 uint32_t icr_high, uint32_t *changed_out)
{
    const unsigned vec = icr_low & 0xffu, type = (icr_low >> 8) & 7u, shorthand = (icr_low >> 18) & 3u;
    StockIpiVerdict verdict = StockIpiDelivered;
    int target = -1, flat = 0, any = 0;
    if (changed_out) for (unsigned w = 0; w < STOCK_SMP_IPI_WORDS(s->count); ++w) changed_out[w] = 0;
    ++s->sent;
    if (type == 5u && (icr_low & (1u << 15)) && !(icr_low & (1u << 14))) return StockIpiDeassert;
    for (unsigned i = 0; i < s->count && !any; ++i)
        any = stock_smp_ipi_addressed(s, i, from, icr_low, icr_high);
    if (type == 1u && any) target = stock_smp_ipi_arbitrate(s, from, icr_low, icr_high, &flat);
    if (type == 2u || type == 3u || type == 7u ||
        ((shorthand == 1u || shorthand == 2u) && type != 0u) ||
        (type == 1u && (shorthand != 0u || !(icr_low & (1u << 11))))) verdict = StockIpiBadType;
    else if (!any) verdict = StockIpiNoTarget;
    else if (type == 1u && !flat) verdict = StockIpiBadType; /* cluster model */
    else if (type <= 1u && vec < 16u) {
        if (from < s->count) s->vcpu[from].apic->errors |= 1u << 5; /* send illegal vector */
        verdict = StockIpiBadVector;
    } else {
        unsigned applied = 0;
        int bsp = 0;
        for (unsigned i = 0; i < s->count; ++i) {
            StockSmpIpiVcpu *v = &s->vcpu[i];
            if (type == 1u ? (int)i != target : !stock_smp_ipi_addressed(s, i, from, icr_low, icr_high))
                continue;
            if (type <= 1u) {
                if (!stock_smp_ipi_accepts(v)) continue;
                stock_smp_ipi_request(v, vec);
            } else if (type == 4u) {
                v->apic->nmi = 1;
            } else if (type == 5u) {
                if (!i) { bsp = 1; continue; }
                if (i == from) continue;
                v->init_req = 1; v->startup_req = 0; v->life = StockVcpuWaitSipi;
                for (unsigned w = 0; w < 8; ++w) v->inbox[w] = 0;
                ++s->init_accepted;
            } else { /* STARTUP */
                if (i == from) continue;
                if (v->life != StockVcpuWaitSipi) { ++s->sipi_ignored; continue; }
                v->life = StockVcpuStarted; v->startup_vector = (uint8_t)vec; v->startup_req = 1;
                ++s->sipi_accepted;
            }
            stock_smp_ipi_mark(changed_out, i);
            ++applied;
        }
        if (bsp) verdict = StockIpiInitBsp;
        else if (!applied) verdict = type <= 1u ? StockIpiNotAccepted :
                                     type == 5u ? StockIpiInitSelf : StockIpiSipiIgnored;
    }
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
 * state-save area of a vCPU that is not executing. TR is a busy 16-bit TSS,
 * type 0011b (Table 14-2); of its attributes the processor observes P, S and
 * the type, 32- or 16-bit TSS (§15.5.1). The control area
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
    stock_smp_vmcb_seg(vmcb, 0x490, 0, 0x83, 0xffff, 0);    /* TR: busy 16-bit TSS */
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
    /* volatile: the image links no C runtime, and the compiler turns the plain
     * loop into a call of memset (seen in the debug image with HV_STOCK_SMP = 2). */
    for (unsigned i = 0; i < 14; ++i) ((volatile uint64_t *)frame)[i] = 0;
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
