/* Host check of the run loops of two to four processors against each other
 * (firmware/stock_uefi.h with HV_STOCK_SMP = 2): the firmware's own join, loop,
 * wait and stop, one fiber per processor. A scheduler with a fixed seed may
 * switch at every locked operation, fence, pause, compiler barrier (so before
 * and after each run-state store), lock release and take, clock read, NMI
 * message and guest step. All processors see one order of memory operations:
 * store buffering is not shown, and no real NMI, GIF, HLT or TLB takes part.
 * The guests are models. Modes:
 *   1 requests and acknowledgements with HLT, own timers, first fetches, RTC
 *   2 INIT and STARTUP to a vCPU in any state
 *   3 mode 1, ended by one vCPU's terminal exit
 *   4 mode 1, ended by a stop raised without the lock
 *   5 every vCPU writes and executes one page of a loaded image: each write
 *     takes execute away and each fetch takes write away, so one fault of a
 *     vCPU comes again and again, and none of it may stop the board
 *   6 mode 5, and one vCPU fetches a data page of that image from its code: the
 *     image owner answers and does not make it executable, which has to stop the
 *     board by the third report
 *   7 vCPU 0 starts the others together, again and again, with the start code of
 *     the pinned firmware while its DXE core is not admitted: they fetch from one
 *     low page and count in it, and each write takes execute away
 *   8 the same after the core, where a written page stays executable, but vCPU 0
 *     writes and executes a page of an image in the block of the second start
 *     page, and each such fetch makes that start page cold again. With paging on
 *     it has to be served to a vCPU that never faulted on it. A board that serves
 *     it only to the one that did stops at seeds 149, 169, 279 and others
 *   9 vCPU 0 starts the others one by one as Windows does
 * Every mode has two to four vCPUs. In 7 to 9 no order may stop the board or
 * bring the line HV:NPT:LOOP.
 * Modes 1 to 4 run twice. In the second pass the guests also execute instructions
 * that end in an event of their own: a single-stepped CPUID or local APIC store
 * (#DB), a WRMSR of a non-canonical FS.base (#GP, then in half the cases the
 * repaired write, restarted with RFLAGS.RF set), and a CPUID behind a MOV to
 * DR7. Each entry is checked for exactly the event its vCPU is owed, at the
 * right RIP. An NMI that meets an injected event may cut its delivery; the model
 * then reports the event in EXITINTINFO. Whether a processor can take the exit
 * for an NMI that is pending at VMRUN before the event, and what it records
 * then, is not known from the manual; a loss there would not show here.
 *
 * With 40,000 seeds: 2565755 halts, 286462 first fetches, 276945 table changes,
 * 537255 starts and 1733241 interrupts taken in the first pass. A change of the
 * loop that moves no seam leaves them equal.
 * A failure names its pass, mode and seed. Arguments: the number of seeds, the
 * first seed.
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_run_interleave_test.c
 */
#define HV_STOCK_SMP 2
#ifndef SEEDS
#define SEEDS 3000
#endif
#include <Uefi.h>
#include <intrin.h>
static void seam(void);
#define STOCK_BOARD_UNLOCKED(board) ((void)(board), seam())
#define STOCK_BOARD_TAKEN(board) ((void)(board), seam())
#define _mm_mfence() seam()
#define _mm_pause() seam()
#define _ReadWriteBarrier() seam()
#define _InterlockedOr64(a,b) (seam(),_InterlockedOr64(a,b))
#define _InterlockedExchange64(a,b) (seam(),_InterlockedExchange64(a,b))
#define _InterlockedExchange(a,b) (seam(),_InterlockedExchange(a,b))
#define _InterlockedExchangeAdd(a,b) (seam(),_InterlockedExchangeAdd(a,b))
#define _InterlockedIncrement64(a) (seam(),_InterlockedIncrement64(a))
#define _InterlockedCompareExchange(a,b,c) (seam(),_InterlockedCompareExchange(a,b,c))
/* Every processor has debug registers of its own. */
static unsigned current;
static unsigned long long dr_of[5][8];
#define __writedr(i,v) ((void)(dr_of[current][i]=(unsigned long long)(v)))
#define __readdr(i) (dr_of[current][i])
#include "stock_vcpu_harness.h"
__declspec(dllimport) void *__stdcall ConvertThreadToFiber(void *parameter);
__declspec(dllimport) void *__stdcall CreateFiber(size_t stack, void (__stdcall *entry)(void *), void *parameter);
__declspec(dllimport) void __stdcall DeleteFiber(void *fiber);
__declspec(dllimport) void __stdcall SwitchToFiber(void *fiber);

enum { Max=4, MaxExits=1<<16, FetchPages=64, Accesses=24 };
#define PageBase UINT64_C(0x600000)
/* The image of modes 5 and 6: two pages of code, then data. The shared page is
 * the second one; the first holds the code that writes. */
#define ImageBase UINT64_C(0xa00000)
#define ImageCode (ImageBase+0x1000)
#define SharedPage (ImageBase+0x2000)
#define ImageData (ImageBase+0x3000)
/* The start pages of modes 7 to 9: the page of the STARTUP vector, and the one
 * the firmware's start code jumps to. */
static UINT64 start_low, start_high;
static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 page0[EFI_PAGE_SIZE], long_state[EFI_PAGE_SIZE];
static StockSmpCpu records[Max];
static UINT8 *block;
static void *fiber[Max+1];
static unsigned fibers, cpus, mode, rate, rounds;
static int with_events; /* the second pass */
static int live, nmi[Max+1], parked[Max+1], asleep[Max+1];
static UINT64 seed, state, steps, limit, trigger;
#if HV_FORCED_EXIT
static UINT64 forced; /* runs of the guest that the board's timer ended */
/* The RTC while every guest computes: rtc_target waits for its interrupt
 * without an exit, and until then the others execute nothing that exits. Only a
 * processor that armed its timer for the RTC can end that. At other times
 * rtc_switcher turns the RTC off and on again. */
static unsigned rtc_spin, rtc_switcher;
static UINT64 rtc_spins, rtc_switches;
/* Two NMIs from nmi_from to nmi_to, the second while the first one's handler
 * runs. Step 1: the first is sent; 2: its handler runs and waits for the second
 * to be sent; 3: it returns, and then no guest executes anything that exits, so
 * that only the board's look for a waiting NMI can bring the second; 4: that
 * one's handler runs. */
static unsigned nmi_step, nmi_from, nmi_to;
static UINT64 nmi_seconds;
#endif

