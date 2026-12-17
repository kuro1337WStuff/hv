/** @file Host control for the identity-mapping check the BSP runs on the
 * pages an AP will touch, over synthetic four-level tables. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_smp_host.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

typedef struct { uint64_t page[5][512]; } Tables; /* table n lives at PA (n+1) << 12 */
static uint64_t rd(void *ctx, uint64_t pa, unsigned i)
{ Tables *t=ctx; return (pa>>12)>=1 && (pa>>12)<=5 ? t->page[(pa>>12)-1][i] : 0; }

int main(void)
{
    static Tables t; const uint64_t nx=UINT64_C(1)<<63, cr3=0x1000, nxe=0x800, smep=1u<<20, smap=1u<<21;
    enum { R=StockHostRead, W=StockHostWrite, X=StockHostExec };
    /* PML4[0] -> PDPT; PDPT[0] -> PD; PDPT[3] = 1 GiB identity leaf (LAPIC region), NX.
     * PD[0] -> PT; PD[1] = 2 MiB identity leaf RW; PD[2] = 2 MiB leaf to the wrong frame. */
    /* Upper levels carry U/S = 1 so that the leaf alone decides user vs supervisor. */
    t.page[0][0]=0x2000|7; t.page[1][0]=0x3000|7; t.page[1][3]=UINT64_C(0xc0000000)|0x83|nx;
    t.page[2][0]=0x4000|7; t.page[2][1]=0x200000|0x83; t.page[2][2]=0x200000|0x83;
    t.page[3][0x9f]=0x9f000|3;            /* trampoline page: RWX */
    t.page[3][0x10]=0x10000|1;            /* read-only */
    t.page[3][0x11]=0x11000|3|nx;         /* data only */
    t.page[3][0x12]=0x13000|3;            /* present but not identity */
    t.page[3][0x14]=0x14000|7;            /* user page */
    CHECK(stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x9f000,W|X) && stock_smp_host_identity(rd,&t,cr3|0x18,0x20,nxe,0x9f123,R));
    CHECK(stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x10000,R) && stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x10000,X) &&
          !stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x10000,W));
    CHECK(stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x11000,W) && !stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x11000,X));
    CHECK(stock_smp_host_identity(rd,&t,cr3,0x20,0,0x11000,X));        /* NX ignored while EFER.NXE = 0 */
    CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x12000,R));     /* maps another frame */
    CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x13000,R));     /* not present */
    CHECK(stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x14000,W|X));    /* user page, no SMEP/SMAP */
    CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20|smep,nxe,0x14000,X) && stock_smp_host_identity(rd,&t,cr3,0x20|smep,nxe,0x14000,W));
    CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20|smap,nxe,0x14000,R));
    CHECK(stock_smp_host_identity(rd,&t,cr3,0x20|smep|smap,nxe,0x9f000,W|X)); /* supervisor leaf under user tables */
    t.page[2][0]&=~4ull; CHECK(stock_smp_host_identity(rd,&t,cr3,0x20|smep|smap,nxe,0x14000,W|X)); t.page[2][0]|=4; /* U/S is the AND of all levels */
    CHECK(stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x234567,W|X));   /* 2 MiB leaf */
    CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x434567,R));    /* 2 MiB leaf, wrong frame */
    CHECK(stock_smp_host_identity(rd,&t,cr3,0x20,nxe,UINT64_C(0xfee00000),W) &&   /* 1 GiB leaf: LAPIC page */
          !stock_smp_host_identity(rd,&t,cr3,0x20,nxe,UINT64_C(0xfee00000),X));
    CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,UINT64_C(0x40000000),R));   /* PDPT slot empty */
    CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20|(1u<<12),nxe,0x9f000,R));       /* LA57: not walked */
    CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,UINT64_C(1)<<47,R));
    t.page[0][0]|=0x80; CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x9f000,R)); t.page[0][0]&=~0x80ull;
    t.page[1][0]&=~2ull; CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x9f000,W) &&
                               stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x9f000,X)); t.page[1][0]|=2;
    t.page[0][0]|=nx; CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x9f000,X)); t.page[0][0]&=~nx;
    /* Ranges: every page must pass; empty and wrapping ranges refuse. */
    t.page[3][0xa0]=0xa0000|3;
    CHECK(stock_smp_host_range(rd,&t,cr3,0x20,nxe,0x9f800,0x1000,W) && !stock_smp_host_range(rd,&t,cr3,0x20,nxe,0x9f800,0x1801,W));
    CHECK(stock_smp_host_range(rd,&t,cr3,0x20,nxe,0x200000,0x200000,W|X) && !stock_smp_host_range(rd,&t,cr3,0x20,nxe,0x200000,0x200001,W));
    CHECK(!stock_smp_host_range(rd,&t,cr3,0x20,nxe,0x9f000,0,R) && !stock_smp_host_range(rd,&t,cr3,0x20,nxe,~UINT64_C(0)-4,16,R));
    CHECK(stock_smp_x2apic_icr(STOCK_SMP_ICR_SIPI(0x9f),6)==UINT64_C(0x000000060000469f) && STOCK_SMP_ICR_INIT==0x4500);
    puts("stock SMP host mapping check: identity, write, NX/NXE, SMEP/SMAP, 2 MiB and 1 GiB leaves, ranges; ICR encodings: PASS");
    return 0;
}
