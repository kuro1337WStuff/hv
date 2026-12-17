/** @file Closed-world NPT audit for a stopped, diskless, single stock BSP.
 * AMD APM vol. 2 §15.25. Guest physical frame identity is checked against
 * the L1-private allocations, never against an address read from an NPT.
 * No guest page-table walks, DMA, speculative mapping or permission grants.
 */
#ifndef HV_STOCK_NPT_OWNERSHIP_H
#define HV_STOCK_NPT_OWNERSHIP_H
#include "w01_memory.h"
#include "stock_dxe_registry.h"

/* The last SEC .text page contains only data. The reset page is separate. */
#define STOCK_SEC_XIP_START 0xfffcc000u
#define STOCK_SEC_XIP_END   0xfffd6000u
static BOOLEAN stock_xip_frame(UINT32 gpa)
{
    return (gpa>=STOCK_SEC_XIP_START && gpa<STOCK_SEC_XIP_END) || gpa==(W01_RESET_GPA&~0xfffu);
}

/* An absent slot must be empty. Only A on links and A/D on leaves may vary. */
static BOOLEAN stock_link_owned(UINT64 entry, UINT64 target)
{
    return target ? (entry&~0x20ull)==(target|7) : entry==0;
}

/** Check every reachable slot using only known table addresses. cold requires
 * the fresh NX map; otherwise require authenticated flash permissions and allow
 * the owned PEIFV and permanent shadow splits. Neither this audit nor the private base proves
 * firmware content. Retained EFI receipts and absence of DMA are preconditions.
 * A valid map is one-to-one from ordinary GPA to backing, including through
 * 2 MiB boundaries; flash is disjoint and there are no extra GPA aliases. */
