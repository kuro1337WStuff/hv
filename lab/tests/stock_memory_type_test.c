/* Host test of firmware/stock_memory_type.h: which pages count as writeback
 * by MTRR (fixed, variable, default type) and by PAT, over synthetic MTRRs and
 * four-level tables. AMD APM vol. 2 (24593 Rev. 3.46) physical pp. 682, 688-695.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_memory_type_test.c */
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_INPLACE 1
#define HV_IP_IOMMU 1 /* for stock_memory_writable() */
#include "../../firmware/stock_memory_type.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"FAIL: line %d: %s\n",__LINE__,#e); return 1; } } while (0)
#define PAT_RESET 0x0007040600070406ull
enum { Pwt=1<<3, Pcd=1<<4, PatSmall=1<<7, PatLarge=1<<12, Large=1<<7 };

/* Tables at 1000h (PML4), 2000h (PDPT), 3000h (PD of 0-1 GiB), 4000h (PT of
 * 0-2 MiB). 1-2 GiB is one leaf, the rest of the first GiB 2 MiB leaves. */
static UINT64 table[4][512];
static unsigned wild; /* reads outside the tables */
static uint64_t rd(void *ctx, uint64_t pa, unsigned index)
{
    (void)ctx;
    if (pa<0x1000 || pa>0x4000) { ++wild; return 0; }
    return table[(pa>>12)-1][index];
}
static StockMtrr mtrr;
static StockMemoryView view;
static StockMemoryRefusal bad;

/* All WB: fixed ranges, one variable range over 0-4 GiB, default UC. */
static void machine(void)
{
    memset(table,0,sizeof table);
    table[0][0]=0x2000|7; table[1][0]=0x3000|7; table[1][1]=0x40000000|Large|3; table[2][0]=0x4000|7;
    for (UINT64 i=1;i<512;++i) table[2][i]=(i<<21)|Large|3;
    for (UINT64 i=0;i<512;++i) table[3][i]=(i<<12)|3;
    memset(&mtrr,0,sizeof mtrr);
    mtrr.enabled=mtrr.fixed_enabled=TRUE; mtrr.phys_bits=48; mtrr.count=8;
    mtrr.base[0]=StockMtrrWb; mtrr.mask[0]=0x0000ffff00000800ull;
    for (unsigned i=0;i<11;++i) mtrr.fixed[i]=0x0606060606060606ull;
    memset(&view,0,sizeof view);
    view.read=rd; view.mtrr=&mtrr; view.pat=PAT_RESET; view.cr3=0x1000; view.cr4=0x20; view.table_limit=0x5000;
}
static int judge(UINT64 pa, UINT32 pages, UINT8 walked)
{
    const StockMemorySpan span[]={{"FIRST",0x200000,1,0},{"SECOND",pa,pages,walked}};
    memset(&bad,0,sizeof bad);
    return stock_memory_wb(&view,span,2,&bad);
}
#define REFUSED(at,m,p) (bad.name && !strcmp(bad.name,"SECOND") && bad.pa==(at) && bad.mtrr==(m) && bad.pat==(p))

static int by_mtrr(void)
{
    /* Fixed ranges: 64, 16 and 4 KiB each; only the changed one is refused. */
    machine(); CHECK(judge(0x10000,2,0) && judge(0x80000,8,0) && judge(0xff000,1,0));
    mtrr.fixed[0]=0x0606060606060006ull; CHECK(!judge(0xf000,2,0) && REFUSED(0x10000,StockMtrrUc,6) && judge(0x20000,1,0));
    machine(); mtrr.fixed[2]=0; CHECK(!judge(0x9f000,2,0) && REFUSED(0xa0000,StockMtrrUc,6));
    machine(); mtrr.fixed[10]=0x0506060606060606ull; CHECK(!judge(0xfe000,2,0) && REFUSED(0xff000,StockMtrrWp,6));
    /* RdMem and WrMem (bits 4:3) are not the type. */
    machine(); mtrr.fixed[0]=0x1e1e1e1e1e1e1e1eull; CHECK(judge(0x10000,1,0));
    /* Variable ranges: a UC, WC, WT or WP page inside the WB range. */
    static const struct { UINT8 type, effective; } inside[]={
        {StockMtrrUc,StockMtrrUc},{StockMtrrWc,StockMtrrMixed},{StockMtrrWt,StockMtrrWt},{StockMtrrWp,StockMtrrMixed}};
    for (unsigned i=0;i<4;++i) {
        machine(); mtrr.base[3]=0x12345000|inside[i].type; mtrr.mask[3]=0x0000fffffffff800ull;
        CHECK(!judge(0x12340000,8,0) && REFUSED(0x12345000,inside[i].effective,6));
        CHECK(judge(0x12340000,5,0) && judge(0x12346000,2,0));
        mtrr.mask[3]&=~0x800ull; CHECK(judge(0x12340000,8,0)); /* V = 0: no range */
    }
    /* Default type: what no range covers, and MTRRs switched off. */
    machine(); mtrr.mask[0]=0; CHECK(!judge(0x300000,1,0) && !strcmp(bad.name,"FIRST") && bad.mtrr==StockMtrrUc);
    mtrr.default_type=StockMtrrWb; CHECK(judge(0x300000,1,0));
    mtrr.enabled=FALSE; CHECK(!judge(0x300000,1,0) && bad.mtrr==StockMtrrUc);
    return 0;
}

