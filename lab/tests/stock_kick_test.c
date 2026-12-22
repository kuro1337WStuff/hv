/** @file Host control for the kick (firmware/stock_kick.h over
 * stock_vcpu_words.h): every interleaving of one and two senders with one
 * target over the step before VMRUN, over the sleep, over the check after a
 * window and over an exit that is not 61h.
 *
 * How the programs are cut. The model runs the firmware's own functions. The
 * request and state words and the kick record lie on a page with no access,
 * so each instruction that touches them faults; the fault is one step of the
 * model, which supplies the value a load sees and takes the value a store
 * writes (the instruction itself is executed with the trap flag). MFENCE,
 * the ICR write, the lock release, VMRUN and the two windows are calls, each
 * one step; a sender's early read of `pending` is a load like any other.
 * Whether its ICR is ready is no step: it reads nothing another processor
 * writes. A program's behaviour depends only on what its steps returned, so
 * it is recorded as a tree (one node per step, one child per value) and the
 * exploration walks the trees.
 *
 * Memory model (AMD APM vol. 2, 24593 Rev. 3.46). Each processor has a FIFO
 * store buffer that drains at any time (§7.2 pp. 653-654: loads pass earlier
 * stores, stores keep their order). MFENCE and locked instructions wait for
 * it to be empty. In x2APIC mode the ICR write takes effect without waiting,
 * and may also pass a locked store that precedes it with no fence in between
 * (§16.11.2 p. 1153: the WRMSR "may complete before older store operations
 * are complete and have become globally visible"); in xAPIC mode it is a
 * store like any other.
 *
 * NMI (§15.17 Table 15-10, §15.21.9). One latch at the target. It ends a
 * guest run with EXITCODE 61h and stays pending; in a window it is taken by
 * the gate, which counts it. A window cannot close while one is pending. The
 * gate and the two windows are modelled here; the instructions themselves
 * are checked by stock_kick_entry_test.py.
 *
 * Properties: no request is lost (a target never stays in guest mode or
 * asleep with a request set, although the guest never exits by itself and
 * HLT never ends without an NMI); at most one kick is outstanding
 * (sent - taken is 0 or 1); no stop without a foreign NMI; `pending` is clear
 * when the board has come to rest; a kick goes only to a vCPU seen in guest
 * mode or asleep, the world stop's only to one in guest mode. Broken variants
 * must each be caught. The xAPIC wait for an idle ICR is checked by single
 * calls, with a register page whose accesses are recorded (on a stalled clock,
 * its stores only).
 *
 * Not covered: the board lock (leaving it out only adds interleavings), what a
 * sender waits for after its kick, the timekeeper's polling wait, the
 * processor's actual recognition point of a held NMI, and more than two
 * senders. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdint.h>
#include <intrin.h>

static void model_mfence(void);
static void model_writemsr(unsigned long msr, unsigned __int64 value);
#define _mm_mfence model_mfence
#define __writemsr model_writemsr
#include "../../firmware/stock_kick.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); exit(1); } } while (0)
/* The recorded accesses of the xAPIC register page: the offset, and IcrStore for a store. */
enum { IcrStore=0x1000, IcrLog=32 };

/* ---- Part 1: recording the programs ---- */
enum { VReq, VState, VPending, VSent, VTaken, VSeen, Vars };
enum { EvLoad, EvStore, EvRmw, EvFence, EvSend, EvRelease, EvVmrun, EvChoose, EvAbsorb, EvSleep, EvForeign,
       EvNotTaken, EvEnd };
enum { MaxDepth=64, MaxKids=8, MaxNodes=4096 };
#define MODEL_LEAVE 0xE0000001u

typedef struct { StockVcpuWords words; StockKick kick; } Shared;
static Shared *page;
static uint8_t *icr_page;
static const struct { size_t offset, size; } field[Vars]={
    {offsetof(Shared,words.request),8}, {offsetof(Shared,words.state),4}, {offsetof(Shared,kick.pending),4},
    {offsetof(Shared,kick.sent),8}, {offsetof(Shared,kick.taken),8}, {offsetof(Shared,kick.taken_seen),8}
};

/* One run of one program: the first `len` steps are given their results from
 * `in`, then the run is abandoned at the next step, which is reported. */
static struct {
    uint8_t in[MaxDepth];
    unsigned len, count;
    int kind, var, written;
    int tracing, stepping, step_var, step_write;
} run;
static unsigned icr_log[IcrLog], icr_count;
static unsigned icr_busy;   /* reads of 300h that still show Delivery Status set */
static int icr_open_reads;  /* reads are neither trapped nor recorded; stores are */

