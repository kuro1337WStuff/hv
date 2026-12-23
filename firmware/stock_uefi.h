/** @file Ordinary diskless stock OVMF on one nested AMD BSP (#363).
 * Guest code runs through SVM, not the reset tracer. A stop describes the
 * last hardware exit or a named L1 refusal; neither is a boot verdict. */
#ifndef HV_STOCK_UEFI_H
#define HV_STOCK_UEFI_H
#include "hv_config.h"
#include "w01_flash.h"
#include "w01_cold.h"
#include "stock_flash_xip.h"
#include "stock_memory_type.h"
#include "stock_shadow_seal.h"
#include "stock_port_exit.h"
#include "stock_mmio_exit.h"
#include "stock_switch.h"
 #include "stock_cpu_exit.h"
#include "stock_event_int1.h"
 #include "stock_hypercall.h"
#include "stock_image_pin.h"
 #include "stock_pei_pins.h"
#include "stock_pei_fetch.h"
#include "stock_dxe_admit.h"
#include "stock_pei_admit.h"
#include "stock_flash_noop.h"
#if defined(HV_EVENT_FIXTURE) || HV_TSC_PROBE || HV_FEXIT_EVENTS || HV_BREAKPOINTS || HV_RESET_FIXTURE
#include "event_fixture.h" /* opt-in guest for this board; see run_standalone_l2 */
#endif
#ifdef HV_SMP_FIXTURE
#include "smp_fixture.h" /* opt-in guest for two or more vCPUs; see run_standalone_l2 */
#endif
#if HV_SMP_STRESS
#include "smp_stress.h" /* opt-in guest for two to eight vCPUs; see run_standalone_l2 */
#endif
#if HV_FAULT_CLOCK
#include "stock_clock_fault.h" /* the clock-fault images only; see stock_handle_rdtsc */
#endif
#include "stock_vcpu.h"
#include "stock_svm_ud.h"
#include "stock_machine_date.h"

static void stock_observe(const char *label, UINT64 value);
#if defined(HV_STOCK_UEFI)
static void stock_uart(const char *s);
static void stock_uart_hex(UINT64 v);
#if defined(HV_STANDALONE_L2)
static void stock_ramfb_bind(StockPeiPorts *board);
static void stock_scanout(uint64_t now_ns);
#endif
#endif

/* Microsoft Hypervisor TLFS: Hv#1 partition reference counter, ticks of
 * 100 ns. Check AccessPartitionReferenceCounter BEFORE accessing its MSR.
 * Take one sample per exit, shared by all board devices for that stop. */
static BOOLEAN stock_ref_clock_available(void)
{
    int r[4]; __cpuid(r,0x40000000);
    if ((UINT32)r[0]<0x40000003) return FALSE;
    __cpuid(r,0x40000001); if ((UINT32)r[0]!=0x31237648u) return FALSE;
    __cpuid(r,0x40000003); return (r[0]&2)!=0;
}
/** The devices' clock (StockPeiPorts.elapsed_ns): board time in ns at the
 * loop's latest sample. @param context the StockBoard. */
static uint64_t stock_elapsed_ns(void *context)
{
    StockBoard *board=context;
    return stock_clock_elapsed_ns(&board->clock);
}
#if HV_TSC_PROBE
#include "stock_tsc_probe.h" /* tsc-probe image only */
/* tsc_probe_guest.asm: the blob and its IDT gate table, data for event_fixture_cold. */
extern const UINT8 TscStart[], TscEnd[];
extern const EventFixtureGate TscGates[], TscGatesEnd[];
#endif
#if HV_FEXIT_EVENTS
#include "fexit_fixture.h" /* fexit-events images only */
/* fexit_guest.asm: the blob and its IDT gate table, data for event_fixture_cold. */
extern const UINT8 FxStart[], FxEnd[];
extern const EventFixtureGate FxGates[], FxGatesEnd[];
#endif
#if HV_RESET_FIXTURE
/* reset_guest.asm: the same. */
extern const UINT8 RfStart[], RfEnd[];
extern const EventFixtureGate RfGates[], RfGatesEnd[];
#endif
#if HV_BREAKPOINTS
/* breakpoint_guest.asm: the blob and its IDT gate table, data for event_fixture_cold. */
extern const UINT8 BpStart[], BpEnd[];
extern const EventFixtureGate BpGates[], BpGatesEnd[];
#endif
#include "stock_smp.h" /* HOOK: per-processor bring-up; empty unless HV_STOCK_SMP */
#if HV_STOCK_SMP >= 2
#include "stock_board_join.h"
/** The loop has the fault switches of HV_FAULT_SMP (hv_config.h): 1 in
 * stock_board_share(), 2 in stock_board_world_stop(), 3 and 6 at step C of
 * stock_vcpu_passes(), 4 after its step D and 5 in stock_vcpu_apply_init(). */
#define STOCK_SMP_FAULT_SWITCHES 1
#endif

#if HV_FORCED_EXIT
/* The run loop's STI and CLI: without this the debug image's /O1 calls them as
 * library functions that do not exist here. */
#pragma intrinsic(_disable,_enable)
/* stock_forced_exit.asm: the gate targets, and the window in which L1 takes
 * what its local APIC holds pending. */
extern const UINT64 StockDlGateTargets[];
extern void StockDlWindow(StockFexitCounts *counts);
#if HV_STOCK_SMP >= 2
/* Where its gates send an NMI that is not the window's, and a processor that
 * took another event outside the window. */
extern UINT64 StockDlNmiNext, StockDlFaultNext;
#endif

static void stock_fexit_kv(const char *key, UINT64 value) { stock_uart(key); stock_uart_hex(value); }

/** Called by a gate of stock_forced_exit.asm whose interrupted RIP is not in
 * the window, at most once in the life of the image. One line, behind a line
 * break of its own because the event may have cut another line:
 *   HV:FEXIT:GATE:VECTOR=<vector>:RIP=<interrupted RIP in L1>:W0=<address of
 *   StockDlW0 in the running image>
 * W0 turns RIP into a place: RIP - W0 + the link map's address of StockDlW0
 * is the address of the interrupted code in that map.
 * The gate halts the processor when this returns. Runs on the interrupted
 * stack with IF = 0, possibly with the guest's FS and GS loaded: nothing here
 * uses them. */
void StockFexitGateReport(UINT64 vector, UINT64 rip, UINT64 window)
{
    stock_uart("\r\n");
    stock_fexit_kv("HV:FEXIT:GATE:VECTOR=",vector); stock_fexit_kv(":RIP=",rip); stock_fexit_kv(":W0=",window); stock_uart("\r\n");
}

/** The end of a line about one processor's timer: on a board with several
 * vCPUs :VCPU=<k> first. */
static void stock_fexit_eol(const StockFexit *s)
{
#if HV_STOCK_SMP >= 2
    if (s->numbered) stock_fexit_kv(":VCPU=",s->vcpu);
#else
    (void)s;
#endif
    stock_uart("\r\n");
}

/** The line that goes with the stop HOST VECTOR, if a gate counted a vector
 * of class F that is neither the timer's nor the spurious one:
 *   HV:FEXIT:STRAY:VECTOR=<the last such vector> */
static void stock_fexit_stray(const StockFexit *s)
{
    if (!s->counts.stray) return;
    stock_fexit_kv("HV:FEXIT:STRAY:VECTOR=",(UINT64)s->counts.vector); stock_fexit_eol(s);
}

/** The lines of a refused setup, before its record is given up. */
static void stock_fexit_refusal(const StockFexit *s)
{
    if (s->tested) {
        stock_fexit_kv("HV:FEXIT:TEST:PASSES=",s->passes); stock_fexit_kv(":TIME=",s->test_units*100u);
        stock_fexit_kv(":COUNT=",s->test_count); stock_fexit_eol(s);
    }
    stock_fexit_stray(s);
}

#if HV_DBG_BOOT
/** The line of a setup that was accepted (stock_fexit_start). */
static void stock_fexit_on(const StockFexit *s, int x2)
{
    stock_fexit_kv("HV:FEXIT:ON:X2=",(UINT64)x2); stock_fexit_kv(":VECTOR=",StockFexitTimerVector);
    stock_fexit_kv(":RLO=",s->rate.lo); stock_fexit_kv(":RHI=",s->rate.hi);
    stock_fexit_kv(":PASSES=",s->passes); stock_fexit_kv(":TIME=",s->test_units*100u); stock_fexit_eol(s);
}
#endif

/** stock_fexit_setup, which prints HV:FEXIT:SETUP:APIC, :VMCR and :TEST
 * before three of its steps, then either the one line (all four with
 * HV_DBG_BOOT only)
 *   HV:FEXIT:ON:X2=<x2APIC mode>:VECTOR=<timer vector>:RLO=<rate>:RHI=<rate>
 *   :PASSES=<window passes of the self-test>:TIME=<ns from arming its
 *   one-shot of STOCK_FEXIT_TEST_NS until it was taken>
 * (rates in counts per 100 ns, 32.32 fixed point) or, on a refusal, the
 * teardown and the stop name. If the self-test had begun, one line tells how
 * far it came:
 *   HV:FEXIT:TEST:PASSES=<window passes>:TIME=<ns from arming to giving up>
 *   :COUNT=<last current count read>
 * HOST TIMER with COUNT not 0 and PASSES 0: the count did not run down. With
 * COUNT 0 and PASSES above 0: it did, and the interrupt did not come.
 * The lines of a processor that is not the first are the same with :VCPU=<k>
 * at the end; the first one prints them (stock_board_join,
 * stock_board_stop_end).
 * @param s   cold state of the calling processor. The other parameters are
 *            those of stock_fexit_setup; `x2` is only printed. */
static const char *stock_fexit_start(StockFexit *s, const StockFexitOps *ops, UINT8 *idt, const UINT64 *targets, int x2)
{
    const char *stop=stock_fexit_setup(s,ops,idt,targets);
    if (stop) { stock_fexit_refusal(s); stock_fexit_teardown(s); return stop; }
    HV_LOG_BOOT( stock_fexit_on(s,x2); );
    (void)x2;
#if HV_FEXIT_EVENTS == 3
    /* fexit-events-lost: the timer is dead from here on. Its count still runs
     * and ends, but a masked entry raises no interrupt (p. 1130). */
    ops->write(ops->context,StockFexitTimerLvt,0x10000u|StockFexitTimerVector);
#endif
    return NULL;
}

#if HV_DBG_COUNTERS
/** The lines of a run so far. First the INTR exits it kept, at most
 * StockFexitRecords, one line each:
 *   HV:FEXIT:N=<exit>:RIP=<guest RIP>:D=<armed deadline, board ns>
 *   :LATE=<ns past it>:EARLY=<ns before it>
 * (D, LATE and EARLY are 0 when nothing was armed, the vector taken was not
 * the timer's, or the run stopped at this exit). Then as many of the exits
 * stock_fexit_same_rip() counted, which are no errors by themselves:
 *   HV:FEXIT:SAMERIP=<number>:EVENT=<EVENTINJ>:RIP=<guest RIP>
 * Then
 *   HV:FEXIT:TOTAL:EXITS=<INTR exits>:ARMS=<initial counts written>
 *   :EARLY=<interrupts before their deadline>:STALE=<with nothing armed>
 *   :MAXLATE=<largest lateness at the clock sample of any exit, ns>
 *   :LOCKWAIT=<longest wait of an INTR exit for the board lock, ns>
 *   :SAMERIP=<how many stock_fexit_same_rip() counted>
 *   :LOST=<timer interrupts that never came>:WAITS=<how often the board
 *   waited to find out, stock_fexit_lost()>
 *   :EARLYMAX=<the most an interrupt came before its deadline since the last
 *   snapshot, ns>:OVER=<counts written after the armed deadline had passed and
 *   before its interrupt was taken>:TAKEN=<interrupts of a count taken before
 *   it was replaced or stopped, no exits>:KICKS=<exits 61h>:HLT=<exits 78h>
 *   :TIME=<board time, ns>
 * They can come more than once in a run (stock_fexit_snapshot): the last
 * HV:FEXIT:TOTAL is the one that counts, and two of them give a rate. On a
 * board with several vCPUs each has its own lines, with :VCPU=<k> at the end.
 * @param now_ns the board's time, 0 if its clock was never started. */
static void stock_fexit_lines(const StockFexit *s, UINT64 now_ns)
{
    for (UINT64 i=0;i<s->exits && i<StockFexitRecords;++i) {
        const StockFexitRecord *r=&s->first[i];
        stock_fexit_kv("HV:FEXIT:N=",i+1); stock_fexit_kv(":RIP=",r->rip); stock_fexit_kv(":D=",r->hit.deadline);
        stock_fexit_kv(":LATE=",r->hit.late); stock_fexit_kv(":EARLY=",r->hit.early); stock_fexit_eol(s);
    }
    for (UINT64 i=0;i<s->samerip && i<StockFexitRecords;++i) {
        stock_fexit_kv("HV:FEXIT:SAMERIP=",i+1); stock_fexit_kv(":EVENT=",s->same[i].event);
        stock_fexit_kv(":RIP=",s->same[i].rip); stock_fexit_eol(s);
    }
    stock_fexit_kv("HV:FEXIT:TOTAL:EXITS=",s->exits); stock_fexit_kv(":ARMS=",s->arms);
    stock_fexit_kv(":EARLY=",s->early); stock_fexit_kv(":STALE=",s->stale);
    stock_fexit_kv(":MAXLATE=",s->maxlate); stock_fexit_kv(":LOCKWAIT=",s->lockwait); stock_fexit_kv(":SAMERIP=",s->samerip);
    stock_fexit_kv(":LOST=",s->lost); stock_fexit_kv(":WAITS=",s->waits);
    stock_fexit_kv(":EARLYMAX=",s->earlymax); stock_fexit_kv(":OVER=",s->over); stock_fexit_kv(":TAKEN=",s->taken);
    stock_fexit_kv(":KICKS=",s->kicks); stock_fexit_kv(":HLT=",s->hlts);
    stock_fexit_kv(":TIME=",now_ns); stock_fexit_eol(s);
}
#endif

#if STOCK_HOLD_LINES
/** Parts of the hold in progress, TSC ticks: disk commands (stock_disk_rw) and
 * the copy of the guest's picture (stock_scanout). Neither is handed the board,
 * so they are here. Written by the holder of the board lock. */
static UINT64 stock_hold_disk, stock_hold_picture;

/** A hold of the board lock begins, or begins again behind lines that were
 * printed in it: the serial port is not what is looked for. */
static void stock_hold_restart(StockBoard *board)
{
    stock_hold_disk=stock_hold_picture=0;
    board->hold_from=__rdtsc();
}
/** The processor of vCPU `v` has just taken the lock. */
static void stock_hold_begin(StockBoard *board, StockVcpu *v)
{
    board->holder=v;
    stock_hold_restart(board);
    if (!board->hold_epoch) board->hold_epoch=board->hold_from;
}
/** The holder is about to give the lock up: keep this hold if it is its
 * processor's longest. A processor that did not run for a while in between has
 * held the lock for that time too. */
static void stock_hold_end(StockBoard *board)
{
    StockVcpu *v=board->holder;
    const UINT64 tsc=__rdtsc()-board->hold_from;
    if (tsc<=v->hold.tsc) return;
    v->hold.tsc=tsc; v->hold.disk=stock_hold_disk; v->hold.picture=stock_hold_picture;
    v->hold.exitcode=v->run.entries ? v->run.exitcode : ~0ull; v->hold.rip=v->run.rip;
}
/** One line before the vCPU's lines of a snapshot (stock_fexit_snapshot), none
 * at the end of a run:
 *   HV:FEXIT:HOLD:TSC=<longest hold of the board lock since the last such line>
 *   :DISK=<of it, in disk commands>:PICTURE=<of it, copying the guest's
 *   picture>:EXIT=<EXITCODE of the exit it followed>:RIP=<guest RIP at it>
 *   :SINCE=<TSC ticks since the board started>
 * All times are ticks of the host's TSC. The first three are differences on the
 * holder's own processor. SINCE subtracts the reading of the processor that
 * took the lock first from one of the processor that prints, so the rate, SINCE
 * over TIME of the HV:FEXIT:TOTAL behind it, is right only as far as their TSCs
 * agree; nothing here checks that. The record starts again: a long hold of the
 * firmware phase would otherwise hide those of an operating system. */
static void stock_hold_line(const StockBoard *board, StockVcpu *v, const StockFexit *s)
{
    stock_fexit_kv("HV:FEXIT:HOLD:TSC=",v->hold.tsc); stock_fexit_kv(":DISK=",v->hold.disk);
    stock_fexit_kv(":PICTURE=",v->hold.picture); stock_fexit_kv(":EXIT=",v->hold.exitcode); stock_fexit_kv(":RIP=",v->hold.rip);
    stock_fexit_kv(":SINCE=",__rdtsc()-board->hold_epoch); stock_fexit_eol(s);
    v->hold.tsc=0;
}
#endif

/** Lines were printed under the board lock since the reference counter read
 * `from`. Every other vCPU that wants the lock waits for the serial port too,
 * so the time is kept out of the lateness of each, and out of the hold. */
static void stock_fexit_print_done(StockBoard *board, StockFexit *s, UINT64 from)
{
#if STOCK_HOLD_LINES
    stock_hold_restart(board);
#endif
    const UINT64 epoch=board->clock.epoch, to=(s->ops->clock(s->ops->context)-epoch)*100u;
#if HV_STOCK_SMP >= 2
    if (board->smp) {
        for (uint32_t k=0;k<board->smp->count;++k) stock_fexit_printed(&board->smp->cpu[k]->fexit,(from-epoch)*100u,to);
        return;
    }
#endif
    stock_fexit_printed(s,(from-epoch)*100u,to);
}

#if HV_DBG_COUNTERS && HV_WIRE /* asked for by the retire of a wire session */
/** The lines of a run that goes on, because its end may never print them: a
 * machine that is reset or powered off from outside returns from nothing.
 * At most StockFexitSnapshots times in a run, whichever vCPU asks. The guest
 * waits for the serial port meanwhile; that time is kept out of its lateness.
 * Board lock held: what the lines show of another processor's record is
 * written under it. Each vCPU's lines get the whole bound of the lock's
 * waiters. EARLYMAX starts again behind them: the firmware's timer of 10 ms
 * would otherwise hide what an operating system's faster one does. */
static void stock_fexit_snapshot(StockBoard *board, StockFexit *s)
{
    unsigned *taken=&s->snapshots;
#if HV_STOCK_SMP >= 2
    if (board->smp) taken=&board->smp->cpu[0]->fexit.snapshots;
#endif
    if (!s->installed || *taken>=StockFexitSnapshots) return;
    ++*taken;
    const UINT64 from=s->ops->clock(s->ops->context), now_ns=(from-board->clock.epoch)*100u;
#if HV_STOCK_SMP >= 2
    if (board->smp) for (uint32_t k=0;k<board->smp->count;++k) {
        StockFexit *each=&board->smp->cpu[k]->fexit;
        stock_hold_line(board,board->smp->vcpu[k],each);
        stock_fexit_lines(each,now_ns);
        each->earlymax=0;
        stock_board_lock_step(&board->lock);
    } else
#endif
    {
        if (board->holder) stock_hold_line(board,board->holder,s);
        stock_fexit_lines(s,now_ns); s->earlymax=0;
    }
    stock_fexit_print_done(board,s,from);
}
#endif

/** An exit that stock_fexit_unreturned() names, printed at once, because a
 * guest that lost the event may hang and never bring the lines of the run:
 *   HV:FEXIT:SAMERIP:NOW=<1 or 2>:EVENT=<EVENTINJ>:RIP=<guest RIP>
 * At most StockFexitNows times in a run. It ends nothing and injects nothing.
 * Call it before the exit's clock sample: the time of the print is kept out
 * of the lateness, as in stock_fexit_snapshot(). */
static void stock_fexit_now(StockBoard *board, StockFexit *s, UINT64 event, UINT64 rip)
{
    if (s->nows>=StockFexitNows) return;
    const UINT64 from=s->ops->clock(s->ops->context);
    stock_fexit_kv("HV:FEXIT:SAMERIP:NOW=",++s->nows); stock_fexit_kv(":EVENT=",event);
    stock_fexit_kv(":RIP=",rip); stock_fexit_eol(s);
    stock_fexit_print_done(board,s,from);
}

/** An exit at which stock_fexit_lost() has just counted a timer interrupt that
 * never came, printed at once, because the run may end without its lines:
 *   HV:FEXIT:LOST:NOW=<1 or 2>:D=<armed deadline, board ns>:T=<board time of
 *   the exit, ns>:EXIT=<EXITCODE>:RIP=<guest RIP>
 * At most StockFexitNows times in a run, all vCPUs together, as the waits that
 * found them: each stands still with the board lock held. It ends nothing. The
 * time of the print is kept out of the lateness, as in
 * stock_fexit_snapshot(). */
static void stock_fexit_lost_now(StockBoard *board, StockFexit *s, UINT64 deadline, UINT64 now_ns, UINT64 exitcode, UINT64 rip)
{
#if HV_STOCK_SMP >= 2
    if (board->smp) for (uint32_t k=0;k<board->smp->count;++k)
        if (&board->smp->cpu[k]->fexit!=s) ++board->smp->cpu[k]->fexit.lost_others;
#endif
    if (s->lost+s->lost_others>StockFexitNows) return;
    const UINT64 from=s->ops->clock(s->ops->context);
    stock_fexit_kv("HV:FEXIT:LOST:NOW=",s->lost+s->lost_others); stock_fexit_kv(":D=",deadline); stock_fexit_kv(":T=",now_ns);
    stock_fexit_kv(":EXIT=",exitcode); stock_fexit_kv(":RIP=",rip); stock_fexit_eol(s);
    stock_fexit_print_done(board,s,from);
}

/** Make the running count match `due_ns` (stock_fexit_arm), and first take the
 * interrupt that the count it replaces has left behind (stock_fexit_left_over).
 * The guest's edge is not raised here: a clock sample has done that. It ended
 * no run of the guest, so it is no INTR exit and not counted as one, and it was
 * found requested, so it is no lost one. When the window finds nothing, the
 * request ends a later run as before.
 * GIF = 0, RFLAGS.IF = 0. The window opens with the board lock held, unlike
 * that of an exit 60h: only here is it known that the deadline has moved.
 * @return NULL, or the stop name of what else the window took, as at an exit
 * 60h. */
