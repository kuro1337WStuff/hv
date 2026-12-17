/* Host test of firmware/stock_npt_invalidate.h: TLB_CONTROL selection, the
 * flush that must follow every nested-table edit, VMCB clean bits and the
 * ASID epoch allocator.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_npt_invalidate_test.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/stock_npt_invalidate.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static _Alignas(4096) UINT8 vmcb[4096];
static UINT8 tlb(void) { return vmcb[StockVmcbTlbControl]; }
static UINT32 clean(void) { UINT32 v; memcpy(&v,vmcb+StockVmcbClean,4); return v; }
static UINT32 asid(void) { UINT32 v; memcpy(&v,vmcb+StockVmcbAsid,4); return v; }

/* Issue `rounds` ASIDs; inside each epoch none may repeat, be 0 or reach nasid. */
static int epochs(UINT32 nasid, unsigned rounds)
{
    StockAsidPool pool;
    UINT8 *seen=calloc(nasid,1);
    CHECK(seen && stock_asid_pool_init(&pool,nasid));
    UINT64 epoch=1; unsigned in_epoch=0;
    for (unsigned n=0;n<rounds;++n) {
        StockAsidLease lease={0,0}; BOOLEAN flush=7;
        CHECK(stock_asid_take(&pool,&lease,&flush));
        if (lease.epoch!=epoch) {
            /* A new epoch starts only when the old one is used up, and it
             * always demands the full flush. */
            CHECK(lease.epoch==epoch+1 && flush==TRUE && in_epoch==nasid-1);
            memset(seen,0,nasid); epoch=lease.epoch; in_epoch=0;
        } else CHECK(flush==FALSE);
        CHECK(lease.asid>0 && lease.asid<nasid && !seen[lease.asid]);
        seen[lease.asid]=1; ++in_epoch;
        CHECK(stock_asid_current(&pool,&lease));
    }
    free(seen);
    return 0;
}