static UINT64 rnd(void) { state^=state<<13; state^=state>>7; state^=state<<17; return state; }
static void die(const char *why)
{
    fprintf(stderr,"%smode %u seed %llu cpus %u step %llu cpu %u: %s\n",with_events ? "with events, " : "",mode,(unsigned long long)seed,cpus,(unsigned long long)steps,current,why);
    for (unsigned k=0;k<cpus && stock_board.smp;++k)
        fprintf(stderr,"  vcpu %u state %ld req %llx life %u halted %u asleep %d parked %d nmi %d pending %ld sent %lld taken %lld\n",k,
                stock_board_smp.vcpu[k]->words.state,(unsigned long long)stock_board_smp.vcpu[k]->words.request,stock_board_smp.record[k].life,
                stock_board_smp.vcpu[k]->halted,asleep[k],parked[k],nmi[k],stock_board_smp.cpu[k]->kick.pending,
                (long long)stock_board_smp.cpu[k]->kick.sent,(long long)stock_board_smp.cpu[k]->kick.taken);
    fprintf(stderr,"  stop raised %ld reason %s\n",stock_board.stop.raised,stock_board.stop.reason ? stock_board.stop.reason : "none");
    exit(1);
}
static int runnable(unsigned t) { return !parked[t] && !(asleep[t] && !nmi[t]); }
static void yield(void)
{
    unsigned c[Max+1], n=0;
    nmi[current]=harness_nmi_pending;
    for (unsigned t=0;t<fibers;++t) if (t!=current && runnable(t)) c[n++]=t;
    if (!n) { if (!runnable(current)) die("nobody can run: a wake was lost"); return; }
    const unsigned t=c[rnd()%n];
    current=t; harness_nmi_pending=nmi[t];
#if HV_FORCED_EXIT
    harness_processor=t;
#endif
    SwitchToFiber(fiber[t]);
}
static void seam(void)
{
    if (!live) return;
    if (++steps>limit) die("the run does not end");
    if (rnd()%rate==0) yield();
}
static int message_ready(void *ctx) { (void)ctx; seam(); return 1; }
static void message_send(void *ctx)
{
    const unsigned t=stock_board_smp.slot_of[(StockKickIpi *)ctx-stock_board_smp.ipi];
    if (t==current) die("a kick to itself");
    if (nmi[t]) die("two kicks outstanding at one processor");
    nmi[t]=1; seam();
}
static const StockKickOps test_ops={message_ready,message_send};
static void at_sleep(void) { asleep[current]=1; while (!harness_nmi_pending) yield(); asleep[current]=0; }
static void at_park(void)
{
    if (!current) die("the first processor parks");
    parked[current]=1;
    for (;;) yield();
}
static UINT64 at_msr(unsigned index) { return index==STOCK_SMP_APIC_BASE_MSR ? (current ? 0xfee00800u : 0xfee00900u) : 0; }
static void __stdcall processor(void *p)
{
    while (!records[(UINTN)p].join) yield();
    StockSmpRunAp((UINTN)p);
}
static void __stdcall outsider(void *p) /* as a waiter whose bound ran out: claims and posts, holds no lock */
{
    (void)p;
    while (steps<trigger || !stock_board.smp) yield();
    if (stock_board_stop_claim(&stock_board.stop,"OUTSIDER",1)) {
        (void)_InterlockedExchange(&StockNmiBoardStop,1);
        for (uint32_t k=0;k<stock_board_smp.count;++k)
            (void)stock_kick(&stock_board_smp.vcpu[k]->words,&stock_board_smp.cpu[k]->kick,STOCK_REQ_STOP,&test_ops,&stock_board_smp.ipi[k]);
    }
    parked[current]=1;
    for (;;) yield();
}

/* ---- the guests ---- */
typedef struct {
    unsigned lives, phase, vec, replied, cli, waiting, rounds, tstep, tset, tgot, rwait, rgot, r0, done, halted, bring, page, fetch, op, accesses;
    /* The second pass: the event the next entry owes this guest and its RIP;
     * RFLAGS to go on with; FS.base; a MOV to DR7 or a repaired WRMSR is under way;
     * a breakpoint is due, 2: together with a single step. */
    UINT64 owed, owed_rip, flags, fs;
    unsigned dr7, repair, repaired, bp;
#if HV_FORCED_EXIT
    unsigned rset; /* step of turning the RTC off and on */
    unsigned nin, nsend; /* 1 in the NMI handler, 2 at its intercepted IRET; the second NMI is on its way */
    UINT64 nrip, nflags; /* where that IRET returns to */
#endif
    unsigned round, target, point, running, finished; /* modes 7 to 9 */
} Guest;
static Guest G[Max];
static unsigned sent_req[Max][Max], got_req[Max][Max], sent_ack[Max][Max], got_ack[Max][Max], arrivals[Max], expect[Max];
static unsigned done, all, up, rtc_target, rtc_used, spin_all, stopper, bad_stop;
static UINT64 tlb_sum[Max], wakes, fetches, edits_seen, starts, irqs, refaults;
static unsigned bad_fetches;
static UINT64 traps, faults, repairs, dr_writes, cuts, breaks;
/* What vCPU `me` keeps in DR0-DR3: register `me` has an address it stores to. */
static UINT64 dr_own(unsigned me, unsigned i) { return i==me ? STOCK_APIC_BASE+0x80 : UINT64_C(0x5000)*(me+1)+i; }
#define REQ(i) (0x51u+0x10u*(i))
#define ACK(j) (0x91u+0x10u*(j))
enum { TimerVec=0xd2, RtcVec=0xc2, FinVec=0xe2 };

