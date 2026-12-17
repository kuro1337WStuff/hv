/** @file Host control for the BSP's bounded waits and its side of the
 * record handoff (firmware/stock_smp_wait.h) with synthetic clocks: one
 * that advances, one that stands still, one that is slower than the poll
 * budget assumes. The loop under test is the loop the firmware runs. */
#include <stdio.h>
#include "../../firmware/stock_smp_wait.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

/* Clock that advances one tick every `polls_per_tick` readings; 0 = stalled. */
typedef struct { uint64_t now, polls_per_tick, reads; } Clock;
static uint64_t clock_read(void *ctx)
{
    Clock *c=ctx; ++c->reads;
    if (c->polls_per_tick && !(c->reads%c->polls_per_tick)) ++c->now;
    return c->now;
}
/* Condition that becomes true at its `at`-th evaluation; 0 = never. */
typedef struct { uint64_t at, calls; } Cond;
static int cond_met(void *arg) { Cond *c=arg; return ++c->calls==c->at; }

/* The wait as it was before the poll bound: the reference clock alone
 * decides. Returns 0 if it is still waiting after `cap` readings, which on
 * the BSP is a boot that never continues. */
static int clock_only_wait(Clock *c, uint64_t ticks, uint64_t cap)
{
    for (uint64_t t0=clock_read(c); clock_read(c)-t0<ticks;) if (c->reads>=cap) return 0;
    return 1;
}

