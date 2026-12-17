/* Host contract test for firmware/nested_npt.h: NPT02 composed from
 * synthetic NPT12 (in fake guest RAM) and NPT01 (in fake host memory).
 * Permission intersection, every fault class, A/D discipline, private-frame
 * refusal, bindings and bounded-arena eviction. No VM or privileged code. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/nested_npt.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

/* Fake host-physical memory: 512 pages at HBASE.
 *   pages   0.. 63  NPT01 table pages (host-private)
 *   pages  64..127  other host-private pages (image, VMCBs, ...)
 *   pages 128..383  guest-hypervisor RAM: gpa1 0..0xFFFFF at a non-identity offset
 * Like identity-mapped firmware, `mem` can dereference any frame; only the
 * ownership predicate keeps private frames out. */
enum { HOST_PAGES=512, TABLE_PAGES=64, PRIVATE_END=128, RAM_PAGES=256, ARENA_MAX=16 };
#define HBASE 0x40000000ull
#define RAM_HPA (HBASE+(uint64_t)PRIVATE_END*4096)
#define PRIVATE_HPA (HBASE+(uint64_t)TABLE_PAGES*4096)
#define ARENA_HPA 0x7000000000ull
#define PAT_DEFAULT 0x0007040600070406ull

static _Alignas(4096) uint8_t hostmem[HOST_PAGES][4096];
static _Alignas(4096) uint64_t arena[NN_BINDINGS*ARENA_MAX*512];
static NestedNptPage meta[NN_BINDINGS*ARENA_MAX];
static unsigned next_table, next_guest_table, hide_table;
static NestedNpt npt;
static NestedNptEnv env;

static void *mem(void *ctx, uint64_t hpa, NestedNptMem kind)
{
    (void)ctx;
    if (hpa<HBASE || (hpa&0xfff) || (hpa-HBASE)>>12>=HOST_PAGES) return NULL;
    unsigned i=(unsigned)((hpa-HBASE)>>12);
    if (kind==NN_MEM_NPT01_TABLE && (i>=TABLE_PAGES || i==hide_table)) return NULL;
    return hostmem[i];
}
static int private_frame(void *ctx, uint64_t hpa)
{
    (void)ctx;
    return hpa<RAM_HPA || hpa>=RAM_HPA+(uint64_t)RAM_PAGES*4096;
}
static uint64_t *gq(uint64_t gpa1) { return (uint64_t *)(hostmem[PRIVATE_END+(gpa1>>12)]+(gpa1&0xfff)); }

/* NPT01: map one page (level 1) or large leaf (level 2) gpa1 -> hpa. */
static void map01(uint64_t gpa1, uint64_t hpa, uint64_t flags, unsigned leaf_level)
{
    uint64_t *t=(uint64_t *)hostmem[0];
    for (unsigned level=4;level>leaf_level;--level) {
        uint64_t *e=&t[(gpa1>>(12+9*(level-1)))&511];
        if (!(*e&1)) *e=(HBASE+(uint64_t)(next_table++)*4096)|7;
        t=(uint64_t *)hostmem[((*e&NN_ADDR)-HBASE)>>12];
    }
    t[(gpa1>>(12+9*(leaf_level-1)))&511]=hpa|flags|(leaf_level>1?NN_PS:0);
}
static uint64_t *pte01(uint64_t gpa1)
{
    uint64_t *t=(uint64_t *)hostmem[0];
    for (unsigned level=4;level>1;--level)
        t=(uint64_t *)hostmem[((t[(gpa1>>(12+9*(level-1)))&511]&NN_ADDR)-HBASE)>>12];
    return &t[(gpa1>>12)&511];
}
/* NPT12 in guest RAM: tables are taken from gpa1 0x80000 upward. */
static uint64_t *slot12(uint64_t root, uint64_t g, unsigned leaf_level)
{
    uint64_t *t=gq(root);
    for (unsigned level=4;level>leaf_level;--level) {
        uint64_t *e=&t[(g>>(12+9*(level-1)))&511];
        if (!(*e&1)) *e=(0x80000ull+(uint64_t)(next_guest_table++)*4096)|7;
        t=gq(*e&NN_ADDR);
    }
    return &t[(g>>(12+9*(leaf_level-1)))&511];
}
static void map12(uint64_t root, uint64_t g, uint64_t gpa1, uint64_t flags)
{
    *slot12(root,g,1)=gpa1|flags;
}
/* Independent walk of the composed table: the PTE of g or 0. */
static uint64_t walk02(unsigned b, uint64_t g)
{
    const NestedNptBinding *x=&npt.b[b];
    const uint64_t *t=x->tables;
    for (unsigned level=4;level>1;--level) {
        uint64_t e=t[(g>>(12+9*(level-1)))&511];
        if (!(e&1)) return 0;
        t=x->tables+(((e&NN_ADDR)-x->tables_hpa)>>12)*512;
    }
    return t[(g>>12)&511];
}

