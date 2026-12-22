/** @file Host control for the shared-NPT invalidation protocol.
 * Part 1 explores every interleaving of one dispatcher and one executor
 * (two table changes) built from the firmware's own protocol functions and
 * checks: once the dispatcher has finished a change, the executor is never
 * in guest mode with a translation cached before that change; and the
 * dispatcher's wait always ends even if the guest never exits by itself.
 * Four deliberately broken variants must each be caught.
 * Part 2 checks the change predicate and the live-table permission walk.
 * No SVM instruction is executed; "TLB" is a version number. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_smp_npt.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

enum { E_LOAD, E_PUBLISH, E_VMRUN, E_GUEST, E_ABSORB, E_POSTED };
enum { D_IDLE, D_EDIT, D_BUMP, D_KICK, D_WAIT, D_DONE };
enum { MaxChanges=2 };
typedef struct {
    StockSmpShoot sh;
    int npt, nmi;                       /* live table version; NMI pending at the executor */
    int epc, flush, tlb; uint64_t loaded, mine;
    int dpc, changes; uint64_t target;
} State;
static struct { int no_wait, no_kick, no_flush, bump_first, guest_exits; } cfg;
static unsigned char seen_states[1u<<21];
static unsigned long states, violations, stuck;

static unsigned key(const State *s)
{
    unsigned k=0;
#define PUT(v,bits) k=(k<<(bits))|((unsigned)(v)&((1u<<(bits))-1u))
    PUT(s->sh.epoch,2); PUT(s->sh.seen[0],2); PUT(s->npt,2); PUT(s->nmi,1); PUT(s->epc,3);
    PUT(s->flush,1); PUT(s->tlb+1,2); PUT(s->loaded,2); PUT(s->mine,2); PUT(s->dpc,3);
    PUT(s->changes,2); PUT(s->target,2);
#undef PUT
    return k;
}
static void explore(State s);
static void step_executor(State s)
{
    switch (s.epc) {
    case E_LOAD: s.loaded=stock_smp_shoot_load(&s.sh); s.epc=E_PUBLISH; explore(s); break;
    case E_PUBLISH:
        s.flush=stock_smp_shoot_publish(&s.sh,0,s.loaded,&s.mine);
        if (cfg.no_flush) s.flush=0;
        s.epc=E_VMRUN; explore(s); break;
    case E_VMRUN: /* TLB_CONTROL applied by VMRUN; a pending NMI exits before any guest instruction */
        if (s.flush) s.tlb=-1;
        s.epc=s.nmi?E_ABSORB:E_GUEST; explore(s); break;
    case E_GUEST: {
        State t=s;
        if (t.tlb<0) { t.tlb=t.npt; explore(t); }       /* guest touches memory: walk and cache */
        if (s.nmi) { t=s; t.epc=E_ABSORB; explore(t); } /* #VMEXIT 61h */
        if (cfg.guest_exits) { t=s; t.epc=E_POSTED; explore(t); }
        break; }
    case E_ABSORB: s.nmi=0; s.epc=E_LOAD; explore(s); break;
    default: break; /* E_POSTED: only the dispatcher resumes it */
    }
}
static void step_dispatcher(State s)
{
    switch (s.dpc) {
    case D_IDLE: {
        State t=s;
        if (s.epc==E_POSTED) { t.epc=E_LOAD; explore(t); }
        if (s.changes<MaxChanges) { t=s; ++t.changes; t.dpc=cfg.bump_first?D_BUMP:D_EDIT; explore(t); }
        break; }
    case D_EDIT: ++s.npt; s.dpc=cfg.bump_first?D_KICK:D_BUMP; explore(s); break;
    case D_BUMP: s.target=stock_smp_shoot_begin(&s.sh); s.dpc=cfg.bump_first?D_EDIT:D_KICK; explore(s); break;
    case D_KICK: if (s.epc!=E_POSTED && !cfg.no_kick) s.nmi=1; s.dpc=D_WAIT; explore(s); break;
    case D_WAIT:
        if (cfg.no_wait || s.epc==E_POSTED || stock_smp_shoot_settled(&s.sh,0,s.target)) { s.dpc=D_DONE; explore(s); }
        break;
    default: s.dpc=D_IDLE; explore(s); break;
    }
}
static int enabled_progress(const State *s)
{
    /* Is any step possible that is not the guest idly using its TLB? */
    if (s->epc!=E_GUEST && s->epc!=E_POSTED) return 1;
    if (s->epc==E_GUEST && (s->nmi || s->tlb<0 || cfg.guest_exits)) return 1;
    if (s->dpc==D_WAIT) return cfg.no_wait || s->epc==E_POSTED || stock_smp_shoot_settled(&s->sh,0,s->target);
    if (s->dpc==D_IDLE) return s->epc==E_POSTED || s->changes<MaxChanges;
    return 1;
}
static void explore(State s)
{
    unsigned k=key(&s);
    if (seen_states[k>>3]&(1u<<(k&7))) return;
    seen_states[k>>3]|=(unsigned char)(1u<<(k&7)); ++states;
    /* Property: no change in flight => the executor's guest sees no older translation. */
    if ((s.dpc==D_DONE || s.dpc==D_IDLE) && s.epc==E_GUEST && s.tlb>=0 && s.tlb!=s.npt) ++violations;
    if (s.dpc==D_WAIT && !enabled_progress(&s)) ++stuck;
    step_executor(s); step_dispatcher(s);
}
static void run(int no_wait, int no_kick, int no_flush, int bump_first, int guest_exits)
{
    State s; memset(&s,0,sizeof s); memset(seen_states,0,sizeof seen_states);
    cfg.no_wait=no_wait; cfg.no_kick=no_kick; cfg.no_flush=no_flush; cfg.bump_first=bump_first; cfg.guest_exits=guest_exits;
    states=violations=stuck=0; s.tlb=-1; s.epc=E_LOAD;
    explore(s);
}