int main(void)
{
    /* Poll primitive: boundary of the clock bound, the poll budget, wrap. */
    { StockSmpWait w=stock_smp_wait_begin(1000,100,5);
      CHECK(stock_smp_wait_poll(&w,1000)==StockSmpWaitRunning && stock_smp_wait_poll(&w,1099)==StockSmpWaitRunning && w.spins==3);
      CHECK(stock_smp_wait_poll(&w,1100)==StockSmpWaitElapsed && w.spins==3);
      for (unsigned i=0;i<3;++i) CHECK(stock_smp_wait_poll(&w,1050)==StockSmpWaitRunning);
      CHECK(!w.spins && stock_smp_wait_poll(&w,1050)==StockSmpWaitSpun && stock_smp_wait_poll(&w,1099)==StockSmpWaitSpun);
      w=stock_smp_wait_begin(~UINT64_C(0)-4,10,8);                    /* counter wraps during the wait */
      CHECK(stock_smp_wait_poll(&w,~UINT64_C(0))==StockSmpWaitRunning && stock_smp_wait_poll(&w,4)==StockSmpWaitRunning &&
            stock_smp_wait_poll(&w,5)==StockSmpWaitElapsed);
      w=stock_smp_wait_begin(7,0,0); CHECK(stock_smp_wait_poll(&w,7)==StockSmpWaitElapsed);  /* zero delay */
      w=stock_smp_wait_begin(7,1,0); CHECK(stock_smp_wait_poll(&w,7)==StockSmpWaitSpun); }   /* no budget */
    CHECK(stock_smp_wait_spins(0)==STOCK_SMP_WAIT_SPIN_FLOOR &&
          stock_smp_wait_spins(10000000)==10000000*STOCK_SMP_WAIT_SPINS_PER_TICK+STOCK_SMP_WAIT_SPIN_FLOOR &&
          stock_smp_wait_spins(~UINT64_C(0))==~UINT64_C(0) && stock_smp_wait_spins(~UINT64_C(0)/2)==~UINT64_C(0));

    /* The three waits of stock_smp.h, each on an advancing clock: the
     * clock decides and the poll budget is not reached, including at the
     * slowest clock the budget allows (two polls per tick). */
    const uint64_t delays[]={100000,2000,1000000,10000000}; /* 10 ms, 200 us, 100 ms, 1 s */
    for (unsigned d=0;d<4;++d) for (uint64_t per=1;per<=STOCK_SMP_WAIT_SPINS_PER_TICK;++per) {
        Clock c={500,per,0};
        CHECK(stock_smp_wait_until(clock_read,&c,delays[d],0,0)==StockSmpWaitElapsed);
        CHECK(c.now-500>=delays[d] && c.now-500<=delays[d]+1 && c.reads<=stock_smp_wait_spins(delays[d])+2);
    }
    /* A condition that turns true ends the wait at once, before the clock. */
    { Clock c={0,1,0}; Cond k={40,0};
      CHECK(stock_smp_wait_until(clock_read,&c,10000000,cond_met,&k)==StockSmpWaitMet && k.calls==40 && c.reads==40); }
    /* A condition that never turns true: the clock ends the wait. */
    { Clock c={0,1,0}; Cond k={0,0};
      CHECK(stock_smp_wait_until(clock_read,&c,1000000,cond_met,&k)==StockSmpWaitElapsed && c.now>=1000000 && k.calls>=1000000); }

    /* Stalled reference clock. Before the poll bound each of these waits
     * depended on the clock alone and did not end: the old loop is still
     * waiting after ten times the budget. */
    for (unsigned d=0;d<4;++d) {
        const uint64_t budget=stock_smp_wait_spins(delays[d]);
        Clock stuck={12345,0,0};
        CHECK(!clock_only_wait(&stuck,delays[d],10*budget) && stuck.now==12345);
        /* Now: ends by the poll count, says so, and never claims the time passed. */
        Clock c={12345,0,0}; Cond k={0,0};
        CHECK(stock_smp_wait_until(clock_read,&c,delays[d],0,0)==StockSmpWaitSpun && c.reads==budget+2 && c.now==12345);
        c.reads=0;
        CHECK(stock_smp_wait_until(clock_read,&c,delays[d],cond_met,&k)==StockSmpWaitSpun && c.reads==budget+2 && k.calls==budget+1);
    }
    /* A condition met on a stalled clock is still seen. */
    { Clock c={0,0,0}; Cond k={3000,0};
      CHECK(stock_smp_wait_until(clock_read,&c,100000,cond_met,&k)==StockSmpWaitMet && k.calls==3000); }
    /* A clock that starts and then stops mid-wait. */
    { Clock c={0,1,0}; StockSmpWait w=stock_smp_wait_begin(clock_read(&c),1000,stock_smp_wait_spins(1000));
      StockSmpWaitState s=StockSmpWaitRunning; uint64_t polls=0;
      while (s==StockSmpWaitRunning) { if (c.now==500) c.polls_per_tick=0; s=stock_smp_wait_poll(&w,clock_read(&c)); ++polls; }
      CHECK(s==StockSmpWaitSpun && c.now==500 && polls==stock_smp_wait_spins(1000)+1); }
    /* The budget is an assumption about poll cost, and this is its edge: a
     * clock that needs three polls per tick is outside it, and a long wait
     * on it ends as Spun, short of the requested time. The caller reports
     * that by name instead of using it as a delay. */
    { Clock c={0,3,0};
      CHECK(stock_smp_wait_until(clock_read,&c,10000000,0,0)==StockSmpWaitSpun && c.now<10000000); }

    /* Record handoff, BSP side. States as in stock_smp.h: 0 waiting,
     * 1 started, 2 done, 3 abandoned. */
    { volatile long s=0;
      CHECK(stock_smp_record_close(&s,2,3)==0 && s==3);              /* never arrived: closed */
      /* ... and the owner's claim (waiting -> started) now fails. */
      CHECK(_InterlockedCompareExchange(&s,1,0)==3 && s==3);
      s=1; CHECK(stock_smp_record_close(&s,2,3)==1 && s==3);         /* arrived, not finished: closed */
      CHECK(_InterlockedCompareExchange(&s,2,1)==3 && s==3);         /* the owner's publish fails */
      s=2; CHECK(stock_smp_record_close(&s,2,3)==2 && s==2); }       /* published: left alone */
    puts("stock SMP waits: clock bound, poll bound on a stalled, stopping and too-slow clock for the 4 wait lengths (clock-only loop does not end), condition, counter wrap; record close: PASS");
    return 0;
}
