/** @file Host control for the wait of a vCPU that cannot run
 * (firmware/stock_vcpu_wait.h).
 *
 *  1 The wake condition over IF, interrupt shadow, TPR, NMI, INIT, STARTUP,
 *    start state and an armed virtual interrupt. The expected values are
 *    read from the manual: APM vol. 3 (24594 Rev. 3.39) HLT p. 1714, APM
 *    vol. 2 (24593 Rev. 3.46) §16.5 p. 1137 (INIT state), §8.2.3 p. 713 (NMI
 *    blocking) and §15.21.4 p. 1019 (V_IRQ).
 *  2 The GUEST HLT predicate over board states, with the router's own
 *    message of a sender that then halts, and 1, 2, 4 and 255 vCPUs.
 *  3 Single cases of the loop: request word, timekeeper, hand-over and its
 *    bound, the failures of lock, sleep and sample.
 *  4 Every interleaving of three processors, built from the header's own
 *    step function: no lost wake, no stop while a vCPU can run, a stop when
 *    none can, never two timekeepers, every hand-over and every wait after a
 *    board stop ends. "Ends" and "happens" are checked from every state in
 *    which it is owed: a continuation exists in which it does, without any
 *    exit the guest is free not to take. Steps are interleaved in one order
 *    that all processors see; the fences that give this are those of
 *    stock_vcpu_words.h.
 *    What part 4 does not show: that anything happens within a time or under
 *    a fair scheduler (progress that needs a lucky order would pass, and so
 *    does a wake that comes late by another route); any bound (a hand-over is
 *    polled only once the answer is there, and the lock goes to whoever
 *    asks); stops returned by the sleep, the sample or a kick (part 3 only);
 *    processors whose clocks disagree; reordering by store buffers. The kick
 *    counters are not modelled. It does not show the merge of the inbox in
 *    the wait either (every reader looks at IRR and inbox together, so only
 *    part 3 sees where the bit is), nor the armed virtual interrupt, which
 *    the model never produces (parts 1 and 5).
 *  5 One vCPU against the firmware's stock_handle_hlt (stock_uefi.h) over
 *    generated timer, RTC, vector and virtual-interrupt histories. Every
 *    difference has to fall into one of the four classes listed there.
 *
 * MSVC only (#pragma include_alias stands in for the generated pin header).
 * From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_vcpu_wait_test.c
 */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <intrin.h>

#define HV_STANDALONE_L2 1
#define HV_STOCK_UEFI 1
#define HV_STOCK_DRAM 1
#define HV_W01_FLASH_H /* staged flash loading: EFI protocols and build/w01_pin.h */
#define EFI_PAGE_SIZE 4096
#define FALSE 0
#define TRUE 1
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef unsigned char BOOLEAN;
typedef int8_t INT8;
typedef int32_t INT32;
typedef int64_t INT64;
typedef struct EFI_BOOT_SERVICES EFI_BOOT_SERVICES;
typedef struct EFI_SYSTEM_TABLE EFI_SYSTEM_TABLE;

/* The reference counter of part 5: advances by `counter_step` per read; a run
 * that reads it more than `counter_limit` times is cut off. */
static UINT64 counter_value, counter_step;
static unsigned counter_reads, counter_limit;
static jmp_buf counter_budget;
static UINT64 test_msr(unsigned long index)
{
    if (index!=0x40000020ul) return 0;
    if (counter_reads>=counter_limit) longjmp(counter_budget,1);
    ++counter_reads;
    return counter_value+=counter_step;
}
#define __readmsr(index) test_msr(index)

#include "../../firmware/hv_config.h"
#include "../../firmware/fixed_vmcb.h"
#include "../../firmware/q35_low_ram.h"
#include "../../firmware/hv_sha256.h"
static Q35LowRam stock_ram;
#include "../../firmware/w01_memory.h"
/* build.cmd generates stock_pei_pins.h from the pinned flash. No guest page is
 * admitted here: an empty stand-in table, and the include lands on a header
 * that is already in. */
#pragma include_alias("stock_pei_pins.h", "hv_config.h")
static const W01ExecPagePin stock_pei_exec_pins[1]={{0,{0}}};
#include "../../firmware/stock_image_pin.h"
static const StockImagePin stock_image_pins[1]={{0}};
static void stock_uart(const char *s) { (void)s; }
static void stock_uart_hex(UINT64 v) { (void)v; }
static void stock_observe(const char *label, UINT64 value) { (void)label; (void)value; }
static void pkg_observe(const char *label, UINT64 value) { (void)label; (void)value; }
#pragma warning(push)
#pragma warning(disable: 4505 4702)
#include "../../firmware/stock_uefi.h"
static void stock_ramfb_bind(StockPeiPorts *board) { (void)board; }
static void stock_scanout(uint64_t now_ns) { (void)now_ns; }
void StockSwitch(UINTN vmcb_pa, UINT64 frame[14], UINTN ext_host_pa, StockXstatePair *banks)
{ (void)vmcb_pa; (void)frame; (void)ext_host_pa; (void)banks; }
#pragma warning(pop)
#include "../../firmware/stock_vcpu_wait.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static const StockXapic cold_apic=STOCK_XAPIC_COLD;
static void set_bit(uint32_t bank[8], unsigned v) { bank[v>>5]|=UINT32_C(1)<<(v&31); }
static void set_flags(uint8_t *vmcb, int iflag) { *(uint64_t *)(vmcb+0x570)=iflag ? 0x202u : 2u; }
/** A one-shot timer of `initial` ns loaded at 0, vector 51h, divide by 1. */
static void set_timer(StockXapic *a, uint32_t initial) { a->lvt=0x51; a->divide=0xb; a->initial=initial; a->load_ns=a->last_ns=0; }

/* ======================= a board of up to 255 vCPUs ======================= */
enum { RigMax=STOCK_SMP_IPI_MAX_VCPUS };
typedef struct {
    StockVcpuWords words[RigMax];
    StockSmpIpiVcpu ipi[RigMax];
    StockXapic apic[RigMax];
    StockEvents events[RigMax];
    uint8_t vmcb[RigMax][0x600], halted[RigMax];
    uint64_t deadline[RigMax];
    StockVcpuWaitView view[RigMax];
    StockVcpuWaitBoard board;
} Rig;
static Rig R;
/* `n` started, halted vCPUs with IF = 1, enabled local APICs and nothing that
 * could wake them; vCPU i < 8 has logical id 1 << i. */
static void rig(unsigned n)
{
    memset(&R,0,sizeof R);
    for (unsigned k=0;k<RigMax;++k) {
        R.apic[k]=cold_apic; R.apic[k].svr=0x1ff; R.apic[k].ldr=k<8 ? 1u<<(24+k) : 0;
        R.ipi[k].apic=&R.apic[k]; R.ipi[k].life=StockVcpuStarted;
        set_flags(R.vmcb[k],1); R.halted[k]=1;
        R.view[k].words=&R.words[k]; R.view[k].ipi=&R.ipi[k]; R.view[k].events=&R.events[k];
        R.view[k].vmcb=R.vmcb[k]; R.view[k].halted=&R.halted[k]; R.view[k].deadline_ns=&R.deadline[k];
    }
    R.board.vcpu=R.view; R.board.count=n; R.board.timekeeper=STOCK_VCPU_WAIT_NOBODY;
}

/* ============================ 1: wake condition ============================ */
enum { Halted=1, IfSet=2, Shadow=4, SwOff=8, Latch=16, Pending=32, VNmi=64, Blocked=128, InitReq=256, StartReq=512,
       Inbox=1024 /* the row's vector is in the inbox, not yet in IRR */,
       Armed=2048 /* V_IRQ carries an accepted vector 51h: in ISR, neither requested nor offered */,
       Window=4096 /* V_IRQ is the vector-less window request: V_IGN_TPR, priority 15 */,
       Offer=8192 /* V_IRQ offers vector 51h that TPR masks: in IRR, not accepted */ };
