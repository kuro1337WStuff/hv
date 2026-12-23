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

/* The image of a machine whose package L3 word is `edx` and whose fourth cache
 * is `a`, `b`, `c`: the L3 word the guest reads. */
static uint32_t l3_word(uint32_t edx, uint32_t a, uint32_t b, uint32_t c)
{
    StockCpuidMachine m;
    StockCpuidImage image;
    uint32_t w[4]={0,0,0,0};
    memset(&m,0,sizeof m); memset(&image,0x5a,sizeof image);
    m.word[StockCpuidTakenL3][3]=edx;
    m.cache[0][0]=0x121; m.cache[1][0]=0x122; m.cache[2][0]=0x143;
    m.cache[3][0]=a; m.cache[3][1]=b; m.cache[3][2]=c;
    stock_cpuid_take(&m,&image);
    (void)stock_cpuid_answer(&image,0x80000006u,0,0,1,w);
    return w[3];
}

/* Does vCPU `k` of `n` read these four words? */
static int reads(const StockCpuidImage *image, uint32_t leaf, uint32_t sub, unsigned k, unsigned n,
                 uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    uint32_t w[4];
    memset(w,0xa5,sizeof w);
    return stock_cpuid_answer(image,leaf,sub,k,n,w)==StockCpuidAnswered && w[0]==a && w[1]==b && w[2]==c && w[3]==d;
}

/* A machine with every topology leaf. Its own counts and IDs, none of which
 * the guest may see, are 32 processors, two threads and APIC ID 1Fh. */
static StockCpuidMachine large(void)
{
    static const uint32_t caches[4][4]={{0x00004121,0x02c0003f,0x3f,0},{0x00004122,0x01c0003f,0x3f,0},
                                        {0x00004143,0x03c0003f,0x3ff,2},{0x0003c163,0x03c0003f,0x7fff,1}};
    StockCpuidMachine m;
    memset(&m,0,sizeof m);
    m.max_std=0x10; m.max_ext=0x80000028u; m.signature=0x00a40f41; m.ext_ecx=1u<<22; m.topology_ebx=2;
    memcpy(m.cache,caches,sizeof caches);
    for (unsigned i=0;i<4;++i) m.level_ecx[i]=(i+1)<<8|i;
    return m;
}