static const char *stock_fexit_replace(StockBoard *board, StockCpu *cpu, UINT64 due_ns)
{
    StockFexit *s=&cpu->fexit;
    if (stock_fexit_left_over(s,due_ns,stock_elapsed_ns(board))) {
#if HV_STOCK_SMP >= 2
        int64_t nmis=0;
        const StockFexitTook took=stock_fexit_take(s,board->smp ? &nmis : 0);
        if (board->smp) { /* a kick that came meanwhile; its request bits are still posted */
            cpu->kick.taken+=nmis;
            const char *kick_stop=stock_kick_stop_name(stock_kick_check(&cpu->kick));
            if (kick_stop) return kick_stop;
        }
#else
        const StockFexitTook took=stock_fexit_take(s,0);
#endif
        if (took!=StockFexitTookNothing) {
            const char *stop=stock_fexit_took_stop(took);
            if (stop) { stock_fexit_stray(s); return stop; }
            s->armed=0;
#if HV_DBG_COUNTERS
            s->taken+=took==StockFexitTookTimer;
#endif
        }
    }
    stock_fexit_arm(s,due_ns,board->clock.epoch);
    return 0;
}

/** The end of a run that stock_fexit_start() accepted: with HV_DBG_COUNTERS its
 * lines, and the teardown. Nothing for a run that was not started. GIF = 0,
 * RFLAGS.IF = 0.
 * Every stop that stock_run_vcpu() returns gets here. These ends do not, and
 * leave only the snapshots printed before them: fail() inside a run
 * (OBSERVATION LIMIT), a fault or a gate that halts L1, a guest that never
 * exits again, and a machine that is reset or powered off from outside. */
static void stock_fexit_end(StockFexit *s, UINT64 epoch) /* epoch 0: the board refused before its clock started */
{
    if (!s->installed) return;
    /* the run stopped at an INTR exit before that one was accounted for */
    if (s->left) stock_fexit_count_exit(s,s->left_rip,(StockFexitHit){0,0,0});
#if HV_DBG_COUNTERS
    stock_fexit_lines(s,epoch ? (s->ops->clock(s->ops->context)-epoch)*100u : 0);
#else
    (void)epoch;
#endif
    stock_fexit_teardown(s);
}

/** The processor's own local APIC: the xAPIC register page, or null in
 * x2APIC mode, where the registers are MSRs 800h + offset/16 (APM vol. 2
 * §16.11.1, physical p. 1151). Registers are accessed as naturally aligned
 * doublewords (p. 1125). */
typedef struct { volatile UINT32 *mmio; } StockFexitApic;
static StockFexitApic stock_fexit_apic;
static uint32_t stock_fexit_read(void *context, unsigned offset)
{
    const StockFexitApic *a=context;
    return a->mmio ? a->mmio[offset/4] : (UINT32)__readmsr(0x800u+(offset>>4));
}
static void stock_fexit_write(void *context, unsigned offset, uint32_t value)
{
    const StockFexitApic *a=context;
    if (a->mmio) a->mmio[offset/4]=value;
    else __writemsr(0x800u+(offset>>4),value);
}
static uint64_t stock_fexit_clock(void *context) { (void)context; return stock_clock_read(); }
static uint8_t stock_fexit_in8(void *context, uint16_t port) { (void)context; return __inbyte(port); }
static void stock_fexit_out8(void *context, uint16_t port, uint8_t value) { (void)context; __outbyte(port,value); }
static uint64_t stock_fexit_vm_cr_read(void *context) { (void)context; return __readmsr(MSR_VM_CR); }
static void stock_fexit_vm_cr_write(void *context, uint64_t value) { (void)context; __writemsr(MSR_VM_CR,value); }
static void stock_fexit_window(void *context, StockFexitCounts *counts) { (void)context; StockDlWindow(counts); }
#if HV_DBG_BOOT
static void stock_fexit_mark(void *context, const char *line) { (void)context; stock_uart(line); }
#endif
static const StockFexitOps stock_fexit_host_ops={
    &stock_fexit_apic, stock_fexit_read, stock_fexit_write, stock_fexit_clock, stock_fexit_in8, stock_fexit_out8,
    stock_fexit_vm_cr_read, stock_fexit_vm_cr_write, stock_fexit_window,
#if HV_DBG_BOOT
    stock_fexit_mark
#endif
};

/** Table reader of stock_fexit_apic_mode: L1 reads a paging-structure page
 * through its own identity mapping, as stock_smp.h does. */
static uint64_t stock_fexit_table_read(void *context, uint64_t table_pa, unsigned index)
{
    (void)context;
    return ((const volatile UINT64 *)(UINTN)table_pa)[index];
}

/** The IDT of the calling processor (SIDT). */
static UINT8 *stock_fexit_idt(void)
{
    UINT8 idtr[10]; UINT64 idt=0;
    __sidt(idtr);
    __movsb((UINT8 *)&idt,idtr+2,sizeof(idt)); /* the base behind the 16-bit limit */
    return (UINT8 *)(UINTN)idt;
}

/** Start the forced exit on the first processor: find its APIC mode and
 * L1's IDT, then stock_fexit_start. Preconditions: L1 on its private
 * IDT and page tables, GIF = 0, RFLAGS.IF = 0, the reference counter
 * present. Takes tens of milliseconds (the rate measurement).
 * @return NULL, or the stop name. */
static const char *stock_fexit_host_start(StockFexit *s)
{
    int r[4]; __cpuid(r,(int)0x80000008u); /* EAX 7:0: physical address bits */
    int x2=0; uint64_t base=0;
    const char *stop=stock_fexit_apic_mode(__readmsr(STOCK_SMP_APIC_BASE_MSR),stock_fexit_table_read,NULL,
        __readcr3(),__readcr4(),__readmsr(MSR_EFER),
        stock_smp_host_table_limit((UINT32)r[0]&0xffu,STOCK_IDENTITY_LIMIT),&x2,&base);
    if (stop) return stop;
    stock_fexit_apic.mmio=x2 ? NULL : (volatile UINT32 *)(UINTN)base;
#if HV_STOCK_SMP >= 2
    if (!stock_smp.refusal) {
        /* The gates take vectors 2 and 30 over from stock_smp_first_gates(),
         * and later from every other processor's IDT. */
        StockDlNmiNext=(UINTN)StockNmiGate;
        StockDlFaultNext=(UINTN)StockApFault;
    }
#endif
    return stock_fexit_start(s,&stock_fexit_host_ops,stock_fexit_idt(),StockDlGateTargets,x2);
}

#if HV_STOCK_SMP >= 2
/** The same for a processor that is not the first: no 8259 and no serial
 * port. stock_fexit_apic is right for it, because stock_board_join_apic() has
 * found the first one's mode and base, and that address reaches the local APIC
 * of the processor that uses it (APM vol. 2 §16.1 and §16.3.2, physical
 * pp. 1122 and 1124). */
static const StockFexitOps stock_fexit_other_ops={
    &stock_fexit_apic, stock_fexit_read, stock_fexit_write, stock_fexit_clock, NULL, NULL,
    stock_fexit_vm_cr_read, stock_fexit_vm_cr_write, stock_fexit_window,
#if HV_DBG_BOOT
    NULL
#endif
};
/** A seam for the host tests: what a processor that is not the first uses. */
#ifndef STOCK_FEXIT_OTHER_OPS
#define STOCK_FEXIT_OTHER_OPS (&stock_fexit_other_ops)
#define STOCK_FEXIT_OTHER_IDT stock_fexit_idt()
#endif
/** Start the forced exit on a processor that is not the first, on its own IDT,
 * GIF = 0, RFLAGS.IF = 0, before its first pass through the run loop. Prints
 * nothing: the first processor prints from the record.
 * @return NULL, or the stop name; stock_fexit_retire() ends either. */
static const char *stock_fexit_other_start(StockFexit *s)
{
    const char *stop=stock_fexit_setup(s,STOCK_FEXIT_OTHER_OPS,STOCK_FEXIT_OTHER_IDT,StockDlGateTargets);
    s->refused=stop!=NULL;
    return stop;
}
#endif
#endif

#ifdef HV_OUTER_NVME
/** A Flush of the drive. With HV_DBG_COUNTERS it is counted and timed, when
 * one is sent (onvme_has_cache):
 *   HV:NVME:FLUSH:N=<flushes so far>:US=<longest so far, microseconds>
 * is printed when N is a power of two or the longest has at least doubled
 * since the last line, so a run prints fewer than 100. The caller holds the
 * board lock for all of that time. */
static BOOLEAN stock_disk_flush(void)
{
#if HV_DBG_COUNTERS
    static UINT64 count, longest, printed;
    if (!onvme_has_cache() || !onvme_clock) return onvme_flush(NULL);
#if STOCK_HOLD_LINES
    const UINT64 from=__rdtsc();
#endif
    const UINT64 first=onvme_clock();
    const BOOLEAN done=onvme_flush(NULL);
    const UINT64 now=onvme_clock(), ticks=now>first?now-first:0;
#if STOCK_HOLD_LINES
    stock_hold_disk+=__rdtsc()-from; /* without the line below */
#endif
    if (ticks>longest) longest=ticks;
    ++count;
    if (!(count&(count-1)) || longest>=2*printed+20) { /* 20 ticks: 2 us, so that 0 can double */
        printed=longest;
        stock_uart("HV:NVME:FLUSH:N="); stock_uart_hex(count);
        stock_uart(":US="); stock_uart_hex(longest/10); stock_uart("\r\n");
    }
    return done;
#else
    return onvme_flush(NULL);
#endif
}
/** The board's block callback (stock_ahci.h: StockDiskRw) over onvme_buf_rw
 * and onvme_flush: a failure with the lost state set is StockDiskLost, a read
 * that the medium did not give back StockDiskUnread, any other one
 * StockDiskError. */
static StockDiskResult stock_disk_rw(StockDiskOp op, uint64_t lba, uint32_t sectors, uint8_t *buf)
{
    if (op==StockDiskHasCache) return onvme_has_cache() ? StockDiskOk : StockDiskError;
    if (op==StockDiskSize) { *(UINT64 *)buf=onvme_ready ? onvme_nsze : 0; return StockDiskOk; }
    UINT16 status=0;
    BOOLEAN done;
    if (op==StockDiskFlush) done=stock_disk_flush();
    else {
#if STOCK_HOLD_LINES
        const UINT64 from=__rdtsc();
#endif
        done=onvme_buf_rw(op==StockDiskWrite,lba,sectors,buf,&status);
#if STOCK_HOLD_LINES
        stock_hold_disk+=__rdtsc()-from;
#endif
    }
    if (done) return StockDiskOk;
    if (onvme_lost) return StockDiskLost;
    return op==StockDiskRead && (status&0x7ffu)==ONVME_UNRECOVERED_READ ? StockDiskUnread : StockDiskError;
}
#if HV_STOCK_SMP >= 2
/** The lock of the board whose guest uses the disk: what stock_board_cold()
 * set together with the callback below. */
static StockBoardLock *stock_disk_lock;
/** The block callback of a board with several processors, called with the board
 * lock held. The AHCI model calls it once per 64 KiB of a request and once per
 * flush; each call is at most one disk command. A command that ended, well or
 * not, is a step of the hold (stock_board_lock_step()); a lost one is not, and
 * neither are StockDiskHasCache and StockDiskSize, which send none. */
static StockDiskResult stock_disk_rw_step(StockDiskOp op, uint64_t lba, uint32_t sectors, uint8_t *buf)
{
    const StockDiskResult result=stock_disk_rw(op,lba,sectors,buf);
    if (result!=StockDiskLost && op!=StockDiskHasCache && op!=StockDiskSize) stock_board_lock_step(stock_disk_lock);
    return result;
}
#endif
#endif

/** The last field of a line that describes one vCPU's exit: `:V=<vCPU>` on a
 * board with several vCPUs, nothing with one. For the lines of this file; goes
 * before the line's CR LF. */
#if HV_STOCK_SMP >= 2
static void stock_uart_vcpu(const StockBoard *board, const StockVcpu *v)
{
    if (board->smp) { stock_uart(":V="); stock_uart_hex(v->index); }
}
#define STOCK_LINE_VCPU(board,v) stock_uart_vcpu((board),(v))
#else
#define STOCK_LINE_VCPU(board,v) /* no expression: ((void)0) reorders the constants of some images */
#endif

#ifdef HV_OUTER_NVME
/** The fields of one serial line for a record of outer_nvme.h, up to N;
 * @p head ends in "W=". */
static void stock_disk_line(const char *head, const OnvmeIoRecord *r)
{
    stock_uart(head); stock_uart(r->write?"1":"0");
    stock_uart(":LBA="); stock_uart_hex(r->lba);
    stock_uart(":N="); stock_uart_hex(r->sectors);
}
/** What a refused drive said of itself, before the stop DISK SIZE ZERO or DISK
 * SECTOR SIZE; never switched off, 16 hexadecimal digits each:
 *   HV:NVME:FORMAT:NSZE=<sectors>:NLBAF=<formats less 1>:FLBAS=<format in use>:LBAF=<its dword> */
static void stock_disk_refused_line(void)
{
    stock_uart("HV:NVME:FORMAT:NSZE="); stock_uart_hex(onvme_nsze);
    stock_uart(":NLBAF="); stock_uart_hex(onvme_nlbaf);
    stock_uart(":FLBAS="); stock_uart_hex(onvme_flbas);
    stock_uart(":LBAF="); stock_uart_hex(onvme_lbaf); stock_uart("\r\n");
}
/** Print what the disk backend recorded; none of the lines is ever switched off.
 *   HV:NVME:SLOW:W=<0|1>:LBA=<hex>:N=<hex>:MS=<hex>  a command that
 *   completed after 1 s or longer, the first four of a run;
 *   HV:NVME:ERROR:W=<0|1>:LBA=<hex>:N=<hex>:ST=<hex>  a read or write that the
 *   drive ended with an error status, the first four of a run;
 *   HV:NVME:FLUSHERROR:ST=<hex>  a Flush that ended so, the first four;
 *   HV:NVME:LOST:W=<0|1>:LBA=<hex>:N=<hex>:MS=<hex>  a command whose
 *   completion was not seen.
 * W=1 is a write; LBA, N (sectors), MS (milliseconds) and ST (the completion's
 * status field without the phase bit) are 16 hexadecimal digits each. On a
 * board with several vCPUs the two error lines end with the vCPU whose exit
 * ran the command. An error is no stop: the guest is told of it. A request the
 * board refuses itself prints nothing here.
 * @param v the vCPU of this exit; not read before the board has several.
 * @return "DISK TIMEOUT" when a command was lost: the run ends and the guest
 *         does not execute again, so it never sees that command finish or
 *         fail. NULL otherwise. */
static const char *stock_disk_report(const StockBoard *board, const StockVcpu *v)
{
    static UINT32 printed, errors, flush_errors;
    (void)board; (void)v;
    while (printed<onvme_slow_count) {
        const OnvmeIoRecord *r=&onvme_slow_io[printed++];
        stock_disk_line("HV:NVME:SLOW:W=",r); stock_uart(":MS="); stock_uart_hex(r->ms); stock_uart("\r\n");
    }
    while (errors<onvme_error_count) {
        const OnvmeIoRecord *r=&onvme_error_io[errors++];
        stock_disk_line("HV:NVME:ERROR:W=",r); stock_uart(":ST="); stock_uart_hex(r->status);
        STOCK_LINE_VCPU(board,v); stock_uart("\r\n");
    }
    while (flush_errors<onvme_flush_error_count) {
        stock_uart("HV:NVME:FLUSHERROR:ST="); stock_uart_hex(onvme_flush_error[flush_errors++]);
        STOCK_LINE_VCPU(board,v); stock_uart("\r\n");
    }
    if (!onvme_lost) return NULL;
    stock_disk_line("HV:NVME:LOST:W=",&onvme_lost_io); stock_uart(":MS="); stock_uart_hex(onvme_lost_io.ms); stock_uart("\r\n");
    return "DISK TIMEOUT";
}
#endif

#if HV_STOCK_SMP >= 2
static const char *stock_board_world_stop(StockBoard *board, uint32_t self);
static void stock_board_world_release(StockBoard *board, const StockVcpu *v);

/** The beginning of the line for an execute page that one vCPU was admitted to
 * twice in a row, or NULL when none is due. With one vCPU it is HV:REPEXE, which
 * the result tools take for a stop. With several another vCPU may have written
 * the page in between; the repeat that is none of that ends in a stop of
 * stock_npf_gate(), and these are diagnostic lines:
 *  - HV:NPT:LOOP, in every image, once per vCPU and boot, when the page has
 *    come back 1000 times. stock_npf_gate() compares a fault with the last one
 *    only, so it does not see two faults that undo each other's answer: an
 *    instruction in a loaded image that runs into the page it writes loses
 *    execute to its write (stock_dxe_write_page()) and write to its fetch
 *    (stock_dxe_rebuild_window()). The run goes on, because the count does not
 *    say whether the guest got on in between, and with several vCPUs one that
 *    writes the page and one that executes it reach it legally. A page outside
 *    a loaded image keeps both rights after its first write
 *    (stock_lazy_write_page()), until its block is rebuilt. A fetch that
 *    stock_apstart_page() serves, before the first 64-bit code of a started
 *    vCPU, is not counted;
 *  - HV:NPT:AGAIN:EXEC, with HV_DBG_NPT, for the first repeats of the boot.
 * Lock held; sets v->loop_told with the first of the two. */
static const char *stock_repexe_head(const StockBoard *board, StockVcpu *v)
{
    if (!board->smp) return v->rep<=5 || v->rep==100 || v->rep==1000 ? "HV:REPEXE:P=" : NULL;
    if (v->rep==1000 && !v->loop_told) { v->loop_told=1; return "HV:NPT:LOOP:P="; }
#if HV_DBG_NPT
    if (stock_npf_again_due()) return "HV:NPT:AGAIN:EXEC:P=";
#endif
    return NULL;
}

/** Whether a device access that stock_mmio_mov_exit() refused is resumed, on a
 * board with several vCPUs, because the guest's page tables do not lead to the
 * reported address (StockMmioLast.stage 4 and 5). The processor walked them
 * before the exit and the board after it; another vCPU can have changed them in
 * between. The refusal comes before the device is asked, so nothing has
 * happened yet: the flush makes the processor walk the tables as they are now,
 * and it reports the access again or raises the guest's own #PF.
 *
 * Once: the same access at the next exit with the same result of the walk ends
 * the run as with one vCPU. Another result shows that the tables changed again,
 * and any other exit in between, a kick included, begins anew. Stage 4 is also
 * a misaligned operand, which stops one exit later than with one vCPU. Lock
 * held; writes the flush request and v->rewalk only. */
static BOOLEAN stock_mmio_rewalk(UINT8 *vmcb, const StockBoard *board, StockVcpu *v)
{
    if (!board->smp || (v->mmio.stage!=4 && v->mmio.stage!=5)) return FALSE;
    const StockMmioRewalk now={v->run.entries,FIELD(UINT64,Info2),FIELD(UINT64,Info1),FIELD(UINT64,Rip),v->mmio.va,v->mmio.wgpa};
    const StockMmioRewalk *was=&v->rewalk;
    if (was->at+1==now.at && was->gpa==now.gpa && was->info==now.info && was->rip==now.rip && was->va==now.va &&
        was->wgpa==now.wgpa) return FALSE;
    v->rewalk=now;
    stock_npt_flush(vmcb);
#if HV_DBG_NPT
    if (stock_npf_again_due()) {
        stock_uart("HV:NPT:AGAIN:WALK:GPA="); stock_uart_hex(now.gpa); stock_uart(":RIP="); stock_uart_hex(now.rip);
        stock_uart(":VA="); stock_uart_hex(now.va); stock_uart(":WGPA="); stock_uart_hex(now.wgpa);
        STOCK_LINE_VCPU(board,v); stock_uart("\r\n");
    }
#endif
    return TRUE;
}

#include "stock_apstart.h"
#ifdef HV_SMP_FIXTURE
_Static_assert(SF_LEAD_PAGES==STOCK_APSTART_PAGES && SF_AFTER_PEI==W01PeiFvGpa+W01PeiFvBytes && SF_AFTER_HOLE==Q35_PC_HOLE_END,
               "apstart-pages asks for one page more than the limit, apstart-high for the page after the PEI volume, "
               "apstart-real for the one after the legacy hole");
#endif

/** Whether this nested page fault is a disk command of the guest while
 * stock_firmware_phase() lasts: its store to the command register of the disk
 * controller. The board copies the data of a command itself, so no store of it
 * faults and no owner below would see an image change or a start page keep its
 * right to execute.
 *
 * The pinned firmware gives none: its PEI volume has no disk driver (edk2
 * 556dcfb4, OvmfPkg/OvmfPkgX64.fdf, FV.PEIFV), and it is the DXE phase that
 * gives the controller its address. The other registers move no data and stay
 * served. A store that names the register otherwise than by its own address in
 * EXITINFO2 is no command either: stock_mmio_mov_exit() takes the register from
 * there and compares it with the operand. Reads only. */
static BOOLEAN stock_disk_command_early(UINT8 *vmcb, const StockBoard *board)
{
    const Q35PciConfig *pci=&board->ports.pci;
    return (FIELD(UINT64,Info1)&2) && pci->ahci_bar && (pci->ahci_cmd&2u) &&
           FIELD(UINT64,Info2)==(pci->ahci_bar&~0xfffull)+AHCI_PXCI && stock_firmware_phase(board->arena);
}
#endif

/* Never interpret a guest-supplied address as a host pointer, or a generic
 * NPF as a code fault. A final fetch can report a page-granular GPA. Resolve
 * the current guest RIP separately before consulting the pinned page set. */