enum { ROOT_A=0x70000, ROOT_B=0x71000, ROOT_C=0x72000 };

/* Fresh world: guest RAM identity-offset mapped RW+X in NPT01, empty NPT12 roots. */
static void world(uint32_t arena_pages)
{
    memset(hostmem,0,sizeof(hostmem)); memset(arena,0xa5,sizeof(arena)); memset(meta,0xa5,sizeof(meta));
    next_table=1; next_guest_table=0; hide_table=HOST_PAGES;
    for (uint64_t gpa1=0;gpa1<(uint64_t)RAM_PAGES*4096;gpa1+=4096) map01(gpa1,RAM_HPA+gpa1,7,1);
    memset(&env,0,sizeof(env));
    env.mem=mem; env.private_frame=private_frame; env.npt01_root=HBASE;
    env.host_pat=PAT_DEFAULT; env.pat12=PAT_DEFAULT;
    env.guest_pa_bits=32; env.host_pa_bits=48; env.nxe12=1;
    nested_npt_init(&npt,arena,ARENA_HPA,meta,arena_pages);
}
#define F(g,info) nested_npt_fault(&npt,b,&env,(g),(info))
#define RD (4ull|(1ull<<32))
#define WR (6ull|(1ull<<32)|1)
#define EX (0x14ull|(1ull<<32))

static int test_intersection(void)
{
    /* Every combination of write/no-execute in each walk, for each access. */
    for (unsigned m=0;m<32;++m) for (unsigned a=0;a<3;++a) {
        const int w12=m&1, nx12=(m>>1)&1, w01=(m>>2)&1, nx01=(m>>3)&1, d12=(m>>4)&1;
        world(ARENA_MAX);
        unsigned b=nested_npt_bind(&npt,ROOT_A,1,0);
        nested_npt_take_flush(&npt,b);
        const uint64_t g=0x5000, gpa1=0x23000;
        map12(ROOT_A,g,gpa1,1|4|(w12?2:0)|(nx12?NN_NX:0)|(d12?NN_A|NN_D:0));
        *pte01(gpa1)=(RAM_HPA+gpa1)|1|4|(w01?2:0)|(nx01?NN_NX:0);
        const uint64_t info=a==0?RD:a==1?WR:EX;
        NestedNptFault f=F(g+0x123,info);
        if ((a==1 && !w12) || (a==2 && nx12)) {
            CHECK(f.status==NN_L1_DENIED && f.info1==((info&~1ull)|1) && !walk02(b,g));
            CHECK(d12 || (*slot12(ROOT_A,g,1)&(NN_A|NN_D))==0); /* a denied walk leaves no A/D */
            CHECK(!(*slot12(ROOT_A,g,2)&NN_A));
        } else if ((a==1 && !w01) || (a==2 && nx01)) {
            CHECK(f.status==NN_L0_DENIED && !f.info1 && !walk02(b,g));
            CHECK(d12 || (*slot12(ROOT_A,g,1)&(NN_A|NN_D))==0);
            CHECK(!(*slot12(ROOT_A,g,2)&NN_A));
        } else {
            CHECK(f.status==NN_FILLED && f.leaf==walk02(b,g) && f.gpa1==gpa1+0x123);
            CHECK((f.leaf&NN_ADDR)==RAM_HPA+gpa1);            /* frame from NPT01, not the guest's number */
            CHECK((f.leaf&(NN_P|NN_U))==(NN_P|NN_U));
            CHECK(!!(f.leaf&NN_W)==(w12 && w01 && (a==1 || d12))); /* W withheld until NPT12 D is set */
            CHECK(!!(f.leaf&NN_NX)==(nx12||nx01));
            CHECK(!(f.leaf&NN_W) || (w12 && w01));
            CHECK((*slot12(ROOT_A,g,1)&NN_A) && !!(*slot12(ROOT_A,g,1)&NN_D)==(a==1 || d12));
            CHECK((*slot12(ROOT_A,g,2)&NN_A) && (*slot12(ROOT_A,g,3)&NN_A) && (*slot12(ROOT_A,g,4)&NN_A));
            /* A later write upgrades only if both walks allow it. */
            NestedNptFault w=F(g,WR);
            if (!w12) CHECK(w.status==NN_L1_DENIED);
            else if (!w01) CHECK(w.status==NN_L0_DENIED);
            else if (a==1 || d12) CHECK(w.status==NN_SPURIOUS && w.leaf==f.leaf && npt.b[b].flush_pending);
            else CHECK(w.status==NN_FILLED && (w.leaf&NN_W) && (*slot12(ROOT_A,g,1)&NN_D) && npt.b[b].flush_pending);
            /* Whatever happened, the composed leaf never exceeds either walk. */
            uint64_t leaf=walk02(b,g);
            CHECK(leaf && (!(leaf&NN_W) || (w12 && w01)) && (!(nx12||nx01) || (leaf&NN_NX)));
        }
    }
    return 0;
}

