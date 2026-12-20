/* Host contract test for the rule of the clock-fault image
 * (firmware/stock_clock_fault.h). The header is pure: no VM, device or UEFI.
 * It covers the rule only, not its call site in stock_uefi.h and not an image.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_clock_fault_test.c /Fobuild\stock_clock_fault_test.obj /Febuild\stock_clock_fault_test.exe */
#include <stdint.h>
#include <stdio.h>
#include "../../firmware/stock_clock_fault.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

enum { Streak=64, Back=1000 }; /* stated here, not taken from the header */
/* Two instructions of a user-mode program, the highest user-mode page, and
 * kernel-half addresses: a typical one and the lowest canonical one. */
static const uint64_t Rip=UINT64_C(0x140001000), Other=UINT64_C(0x140001002), UserTop=UINT64_C(0x00007ffffffff000);
static const uint64_t Kernel=UINT64_C(0xfffff80000001000), KernelLow=UINT64_C(0xffff800000000000);

/* A true clock that the rule cannot produce by accident: it starts high and
 * every exit is 137 ticks after the one before it. */
static uint64_t true_tsc(uint64_t seq) { return UINT64_C(0x5000000000)+seq*137; }

/* One RDTSC exit at `seq` from `rip`. Returns the value handed out and
 * checks nothing itself. */
static uint64_t rd(StockClockFault *f, uint64_t seq, uint64_t rip) { return stock_clock_fault_tsc(f,seq,rip,true_tsc(seq)); }

/* `count` consecutive exits from `rip`, the first at `*seq`. Returns how many
 * of them did not get the true value; `*seq` ends on the next free number. */
static unsigned run(StockClockFault *f, uint64_t *seq, uint64_t rip, unsigned count)
{
    unsigned odd=0;
    for (unsigned i=0;i<count;++i,++*seq) if (rd(f,*seq,rip)!=true_tsc(*seq)) ++odd;
    return odd;
}