static const char *stock_page_exit(UINT8 *vmcb, StockVcpu *v, StockBoard *board, UINT64 *frame)
{
    StockArena *const arena=board->arena;
    { BOOLEAN done; const char *stop=stock_npf_gate(vmcb,arena,&v->npf_retry,&done); if (done) return stop; } /* stock_npt_ownership.h */
#if HV_STOCK_SMP >= 2
    if (stock_disk_command_early(vmcb,board)) return "DISK COMMAND BEFORE DXE CORE";
#endif
    if (stock_mmio_mov_exit(vmcb,arena,&board->ports,&v->apic,frame,board->features,&v->mmio,&v->events)) {
#ifdef HV_OUTER_NVME
        return stock_disk_report(board,v); /* guest disk commands run inside this exit */
#else
        return NULL;
#endif
    }
#if HV_STOCK_SMP >= 2
    if (stock_mmio_rewalk(vmcb,board,v)) return NULL;
#endif
    if (stock_shadow_write_stop(vmcb,arena)) return "SEALED SHADOW WRITE";
#if HV_STOCK_SMP >= 2
    /* Each owner below may store to the one nested table: none of the other
     * vCPUs is in guest mode from here until stock_handle_npf() ends the change
     * (stock_npt_world.h). The faults that need no stop have returned above. */
    if (board->smp) { const char *world_stop=stock_board_world_stop(board,v->index); if (world_stop) return world_stop; }
#endif
    UINT64 info=FIELD(UINT64,Info1)&~4ull, fault=FIELD(UINT64,Info2);
#if HV_APSTART_OBSERVE
    if (info==((1ull<<32)|0x3) && !v->pre_long && stock_apstart_granted(fault))
        stock_apstart_step(v,"PEER-WRITE",fault,FIELD(UINT64,Info1));
#endif
    if (info==((1ull<<32)|0x3)) {
        /* Until the DXE core is admitted, stock_dxe_data_copy_write() is not
         * asked: it enters an image it finds in memory in the registry, and
         * nobody has compared that one. */
        if (stock_firmware_phase(arena) ? stock_lazy_long_profile(vmcb) && stock_firmware_store(vmcb,arena,&v->lazy)
                                        : stock_dxe_data_copy_write(vmcb,arena,&v->lazy)) return NULL;
        if (stock_lazy_write_page(vmcb,arena,&v->lazy)) return NULL;
    }
    if (info==((1ull<<32)|0x3) && stock_flash_noop_write(vmcb,arena,frame,board->features,&v->events)) return NULL;
    if (fault>=Q35_PC_HOLE_START && fault<Q35_PC_HOLE_END) {
        /* Late OS runtime may probe the legacy VGA/ROM hole. Back the page
         * with its private RAM frame (zero-filled by the board owner). */
        UINT64 page=fault&~0xfffull;
        UINT64 *hpt=w01_table(arena,W01PtRam);
        if (hpt && !(hpt[(page>>12)&511]&1)) {
            hpt[(page>>12)&511]=(stock_ram.backing_pa+page)|W01_NX|7ull;
            FIELD(UINT8,TlbControl)=1;
            return NULL;
        }
    }
    /* Until the DXE core is admitted. The firmware records the volume as boot
     * services data (edk2 556dcfb4, OvmfPkg/PlatformPei/Fv.c, without S3
     * support), which the operating system may use as free memory later (UEFI
     * 2.11 §7.4.6, physical p. 288): the lazy owners below serve it then. */
    if (!stock_pe_record(arena)->core &&
        fault>=W01PeiFvGpa && fault<W01PeiFvGpa+W01PeiFvBytes && FIELD(UINT64,Rip)<0x100000000ull) {
        const char *stop=stock_peifv_fault(vmcb,arena,stock_pei_exec_pins,sizeof(stock_pei_exec_pins)/sizeof(stock_pei_exec_pins[0]));
        if (!stop && !board->pei_fault) {
            board->pei_fault=fault;
            stock_observe("FV FAULT GPA",fault); stock_observe("FV FETCH RIP",FIELD(UINT64,Rip));
        }
        return stop;
    }
    if (info==((1ull<<32)|0x11) && stock_seal_shadow(vmcb,arena)) {
        const UINT64 *seal=w01_table(arena,StockShadowInfo);
        stock_observe("SHADOW BASE ",seal[0]); stock_observe("HOB GPA ",seal[1]); stock_observe("HOB BYTES ",seal[2]);
        stock_observe("MEM TOP ",seal[3]); stock_observe("FREE TOP ",seal[4]);
        return NULL;
    }
#if HV_STOCK_SMP >= 2
    /* A started vCPU before its first 64-bit code. Asked ahead of
     * stock_firmware_fetch(), which takes every fetch with EFER.LMA = 1: that bit
     * is set with paging, before the first 64-bit code (AMD APM vol. 2, 24593
     * Rev. 3.46, §14.6.1, physical p. 975), and a page this vCPU was granted
     * would stop there. No other owner below serves such a vCPU. */
    { const char *start_stop;
      if (stock_apstart_page(vmcb,arena,v,stock_image_pins,sizeof(stock_image_pins)/sizeof(stock_image_pins[0]),&start_stop)) return start_stop; }
#endif
    if (info==((1ull<<32)|0x11)) {
        BOOLEAN restored_fault=FALSE;
        if (!stock_dxe_restore_deferred(vmcb,arena,fault,&restored_fault)) return "DEFERRED RESTORE FAIL";
        if (restored_fault) return NULL;
    }
    if (info==((1ull<<32)|0x11)) {
        UINT64 ep=fault&~0xfffull;
        int handler=0;
        const char *early;
        if (stock_firmware_fetch(vmcb,arena,stock_image_pins,sizeof(stock_image_pins)/sizeof(stock_image_pins[0]),&early)) {
            if (early) return early;
            handler=1;
        }
        else if (stock_dxe_window_ok(ep&~0x1fffffull) && stock_activate_dxe(vmcb,arena)) handler=2;
        else {
            BOOLEAN ex=stock_lazy_exec_page(vmcb,arena,&v->lazy);
            if (ex) handler=3;
            else HV_LOG_NPT( if ((fault & ~0x1fffffull)==0x3a00000ull) {
                stock_uart("HV:LAZYFAIL:GPA="); stock_uart_hex(fault); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart(":CUR="); stock_uart_hex(v->lazy.dbg_cur); stock_uart(":NEW="); stock_uart_hex(v->lazy.dbg_new); stock_uart(":TI="); stock_uart_hex(v->lazy.dbg_ti); stock_uart(":PDE="); stock_uart_hex(v->lazy.dbg_pde); stock_uart(":ST="); stock_uart_hex(v->lazy.stage); STOCK_LINE_VCPU(board,v); stock_uart("\r\n");
            } );
        }
        if (handler) {
#if HV_APSTART_OBSERVE
            stock_apstart_observe_dxe_core(stock_pe_record(arena)->core);
#endif
            if (ep==v->last_ep) {
                ++v->rep;
#if HV_STOCK_SMP >= 2
                const char *const head=stock_repexe_head(board,v);
                if (head) {
                    stock_uart(head);
#else
                if (v->rep<=5 || v->rep==100 || v->rep==1000) {
                    stock_uart("HV:REPEXE:P=");
#endif
                    stock_uart_hex(ep); stock_uart(":H="); stock_uart_hex(handler);
                    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
                    stock_uart(":CUR="); stock_uart_hex(v->lazy.dbg_cur); stock_uart(":NEW="); stock_uart_hex(v->lazy.dbg_new);
                    stock_uart(":TI="); stock_uart_hex(v->lazy.dbg_ti); stock_uart(":PDE="); stock_uart_hex(v->lazy.dbg_pde);
                    stock_uart(":LW="); stock_uart_hex(v->lazy.write_last_page); STOCK_LINE_VCPU(board,v); stock_uart("\r\n");
                }
            } else { v->last_ep=ep; v->rep=0; }
            return NULL;
        }
    }
#if HV_APSTART_OBSERVE
    stock_apstart_observe_refused(v);
#endif
    stock_uart("HV:NPF:GPA="); stock_uart_hex(fault);
    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
    stock_uart(":INFO="); stock_uart_hex(info);
    if (frame) { stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0)); stock_uart(":RBX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,3)); stock_uart(":CR3="); stock_uart_hex(FIELD(UINT64,Cr3)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); stock_uart(":MST="); stock_uart_hex(v->mmio.stage); stock_uart(":MVA="); stock_uart_hex(v->mmio.va); stock_uart(":MWG="); stock_uart_hex(v->mmio.wgpa); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags)); stock_uart(":CS="); stock_uart_hex(FIELD(UINT16,Cs+2)); stock_uart(":EFER="); stock_uart_hex(FIELD(UINT64,GuestEfer)); stock_uart(":CR0="); stock_uart_hex(FIELD(UINT64,Cr0)); stock_uart(":CR4="); stock_uart_hex(FIELD(UINT64,Cr4)); stock_uart(":SH="); stock_uart_hex(FIELD(UINT64,0x68)); stock_uart(":DR7="); stock_uart_hex(FIELD(UINT64,Dr7)); }
    stock_uart(":LZ="); stock_uart_hex(v->lazy.stage); /* why the lazy execute owner refused; 0: it was not the one */
    stock_uart(":EI="); stock_uart_hex(FIELD(UINT64,0x88)); /* EXITINTINFO; bit 31: the fault interrupted a delivery */
    STOCK_LINE_VCPU(board,v);
    stock_uart("\r\n");
    return "NESTED PAGE FAULT";
}

/** Board serial transmit hook: one guest UART byte to the L1 serial log. */
static void stock_uart_tx(UINT8 c)
{
    char s[2]={(char)c,0};
    stock_uart(s);
}
/** Raise the RTC's interrupt, pin 8 of the I/O APIC. `apic` belongs to the
 * vCPU whose exit or wait this processor handles. */
static void stock_rtc_raise(StockPeiPorts *board, StockXapic *apic)
{
#if HV_STOCK_SMP >= 2
    if (board->interrupt) { board->interrupt(board->clock_context,apic,8); return; }
#endif
    const uint32_t lo=board->ioapic.redir[16];
    if (!(lo&0x10000u)) {
        const unsigned vec=lo&0xffu;
        if (vec>=16u) apic->irr[vec>>5]|=UINT32_C(1)<<(vec&31);
    }
}
/** Whether the periodic flag drives the RTC's IRQ pin: PF and PIE both set. */
static int stock_rtc_asserts(const Q35LowRam *ram)
{
    return (ram->cmos[Q35RtcC] & q35_rtc_b(ram) & Q35RtcPf) != 0;
}
/** The RTC's periodic beat at one sample of the board clock: the flag PF at
 * the selected rate whether or not PIE is set, the interrupt only with PIE
 * (MC146818A data sheet, physical pp. 15 and 16). Rate 0 stops the beat. */
static void stock_rtc_tick(StockPeiPorts *board, StockXapic *apic, uint64_t now_ns, uint64_t *next_ns)
{
    if (!board || !board->ram || !next_ns) return;
    uint8_t rb=(board->ram->cmos_written[0x0b]?board->ram->cmos[0x0b]:0x02u);
    uint8_t ra=(board->ram->cmos_written[0x0a]?board->ram->cmos[0x0a]:0x26u);
    unsigned rate=ra&0x0fu;
    if (rate<1u || rate>15u) { *next_ns=0; return; }
    /* 2^(16-rate) Hz, but 256 and 128 Hz for rates 1 and 2: MC146818A data
     * sheet, table 5, 32.768 kHz time base, physical p. 13. */
    if (rate<3u) rate+=7u;
    const uint64_t period=1000000000ull>>(16u-rate);
    /* Further away than one period: the guest has chosen a faster rate. */
    if (!*next_ns || *next_ns>now_ns+period) *next_ns=now_ns+period;
    if (now_ns>=*next_ns) {
        board->ram->cmos[Q35RtcC]|=Q35RtcPf; /* until the guest reads register C */
        *next_ns=now_ns+period;
        if (rb&0x40u) stock_rtc_raise(board,apic);
    }
}
/** Private state of one run of the exit loop, handed to every handler. */
typedef struct {
    StockBoard *board;      /* the board: devices, admitted constants, RTC edge */
    StockVcpu *vcpu;        /* the vCPU whose exit is dispatched */
    StockCpu *cpu;          /* the processor running it: its side of the clock, its forced exit */
#if HV_STOCK_SMP >= 2
    StockKickResult kick;   /* what step F made of the last exit (stock_kick_exited) */
#endif
#if HV_FORCED_EXIT
    StockFexitTook took;    /* what step F took at the last exit 60h (stock_fexit_take) */
#if HV_DBG_COUNTERS
    UINT64 took_at;         /* the reference counter behind it, for LOCKWAIT */
#endif
#endif
} StockExitCtx;

/** Log one named observation for the exit in the VMCB:
 * `HV:<marker>:EX=..:RIP=..:INFO1=..:RCX=..:RAX=..[shutdown dump]:K=<Table C-1 name>`,
 * with several vCPUs then `:V=<vCPU>`.
 * Reads guest registers and, for SHUTDOWN only, guest IDT/code/stack bytes
 * through the bounded data walk over the nested table of the control arena
 * `arena`. No guest state changes. */
static void stock_exit_mark(const char *marker, UINT8 *vmcb, StockArena *arena, UINT64 *frame
#if HV_STOCK_SMP >= 2
                            , const StockBoard *board, const StockVcpu *v
#endif
                            )
{
    UINT64 reason=FIELD(UINT64,ExitCode);
    const StockExitRow *row=stock_exit_find(reason);
    stock_uart("HV:"); stock_uart(marker);
    stock_uart(":EX="); stock_uart_hex(reason); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart(":INFO1="); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0));
    if (reason==0x7f) {
        stock_uart(":IDTB="); stock_uart_hex(FIELD(UINT64,0x488)); stock_uart(":IDTL="); stock_uart_hex(FIELD(UINT32,0x484));
        stock_uart(":CS="); stock_uart_hex(FIELD(UINT16,Cs)); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags));
        stock_uart(":CR0="); stock_uart_hex(FIELD(UINT64,Cr0)); stock_uart(":CR4="); stock_uart_hex(FIELD(UINT64,Cr4));
        StockDataWalk w; UINT64 pa0=0;
        stock_uart(":CR2="); stock_uart_hex(FIELD(UINT64,0x640));
        if (stock_data_walk(vmcb,arena,FIELD(UINT64,Rip),FALSE,&w) && q35_low_ram_span(&stock_ram,w.gpa,16,&pa0))
            stock_uart(":CODE="), stock_uart_hex(*(volatile UINT64 *)(UINTN)pa0), stock_uart("_"), stock_uart_hex(*(volatile UINT64 *)(UINTN)(pa0+8));
        {
            UINT64 idtb=FIELD(UINT64,0x488);
            static const UINT64 dbgvecs[3]={3,13,14};
            for (unsigned di=0; di<3; ++di) {
                UINT64 g=idtb+dbgvecs[di]*16;
                if (!stock_data_walk(vmcb,arena,g,FALSE,&w) || !q35_low_ram_span(&stock_ram,w.gpa,16,&pa0)) continue;
                const UINT8 *d=(const UINT8 *)(UINTN)pa0;
                UINT64 lo=*(const UINT64 *)d, hi=*(const UINT64 *)(d+8);
                UINT32 o=(UINT32)(lo&0xffffu)|((UINT32)((lo>>48)&0xffffu)<<16);
                UINT64 h=((UINT64)(UINT32)(hi&0xffffffffu)<<32)|o;
                stock_uart(":ID"); stock_uart_hex(dbgvecs[di]); stock_uart("="); stock_uart_hex(lo); stock_uart("_"); stock_uart_hex(hi);
                stock_uart(":H"); stock_uart_hex(dbgvecs[di]); stock_uart("="); stock_uart_hex(h);
            }
        }
        UINT64 rsp=*stock_cpu_gpr(vmcb,frame,4);
        if (stock_data_walk(vmcb,arena,rsp,FALSE,&w) && q35_low_ram_span(&stock_ram,w.gpa,8,&pa0))
            stock_uart(":STK="), stock_uart_hex(*(volatile UINT64 *)(UINTN)pa0);
    }
    stock_uart(":K="); stock_uart(row ? row->name : "UNLISTED");
    STOCK_LINE_VCPU(board,v);
    stock_uart("\r\n");
}

/* ---- Exit-kind handlers. Each owns one StockExitKind; see the table below.
 * `context` is the run's StockExitCtx. ---- */

/** NPF (400h): MMIO emulation, lazy/shadow NPT work or a named stop. The
 * faulting access restarts; nothing is retired here. */
static StockExitResult stock_handle_npf(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
#if HV_DBG_COUNTERS
    ++c->vcpu->run.npf;
#endif
    const char *stop=stock_page_exit(vmcb,c->vcpu,c->board,frame);
#if HV_STOCK_SMP >= 2
    if (!stop && c->board->smp) {
        /* After a stop the editor stays recorded and nothing is released: the
         * board stop is raised before the lock is given up. */
        if (c->board->smp->editor) stock_board_world_release(c->board,c->vcpu);
        /* The kick for a guest message or an AHCI interrupt of this exit could
         * not be sent (stock_board_message, stock_board_interrupt). */
        if (c->cpu->kick_blocked) stop="IPI PENDING";
    }
#endif
    return stop ? stock_exit_terminal(stop,0) : stock_exit_resume();
}

/** The outcome of a served port access: resume, or the stop of the reset, the
 * power-off or the sleep state that the write asked for. */
static StockExitResult stock_port_served(const StockPeiPorts *board)
{
    const char *stop=stock_power_stop(board->power);
    return stop ? stock_exit_terminal(stop,0) : stock_exit_resume();
}

/** IOIO (7Bh): stock_port_exit decodes EXITINFO1 and retires through
 * EXITINFO2 itself, so success is Resume, unless the write asked for a reset
 * or a power-off (stock_port_served). A refusal logs `HV:IOFAIL` with
 * the decoder's reason (`:WHY=`) and stops; it is never skipped. An access
 * that enables the RTC's periodic interrupt while its flag stands raises it at
 * once (MC146818A data sheet, physical p. 12). */
static StockExitResult stock_handle_ioio(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
    StockPeiPorts *board=&c->board->ports;
#if HV_DBG_COUNTERS
    ++c->vcpu->run.io;
#endif
    const int asserted=stock_rtc_asserts(board->ram);
#if HV_APSTART_OBSERVE
    /* A started vCPU before 64-bit mode is served too, at CPL 0. */
    const BOOLEAN served=stock_port_exit_as(vmcb,c->board->arena,board,frame,&c->vcpu->port,&c->vcpu->events,
                                            c->vcpu->pre_long && !FIELD(UINT8,0x4cb));
#else
    const BOOLEAN served=stock_port_exit(vmcb,c->board->arena,board,frame,&c->vcpu->port,&c->vcpu->events);
#endif
    if (served) {
        if (!asserted && stock_rtc_asserts(board->ram)) {
            stock_rtc_raise(board,&c->vcpu->apic);
#if HV_STOCK_SMP >= 2
            if (c->cpu->kick_blocked) return stock_exit_terminal("IPI PENDING",0);
#endif
        }
        return stock_port_served(board);
    }
    stock_uart("HV:IOFAIL="); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Rax)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Rip));
    stock_uart(":I2="); stock_uart_hex(FIELD(UINT64,Info2));
    stock_uart(":RCX="); stock_uart_hex(frame[1]); stock_uart(":RDX="); stock_uart_hex(frame[2]);
    stock_uart(":RDI="); stock_uart_hex(frame[5]); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags)); stock_uart(":ST="); stock_uart_hex(c->vcpu->port.fw_cfg.stage);
    stock_uart(":I1="); stock_uart_hex(FIELD(UINT64,Info1));
    stock_uart(":E="); stock_uart_hex(c->vcpu->port.fw_cfg.expected);
    stock_uart(":EX="); stock_uart_hex(FIELD(UINT64,ExitCode));
    stock_uart(":NCR="); stock_uart_hex(FIELD(UINT64,NestedCr3));
    stock_uart(":IT="); stock_uart_hex(board->item);
    stock_uart(":PLM="); stock_uart_hex(stock_completing_long_mode(vmcb)?1u:0u);
    if (c->vcpu->port.fw_cfg.stage==4) {
        UINT64 g=c->vcpu->port.fw_cfg.gpa, w=g&~0x1fffffull;
        UINT64 ti=stock_dxe_window_find(w);
        stock_uart(":G="); stock_uart_hex(g); stock_uart(":T="); stock_uart_hex(ti);
        stock_uart(":EX="); stock_uart_hex(stock_dxe_is_exec_any(g)?1u:0u);
        if (ti) stock_uart(":LEAF="), stock_uart_hex(w01_table(c->board->arena,ti)[(g>>12)&511]);
        stock_uart(":RWA="); stock_uart_hex(stock_ram_write_at(vmcb,c->board->arena,g)?1u:0u);
        stock_uart(":DXW="); stock_uart_hex(stock_dxe_ram_write_at(vmcb,c->board->arena,g)?1u:0u);
    }
    stock_uart(":WHY="); stock_uart(c->vcpu->port.refusal ? c->vcpu->port.refusal : "?");
    STOCK_LINE_VCPU(c->board,c->vcpu);
    stock_uart("\r\n");
    return stock_exit_terminal("IOIO REFUSED",0);
}

/** HLT (78h). SVM has no halted activity state: the halted vCPU is this
 * handler. It completes HLT itself (stock_event_insn_done; next RIP is nRIP
 * when that is 1..15 bytes ahead, else RIP+1: HLT is the one-byte opcode
 * F4h), which ends the interrupt shadow, then
 * polls the reference clock until the board xAPIC has a deliverable vector
 * or its timer deadline passes. The woken vector is not armed here: the
 * next stock_event_enter() arms it as V_IRQ, or requests the VINTR window
 * when the guest halted with IF = 0. A halt with no possible wake source
 * (no pending vector, no timer deadline, RTC periodic interrupt off) stops
 * with "GUEST HLT". A single-stepped HLT (RFLAGS.TF) stops with "HLT WITH
 * TF" before it retires: a #DB follows an instruction that completes
 * (AMD64 APM Vol. 2, physical p. 516), and the manual does not say whether
 * that is before or after the halt. Resume otherwise.
 * With more than one vCPU the handler only retires the HLT and marks the vCPU
 * halted: the loop waits, and there an IF of 0 keeps a vector from waking it
 * (stock_vcpu_wait.h). */
