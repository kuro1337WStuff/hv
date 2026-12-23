/** @file Guest-private xAPIC of one vCPU of the stock board.
 * AMD APM vol. 2 §§16.4.1, 16.4.6, 16.5, 16.6: local timer, errors, the
 * interrupt command register and priority. Fixed MMIO base, one timer
 * source, IPIs only to this one processor (fixed and NMI messages), no
 * x2APIC, hardware APIC mapping, AVIC or host interrupts. Messages to other
 * processors, INIT and STARTUP are stored in ICR and have no effect here.
 * Call only while the owner has the BSP stopped.
 */
#ifndef HV_STOCK_XAPIC_H
#define HV_STOCK_XAPIC_H
#include <stdint.h>

enum { StockApicMask=0x10000, StockApicPeriodic=0x20000, StockApicEnable=0x100 };
#define STOCK_APIC_BASE UINT64_C(0xfee00000)
typedef struct {
    uint64_t load_ns, last_ns;
    uint32_t initial, lvt, svr, divide, tpr, ldr, dfr, errors, esr, lvt0, lvt1, lvlt[8], icr_low, icr_high;
    uint32_t irr[8], isr[8];
    /** NMI message addressed to this processor (ICR, message type 100b) and
     * not yet handed to the CPU event layer (stock_event.h). One latch: a
     * second NMI before the first is taken collapses, as on hardware. */
    uint32_t nmi;
    /** APIC ID of this processor, 0..254, read back in bits 31:24 of the ID
     * register (APM vol. 2 §16.3.3, p. 1126): the vCPU's index, the value of
     * CPUID Fn0000_0001_EBX[31:24]. The guest cannot write it. Cold: 0.
     * Whoever gives a vCPU other than vCPU 0 its model, or resets one to
     * STOCK_XAPIC_COLD, stores it afterwards. */
    uint32_t id;
    /** The timer has reached zero as a one-shot and was made periodic since:
     * it stands at zero until the initial count is written again. Without it
     * the periodic mode would compute a running count from `initial`. */
    uint32_t spent;
} StockXapic;

/** The model after reset and INIT (APM vol. 2 Table 16-2), which is also the
 * cold Q35 state: software enable clear, DFR at the flat model, FFFFFFFFh,
 * and all six local vector table entries masked (timer 320h in lvt, LINT0
 * 350h in lvt0, LINT1 360h in lvt1; thermal 330h, performance 340h and error
 * 370h in lvlt[], indexed by bits 7:4 of the offset). Only the timer entry
 * has a source in this model. */
#define STOCK_XAPIC_COLD { .svr=0xff, .lvt=StockApicMask, .dfr=0xffffffffu, \
    .lvt0=StockApicMask, .lvt1=StockApicMask, \
    .lvlt={ [3]=StockApicMask, [4]=StockApicMask, [7]=StockApicMask } }

/* Virtual bus clock: one tick/ns before DCR, independent of the host CPU.
 * Encoding 0,1,2,3,8,9,A,B gives /2,/4,/8,/16,/32,/64,/128,/1. */
static inline unsigned stock_apic_shift(const StockXapic *a)
{
    return (((a->divide & 3u) | ((a->divide & 8u)>>1)) + 1u) & 7u;
}

/** Sample elapsed board time (including guest halt). No timer ticks arise
 * from polling. Masked expirations never become a deferred interrupt.
 * Repeated edges of one vector coalesce while its IRR bit remains set.
 * On a backwards clock, refuse without changing controller state. */
static inline int stock_apic_advance(StockXapic *a, uint64_t ns)
{
    if (ns<a->last_ns) return 0;
    if (ns==a->last_ns) return 1;
    if (a->initial && !a->spent && (a->svr & StockApicEnable) && !(a->lvt & StockApicMask)) {
        unsigned sh=stock_apic_shift(a);
        uint64_t before=(a->last_ns-a->load_ns)>>sh, now=(ns-a->load_ns)>>sh;
        int expired=(a->lvt & StockApicPeriodic) ?
            before/a->initial!=now/a->initial : before<a->initial && now>=a->initial;
        if (expired) {
            unsigned v=a->lvt & 255u;
            if (v<16) a->errors|=1u<<5; /* illegal local send, not CPU vector 0..15 */
            else a->irr[v>>5]|=UINT32_C(1)<<(v & 31);
        }
    }
    a->last_ns=ns;
    return 1;
}

static inline unsigned stock_apic_highest(const uint32_t bank[8])
{
    for (unsigned n=8;n--;) if (bank[n]) {
        uint32_t bits=bank[n]; unsigned i=0;
        while (bits>>1) { bits>>=1; ++i; }
        return n*32+i;
    }
    return 0;
}

