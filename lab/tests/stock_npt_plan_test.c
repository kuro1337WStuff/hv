/* Host test of firmware/stock_npt_plan.h: MTRR types, leaf-size policy
 * (1 GiB / 2 MiB / 4 KiB), ownership and private frames, the table builder,
 * the software walk and the whole-span copy check.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_npt_plan_test.c
 */
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/stock_npt_plan.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
#define KIB 0x400ull
#define MIB 0x100000ull
#define GIB 0x40000000ull

/* Host memory model: RAM frames start at 4 GiB (1 GiB aligned).
 * MTRRs, 48 physical bits, default UC:
 *   0: WB [4 GiB, 8 GiB)          1: UC [6 GiB + 3 MiB, 6 GiB + 4 MiB)
 *   2: WC [7 GiB, 7 GiB + 4 KiB)  (WC over WB: undefined combination)
 * Fixed ranges: WB below 512 KiB, UC in [640 KiB, 768 KiB), WP ROM above. */
static StockMtrr mtrr;
static void mtrr_range(unsigned n, UINT64 base, UINT64 bytes, UINT8 type)
{
    mtrr.base[n]=base|type;
    mtrr.mask[n]=(~(bytes-1)&0x0000fffffffff000ull)|0x800;
}
static void mtrr_model(void)
{
    memset(&mtrr,0,sizeof mtrr);
    mtrr.enabled=TRUE; mtrr.fixed_enabled=TRUE; mtrr.default_type=StockMtrrUc; mtrr.phys_bits=48;
    mtrr.count=8; /* five of them left invalid (V = 0) */
    mtrr_range(0,4*GIB,4*GIB,StockMtrrWb);
    mtrr_range(1,6*GIB+3*MIB,MIB,StockMtrrUc);
    mtrr_range(2,7*GIB,4*KIB,StockMtrrWc);
    mtrr.fixed[0]=0x0606060606060606ull;                      /* 0 - 512 KiB WB */
    mtrr.fixed[1]=0x0606060606060606ull;                      /* 512 - 640 KiB WB */
    mtrr.fixed[2]=0;                                          /* 640 - 768 KiB UC */
    for (unsigned i=3;i<11;++i) mtrr.fixed[i]=0x0505050505050505ull; /* ROM WP */
}

/* Guest view. Host frame of guest page g in RAM extents: 4 GiB + g.
 *   A  [0, 640 KiB)            RAM
 *   H  [640 KiB, 1 MiB)        RAM, lazy (legacy hole, mapped on first touch)
 *   B  [1 MiB, 3 GiB - 2 MiB)  RAM, except one frame the hypervisor keeps:
 *   B1 [1 MiB, P)   B2 [P + 4 KiB, 3 GiB - 3 MiB)  with P = 1 GiB + 6 MiB
 *   C  [3 GiB - 3 MiB, 3 GiB)  RAM of a second owner (host frames contiguous)
 *   R  [4 GiB - 2 MiB, 4 GiB)  ROM: read-only, executable, host frames 16 GiB..
 *   device aperture [3 GiB, 3 GiB + 1 GiB - 2 MiB) */
#define PRIV_GPA (GIB+6*MIB)
static StockNptExtent extent[]={
    {0,640*KIB,4*GIB,1,1,0,0},
    {640*KIB,384*KIB,4*GIB+640*KIB,1,1,1,0},
    {MIB,PRIV_GPA-MIB,4*GIB+MIB,1,1,0,0},
    {PRIV_GPA+4*KIB,3*GIB-3*MIB-PRIV_GPA-4*KIB,4*GIB+PRIV_GPA+4*KIB,1,1,0,0},
    {3*GIB-3*MIB,3*MIB,7*GIB-3*MIB,1,1,0,0},
    {4*GIB-2*MIB,2*MIB,16*GIB,0,1,0,1},
};
static StockNptRange priv[]={{4*GIB+PRIV_GPA,4*KIB},{32*GIB,16*MIB}};
static StockNptRange device[]={{3*GIB,GIB-2*MIB}};
static StockNptView view={extent,6,priv,2,device,1,&mtrr,TRUE,30};