/* The topology leaves for one to 255 vCPUs, and on machines that lack them. */
static int topology(void)
{
    static const struct { unsigned n, k; uint32_t s; } t[]={{1,0,0},{2,0,1},{2,1,1},{3,2,2},{4,0,2},{4,3,2},{8,7,3},{9,8,4},{255,0,8},{255,254,8}};
    static const uint32_t far_sub[]={0x100,0x12345678u,0x80000000u,0xffffffffu};
    static StockCpuidMachine m;
    static StockCpuidImage image;
    m=large(); memset(&image,0x5a,sizeof image); stock_cpuid_take(&m,&image);
    for (unsigned i=0;i<sizeof(t)/sizeof(t[0]);++i) {
        const unsigned n=t[i].n, k=t[i].k;
        const uint32_t s=t[i].s;
        /* 0Bh: a core of one thread, then n cores (vol. 3 pp. 1963-1965). */
        CHECK(reads(&image,0xb,0,k,n,0,1,0x100,k) && reads(&image,0xb,1,k,n,s,n,0x201,k) && reads(&image,0xb,2,k,n,0,0,2,k));
        /* 8000_001Dh: the machine's shapes; only the L3 is shared (pp. 1993-1995). */
        CHECK(reads(&image,0x8000001du,0,k,n,0x121,0x02c0003f,0x3f,0) && reads(&image,0x8000001du,1,k,n,0x122,0x01c0003f,0x3f,0));
        CHECK(reads(&image,0x8000001du,2,k,n,0x143,0x03c0003f,0x3ff,2) && reads(&image,0x8000001du,3,k,n,0x163|(n-1)<<14,0x03c0003f,0x7fff,1));
        CHECK(reads(&image,0x8000001du,4,k,n,0,0,0,0));
        /* 8000_001Eh: unit k with one thread, node 0 of one (pp. 1995-1996). */
        CHECK(reads(&image,0x8000001eu,0,k,n,k,k,0,0) && reads(&image,0x8000001eu,7,k,n,k,k,0,0));
        /* 8000_0026h: core, complex, die, socket (pp. 2005-2006). */
        CHECK(reads(&image,0x80000026u,0,k,n,0,1,0x100,k) && reads(&image,0x80000026u,1,k,n,s,n,0x201,k));
        CHECK(reads(&image,0x80000026u,2,k,n,s,n,0x302,k) && reads(&image,0x80000026u,3,k,n,s,n,0x403,k));
        CHECK(reads(&image,0x80000026u,4,k,n,0,0,4,k) && reads(&image,0x80000026u,8,k,n,0,0,8,k));
        for (unsigned f=0;f<sizeof(far_sub)/sizeof(far_sub[0]);++f) {
            CHECK(reads(&image,0xb,far_sub[f],k,n,0,0,far_sub[f]&0xff,k) && reads(&image,0x80000026u,far_sub[f],k,n,0,0,far_sub[f]&0xff,k));
            CHECK(reads(&image,0x8000001du,far_sub[f],k,n,0,0,0,0));
        }
        /* The machine's signature, the same word in both leaves. */
        CHECK(reads(&image,1,0,k,n,0x00a40f41,n>1 ? k<<24|n<<16|0x800 : 0x00010800,0x00982201,0x0789f3fd|(n>1 ? 1u<<28 : 0)));
        CHECK(reads(&image,0x80000001u,0,k,n,0x00a40f41,0,0x00400001|(n>1 ? 2u : 0),0x2191fbfd));
    }
    /* The largest functions: the machine's, and never less than the board
     * needs for its own leaves. */
    CHECK(reads(&image,0,0,0,1,0x10,0x68747541,0x444d4163,0x69746e65) && reads(&image,0x80000000u,0,0,1,0x80000028u,0x68747541,0x444d4163,0x69746e65));
    m.max_std=1; m.max_ext=0x80000001u; stock_cpuid_take(&m,&image);
    CHECK(reads(&image,0,0,0,1,6,0x68747541,0x444d4163,0x69746e65) && reads(&image,0x80000000u,0,0,1,0x80000008u,0x68747541,0x444d4163,0x69746e65));
    /* A machine without 0Bh: no processor counted at the thread level. */
    m=large(); m.topology_ebx=0xffff0000u; stock_cpuid_take(&m,&image);
    CHECK(reads(&image,0xb,0,1,2,0,0,0,0) && reads(&image,0xb,1,1,2,0,0,0,0) && reads(&image,0xb,2,1,2,0,0,0,0));
    /* TopologyExtensions stands for 1Dh and 1Eh: none of the three without the
     * bit, or when the machine ends before 1Eh. Every other flag is there in
     * both cases, so the rest of the word depends on neither. */
    for (unsigned lacks=0;lacks<2;++lacks) {
        m=large();
        m.ext_ecx=~0u;
        if (lacks) m.ext_ecx=~(1u<<22); else m.max_ext=0x8000001du;
        stock_cpuid_take(&m,&image);
        CHECK(reads(&image,0x80000001u,0,1,2,0x00a40f41,0,0x1e3,0x2191fbfd)); /* other flags do not stand for it */
        CHECK(reads(&image,0x8000001du,0,1,2,0,0,0,0) && reads(&image,0x8000001du,3,1,2,0,0,0,0) && reads(&image,0x8000001eu,0,1,2,0,0,0,0));
        CHECK(reads(&image,0x80000026u,0,1,2,0,1,0x100,1)); /* 26h does not depend on it */
    }
    /* A machine whose largest extended function is 1Eh itself has all three. */
    m=large(); m.max_ext=0x8000001eu; stock_cpuid_take(&m,&image);
    CHECK(reads(&image,0x80000001u,0,1,2,0x00a40f41,0,0x00400003,0x2191fbfd));
    CHECK(reads(&image,0x8000001du,0,1,2,0x121,0x02c0003f,0x3f,0) && reads(&image,0x8000001eu,0,1,2,1,1,0,0));
    /* Two L3 caches of unlike size in the list: the size shown is the first one's. */
    m=large(); m.word[StockCpuidTakenL3][3]=0x03009140u;
    memcpy(m.cache[4],m.cache[3],sizeof m.cache[4]); m.cache[4][2]=0x3fff;
    stock_cpuid_take(&m,&image);
    CHECK(reads(&image,0x80000006u,0,0,1,0,0,0,0x01009140u));
    /* 8000_0026h: absent, and with two of the four levels. */
    m=large(); memset(m.level_ecx,0,sizeof m.level_ecx); stock_cpuid_take(&m,&image);
    CHECK(reads(&image,0x80000026u,0,1,2,0,0,0,0) && reads(&image,0x80000026u,1,1,2,0,0,0,0));
    m.level_ecx[0]=0x100; m.level_ecx[1]=0x401; stock_cpuid_take(&m,&image);
    CHECK(reads(&image,0x80000026u,0,2,3,0,1,0x100,2) && reads(&image,0x80000026u,1,2,3,2,3,0x401,2) && reads(&image,0x80000026u,2,2,3,0,0,2,2));
    /* Nothing behind the end of a list is shown. */
    m=large(); m.cache[1][0]=0x5a5a5a40u; m.level_ecx[1]=0xffff00ffu; stock_cpuid_take(&m,&image);
    CHECK(reads(&image,0x8000001du,0,1,2,0x121,0x02c0003f,0x3f,0) && reads(&image,0x8000001du,1,1,2,0,0,0,0) && reads(&image,0x8000001du,3,1,2,0,0,0,0));
    CHECK(reads(&image,0x80000026u,0,1,2,0,1,0x100,1) && reads(&image,0x80000026u,1,1,2,0,0,1,1) && reads(&image,0x80000026u,3,1,2,0,0,3,1));
    return 0;
}

