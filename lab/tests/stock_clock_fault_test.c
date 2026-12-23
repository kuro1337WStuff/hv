/* Host contract test for the rules of the two clock-fault images
 * (firmware/stock_clock_fault.h). The header is pure: no VM, device or UEFI.
 * It covers the rules only, not their call sites in stock_uefi.h (that of
 * clock-fault-cross is in stock_run_smp_test.c) and not an image.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_clock_fault_test.c /Fobuild\stock_clock_fault_test.obj /Febuild\stock_clock_fault_test.exe */
#include <stdint.h>
#include <stdio.h>
#include "../../firmware/stock_clock_fault.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

enum { Streak=64, Back=1000 }; /* stated here, not taken from the header */
/* Two instructions at low addresses, the last page of the lower half of the
 * address space, and two addresses of the upper half. */
static const uint64_t Rip=UINT64_C(0x140001000), Other=UINT64_C(0x140001002), LowTop=UINT64_C(0x00007ffffffff000);
static const uint64_t High=UINT64_C(0xfffff80000001000), HighLow=UINT64_C(0xffff800000000000);

/* A true clock that the rule cannot produce by accident: it starts high and
 * every exit is 137 ticks after the one before it. */
static uint64_t true_tsc(uint64_t seq) { return UINT64_C(0x5000000000)+seq*137; }

/* One RDTSC exit at `seq`, at privilege level `cpl`, from `rip`. Returns the
 * value handed out and checks nothing itself. */
static uint64_t rd(StockClockFault *f, uint64_t seq, unsigned cpl, uint64_t rip)
{
    return stock_clock_fault_tsc(f,seq,cpl,rip,true_tsc(seq));
}

/* `count` consecutive exits at `cpl` from `rip`, the first at `*seq`. Returns
 * how many of them did not get the true value; `*seq` ends on the next free
 * number. */
static unsigned run(StockClockFault *f, uint64_t *seq, unsigned cpl, uint64_t rip, unsigned count)
{
    unsigned odd=0;
    for (unsigned i=0;i<count;++i,++*seq) if (rd(f,*seq,cpl,rip)!=true_tsc(*seq)) ++odd;
    return odd;
}

