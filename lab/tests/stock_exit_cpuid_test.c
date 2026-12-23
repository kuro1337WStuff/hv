/* Host-only: CPUID leaf policy: the table, and the words taken from the
 * machine. AMD APM vol. 3 CPUID, Appendix E. The machine is a stub; no CPUID
 * is executed here.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_exit_cpuid_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_exit_cpuid.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

static int answers(uint32_t leaf, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    const StockCpuidRow *r=stock_cpuid_find(leaf);
    return r && r->eax==a && r->ebx==b && r->ecx==c && r->edx==d;
}

/* The image of a machine whose package L3 word is `edx` and whose level 3
 * subleaf is `a`, `b`, `c`: the L3 word the guest reads. */
static uint32_t l3_word(uint32_t edx, uint32_t a, uint32_t b, uint32_t c)
{
    StockCpuidMachine m;
    StockCpuidImage image;
    uint32_t w[4]={0,0,0,0};
    memset(&m,0,sizeof m); memset(&image,0x5a,sizeof image);
    m.word[StockCpuidTakenL3][3]=edx; m.l3[0]=a; m.l3[1]=b; m.l3[2]=c;
    stock_cpuid_take(&m,&image);
    (void)stock_cpuid_answer(&image,0x80000006u,0,1,w);
    return w[3];
}

