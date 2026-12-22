/** @file Host control for the board lock (firmware/stock_board_lock.h).
 * Part 1 explores every interleaving of three processors that each take the
 * lock twice, built from the firmware's own draw, poll and release
 * functions, and checks: one holder at a time, entry in order of arrival,
 * no state in which every waiter waits for a ticket that nobody will serve,
 * and no entry after a holder raised the stop flag. Two deliberately broken
 * variants must each be caught. Steps are interleaved in one order that all
 * processors see; the memory-ordering argument for that is in the header.
 * Part 2 runs the firmware's acquire loop against synthetic clocks and
 * simulated holders that advance from inside the clock and stop callbacks:
 * per-hold bound, poll bound, backward clock, stop flag, holder report. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/stock_board_lock.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

/* ---- Part 1: interleavings ---- */
enum { Procs=3, Rounds=2 };
enum { P_DRAW, P_FIRST_READ, P_SECOND_READ, P_POLL, P_HELD, P_DONE };
typedef struct {
    StockBoardLock lock;
    uint8_t stop, holder_stopped, entries, draws;
    struct {
        StockBoardLockWaiter w;
        uint32_t serving;
        uint8_t pc, rounds, arrival, stopped;
    } p[Procs];
} State;
static struct { int no_release, flag_first, may_stop; uint32_t start; } cfg;

typedef struct { uint8_t b[32]; } Key;
enum { Slots=1u<<18 };
static Key seen_keys[Slots];
static State queue[Slots/2];
static unsigned long states, tail, excl, order, late, stuck, stopped_exits, completed;

static Key key(const State *s)
{
    Key k; unsigned n=0;
    memset(&k,0,sizeof k);
    k.b[n++]=(uint8_t)((uint32_t)s->lock.next-cfg.start+1); /* never all zero: marks a used slot */
    k.b[n++]=(uint8_t)((uint32_t)s->lock.serving-cfg.start);
    k.b[n++]=(uint8_t)(s->stop | s->holder_stopped<<1);
    k.b[n++]=s->entries;
    for (unsigned i=0;i<Procs;++i) {
        k.b[n++]=(uint8_t)(s->p[i].pc | s->p[i].rounds<<3 | s->p[i].stopped<<5);
        k.b[n++]=s->p[i].arrival;
        k.b[n++]=(uint8_t)(s->p[i].w.ticket-cfg.start);
        k.b[n++]=(uint8_t)(s->p[i].w.seen-cfg.start);
        k.b[n++]=(uint8_t)(s->p[i].serving-cfg.start);
    }
    return k;
}
static void visit(const State *s)
{
    const Key k=key(s);
    uint64_t h=UINT64_C(1469598103934665603);
    for (unsigned i=0;i<sizeof k.b;++i) h=(h^k.b[i])*UINT64_C(1099511628211);
    for (unsigned at=(unsigned)(h>>20)&(Slots-1);;at=(at+1)&(Slots-1)) {
        if (!seen_keys[at].b[0]) { seen_keys[at]=k; break; }
        if (!memcmp(&seen_keys[at],&k,sizeof k)) return;
    }
    if (tail==Slots/2) { fprintf(stderr,"state space larger than the queue\n"); exit(1); }
    queue[tail++]=*s; ++states;
}
static void judge(const State *s)
{
    int live=0, can_move=0, done=1;
    for (unsigned i=0;i<Procs;++i) {
        const unsigned pc=s->p[i].pc;
        if (pc==P_DONE) continue;
        done=0; ++live;
        if (pc==P_DRAW || pc==P_HELD || s->stop || s->p[i].w.ticket==(uint32_t)s->lock.serving) can_move=1;
    }
    if (live && !can_move) ++stuck;
    if (done) ++completed;
}
static void step(State s, unsigned i)
{
    const unsigned pc=s.p[i].pc;
    switch (pc) {
    case P_DRAW:
        if (!s.p[i].rounds) s.p[i].pc=P_DONE;
        else {
            stock_board_lock_draw(&s.lock,&s.p[i].w,i,~UINT64_C(0));
            s.p[i].arrival=s.draws++; s.p[i].pc=P_FIRST_READ;
        }
        visit(&s); return;
    case P_FIRST_READ: case P_SECOND_READ:
        /* firmware order: served ticket, then stop flag */
        if ((pc==P_FIRST_READ) != (cfg.flag_first!=0)) s.p[i].serving=stock_board_lock_serving(&s.lock);
        else s.p[i].stopped=s.stop;
        ++s.p[i].pc; visit(&s); return;
    case P_POLL: {
        const StockBoardLockResult r=stock_board_lock_poll(&s.lock,&s.p[i].w,0,s.p[i].serving,s.p[i].stopped);
        s.p[i].serving=cfg.start; s.p[i].stopped=0;
        if (r==StockBoardLockHeld) {
            for (unsigned j=0;j<Procs;++j) if (s.p[j].pc==P_HELD) ++excl;
            if (s.p[i].arrival!=s.entries) ++order;
            if (s.holder_stopped) ++late;
            ++s.entries; s.p[i].pc=P_HELD;
        } else if (r==StockBoardLockStopped) { ++stopped_exits; s.p[i].pc=P_DONE; }
        else if (r==StockBoardLockWaiting) s.p[i].pc=P_FIRST_READ;
        else { fprintf(stderr,"unbounded waiter timed out\n"); exit(1); }
        visit(&s); return; }
    case P_HELD: {
        State t=s;
        if (cfg.may_stop && !t.stop) { t.stop=t.holder_stopped=1; visit(&t); }
        if (!cfg.no_release) stock_board_lock_release(&s.lock);
        --s.p[i].rounds; s.p[i].pc=P_DRAW;
        visit(&s); return; }
    default: return;
    }
}
static void run(int no_release, int flag_first, int may_stop, uint32_t start)
{
    static State s;
    cfg.no_release=no_release; cfg.flag_first=flag_first; cfg.may_stop=may_stop; cfg.start=start;
    states=tail=excl=order=late=stuck=stopped_exits=completed=0;
    memset(seen_keys,0,sizeof seen_keys); memset(&s,0,sizeof s);
    s.lock.next=s.lock.serving=(long)start;
    for (unsigned i=0;i<Procs;++i) { s.p[i].rounds=Rounds; s.p[i].serving=start; s.p[i].w.ticket=s.p[i].w.seen=start; }
    visit(&s);
    for (unsigned long head=0;head<tail;++head) {
        judge(&queue[head]);
        for (unsigned i=0;i<Procs;++i) step(queue[head],i);
    }
}