typedef struct { const char *what; uint8_t life; unsigned flags, tpr, irr, isr; int wakes; } WakeRow;
static const WakeRow wake_rows[]={
    /* HLT p. 1714: "unmasked hardware interrupt (INTR)", "If rFLAGS.IF = 0, the system will remain in a HALT state". */
    { "nothing pending", StockVcpuStarted, Halted|IfSet, 0, 0, 0, 0 },
    { "vector, IF=1", StockVcpuStarted, Halted|IfSet, 0, 0x51, 0, 1 },
    { "vector, IF=0", StockVcpuStarted, Halted, 0, 0x51, 0, 0 },
    { "vector, IF=1, shadow bit left in the VMCB", StockVcpuStarted, Halted|IfSet|Shadow, 0, 0x51, 0, 1 },
    { "vector, IF=0, shadow bit", StockVcpuStarted, Halted|Shadow, 0, 0x51, 0, 0 },
    /* Masked by priority: not an unmasked INTR. */
    { "TPR class equals the vector's", StockVcpuStarted, Halted|IfSet, 0x50, 0x51, 0, 0 },
    { "TPR class above the vector's", StockVcpuStarted, Halted|IfSet, 0xf0, 0x51, 0, 0 },
    { "TPR class below the vector's", StockVcpuStarted, Halted|IfSet, 0x40, 0x51, 0, 1 },
    { "same class in service", StockVcpuStarted, Halted|IfSet, 0, 0x51, 0x52, 0 },
    { "lower class in service", StockVcpuStarted, Halted|IfSet, 0, 0x51, 0x31, 1 },
    { "local APIC software-disabled", StockVcpuStarted, Halted|IfSet|SwOff, 0, 0x51, 0, 0 },
    /* "non-maskable interrupt (NMI)": whatever IF and TPR are. */
    { "NMI message, IF=0", StockVcpuStarted, Halted|Latch, 0, 0, 0, 1 },
    { "NMI message, IF=0, TPR=F0", StockVcpuStarted, Halted|Latch, 0xf0, 0, 0, 1 },
    { "NMI message, APIC disabled", StockVcpuStarted, Halted|SwOff|Latch, 0, 0, 0, 1 },
    { "NMI held by the event layer", StockVcpuStarted, Halted|Pending, 0, 0, 0, 1 },
    { "virtual NMI left in V_NMI", StockVcpuStarted, Halted|VNmi, 0, 0, 0, 1 },
    /* p. 713: no further NMI is recognised until IRET. */
    { "NMI while NMIs are blocked", StockVcpuStarted, Halted|IfSet|Latch|Blocked, 0, 0, 0, 0 },
    { "held NMI while blocked", StockVcpuStarted, Halted|Pending|Blocked, 0, 0, 0, 0 },
    { "vector while NMIs are blocked", StockVcpuStarted, Halted|IfSet|Blocked, 0, 0x51, 0, 1 },
    /* "... or INIT occurs". */
    { "INIT, IF=0", StockVcpuStarted, Halted|InitReq, 0, 0, 0, 1 },
    /* A vCPU that is not halted is running. */
    { "running vCPU", StockVcpuStarted, 0, 0, 0, 0, 1 },
    /* p. 1137: in the INIT state only STARTUP is accepted; "All other
     * interrupts (including SMI and NMI) are held pending". */
    { "INIT state, nothing", StockVcpuWaitSipi, 0, 0, 0, 0, 0 },
    { "INIT state, halted flag stale", StockVcpuWaitSipi, Halted|IfSet, 0, 0, 0, 0 },
    { "INIT state, NMI message", StockVcpuWaitSipi, IfSet|Latch, 0, 0, 0, 0 },
    { "INIT state, held NMI", StockVcpuWaitSipi, IfSet|Pending, 0, 0, 0, 0 },
    { "INIT state, V_NMI", StockVcpuWaitSipi, IfSet|VNmi, 0, 0, 0, 0 },
    { "INIT state, vector, IF=1", StockVcpuWaitSipi, IfSet, 0, 0x51, 0, 0 },
    { "INIT state, STARTUP", StockVcpuStarted, StartReq|Halted, 0, 0, 0, 1 },
    { "INIT state, STARTUP, still marked waiting", StockVcpuWaitSipi, StartReq, 0, 0, 0, 1 },
    { "INIT state, a further INIT to apply", StockVcpuWaitSipi, InitReq, 0, 0, 0, 1 },
    { "absent vCPU with an NMI", StockVcpuAbsent, IfSet|Latch, 0, 0x51, 0, 0 },
    /* A vector another processor sent is as pending as one in IRR. */
    { "vector in the inbox, IF=1", StockVcpuStarted, Halted|IfSet|Inbox, 0, 0x51, 0, 1 },
    { "vector in the inbox, IF=0", StockVcpuStarted, Halted|Inbox, 0, 0x51, 0, 0 },
    { "vector in the inbox below TPR", StockVcpuStarted, Halted|IfSet|Inbox, 0x50, 0x51, 0, 0 },
    { "vector in the inbox, same class in service", StockVcpuStarted, Halted|IfSet|Inbox, 0, 0x51, 0x52, 0 },
    { "vector in the inbox, APIC disabled", StockVcpuStarted, Halted|IfSet|SwOff|Inbox, 0, 0x51, 0, 0 },
    { "INIT state, vector in the inbox", StockVcpuWaitSipi, IfSet|Inbox, 0, 0x51, 0, 0 },
    /* §15.21.4 p. 1019: taken when V_IRQ, V_INTR_PRIO above V_TPR, EFLAGS.IF. */
    { "armed V_IRQ, IF=1", StockVcpuStarted, Halted|IfSet|Armed, 0, 0, 0x51, 1 },
    { "armed V_IRQ, IF=1, shadow bit", StockVcpuStarted, Halted|IfSet|Shadow|Armed, 0, 0, 0x51, 1 },
    { "armed V_IRQ, IF=0", StockVcpuStarted, Halted|Armed, 0, 0, 0x51, 0 },
    { "armed V_IRQ, TPR class below", StockVcpuStarted, Halted|IfSet|Armed, 0x40, 0, 0x51, 1 },
    { "armed V_IRQ, TPR class equal", StockVcpuStarted, Halted|IfSet|Armed, 0x50, 0, 0x51, 0 },
    { "armed V_IRQ, TPR class above", StockVcpuStarted, Halted|IfSet|Armed, 0x60, 0, 0x51, 0 },
    { "window request, nothing pending", StockVcpuStarted, Halted|IfSet|Window, 0, 0, 0, 0 },
    { "offer under TPR", StockVcpuStarted, Halted|IfSet|Offer, 0x50, 0x51, 0, 0 },
    { "offer, TPR lowered since", StockVcpuStarted, Halted|IfSet|Offer, 0x40, 0x51, 0, 1 },
    { "INIT state, armed V_IRQ", StockVcpuWaitSipi, IfSet|Armed, 0, 0, 0x51, 0 },
};

/* The VMCB 060h and event state of an armed vector, a window request or an
 * offer, as stock_event_enter() leaves them; V_TPR is the model's class. */
static void virq(uint8_t *vmcb, StockEvents *e, unsigned flags, unsigned vector, unsigned tpr)
{
    uint32_t ctl=StockEvtVIntrMasking|(tpr>>4);
    if (flags&Window) { ctl|=StockEvtVIrq|StockEvtVIgnTpr|StockEvtVPrio; e->window=1; vector=0; }
    else if (flags&(Armed|Offer)) { ctl|=StockEvtVIrq|((vector>>4)<<16); e->armed=(flags&Armed)!=0; e->deferred=(flags&Offer)!=0; e->offered=(flags&Offer) ? (uint8_t)vector : 0; }
    else vector=0;
    *(uint64_t *)(vmcb+StockEvtIntCtl)=ctl|((uint64_t)vector<<32);
}

static int test_wake(void)
{
    for (unsigned i=0;i<sizeof wake_rows/sizeof wake_rows[0];++i) {
        const WakeRow *w=&wake_rows[i];
        rig(1);
        R.ipi[0].life=w->life; R.ipi[0].init_req=(w->flags&InitReq)!=0; R.ipi[0].startup_req=(w->flags&StartReq)!=0;
        R.halted[0]=(w->flags&Halted)!=0;
        set_flags(R.vmcb[0],(w->flags&IfSet)!=0);
        R.vmcb[0][0x68]=(w->flags&Shadow)!=0;
        R.apic[0].tpr=w->tpr;
        virq(R.vmcb[0],&R.events[0],w->flags,0x51,w->tpr);
        if (w->flags&VNmi) *(uint32_t *)(R.vmcb[0]+0x60)|=StockEvtVNmiEnable|StockEvtVNmi;
        if (w->irr) set_bit((w->flags&Inbox) ? R.ipi[0].inbox : R.apic[0].irr,w->irr);
        if (w->isr) set_bit(R.apic[0].isr,w->isr);
        if (w->flags&SwOff) R.apic[0].svr=0xff;
        R.apic[0].nmi=(w->flags&Latch)!=0;
        R.events[0].nmi_pending=(w->flags&Pending)!=0; R.events[0].nmi_blocked=(w->flags&Blocked)!=0;
        if (stock_vcpu_can_run(&R.view[0])!=w->wakes) { fprintf(stderr,"wake row \"%s\": expected %d\n",w->what,w->wakes); return 1; }
        /* Step B: waits exactly when it cannot run; a wake ends the halt. */
        CHECK(stock_vcpu_wait_due(&R.view[0])==!w->wakes);
        CHECK(R.halted[0]==(w->wakes ? 0 : (w->flags&Halted)!=0));
    }
    return 0;
}