/* Independent oracle: the extent index and host frame of one guest page. */
static int oracle(UINT64 gpa, UINT64 *hpa)
{
    for (int i=0;i<6;++i)
        if (gpa>=extent[i].gpa && gpa<extent[i].gpa+extent[i].bytes) {
            *hpa=extent[i].hpa+(gpa-extent[i].gpa);
            return i;
        }
    return -1;
}

static _Alignas(4096) UINT64 pages[64][512];
static StockNptPool pool;
static unsigned leaves[31];
static UINT64 mapped_pages;

/* Walk every entry of the built table and hold each leaf to the rules,
 * using the oracle and a per-4 KiB MTRR scan, not the planner. */
static int audit(const UINT64 *table, unsigned shift, UINT64 prefix)
{
    for (unsigned i=0;i<512;++i) {
        const UINT64 entry=table[i], gpa=prefix|((UINT64)i<<shift);
        if (!(entry&1)) { CHECK(entry==0); continue; }
        if (shift>12 && !(entry&0x80)) {
            const UINT64 *next=stock_npt_pool_at(&pool,entry&STOCK_NPT_FRAME);
            CHECK(shift>12 && (entry&0xfff)==7 && next);
            CHECK(!audit(next,shift-9,gpa));
            continue;
        }
        CHECK(shift==12 || shift==21 || shift==30);
        const UINT64 bytes=1ull<<shift, frame=entry&STOCK_NPT_FRAME;
        UINT64 first; const int owner=oracle(gpa,&first);
        CHECK(owner>=0 && frame==first && !(frame&(bytes-1)) && !extent[owner].lazy);
        const UINT8 type=stock_mtrr_type(&mtrr,frame);
        for (UINT64 offset=0;offset<bytes;offset+=4*KIB) {
            UINT64 hpa;
            /* one owner, one-to-one frames, one memory type, never private */
            CHECK(oracle(gpa+offset,&hpa)==owner && hpa==frame+offset);
            CHECK(shift==12 || stock_mtrr_type(&mtrr,hpa)==type);
            for (unsigned p=0;p<view.privates;++p)
                CHECK(!(hpa>=view.priv[p].start && hpa<view.priv[p].start+view.priv[p].bytes));
        }
        CHECK((entry&0xfff&~0x80ull)==(extent[owner].write?7u:5u));
        CHECK(!!(entry&STOCK_NPT_NX)==(extent[owner].write!=0));
        ++leaves[shift]; mapped_pages+=bytes>>12;
    }
    return 0;
}
static UINT64 build(UINT64 gpa, UINT64 bytes, BOOLEAN *ok)
{
    UINT64 root;
    memset(pages,0,sizeof pages); memset(leaves,0,sizeof leaves); mapped_pages=0;
    pool.virt=&pages[0][0]; pool.phys=0x7000000000ull; pool.pages=64; pool.used=0;
    stock_npt_pool_take(&pool,&root);
    *ok=stock_npt_map(&view,&pool,root,gpa,bytes);
    return root;
}