static StockExitResult stock_handle_hlt(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
    StockPeiPorts *board=&c->board->ports;
    (void)frame;
    UINT64 nr=FIELD(UINT64,NextRip), ip=FIELD(UINT64,Rip);
    if (FIELD(UINT64,Flags)&0x100u) return stock_exit_terminal("HLT WITH TF","UNH");
    (void)stock_event_insn_done(&c->vcpu->events,vmcb,(nr>ip && nr<=ip+15)?nr:ip+1,0); /* refuses only with TF */
#if HV_STOCK_SMP >= 2
    /* Step B of the next pass finds the vCPU halted and waits. */
    if (c->board->smp) { c->vcpu->halted=1; return stock_exit_resume(); }
#endif
#if HV_FORCED_EXIT
    /* The wait below stops the timer and looks for vectors only: an NMI that
     * is due would wait there without a bound. */
    if (stock_event_nmi_due(&c->vcpu->events,vmcb,&c->vcpu->apic)) return stock_exit_resume();
#endif
    uint64_t ns=stock_elapsed_ns(c->board);
    if (!stock_apic_advance(&c->vcpu->apic,ns)) return stock_exit_terminal("GUEST HLT",0);
    HV_LOG_EVENT(
        static unsigned hlt_log;
        if (hlt_log<8) {
            ++hlt_log;
            stock_uart("HV:HLT:RIP="); stock_uart_hex(ip); stock_uart(":IF="); stock_uart_hex((FIELD(UINT64,Flags)>>9)&1);
            stock_uart(":SH="); stock_uart_hex(FIELD(UINT64,0x68)&1); stock_uart(":V="); stock_uart_hex(stock_apic_pending(&c->vcpu->apic)); stock_uart("\r\n");
        }
    );
    unsigned v=stock_apic_pending(&c->vcpu->apic);
    if (!v) {
        uint64_t deadline=stock_apic_deadline(&c->vcpu->apic);
        uint8_t hrb=(board->ram->cmos_written[0x0b]?board->ram->cmos[0x0b]:0x02u);
        uint8_t hra=(board->ram->cmos_written[0x0a]?board->ram->cmos[0x0a]:0x26u);
        BOOLEAN rtc_on=((hrb&0x40u) && (hra&0x0fu)>=1u && (hra&0x0fu)<=15u);
        if (!deadline && !rtc_on) return stock_exit_terminal("GUEST HLT",0);
#if HV_FORCED_EXIT
        /* The poll below reads the clock itself. A count left running would
         * expire unheard here and end the next entry once for nothing. */
        { const char *stop=stock_fexit_replace(c->board,c->cpu,0); if (stop) return stock_exit_terminal(stop,"UNH"); }
#endif
        for (;;) {
            const char *clock_stop=stock_clock_sample(&c->board->clock,&c->cpu->clock);
            if (clock_stop) return stock_exit_terminal(clock_stop,0);
            ns=stock_clock_elapsed_ns(&c->board->clock);
            if (!stock_apic_advance(&c->vcpu->apic,ns)) return stock_exit_terminal("GUEST HLT",0);
            stock_rtc_tick(board,&c->vcpu->apic,ns,&c->board->rtc_next_ns);
            stock_ramfb_bind(board); stock_scanout(ns);
            v=stock_apic_pending(&c->vcpu->apic);
            if (v) break;
            if (deadline && ns>=deadline) break;
        }
    }
    return stock_exit_resume();
}

/** VINTR (64h) and IRET (74h): the two intercepts the guest event layer
 * requests per entry (stock_event.h). 64h: the guest reached an
 * interruptible boundary and the next stock_event_enter() delivers the
 * pending vector or NMI. 74h: NMI blocking ends once this IRET has retired.
 * Neither retires an instruction: Resume. An exit the event state did not
 * request stops under the event layer's name. */
static StockExitResult stock_handle_event(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
    const char *stop;
    (void)frame;
    if (!stock_event_exit(&c->vcpu->events,vmcb,FIELD(UINT64,ExitCode),&stop)) return stock_exit_terminal("EVENT EXIT WITHOUT OWNER","UNH");
    return stop ? stock_exit_terminal(stop,"UNH") : stock_exit_resume();
}

/** Exception intercept (40h + vector): with HV_DBG_EVENT, log the first
 * eight with the opcode byte at guest RIP and the stack word. The walks
 * are diagnostic only. Always re-inject through stock_exit_exception, except
 * that the #GP of an SVM instruction is #UD for a guest without SVM
 * (stock_svm_ud.h). The Inject verdict is completed
 * by the guest event layer, which combines it with an interrupted delivery
 * (EXITINTINFO) when there is one. */
static StockExitResult stock_handle_exception(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
#if HV_DBG_EVENT
    static unsigned gexc_log;
    unsigned vec=(unsigned)(FIELD(UINT64,ExitCode)-0x40);
    if (gexc_log<8) {
        unsigned op=0; UINT64 pa=0; StockDataWalk w; w.gpa=~0ull; /* a refused walk leaves it: no DRAM address */
        if (stock_data_walk(vmcb,c->board->arena,FIELD(UINT64,Rip),FALSE,&w) && q35_low_ram_span(&stock_ram,w.gpa,1,&pa)) op=*(volatile UINT8 *)(UINTN)pa;
        UINT64 rsp=FIELD(UINT64,Rsp), ret=0, pa2=0; StockDataWalk wr;
        if (stock_data_walk(vmcb,c->board->arena,rsp,FALSE,&wr) && q35_low_ram_span(&stock_ram,wr.gpa,8,&pa2)) ret=*(volatile UINT64 *)(UINTN)pa2;
        stock_uart("HV:EXC="); stock_uart_hex(vec); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart(":I1="); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":I2="); stock_uart_hex(FIELD(UINT64,Info2)); stock_uart(":OP="); stock_uart_hex(op); if (frame) { stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0)); stock_uart(":RBX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,3)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); }
        stock_uart(":RSP="); stock_uart_hex(rsp); stock_uart(":RET="); stock_uart_hex(ret);
        stock_uart(":CR3="); stock_uart_hex(FIELD(UINT64,Cr3)); stock_uart(":GPA="); stock_uart_hex(w.gpa); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags)); stock_uart(":DR6="); stock_uart_hex(FIELD(UINT64,Dr6)); stock_uart(":DR7="); stock_uart_hex(FIELD(UINT64,Dr7)); stock_uart(":EI="); stock_uart_hex(FIELD(UINT64,0x88)); stock_uart(":TPR="); stock_uart_hex(c->vcpu->apic.tpr);
        UINT64 pab=0;
        if (q35_low_ram_span(&stock_ram,w.gpa,16,&pab)) { stock_uart(":B="); stock_uart_hex(*(volatile UINT64 *)(UINTN)pab); stock_uart("_"); stock_uart_hex(*(volatile UINT64 *)(UINTN)(pab+8)); }
        STOCK_LINE_VCPU(c->board,c->vcpu); stock_uart("\r\n"); ++gexc_log;
    }
#else
    (void)frame;
#endif
    if (stock_svm_gp_is_ud(vmcb,c->vcpu,c->board->arena)) return stock_exit_svm_insn();
    return stock_exit_exception(vmcb);
}

/** CPUID (72h): leaf policy or, with HV_WIRE, diagnostic wire. Emits one
 * `HV:WIRE` receipt per consumed wire request, with the guest's CPL and CR3 so a CPL3 line
 * identifies an L2 user process (stock_hypercall.h). The number of receipts of
 * a run is limited (stock_wire_receipt); behind the last one of a kind stands
 *   HV:WIRE:LIMIT:ACCEPTED=<1 accepted, 0 refused requests>
 * and later requests of that kind are answered without a line.
 * Forced-exit image: an accepted session retire first prints the lines of the
 * run so far. Before the receipt, because a watcher of the serial port may
 * end the machine on it. */
static StockExitResult stock_handle_cpuid(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
#if HV_WIRE
    UINT64 wire_before=stock_wire_stats.wire_requests;
#endif
    StockExitResult r=stock_exit_cpuid(vmcb,frame,STOCK_XPROF_OF(c->vcpu),c->vcpu->index,c->board->ports.vcpus);
#if HV_WIRE
    if (stock_wire_stats.wire_requests!=wire_before) {
        const int accepted=*stock_cpu_gpr(vmcb,frame,10)==HV_WIRE_ACCEPTED;
#if HV_FORCED_EXIT && HV_DBG_COUNTERS
        if (stock_wire_stats.wire_last_rcx==stock_wire_pack(HV_WIRE_SLOT_SESSION,0,1) && accepted)
            stock_fexit_snapshot(c->board,&c->cpu->fexit);
#endif
        const StockWireReceipt receipt=stock_wire_receipt(&stock_wire_stats,accepted);
        if (receipt==StockWireQuiet) return r;
        stock_uart("HV:WIRE:RCX="); stock_uart_hex(stock_wire_stats.wire_last_rcx);
        stock_uart(":R10="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,10));
        stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0));
        stock_uart(":CPL="); stock_uart_hex(FIELD(UINT8,0x4cb));
        stock_uart(":CR3="); stock_uart_hex(FIELD(UINT64,Cr3));
        STOCK_LINE_VCPU(c->board,c->vcpu);
        stock_uart("\r\n");
        if (receipt==StockWirePrintLast) {
            stock_uart("HV:WIRE:LIMIT:ACCEPTED="); stock_uart_hex((UINT64)accepted);
            STOCK_LINE_VCPU(c->board,c->vcpu);
            stock_uart("\r\n");
        }
    }
#endif
    return r;
}

/** MSR (7Ch): the MSR contract, with the guest TSC base taken from the
 * loop's latest reference-clock sample (25 TSC ticks per 100 ns). With
 * HV_DBG_CPU, emits one `HV:MSR:SAME` line for each of the first accepted
 * same-value writes (stock_msr_trace_same), and for each of the first
 * StockMsrRefusedLimit pairs of MSR and direction that got #GP(0):
 *   HV:MSR:NEW:MSR=<msr>:OP=W:VALUE=<EDX:EAX>:RIP=<guest RIP>
 *   HV:MSR:NEW:MSR=<msr>:OP=R:RIP=<guest RIP>
 * A refused read has no value, as it changes no register. The first pair
 * without room gives `HV:MSR:NEW:FULL`, later ones nothing. */
static StockExitResult stock_handle_msr(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
#if HV_DBG_CPU
    const UINT64 same_before=c->vcpu->msr.same_writes;
#endif
    StockExitResult r=stock_exit_msr(vmcb,frame,&c->vcpu->msr,stock_tsc_base(c->board->clock.epoch,c->board->clock.floor),
                                     c->vcpu->index);
    HV_LOG_CPU( stock_msr_trace_same(&c->vcpu->msr,vmcb,same_before); );
    HV_LOG_CPU(
    if (r.outcome==StockOutcomeInject) {
        const int write=FIELD(UINT64,Info1)!=0;
        const StockMsrRefusedVerdict seen=stock_msr_refused_note(&c->board->msr_refused,(UINT32)frame[1],write);
        if (seen==StockMsrRefusedFull) stock_uart("HV:MSR:NEW:FULL\r\n");
        if (seen==StockMsrRefusedNew) {
            stock_uart("HV:MSR:NEW:MSR="); stock_uart_hex((UINT32)frame[1]); stock_uart(write ? ":OP=W" : ":OP=R");
            if (write) { stock_uart(":VALUE="); stock_uart_hex(((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax)); }
            stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); STOCK_LINE_VCPU(c->board,c->vcpu); stock_uart("\r\n");
        }
    }
    );
    return r;
}

#if HV_FAULT_CLOCK
#if HV_FAULT_CLOCK == 1 && HV_STOCK_SMP
#error stock_uefi.h: HV_FAULT_CLOCK = 1 counts the exits of one processor and is not built with HV_STOCK_SMP
#endif
/** Serial lines of the clock fault: one for each of the first this many
 * injections of a run, none after. */
#define STOCK_CLOCK_FAULT_LINES 4u
#endif

#if HV_FAULT_CLOCK == 1
/** Clock-fault image only (HV_FAULT_CLOCK = 1, hv_config.h): pass the value
 * stock_exit_rdtsc has just written through the rule of stock_clock_fault.h
 * and, on an injection, replace it. RDMSR(10h) does not come here.
 * @param run   this run. `run->clock_fault` is the rule's state; the run
 *              starts with it all zero.
 * @param vmcb  VMCB of the stopped guest. RAX holds the low half of the
 *              true guest TSC of this exit, upper half clear. RIP is still
 *              that of the intercepted RDTSC: the dispatcher advances it
 *              after the handler returns. It is the guest's RIP as the VMCB
 *              holds it, not a linear address. The privilege level the
 *              guest ran at is the VMCB's CPL byte, read as
 *              stock_cpu_insn_gate reads it; the rule counts CPL 3 only.
 *              VMCB byte 4CBh = 400h + 0CBh: the state save area starts
 *              at offset 400h of the VMCB page and CPL is the byte at
 *              offset 0CBh of that area. "If the guest is real-mode then
 *              the CPL is forced to 0; if the guest is virtual-mode then
 *              the CPL is forced to 3". AMD64 Architecture Programmer's
 *              Manual Volume 2, publication 24593 Rev. 3.46 (October
 *              2026), Appendix B, Table B-2 "VMCB Layout, State Save
 *              Area" (document pages 786-787).
 * @param frame the guest's other registers; RDX holds the high half of
 *              the true value, upper half clear.
 * Precondition: stock_wire_stats.exits was incremented once for this exit
 * and for every other exit of the run, of any kind; it is the rule's exit
 * number.
 * Side effects: `run->clock_fault` on every call. On an injection only:
 * RAX and RDX get the faulted value in the same form, and for the first
 * STOCK_CLOCK_FAULT_LINES injections of the run one serial line, every
 * number as 16 hexadecimal digits:
 *   HV:FAULT:TSC:N=<injections so far>:X=<exit number>:RIP=<guest RIP>
 *   :V=<value handed out, guest TSC ticks>:P=<value handed out by the
 *   RDTSC exit before it>
 * No host test covers this function: not the read of the two halves, not
 * the write of both halves on an injection and not the line. The
 * observation of it is the boot of journal trial 263, whose lines show
 * `V=` and `P=` 1000 apart with values above 2^32. */
static void stock_clock_fault_rdtsc(StockRun *run, UINT8 *vmcb, UINT64 frame[14])
{
    StockClockFault *f=&run->clock_fault;
    volatile UINT64 *rax=stock_cpu_gpr(vmcb,frame,0), *rdx=stock_cpu_gpr(vmcb,frame,2);
    const UINT64 previous=f->last_value, injected=f->injected, rip=FIELD(UINT64,Rip);
    const UINT8 cpl=FIELD(UINT8,0x4cb);
    UINT64 tsc=*rdx<<32;
    tsc|=*rax;
    const UINT64 value=stock_clock_fault_tsc(f,stock_wire_stats.exits,cpl,rip,tsc);
    if (f->injected==injected) return;
    *rax=(UINT32)value;
    *rdx=(UINT32)(value>>32);
    if (f->injected>STOCK_CLOCK_FAULT_LINES) return;
    stock_uart("HV:FAULT:TSC:N="); stock_uart_hex(f->injected);
    stock_uart(":X="); stock_uart_hex(stock_wire_stats.exits);
    stock_uart(":RIP="); stock_uart_hex(rip);
    stock_uart(":V="); stock_uart_hex(value);
    stock_uart(":P="); stock_uart_hex(previous);
    stock_uart("\r\n");
}
#endif

#if HV_FAULT_CLOCK == 2
/** clock-fault-cross image only (HV_FAULT_CLOCK = 2): pass the value
 * stock_exit_rdtsc has just written through stock_clock_lag_tsc(). RDMSR(10h)
 * does not come here. Called with the board lock held.
 * @param v     the vCPU that executed the RDTSC; its run counts the late values
 *              in clock_fault.injected, the only member used.
 * @param vmcb  its VMCB, as for stock_clock_fault_rdtsc: RAX holds the low half
 *              of the true value, the CPL byte is 4CBh.
 * @param frame its other registers; RDX holds the high half.
 * One serial line for each of the first STOCK_CLOCK_FAULT_LINES late values,
 * every number as 16 hexadecimal digits:
 *   HV:FAULT:LAG:N=<late values so far>:X=<exit number of the board>:RIP=<guest
 *   RIP>:V=<value handed out>:T=<true value>:VCPU=<vCPU> */
static void stock_clock_lag_rdtsc(StockVcpu *v, UINT8 *vmcb, UINT64 frame[14])
{
    volatile UINT64 *rax=stock_cpu_gpr(vmcb,frame,0), *rdx=stock_cpu_gpr(vmcb,frame,2);
    UINT64 tsc=*rdx<<32;
    tsc|=*rax;
    const UINT64 value=stock_clock_lag_tsc(v->index,FIELD(UINT8,0x4cb),tsc);
    if (value==tsc) return;
    *rax=(UINT32)value;
    *rdx=(UINT32)(value>>32);
    if (++v->run.clock_fault.injected>STOCK_CLOCK_FAULT_LINES) return;
    stock_uart("HV:FAULT:LAG:N="); stock_uart_hex(v->run.clock_fault.injected);
    stock_uart(":X="); stock_uart_hex(stock_wire_stats.exits);
    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
    stock_uart(":V="); stock_uart_hex(value);
    stock_uart(":T="); stock_uart_hex(tsc);
    stock_uart(":VCPU="); stock_uart_hex(v->index);
    stock_uart("\r\n");
}
#endif

/** Sample at the same point as RDMSR(10h), before device work on this
 * exit. The loop stops on "REFERENCE CLOCK" before dispatch on a bad
 * sample. Do not read the outer MSR again or move the board clock here.
 * In the two clock-fault images only (HV_FAULT_CLOCK), the value then passes
 * through stock_clock_fault_rdtsc or stock_clock_lag_rdtsc. */
static StockExitResult stock_handle_rdtsc(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    const StockExitCtx *c=context;
#if HV_FAULT_CLOCK
    const StockExitResult r=stock_exit_rdtsc(vmcb,frame,&c->vcpu->msr,stock_tsc_base(c->board->clock.epoch,c->board->clock.floor));
#if HV_FAULT_CLOCK == 2
    stock_clock_lag_rdtsc(c->vcpu,vmcb,frame);
#else
    stock_clock_fault_rdtsc(&c->vcpu->run,vmcb,frame);
#endif
    return r;
#else
    return stock_exit_rdtsc(vmcb,frame,&c->vcpu->msr,stock_tsc_base(c->board->clock.epoch,c->board->clock.floor));
#endif
}

static StockExitResult stock_handle_rdpmc(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    const StockExitCtx *c=context;
    return stock_exit_rdpmc(vmcb,frame,&c->vcpu->msr);
}
static StockExitResult stock_handle_cr(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
    return stock_exit_cr(vmcb,frame,&c->vcpu->apic.tpr);
}

/** WBINVD (89h): retired as a no-op only under the VMware outer hypervisor
 * (L1 has no cache to flush on the guest's behalf there); on any other
 * outer vendor, including bare metal, it stops until a real policy exists. */
static StockExitResult stock_handle_wbinvd(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)frame;
    const char *gate=stock_cpu_insn_gate(vmcb,0x89);
    if (gate) return stock_exit_terminal(gate,"UNH");
    int r[4]; __cpuid(r,0x40000000);
    if (r[1]!=0x61774d56 || r[2]!=0x4d566572 || r[3]!=0x65726177) return stock_exit_terminal("WBINVD OUTSIDE VMWARE","UNH");
    return stock_exit_advance();
}

static StockExitResult stock_handle_xsetbv(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)frame;
    return stock_exit_xsetbv(vmcb);
}
static StockExitResult stock_handle_svm_insn(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_svm_insn();
}
static StockExitResult stock_handle_vmmcall(void *context, UINT8 *vmcb, UINT64 frame[14])
{
#if HV_TSC_PROBE
    const StockExitCtx *c=context;
    return stock_tsc_probe_call(vmcb,frame,c->board->clock.floor);
#elif HV_FEXIT_EVENTS
    (void)context;
    return stock_fevt_call(&stock_fevt,vmcb,frame);
#else
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_vmmcall();
#endif
}
static StockExitResult stock_handle_rdtscp(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_rdtscp();
}
static StockExitResult stock_handle_rsm(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_rsm();
}
static StockExitResult stock_handle_rdpru(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_rdpru();
}
static StockExitResult stock_handle_monitor(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_monitor();
}
static StockExitResult stock_handle_mwait(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_mwait();
}
static StockExitResult stock_handle_tlb_insn(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_tlb_insn();
}

/** SHUTDOWN (7Fh): the guest triple-faulted. Terminal, with the IDT/code/
 * stack dump of stock_exit_mark. With HV_TRIPLE_FAULT_RESET the machine is reset
 * after it (stock_machine_end.h). The save area is undefined after this exit (APM
 * vol. 2, 24593 Rev. 3.46, §15.14.3, physical p. 1009), so the registers in the
 * dump need not be the guest's last ones. */
static StockExitResult stock_handle_shutdown(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_terminal("GUEST SHUTDOWN","UNH");
}
/** VMEXIT_INVALID (-1): the processor refused L1's own VMCB (APM vol. 2
 * §15.5.1). Never a guest fault, retirement or resume. */
static StockExitResult stock_handle_invalid(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_terminal("INVALID VMCB",0);
}
/** FERR_FREEZE (7Eh) is normally caught by stock_switch_enter; reaching the
 * table is the same terminal. */
static StockExitResult stock_handle_ferr(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_terminal("FERR FREEZE",0);
}
#if HV_FORCED_EXIT
/** INTR (60h), forced-exit image only: a physical interrupt ended the guest's
 * run and was held pending for L1 (APM vol. 2 §15.13, physical p. 1006). Step F
 * of the loop has taken it in the window and sent the EOI for the board's own
 * timer (stock_fexit_take); here it is accounted for, under the board lock.
 * No guest event is raised and RIP, the interrupt shadow and V_IRQ
 * stay as the exit left them: the guest's timer edge comes from the clock
 * sample the loop has already taken for this exit, and the next
 * stock_event_enter() delivers it. An interrupted delivery was queued again
 * before dispatch. An exit the run goes on from prints nothing here; the
 * first ones are kept for stock_fexit_lines().
 * Stops by name when nothing, another vector (its number is printed), an NMI
 * or an INIT was taken. */
static StockExitResult stock_handle_intr(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    const StockExitCtx *c=context;
    StockFexit *s=&c->cpu->fexit;
    (void)frame;
    const StockFexitTook took=c->took;
    const char *stop;
#if HV_STOCK_SMP >= 2
    /* an NMI beside the interrupt that was not this processor's kick */
    if (c->board->smp && (stop=stock_kick_stop_name(c->kick))!=0) return stock_exit_terminal(stop,"UNH");
#endif
    stop=stock_fexit_took_stop(took);
    if (stop) { stock_fexit_stray(s); return stock_exit_terminal(stop,"UNH"); }
#if HV_DBG_COUNTERS
    stock_fexit_waited(s,(c->took_at-c->board->clock.epoch)*100u,(c->cpu->clock.last_raw-c->board->clock.epoch)*100u);
#endif
    StockFexitHit hit={0,0,0};
    if (took==StockFexitTookTimer) hit=stock_fexit_fired(s,stock_elapsed_ns(c->board));
    else s->armed=0; /* the spurious vector alone, perhaps in the timer's place (p. 1134): the next entry arms again */
    stock_fexit_count_exit(s,FIELD(UINT64,Rip),hit);
    return stock_exit_resume();
}
#endif
/** Named refusal for an intercept that has no emulation: physical
 * INTR/NMI/SMI/INIT (L1 has no host IDT window for them; a forced-exit image
 * opens one for INTR alone, stock_fexit_take), INVD,
 * task switch, and the kinds the policy never
 * requests (ICEBP among them: an exit for one of those is contained by the
 * dispatcher before it gets here). The stop
 * reason is the Table C-1 mnemonic of the EXITCODE. */