static UINT64 leaf_of(UINT64 gpa)
{
    if (gpa<0x200000) return w01_table(arena,W01PtRam)[gpa>>12]&~UINT64_C(0x60);
    const UINT64 t=stock_dxe_window_find(gpa&~UINT64_C(0x1fffff));
    return t ? w01_table(arena,t)[(gpa>>12)&511]&~UINT64_C(0x60) : 0;
}
static UINT64 window_sum(UINT64 base)
{
    const UINT64 t=stock_dxe_window_find(base);
    UINT64 s=w01_table(arena,W01PdRam)[base>>21]&~UINT64_C(0x60);
    if (t) for (unsigned i=0;i<512;++i) s=s*31+(w01_table(arena,t)[i]&~UINT64_C(0x60));
    return s;
}
static UINT64 table_sum(void)
{
    UINT64 s=window_sum(PageBase);
    if (mode==5 || mode==6 || mode==8) s+=7*window_sum(ImageBase);
    if (mode>=7) s+=13*window_sum(start_high&~UINT64_C(0x1fffff))+17*leaf_of(start_low);
    return s;
}
static int mmio(UINT8 *vmcb, UINT64 *frame, unsigned reg, UINT32 value, HarnessExit *e)
{
    *stock_cpu_gpr(vmcb,frame,3)=STOCK_APIC_BASE+reg; FIELD(UINT64,Rax)=value;
    FIELD(UINT8,0xd0)=2; FIELD(UINT8,0xd1)=0x89; FIELD(UINT8,0xd2)=0x03;
    e->exitcode=0x400; e->info1=(UINT64_C(1)<<32)|6; e->info2=STOCK_APIC_BASE+reg;
    return 1;
}
static int send(unsigned me, UINT8 *vmcb, UINT64 *frame, unsigned to, UINT32 low, HarnessExit *e)
{
    const int logical=((low>>8)&7u)==0 && !(low&0xc0000u) && rnd()%2;
    stock_board_smp.vcpu[me]->apic.icr_high=(logical ? 1u<<to : to)<<24;
    return mmio(vmcb,frame,0x300,low|0x4000u|(logical ? 0x800u : 0),e);
}
static int halt(Guest *g, UINT8 *vmcb, int on, HarnessExit *e)
{
    FIELD(UINT64,Flags)=on ? 0x202 : 0x2; FIELD(UINT32,0x68)=on ? 1 : 0; g->cli=0;
    e->exitcode=0x78; e->length=1; ++wakes;
    return 1;
}
static int cpuid(UINT8 *vmcb, UINT64 *frame, HarnessExit *e)
{
    *stock_cpu_gpr(vmcb,frame,0)=0; e->exitcode=0x72; e->length=2;
    return 1;
}
static int fetch(Guest *g, HarnessExit *e) /* a first fetch, if the page is not executable now */
{
    const UINT64 gpa=PageBase+(UINT64)g->page*EFI_PAGE_SIZE, leaf=leaf_of(gpa);
    if (leaf && !(leaf>>63)) { g->fetch=0; return 0; }
    e->exitcode=0x400; e->info1=(UINT64_C(1)<<32)|0x15; e->info2=gpa; ++fetches;
    return 1;
}
/* One access to the shared page; the guest goes on when the leaf grants it. A
 * block without a table of its own is writable and not executable. */
static int contend(Guest *g, UINT8 *vmcb, HarnessExit *e)
{
    if (!g->op) g->op=1+(unsigned)(rnd()%2);
    const int write=g->op==1;
    const UINT64 leaf=leaf_of(SharedPage);
    if (write ? !leaf || (leaf&2) : leaf && !(leaf>>63)) {
        g->op=0; FIELD(UINT64,Rip)=ImageCode+0x800;
        if (++g->accesses==Accesses) g->rounds=rounds;
        return 0;
    }
    FIELD(UINT64,Rip)=write ? ImageCode : SharedPage;
    e->exitcode=0x400; e->info1=(UINT64_C(1)<<32)|(write ? 7 : 0x15); e->info2=SharedPage;
    return 1;
}
static unsigned next_page;
static void begin_fetch(Guest *g)
{
    if (next_page<FetchPages-1 && rnd()%3) ++next_page; /* else the page another one may be fetching */
    g->page=next_page; g->fetch=1;
}
static void take(unsigned me, UINT8 *vmcb)
{
    Guest *g=&G[me];
    const unsigned v=FIELD(UINT8,0x64);
    FIELD(UINT32,0x60)&=~0x100u; FIELD(UINT64,Flags)=2;
    g->phase=1; g->vec=v; g->replied=0; ++irqs;
    for (unsigned i=0;i<cpus;++i) {
        if (v==REQ(i)) { if (++got_req[i][me]>sent_req[i][me]) die("a request delivered twice or to nobody's order"); return; }
        if (v==ACK(i)) { if (++got_ack[i][me]>sent_ack[i][me]) die("an acknowledgement delivered twice"); g->waiting=0; g->replied=1; return; }
    }
    g->replied=1;
    if (v==TimerVec) { if (++g->tgot>g->tset) die("a timer interrupt of an earlier life, or twice"); return; }
    if (v==RtcVec) { if (me!=rtc_target) die("the RTC interrupt at another vCPU"); ++g->rgot; return; }
    if (v==FinVec && all) return;
    die("a vector nobody sent");
}
static void set_rtc(int on) { stock_board.ports.ram->cmos[0x0b]=(UINT8)(on ? 0x42 : 2); stock_board.ports.ram->cmos_written[0x0b]=1; }
#if HV_FORCED_EXIT
static int out8(UINT8 *vmcb, UINT64 *frame, unsigned port, UINT8 value, HarnessExit *e) /* out dx, al */
{
    FIELD(UINT64,Rax)=value; *stock_cpu_gpr(vmcb,frame,2)=port;
    e->exitcode=0x7b; e->info1=((UINT64)port<<16)|(1u<<9)|(1u<<4); e->info2=FIELD(UINT64,Rip)+1; e->length=1;
    return 1;
}
/* Register B of the RTC: periodic interrupts off, some time, on again. */
static int switch_rtc(Guest *g, UINT8 *vmcb, UINT64 *frame, HarnessExit *e)
{
    switch (g->rset) {
    case 1: case 4: ++g->rset; return out8(vmcb,frame,0x70,0x0b,e);
    case 2: ++g->rset; return out8(vmcb,frame,0x71,0x02,e);
    case 3: if (rnd()%8==0) ++g->rset; return 0;
    default: g->rset=0; ++rtc_switches; return out8(vmcb,frame,0x71,0x42,e);
    }
}
/* One step of the NMI handler. */
static int nmi_handler(Guest *g, UINT8 *vmcb, HarnessExit *e)
{
    if (g->nin==1) {
        if (nmi_step==2) return 0;
        if (!(FIELD(UINT32,0x0c)&(1u<<20))) die("the IRET of an NMI handler is not intercepted");
        g->nin=2; e->exitcode=0x74;
        return 1;
    }
    g->nin=0; FIELD(UINT64,Rip)=g->nrip; FIELD(UINT64,Flags)=g->nflags;
    if (nmi_step==4) { nmi_step=0; ++nmi_seconds; }
    return 0;
}
#endif