/** Processor priority (APM vol. 2 §16.6.4, Figure 16-27): PP is the higher
 * of TPR[7:4] and the class of the highest in-service vector; PPS equals
 * TPR[3:0] only when PP equals TPR[7:4], else zero. Pure query. */
static inline unsigned stock_apic_ppr(const StockXapic *a)
{
    unsigned isv=stock_apic_highest(a->isr)&0xf0u, tp=a->tpr&0xf0u;
    return isv>tp ? isv : (a->tpr&0xffu);
}

/** Arbitration priority (APM vol. 2 §16.6.2, Figure 16-22): AP is the
 * highest class among TPR, the highest in-service vector and the highest
 * requested vector; APS equals TPR[3:0] when AP equals TPR[7:4], else zero.
 * Pure query. */
static inline unsigned stock_apic_apr(const StockXapic *a)
{
    unsigned tp=a->tpr&0xf0u, top=stock_apic_highest(a->isr)&0xf0u, req=stock_apic_highest(a->irr)&0xf0u;
    if (req>top) top=req;
    return top>tp ? top : (a->tpr&0xffu);
}

/** Query the highest requested vector whose priority class is above the
 * processor priority (task and in-service) at the last sample: a vector at
 * or below PPR is never returned, so a lower-priority request cannot
 * overtake one in service. Non-consuming; CPU IF/shadow and exception
 * eligibility must be checked separately. Zero means none, not a wakeup
 * receipt. */
static inline unsigned stock_apic_pending(const StockXapic *a)
{
    if (!(a->svr & StockApicEnable)) return 0;
    unsigned v=stock_apic_highest(a->irr);
    return (v>>4)>(stock_apic_ppr(a)>>4) ? v : 0;
}

/** Query the highest requested vector whose priority class is above the
 * class of the highest in-service vector, whatever the task priority: the
 * vector this APIC hands to the processor as soon as TPR[7:4] is below its
 * class (APM vol. 2 §16.6.4: a request "remain[s] pending in the IRR until
 * the PPR is lowered below the pending interrupt priority level"). Equal to
 * stock_apic_pending() whenever that is nonzero; nonzero with
 * stock_apic_pending() zero means the request is held back by TPR alone.
 * Non-consuming. Zero means none. */
static inline unsigned stock_apic_candidate(const StockXapic *a)
{
    if (!(a->svr & StockApicEnable)) return 0;
    unsigned v=stock_apic_highest(a->irr);
    return (v>>4)>(stock_apic_highest(a->isr)>>4) ? v : 0;
}

/** Move exactly the selected IRR bit into ISR only on CPU acceptance.
 * Never call for a speculative wake, a blocked event or failed injection. */
static inline int stock_apic_accept(StockXapic *a, unsigned v)
{
    if (!v || v!=stock_apic_pending(a)) return 0;
    uint32_t bit=UINT32_C(1)<<(v & 31);
    a->irr[v>>5]&=~bit; a->isr[v>>5]|=bit;
    return 1;
}

/** Record that the processor has taken vector v: IRR to ISR, as the
 * interrupt acknowledge does. For a vector that was offered to the
 * processor while TPR still masked it (stock_event.h, V_IRQ with the
 * priority comparison left to hardware, APM vol. 2 §15.21.4), so the task
 * priority is deliberately not consulted: the guest may have raised it
 * again since. Refuses (zero, no change) unless v is requested and its
 * class is above every in-service class, which is what the offer was made
 * under. */
static inline int stock_apic_take(StockXapic *a, unsigned v)
{
    if (v<16 || v>255) return 0;
    uint32_t bit=UINT32_C(1)<<(v & 31);
    if (!(a->irr[v>>5]&bit) || (v>>4)<=(stock_apic_highest(a->isr)>>4)) return 0;
    a->irr[v>>5]&=~bit; a->isr[v>>5]|=bit;
    return 1;
}

/** Undo one acceptance whose IDT delivery did not complete and will not be
 * re-injected as is (stock_event.h: an intercepted exception is delivered
 * first, APM vol. 2 §15.7.2). The vector leaves ISR and is requested again,
 * so it is delivered later instead of being lost. Refuses (zero, no change)
 * unless v is a legal vector currently in service. */
static inline int stock_apic_requeue(StockXapic *a, unsigned v)
{
    if (v<16 || v>255) return 0;
    uint32_t bit=UINT32_C(1)<<(v & 31);
    if (!(a->isr[v>>5]&bit)) return 0;
    a->isr[v>>5]&=~bit; a->irr[v>>5]|=bit;
    return 1;
}

