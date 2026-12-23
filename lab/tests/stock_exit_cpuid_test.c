/* Host-only: CPUID leaf policy table. AMD APM vol. 3 CPUID, Appendix E.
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
    /* Every leaf base c26ac33 answered explicitly, with its exact words
     * (stock_cpu_exit switch at the base), literal here on purpose; the
     * extended EDX is the base's plus the shared flags it left out, and
     * Fn8000_0008_EBX says that EFER.LMSLE is unsupported. */
    CHECK(answers(0,6,0x68747541,0x444d4163,0x69746e65));
    CHECK(answers(1,0x00020f32,0x00010800,0x00982201,0x0789f3fd));
    CHECK(answers(6,4,0,0,0) && answers(7,0,0,0,0));
    CHECK(answers(0x40000000u,0x40000000u,0x614c7648,0x444d4162,0x74736554) && answers(0x40000001u,0,0,0,0));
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
    CHECK(!(ext->edx&(1u<<27)) && !(ext->edx&(1u<<26)));                         /* RDTSCP, 1-GiB pages */
    CHECK((ext->edx&((1u<<29)|(1u<<20)|(1u<<11)))==((1u<<29)|(1u<<20)|(1u<<11))); /* LM, NX, SYSCALL */
    /* The flags the two words share (bits 0-9, 12-17, 23, 24) agree. */
    CHECK(!((one->edx^ext->edx)&0x0183f3ffu));
    /* Leaves the base answered with zero by default and Windows may read
     * inside the three declared ranges stay zero. */
    static const uint32_t zero[]={2,3,4,5,8,0xb,0xd,0x10,0xffff,0x40000002u,0x40000010u,0x4000ffffu,
        0x80000002u,0x80000004u,0x80000005u,0x80000006u,0x80000007u,0x8000000au,0x8000001fu,0x8000ffffu};
    for (unsigned i=0;i<sizeof(zero)/sizeof(zero[0]);++i) CHECK(answers(zero[i],0,0,0,0));
    /* A leaf outside every range has no row (the handler answers zero). */
    static const uint32_t outside[]={0x00010000u,0x20000000u,0x3fffffffu,0x40010000u,0x7fffffffu,0x80010000u,
        0x80860000u,0x8fffffffu,0xc0000000u,0xc0000001u,0xffffffffu};
    for (unsigned i=0;i<sizeof(outside)/sizeof(outside[0]);++i) CHECK(!stock_cpuid_find(outside[i]));
    /* The rows cover exactly 3 * 64 K leaves, nothing more. */
    uint64_t covered=0;
    for (unsigned i=0;i<StockCpuidRowCount;++i) covered+=(uint64_t)stock_cpuid_rows[i].last-stock_cpuid_rows[i].first+1;
    CHECK(covered==3*0x10000);
    /* What a vCPU reads. One vCPU: every word is today's, at both ends of
     * every range. */
    static const struct { uint32_t first, last, w[4]; } today[]={
        {0x00000000u,0x00000000u,{6,0x68747541,0x444d4163,0x69746e65}},
        {0x00000001u,0x00000001u,{0x00020f32,0x00010800,0x00982201,0x0789f3fd}},
        {0x00000002u,0x00000005u,{0,0,0,0}},
        {0x00000006u,0x00000006u,{4,0,0,0}},
        {0x00000007u,0x00000007u,{0,0,0,0}},
        {0x00000008u,0x0000ffffu,{0,0,0,0}},
        {0x40000000u,0x40000000u,{0x40000000,0x614c7648,0x444d4162,0x74736554}},
        {0x40000001u,0x4000ffffu,{0,0,0,0}},
        {0x80000000u,0x80000000u,{0x80000008,0x68747541,0x444d4163,0x69746e65}},
        {0x80000001u,0x80000001u,{0x00020f32,0,0x00000001,0x2191fbfd}},
        {0x80000002u,0x80000007u,{0,0,0,0}},
        {0x80000008u,0x80000008u,{0x00003020,0x00100000,0,0}},
        {0x80000009u,0x8000ffffu,{0,0,0,0}}};
    uint32_t w[4];
    for (unsigned i=0;i<sizeof(today)/sizeof(today[0]);++i) {
        CHECK(stock_cpuid_answer(today[i].first,0,1,w)==StockCpuidAnswered && !memcmp(w,today[i].w,sizeof w));
        CHECK(stock_cpuid_answer(today[i].last,0,1,w)==StockCpuidAnswered && !memcmp(w,today[i].w,sizeof w));
    }
    /* Several vCPUs (AMD APM vol. 3 App. E, Table E-5 p. 2007, ApicIdSize
     * p. 1985): leaf 1 EBX carries the asking vCPU in [31:24] and n in
     * [23:16] beside the CLFLUSH size 08h, EDX.HTT is set, 8000_0001h
     * ECX.CmpLegacy is set and 8000_0008h ECX is ApicIdSize = ceil(log2 n),
     * NC = n-1. Every other word stays today's. */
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
            CHECK(stock_cpuid_answer(leaf,many[m].k,many[m].n,w)==StockCpuidAnswered && !memcmp(w,want,sizeof w));
        }
    /* A leaf without a row answers no words but zero, for any vCPU. */
    for (unsigned i=0;i<sizeof(outside)/sizeof(outside[0]);++i) {
        memset(w,0xa5,sizeof w);
        CHECK(stock_cpuid_answer(outside[i],1,2,w)==StockCpuidUnlisted && !w[0] && !w[1] && !w[2] && !w[3]);
    }
    /* A count of 0 or above 255, or an index that is not below the count, is
     * refused, not clamped, and nothing is written. */
    static const struct { unsigned k, n; } bad[]={{0,0},{0,256},{255,256},{1,1},{2,2},{255,255},{8,3},{0,0xffffffffu}};
    for (unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);++i) {
        static const uint32_t left[4]={0xa5a5a5a5,0xa5a5a5a5,0xa5a5a5a5,0xa5a5a5a5};
        memcpy(w,left,sizeof w);
        CHECK(stock_cpuid_answer(1,bad[i].k,bad[i].n,w)==StockCpuidBadVcpu && !memcmp(w,left,sizeof w));
    }
    puts("stock exit cpuid: PASS (base leaves exact; declared ranges zero; outside leaves have no row; one vCPU as before, 2..255 per Table E-5)");
    return 0;
}