/* ---- the second pass: instructions that end in an event ---- */
#define DB UINT64_C(0x80000301) /* EVENTINJ: valid, exception, vector 1 */
#define GP UINT64_C(0x80000b0d) /* valid, exception, error code 0, vector 13 */
#define NMI_EVENT UINT64_C(0x80000202) /* valid, NMI, vector 2 */
static int wrmsr_fs(UINT8 *vmcb, UINT64 *frame, UINT64 value, HarnessExit *e)
{
    *stock_cpu_gpr(vmcb,frame,1)=0xc0000100u; FIELD(UINT64,Rax)=(UINT32)value; *stock_cpu_gpr(vmcb,frame,2)=value>>32;
    e->exitcode=0x7c; e->info1=1; e->length=2;
    return 1;
}
static int raise_event(unsigned me, UINT8 *vmcb, UINT64 *frame, HarnessExit *e)
{
    Guest *g=&G[me];
    const UINT64 rip=FIELD(UINT64,Rip);
    g->flags=FIELD(UINT64,Flags);
    switch (rnd()%5) {
    case 0: case 1:
        FIELD(UINT64,Flags)=g->flags|0x100|(rnd()%2 ? 0x10000 : 0); FIELD(UINT64,Dr6)=0xffff0ff0u|(me+1); FIELD(UINT32,0x68)=(UINT32)(rnd()%2);
        g->owed=DB; g->owed_rip=rip+2;
        return rnd()%2 ? mmio(vmcb,frame,0x80,0,e) : cpuid(vmcb,frame,e);
    case 2: case 3:
        g->owed=GP; g->owed_rip=rip;
        return wrmsr_fs(vmcb,frame,UINT64_C(0x800000000000)|me,e);
    default:
        if (rnd()%2) {
            g->dr7=1; FIELD(UINT64,Dr7)=0x2400u|(me<<16); /* the MOV itself does not exit */
            return cpuid(vmcb,frame,e);
        }
        /* A write breakpoint of 4 bytes in register `me`, also with a single step. */
        g->bp=1+(unsigned)(rnd()%2);
        FIELD(UINT64,Dr7)=0x2400u|(1u<<(2*me))|(0xdu<<(16+4*me));
        FIELD(UINT64,Flags)=g->flags|(g->bp==2 ? 0x100 : 0); FIELD(UINT64,Dr6)=0xffff0ff0u|((me+1)&15u); FIELD(UINT32,0x68)=(UINT32)(rnd()%2);
        g->owed=DB; g->owed_rip=rip+2;
        return mmio(vmcb,frame,0x80,0,e);
    }
}
static UINT64 cutting[Max];
static void cut(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,0x88)=cutting[current]; }
/* What this entry injects is what the guest is owed.
 * @return 1: a pending NMI ends the guest within the delivery. */