int main(void)
{
    /* CPUID Fn8000_000A: EBX = NASID, EDX bit 6 = FlushByAsid. */
    const StockTlbCaps with=stock_tlb_caps(0x8000,1u<<6), without=stock_tlb_caps(8,~(1u<<6));
    CHECK(with.nasid==0x8000 && with.flush_by_asid && without.nasid==8 && !without.flush_by_asid);
    CHECK(stock_tlb_flush_command(&with)==3 && stock_tlb_flush_command(&without)==1);
    CHECK(stock_tlb_flush_command(NULL)==1);

    /* A request selects 03h only where it is reported, and never weakens a
     * pending flush-everything. */
    memset(vmcb,0,sizeof vmcb);
    stock_tlb_request(vmcb,&with);    CHECK(tlb()==3);
    stock_tlb_request(vmcb,&without); CHECK(tlb()==1);
    stock_tlb_request(vmcb,&with);    CHECK(tlb()==1);
    vmcb[StockVmcbTlbControl]=0;
    stock_tlb_request(vmcb,&without); CHECK(tlb()==1);

    /* Which edits narrow. A = accessed (20h), D = dirty (40h). */
    static const struct { UINT64 before, after; int narrows; } edit[]={
        {0x12345000|7, 0x12345000|5, 1},                 /* R/W cleared */
        {0x12345000|7, 0, 1},                            /* P cleared */
        {0x12345000|7, 0x12345000|6, 1},                 /* P cleared, rest kept */
        {0x12345000|5, 0x12345000|5|(1ull<<63), 1},      /* NX set */
        {0x12345000|7, 0x12345000|3, 1},                 /* U/S cleared */
        {0x12345000|7, 0x54321000|7, 1},                 /* frame changed */
        {0x00200000|0x87|(1ull<<63), 0x54321000|7, 1},   /* 2 MiB leaf replaced by a table */
        {0x12345000|7, 0x12345000|7|0x10, 1},            /* PCD: memory type index changed */
        {0x12345000|5, 0x12345000|7|(1ull<<63), 1},      /* RX -> RW+NX: execute removed */
        {0x12345000|7|(1ull<<63), 0x12345000|5, 1},      /* RW+NX -> RX: write removed */
        {0, 0x12345000|7, 0},                            /* not present -> present */
        {0x12345000|5, 0x12345000|7, 0},                 /* R/W granted */
        {0x12345000|5|(1ull<<63), 0x12345000|5, 0},      /* execute granted */
        {0x12345000|7, 0x12345000|7|0x60, 0},            /* accessed/dirty only */
    };
    for (unsigned i=0;i<sizeof edit/sizeof edit[0];++i) {
        CHECK(stock_npt_edit_narrows(edit[i].before,edit[i].after)==edit[i].narrows);
        /* The store itself: every narrowing edit leaves a flush request in
         * the VMCB, in both capability cases, before any VMRUN can happen. */
        for (unsigned c=0;c<2;++c) {
            volatile UINT64 slot=edit[i].before;
            vmcb[StockVmcbTlbControl]=0;
            BOOLEAN narrowed=stock_npt_store(vmcb,c?&with:&without,&slot,edit[i].after);
            CHECK(narrowed==edit[i].narrows);
            if (edit[i].narrows) CHECK(slot==edit[i].after && tlb()==(c?3:1));
        }
    }
    /* An accessed/dirty-only difference is not an edit: nothing is written
     * (the CPU's A/D bits survive) and nothing is requested. */
    { volatile UINT64 slot=0x12345000|7|0x60; vmcb[StockVmcbTlbControl]=0;
      CHECK(!stock_npt_store(vmcb,&with,&slot,0x12345000|7) && slot==(0x12345000|7|0x60) && tlb()==0); }
    /* A grant is flushed too (stricter than APM 15.16 requires). */
    { volatile UINT64 slot=0; vmcb[StockVmcbTlbControl]=0;
      CHECK(!stock_npt_store(vmcb,&with,&slot,0x12345000|7) && slot==(0x12345000|7) && tlb()==3); }

    /* Clean bits: changing the ASID clears bit 2 only, changing NP_ENABLE or
     * N_CR3 clears bit 4 only; TLB_CONTROL has no clean bit. */
    memset(vmcb,0,sizeof vmcb);
    { UINT32 all=0xffffffffu; memcpy(vmcb+StockVmcbClean,&all,4); }
    stock_vmcb_set_asid(vmcb,5);
    CHECK(asid()==5 && clean()==(0xffffffffu&~(1u<<2)) && tlb()==0);
    { UINT32 all=0xffffffffu; memcpy(vmcb+StockVmcbClean,&all,4); }
    stock_vmcb_set_nested(vmcb,1,0xabc000);
    { UINT64 np, ncr3; memcpy(&np,vmcb+StockVmcbNpEnable,8); memcpy(&ncr3,vmcb+StockVmcbNestedCr3,8);
      CHECK(np==1 && ncr3==0xabc000 && clean()==(0xffffffffu&~(1u<<4))); }

    /* ASID epochs. ASID 0 is the host: a pool needs NASID >= 2. */
    StockAsidPool pool; StockAsidLease lease={9,9}; BOOLEAN flush=7;
    CHECK(!stock_asid_pool_init(&pool,0) && !stock_asid_take(&pool,&lease,&flush));
    CHECK(lease.asid==9 && lease.epoch==9 && flush==7);
    CHECK(!stock_asid_pool_init(&pool,1) && !stock_vmcb_fresh_asid(vmcb,&pool,&lease));
    CHECK(!epochs(2,7) && !epochs(3,11) && !epochs(8,40) && !epochs(0x8000,0x8000*3u+5));

    /* A lease of an old epoch is stale; a fresh ASID on rollover requests
     * the full flush and clears clean bit 2. */
    CHECK(stock_asid_pool_init(&pool,3));
    StockAsidLease a, b, c;
    memset(vmcb,0,sizeof vmcb);
    { UINT32 all=0xffffffffu; memcpy(vmcb+StockVmcbClean,&all,4); }
    CHECK(stock_vmcb_fresh_asid(vmcb,&pool,&a) && a.asid==1 && asid()==1 && tlb()==0 && !(clean()&4));
    CHECK(stock_vmcb_fresh_asid(vmcb,&pool,&b) && b.asid==2 && asid()==2 && tlb()==0);
    CHECK(stock_asid_current(&pool,&a) && stock_asid_current(&pool,&b));
    CHECK(stock_vmcb_fresh_asid(vmcb,&pool,&c) && c.asid==1 && c.epoch==2 && asid()==1 && tlb()==1);
    CHECK(!stock_asid_current(&pool,&a) && !stock_asid_current(&pool,&b) && stock_asid_current(&pool,&c));
    { StockAsidLease forged={2,2}; CHECK(!stock_asid_current(&pool,&forged)); } /* not issued yet */

    puts("PASS: narrowing edits request 03h (FlushByAsid) or 01h, never weakened; clean bits 2 and 4; "
         "ASID never reused inside an epoch.");
    return 0;
}