static StockExitResult stock_handle_refuse(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)frame;
    const StockExitRow *row=stock_exit_find(FIELD(UINT64,ExitCode));
    return stock_exit_terminal(row ? row->name : "UNLISTED EXITCODE","UNH");
}

#if HV_STOCK_SMP >= 2
/** NMI (61h) with several vCPUs: a kick ends the guest with it, and step F of
 * the loop has taken the pending NMI in a window. Resume when that was this
 * processor's outstanding kick; an NMI nobody here sent and one the window
 * never took are the stops "PHYSICAL NMI" and "NMI NOT TAKEN". With one vCPU
 * nobody sends a kick, no window is opened and the exit is refused. */
static StockExitResult stock_handle_nmi(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    const StockExitCtx *c=context;
    if (!c->board->smp) return stock_handle_refuse(context,vmcb,frame);
    return c->kick==StockKickTaken ? stock_exit_resume() : stock_exit_terminal(stock_kick_stop_name(c->kick),"UNH");
}
#endif

/** Exit kind -> owning handler. Every kind has an entry (checked before the
 * first entry by stock_exit_handlers_complete); StockExitUnlisted has none
 * on purpose: the dispatcher contains it before any handler runs. */
static const StockExitHandler stock_exit_handlers[StockExitKindCount]={
    [StockExitCrAccess]=stock_handle_cr,
    [StockExitDrAccess]=stock_handle_refuse,
    [StockExitException]=stock_handle_exception,
#if HV_FORCED_EXIT
    [StockExitIntr]=stock_handle_intr,
#else
    [StockExitIntr]=stock_handle_refuse,
#endif
#if HV_STOCK_SMP >= 2
    [StockExitNmi]=stock_handle_nmi,
#else
    [StockExitNmi]=stock_handle_refuse,
#endif
    [StockExitSmi]=stock_handle_refuse,
    [StockExitInit]=stock_handle_refuse,
    [StockExitVintr]=stock_handle_event,
    [StockExitDescriptor]=stock_handle_refuse,
    [StockExitRdtsc]=stock_handle_rdtsc,
    [StockExitCpuid]=stock_handle_cpuid,
    [StockExitNmiWindow]=stock_handle_event,
    [StockExitPause]=stock_handle_refuse,
    [StockExitHlt]=stock_handle_hlt,
    [StockExitInvlpg]=stock_handle_refuse,
    [StockExitIoio]=stock_handle_ioio,
    [StockExitMsr]=stock_handle_msr,
    [StockExitFerrFreeze]=stock_handle_ferr,
    [StockExitShutdown]=stock_handle_shutdown,
    [StockExitSvmInsn]=stock_handle_svm_insn,
    [StockExitVmmcall]=stock_handle_vmmcall,
    [StockExitRdtscp]=stock_handle_rdtscp,
    [StockExitWbinvd]=stock_handle_wbinvd,
    [StockExitMonitor]=stock_handle_monitor,
    [StockExitMwait]=stock_handle_mwait,
    [StockExitXsetbv]=stock_handle_xsetbv,
    [StockExitRsm]=stock_handle_rsm,
    [StockExitRdpru]=stock_handle_rdpru,
    [StockExitRdpmc]=stock_handle_rdpmc,
    [StockExitTlbInsn]=stock_handle_tlb_insn,
    [StockExitNpf]=stock_handle_npf,
    [StockExitInvalid]=stock_handle_invalid,
    [StockExitOther]=stock_handle_refuse
};

/** What vCPU `v` of `board` needs before its first pass through the run loop:
 * the six intercept vectors of the policy, a cold event state, the processor
 * name of stock_cpuid_image in its name MSRs, bit 1 of its C001_1029h from the
 * image's LFenceAlwaysSerializing (stock_exit_msr.h) and its router
 * record (local APIC bound; vCPU 0 started, every other one waiting for
 * STARTUP). Call once per vCPU, after stock_board_cold() and the vCPU's cold
 * call and before stock_run_vcpu(). With HV_DBG_EVENT the call for vCPU 0
 * prints the board's event gates (stock_event_trace_gates).
 * @return NULL, or "EXIT TABLE INCOMPLETE" (a kind without a handler, or a
 *         vector 5 the policy cannot express): enter no guest then. In images
 *         with HV_STOCK_SMP = 2 also "VCPU NOT READY" for a vCPU number the
 *         router does not have. */
static const char *stock_vcpu_ready(const StockBoard *board, StockVcpu *v)
{
    if (!stock_policy_vectors(board->vector5,v->policy) || !stock_exit_handlers_complete(stock_exit_handlers)) return "EXIT TABLE INCOMPLETE";
#if HV_STOCK_SMP >= 2
    if (v->index>=board->router.count) return "VCPU NOT READY";
#endif
    stock_event_init(&v->events,board->features);
    for (unsigned i=0;i<6;++i) v->msr.slot[StockMsrSlotAmd+0x30+i]=stock_cpuid_name_msr(&stock_cpuid_image,i);
    v->msr.slot[StockMsrSlotDeCfg]=(stock_cpuid_image.ext21_eax>>2&1u)<<1;
    StockSmpIpiVcpu *message=&board->router.vcpu[v->index];
    message->apic=&v->apic;
    message->life=(uint8_t)(v->index ? StockVcpuWaitSipi : StockVcpuStarted);
    HV_LOG_EVENT( if (!v->index) stock_event_trace_gates(&v->events); );
    return NULL;
}

/* The board lock's clock and stop flag (stock_board_lock_acquire). */
static uint64_t stock_board_lock_clock(void *ctx) { (void)ctx; return stock_clock_read(); }
static int stock_board_stopped(void *ctx) { return stock_board_stop_raised(&((const StockBoard *)ctx)->stop); }

/** Bound of one hold of the board lock as stock_board_take() passes it, in
 * 100 ns ticks of the reference counter.
 *
 * With several processors (HV_STOCK_SMP = 2) and the disk backend, one hold
 * can contain many disk commands: a guest's write to PxCI runs every slot it
 * names, in commands of 64 KiB. outer_nvme.h waits for each up to
 * ONVME_IO_TIMEOUT_TICKS. A waiter starts its measurement again at the end of
 * each command (stock_disk_rw_step()), so the bound is that of one command plus
 * STOCK_BOARD_LOCK_HOLD_TICKS for the rest of the hold. Its limit: every other
 * vCPU that exits during such a write waits for all of its commands, with
 * GIF = 0. The waiter's poll budget from this bound, which ends the wait when
 * the clock stands still, is 1,300,004,096 polls (stock_smp_wait_spins). */
#if HV_STOCK_SMP >= 2 && defined(HV_OUTER_NVME)
#define STOCK_BOARD_TAKE_TICKS (ONVME_IO_TIMEOUT_TICKS+STOCK_BOARD_LOCK_HOLD_TICKS)
_Static_assert(STOCK_BOARD_TAKE_TICKS>ONVME_IO_TIMEOUT_TICKS,"a step of a hold may be a disk command that takes the whole disk bound");
#else
#define STOCK_BOARD_TAKE_TICKS STOCK_BOARD_LOCK_HOLD_TICKS
#endif

/** A seam for the host tests: called with the board after every release of
 * the board lock in the run loop. The image defines nothing here. */
#ifndef STOCK_BOARD_UNLOCKED
#define STOCK_BOARD_UNLOCKED(board) ((void)0)
#endif
/* Whole statements, or nothing at all: an empty statement in their place
 * changes the code of the images without the record. */
#if STOCK_HOLD_LINES
#define STOCK_HOLD_BEGIN(board,v) stock_hold_begin((board),(v));
#define STOCK_HOLD_END(board) stock_hold_end(board);
#else
#define STOCK_HOLD_BEGIN(board,v)
#define STOCK_HOLD_END(board)
#endif
/** Give the board lock up. */
#define STOCK_BOARD_UNLOCK(board) do { STOCK_HOLD_END(board) stock_board_lock_release(&(board)->lock); STOCK_BOARD_UNLOCKED(board); } while (0)
#if HV_STOCK_SMP >= 2
/* The same as the release of stock_kick_enter_guest(). */
static void stock_board_unlock(void *ctx) { StockBoard *board=ctx; STOCK_BOARD_UNLOCK(board); }
#endif

/** A seam for the host tests: called with the board when the run loop has just
 * taken its lock. The image defines nothing here. */
#ifndef STOCK_BOARD_TAKEN
#define STOCK_BOARD_TAKEN(board) ((void)0)
#endif

/** Take the board lock for the processor of vCPU `v`.
 * @return NULL: held. Else it is not held: the reason of the stop the board
 *         has already taken, or "BOARD LOCK TIMEOUT". */
static const char *stock_board_take(StockBoard *board, StockVcpu *v)
{
    uint32_t holder;
    const StockBoardLockResult r=stock_board_lock_acquire(&board->lock,v->index,STOCK_BOARD_TAKE_TICKS,
                                                          stock_board_lock_clock,stock_board_stopped,board,&holder);
    if (r==StockBoardLockHeld) { STOCK_HOLD_BEGIN(board,v) STOCK_BOARD_TAKEN(board); return NULL; }
#if HV_STOCK_SMP >= 2
    if (r!=StockBoardLockStopped) v->lock_holder=(uint64_t)holder+1u;
#endif
    return r==StockBoardLockStopped ? board->stop.reason : "BOARD LOCK TIMEOUT";
}

#if HV_STOCK_SMP >= 2
/** Post `bits` to vCPU k and kick its processor (stock_kick.h). After its
 * first blocked send a processor sends no further kick, since each would wait
 * out the bound again; the bits are posted all the same.
 * @param from  record of the calling processor.
 * @return NULL, or "IPI PENDING": this processor cannot send. */
static const char *stock_board_kick(StockBoard *board, StockCpu *from, uint32_t k, uint64_t bits)
{
    StockBoardSmp *smp=board->smp;
    if (from->kick_blocked) { (void)stock_vcpu_post(&smp->vcpu[k]->words,bits); return "IPI PENDING"; }
    if (stock_kick(&smp->vcpu[k]->words,&smp->cpu[k]->kick,bits,&smp->ops,&smp->ipi[k])!=StockKickBlocked) return NULL;
    from->kick_blocked=1;
    return "IPI PENDING";
}

#if HV_DBG_BOOT
/** Lines a run prints for each name of a dropped message, and for each of a
 * dropped device interrupt. */
#define STOCK_BOARD_DROP_LINES 4u
#endif

/* Ring every vCPU of the set `changed` but `self`, whose processor calls. */
static void stock_board_ring(StockBoard *board, uint32_t self, const uint32_t *changed, uint64_t bell)
{
    StockBoardSmp *smp=board->smp;
    for (uint32_t k=0;k<smp->count;++k)
        if (k!=self && ((changed[k>>5]>>(k&31u))&1u)) (void)stock_board_kick(board,smp->cpu[self],k,bell);
}

/** StockPeiPorts.message of a board with several vCPUs: send what the guest
 * has just written to the ICR of `from` through the router (stock_smp_ipi.h).
 * A message to the sender itself waits in its inbox, which the top of its next
 * pass merges before anything reads its local APIC again; every other vCPU the
 * message was applied to gets the doorbell of what changed and, in guest mode
 * or asleep, a kick. A send that finds this processor's ICR busy sets
 * StockCpu.kick_blocked, which ends the run with "IPI PENDING" at the end of
 * the exit.
 *
 * With HV_DBG_BOOT the first few messages of each verdict other than
 * DELIVERED and INIT DEASSERT print
 *   HV:SMP:IPI:DROP:<verdict>:FROM=<vCPU>:ICR=<high half, low half>
 * The second STARTUP of the usual start sequence is one of them (SIPI
 * IGNORED). */
static void stock_board_message(void *context, StockXapic *from)
{
    StockBoard *board=context;
    const uint32_t self=from->id, low=from->icr_low, high=from->icr_high, type=(low>>8)&7u;
    uint32_t changed[STOCK_SMP_IPI_WORDS(STOCK_BOARD_VCPU_MAX)];
    const StockIpiVerdict verdict=stock_smp_ipi_send(&board->router,self,low,high,changed);
    HV_LOG_BOOT(
    if (verdict!=StockIpiDelivered && verdict!=StockIpiDeassert && board->smp->drop_lines[verdict]<STOCK_BOARD_DROP_LINES) {
        ++board->smp->drop_lines[verdict];
        stock_uart("HV:SMP:IPI:DROP:"); stock_uart(stock_smp_ipi_name(verdict));
        stock_uart(":FROM="); stock_uart_hex(self);
        stock_uart(":ICR="); stock_uart_hex(((UINT64)high<<32)|low); stock_uart("\r\n");
    }
    );
    (void)verdict;
    stock_board_ring(board,self,changed,type==5u ? STOCK_REQ_INIT : type==6u ? STOCK_REQ_STARTUP : STOCK_REQ_EVENT);
}

/** StockPeiPorts.interrupt of a board with several vCPUs: route the pin's
 * redirection entry (stock_ioapic_route.h). The calling vCPU's inbox is merged
 * here: the exit being handled may read its local APIC. Every other vCPU that
 * took the vector gets EVENT and, in guest mode or asleep, a kick. A send that
 * finds this processor's ICR busy sets StockCpu.kick_blocked; the caller of
 * the device path ends the run with "IPI PENDING".
 *
 * With HV_DBG_BOOT the first few interrupts of each verdict other than ROUTED
 * and MASKED print
 *   HV:SMP:IOAPIC:DROP:<verdict>:PIN=<pin>:ENTRY=<high half, low half> */
static void stock_board_interrupt(void *context, StockXapic *apic, unsigned pin)
{
    StockBoard *board=context;
    const uint32_t self=apic->id, low=board->ports.ioapic.redir[2*pin], high=board->ports.ioapic.redir[2*pin+1];
    uint32_t changed[STOCK_SMP_IPI_WORDS(STOCK_BOARD_VCPU_MAX)];
    const StockIoapicVerdict verdict=stock_ioapic_route(&board->router,low,high,changed);
    HV_LOG_BOOT(
    if (verdict!=StockIoapicRouted && verdict!=StockIoapicMasked && board->smp->route_lines[verdict]<STOCK_BOARD_DROP_LINES) {
        ++board->smp->route_lines[verdict];
        stock_uart("HV:SMP:IOAPIC:DROP:"); stock_uart(stock_ioapic_route_name(verdict));
        stock_uart(":PIN="); stock_uart_hex(pin);
        stock_uart(":ENTRY="); stock_uart_hex(((UINT64)high<<32)|low); stock_uart("\r\n");
    }
    );
    (void)verdict;
    stock_smp_ipi_merge(&board->router.vcpu[self]);
    stock_board_ring(board,self,changed,STOCK_REQ_EVENT);
}

/** Give a cold board of several vCPUs its tables and the paths that lead from
 * one vCPU to another, and the exit profile the timelines of all of them. Call
 * after stock_board_cold(), before the first entry. A board with one vCPU does
 * not get them. */
static void stock_board_share(StockBoard *board, StockBoardSmp *smp)
{
    board->smp=smp;
    board->ports.message=stock_board_message;
    board->ports.interrupt=stock_board_interrupt;
#if HV_WITH_EXIT_PROFILE
    STOCK_XPROF_BOARD(smp->timeline,smp->count);
#endif
#if HV_FAULT_SMP == 1
    /* The fault `nokick`: a world stop finds a kick outstanding everywhere, so
     * it posts PAUSE and sends nothing. The processors' own accounting, which
     * every other kick uses, is not touched. */
    static StockKick outstanding;
    outstanding.pending=1;
    for (uint32_t k=0;k<smp->count;++k) smp->world_vcpu[k].kick=&outstanding;
#endif
}

/** Bound of each wait of the stop, 100 ns ticks: 1 s. */
#define STOCK_BOARD_PARK_TICKS UINT64_C(10000000)

typedef struct { const StockBoardSmp *smp; uint32_t self; } StockBoardOthers;
static int stock_board_others_parked(void *arg)
{
    const StockBoardOthers *o=arg;
    for (uint32_t k=0;k<o->smp->count;++k)
        if (k!=o->self && o->smp->vcpu[k]->words.state!=StockVcpuParked) return 0;
    return 1;
}
static int stock_board_line_taken(void *arg) { return ((const StockBoard *)arg)->stop.line!=0; }

/* Which processor the stopping one waited for without getting the lock. */
static void stock_board_print_holder(const StockBoard *board)
{
    const StockBoardSmp *smp=board->smp;
    /* The stopper's number is past the tables when it was refused for that. */
    const uint64_t holder=board->stop.vcpu<smp->count ? smp->vcpu[board->stop.vcpu]->lock_holder : 0;
    if (!holder) return;
    stock_uart("HV:SMP:STOP:LOCK HOLDER:CPU=");
    stock_uart_hex(holder-1u<smp->count ? smp->slot_of[holder-1u] : STOCK_BOARD_LOCK_NOBODY);
    stock_uart("\r\n");
}

#if HV_DBG_BOOT
/* What the run counted, for the first processor once the others are parked or
 * named as silent. Two lines for each vCPU, then the board's two:
 *   HV:SMP:RUN:VCPU=<k>:ENTRIES=<VMRUNs>:SENT=<kicks sent to its processor>
 *     :TAKEN=<NMIs that one took>:PENDING=<1: a kick is outstanding>
 *     :REFAULTS=<how often in a row, at most, one nested fault came again
 *     because another vCPU had taken the right away (StockNpfRetry.longest)>
 *   HV:SMP:EVENTS:VCPU=<k>:INJECTED=<of ENTRIES, those with an event in
 *     EVENTINJ>:KICKED=<of those, the ones a kick ended>:CUT=<of those, the
 *     ones whose delivery was reported as interrupted> (stock_event_kicks.h)
 * after them, for a vCPU that was granted start pages (stock_apstart.h),
 *   HV:SMP:APSTART:VCPU=<k>:PAGES=<in this boot>:HIGH=<of those from 1 MiB up>
 *     :FLIPS=<writes admitted since its last STARTUP>
 *   HV:SMP:CLOCK:CLAMPED=<samples below the board time>:MAXLAG=<the largest
 *     lag, 100 ns units>
 *   HV:SMP:IPI:SENT=<guest messages>:DROPPED=<of those>:STARTUP=<accepted>
 *     :IGNORED=<STARTUPs to a vCPU that did not wait for one>:INIT=<accepted>
 * After a run in which every kick arrived SENT equals TAKEN and PENDING is 0. */
static void stock_board_print_run(const StockBoard *board)
{
    const StockBoardSmp *smp=board->smp;
    for (uint32_t k=0;k<smp->count;++k) {
        const StockKick *kick=&smp->cpu[k]->kick;
        stock_smp_kv("HV:SMP:RUN:VCPU=",k); stock_smp_kv(":ENTRIES=",smp->vcpu[k]->run.entries);
        stock_smp_kv(":SENT=",(UINT64)kick->sent); stock_smp_kv(":TAKEN=",(UINT64)kick->taken);
        stock_smp_kv(":PENDING=",(UINT64)kick->pending); stock_smp_kv(":REFAULTS=",smp->vcpu[k]->npf_retry.longest);
        stock_uart("\r\n");
        const StockEventKicks *met=&smp->vcpu[k]->run.event_kicks;
        stock_smp_kv("HV:SMP:EVENTS:VCPU=",k); stock_smp_kv(":INJECTED=",met->injected);
        stock_smp_kv(":KICKED=",met->kicked); stock_smp_kv(":CUT=",met->cut); stock_uart("\r\n");
        BOOLEAN known;
        const StockApstartCount granted=stock_apstart_count(k,0,&known);
        if (!granted.pages) continue;
        stock_smp_kv("HV:SMP:APSTART:VCPU=",k); stock_smp_kv(":PAGES=",granted.pages);
        stock_smp_kv(":HIGH=",granted.high); stock_smp_kv(":FLIPS=",smp->vcpu[k]->start_flips); stock_uart("\r\n");
    }
    stock_smp_kv("HV:SMP:CLOCK:CLAMPED=",board->clock.clamped); stock_smp_kv(":MAXLAG=",board->clock.max_lag); stock_uart("\r\n");
    stock_smp_kv("HV:SMP:IPI:SENT=",board->router.sent); stock_smp_kv(":DROPPED=",board->router.dropped);
    stock_smp_kv(":STARTUP=",board->router.sipi_accepted); stock_smp_kv(":IGNORED=",board->router.sipi_ignored);
    stock_smp_kv(":INIT=",board->router.init_accepted); stock_uart("\r\n");
}
#endif

/** The end of the run of one processor of a board with several vCPUs, after
 * the stop is claimed and the lock given up. The stopping processor posts STOP
 * to every other vCPU and kicks it; the first one does so too, because the
 * stopping one may be unable to send. A processor that stops before its first
 * wait reports its arrival here, so that a first processor still waiting for
 * it (stock_smp_join_wait) goes on and finds the stop.
 *
 * Returns on the first processor only, whose caller prints the one stop line:
 * it waits for the others to park, names the silent ones with their fail-stop
 * marks and, with HV_DBG_BOOT, prints the run's counters
 * (stock_board_print_run). Every other processor parks here for good, with
 * GIF = 0. If the first processor does not take the stop within the bound, the
 * stopping one prints the stop line itself, and the first one parks when it
 * gets here; nobody waits for that, and its run state stays "host".
 *
 * What the line of the silent ones means:
 *   HV:SMP:STOP:SILENT=<slot>:MARK=<mark>[,<slot>:MARK=<mark>]
 * SILENT: that processor had not parked within the bound. It need not be dead:
 * when the stop came from a processor without the lock, the holder first ends
 * its exit, with its disk commands, and may still print meanwhile, so a line
 * can come late or be cut. It enters no guest afterwards. MARK=0: it recorded
 * no fail-stop (stock_smp_mark).
 *
 * The line of the stopping processor when the first one does not take the stop:
 *   HV:SMP:STOP:CPU=0:NO ANSWER:MARK=<mark>
 * stock_smp_first_gates() says when a fail-stop of the first processor leaves
 * no line at all.
 * @param stopper  this processor's claim recorded the stop. */