int main(void)
{
    /* Shape: ascending, disjoint, named; a range row answers zero. */
    for (unsigned i=0;i<StockCpuidRowCount;++i) {
        const StockCpuidRow *r=&stock_cpuid_rows[i];
        CHECK(r->first<=r->last && r->name && r->name[0]);
        if (i) CHECK(stock_cpuid_rows[i-1].last<r->first);
        if (r->first!=r->last) CHECK(!r->eax && !r->ebx && !r->ecx && !r->edx);
        CHECK(stock_cpuid_find(r->first)==r && stock_cpuid_find(r->last)==r);
    }
    /* The leaves the board decides, literal here on purpose. */
    CHECK(answers(0,6,0x68747541,0x444d4163,0x69746e65));
    CHECK(answers(1,0x00020f32,0x00010800,0x00982201,0x0789f3fd));
    CHECK(answers(6,4,0,0,0) && answers(7,0,0,0,0));
    CHECK(answers(0x80000000u,0x80000008u,0x68747541,0x444d4163,0x69746e65));
    CHECK(answers(0x80000001u,0x00020f32,0,1,0x2191fbfd) && answers(0x80000008u,0x3020,0x00100000,0,0));
    /* The policy must not advertise what the virtual CPU lacks. */
    const StockCpuidRow *one=stock_cpuid_find(1), *ext=stock_cpuid_find(0x80000001u);
    CHECK(!(one->ecx&(1u<<31)));  /* hypervisor present */
    CHECK(!(one->ecx&(1u<<26)) && !(one->ecx&(1u<<27)) && !(one->ecx&(1u<<28))); /* XSAVE, OSXSAVE, AVX */
    CHECK(!(one->ecx&(1u<<3)) && !(one->ecx&(1u<<21)) && !(one->ecx&(1u<<24)));  /* MONITOR, x2APIC, TSC deadline */
    CHECK(!(one->edx&(1u<<28)));                                                 /* HTT: one logical CPU */
    CHECK((one->edx&((1u<<4)|(1u<<5)|(1u<<9)|(1u<<12)))==((1u<<4)|(1u<<5)|(1u<<9)|(1u<<12))); /* TSC, MSR, APIC, MTRR: emulated */
    CHECK(!(ext->ecx&(1u<<2)) && !(ext->ecx&(1u<<12)));                          /* SVM, SKINIT */
    CHECK(stock_cpuid_shows_svm()==(int)((ext->ecx>>2)&1));                      /* what other rules ask is what the guest reads */
    CHECK(!(ext->edx&(1u<<27)) && !(ext->edx&(1u<<26)));                         /* RDTSCP, 1-GiB pages */
    CHECK((ext->edx&((1u<<29)|(1u<<20)|(1u<<11)))==((1u<<29)|(1u<<20)|(1u<<11))); /* LM, NX, SYSCALL */
    /* The flags the two words share (bits 0-9, 12-17, 23, 24) agree. */
    CHECK(!((one->edx^ext->edx)&0x0183f3ffu));
    /* Leaves Windows may read inside the three ranges and the board declares
     * empty. The whole hypervisor range is one of them. */
    static const uint32_t zero[]={2,3,4,5,8,0xb,0xd,0x10,0xffff,0x40000000u,0x40000001u,0x40000002u,0x40000010u,0x400000ffu,
        0x4000ffffu,0x80000007u,0x80000009u,0x8000000au,0x8000001fu,0x8000ffffu};
    for (unsigned i=0;i<sizeof(zero)/sizeof(zero[0]);++i) CHECK(answers(zero[i],0,0,0,0));
    /* A leaf outside every range has no row (the handler answers zero). */
    static const uint32_t outside[]={0x00010000u,0x20000000u,0x3fffffffu,0x40010000u,0x7fffffffu,0x80010000u,
        0x80860000u,0x8fffffffu,0xc0000000u,0xc0000001u,0xffffffffu};
    for (unsigned i=0;i<sizeof(outside)/sizeof(outside[0]);++i) CHECK(!stock_cpuid_find(outside[i]));
    /* The rows cover exactly 3 * 64 K leaves, nothing more. */
    uint64_t covered=0;
    for (unsigned i=0;i<StockCpuidRowCount;++i) covered+=(uint64_t)stock_cpuid_rows[i].last-stock_cpuid_rows[i].first+1;
    CHECK(covered==3*0x10000);

    /* A machine with another word in every register. The five leaves that are
     * the machine's come through register by register, for every vCPU. Its L3
     * subleaf describes no level 3 cache here. */
    static StockCpuidMachine machine;
    static StockCpuidImage image;
    machine.max_std=0xd1; machine.max_ext=0x800000d2u; machine.signature=0xd3;
    machine.basic_ecx=0xd4; machine.basic_edx=0xd5; machine.ext_ecx=0xd6; machine.ext_edx=0xd7;
    for (unsigned i=0;i<StockCpuidTakenLeaves;++i)
        for (unsigned r=0;r<4;++r) machine.word[i][r]=0xa0b0c000u+i*16+r;
    stock_cpuid_take(&machine,&image);
    uint32_t w[4];
    static const unsigned counts[]={1,2,3,4,8,255};
    for (unsigned c=0;c<sizeof(counts)/sizeof(counts[0]);++c)
        for (unsigned end=0;end<2;++end)
            for (unsigned i=0;i<StockCpuidTakenLeaves;++i) {
                const unsigned n=counts[c], k=end ? n-1 : 0;
                CHECK(stock_cpuid_answer(&image,0x80000002u+i,k,n,w)==StockCpuidAnswered);
                for (unsigned r=0;r<4;++r) CHECK(w[r]==0xa0b0c000u+i*16+r);
            }
    /* A leaf the processor below did not have was captured as zero. */
    static StockCpuidMachine nothing;
    static StockCpuidImage none;
    memset(&none,0x5a,sizeof none);
    stock_cpuid_take(&nothing,&none);
    for (unsigned i=0;i<StockCpuidTakenLeaves;++i) {
        CHECK(stock_cpuid_answer(&none,0x80000002u+i,0,1,w)==StockCpuidAnswered && !w[0] && !w[1] && !w[2] && !w[3]);
    }

    /* L3: the package's sum becomes the size of one cache, nothing else of the
     * word moves. 16 ways, 64 bytes, 32768 sets are 32 MB = 40h units of 512
     * KB. */
    CHECK(l3_word(0x02009140u,0x0003c163u,0x03c0003fu,0x7fffu)==0x01009140u); /* two caches of 32 MB */
    CHECK(l3_word(0x0202ffffu,0x00000063u,0x03c0003fu,0x7fffu)==0x0102ffffu); /* bits 17:0 stay */
    CHECK(l3_word(0x01009140u,0x0003c163u,0x03c0003fu,0x7fffu)==0x01009140u); /* one cache: as it is */
    CHECK(l3_word(0x00c09140u,0x0003c163u,0x03c0003fu,0x7fffu)==0x00c09140u); /* one larger than the sum: not believed */
    CHECK(l3_word(0x04009140u,0x00000063u,0x03c0103fu,0x7fffu)==0x02009140u); /* two line partitions double it */
    CHECK(l3_word(0x02009140u,0x0003c143u,0x03c0003fu,0x7fffu)==0x02009140u); /* that subleaf is a level 2 cache */
    CHECK(l3_word(0x02009140u,0x0003c363u,0x03c0003fu,0x7fffu)==0x02009140u); /* fully associative: no set count */
    CHECK(l3_word(0x02009140u,0x0003c163u,0x03c0003fu,0x0fu)==0x02009140u);   /* below 512 KB: no unit left */
    CHECK(l3_word(0x02009140u,0,0,0)==0x02009140u);                           /* no subleaf */
    CHECK(l3_word(0xffffffffu,0x00000163u,0xffffffffu,0xffffffffu)==0xffffffffu); /* 2^64 bytes wrap to nothing */

    /* No other answer depends on the machine: with every bit set and with
     * none, all other leaves read the same. */
    static StockCpuidMachine every;
    static StockCpuidImage full;
    memset(&every,0xff,sizeof every);
    stock_cpuid_take(&every,&full);
    for (unsigned i=0;i<StockCpuidRowCount;++i) for (unsigned end=0;end<2;++end) {
        const uint32_t leaf=end ? stock_cpuid_rows[i].last : stock_cpuid_rows[i].first;
        uint32_t other[4];
        if (leaf>=0x80000002u && leaf<=0x80000006u) continue;
        CHECK(stock_cpuid_answer(&full,leaf,1,4,w)==StockCpuidAnswered && stock_cpuid_answer(&none,leaf,1,4,other)==StockCpuidAnswered);
        CHECK(!memcmp(w,other,sizeof w));
    }

    /* What a vCPU reads. One vCPU: every word is the table's, at both ends of
     * every range. */
    static const struct { uint32_t first, last, w[4]; } today[]={
        {0x00000000u,0x00000000u,{6,0x68747541,0x444d4163,0x69746e65}},
        {0x00000001u,0x00000001u,{0x00020f32,0x00010800,0x00982201,0x0789f3fd}},
        {0x00000002u,0x00000005u,{0,0,0,0}},
        {0x00000006u,0x00000006u,{4,0,0,0}},
        {0x00000007u,0x00000007u,{0,0,0,0}},
        {0x00000008u,0x0000ffffu,{0,0,0,0}},
        {0x40000000u,0x4000ffffu,{0,0,0,0}},
        {0x80000000u,0x80000000u,{0x80000008,0x68747541,0x444d4163,0x69746e65}},
        {0x80000001u,0x80000001u,{0x00020f32,0,0x00000001,0x2191fbfd}},
        {0x80000007u,0x80000007u,{0,0,0,0}},
        {0x80000008u,0x80000008u,{0x00003020,0x00100000,0,0}},
        {0x80000009u,0x8000ffffu,{0,0,0,0}}};
    for (unsigned i=0;i<sizeof(today)/sizeof(today[0]);++i) {
        CHECK(stock_cpuid_answer(&image,today[i].first,0,1,w)==StockCpuidAnswered && !memcmp(w,today[i].w,sizeof w));
        CHECK(stock_cpuid_answer(&image,today[i].last,0,1,w)==StockCpuidAnswered && !memcmp(w,today[i].w,sizeof w));
    }
    /* Several vCPUs (AMD APM vol. 3 App. E, Table E-5 p. 2007, ApicIdSize
     * p. 1985): leaf 1 EBX carries the asking vCPU in [31:24] and n in
     * [23:16] beside the CLFLUSH size 08h, EDX.HTT is set, 8000_0001h
     * ECX.CmpLegacy is set and 8000_0008h ECX is ApicIdSize = ceil(log2 n),
     * NC = n-1. Every other word stays the table's. */
    static const struct { unsigned n, k; uint32_t ebx1, ecx8; } many[]={
        {  2,  0,0x00020800,0x1001},{  2,  1,0x01020800,0x1001},
        {  3,  0,0x00030800,0x2002},{  3,  2,0x02030800,0x2002},
        {  4,  0,0x00040800,0x2003},{  4,  3,0x03040800,0x2003},
        {  8,  0,0x00080800,0x3007},{  8,  7,0x07080800,0x3007},
        {  9,  0,0x00090800,0x4008},{  9,  8,0x08090800,0x4008},
        {255,  0,0x00ff0800,0x80fe},{255,254,0xfeff0800,0x80fe}};
    for (unsigned m=0;m<sizeof(many)/sizeof(many[0]);++m)
        for (unsigned i=0;i<sizeof(today)/sizeof(today[0]);++i) for (unsigned end=0;end<2;++end) {
            const uint32_t leaf=end ? today[i].last : today[i].first;
            uint32_t want[4];
            memcpy(want,today[i].w,sizeof want);
            if (leaf==1) { want[1]=many[m].ebx1; want[3]=0x1789f3fd; }
            if (leaf==0x80000001u) want[2]=0x00000003;
            if (leaf==0x80000008u) want[2]=many[m].ecx8;
            CHECK(stock_cpuid_answer(&image,leaf,many[m].k,many[m].n,w)==StockCpuidAnswered && !memcmp(w,want,sizeof w));
        }
    /* A leaf without a row answers no words but zero, for any vCPU. */
    for (unsigned i=0;i<sizeof(outside)/sizeof(outside[0]);++i) {
        memset(w,0xa5,sizeof w);
        CHECK(stock_cpuid_answer(&image,outside[i],1,2,w)==StockCpuidUnlisted && !w[0] && !w[1] && !w[2] && !w[3]);
    }
    /* A count of 0 or above 255, or an index that is not below the count, is
     * refused, not clamped, and nothing is written: for a leaf of the table
     * and for one of the machine. */
    static const struct { unsigned k, n; } bad[]={{0,0},{0,256},{255,256},{1,1},{2,2},{255,255},{8,3},{0,0xffffffffu}};
    for (unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);++i) for (unsigned taken=0;taken<2;++taken) {
        static const uint32_t left[4]={0xa5a5a5a5,0xa5a5a5a5,0xa5a5a5a5,0xa5a5a5a5};
        memcpy(w,left,sizeof w);
        CHECK(stock_cpuid_answer(&image,taken ? 0x80000002u : 1u,bad[i].k,bad[i].n,w)==StockCpuidBadVcpu && !memcmp(w,left,sizeof w));
    }
    puts("stock exit cpuid: PASS (table exact; hypervisor range zero; name and caches the machine's, one L3; outside leaves have no row; "
         "one vCPU, 2..255 per Table E-5)");
    return 0;
}