/* ---- Part 2: the acquire loop with synthetic clocks ---- */
enum { Ticks=1000, Ahead=16 };
typedef struct {
    StockBoardLock l;
    StockBoardLockWaiter other[Ahead]; /* processors already in the queue */
    unsigned ahead, current;           /* how many, and which of them holds */
    uint64_t now, reads, cap, stop_calls;
    uint64_t per;                      /* clock reads per tick; 0 = stalled */
    uint64_t hold, since;              /* simulated holders release after `hold` ticks; 0 = never */
    uint64_t pause_at, pause;          /* at read pause_at: the holder releases and `pause` ticks pass */
    uint64_t late_at;                  /* the same after reading number late_at was taken */
    uint64_t glitch_at; int64_t glitch;/* reading number glitch_at alone is off by `glitch` */
    uint64_t stop_at;                  /* at this stop-flag read: flag raised, then holder releases */
    int backwards, flag;
} Sim;

static void sim_publish(Sim *m)
{
    if (m->current<m->ahead) /* the next one in the queue sees its turn and takes it */
        stock_board_lock_poll(&m->l,&m->other[m->current],m->now,stock_board_lock_serving(&m->l),0);
}
static void sim_release(Sim *m)
{
    if (m->current>=m->ahead) return;
    stock_board_lock_release(&m->l);
    ++m->current; m->since=m->now; sim_publish(m);
}
static uint64_t sim_clock(void *ctx)
{
    Sim *m=ctx;
    if (++m->reads>m->cap) { fprintf(stderr,"wait did not end within %llu clock reads\n",(unsigned long long)m->cap); exit(1); }
    if (m->backwards) m->now-=1;
    else if (m->per && !(m->reads%m->per)) ++m->now;
    if (m->pause_at==m->reads) { m->now+=m->pause; sim_release(m); }
    if (m->late_at==m->reads) { const uint64_t early=m->now; m->now+=m->pause; sim_release(m); return early; }
    if (m->hold && m->now-m->since>=m->hold) sim_release(m);
    return m->glitch_at==m->reads ? m->now+(uint64_t)m->glitch : m->now;
}
static int sim_stopped(void *ctx)
{
    Sim *m=ctx; const int was=m->flag;
    if (++m->stop_calls==m->stop_at) { m->flag=1; sim_release(m); }
    return was;
}
/* `ahead` processors are in the queue before the caller, the first holds. */
static void sim_begin(Sim *m, unsigned ahead)
{
    memset(m,0,sizeof *m);
    m->ahead=ahead; m->per=1; m->now=m->since=1000000;
    m->cap=(ahead+2u)*stock_smp_wait_spins(Ticks);
    for (unsigned i=0;i<ahead;++i) stock_board_lock_draw(&m->l,&m->other[i],100+i,Ticks);
    sim_publish(m);
}
static StockBoardLockResult sim_acquire(Sim *m, uint32_t slot, uint32_t *holder)
{
    return stock_board_lock_acquire(&m->l,slot,Ticks,sim_clock,sim_stopped,m,holder);
}

