/** @file Host control for the world stop around a nested-table change
 * (firmware/stock_npt_world.h over stock_kick.h, stock_vcpu_words.h,
 * stock_smp_npt.h and stock_npt_invalidate.h): every interleaving of two and
 * of three processors, each of which can take a fault that edits the table, run the
 * guest, wait for the board lock, sleep, and ring another one's doorbell.
 *
 * How the programs are cut. As in stock_kick_test.c: the model runs the
 * firmware's own functions, their shared words lie on a page with no access,
 * and each instruction that touches them is one step. MFENCE, the ICR write,
 * the lock, VMRUN, the two windows and the editor's wait are calls, each one
 * step. A program's behaviour depends only on what its steps returned, so it
 * is recorded as a tree and the exploration walks the trees.
 *
 * Memory model (AMD APM vol. 2, 24593 Rev. 3.46). Each processor has a FIFO
 * store buffer that drains at any time (§7.2 pp. 653-654). MFENCE and locked
 * instructions wait for it to be empty; VMRUN is not assumed to. The lock is
 * released by a buffered store and taken when that store is visible. The ICR write is a
 * store (xAPIC mode). Words only one processor ever touches, or only the lock
 * holder, are read and written at once: no other processor can tell.
 *
 * The guest. A VMRUN flushes when TLB_CONTROL is set; afterwards the
 * processor holds the oldest translation it can, the one of the table at its
 * entry. Before the first entry it holds one of an older table (the ASID was
 * used before). A guest never exits by itself except to take a fault, to
 * halt or to ring another vCPU's doorbell, each at most as often as the
 * configuration says.
 *
 * Properties. P1: while a table entry is written no other processor is in
 * guest mode. P2: no processor is in guest mode with a translation older than
 * the table. P3: every wait ends, and no doorbell is left with a processor in
 * guest mode. P4: a sleeper with a request other than PAUSE wakes. P6: at
 * most one kick is outstanding per target. No named stop is reached. Broken
 * variants must each be caught.
 *
 * Not covered: the delivery of events (P5) and the board stop (P8), which
 * belong to the run loop; the NMI latch in the two windows, x2APIC ordering
 * of the ICR write and foreign NMIs (stock_kick_test.c); the order of the
 * ticket lock (any waiter may get it); the wait's time bound (single calls
 * below); more than three processors; two faults in one run with a halt or a
 * doorbell ring (too large); a cycle of steps that happen by themselves (P3 is
 * judged in the states where nothing more does).
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_smp_npt_test.c
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdint.h>
#include <intrin.h>
/* windows.h supplies the integer names stock_npt_types.h takes from EDK2. */
#include "../../firmware/stock_smp_wait.h"

static void model_mfence(void);
static void model_writemsr(unsigned long msr, unsigned __int64 value);
static StockSmpWaitState model_wait_until(uint64_t (*clock)(void *ctx), void *ctx, uint64_t ticks,
                                          int (*met)(void *arg), void *arg);
#define _mm_mfence model_mfence
#define __writemsr model_writemsr
#define stock_smp_wait_until model_wait_until
#include "../../firmware/stock_npt_world.h"
#undef stock_smp_wait_until
#include "../../firmware/stock_board_lock.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); exit(1); } } while (0)

_Static_assert(STOCK_NPT_WORLD_ANSWER_TICKS<STOCK_BOARD_LOCK_HOLD_TICKS, "the wait is part of one hold");

/* ---- Part 1: recording the programs ---- */
enum { Procs=3 }; /* the largest run; the arrays and the kick arguments are sized by it */
static unsigned procs=Procs; /* processors of the run being explored */
/* Words of one vCPU, then of the board. VLock is the model's own. */
enum { VReq, VState, VPending, VSent, VTaken, VTakenSeen, VFlushSeen, VTlbCtl, PerProc,
       VEditor=Procs*PerProc, VEpoch, VTable, VLock, Vars };
#define V(p,k) ((p)*PerProc+(k))
enum { EvLoad, EvStore, EvRmw, EvFence, EvLock, EvRelease, EvVmrun, EvSend, EvAbsorb, EvSleep, EvWait, EvStop,
       EvEnd };
enum { MaxDepth=96, MaxKids=8, MaxNodes=60000 };
enum { ExitFault=0x400, ExitHalt=0x78, ExitRing=0x72 };
#define MODEL_LEAVE 0xE0000001u

typedef struct {
    struct { StockVcpuWords words; StockKick kick; uint64_t flush_seen; UINT8 vmcb[0x60]; } vp[Procs];
    volatile uint32_t editor;
    StockSmpShoot shoot;
    volatile uint64_t table;
} Shared;

static Shared *page;
static Shared shadow; /* an open copy, for the wait condition during the exploration */
static struct { size_t offset, size; } field[Vars];
static StockNptWorldVcpu vcpu_of[Procs], shadow_vcpu[Procs];
static StockNptWorld world, shadow_world;
static int tag[2*Procs]; /* argument of the kick operations: target, plus Procs for a doorbell ring */
static const StockTlbCaps caps={8,1};

static struct {
    uint8_t in[MaxDepth];
    unsigned len, count, self;
    int kind, var, written;
    int tracing, stepping, step_var, step_write;
} run;