/* ============================= 2: GUEST HLT ============================== */
/* One vCPU `k` of an otherwise dead board is given something. */
typedef enum { GiveNothing, GiveRunning, GiveVector, GiveVectorIfOff, GiveTimer, GiveTimerIfOff, GiveSpentTimer,
               GiveNmi, GiveInit, GiveStartup, GiveSipiWait, GiveSipiWaitNmi, GiveInbox, GiveInboxIfOff, GiveCount } Give;
static const int dead_with[GiveCount]={ /* expected predicate */
    1, 0, 0, 1, 0, 0, 1,
    0, 0, 0, 1, 1, 0, 1 };
static void give(unsigned k, Give g)
{
    switch (g) {
    case GiveRunning: R.halted[k]=0; break;
    case GiveVector: set_bit(R.apic[k].irr,0x51); break;
    case GiveVectorIfOff: set_bit(R.apic[k].irr,0x51); set_flags(R.vmcb[k],0); break;
    case GiveTimer: set_timer(&R.apic[k],100); break;
    case GiveTimerIfOff: set_timer(&R.apic[k],100); set_flags(R.vmcb[k],0); break;
    case GiveSpentTimer: set_timer(&R.apic[k],100); R.apic[k].last_ns=100; break;
    case GiveNmi: R.apic[k].nmi=1; break;
    case GiveInit: R.ipi[k].init_req=1; R.ipi[k].life=StockVcpuWaitSipi; break;
    case GiveStartup: R.ipi[k].startup_req=1; break;
    case GiveSipiWait: R.ipi[k].life=StockVcpuWaitSipi; R.halted[k]=0; break;
    case GiveSipiWaitNmi: R.ipi[k].life=StockVcpuWaitSipi; R.apic[k].nmi=1; break;
    case GiveInbox: set_bit(R.ipi[k].inbox,0x51); break;
    case GiveInboxIfOff: set_bit(R.ipi[k].inbox,0x51); set_flags(R.vmcb[k],0); break;
    default: break;
    }
}

static int test_dead(void)
{
    static const unsigned sizes[]={1,2,4,RigMax};
    for (unsigned s=0;s<4;++s) {
        const unsigned n=sizes[s];
        for (unsigned g=0;g<GiveCount;++g) for (unsigned k=0;k<n;++k) {
            rig(n); give(k,(Give)g);
            if (stock_vcpu_wait_board_dead(&R.board,0)!=dead_with[g]) { fprintf(stderr,"dead: n=%u k=%u give=%u\n",n,k,g); return 1; }
            CHECK(!stock_vcpu_wait_board_dead(&R.board,1)); /* the RTC periodic interrupt keeps any board alive */
        }
    }
    /* The race: vCPU 0 sends a fixed message to the sleeping vCPU 1 and halts
     * before vCPU 1's processor has the lock. */
    for (int iflag=1;iflag>=0;--iflag) {
        uint32_t changed[1];
        rig(2); R.halted[0]=0; set_flags(R.vmcb[1],iflag);
        stock_vcpu_set_state(&R.words[1],StockVcpuAsleep);
        StockSmpIpi router={.count=2,.vcpu=R.ipi};
        CHECK(stock_smp_ipi_send(&router,0,0x51,1u<<24,changed)==StockIpiDelivered && changed[0]==2);
        CHECK(!(R.apic[1].irr[2]&(1u<<17)) && (R.ipi[1].inbox[2]&(1u<<17))); /* only its owner moves it to IRR */
        CHECK(!stock_vcpu_wait_board_dead(&R.board,0)); /* the sender still runs */
        R.halted[0]=1;
        CHECK(stock_vcpu_wait_board_dead(&R.board,0)==!iflag); /* with IF = 0 nothing can wake vCPU 1 */
    }
    /* A vCPU between its exit and the lock: not yet halted, whatever it will do. */
    rig(4); R.halted[2]=0; stock_vcpu_set_state(&R.words[2],StockVcpuHost);
    CHECK(!stock_vcpu_wait_board_dead(&R.board,0));
    return 0;
}

/* =============================== 3: the loop ============================== */
typedef struct {
    const char *lock_stop, *sleep_stop, *sample_stop, *kick_stop;
    int stopped, rtc, locked;
    unsigned sleeps, samples, clocks, kicks, last_kicked;
    uint64_t last_bits, now, tick, ns;
} Fake;
static Fake F;
static const char *fake_lock(void *c) { (void)c; if (F.lock_stop) return F.lock_stop; F.locked=1; return 0; }
static void fake_unlock(void *c) { (void)c; F.locked=0; }
static const char *fake_sleep(void *c) { (void)c; ++F.sleeps; return F.sleep_stop; }
static const char *fake_sample(void *c, uint64_t *ns) { (void)c; ++F.samples; *ns=F.ns; return F.sample_stop; }
static const char *fake_kick(void *c, unsigned v, uint64_t bits)
{ (void)c; ++F.kicks; F.last_kicked=v; F.last_bits=bits; stock_vcpu_post(&R.words[v],bits); return F.kick_stop; }
static int fake_stopped(void *c) { (void)c; return F.stopped; }
static int fake_rtc(void *c) { (void)c; return F.rtc; }
static uint64_t fake_clock(void *c) { (void)c; ++F.clocks; return F.now+=F.tick; }
static const StockVcpuWaitOps fake={0,fake_lock,fake_unlock,fake_sleep,fake_sample,fake_kick,fake_stopped,fake_rtc,fake_clock};

/* Steps until the run is at `phase` or has ended; at most `limit` steps. */
static int until(StockVcpuWaitRun *r, StockVcpuWaitPhase phase, unsigned limit)
{
    for (unsigned i=0;i<limit;++i) {
        if (r->phase==phase) return 1;
        if (stock_vcpu_wait_step(r)) return phase==StockVcpuWaitDone;
    }
    return 0;
}
static void begin(StockVcpuWaitRun *r, unsigned self)
{
    memset(&F,0,sizeof F); F.locked=1;
    stock_vcpu_wait_begin(r,&R.board,self,&fake);
}
/* Put vCPU k to sleep as its own wait would leave it. */
static void asleep(unsigned k, uint64_t deadline)
{
    R.words[k].state=StockVcpuAsleep; R.deadline[k]=deadline;
    if (deadline) set_timer(&R.apic[k],(uint32_t)deadline);
}