static void stock_board_stop_end(StockBoard *board, StockCpu *cpu, StockVcpu *v, int stopper)
{
    StockBoardSmp *smp=board->smp;
#if HV_FORCED_EXIT
    /* Before "parked" is published: then its totals are final and the first
     * processor may print them. */
    stock_fexit_retire(&cpu->fexit);
#endif
    /* Before any kick and before the first processor's STGI: from here on an
     * NMI outside the windows is a late kick and is dropped (stock_kick.h). */
    (void)_InterlockedExchange(&StockNmiBoardStop,1);
    if (!v->index && !stock_board_stop_take_line(&board->stop)) StockApPark(); /* the line is out already */
    if (v->index) stock_smp_arrived(cpu->slot);
    if (stopper || !v->index)
        for (uint32_t k=0;k<smp->count;++k)
            if (k!=v->index) (void)stock_board_kick(board,cpu,k,STOCK_REQ_STOP);
    if (v->index) {
        if (stopper &&
            stock_smp_wait_until(stock_board_lock_clock,board,STOCK_BOARD_PARK_TICKS,stock_board_line_taken,board)!=StockSmpWaitMet &&
            stock_board_stop_take_line(&board->stop)) {
            stock_board_print_holder(board);
            stock_uart("HV:SMP:STOP:CPU=0:NO ANSWER:MARK="); stock_uart_hex(stock_smp_mark(0)); stock_uart("\r\n");
            stock_uart("HV:STOCK:STOP:"); stock_uart(board->stop.reason); stock_uart("\r\n");
        }
        stock_vcpu_set_state(&v->words,StockVcpuParked);
        StockApPark();
    }
    StockBoardOthers others={smp,v->index};
    (void)stock_smp_wait_until(stock_board_lock_clock,board,STOCK_BOARD_PARK_TICKS,stock_board_others_parked,&others);
    stock_board_print_holder(board);
    int silent=0;
    for (uint32_t k=1;k<smp->count;++k) {
        if (smp->vcpu[k]->words.state==StockVcpuParked) continue;
        stock_uart(silent++ ? "," : "HV:SMP:STOP:SILENT=");
        stock_uart_hex(smp->slot_of[k]);
        stock_uart(":MARK="); stock_uart_hex(stock_smp_mark(smp->slot_of[k]));
    }
    board->stop.silent=(uint32_t)silent;
    if (silent) stock_uart("\r\n");
#if HV_FORCED_EXIT
    /* What the others had to say about their timers. Only of a parked one: its
     * record is final. The first one's own lines come from stock_fexit_end(). */
    for (uint32_t k=1;k<smp->count;++k) {
        const StockFexit *s=&smp->cpu[k]->fexit;
        if (smp->vcpu[k]->words.state!=StockVcpuParked || !s->installed) continue;
        if (s->refused) stock_fexit_refusal(s);
#if HV_DBG_COUNTERS
        else stock_fexit_lines(s,board->clock.epoch ? (s->ops->clock(s->ops->context)-board->clock.epoch)*100u : 0);
#endif
    }
#endif
    HV_LOG_BOOT( stock_board_print_run(board); );
}

/** The vCPU whose run record the rows after the loop describe: the one whose
 * processor took the stop. */
static StockVcpu *stock_board_stopped_vcpu(const StockBoard *board, StockVcpu *v)
{
    return board->smp && board->stop.vcpu<board->smp->count ? board->smp->vcpu[board->stop.vcpu] : v;
}

/** The line before the stop of a processor that did not answer: what was asked
 * of vCPU k and how far the kicks to its processor got. The caller has decided
 * on k; the fields are read here, so STATE can show an answer that came after
 * the bound. */
static void stock_board_print_no_answer(const StockBoard *board, uint32_t k)
{
    const StockBoardSmp *smp=board->smp;
    stock_uart("HV:SMP:STOP:NO ANSWER:CPU="); stock_uart_hex(smp->slot_of[k]);
    stock_uart(":VCPU="); stock_uart_hex(k);
    stock_uart(":REQ="); stock_uart_hex((UINT64)smp->vcpu[k]->words.request);
    stock_uart(":STATE="); stock_uart_hex((UINT64)smp->vcpu[k]->words.state);
    stock_uart(":SENT="); stock_uart_hex((UINT64)smp->cpu[k]->kick.sent);
    stock_uart(":TAKEN="); stock_uart_hex((UINT64)smp->cpu[k]->kick.taken);
    stock_uart("\r\n");
}

/** Stop the other vCPUs for a change of the nested table by vCPU `self`
 * (stock_npt_world_stop) and check that none is in guest mode. Lock held, on
 * the processor of `self`, which keeps it until stock_board_world_release() or
 * the board stop.
 * @return NULL: the table may be changed. Else the board stop, with nothing
 *         changed: "PROCESSOR NO ANSWER" after the line of the vCPU that stayed
 *         in guest mode, "IPI PENDING" (this processor sends nothing more), or
 *         "NPT EDIT WITH PROCESSOR IN GUEST" after
 *         HV:SMP:STOP:NPT EDIT:BY=<self>:VCPU=<lowest vCPU in guest mode>. */
static const char *stock_board_world_stop(StockBoard *board, uint32_t self)
{
    StockBoardSmp *smp=board->smp;
#if HV_FAULT_SMP == 2
    smp->editor=self+1u; /* the fault `editlive`: nobody is asked, nobody is waited for */
#else
    const StockNptWorldOps ops={&smp->ops,stock_board_lock_clock,board};
    const StockNptWorldResult r=stock_npt_world_stop(&smp->world,self,&ops);
    if (r.stop) {
        if (r.stop[0]=='I') smp->cpu[self]->kick_blocked=1; /* "IPI PENDING" */
        else stock_board_print_no_answer(board,r.vcpu);
        return r.stop;
    }
#endif
    const StockNptWorldResult live=stock_npt_world_edit_check(&smp->world,self);
    if (live.stop) {
        stock_uart("HV:SMP:STOP:NPT EDIT:BY="); stock_uart_hex(self);
        stock_uart(":VCPU="); stock_uart_hex(live.vcpu); stock_uart("\r\n");
    }
    return live.stop;
}

/** End the change of vCPU `v` after a stock_board_world_stop() that returned
 * NULL, the lock still held: the epoch moves when an owner changed the table. */
static void stock_board_world_release(StockBoard *board, const StockVcpu *v)
{
    StockBoardSmp *smp=board->smp;
    const uint64_t before=stock_smp_shoot_load(&smp->shoot);
    stock_npt_world_release(&smp->world,v->vmcb);
    if (stock_smp_shoot_load(&smp->shoot)!=before) smp->changed_by=v->index;
}

/* The line before the stop of an entry that would have run on translations
 * older than the last change of the nested table. */
static void stock_board_print_stale(const StockBoardSmp *smp, const StockVcpu *v)
{
    stock_uart("HV:SMP:STOP:STALE EPOCH:VCPU="); stock_uart_hex(v->index);
    stock_uart(":SEEN="); stock_uart_hex(v->flush_seen);
    stock_uart(":EPOCH="); stock_uart_hex(stock_smp_shoot_load(&smp->shoot));
    stock_uart(":BY="); stock_uart_hex(smp->changed_by); stock_uart("\r\n");
}

/* What the wait of a vCPU cannot decide (StockVcpuWaitOps); `ctx` is the
 * StockExitCtx of the waiting processor. */
static const char *stock_board_wait_lock(void *ctx)
{
    const StockExitCtx *c=ctx;
    const char *stop=stock_board_take(c->board,c->vcpu);
    if (stop || !stock_board_stop_raised(&c->board->stop)) return stop;
    /* The same missed flag as at the take after VMRUN: the wait would sample
     * the clock and tick the devices of a stopped board. */
    STOCK_BOARD_UNLOCK(c->board);
    return c->board->stop.reason;
}
/* The first release of a processor other than the first one is its arrival
 * (stock_smp_arrived): it is inside its first wait, its run state is published
 * and it needs nothing more from the processor that waits for it. */
static void stock_board_wait_unlock(void *ctx)
{
    const StockExitCtx *c=ctx;
    if (c->vcpu->index && !stock_smp.cpu[c->cpu->slot].arrived) stock_smp_arrived(c->cpu->slot);
    STOCK_BOARD_UNLOCK(c->board);
}
static const char *stock_board_wait_sleep(void *ctx)
{
    const StockExitCtx *c=ctx;
    StockSleepWindow(&c->cpu->kick.taken);
    return stock_kick_stop_name(stock_kick_check(&c->cpu->kick));
}
/* The board work of a pass, for a processor with no exit: what step 5 does. */
static const char *stock_board_wait_sample(void *ctx, uint64_t *now_ns)
{
    const StockExitCtx *c=ctx;
    StockBoard *board=c->board;
    const char *stop=stock_clock_sample(&board->clock,&c->cpu->clock);
    if (stop) return stop;
    *now_ns=stock_clock_elapsed_ns(&board->clock);
    if (!stock_apic_advance(&c->vcpu->apic,*now_ns)) return "REFERENCE CLOCK";
    stock_rtc_tick(&board->ports,&c->vcpu->apic,*now_ns,&board->rtc_next_ns);
    stock_ramfb_bind(&board->ports); stock_scanout(*now_ns);
    return c->cpu->kick_blocked ? "IPI PENDING" : NULL; /* the RTC interrupt's kick */
}
static const char *stock_board_wait_kick(void *ctx, unsigned k, uint64_t bits)
{
    const StockExitCtx *c=ctx;
    return stock_board_kick(c->board,c->cpu,k,bits);
}
static int stock_board_wait_stopped(void *ctx) { const StockExitCtx *c=ctx; return stock_board_stopped(c->board); }
static int stock_board_wait_rtc_on(void *ctx)
{
    const StockExitCtx *c=ctx;
    const Q35LowRam *ram=c->board->ports.ram;
    return stock_vcpu_wait_rtc_on(ram->cmos,ram->cmos_written);
}
#endif

/* The passes themselves; defined below stock_run_vcpu(). */
static const char *stock_vcpu_passes(StockBoard *board, StockCpu *cpu, StockVcpu *v, int *held);

/** Run one vCPU of the admitted board on the calling processor: one ordered
 * pass per #VMEXIT until a terminal.
 *   1 decide this entry's events (stock_event_enter): EVENTINJ from the
 *     queue, else a latched NMI, else the xAPIC vector above PPR as V_IRQ,
 *     or the VINTR / IRET window, or the vector only TPR masks as an offer
 *     the processor takes when the guest lowers CR8; V_TPR; the CR8-write
 *     intercept for a nonzero TPR sub-class
 *   2 check the control area against the intercept policy and the event
 *     gate, enter (StockSwitch). With HV_FORCED_EXIT the processor's timer
 *     is first armed for the earliest emulated timer edge, and RFLAGS.IF is
 *     1 across the entry (stock_forced_exit.h); an interrupt that ended the
 *     guest's run (60h) is taken before the board lock, and step 6 accounts
 *     for it
 *   3 snapshot EXITCODE/EXITINFO/RIP; stop on FERR freeze
 *   4 account for the entry's events (stock_event_exited): the xAPIC TPR
 *     follows a guest CR8 write (V_TPR), an offered vector the processor
 *     took is accepted, EVENTINJ is consumed and an interrupted delivery
 *     (EXITINTINFO.V) is queued for re-injection, or nothing is queued
 *     where the instruction executes again (INTn, INT3, INTO; an INT1 that
 *     stock_event_int1_exit finds not retired), before step 5 changes the
 *     xAPIC and before any handler changes RIP or queues an exception
 *   5 sample the reference clock; advance xAPIC timer, RTC and scanout
 *   6 dispatch: EXITCODE -> kind -> handler (stock_exit_dispatch); the
 *     requested-intercept rule sees the VINTR / IRET / CR8-write bits of
 *     this entry
 *   7 complete: resume | advance (RIP <- nRIP) | inject | terminal. Inject
 *     hands the exception to the event layer (stock_exit_inject), the one
 *     owner of EVENTINJ: an intercepted exception that interrupted a
 *     delivery is combined with it there (#DF, triple-fault stop)
 * With HV_STOCK_SMP = 2 and more than one vCPU (StockBoard.smp) the pass also
 * reads the stop flag and clears its request word at its top; publishes "in
 * guest" before it gives the lock up and reads the request word once more
 * before VMRUN, giving the entry up when a bit is set; and after VMRUN
 * publishes "host" and takes a kick's NMI before the lock (stock_kick.h).
 * An INIT or STARTUP another vCPU sent is applied at the top of the pass,
 * after the last exit was booked (stock_vcpu_start.h).
 * A halted vCPU, and one that waits for STARTUP, waits at the top of the pass
 * with the lock given up (stock_vcpu_wait.h); before VMRUN a free timekeeper
 * role is given to a sleeper that needs one, and after the clock sample the
 * sleepers whose deadline has passed are rung.
 * Named limit: stock_observe() reaches fail() when the screen's rows are full;
 * on a processor other than the first that halts that processor and not the
 * board.
 * The vCPU's inbox (StockBoard.router) is moved into its IRR before step 1
 * and again after step 4, never between a VMRUN and the booking of its exit
 * (stock_smp_ipi.h has the reason).
 * The processor holds the board lock from the return of VMRUN to the next
 * VMRUN, so steps 3 to 7 and 1 and 2 of the next pass run inside it, and it is
 * free while the guest runs. The first reason any processor stops with is the
 * board's (stock_board_stop.h); a processor that asks for the lock of a
 * stopped board gets that reason instead and enters no guest.
 * Ordinary CR8 accesses do not force step 5. Only a write with a nonzero
 * TPR sub-class exits (stock_event.h). While the guest runs without an
 * exit the board samples no clock and cannot raise a new timer edge; with
 * HV_FORCED_EXIT the processor's own timer makes that exit once the edge is
 * due: later than it by up to STOCK_FEXIT_FLOOR_NS when the edge was nearer
 * than that, plus what the timer and the exit take. It also makes exits at
 * which no edge is due: at the end of each slice of a far deadline, and for a
 * count that expired but no longer belongs to a deadline.
 * Neither the entries nor the time of a run are bounded: a guest that runs on
 * is no error. One that hangs, with exits or without, needs the independent
 * attended capture/stop procedure. Only an admitted board, with the BSP
 * stopped, GIF = 0 and interrupts disabled, may call. Returns a non-null
 * terminal reason (static string); never run a stopped board again. On a
 * board with several vCPUs only the first processor returns, and it parks
 * instead when the stopping processor has printed the stop line already; every
 * other processor parks for good (stock_board_stop_end). No allocation. The
 * waits:
 *   - the board lock, bounded per step of a hold (stock_board_lock.h);
 *   - the disk commands of a guest PxCI write (outer_nvme.h: onvme_io_rw),
 *     each bounded by the reference counter; a counter that stands still is
 *     not detected;
 *   - a halted vCPU, and one that waits for STARTUP: until it can run or the
 *     board stops, with the lock given up and no bound of its own;
 *   - with several vCPUs also, each with a bound of its own: the own ICR
 *     before a kick (STOCK_KICK_IPI_TICKS), the other vCPUs leaving guest mode
 *     (STOCK_NPT_WORLD_ANSWER_TICKS), the new timekeeper leaving its sleep
 *     (STOCK_VCPU_WAIT_ANSWER_TICKS), and the two waits of the stop
 *     (STOCK_BOARD_PARK_TICKS).
 * @param board the board the vCPU belongs to: control arena, devices,
 *              admitted constants, clock. stock_board_cold() has given it
 *              its cold state and started its clock; nothing of the board
 *              is constructed here.
 * @param cpu   the calling processor's host pages and XSAVE facts.
 * @param v     the vCPU to run: cold from stock_vcpu_cold_first() and made
 *              ready by stock_vcpu_ready(); without that the stop is
 *              "VCPU NOT READY" and no guest is entered.
 * The function keeps nothing of its own beyond the exit context. In the
 * three records: the state of the vCPU, the board's devices, clock and
 * marker log, and the processor's pages. Still outside them, in file-scope
 * objects as before the split, and outliving a pass, are among others the
 * state of the page owners and of some devices, the wire statistics
 * and session (stock_wire_stats, stock_wire_session), the profile latch
 * (stock_xprof_latch), the exit trace (stock_probe_trace,
 * stock_trace_exit) and the log throttles (stock_npf_resumes,
 * stock_npf_again_lines, stock_mmio_walk_logs, hlt_log, gexc_log, apicw_log,
 * and logged / taken_logged of the event layer). */
static const char *stock_run_vcpu(StockBoard *board, StockCpu *cpu, StockVcpu *v)
{
    int held=0;
    /* A router record that stock_vcpu_ready() has not bound holds no local APIC
     * to merge into. */
    const char *reason=
#if HV_STOCK_SMP >= 2
        v->index>=board->router.count ? "VCPU NOT READY" :
#endif
        board->router.vcpu[v->index].apic!=&v->apic ? "VCPU NOT READY" : stock_board_take(board,v);
    if (!reason) {
        held=1;
        /* L1 uses no breakpoint. Disable what the host left before its
         * addresses go; a wait before the first VMRUN runs with GIF = 1. */
        __writedr(7,0x400);
        stock_vcpu_debug_addresses_cold();
        reason=stock_vcpu_passes(board,cpu,v,&held);
    }
    /* An earlier stop keeps its name: a loser never reports its own. */
    const int stopper=stock_board_stop_claim(&board->stop,reason,v->index);
    if (!stopper) reason=board->stop.reason;
    if (held) STOCK_BOARD_UNLOCK(board);
#if HV_STOCK_SMP >= 2
    if (board->smp) stock_board_stop_end(board,cpu,v,stopper);
#endif
    return reason;
}

/** The passes of stock_run_vcpu(). Called with the board lock held, and
 * `*held` is 1 then. Every return is a terminal. It returns with the lock held,
 * except where the lock was given up and could not be taken again: after a
 * VMRUN, after an entry given up before VMRUN, and in the wait of a vCPU that
 * cannot run. `*held` is 0 then. */