typedef struct { uint64_t page[4][512]; unsigned reads; } Tables; /* table n lives at PA (n+1)<<12 */
static uint64_t rd(void *ctx, uint64_t pa, unsigned i)
{ Tables *t=ctx; ++t->reads; return (pa>>12)>=1 && (pa>>12)<=4 ? t->page[(pa>>12)-1][i] : 0; }

int main(void)
{
    /* Protocol as specified: holds whether or not the guest ever exits by itself. */
    run(0,0,0,0,1); CHECK(states>100 && !violations && !stuck);
    unsigned long full=states;
    run(0,0,0,0,0); CHECK(states>30 && !violations && !stuck);
    /* Broken variants: each must be caught by the same checker. */
    run(1,0,0,0,1); CHECK(violations);           /* resume without waiting */
    run(0,0,1,0,1); CHECK(violations);           /* executor never flushes */
    run(0,0,0,1,1); CHECK(violations);           /* epoch published before the table write */
    run(0,1,0,0,0); CHECK(stuck && !violations); /* no kick: wait never ends for a guest that does not exit */

    CHECK(stock_smp_npt_may_have_changed(0x72,0,0,0x80000000u,0xffc00000u)==0);
    CHECK(stock_smp_npt_may_have_changed(0x72,1,0,0x80000000u,0xffc00000u)==1);
    CHECK(stock_smp_npt_may_have_changed(0x400,0,0x7fc5d000u,0x80000000u,0xffc00000u)==1);
    CHECK(stock_smp_npt_may_have_changed(0x400,0,0xffc00000u,0x80000000u,0xffc00000u)==1);
    CHECK(stock_smp_npt_may_have_changed(0x400,0,0xfee000b0u,0x80000000u,0xffc00000u)==0);
    CHECK(stock_smp_npt_may_have_changed(0x400,3,0xfee000b0u,0x80000000u,0xffc00000u)==1);

    static Tables t; const uint64_t nx=UINT64_C(1)<<63, ncr3=0x1000;
    const uint64_t rw=0x100000002ull, rd_=0x100000000ull, ex=0x100000010ull; /* EXITINFO1 shapes */
    t.page[0][0]=0x2000|7; t.page[1][0]=0x3000|7; t.page[2][0]=0x4000|7; t.page[2][3]=0x40000000ull|0x87|nx;
    t.page[1][1]=0x80000000ull|0x85;                      /* 1 GiB read-only executable leaf at 1 GiB */
    t.page[3][1]=0x5000|7|nx; t.page[3][2]=0x6000|5; t.page[3][3]=0x7000|3; t.page[3][4]=0;
    CHECK(stock_smp_npt_permits(rd,&t,ncr3,0x1234,rw) && stock_smp_npt_permits(rd,&t,ncr3,0x1234,rd_));
    CHECK(!stock_smp_npt_permits(rd,&t,ncr3,0x1234,ex));           /* NX leaf */
    CHECK(stock_smp_npt_permits(rd,&t,ncr3,0x2000,ex) && !stock_smp_npt_permits(rd,&t,ncr3,0x2000,rw)); /* RO */
    CHECK(!stock_smp_npt_permits(rd,&t,ncr3,0x3000,rd_));          /* U/S = 0: no guest access */
    CHECK(!stock_smp_npt_permits(rd,&t,ncr3,0x4000,rd_));          /* not present */
    CHECK(stock_smp_npt_permits(rd,&t,ncr3,0x600000,rw) && !stock_smp_npt_permits(rd,&t,ncr3,0x600000,ex)); /* 2 MiB leaf */
    CHECK(stock_smp_npt_permits(rd,&t,ncr3,0x40000000ull+0x123456,ex) && !stock_smp_npt_permits(rd,&t,ncr3,0x40000000ull,rw));
    CHECK(!stock_smp_npt_permits(rd,&t,ncr3,0x80000000ull,rd_));   /* PDPT slot 2 empty */
    CHECK(!stock_smp_npt_permits(rd,&t,ncr3,0x1234,rw|8));         /* reserved-bit fault is never spurious */
    CHECK(!stock_smp_npt_permits(rd,&t,ncr3,UINT64_C(1)<<48,rd_));
    t.page[0][0]|=nx; CHECK(!stock_smp_npt_permits(rd,&t,ncr3,0x2000,ex) && stock_smp_npt_permits(rd,&t,ncr3,0x2000,rd_));
    t.page[0][0]=0x2000|0x87; CHECK(!stock_smp_npt_permits(rd,&t,ncr3,0x2000,rd_)); /* PS in a PML4E */
    unsigned before=t.reads; t.page[0][0]=0x2000|7;
    CHECK(stock_smp_npt_permits(rd,&t,ncr3|0x18,0x1234,rd_) && t.reads==before+4); /* PWT/PCD in nCR3 ignored */
    printf("stock SMP NPT shootdown: %lu interleavings hold, 4 broken variants caught; change predicate and live-table walk: PASS\n",full);
    return 0;
}
