/** @file Stopped stock PEIFV instruction-fetch translation. AMD APM vol. 2
 * §§15.7.1, 15.25.7; vol. 3, instruction format (maximum 15 bytes).
 * Inputs come from one fresh #NPF, never guest pointers into L1 memory. */
#ifndef HV_STOCK_PEI_FETCH_H
#define HV_STOCK_PEI_FETCH_H
#include "stock_data_walk.h"
#include "stock_npt_ownership.h"

static BOOLEAN stock_peifv_sealed(StockArena *arena, UINT64 gpa)
{
    if (gpa<W01PeiFvGpa || gpa>=W01PeiFvGpa+W01PeiFvBytes) return FALSE;
    unsigned slot=(unsigned)((gpa>>12)&511);
    return (w01_page(arena,W01ExecBits)[slot>>3]&(1u<<(slot&7)))!=0;
}

/* Validate execute permission at every level of the guest translation. Do
 * not update A/D bits: any permitted access is retried by the real CPU. */
static BOOLEAN stock_fetch_translation(UINT8 *vmcb, StockArena *arena, UINT64 va, UINT64 *gpa)
{
    StockDataWalk walk;
    if (!stock_data_walk(vmcb,arena,va,FALSE,&walk)) return FALSE;
    for (unsigned n=0;n<walk.depth;++n) if (*walk.entries[n]&W01_NX) return FALSE;
    *gpa=walk.gpa;
    return TRUE;
}

/** Return NULL only when the faulting page has been authenticated and sealed.
 * Require the RAM pin for the reported GPA. RIP can name the first byte or
 * the already sealed head of a straddling instruction. In the latter case
 * translate the next *linear* page independently; do not assume adjacent
 * GPAs. A data fault, ambiguous GPA, unsealed head, or wrong digest cannot
 * authorize a page. Never move RIP or resume here. */
static const char *stock_peifv_fault(UINT8 *vmcb, StockArena *arena, const W01ExecPagePin *pins, UINTN count)
{
    UINT64 fault=FIELD(UINT64,Info2), page=fault&~0xfffull;
    if (FIELD(UINT64,ExitCode)!=0x400 || FIELD(UINT32,0x88)&(1u<<31) ||
        page<W01PeiFvGpa || page>=W01PeiFvGpa+W01PeiFvBytes) return "PEIFV FAULT";
    if (!stock_npt_owned(vmcb,arena,FALSE)) return "PEIFV NPT OWNERSHIP";
    UINT64 info=FIELD(UINT64,Info1)&~4ull;
    if (stock_peifv_sealed(arena,page)) return info==((1ull<<32)|3)?"SEALED PEIFV WRITE":"PEIFV FAULT";
    UINT64 ip=FIELD(UINT64,Rip), head;
    if (info!=((1ull<<32)|0x11) || !stock_plain_long_mode(vmcb) ||
        !stock_fetch_translation(vmcb,arena,ip,&head)) return "PEIFV FAULT";
    if (fault!=head && !(fault==page && (head&~0xfffull)==page)) {
        UINT64 tail;
        if (fault!=page || (ip&0xfff)<4096-14 || ip>~0xfffull ||
            !stock_peifv_sealed(arena,head) || !stock_fetch_translation(vmcb,arena,(ip|0xfffull)+1,&tail) ||
            tail!=fault) return "PEIFV FAULT";
    }
    for (UINTN i=0;i<count;++i) if (pins[i].gpa==page)
        return w01_seal_exec_page(vmcb,arena,pins+i)?NULL:"PEIFV PAGE REFUSED";
    return "PEIFV NONCODE FETCH";
}
#endif
