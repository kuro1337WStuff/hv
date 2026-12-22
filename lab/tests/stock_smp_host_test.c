/** @file Host control for the identity-mapping check the BSP runs on the
 * pages an AP will touch, over synthetic four-level tables. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_smp_host.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

/* Table n lives at PA (n+1) << 12. `limit` is where the reader's own
 * mapping ends: a read at or above it is the page fault the firmware would
 * take, counted in `wild`. `reads` counts every call. */
typedef struct { uint64_t page[5][512]; uint64_t limit; unsigned reads, wild; } Tables;
static uint64_t rd(void *ctx, uint64_t pa, unsigned i)
{
    Tables *t=ctx; ++t->reads;
    if (pa>=t->limit || t->limit-pa<0x1000) { ++t->wild; return ~UINT64_C(0); }
    return (pa>>12)>=1 && (pa>>12)<=5 ? t->page[(pa>>12)-1][i] : 0;
}
/* The checks below predate the table limit: every table of the fixture is
 * inside it, so the limit must not change any of their answers. */
#define stock_smp_host_identity(rd,t,cr3,cr4,efer,va,need) stock_smp_host_identity(rd,t,cr3,cr4,efer,(t)->limit,va,need)
#define stock_smp_host_range(rd,t,cr3,cr4,efer,base,bytes,need) stock_smp_host_range(rd,t,cr3,cr4,efer,(t)->limit,base,bytes,need)

int main(void)
{
    static Tables t; const uint64_t nx=UINT64_C(1)<<63, cr3=0x1000, nxe=0x800, smep=1u<<20, smap=1u<<21;
    enum { R=StockHostRead, W=StockHostWrite, X=StockHostExec };
    t.limit=0x6000;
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
    CHECK(!t.wild);
#undef stock_smp_host_identity
#undef stock_smp_host_range
    /* Table addresses are refused before they are read. The reader would
     * fault on any page not wholly below its limit, so `wild` must stay 0
     * and a refusal at level n costs exactly n reads. */
    t.reads=0;
    CHECK(!stock_smp_host_identity(rd,&t,0x6000,0x20,nxe,0x6000,0x9f000,R) && !t.reads);          /* CR3 at the limit */
    CHECK(!stock_smp_host_identity(rd,&t,UINT64_C(0x000ffffffffff000),0x20,nxe,0x6000,0x9f000,R) && !t.reads);
    CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0,0x9f000,R) &&
          !stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0xfff,0x9f000,R) &&
          !stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x1fff,0x9f000,R) && !t.reads);             /* page not wholly below */
    /* Limit 0x4000 excludes only the page table at 0x4000: a 4 KiB page
     * behind it refuses after three reads, the 2 MiB leaf in the page
     * directory at 0x3000 still answers. */
    CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x4000,0x9f000,R) && t.reads==3);
    CHECK(stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x4000,0x234567,W|X) && t.reads==6);
    CHECK(stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x5000,0x9f000,W|X) && t.reads==10);
    /* An entry that names a table beyond the limit, or beyond bit 47 where
     * the address is not even a canonical pointer, at each level. */
    { const uint64_t keep0=t.page[0][0], keep1=t.page[1][0], keep2=t.page[2][0];
      const uint64_t beyond[]={0x6000, UINT64_C(0x0000800000000000), UINT64_C(0x000ffffffffff000)};
      for (unsigned f=0;f<3;++f) {
          t.reads=0; t.page[0][0]=beyond[f]|7;
          CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x6000,0x9f000,R) && t.reads==1); t.page[0][0]=keep0;
          t.reads=0; t.page[1][0]=beyond[f]|7;
          CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x6000,0x9f000,R) && t.reads==2); t.page[1][0]=keep1;
          t.reads=0; t.page[2][0]=beyond[f]|7;
          CHECK(!stock_smp_host_identity(rd,&t,cr3,0x20,nxe,0x6000,0x9f000,R) && t.reads==3); t.page[2][0]=keep2;
      } }
    t.reads=0;
    CHECK(!stock_smp_host_range(rd,&t,cr3,0x20,nxe,0x4000,0x9f000,0x1000,W) &&
          stock_smp_host_range(rd,&t,cr3,0x20,nxe,0x6000,0x9f000,0x1000,W) && !t.wild);
    /* The limit is the lower of the reader's range and MAXPHYADDR. */
    CHECK(stock_smp_host_table_limit(40,UINT64_C(1)<<47)==UINT64_C(1)<<40 &&
          stock_smp_host_table_limit(48,UINT64_C(1)<<47)==UINT64_C(1)<<47 &&
          stock_smp_host_table_limit(52,UINT64_C(1)<<47)==UINT64_C(1)<<47 &&
          stock_smp_host_table_limit(64,UINT64_C(1)<<47)==UINT64_C(1)<<47 &&
          stock_smp_host_table_limit(0,UINT64_C(1)<<47)==1);
    CHECK(stock_smp_x2apic_icr(STOCK_SMP_ICR_SIPI(0x9f),6)==UINT64_C(0x000000060000469f) && STOCK_SMP_ICR_INIT==0x4500);
    puts("stock SMP host mapping check: identity, write, NX/NXE, SMEP/SMAP, 2 MiB and 1 GiB leaves, ranges; table addresses outside the readable range refused unread at each level; ICR encodings: PASS");
    return 0;
}