static int test_fault_classes(void)
{
    unsigned b;
    NestedNptFault f;
    const uint64_t g=0x7fe5000;
    /* l1_denied: absent at each level, with the hardware stage bits passed on. */
    for (unsigned level=1;level<=4;++level) {
        world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
        map12(ROOT_A,g,0x23000,7);
        *slot12(ROOT_A,g,level)&=~1ull;
        f=F(g,6ull|(1ull<<33));
        CHECK(f.status==NN_L1_DENIED && f.info1==(6ull|(1ull<<33)) && !walk02(b,g));
    }
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    f=F(g,RD); CHECK(f.status==NN_L1_DENIED && f.info1==RD);               /* empty root */
    f=F(1ull<<48,RD); CHECK(f.status==NN_L1_DENIED && f.info1==RD);        /* beyond a 4-level walk */
    map12(ROOT_A,g,0x23000,3);                                              /* U/S = 0 */
    f=F(g,RD); CHECK(f.status==NN_L1_DENIED && f.info1==(RD|1));
    map12(ROOT_A,g,0x23000,7); *slot12(ROOT_A,g,3)&=~4ull;                  /* U/S = 0 on the path */
    f=F(g,RD); CHECK(f.status==NN_L1_DENIED && f.info1==(RD|1));
    *slot12(ROOT_A,g,3)|=4; *slot12(ROOT_A,g,2)&=~2ull;                     /* R/W = 0 on the path */
    f=F(g,WR); CHECK(f.status==NN_L1_DENIED && f.info1==WR);
    f=F(g,RD); CHECK(f.status==NN_FILLED && !(f.leaf&NN_W));

    /* l1_misconfiguration: reserved bits in the guest hypervisor's own entries. */
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    map12(ROOT_A,g,0x23000|(1ull<<32),7);                                   /* above its 32-bit PA width */
    f=F(g,WR); CHECK(f.status==NN_L1_MISCONFIG && f.info1==(WR|8) && !walk02(b,g));
    map12(ROOT_A,g,0x23000,7); *slot12(ROOT_A,g,4)|=NN_PS;                  /* PML4E.PS */
    f=F(g,RD); CHECK(f.status==NN_L1_MISCONFIG && f.info1==(RD|1|8));
    *slot12(ROOT_A,g,4)&=~NN_PS; *slot12(ROOT_A,g,3)|=NN_PS;                /* 1 GiB leaf without Page1GB */
    f=F(g,RD); CHECK(f.status==NN_L1_MISCONFIG);
    *slot12(ROOT_A,g,3)&=~NN_PS; *slot12(ROOT_A,g,2)=0x200000|7|NN_PS|(1ull<<13); /* 2 MiB leaf, reserved low bit */
    f=F(g,RD); CHECK(f.status==NN_L1_MISCONFIG);
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    env.nxe12=0; map12(ROOT_A,g,0x23000,7|NN_NX);                           /* NX without its EFER.NXE */
    f=F(g,RD); CHECK(f.status==NN_L1_MISCONFIG && f.info1==(RD|1|8) && !walk02(b,g));

    /* cache_miss then spurious; a 2 MiB NPT12 leaf composes 4 KiB leaves. */
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    map12(ROOT_A,g,0x23000,7);
    f=F(g,RD); CHECK(f.status==NN_FILLED && npt.fills==1 && !(f.leaf&NN_W));
    f=F(g,RD); CHECK(f.status==NN_SPURIOUS && npt.fills==1);
    f=F(g,EX); CHECK(f.status==NN_SPURIOUS);
    *slot12(ROOT_A,0x40000000,2)=0|7|NN_PS;                                 /* g 1 GiB.. -> gpa1 0..2 MiB */
    f=F(0x40000000+0x45678,WR);
    CHECK(f.status==NN_FILLED && f.gpa1==0x45678 && (f.leaf&NN_ADDR)==RAM_HPA+0x45000 && (f.leaf&NN_W));
    CHECK(walk02(b,0x40045000)==f.leaf && !walk02(b,0x40046000));
    CHECK((*slot12(ROOT_A,0x40000000,2)&(NN_A|NN_D))==(NN_A|NN_D));
    /* 2 MiB NPT01 leaf: the frame offset comes from the large leaf. */
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    map01(0x200000,HBASE,7,2);                        /* gpa1 2..4 MiB -> HBASE..HBASE+2 MiB */
    map12(ROOT_A,g,0x200000+(RAM_HPA-HBASE)+0x34000,7);
    f=F(g+0xabc,RD); CHECK(f.status==NN_FILLED && (f.leaf&NN_ADDR)==RAM_HPA+0x34000);
    map12(ROOT_A,g+0x1000,0x200000+0x5000,7);         /* same large leaf, but a host-private frame */
    f=F(g+0x1000,RD); CHECK(f.status==NN_L0_TERMINAL && !walk02(b,g+0x1000));

    /* l0_denied: NPT01 has no translation / no user access for what NPT12 names. */
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    map12(ROOT_A,g,0x23000,7); *pte01(0x23000)=0;
    f=F(g,RD); CHECK(f.status==NN_L0_DENIED && !f.info1 && !walk02(b,g));
    *pte01(0x23000)=(RAM_HPA+0x23000)|3;
    f=F(g,RD); CHECK(f.status==NN_L0_DENIED && !walk02(b,g));
    map12(ROOT_A,g,0x1234000,7);                                            /* gpa1 outside its RAM: unmapped in NPT01 */
    f=F(g,RD); CHECK(f.status==NN_L0_DENIED && !walk02(b,g));
    /* l0_terminal: reserved bit in NPT01, unavailable NPT01 table. */
    map12(ROOT_A,g,0x23000,7); *pte01(0x23000)=(RAM_HPA+0x23000)|7|(1ull<<50);
    f=F(g,RD); CHECK(f.status==NN_L0_TERMINAL && !walk02(b,g));
    *pte01(0x23000)=(RAM_HPA+0x23000)|7;
    hide_table=1; f=F(g,RD); CHECK(f.status==NN_L0_TERMINAL && !walk02(b,g)); hide_table=HOST_PAGES;
    f=F(g,RD); CHECK(f.status==NN_FILLED);

    /* Private frames: even if NPT01 (wrongly) maps one, nothing is composed. */
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    *pte01(0x24000)=PRIVATE_HPA|7;                                          /* host bug or attack surface */
    map12(ROOT_A,g,0x24000,7);
    f=F(g,RD); CHECK(f.status==NN_L0_TERMINAL && !f.info1 && !walk02(b,g) && npt.fills==0);
    f=F(g,WR); CHECK(f.status==NN_L0_TERMINAL && !walk02(b,g));
    *pte01(0x25000)=(HBASE+4096)|7;                                         /* an NPT01 table page */
    map12(ROOT_A,g,0x25000,7);
    f=F(g,RD); CHECK(f.status==NN_L0_TERMINAL && !walk02(b,g));
    /* An NPT12 *table* pointer into a private frame: never read as a table. */
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    *pte01(0x24000)=PRIVATE_HPA|7;
    ((uint64_t *)hostmem[TABLE_PAGES])[(g>>12)&511]=0x23000|7;              /* bait inside the private page */
    map12(ROOT_A,g,0x23000,7); *slot12(ROOT_A,g,2)=0x24000|7;
    f=F(g,RD); CHECK(f.status==NN_L0_TERMINAL && !walk02(b,g) && npt.fills==0);
    CHECK(((uint64_t *)hostmem[TABLE_PAGES])[(g>>12)&511]==(0x23000|7));    /* and never written (no A bit) */
    /* An nCR3_12 outside guest RAM. */
    b=nested_npt_bind(&npt,0x1234000,1,0);
    f=F(g,RD); CHECK(f.status==NN_L0_DENIED);

    /* A/D commit needs a writable NPT12 page; with A/D already set it does not. */
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    map12(ROOT_A,g,0x23000,7);
    uint64_t pt_gpa=*slot12(ROOT_A,g,2)&NN_ADDR;
    *pte01(pt_gpa)&=~2ull;                                                  /* its PT page is read-only in NPT01 */
    f=F(g,RD); CHECK(f.status==NN_L0_DENIED && !walk02(b,g));
    *slot12(ROOT_A,g,1)|=NN_A;
    f=F(g,RD); CHECK(f.status==NN_FILLED && !(f.leaf&NN_W));
    f=F(g,WR); CHECK(f.status==NN_L0_DENIED && !(walk02(b,g)&NN_W));        /* cannot set D: no write access */
    return 0;
}