int main(void)
{
    CHECK(STOCK_CLOCK_FAULT_STREAK==Streak && STOCK_CLOCK_FAULT_BACK==Back);

    /* No fault in 63 consecutive exits at CPL 3 and one RIP; the 64th is
     * exactly 1000 ticks below the value handed out before it. The numbering
     * starts at 1, as the run loop's does, and at any other number alike. */
    for (uint64_t first=1; first<=UINT64_C(900001); first+=UINT64_C(900000)) {
        StockClockFault f={0};
        uint64_t seq=first;
        CHECK(run(&f,&seq,3,Rip,Streak-1)==0 && f.injected==0);
        const uint64_t before=true_tsc(seq-1);
        CHECK(f.last_value==before);
        const uint64_t faulted=rd(&f,seq,3,Rip);
        CHECK(faulted<before && before-faulted==Back && f.injected==1 && f.last_value==faulted);
        /* The value after a fault is the true one, and above the faulted one. */
        ++seq;
        const uint64_t after=rd(&f,seq,3,Rip);
        CHECK(after==true_tsc(seq) && after>faulted && f.injected==1);
        /* It repeats: 63 more true values, counting the one above, then the
         * next fault, again 1000 below its predecessor; and a third time. */
        ++seq;
        for (unsigned round=2; round<=3; ++round) {
            CHECK(run(&f,&seq,3,Rip,round==2 ? Streak-2 : Streak-1)==0 && f.injected==round-1);
            CHECK(rd(&f,seq,3,Rip)==true_tsc(seq-1)-Back && f.injected==round);
            ++seq;
        }
    }

    /* Another exit kind between two RDTSC exits takes a number, so the next
     * RDTSC exit is not consecutive: the count restarts there. Tried one
     * exit before the fault and early in the streak. */
    for (unsigned at=1; at<Streak; at+=Streak-2) {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,3,Rip,at)==0);
        ++seq; /* the other exit */
        CHECK(run(&f,&seq,3,Rip,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,3,Rip)==true_tsc(seq-1)-Back && f.injected==1);
    }
    /* A gap of any size restarts it, also back to an earlier number. */
    {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,3,Rip,Streak-1)==0);
        seq+=1000;
        CHECK(run(&f,&seq,3,Rip,Streak-1)==0);
        seq=1;
        CHECK(run(&f,&seq,3,Rip,Streak-1)==0 && f.injected==0);
        /* The same number twice is not the next exit either. */
        --seq;
        CHECK(run(&f,&seq,3,Rip,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,3,Rip)!=true_tsc(seq) && f.injected==1);
    }

    /* A different RIP restarts the count, with consecutive numbers: a loop
     * that alternates between two RDTSC instructions never gets a fault, and
     * after a change the full streak is counted at the new RIP. */
    {
        StockClockFault f={0};
        uint64_t seq=1;
        for (unsigned i=0;i<3*Streak;++i,++seq) CHECK(rd(&f,seq,3,i&1 ? Other : Rip)==true_tsc(seq));
        CHECK(f.injected==0);
        CHECK(run(&f,&seq,3,Rip,Streak-1)==0);
        CHECK(run(&f,&seq,3,Other,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,3,Other)==true_tsc(seq-1)-Back && f.injected==1);
    }

    /* Only CPL 3 counts. A loop at CPL 0, 1 or 2 never gets a fault, however
     * long and at a low address too, and does not open a streak: the CPL 3
     * loop after it, at the same RIP, needs all 64 exits. */
    for (unsigned cpl=0; cpl<3; ++cpl) {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,cpl,Rip,Streak)==0 && f.injected==0);
        CHECK(run(&f,&seq,cpl,Rip,10*Streak)==0 && f.injected==0);
        CHECK(run(&f,&seq,cpl,High,10*Streak)==0 && f.injected==0);
        CHECK(run(&f,&seq,cpl,Rip,Streak-1)==0);
        CHECK(run(&f,&seq,3,Rip,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,3,Rip)==true_tsc(seq-1)-Back && f.injected==1);
    }
    /* A CPL 0 exit in the middle of a CPL 3 streak restarts it and gets the
     * true value itself. Same RIP and consecutive numbers: only the
     * privilege level differs. */
    for (unsigned at=1; at<Streak; at+=Streak-2) {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,3,Rip,at)==0);
        CHECK(run(&f,&seq,0,Rip,1)==0);
        CHECK(run(&f,&seq,3,Rip,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,3,Rip)==true_tsc(seq-1)-Back && f.injected==1);
    }
    /* CPL 3 counts at any address, in either half of the address space. */
    {
        const uint64_t where[]={ 0x1000, Rip, LowTop, HighLow, High };
        for (unsigned i=0; i<sizeof where/sizeof *where; ++i) {
            StockClockFault f={0};
            uint64_t seq=1;
            CHECK(run(&f,&seq,3,where[i],Streak-1)==0 && f.injected==0);
            CHECK(rd(&f,seq,3,where[i])==true_tsc(seq-1)-Back && f.injected==1);
        }
    }

    /* `injected` counts the faults of a long loop: one per 64 exits. */
    {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,3,Rip,10*Streak+5)==10 && f.injected==10);
    }

    /* A previous value below the step gives 0, not a wrapped number. */
    for (uint64_t previous=0; previous<=Back; previous+=Back/2-1) {
        StockClockFault f={0};
        for (uint64_t seq=1; seq<Streak; ++seq) CHECK(stock_clock_fault_tsc(&f,seq,3,Rip,previous)==previous);
        CHECK(stock_clock_fault_tsc(&f,Streak,3,Rip,previous+1)==0 && f.injected==1 && f.last_value==0);
    }
    {
        StockClockFault f={0};
        for (uint64_t seq=1; seq<Streak; ++seq) (void)stock_clock_fault_tsc(&f,seq,3,Rip,Back);
        CHECK(stock_clock_fault_tsc(&f,Streak,3,Rip,Back+1)==0 && f.injected==1);
        f=(StockClockFault){0};
        for (uint64_t seq=1; seq<Streak; ++seq) (void)stock_clock_fault_tsc(&f,seq,3,Rip,Back+1);
        CHECK(stock_clock_fault_tsc(&f,Streak,3,Rip,Back+2)==1 && f.injected==1);
    }

    /* clock-fault-cross: programs on vCPU 1 are 1 ms late, always by the same
     * amount; its kernel and the other vCPUs are not. Never below 0. */
    CHECK(STOCK_CLOCK_LAG_VCPU==1 && STOCK_CLOCK_LAG_TICKS==250000);
    for (unsigned cpl=0; cpl<=3; ++cpl) for (uint32_t vcpu=0; vcpu<4; ++vcpu) {
        const uint64_t late=cpl==3 && vcpu==1 ? 250000 : 0;
        CHECK(stock_clock_lag_tsc(vcpu,cpl,High)==High-late);
        CHECK(stock_clock_lag_tsc(vcpu,cpl,High+1)==High+1-late);
        CHECK(stock_clock_lag_tsc(vcpu,cpl,250001)==250001-late);
        CHECK(stock_clock_lag_tsc(vcpu,cpl,249999)==(late ? 0 : 249999));
    }

    puts("stock clock fault: PASS (none in 63 exits; 64th is 1000 below its predecessor; true value after; a gap, another RIP or an exit below CPL 3 restarts; no fault below CPL 3; CPL 3 counts at any address; repeats; small previous value gives 0)");
    return 0;
}
