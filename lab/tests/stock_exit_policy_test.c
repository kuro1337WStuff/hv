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
     * from Table B-1, with these deliberate differences: vector 3 bit 17
     * (POPF) and vector 4 bit 8 (ICEBP), which had no handler, so the first
     * guest POPF or INT1 ended the run; and in vector 2 the exception
     * intercepts of #BP, #OF and #PF, which the processor delivers. */
    CHECK(STOCK_POLICY_VECTOR0==((1u<<8)|(1u<<20)|(1u<<24)));
    CHECK(STOCK_POLICY_VECTOR1==0xffffffffu);
    /* Vector 2 (008h): exactly bits 3, 4 and 14 left the base value
     * FFFFFFFFh; the other 29 exception intercepts are unchanged. */
    CHECK(STOCK_POLICY_VECTOR2==(0xffffffffu^((1u<<3)|(1u<<4)|(1u<<14)))); /* FFFFBFE7h */
    /* The predicate that allows the entry stub's CR8 loop is true when the
     * mask in effect equals the policy and for no other value: not the base
     * value, not zero, not the policy with any one bit flipped. It is not
     * the guard against an injection in that entry, since injecting vector
     * 3, 4 or 14 clears no bit; that guard is `submitted` in
     * stock_event_fast_tpr (stock_event_test.c). */
    CHECK(stock_policy_exceptions_whole(STOCK_POLICY_VECTOR2) && !stock_policy_exceptions_whole(0xffffffffu) &&
          !stock_policy_exceptions_whole(0));
    for (unsigned bit=0;bit<32;++bit) CHECK(!stock_policy_exceptions_whole(STOCK_POLICY_VECTOR2^(1u<<bit)));
    const uint32_t base_vector3=(1u<<17)|0x0fu|(3u<<14)|(1u<<18)|(1u<<19)|(1u<<22)|(1u<<24)|(0x3fu<<26);
    CHECK(STOCK_POLICY_VECTOR3==(base_vector3&~(1u<<17)));
    CHECK(!(STOCK_POLICY_VECTOR3&(1u<<17)) && !(STOCK_POLICY_VECTOR3&(1u<<16))); /* POPF, PUSHF not requested */
    /* Vector 4 (010h): exactly the ICEBP bit left the base value; the other
     * fourteen requests, bits 0-7 and 9-14, are unchanged. Without the
     * intercept the processor delivers the INT1 #DB itself, and that event
     * does not raise the #DB exception intercept (APM §15.9 Table 15-7,
     * §15.12.2), so EXITCODE 88h is not expected from this policy. */
    CHECK(STOCK_POLICY_VECTOR4==0x7effu);
    CHECK((STOCK_POLICY_VECTOR4^0x7fffu)==(1u<<8)); /* base value 7FFFh */
    CHECK(!(STOCK_POLICY_VECTOR4&(1u<<8)));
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
    CHECK(requested==3+32+29+16+14+3);
    /* Exits the base handled are all requested, except the three exception
     * intercepts that were dropped (below)... */
    static const uint64_t taken[]={0x08,0x18,0x14,0x20,0x27,0x30,0x37,0x41,0x46,0x48,0x4d,0x6e,0x72,0x78,0x7b,0x7c,0x7f,0x89,0x400};
    for (unsigned i=0;i<sizeof(taken)/sizeof(taken[0]);++i) CHECK(stock_policy_requested(taken[i],v));
    CHECK(stock_policy_requested(~UINT64_C(0),v)); /* VMEXIT_INVALID needs no request */
    /* ...and codes of intercepts L1 never sets are not: POPF, PUSHF, ICEBP,
     * CR0/CR3 access, descriptor tables, IRET, INTn, PAUSE, INVLPG, VINTR,
     * EFER/CR write traps, BUSLOCK, IDLE_HLT, AVIC, VMGEXIT, PML, SEV-ES
     * codes. */
    static const uint64_t never[]={0x71,0x70,0x88,0x00,0x03,0x10,0x13,0x65,0x66,0x6d,0x74,0x75,0x77,0x79,0x64,
        0x8f,0x90,0x93,0x94,0xa5,0xa6,0x401,0x402,0x403,0x407,0xf0000000ull,~UINT64_C(1),~UINT64_C(5),0xc0,0x3ff};
    for (unsigned i=0;i<sizeof(never)/sizeof(never[0]);++i) CHECK(!stock_policy_requested(never[i],v));
    /* 88h is the only code of vector 4 that stopped being requested: its
     * neighbours 87h (RDTSCP) and 89h (WBINVD) still are, and so is every
     * code 80h-8Eh but this one. If 88h arrives anyway it still has its
     * Table C-1 row and name, so the stop that contains it is a named one
     * (the dispatcher's refusal is pinned in stock_exit_dispatch_test). */
    for (uint64_t code=0x80;code<=0x8e;++code) CHECK(stock_policy_requested(code,v)==(code!=0x88));
    CHECK(stock_exit_kind(0x88)==StockExitOther && !strcmp(stock_exit_find(0x88)->name,"VMEXIT_ICEBP"));
    /* 43h (#BP), 44h (#OF) and 4Eh (#PF) are the only exception codes that
     * are not requested: every other code 40h-5Fh still is. Each keeps its
     * Table C-1 row, name and kind, so one that arrives anyway is a named
     * stop (pinned in stock_exit_dispatch_test). */
    for (uint64_t code=0x40;code<=0x5f;++code)
        CHECK(stock_policy_requested(code,v)==(code!=0x43 && code!=0x44 && code!=0x4e));
    CHECK(stock_exit_kind(0x4e)==StockExitException && stock_exit_kind(0x43)==StockExitException &&
          stock_exit_kind(0x44)==StockExitException);
    CHECK(!strcmp(stock_exit_find(0x4e)->name,stock_exit_find(0x4d)->name) && stock_exit_find(0x4e)->first<=0x43);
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
    puts("stock exit policy: PASS (vectors = table; POPF, ICEBP, #BP, #OF and #PF not requested; unrequested codes named; IOPM built)");
    return 0;
}