static void protect(int open)
{
    DWORD old;
    CHECK(VirtualProtect(page,4096,open?PAGE_READWRITE:PAGE_NOACCESS,&old));
}
static void put_field(Shared *at, int var, uint8_t value)
{
    uint64_t v=var%PerProc==VFlushSeen && var<VEditor && value==0xff ? STOCK_SMP_SHOOT_NEVER : value;
    memcpy((uint8_t *)at+field[var].offset,&v,field[var].size);
}
static uint8_t get_field(int var)
{
    uint64_t v=0;
    memcpy(&v,(uint8_t *)page+field[var].offset,field[var].size);
    if (v==STOCK_SMP_SHOOT_NEVER) return 0xff;
    CHECK(v<0xff);
    return (uint8_t)v;
}
static int locked_instruction(const uint8_t *ip)
{
    for (;;++ip) {
        if (*ip==0xF0) return 1;
        if (!(*ip==0x66 || *ip==0xF2 || *ip==0xF3 || (*ip&0xF0)==0x40)) return *ip==0x86 || *ip==0x87;
    }
}
static int trap(EXCEPTION_POINTERS *e)
{
    const EXCEPTION_RECORD *r=e->ExceptionRecord;
    CONTEXT *c=e->ContextRecord;
    if (r->ExceptionCode==MODEL_LEAVE) return EXCEPTION_EXECUTE_HANDLER;
    if (r->ExceptionCode==EXCEPTION_ACCESS_VIOLATION) {
        const uint8_t *at=(const uint8_t *)r->ExceptionInformation[1];
        const int write=r->ExceptionInformation[0]==1;
        if (!run.tracing || at<(uint8_t *)page || at>=(uint8_t *)page+4096) return EXCEPTION_CONTINUE_SEARCH;
        int var=0;
        while (var<VLock && at!=(uint8_t *)page+field[var].offset) ++var;
        if (var==VLock) return EXCEPTION_CONTINUE_SEARCH; /* an access inside a word: not modelled */
        if (run.count==run.len) {
            run.kind=!write?EvLoad:locked_instruction((const uint8_t *)c->Rip)?EvRmw:EvStore;
            run.var=var;
            return EXCEPTION_EXECUTE_HANDLER;
        }
        protect(1); put_field(page,var,run.in[run.count]);
        run.step_var=var; run.step_write=write; run.stepping=1; c->EFlags|=0x100;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (r->ExceptionCode==EXCEPTION_SINGLE_STEP && run.stepping) {
        run.stepping=0;
        if (run.step_write) run.written=get_field(run.step_var);
        protect(0); ++run.count;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* A step that is a call. `var` names what it is about; returns the value the
 * model gives it. */
static uint8_t hook(int kind, int var)
{
    /* The exception filter changes run.count at a memory access of the
     * program, which the compiler does not take for a call. The barriers keep
     * it from carrying run.count across such an access. */
    _ReadWriteBarrier();
    if (run.count==run.len) { run.kind=kind; run.var=var; RaiseException(MODEL_LEAVE,0,0,NULL); }
    const uint8_t value=run.in[run.count++];
    _ReadWriteBarrier();
    return value;
}
static int msr_writes;
static void model_mfence(void) { if (run.tracing) (void)hook(EvFence,0); }
static void model_writemsr(unsigned long msr, unsigned __int64 value) { (void)msr; (void)value; ++msr_writes; }
static StockSmpWaitState model_wait_until(uint64_t (*clock)(void *ctx), void *ctx, uint64_t ticks,
                                          int (*met)(void *arg), void *arg)
{
    if (!run.tracing) return stock_smp_wait_until(clock,ctx,ticks,met,arg);
    CHECK(met==stock_npt_world_quiet && ((StockNptWorldWait *)arg)->self==run.self);
    (void)hook(EvWait,0); /* enabled when `met` holds */
    return StockSmpWaitMet;
}
static int model_ready(void *ctx) { (void)ctx; return 1; }
static void model_send(void *ctx) { (void)hook(EvSend,*(int *)ctx); }
static const StockKickOps model_kick={model_ready,model_send};
static void model_lock(void) { (void)hook(EvLock,0); }
static void model_release(void *ctx) { (void)ctx; (void)hook(EvRelease,0); }
static void model_absorb(volatile int64_t *taken) { CHECK(taken==&page->vp[run.self].kick.taken); (void)hook(EvAbsorb,0); }
static void model_sleep(volatile int64_t *taken) { CHECK(taken==&page->vp[run.self].kick.taken); (void)hook(EvSleep,0); }
static void model_stop(const char *name) { if (name) (void)hook(EvStop,0); }

/* ---- The programs. A segment starts and ends with the lock held. ---- */
enum { Firmware, NoKick, NoWait, SkipStepC, SeenIsEpoch, PauseCleared, BlindSleep, NoEpoch, NoFence, Unlocked };
static int variant;

static void edit(unsigned p)
{
    UINT8 *vmcb=page->vp[p].vmcb;
    const StockNptWorldOps ops={&model_kick,NULL,NULL};
    if (variant==NoWait) {
        page->editor=p+1;
        for (unsigned i=0;i<procs;++i) {
            if (i==p) continue;
            (void)stock_kick_running(&page->vp[i].words,&page->vp[i].kick,STOCK_REQ_PAUSE,&model_kick,&tag[i]);
        }
    } else model_stop(stock_npt_world_stop(&world,p,&ops).stop);
    if (variant==PauseCleared)
        for (unsigned i=0;i<procs;++i)
            if (i!=p) (void)_InterlockedAnd64(&page->vp[i].words.request,~(int64_t)STOCK_REQ_PAUSE);
    if (variant==Unlocked) model_release(NULL);
    if (variant!=NoWait && variant!=Unlocked) model_stop(stock_npt_world_edit_check(&world,p).stop);
    (void)stock_npt_store(vmcb,&caps,&page->table,page->table+1u);
    if (variant==NoEpoch) page->editor=0;
    else stock_npt_world_release(&world,vmcb);
    if (variant==Unlocked) model_lock();
}
static void halt(unsigned p)
{
    StockVcpuWords *w=&page->vp[p].words;
    StockKick *k=&page->vp[p].kick;
    if (stock_vcpu_take(w)&STOCK_REQ_EVENT) return; /* the wake condition holds */
    if (variant==BlindSleep) {
        stock_vcpu_set_state(w,StockVcpuAsleep);
        model_release(NULL);
        model_sleep(&k->taken);
        model_stop(stock_kick_stop_name(stock_kick_check(k)));
        stock_vcpu_set_state(w,StockVcpuHost);
    } else model_stop(stock_kick_stop_name(stock_kick_sleep(w,k,model_release,NULL,model_sleep)));
    model_lock();
}
static void segment(void)
{
    const unsigned p=run.self, next=(p+1)%procs;
    StockVcpuWords *w=&page->vp[p].words;
    UINT8 *vmcb=page->vp[p].vmcb;
    (void)stock_vcpu_take(w); /* step B */
    if (variant!=SkipStepC) {
        stock_npt_world_flush(&world,&page->vp[p].flush_seen,vmcb,&caps);
        model_stop(stock_npt_world_entry_check(&world,page->vp[p].flush_seen,vmcb));
    }
    if (!stock_kick_enter_guest(w,model_release,NULL)) { model_lock(); return; }
    const uint64_t code=(uint64_t)hook(EvVmrun,0)*8u; /* the three exit codes and 61h fit */
    const uint64_t exit=code==0x60?STOCK_KICK_EXIT_NMI:code==0x68?ExitHalt:code==0x70?ExitRing:ExitFault;
    model_stop(stock_kick_stop_name(stock_kick_exited(w,&page->vp[p].kick,exit,2,model_absorb)));
    /* A doorbell from a processor that does not hold the lock. The lock does
     * not order it against the target's stores, so only step D's fence and the
     * second read before the sleep protect the target from it. */
    if (exit==ExitRing)
        (void)stock_kick(&page->vp[next].words,&page->vp[next].kick,STOCK_REQ_EVENT,&model_kick,&tag[Procs+next]);
    model_lock();
    *(volatile UINT8 *)(vmcb+StockVmcbTlbControl)=StockTlbNone; /* consumed by that entry */
    if (exit==ExitFault) edit(p);
    else if (exit==ExitHalt) halt(p);
}
static void boot(void) { model_lock(); }
/* The values hook(EvVmrun) returns. */
enum { RunNmi=0x60/8, RunHalt=0x68/8, RunRing=0x70/8, RunFault=0x78/8 };

typedef struct {
    void (*program)(void);
    uint8_t self, kind, var, len, kids;
    uint8_t path[MaxDepth];
    struct { uint8_t value, written; uint16_t node; } kid[MaxKids];
} Node;
static Node *node;
static unsigned nodes;
static uint16_t roots[2][Procs];

static void record(void (*program)(void))
{
    run.count=0; run.written=0;
    run.tracing=1;
    __try {
        program();
        run.kind=EvEnd;
    } __except (trap(GetExceptionInformation())) { }
    run.tracing=0;
}
static uint16_t new_node(void (*program)(void), unsigned self, const uint8_t *path, unsigned len, int *written)
{
    CHECK(nodes<MaxNodes && len<MaxDepth);
    memcpy(run.in,path,len);
    run.len=len; run.self=self;
    record(program);
    CHECK(run.count==len);
    Node *n=&node[nodes];
    n->program=program; n->self=(uint8_t)self; n->kind=(uint8_t)run.kind; n->var=(uint8_t)run.var;
    n->len=(uint8_t)len; n->kids=0; memcpy(n->path,path,len);
    if (written) *written=run.written;
    return (uint16_t)nodes++;
}
static uint16_t next_node(uint16_t from, uint8_t value, int *written)
{
    Node *n=&node[from];
    for (unsigned i=0;i<n->kids;++i)
        if (n->kid[i].value==value) { if (written) *written=n->kid[i].written; return n->kid[i].node; }
    uint8_t path[MaxDepth];
    int stored;
    memcpy(path,n->path,n->len);
    path[n->len]=value;
    CHECK(n->kids<MaxKids);
    const uint16_t to=new_node(n->program,n->self,path,n->len+1u,&stored);
    n->kid[n->kids].value=value; n->kid[n->kids].written=(uint8_t)stored; n->kid[n->kids].node=to; ++n->kids;
    if (written) *written=stored;
    return to;
}

/* ---- Part 2: the exploration ---- */
enum { BufDepth=4, Stale=0xee };
typedef struct {
    uint16_t at[Procs];
    uint8_t mem[Vars];
    uint8_t buf_var[Procs][BufDepth], buf_val[Procs][BufDepth], depth[Procs];
    uint8_t running[Procs], tlb[Procs], nmi[Procs];
    uint8_t faults, halts, rings;  /* left */
    uint8_t faulted, edited;       /* bit per processor: in a fault not yet served; has served one */
    uint8_t zero;
} State;
_Static_assert(sizeof(State)==Procs*2+Vars+2*Procs*BufDepth+4*Procs+6, "State has holes");

static struct { uint8_t faults, halts, rings; } cfg;
static struct {
    unsigned long states, p1, p2, p4, stuck, overdue, stops;
    unsigned long abort_d, kick_before_vmrun, asleep_seen, sleeper_left, two_editors, editor_kicked, woke, rang;
} got;

enum { Slots=1u<<24, Cap=1u<<23 };
static State *queue;
static uint32_t *slot_of;
static unsigned long tail;

static void visit(const State *s)
{
    uint64_t h=UINT64_C(1469598103934665603);
    const uint8_t *b=(const uint8_t *)s;
    for (unsigned i=0;i<sizeof *s;++i) h=(h^b[i])*UINT64_C(1099511628211);
    for (unsigned long at=(unsigned long)(h>>20)&(Slots-1);;at=(at+1)&(Slots-1)) {
        if (!slot_of[at]) {
            CHECK(tail<Cap);
            queue[tail]=*s; slot_of[at]=(uint32_t)++tail; ++got.states;
            return;
        }
        if (!memcmp(&queue[slot_of[at]-1],s,sizeof *s)) return;
    }
}
static uint8_t load(const State *s, unsigned p, unsigned var)
{
    for (unsigned i=s->depth[p];i--;) if (s->buf_var[p][i]==var) return s->buf_val[p][i];
    return s->mem[var];
}
static void buffer_store(State *s, unsigned p, unsigned var, int value)
{
    CHECK(s->depth[p]<BufDepth);
    s->buf_var[p][s->depth[p]]=(uint8_t)var; s->buf_val[p][s->depth[p]]=(uint8_t)value; ++s->depth[p];
}
/* Words no second processor reads or writes outside the lock. */
static int own_word(unsigned var)
{
    if (var>=VEditor) return var==VEditor || var==VEpoch;
    const unsigned k=var%PerProc;
    return k==VTaken || k==VTakenSeen || k==VFlushSeen || k==VTlbCtl;
}
static void take_nmi(State *s, unsigned p) { s->nmi[p]=0; ++s->mem[V(p,VTaken)]; }
static void write_table(const State *s, unsigned writer)
{
    for (unsigned q=0;q<Procs;++q) if (q!=writer && s->running[q]) ++got.p1;
}
/* Run processor `p` on to its next step that another one can see or that has
 * to wait. What it does here commutes with every step of the others: a store
 * enters its own buffer, a fence finds that buffer empty, it touches a word
 * only it or the lock holder uses, or a window takes the pending NMI. The last
 * holds while no second NMI is sent for an outstanding kick, which
 * stock_kick_test.c explores without this shortcut. */
static void settle(State *s, unsigned p)
{
    for (;;) {
        const Node *n=&node[s->at[p]];
        const unsigned var=n->var;
        int written;
        if (n->kind==EvEnd) { s->at[p]=roots[1][p]; continue; }
        if (n->kind==EvLoad && (own_word(var) || var==VTable)) {
            s->at[p]=next_node(s->at[p],load(s,p,var),NULL);
            continue;
        }
        if (n->kind==EvStore) {
            s->at[p]=next_node(s->at[p],load(s,p,var),&written);
            if (own_word(var)) {
                s->mem[var]=(uint8_t)written;
                if (var==VEditor && !written) { s->faulted&=(uint8_t)~(1u<<p); s->edited|=(uint8_t)(1u<<p); }
            } else {
                if (var==VTable) write_table(s,p);
                buffer_store(s,p,var,written);
            }
            continue;
        }
        if (n->kind==EvRelease) {
            buffer_store(s,p,VLock,0);
            s->at[p]=next_node(s->at[p],0,NULL);
            continue;
        }
        if (n->kind==EvFence && !s->depth[p]) { s->at[p]=next_node(s->at[p],0,NULL); continue; }
        if (n->kind==EvAbsorb) {
            if (s->nmi[p]) take_nmi(s,p);
            s->at[p]=next_node(s->at[p],0,NULL);
            continue;
        }
        return;
    }
}
static void advance(State *s, unsigned p, uint8_t value) { s->at[p]=next_node(s->at[p],value,NULL); settle(s,p); }
static int quiet(const State *s, unsigned p)
{
    for (unsigned q=0;q<Procs;++q) put_field(&shadow,(int)V(q,VState),s->mem[V(q,VState)]);
    StockNptWorldWait wait={&shadow_world,p};
    return stock_npt_world_quiet(&wait);
}
static void leave_guest(const State *s, unsigned p, uint8_t code, State *t)
{
    *t=*s; t->running[p]=0;
    if (code==RunFault) { --t->faults; t->faulted|=(uint8_t)(1u<<p); }
    if (code==RunHalt) --t->halts;
    if (code==RunRing) { --t->rings; ++got.rang; }
    advance(t,p,code);
    if (t->faulted&(t->faulted-1u)) ++got.two_editors;
    visit(t);
}

/* Every step processor `p` can take from `s`. Returns the number of those
 * that happen without the guest's own choice. */
static unsigned steps(const State *s, unsigned p)
{
    unsigned forced=0;
    State t;
    if (s->depth[p]) {
        t=*s;
        const unsigned var=t.buf_var[p][0];
        if (var==VTable) write_table(&t,p);
        t.mem[var]=t.buf_val[p][0];
        for (unsigned i=1;i<t.depth[p];++i) { t.buf_var[p][i-1]=t.buf_var[p][i]; t.buf_val[p][i-1]=t.buf_val[p][i]; }
        --t.depth[p]; t.buf_var[p][t.depth[p]]=0; t.buf_val[p][t.depth[p]]=0;
        settle(&t,p); visit(&t); ++forced;
    }
    const Node *n=&node[s->at[p]];
    const unsigned kind=n->kind, var=n->var;
    t=*s;
    switch (kind) {
    case EvLoad: {
        const uint8_t v=load(s,p,var);
        if (var==V(p,VReq) && v && load(s,p,V(p,VState))==StockVcpuInGuest) ++got.abort_d;
        if (var<VEditor && var%PerProc==VState && var!=V(p,VState) && v==StockVcpuAsleep) ++got.asleep_seen;
        advance(&t,p,v);
        break;
    }
    case EvRmw: {
        if (s->depth[p]) return forced;
        int written;
        t.at[p]=next_node(s->at[p],s->mem[var],&written);
        t.mem[var]=(uint8_t)written; settle(&t,p);
        break;
    }
    case EvFence: {
        const Node *after=&node[next_node(s->at[p],0,NULL)];
        const int dropped=variant==NoFence && after->kind==EvLoad && after->var==V(p,VReq) &&
                          load(s,p,V(p,VState))==StockVcpuInGuest;
        if (!dropped) return forced; /* settle() passes a fence once the buffer is empty */
        advance(&t,p,0);
        break;
    }
    case EvLock:
        if (s->depth[p] || s->mem[VLock]) return forced;
        t.mem[VLock]=(uint8_t)(p+1); advance(&t,p,0);
        break;
    case EvVmrun:
        if (!s->running[p]) {
            t.running[p]=1;
            if (s->mem[V(p,VTlbCtl)]) t.tlb[p]=s->mem[VTable];
            break;
        }
        if (s->faults) leave_guest(s,p,RunFault,&t);
        if (s->halts) leave_guest(s,p,RunHalt,&t);
        if (s->rings) leave_guest(s,p,RunRing,&t);
        if (s->nmi[p]) { leave_guest(s,p,RunNmi,&t); ++forced; }
        return forced;
    case EvSend: {
        if (s->depth[p]) return forced;
        const unsigned to=var%Procs, ring=var>=Procs;
        if (!ring) {
            if (s->mem[V(to,VState)]==StockVcpuInGuest && !s->running[to]) ++got.kick_before_vmrun;
            if (s->edited&(1u<<to)) ++got.editor_kicked;
        }
        if (ring || variant!=NoKick) t.nmi[to]=1;
        advance(&t,p,0);
        break;
    }
    case EvSleep:
        if (!s->nmi[p]) return forced;
        take_nmi(&t,p); ++got.woke; advance(&t,p,0);
        break;
    case EvWait:
        if (!quiet(s,p)) return forced;
        advance(&t,p,0);
        break;
    default: /* a stop; EvEnd is never stored */
        return forced;
    }
    visit(&t);
    return forced+1;
}

static void judge(const State *s, unsigned forced)
{
    for (unsigned q=0;q<procs;++q) {
        if (s->running[q] && s->tlb[q]!=s->mem[VTable]) ++got.p2;
        if ((uint8_t)(s->mem[V(q,VSent)]-s->mem[V(q,VTaken)])>1u) ++got.overdue;
    }
    if (forced) return;
    /* Nothing more happens by itself. */
    for (unsigned q=0;q<procs;++q) {
        const unsigned kind=node[s->at[q]].kind, asked=s->mem[V(q,VReq)];
        if (s->running[q]) { if (asked) ++got.stuck; }
        else if (kind!=EvSleep) ++got.stuck;
        else if (asked & ~(unsigned)STOCK_REQ_PAUSE) ++got.p4;
        else if (asked) ++got.sleeper_left;
    }
}

static void explore(int which, uint8_t faults, uint8_t halts, uint8_t rings)
{
    variant=which; cfg.faults=faults; cfg.halts=halts; cfg.rings=rings;
    world.count=procs; shadow_world.count=procs;
    memset(&got,0,sizeof got);
    memset(slot_of,0,sizeof *slot_of*Slots);
    tail=0; nodes=0;
    State s;
    memset(&s,0,sizeof s);
    for (unsigned p=0;p<procs;++p) {
        const uint8_t none=0;
        roots[0][p]=new_node(boot,p,&none,0,NULL);
        roots[1][p]=new_node(segment,p,&none,0,NULL);
    }
    for (unsigned p=0;p<procs;++p) {
        s.at[p]=roots[0][p];
        s.tlb[p]=Stale;
        s.mem[V(p,VFlushSeen)]=(uint8_t)(which==SeenIsEpoch?0:0xff);
    }
    s.faults=faults; s.halts=halts; s.rings=rings;
    visit(&s);
    for (unsigned long head=0;head<tail;++head) {
        const State now=queue[head];
        unsigned forced=0, stopped=0;
        for (unsigned p=0;p<procs;++p) stopped|=node[now.at[p]].kind==EvStop;
        if (stopped) { ++got.stops; continue; } /* a stop ends the board: nothing after it is explored */
        for (unsigned p=0;p<procs;++p) forced+=steps(&now,p);
        judge(&now,forced);
    }
}
static int holds(void) { return !got.p1 && !got.p2 && !got.p4 && !got.stuck && !got.overdue && !got.stops; }
static void report(int line)
{
    fprintf(stderr,"line %d: %u processors, %lu states, p1 %lu p2 %lu p4 %lu stuck %lu overdue %lu stops %lu\n",
            line,procs,got.states,got.p1,got.p2,got.p4,got.stuck,got.overdue,got.stops);
}

/* ---- Part 3: single calls ---- */
static int sends, readies, refuse;
static void *send_to[4];
static int count_ready(void *ctx) { ++readies; return ctx!=(void *)&tag[refuse]; }
static void count_send(void *ctx) { CHECK(sends<4); send_to[sends++]=ctx; }
static const StockKickOps counting={count_ready,count_send};

typedef struct { uint64_t now, step, calls, leave_after; StockVcpuWords *leaves; } Clock;
static uint64_t clock_of(void *ctx)
{
    Clock *c=ctx;
    if (++c->calls==c->leave_after) stock_vcpu_set_state(c->leaves,StockVcpuHost);
    return c->now+=c->step;
}

static struct {
    StockVcpuWords words[Procs];
    StockKick kick[Procs];
    StockNptWorldVcpu vcpu[Procs];
    volatile uint32_t editor;
    StockSmpShoot shoot;
    StockNptWorld world;
} b;
static void board(uint32_t count)
{
    memset(&b,0,sizeof b);
    for (unsigned i=0;i<Procs;++i) { b.vcpu[i].words=&b.words[i]; b.vcpu[i].kick=&b.kick[i]; b.vcpu[i].ipi=&tag[i]; }
    b.world.vcpu=b.vcpu; b.world.count=count; b.world.editor=&b.editor; b.world.shoot=&b.shoot;
    sends=0; readies=0; refuse=Procs; /* nobody */
}

/* Whether a named stop is the one expected. */
static int is(const char *stop, const char *name) { return stop && !strcmp(stop,name); }

static void single_calls(void)
{
    static UINT8 vmcb[4096], before[4096];
    Clock c={0};
    const StockNptWorldOps ops={&counting,clock_of,&c};
    StockNptWorldResult r;

    /* One vCPU: nothing is sent, read or written outside the two board words. */
    board(1);
    uint64_t seen=STOCK_SMP_SHOOT_NEVER;
    memset(vmcb,0,sizeof vmcb);
    stock_vcpu_set_state(&b.words[0],StockVcpuHost);
    r=stock_npt_world_stop(&b.world,0,&ops);
    CHECK(!r.stop && b.editor==1 && !sends && !readies && !c.calls && !b.words[0].request);
    CHECK(!stock_npt_world_edit_check(&b.world,0).stop);
    vmcb[StockVmcbTlbControl]=StockTlbAsid; /* what a handler requests with its change */
    stock_npt_world_release(&b.world,vmcb);
    CHECK(!b.editor && b.shoot.epoch==1);
    for (int pending=0;pending<2;++pending) {
        vmcb[StockVmcbTlbControl]=(UINT8)(pending?StockTlbAll:StockTlbNone);
        memcpy(before,vmcb,sizeof vmcb);
        stock_npt_world_flush(&b.world,&seen,vmcb,&caps);
        CHECK(!stock_npt_world_entry_check(&b.world,seen,vmcb));
        CHECK(seen==STOCK_SMP_SHOOT_NEVER && !memcmp(vmcb,before,sizeof vmcb));
    }

    /* Step C and the check before VMRUN. */
    board(3);
    seen=STOCK_SMP_SHOOT_NEVER;
    vmcb[StockVmcbTlbControl]=StockTlbNone;
    CHECK(is(stock_npt_world_entry_check(&b.world,seen,vmcb),"ENTRY WITH STALE EPOCH"));
    stock_npt_world_flush(&b.world,&seen,vmcb,&caps);
    CHECK(seen==0 && vmcb[StockVmcbTlbControl]==StockTlbAsid && !stock_npt_world_entry_check(&b.world,seen,vmcb));
    vmcb[StockVmcbTlbControl]=StockTlbNone;
    stock_npt_world_flush(&b.world,&seen,vmcb,&caps);
    CHECK(vmcb[StockVmcbTlbControl]==StockTlbNone && !stock_npt_world_entry_check(&b.world,seen,vmcb));
    stock_npt_world_release(&b.world,vmcb); /* nothing changed */
    CHECK(b.shoot.epoch==0);
    vmcb[StockVmcbTlbControl]=StockTlbAll;
    stock_npt_world_release(&b.world,vmcb);
    CHECK(b.shoot.epoch==1);
    CHECK(!stock_npt_world_entry_check(&b.world,seen,vmcb)); /* a flush is requested */
    stock_npt_world_flush(&b.world,&seen,vmcb,&caps);
    CHECK(seen==1 && vmcb[StockVmcbTlbControl]==StockTlbAll); /* never weakened */
    vmcb[StockVmcbTlbControl]=StockTlbNone; seen=0;
    CHECK(is(stock_npt_world_entry_check(&b.world,seen,vmcb),"ENTRY WITH STALE EPOCH"));
    CHECK(!stock_smp_npt_may_have_changed(StockTlbNone) && stock_smp_npt_may_have_changed(StockTlbAll) &&
          stock_smp_npt_may_have_changed(StockTlbAsid));

    /* A silent target, on a clock that runs and on one that stands still. */
    for (int stalled=0;stalled<2;++stalled) {
        board(3);
        stock_vcpu_set_state(&b.words[2],StockVcpuInGuest);
        c=(Clock){0,stalled?0u:1000u,0,0,NULL};
        r=stock_npt_world_stop(&b.world,0,&ops);
        CHECK(is(r.stop,"PROCESSOR NO ANSWER") && r.vcpu==2 && b.editor==1);
        CHECK(sends==1 && send_to[0]==&tag[2]);
        CHECK((uint64_t)b.words[1].request==STOCK_REQ_PAUSE && (uint64_t)b.words[2].request==STOCK_REQ_PAUSE);
        CHECK(!b.words[0].request);
        if (stalled) {
            const uint64_t spins=stock_smp_wait_spins(STOCK_NPT_WORLD_ANSWER_TICKS);
            CHECK(c.calls>spins && c.calls<=spins+2);
        } else {
            const uint64_t calls=STOCK_NPT_WORLD_ANSWER_TICKS/1000u;
            CHECK(c.calls>calls && c.calls<=calls+2);
        }
        /* The kick is still outstanding: nothing second is sent. */
        c=(Clock){0,STOCK_NPT_WORLD_ANSWER_TICKS,0,0,NULL};
        (void)stock_npt_world_stop(&b.world,0,&ops);
        CHECK(sends==1);
    }

    /* A target that leaves during the wait; a sleeper is posted, not kicked;
     * nobody to wait for reads no clock. */
    board(3);
    stock_vcpu_set_state(&b.words[0],StockVcpuInGuest);
    stock_vcpu_set_state(&b.words[1],StockVcpuAsleep);
    c=(Clock){0,1,0,5,&b.words[0]};
    r=stock_npt_world_stop(&b.world,2,&ops);
    CHECK(!r.stop && c.calls>=5 && c.calls<8 && b.editor==3 && sends==1 && send_to[0]==&tag[0]);
    CHECK((uint64_t)b.words[1].request==STOCK_REQ_PAUSE && !b.kick[1].pending);
    vmcb[StockVmcbTlbControl]=StockTlbAll;
    stock_npt_world_release(&b.world,vmcb); /* the doorbells stay for their owners */
    CHECK(!b.editor && (uint64_t)b.words[0].request==STOCK_REQ_PAUSE &&
          (uint64_t)b.words[1].request==STOCK_REQ_PAUSE);
    c=(Clock){0};
    r=stock_npt_world_stop(&b.world,2,&ops);
    CHECK(!r.stop && !c.calls);

    /* The sender's ICR stays busy: stop at once, the rest untouched. */
    board(3);
    stock_vcpu_set_state(&b.words[1],StockVcpuInGuest);
    stock_vcpu_set_state(&b.words[2],StockVcpuInGuest);
    refuse=1; c=(Clock){0};
    r=stock_npt_world_stop(&b.world,0,&ops);
    CHECK(is(r.stop,"IPI PENDING") && r.vcpu==1 && b.editor==1);
    CHECK(readies==1 && !sends && !c.calls && !b.words[2].request && !b.kick[1].pending && !b.kick[1].sent);

    /* The self-check before the first store. */
    board(3);
    stock_vcpu_set_state(&b.words[1],StockVcpuInGuest);
    CHECK(!stock_npt_world_edit_check(&b.world,1).stop);
    r=stock_npt_world_edit_check(&b.world,0);
    CHECK(is(r.stop,"NPT EDIT WITH PROCESSOR IN GUEST") && r.vcpu==1);

    /* The self-check looks at every other vCPU, a lower one and the last one,
     * and names the one it found. */
    board(3);
    stock_vcpu_set_state(&b.words[0],StockVcpuInGuest);
    r=stock_npt_world_edit_check(&b.world,1);
    CHECK(is(r.stop,"NPT EDIT WITH PROCESSOR IN GUEST") && r.vcpu==0);
    board(3);
    stock_vcpu_set_state(&b.words[2],StockVcpuInGuest);
    r=stock_npt_world_edit_check(&b.world,0);
    CHECK(is(r.stop,"NPT EDIT WITH PROCESSOR IN GUEST") && r.vcpu==2);

    /* Two vCPUs, the smallest board the protocol acts on, on a processor
     * without FlushByAsid, where step C has to ask for command 01h. */
    static const StockTlbCaps no_asid={8,0};
    board(2);
    seen=STOCK_SMP_SHOOT_NEVER;
    vmcb[StockVmcbTlbControl]=StockTlbNone;
    CHECK(is(stock_npt_world_entry_check(&b.world,seen,vmcb),"ENTRY WITH STALE EPOCH"));
    stock_npt_world_flush(&b.world,&seen,vmcb,&no_asid);
    CHECK(seen==0 && vmcb[StockVmcbTlbControl]==StockTlbAll);

    /* Of two silent vCPUs the lowest is named. */
    board(3);
    stock_vcpu_set_state(&b.words[1],StockVcpuInGuest);
    stock_vcpu_set_state(&b.words[2],StockVcpuInGuest);
    c=(Clock){0,STOCK_NPT_WORLD_ANSWER_TICKS,0,0,NULL};
    r=stock_npt_world_stop(&b.world,0,&ops);
    CHECK(is(r.stop,"PROCESSOR NO ANSWER") && r.vcpu==1);

    /* A target that leaves at the clock reading which ends the wait has
     * answered. */
    board(3);
    stock_vcpu_set_state(&b.words[1],StockVcpuInGuest);
    c=(Clock){0,STOCK_NPT_WORLD_ANSWER_TICKS,0,2,&b.words[1]};
    r=stock_npt_world_stop(&b.world,0,&ops);
    CHECK(!r.stop && c.calls==2);

    /* The wait for a silent vCPU lasts the 1 s the header states: on a clock
     * that steps 1 ms a reading, a thousand readings. */
    board(3);
    stock_vcpu_set_state(&b.words[1],StockVcpuInGuest);
    c=(Clock){0,10000,0,0,NULL};
    r=stock_npt_world_stop(&b.world,0,&ops);
    CHECK(is(r.stop,"PROCESSOR NO ANSWER") && c.calls>1000 && c.calls<=1002);
}

static void setup(void)
{
    page=VirtualAlloc(NULL,4096,MEM_RESERVE|MEM_COMMIT,PAGE_NOACCESS);
    queue=malloc(sizeof *queue*(size_t)Cap);
    slot_of=malloc(sizeof *slot_of*(size_t)Slots);
    node=malloc(sizeof *node*(size_t)MaxNodes);
    CHECK(page && queue && slot_of && node);
    _Static_assert(sizeof(Shared)<=4096, "one page");
#define FIELD_AT(var, member) (field[var].offset=offsetof(Shared,member), field[var].size=sizeof(((Shared *)0)->member))
    for (unsigned p=0;p<Procs;++p) {
        const size_t base=p*sizeof page->vp[0];
        FIELD_AT(V(p,VReq),vp[0].words.request); FIELD_AT(V(p,VState),vp[0].words.state);
        FIELD_AT(V(p,VPending),vp[0].kick.pending); FIELD_AT(V(p,VSent),vp[0].kick.sent);
        FIELD_AT(V(p,VTaken),vp[0].kick.taken); FIELD_AT(V(p,VTakenSeen),vp[0].kick.taken_seen);
        FIELD_AT(V(p,VFlushSeen),vp[0].flush_seen);
        field[V(p,VTlbCtl)].offset=offsetof(Shared,vp[0].vmcb)+StockVmcbTlbControl;
        field[V(p,VTlbCtl)].size=1;
        for (unsigned k=0;k<PerProc;++k) field[V(p,k)].offset+=base;
        vcpu_of[p].words=&page->vp[p].words; vcpu_of[p].kick=&page->vp[p].kick; vcpu_of[p].ipi=&tag[p];
        shadow_vcpu[p].words=&shadow.vp[p].words; shadow_vcpu[p].kick=&shadow.vp[p].kick;
    }
    FIELD_AT(VEditor,editor); FIELD_AT(VEpoch,shoot.epoch); FIELD_AT(VTable,table);
    for (int i=0;i<2*Procs;++i) tag[i]=i;
    world.vcpu=vcpu_of; world.count=Procs; world.editor=&page->editor; world.shoot=&page->shoot;
    shadow_world.vcpu=shadow_vcpu; shadow_world.count=Procs;
}

int main(void)
{
    setup();
    single_calls();

    /* The protocol as written. */
    static const struct { uint8_t faults, halts, rings; } rows[]={ {2,0,0}, {1,1,0}, {0,1,1}, {1,0,1}, {1,1,1} };
    unsigned long states[sizeof rows/sizeof rows[0]], total=0;
    unsigned long abort_d=0, before_vmrun=0, asleep_seen=0, sleeper_left=0, two_editors=0, editor_kicked=0,
                  woke=0, rang=0;
    for (unsigned i=0;i<sizeof rows/sizeof rows[0];++i) {
        explore(Firmware,rows[i].faults,rows[i].halts,rows[i].rings);
        if (!holds()) { report(__LINE__); return 1; }
        states[i]=got.states; total+=got.states;
        abort_d+=got.abort_d; before_vmrun+=got.kick_before_vmrun; asleep_seen+=got.asleep_seen;
        sleeper_left+=got.sleeper_left; two_editors+=got.two_editors; editor_kicked+=got.editor_kicked;
        woke+=got.woke; rang+=got.rang;
    }
    CHECK(abort_d && before_vmrun && asleep_seen && sleeper_left && two_editors && editor_kicked && woke && rang);

    /* The same rows on two processors, the smallest board the protocol acts
     * on. */
    unsigned long two=0;
    procs=2;
    for (unsigned i=0;i<sizeof rows/sizeof rows[0];++i) {
        explore(Firmware,rows[i].faults,rows[i].halts,rows[i].rings);
        if (!holds()) { report(__LINE__); return 1; }
        two+=got.states;
    }
    procs=Procs;

    /* Broken variants: each must be caught by the same checker. */
    unsigned broken=0;
#define BROKEN(which, faults, halts, rings, caught) do { \
        explore(which,faults,halts,rings); \
        if (!(caught)) { report(__LINE__); return 1; } \
        ++broken; } while (0)
    BROKEN(NoKick,      1,0,0, got.stuck);
    BROKEN(NoWait,      1,0,0, got.p1 && got.p2);
    BROKEN(SkipStepC,   1,0,0, got.p2);
    BROKEN(SeenIsEpoch, 0,0,0, got.p2);
    BROKEN(NoEpoch,     1,0,0, got.p2);
    BROKEN(Unlocked,    1,0,1, got.p1 || got.p2);
    BROKEN(NoFence,     0,0,1, got.stuck);
    BROKEN(BlindSleep,  0,1,1, got.p4);

    /* Controls that must hold, because the editor posts and looks while it
     * holds the lock: the target's state store is older than the store that
     * released the lock to the editor, and no vCPU publishes "in guest" until
     * the lock is free again. So a PAUSE bit cleared before the edit lets
     * nobody in (that the editor clears none is pinned by the single calls),
     * and step D's fence matters only against a sender without the lock (the
     * doorbell ring above). */
    for (unsigned i=0;i<sizeof rows/sizeof rows[0];++i) {
        explore(PauseCleared,rows[i].faults,rows[i].halts,rows[i].rings);
        if (!holds()) { report(__LINE__); return 1; }
    }
    explore(NoFence,2,0,0); if (!holds()) { report(__LINE__); return 1; }

    printf("stock NPT world stop: %lu states of all interleavings of %d processors hold "
           "(two faults %lu, fault and halt %lu, halt and ring %lu, fault and ring %lu, all three %lu), "
           "%u broken variants caught, %lu states of 2 processors hold; one vCPU, silent target, blocked kick, "
           "step C: PASS\n",
           total,(int)Procs,states[0],states[1],states[2],states[3],states[4],broken,two);
    return 0;
}