static int judge_event(unsigned me, UINT8 *vmcb)
{
    Guest *g=&G[me];
    const UINT64 event=(FIELD(UINT64,0xa8)>>31)&1 ? FIELD(UINT64,0xa8) : 0;
    if ((me && !(FIELD(UINT64,Cr0)&1)) || !g->lives) { if (event) die("an event of the old life"); return 0; }
    for (unsigned i=0;i<4;++i) if (dr_of[me][i]!=dr_own(me,i)) die("DR0-DR3 are not this vCPU's");
#if HV_FORCED_EXIT
    const int an_nmi=event==NMI_EVENT && !g->owed && !g->nin && me==nmi_to && (nmi_step==1 || nmi_step==3);
    if (!an_nmi)
#endif
    if (event!=g->owed) die(g->owed ? "the event of this vCPU is lost, or another one is injected" : "an injected event nobody raised");
    if (g->repaired) {
        if (FIELD(UINT64,Flags)&0x10000) die("RF after a completed WRMSR");
        g->repaired=0; g->fs^=0x1000; ++repairs;
    }
    if (with_events && FIELD(UINT64,0x448)!=g->fs) die("an FS.base this vCPU did not write");
    if (g->dr7) {
        if (FIELD(UINT64,Dr7)!=(0x2400u|(me<<16))) die("a DR7 this vCPU did not write");
        g->dr7=0; ++dr_writes;
    }
    if (!event) return 0;
#if HV_FORCED_EXIT
    if (an_nmi) {
        if (harness_nmi_pending && rnd()%2) { cutting[me]=event; ++cuts; return 1; }
        g->nin=1; g->nrip=FIELD(UINT64,Rip); g->nflags=FIELD(UINT64,Flags); ++nmi_step;
        FIELD(UINT64,Rip)=UINT64_C(0xfffff80000f00000); FIELD(UINT64,Flags)=2;
        return 0;
    }
#endif
    if (FIELD(UINT64,Rip)!=g->owed_rip) die("the event at another RIP");
    const UINT64 dr6=g->bp ? 0xffff0ff0u|(1u<<me)|(g->bp==2 ? 0x4000u : 0) : 0xffff4ff0u;
    if (event==DB && (FIELD(UINT64,Dr6)!=dr6 || (FIELD(UINT32,0x68)&1) || (FIELD(UINT64,Flags)&0x10000)))
        die("DR6, the shadow or RF after a stepped instruction or a breakpoint");
    if (g->bp && FIELD(UINT64,Dr7)!=(0x400u|(1u<<(2*me))|(0xdu<<(16+4*me)))) die("DR7 of a queued breakpoint");
    if (harness_nmi_pending && rnd()%2) { cutting[me]=event; ++cuts; return 1; }
    if (g->bp) { g->bp=0; ++breaks; FIELD(UINT64,Dr7)=0x400; }
    FIELD(UINT64,Flags)=g->flags; g->owed=0;
    if (event==DB) ++traps;
    else { ++faults; if (rnd()%2) g->repair=1; else FIELD(UINT64,Rip)+=2; }
    return 0;
}
/* One step of the guest. @return 1: it exits with *e. */
static int act(unsigned me, UINT8 *vmcb, UINT64 *frame, HarnessExit *e)
{
    Guest *g=&G[me];
    if (spin_all) return 0;
#if HV_FORCED_EXIT
    if (rtc_spin && me!=rtc_target) return 0;
    if (g->nin) return nmi_handler(g,vmcb,e);
    if (nmi_step==3) return 0;
#endif
    if (g->phase==2) { g->phase=0; FIELD(UINT64,Flags)=0x202; return 0; }
    if (g->phase==1) {
        for (unsigned i=0;!g->replied && i<cpus;++i) if (g->vec==REQ(i)) { g->replied=1; ++sent_ack[me][i]; return send(me,vmcb,frame,i,ACK(me),e); }
        g->phase=2;
        return mmio(vmcb,frame,0xb0,0,e);
    }
    if (g->cli==2) { g->cli=0; FIELD(UINT64,Flags)=0x202; return 0; }
    if (g->cli==1) g->cli=2;
    if (g->fetch) return fetch(g,e);
    if (g->repair) { g->repair=0; g->repaired=1; FIELD(UINT64,Flags)|=0x10000; return wrmsr_fs(vmcb,frame,g->fs^0x1000,e); }
#if HV_FORCED_EXIT
    if (g->rset) return switch_rtc(g,vmcb,frame,e);
    if (nmi_step && me==nmi_from) {
        if (nmi_step!=2) return 0;
        if (!g->nsend) { g->nsend=1; return send(me,vmcb,frame,nmi_to,0x400,e); }
        g->nsend=0; nmi_step=3; /* this step comes after the exit that sent it */
        return 0;
    }
    if (g->rwait==2) {
        if (g->rgot==g->r0) return 0;
        g->rwait=0; rtc_spin=0; ++rtc_spins;
        return 0;
    }
#endif
    if (with_events && !g->tstep && rnd()%5==0) return raise_event(me,vmcb,frame,e);
    if (g->tstep==1) { g->tstep=2; return mmio(vmcb,frame,0x320,TimerVec,e); }
    if (g->tstep==2) { g->tstep=3; ++g->tset; return mmio(vmcb,frame,0x380,3000u+(UINT32)(rnd()%60000),e); }
    if (g->tstep==3) { if (g->tgot==g->tset) { g->tstep=0; return 0; } return rnd()%4 ? halt(g,vmcb,1,e) : cpuid(vmcb,frame,e); }
    if (mode==2) {
        if (!me) {
            const unsigned k=1+g->rounds%(cpus-1);
            switch (g->bring) {
            case 0:
                if (g->rounds>=rounds) { /* leave the others in the INIT state and halt */
                    if (g->done<cpus-1) { ++g->done; return send(0,vmcb,frame,g->done,0x500,e); }
                    return halt(g,vmcb,0,e);
                }
                expect[k]=0; g->bring=1; g->r0=arrivals[k]; return send(0,vmcb,frame,k,0x500,e);
            case 1: if (rnd()%3==0) return cpuid(vmcb,frame,e); if (rnd()%4==0) { begin_fetch(g); return 0; } g->bring=2; return 0;
            case 2: expect[k]=0x10+(unsigned)(rnd()%16); g->bring=3; return send(0,vmcb,frame,k,0x600|expect[k],e);
            case 3: g->bring=4; return rnd()%2 ? send(0,vmcb,frame,k,0x600|0x77,e) : 0;
            default: if (arrivals[k]==g->r0) return rnd()%3 ? 0 : cpuid(vmcb,frame,e); g->bring=0; ++g->rounds; return 0;
            }
        }
        switch (rnd()%8) {
        case 0: return halt(g,vmcb,0,e);
        case 1: return halt(g,vmcb,1,e);
        case 2: g->tstep=1; return mmio(vmcb,frame,0x3e0,0xb,e);
        case 3: begin_fetch(g); return 0;
        case 4: return cpuid(vmcb,frame,e);
        default: return 0;
        }
    }
    if (!me && g->bring<2*(cpus-1)) { /* start the others; INIT is optional on a cold board */
        const unsigned k=1+g->bring/2;
        if (!(g->bring++&1)) return rnd()%2 ? send(0,vmcb,frame,k,0x500,e) : 0;
        expect[k]=0x10+k; return send(0,vmcb,frame,k,0x610+k,e);
    }
    if (up<cpus) return rnd()%4 ? 0 : cpuid(vmcb,frame,e);
    if (g->waiting) return rnd()%8 ? halt(g,vmcb,1,e) : 0;
    if (g->rwait) { if (g->rgot!=g->r0 || all) { g->rwait=0; return 0; } return halt(g,vmcb,1,e); }
    if (mode==3 && me==stopper && steps>=trigger) { spin_all=(unsigned)(rnd()%2); bad_stop=1; e->exitcode=0x62; return 1; }
    if (mode==6 && me==stopper && (bad_fetches || g->accesses>=Accesses/2)) {
        if (++bad_fetches>3) die("an owner that never grants was answered three times");
        FIELD(UINT64,Flags)=2; /* no interrupt handler of its own runs in between */
        FIELD(UINT64,Rip)=ImageCode;
        e->exitcode=0x400; e->info1=(UINT64_C(1)<<32)|0x15; e->info2=ImageData;
        return 1;
    }
    if (g->rounds>=rounds) {
        if (!g->done) {
            g->done=1;
            if (++done==cpus) { all=1; set_rtc(0); if (cpus>1) return send(me,vmcb,frame,0,0xc0000u|FinVec,e); }
        }
        if (mode==3 || mode==4 || mode==6) { if (mode==4) spin_all=rnd()%2==0; return rnd()%2 ? cpuid(vmcb,frame,e) : 0; } /* the stop ends the run */
        return halt(g,vmcb,!all,e);
    }
    if (mode>=5) return contend(g,vmcb,e);
    switch (rnd()%9) {
    case 0: return cpuid(vmcb,frame,e);
    case 1: begin_fetch(g); return 0;
    case 2: g->tstep=1; return mmio(vmcb,frame,0x3e0,0xb,e);
    case 3: case 4: case 5: {
        unsigned to=(unsigned)(rnd()%cpus);
        if (to==me) to=(to+1)%cpus;
        g->waiting=1; ++g->rounds; ++sent_req[me][to];
        return send(me,vmcb,frame,to,REQ(me),e); }
    case 6:
#if HV_FORCED_EXIT
        if (mode==1 && !nmi_step && !rtc_spin && rnd()%2) {
            nmi_from=me; nmi_to=(me+1+(unsigned)(rnd()%(cpus-1)))%cpus; nmi_step=1;
            return send(me,vmcb,frame,nmi_to,0x400,e);
        }
        if (rtc_used && me==rtc_switcher) { g->rset=1; return 0; }
        /* never while the RTC is off: nobody would turn it on again */
        if (rtc_used && me==rtc_target && !G[rtc_switcher].rset && !nmi_step && rnd()%2) { g->rwait=2; g->r0=g->rgot; rtc_spin=1; return 0; }
#endif
        if (rtc_used && me==rtc_target) { g->rwait=1; g->r0=g->rgot; } return 0;
    default: return 0;
    }
}
/* ---- modes 7 to 9: vCPU 0 starts the others ---- */
enum { Real, Flat, Paged, Long };
/* One instruction of a start code: the processor's mode, its place in its page,
 * and the word of the low page it writes (0: none). `counts`: in the first start
 * only. The places are those of the exits that trial 302 recorded, and between
 * them; the firmware's code is edk2 556dcfb4, UefiCpuPkg/Library/MpInitLib/X64/
 * MpFuncs.nasm. */