/* The wait as it would be with the clock alone. Returns 0 if it is still
 * waiting after `cap` readings. */
static int clock_only_wait(Sim *m, uint64_t cap)
{
    for (const uint64_t t0=sim_clock(m); sim_clock(m)-t0<Ticks;) if (m->reads>=cap) return 0;
    return 1;
}

int main(void)
{
    /* Every interleaving, from ticket 0 and across the wrap of the counters. */
    run(0,0,0,0);
    CHECK(states>1000 && !excl && !order && !stuck && completed && !stopped_exits);
    const unsigned long plain=states;
    run(0,0,0,0xfffffffdu);
    CHECK(states==plain && !excl && !order && !stuck && completed);
    /* A holder may raise the stop flag before it releases: nobody gets in after. */
    run(0,0,1,0);
    CHECK(states>plain && !excl && !order && !late && !stuck && stopped_exits && completed);
    const unsigned long with_stop=states;
    /* Broken variants: each must be caught by the same checker. */
    run(1,0,0,0); CHECK(stuck);        /* release that does not advance the served ticket */
    run(0,1,1,0); CHECK(late);         /* stop flag read before the served ticket */

    Sim m; uint32_t holder;
    const uint64_t budget=stock_smp_wait_spins(Ticks);

    /* Free lock: held at once, holder published, release serves the next. */
    sim_begin(&m,0); holder=12345;
    CHECK(sim_acquire(&m,3,&holder)==StockBoardLockHeld && !m.reads && m.stop_calls==1 && holder==12345);
    CHECK(stock_board_lock_holder(&m.l,0)==3 && stock_board_lock_holder(&m.l,1)==STOCK_BOARD_LOCK_NOBODY);
    stock_board_lock_release(&m.l);
    CHECK(sim_acquire(&m,4,&holder)==StockBoardLockHeld && stock_board_lock_holder(&m.l,1)==4 && !m.reads);
    /* A holder raised the stop flag before it released: the next taker finds
     * the lock free, is refused all the same and publishes nothing. */
    stock_board_lock_release(&m.l);
    m.flag=1; holder=12345;
    CHECK(sim_acquire(&m,6,&holder)==StockBoardLockStopped && !m.reads && holder==12345);
    CHECK(stock_board_lock_holder(&m.l,2)==STOCK_BOARD_LOCK_NOBODY);

    /* First come, first served: the caller gets in only after all ahead of
     * it, however long the queue, when each hold stays inside the bound. The
     * whole wait is many times the bound. Also at the slowest clock the poll
     * budget allows. */
    for (uint64_t per=1;per<=STOCK_SMP_WAIT_SPINS_PER_TICK;++per) {
        sim_begin(&m,Ahead); m.per=per; m.hold=Ticks-1; m.cap*=per;
        const uint64_t start=m.now;
        CHECK(sim_acquire(&m,5,&holder)==StockBoardLockHeld && m.current==Ahead);
        CHECK(m.now-start>=(uint64_t)Ahead*(Ticks-1) && stock_board_lock_holder(&m.l,Ahead)==5);
    }

    /* One holder beyond the bound: reported with its slot, after the bound and
     * not before. */
    sim_begin(&m,1); m.hold=0;
    { const uint64_t start=m.now; holder=0;
      CHECK(sim_acquire(&m,5,&holder)==StockBoardLockTimeout && holder==100);
      CHECK(m.now-start>=Ticks && m.now-start<=Ticks+4); }
    /* The same behind a healthy holder: the report names the stuck one. */
    sim_begin(&m,4); m.pause_at=500;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockTimeout && holder==101 && m.current==1);
    /* The report is for the ticket that outlasted the bound, although another
     * may be served by the time it is made: here the holder releases between
     * the last read of the served ticket and the report, at the stop-flag
     * read of the poll that times out. The next holder is not named. */
    sim_begin(&m,2);
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockTimeout && holder==100);
    { const uint64_t last=m.stop_calls;
      sim_begin(&m,2); m.stop_at=last; holder=0;
      CHECK(sim_acquire(&m,5,&holder)==StockBoardLockTimeout && m.current==1 && holder==STOCK_BOARD_LOCK_NOBODY); }
    /* A waiter that is not running between its clock read and its ticket read
     * does not count that time against the holder it then finds. */
    sim_begin(&m,2); m.hold=Ticks-1; m.late_at=20; m.pause=10*Ticks;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockHeld && m.current==2);
    /* The served processor never took the lock: nobody to name. */
    sim_begin(&m,0); stock_board_lock_draw(&m.l,&m.other[0],9,Ticks); holder=0;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockTimeout && holder==STOCK_BOARD_LOCK_NOBODY);

    /* A waiter that was not running for longer than the bound does not report
     * the holder it finds on its return: that hold is measured in full. */
    sim_begin(&m,2); m.pause_at=20; m.pause=10*Ticks;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockTimeout && holder==101 && m.now-1000000>=11*Ticks);

    /* Stalled reference clock: the old kind of wait does not end; this one
     * ends on the poll count and says so. */
    sim_begin(&m,1); m.per=0; m.cap=11*budget;
    CHECK(!clock_only_wait(&m,10*budget));
    sim_begin(&m,1); m.per=0; holder=0;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockSpun && holder==100);
    CHECK(m.reads>budget && m.reads<=budget+3); /* the whole budget, no less */
    /* Backward clock: still ends, on the poll count. */
    sim_begin(&m,1); m.backwards=1; holder=0;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockSpun && holder==100 && m.reads<=budget+3);
    /* A single low reading inside a measurement does not turn a healthy hold
     * into a timeout. (As the first reading of one it would: the clock then
     * seems to have stepped forward.) */
    sim_begin(&m,1); m.hold=Ticks-1; m.glitch_at=50; m.glitch=-10*Ticks;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockHeld);
    /* A clock that jumps far ahead reads as time passed: the wait ends. */
    sim_begin(&m,1); m.glitch_at=50; m.glitch=100*Ticks;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockTimeout && m.reads==50);

    /* Stop: a waiter leaves the queue while the lock stays held, and so does
     * the next one, behind the ticket that will never be served. */
    sim_begin(&m,1); m.flag=1; holder=12345;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockStopped && m.reads==1 && !m.current);
    CHECK(holder==12345); /* written on a timeout only */
    CHECK(sim_acquire(&m,6,&holder)==StockBoardLockStopped);
    /* The flag raised during the wait is seen at the next poll. */
    sim_begin(&m,2); m.hold=Ticks-1; m.flag=0; m.stop_at=200;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockStopped && m.reads<=202);
    /* The holder raises the flag and releases between two reads of a waiter:
     * the waiter does not get the lock. */
    sim_begin(&m,1); m.stop_at=1;
    CHECK(sim_acquire(&m,5,&holder)==StockBoardLockStopped && m.current==1);

    printf("stock board lock: %lu interleavings hold (%lu with a stopping holder), 2 broken variants caught; "
           "FIFO, per-hold bound, stalled and backward clock, stop, holder report: PASS\n",plain,with_stop);
    return 0;
}
