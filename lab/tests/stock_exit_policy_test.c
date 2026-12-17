/* Host-only: VMCB01 intercept policy table, IOPM and the "was this exit
 * requested" rule. AMD APM vol. 2 (24593 r3.46) Table B-1, Appendix C, §15.10.1.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_exit_policy_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_exit_policy.h"
#include "../../firmware/stock_exit_table.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

static uint8_t iopm[StockIopmBytes+16];

int main(void)
{
    /* The vectors are exactly the OR of the rows; no bit is owned twice and
     * every row sits at one of the five table-driven offsets. */
    uint32_t sum[5]={0,0,0,0,0};
    for (unsigned i=0;i<StockInterceptRowCount;++i) {
        const StockInterceptRow *r=&stock_intercept_rows[i];
        CHECK(r->mask && r->name && r->name[0] && r->why && r->why[0]);
        CHECK(r->offset==0x000 || r->offset==0x004 || r->offset==0x008 || r->offset==0x00c || r->offset==0x010);
        CHECK(!(sum[r->offset/4]&r->mask));
        sum[r->offset/4]|=r->mask;
    }
    CHECK(sum[0]==STOCK_POLICY_VECTOR0 && sum[1]==STOCK_POLICY_VECTOR1 && sum[2]==STOCK_POLICY_VECTOR2 &&
          sum[3]==STOCK_POLICY_VECTOR3 && sum[4]==STOCK_POLICY_VECTOR4);

    /* Values of base c26ac33 (stock_cpu_controls), written out bit by bit
     * from Table B-1, with one deliberate difference: vector 3 bit 17 (POPF). */
    CHECK(STOCK_POLICY_VECTOR0==((1u<<8)|(1u<<20)|(1u<<24)));
    CHECK(STOCK_POLICY_VECTOR1==0xffffffffu && STOCK_POLICY_VECTOR2==0xffffffffu);
    const uint32_t base_vector3=(1u<<17)|0x0fu|(3u<<14)|(1u<<18)|(1u<<19)|(1u<<22)|(1u<<24)|(0x3fu<<26);
    CHECK(STOCK_POLICY_VECTOR3==(base_vector3&~(1u<<17)));
    CHECK(!(STOCK_POLICY_VECTOR3&(1u<<17)) && !(STOCK_POLICY_VECTOR3&(1u<<16))); /* POPF, PUSHF not requested */
    CHECK(STOCK_POLICY_VECTOR4==0x7fffu);
    CHECK(STOCK_POLICY_VECTOR4&1u);        /* VMRUN intercept is mandatory (APM §15.5.1) */
    CHECK(STOCK_POLICY_VECTOR4&(1u<<1));   /* VMMCALL is vector 4 bit 1 */
    CHECK((STOCK_POLICY_VECTOR3&((1u<<18)|(1u<<27)|(1u<<28)|(1u<<31)))==((1u<<18)|(1u<<27)|(1u<<28)|(1u<<31)));

    /* Vector 5 is gated: only the three host-reported bits may appear. */
    uint32_t v[6]={1,1,1,1,1,1}, untouched[6]={1,1,1,1,1,1};
    CHECK(!stock_policy_vectors(1u<<1,v) && !memcmp(v,untouched,sizeof(v)));
    CHECK(!stock_policy_vectors(1u<<6,v) && !stock_policy_vectors(0x80000000u,v) && !stock_policy_vectors(0,0));
    CHECK(stock_policy_vectors(0x15,v) && v[0]==STOCK_POLICY_VECTOR0 && v[3]==STOCK_POLICY_VECTOR3 &&
          v[4]==STOCK_POLICY_VECTOR4 && v[5]==0x15);

    /* Appendix C: exit code = bit position in the intercept vectors. Every
     * requested bit of vectors 0-5 must name a Table C-1 code, so no
     * requested intercept can arrive as an unlisted EXITCODE. */
    unsigned requested=0;
    for (uint64_t code=0;code<0xc0;++code) {
        int want=(v[code>>5]>>(code&31))&1;
        CHECK(stock_policy_requested(code,v)==want);
        if (want) { ++requested; CHECK(stock_exit_kind(code)!=StockExitUnlisted); }
    }
    CHECK(requested==3+32+32+16+15+3);
    /* Exits the base handled are all requested... */
    static const uint64_t taken[]={0x08,0x18,0x14,0x20,0x27,0x30,0x37,0x4e,0x6e,0x72,0x78,0x7b,0x7c,0x89,0x400};
    for (unsigned i=0;i<sizeof(taken)/sizeof(taken[0]);++i) CHECK(stock_policy_requested(taken[i],v));
    CHECK(stock_policy_requested(~UINT64_C(0),v)); /* VMEXIT_INVALID needs no request */
    /* ...and codes of intercepts L1 never sets are not: POPF, PUSHF, CR0/CR3
     * access, descriptor tables, IRET, INTn, PAUSE, INVLPG, VINTR, EFER/CR
     * write traps, BUSLOCK, IDLE_HLT, AVIC, VMGEXIT, PML, SEV-ES codes. */
    static const uint64_t never[]={0x71,0x70,0x00,0x03,0x10,0x13,0x65,0x66,0x6d,0x74,0x75,0x77,0x79,0x64,
        0x8f,0x90,0x93,0x94,0xa5,0xa6,0x401,0x402,0x403,0x407,0xf0000000ull,~UINT64_C(1),~UINT64_C(5),0xc0,0x3ff};
    for (unsigned i=0;i<sizeof(never)/sizeof(never[0]);++i) CHECK(!stock_policy_requested(never[i],v));
    /* A host without INVLPGB/INVPCID/TLBSYNC requests none of A0h-A4h. */
    CHECK(stock_policy_vectors(0,v));
    for (uint64_t code=0xa0;code<=0xa6;++code) CHECK(!stock_policy_requested(code,v));

    /* IOPM: the board row intercepts all 64 K ports and the 3-bit tail; the
     * builder writes exactly 12 KiB. A pass-through row opens only its ports. */
    CHECK(StockPortRowCount==1 && stock_port_rows[0].first==0 && stock_port_rows[0].last==0xffff && stock_port_rows[0].intercept);
    memset(iopm,0x5a,sizeof(iopm));
    stock_policy_build_iopm(iopm,stock_port_rows,StockPortRowCount);
    for (unsigned i=0;i<StockIopmBytes;++i) CHECK(iopm[i]==0xff);
    for (unsigned i=StockIopmBytes;i<sizeof(iopm);++i) CHECK(iopm[i]==0x5a);
    static const StockPortRow open[]={{0x0000,0xffff,1,"board"},{0x0080,0x0080,0,"test"},{0x03f8,0x03ff,0,"test"}};
    stock_policy_build_iopm(iopm,open,3);
    for (unsigned port=0;port<0x10000;++port) {
        int intercept=(iopm[port>>3]>>(port&7))&1;
        CHECK(intercept==!(port==0x80 || (port>=0x3f8 && port<=0x3ff)));
    }
    for (unsigned i=0x2000;i<StockIopmBytes;++i) CHECK(iopm[i]==0xff);
    puts("stock exit policy: PASS (vectors = table; POPF not requested; unrequested codes named; IOPM built)");
    return 0;
}