/** Decide whether an ICR message with shorthand sh (ICR[19:18]) and
 * destination dest (ICR[63:56]) addresses the sending processor itself
 * (APM vol. 2 §16.5, §16.6.1). Physical mode: its ID or broadcast FFh.
 * Logical mode (ICR[11]): flat model (DFR[31:28]=Fh) matches any common bit
 * with LDR[31:24]; cluster model (0h) needs the same cluster and a common
 * member bit; broadcast FFh always matches. Pure query. */
static inline int stock_apic_icr_self(const StockXapic *a, uint32_t low, uint32_t high)
{
    unsigned sh=(low>>18)&3u, dest=(high>>24)&0xffu, id=(a->ldr>>24)&0xffu;
    if (sh==1 || sh==2) return 1; /* self; all including self */
    if (sh==3) return 0;          /* all excluding self */
    if (dest==0xffu) return 1;
    if (!(low&0x800u)) return dest==a->id;
    if ((a->dfr>>28)==0xfu) return (dest&id)!=0;
    if ((a->dfr>>28)==0) return (dest>>4)==(id>>4) && (dest&id&0xfu)!=0;
    return 0;
}

/** Return the next unmasked timer edge in elapsed board ns, not an IRQ
 * acceptance or a host deadline. Zero means stopped, masked, spent or beyond
 * the representable epoch. Check already-pending IRR separately. */
static inline uint64_t stock_apic_deadline(const StockXapic *a)
{
    if (!a->initial || a->spent || !(a->svr & StockApicEnable) || (a->lvt & StockApicMask)) return 0;
    uint64_t period=(uint64_t)a->initial<<stock_apic_shift(a), elapsed=a->last_ns-a->load_ns;
    if (!(a->lvt & StockApicPeriodic) && elapsed>=period) return 0;
    uint64_t delta=period-(elapsed % period);
    return UINT64_MAX-a->last_ns<delta ? 0 : a->last_ns+delta;
}

/** The guest has changed the timer mode under a nonzero initial count, at the
 * board time a->last_ns. Windows does it whenever it arms its clock in the
 * other mode: 320h, 3E0h, 380h, with no stop before (HalpApicTimerArm; trial
 * 378). The mode says what happens at zero and not what the counter holds now
 * (APM vol. 2, 24593 Rev. 3.46, §16.4.1, physical p. 1130: a one-shot stops
 * at zero, the periodic timer is initialized again), so the running count
 * goes on:
 *  - to one-shot: the period that runs is the last one;
 *  - to periodic: a count above zero ends and is loaded again. One that has
 *    ended stays at zero until 380h is written; the manual does not name this
 *    case, and Windows writes 380h next. */
static inline void stock_apic_timer_mode(StockXapic *a, uint32_t lvt)
{
    if (!a->initial || a->spent || !((lvt ^ a->lvt) & StockApicPeriodic)) return;
    const uint64_t period=(uint64_t)a->initial<<stock_apic_shift(a), elapsed=a->last_ns-a->load_ns;
    if (lvt & StockApicPeriodic) a->spent=elapsed>=period;
    else a->load_ns+=elapsed-elapsed%period;
}

/** Handle one decoded 32-bit MMIO operation at a guest physical address.
 * Validate the aperture, access and time before any effect. Unsupported
 * modes stop, including disabling the live controller. The timer mode may
 * change while the timer runs (stock_apic_timer_mode()). A changed divide
 * value restarts the count from this write. Guest code may stop/rearm with
 * ICR=0. No write can remap host state; no access retires a CPU
 * instruction. */