/* Reserved bits of the two lists stay with the machine: of 8000_001Dh EAX
 * [31:26] and [13:10] and EDX [31:2] (vol. 3 pp. 1993-1995), and a level type
 * of 8000_0026h above 4, which ends its list (p. 2006). */
static int reserved_bits(void)
{
    static StockCpuidMachine m;
    static StockCpuidImage image;
    m=large(); m.cache[3][0]|=0xfc003c00u; m.cache[3][3]=0xfffffffdu; m.level_ecx[2]=0x502; stock_cpuid_take(&m,&image);
    CHECK(reads(&image,0x8000001du,3,1,2,0x163|1u<<14,0x03c0003f,0x7fff,1));
    CHECK(reads(&image,0x80000026u,1,1,2,1,2,0x201,1) && reads(&image,0x80000026u,2,1,2,0,0,2,1) && reads(&image,0x80000026u,3,1,2,0,0,3,1));
    m=large(); m.level_ecx[0]=0x500; stock_cpuid_take(&m,&image);
    CHECK(reads(&image,0x80000026u,0,1,2,0,0,0,0) && reads(&image,0x80000026u,1,1,2,0,0,0,0));
    return 0;
}

/* Every flag word, one bit of the machine at a time: the guest reads the bit
 * when it is one of these, literal here, and beside it only what the table
 * always shows. MOVBE (leaf 1 ECX[22]), PSE36 (EDX[17] of both words) and
 * RDSEED (leaf 7 EBX[18]) are bits the machine has and the guest does not
 * read. */
static int flags_of_the_machine(void)
{
    static StockCpuidMachine m;
    static StockCpuidImage image;
    const struct { uint32_t leaf; unsigned reg; uint32_t *word, always, taken; } t[]={
        {1,2,&m.basic_ecx,0x00982201,0x42000002},{1,3,&m.basic_edx,0x0789f3fd,0x00000800},
        {7,1,&m.struct7[1],0,0x21880308},{7,2,&m.struct7[2],0,0x00000100},{7,3,&m.struct7[3],0,0x00000010},
        {0x80000001u,2,&m.ext_ecx,0x00000001,0x004001e0},{0x80000001u,3,&m.ext_edx,0x2191fbfd,0x00400000},
        {0x80000008u,1,&m.ext8_ebx,0x00100000,0x20000004},{0x8000001au,0,&m.ext1a_eax,0,0x0000000f},
        {0x80000021u,0,&m.ext21_eax,0,0x6019ce66}};
    for (unsigned i=0;i<sizeof(t)/sizeof(t[0]);++i) for (unsigned bit=0;bit<=32;++bit) {
        uint32_t base[4], w[4];
        memset(&m,0,sizeof m); m.max_std=0x10; m.max_ext=0x80000028u; stock_cpuid_take(&m,&image);
        CHECK(stock_cpuid_answer(&image,t[i].leaf,0,0,1,base)==StockCpuidAnswered && base[t[i].reg]==t[i].always);
        *t[i].word=bit<32 ? 1u<<bit : 0xffffffffu; stock_cpuid_take(&m,&image);
        CHECK(stock_cpuid_answer(&image,t[i].leaf,0,0,1,w)==StockCpuidAnswered);
        base[t[i].reg]|=*t[i].word&t[i].taken;
        CHECK(!memcmp(w,base,sizeof w));
    }
    /* Leaf 7: EAX is the machine's largest subleaf, and the others are empty. */
    memset(&m,0,sizeof m); m.struct7[0]=2; m.struct7[1]=m.struct7[2]=m.struct7[3]=0xffffffffu; stock_cpuid_take(&m,&image);
    CHECK(reads(&image,7,0,0,1,2,0x21880308,0x100,0x10) && reads(&image,7,1,0,1,0,0,0,0) && reads(&image,7,2,0,1,0,0,0,0));
    return 0;
}