static void protect(void *p, int open)
{
    DWORD old;
    CHECK(VirtualProtect(p,4096,open?PAGE_READWRITE:PAGE_NOACCESS,&old));
}
static void icr_close(void)
{
    DWORD old;
    CHECK(VirtualProtect(icr_page,4096,icr_open_reads?PAGE_READONLY:PAGE_NOACCESS,&old));
}
static void put_field(int var, uint8_t value)
{
    uint64_t v=value;
    memcpy((uint8_t *)page+field[var].offset,&v,field[var].size);
}
static int get_field(int var)
{
    uint64_t v=0;
    memcpy(&v,(uint8_t *)page+field[var].offset,field[var].size);
    CHECK(v<256);
    return (int)v;
}
/* A locked instruction, or XCHG with memory, which is locked without the prefix. */
static int locked_instruction(const uint8_t *ip)
{
    for (;;++ip) {
        if (*ip==0xF0) return 1;
        if (!(*ip==0x66 || *ip==0xF2 || *ip==0xF3 || (*ip&0xF0)==0x40)) return *ip==0x86 || *ip==0x87;
    }
}
/* Exception filter around every run of firmware code that touches the pages. */
static int trap(EXCEPTION_POINTERS *e)
{
    const EXCEPTION_RECORD *r=e->ExceptionRecord;
    CONTEXT *c=e->ContextRecord;
    if (r->ExceptionCode==MODEL_LEAVE) return EXCEPTION_EXECUTE_HANDLER;
    if (r->ExceptionCode==EXCEPTION_ACCESS_VIOLATION) {
        const uint8_t *at=(const uint8_t *)r->ExceptionInformation[1];
        const int write=r->ExceptionInformation[0]==1;
        if (at>=icr_page && at<icr_page+4096) {
            if (icr_count>=IcrLog) return EXCEPTION_CONTINUE_SEARCH;
            const unsigned offset=(unsigned)(at-icr_page);
            icr_log[icr_count++]=offset|(write?IcrStore:0);
            protect(icr_page,1);
            if (!write && offset==0x300) {
                *(volatile uint32_t *)(icr_page+0x300)=icr_busy?0x1000u:0u;
                if (icr_busy) --icr_busy;
            }
            run.step_var=-1; run.stepping=1; c->EFlags|=0x100;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (!run.tracing || at<(uint8_t *)page || at>=(uint8_t *)page+4096) return EXCEPTION_CONTINUE_SEARCH;
        int var=0;
        while (var<Vars && at!=(uint8_t *)page+field[var].offset) ++var;
        if (var==Vars) return EXCEPTION_CONTINUE_SEARCH; /* an access inside a word: not modelled */
        if (run.count==run.len) {
            run.kind=!write?EvLoad:locked_instruction((const uint8_t *)c->Rip)?EvRmw:EvStore;
            run.var=var;
            return EXCEPTION_EXECUTE_HANDLER;
        }
        protect(page,1); put_field(var,run.in[run.count]);
        run.step_var=var; run.step_write=write; run.stepping=1; c->EFlags|=0x100;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (r->ExceptionCode==EXCEPTION_SINGLE_STEP && run.stepping) {
        run.stepping=0;
        if (run.step_var<0) icr_close();
        else {
            if (run.step_write) run.written=get_field(run.step_var);
            protect(page,0); ++run.count;
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* A step that is a call. Returns the value the model gives it. */
static uint8_t hook(int kind)
{
    if (run.count==run.len) { run.kind=kind; RaiseException(MODEL_LEAVE,0,0,NULL); }
    return run.in[run.count++];
}
static int msr_writes;
static uint32_t msr_index;
static uint64_t msr_value;
static void model_mfence(void) { if (run.tracing) (void)hook(EvFence); }
static void model_writemsr(unsigned long msr, unsigned __int64 value) { ++msr_writes; msr_index=msr; msr_value=value; }
static int model_ready(void *ctx) { (void)ctx; return 1; }
static void model_send(void *ctx) { (void)ctx; (void)hook(EvSend); }
static const StockKickOps model_ops={model_ready,model_send};
static void model_release(void *ctx) { (void)ctx; (void)hook(EvRelease); }
static void model_absorb(volatile int64_t *taken) { CHECK(taken==&page->kick.taken); (void)hook(EvAbsorb); }
static void model_sleep(volatile int64_t *taken) { CHECK(taken==&page->kick.taken); (void)hook(EvSleep); }
static uint64_t model_vmrun(void) { return hook(EvVmrun); }
static int model_choose(void) { return hook(EvChoose); }
static void model_stop(StockKickResult result)
{
    if (stock_kick_stop_name(result)) (void)hook(result==StockKickForeign?EvForeign:EvNotTaken);
}

/* ---- The programs: one pass of the target, one request of a sender ---- */
enum { Passes=2, OtherExit=0x78 };
/* Variants of the target's pass; TOk is the firmware's order. */
enum { TOk, TLoadFirstD, TLoadFirstSleep, TClearAtOtherExit, TAbsorbOnPending, TClearUntaken, TKeepPending };
static int target_variant;

static void target_pass(void)
{
    StockVcpuWords *w=&page->words;
    StockKick *k=&page->kick;
    StockKickResult result=StockKickNone;
    (void)stock_vcpu_take(w); /* step B */
    if (!model_choose()) {
        int enter;
        if (target_variant==TLoadFirstD) {
            const int asked=stock_vcpu_requested(w);
            stock_vcpu_set_state(w,StockVcpuInGuest);
            model_release(NULL);
            enter=!asked;
            if (asked) stock_vcpu_set_state(w,StockVcpuHost);
        } else enter=stock_kick_enter_guest(w,model_release,NULL);
        if (enter) {
            const uint64_t code=model_vmrun();
            if (target_variant==TAbsorbOnPending) {
                stock_vcpu_set_state(w,StockVcpuHost);
                if (k->pending) result=stock_kick_absorb(k,Passes,model_absorb);
            } else {
                result=stock_kick_exited(w,k,code,Passes,model_absorb);
                if (target_variant==TClearAtOtherExit && code!=STOCK_KICK_EXIT_NMI)
                    _InterlockedExchange(&k->pending,0);
            }
        }
    } else if (target_variant==TLoadFirstSleep) {
        const int asked=stock_vcpu_requested(w);
        stock_vcpu_set_state(w,StockVcpuAsleep);
        model_release(NULL);
        if (!asked) { model_sleep(&k->taken); result=stock_kick_check(k); }
        stock_vcpu_set_state(w,StockVcpuHost);
    } else {
        result=stock_kick_sleep(w,k,model_release,NULL,model_sleep);
        if (target_variant==TClearUntaken && result==StockKickNone) _InterlockedExchange(&k->pending,0);
    }
    /* As a check that does not clear `pending` when the request word is empty. */
    if (target_variant==TKeepPending && result==StockKickTaken && !w->request) _InterlockedExchange(&k->pending,1);
    model_stop(result);
}
static void sender_event(void)
{
    (void)stock_kick(&page->words,&page->kick,STOCK_REQ_EVENT,&model_ops,NULL);
}
static void sender_world(void)
{
    (void)stock_kick_running(&page->words,&page->kick,STOCK_REQ_PAUSE,&model_ops,NULL);
}

typedef struct {
    void (*program)(void);
    uint8_t kind, var, len, kids;
    uint8_t path[MaxDepth];
    struct { uint8_t value, written; uint16_t node; } kid[MaxKids];
} Node;
static Node node[MaxNodes];
static unsigned nodes;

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
static uint16_t new_node(void (*program)(void), const uint8_t *path, unsigned len, int *written)
{
    CHECK(nodes<MaxNodes && len<MaxDepth);
    memcpy(run.in,path,len);
    run.len=len;
    record(program);
    CHECK(run.count==len);
    Node *n=&node[nodes];
    n->program=program; n->kind=(uint8_t)run.kind; n->var=(uint8_t)(run.kind<=EvRmw?run.var:0);
    n->len=(uint8_t)len; n->kids=0; memcpy(n->path,path,len);
    if (written) *written=run.written;
    return (uint16_t)nodes++;
}
/* The step after `from` when `from` returns `value`; *written is what `from` stored. */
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
    const uint16_t to=new_node(n->program,path,n->len+1u,&stored);
    n->kid[n->kids].value=value; n->kid[n->kids].written=(uint8_t)stored; n->kid[n->kids].node=to; ++n->kids;
    if (written) *written=stored;
    return to;
}
static uint16_t root_of(void (*program)(void))
{
    for (unsigned i=0;i<nodes;++i) if (node[i].program==program && !node[i].len) return (uint16_t)i;
    const uint8_t none=0;
    return new_node(program,&none,0,NULL);
}

/* ---- Part 2: the exploration ---- */
enum { MaxProcs=3, BufDepth=4, Rounds=2 };
enum { WinNone, WinAbsorb, WinBeforeHlt, WinHalted, WinAfterHlt };
/* All bytes after the 16-bit members: no padding, compared as memory. */
typedef struct {
    uint16_t at[MaxProcs];                  /* step each processor is at; [0] is the target */
    uint8_t mem[Vars];
    uint8_t buf_var[MaxProcs][BufDepth], buf_val[MaxProcs][BufDepth], depth[MaxProcs];
    uint8_t rounds[MaxProcs], early[MaxProcs], seen_state[MaxProcs];
    uint8_t nmi, window, foreign, zero;
} State;
_Static_assert(sizeof(State)==MaxProcs*2+Vars+2*MaxProcs*BufDepth+4*MaxProcs+4, "State has holes");

static struct {
    int senders, world;      /* number of senders; the second one is the world stop */
    int rounds;              /* requests each sender makes */
    int target;              /* target_variant */
    int x2apic;
    int drop_d_fence, drop_sleep_fence, drop_post_fence, drop_icr_fence;
    int plain_or;            /* the sender's locked OR as a plain load and store */
    int second_kick;         /* the test-and-set reads "clear" whatever is there */
    int no_rewrite;          /* the gate does not move the return address to S2 */
    int foreign;             /* one NMI nobody here sends */
} cfg;
static struct {
    unsigned long states, stuck, overdue, wrong_kick, foreign_stop, not_taken_stop, left_pending;
    unsigned long exit_nmi, exit_other_pending, abort_d, sleep_refused, took_before_hlt, woke, twice_in_window,
        sleeper_left, accepted, early_sends, spurious, read_pending, lost_test_and_set;
} got;

enum { Slots=1u<<23, Cap=1u<<22 };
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
static void advance(State *s, unsigned p, uint8_t value) { s->at[p]=next_node(s->at[p],value,NULL); }
/* A program that ran to its end: the target starts its next pass, a sender its next request. */
static void restart(State *s, unsigned p)
{
    if (node[s->at[p]].kind!=EvEnd) return;
    if (!p) { s->at[0]=root_of(target_pass); return; }
    s->early[p]=0; s->seen_state[p]=0;
    if (s->rounds[p]) --s->rounds[p];
    if (s->rounds[p]) s->at[p]=root_of(node[s->at[p]].program);
}
static void emit(State *s, unsigned p) { restart(s,p); visit(s); }
/* The gate: a locked increment on the target. */
static void take_nmi(State *s) { s->nmi=0; ++s->mem[VTaken]; }

/* Every step processor `p` can take from `s`. Returns the number of those
 * that happen without anybody's choice: not a guest exit of its own, not a
 * HLT that ends without an NMI. */
static unsigned steps(const State *s, unsigned p)
{
    unsigned forced=0;
    if (s->depth[p]) { /* the oldest buffered store becomes visible */
        State t=*s;
        t.mem[t.buf_var[p][0]]=t.buf_val[p][0];
        for (unsigned i=1;i<t.depth[p];++i) { t.buf_var[p][i-1]=t.buf_var[p][i]; t.buf_val[p][i-1]=t.buf_val[p][i]; }
        --t.depth[p]; t.buf_var[p][t.depth[p]]=0; t.buf_val[p][t.depth[p]]=0;
        visit(&t); ++forced;
    }
    if (p && !s->rounds[p]) return forced;
    const Node *n=&node[s->at[p]];
    const unsigned kind=n->kind, var=n->var;
    State t=*s;
    switch (kind) {
    case EvLoad: {
        const uint8_t v=load(s,p,var);
        if (p && var==VState) t.seen_state[p]=v;
        if (p && var==VPending && v) ++got.read_pending;
        if (!p && var==VReq && v) {
            const uint8_t state=load(s,0,VState);
            if (state==StockVcpuInGuest) ++got.abort_d;
            if (state==StockVcpuAsleep) ++got.sleep_refused;
        }
        advance(&t,p,v); emit(&t,p); return forced+1;
    }
    case EvStore: {
        int written;
        t.at[p]=next_node(s->at[p],load(s,p,var),&written);
        buffer_store(&t,p,var,written); emit(&t,p);
        if (!p && var==VSeen) ++got.accepted;
        return forced+1;
    }
    case EvRmw: {
        if (cfg.plain_or && p && var==VReq) {
            int written;
            t.at[p]=next_node(s->at[p],load(s,p,var),&written);
            buffer_store(&t,p,var,written); emit(&t,p); return forced+1;
        }
        if (cfg.x2apic && p && !s->early[p]) { /* the ICR write passes this store if no fence is between */
            uint16_t after=next_node(s->at[p],s->mem[var],NULL);
            if (cfg.drop_icr_fence && node[after].kind==EvFence) after=next_node(after,0,NULL);
            if (node[after].kind==EvSend) {
                State e=*s;
                e.early[p]=1; e.nmi=1; ++got.early_sends;
                visit(&e); ++forced;
            }
        }
        if (s->depth[p]) return forced;
        if (p && var==VPending && s->mem[var]) ++got.lost_test_and_set;
        const uint8_t old=cfg.second_kick && p && var==VPending ? 0 : s->mem[var];
        int written;
        t.at[p]=next_node(s->at[p],old,&written);
        t.mem[var]=(uint8_t)written; emit(&t,p); return forced+1;
    }
    case EvFence: {
        const Node *after=&node[next_node(s->at[p],0,NULL)];
        const int dropped=p ? (cfg.drop_icr_fence && after->kind==EvSend) ||
                              (cfg.drop_post_fence && after->kind==EvLoad && after->var==VState)
                            : after->kind==EvLoad && after->var==VReq &&
                              ((cfg.drop_d_fence && load(s,0,VState)==StockVcpuInGuest) ||
                               (cfg.drop_sleep_fence && load(s,0,VState)==StockVcpuAsleep));
        if (s->depth[p] && !dropped) return forced;
        advance(&t,p,0); emit(&t,p); return forced+1;
    }
    case EvSend:
        if (!cfg.x2apic && s->depth[p]) return forced;
        if (s->seen_state[p]!=StockVcpuInGuest &&
            (s->seen_state[p]!=StockVcpuAsleep || node[s->at[p]].program==sender_world)) ++got.wrong_kick;
        if (!s->early[p]) t.nmi=1;
        advance(&t,p,0); emit(&t,p); return forced+1;
    case EvRelease:
        advance(&t,p,0); emit(&t,p); return forced+1;
    case EvChoose:
        for (uint8_t choice=0;choice<2;++choice) { t=*s; advance(&t,0,choice); emit(&t,0); }
        return forced+1;
    case EvVmrun:
        if (s->nmi) {
            ++got.exit_nmi;
            advance(&t,0,(uint8_t)STOCK_KICK_EXIT_NMI); emit(&t,0); ++forced;
            t=*s; ++got.exit_other_pending;
        }
        advance(&t,0,OtherExit); emit(&t,0); return forced;
    case EvAbsorb:
        if (s->window==WinNone) t.window=WinAbsorb;
        else if (s->nmi) {
            if (s->depth[0]) return forced;
            if (s->mem[VTaken]!=s->mem[VSeen]) ++got.twice_in_window;
            take_nmi(&t);
        } else { t.window=WinNone; advance(&t,0,0); }
        emit(&t,0); return forced+1;
    case EvSleep:
        switch (s->window) {
        case WinNone: t.window=WinBeforeHlt; emit(&t,0); return forced+1;
        case WinBeforeHlt: /* a held NMI may be taken before the HLT or end it */
            if (s->nmi && !s->depth[0]) {
                take_nmi(&t); ++got.took_before_hlt;
                if (!cfg.no_rewrite) t.window=WinAfterHlt;
                emit(&t,0); ++forced; t=*s;
            }
            t.window=WinHalted; emit(&t,0); return forced+1;
        case WinHalted:
            if (s->nmi) {
                if (s->depth[0]) return forced;
                take_nmi(&t); t.window=WinAfterHlt; ++got.woke; emit(&t,0); return forced+1;
            }
            t.window=WinAfterHlt; ++got.spurious; emit(&t,0); /* SMI: HLT ends, nothing taken */
            return forced;
        default:
            if (s->nmi) {
                if (s->depth[0]) return forced;
                if (s->mem[VTaken]!=s->mem[VSeen]) ++got.twice_in_window;
                take_nmi(&t);
            } else { t.window=WinNone; advance(&t,0,0); }
            emit(&t,0); return forced+1;
        }
    default: /* a stop; EvEnd is never stored */
        return forced;
    }
}

static int stopped(const State *s)
{
    return node[s->at[0]].kind==EvForeign || node[s->at[0]].kind==EvNotTaken;
}
static void judge(const State *s, unsigned forced)
{
    const unsigned kind=node[s->at[0]].kind;
    if (kind==EvForeign) { ++got.foreign_stop; return; }
    if (kind==EvNotTaken) { ++got.not_taken_stop; return; }
    if (!cfg.foreign && (unsigned)(s->mem[VSent]-s->mem[VTaken])>1u) ++got.overdue;
    if (forced || s->foreign) return;
    /* Nothing more happens by itself. */
    const unsigned asked=s->mem[VReq];
    if (!cfg.foreign && !s->nmi && s->mem[VPending] && (kind==EvVmrun || (kind==EvSleep && s->window==WinHalted)))
        ++got.left_pending; /* no NMI is on its way: nothing will ever clear it */
    if (kind==EvVmrun && asked) ++got.stuck;
    if (kind==EvSleep && s->window==WinHalted) {
        if (asked & ~(unsigned)STOCK_REQ_PAUSE) ++got.stuck;
        else if (asked) ++got.sleeper_left;
    }
}

static void explore(void)
{
    memset(&got,0,sizeof got);
    memset(slot_of,0,sizeof *slot_of*Slots);
    tail=0;
    target_variant=cfg.target;
    nodes=0;
    State s;
    memset(&s,0,sizeof s);
    s.at[0]=root_of(target_pass);
    for (int p=1;p<=cfg.senders;++p) {
        s.at[p]=root_of(p==2 && cfg.world ? sender_world : sender_event);
        s.rounds[p]=(uint8_t)cfg.rounds;
    }
    s.foreign=(uint8_t)cfg.foreign;
    visit(&s);
    for (unsigned long head=0;head<tail;++head) {
        const State now=queue[head];
        unsigned forced=0;
        if (!stopped(&now)) { /* a stop ends the board: nothing after it is explored */
            for (unsigned p=0;p<=(unsigned)cfg.senders;++p) forced+=steps(&now,p);
            if (now.foreign) { State t=now; t.nmi=1; t.foreign=0; visit(&t); }
        }
        judge(&now,forced);
    }
}
static int holds_but_pending(void)
{
    return !got.stuck && !got.overdue && !got.wrong_kick && !got.foreign_stop && !got.not_taken_stop;
}
static int holds(void) { return holds_but_pending() && !got.left_pending; }
static void start(int senders)
{
    memset(&cfg,0,sizeof cfg);
    cfg.senders=senders; cfg.x2apic=1; cfg.rounds=Rounds;
}

/* ---- Part 3: single calls ---- */
static int window_calls, window_takes_at;
static StockKick *window_kick;
static void counting_window(volatile int64_t *taken)
{
    CHECK(taken==&window_kick->taken);
    if (++window_calls==window_takes_at) ++*taken;
}
static int readies, sends, ready_answer=1;
static StockKick *other_sender_marks; /* set by another sender while this one asks whether it is ready */
static int counting_ready(void *ctx)
{
    (void)ctx; ++readies;
    if (other_sender_marks) other_sender_marks->pending=1;
    return ready_answer;
}
static void counting_send(void *ctx) { (void)ctx; ++sends; }
static const StockKickOps counting={counting_ready,counting_send};
static const StockKickOps ipi_ops={stock_kick_ipi_ready,stock_kick_send_nmi};

static uint64_t ipi_now, ipi_step, ipi_clock_reads;
static uint64_t ipi_clock(void *ctx)
{
    CHECK(ctx==&ipi_now);
    ++ipi_clock_reads;
    return ipi_now+=ipi_step;
}
/* One kick through the real operations. The first `busy` reads of 300h show Delivery Status set; the clock
 * advances `step` per reading. */
static StockKickSendResult icr_send(StockKickIpi *ipi, StockKick *kick, unsigned busy, uint64_t step)
{
    icr_busy=busy; ipi_step=step; icr_count=0; ipi_clock_reads=0;
    memset(icr_log,0,sizeof icr_log);
    memset(kick,0,sizeof *kick);
    return stock_kick_send(kick,&ipi_ops,ipi);
}
static void icr_write(void)
{
    StockKick k;
    /* x2APIC mode: one WRMSR, no clock. There is no register page: a read of 300h would fault. */
    StockKickIpi ipi={NULL,0x12345678u,ipi_clock,&ipi_now};
    msr_writes=0;
    CHECK(icr_send(&ipi,&k,0,100000)==StockKickSent && k.sent==1 && k.pending==1);
    CHECK(msr_writes==1 && msr_index==0x830 && msr_value==UINT64_C(0x1234567800004400) && !ipi_clock_reads);

    /* xAPIC mode. The clock advances 10 ms per reading of it: after the read before the wait, the tenth read of
     * the wait is the last inside the 100 ms bound. Idle at once: one read and no clock reading. Busy first:
     * the reads, then ICR high, then ICR low. */
    ipi.mmio=(volatile uint32_t *)icr_page; ipi.apic_id=0xfe;
    msr_writes=0;
    static const unsigned busy_reads[]={0,1,3,9,10};
    for (unsigned n=0;n<sizeof busy_reads/sizeof busy_reads[0];++n) {
        const unsigned busy=busy_reads[n];
        CHECK(icr_send(&ipi,&k,busy,100000)==StockKickSent && k.sent==1 && k.pending==1 && !msr_writes);
        CHECK(ipi_clock_reads==busy && icr_count==busy+3);
        for (unsigned i=0;i<=busy;++i) CHECK(icr_log[i]==0x300);
        CHECK(icr_log[busy+1]==(IcrStore|0x310) && icr_log[busy+2]==(IcrStore|0x300));
        protect(icr_page,1);
        CHECK(*(uint32_t *)(icr_page+0x310)==0xfe000000u && *(uint32_t *)(icr_page+0x300)==0x4400u);
        icr_close();
    }
    /* Busy past the clock bound: nothing is written, counted or marked. */
    CHECK(icr_send(&ipi,&k,11,100000)==StockKickBlocked && icr_count==11 && !k.sent && !k.pending);
    for (unsigned i=0;i<11;++i) CHECK(icr_log[i]==0x300);
    /* Busy on a stalled clock: the poll count ends the wait, with the same result. Millions of polls: the
     * reads are left untrapped here, so `icr_count` counts stores alone. */
    protect(icr_page,1);
    *(uint32_t *)(icr_page+0x300)=0x1000u;
    icr_open_reads=1; icr_close();
    CHECK(icr_send(&ipi,&k,0,0)==StockKickBlocked && !icr_count && !k.sent && !k.pending);
    CHECK(ipi_clock_reads>1 && ipi_clock_reads<=stock_smp_wait_spins(1000000u)+2);
    icr_open_reads=0; icr_close();
}

static void single_calls(void)
{
    static const struct { StockVcpuState state; int kick, running; } rows[]={
        {StockVcpuHost,0,0}, {StockVcpuInGuest,1,1}, {StockVcpuAsleep,1,0}, {StockVcpuPolling,0,0},
        {StockVcpuParked,0,0}
    };
    for (unsigned i=0;i<sizeof rows/sizeof rows[0];++i) for (int running=0;running<2;++running) {
        StockVcpuWords w={0,0}; StockKick k={0,0,0,0};
        stock_vcpu_set_state(&w,rows[i].state);
        const int want=running?rows[i].running:rows[i].kick;
        readies=sends=0;
        CHECK((running?stock_kick_running:stock_kick)(&w,&k,STOCK_REQ_EVENT,&counting,NULL)==
              (want?StockKickSent:StockKickNotNeeded));
        CHECK(readies==want && sends==want && k.sent==want && k.pending==want &&
              (uint64_t)w.request==STOCK_REQ_EVENT);
        /* Outstanding: the bits are posted, nothing more is asked or sent. */
        CHECK(stock_kick(&w,&k,STOCK_REQ_TIMER,&counting,NULL)==
              (rows[i].kick && !want?StockKickSent:StockKickNotNeeded));
        CHECK(readies==rows[i].kick && sends==rows[i].kick && k.sent==rows[i].kick &&
              (uint64_t)w.request==(STOCK_REQ_EVENT|STOCK_REQ_TIMER));
    }

    for (int running=0;running<2;++running) {
        StockVcpuWords w={0,StockVcpuInGuest}; StockKick k={0,0,0,0};
        /* A sender that is not ready: the caller is told, nothing is marked or counted, and a sender that is
         * ready can still kick this target. */
        readies=sends=0; ready_answer=0;
        CHECK((running?stock_kick_running:stock_kick)(&w,&k,STOCK_REQ_EVENT,&counting,NULL)==StockKickBlocked);
        CHECK(readies==1 && !sends && !k.sent && !k.pending && (uint64_t)w.request==STOCK_REQ_EVENT);
        ready_answer=1;
        CHECK(stock_kick(&w,&k,STOCK_REQ_TIMER,&counting,NULL)==StockKickSent);
        CHECK(sends==1 && k.sent==1 && k.pending==1);
        /* Outstanding, and this sender's ICR stuck: neither callback is called. */
        readies=sends=0; ready_answer=0;
        CHECK((running?stock_kick_running:stock_kick)(&w,&k,STOCK_REQ_EVENT,&counting,NULL)==StockKickNotNeeded);
        CHECK(!readies && !sends && k.sent==1);
        ready_answer=1;
    }
    /* Another sender marks the target while this one asks whether it is ready: the test-and-set decides. */
    { StockVcpuWords w={0,StockVcpuInGuest}; StockKick k={0,0,0,0};
      readies=sends=0; other_sender_marks=&k;
      CHECK(stock_kick(&w,&k,STOCK_REQ_EVENT,&counting,NULL)==StockKickNotNeeded);
      CHECK(readies==1 && !sends && !k.sent);
      other_sender_marks=NULL; }

    /* The check: none, taken, and every way to be foreign, which changes nothing. */
    static const struct { long pending; int64_t sent, taken; uint64_t seen; StockKickResult want; } checks[]={
        {0,0,0,0,StockKickNone}, {1,1,0,0,StockKickNone}, {1,1,1,0,StockKickTaken}, {1,7,7,6,StockKickTaken},
        {0,0,1,0,StockKickForeign},  /* nothing was sent */
        {0,1,2,1,StockKickForeign},  /* one more than was sent */
        {1,2,1,0,StockKickForeign},  /* sent and not yet seen here: the counts differ */
        {1,2,2,0,StockKickForeign},  /* two new ones */
        {0,1,1,0,StockKickForeign}   /* no kick outstanding */
    };
    for (unsigned i=0;i<sizeof checks/sizeof checks[0];++i) {
        StockKick k={checks[i].pending,checks[i].sent,checks[i].taken,checks[i].seen};
        CHECK(stock_kick_check(&k)==checks[i].want);
        if (checks[i].want==StockKickTaken) CHECK(!k.pending && k.taken_seen==(uint64_t)checks[i].taken);
        else CHECK(k.pending==checks[i].pending && k.taken_seen==checks[i].seen);
        CHECK(k.sent==checks[i].sent && k.taken==checks[i].taken);
    }

    /* The bounded absorb. */
    for (int at=1;at<=(int)STOCK_KICK_ABSORB_PASSES;at+=(int)STOCK_KICK_ABSORB_PASSES-1) {
        StockKick k={1,1,0,0}; window_kick=&k; window_calls=0; window_takes_at=at;
        CHECK(stock_kick_absorb(&k,STOCK_KICK_ABSORB_PASSES,counting_window)==StockKickTaken);
        CHECK(window_calls==at && !k.pending);
    }
    { StockKick k={1,1,0,0}; window_kick=&k; window_calls=0; window_takes_at=0;
      CHECK(stock_kick_absorb(&k,STOCK_KICK_ABSORB_PASSES,counting_window)==StockKickNotTaken);
      CHECK(window_calls==(int)STOCK_KICK_ABSORB_PASSES && k.pending==1); }
    /* Only a 61h exit opens a window. */
    for (uint64_t code=0;code<0x500;++code) {
        StockVcpuWords w={0,StockVcpuInGuest}; StockKick k={1,1,0,0}; window_kick=&k; window_calls=0; window_takes_at=1;
        const StockKickResult r=stock_kick_exited(&w,&k,code,STOCK_KICK_ABSORB_PASSES,counting_window);
        CHECK(w.state==StockVcpuHost);
        CHECK(code==0x61 ? r==StockKickTaken && window_calls==1 && !k.pending
                         : r==StockKickNone && !window_calls && k.pending==1);
    }
    CHECK(!strcmp(stock_kick_stop_name(StockKickForeign),"PHYSICAL NMI"));
    CHECK(!strcmp(stock_kick_stop_name(StockKickNotTaken),"NMI NOT TAKEN"));
    CHECK(!stock_kick_stop_name(StockKickNone) && !stock_kick_stop_name(StockKickTaken));

    icr_write();
}
static void trapped_single_calls(void)
{
    __try { single_calls(); }
    __except (trap(GetExceptionInformation())) { CHECK(!"trapped outside a model run"); }
}

int main(void)
{
    page=VirtualAlloc(NULL,4096,MEM_RESERVE|MEM_COMMIT,PAGE_NOACCESS);
    icr_page=VirtualAlloc(NULL,4096,MEM_RESERVE|MEM_COMMIT,PAGE_NOACCESS);
    queue=malloc(sizeof *queue*(size_t)Cap);
    slot_of=malloc(sizeof *slot_of*(size_t)Slots);
    CHECK(page && icr_page && queue && slot_of);

    trapped_single_calls();

    /* The protocol as written, in both APIC modes. */
    unsigned long total=0, one=0, two=0, world=0;
    for (int x2=0;x2<2;++x2) {
        start(1); cfg.x2apic=x2; explore(); CHECK(holds()); one=got.states; total+=got.states;
        CHECK(got.states>500 && got.exit_nmi && got.exit_other_pending && got.abort_d && got.sleep_refused &&
              got.took_before_hlt && got.woke && got.accepted && got.spurious && !got.twice_in_window &&
              !got.early_sends);
        start(2); cfg.x2apic=x2; explore(); CHECK(holds() && !got.twice_in_window); two=got.states; total+=got.states;
        CHECK(got.read_pending && got.lost_test_and_set); /* both ways a second sender stands back */
        start(2); cfg.x2apic=x2; cfg.world=1; explore(); CHECK(holds()); world=got.states; total+=got.states;
        CHECK(got.sleeper_left); /* the world stop leaves a sleeper asleep with its doorbell */
    }

    /* A foreign NMI is a stop, never NMI NOT TAKEN: with no sender on every
     * path that takes it, with a sender on some path (the two cases in which
     * a kick hides it are in the header). */
    start(0); cfg.foreign=1; explore(); CHECK(got.foreign_stop && !got.not_taken_stop && !got.accepted);
    start(1); cfg.foreign=1; explore(); CHECK(got.foreign_stop && !got.not_taken_stop);

    /* Broken variants: each must be caught by the same checker. */
    unsigned broken=0;
#define BROKEN(senders, set, caught) do { \
        start(senders); set; explore(); \
        if (!(caught)) { fprintf(stderr,"line %d: variant not caught: %s\n",__LINE__,#set); return 1; } \
        ++broken; } while (0)
    /* No fence before the request is loaded at step D, and before the sleep. */
    BROKEN(1, cfg.drop_d_fence=1, got.stuck);
    BROKEN(1, cfg.drop_sleep_fence=1, got.stuck);
    /* The request loaded before the state store, at step D and at the sleep. */
    BROKEN(1, cfg.target=TLoadFirstD, got.stuck);
    BROKEN(1, cfg.target=TLoadFirstSleep, got.stuck);
    /* The gate does not move the saved RIP to S2. */
    BROKEN(1, cfg.no_rewrite=1, got.stuck);
    /* A second kick while one is outstanding. */
    BROKEN(2, cfg.second_kick=1, got.overdue && got.foreign_stop);
    /* No fence before the ICR write: a false PHYSICAL NMI in x2APIC mode. */
    BROKEN(1, cfg.drop_icr_fence=1, got.foreign_stop && got.early_sends);
    /* The flag cleared at an exit that was not 61h. */
    BROKEN(2, cfg.target=TClearAtOtherExit, got.foreign_stop);
    /* The bounded absorb started on the flag and not on a 61h exit. */
    BROKEN(1, cfg.target=TAbsorbOnPending, got.not_taken_stop);
    /* The flag cleared although `taken` did not advance. */
    BROKEN(2, cfg.target=TClearUntaken, got.foreign_stop);
    /* The sender's locked OR replaced by a plain store, with its fence gone. */
    BROKEN(1, (cfg.plain_or=1, cfg.drop_post_fence=1), got.stuck);
    /* `pending` left set when the request word is empty. With one request there is no later one to strand, and
     * nothing but the rest property sees it. */
    BROKEN(1, (cfg.rounds=1, cfg.target=TKeepPending), got.left_pending && holds_but_pending());

    /* Controls that must hold. The sender's fence after the locked OR is not
     * observable: a locked instruction already orders the store before the
     * later load (APM vol. 2 §7.2 p. 654). It carries the order only if the
     * OR is not locked. */
    start(2); cfg.drop_post_fence=1; explore(); CHECK(holds());
    start(1); cfg.plain_or=1; explore(); CHECK(holds());
    /* In xAPIC mode the ICR write is a store and needs no fence. */
    start(2); cfg.x2apic=0; cfg.drop_icr_fence=1; explore(); CHECK(holds() && !got.early_sends);

    printf("stock kick: %lu states of all interleavings hold (x2APIC: %lu with one sender, %lu with two, %lu with a world stop), "
           "%u broken variants caught; return values, check, bounded absorb, ICR write: PASS\n",
           total,one,two,world,broken);
    return 0;
}