static int test_cache_type(void)
{
    unsigned b; NestedNptFault f; const uint64_t g=0x9000;
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    map12(ROOT_A,g,0x23000,7|NN_PCD);                 /* its PAT index 2 = UC- over host WB */
    f=F(g,RD); CHECK(f.status==NN_FILLED && (f.leaf&(NN_PWT|NN_PCD|NN_PS))==NN_PCD);
    map12(ROOT_A,g+0x1000,0x24000,7|NN_PWT);          /* WT over host UC (index 3) -> UC */
    *pte01(0x24000)|=NN_PWT|NN_PCD;
    f=F(g+0x1000,RD); CHECK(f.status==NN_FILLED && (f.leaf&(NN_PWT|NN_PCD|NN_PS))==(NN_PWT|NN_PCD));
    map12(ROOT_A,g+0x2000,0x25000,7);                 /* WB over host WT -> WT, the host's index */
    *pte01(0x25000)|=NN_PWT;
    f=F(g+0x2000,RD); CHECK(f.status==NN_FILLED && (f.leaf&(NN_PWT|NN_PCD|NN_PS))==NN_PWT);
    env.host_pat=0x0606060606060606ull;               /* host PAT cannot express UC- or UC */
    map12(ROOT_A,g+0x3000,0x26000,7|NN_PCD);
    f=F(g+0x3000,RD); CHECK(f.status==NN_L0_TERMINAL && !walk02(b,g+0x3000));
    return 0;
}