static int test_loop(void)
{
    StockVcpuWaitRun r;
    /* Every pass clears the request word; a doorbell without a wake does not
     * keep the processor out of its sleep. vCPU 1 runs, so vCPU 0 waits. */
    rig(2); R.halted[1]=0; begin(&r,0);
    stock_vcpu_post(&R.words[0],STOCK_REQ_EVENT|STOCK_REQ_TIMER);
    CHECK(until(&r,StockVcpuWaitSleep,20) && !R.words[0].request && R.words[0].state==StockVcpuAsleep && !F.locked);
    CHECK(R.board.timekeeper==STOCK_VCPU_WAIT_NOBODY && !F.sleeps);
    stock_vcpu_post(&R.words[0],STOCK_REQ_EVENT); set_bit(R.apic[0].irr,0x51);
    CHECK(until(&r,StockVcpuWaitDone,40) && !r.result.stop && r.result.locked && F.locked && F.sleeps==1);
    CHECK(R.words[0].state==StockVcpuHost && !R.words[0].request);

    /* Every pass moves the own inbox to IRR, and no other. IF = 0: the
     * vector wakes nobody and the processor goes to sleep with it. */
    rig(2); R.halted[1]=0; set_flags(R.vmcb[0],0); set_bit(R.ipi[0].inbox,0x51); set_bit(R.ipi[1].inbox,0x61); begin(&r,0);
    CHECK(until(&r,StockVcpuWaitSleep,20));
    CHECK((R.apic[0].irr[2]&(1u<<17)) && !R.ipi[0].inbox[2] && !R.apic[1].irr[3] && (R.ipi[1].inbox[3]&2u));
    set_bit(R.ipi[0].inbox,0x71); /* arrives during the sleep */
    CHECK(until(&r,StockVcpuWaitDecide,20) && (R.apic[0].irr[3]&(1u<<17)) && !R.ipi[0].inbox[3]);

    /* A doorbell set after the run state is published keeps it awake. */
    rig(2); R.halted[1]=0; begin(&r,0);
    CHECK(until(&r,StockVcpuWaitCheck,20));
    stock_vcpu_post(&R.words[0],STOCK_REQ_STOP);
    CHECK(until(&r,StockVcpuWaitLock,3) && !F.sleeps);

    /* The first waiter with a deadline polls; a second one sleeps. */
    rig(3); R.halted[2]=0; set_timer(&R.apic[0],100); set_timer(&R.apic[1],50);
    begin(&r,0);
    CHECK(until(&r,StockVcpuWaitPause,20) && R.board.timekeeper==0 && R.words[0].state==StockVcpuPolling && R.deadline[0]==100);
    begin(&r,1);
    CHECK(until(&r,StockVcpuWaitSleep,20) && R.board.timekeeper==0 && R.words[1].state==StockVcpuAsleep && R.deadline[1]==50);

    /* The keeper's sample rings the sleepers whose deadline has passed. */
    rig(4); R.halted[3]=0; asleep(1,50); asleep(2,500); set_timer(&R.apic[0],1000);
    begin(&r,0);
    CHECK(until(&r,StockVcpuWaitPause,20) && R.board.timekeeper==0);
    F.ns=49; CHECK(until(&r,StockVcpuWaitTake,20) && !F.kicks);
    CHECK(until(&r,StockVcpuWaitPause,20)); F.ns=50;
    CHECK(until(&r,StockVcpuWaitTake,20) && F.kicks==1 && F.last_kicked==1 && F.last_bits==STOCK_REQ_TIMER);

    /* Hand-over: the lowest sleeping vCPU for which one is wanted. vCPU 1
     * sleeps without a deadline, vCPU 2 is in guest mode, 3 and 4 have one. */
    for (int rtc=0;rtc<2;++rtc) {
        rig(5); asleep(1,0); R.words[2].state=StockVcpuInGuest; R.halted[2]=0; asleep(3,70); asleep(4,60);
        R.board.timekeeper=0; set_bit(R.apic[0].irr,0x51); begin(&r,0); F.rtc=rtc; F.tick=1;
        CHECK(until(&r,StockVcpuWaitHandWait,20));
        CHECK(R.board.timekeeper==(rtc ? 1u : 3u) && F.kicks==1 && F.last_kicked==R.board.timekeeper && F.last_bits==STOCK_REQ_TIMEKEEP);
        for (unsigned i=0;i<50;++i) CHECK(!stock_vcpu_wait_step(&r)); /* it has not left its sleep yet */
        R.words[R.board.timekeeper].state=StockVcpuHost;
        CHECK(stock_vcpu_wait_step(&r) && !r.result.stop && r.result.locked);
    }
    /* A sleeper that is about to wake is not given the role. */
    rig(3); asleep(1,70); set_bit(R.apic[1].irr,0x51); asleep(2,60);
    R.board.timekeeper=0; set_bit(R.apic[0].irr,0x51); begin(&r,0);
    CHECK(until(&r,StockVcpuWaitHandWait,20) && R.board.timekeeper==2);
    /* Nobody to hand to: the role is free. */
    rig(2); R.board.timekeeper=0; R.halted[1]=0; R.halted[0]=0; begin(&r,0);
    CHECK(until(&r,StockVcpuWaitDone,20) && !r.result.stop && R.board.timekeeper==STOCK_VCPU_WAIT_NOBODY && !F.kicks);

    /* The bound of the hand-over, on a running and on a stopped clock. */
    for (unsigned stalled=0;stalled<2;++stalled) {
        const uint64_t spins=stock_smp_wait_spins(STOCK_VCPU_WAIT_ANSWER_TICKS);
        rig(2); asleep(1,70); R.board.timekeeper=0; set_bit(R.apic[0].irr,0x51); begin(&r,0); F.tick=stalled ? 0 : 1000;
        CHECK(until(&r,StockVcpuWaitHandWait,20));
        uint64_t polls=0; int done=0;
        while (!done && polls<=spins+1) { done=stock_vcpu_wait_step(&r); ++polls; }
        CHECK(done && r.result.stop && !strcmp(r.result.stop,"PROCESSOR NO ANSWER") && r.result.silent==1 && r.result.locked);
        CHECK(polls==(stalled ? spins+1 : STOCK_VCPU_WAIT_ANSWER_TICKS/1000));
    }

    /* A running vCPU that finds the role free and a sleeper in need gives it
     * to that sleeper: the RTC periodic interrupt switched on later. */
    rig(3); R.halted[0]=0; asleep(2,0); begin(&r,0);
    stock_vcpu_wait_cover(&R.board,&fake);
    CHECK(R.board.timekeeper==STOCK_VCPU_WAIT_NOBODY && !F.kicks);
    F.rtc=1; asleep(1,0); stock_vcpu_wait_cover(&R.board,&fake);
    CHECK(R.board.timekeeper==1 && F.kicks==1 && F.last_kicked==1 && F.last_bits==STOCK_REQ_TIMEKEEP);
    stock_vcpu_wait_cover(&R.board,&fake);
    CHECK(R.board.timekeeper==1 && F.kicks==1);

    /* A kick that cannot be sent: nobody after it is rung, the caller gets
     * the name, and the role does not name a processor that was not rung. */
    rig(4); R.halted[0]=0; asleep(1,50); asleep(2,50); begin(&r,0); F.kick_stop="IPI PENDING";
    { const char *stop=stock_vcpu_wait_wake_due(&R.board,50,&fake);
      CHECK(stop && !strcmp(stop,"IPI PENDING") && F.kicks==1 && F.last_kicked==1); }
    rig(3); R.halted[0]=0; asleep(1,0); begin(&r,0); F.rtc=1; F.kick_stop="IPI PENDING";
    { const char *stop=stock_vcpu_wait_cover(&R.board,&fake);
      CHECK(stop && !strcmp(stop,"IPI PENDING") && F.kicks==1 && R.board.timekeeper==STOCK_VCPU_WAIT_NOBODY); }
    /* From the step that holds the lock again. */
    rig(4); R.halted[3]=0; asleep(1,50); asleep(2,50); set_timer(&R.apic[0],1000); begin(&r,0);
    CHECK(until(&r,StockVcpuWaitPause,20)); F.ns=50; F.kick_stop="IPI PENDING";
    CHECK(until(&r,StockVcpuWaitDone,20) && r.result.locked && F.locked && F.kicks==1 &&
          r.result.stop && !strcmp(r.result.stop,"IPI PENDING"));
    /* From the hand-over: no wait for a processor that was not rung. */
    rig(2); asleep(1,70); R.board.timekeeper=0; set_bit(R.apic[0].irr,0x51); begin(&r,0); F.kick_stop="IPI PENDING";
    CHECK(until(&r,StockVcpuWaitDone,20) && r.result.locked && F.kicks==1 && !F.clocks &&
          r.result.stop && !strcmp(r.result.stop,"IPI PENDING") && R.board.timekeeper==STOCK_VCPU_WAIT_NOBODY);

    /* Another processor stops the board during the sleep: the lock queue is
     * left, or the lock is still taken and the flag ends the wait. */
    rig(2); R.halted[1]=0; begin(&r,0);
    CHECK(until(&r,StockVcpuWaitSleep,20)); F.stopped=1; F.lock_stop="BOARD STOP";
    CHECK(until(&r,StockVcpuWaitDone,20) && !r.result.locked && !F.locked && !F.samples &&
          r.result.stop && !strcmp(r.result.stop,"BOARD STOP"));
    rig(2); R.halted[1]=0; begin(&r,0);
    CHECK(until(&r,StockVcpuWaitSleep,20)); F.stopped=1;
    CHECK(until(&r,StockVcpuWaitDone,20) && r.result.locked && !r.result.stop);
    /* During the hand-over: the stopper's kick ends the target's sleep, and
     * that ends the hand-over without a second stop name. */
    rig(2); asleep(1,70); R.board.timekeeper=0; set_bit(R.apic[0].irr,0x51); begin(&r,0); F.tick=1;
    CHECK(until(&r,StockVcpuWaitHandWait,20)); F.stopped=1;
    CHECK(!stock_vcpu_wait_step(&r)); R.words[1].state=StockVcpuHost;
    CHECK(stock_vcpu_wait_step(&r) && r.result.locked && !r.result.stop);

    /* How a wait ends: the lock is held except after a failed lock. */
    rig(2); R.halted[1]=0; begin(&r,0); F.lock_stop="BOARD LOCK TIMEOUT";
    CHECK(until(&r,StockVcpuWaitDone,20) && !r.result.locked && !strcmp(r.result.stop,"BOARD LOCK TIMEOUT"));
    rig(2); R.halted[1]=0; begin(&r,0); F.sleep_stop="PHYSICAL NMI";
    CHECK(until(&r,StockVcpuWaitDone,20) && r.result.locked && F.locked && !strcmp(r.result.stop,"PHYSICAL NMI") && !F.samples);
    rig(2); R.halted[1]=0; begin(&r,0); F.sleep_stop="PHYSICAL NMI"; F.lock_stop="BOARD LOCK TIMEOUT";
    CHECK(until(&r,StockVcpuWaitDone,20) && !r.result.locked && !strcmp(r.result.stop,"PHYSICAL NMI"));
    rig(2); R.halted[1]=0; begin(&r,0); F.sample_stop="REFERENCE CLOCK";
    CHECK(until(&r,StockVcpuWaitDone,20) && r.result.locked && !strcmp(r.result.stop,"REFERENCE CLOCK"));
    rig(1); begin(&r,0); F.stopped=1; /* the stop flag ends the wait before the GUEST HLT of a dead board */
    CHECK(until(&r,StockVcpuWaitDone,20) && r.result.locked && !r.result.stop);
    rig(1); begin(&r,0);
    CHECK(until(&r,StockVcpuWaitDone,20) && r.result.locked && !strcmp(r.result.stop,"GUEST HLT") && !F.sleeps);
    return 0;
}