typedef struct { UINT8 cpu, counts; UINT16 at, word; } StartStep;
static const StartStep of_firmware[]={{Real,0,0,0},{Real,0,0x20,0},{Real,0,0x35,0},{Flat,0,0,0},{Flat,0,0x1a,0},{Flat,0,0x51,0},
    {Paged,0,0x60,0},{Long,0,0x66,0},{Long,1,0x83,0x58},{Long,1,0x8d,0x5c},{Long,0,0xc8,0}};
static const StartStep of_windows[]={{Real,0,0,0},{Real,0,0x40,0},{Flat,0,0x687,0},{Flat,0,0x6cc,0},{Paged,0,0x6da,0},{Long,0,0xccd,4}};
static int counting;
static int start_code(unsigned me, UINT8 *vmcb, HarnessExit *e)
{
    Guest *g=&G[me];
    if (!(FIELD(UINT64,Cr0)&1) && !g->running) {
        if (FIELD(UINT64,Cs+8)!=start_low || FIELD(UINT64,Rip)) die("started at another place");
        g->running=1; g->point=0; ++starts;
    }
    if (!g->running) return halt(g,vmcb,0,e); /* until the next INIT */
    const StartStep *s=(mode==9 ? of_windows : of_firmware)+g->point;
    const UINT64 page=s->cpu==Real || mode==9 ? start_low : start_high;
    if (s->cpu==Flat || s->cpu==Paged) {
        FIELD(UINT64,Cr0)=s->cpu==Flat ? 0x60000011u : 0x80000011u; FIELD(UINT64,GuestEfer)=s->cpu==Flat ? SVME : SVME|0x500;
        FIELD(UINT64,Cr4)=s->cpu==Flat ? 0 : 0x20; FIELD(UINT16,Cs+2)=0xc9b; FIELD(UINT64,Cs+8)=0;
    } else if (s->cpu==Long) {
        for (unsigned i=Es;i<EFI_PAGE_SIZE;++i) vmcb[i]=long_state[i];
        FIELD(UINT64,Flags)=2;
    }
    FIELD(UINT64,Rip)=s->cpu==Real ? s->at : (s->cpu==Long && mode==9 ? UINT64_C(0xfffff80674608000) : page)+s->at;
    const UINT64 at=s->word ? start_low+s->word : page, leaf=leaf_of(at);
    if ((s->counts && !counting) || (s->word ? !leaf || (leaf&2) : leaf && !(leaf>>63))) {
        if (++g->point==(mode==9 ? sizeof of_windows/sizeof of_windows[0] : sizeof of_firmware/sizeof of_firmware[0])) {
            g->running=0; g->finished=1;
        }
        return 0;
    }
    e->exitcode=0x400; e->info1=(UINT64_C(1)<<32)|(s->word ? 7 : 0x15); e->info2=at; ++fetches;
    return 1;
}
/* vCPU 0 writes the start code into the low page, starts the others, waits for
 * them and writes the old content back. */
static int start_others(UINT8 *vmcb, UINT64 *frame, HarnessExit *e)
{
    Guest *g=&G[0];
    const unsigned vector=(unsigned)(start_low>>12);
    switch (g->bring) {
    case 0: case 1: case 6: {
        if (!g->bring && g->round==rounds*(mode==9 ? cpus-1 : 1)) return halt(g,vmcb,0,e);
        const UINT64 at=start_low+(g->bring==1 ? 0x40 : 0);
        if (!(leaf_of(at)&2)) {
            FIELD(UINT64,Rip)=ImageCode;
            e->exitcode=0x400; e->info1=(UINT64_C(1)<<32)|7; e->info2=at; ++fetches;
            return 1;
        }
        if (g->bring==6) { g->bring=0; ++g->round; } else ++g->bring;
        return 0; }
    case 2:
        g->target=mode==9 ? 1+g->round%(cpus-1) : 0;
        for (unsigned k=1;k<cpus;++k) if (!g->target || k==g->target) G[k].finished=0;
        g->bring=3; return send(0,vmcb,frame,g->target,g->target ? 0x500 : 0xc0500,e);
    case 3: g->bring=4; return send(0,vmcb,frame,g->target,(g->target ? 0x600 : 0xc0600)|vector,e);
    case 4: g->bring=5; return mode==9 ? send(0,vmcb,frame,g->target,0x600|vector,e) : 0; /* the second one is ignored */
    default:
        for (unsigned k=1;k<cpus;++k) if ((!g->target || k==g->target) && !G[k].finished) {
            if (mode==8 && (g->op || rnd()%4==0)) return contend(g,vmcb,e);
            return rnd()%4 ? 0 : cpuid(vmcb,frame,e);
        }
        counting=0; g->bring=6;
        return 0;
    }
}
static void begin_life(unsigned me, UINT8 *vmcb)
{
    Guest *g=&G[me];
    if (me) {
        const unsigned vec=(unsigned)(FIELD(UINT64,Cs+8)>>12);
        if (vec!=expect[me]) die("started at another vector than the first STARTUP's");
        if (FIELD(UINT64,Flags)!=2 || (FIELD(UINT64,Cr0)&1) || FIELD(UINT16,Cs)!=vec<<8 || (FIELD(UINT32,0x60)&0x100) ||
            stock_board_smp.vcpu[me]->halted) die("a start state with something of the old life");
        for (unsigned w=0;w<8;++w) if (stock_board_smp.vcpu[me]->apic.isr[w] || stock_board_smp.vcpu[me]->apic.irr[w]) die("a local APIC of the old life");
        for (unsigned i=Es;i<EFI_PAGE_SIZE;++i) vmcb[i]=long_state[i];
        FIELD(UINT64,Rip)=UINT64_C(0xfffff80000001000)+0x100000u*me;
    }
    for (unsigned i=0;i<4;++i) {
        if (dr_of[me][i]) die("DR0-DR3 at the first entry or after INIT");
        dr_of[me][i]=dr_own(me,i);
    }
    memset(g,0,sizeof *g); g->lives=1;
    if (with_events) g->fs=FIELD(UINT64,0x448)=UINT64_C(0x10000)*(me+1);
    FIELD(UINT64,Flags)=0x202;
    stock_board_smp.vcpu[me]->apic.svr=0x1ff; stock_board_smp.vcpu[me]->apic.ldr=1u<<(24+me);
    ++arrivals[me]; ++up; ++starts;
}
static HarnessExit exits[MaxExits];
static void guest(unsigned n)
{
    const unsigned me=current;
    if (me>=cpus || n>=MaxExits) die("too many entries");
    UINT8 *vmcb=stock_board_smp.vcpu[me]->vmcb;
    UINT64 *frame=stock_board_smp.vcpu[me]->frame;
    const StockSmpIpiVcpu *rec=&stock_board_smp.record[me];
    HarnessExit e={0,0,0,0,0};
    if (rec->life==StockVcpuWaitSipi && !rec->init_req) die("an entry without a start state");
    const int cut_short=judge_event(me,vmcb);
    const UINT64 sum=table_sum();
    if (vmcb[0x5c]) tlb_sum[me]=sum;
    else if (tlb_sum[me]!=sum) die("an entry on translations older than the last change");
    if (cut_short) { e.exitcode=0x61; e.prepare=cut; } else for (;;) {
        if (table_sum()!=sum) die("the nested table changed while this vCPU is in guest mode");
        if (harness_nmi_pending) { e.exitcode=0x61; break; }
#if HV_FORCED_EXIT
        if (harness_timer_due()) { e.exitcode=0x60; ++forced; break; }
#endif
        if (mode<7 && ((me && !(FIELD(UINT64,Cr0)&1)) || !G[me].lives)) begin_life(me,vmcb);
        const UINT32 ctl=FIELD(UINT32,0x60);
        if ((FIELD(UINT64,Flags)&0x200) && (ctl&0x100) && !spin_all) {
            if (ctl&(1u<<20)) { e.exitcode=0x64; break; }
            if (((ctl>>16)&15u)>(ctl&15u)) {
                if (rnd()%2) take(me,vmcb); else { FIELD(UINT64,Flags)=2; G[me].cli=1; }
                seam(); continue;
            }
        }
        if (mode<7 ? act(me,vmcb,frame,&e) : me ? start_code(me,vmcb,&e) : start_others(vmcb,frame,&e)) break;
#if HV_FORCED_EXIT
        harness_clock+=20; /* 2 us for a guest step: time passes without an exit too */
#endif
        if (++steps>limit) die("the run does not end");
        if (rnd()%2) yield();
    }
    exits[n]=e; harness_script=exits; harness_exits=n+1;
}