static inline int stock_apic_mmio(StockXapic *a, uint64_t ns, uint64_t gpa,
                                  unsigned width, int input, uint32_t *value)
{
    if (!value || width!=4 || gpa<STOCK_APIC_BASE || gpa>=STOCK_APIC_BASE+4096 || (gpa&15)) return 0;
    unsigned reg=(unsigned)(gpa-STOCK_APIC_BASE);
    uint32_t v=input ? 0 : *value;
    switch (reg) {
    case 0x020: if (!input) return 0; break; /* APIC ID: read-only */
    case 0x030: if (!input) return 0; break; /* version: read-only */
    case 0x090: if (!input) return 0; break; /* APR: read-only */
    case 0x0a0: if (!input) return 0; break; /* PPR: read-only */
    case 0x0d0: if (!input && (v & ~0xff000000u)) return 0; break; /* LDR */
    case 0x0e0: break; /* DFR: bits 27:0 read as ones */
    case 0x080: if (!input && v>255) return 0; break; /* TPR */
    case 0x0b0: if (input || v) return 0; break; /* EOI */
    case 0x0f0: if (!input && ((v & ~0x1ffu) || ((a->svr & StockApicEnable) && !(v & StockApicEnable)))) return 0; break;
    case 0x280: if (!input && v) return 0; break; /* write to latch ESR */
    case 0x320:
        if (!input && ((v & ~(StockApicMask|StockApicPeriodic|255u)) ||
            (!(a->svr & StockApicEnable) && !(v & StockApicMask)))) return 0;
        break;
    case 0x300: case 0x310: break; /* ICR low/high */
    case 0x330: case 0x340: case 0x350: case 0x360: case 0x370:
        if (!input && (v & ~0xfffffu)) return 0;
        break;
    case 0x380: break;
    case 0x390: if (!input) return 0; break;
    case 0x3e0: if (!input && (v & ~0xbu)) return 0; break;
    default:
        if (!input || !((reg>=0x100 && reg<=0x170) || (reg>=0x200 && reg<=0x270))) return 0;
    }
    if (!stock_apic_advance(a,ns)) return 0;
    switch (reg) {
    case 0x020: *value=a->id<<24; break;
    case 0x030: *value=0x00050014u; break;
    case 0x080: if (input) *value=a->tpr; else a->tpr=v; break;
    case 0x090: *value=stock_apic_apr(a); break;
    case 0x0a0: *value=stock_apic_ppr(a); break;
    case 0x0d0: if (input) *value=a->ldr; else a->ldr=v; break;
    case 0x0e0: if (input) *value=a->dfr; else a->dfr=v|0x0fffffffu; break;
    case 0x0b0: {
        unsigned top=stock_apic_highest(a->isr); /* zero when nothing is in service: no effect */
        a->isr[top>>5]&=~(UINT32_C(1)<<(top & 31)); break;
    }
    case 0x0f0: if (input) *value=a->svr; else a->svr=v; break;
    case 0x280: if (input) *value=a->esr; else { a->esr=a->errors; a->errors=0; } break;
    case 0x320: if (input) *value=a->lvt; else { stock_apic_timer_mode(a,v); a->lvt=v; } break;
    case 0x300: case 0x310: {
        if (input) *value = (reg==0x300)?a->icr_low:a->icr_high;
        else {
            if (reg==0x300) { a->icr_low=v; }
            else a->icr_high=v;
            if (reg==0x300 && !input) {
                /* APM vol. 2 §16.5, Table 16-4, §16.6.1. Fixed (000b)
                 * reaches the only processor's IRR; lowest priority (001b)
                 * only with an explicit logical destination in the flat
                 * model (unsupported in physical mode and in the cluster
                 * model). An illegal vector is a send error (ESR bit 5),
                 * never a CPU vector 0..15. NMI (100b) is valid only with
                 * an explicit destination. Other message types and other
                 * targets are not this file's: the value stays readable. */
                uint32_t lo=v; unsigned vec=lo&0xffu, mode=(lo>>8)&7u, sh=(lo>>18)&3u;
                if (stock_apic_icr_self(a,lo,a->icr_high)) {
                    if (mode==0 || (mode==1 && sh==0 && (lo&0x800u) && (a->dfr>>28)==0xfu)) {
                        if (vec<16u) a->errors|=1u<<5;
                        else a->irr[vec>>5]|=UINT32_C(1)<<(vec&31);
                    } else if (mode==4 && sh==0) a->nmi=1;
                }
            }
        }
        break;
    }
    case 0x330: case 0x340: case 0x350: case 0x360: case 0x370: {
        unsigned k=(reg-0x300)/0x10;
        if (reg==0x350) { if (input) *value=a->lvt0; else a->lvt0=v; break; }
        if (reg==0x360) { if (input) *value=a->lvt1; else a->lvt1=v; break; }
        if (input) *value=a->lvlt[k]; else a->lvlt[k]=v;
        break;
    }
    case 0x380: if (input) *value=a->initial; else { a->initial=v; a->load_ns=ns; a->spent=0; } break;
    case 0x390: {
        uint64_t ticks=(ns-a->load_ns)>>stock_apic_shift(a);
        if (a->initial && (a->lvt & StockApicPeriodic)) ticks%=a->initial;
        *value=a->spent || ticks>=a->initial ? 0 : a->initial-(uint32_t)ticks; break;
    }
    case 0x3e0: if (input) *value=a->divide; else { if (v!=a->divide) { a->divide=v; a->load_ns=ns; } } break;
    default: *value=(reg<0x200 ? a->isr : a->irr)[(reg>>4)&7u];
    }
    return 1;
}
#endif