static int by_pat(void)
{
    /* The three index bits, at each leaf size. Reset PAT: only PA0 and PA4 are WB. */
    static const UINT8 type[8]={6,4,7,0,6,4,7,0};
    const struct { UINT64 pa; UINT64 *entry; UINT64 pat; } leaf[]={
        {0x5000,&table[3][5],PatSmall},{0x600000,&table[2][3],PatLarge},{0x40003000,&table[1][1],PatLarge}};
    for (unsigned l=0;l<3;++l) for (unsigned n=0;n<8;++n) {
        machine(); *leaf[l].entry|=(n&1 ? Pwt : 0)|(n&2 ? Pcd : 0)|(n&4 ? leaf[l].pat : 0);
        CHECK(judge(leaf[l].pa,1,0)==(type[n]==6));
        if (type[n]!=6) CHECK(REFUSED(leaf[l].pa,StockMtrrWb,type[n]));
        /* Each field of the register is the one that counts for its index. */
        view.pat=0x0606060606060606ull; CHECK(judge(leaf[l].pa,1,0));
        view.pat&=~(0xffull<<(8*n)); if (n) CHECK(!judge(leaf[l].pa,1,0) && REFUSED(leaf[l].pa,StockMtrrWb,0));
    }
    /* A leaf PCD or PWT counts, one of an upper level is the next table's. */
    machine(); table[0][0]|=Pcd; table[1][0]|=Pwt; CHECK(judge(0x600000,1,0));
    /* Nested tables are walked with PA0, whatever L1's leaf selects. */
    machine(); view.pat=0x0007040600070404ull; table[2][3]|=PatLarge; table[2][1]|=PatLarge;
    CHECK(judge(0x600000,1,0) && !judge(0x600000,1,1) && REFUSED(0x600000,StockMtrrWb,StockMtrrWt));
    machine(); CHECK(judge(0x600000,1,1));
    table[2][3]|=Pwt; CHECK(!judge(0x600000,1,1) && REFUSED(0x600000,StockMtrrWb,StockMtrrWt));
    return 0;
}

/* A page L1 does not map to itself has no type it could be judged by. */
static int unmapped(void)
{
    machine(); table[3][5]=0; CHECK(!judge(0x5000,1,0) && REFUSED(0x5000,StockMtrrWb,0xff));
    machine(); table[3][5]=0x6000|3; CHECK(!judge(0x5000,1,0) && REFUSED(0x5000,StockMtrrWb,0xff));
    machine(); table[1][1]=0x80000000ull|Large|3; CHECK(!judge(0x40003000,1,0) && REFUSED(0x40003000,StockMtrrWb,0xff));
    machine(); CHECK(!judge(0x80000000ull,1,0) && bad.pat==0xff);
    machine(); view.table_limit=0x4000; CHECK(judge(0x600000,1,0) && !judge(0x5000,1,0) && bad.pat==0xff); /* table not readable */
    machine(); view.cr4|=1u<<12; CHECK(!judge(0x600000,1,0) && bad.pat==0xff); /* five levels: not walked */
    CHECK(!wild);
    return 0;
}

/* Read-only at one level is enough (pp. 626, 627), at each leaf size. */
static int by_rights(void)
{
    const struct { UINT64 pa, *entry[4]; } way[]={
        {0x5000,{&table[0][0],&table[1][0],&table[2][0],&table[3][5]}},
        {0x600000,{&table[0][0],&table[1][0],&table[2][3],0}},{0x40003000,{&table[0][0],&table[1][1],0,0}}};
    for (unsigned w=0;w<3;++w) {
        machine(); CHECK(stock_memory_writable(&view,way[w].pa));
        for (unsigned n=0;n<4 && way[w].entry[n];++n) {
            machine(); *way[w].entry[n]&=~2ull; CHECK(!stock_memory_writable(&view,way[w].pa));
            CHECK(stock_memory_pat_index(&view,way[w].pa)==0); /* it can be read all the same */
        }
    }
    machine(); table[3][5]&=~2ull; CHECK(stock_memory_writable(&view,0x4000) && stock_memory_writable(&view,0x6000));
    machine(); table[3][5]=0; CHECK(!stock_memory_writable(&view,0x5000));
    machine(); table[3][5]=0x6000|3; CHECK(!stock_memory_writable(&view,0x5000));
    machine(); view.cr4|=1u<<12; CHECK(!stock_memory_writable(&view,0x600000));
    CHECK(!wild);
    return 0;
}

int main(void)
{
    if (by_mtrr() || by_pat() || unmapped() || by_rights()) return 1;
    puts("stock memory type: PASS (writeback by fixed, variable and default MTRR type and by PAT at each leaf size; nested tables by PA0; first other page named; writable only by all levels)");
    return 0;
}