/* ============================ 4: interleavings ============================ */
/* Three processors run a small model of the board loop around the header's
 * wait: exit, lock, clock sample, one scripted action, request taken, wait or
 * enter the guest; a doorbell seen after the guest state was published aborts
 * the entry. A fatal error found after an exit stops the board without the
 * lock. */
enum { N=3, TimeMax=4, RtcVector=0x28, TimerVector=0x51, StateMax=1<<19 };
typedef enum { ActNone, ActHalt, ActSendFixed, ActSendNmi, ActSendInit, ActSendStartup, ActRtcOn, ActFail } ActKind;
typedef struct { uint8_t kind, to; } Act;
typedef struct { uint8_t halting, sipi, iflag, timer; Act script[3]; } Cpu;
typedef struct { const char *name; Cpu cpu[N]; int must_stop, never_stop; } Scenario;
typedef enum { PNeedLock, PCheckEntry, PGuest, PWait, PStopping, PParked } ProcPhase;
typedef enum { NotStopped, StopHlt, StopFatal, StopWrong } Stop;
typedef struct {
    StockVcpuWords words[N];
    StockSmpIpiVcpu ipi[N];
    StockXapic apic[N];
    uint64_t deadline[N];
    StockVcpuWaitBoard board;
    StockVcpuWaitRun run[N];
    uint8_t halted[N], nmi[N], phase[N], pc[N], act[N], sent[N], aborted[N];
    uint8_t lock, stop, time, rtc_on, rtc_fired;
} World;
static World W;
static const Scenario *sc;
static StockVcpuWaitView world_view[N];
static StockEvents world_events[N];
static uint8_t world_vmcb[N][0x600];
static uint8_t world_cpu[N]={0,1,2};
static StockVcpuWaitOps world_ops[N];

static const char *world_kick(void *c, unsigned v, uint64_t bits)
{
    (void)c;
    const StockVcpuState at=stock_vcpu_post(&W.words[v],bits);
    if (at==StockVcpuInGuest || at==StockVcpuAsleep) W.nmi[v]=1;
    return 0;
}
static const char *world_lock(void *c)
{
    if (W.stop) return "BOARD STOP";
    W.lock=(uint8_t)(*(uint8_t *)c+1);
    return 0;
}
static void world_unlock(void *c) { (void)c; W.lock=0; }
static const char *world_sleep(void *c) { W.nmi[*(uint8_t *)c]=0; return 0; }
/* The clock sample, with the RTC edge sent to vCPU 0 as a message is. */
static const char *world_sample(void *c, uint64_t *ns)
{
    const unsigned k=*(uint8_t *)c;
    if (!stock_apic_advance(&W.apic[k],W.time)) return "REFERENCE CLOCK";
    if (W.rtc_on && !W.rtc_fired && W.time>=2) { W.rtc_fired=1; set_bit(W.ipi[0].inbox,RtcVector); world_kick(c,0,STOCK_REQ_EVENT); }
    *ns=W.time;
    return 0;
}
static int world_stopped(void *c) { (void)c; return W.stop!=NotStopped; }
static int world_rtc(void *c) { (void)c; return W.rtc_on; }
static uint64_t world_clock(void *c) { (void)c; return W.time; }

/* The test's own reading of who could run, written from the scenario's two
 * vectors and not from the header. */
static int oracle_runs(unsigned k)
{
    const StockSmpIpiVcpu *s=&W.ipi[k];
    const int vector=(((W.apic[k].irr[RtcVector>>5]|s->inbox[RtcVector>>5])>>(RtcVector&31)) |
                      ((W.apic[k].irr[TimerVector>>5]|s->inbox[TimerVector>>5])>>(TimerVector&31)))&1;
    if (s->init_req || s->startup_req) return 1;
    if (s->life!=StockVcpuStarted) return 0;
    return !W.halted[k] || W.apic[k].nmi || (sc->cpu[k].iflag && vector);
}
static int oracle_deadline(unsigned k)
{
    return W.ipi[k].life==StockVcpuStarted && W.apic[k].initial && W.apic[k].last_ns<W.apic[k].initial;
}
static int oracle_dead(void)
{
    if (W.rtc_on) return 0;
    for (unsigned k=0;k<N;++k) if (oracle_runs(k) || oracle_deadline(k)) return 0;
    return 1;
}
static unsigned violations_two, violations_sleep, violations_stop;

/* Steps A, B, the entry and step D of the loop; the lock is held. */
static void world_pass(unsigned k)
{
    if (W.stop) { W.lock=0; W.phase[k]=PParked; return; }
    (void)stock_vcpu_take(&W.words[k]);
    if (W.ipi[k].init_req) {
        W.apic[k]=cold_apic; W.apic[k].svr=0x1ff; W.apic[k].last_ns=W.time;
        W.halted[k]=0; W.ipi[k].init_req=0;
    }
    if (W.ipi[k].startup_req) { W.ipi[k].startup_req=0; W.halted[k]=0; }
    stock_smp_ipi_merge(&W.ipi[k]);
    if (stock_vcpu_wait_due(&world_view[k])) {
        memset(&W.run[k],0,sizeof W.run[k]);
        stock_vcpu_wait_begin(&W.run[k],&W.board,k,&world_ops[k]);
        W.phase[k]=PWait;
        return;
    }
    /* The guest takes what is deliverable and ends its interrupt. */
    if (sc->cpu[k].iflag) memset(W.apic[k].irr,0,sizeof W.apic[k].irr);
    W.apic[k].nmi=0;
    stock_vcpu_wait_cover(&W.board,&world_ops[k]);
    stock_vcpu_set_state(&W.words[k],StockVcpuInGuest);
    W.lock=0;
    W.phase[k]=PCheckEntry;
}
/* Clock sample and scripted action of one exit; the lock is held. An aborted
 * entry goes to the pass without them. */
static void world_exit(unsigned k)
{
    uint64_t ns=0;
    const unsigned kind=sc->cpu[k].script[W.act[k]].kind, to=sc->cpu[k].script[W.act[k]].to;
    const int scripted=W.sent[k], aborted=W.aborted[k];
    W.sent[k]=W.aborted[k]=0;
    if (W.stop) { W.lock=0; W.phase[k]=PParked; return; }
    if (aborted) { world_pass(k); return; }
    (void)world_sample(&world_cpu[k],&ns);
    stock_vcpu_wait_wake_due(&W.board,ns,&world_ops[k]);
    if (scripted) {
        if (kind==ActHalt) W.halted[k]=1;
        else if (kind==ActRtcOn) W.rtc_on=1;
        else {
            static const uint32_t low[]={0,0,TimerVector,4u<<8,5u<<8|1u<<14,6u<<8|1u};
            StockSmpIpi router={.count=N,.vcpu=W.ipi};
            uint32_t changed[1];
            if (stock_smp_ipi_send(&router,k,low[kind],(uint32_t)to<<24,changed)==StockIpiDelivered)
                for (unsigned t=0;t<N;++t) if (changed[0]>>t&1)
                    world_kick(&world_cpu[k],t,kind==ActSendInit ? STOCK_REQ_INIT : kind==ActSendStartup ? STOCK_REQ_STARTUP : STOCK_REQ_EVENT);
        }
    }
    world_pass(k);
}
/* Take choice `c` of processor `k` from the current world. Returns zero when
 * that choice does not exist. */
