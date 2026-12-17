/** @file Minimal Q35 HPET block at 0xFED00000 for the one-BSP stock board.
 * One main counter and one comparator; no DMA/host interrupt. Timer MMIO is
 * only usable through the guest's IOAPIC/LAPIC model. */
#ifndef HV_STOCK_HPET_H
#define HV_STOCK_HPET_H
#include <stdint.h>
typedef struct {
    uint64_t main_counter, last_ns;
    uint64_t comparator[3];
    uint32_t timer_cfg[3];
    uint32_t config, int_status, general_caps;
    int enabled;
    unsigned irq_state;
} StockHpet;
#define STOCK_HPET_COLD { .general_caps=0x8086a201u, .timer_cfg={0,0,0x80000000u} }
static inline uint64_t stock_hpet_advance(StockHpet *h, uint64_t ns)
{
    uint64_t delta = ns>=h->last_ns ? ns-h->last_ns : 0;
    h->last_ns=ns;
    if (!h->enabled) return delta;
    uint64_t ticks=delta/10; /* 100 MHz virtual HPET counter: 10 ns/tick */
    h->main_counter+=ticks;
    return ticks;
}
static inline void stock_hpet_raise(StockHpet *h, unsigned n)
{
    if (n<3 && (h->timer_cfg[n]&0x4u)) { /* interrupt enable */
        h->int_status|=1u<<n;
        h->irq_state|=1u<<n;
    }
}
static inline int stock_hpet_mmio(StockHpet *h, uint64_t gpa, unsigned width,
                                  int input, uint32_t *value)
{
    if (!h || !value || width!=4 || gpa<0xFED00000ull || gpa>=0xFED00400ull) return 0;
    unsigned off=(unsigned)(gpa-0xFED00000ull);
    if (input) {
        uint32_t v=0;
        switch (off) {
        case 0x000: v=(uint32_t)(h->general_caps&0xffffffffu); break;
        case 0x004: v=(uint32_t)((uint64_t)h->general_caps>>32); break;
        case 0x008: v=0x8086a201u; break; /* vendor/rev id mirror */
        case 0x00c: v=0; break;
        case 0x010: v=h->config; break;
        case 0x014: v=0; break;
        case 0x020: v=h->int_status; break;
        case 0x0f0: v=(uint32_t)h->main_counter; break;
        case 0x0f4: v=(uint32_t)(h->main_counter>>32); break;
        default:
            if (off>=0x100 && off<0x100+0x20*3) {
                unsigned n=(off-0x100)/0x20, r=(off-0x100)%0x20;
                if (r==0) {
                    if (n<3) v=(uint32_t)(0x00800000u|(0x00010000u<<n)|(h->timer_cfg[n]&0xffff));
                    else v=0;
                } else if (r==8 && n<3) v=(uint32_t)h->comparator[n];
                else if (r==12 && n<3) v=(uint32_t)(h->comparator[n]>>32);
                else v=0;
                break;
            }
            return 0;
        }
        *value=v;
        return 1;
    }
    uint32_t v=*value;
    switch (off) {
    case 0x010: h->config=v; h->enabled=(v&1)!=0; break;
    case 0x020: h->int_status&=~v; break;
    case 0x0f0: h->main_counter=(h->main_counter&0xffffffff00000000ull)|v; break;
    case 0x0f4: h->main_counter=(h->main_counter&0xffffffffu)|((uint64_t)v<<32); break;
    default:
        if (off>=0x100 && off<0x100+0x20*3) {
            unsigned n=(off-0x100)/0x20, r=(off-0x100)%0x20;
            if (r==0 && n<3) {
                h->timer_cfg[n]=v & 0x000000fc; /* mask + mode + enable bits */
                if (v&0x4u) stock_hpet_raise(h,n);
            } else if (r==8 && n<3) {
                h->comparator[n]=(h->comparator[n]&0xffffffff00000000ull)|v;
            } else if (r==12 && n<3) {
                h->comparator[n]=(h->comparator[n]&0xffffffffu)|((uint64_t)v<<32);
            } else return 0;
        } else return 0;
    }
    return 1;
}
#endif