static int test_arena(void)
{
    unsigned b; NestedNptFault f;
    CHECK(!nested_npt_init(&npt,arena,ARENA_HPA,meta,3) && !nested_npt_init(&npt,arena,ARENA_HPA+1,meta,8));
    /* Minimum arena: root + PDPT + PD + one PT. */
    world(4); b=nested_npt_bind(&npt,ROOT_A,1,0);
    const uint64_t resets0=npt.resets;
    CHECK(nested_npt_take_flush(&npt,b) && !nested_npt_take_flush(&npt,b));
    for (unsigned i=0;i<4;++i) map12(ROOT_A,0x1000+(uint64_t)i*0x200000,0x20000+i*4096,7);
    map12(ROOT_A,0x40001000,0x30000,7);
    f=F(0x1000,RD); CHECK(f.status==NN_FILLED && npt.evictions==0 && !npt.b[b].flush_pending);
    f=F(0x201000,RD);                                  /* second PT: the first is retired */
    CHECK(f.status==NN_FILLED && npt.evictions==1 && npt.resets==resets0 && npt.b[b].flush_pending);
    CHECK(!walk02(b,0x1000) && walk02(b,0x201000)==f.leaf);
    CHECK(nested_npt_take_flush(&npt,b));
    f=F(0x1000,RD); CHECK(f.status==NN_FILLED && npt.evictions==2 && !walk02(b,0x201000)); /* refault works */
    f=F(0x40001000,RD);                                /* other 1 GiB: PD takes the PT, no PT left -> reset */
    CHECK(f.status==NN_FILLED && npt.resets==resets0+1 && walk02(b,0x40001000)==f.leaf && !walk02(b,0x1000));
    CHECK(npt.b[b].valid && npt.b[b].flush_pending);
    /* FIFO order: root + PDPT + PD + five PTs fill eight pages; the sixth
     * PT retires the first, the seventh the second. */
    world(8); b=nested_npt_bind(&npt,ROOT_A,1,0);
    for (unsigned i=0;i<7;++i) map12(ROOT_A,0x1000+(uint64_t)i*0x200000,0x20000+i*4096,7);
    for (unsigned i=0;i<5;++i) CHECK(F(0x1000+(uint64_t)i*0x200000,RD).status==NN_FILLED);
    CHECK(npt.evictions==0);
    CHECK(F(0x1000+5ull*0x200000,RD).status==NN_FILLED && npt.evictions==1);
    CHECK(!walk02(b,0x1000));
    for (unsigned i=1;i<6;++i) CHECK(walk02(b,0x1000+(uint64_t)i*0x200000));
    CHECK(F(0x1000+6ull*0x200000,RD).status==NN_FILLED && npt.evictions==2);
    CHECK(!walk02(b,0x201000));
    for (unsigned i=2;i<7;++i) CHECK(walk02(b,0x1000+(uint64_t)i*0x200000));
    /* The arena never grows past its pages and never touches memory beyond them. */
    for (unsigned i=0;i<8;++i) CHECK(npt.b[b].meta[i].level<=4);
    CHECK(arena[(size_t)9*512]==0xa5a5a5a5a5a5a5a5ull && arena[(size_t)2*8*512]==0xa5a5a5a5a5a5a5a5ull);

    /* Bindings: reuse, flush request, LRU replacement, ASID keying, INVLPGA. */
    world(ARENA_MAX);
    map12(ROOT_A,0x1000,0x20000,7); map12(ROOT_B,0x1000,0x21000,7); map12(ROOT_C,0x1000,0x22000,7);
    unsigned a=nested_npt_bind(&npt,ROOT_A,1,0);
    b=a; f=F(0x1000,RD); CHECK(f.status==NN_FILLED);
    unsigned bb=nested_npt_bind(&npt,ROOT_B,1,0); CHECK(bb!=a);
    b=bb; f=F(0x1000,RD); CHECK(f.status==NN_FILLED && (f.leaf&NN_ADDR)==RAM_HPA+0x21000);
    CHECK(nested_npt_root(&npt,a)!=nested_npt_root(&npt,bb));
    CHECK(nested_npt_bind(&npt,ROOT_A|0x18,1,0)==a && walk02(a,0x1000));   /* PWT/PCD do not rekey; kept */
    nested_npt_take_flush(&npt,a);
    CHECK(nested_npt_bind(&npt,ROOT_A,1,1)==a && !walk02(a,0x1000) && nested_npt_take_flush(&npt,a)); /* TLB_CONTROL */
    b=a; CHECK(F(0x1000,RD).status==NN_FILLED);
    CHECK(nested_npt_bind(&npt,ROOT_A,2,0)==bb && !walk02(bb,0x1000));     /* new ASID12: LRU (B) replaced, empty */
    CHECK(npt.b[bb].flush_pending && npt.b[bb].asid12==2 && walk02(a,0x1000));
    CHECK(nested_npt_bind(&npt,ROOT_C,1,0)==a && !walk02(a,0x1000));       /* LRU is now (A,1) */
    b=a; f=F(0x1000,RD); CHECK(f.status==NN_FILLED && (f.leaf&NN_ADDR)==RAM_HPA+0x22000);
    CHECK(nested_npt_invalidate_asid(&npt,7)==0 && walk02(a,0x1000));
    CHECK(nested_npt_invalidate_asid(&npt,1)==1 && !walk02(a,0x1000) && !npt.b[a].valid && npt.b[bb].valid);
    nested_npt_invalidate_all(&npt);
    CHECK(!npt.b[0].valid && !npt.b[1].valid && npt.b[0].flush_pending && npt.b[1].flush_pending);

    /* A remapped NPT12 leaf replaces the composed frame and asks for a flush;
     * narrowing does too. */
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0); nested_npt_take_flush(&npt,b);
    map12(ROOT_A,0x1000,0x20000,7|NN_A|NN_D);
    f=F(0x1000,RD); CHECK(f.status==NN_FILLED && (f.leaf&NN_W) && !npt.b[b].flush_pending);
    map12(ROOT_A,0x1000,0x21000,7|NN_A|NN_D);
    f=F(0x1000,RD); CHECK(f.status==NN_FILLED && (f.leaf&NN_ADDR)==RAM_HPA+0x21000 && nested_npt_take_flush(&npt,b));
    map12(ROOT_A,0x1000,0x21000,5|NN_A|NN_D);
    f=F(0x1000,RD); CHECK(f.status==NN_FILLED && !(f.leaf&NN_W) && nested_npt_take_flush(&npt,b));

    /* Corrupt composition: a link that leaves the arena is never followed. */
    world(ARENA_MAX); b=nested_npt_bind(&npt,ROOT_A,1,0);
    map12(ROOT_A,0x1000,0x20000,7); map12(ROOT_A,0x2000,0x21000,7);
    CHECK(F(0x1000,RD).status==NN_FILLED);
    uint64_t saved=npt.b[b].tables[0];
    npt.b[b].tables[0]=RAM_HPA|NN_LINK;
    CHECK(F(0x2000,RD).status==NN_L0_TERMINAL);
    npt.b[b].tables[0]=saved|NN_NX;                    /* right frame, unexpected bits */
    CHECK(F(0x2000,RD).status==NN_L0_TERMINAL);
    npt.b[b].tables[0]=saved; npt.b[b].meta[1].level=1; /* wrong level for the link */
    CHECK(F(0x2000,RD).status==NN_L0_TERMINAL);
    npt.b[b].meta[1].level=3;
    CHECK(F(0x2000,RD).status==NN_FILLED);
    return 0;
}