static int world_step(unsigned k, unsigned c)
{
    if (k==N) { if (c || W.time>=TimeMax) return 0; ++W.time; return 1; }
    switch (W.phase[k]) {
    case PGuest:
        if (c==0) { /* the kick ends the guest run */
            if (!W.nmi[k]) return 0;
            W.nmi[k]=0; stock_vcpu_set_state(&W.words[k],StockVcpuHost); W.phase[k]=PNeedLock;
            return 1;
        }
        if (c>1 || W.pc[k]>=3 || sc->cpu[k].script[W.pc[k]].kind==ActNone) return 0;
        stock_vcpu_set_state(&W.words[k],StockVcpuHost);
        W.act[k]=W.pc[k]++;
        if (sc->cpu[k].script[W.act[k]].kind==ActFail) { W.phase[k]=PStopping; W.sent[k]=0; }
        else { W.phase[k]=PNeedLock; W.sent[k]=1; }
        return 1;
    case PNeedLock:
        if (c || (W.lock && !W.stop)) return 0;
        if (W.stop) { W.phase[k]=PParked; return 1; }
        W.lock=(uint8_t)(k+1);
        world_exit(k);
        return 1;
    case PCheckEntry:
        if (c) return 0;
        if (stock_vcpu_requested(&W.words[k])) { stock_vcpu_set_state(&W.words[k],StockVcpuHost); W.phase[k]=PNeedLock; W.aborted[k]=1; }
        else W.phase[k]=PGuest;
        return 1;
    case PStopping:
        if (c) return 0;
        if (!W.sent[k]) { if (!W.stop) W.stop=StopFatal; W.sent[k]=1; return 1; }
        { const unsigned t=W.sent[k]-1u;
          if (t<N) { if (t!=k) world_kick(&world_cpu[k],t,STOCK_REQ_STOP); ++W.sent[k]; return 1; } }
        W.phase[k]=PParked;
        return 1;
    case PWait: {
        StockVcpuWaitRun *r=&W.run[k];
        if (c) return 0;
        if (r->phase==StockVcpuWaitSleep && !W.nmi[k]) return 0;
        if (r->phase==StockVcpuWaitLock && W.lock && !W.stop) return 0;
        if (r->phase==StockVcpuWaitHandWait && W.words[r->target].state==StockVcpuAsleep) return 0;
        if (!stock_vcpu_wait_step(r)) return 1;
        const StockVcpuWaitResult res=r->result;
        memset(r,0,sizeof *r);
        if (!res.stop) { world_pass(k); return 1; }
        if (res.locked) W.lock=0;
        W.phase[k]=PParked;
        if (!strcmp(res.stop,"GUEST HLT")) {
            if (!oracle_dead()) ++violations_stop;
            W.stop=StopHlt;
            W.phase[k]=PStopping; W.sent[k]=1; /* the stopper kicks the others */
        } else if (strcmp(res.stop,"BOARD STOP")) W.stop=StopWrong;
        return 1;
    }
    default: return 0;
    }
}

static World *states;
static uint32_t *hash_table, *edge_from, *edge_to;
static unsigned state_count, edge_count;
enum { HashSlots=StateMax*2, EdgeMax=StateMax*4 };

static int world_add(uint32_t *index)
{
    /* The hand-over's clock bookkeeping only counts polls, and the model
     * polls only once the answer is there. */
    for (unsigned i=0;i<N;++i) memset(&W.run[i].answer,0,sizeof W.run[i].answer);
    _Static_assert(sizeof(World)%8==0,"hashed by quadwords");
    uint64_t h=UINT64_C(1469598103934665603);
    for (size_t i=0;i<sizeof W/8;++i) h=(h^((const uint64_t *)&W)[i])*UINT64_C(1099511628211);
    for (unsigned at=(unsigned)(h>>40)&(HashSlots-1);;at=(at+1)&(HashSlots-1)) {
        if (!hash_table[at]) {
            if (state_count==StateMax) return 0;
            memcpy(&states[state_count],&W,sizeof W); hash_table[at]=++state_count; *index=state_count-1; return 1;
        }
        if (!memcmp(&states[hash_table[at]-1],&W,sizeof W)) { *index=hash_table[at]-1; return 1; }
    }
}

/* Every state in `need` has a path to a state in `goal`. */
static uint8_t *goal, *need;
static uint32_t *rev_head, *rev_next, *todo;
static int reaches(void)
{
    unsigned n=0;
    for (unsigned s=0;s<state_count;++s) if (goal[s]) todo[n++]=s;
    while (n) {
        const unsigned s=todo[--n];
        for (uint32_t e=rev_head[s];e;e=rev_next[e-1]) {
            const unsigned from=edge_from[e-1];
            if (!goal[from]) { goal[from]=1; todo[n++]=from; }
        }
    }
    for (unsigned s=0;s<state_count;++s) if (need[s] && !goal[s]) return 0;
    return 1;
}

static void world_start(const Scenario *s)
{
    sc=s;
    memset(&W,0,sizeof W);
    memset(world_events,0,sizeof world_events);
    memset(world_vmcb,0,sizeof world_vmcb);
    W.board.vcpu=world_view; W.board.count=N; W.board.timekeeper=STOCK_VCPU_WAIT_NOBODY;
    for (unsigned k=0;k<N;++k) {
        const Cpu *c=&s->cpu[k];
        W.apic[k]=cold_apic; W.apic[k].svr=0x1ff;
        if (c->timer) set_timer(&W.apic[k],c->timer);
        W.ipi[k].apic=&W.apic[k]; W.ipi[k].life=c->sipi ? StockVcpuWaitSipi : StockVcpuStarted;
        W.halted[k]=c->halting;
        W.phase[k]=c->halting || c->sipi ? PNeedLock : PGuest;
        W.words[k].state=W.phase[k]==PGuest ? StockVcpuInGuest : StockVcpuHost;
        set_flags(world_vmcb[k],c->iflag);
        world_view[k].words=&W.words[k]; world_view[k].ipi=&W.ipi[k]; world_view[k].events=&world_events[k];
        world_view[k].vmcb=world_vmcb[k]; world_view[k].halted=&W.halted[k]; world_view[k].deadline_ns=&W.deadline[k];
        world_ops[k]=(StockVcpuWaitOps){&world_cpu[k],world_lock,world_unlock,world_sleep,world_sample,world_kick,
                                        world_stopped,world_rtc,world_clock};
    }
}
static int waiting_at(const World *s, unsigned k, StockVcpuWaitPhase p) { return s->phase[k]==PWait && s->run[k].phase==p; }

