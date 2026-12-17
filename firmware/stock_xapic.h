/** @file Guest-private xAPIC timer for the single-BSP stock board.
 * AMD APM vol. 2 §§16.4.1, 16.4.6, 16.6: local timer, errors and priority.
 * Fixed MMIO base, one timer source, no IPIs, x2APIC, hardware APIC mapping
 * or host interrupts. Call only while the owner has the BSP stopped.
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
} StockXapic;

/** Match cold Q35 SVR and LVT state. Software enable is initially clear. */
#define STOCK_XAPIC_COLD { .svr=0xff, .lvt=StockApicMask }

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
    if (a->initial && (a->svr & StockApicEnable) && !(a->lvt & StockApicMask)) {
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

/** Query the timer vector deliverable above task/in-service priority at
 * the last sample. Non-consuming; CPU IF/shadow and exception eligibility
 * must be checked separately. Zero means none, not a wakeup receipt. */
static inline unsigned stock_apic_pending(const StockXapic *a)
{
    if (!(a->svr & StockApicEnable)) return 0;
    unsigned v=stock_apic_highest(a->irr), s=stock_apic_highest(a->isr);
    return (v>>4)>(a->tpr>>4) && (v>>4)>(s>>4) ? v : 0;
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

/** Return the next unmasked timer edge in elapsed board ns, not an IRQ
 * acceptance or a host deadline. Zero means stopped, masked, spent or beyond
 * the representable epoch. Check already-pending IRR separately. */
static inline uint64_t stock_apic_deadline(const StockXapic *a)
{
    if (!a->initial || !(a->svr & StockApicEnable) || (a->lvt & StockApicMask)) return 0;
    uint64_t period=(uint64_t)a->initial<<stock_apic_shift(a), elapsed=a->last_ns-a->load_ns;
    if (!(a->lvt & StockApicPeriodic) && elapsed>=period) return 0;
    uint64_t delta=period-(elapsed % period);
    return UINT64_MAX-a->last_ns<delta ? 0 : a->last_ns+delta;
}

/** Handle one decoded 32-bit MMIO operation at a guest physical address.
 * Validate the aperture, access and time before any effect. Unsupported
 * modes stop, including changing rate/mode with a nonzero initial count or
 * disabling the live controller. Guest code may stop/rearm with ICR=0.
 * No write can remap host state; no access retires a CPU instruction. */
static inline int stock_apic_mmio(StockXapic *a, uint64_t ns, uint64_t gpa,
                                  unsigned width, int input, uint32_t *value)
{
    if (!value || width!=4 || gpa<STOCK_APIC_BASE || gpa>=STOCK_APIC_BASE+4096 || (gpa&15)) return 0;
    unsigned reg=(unsigned)(gpa-STOCK_APIC_BASE);
    uint32_t v=input ? 0 : *value;
    switch (reg) {
    case 0x020: if (!input) return 0; break; /* APIC ID: fixed BSP */
    case 0x030: if (!input) return 0; break; /* version: read-only */
    case 0x090: if (!input) return 0; break; /* PPR: read-only */
    case 0x0a0: if (!input) return 0; break; /* PPR: read-only */
    case 0x0d0: if (!input && (v & ~0xff000000u)) return 0; break; /* LDR */
    case 0x0e0: break; /* DFR */
    case 0x080: if (!input && v>255) return 0; break; /* TPR */
    case 0x0b0: if (input || v) return 0; break; /* EOI */
    case 0x0f0: if (!input && ((v & ~0x1ffu) || ((a->svr & StockApicEnable) && !(v & StockApicEnable)))) return 0; break;
    case 0x280: if (!input && v) return 0; break; /* write to latch ESR */
    case 0x320:
        if (!input && ((v & ~(StockApicMask|StockApicPeriodic|255u)) ||
            (a->initial && ((v ^ a->lvt) & StockApicPeriodic)) ||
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
    case 0x020: *value=0; break;
    case 0x030: *value=0x00050014u; break;
    case 0x080: if (input) *value=a->tpr; else a->tpr=v; break;
    case 0x090: { unsigned isv=stock_apic_highest(a->isr)&0xf0u, tp=a->tpr&0xf0u; *value=isv>tp?isv:tp; break; }
    case 0x0a0: { unsigned isv=stock_apic_highest(a->isr)&0xf0u, tp=a->tpr&0xf0u; *value=isv>tp?isv:tp; break; }
    case 0x0d0: if (input) *value=a->ldr; else a->ldr=v; break;
    case 0x0e0: if (input) *value=a->dfr; else a->dfr=v; break;
    case 0x0b0: {
        unsigned top=stock_apic_highest(a->isr);
        a->isr[top>>5]&=~(UINT32_C(1)<<(top & 31)); break;
    }
    case 0x0f0: if (input) *value=a->svr; else a->svr=v; break;
    case 0x280: if (input) *value=a->esr; else { a->esr=a->errors; a->errors=0; } break;
    case 0x320: if (input) *value=a->lvt; else a->lvt=v; break;
    case 0x300: case 0x310: {
        if (input) *value = (reg==0x300)?a->icr_low:a->icr_high;
        else {
            if (reg==0x300) { a->icr_low=v; }
            else a->icr_high=v;
            if (reg==0x300 && !input) {
                uint32_t lo=v; unsigned vec=lo&0xffu, mode=(lo>>8)&7u, sh=(lo>>18)&3u;
                uint32_t dest=(a->icr_high>>24)&0xffu;
                if (mode==0 && vec>=16u && vec<256u && (sh==1u || (sh==0u && (dest==0u || dest==0xffu)))) a->irr[vec>>5]|=UINT32_C(1)<<(vec&31);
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
    case 0x380: if (input) *value=a->initial; else { a->initial=v; a->load_ns=ns; } break;
    case 0x390: {
        uint64_t ticks=(ns-a->load_ns)>>stock_apic_shift(a);
        if (a->initial && (a->lvt & StockApicPeriodic)) ticks%=a->initial;
        *value=ticks>=a->initial ? 0 : a->initial-(uint32_t)ticks; break;
    }
    case 0x3e0: if (input) *value=a->divide; else { if (v!=a->divide) { a->divide=v; a->load_ns=ns; } } break;
    default: *value=(reg<0x200 ? a->isr : a->irr)[(reg>>4)&7u];
    }
    return 1;
}
#endif
