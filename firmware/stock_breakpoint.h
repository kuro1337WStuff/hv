/** @file Data and I/O breakpoints of the guest on accesses the board performs
 * for it. The processor reports the breakpoints of everything it executes
 * itself; an access that ends in an exit and is emulated has to be compared
 * here. AMD APM vol. 2 (24593 Rev. 3.46), physical pages: §13.1.1.4 DR7
 * (pp. 858-861), §13.1.2 and Table 13-1 (pp. 867-868), §13.1.3.2 and
 * §13.1.3.3 (pp. 870-871).
 *
 * Instruction breakpoints are not looked at: the processor checks them before
 * the intercept (§15.7, p. 992).
 *
 * Limits. For an I/O breakpoint p. 870 can also be read as "of exactly this
 * size"; here the rule of p. 867 holds for it too, any byte in the range.
 * LEN = 10b has no meaning for I/O and covers eight ports. The address mask
 * MSRs (§13.1.7, p. 874) are not applied. A breakpoint hit by a MOV SS or
 * POP SS is held for one instruction (§8.1.4, p. 708). If that one exits, the
 * trap was lost on VMware (trial 325, SS-EXIT), and no VMCB field for it is
 * known; p. 992 has pending data breakpoint traps checked before instruction
 * intercepts, so a physical processor may differ. Not tested there.
 *
 * The including file provides the VMCB offsets and FIELD (fixed_vmcb.h). */
#ifndef HV_STOCK_BREAKPOINT_H
#define HV_STOCK_BREAKPOINT_H
#include <stdint.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif

typedef enum { StockAccessRead, StockAccessWrite, StockAccessIo } StockAccessKind;

/** Which of the four breakpoints an access hits, as DR6.B3-B0.
 * A breakpoint n counts when Ln or Gn is set and R/Wn names the access: 01b
 * data writes, 11b data reads and writes, 10b I/O and only with CR4.DE
 * (`io_enabled`). LENn masks the low bits of DRn, and one accessed byte in
 * that range is a hit.
 * @param dr      the guest's DR0-DR3.
 * @param at      linear address, or the port number zero-extended.
 * @param bytes   size of the access.
 * Pure. */
static inline unsigned stock_breakpoint_match(uint64_t dr7, const uint64_t dr[4], int io_enabled,
                                              StockAccessKind kind, uint64_t at, unsigned bytes)
{
    static const uint8_t low_bits[4]={0,1,7,3}; /* LEN 00b 1, 01b 2, 10b 8, 11b 4 bytes */
    unsigned hits=0;
    for (unsigned n=0;n<4;++n) {
        const unsigned control=(unsigned)(dr7>>(16+4*n))&0xfu, type=control&3u;
        if (!((dr7>>(2*n))&3u)) continue;
        if (kind==StockAccessIo ? type!=2u || !io_enabled : type!=3u && !(type==1u && kind==StockAccessWrite)) continue;
        const uint64_t mask=~(uint64_t)low_bits[control>>2];
        for (unsigned i=0;i<bytes;++i) if (((at+i)&mask)==(dr[n]&mask)) { hits|=1u<<n; break; }
    }
    return hits;
}

/** The same for the stopped guest. DR0-DR3 are read from this processor, which
 * is the vCPU's own (stock_exit_policy.h), and only when DR7 enables one. In the
 * image breakpoints-negative (HV_BREAKPOINTS = 2) it finds nothing. */
static inline unsigned stock_breakpoint_hits(UINT8 *vmcb, StockAccessKind kind, UINT64 at, unsigned bytes)
{
#if defined(HV_BREAKPOINTS) && HV_BREAKPOINTS == 2
    (void)vmcb; (void)kind; (void)at; (void)bytes;
    return 0;
#else
    const UINT64 control=FIELD(UINT64,Dr7);
    if (!(control&0xffu)) return 0;
    uint64_t dr[4];
    dr[0]=__readdr(0); dr[1]=__readdr(1); dr[2]=__readdr(2); dr[3]=__readdr(3);
    return stock_breakpoint_match(control,dr,(FIELD(UINT64,Cr4)>>3)&1,kind,at,bytes);
#endif
}
#endif