static int explore(const Scenario *s)
{
    state_count=edge_count=0; violations_two=violations_sleep=violations_stop=0;
    memset(hash_table,0,HashSlots*sizeof *hash_table);
    world_start(s);
    uint32_t index;
    CHECK(world_add(&index));
    for (unsigned at=0;at<state_count;++at) {
        memcpy(&W,&states[at],sizeof W);
        unsigned polling=0;
        for (unsigned k=0;k<N;++k) {
            if (W.words[k].state==StockVcpuPolling) { ++polling; if (W.board.timekeeper!=k) ++violations_two; }
            /* P4: nobody sleeps on a doorbell that no kick follows. */
            if (waiting_at(&W,k,StockVcpuWaitSleep) && W.words[k].request && !W.nmi[k]) ++violations_sleep;
        }
        if (polling>1) ++violations_two;
        for (unsigned k=0;k<=N;++k) for (unsigned c=0;c<2;++c) {
            memcpy(&W,&states[at],sizeof W);
            const int voluntary=k<N && W.phase[k]==PGuest && c==1;
            if (!world_step(k,c)) continue;
            CHECK(world_add(&index));
            if (index==at || voluntary) continue;
            CHECK(edge_count<EdgeMax);
            edge_from[edge_count]=at; edge_to[edge_count]=index; ++edge_count;
        }
        if (violations_two || violations_sleep || violations_stop) break;
    }
    if (violations_two) { fprintf(stderr,"%s: two timekeepers\n",s->name); return 1; }
    if (violations_sleep) { fprintf(stderr,"%s: asleep with a doorbell and no kick\n",s->name); return 1; }
    if (violations_stop) { fprintf(stderr,"%s: GUEST HLT while a vCPU can run\n",s->name); return 1; }
    memset(rev_head,0,state_count*sizeof *rev_head);
    for (unsigned e=0;e<edge_count;++e) { rev_next[e]=rev_head[edge_to[e]]; rev_head[edge_to[e]]=e+1; }
    unsigned hlt=0, fatal=0;
    for (unsigned i=0;i<state_count;++i) { CHECK(states[i].stop!=StopWrong); hlt+=states[i].stop==StopHlt; fatal+=states[i].stop==StopFatal; }
    CHECK(!s->must_stop || hlt);
    CHECK(!s->never_stop || !hlt);

#define LIVE(needed,reached,what) do { \
        for (unsigned i=0;i<state_count;++i) { W=states[i]; need[i]=(needed)!=0; goal[i]=(reached)!=0; } \
        if (!reaches()) { fprintf(stderr,"%s: %s (vCPU %u)\n",s->name,what,k); return 1; } } while (0)
    for (unsigned k=0;k<N;++k) {
        /* No lost wake: by a message, then by the timer or the RTC. */
        LIVE(!W.stop && W.phase[k]==PWait && oracle_runs(k),
             W.phase[k]==PGuest || !oracle_runs(k) || W.stop==StopFatal, "a wake is lost");
        LIVE(!W.stop && W.phase[k]==PWait && s->cpu[k].iflag &&
             (oracle_deadline(k) || (k==0 && W.rtc_on && !W.rtc_fired && W.halted[k])),
             W.phase[k]==PGuest || W.stop==StopFatal, "a sleeper's timer or RTC edge never comes");
        LIVE(waiting_at(&W,k,StockVcpuWaitHandKick) || waiting_at(&W,k,StockVcpuWaitHandWait),
             W.phase[k]!=PWait || (W.run[k].phase!=StockVcpuWaitHandKick && W.run[k].phase!=StockVcpuWaitHandWait),
             "a hand-over does not end");
        LIVE(!W.stop && W.phase[k]==PWait && W.board.timekeeper!=k,
             W.phase[k]!=PWait || W.run[k].phase==StockVcpuWaitSleep || W.words[k].state==StockVcpuPolling || W.stop,
             "a waiter never gets to sleep");
        LIVE(W.stop!=NotStopped, W.phase[k]==PParked, "a processor does not park after the stop");
        LIVE(!W.stop && oracle_dead(), W.stop!=NotStopped, "no vCPU can run and the board does not stop");
    }
#undef LIVE
    printf("  %-44s %7u states, %7u GUEST HLT, %6u stopped by the fatal exit\n",s->name,state_count,hlt,fatal);
    return 0;
}

/* vCPU: halting, sipi, IF, timer in ns, script. */
static const Scenario scenarios[]={
    { "message to a sleeper, sender halts; timer", { {1,0,1,0,{{0,0}}}, {0,0,1,0,{{ActSendFixed,0},{ActHalt,0}}}, {1,0,1,2,{{0,0}}} }, 0, 1 },
    { "the same, sleeper with IF=0",               { {1,0,0,0,{{0,0}}}, {0,0,1,0,{{ActSendFixed,0},{ActHalt,0}}}, {1,0,1,0,{{0,0}}} }, 1, 0 },
    { "all halt without a source",                 { {1,0,1,0,{{0,0}}}, {0,0,1,0,{{ActHalt,0}}}, {1,0,1,0,{{0,0}}} }, 1, 0 },
    { "two timers, hand-over, then dead",          { {1,0,1,3,{{ActHalt,0}}}, {0,0,1,0,{{ActHalt,0}}}, {1,0,1,1,{{ActHalt,0}}} }, 1, 0 },
    { "keeper woken by a message, hand-over",      { {1,0,1,3,{{0,0}}}, {0,0,1,0,{{ActSendFixed,2},{ActHalt,0}}}, {1,0,1,3,{{ActHalt,0}}} }, 0, 1 },
    { "NMI to a vCPU that waits for STARTUP",      { {0,1,1,0,{{0,0}}}, {0,0,1,0,{{ActSendNmi,0},{ActHalt,0}}}, {1,0,1,2,{{ActHalt,0}}} }, 1, 0 },
    { "INIT and STARTUP to a halted vCPU",         { {1,0,1,2,{{0,0}}}, {0,0,1,0,{{ActSendInit,2},{ActSendStartup,2},{ActHalt,0}}}, {1,0,0,0,{{0,0}}} }, 0, 1 },
    { "RTC switched on by a vCPU that never exits",{ {1,0,1,0,{{0,0}}}, {0,0,1,0,{{ActRtcOn,0}}}, {1,0,1,2,{{ActHalt,0}}} }, 0, 1 },
    { "fatal exit without the lock",               { {1,0,1,0,{{0,0}}}, {0,0,1,0,{{ActSendNmi,0},{ActFail,0}}}, {1,0,1,3,{{0,0}}} }, 0, 1 },
    /* Nothing but the message keeps vCPU 0 alive once the sender has halted. */
    { "message to a sleeper, sender halts; rest dead", { {1,0,1,0,{{0,0}}}, {0,0,1,0,{{ActSendFixed,0},{ActHalt,0}}}, {1,0,1,0,{{0,0}}} }, 0, 1 },
    /* The stop flag and its doorbell can arrive while vCPU 0 goes to sleep. */
    { "fatal exit beside a sleeper",               { {1,0,1,0,{{0,0}}}, {0,0,1,0,{{ActFail,0}}}, {1,0,1,3,{{0,0}}} }, 0, 1 },
    /* vCPU 0 cannot wake, so it never hands over: only its ringing wakes vCPU 2. */
    { "sleeper beside a keeper that cannot wake",  { {1,0,0,3,{{0,0}}}, {0,0,1,0,{{0,0}}}, {1,0,1,2,{{0,0}}} }, 0, 1 },
};

static int test_interleavings(void)
{
    states=malloc(StateMax*sizeof *states); hash_table=malloc(HashSlots*sizeof *hash_table);
    edge_from=malloc(EdgeMax*sizeof *edge_from); edge_to=malloc(EdgeMax*sizeof *edge_to);
    rev_head=malloc(StateMax*sizeof *rev_head); rev_next=malloc(EdgeMax*sizeof *rev_next);
    todo=malloc(StateMax*sizeof *todo); goal=malloc(StateMax); need=malloc(StateMax);
    CHECK(states && hash_table && edge_from && edge_to && rev_head && rev_next && todo && goal && need);
    for (unsigned i=0;i<sizeof scenarios/sizeof scenarios[0];++i) if (explore(&scenarios[i])) return 1;
    free(states); free(hash_table); free(edge_from); free(edge_to); free(rev_head); free(rev_next); free(todo); free(goal); free(need);
    return 0;
}

/* ====================== 5: one vCPU against today's HLT ==================== */
typedef enum { Resumed, Halted_, OtherStop, Endless } End;
typedef struct { End end; unsigned reads; StockXapic apic; } Outcome;
/* Two streams: the V_IRQ state has its own, so that adding it left every
 * other quantity of a history as it was. */
static uint64_t seed=UINT64_C(0x9e3779b97f4a7c15), virq_seed=UINT64_C(0x2545f4914f6cdd1d);
static unsigned draw(uint64_t *s, unsigned n) { *s^=*s<<13; *s^=*s>>7; *s^=*s<<17; return (unsigned)((*s>>24)%n); }
static unsigned pick(unsigned n) { return draw(&seed,n); }

static StockSmpIpiVcpu one_ipi;
static StockBoard board;
static StockVcpu vcpu;
static __declspec(align(4096)) UINT8 one_vmcb[4096];
static UINT64 one_frame[14], one_deadline;
static uint8_t one_halted;
static StockVcpuWords one_words;
static unsigned one_sleeps, one_kicks;
static const StockVcpuWaitView one_view={&one_words,&one_ipi,&vcpu.events,one_vmcb,&one_halted,&one_deadline};

static const char *one_lock(void *c) { (void)c; return 0; }
static void one_unlock(void *c) { (void)c; }
static const char *one_sleep(void *c) { (void)c; ++one_sleeps; return "SLEPT"; }
/* The body of the clock poll of stock_handle_hlt, with the RTC edge routed
 * into the inbox as every device route does. */
static const char *one_sample(void *c, uint64_t *ns)
{
    (void)c;
    const UINT64 nowt=__readmsr(0x40000020);
    board.clock.floor=nowt;
    *ns=(nowt-board.clock.epoch)*100;
    if (!stock_apic_advance(&vcpu.apic,*ns)) return "REFERENCE CLOCK";
    static StockXapic routed;
    memset(&routed,0,sizeof routed);
    stock_rtc_tick(&board.ports,&routed,*ns,&board.rtc_next_ns);
    for (unsigned i=0;i<8;++i) one_ipi.inbox[i]|=routed.irr[i];
    return 0;
}
static const char *one_kick(void *c, unsigned v, uint64_t bits) { (void)c; (void)v; (void)bits; ++one_kicks; return 0; }
static int one_stopped(void *c) { (void)c; return 0; }
static int one_rtc(void *c) { (void)c; return stock_vcpu_wait_rtc_on(stock_ram.cmos,stock_ram.cmos_written); }
static uint64_t one_clock(void *c) { (void)c; return 0; }