static int test_guest_ptr(void)
{
    NestedNpt01Status st;
    world(ARENA_MAX);
    uint8_t *p=nested_guest_ptr(&env,0x23456,1,&st);
    CHECK(p==hostmem[PRIVATE_END+0x23]+0x456 && st==NN01_OK);
    CHECK(!nested_guest_ptr(&env,(uint64_t)RAM_PAGES*4096,0,&st) && st==NN01_DENIED);   /* past its RAM */
    CHECK(!nested_guest_ptr(&env,1ull<<32,0,&st) && st==NN01_DENIED);                   /* past its PA width */
    CHECK(!nested_guest_ptr(&env,1ull<<52,0,&st) && st==NN01_DENIED);
    *pte01(0x23000)&=~2ull;
    CHECK(nested_guest_ptr(&env,0x23000,0,&st) && !nested_guest_ptr(&env,0x23000,1,&st) && st==NN01_DENIED);
    *pte01(0x24000)=PRIVATE_HPA|7;
    CHECK(!nested_guest_ptr(&env,0x24000,0,&st) && st==NN01_TERMINAL);                  /* private frame */
    *pte01(0x25000)=(HBASE+(uint64_t)HOST_PAGES*4096)|7;
    CHECK(!nested_guest_ptr(&env,0x25000,0,&st) && st==NN01_TERMINAL);                  /* not host-backed */
    return 0;
}

int main(void)
{
    if (test_intersection() || test_fault_classes() || test_cache_type() || test_arena() || test_guest_ptr()) return 1;
    printf("nested NPT02: intersection, fault classes, A/D, private frames, arena eviction, bindings PASS\n");
    return 0;
}