int main(void)
{
    UINT64 hpa=0, root; BOOLEAN ok;
    mtrr_model();

    /* MTRR types. */
    CHECK(stock_mtrr_type(&mtrr,5*GIB)==StockMtrrWb && stock_mtrr_type(&mtrr,9*GIB)==StockMtrrUc);
    CHECK(stock_mtrr_type(&mtrr,6*GIB+3*MIB)==StockMtrrUc);          /* UC wins over WB */
    CHECK(stock_mtrr_type(&mtrr,6*GIB+4*MIB)==StockMtrrWb);
    CHECK(stock_mtrr_type(&mtrr,7*GIB)==StockMtrrMixed);             /* WC over WB: undefined */
    CHECK(stock_mtrr_type(&mtrr,0x7f000)==StockMtrrWb && stock_mtrr_type(&mtrr,0x9f000)==StockMtrrWb);
    CHECK(stock_mtrr_type(&mtrr,0xa0000)==StockMtrrUc && stock_mtrr_type(&mtrr,0xbf000)==StockMtrrUc);
    CHECK(stock_mtrr_type(&mtrr,0xc0000)==StockMtrrWp && stock_mtrr_type(&mtrr,0xff000)==StockMtrrWp);
    CHECK(stock_mtrr_type(&mtrr,0x100000)==StockMtrrUc);             /* above the fixed ranges: default */
    mtrr_range(3,6*GIB,GIB,StockMtrrWt);
    CHECK(stock_mtrr_type(&mtrr,6*GIB+8*MIB)==StockMtrrWt);          /* WT with WB gives WT */
    mtrr.base[3]=mtrr.mask[3]=0;
    { StockMtrr m=mtrr; m.enabled=FALSE; CHECK(stock_mtrr_type(&m,5*GIB)==StockMtrrUc); }
    { StockMtrr m=mtrr; m.tom2=12*GIB;                               /* [4 GiB, TOM2) defaults to WB */
      CHECK(stock_mtrr_type(&m,9*GIB)==StockMtrrWb && stock_mtrr_type(&m,12*GIB)==StockMtrrUc);
      CHECK(stock_mtrr_uniform(&m,8*GIB,GIB) && !stock_mtrr_uniform(&m,12*GIB-8*MIB,16*MIB)); }
    CHECK(stock_mtrr_uniform(&mtrr,4*GIB,GIB) && stock_mtrr_uniform(&mtrr,5*GIB,2*MIB));
    CHECK(!stock_mtrr_uniform(&mtrr,6*GIB,GIB));                     /* holds the UC megabyte */
    CHECK(!stock_mtrr_uniform(&mtrr,6*GIB+2*MIB,2*MIB) && stock_mtrr_uniform(&mtrr,6*GIB+4*MIB,2*MIB));
    CHECK(!stock_mtrr_uniform(&mtrr,7*GIB,2*MIB));                   /* one frame of undefined type */
    CHECK(!stock_mtrr_uniform(&mtrr,7*GIB,4*KIB));                   /* undefined is never "uniform" */
    CHECK(!stock_mtrr_uniform(&mtrr,0,2*MIB) && stock_mtrr_uniform(&mtrr,0,512*KIB));
    CHECK(stock_mtrr_uniform(&mtrr,8*GIB,GIB));                      /* all-UC space is not split */

    CHECK(stock_npt_view_ok(&view));

    /* Leaf-size policy, address by address. */
    CHECK(stock_npt_leaf_shift(&view,0x5000,&hpa)==12 && hpa==4*GIB+0x5000);   /* shares 2 MiB with the hole */
    CHECK(stock_npt_leaf_shift(&view,0xa0000,&hpa)==12);                       /* lazy: 4 KiB only */
    CHECK(stock_npt_leaf_shift(&view,2*MIB,&hpa)==21 && hpa==4*GIB+2*MIB);     /* gig 0 holds A, H, B1 */
    CHECK(stock_npt_leaf_shift(&view,GIB+4*MIB,&hpa)==21);                     /* gig 1 holds the private frame */
    CHECK(stock_npt_leaf_shift(&view,PRIV_GPA+4*KIB,&hpa)==12);                /* its 2 MiB block is split */
    CHECK(stock_npt_leaf_shift(&view,PRIV_GPA,&hpa)==0);                       /* and the frame itself: nothing */
    CHECK(stock_npt_leaf_shift(&view,2*GIB+2*MIB,&hpa)==12);                   /* UC megabyte inside WB */
    CHECK(stock_npt_leaf_shift(&view,2*GIB+4*MIB,&hpa)==21);
    CHECK(stock_npt_leaf_shift(&view,3*GIB-4*MIB,&hpa)==12);                   /* block shared by two owners */
    CHECK(stock_npt_leaf_shift(&view,3*GIB-3*MIB,&hpa)==12 && hpa==7*GIB-3*MIB);
    CHECK(stock_npt_leaf_shift(&view,3*GIB-2*MIB,&hpa)==21 && hpa==7*GIB-2*MIB); /* block of one owner */
    CHECK(stock_npt_leaf_shift(&view,3*GIB,&hpa)==0);                          /* device: never mapped */
    CHECK(stock_npt_leaf_shift(&view,4*GIB-2*MIB,&hpa)==21 && hpa==16*GIB);    /* ROM, all UC, not split */
    CHECK(stock_npt_leaf_shift(&view,5*GIB,&hpa)==0);                          /* unbacked */
    CHECK(!stock_npt_leaf_allowed(&view,2*MIB,13,&hpa) && !stock_npt_leaf_allowed(&view,2*MIB,39,&hpa));

    /* 1 GiB: needs Page1GB, the cap, one extent, 1 GiB host alignment and
     * one MTRR type. Clean view: 4 GiB of one owner on WB frames. */
    { static StockNptExtent big[]={{0,4*GIB,4*GIB,1,1,0,0}};
      StockNptView v={big,1,priv+1,1,NULL,0,&mtrr,TRUE,30}; /* priv[0] lies inside this extent */
      CHECK(stock_npt_view_ok(&v));
      CHECK(stock_npt_leaf_shift(&v,GIB+5*MIB,&hpa)==30 && hpa==5*GIB);
      CHECK(stock_npt_leaf_shift(&v,2*GIB,&hpa)==21);            /* UC megabyte in that gigabyte */
      CHECK(stock_npt_leaf_shift(&v,3*GIB,&hpa)==12);            /* frame of undefined type in its block */
      CHECK(stock_npt_leaf_shift(&v,3*GIB+2*MIB,&hpa)==21);
      v.page1g=FALSE; CHECK(stock_npt_leaf_shift(&v,GIB,&hpa)==21);
      v.page1g=TRUE; v.max_shift=21; CHECK(stock_npt_leaf_shift(&v,GIB,&hpa)==21);
      v.max_shift=12; CHECK(stock_npt_leaf_shift(&v,GIB,&hpa)==12);
      v.max_shift=30; big[0].hpa=4*GIB+2*MIB;                    /* host frames only 2 MiB aligned */
      CHECK(stock_npt_leaf_shift(&v,GIB,&hpa)==21 && hpa==5*GIB+2*MIB);
      big[0].hpa=4*GIB+4*KIB;                                    /* nor 2 MiB aligned */
      CHECK(stock_npt_leaf_shift(&v,GIB,&hpa)==12);
      big[0].hpa=4*GIB;
      /* A private frame inside the extent (a view stock_npt_view_ok refuses)
       * still gets no leaf of any size. */
      StockNptRange inside[]={{5*GIB+3*MIB,4*KIB}};
      v.priv=inside; v.privates=1;
      CHECK(!stock_npt_view_ok(&v));
      CHECK(stock_npt_leaf_shift(&v,GIB+3*MIB,&hpa)==0 && stock_npt_leaf_shift(&v,GIB+3*MIB+4*KIB,&hpa)==12);
      CHECK(stock_npt_leaf_shift(&v,GIB+4*MIB,&hpa)==21 && stock_npt_kind(&v,GIB+3*MIB+0x10)==StockGpaPrivate);
      CHECK(!stock_npt_span_allowed(&v,GIB+3*MIB-8,16,FALSE,&hpa)); /* a copy running into it is refused */
      CHECK(stock_npt_span_allowed(&v,GIB+3*MIB-16,16,FALSE,&hpa) && hpa==5*GIB+3*MIB-16); }

    /* Builder over the whole 4 GiB of the first view. */
    root=build(0,4*GIB,&ok);
    CHECK(ok && !audit(stock_npt_pool_at(&pool,root),39,0));
    /* 4 KiB: low 2 MiB without the hole (160 + 256), the private block (511),
     * the UC megabyte's block (512), the block two owners share (512).
     * 2 MiB: every other RAM block, and the ROM. */
    CHECK(leaves[12]==160+256+511+512+512 && leaves[30]==0);
    CHECK(leaves[21]==3*GIB/(2*MIB)-4+1);
    CHECK(mapped_pages==(3*GIB+2*MIB)/(4*KIB)-96-1);
    CHECK(pool.used==1+1+4+4);                                      /* PML4, PDPT, 4 PD, 4 PT */
    /* Private frame, hole, device and unbacked space are not present. */
    CHECK(!stock_npt_lookup(&pool,root,PRIV_GPA,48).rights.present);
    CHECK(!stock_npt_lookup(&pool,root,0xa0000,48).rights.present);
    CHECK(!stock_npt_lookup(&pool,root,3*GIB+MIB,48).rights.present);
    CHECK(stock_npt_lookup(&pool,root,3*GIB+MIB,48).rights.walked);

    /* A request for exactly one 2 MiB block of mixed type is split. */
    root=build(2*GIB+2*MIB,2*MIB,&ok);
    CHECK(ok && !audit(stock_npt_pool_at(&pool,root),39,0) && leaves[12]==512 && leaves[21]==0);
    /* A request smaller than the leaf the policy would allow is not rounded up. */
    root=build(GIB+16*MIB,4*KIB,&ok);
    CHECK(ok && !audit(stock_npt_pool_at(&pool,root),39,0) && leaves[12]==1 && mapped_pages==1);
    /* Uniform gigabytes of one owner get 1 GiB leaves. The oracle reads
     * extent[], so slot 0 becomes the whole range for this case. */
    { StockNptExtent keep=extent[0];
      extent[0].gpa=0; extent[0].bytes=4*GIB; extent[0].hpa=4*GIB;
      StockNptView saved=view; view.extents=1; view.devices=0; view.privates=0;
      root=build(0,4*GIB,&ok);
      CHECK(ok && !audit(stock_npt_pool_at(&pool,root),39,0));
      CHECK(leaves[30]==2 && leaves[21]==2*512-2 && leaves[12]==2*512 && pool.used==1+1+2+2);
      StockNptLookup l=stock_npt_lookup(&pool,root,GIB+0x123456,48);
      CHECK(l.shift==30 && l.frame==5*GIB+0x123000 && l.rights.present && l.rights.write &&
            l.rights.user && !l.rights.exec && !l.rights.reserved);
      view=saved; extent[0]=keep; }
    /* A pool that runs out fails the build instead of leaving a hole silently. */
    memset(pages,0,sizeof pages); pool.pages=3; pool.used=0; stock_npt_pool_take(&pool,&root);
    CHECK(!stock_npt_map(&view,&pool,root,0,4*GIB));
    CHECK(!stock_npt_map(&view,&pool,root,0x800,4*KIB) && !stock_npt_map(&view,&pool,root,0,0));

    /* Software walk: rights, frame, reserved bits, foreign table address. */
    root=build(0,4*GIB,&ok); CHECK(ok);
    { StockNptLookup l=stock_npt_lookup(&pool,root,0x7abc,48);
      CHECK(l.shift==12 && l.frame==4*GIB+0x7000 && l.rights.write && !l.rights.exec);
      l=stock_npt_lookup(&pool,root,4*GIB-MIB,48);
      CHECK(l.shift==21 && l.frame==16*GIB+MIB && !l.rights.write && l.rights.exec && l.rights.user);
      UINT64 *pml4=stock_npt_pool_at(&pool,root), *pdpt=stock_npt_pool_at(&pool,pml4[0]&STOCK_NPT_FRAME);
      UINT64 *pd=stock_npt_pool_at(&pool,pdpt[3]&STOCK_NPT_FRAME), saved;
      CHECK(pd && (pd[511]&0x80));
      saved=pd[511]; pd[511]|=1ull<<13;                       /* between PAT and the 2 MiB base */
      CHECK(stock_npt_lookup(&pool,root,4*GIB-MIB,48).rights.reserved);
      pd[511]=saved|(1ull<<50);                               /* above 48 physical bits */
      CHECK(stock_npt_lookup(&pool,root,4*GIB-MIB,48).rights.reserved);
      CHECK(!stock_npt_lookup(&pool,root,4*GIB-MIB,52).rights.reserved);
      pd[511]=saved&~4ull;                                    /* U/S = 0: no guest access */
      l=stock_npt_lookup(&pool,root,4*GIB-MIB,48);
      CHECK(l.rights.present && !l.rights.user && !stock_npt_grants(&l.rights,FALSE,FALSE));
      pd[511]=saved;
      saved=pml4[0]; pml4[0]|=0x80;                           /* PML4E bit 7 must be zero */
      CHECK(stock_npt_lookup(&pool,root,0x7000,48).rights.reserved);
      pml4[0]=saved;
      saved=pdpt[3]; pdpt[3]=0x123456000ull|7;                /* table outside the pool: not followed */
      l=stock_npt_lookup(&pool,root,4*GIB-MIB,48);
      CHECK(!l.rights.present && !stock_npt_grants(&l.rights,FALSE,FALSE));
      pdpt[3]=saved;
      CHECK(!stock_npt_lookup(&pool,0x123456000ull,0x7000,48).rights.walked);
      CHECK(!stock_npt_lookup(&pool,root,1ull<<48,48).rights.present); }

    /* Whole-span check for software copies. */
    CHECK(stock_npt_span_allowed(&view,0x1ff8,16,TRUE,&hpa) && hpa==4*GIB+0x1ff8);
    CHECK(!stock_npt_span_allowed(&view,640*KIB-8,16,FALSE,&hpa));     /* runs into the lazy hole */
    CHECK(!stock_npt_span_allowed(&view,0xa0000,8,FALSE,&hpa));
    CHECK(!stock_npt_span_allowed(&view,PRIV_GPA-8,16,FALSE,&hpa));    /* runs into the private frame */
    CHECK(!stock_npt_span_allowed(&view,PRIV_GPA,1,FALSE,&hpa));
    CHECK(stock_npt_span_allowed(&view,PRIV_GPA-8,8,TRUE,&hpa) && hpa==4*GIB+PRIV_GPA-8);
    CHECK(!stock_npt_span_allowed(&view,3*GIB-3*MIB-8,16,FALSE,&hpa)); /* crosses to another owner */
    CHECK(!stock_npt_span_allowed(&view,3*GIB-8,16,FALSE,&hpa));       /* runs off the end into a device */
    CHECK(stock_npt_span_allowed(&view,4*GIB-16,16,FALSE,&hpa) && hpa==16*GIB+2*MIB-16);
    CHECK(!stock_npt_span_allowed(&view,4*GIB-16,16,TRUE,&hpa));       /* ROM is never a store target */
    CHECK(!stock_npt_span_allowed(&view,4*GIB-16,17,FALSE,&hpa));
    CHECK(!stock_npt_span_allowed(&view,0x1000,0,FALSE,&hpa));
    CHECK(!stock_npt_span_allowed(&view,~0ull-4,16,FALSE,&hpa));
    CHECK(!stock_npt_span_allowed(&view,0x1000,~0ull,FALSE,&hpa));

    /* Host policy kind per page. */
    CHECK(stock_npt_kind(&view,0x1234)==StockGpaRam && stock_npt_kind(&view,0xa0000)==StockGpaRam);
    CHECK(stock_npt_kind(&view,PRIV_GPA)==StockGpaUnbacked);
    CHECK(stock_npt_kind(&view,3*GIB+5)==StockGpaDevice && stock_npt_kind(&view,5*GIB)==StockGpaUnbacked);

    /* Views that must be refused. */
    { StockNptView v=view; StockNptExtent e[2]={{0,2*MIB,4*GIB,1,1,0,0},{4*MIB,2*MIB,4*GIB+MIB,1,1,0,0}};
      v.extent=e; v.extents=2; v.devices=0;
      CHECK(!stock_npt_view_ok(&v));                          /* two guest pages on one host frame */
      e[1].hpa=6*GIB; CHECK(stock_npt_view_ok(&v));
      e[1].gpa=MIB; CHECK(!stock_npt_view_ok(&v));            /* overlapping guest ranges */
      e[1].gpa=4*MIB; e[1].hpa=32*GIB+MIB; CHECK(!stock_npt_view_ok(&v)); /* extent on private frames */
      e[1].hpa=6*GIB+0x800; CHECK(!stock_npt_view_ok(&v));
      e[1].hpa=6*GIB; e[1].bytes=0; CHECK(!stock_npt_view_ok(&v));
      e[1].bytes=2*MIB; v.device=device; v.devices=1; e[1].gpa=3*GIB; CHECK(!stock_npt_view_ok(&v));
      e[1].gpa=4*MIB; v.max_shift=22; CHECK(!stock_npt_view_ok(&v));
      v.max_shift=30; v.mtrr=NULL; CHECK(!stock_npt_view_ok(&v));
      StockMtrr many=mtrr; many.count=STOCK_MTRR_MAX_VARIABLE+1; v.mtrr=&many; CHECK(!stock_npt_view_ok(&v)); }

    puts("PASS: leaves 1 GiB/2 MiB/4 KiB split at MTRR-type and ownership boundaries; "
         "private frame never mapped; copy spans checked whole.");
    return 0;
}