int main(void)
{
    CHECK(STOCK_CLOCK_FAULT_STREAK==Streak && STOCK_CLOCK_FAULT_BACK==Back);

    /* No fault in 63 consecutive exits at one RIP; the 64th is exactly
     * 1000 ticks below the value handed out before it. The numbering starts
     * at 1, as the run loop's does, and at any other number alike. */
    for (uint64_t first=1; first<=UINT64_C(900001); first+=UINT64_C(900000)) {
        StockClockFault f={0};
        uint64_t seq=first;
        CHECK(run(&f,&seq,Rip,Streak-1)==0 && f.injected==0);
        const uint64_t before=true_tsc(seq-1);
        CHECK(f.last_value==before);
        const uint64_t faulted=rd(&f,seq,Rip);
        CHECK(faulted<before && before-faulted==Back && f.injected==1 && f.last_value==faulted);
        /* The value after a fault is the true one, and above the faulted one. */
        ++seq;
        const uint64_t after=rd(&f,seq,Rip);
        CHECK(after==true_tsc(seq) && after>faulted && f.injected==1);
        /* It repeats: 63 more true values, counting the one above, then the
         * next fault, again 1000 below its predecessor; and a third time. */
        ++seq;
        for (unsigned round=2; round<=3; ++round) {
            CHECK(run(&f,&seq,Rip,round==2 ? Streak-2 : Streak-1)==0 && f.injected==round-1);
            CHECK(rd(&f,seq,Rip)==true_tsc(seq-1)-Back && f.injected==round);
            ++seq;
        }
    }

    /* Another exit kind between two RDTSC exits takes a number, so the next
     * RDTSC exit is not consecutive: the count restarts there. Tried one
     * exit before the fault and early in the streak. */
    for (unsigned at=1; at<Streak; at+=Streak-2) {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,Rip,at)==0);
        ++seq; /* the other exit */
        CHECK(run(&f,&seq,Rip,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,Rip)==true_tsc(seq-1)-Back && f.injected==1);
    }
    /* A gap of any size restarts it, also back to an earlier number. */
    {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,Rip,Streak-1)==0);
        seq+=1000;
        CHECK(run(&f,&seq,Rip,Streak-1)==0);
        seq=1;
        CHECK(run(&f,&seq,Rip,Streak-1)==0 && f.injected==0);
        /* The same number twice is not the next exit either. */
        --seq;
        CHECK(run(&f,&seq,Rip,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,Rip)!=true_tsc(seq) && f.injected==1);
    }

    /* A different RIP restarts the count, with consecutive numbers: a loop
     * that alternates between two RDTSC instructions never gets a fault, and
     * after a change the full streak is counted at the new RIP. */
    {
        StockClockFault f={0};
        uint64_t seq=1;
        for (unsigned i=0;i<3*Streak;++i,++seq) CHECK(rd(&f,seq,i&1 ? Other : Rip)==true_tsc(seq));
        CHECK(f.injected==0);
        CHECK(run(&f,&seq,Rip,Streak-1)==0);
        CHECK(run(&f,&seq,Other,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,Other)==true_tsc(seq-1)-Back && f.injected==1);
    }

    /* Only user-mode loops count. A loop in the kernel half of the address
     * space never gets a fault, however long, and does not open a streak:
     * the user-mode loop after it needs all 64 exits. */
    {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,Kernel,Streak)==0 && f.injected==0);
        CHECK(run(&f,&seq,Kernel,10*Streak)==0 && f.injected==0);
        CHECK(run(&f,&seq,KernelLow,10*Streak)==0 && f.injected==0);
        CHECK(run(&f,&seq,Rip,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,Rip)==true_tsc(seq-1)-Back && f.injected==1);
    }
    /* A kernel-half exit in the middle of a user-mode streak restarts it
     * and gets the true value itself. */
    for (unsigned at=1; at<Streak; at+=Streak-2) {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,Rip,at)==0);
        CHECK(run(&f,&seq,Kernel,1)==0);
        CHECK(run(&f,&seq,Rip,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,Rip)==true_tsc(seq-1)-Back && f.injected==1);
    }
    /* The whole user half counts, up to its last page. */
    {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,UserTop,Streak-1)==0 && f.injected==0);
        CHECK(rd(&f,seq,UserTop)==true_tsc(seq-1)-Back && f.injected==1);
    }

    /* `injected` counts the faults of a long loop: one per 64 exits. */
    {
        StockClockFault f={0};
        uint64_t seq=1;
        CHECK(run(&f,&seq,Rip,10*Streak+5)==10 && f.injected==10);
    }

    /* A previous value below the step gives 0, not a wrapped number. */
    for (uint64_t previous=0; previous<=Back; previous+=Back/2-1) {
        StockClockFault f={0};
        for (uint64_t seq=1; seq<Streak; ++seq) CHECK(stock_clock_fault_tsc(&f,seq,Rip,previous)==previous);
        CHECK(stock_clock_fault_tsc(&f,Streak,Rip,previous+1)==0 && f.injected==1 && f.last_value==0);
    }
    {
        StockClockFault f={0};
        for (uint64_t seq=1; seq<Streak; ++seq) (void)stock_clock_fault_tsc(&f,seq,Rip,Back);
        CHECK(stock_clock_fault_tsc(&f,Streak,Rip,Back+1)==0 && f.injected==1);
        f=(StockClockFault){0};
        for (uint64_t seq=1; seq<Streak; ++seq) (void)stock_clock_fault_tsc(&f,seq,Rip,Back+1);
        CHECK(stock_clock_fault_tsc(&f,Streak,Rip,Back+2)==1 && f.injected==1);
    }

    puts("stock clock fault: PASS (none in 63 exits; 64th is 1000 below its predecessor; true value after; a gap, another RIP or a kernel RIP restarts; no fault at a kernel RIP; repeats; small previous value gives 0)");
    return 0;
}