static int setup(void)
{
    live=0; current=0; harness_serial[0]=0; harness_nmi_pending=0; StockNmiBoardStop=0;
    harness_on_entry=guest; harness_on_ramfb=0; harness_board=0; harness_entries=0; harness_exits=0;
    harness_on_clock=0; harness_on_sleep=at_sleep; harness_on_park=at_park; harness_on_msr=at_msr;
    if (harness_arena_cold(page0,arena)) return 0;
    const size_t bytes=(size_t)Max*StockSmpCpuPages*EFI_PAGE_SIZE;
    if (!block) block=VirtualAlloc(0,bytes,HARNESS_MEM_RESERVE|HARNESS_MEM_COMMIT,HARNESS_PAGE_READWRITE);
    if (!block || !harness_ram(0x400000,0x400000)) return 0;
    memset(block,0,bytes);
    memset(&stock_smp,0,sizeof stock_smp); memset(records,0,sizeof records);
    memset(&stock_board,0,sizeof stock_board); memset(&stock_board_smp,0,sizeof stock_board_smp);
#if HV_WITH_EXIT_PROFILE
    memset(&stock_xprof_latch,0,sizeof stock_xprof_latch);
#endif
    stock_smp.cpu=records; stock_smp.cpus=cpus; stock_smp.block=(UINTN)block;
    stock_smp.xsave_bytes=HarnessXstateBytes; stock_smp.xcr0=harness_xcr0;
    fibers=cpus+(mode==4);
    for (unsigned s=0;s<=Max;++s) {
        if (s && fiber[s]) { DeleteFiber(fiber[s]); fiber[s]=0; }
        nmi[s]=parked[s]=asleep[s]=0;
        if (s && s<fibers) fiber[s]=CreateFiber(0,s<cpus ? processor : outsider,(void *)(UINTN)s);
        if (s>=cpus) continue;
        records[s].apic_id=s; records[s].state=StockSmpDone; records[s].verdict=StockSmpAdmitted; records[s].pass=1;
        tlb_sum[s]=UINT64_MAX-1;
    }
    stock_cpu_bind_first(&stock_bsp,arena,HarnessXstateBytes,harness_xcr0);
#if HV_FORCED_EXIT /* as run_standalone_l2: before the join. The others do it in StockSmpRunAp */
    harness_processor=0;
    if (harness_fexit_start(&stock_bsp)) return 0;
#endif
    stock_vcpu_cold_first(&stock_vcpu0,arena);
    stock_vcpu0.vmcb=page0;
    { UINT8 *vmcb=page0;
      UINT64 *table=(UINT64 *)harness_ram(0x1000,0x3000);
      memset(table,0,0x3000);
      table[0]=0x2003; table[512+3]=0x3003;
      table[1024+((STOCK_APIC_BASE>>21)&511)]=(STOCK_APIC_BASE&~UINT64_C(0x1fffff))|0x83;
      FIELD(UINT64,Cr3)=0x1000; }
    memcpy(long_state,page0,sizeof long_state);
    memset(G,0,sizeof G); memset(sent_req,0,sizeof sent_req); memset(got_req,0,sizeof got_req);
    memset(sent_ack,0,sizeof sent_ack); memset(got_ack,0,sizeof got_ack); memset(arrivals,0,sizeof arrivals); memset(expect,0,sizeof expect);
    done=all=up=spin_all=bad_stop=0; next_page=0; bad_fetches=0;
    for (unsigned p=0;p<5;++p) for (unsigned i=0;i<8;++i) dr_of[p][i]=0x7777; /* of the host */
#if HV_FORCED_EXIT
    rtc_spin=0; rtc_switcher=(rtc_target+1)%cpus; nmi_step=0;
#endif
    stock_dxe_registry_count=0;
    stock_apstart_grant_count=0;
    if (mode==5 || mode==6 || mode==8) {
        static const StockDxeImageInfo image={ImageBase,0x5000,ImageCode,1,{{ImageCode,ImageData}}};
        if (!harness_ram(ImageBase,0x200000) || !stock_dxe_reg_add(&image)) return 0;
    }
    if (mode>=7) {
        /* Windows's page was 1000h; here the guest's page tables lie there. */
        start_low=mode==7 ? 0x9f000 : mode==8 ? 0x87000 : 0x8000;
        start_high=mode==8 ? ImageBase+0x42000 : UINT64_C(0x7e042000);
        counting=1;
        if (!harness_ram(0,0x200000)) return 0;
    }
    if (mode==7) { /* the first page of the PEI volume is sealed: the phase lasts */
        W01ExecPagePin pin={.gpa=W01PeiFvGpa+0x7000};
        const UINT8 *code=harness_ram(pin.gpa,EFI_PAGE_SIZE);
        if (!code) return 0;
        hv_sha256(code,EFI_PAGE_SIZE,pin.sha256);
        if (!w01_seal_exec_page(page0,arena,&pin) || !stock_firmware_phase(arena)) return 0;
    }
    harness_on_clock=seam;
    return 1;
}
static void run(unsigned m, UINT64 s)
{
    mode=m; seed=s; state=s*UINT64_C(0x9e3779b97f4a7c15)+(m+4u*(unsigned)with_events)*1000003u+1; for (unsigned i=0;i<8;++i) (void)rnd();
    cpus=2+(unsigned)(rnd()%(Max-1)); rate=1+(unsigned)(rnd()%6); rounds=2+(unsigned)(rnd()%4); steps=0; limit=8000000;
    trigger=300+rnd()%4000; stopper=(unsigned)(rnd()%cpus); rtc_used=m==1 && rnd()%(HV_FORCED_EXIT ? 2 : 8)==0; rtc_target=(unsigned)(rnd()%cpus);
    if (!setup()) { fprintf(stderr,"no memory\n"); exit(1); }
    live=1;
    const char *stop=stock_board_join(&stock_board,&stock_bsp,&stock_vcpu0,arena,HARNESS_FEATURES,HarnessVector5);
    if (stop && m!=4) die(stop);
    stock_board_smp.ops=test_ops;
    if (rtc_used) { stock_board.ports.ioapic.redir[16]=RtcVec; stock_board.ports.ioapic.redir[17]=rtc_target<<24; set_rtc(1); }
    if (!stop) stop=stock_run_vcpu(&stock_board,&stock_bsp,&stock_vcpu0);
    live=0;
    const char *want=m==4 ? "OUTSIDER" : m==3 ? "VMEXIT_SMI" : m==6 ? "NPF NOT GRANTED REPEAT" : "GUEST HLT";
    if (strcmp(stop,want)) die(stop);
    for (unsigned k=1;k<cpus;++k) if (stock_board_smp.vcpu[k]->words.state!=StockVcpuParked) die("a processor that has not parked after the stop");
    if (strstr(harness_serial,"HV:SMP:STOP:SILENT")) die("a silent processor");
    if (m==1) for (unsigned i=0;i<cpus;++i) for (unsigned j=0;j<cpus;++j)
        if (got_req[i][j]!=sent_req[i][j] || got_ack[i][j]!=sent_ack[i][j]) die("a message was lost");
    edits_seen+=stock_board_smp.shoot.epoch;
    for (unsigned k=0;k<cpus;++k) {
        const StockVcpu *v=stock_board_smp.vcpu[k];
        if (m!=6 && v->npf_retry.longest>refaults) refaults=v->npf_retry.longest;
        if (m>=7 && v->loop_told) die("the line HV:NPT:LOOP in a start");
    }
}
int main(int argc, char **argv)
{
    const UINT64 seeds=argc>1 ? strtoull(argv[1],0,10) : SEEDS, from=argc>2 ? strtoull(argv[2],0,10) : 1;
    fiber[0]=ConvertThreadToFiber(0);
    for (with_events=0;with_events<2;++with_events) {
        wakes=fetches=edits_seen=starts=irqs=0;
        for (UINT64 s=from;s<from+seeds;++s) for (unsigned m=1;m<=4;++m) run(m,s);
        printf("stock run interleave%s: PASS %llu seeds x 4 modes; %llu halts, %llu first fetches, %llu table changes, %llu starts, %llu interrupts taken\n",
               with_events ? " with events" : "",
               (unsigned long long)seeds,(unsigned long long)wakes,(unsigned long long)fetches,(unsigned long long)edits_seen,
               (unsigned long long)starts,(unsigned long long)irqs);
    }
    if (seeds>=100 && !breaks) { fprintf(stderr,"no breakpoint was hit\n"); return 1; }
    printf("  %llu #DB, %llu of them breakpoints, %llu #GP, %llu repaired writes, %llu DR7 writes, %llu deliveries cut\n",
           (unsigned long long)traps,(unsigned long long)breaks,(unsigned long long)faults,(unsigned long long)repairs,(unsigned long long)dr_writes,(unsigned long long)cuts);
#if HV_FORCED_EXIT
    /* A pass without such an exit would say nothing about the forced exit. */
    printf("  %llu guest runs ended by the board's timer\n",(unsigned long long)forced);
    printf("  %llu RTC interrupts awaited while every guest computed, RTC turned off and on %llu times\n",
           (unsigned long long)rtc_spins,(unsigned long long)rtc_switches);
    printf("  %llu second NMIs taken while every guest computed\n",(unsigned long long)nmi_seconds);
    if (!forced || !rtc_spins || !rtc_switches || !nmi_seconds) { fprintf(stderr,"a part of the forced exit's cases did not occur\n"); return 1; }
#endif
    with_events=0; edits_seen=0; /* an event between two reports would end the record modes 5 and 6 are about */
    for (UINT64 s=from;s<from+seeds;++s) for (unsigned m=5;m<=6;++m) run(m,s);
    if (seeds>=100 && !refaults) { fprintf(stderr,"no fault came again after a lost right: mode 5 showed nothing\n"); return 1; }
    printf("stock run interleave, one page written and executed: PASS %llu seeds x 2 modes; %llu table changes, "
           "one fault at most %llu times in a row after a lost right\n",
           (unsigned long long)seeds,(unsigned long long)edits_seen,(unsigned long long)refaults);
    static const char *const starter[3]={"the firmware before its DXE core","the firmware after it","Windows"};
    for (unsigned m=7;m<=9;++m) {
        starts=fetches=edits_seen=refaults=0;
        for (UINT64 s=from;s<from+seeds;++s) run(m,s);
        if (m==7 && seeds>=100 && !refaults) { fprintf(stderr,"no fault came again after a lost right: mode 7 showed nothing\n"); return 1; }
        printf("stock run interleave, processors started by %s: PASS %llu seeds; %llu starts, %llu faults, %llu table changes, "
               "one fault at most %llu times in a row after a lost right\n",starter[m-7],(unsigned long long)seeds,
               (unsigned long long)starts,(unsigned long long)fetches,(unsigned long long)edits_seen,(unsigned long long)refaults);
    }
    return 0;
}