static const char *stock_vcpu_passes(StockBoard *board, StockCpu *cpu, StockVcpu *v, int *held)
{
    UINT8 *vmcb=v->vmcb;
    UINT64 *frame=v->frame;
    StockSmpIpiVcpu *const message=&board->router.vcpu[v->index];
    StockExitCtx ctx={board,v,cpu};
#if HV_STOCK_SMP >= 2
    StockVcpuWaitOps waiting={0,stock_board_wait_lock,stock_board_wait_unlock,stock_board_wait_sleep,stock_board_wait_sample,
                              stock_board_wait_kick,stock_board_wait_stopped,stock_board_wait_rtc_on,stock_board_lock_clock};
    waiting.ctx=&ctx;
#endif
#if HV_DBG_CPU
#define STOCK_MARK_DUE(marker) stock_exit_mark_due(&board->marks,marker)
#else /* the markers of resumable outcomes are null then (HV_CPU_MARK) */
#define STOCK_MARK_DUE(marker) 0
#endif
#if HV_STOCK_SMP >= 2
#define STOCK_MARK(marker) stock_exit_mark(marker,vmcb,board->arena,frame,board,v)
#else
#define STOCK_MARK(marker) stock_exit_mark(marker,vmcb,board->arena,frame)
#endif
    for (;;) {
#if HV_STOCK_SMP >= 2
        if (board->smp) {
            /* B: the one place this vCPU's request bits are cleared; what they
             * refer to is read afterwards (stock_vcpu_words.h). */
            (void)stock_vcpu_take(&v->words);
            /* A: so is the stop flag. A processor that does not hold the lock may
             * raise it and post STOP at any moment: read before the exchange, the
             * flag could still be down and the exchange then drop the STOP. */
            if (stock_board_stop_raised(&board->stop)) return board->stop.reason;
        }
#endif
        stock_smp_ipi_merge(message);
#if HV_STOCK_SMP >= 2
        /* B: an accepted INIT, then an accepted STARTUP. Before the wait check,
         * which lets a vCPU with a request run: it would enter without a start
         * state. In the INIT state only a STARTUP is answered (AMD APM vol. 2,
         * 24593 Rev. 3.46, §16.5, physical p. 1137). */
        if (message->init_req || message->startup_req) {
#if HV_APSTART_OBSERVE
            const UINT8 started=message->startup_req;
            if (message->init_req) stock_apstart_end(v,"INIT");
#endif
            stock_vcpu_start(v,message,v->index,&stock_npt_tlb);
#if HV_APSTART_OBSERVE
            if (started) stock_apstart_step(v,"STARTUP",FIELD(UINT64,Cs+8),message->startup_vector);
#endif
            v->flush_seen=STOCK_SMP_SHOOT_NEVER;
        }
        /* B, its end: a vCPU that cannot run waits (stock_vcpu_wait.h), and the
         * pass starts again. */
        if (board->smp && stock_vcpu_wait_due(&board->smp->view[v->index])) {
#if HV_FORCED_EXIT
            /* A sleeper has IF = 0 and wakes by a kick, a polling one reads the
             * clock itself: a count left running would end unheard and then end
             * the next entry once for nothing. */
            { const char *fexit_stop=stock_fexit_replace(board,cpu,0); if (fexit_stop) return fexit_stop; }
            stock_fexit_uncover(&board->rtc_cover,v->index);
#endif
            const StockVcpuWaitResult waited=stock_vcpu_wait(&board->smp->wait,v->index,&waiting);
            if (!waited.locked) *held=0;
            if (!waited.stop) continue;
            if (waited.silent!=STOCK_VCPU_WAIT_NOBODY) stock_board_print_no_answer(board,waited.silent);
            return waited.stop;
        }
        /* C: another vCPU's change of the nested table asks for a flush, which
         * stays requested until a VMRUN has done it. */
        if (board->smp) {
#if HV_FAULT_SMP == 3
            /* The fault `noflush`: left out for a vCPU that has entered before
             * when another one made the last change. */
            if (v->flush_seen==STOCK_SMP_SHOOT_NEVER || board->smp->changed_by==v->index)
#endif
#if HV_FAULT_SMP == 6
            /* The fault `nearflush`: of the other vCPUs only the one behind the
             * vCPU that made the last change flushes. The rest record the change
             * without a flush, so that the check of the epoch below finds
             * nothing and the guest has to. */
            if (v->flush_seen!=STOCK_SMP_SHOOT_NEVER && board->smp->changed_by!=v->index &&
                (board->smp->changed_by+1u)%board->smp->count!=v->index)
                v->flush_seen=stock_smp_shoot_load(&board->smp->shoot);
#endif
            stock_npt_world_flush(&board->smp->world,&v->flush_seen,vmcb,&stock_npt_tlb);
            /* The lock has been held since the last exit was answered: only the
             * wait above gives it up, and no vCPU waits at a fault it was
             * answered (HLT has retired, and an INIT ends the record). So this
             * look sees that answer before another vCPU can take it back. An
             * entry given up at step D comes here again. */
            stock_npf_look(vmcb,board->arena,&v->npf_retry,&board->smp->shoot.epoch,v->index);
        }
#endif
        /* EVENTINJ, V_IRQ / V_TPR and the interrupt and NMI windows for this
         * entry (stock_event.h). */
        { const char *event_stop=stock_event_enter(&v->events,vmcb,&v->apic); if (event_stop) return event_stop; }
        stock_msr_event_entered(&v->msr,v->events.submitted);
        if (!stock_cpu_controls_ready(vmcb,board->arena,board->vector5,&v->events)) { stock_uart("HV:CC:IC="); stock_uart_hex(FIELD(UINT64,IntControl)); stock_uart(":EX="); stock_uart_hex(FIELD(UINT64,ExitCode)); stock_uart(":C0="); stock_uart_hex(FIELD(UINT32,0xc0)); stock_uart(":V="); stock_uart_hex(FIELD(UINT32,0x14)); stock_uart(":I3="); stock_uart_hex(FIELD(UINT32,Intercepts)); stock_uart(":I0="); stock_uart_hex(FIELD(UINT32,0)); STOCK_LINE_VCPU(board,v); stock_uart("\r\n"); return "CPU CONTROLS CHANGED"; }
#if HV_STOCK_SMP >= 2
        /* The gate above lets any N_CR3 pass, and a control area that was never
         * written names a nested table at physical 0. */
        if (FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(board->arena,Pml4)) return "NESTED ROOT CHANGED";
        if (board->smp) {
            const char *stale=stock_npt_world_entry_check(&board->smp->world,v->flush_seen,vmcb);
            if (stale) { stock_board_print_stale(board->smp,v); return stale; }
            /* The RTC may have been switched on while every other vCPU was
             * asleep: one of them has to watch the clock while this one runs. */
            const char *cover_stop=stock_vcpu_wait_cover(&board->smp->wait,&waiting);
            if (cover_stop) return cover_stop;
        }
#endif
        FIELD(UINT32,0xc0)=0; /* never reuse cached VMCB fields */
        FIELD(UINT64,ExitCode)=~0ull;
        FIELD(UINT64,Info1)=FIELD(UINT64,Info2)=0;
#if HV_FORCED_EXIT
        /* The count follows the earliest emulated timer edge as this exit's
         * handler left it; unchanged, no register is touched. Before the
         * profile's mark, so that its cost counts as the exit's, and before
         * the lock is given up: the RTC and the board clock are board state. */
        {
            const UINT64 sampled_ns=stock_elapsed_ns(board);
            UINT64 due_ns;
#if HV_STOCK_SMP >= 2
            /* The RTC is the board's: one processor in the guest arms for it. */
            if (board->smp) due_ns=stock_fexit_sooner(stock_apic_deadline(&v->apic),stock_fexit_cover(&board->rtc_cover,v->index,
                stock_fexit_rtc_deadline(board->ports.ram,&board->ports.ioapic,board->rtc_next_ns,sampled_ns),
                board->smp->wait.timekeeper!=STOCK_VCPU_WAIT_NOBODY));
            else
#endif
            due_ns=stock_fexit_deadline(&v->apic,board->ports.ram,&board->ports.ioapic,board->rtc_next_ns,sampled_ns);
            /* An NMI that this entry leaves waiting has no edge of its own. */
            if (stock_event_nmi_waits(&v->events,vmcb) && (!due_ns || due_ns>sampled_ns+STOCK_FEXIT_LOOK_NS))
                due_ns=sampled_ns+STOCK_FEXIT_LOOK_NS;
            { const char *fexit_stop=stock_fexit_replace(board,cpu,due_ns); if (fexit_stop) return fexit_stop; }
        }
#endif
        STOCK_XPROF_ENTER(&v->xprof,&board->clock.floor); /* stock_exit_profile.h: closes the previous exit's interval */
#if HV_FEXIT_EVENTS
        if (stock_fevt_enter(&stock_fevt,vmcb)) { /* the guest asked to hold this entry back */
#if HV_FORCED_EXIT
            stock_fevt_waited(&stock_fevt,stock_fevt_hold(&cpu->fexit,board->clock.epoch));
#endif
        }
#endif
#if HV_STOCK_SMP >= 2
        if (board->smp) {
            /* D: say "in guest", give the lock up, look at the request word once
             * more. A request that came in ends this entry before VMRUN: what
             * stock_event_enter() put into the VMCB stays submitted and a flush
             * request stays set, and the pass is run again. */
            if (!stock_kick_enter_guest(&v->words,stock_board_unlock,board)) {
                const UINT64 abort_tsc=STOCK_XPROF_TSC();
                { const char *lock_stop=stock_board_take(board,v); if (lock_stop) { *held=0; return lock_stop; } }
                STOCK_XPROF_ABORT(&v->xprof,abort_tsc,STOCK_XPROF_TSC());
#if HV_FORCED_EXIT
                /* There is no exit at which the armed vector would go back to
                 * IRR, and the one that ended this entry may be of a higher
                 * class. Only now: the others read this vCPU's IRR and ISR
                 * under the lock (stock_smp_ipi.h, lowest priority). */
                { const char *back_stop=stock_event_hand_back(&v->events,vmcb,&v->apic); if (back_stop) return back_stop; }
#endif
                continue;
            }
        } else STOCK_BOARD_UNLOCK(board);
#if HV_FAULT_SMP == 4
        /* The fault `dropevent`: this entry carries an exception or an NMI and
         * a kick to this processor is outstanding. The event is lost without a
         * trace: it stays booked as submitted, and no EXITINTINFO reports it.
         * An interrupt is left alone, so that the guest's parts before EVENTS,
         * which inject nothing else, run as on the correct board. */
        if (cpu->kick.pending && ((v->events.submitted>>8)&7u)!=StockEvtIntr) FIELD(UINT64,0xa8)=0;
#endif
#else
        STOCK_BOARD_UNLOCK(board);
#endif
#if HV_TSC_PROBE
        stock_tsc_probe_enter(vmcb); /* after the gate: a probe case may change 00Ch and 050h */
#endif
#if HV_FORCED_EXIT
        /* IF = 1 for VMRUN to save (APM vol. 2 p. 986): with V_INTR_MASKING
         * the saved host IF governs physical interrupts while the guest runs
         * (p. 1018). GIF is 0 in the whole loop, so nothing is delivered in
         * L1 (Table 15-10, p. 1015), and #VMEXIT reloads the saved state
         * (p. 991) for CLI to clear. STI's delay of one instruction (vol. 3
         * p. 1807) is over long before VMRUN. */
        const StockFexitPlace entry_place={FIELD(UINT64,Rip),*stock_cpu_gpr(vmcb,frame,4)};
        _enable();
#endif
        StockEntryResult entered=stock_switch_enter(vmcb,board->arena,frame,cpu->ext_host,cpu->banks,cpu->xstate_bytes,cpu->xcr0);
#if HV_FORCED_EXIT
        _disable();
#endif
#if HV_TSC_PROBE
        stock_tsc_probe_exit(vmcb);
#endif
#if HV_FEXIT_EVENTS
        stock_fevt_exit(&stock_fevt,vmcb);
#endif
#if HV_STOCK_SMP >= 2
        /* F: publish "host" and, only after a 61h exit, take the NMI that ended
         * the guest, before the lock. */
        const UINT64 exit_tsc=STOCK_XPROF_TSC();
        if (board->smp) ctx.kick=stock_kick_exited(&v->words,&cpu->kick,FIELD(UINT64,ExitCode),STOCK_KICK_ABSORB_PASSES,StockAbsorbWindow);
#endif
#if HV_FORCED_EXIT
        /* F: only after a 60h exit, take the interrupt that ended the guest
         * (p. 1006), before the lock: the window runs with GIF = 1, and no
         * other processor has to wait for it. A refused entry leaves the code
         * written before it, so it is none. */
#if HV_STOCK_SMP >= 2
        UINT64 wait_tsc=0;
#else
        UINT64 window_tsc=0;
#endif
        if (FIELD(UINT64,ExitCode)==0x60) {
#if HV_STOCK_SMP >= 2
            /* A kick that is pending too is taken in the same window, before
             * the interrupt (Table 8-9, p. 729). It counts as one taken after
             * an exit 61h, and the same check judges it. One that was sent and
             * has not arrived stays outstanding and ends a later run. */
            int64_t nmis=0;
            ctx.took=stock_fexit_take(&cpu->fexit,board->smp ? &nmis : 0);
            if (board->smp) { cpu->kick.taken+=nmis; ctx.kick=stock_kick_check(&cpu->kick); }
#else
            window_tsc=STOCK_XPROF_TSC();
            ctx.took=stock_fexit_take(&cpu->fexit,0);
#endif
            stock_fexit_left(&cpu->fexit,FIELD(UINT64,Rip));
#if HV_DBG_COUNTERS
            ctx.took_at=cpu->fexit.ops->clock(cpu->fexit.ops->context);
#endif
#if HV_STOCK_SMP >= 2
            wait_tsc=STOCK_XPROF_TSC();
#endif
        }
#endif
        { const char *lock_stop=stock_board_take(board,v); if (lock_stop) { *held=0; return lock_stop; } }
#if HV_STOCK_SMP >= 2
        const UINT64 lock_tsc=STOCK_XPROF_TSC();
        /* A waiter can find its turn and miss a flag that a processor without
         * the lock raised just then (stock_board_lock.h): no exit is handled
         * on a stopped board. */
        if (board->smp && stock_board_stop_raised(&board->stop)) return board->stop.reason;
#endif
        if (entered==StockEntryRefused) return "CPU ENTRY REFUSED";
        ++v->run.entries;
#if STOCK_EVENT_KICKS
        /* Before stock_event_exited(), which clears `submitted`. */
        stock_event_kicks_book(&v->run.event_kicks,v->events.submitted,FIELD(UINT64,ExitCode),FIELD(UINT64,0x88));
#if HV_WIRE /* the board's sum is read over the wire only */
        stock_event_kicks_book(&stock_wire_stats.event_kicks,v->events.submitted,FIELD(UINT64,ExitCode),FIELD(UINT64,0x88));
#endif
#endif
        /* Snapshot before emulation, including a terminal fault or refusal. */
        v->run.exitcode=FIELD(UINT64,ExitCode); v->run.info1=FIELD(UINT64,Info1); v->run.info2=FIELD(UINT64,Info2);
        v->run.rip=FIELD(UINT64,Rip); v->run.cs_base=FIELD(UINT64,Cs+8); v->run.rcx=frame[1];
#if HV_STOCK_SMP >= 2
        stock_apstart_exited(v);
#endif
        if (entered==StockEntryFerrFreeze) return "FERR FREEZE";
#if HV_FORCED_EXIT
        /* before stock_event_exited() forgets what this entry injected */
        if (v->run.exitcode==0x60 &&
            stock_fexit_same_rip(&cpu->fexit,v->events.submitted,entry_place,FIELD(UINT64,0x88),
                (StockFexitPlace){v->run.rip,*stock_cpu_gpr(vmcb,frame,4)}) &&
            stock_fexit_unreturned(v->events.submitted,v->apic.isr,v->events.vnmi))
            stock_fexit_now(board,&cpu->fexit,v->events.submitted,v->run.rip);
#endif
        /* The xAPIC model takes over from the processor: TPR from V_TPR,
         * and an offered vector the guest took. An interrupted IDT delivery
         * (EXITINTINFO) is queued for the next entry instead of ending the
         * run (stock_event.h). This runs before the clock sample below
         * changes the xAPIC and before any handler changes RIP or queues an
         * exception. An interrupted INT1 is settled here too, while RIP is
         * still the saved one (stock_event_int1.h). */
        { const char *event_stop=stock_event_exited(&v->events,vmcb,&v->apic);
          stock_event_int1_exit(&v->events,vmcb,board->arena);
          HV_LOG_EVENT( stock_event_trace_exit(&v->events,vmcb,FIELD(UINT64,ExitCode)); );
          if (event_stop) return event_stop; }
#if HV_FORCED_EXIT
        /* A forced exit can come before the guest takes the vector armed for
         * it, and the clock sample below may request one of a higher class. */
        { const char *back_stop=stock_event_hand_back(&v->events,vmcb,&v->apic); if (back_stop) return back_stop; }
#endif
        stock_smp_ipi_merge(message); /* a taken offer is booked now */
        FIELD(UINT8,TlbControl)=0; /* prior request consumed; dispatch may set it again */
        UINT64 reason=FIELD(UINT64,ExitCode);
        ++stock_wire_stats.exits; /* reported by the wire diag op (slot 32) */
#if HV_FORCED_EXIT && HV_DBG_COUNTERS
        stock_fexit_ended(&cpu->fexit,reason);
#endif
#if HV_STOCK_SMP >= 2
#if HV_FORCED_EXIT
        /* the window of step F is work of this exit, not a wait for the lock */
        if (reason==0x60) STOCK_XPROF_EXIT_WINDOW(&v->xprof,reason,exit_tsc,wait_tsc,lock_tsc); else
#endif
        STOCK_XPROF_EXIT_LOCKED(&v->xprof,reason,exit_tsc,lock_tsc); /* per-EXITCODE count; same total as the line above */
#else
#if HV_FORCED_EXIT
        /* the window of step F is work of this exit, not guest time */
        if (reason==0x60) STOCK_XPROF_EXIT_AT(&v->xprof,reason,window_tsc); else
#endif
        STOCK_XPROF_EXIT(&v->xprof,reason); /* per-EXITCODE count; same total as the line above */
#endif
        {
            const char *clock_stop=stock_clock_sample(&board->clock,&cpu->clock);
            if (clock_stop) return clock_stop;
            /* Deliver LAPIC timer edges even while the guest is not halted. */
            const UINT64 now_ns=stock_clock_elapsed_ns(&board->clock);
#if HV_FORCED_EXIT
            stock_fexit_sampled(&cpu->fexit,now_ns); /* before a handler arms or disarms the timer or accounts for its interrupt */
            const UINT64 owed=cpu->fexit.armed;
            if (reason!=0x60 && stock_fexit_lost(&cpu->fexit,now_ns))
                stock_fexit_lost_now(board,&cpu->fexit,owed,now_ns,reason,v->run.rip);
#endif
            if (!stock_apic_advance(&v->apic,now_ns)) return "REFERENCE CLOCK";
            stock_rtc_tick(&board->ports,&v->apic,now_ns,&board->rtc_next_ns);
            stock_ramfb_bind(&board->ports); stock_scanout(now_ns);
#if HV_FEXIT_EVENTS == 2
            stock_fevt_sampled(&stock_fevt,vmcb,&v->apic);
#endif
#if HV_STOCK_SMP >= 2
            if (board->smp) {
                if (cpu->kick_blocked) return "IPI PENDING"; /* the RTC interrupt's kick */
                const char *wake_stop=stock_vcpu_wait_wake_due(&board->smp->wait,now_ns,&waiting);
                if (wake_stop) return wake_stop;
            }
#endif
        }
        HV_LOG_CPU(
        if (stock_probe_trace && stock_trace_exit<600 && reason!=0x6e &&
            !(reason==0x7b && (((FIELD(UINT64,Info1)>>16)&0xffffu)>=0x3f8u) && (((FIELD(UINT64,Info1)>>16)&0xffffu)<=0x3ffu))) {
            stock_trace_exit++;
            stock_uart("HV:EX:"); stock_uart_hex(reason); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
            stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); STOCK_LINE_VCPU(board,v); stock_uart("\r\n");
        }
        );
        UINT32 pc;
        if (!board->sec_ip && reason==0x7b && w01_pc(vmcb,board->arena,&pc) && pc>=STOCK_SEC_XIP_START && pc<STOCK_SEC_XIP_END) {
            board->sec_ip=pc;
            stock_observe("SEC IO PC ",pc); stock_observe("SEC IO INFO ",FIELD(UINT64,Info1));
        }
        /* Vectors 0 and 3 as the entry just left ran with them: the policy
         * rows plus the CR8-write and VINTR / IRET bits stock_event_enter()
         * requested, which stock_cpu_controls_ready() checked before the
         * VMRUN. */
        v->policy[0]=STOCK_POLICY_VECTOR0|(FIELD(UINT32,0)&STOCK_EVENT_DYNAMIC_CR_INTERCEPTS);
        v->policy[3]=STOCK_POLICY_VECTOR3|(FIELD(UINT32,Intercepts)&STOCK_EVENT_DYNAMIC_INTERCEPTS);
#if HV_APSTART_OBSERVE
        stock_apstart_observe_exit(v);
#endif
        StockExitResult result=stock_exit_dispatch(stock_exit_handlers,v->policy,&ctx,vmcb,frame);
        /* A terminal always logs its marker, in every build; resumable
         * observations (an injected #GP or #UD, a zero CPUID answer) are component output
         * (HV_DBG_CPU), throttled per marker name. */
        if (result.marker && (result.outcome==StockOutcomeTerminal || STOCK_MARK_DUE(result.marker)))
            STOCK_MARK(result.marker);
        const char *stop=stock_exit_complete(vmcb,board->features,result,&v->events,&v->apic);
        if (stop) {
            if (result.outcome!=StockOutcomeTerminal) STOCK_MARK("UNH:COMPLETE");
            return stop;
        }
#if HV_DBG_COUNTERS
        if (result.outcome==StockOutcomeAdvance) ++v->run.cpu;
#endif
    }
}

/** Give the board its cold state: the admitted constants and the devices.
 * Call once, on the first processor, after admission and before the first
 * entry.
 * @param board    record to fill; every byte is written, zero first, so
 *                 the cold state does not depend on what the storage held.
 * @param arena    base of the control arena (StockBoard.arena); stored, not
 *                 read or written here.
 * @param features CPUID Fn8000_000A_EDX of the first processor.
 * @param vector5  intercept vector 5 as admitted (stock_cpu_host_ready).
 * @param vcpus    the board's vCPU count, final here: it replaces the cold
 *                 value of the devices' count (StockPeiPorts.vcpus) before
 *                 the guest's ACPI tables are built from it.
 * @param records  storage for `vcpus` router records, cleared here and owned
 *                 by the board afterwards (StockBoard.router).
 * The devices get the cold values of STOCK_PEI_COLD over the board's DRAM
 * descriptor, the clock and serial hooks and, with HV_OUTER_NVME, the disk
 * backend. Also binds the fw_cfg alternate write check
 * (stock_fw_cfg_alt_write), of which the image has one, and builds the
 * guest's ACPI tables. Last, it starts the board clock (stock_clock_start) on
 * the calling processor, so the board's time is zero when this returns; that
 * processor's record `first` receives the reading. Call it directly before
 * the run loop: time that passes between the two is guest time.
 * @return NULL when the board may run. "DISK TIMEOUT" when a disk read made
 *         before the board existed was lost (stock_disk_report), or
 *         stock_acpi_build()'s refusal ("ACPI BLOB CAPACITY"): enter no
 *         guest; the clock is not started then. */
static const char *stock_board_cold(StockBoard *board, StockArena *arena, UINT32 features, UINT32 vector5,
                                    unsigned vcpus, StockSmpIpiVcpu *records, StockCpuClock *first)
{
    static const StockPeiPorts cold=STOCK_PEI_COLD(&stock_ram);
    __stosb((UINT8 *)board,0,sizeof(*board));
    board->arena=arena;
    board->features=features;
    board->vector5=vector5;
    __movsb((UINT8 *)&board->ports,(const UINT8 *)&cold,sizeof(board->ports));
    board->ports.vcpus=(uint16_t)vcpus;
    __stosb((UINT8 *)records,0,(size_t)vcpus*sizeof(*records));
    board->router.count=vcpus;
    board->router.vcpu=records;
    board->ports.elapsed_ns=stock_elapsed_ns; board->ports.clock_context=board; board->ports.serial_tx=stock_uart_tx;
    stock_fw_cfg_alt_write=stock_dxe_ram_write_at;
#ifdef HV_OUTER_NVME
#if HV_STOCK_SMP >= 2
    board->ports.disk_rw=stock_disk_rw_step; stock_disk_lock=&board->lock;
#else
    board->ports.disk_rw=stock_disk_rw;
#endif
    if (onvme_refused) { stock_disk_refused_line(); return onvme_refused; }
#if HV_DBG_DISK
    /* Only these images read the disk before the board runs (l1_handoff.c:
     * the HV:NVME:INIT probe reads). A lost one ends the run here, before the
     * first guest entry. */
    { const char *disk_stop=stock_disk_report(board,NULL); if (disk_stop) return disk_stop; }
#endif
#if HV_FAULT_DISK
#if HV_STOCK_SMP
#error stock_uefi.h: HV_FAULT_DISK is not built with HV_STOCK_SMP
#endif
    onvme_fault_armed=TRUE; /* disk-lost image: from here on, not for the probe reads */
#endif
#endif
    { const char *acpi_stop=stock_acpi_build(board->ports.vcpus); if (acpi_stop) return acpi_stop; }
    stock_clock_start(&board->clock,first);
    return NULL;
}

/** Record of the one board. Static storage, like the two records below. */
static StockBoard stock_board;

/** Record of the first processor: the one that enters run_standalone_l2
 * and runs the board. Static storage, so that it exists in every
 * configuration (with HV_STOCK_SMP off there are no per-processor slot
 * pages). Written once by stock_cpu_bind_first() in run_standalone_l2 and
 * reached only through the pointer that function hands on. */
static StockCpu stock_bsp;

/** Record of the board's first vCPU: the one the first processor runs.
 * Static storage for the same reason. Given its cold state by
 * stock_vcpu_cold_first() in run_standalone_l2, before the cold reset of
 * the control arena, and reached only through the pointer that function
 * hands on. */
static StockVcpu stock_vcpu0;

#if HV_STOCK_SMP < 2
/** The router record of that vCPU: the board has one. */
static StockSmpIpiVcpu stock_message0;
#else
/** What the processors of the board share, and the router records of its
 * vCPUs. Static storage: no EFI call can allocate any more. */
static StockBoardSmp stock_board_smp;

static int stock_board_bindable(void *ctx, uint32_t slot) { (void)ctx; return stock_smp_bindable(slot); }

/** Build the board with one vCPU for every processor that can run one: the
 * first processor's `v`, and one waiting for STARTUP for each bindable slot
 * (stock_smp_bindable). Nothing is released here. With one vCPU the board has
 * no tables (StockBoard.smp stays NULL) and runs as without this step.
 * A processor's APIC ID is the roster's, never its slot or vCPU number: local
 * APIC IDs "must be unique, and need not be consecutive" (Intel MultiProcessor
 * Specification 1.4 §3.6.6, physical p. 33).
 * @param v  vCPU 0, cold, its VMCB complete: the others copy its control area.
 * The other parameters are those of stock_board_cold().
 * @return NULL, or the refusal of stock_board_cold() or stock_vcpu_ready(). */