static int test_one_vcpu(void)
{
    static const unsigned timer_vectors[]={0x05,0x31,0x51,0xe0}, other_vectors[]={0x31,0x51,0xe1};
    static const unsigned tprs[]={0,0,0,0x30,0x50,0xf0};
    static const StockVcpuWaitOps ops={0,one_lock,one_unlock,one_sleep,one_sample,one_kick,one_stopped,one_rtc,one_clock};
    enum { Cases=200000, Limit=300 };
    unsigned same=0, by_if=0, by_nmi=0, by_priority=0, by_illegal=0, by_armed=0;
    for (unsigned n=0;n<Cases;++n) {
        StockXapic a=cold_apic;
        const UINT64 epoch=1000, t0=epoch+1000+pick(1000), ns0=(t0-epoch)*100;
        a.svr=pick(8) ? 0x1ff : 0xff;
        a.lvt=timer_vectors[pick(4)] | (pick(2) ? StockApicPeriodic : 0) | (pick(8) ? 0 : StockApicMask);
        a.divide=0xb; a.initial=pick(4) ? 1+pick(5000) : 0; a.load_ns=a.initial ? ns0-pick(a.initial) : 0; a.last_ns=ns0;
        a.tpr=tprs[pick(6)];
        if (!pick(5)) set_bit(a.isr,other_vectors[pick(3)]);
        if (!pick(5)) set_bit(a.irr,other_vectors[pick(3)]);
        a.nmi=!pick(10);
        const int held=!pick(16), blocked=!pick(8), iflag=pick(4)!=0, shadow=!pick(4), rtc=!pick(4);
        const uint32_t redir=(uint32_t)(rtc && !pick(4) ? 0x10000u : 0) | other_vectors[pick(3)];
        const uint8_t rate=(uint8_t)(1+pick(3));
        const UINT64 step=rtc ? 50+pick(2000) : 1+pick(20);
        const int sent=!pick(2); /* for the wait, the pending request came from another processor */
        /* What the last entry left in V_IRQ: nothing, an accepted vector the
         * guest did not take (then in ISR), a window request, or an offer. */
        static const unsigned left[]={0,0,0,0,0,Armed,Window,Offer};
        const unsigned v_irq=left[draw(&virq_seed,8)], carried=other_vectors[draw(&virq_seed,3)];
        if (v_irq==Armed) set_bit(a.isr,carried);
        if (v_irq==Offer) set_bit(a.irr,carried);
        const int armed_wake=v_irq==Armed && iflag && (carried>>4)>(a.tpr>>4);
        static Outcome o[2]; /* static: written between setjmp and longjmp */
        for (unsigned side=0;side<2;++side) {
            memset(&board,0,sizeof board); memset(&vcpu,0,sizeof vcpu); memset(&stock_ram,0,sizeof stock_ram);
            memset(one_vmcb,0,sizeof one_vmcb);
            board.ports.ram=&stock_ram;
            board.ports.ioapic.redir[16]=redir;
            stock_ram.cmos[0x0b]=rtc ? 0x42 : 0x02; stock_ram.cmos[0x0a]=(uint8_t)(0x20|rate);
            stock_ram.cmos_written[0x0a]=stock_ram.cmos_written[0x0b]=1;
            static StockCpu cpu;
            memset(&cpu,0,sizeof cpu);
            board.clock.epoch=epoch; board.clock.floor=t0; cpu.clock.last_raw=t0;
            vcpu.apic=a; vcpu.events.nmi_pending=(uint8_t)held; vcpu.events.nmi_blocked=(uint8_t)blocked;
            set_flags(one_vmcb,iflag); one_vmcb[0x68]=(UINT8)shadow;
            virq(one_vmcb,&vcpu.events,v_irq,carried,a.tpr);
            *(UINT64 *)(one_vmcb+0x578)=0x1000; *(UINT64 *)(one_vmcb+0xc8)=0x1001;
            counter_value=t0; counter_step=step; counter_reads=0; counter_limit=Limit;
            o[side].end=Endless;
            if (!setjmp(counter_budget)) {
                if (!side) {
                    StockExitCtx ctx={&board,&vcpu,&cpu};
                    const StockExitResult res=stock_handle_hlt(&ctx,one_vmcb,one_frame);
                    o[side].end=res.outcome!=StockOutcomeTerminal ? Resumed :
                                !strcmp(res.reason,"GUEST HLT") ? Halted_ : OtherStop;
                } else {
                    memset(&one_ipi,0,sizeof one_ipi); one_ipi.apic=&vcpu.apic; one_ipi.life=StockVcpuStarted;
                    if (sent) { memcpy(one_ipi.inbox,vcpu.apic.irr,sizeof one_ipi.inbox); memset(vcpu.apic.irr,0,sizeof vcpu.apic.irr); }
                    memset(&one_words,0,sizeof one_words); one_halted=1; one_deadline=0; one_sleeps=one_kicks=0;
                    StockVcpuWaitBoard wb={&one_view,1,STOCK_VCPU_WAIT_NOBODY};
                    /* `end` is written only once the wait has returned: a run cut
                     * off by the read budget stays Endless. */
                    if (stock_vcpu_wait_due(&one_view)) {
                        const StockVcpuWaitResult res=stock_vcpu_wait(&wb,0,&ops);
                        o[side].end=!res.stop ? Resumed : !strcmp(res.stop,"GUEST HLT") ? Halted_ : OtherStop;
                    } else o[side].end=Resumed;
                    stock_smp_ipi_merge(&one_ipi); /* step B of the pass that follows */
                    CHECK(!one_sleeps && !one_kicks); /* one vCPU: it is its own timekeeper and never sleeps */
                }
            }
            if (side && o[side].end==Endless) stock_smp_ipi_merge(&one_ipi);
            o[side].reads=counter_reads; o[side].apic=vcpu.apic;
        }
        const Outcome *today=&o[0], *wait=&o[1];
        CHECK(today->end!=OtherStop && wait->end!=OtherStop);
        const int nmi=(a.nmi || held) && !blocked;
        /* A resume of the wait without an NMI always has IF and a vector to
         * deliver: pending in the APIC, or armed in V_IRQ. */
        if (wait->end==Resumed && !nmi) CHECK(iflag && (armed_wake || stock_apic_pending(&wait->apic)));
        if (today->end==wait->end && today->reads==wait->reads && !memcmp(&today->apic,&wait->apic,sizeof a)) { ++same; continue; }
        if (nmi) { /* difference 1: an NMI wakes */
            CHECK(wait->end==Resumed && !wait->reads);
            ++by_nmi; continue;
        }
        if (armed_wake) { /* difference 4: today's handler does not look at V_IRQ */
            CHECK(wait->end==Resumed && !wait->reads);
            ++by_armed; continue;
        }
        CHECK(today->end==Resumed); /* every other difference starts with a resume today makes */
        if (stock_apic_pending(&today->apic)) { /* difference 2: IF = 0 keeps the halt */
            CHECK(!iflag && wait->end!=Resumed);
            ++by_if; continue;
        }
        /* Difference 3: today's loop also ends when the timer's deadline
         * passes, whether the vector can be delivered or not. */
        CHECK(stock_apic_deadline(&a) && wait->reads>=today->reads);
        const unsigned vec=a.lvt&255u;
        if (vec<16) ++by_illegal;
        else { CHECK((today->apic.irr[vec>>5]>>(vec&31))&1); ++by_priority; }
    }
    printf("  %u histories: %u identical; NMI wake %u; IF=0 %u; armed V_IRQ %u; deadline without a deliverable vector: %u masked by priority, %u timer vector below 16\n",
           Cases,same,by_nmi,by_if,by_armed,by_priority,by_illegal);
    CHECK(same && by_nmi && by_if && by_armed && by_priority && by_illegal);
    return 0;
}

int main(void)
{
    setvbuf(stdout,0,_IONBF,0); /* keep the lines already printed if a mutation crashes the run */
    if (test_wake() || test_dead() || test_loop() || test_interleavings() || test_one_vcpu()) return 1;
    puts("PASS stock_vcpu_wait");
    return 0;
}