static BOOLEAN stock_npt_owned(UINT8 *vmcb, BOOLEAN cold)
{
    const UINT64 ram=stock_ram.backing_pa, ctl=(UINTN)vmcb, limit=1ull<<47;
    const UINT64 ctlbytes=(UINT64)StandaloneGuestPages*W01Page;
    if (!ctl || (ctl&(W01Page-1)) || ctl>limit-ctlbytes || !ram ||
        (ram&(Q35_LOW_DRAM_ALIGNMENT-1)) || ram>limit-Q35_LOW_DRAM_BYTES ||
        !(ctl+ctlbytes<=ram || ram+Q35_LOW_DRAM_BYTES<=ctl) ||
        FIELD(UINT64,NpEnable)!=1 || FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(vmcb,Pml4)) { return FALSE; }
    UINT64 *root=w01_table(vmcb,Pml4), *pdpt=w01_table(vmcb,W01Pdpt);
    UINT64 *pd=w01_table(vmcb,W01PdRam), *flashpd=w01_table(vmcb,W01PdFlash);
    const unsigned pei=W01PeiFvGpa>>21;
    BOOLEAN split=!cold && !(pd[pei]&0x80);
    UINT64 base=w01_table(vmcb,StockShadowInfo)[0];
    if (base && (cold || !stock_valid_shadow_base(base))) { return FALSE; }
    unsigned first=(unsigned)(base>>21), count=base?1+(unsigned)((base+0x7fff)>>21)-first:0;
    for (unsigned n=0;n<2;++n) {
        const UINT64 *pt=w01_table(vmcb,StockShadowPt+n);
        for (unsigned i=0;i<512;++i) {
            if (n>=count) { if (pt[i]) { return FALSE; } continue; }
            UINT64 gpa=((UINT64)(first+n)<<21)+(UINT64)i*W01Page;
            UINT64 rights=(gpa>=base && gpa-base<0x8000)?5ull:(W01_NX|7ull);
            if ((pt[i]&~0x60ull)!=((ram+gpa)|rights)) { return FALSE; }
        }
    }
    for (unsigned i=0;i<512;++i) {
        UINT64 target=i<2 ? (UINTN)w01_page(vmcb,W01PdRam+i) :
                      i==3 ? (UINTN)w01_page(vmcb,W01PdFlash) : 0;
        if (!stock_link_owned(root[i],i==0?(UINTN)pdpt:0) || !stock_link_owned(pdpt[i],target) ||
            !stock_link_owned(flashpd[i],i<510?0:(UINTN)w01_page(vmcb,W01PtFlash+i-510))) { return FALSE; }
        UINT64 low=(UINT64)i*W01Page, entry=w01_table(vmcb,W01PtRam)[i];
        if (low>=Q35_PC_HOLE_START && low<Q35_PC_HOLE_END) {
            if (entry) { return FALSE; }
        } else if ((entry&~0x60ull)!=((ram+low)|W01_NX|7)) { return FALSE; }
    }
    for (unsigned gig=0;gig<2;++gig) {
        pd=w01_table(vmcb,W01PdRam+gig);
        for (unsigned i=0;i<512;++i) {
            UINT64 gpa=(UINT64)(gig*512+i)<<21;
            unsigned n=gig*512+i;
            unsigned pcount=(unsigned)w01_table(vmcb,StockPeInfo)[0];
            BOOLEAN pe_owned=FALSE;
            for (unsigned q=0;q<pcount && q<16;++q) {
                UINT64 pb=w01_table(vmcb,StockPeInfo)[1+2*q];
                if (n==(unsigned)(pb>>21)) pe_owned=TRUE;
            }
            UINT64 dp=0;
            for (unsigned wi=0;wi<stock_dxe_window_count;++wi) {
                UINT64 entry=pd[i];
                if ((entry&~0x20ull)==((UINTN)w01_page(vmcb,stock_dxe_windows[wi].pt)|7ull)) { dp=stock_dxe_windows[wi].pt; break; }
            }
            BOOLEAN pre_dxe3=FALSE;
            if (dp) {
                if (!stock_link_owned(pd[i],(UINTN)w01_page(vmcb,dp))) return FALSE;
                const UINT64 *dpt=w01_table(vmcb,dp);
                for (unsigned j=0;j<512;++j) {
                    UINT64 pgpa=gpa+(UINT64)j*W01Page;
                    BOOLEAN ex=stock_dxe_is_exec_any(pgpa);
                    if ((dpt[j]&~0x60ull)!=((ram+pgpa)|(ex?5ull:(W01_NX|7ull)))) return FALSE;
                }
            }
            if (pre_dxe3) continue;
            if (pe_owned) {
                if (!stock_link_owned(pd[i],(UINTN)w01_page(vmcb,StockPePt))) return FALSE;
                const UINT64 *ppt=w01_table(vmcb,StockPePt);
                for (unsigned j=0;j<512;++j) {
                    UINT64 pgpa=gpa+(UINT64)j*W01Page; BOOLEAN ex=FALSE;
                    for (unsigned k=0;k<pcount;++k) {
                        UINT64 bb=w01_table(vmcb,StockPeInfo)[1+2*k], ee=w01_table(vmcb,StockPeInfo)[2+2*k];
                        if (pgpa>=bb && pgpa<ee) ex=TRUE;
                    }
                    if ((ppt[j]&~0x60ull)!=((ram+pgpa)|(ex?5ull:(W01_NX|7ull)))) return FALSE;
                }
            }
            BOOLEAN dxe_owned = (dp!=0);
            if (dxe_owned || pe_owned) {
                /* owned dedicated window; skip the large-page fallback */
            } else if (!gig && (!i || (i==pei && split))) {
                if (!stock_link_owned(pd[i],(UINTN)w01_page(vmcb,i?W01ExecPt:W01PtRam))) { return FALSE; }
            } else if (n>=first && n-first<count) {
                if (!stock_link_owned(pd[i],(UINTN)w01_page(vmcb,StockShadowPt+(n-first)))) { return FALSE; }
            } else if ((pd[i]&~0x60ull)!=((ram+gpa)|W01_NX|0x87)) { return FALSE; }
            UINT64 leaf=w01_table(vmcb,W01PtFlash+gig)[i], frame=(UINTN)w01_page(vmcb,W01Flash+n);
            UINT64 rights=n<W01VarsBytes/W01Page?7:5;
            if (cold || !stock_xip_frame(W01_FLASH_GPA+n*W01Page)) rights|=W01_NX;
            if ((leaf&~0x60ull)!=(frame|rights)) { return FALSE; }
        }
    }
    const UINT8 *bits=w01_page(vmcb,W01ExecBits);
    for (unsigned i=split?64:0;i<W01Page;++i) if (bits[i]) { return FALSE; }
    BOOLEAN any=FALSE;
    for (unsigned i=0;i<512;++i) {
        UINT64 entry=w01_table(vmcb,W01ExecPt)[i];
        if (!split) { if (entry) { return FALSE; } continue; }
        UINT64 gpa=((UINT64)pei<<21)+(UINT64)i*W01Page;
        BOOLEAN exec=(bits[i>>3]&(1u<<(i&7)))!=0;
        if (exec && (gpa<W01PeiFvGpa || gpa>=W01PeiFvGpa+W01PeiFvBytes)) { return FALSE; }
        any|=exec;
        if ((entry&~0x60ull)!=((ram+gpa)|(exec?5ull:W01_NX|7ull))) { return FALSE; }
    }
    return !split || any;
}

#endif