static const char *stock_board_build(StockBoard *board, StockCpu *cpu, StockVcpu *v, StockArena *arena,
                                     UINT32 features, UINT32 vector5)
{
    StockBoardSmp *smp=&stock_board_smp;
    stock_board_join_number(smp,(uint32_t)stock_smp.cpus,stock_board_bindable,NULL);
    const uint32_t n=smp->count;
    if (n>1) {
        smp->apic_base=__readmsr(STOCK_SMP_APIC_BASE_MSR);
        volatile UINT32 *mmio=smp->apic_base&0x400u ? NULL : (volatile UINT32 *)(UINTN)(smp->apic_base&0x000ffffffffff000ull);
        stock_board_join_vcpu(smp,0,v,cpu,stock_smp.cpu[0].apic_id,mmio,stock_board_lock_clock);
        for (uint32_t k=1;k<n;++k) {
            const UINTN slot=smp->slot_of[k];
            UINT8 *vmcb=stock_smp_page(slot,StockSmpVmcb);
            StockCpu *runs=stock_smp_bind_cpu(slot);
            StockVcpu *other=stock_smp_vcpu(slot);
            stock_board_join_vmcb(vmcb,v->vmcb);
            stock_vcpu_cold_waiting(other,vmcb,(UINT64 *)stock_smp_page(slot,StockSmpFrame),runs->banks,k);
            stock_board_join_vcpu(smp,k,other,runs,stock_smp.cpu[slot].apic_id,mmio,stock_board_lock_clock);
        }
    }
    const char *stop=stock_board_cold(board,arena,features,vector5,n,smp->record,&cpu->clock);
    for (uint32_t k=0;!stop && k<n;++k) stop=stock_vcpu_ready(board,k ? smp->vcpu[k] : v);
    if (!stop && n>1) stock_board_share(board,smp);
    return stop;
}

#if HV_DBG_BOOT
/* Which processor runs which vCPU, for a board with several:
 *   HV:SMP:VCPUS=<n>:ROSTER=<processors>:REFUSED=<r>:SILENT=<s>
 *   HV:SMP:VCPU=<k>:CPU=<slot>:APIC=<APIC ID of that processor>   one per vCPU
 * ROSTER is the sum of the other three, and one more where 255 processors can
 * run a vCPU. REFUSED did not pass admission or its probe; SILENT never
 * published a result. */
static void stock_board_print_vcpus(const StockBoardSmp *smp)
{
    UINTN refused=0, silent=0;
    for (UINTN slot=1;slot<stock_smp.cpus;++slot) {
        if (stock_smp_bindable(slot)) continue;
        if (stock_smp.cpu[slot].state==StockSmpDone) ++refused; else ++silent;
    }
    stock_smp_kv("HV:SMP:VCPUS=",smp->count); stock_smp_kv(":ROSTER=",stock_smp.cpus);
    stock_smp_kv(":REFUSED=",refused); stock_smp_kv(":SILENT=",silent); stock_uart("\r\n");
    for (uint32_t k=0;k<smp->count;++k) {
        stock_smp_kv("HV:SMP:VCPU=",k); stock_smp_kv(":CPU=",smp->slot_of[k]);
        stock_smp_kv(":APIC=",stock_smp.cpu[smp->slot_of[k]].apic_id); stock_uart("\r\n");
    }
}
#endif

/* A processor that runs no vCPU is never left out silently: one line in every
 * image built with HV_STOCK_SMP = 2, which no component gates, when the board
 * has fewer vCPUs than the firmware's tables name enabled processors:
 *   HV:SMP:LEFTOUT:VCPUS=<n>:CPUS=<enabled processors found>[:OFF=<why bring-up is off>]
 * With bring-up off before the tables were read CPUS is 0 and the line comes
 * too, because nobody knows then who is left out. The reason for a single
 * processor is in its HV:SMP:CPU line (HV_DBG_BOOT). The line is about boards
 * that run: a numbered processor that is silent at the join, or refuses its
 * timer, ends the board by a stop that names it (stock_board_join). */
static void stock_board_print_left_out(uint32_t vcpus)
{
    const UINT64 found=(UINT64)(stock_smp.refusal ? stock_smp.census.count : (UINT32)stock_smp.cpus)+stock_smp.census.unaddressable;
    if (found && found<=vcpus) return;
    stock_uart("HV:SMP:LEFTOUT:VCPUS="); stock_uart_hex(vcpus);
    stock_uart(":CPUS="); stock_uart_hex(found);
    if (stock_smp.refusal) { stock_uart(":OFF="); stock_uart(stock_smp.refusal); }
    stock_uart("\r\n");
}

/** Build the board, hand every bindable processor to its loop and wait until
 * each is in its first wait. Call on the first processor, GIF = 0, after
 * stock_smp_start() returned NULL.
 *
 * Every bindable processor is released on every path, because one that is not
 * polls for the rest of the boot (stock_smp.h). When the board could not be
 * built the stop is recorded first, and a released processor parks on it
 * without reading anything else. A processor above the limit of the vCPUs
 * (stock_board_join_number) is released too and parks: nobody waits for it.
 * The wait holds no board lock: a released processor takes that lock on its
 * way into the wait where it reports. A processor that did not arrive is named
 * by the line of
 * stock_board_print_no_answer(); with the stop "REFERENCE CLOCK" that is the
 * one the wait had come to when the clock stood still.
 * @return NULL: run vCPU 0. Else the reason of the stop, which is complete
 *         here: the others are parked or named, and no guest was entered. */
static const char *stock_board_join(StockBoard *board, StockCpu *cpu, StockVcpu *v, StockArena *arena,
                                    UINT32 features, UINT32 vector5)
{
    const char *stop=stock_board_build(board,cpu,v,arena,features,vector5);
    if (stop) {
        (void)stock_board_stop_claim(&board->stop,stop,0);
        (void)_InterlockedExchange(&StockNmiBoardStop,1);
    }
    HV_LOG_BOOT( if (!stop && board->smp) stock_board_print_vcpus(board->smp); ); /* nobody else prints yet */
    if (!stop) stock_board_print_left_out(stock_board_smp.count);
#if HV_FORCED_EXIT
    if (!stop && board->smp) for (uint32_t k=0;k<board->smp->count;++k) {
        board->smp->cpu[k]->fexit.vcpu=(uint8_t)k;
        board->smp->cpu[k]->fexit.numbered=1;
    }
#endif
    for (UINTN slot=1;slot<stock_smp.cpus;++slot)
        if (stock_smp_join(slot) && !stop && slot>stock_board_smp.slot_of[stock_board_smp.count-1]) stock_smp_arrived(slot);
    if (stop || !board->smp) return stop;
    UINTN silent=0;
    stop=stock_smp_join_wait(&silent);
#if HV_FORCED_EXIT && HV_DBG_BOOT
    /* The first one's line came with its setup. The others are asleep, or
     * stopped: a refused one is reported at the end of the stop. */
    if (!stop) for (uint32_t k=1;k<board->smp->count;++k) {
        const StockFexit *s=&board->smp->cpu[k]->fexit;
        if (s->installed && !s->refused) stock_fexit_on(s,!stock_fexit_apic.mmio);
    }
#endif
    if (!stop) return NULL;
    const int stopper=stock_board_stop_claim(&board->stop,stop,0);
    if (stopper) {
        uint32_t k=1;
        while (board->smp->slot_of[k]!=silent) ++k; /* only a numbered slot was released */
        stock_board_print_no_answer(board,k);
#if HV_FORCED_EXIT && HV_DBG_BOOT
        /* How far its timer's setup got: HV:FEXIT:SETUP:STEP=<0 none, 1 APIC,
         * 2 VMCR, 3 TEST>:VCPU=<k> */
        stock_fexit_kv("HV:FEXIT:SETUP:STEP=",board->smp->cpu[k]->fexit.step); stock_fexit_eol(&board->smp->cpu[k]->fexit);
#endif
    } else stop=board->stop.reason;
    stock_board_stop_end(board,cpu,v,stopper);
    return stop;
}

/** The run loop of a released processor (contract: stock_smp.h). A board that
 * was not built has no tables and parks it, and so does one that has no vCPU
 * for it; one that is stopped already parks it through
 * stock_board_stop_end(), with its arrival and its parked mark. A
 * processor whose local APIC is not reached as the first one's is the stop
 * "APIC MODE ROW": the kick messages of the tables have the wrong form for it,
 * so it sends none, its own stop's included. */
__declspec(noreturn) void StockSmpRunAp(UINTN slot)
{
    StockBoard *board=&stock_board;
    const StockBoardSmp *smp=board->smp;
    if (!smp) StockApPark();
    uint32_t k=1;
    while (k<smp->count && smp->slot_of[k]!=slot) ++k;
    if (k==smp->count) StockApPark();
    StockCpu *cpu=smp->cpu[k];
    StockVcpu *v=smp->vcpu[k];
    const char *stop=stock_board_join_apic(smp->apic_base,__readmsr(STOCK_SMP_APIC_BASE_MSR));
    if (stop) {
        cpu->kick_blocked=1;
        stock_board_stop_end(board,cpu,v,stock_board_stop_claim(&board->stop,stop,k));
    }
#if HV_FORCED_EXIT
    /* It can kick, so a refusal here is a stop like any other. */
    else if ((stop=stock_fexit_other_start(&cpu->fexit))!=0)
        stock_board_stop_end(board,cpu,v,stock_board_stop_claim(&board->stop,stop,k));
#endif
    else (void)stock_run_vcpu(board,cpu,v);
    StockApPark();
}
#endif

static uint8_t stock_machine_in8(void *context, uint16_t port) { (void)context; return __inbyte(port); }
static void stock_machine_out8(void *context, uint16_t port, uint8_t value) { (void)context; __outbyte(port,value); }

/** Set the guest's clock to the date in the machine's own clock chip
 * (stock_machine_date.h). Call directly before the board clock starts: the time
 * between the two is missing in the guest's date. One line, with the date the
 * guest starts with as decimal digits:
 *   HV:RTC:DATE=00<YYYYMMDDhhmmss>        (HV_DBG_BOOT)
 * A machine without a date is no stop. The guest then starts at 2000-01-01
 * 00:00:00, and the line, which no component gates, has the bytes as they were
 * read:
 *   HV:RTC:NODATE:WHY=<UPDATE|BATTERY|VALUE>:A=<A>:B=<B>:D=<D>:RAW=<year, month, day, hours, minutes, seconds> */
static void stock_rtc_take_date(Q35LowRam *ram)
{
    static const StockMachinePorts ports={NULL,stock_machine_in8,stock_machine_out8};
    static const UINT8 order[]={9,8,7,4,2,0};
    static const Q35RtcDate fallback={2000,1,1,0,0,0};
    StockMachineClock seen;
    Q35RtcDate date;
    UINT64 digits=0;
    const char *why=stock_machine_date(&ports,&seen,&date);
    if (!why) {
        q35_rtc_start(ram,&date);
        HV_LOG_BOOT(
            digits=ram->cmos[Q35RtcCentury]; /* the guest's clock is cold: BCD, 24 hours */
            for (unsigned i=0;i<sizeof order;++i) digits=digits<<8|ram->cmos[order[i]];
            stock_uart("HV:RTC:DATE="); stock_uart_hex(digits); stock_uart("\r\n");
        );
        return;
    }
    q35_rtc_start(ram,&fallback);
    for (unsigned i=0;i<sizeof order;++i) digits=digits<<8|seen.reg[order[i]];
    stock_uart("HV:RTC:NODATE:WHY="); stock_uart(why); stock_uart(":A="); stock_uart_hex(seen.a);
    stock_uart(":B="); stock_uart_hex(seen.b); stock_uart(":D="); stock_uart_hex(seen.d);
    stock_uart(":RAW="); stock_uart_hex(digits); stock_uart("\r\n");
}

/** Post-ExitBootServices L1 entry. Both reservations were admitted against
 * the outer final memory map. Consume fresh private split flash, cleared
 * DRAM and control pages. No EFI calls. Host port I/O is the serial line, one
 * reading of the clock chip (ports 70h and 71h: stock_rtc_take_date) and,
 * with HV_FORCED_EXIT, the mask registers of the two 8259s (ports 21h and
 * A1h: stock_fexit_setup, stock_fexit_teardown). Restore host software-owned
 * registers, GDTR, HSAVE and EFER before reporting a stop. */
static const char *run_standalone_l2(void *reservation)
{
    StockArena *arena=reservation; /* base of the control arena */
    UINT64 efer;
    const char *reason=w01_host_ready(&efer);
    if (reason) return reason;
    UINT32 vector5;
    if (!stock_cpu_host_ready(&vector5)) return "CPU FLOOR REFUSED";
    StockCpuidMachine machine;
    stock_cpuid_capture(&machine);
    stock_cpuid_take(&machine,&stock_cpuid_image);
    HV_LOG_BOOT( stock_cpuid_boot_line(&machine); );
    if (!stock_ref_clock_available()) return "NO REFERENCE CLOCK";
    int r[4]; __cpuid(r,(int)0x8000000au);
    UINT32 features=(UINT32)r[3];
    if (!(features&(1u<<7))) return "NO DECODE ASSISTS";
    if (!(__readcr4()&(1u<<18))) __writecr4(__readcr4()|(1u<<18));
    if ((_xgetbv(0)&3u)!=3u) _xsetbv(0,3);
    unsigned xs=stock_xstate_cpu_bytes();
    if (!xs) {
        int x[4]; __cpuid(x,1);
        stock_uart("HV:XSTATE:P1ECX="); stock_uart_hex((UINT32)x[2]);
        stock_uart(":P1EDX="); stock_uart_hex((UINT32)x[3]);
        __cpuidex(x,0xd,0);
        stock_uart(":D0EAX="); stock_uart_hex((UINT32)x[0]);
        stock_uart(":D0EBX="); stock_uart_hex((UINT32)x[1]);
        stock_uart(":XCR0="); stock_uart_hex(_xgetbv(0));
        stock_uart("\r\n");
        return "HOST XSTATE LAYOUT";
    }
    UINT64 xcr0=_xgetbv(0);
    StockCpu *cpu=&stock_bsp;
    stock_cpu_bind_first(cpu,arena,xs,xcr0);
    StockVcpu *v=&stock_vcpu0;
    stock_vcpu_cold_first(v,arena);
    StockBoard *board=&stock_board;
    w01_reset_state(arena);
    if (!stock_cpu_controls(v->vmcb,arena,vector5)) return "MSR CONTRACT";
    /* Once per boot, for every vCPU of the board: the intercepts of INVLPGB (bit 0), INVPCID (2) and TLBSYNC (4)
     * that this processor made the board ask for (STOCK_POLICY_VECTOR5_GATED). */
    HV_LOG_CPU( stock_uart("HV:CPU:VECTOR5="); stock_uart_hex(vector5); stock_uart("\r\n"); );
    if (!stock_flash_xip_cold(v->vmcb,arena)) return "COLD FLASH OR NPT";
    reason=stock_memory_first(arena);
    if (reason) return reason;
    stock_xstate_cold(cpu->banks);
    v->frame[2]=stock_cpuid_image.signature; /* RDX after RESET (APM vol. 2 p. 966) */
#ifdef HV_EVENT_FIXTURE
    /* build.cmd ... event-fixture[-negative|-sti]: the audited cold board
     * starts in a fixture guest instead of at the reset vector. Mode 3
     * (EF_MODE_STI) has a blob of its own in event_guest.asm. */
#if HV_EVENT_FIXTURE==3
    reason=event_fixture_cold(v->vmcb,arena,EfStiStart,(UINTN)(EfStiEnd-EfStiStart),EfStiGates,(UINTN)(EfStiGatesEnd-EfStiGates),EF_MODE_STI);
#else
    reason=event_fixture_cold(v->vmcb,arena,EfStart,(UINTN)(EfEnd-EfStart),EfGates,(UINTN)(EfGatesEnd-EfGates),HV_EVENT_FIXTURE);
#endif
    if (reason) return reason;
#endif
#if HV_FAULT_SMP && !defined(STOCK_SMP_FAULT_SWITCHES)
#error stock_uefi.h: HV_FAULT_SMP needs the fault switches of the run loop (STOCK_SMP_FAULT_SWITCHES)
#endif
#ifdef HV_SMP_FIXTURE
    /* build.cmd ... smp-fixture[-absent]: vCPU 0 starts in the fixture guest
     * instead of at the reset vector; the other vCPUs keep the INIT state
     * until the guest starts them (smp_fixture.h). */
    reason=smp_fixture_cold(v->vmcb,v->frame);
    if (reason) return reason;
#endif
#if HV_SMP_STRESS
    /* build.cmd ... smp-stress: the same, with the stress guest, which
     * starts every other vCPU (smp_stress.h). */
    reason=smp_stress_cold(v->vmcb,v->frame);
    if (reason) return reason;
#endif
#if HV_TSC_PROBE
    /* build.cmd ... tsc-probe[-negative]: the audited cold board starts in
     * the probe guest (stock_tsc_probe.h). */
    reason=event_fixture_cold(v->vmcb,arena,TscStart,(UINTN)(TscEnd-TscStart),TscGates,(UINTN)(TscGatesEnd-TscGates),EF_MODE_RUN);
    if (reason) return reason;
#endif
#if HV_FEXIT_EVENTS
    /* build.cmd ... fexit-events[-negative|-lost]: the audited cold board starts in
     * the forced-exit guest (fexit_fixture.h). */
    reason=event_fixture_cold(v->vmcb,arena,FxStart,(UINTN)(FxEnd-FxStart),FxGates,(UINTN)(FxGatesEnd-FxGates),EF_MODE_RUN);
    if (reason) return reason;
#endif
#if HV_RESET_FIXTURE
    /* build.cmd ... reset-fixture[-...]: the audited cold board starts in the
     * guest that asks for a reset; RCX is the way it takes. */
    reason=event_fixture_cold(v->vmcb,arena,RfStart,(UINTN)(RfEnd-RfStart),RfGates,(UINTN)(RfGatesEnd-RfGates),EF_MODE_RUN);
    if (reason) return reason;
    *stock_cpu_gpr(v->vmcb,v->frame,1)=HV_RESET_FIXTURE;
#endif
#if HV_BREAKPOINTS
    /* build.cmd ... breakpoints[-negative]: the audited cold board starts in
     * the breakpoint guest (breakpoint_guest.asm). */
    reason=event_fixture_cold(v->vmcb,arena,BpStart,(UINTN)(BpEnd-BpStart),BpGates,(UINTN)(BpGatesEnd-BpGates),EF_MODE_RUN);
    if (reason) return reason;
#endif
    UINT8 gdtrs[20];
    if (!W01PrepareHostGdt(cpu->host_gdt,gdtrs)) return "HOST GDT";
    const UINT64 cr2=__readcr2(), dr0=__readdr(0), dr1=__readdr(1), dr2=__readdr(2), dr3=__readdr(3),
                 dr6=__readdr(6), dr7=__readdr(7);
    __writemsr(MSR_EFER,efer|SVME|0x800);
    UINT64 hsave=__readmsr(MSR_HSAVE);
    __svm_clgi(); W01LoadGdtr(gdtrs+10);
    __writemsr(MSR_HSAVE,(UINTN)cpu->hsave);
    reason=stock_smp_start(v->vmcb,arena); /* HOOK: failed BSP HSAVE restoration permits cleanup only. */
#if HV_FORCED_EXIT
    /* Before the board clock starts: the rate measurement is no guest time.
     * A refusal is a stop before the first entry. */
    if (!reason) {
        reason=stock_fexit_host_start(&cpu->fexit);
#if HV_STOCK_SMP >= 2
        /* The others poll for the join, which a refusal skips. Released on a
         * board that was not built, they park. */
        if (reason) for (UINTN slot=1;slot<stock_smp.cpus;++slot) (void)stock_smp_join(slot);
#endif
    }
#endif
    if (!reason) stock_rtc_take_date(&stock_ram);
#if HV_STOCK_SMP >= 2
    if (!reason) reason=stock_board_join(board,cpu,v,arena,features,vector5);
#else
    if (!reason) reason=stock_board_cold(board,arena,features,vector5,1,&stock_message0,&cpu->clock);
    if (!reason) reason=stock_vcpu_ready(board,v);
#endif
    if (!reason) reason=stock_run_vcpu(board,cpu,v);
#if HV_FORCED_EXIT
    stock_fexit_end(&cpu->fexit,board->clock.epoch); /* GIF still 0: the host's interrupt sources as before the run */
#endif
    __writecr2(cr2);
    __writedr(0,dr0); __writedr(1,dr1); __writedr(2,dr2); __writedr(3,dr3);
    __writedr(6,dr6); __writedr(7,dr7); /* last: it may enable the others */
    __writemsr(MSR_HSAVE,hsave); W01LoadGdtr(gdtrs);
    /* HOOK: VM_CR as it was; empty unless HV_STOCK_SMP = 2. Before STGI, which
     * releases a held INIT: what that INIT does is R_INIT's to decide (AMD APM
     * vol. 2, 24593 Rev. 3.46, Table 15-12, physical p. 1021; §15.30.1,
     * physical p. 1070). EFER comes last: with EFER.SVME clear, STGI is #UD on
     * a processor that has neither SKINIT nor SVM-Lock (vol. 2 §15.4, physical
     * p. 984; §15.31, physical p. 1073; vol. 3, 24594 Rev. 3.39, STGI, physical
     * p. 1809). */
    stock_smp_leave();
    __svm_stgi(); __writemsr(MSR_EFER,efer);
    STOCK_XPROF_STOP(&v->xprof); /* serial HV:XPROF table of the whole run */
#if HV_STOCK_SMP >= 2
    v=stock_board_stopped_vcpu(board,v);
#endif
    HV_LOG_NPT( if (stock_lazy_shadow_restarts) { /* all of them; HV:NPT:INTSHADOW lines exist for the first few only */
        stock_uart("HV:NPT:INTSHADOW:TOTAL="); stock_uart_hex(stock_lazy_shadow_restarts); stock_uart("\r\n");
    } );
    pkg_observe("ENTRIES ",v->run.entries);
    if (v->run.entries) {
        pkg_observe("EXIT ",v->run.exitcode); pkg_observe("INFO1 ",v->run.info1);
        pkg_observe("INFO2 ",v->run.info2); pkg_observe("RIP ",v->run.rip);
        pkg_observe("CS BASE ",v->run.cs_base); pkg_observe("RCX ",v->run.rcx);
    }
#if HV_DBG_COUNTERS
    pkg_observe("IO EXITS ",v->run.io); pkg_observe("NPF EXITS ",v->run.npf); pkg_observe("CPU RETIRED ",v->run.cpu);
#endif
    return reason;
}
#endif