/* A machine with every bit set, as vCPU 1 of 4: the words of the leaves that
 * have any, literal, and zero in every other leaf up to 40h. */
static int every_bit(void)
{
    static const struct { uint32_t leaf, w[4]; } t[]={
        {0x00000000u,{0xffffffff,0x68747541,0x444d4163,0x69746e65}},
        {0x00000001u,{0xffffffff,0x01040800,0x42982203,0x1789fbfd}},
        {0x00000006u,{4,0,0,0}},
        {0x00000007u,{0xffffffff,0x21880308,0x00000100,0x00000010}},
        {0x0000000bu,{0,1,0x100,1}},
        {0x80000000u,{0xffffffff,0x68747541,0x444d4163,0x69746e65}},
        {0x80000001u,{0xffffffff,0,0x004001e3,0x21d1fbfd}},
        {0x80000008u,{0x00003020,0x20100004,0x00002003,0}},
        {0x8000001au,{0x0000000f,0,0,0}},
        {0x8000001du,{0x000003ff,0xffffffff,0xffffffff,0x00000003}},
        {0x8000001eu,{1,1,0,0}},
        {0x80000021u,{0x6019ce66,0,0,0}}}; /* 26h is not here: level type FFh is reserved */
    static StockCpuidMachine every;
    static StockCpuidImage full;
    memset(&every,0xff,sizeof every);
    stock_cpuid_take(&every,&full);
    unsigned listed=0;
    for (unsigned high=0;high<2;++high) for (uint32_t i=0;i<=0x40;++i) {
        const uint32_t leaf=high<<31|i;
        unsigned at=0;
        if (leaf>=0x80000002u && leaf<=0x80000006u) continue; /* the taken leaves */
        while (at<sizeof(t)/sizeof(t[0]) && t[at].leaf!=leaf) ++at;
        if (at==sizeof(t)/sizeof(t[0])) CHECK(reads(&full,leaf,0,1,4,0,0,0,0));
        else { ++listed; CHECK(reads(&full,leaf,0,1,4,t[at].w[0],t[at].w[1],t[at].w[2],t[at].w[3])); }
    }
    CHECK(listed==sizeof(t)/sizeof(t[0]));
    /* One vCPU, so no CmpLegacy: the word is the mask that stock_svm_ud.h
     * asserts on, neither more nor less. */
    CHECK(reads(&full,0x80000001u,0,0,1,0xffffffff,0,STOCK_CPU_EXT_ECX_SHOWN,0x21d1fbfd));
    CHECK(reads(&full,0x40000000u,0,1,4,0,0,0,0) && reads(&full,0x40000001u,0,1,4,0,0,0,0));
    return 0;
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
    CHECK(answers(1,0,0x00010800,0x00982201,0x0789f3fd)); /* the signature is not the table's */
    CHECK(answers(6,4,0,0,0) && answers(7,0,0,0,0));
    CHECK(answers(0x80000000u,0x80000008u,0x68747541,0x444d4163,0x69746e65));
    CHECK(answers(0x80000001u,0,0,1,0x2191fbfd) && answers(0x80000008u,0x3020,0x00100000,0,0));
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
                CHECK(stock_cpuid_answer(&image,0x80000002u+i,end,k,n,w)==StockCpuidAnswered);
                for (unsigned r=0;r<4;++r) CHECK(w[r]==0xa0b0c000u+i*16+r);
            }
    /* A leaf the processor below did not have was captured as zero. */
    static StockCpuidMachine nothing;
    static StockCpuidImage none;
    memset(&none,0x5a,sizeof none);
    stock_cpuid_take(&nothing,&none);
    for (unsigned i=0;i<StockCpuidTakenLeaves;++i) {
        CHECK(stock_cpuid_answer(&none,0x80000002u+i,0,0,1,w)==StockCpuidAnswered && !w[0] && !w[1] && !w[2] && !w[3]);
    }
    CHECK(!topology() && !every_bit());
    CHECK(!reserved_bits() && !flags_of_the_machine());

    /* L3: the package's sum becomes the size of one cache, nothing else of the
     * word moves. 16 ways, 64 bytes, 32768 sets are 32 MB = 40h units of 512
     * KB. */
    CHECK(l3_word(0x02009140u,0x0003c163u,0x03c0003fu,0x7fffu)==0x01009140u); /* two caches of 32 MB */
    CHECK(l3_word(0x0202ffffu,0x00000063u,0x03c0003fu,0x7fffu)==0x0102ffffu); /* bits 17:0 stay */
    CHECK(l3_word(0x01009140u,0x0003c163u,0x03c0003fu,0x7fffu)==0x01009140u); /* one cache: as it is */
    CHECK(l3_word(0x00c09140u,0x0003c163u,0x03c0003fu,0x7fffu)==0x00c09140u); /* one larger than the sum: not believed */
    CHECK(l3_word(0x04009140u,0x00000063u,0x03c0103fu,0x7fffu)==0x02009140u); /* two line partitions double it */
    CHECK(l3_word(0x02009140u,0x0003c163u,0x03c001ffu,0x0fffu)==0x01009140u); /* a line size above 256 bytes: the field has 12 bits */
    CHECK(l3_word(0x02009140u,0x0003c143u,0x03c0003fu,0x7fffu)==0x02009140u); /* that subleaf is a level 2 cache */
    CHECK(l3_word(0x02009140u,0x0003c363u,0x03c0003fu,0x7fffu)==0x02009140u); /* fully associative: no set count */
    CHECK(l3_word(0x02009140u,0x0003c163u,0x03c0003fu,0x0fu)==0x02009140u);   /* below 512 KB: no unit left */
    CHECK(l3_word(0x02009140u,0,0,0)==0x02009140u);                           /* no subleaf */
    CHECK(l3_word(0xffffffffu,0x00000163u,0xffffffffu,0xffffffffu)==0xffffffffu); /* 2^64 bytes wrap to nothing */

    /* What a vCPU reads on a machine that adds nothing. One vCPU: every word
     * is the table's, at both ends of every range. */
    static const struct { uint32_t first, last, w[4]; } today[]={
        {0x00000000u,0x00000000u,{6,0x68747541,0x444d4163,0x69746e65}},
        {0x00000001u,0x00000001u,{0,0x00010800,0x00982201,0x0789f3fd}},
        {0x00000002u,0x00000005u,{0,0,0,0}},
        {0x00000006u,0x00000006u,{4,0,0,0}},
        {0x00000007u,0x00000007u,{0,0,0,0}},
        {0x00000008u,0x0000ffffu,{0,0,0,0}},
        {0x40000000u,0x4000ffffu,{0,0,0,0}},
        {0x80000000u,0x80000000u,{0x80000008,0x68747541,0x444d4163,0x69746e65}},
        {0x80000001u,0x80000001u,{0,0,0x00000001,0x2191fbfd}},
        {0x80000007u,0x80000007u,{0,0,0,0}},
        {0x80000008u,0x80000008u,{0x00003020,0x00100000,0,0}},
        {0x80000009u,0x8000ffffu,{0,0,0,0}}};
    for (unsigned i=0;i<sizeof(today)/sizeof(today[0]);++i) {
        CHECK(stock_cpuid_answer(&none,today[i].first,0,0,1,w)==StockCpuidAnswered && !memcmp(w,today[i].w,sizeof w));
        CHECK(stock_cpuid_answer(&none,today[i].last,0,0,1,w)==StockCpuidAnswered && !memcmp(w,today[i].w,sizeof w));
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
            CHECK(stock_cpuid_answer(&none,leaf,0,many[m].k,many[m].n,w)==StockCpuidAnswered && !memcmp(w,want,sizeof w));
        }
    /* A leaf without a row answers no words but zero, for any vCPU. */
    for (unsigned i=0;i<sizeof(outside)/sizeof(outside[0]);++i) {
        memset(w,0xa5,sizeof w);
        CHECK(stock_cpuid_answer(&image,outside[i],0,1,2,w)==StockCpuidUnlisted && !w[0] && !w[1] && !w[2] && !w[3]);
    }
    /* A count of 0 or above 255, or an index that is not below the count, is
     * refused, not clamped, and nothing is written: for a leaf of the table
     * and for one of the machine. */
    static const struct { unsigned k, n; } bad[]={{0,0},{0,256},{255,256},{1,1},{2,2},{255,255},{8,3},{0,0xffffffffu}};
    for (unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);++i) for (unsigned taken=0;taken<2;++taken) {
        static const uint32_t left[4]={0xa5a5a5a5,0xa5a5a5a5,0xa5a5a5a5,0xa5a5a5a5};
        memcpy(w,left,sizeof w);
        CHECK(stock_cpuid_answer(&image,taken ? 0x80000002u : 1u,0,bad[i].k,bad[i].n,w)==StockCpuidBadVcpu && !memcmp(w,left,sizeof w));
    }
    puts("stock exit cpuid: PASS (table exact; hypervisor range zero; name and caches the machine's, one L3; outside leaves have no row; "
         "one vCPU, 2..255 per Table E-5; topology leaves for 1..255 and absent; every machine bit masked)");
    return 0;
}
