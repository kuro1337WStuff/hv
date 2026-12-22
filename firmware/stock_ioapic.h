/** @file Minimal Q35 IOAPIC register model for the one-BSP stock board.
 * Indirect IOREGSEL/IOWIN MMIO only; redirection entries are stored but no
 * interrupt delivery is inferred from them. */
#ifndef HV_STOCK_IOAPIC_H
#define HV_STOCK_IOAPIC_H
#include <stdint.h>
typedef struct {
    uint32_t id, regsel;
    uint32_t redir[48];
} StockIoapic;
static inline int stock_ioapic_mmio(StockIoapic *io, uint64_t gpa, unsigned width,
                                    int input, uint32_t *value)
{
    if (!io || !value || width!=4 || gpa<0xFEC00000ull || gpa>=0xFEC01000ull) return 0;
    uint64_t off=gpa-0xFEC00000ull;
    if (off==0) {
        if (input) *value=io->regsel; else io->regsel=*value;
        return 1;
    }
    if (off!=0x10) return 0;
    uint32_t reg=io->regsel;
    if (input) {
        uint32_t v=0;
        if (reg==0) v=io->id ? io->id : 0x01000000u;
        else if (reg==1) v=0x00170011u; /* version 0x11, 24 redirection entries */
        else if (reg==2) v=0;
        else if (reg>=0x10 && reg<0x10+48) v=io->redir[reg-0x10];
        else return 0;
        *value=v;
    } else {
        uint32_t v=*value;
        if (reg==0) io->id=v;
        else if (reg==1 || reg==2) { /* read-only: ignore writes */ }
        else if (reg>=0x10 && reg<0x10+48) io->redir[reg-0x10]=v;
        else return 0;
    }
    return 1;
}
#endif
