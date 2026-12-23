/* Host check of the run loop of a board with two vCPUs (firmware/stock_uefi.h
 * with HV_STOCK_SMP = 2): the kick, the given-up entry, the NMI exit and the
 * board lock between them.
 *
 * One thread runs vCPU 0's loop. The other processor is scripted: it acts at
 * the seams of that loop, with the firmware's own sender functions: after a
 * release of the board lock (STOCK_BOARD_UNLOCKED), in the guest (the entry
 * hook), in the host side of an exit (the display hook) and at a reading of
 * the reference counter. So every run is the same. No processor is started and
 * no guest instruction runs.
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_run_smp_test.c
 * With /DHV_FAULT_SMP=1 to 6 the loop is the one of that fault image, and the
 * one test that runs is of the fault: 1 to 3 stop by their name, 4 loses an
 * event, 5 keeps an interrupt request across an INIT, 6 leaves out a flush.
 * With /DHV_FAULT_REG=1 it is the loop of the image `wrongfault`, and the one
 * test is of an exception in real mode. With /DHV_FAULT_CLOCK=2 it is the loop
 * of the image `clock-fault-cross`, and the one test is of the late TSC.
 * With /DHV_APSTART_OBSERVE=1 it is the loop of the observation image of the
 * processor start.
 */
#define HV_STOCK_SMP 2
#if defined(HV_FAULT_SMP) && HV_FAULT_SMP >= 4
#define HV_SMP_STRESS 1 /* these fault images exist with this guest only */
#elif (defined(HV_FAULT_SMP) && HV_FAULT_SMP) || (defined(HV_FAULT_REG) && HV_FAULT_REG)
#define HV_SMP_FIXTURE 1
#endif
static void seam_unlock(void);
#define STOCK_BOARD_UNLOCKED(board) ((void)(board), seam_unlock())
static void seam_taken(void);
#define STOCK_BOARD_TAKEN(board) ((void)(board), seam_taken())
/* The exchange that clears a request word (stock_vcpu_take): another processor
 * can act just before it. */
#include <Uefi.h> /* before the compiler's headers, as in the harness */
#include <intrin.h>
static void (*on_exchange)(void);
static __int64 seam_exchange(volatile __int64 *word, __int64 value)
{
    if (on_exchange) on_exchange();
    return _InterlockedExchange64(word,value);
}
#define _InterlockedExchange64 seam_exchange
/* A locked OR: another processor can store to the same word just before it. */
static void (*on_or)(volatile __int64 *word);
static __int64 seam_or(volatile __int64 *word, __int64 bits)
{
    if (on_or) on_or(word);
    return _InterlockedOr64(word,bits);
}
#define _InterlockedOr64 seam_or
/* The TSC, which the record of the longest hold is measured with: one tick for
 * each reading, and what a test adds. */
static UINT64 tsc_now;
UINT64 seam_tsc(void) { return ++tsc_now; }
#define __rdtsc() seam_tsc()
#include "stock_vcpu_harness.h"
#ifdef HV_SMP_FIXTURE
/* smp_guest.asm's; only run_standalone_l2 names them. */
const UINT8 SfStart[1]={0}, SfEnd[1]={0}, SfApStart[1]={0}, SfApLate[1]={0};
const SmpFixtureGate SfGates[1]={{0}}, SfGatesEnd[1]={{0}};
#endif
#if HV_SMP_STRESS
/* The same of smp_stress_guest.asm. */
const UINT8 SsStart[1]={0}, SsEnd[1]={0}, SsApStart[1]={0}, SsApLate[1]={0};
const SmpFixtureGate SsGates[1]={{0}}, SsGatesEnd[1]={{0}};
#endif

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
#define GP UINT64_C(0x80000b0d)
enum { Vector=0x51 };

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 page0[EFI_PAGE_SIZE], page1[EFI_PAGE_SIZE];
static _Alignas(4096) StockXstatePair banks1;
static UINT64 frame1[14];
static StockBoard board;
static StockBoardSmp smp;
static StockCpu cpu[2];
static StockVcpu vcpu[2];
static StockSmpCpu records[2]; /* the stop reads a silent processor's mark here */

static int bindable(void *ctx, uint32_t slot) { (void)ctx; (void)slot; return 1; }
static uint64_t clock_of(void *ctx) { (void)ctx; return stock_clock_read(); }

static void (*on_unlock)(void);
static unsigned unlocks, unlock_limit;
static void seam_unlock(void)
{
    if (++unlocks>unlock_limit) { fprintf(stderr,"the loop gives the lock up without end\n"); exit(1); }
    if (on_unlock) on_unlock();
}

static unsigned sends, icr_waits;
static int icr_busy;
static void (*on_send)(void); /* the processor of vCPU 1 gets its message */
static int message_ready(void *ctx) { (void)ctx; ++icr_waits; return !icr_busy; }
/* Only a message to vCPU 0 reaches the processor under test. */
static void message_send(void *ctx)
{
    ++sends;
    if (ctx==&smp.ipi[0]) harness_nmi_pending=1;
    else if (on_send) on_send();
}
static const StockKickOps test_ops={message_ready,message_send};
/* The other processor rings vCPU 0, as a sender does after it wrote what the
 * bit refers to. */
static StockKickSendResult ring(void)
{
    return stock_kick(&vcpu[0].words,&cpu[0].kick,STOCK_REQ_EVENT,&test_ops,&smp.ipi[0]);
}

static void (*on_taken)(void);
static void seam_taken(void) { if (on_taken) on_taken(); }

/* The guest's own page tables: the xAPIC page and the AHCI registers, one to one. */
#define AhciBar UINT32_C(0xc0000000)
static void guest_tables(void)
{
    UINT8 *vmcb=page0;
    UINT64 *table=(UINT64 *)harness_ram(0x1000,0x3000);
    memset(table,0,0x3000);
    table[0]=0x2003; table[512+3]=0x3003;
    table[1024+((STOCK_APIC_BASE>>21)&511)]=(STOCK_APIC_BASE&~UINT64_C(0x1fffff))|0x83;
    table[1024]=(UINT64)AhciBar|0x83;
    FIELD(UINT64,Cr3)=0x1000;
}

/* A board of one or two vCPUs, ready to run vCPU 0. */
static int setup(unsigned vcpus)
{
    on_unlock=0; on_taken=0; on_exchange=0; on_or=0; on_send=0;
    stock_apstart_grant_count=0;
    unlocks=0; unlock_limit=64; sends=0; icr_waits=0; harness_on_sleep=0; icr_busy=0;
    harness_on_entry=0; harness_on_ramfb=0; harness_on_clock=0; harness_nmi_pending=0; harness_serial[0]=0;
#if HV_DBG_NPT
    stock_npf_again_lines=0; stock_npf_resumes=0; stock_mmio_walk_logs=0;
#endif
    if (harness_arena_cold(page0,arena)) return 0;
    memset(&smp,0,sizeof smp);
    stock_smp.cpu=records; stock_smp.cpus=2; StockNmiBoardStop=0;
    if (stock_board_join_number(&smp,vcpus,bindable,0)) return 0;
    stock_cpu_bind_first(&cpu[0],arena,HarnessXstateBytes,harness_xcr0);
    stock_cpu_bind_first(&cpu[1],arena,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&vcpu[0],arena);
    vcpu[0].vmcb=page0;
    stock_board_join_vcpu(&smp,0,&vcpu[0],&cpu[0],10,0,clock_of);
    if (vcpus>1) {
        stock_board_join_vmcb(page1,page0);
        stock_vcpu_cold_waiting(&vcpu[1],page1,frame1,&banks1,1);
        stock_board_join_vcpu(&smp,1,&vcpu[1],&cpu[1],20,0,clock_of);
    }
    if (stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,smp.count,smp.record,&cpu[0].clock)) return 0;
    if (vcpus>1) { stock_board_share(&board,&smp); smp.ops=test_ops; }
    guest_tables();
    for (unsigned k=0;k<smp.count;++k) if (stock_vcpu_ready(&board,&vcpu[k])) return 0;
    return 1;
}

static void cpuid0(UINT8 *vmcb, UINT64 *frame) { *stock_cpu_gpr(vmcb,frame,0)=0; }
static const HarnessExit nmi_exit[1]={{0x61,0,0,0,0}};
static const HarnessExit two_cpuid[2]={{0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0}};

/* With one vCPU nothing of the kick runs: the request word is not read, no
 * window takes the NMI and an NMI exit is refused as before. */
static int one_vcpu(void)
{
    CHECK(setup(1));
    harness_nmi_pending=1;
    vcpu[0].words.request=STOCK_REQ_EVENT; /* were it read, the entry would be given up */
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],nmi_exit,1);
    CHECK(stop && !strcmp(stop,stock_exit_find(0x61)->name) && harness_entries==1);
    CHECK(harness_nmi_pending==1 && !cpu[0].kick.taken && vcpu[0].words.request==STOCK_REQ_EVENT);
    return 0;
}

/* CPUID says how many processors the board has, not which one asks: vCPU 0
 * reads the count of its board in leaf 1, EBX[23:16]. */
static void cpuid1(UINT8 *vmcb, UINT64 *frame) { *stock_cpu_gpr(vmcb,frame,0)=1; }
static int count_is_the_boards(void)
{
    static const HarnessExit script[1]={{0x72,0,0,2,cpuid1}};
    for (unsigned n=1;n<=2;++n) {
        CHECK(setup(n));
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,1);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK((UINT32)vcpu[0].frame[0]==(n<<16|0x800u));
    }
    return 0;
}

static StockKickSendResult rang;
static StockVcpuState state_seen;
static unsigned lock_held_in_guest;
static void ring_in_first_guest(unsigned n)
{
    if (board.lock.next!=board.lock.serving) ++lock_held_in_guest;
    if (!n) { state_seen=(StockVcpuState)vcpu[0].words.state; rang=ring(); }
}
/* A kick ends the guest, the window takes its NMI and the loop goes on. */
static int kick_in_guest(void)
{
    static const HarnessExit script[2]={{0x61,0,0,0,0},{0x72,0,0,2,cpuid0}};
    CHECK(setup(2));
    harness_on_entry=ring_in_first_guest; lock_held_in_guest=0;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,2);
    CHECK(state_seen==StockVcpuInGuest && rang==StockKickSent && sends==1 && !lock_held_in_guest);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3 && vcpu[0].run.entries==3);
    CHECK(!harness_nmi_pending && !cpu[0].kick.pending && cpu[0].kick.taken==1 && cpu[0].kick.sent==1);
    CHECK(vcpu[0].words.state==StockVcpuHost && !vcpu[0].words.request);
    return 0;
}

/* Another processor holds the lock while this vCPU leaves the guest. */
static StockBoardLockWaiter other;
static int other_holds;
static uint32_t taken_while_waiting;
static void hold_from_the_guest(unsigned n)
{
    if (n) return;
    stock_board_lock_draw(&board.lock,&other,1,0); other_holds=1;
    (void)ring();
}
static unsigned held_readings;
/* At the waiter's second clock reading: its first poll finds the lock held. */
static void look_and_release(void)
{
    if (!other_holds || ++held_readings<2) return;
    other_holds=0;
    state_seen=(StockVcpuState)vcpu[0].words.state; taken_while_waiting=(uint32_t)cpu[0].kick.taken;
    stock_board_lock_release(&board.lock);
}
static unsigned early_takes;
static void taken_early(void) { if (other_holds) ++early_takes; }
/* "Host" is published and the NMI is taken before the lock is waited for: a
 * holder that posts to this vCPU meanwhile sends nothing. The run begins at
 * lock ticket `first`: every exit of every vCPU draws one of 32 bits, so a long
 * run wraps them. */
static int exit_while_held(uint32_t first)
{
    static const HarnessExit script[2]={{0x61,0,0,0,0},{0x72,0,0,2,cpuid0}};
    CHECK(setup(2));
    board.lock.next=board.lock.serving=(long)first;
    harness_on_entry=hold_from_the_guest; harness_on_clock=look_and_release; other_holds=0; state_seen=StockVcpuInGuest;
    on_taken=taken_early; early_takes=0; held_readings=0;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,2);
    harness_on_clock=0;
    CHECK(state_seen==StockVcpuHost && taken_while_waiting==1 && other.ticket==first+1u && !early_takes);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3);
    /* One take to start, the other processor's, one after each VMRUN. */
    CHECK((uint32_t)harness_lock_after.next==first+5u && harness_lock_after.serving==harness_lock_after.next);
    return 0;
}

/* The number of entries ends nothing. From just below 2^26, where the loop once
 * stopped, and from just below 2^32 the guest goes on, and the counts of its
 * exits go on with it: its own, the board's and the profile's sum over the
 * vCPUs. */
static int entries_without_end(void)
{
    static const UINT64 starts[2]={67108862,UINT64_C(0xfffffffe)};
    static const HarnessExit script[4]={{0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0}};
    for (unsigned i=0;i<2;++i) for (unsigned n=1;n<=2;++n) {
        const UINT64 from=starts[i], all=n*from+5;
        CHECK(setup(n));
        stock_wire_stats.exits=n*from;
        for (unsigned k=0;k<n;++k) {
            vcpu[k].run.entries=from;
#if HV_WITH_EXIT_PROFILE
            vcpu[k].xprof.live.kind[0x72].count=from;
#endif
        }
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,4);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==5);
        CHECK(vcpu[0].run.entries==from+5 && vcpu[0].run.exitcode==~0ull && stock_wire_stats.exits==all);
        CHECK(n==1 || vcpu[1].run.entries==from);
#if HV_WITH_EXIT_PROFILE
        const StockXprofSet timelines={smp.timeline,n};
        UINT64 meta[STOCK_XPROF_META_SMP_COUNT];
        stock_xprof_window_meta(&timelines,&vcpu[0].xprof,0,stock_wire_stats.exits,meta);
        CHECK(meta[STOCK_XPROF_META_TOTAL_EXITS]==all && meta[STOCK_XPROF_META_SUM_COUNTS]==all);
#endif
#if HV_DBG_BOOT
        for (unsigned k=0;n==2 && k<n;++k) {
            char line[80];
            (void)snprintf(line,sizeof line,"HV:SMP:RUN:VCPU=%016X:ENTRIES=%016llX:",k,(unsigned long long)vcpu[k].run.entries);
            CHECK(strstr(harness_serial,line));
        }
#endif
    }
    return 0;
}

/* A kick after the lock is given up and before VMRUN. */
static void ring_at_second_release(void)
{
    if (unlocks==2) { state_seen=(StockVcpuState)vcpu[0].words.state; rang=ring(); }
}
/* The first exit is a kick that cut the delivery of a #GP short. */
static void nmi_in_delivery(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,0x88)=GP; }
static void ask_flush(void) { UINT8 *vmcb=page0; if (harness_entries==1) FIELD(UINT8,TlbControl)=StockTlbAsid; }
static UINT64 injected, submitted;
static UINT8 flush_at_entry;
static void around_the_given_up_entry(unsigned n)
{
    UINT8 *vmcb=page0;
    if (!n) (void)ring();
    if (n==1) { injected=FIELD(UINT64,0xa8); submitted=vcpu[0].events.submitted; flush_at_entry=FIELD(UINT8,TlbControl); }
}
/* An entry given up before VMRUN keeps the event it had submitted and the
 * flush request, is booked in the profile, and is decided again. */
static int given_up_entry(void)
{
    static const HarnessExit script[3]={{0x61,0,0,0,nmi_in_delivery},{0x61,0,0,0,0},{0x72,0,0,2,cpuid0}};
    CHECK(setup(2));
    harness_on_entry=around_the_given_up_entry; harness_on_ramfb=ask_flush; on_unlock=ring_at_second_release;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,3);
    /* Release 1 is before the first VMRUN, release 2 belongs to the entry that is given up. */
    CHECK(state_seen==StockVcpuInGuest && rang==StockKickSent);
    CHECK(injected==GP && submitted==GP && flush_at_entry==StockTlbAsid);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==4 && vcpu[0].run.entries==4);
    CHECK(cpu[0].kick.sent==2 && cpu[0].kick.taken==2 && !cpu[0].kick.pending);
#if STOCK_EVENT_KICKS
    /* The event is booked once, for the entry that ran. */
    CHECK(vcpu[0].run.event_kicks.injected==1 && vcpu[0].run.event_kicks.kicked==1 && !vcpu[0].run.event_kicks.cut);
#endif
#if HV_WITH_EXIT_PROFILE
    CHECK(vcpu[0].xprof.live.kind[STOCK_XPROF_ABORTED].count==1);
#endif
    return 0;
}

#if STOCK_EVENT_KICKS
/* The counter of the entries with an injected event: the event a kick cut
 * short is injected again and the kick of that entry finds it delivered, then
 * one ends in an exit of its own. The first exit reports an interrupted
 * delivery of an entry that injected nothing, which is not counted. */
static void ring_three_times(unsigned n) { if (n<3) (void)ring(); }
static int events_met_by_kicks(void)
{
    static const HarnessExit script[6]={{0x61,0,0,0,nmi_in_delivery},{0x61,0,0,0,nmi_in_delivery},{0x61,0,0,0,0},
                                        {0x4d,0,0,0,0},{0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0}};
    CHECK(setup(2));
    stock_wire_stats.event_kicks=(StockEventKicks){100,100,100};
    harness_on_entry=ring_three_times;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,6);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==7);
    const StockEventKicks *own=&vcpu[0].run.event_kicks, *all=&stock_wire_stats.event_kicks;
    CHECK(own->injected==3 && own->kicked==2 && own->cut==1);
    /* The board's sum is read over the wire only. */
    CHECK(HV_WIRE ? all->injected==103 && all->kicked==102 && all->cut==101 : all->injected==100 && all->kicked==100 && all->cut==100);
    CHECK(!vcpu[1].run.event_kicks.injected);
    return 0;
}
#endif

/* The stop of a processor that does not hold the lock, raised while this one
 * handles an exit: no further VMRUN. */
static void stop_in_host(void) { if (harness_entries==1) (void)stock_board_stop_claim(&board.stop,"OTHER PROCESSOR",1); }
static int stop_at_the_top(void)
{
    CHECK(setup(2));
    harness_on_ramfb=stop_in_host;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,2);
    CHECK(stop && !strcmp(stop,"OTHER PROCESSOR") && harness_entries==1);
    return 0;
}

/* The same stop, raised just as this vCPU gets the lock back after its first
 * VMRUN: the exit is not handled. */
static unsigned takes;
static void stop_at_the_retake(void) { if (++takes==2) (void)stock_board_stop_claim(&board.stop,"OTHER PROCESSOR",1); }
static int stop_as_the_lock_comes_back(void)
{
    CHECK(setup(2));
    takes=0; on_taken=stop_at_the_retake;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,2);
    CHECK(stop && !strcmp(stop,"OTHER PROCESSOR") && harness_entries==1 && !vcpu[0].run.entries);
    return 0;
}

/* The same stop, raised while this vCPU is between two steps of its pass. Who
 * raises it does not hold the lock, reads "host" and sends nothing; the exchange
 * then clears the STOP. Only the flag is left to say it. */
static void stop_at_the_exchange(void)
{
    on_exchange=0;
    (void)stock_board_stop_claim(&board.stop,"OTHER PROCESSOR",1);
    rang=stock_kick(&vcpu[0].words,&cpu[0].kick,STOCK_REQ_STOP,&test_ops,&smp.ipi[0]);
}
static int stop_before_the_exchange(void)
{
    CHECK(setup(2));
    on_exchange=stop_at_the_exchange; rang=StockKickSent;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,2);
    CHECK(rang==StockKickNotNeeded && stop && !strcmp(stop,"OTHER PROCESSOR") && !harness_entries);
    return 0;
}

static void foreign_nmi(unsigned n) { if (!n) harness_nmi_pending=1; }
/* An NMI nobody here sent, and an NMI exit whose NMI the window never takes. */
static int other_nmis(void)
{
    CHECK(setup(2));
    harness_on_entry=foreign_nmi;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],nmi_exit,1);
    CHECK(stop && !strcmp(stop,"PHYSICAL NMI") && harness_entries==1);
    CHECK(setup(2));
    stop=harness_run(&board,&cpu[0],&vcpu[0],nmi_exit,1);
    CHECK(stop && !strcmp(stop,"NMI NOT TAKEN") && harness_entries==1);
    return 0;
}

static StockVcpu vcpu_at_release;
static UINT8 vmcb_at_release[EFI_PAGE_SIZE];
static unsigned moved;
static void remember(void) { vcpu_at_release=vcpu[0]; memcpy(vmcb_at_release,page0,sizeof vmcb_at_release); }
static void compare(unsigned n)
{
    (void)n;
    if (memcmp(&vcpu_at_release,&vcpu[0],sizeof vcpu[0]) || memcmp(vmcb_at_release,page0,sizeof vmcb_at_release)) ++moved;
}
/* The release is the last thing before VMRUN: whoever takes the lock then
 * finds nothing of this vCPU still changing. */
static int nothing_after_the_release(void)
{
    CHECK(setup(2));
    vcpu[0].apic.svr=0x1ff; vcpu[0].apic.irr[Vector>>5]=1u<<(Vector&31); /* the first entry arms it */
    on_unlock=remember; harness_on_entry=compare; moved=0;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,2);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3 && !moved);
    return 0;
}

static unsigned clock_reads;
static void jump_after_first_read(void) { if (++clock_reads==2) harness_clock+=60000000; }
/* A holder that never releases: the stop, and no guest. */
static int lock_never_freed(void)
{
    static StockBoardLockWaiter holder;
    CHECK(setup(2));
    stock_board_lock_draw(&board.lock,&holder,1,0);
    clock_reads=0; harness_on_clock=jump_after_first_read; harness_entries=0; harness_exits=0;
    const char *stop=stock_run_vcpu(&board,&cpu[0],&vcpu[0]);
    harness_on_clock=0;
    CHECK(stop && !strcmp(stop,"BOARD LOCK TIMEOUT") && !harness_entries && !unlocks);
    CHECK((uint32_t)board.lock.next-(uint32_t)board.lock.serving==2);
    return 0;
}

/* The entry is given up and the lock does not come back: another processor has
 * stopped the board, or holds the lock for good. The run ends without the lock,
 * without a VMRUN, and releases nothing. */
static int never_freed;
static void act_at_the_first_release(void)
{
    static StockBoardLockWaiter holder;
    if (unlocks!=1) return;
    (void)ring();
    if (!never_freed) { (void)stock_board_stop_claim(&board.stop,"OTHER PROCESSOR",1); return; }
    stock_board_lock_draw(&board.lock,&holder,1,0);
    clock_reads=0; harness_on_clock=jump_after_first_read;
}
static int refused_after_a_given_up_entry(void)
{
    for (never_freed=0;never_freed<2;++never_freed) {
        CHECK(setup(2));
        on_unlock=act_at_the_first_release; harness_entries=0; harness_exits=0;
        const char *stop=stock_run_vcpu(&board,&cpu[0],&vcpu[0]);
        harness_on_clock=0;
        CHECK(stop && !strcmp(stop,never_freed ? "BOARD LOCK TIMEOUT" : "OTHER PROCESSOR") && !harness_entries);
        CHECK(unlocks==1 && (uint32_t)board.lock.next-(uint32_t)board.lock.serving==(never_freed ? 2u : 1u));
    }
    return 0;
}

/* The guest executes HLT with the given IF. */
static void halt_on(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Flags)=0x202; }
static void halt_off(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Flags)=0x2; }
static const HarnessExit hlt_on[1]={{0x78,0,0,1,halt_on}};
static const HarnessExit hlt_off[1]={{0x78,0,0,1,halt_off}};

/* vCPU 1 runs a guest elsewhere: the board is alive while vCPU 0 waits. */
static void second_runs(void)
{
    smp.record[1].life=StockVcpuStarted;
    vcpu[1].words.state=StockVcpuInGuest;
}
/* vCPU 1 is halted and asleep, with the given timer deadline. */
static void second_sleeps(UINT64 deadline_ns)
{
    smp.record[1].life=StockVcpuStarted;
    vcpu[1].halted=1; vcpu[1].deadline_ns=deadline_ns;
    vcpu[1].words.state=StockVcpuAsleep;
}
static void rtc_on(void)
{
    board.ports.ram->cmos[0x0b]=0x42; board.ports.ram->cmos_written[0x0b]=1;
}

/* vCPU 1's loop on the board as it is, in the processor state vCPU 0 has now.
 * Its processor parks and does not return; the result is the board's stop. As
 * after harness_run(), the board's lock and stop record are cold again. */
static const char *run_second(const HarnessExit *script, unsigned exits)
{
    memcpy(page1+Es,page0+Es,EFI_PAGE_SIZE-Es);
    smp.record[1].life=StockVcpuStarted;
    harness_script=script; harness_exits=exits; harness_entries=0;
    if (setjmp(harness_parked)) {
        const char *const stop=board.stop.reason;
        memset(&board.lock,0,sizeof board.lock); memset(&board.stop,0,sizeof board.stop);
        return stop;
    }
    (void)stock_run_vcpu(&board,&cpu[1],&vcpu[1]);
    return "THE OTHER PROCESSOR RETURNS";
}

static unsigned sleeps;
static UINT64 injected_at_wake;
static UINT32 control_at_wake;
static void look_at_wake(unsigned n)
{
    UINT8 *vmcb=page0;
    if (n==1) { injected_at_wake=FIELD(UINT64,0xa8); control_at_wake=FIELD(UINT32,IntControl); }
}
static void message_while_asleep(void)
{
    if (++sleeps>4) { fprintf(stderr,"the sleeper never wakes\n"); exit(1); }
    state_seen=(StockVcpuState)vcpu[0].words.state;
    if (board.lock.next!=board.lock.serving) ++lock_held_in_guest;
    stock_smp_ipi_request(&smp.record[0],Vector);
    rang=ring();
}
/* A message wakes a halted vCPU out of its sleep; the next entry has it. */
static int wake_by_message(void)
{
    CHECK(setup(2));
    second_runs(); vcpu[0].apic.svr=0x1ff;
    sleeps=0; lock_held_in_guest=0; harness_on_sleep=message_while_asleep; harness_on_entry=look_at_wake;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    CHECK(sleeps==1 && state_seen==StockVcpuAsleep && rang==StockKickSent && !lock_held_in_guest);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
    CHECK((control_at_wake&StockEvtVIrq) && ((control_at_wake&StockEvtVPrio)>>16)==(Vector>>4));
    CHECK(!vcpu[0].halted && !harness_nmi_pending && smp.wait.timekeeper==STOCK_VCPU_WAIT_NOBODY);
    CHECK(cpu[0].kick.taken==1 && !cpu[0].kick.pending);
    return 0;
}

/* A stop raised just as the woken sleeper gets the lock back: no sample, no
 * entry. */
static unsigned binds_at_claim;
static void stop_at_the_wake(void)
{
    if (++takes==3) { (void)stock_board_stop_claim(&board.stop,"OTHER PROCESSOR",1); binds_at_claim=harness_ramfb_binds; }
}
static int stop_as_a_sleeper_wakes(void)
{
    CHECK(setup(2));
    second_runs(); vcpu[0].apic.svr=0x1ff;
    sleeps=0; takes=0; on_taken=stop_at_the_wake; harness_on_sleep=message_while_asleep;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    CHECK(sleeps==1 && stop && !strcmp(stop,"OTHER PROCESSOR") && harness_entries==1 && harness_ramfb_binds==binds_at_claim);
    return 0;
}

/* The same message, sent the moment the sleeper gives the lock up: the sender
 * must see that it has to kick. */
static void message_at_release(void)
{
    if (vcpu[0].halted && !sends) { stock_smp_ipi_request(&smp.record[0],Vector); rang=ring(); }
}
static int wake_at_release(void)
{
    CHECK(setup(2));
    second_runs(); vcpu[0].apic.svr=0x1ff;
    rang=StockKickNotNeeded; sleeps=0; harness_on_sleep=message_while_asleep; on_unlock=message_at_release;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    CHECK(rang==StockKickSent && !sleeps);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
    return 0;
}

static void nmi_while_asleep(void)
{
    if (++sleeps>4) { fprintf(stderr,"the sleeper never wakes\n"); exit(1); }
    vcpu[0].apic.nmi=1;
    rang=ring();
}
/* With IF = 0 a vector does not wake it; an NMI does, and is injected. */
static void vector_then_nmi(void)
{
    if (!sleeps) { ++sleeps; stock_smp_ipi_request(&smp.record[0],Vector); rang=ring(); return; }
    nmi_while_asleep();
}
static int wake_by_nmi(void)
{
    CHECK(setup(2));
    second_runs(); vcpu[0].apic.svr=0x1ff;
    sleeps=0; harness_on_sleep=vector_then_nmi; harness_on_entry=look_at_wake;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_off,1);
    CHECK(sleeps==2);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2 && injected_at_wake==0x80000202u);
    return 0;
}

static unsigned clock_calls;
static void time_passes(void) { harness_clock+=1000; if (++clock_calls>100000) { fprintf(stderr,"the timer never wakes\n"); exit(1); } }
static void arm_timer(void)
{
    StockXapic *a=&vcpu[0].apic;
    a->svr=0x1ff; a->lvt=Vector; a->divide=0xb; /* divide by 1 */
    a->initial=1000000; a->load_ns=a->last_ns=0;
}
/* A halted vCPU with a timer polls as the timekeeper and wakes by itself. */
static int wake_by_timer(void)
{
    CHECK(setup(2));
    arm_timer();
    clock_calls=0; harness_on_clock=time_passes; sleeps=0; harness_on_sleep=message_while_asleep; harness_on_entry=look_at_wake;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    harness_on_clock=0;
    CHECK(!sleeps && clock_calls>100);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
    CHECK((control_at_wake&StockEvtVIrq) && ((control_at_wake&StockEvtVPrio)>>16)==(Vector>>4));
    CHECK(smp.wait.timekeeper==STOCK_VCPU_WAIT_NOBODY);
    return 0;
}

/* The timekeeper wakes and nobody takes the role over. */
static int silent_successor(void)
{
    CHECK(setup(2));
    arm_timer(); second_sleeps(UINT64_C(1)<<60);
    clock_calls=0; harness_on_clock=time_passes;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    harness_on_clock=0;
    CHECK(stop && !strcmp(stop,"PROCESSOR NO ANSWER") && harness_entries==1);
    CHECK((vcpu[1].words.request&STOCK_REQ_TIMEKEEP) && sends>=1);
    CHECK(strstr(harness_serial,"HV:SMP:STOP:NO ANSWER:CPU=0000000000000001:VCPU=0000000000000001:REQ="));
    return 0;
}

/* Nobody can ever run: one stop, taken by the last vCPU to halt. */
static int guest_halts(void)
{
    CHECK(setup(2));
    vcpu[1].words.state=StockVcpuParked; sleeps=0; harness_on_sleep=message_while_asleep;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    CHECK(stop && !strcmp(stop,"GUEST HLT") && harness_entries==1 && !sleeps);
    /* One vCPU: the handler of today, which stops by itself. */
    CHECK(setup(1));
    stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    CHECK(stop && !strcmp(stop,"GUEST HLT") && harness_entries==1 && !vcpu[0].words.state);
    return 0;
}

static void foreign_nmi_while_asleep(void)
{
    if (++sleeps>4) { fprintf(stderr,"the sleeper never wakes\n"); exit(1); }
    harness_nmi_pending=1;
}
/* An NMI nobody sent ends the sleep and the board. */
static int foreign_nmi_in_sleep(void)
{
    CHECK(setup(2));
    second_runs(); sleeps=0; harness_on_sleep=foreign_nmi_while_asleep;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    CHECK(stop && !strcmp(stop,"PHYSICAL NMI") && sleeps==1 && harness_entries==1);
    return 0;
}

/* The timekeeper role goes to a sleeper before an entry when the RTC is on. */
static UINT32 keeper_at_entry;
static uint64_t asked_at_entry;
static unsigned sends_at_entry;
static void look_at_first_entry(unsigned n)
{
    if (!n) { keeper_at_entry=smp.wait.timekeeper; asked_at_entry=(uint64_t)vcpu[1].words.request; sends_at_entry=sends; }
}
static int cover_before_entry(void)
{
    CHECK(setup(2));
    second_sleeps(0); rtc_on(); harness_on_entry=look_at_first_entry;
    (void)harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,1);
    CHECK(keeper_at_entry==1 && asked_at_entry==STOCK_REQ_TIMEKEEP && sends_at_entry==1);
    return 0;
}

/* Step 5 of a running vCPU rings the sleeper whose deadline has passed. */
static uint64_t asked_later;
static void look_at_second_entry(unsigned n) { if (n==1) asked_later=(uint64_t)vcpu[1].words.request; }
static int deadline_at_exit(void)
{
    CHECK(setup(2));
    second_sleeps(1); harness_on_entry=look_at_second_entry;
    (void)harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,1);
    CHECK(asked_later==STOCK_REQ_TIMER);
    return 0;
}

/* A send of the loop's own that finds its ICR busy ends the run: before the
 * entry that needed the role covered, and at the exit whose sample found the
 * sleeper due. */
static int blocked_send(void)
{
    CHECK(setup(2));
    second_sleeps(0); rtc_on(); icr_busy=1;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,2);
    CHECK(stop && !strcmp(stop,"IPI PENDING") && !harness_entries && !sends && cpu[0].kick_blocked);
    CHECK(setup(2));
    second_sleeps(1); icr_busy=1;
    stop=harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,2);
    CHECK(stop && !strcmp(stop,"IPI PENDING") && harness_entries==1 && !sends);
    return 0;
}

/* The clock goes back while a halted vCPU polls it: the wait ends the board.
 * One reading per pass, 0.1 ms each: the sixth is before the timer's 1 ms. */
static void clock_steps_back(void) { time_passes(); if (clock_calls==6) harness_clock-=3000; }
static int clock_stop_in_the_wait(void)
{
    CHECK(setup(2));
    arm_timer();
    clock_calls=0; harness_on_clock=clock_steps_back;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    harness_on_clock=0;
    CHECK(stop && !strcmp(stop,"REFERENCE CLOCK") && harness_entries==1);
    return 0;
}

/* A kick the wait itself sends finds the ICR busy: it is the waiting processor
 * that sends nothing more, not the one it wanted to ring. */
static int blocked_send_in_the_wait(void)
{
    CHECK(setup(2));
    arm_timer(); second_sleeps(500000); icr_busy=1; /* due before the own timer, after the exit's sample */
    clock_calls=0; harness_on_clock=time_passes;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    harness_on_clock=0;
    CHECK(stop && !strcmp(stop,"IPI PENDING") && harness_entries==1 && !sends);
    CHECK(icr_waits==1 && cpu[0].kick_blocked && !cpu[1].kick_blocked);
    return 0;
}

/* The stop of a processor without the lock, raised just before the wait clears
 * its request word: the STOP bit is gone, and only the flag keeps the vCPU from
 * going to sleep on a stopped board. */
static unsigned halted_exchanges;
static void stop_at_the_waits_exchange(void) { if (vcpu[0].halted && ++halted_exchanges==2) stop_at_the_exchange(); }
static void asleep_on_a_stopped_board(void) { fprintf(stderr,"line %d: the wait sleeps on a stopped board\n",__LINE__); exit(1); }
static int stop_before_the_waits_exchange(void)
{
    CHECK(setup(2));
    second_runs(); halted_exchanges=0; rang=StockKickSent;
    on_exchange=stop_at_the_waits_exchange; harness_on_sleep=asleep_on_a_stopped_board;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    CHECK(halted_exchanges==2 && rang==StockKickNotNeeded);
    CHECK(stop && !strcmp(stop,"OTHER PROCESSOR") && harness_entries==1);
    return 0;
}

/* The guest of vCPU 0 stores EAX to ICR-low through RBX: mov [rbx], eax. */
static UINT32 icr_low, icr_high;
static void store_icr(UINT8 *vmcb, UINT64 *frame)
{
    vcpu[0].apic.icr_high=icr_high;
    *stock_cpu_gpr(vmcb,frame,3)=STOCK_APIC_BASE+0x300; FIELD(UINT64,Rax)=icr_low;
    FIELD(UINT8,0xd0)=2; FIELD(UINT8,0xd1)=0x89; FIELD(UINT8,0xd2)=0x03;
}
#define ICR_STORE {0x400,(UINT64_C(1)<<32)|6,STOCK_APIC_BASE+0x300,0,store_icr}
static const HarnessExit six_stores[6]={ICR_STORE,ICR_STORE,ICR_STORE,ICR_STORE,ICR_STORE,ICR_STORE};
static const char *send_icr(UINT32 low, UINT32 to, unsigned times)
{
    icr_low=low; icr_high=to<<24;
    return harness_run(&board,&cpu[0],&vcpu[0],six_stores,times);
}
static unsigned count_of(const char *text)
{
    unsigned n=0;
    for (const char *p=harness_serial;(p=strstr(p,text))!=0;++p) ++n;
    return n;
}
#define BIT_OF(bank) (((bank)[Vector>>5]>>(Vector&31))&1u)
/* What a guest's ICR write does to the other vCPU: the state, the doorbell
 * that names it, and a kick when its processor cannot look by itself. */
static int message_to_other(void)
{
    static const struct { UINT32 low; uint64_t bell; } sent[4]={
        {0x4000|Vector,STOCK_REQ_EVENT},{0x4400,STOCK_REQ_EVENT},{0x4500,STOCK_REQ_INIT},{0x4609,STOCK_REQ_STARTUP}};
    for (unsigned i=0;i<4;++i) {
        CHECK(setup(2));
        if (i<3) { second_runs(); vcpu[1].apic.svr=0x1ff; } else vcpu[1].words.state=StockVcpuAsleep;
        const char *stop=send_icr(sent[i].low,1,1);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK((uint64_t)vcpu[1].words.request==(sent[i].bell|STOCK_REQ_STOP) && sends==1);
        CHECK(!BIT_OF(smp.record[1].inbox)==(i!=0) && !BIT_OF(vcpu[1].apic.irr) && !vcpu[1].apic.nmi==(i!=1));
        CHECK(smp.record[1].init_req==(i==2) && smp.record[1].startup_req==(i==3) && (i!=3 || smp.record[1].startup_vector==9));
        CHECK(!vcpu[0].apic.nmi && !BIT_OF(vcpu[0].apic.irr) && !vcpu[0].words.request);
    }
    return 0;
}

static UINT32 control_at[4];
static void look_at_control(unsigned n) { UINT8 *vmcb=page0; if (n<4) control_at[n]=FIELD(UINT32,IntControl); }
/* A message to the sender itself is requested once, and rings nobody. With one
 * vCPU the local APIC delivers it as before. */
static int message_to_self(void)
{
    for (unsigned n=1;n<=2;++n) {
        CHECK(setup(n));
        vcpu[0].apic.svr=0x1ff; harness_on_entry=look_at_control;
        const char *stop=send_icr(0x44000|Vector,0,1); /* shorthand: self */
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK((control_at[1]&StockEvtVIrq) && ((control_at[1]&StockEvtVPrio)>>16)==(Vector>>4));
        /* The scripted guest never takes it. With the forced exit an armed
         * vector that was not taken is back in IRR after the exit. */
        CHECK(BIT_OF(vcpu[0].apic.isr)==!HV_FORCED_EXIT && BIT_OF(vcpu[0].apic.irr)==HV_FORCED_EXIT && !BIT_OF(smp.record[0].inbox));
        CHECK(!sends && !vcpu[0].words.request && !board.ports.message==(n==1));
    }
    /* A software-disabled local APIC takes no fixed message, its own included:
     * nothing but the router delivers. */
    CHECK(setup(2));
    (void)send_icr(0x44000|Vector,0,1);
    CHECK(board.router.dropped==1 && !BIT_OF(vcpu[0].apic.irr) && !BIT_OF(vcpu[0].apic.isr));
    return 0;
}

/* A message nobody takes is counted, named for the first few times, and rings
 * nobody. */
static int message_dropped(void)
{
    CHECK(setup(2));
    second_runs(); vcpu[1].words.state=StockVcpuParked;
    const char *stop=send_icr(0x4000|Vector,2,6);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==7 && board.router.sent==6 && board.router.dropped==6);
    CHECK(count_of("HV:SMP:IPI:DROP:NO SUCH VCPU:FROM=0000000000000000:ICR=0200000000004051\r\n")==(HV_DBG_BOOT ? 4u : 0u));
    CHECK(!sends && !(vcpu[1].words.request&STOCK_REQ_EVENT));
    return 0;
}

/* A guest message whose kick finds the ICR busy ends the run. */
static int message_blocked(void)
{
    CHECK(setup(2));
    second_runs(); vcpu[1].apic.svr=0x1ff; icr_busy=1;
    const char *stop=send_icr(0x4000|Vector,1,2);
    CHECK(stop && !strcmp(stop,"IPI PENDING") && harness_entries==1 && !sends && (vcpu[1].words.request&STOCK_REQ_EVENT));
    return 0;
}

/* The RTC (pin 8) and the AHCI device (pin 16), each with an interrupt due. */
static void rtc_due(void) { board.rtc_next_ns=1; }
static void rtc_entry(UINT32 low, UINT32 to)
{
    rtc_on(); rtc_due();
    board.ports.ioapic.redir[16]=low; board.ports.ioapic.redir[17]=to<<24;
}
static void ahci_entry(UINT32 low, UINT32 to)
{
    board.ports.pci.ahci_bar=AhciBar; board.ports.pci.ahci_cmd=2;
    board.ports.ahci.ghc=2; board.ports.ahci.is=1; board.ports.ahci.pxis=1; board.ports.ahci.pxie=1;
    board.ports.ioapic.redir[32]=low; board.ports.ioapic.redir[33]=to<<24;
}
/* The guest of vCPU 0 loads EAX through RBX: mov eax, [rbx]. */
static UINT64 load_from;
static void load(UINT8 *vmcb, UINT64 *frame)
{
    *stock_cpu_gpr(vmcb,frame,3)=load_from;
    FIELD(UINT8,0xd0)=2; FIELD(UINT8,0xd1)=0x8b; FIELD(UINT8,0xd2)=0x03;
}
#define IRR_WORD (STOCK_APIC_BASE+0x200+0x10*(Vector>>5))
static const HarnessExit read_irr[1]={{0x400,(UINT64_C(1)<<32)|4,IRR_WORD,0,load}};
static const HarnessExit read_ghc[1]={{0x400,(UINT64_C(1)<<32)|4,(UINT64)AhciBar+4,0,load}};
static UINT64 loaded;
static void look_at_loaded(unsigned n) { UINT8 *vmcb=page0; if (n==1) loaded=FIELD(UINT64,Rax); }

/* vCPU 1 waits for its STARTUP and is the timekeeper; its loop runs here, while
 * vCPU 0 is asleep, until it has handled one edge. */
static jmp_buf keeper_left;
static void leave_the_timekeeper(void) { if (board.rtc_next_ns!=1) longjmp(keeper_left,1); }
static void timekeeper_finds_the_edge(void)
{
    if (++sleeps>1) { fprintf(stderr,"line %d: the sleeper is not woken\n",__LINE__); exit(1); }
    state_seen=(StockVcpuState)vcpu[0].words.state;
    rtc_due(); on_unlock=leave_the_timekeeper;
    if (!setjmp(keeper_left)) (void)stock_run_vcpu(&board,&cpu[1],&vcpu[1]);
    on_unlock=0;
    if (!harness_nmi_pending) { fprintf(stderr,"line %d: the vCPU the entry names is not kicked\n",__LINE__); exit(1); }
}
/* The RTC interrupt wakes the halted vCPU its entry names, whoever samples the
 * clock. */
static int rtc_from_the_timekeeper(void)
{
    CHECK(setup(2));
    vcpu[0].apic.svr=0x1ff; rtc_entry(Vector,0); board.rtc_next_ns=UINT64_C(1)<<60;
    smp.wait.timekeeper=1; vcpu[1].words.state=StockVcpuPolling;
    sleeps=0; harness_on_sleep=timekeeper_finds_the_edge; harness_on_entry=look_at_wake;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    CHECK(sleeps==1 && state_seen==StockVcpuAsleep);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
    CHECK((control_at_wake&StockEvtVIrq) && ((control_at_wake&StockEvtVPrio)>>16)==(Vector>>4));
    CHECK(!BIT_OF(vcpu[1].apic.irr) && !BIT_OF(smp.record[1].inbox));
    return 0;
}

/* A device interrupt whose entry names vCPU 1 reaches vCPU 1 and rings it,
 * and does not touch the vCPU whose exit found it. */
static int device_to_other(void)
{
    for (unsigned ahci=0;ahci<3;++ahci) { /* 2: the disk's interrupt is the task file error of a failed command */
        CHECK(setup(2));
        second_runs(); vcpu[0].apic.svr=vcpu[1].apic.svr=0x1ff; load_from=(UINT64)AhciBar+4;
        if (ahci) ahci_entry(Vector,1); else rtc_entry(Vector,1);
        if (ahci==2) board.ports.ahci.pxis=board.ports.ahci.pxie=1u<<30;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],ahci ? read_ghc : two_cpuid,1);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK(BIT_OF(smp.record[1].inbox) && !BIT_OF(vcpu[1].apic.irr) && (vcpu[1].words.request&STOCK_REQ_EVENT) && sends==1);
        CHECK(!BIT_OF(vcpu[0].apic.irr) && !BIT_OF(vcpu[0].apic.isr) && !BIT_OF(smp.record[0].inbox));
        CHECK(ahci || board.rtc_next_ns>1000000000/1024); /* the next edge is one period of 1024 Hz away */
    }
    return 0;
}

/* One for the calling vCPU itself: the exit that found it already reads it in
 * the local APIC, and nobody is rung. With one vCPU the device path sets it. */
static int device_to_self(void)
{
    for (unsigned n=1;n<=2;++n) {
        CHECK(setup(n));
        vcpu[0].apic.svr=0x1ff; rtc_entry(Vector,0); load_from=IRR_WORD; loaded=0; harness_on_entry=look_at_loaded;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],read_irr,1);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK(loaded==(UINT32_C(1)<<(Vector&31)) && !sends && !vcpu[0].words.request);
        CHECK(!board.ports.interrupt==(n==1));
        CHECK(setup(n));
        vcpu[0].apic.svr=0x1ff; ahci_entry(Vector,0); load_from=(UINT64)AhciBar+4; harness_on_entry=look_at_control;
        stop=harness_run(&board,&cpu[0],&vcpu[0],read_ghc,1);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK((control_at[1]&StockEvtVIrq) && ((control_at[1]&StockEvtVPrio)>>16)==(Vector>>4) && !sends);
    }
    return 0;
}

/* A dropped device interrupt is named for the first few times; a masked pin is
 * not one. */
static int device_dropped(void)
{
    static const HarnessExit six[6]={{0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0},
                                     {0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0}};
    for (unsigned masked=0;masked<2;++masked) {
        CHECK(setup(2));
        second_runs(); vcpu[1].apic.svr=0x1ff;
        rtc_entry(Vector|(masked ? STOCK_IOAPIC_MASKED : 0),0x10); harness_on_ramfb=rtc_due;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],six,6);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==7);
        CHECK(!BIT_OF(smp.record[1].inbox) && !(vcpu[1].words.request&STOCK_REQ_EVENT));
        CHECK(count_of("HV:SMP:IOAPIC:DROP:PHYSICAL ID ABOVE 15:PIN=0000000000000008:ENTRY=1000000000000051\r\n")
              ==(HV_DBG_BOOT && !masked ? 4u : 0u));
        CHECK(count_of("HV:SMP:IOAPIC:")==(HV_DBG_BOOT && !masked ? 4u : 0u));
    }
    return 0;
}

/* A message that came while the guest ran is in the local APIC the exit reads. */
static void message_in_guest(unsigned n)
{
    if (!n) { stock_smp_ipi_request(&smp.record[0],Vector); (void)stock_vcpu_post(&vcpu[0].words,STOCK_REQ_EVENT); }
    look_at_loaded(n);
}
static int message_before_the_exit(void)
{
    CHECK(setup(2));
    vcpu[0].apic.svr=0x1ff; load_from=IRR_WORD; loaded=0; harness_on_entry=message_in_guest;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],read_irr,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2 && loaded==(UINT32_C(1)<<(Vector&31)));
    return 0;
}

/* A halted timekeeper finds the edge in its poll and rings the vCPU the entry
 * names. */
enum { PollEdgeNs=2000000 };
static int halted_when_rung;
static void stop_when_rung(void)
{
    if (!(vcpu[1].words.request&STOCK_REQ_EVENT) || stock_board_stop_raised(&board.stop)) return;
    halted_when_rung=vcpu[0].halted;
    (void)stock_board_stop_claim(&board.stop,"OTHER PROCESSOR",1);
}
static int device_from_the_poll(void)
{
    CHECK(setup(2));
    second_sleeps(0); vcpu[1].apic.svr=0x1ff; rtc_entry(Vector,1); board.rtc_next_ns=PollEdgeNs;
    clock_calls=0; harness_on_clock=time_passes; harness_on_ramfb=stop_when_rung; halted_when_rung=0;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    harness_on_clock=0;
    CHECK(stop && !strcmp(stop,"OTHER PROCESSOR") && harness_entries==1);
    CHECK(halted_when_rung && BIT_OF(smp.record[1].inbox) && !BIT_OF(vcpu[0].apic.irr) && sends>=1);
    return 0;
}

/* The kick for a device interrupt finds the ICR busy: at an exit, in the AHCI
 * access and in the poll. */
static int device_blocked(void)
{
    for (unsigned i=0;i<3;++i) {
        CHECK(setup(2));
        second_runs(); vcpu[1].apic.svr=0x1ff; icr_busy=1; load_from=(UINT64)AhciBar+4;
        if (i==1) ahci_entry(Vector,1); else rtc_entry(Vector,1);
        if (i==2) { board.rtc_next_ns=PollEdgeNs; clock_calls=0; harness_on_clock=time_passes; }
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],i==0 ? two_cpuid : i==1 ? read_ghc : hlt_on,i ? 1 : 2);
        harness_on_clock=0;
        CHECK(stop && !strcmp(stop,"IPI PENDING") && harness_entries==1 && !sends && (vcpu[1].words.request&STOCK_REQ_EVENT));
    }
    return 0;
}

/* PIE set by vCPU 0 while PF stands, the pin's entry naming vCPU 1: vCPU 1 gets
 * the interrupt with that write, and a busy ICR ends the run there. */
static void out_pie(UINT8 *vmcb, UINT64 *frame) { *stock_cpu_gpr(vmcb,frame,0)=0x42; }
static int periodic_enabled_late(void)
{
    static HarnessExit pie[1]={{0x7b,(0x71<<16)|0x210,0,2,out_pie}};
    for (unsigned busy=0;busy<2;++busy) {
        CHECK(setup(2));
        const UINT8 *vmcb=page0;
        second_runs(); vcpu[1].apic.svr=0x1ff; icr_busy=(int)busy;
        board.ports.ioapic.redir[16]=Vector; board.ports.ioapic.redir[17]=1u<<24;
        board.ports.ram->cmos_address=0x0b; board.ports.ram->cmos[0x0c]=0x40;
        pie[0].info2=FIELD(UINT64,Rip)+2;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],pie,1);
        CHECK(stop && !strcmp(stop,busy ? "IPI PENDING" : "INVALID VMCB") && harness_entries==(busy ? 1u : 2u));
        CHECK(BIT_OF(smp.record[1].inbox) && !BIT_OF(vcpu[0].apic.irr) && (vcpu[1].words.request&STOCK_REQ_EVENT));
        CHECK(sends==(busy ? 0u : 1u));
    }
    return 0;
}

static void stop_while_asleep(void)
{
    if (++sleeps>4) { fprintf(stderr,"the sleeper never wakes\n"); exit(1); }
    if (vcpu[1].words.state==StockVcpuAsleep) (void)stock_board_stop_claim(&board.stop,"OTHER PROCESSOR",0);
    (void)stock_kick(&vcpu[1].words,&cpu[1].kick,STOCK_REQ_STOP,&test_ops,&smp.ipi[1]);
    harness_nmi_pending=1;
}
/* A vCPU that waits for STARTUP enters no guest; the board stop ends its wait
 * and its processor parks. */
static int waits_for_startup(void)
{
    CHECK(setup(2));
    vcpu[0].words.state=StockVcpuInGuest;
    sleeps=0; harness_on_sleep=stop_while_asleep; harness_entries=0; harness_exits=0;
    if (!setjmp(harness_parked)) {
        (void)stock_run_vcpu(&board,&cpu[1],&vcpu[1]);
        CHECK(!"the other processor returns");
    }
    CHECK(sleeps==1 && !harness_entries && vcpu[1].words.state==StockVcpuParked);
    /* The take that the stop refused left its ticket, and nothing was released. */
    CHECK((uint32_t)board.lock.next-(uint32_t)board.lock.serving==1);
    return 0;
}

/* vCPU 0's messages to vCPU 1, whose loop runs here: the first STARTUP reaches
 * it asleep, an INIT in guest mode, the next STARTUP asleep again. */
static void tell_second(UINT32 low, uint64_t bell)
{
    (void)stock_smp_ipi_send(&board.router,0,low,1u<<24,0);
    (void)stock_kick(&vcpu[1].words,&cpu[1].kick,bell,&test_ops,&smp.ipi[1]);
    harness_nmi_pending=1;
}
static UINT64 seen_after_init; /* its flush record between the INIT and the next STARTUP */
static void startup_while_asleep(void)
{
    if (++sleeps>2) { fprintf(stderr,"the started vCPU sleeps again\n"); exit(1); }
    seen_after_init=vcpu[1].flush_seen;
    tell_second(sleeps==1 ? 0x4609 : 0x460a,STOCK_REQ_STARTUP);
}
static struct { UINT64 cs_base, rip, cr0; UINT8 flush; unsigned slept; } started[2];
static void look_at_start(unsigned n)
{
    UINT8 *vmcb=page1;
    if (n>1) return;
    started[n].cs_base=FIELD(UINT64,Cs+8); started[n].rip=FIELD(UINT64,Rip); started[n].cr0=FIELD(UINT64,Cr0);
    started[n].flush=FIELD(UINT8,TlbControl); started[n].slept=sleeps;
    if (n) return;
    vcpu[1].flush_seen=7;
    tell_second(0x4500,STOCK_REQ_INIT);
}
/* It has run on in 64-bit mode when the INIT ends its guest. */
static void left_by_kick(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,Cr0)=0x80000033u; FIELD(UINT64,Rip)=0x1234; FIELD(UINT64,Cs+8)=0;
}
static int init_and_startup(void)
{
    static const HarnessExit script[1]={{0x61,0,0,0,left_by_kick}};
    CHECK(setup(2));
    vcpu[0].words.state=StockVcpuInGuest;
    sleeps=0; memset(started,0,sizeof started); harness_on_sleep=startup_while_asleep; harness_on_entry=look_at_start;
    harness_script=script; harness_exits=1; harness_entries=0;
    if (!setjmp(harness_parked)) {
        (void)stock_run_vcpu(&board,&cpu[1],&vcpu[1]);
        CHECK(!"the other processor returns");
    }
    CHECK(harness_entries==2 && sleeps==2 && started[0].slept==1 && started[1].slept==2);
    CHECK(started[0].cs_base==0x9000 && !started[0].rip && !(started[0].cr0&1) && started[0].flush);
    CHECK(started[1].cs_base==0xa000 && !started[1].rip && !(started[1].cr0&1) && started[1].flush);
    CHECK(seen_after_init==STOCK_SMP_SHOOT_NEVER);
    CHECK(!smp.record[1].init_req && !smp.record[1].startup_req && smp.record[1].life==StockVcpuStarted);
    CHECK(board.router.sipi_accepted==2 && board.router.init_accepted==1);
    return 0;
}

/* A page that is written and executed: each first use changes the one nested
 * table. The write is served by the first of the owners, the DXE image's. */
#define PageGpa UINT64_C(0x600000)
#define EXEC_FAULT {0x400,(UINT64_C(1)<<32)|0x15,PageGpa,0,second_is_in_guest}
static UINT64 leaf(void)
{
    const UINT64 table=stock_dxe_window_find(PageGpa);
    return table ? w01_table(arena,table)[(PageGpa>>12)&511]&~UINT64_C(0x60) : 0;
}
static void second_is_in_guest(UINT8 *vmcb, UINT64 *frame)
{
    (void)vmcb; (void)frame;
    second_runs();
}
static void image_writes(UINT8 *vmcb, UINT64 *frame)
{
    second_is_in_guest(vmcb,frame);
    FIELD(UINT64,Rip)=PageGpa+0x1000;
}
static const HarnessExit exec_fault[1]={EXEC_FAULT};
static UINT64 leaf_at_kick[2];
static uint32_t editor_at_kick[2];
static void second_leaves(void)
{
    if (sends<=2) { leaf_at_kick[sends-1]=leaf(); editor_at_kick[sends-1]=smp.editor; }
    cpu[1].kick.pending=0; ++cpu[1].kick.taken;
    vcpu[1].words.state=StockVcpuHost;
}
static UINT8 flush_at[4];
static unsigned sends_at[4];
static uint64_t asked_at[4];
static void look_at_entry(unsigned n)
{
    UINT8 *vmcb=page0;
    if (n>=4) return;
    flush_at[n]=FIELD(UINT8,TlbControl); sends_at[n]=sends; asked_at[n]=(uint64_t)vcpu[1].words.request;
}
/* A change of the nested table waits until the other vCPU has left guest mode,
 * before the first owner stores anything, and moves the epoch. */
static int change_with_other_in_guest(void)
{
    static const HarnessExit script[2]={EXEC_FAULT,{0x400,(UINT64_C(1)<<32)|0x7,PageGpa,0,image_writes}};
    static const StockDxeImageInfo image={PageGpa,0x4000,PageGpa+0x1000,1,{{PageGpa+0x1000,PageGpa+0x2000}}};
    CHECK(setup(2) && harness_ram(PageGpa,EFI_PAGE_SIZE) && stock_dxe_reg_add(&image));
    const UINT64 cold=leaf(), ram=stock_ram.backing_pa+PageGpa;
    on_send=second_leaves; harness_on_entry=look_at_entry; smp.changed_by=7;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,2);
    stock_dxe_registry_count=0;
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3 && sends==2);
    CHECK(leaf_at_kick[0]==cold && leaf_at_kick[1]==(ram|5) && leaf()==(ram|W01_NX|7));
    CHECK(editor_at_kick[0]==1 && editor_at_kick[1]==1 && !smp.editor);
    CHECK(smp.shoot.epoch==2 && smp.changed_by==0 && vcpu[0].flush_seen==2 && flush_at[1] && flush_at[2]);
    CHECK(asked_at[1]&STOCK_REQ_PAUSE);
    return 0;
}

/* A device access and a fault the gate settles by itself stop nobody. */
static int faults_that_stop_nobody(void)
{
    static const HarnessExit script[2]={{0x400,(UINT64_C(1)<<32)|4,IRR_WORD,0,load},
                                        {0x400,(UINT64_C(1)<<32)|4,0x300010,0,0}}; /* spurious: the page is mapped */
    CHECK(setup(2));
    second_runs(); load_from=IRR_WORD; harness_on_entry=look_at_entry;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,2);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3 && vcpu[0].npf_retry.pending);
    CHECK(!sends_at[2] && !asked_at[2] && !smp.shoot.epoch && !smp.editor);
    return 0;
}

/* Nothing is changed when the other vCPU stays in guest mode, or cannot be
 * told: the board stops by name with the editor still recorded. */
static int change_refused(void)
{
    CHECK(setup(2) && harness_ram(PageGpa,EFI_PAGE_SIZE));
    UINT64 cold=leaf();
    clock_calls=0; harness_on_clock=time_passes;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],exec_fault,1);
    harness_on_clock=0;
    CHECK(stop && !strcmp(stop,"PROCESSOR NO ANSWER") && harness_entries==1 && leaf()==cold);
    CHECK(smp.editor==1 && !smp.shoot.epoch);
    CHECK(strstr(harness_serial,"HV:SMP:STOP:NO ANSWER:CPU=0000000000000001:VCPU=0000000000000001:REQ=0000000000000008:"
                                "STATE=0000000000000001:SENT=0000000000000001:TAKEN=0000000000000000\r\n"));
    CHECK(setup(2) && harness_ram(PageGpa,EFI_PAGE_SIZE));
    cold=leaf(); icr_busy=1;
    stop=harness_run(&board,&cpu[0],&vcpu[0],exec_fault,1);
    CHECK(stop && !strcmp(stop,"IPI PENDING") && harness_entries==1 && leaf()==cold);
    CHECK(smp.editor==1 && !smp.shoot.epoch && !sends && icr_waits==1); /* the stop does not wait for the ICR again */
    return 0;
}

/* ---- the same nested fault again (stock_npf_judge(), stock_npf_look()) ---- */
#define FaultRip UINT64_C(0xfffff80000004000)
static UINT64 *page_leaf(void)
{
    const UINT64 table=stock_dxe_window_find(PageGpa);
    return table ? &w01_table(arena,table)[(PageGpa>>12)&511] : 0;
}
/* What a change by vCPU 1 leaves behind: the leaf without execute, the epoch. */
static void take_execute_away(void)
{
    UINT64 *const pte=page_leaf();
    if (!pte || (*pte>>63)) return;
    *pte=(stock_ram.backing_pa+PageGpa)|W01_NX|7;
    (void)stock_smp_shoot_begin(&smp.shoot); smp.changed_by=1;
}
static void at_fault_rip(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Rip)=FaultRip; }
#define FETCH_AGAIN {0x400,(UINT64_C(1)<<32)|0x15,PageGpa,0,at_fault_rip}
#define READ_AGAIN {0x400,(UINT64_C(1)<<32)|4,0x300010,0,at_fault_rip} /* the page is mapped */
static const HarnessExit fetches[4]={FETCH_AGAIN,FETCH_AGAIN,FETCH_AGAIN,FETCH_AGAIN};
static int repeat_setup(unsigned vcpus)
{
    UINT8 *vmcb=page0;
    if (!setup(vcpus) || !harness_ram(PageGpa,EFI_PAGE_SIZE)) return 0;
    FIELD(UINT64,Rip)=FaultRip;
    return 1;
}
static void ring_in_second_guest(unsigned n) { if (n==1) (void)ring(); }
static void interruptible(UINT8 *vmcb, UINT64 *frame) { at_fault_rip(vmcb,frame); FIELD(UINT64,Flags)=0x202; }
static void other_page_changes(void) { (void)stock_smp_shoot_begin(&smp.shoot); }
/* An owner that says "handled" and does not grant: planted at the first thing
 * the next pass does, before the vCPU looks. The board stops at the second
 * report, by name, with the vCPU, the address and what was seen; at the third
 * when another vCPU changes other pages all the time. */
static int owner_never_grants(void)
{
    char line[256];
    CHECK(repeat_setup(2));
    on_exchange=take_execute_away;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],fetches,4);
    CHECK(stop && !strcmp(stop,"NPF NOT GRANTED REPEAT") && harness_entries==2);
    (void)snprintf(line,sizeof line,"HV:NPF:CLASS=cache_miss:GPA=%016llX:RIP=%016llX:INFO=0000000100000015:LEAF=000000000000000C:"
                   "FRAME=%016llX:FOREIGN=0000000000000000:N=0000000000000002:SEEN=0000000093319330:V=0000000000000000\r\n",
                   (unsigned long long)PageGpa,(unsigned long long)FaultRip,(unsigned long long)(stock_ram.backing_pa+PageGpa));
    CHECK(strstr(harness_serial,line) && !strstr(harness_serial,"HV:REPEXE"));
    CHECK(repeat_setup(2));
    on_exchange=take_execute_away; on_taken=other_page_changes;
    stop=harness_run(&board,&cpu[0],&vcpu[0],fetches,4);
    CHECK(stop && !strcmp(stop,"NPF NOT GRANTED REPEAT") && harness_entries==3);
    CHECK(strstr(harness_serial,":N=0000000000000003:SEEN=00009F3193329330:V=0000000000000000\r\n"));
    /* A change before the vCPU's last entry leaves nothing unknown. */
    CHECK(repeat_setup(2));
    on_exchange=take_execute_away; (void)stock_smp_shoot_begin(&smp.shoot);
    stop=harness_run(&board,&cpu[0],&vcpu[0],fetches,4);
    CHECK(stop && !strcmp(stop,"NPF NOT GRANTED REPEAT") && harness_entries==2);
    /* An owner of the board that does it: a fetch of a data page by the code of
     * its image is answered with the image's own rights. */
    static const StockDxeImageInfo image={PageGpa,0x4000,PageGpa+0x1000,1,{{PageGpa+0x1000,PageGpa+0x2000}}};
    static const HarnessExit from_code[4]={{0x400,(UINT64_C(1)<<32)|0x15,PageGpa,0,0},{0x400,(UINT64_C(1)<<32)|0x15,PageGpa,0,0},
                                           {0x400,(UINT64_C(1)<<32)|0x15,PageGpa,0,0},{0x400,(UINT64_C(1)<<32)|0x15,PageGpa,0,0}};
    CHECK(repeat_setup(2) && stock_dxe_reg_add(&image));
    { UINT8 *vmcb=page0; FIELD(UINT64,Rip)=PageGpa+0x1000; }
    stop=harness_run(&board,&cpu[0],&vcpu[0],from_code,4);
    CHECK(stop && !strcmp(stop,"NPF NOT GRANTED REPEAT") && harness_entries==2 && smp.shoot.epoch==1);
    CHECK(!strstr(harness_serial,"HV:REPEXE") && strstr(harness_serial,":SEEN=0000000093319330:V="));
    /* With one vCPU nothing ends it, and HV:REPEXE tells. */
    CHECK(repeat_setup(1));
    { UINT8 *vmcb=page0; FIELD(UINT64,Rip)=PageGpa+0x1000; }
    stop=harness_run(&board,&cpu[0],&vcpu[0],from_code,4);
    stock_dxe_registry_count=0;
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==5 && count_of("HV:REPEXE:P=")==3);
    /* A kick between two reports says nothing about the guest. */
    static const HarnessExit kicked[3]={FETCH_AGAIN,{0x61,0,0,0,0},FETCH_AGAIN};
    CHECK(repeat_setup(2));
    on_exchange=take_execute_away; harness_on_entry=ring_in_second_guest;
    stop=harness_run(&board,&cpu[0],&vcpu[0],kicked,3);
    CHECK(stop && !strcmp(stop,"NPF NOT GRANTED REPEAT") && harness_entries==3);
    /* Nor does the interrupt window (64h), which a waiting vector asks for. */
    static const HarnessExit window[3]={FETCH_AGAIN,{0x64,0,0,0,interruptible},FETCH_AGAIN};
    CHECK(repeat_setup(2));
    { UINT8 *vmcb=page0; FIELD(UINT64,Flags)=2; }
    vcpu[0].apic.svr=0x1ff; vcpu[0].apic.irr[Vector>>5]=1u<<(Vector&31);
    on_exchange=take_execute_away;
    stop=harness_run(&board,&cpu[0],&vcpu[0],window,3);
    CHECK(stop && !strcmp(stop,"NPF NOT GRANTED REPEAT") && harness_entries==3);
    return 0;
}

/* vCPU 1 gets the lock vCPU 0 gives up before VMRUN, takes the right away it
 * was just answered with, and kicks. vCPU 0 gives the entry up, the kick's NMI
 * ends the next one before an instruction ran, and the fetch faults again:
 * legal, every time. */
enum { Rounds=500 };
static HarnessExit script_of[2*Rounds+8];
static void taken_at_the_release(void)
{
    UINT64 *const pte=page_leaf();
    if (!pte || (*pte>>63)) return;
    take_execute_away();
    (void)stock_kick_running(&vcpu[0].words,&cpu[0].kick,STOCK_REQ_PAUSE,&test_ops,&smp.ipi[0]);
}
static int right_taken_before_the_entry(void)
{
    static const HarnessExit fetch_again=FETCH_AGAIN, nmi={0x61,0,0,0,0};
    for (unsigned i=0;i<Rounds;++i) { script_of[2*i]=fetch_again; script_of[2*i+1]=nmi; }
    CHECK(repeat_setup(2));
    unlock_limit=4*Rounds; on_unlock=taken_at_the_release;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script_of,2*Rounds);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2*Rounds+1 && cpu[0].kick.taken==Rounds);
    CHECK(vcpu[0].npf_retry.longest==Rounds-1 && vcpu[0].npf_retry.reports==Rounds && !vcpu[1].npf_retry.longest);
    CHECK(count_of("HV:NPT:AGAIN:")==(HV_DBG_NPT ? 16u : 0u) && !strstr(harness_serial,"HV:REPEXE"));
    CHECK(strstr(harness_serial,HV_DBG_NPT ? ":N=0000000000000002:SEEN=0000000093319333:V=0000000000000000\r\n" : ""));
    CHECK(count_of(":REFAULTS=00000000000001F3\r\n")==(unsigned)HV_DBG_BOOT);
    /* The fault is reported before the kick's NMI ends the entry: only the look
     * after the entry that was given up has seen the leaf it was taken on. */
    for (unsigned i=0;i<20;++i) script_of[i]=fetch_again;
    CHECK(repeat_setup(2));
    on_unlock=taken_at_the_release;
    stop=harness_run(&board,&cpu[0],&vcpu[0],script_of,20);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==21 && vcpu[0].npf_retry.longest==19);
    return 0;
}

/* One instruction of a loaded image that lies across a page boundary and writes
 * the page it runs into. The owner of its write takes execute away, the owner
 * of its fetch takes write away, and no fault equals the one before it. */
#define CrossedGpa (PageGpa+0x2000)
enum { Told=1000 }; /* the repeat that prints the line */
static const StockDxeImageInfo crossed_image={PageGpa,0x4000,PageGpa+0x1000,1,{{PageGpa+0x1000,PageGpa+0x3000}}};
static HarnessExit crossing_script[4*Told+8];
static unsigned crossing_exits;
/* With RF set the PEI owners refuse at once: a debug image prints no line for
 * each fault, and harness_serial holds the whole run. */
static void at_the_crossing(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Rip)=CrossedGpa-2; FIELD(UINT64,Flags)|=0x10000; }
static void crosses(unsigned fetches_wanted)
{
    static const HarnessExit write={0x400,(UINT64_C(1)<<32)|7,CrossedGpa+0x10,0,at_the_crossing};
    static const HarnessExit fetch={0x400,(UINT64_C(1)<<32)|0x15,CrossedGpa,0,at_the_crossing};
    for (unsigned i=0;i<fetches_wanted;++i) { crossing_script[crossing_exits++]=write; crossing_script[crossing_exits++]=fetch; }
}
static void executes_elsewhere(void)
{
    static const HarnessExit fetch={0x400,(UINT64_C(1)<<32)|0x15,PageGpa+0x8000,0,at_fault_rip};
    crossing_script[crossing_exits++]=fetch;
}
static int crossing_setup(unsigned vcpus)
{
    if (!repeat_setup(vcpus) || !harness_ram(PageGpa,0x9000)) return 0;
    unlock_limit=16*Told; stock_dxe_registry_count=0;
    return stock_dxe_reg_add(&crossed_image);
}
static int two_faults_undo_each_other(void)
{
    char line[256];
    /* One time too few, and twice too few with another page in between. */
    for (unsigned apart=0;apart<2;++apart) {
        CHECK(crossing_setup(2));
        crossing_exits=0; crosses(apart ? 600 : Told);
        if (apart) { executes_elsewhere(); crosses(600); }
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],crossing_script,crossing_exits);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==crossing_exits+1 && !strstr(harness_serial,"HV:NPT:LOOP"));
        CHECK(vcpu[0].rep==(apart ? 599u : Told-1u));
    }
    /* Once more: one line, and no second one when it happens again. */
    CHECK(crossing_setup(2));
    crossing_exits=0; crosses(Told+1); executes_elsewhere(); crosses(Told+1);
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],crossing_script,crossing_exits);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==crossing_exits+1 && vcpu[0].rep==Told);
    for (unsigned k=0;k<2;++k) {
        /* vCPU 1 has a line of its own. */
        if (k) stop=run_second(crossing_script,2*(Told+1));
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && vcpu[k].rep==Told);
        /* The owner whose last answer CUR to PDE describe has not been asked yet. */
        (void)snprintf(line,sizeof line,"HV:NPT:LOOP:P=%016llX:H=0000000000000002:RIP=%016llX:CUR=%016X:NEW=%016X:TI=%016X:PDE=%016X:LW=%016llX:V=%016X\r\n",
                       (unsigned long long)CrossedGpa,(unsigned long long)(CrossedGpa-2),0,0,0,0,(unsigned long long)CrossedGpa,k);
        CHECK(strstr(harness_serial,line) && count_of("HV:NPT:LOOP:")==k+1 && !strstr(harness_serial,"HV:REPEXE"));
    }
    /* An INIT forgets the count, but not that the line is out. */
    stock_vcpu_apply_init(&vcpu[0],&smp.record[0],0,&stock_npt_tlb);
    CHECK(!vcpu[0].rep);
    memcpy(page0+Es,page1+Es,EFI_PAGE_SIZE-Es);
    stop=harness_run(&board,&cpu[0],&vcpu[0],crossing_script,2*(Told+1));
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && vcpu[0].rep==Told && count_of("HV:NPT:LOOP:")==2);
    /* With one vCPU the line is HV:REPEXE, as before. */
    CHECK(crossing_setup(1));
    crossing_exits=0; crosses(Told+1);
    stop=harness_run(&board,&cpu[0],&vcpu[0],crossing_script,crossing_exits);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && count_of("HV:REPEXE:P=")==7 && !strstr(harness_serial,"HV:NPT:LOOP"));
    /* Code at a high address gets both rights for good, in a page of that image
     * too: an operating system that uses the memory again does not get here. */
    static const HarnessExit reused[2]={FETCH_AGAIN,{0x400,(UINT64_C(1)<<32)|7,PageGpa,0,at_fault_rip}};
    CHECK(crossing_setup(2));
    stop=harness_run(&board,&cpu[0],&vcpu[0],reused,2);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3 && leaf()==((stock_ram.backing_pa+PageGpa)|7));
    stock_dxe_registry_count=0;
    return 0;
}

/* A processor that goes on reporting an access the leaf grants: the resume of
 * the first report flushes, so the second is not a translation of before. */
static int grants_and_faults(void)
{
    static const HarnessExit reads[2]={READ_AGAIN,READ_AGAIN};
    static const HarnessExit writes[2]={{0x400,(UINT64_C(1)<<32)|7,0x300010,0,at_fault_rip},{0x400,(UINT64_C(1)<<32)|7,0x300010,0,at_fault_rip}};
    for (unsigned w=0;w<2;++w) {
        CHECK(repeat_setup(2));
        harness_on_entry=look_at_entry;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],w ? writes : reads,2);
        CHECK(stop && !strcmp(stop,w ? "NPF UNEXPLAINED REPEAT" : "NPF SPURIOUS REPEAT") && harness_entries==2);
        CHECK(flush_at[1]==StockTlbAsid && !smp.shoot.epoch);
        CHECK(strstr(harness_serial,w ? "SEEN=0000000033313330:V=" : "SEEN=0000000003310330:V="));
    }
    /* With one vCPU the first spurious report is resumed unchanged. */
    CHECK(repeat_setup(1));
    harness_on_entry=look_at_entry;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],reads,2);
    CHECK(stop && !strcmp(stop,"NPF SPURIOUS REPEAT") && harness_entries==2 && !flush_at[1] && !strstr(harness_serial,"SEEN="));
    return 0;
}

/* Two vCPUs touch one absent page of the legacy hole, and the other one's fault
 * has mapped it, writable, when this report is looked at. A write is resumed. A
 * fetch stops the board, as it does with one vCPU: no owner makes a page of the
 * hole executable. */
#define HoleGpa UINT64_C(0xa0000)
static void other_maps_the_hole(void)
{
    if (harness_entries!=1) return;
    w01_table(arena,W01PtRam)[HoleGpa>>12]=(stock_ram.backing_pa+HoleGpa)|W01_NX|7;
    (void)stock_smp_shoot_begin(&smp.shoot); smp.changed_by=1;
}
static int mapped_after_the_report(void)
{
    static const HarnessExit write[1]={{0x400,(UINT64_C(1)<<32)|6,HoleGpa,0,at_fault_rip}};
    static const HarnessExit fetch[2]={{0x400,(UINT64_C(1)<<32)|0x14,HoleGpa,0,at_fault_rip},
                                       {0x400,(UINT64_C(1)<<32)|0x15,HoleGpa,0,at_fault_rip}};
    CHECK(repeat_setup(2) && harness_ram(HoleGpa,EFI_PAGE_SIZE));
    on_taken=other_maps_the_hole;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],write,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2 && smp.shoot.epoch==1);
    CHECK(vcpu[0].npf_retry.pending && vcpu[0].npf_retry.seen==0x2f31);
    CHECK(repeat_setup(2));
    on_taken=other_maps_the_hole;
    stop=harness_run(&board,&cpu[0],&vcpu[0],fetch,2);
    CHECK(stop && !strcmp(stop,"NESTED PAGE FAULT") && harness_entries==1);
    for (unsigned vcpus=1;vcpus<=2;++vcpus) {
        CHECK(repeat_setup(vcpus));
        stop=harness_run(&board,&cpu[0],&vcpu[0],fetch,2);
        CHECK(stop && !strcmp(stop,"NESTED PAGE FAULT") && harness_entries==2);
    }
    return 0;
}

/* What shows that the guest went on between two equal faults ends the record:
 * an instruction the board completes, and one element of a string of port
 * accesses, which leaves RIP where it is. */
#define DataVa UINT64_C(0xc0200000)
static void cpuid_there(UINT8 *vmcb, UINT64 *frame) { at_fault_rip(vmcb,frame); cpuid0(vmcb,frame); }
static void poll_register(UINT8 *vmcb, UINT64 *frame) { at_fault_rip(vmcb,frame); load_from=IRR_WORD; load(vmcb,frame); }
static void string_in(UINT8 *vmcb, UINT64 *frame)
{
    at_fault_rip(vmcb,frame);
    *stock_cpu_gpr(vmcb,frame,1)=5; *stock_cpu_gpr(vmcb,frame,2)=0x511; *stock_cpu_gpr(vmcb,frame,7)=DataVa;
}
static void port_in(UINT8 *vmcb, UINT64 *frame) { (void)frame; at_fault_rip(vmcb,frame); FIELD(UINT64,Rax)=0; }
#define FlashVa UINT64_C(0xc0400000)
static void store_to_flash(UINT8 *vmcb, UINT64 *frame)
{
    at_fault_rip(vmcb,frame);
    FIELD(UINT8,0xd0)=2; FIELD(UINT8,0xd1)=0x89; FIELD(UINT8,0xd2)=0x08; /* mov [rax],ecx */
    FIELD(UINT64,Rax)=FlashVa+(W01_CODE_GPA&0x1fffff);
}
static const HarnessExit completed[5]={
    {0x72,0,0,2,cpuid_there},
    {0x400,(UINT64_C(1)<<32)|4,IRR_WORD,0,poll_register},
    {0x400,(UINT64_C(1)<<32)|7,W01_CODE_GPA,0,store_to_flash},
    {0x7b,(UINT64_C(0x21)<<16)|(1u<<9)|(1u<<4)|1u,FaultRip+1,1,port_in},
    {0x7b,(UINT64_C(0x511)<<16)|(1u<<9)|0x1du,FaultRip+2,2,string_in}};
static int map_guest_data(void)
{
    UINT64 *pd=(UINT64 *)harness_ram(0x3000,EFI_PAGE_SIZE);
    if (!pd) return 0;
    pd[1]=PageGpa|0x83; pd[2]=(W01_CODE_GPA&~UINT64_C(0x1fffff))|0x83;
    return 1;
}
static void ring_in_every_guest(unsigned n) { if (n&1) (void)ring(); }
static void elsewhere(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Rip)=FaultRip+0x40; }
static int guest_went_on(void)
{
    static const HarnessExit read_again=READ_AGAIN, kicked_elsewhere={0x61,0,0,0,elsewhere};
    /* A kick ends the guest at another RIP, and it comes back. */
    for (unsigned i=0;i<20;++i) script_of[i]=i&1 ? kicked_elsewhere : read_again;
    CHECK(repeat_setup(2));
    harness_on_entry=ring_in_every_guest;
    const char *moved_on=harness_run(&board,&cpu[0],&vcpu[0],script_of,20);
    CHECK(moved_on && !strcmp(moved_on,"INVALID VMCB") && harness_entries==21);
    for (unsigned k=0;k<5;++k) {
        for (unsigned i=0;i<20;++i) script_of[i]=i&1 ? completed[k] : read_again;
        CHECK(repeat_setup(2) && map_guest_data());
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script_of,20);
        if (!stop || strcmp(stop,"INVALID VMCB") || harness_entries!=21) {
            fprintf(stderr,"line %d: completed exit %u: %s after %u entries\n",__LINE__,k,stop,harness_entries);
            return 1;
        }
    }
    return 0;
}
/* A loop on one device register, flash address or port is the same exit for
 * ever and no repeat. */
static int polls(void)
{
    for (unsigned k=0;k<5;++k) {
        for (unsigned i=0;i<2*Rounds;++i) script_of[i]=completed[k];
        CHECK(repeat_setup(2) && map_guest_data());
        unlock_limit=4*Rounds;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script_of,2*Rounds);
        if (!stop || strcmp(stop,"INVALID VMCB") || harness_entries!=2*Rounds+1 || vcpu[0].npf_retry.pending) {
            fprintf(stderr,"line %d: completed exit %u: %s after %u entries\n",__LINE__,k,stop,harness_entries);
            return 1;
        }
    }
    return 0;
}

/* ---- a guest page table changed between the fault and the board's walk ---- */
#define StoreGpa (STOCK_APIC_BASE+0x80) /* the task priority register */
static UINT64 *guest_pde(void) { return (UINT64 *)harness_ram(0x3000,EFI_PAGE_SIZE)+((STOCK_APIC_BASE>>21)&511); }
enum { Walks=16 };
static UINT64 walk_to[Walks]; /* the guest entry when the board walks after exit n; 0 not mapped */
static StockPeiPorts ports_before;
static StockXapic apic_before;
static UINT64 rip_before;
static unsigned devices_moved, rewalk_flush[Walks], sends_before_the_stop;
static void other_remaps(void)
{
    if (!harness_entries || harness_entries>Walks) return;
    *guest_pde()=walk_to[harness_entries-1];
}
static void before_the_dispatch(void)
{
    UINT8 *vmcb=page0;
    ports_before=board.ports; apic_before=vcpu[0].apic; rip_before=FIELD(UINT64,Rip);
}
static void after_the_dispatch(unsigned n)
{
    UINT8 *vmcb=page0;
    if (!n || n>Walks) return;
    rewalk_flush[n-1]=FIELD(UINT8,TlbControl); sends_before_the_stop=sends;
    if (memcmp(&ports_before,&board.ports,sizeof ports_before) || memcmp(&apic_before,&vcpu[0].apic,sizeof apic_before) ||
        rip_before!=FIELD(UINT64,Rip)) devices_moved|=1u<<(n-1);
}
static void store_there(UINT8 *vmcb, UINT64 *frame)
{
    at_fault_rip(vmcb,frame);
    *stock_cpu_gpr(vmcb,frame,3)=StoreGpa; FIELD(UINT64,Rax)=0x20;
    FIELD(UINT8,0xd0)=2; FIELD(UINT8,0xd1)=0x89; FIELD(UINT8,0xd2)=0x03; /* mov [rbx],eax */
}
#define STORE_THERE {0x400,(UINT64_C(1)<<32)|6,StoreGpa,0,store_there}
/* The task priority has eight bits: the board's local APIC refuses this value. */
static void store_too_much(UINT8 *vmcb, UINT64 *frame) { store_there(vmcb,frame); FIELD(UINT64,Rax)=0x100; }
#define STORE_REFUSED {0x400,(UINT64_C(1)<<32)|6,StoreGpa,0,store_too_much}
static const char *remapped(unsigned vcpus, const HarnessExit *script, unsigned exits)
{
    if (!repeat_setup(vcpus)) return "SETUP";
    if (vcpus>1) { second_runs(); on_send=second_leaves; } /* the owners asked before the stop kick it */
    devices_moved=0; memset(rewalk_flush,0,sizeof rewalk_flush);
    on_taken=other_remaps; harness_on_ramfb=before_the_dispatch; harness_on_entry=after_the_dispatch;
    return harness_run(&board,&cpu[0],&vcpu[0],script,exits);
}
static int guest_table_changed(void)
{
    static const HarnessExit stores[4]={STORE_THERE,STORE_THERE,STORE_THERE,STORE_THERE};
    static const HarnessExit apart[4]={STORE_THERE,{0x72,0,0,2,cpuid_there},STORE_THERE,{0x72,0,0,2,cpuid_there}};
    const UINT64 apic=(STOCK_APIC_BASE&~UINT64_C(0x1fffff))|0x83, ioapic=UINT64_C(0xfec00000)|0x83, hpet=UINT64_C(0xfe800000)|0x83;
    /* Elsewhere, elsewhere again, nowhere: resumed with a flush, nothing has
     * reached a device and RIP stays. Then the store is done, once. */
    walk_to[0]=ioapic; walk_to[1]=hpet; walk_to[2]=0; walk_to[3]=apic; walk_to[4]=apic;
    const char *stop=remapped(2,stores,4);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==5 && devices_moved==1u<<3 && vcpu[0].apic.tpr==0x20);
    CHECK(rewalk_flush[0]==StockTlbAsid && rewalk_flush[1]==StockTlbAsid && rewalk_flush[2]==StockTlbAsid && !rewalk_flush[3]);
    CHECK(!smp.shoot.epoch && !smp.editor && !sends_before_the_stop); /* nobody was stopped for it */
    CHECK(count_of("HV:NPT:AGAIN:WALK:GPA=00000000FEE00080:RIP=FFFFF80000004000:VA=00000000FEE00080:WGPA=")==(HV_DBG_NPT ? 3u : 0u));
    /* The same result again is not a change: the stop of one vCPU. */
    walk_to[0]=walk_to[1]=ioapic;
    stop=remapped(2,stores,4);
    CHECK(stop && !strcmp(stop,"NESTED PAGE FAULT") && harness_entries==2 && !devices_moved && !vcpu[0].apic.tpr);
    CHECK(strstr(harness_serial,":MST=0000000000000005:MVA=00000000FEE00080:MWG=00000000FEC00080:"));
    walk_to[0]=walk_to[1]=0;
    stop=remapped(2,stores,4);
    CHECK(stop && !strcmp(stop,"NESTED PAGE FAULT") && harness_entries==2 && strstr(harness_serial,":MST=0000000000000004:"));
    /* Another exit in between: the guest went on. */
    walk_to[0]=walk_to[2]=ioapic; walk_to[1]=walk_to[3]=walk_to[4]=apic;
    stop=remapped(2,apart,4);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==5);
    /* A table that changes every time is resumed every time; its lines end. */
    static const HarnessExit many[12]={STORE_THERE,STORE_THERE,STORE_THERE,STORE_THERE,STORE_THERE,STORE_THERE,
                                       STORE_THERE,STORE_THERE,STORE_THERE,STORE_THERE,STORE_THERE,STORE_THERE};
    for (unsigned i=0;i<Walks;++i) walk_to[i]=i&1 ? ioapic : 0;
    stop=remapped(2,many,12);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==13 && !devices_moved);
    CHECK(count_of("HV:MW:LV=0000000000000015:")==(HV_DBG_NPT ? 4u : 0u));
    /* Each vCPU has a record of its own. The same access with the same result
     * by vCPU 1, at the exit that would be vCPU 0's next, is vCPU 1's first. */
    walk_to[0]=walk_to[1]=ioapic;
    stop=remapped(2,stores,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2 && vcpu[0].rewalk.at);
    vcpu[1].run.entries=vcpu[0].rewalk.at;
    stop=run_second(stores,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2 && vcpu[1].rewalk.at==vcpu[0].rewalk.at+1);
    /* A walk that agrees and a register that refuses: nothing to walk again. */
    static const HarnessExit refused[2]={STORE_REFUSED,STORE_REFUSED};
    walk_to[0]=walk_to[1]=apic;
    stop=remapped(2,refused,2);
    CHECK(stop && !strcmp(stop,"NESTED PAGE FAULT") && harness_entries==1 && strstr(harness_serial,":MST=0000000000000006:"));
    /* One vCPU: nobody else can have changed the table. */
    walk_to[0]=ioapic;
    stop=remapped(1,stores,4);
    CHECK(stop && !strcmp(stop,"NESTED PAGE FAULT") && harness_entries==1 && !strstr(harness_serial,"HV:NPT:AGAIN"));
    return 0;
}

/* An INIT ends the record of the vCPU it is for, and no other one. */
static UINT8 pending_at_start[2];
static void look_at_record(unsigned n)
{
    look_at_start(n);
    if (n>1) return;
    pending_at_start[n]=vcpu[1].npf_retry.pending;
    if (n) return;
    /* A fault at the RIP the vCPU will start again at. */
    vcpu[1].npf_retry.pending=1; vcpu[1].npf_retry.gpa=PageGpa; vcpu[1].npf_retry.rip=0;
}
static int init_ends_the_record(void)
{
    static const HarnessExit script[1]={{0x61,0,0,0,left_by_kick}};
    CHECK(repeat_setup(2));
    vcpu[0].words.state=StockVcpuInGuest;
    vcpu[0].npf_retry.pending=1; vcpu[0].npf_retry.gpa=0x5000; vcpu[0].npf_retry.rip=FaultRip;
    const StockNpfRetry kept=vcpu[0].npf_retry;
    sleeps=0; memset(started,0,sizeof started); harness_on_sleep=startup_while_asleep; harness_on_entry=look_at_record;
    harness_script=script; harness_exits=1; harness_entries=0;
    if (!setjmp(harness_parked)) {
        (void)stock_run_vcpu(&board,&cpu[1],&vcpu[1]);
        CHECK(!"the other processor returns");
    }
    CHECK(harness_entries==2 && !pending_at_start[0] && !pending_at_start[1]);
    CHECK(!memcmp(&kept,&vcpu[0].npf_retry,sizeof kept));
    return 0;
}

static UINT8 start_flush[4];
static void look_at_start_entry(unsigned n) { UINT8 *vmcb=page1; if (n<4) start_flush[n]=FIELD(UINT8,TlbControl); }
static void other_changes_the_table(unsigned n)
{
    look_at_entry(n);
    if (n==1) { (void)stock_smp_shoot_begin(&smp.shoot); smp.changed_by=1; }
}
static const HarnessExit three_cpuid[3]={{0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0},{0x72,0,0,2,cpuid0}};
/* The first entry flushes, and the first one after another vCPU's change. */
static int flush_after_a_change(void)
{
    CHECK(setup(2));
    harness_on_entry=other_changes_the_table;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],three_cpuid,3);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==4);
    CHECK(flush_at[0] && !flush_at[1] && flush_at[2] && !flush_at[3] && vcpu[0].flush_seen==1);
    return 0;
}

/* Another vCPU stores to the guest's page table entry while an access through it
 * is emulated here: the store stays. */
static volatile __int64 *guest_leaf;
static void other_stores(volatile __int64 *word) { if (word==guest_leaf) *word|=1<<9; }
static int guest_entry_kept(void)
{
    CHECK(setup(2));
    guest_leaf=(volatile __int64 *)harness_ram(0x1000,0x3000)+1024+((STOCK_APIC_BASE>>21)&511);
    load_from=IRR_WORD; on_or=other_stores;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],read_irr,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2 && (*guest_leaf&0x220)==0x220);
    return 0;
}

/* The exits behind the lines that describe one vCPU's exit. */
#define LazyFailGpa UINT64_C(0x3a00000)
static void vm_flag(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Flags)=0x20002; }
static void out_string(UINT8 *vmcb, UINT64 *frame)
{
    *stock_cpu_gpr(vmcb,frame,1)=1; *stock_cpu_gpr(vmcb,frame,2)=0x511; *stock_cpu_gpr(vmcb,frame,6)=0x5000;
}
static void wire_request(UINT8 *vmcb, UINT64 *frame)
{
    *stock_cpu_gpr(vmcb,frame,0)=1; *stock_cpu_gpr(vmcb,frame,10)=HV_WIRE_SENTINEL; *stock_cpu_gpr(vmcb,frame,11)=1;
}
static void not_executable_again(UINT8 *vmcb, UINT64 *frame)
{
    (void)vmcb; (void)frame;
    w01_table(arena,stock_dxe_window_find(PageGpa))[(PageGpa>>12)&511]=(stock_ram.backing_pa+PageGpa)|W01_NX|7;
}
static const HarnessExit smi_exit[1]={{0x62,0,0,0,0}};
static const HarnessExit shutdown_exit[1]={{0x7f,0,0,0,0}};
static const HarnessExit refused_exec[1]={{0x400,(UINT64_C(1)<<32)|0x15,LazyFailGpa,0,vm_flag}};
static const HarnessExit refused_out[1]={{0x7b,0x05110e1c,UINT64_C(0xfffff80000001002),2,out_string}};
static const HarnessExit wire_exit[1]={{0x72,0,0,2,wire_request}};
static const HarnessExit undefined_opcode[1]={{0x46,0,0,0,0}};
static const HarnessExit exec_twice[2]={{0x400,(UINT64_C(1)<<32)|0x15,PageGpa,0,0},
                                        {0x400,(UINT64_C(1)<<32)|0x15,PageGpa,0,not_executable_again}};
static void change_controls(void) { UINT8 *vmcb=page0; FIELD(UINT32,0x14)^=1; }
static void break_controls(void) { harness_on_ramfb=change_controls; }
static void trace_exits(void) { stock_probe_trace=1; stock_trace_exit=0; }
/* 1: the first line with this beginning ends in the field of vCPU k; 0: it does
 * not; -1: there is no such line. */
static int names_vcpu(const char *head, unsigned k)
{
    char field[24];
    const char *p=strstr(harness_serial,head), *end=p ? strstr(p,"\r\n") : 0;
    if (!end) return -1;
    const int length=snprintf(field,sizeof field,":V=%016X",k);
    return end-p>length && !memcmp(end-length,field,(size_t)length);
}
/* On a board with several vCPUs a line about one vCPU's exit ends in its
 * number; with one vCPU it is the line it was. */
static int lines_name_the_vcpu(void)
{
    static const HarnessExit reads[2]={READ_AGAIN,READ_AGAIN};
    /* `only`: the number of vCPUs the line is for, 0 any. */
    static const struct { const char *head; int built; const HarnessExit *script; unsigned exits; void (*begin)(void); unsigned only; } lines[]={
        {"HV:UNH",1,smi_exit,1,0}, {"HV:UNH",1,shutdown_exit,1,0}, {"HV:NPF:GPA=",1,refused_exec,1,0}, {"HV:LAZYFAIL:GPA=",HV_DBG_NPT,refused_exec,1,0},
        {"HV:IOFAIL=",1,refused_out,1,0}, {"HV:WIRE:RCX=",HV_WIRE,wire_exit,1,0}, {"HV:CC:IC=",1,two_cpuid,1,break_controls},
        {"HV:REPEXE:P=",1,exec_twice,2,0,1}, {"HV:NPT:AGAIN:EXEC:P=",HV_DBG_NPT,exec_twice,2,0,2},
        {"HV:NPT:AGAIN:GPA=",HV_DBG_NPT,exec_twice,2,0,2}, {"HV:NPF:CLASS=",1,reads,2,0},
        {"HV:NPT:RETRY:CLASS=",HV_DBG_NPT,reads,2,0},
        {"HV:EX:",HV_DBG_CPU,two_cpuid,1,trace_exits}, {"HV:EXC=",HV_DBG_EVENT,undefined_opcode,1,0}};
    for (unsigned i=0;i<sizeof lines/sizeof lines[0];++i) for (unsigned n=1;n<=2;++n) {
        CHECK(setup(n) && harness_ram(PageGpa,EFI_PAGE_SIZE) && harness_ram(LazyFailGpa,EFI_PAGE_SIZE));
        if (lines[i].begin) lines[i].begin();
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],lines[i].script,lines[i].exits);
        stock_probe_trace=0;
        const int found=names_vcpu(lines[i].head,0), wanted=lines[i].built && (!lines[i].only || lines[i].only==n) ? n==2 : -1;
        if (found!=wanted) {
            fprintf(stderr,"line %d: %s with %u vCPUs: %d, not %d (stop %s)\n",__LINE__,lines[i].head,n,found,wanted,stop);
            return 1;
        }
    }
    /* Another vCPU's own number. */
    CHECK(setup(2));
    const char *stop=run_second(smi_exit,1);
    CHECK(stop && !strcmp(stop,stock_exit_find(0x62)->name) && harness_entries==1 && names_vcpu("HV:UNH",1)==1);
    return 0;
}

#define INTR UINT64_C(0x80000050)
static void nmi_in_interrupt(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,0x88)=INTR; }
/* The image `dropevent`. As in given_up_entry(), the kick of the entry given up
 * is outstanding at the next one: its exception is lost without a trace, an
 * interrupt is not. Without a kick outstanding, where that entry ends in the
 * CPUID, the exception goes in. */
static int fault_drops_event(void)
{
    static const HarnessExit exception[3]={{0x61,0,0,0,nmi_in_delivery},{0x61,0,0,0,0},{0x72,0,0,2,cpuid0}};
    static const HarnessExit interrupt[3]={{0x61,0,0,0,nmi_in_interrupt},{0x61,0,0,0,0},{0x72,0,0,2,cpuid0}};
    static const HarnessExit quiet[2]={{0x61,0,0,0,nmi_in_delivery},{0x72,0,0,2,cpuid0}};
    static const struct { const HarnessExit *script; unsigned exits; void (*unlocked)(void); UINT64 submitted, injected; } cases[3]={
        {exception,3,ring_at_second_release,GP,0}, {interrupt,3,ring_at_second_release,INTR,INTR}, {quiet,2,0,GP,GP}};
    for (unsigned i=0;i<3;++i) {
        CHECK(setup(2));
        harness_on_entry=around_the_given_up_entry; on_unlock=cases[i].unlocked;
        injected=submitted=~0ull;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],cases[i].script,cases[i].exits);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==cases[i].exits+1);
        CHECK(submitted==cases[i].submitted && injected==cases[i].injected);
        CHECK(!vcpu[0].events.submitted && !vcpu[0].events.queued);
    }
    return 0;
}

/* The image `keepvector`: of the local APIC model an INIT leaves the requests,
 * and nothing else. */
static int fault_keeps_vector(void)
{
    CHECK(setup(2));
    StockXapic want=vcpu[1].apic, *apic=&vcpu[1].apic;
    stock_vcpu_apic_cold(&want,1);
    want.irr[Vector>>5]=1u<<(Vector&31);
    apic->svr=0x1ff; apic->tpr=0x20; apic->isr[1]=1; apic->irr[Vector>>5]=1u<<(Vector&31);
    smp.record[1].init_req=1;
    stock_vcpu_start(&vcpu[1],&smp.record[1],1,&stock_npt_tlb);
    CHECK(!smp.record[1].init_req && !memcmp(apic,&want,sizeof want));
    return 0;
}

/* The image `nearflush`: vCPU 0 flushes after a change by vCPU 1, whose
 * neighbour it is. After one by vCPU 2 it records the change without a flush and
 * enters all the same. Only the number of that vCPU counts: this board has two. */
static uint32_t changer;
static void changer_changes_the_table(unsigned n)
{
    look_at_entry(n);
    if (n==1) { (void)stock_smp_shoot_begin(&smp.shoot); smp.changed_by=changer; }
}
static int fault_flushes_near(void)
{
    for (changer=1;changer<3;++changer) {
        CHECK(setup(2));
        harness_on_entry=changer_changes_the_table;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],three_cpuid,3);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==4);
        CHECK(flush_at[0] && !flush_at[1] && (flush_at[2]!=0)==(changer==1) && !flush_at[3] && vcpu[0].flush_seen==1);
    }
    return 0;
}

/* vCPU 1 runs its loop from an accepted STARTUP at vector 9Fh through the
 * script, until it parks. */
#define StartGpa UINT64_C(0x9f000)
static int started_runs(const HarnessExit *script, unsigned count)
{
    CHECK(setup(2));
    smp.record[1].life=StockVcpuStarted; smp.record[1].startup_req=1; smp.record[1].startup_vector=0x9f;
    harness_script=script; harness_exits=count; harness_entries=0; harness_on_entry=look_at_start_entry;
    if (!setjmp(harness_parked)) {
        (void)stock_run_vcpu(&board,&cpu[1],&vcpu[1]);
        CHECK(!"the other processor returns");
    }
    return 0;
}
static void in_long_mode(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,Cr0)=0x80000033u; FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT64,Cr4)=0x6f8;
    FIELD(UINT16,Cs+2)=0x29b; FIELD(UINT64,Cs+8)=0; FIELD(UINT64,Rip)=StartGpa+0x100; FIELD(UINT64,Rax)=0;
}
static void in_real_mode_again(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,Cr0)=0x60000010u; FIELD(UINT64,GuestEfer)=SVME; FIELD(UINT64,Cr4)=0;
    FIELD(UINT16,Cs+2)=0x9b; FIELD(UINT64,Cs+8)=0x8000; FIELD(UINT64,Rip)=0;
}
static UINT64 low_leaf(UINT64 gpa) { return w01_table(arena,W01PtRam)[gpa>>12]&~UINT64_C(0x60); }
/* The first fetch of a started vCPU, in real mode from a page nobody has
 * executed: admitted, flushed at the next entry, published to the others. The
 * first exit in 64-bit code ends that; back in real mode it is a stop again. */
static int start_on_a_fresh_page(void)
{
    static const HarnessExit script[3]={{0x400,(UINT64_C(1)<<32)|0x15,StartGpa,0,0},{0x72,0,0,2,in_long_mode},
                                        {0x400,(UINT64_C(1)<<32)|0x15,0x8000,0,in_real_mode_again}};
    const char stopped[]="HV:NPF:GPA=0000000000008000:RIP=0000000000000000:INFO=0000000100000011:";
    CHECK(!started_runs(script,3));
    CHECK(harness_entries==3 && board.stop.vcpu==1 && board.stop.reason && !strcmp(board.stop.reason,"NESTED PAGE FAULT"));
    CHECK(low_leaf(StartGpa)==((stock_ram.backing_pa+StartGpa)|5) && low_leaf(0x8000)==((stock_ram.backing_pa+0x8000)|W01_NX|7));
    CHECK(start_flush[1] && !start_flush[2] && smp.shoot.epoch==1 && smp.changed_by==1);
    CHECK(count_of("HV:NPF:GPA=")==1 && strstr(harness_serial,stopped) && names_vcpu("HV:NPF:GPA=",1)==1);
    CHECK(!vcpu[1].pre_long && stock_apstart_grant_count==1);
#if HV_APSTART_OBSERVE
#define STEP(n,kind) "HV:APSTART:V=0000000000000001:N=000000000000000" n ":" kind ":MODE="
    CHECK(strstr(harness_serial,STEP("1","STARTUP") "real:CS=000000000009F000:RIP=0000000000000000:GPA=000000000009F000:INFO=000000000000009F\r\n"
                                STEP("2","EXEC") "real:CS=000000000009F000:RIP=0000000000000000:GPA=000000000009F000:INFO=0000000100000015\r\n"
                                STEP("3","LONG") "long:CS=0000000000000000:RIP=000000000009F100:"));
#endif
    CHECK(count_of("HV:APSTART:")==(HV_APSTART_OBSERVE ? 3u : 0u));
    return 0;
}

/* The 2 MiB block of a start page is rebuilt while its vCPU is between paging
 * on and 64-bit code, as when another vCPU enters an image there: the page is
 * served again. The next page, new to the vCPU, is a stop. */
#define BlockGpa UINT64_C(0x7e000000)
static UINT64 block_leaf(unsigned page)
{
    return w01_table(arena,stock_dxe_window_find(BlockGpa))[page]&~UINT64_C(0x60);
}
static void in_flat_code(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,Cr0)=0x60000011u; FIELD(UINT16,Cs+2)=0xc9b; FIELD(UINT64,Cs+8)=0; FIELD(UINT64,Rip)=BlockGpa;
}
static UINT64 leaf_before_rebuild, leaf_after_rebuild;
static void paged_and_rebuilt(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,Cr0)=0x80000011u; FIELD(UINT64,GuestEfer)=SVME|0x500; FIELD(UINT64,Cr4)=0x20; FIELD(UINT64,Rip)=0x40007a;
    leaf_before_rebuild=block_leaf(0);
    (void)stock_dxe_rebuild_window(page0,arena,BlockGpa,BlockGpa);
    leaf_after_rebuild=block_leaf(0);
}
static int start_page_in_a_rebuilt_block(void)
{
    static const HarnessExit script[4]={{0x400,(UINT64_C(1)<<32)|0x15,StartGpa,0,0},
                                        {0x400,(UINT64_C(1)<<32)|0x15,BlockGpa,0,in_flat_code},
                                        {0x400,(UINT64_C(1)<<32)|0x15,BlockGpa,0,paged_and_rebuilt},
                                        {0x400,(UINT64_C(1)<<32)|0x15,BlockGpa+0x1000,0,0}};
    const UINT64 own=stock_ram.backing_pa+BlockGpa;
    leaf_before_rebuild=leaf_after_rebuild=0;
    CHECK(!started_runs(script,4));
    CHECK(leaf_before_rebuild==(own|5) && leaf_after_rebuild==(own|W01_NX|7));
    CHECK(harness_entries==4 && board.stop.reason && !strcmp(board.stop.reason,"NESTED PAGE FAULT"));
    CHECK(count_of("HV:NPF:GPA=")==1 && strstr(harness_serial,"HV:NPF:GPA=000000007E001000:"));
    CHECK(block_leaf(0)==(own|5) && block_leaf(1)==((own+0x1000)|W01_NX|7));
    CHECK(start_flush[3] && stock_apstart_grant_count==2 && vcpu[1].pre_long);
    return 0;
}

static void reset_value(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Rax)=6; }
/* A port before 64-bit mode is refused; the observation image serves it, but no
 * string form, and a reset asked for there ends the run. A device access stops
 * in both. */
static int devices_before_long_mode(void)
{
    static const HarnessExit reset[1]={{0x7b,0x0cf90010,2,2,reset_value}};
    static const HarnessExit ports[2]={{0x7b,0x00210010,2,2,0},{0x7b,0x05110e1c,4,2,0}};
    static const HarnessExit device[1]={{0x400,(UINT64_C(1)<<32)|4,IRR_WORD,0,0}};
    CHECK(!started_runs(ports,2));
    CHECK(harness_entries==(HV_APSTART_OBSERVE ? 2u : 1u) && board.stop.reason && !strcmp(board.stop.reason,"IOIO REFUSED"));
    CHECK(count_of("HV:IOFAIL=")==1 && count_of(":IO:MODE=real:")==(HV_APSTART_OBSERVE ? 2u : 0u));
    CHECK(!started_runs(reset,1));
    CHECK(harness_entries==1 && board.stop.reason && !strcmp(board.stop.reason,HV_APSTART_OBSERVE ? "GUEST RESET CF9" : "IOIO REFUSED"));
    CHECK(!started_runs(device,1));
    CHECK(harness_entries==1 && board.stop.reason && !strcmp(board.stop.reason,"NESTED PAGE FAULT"));
    CHECK(count_of("HV:NPF:GPA=")==1 && count_of(":MMIO:MODE=real:")==(HV_APSTART_OBSERVE ? 1u : 0u));
    return 0;
}

/* The stops of the fixture's four negative images (smp_fixture.h, SF_MODE_),
 * from the exits those guests cause, with the lines a boot must show. */
#define AfterPei (W01PeiFvGpa+(UINT64)W01PeiFvBytes)
static void after_the_pei_volume(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,Cr0)=0x60000011u; FIELD(UINT16,Cs+2)=0xc9b; FIELD(UINT64,Cs+8)=0; FIELD(UINT64,Rip)=AfterPei+0x100;
}
static void after_the_legacy_hole(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT16,Cs)=0xffff; FIELD(UINT64,Cs+8)=0xffff0; FIELD(UINT64,Rip)=0x10; /* still real mode */
}
#define LeadGpa(n) (0x20000+(n)*UINT64_C(0x1000))
static void next_lead_page(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,Cs+8)=LeadGpa(harness_entries-1); FIELD(UINT64,Rip)=0; /* the exit's own address is stored later */
}
static int stops_of_the_negative_guests(void)
{
    static const HarnessExit high[2]={{0x400,(UINT64_C(1)<<32)|0x15,StartGpa,0,0},
                                      {0x400,(UINT64_C(1)<<32)|0x15,AfterPei,0,after_the_pei_volume}};
    static const HarnessExit real[2]={{0x400,(UINT64_C(1)<<32)|0x15,StartGpa,0,0},
                                      {0x400,(UINT64_C(1)<<32)|0x15,Q35_PC_HOLE_END,0,after_the_legacy_hole}};
    static const HarnessExit out[1]={{0x7b,0x03f80090,6,1,0}};
    HarnessExit pages[STOCK_APSTART_PAGES+1];
    CHECK(!started_runs(high,2));
    CHECK(harness_entries==2 && board.stop.reason && !strcmp(board.stop.reason,"NESTED PAGE FAULT") && stock_apstart_grant_count==1);
    CHECK(strstr(harness_serial,"HV:NPF:GPA=0000000000900000:RIP=0000000000900100:INFO=0000000100000011:"));
    CHECK(!started_runs(real,2));
    CHECK(harness_entries==2 && board.stop.reason && !strcmp(board.stop.reason,"NESTED PAGE FAULT") && stock_apstart_grant_count==1);
    CHECK(strstr(harness_serial,"HV:NPF:GPA=0000000000100000:RIP=0000000000000010:INFO=0000000100000011:"));
    CHECK(low_leaf(Q35_PC_HOLE_END)==((stock_ram.backing_pa+Q35_PC_HOLE_END)|W01_NX|7));
    CHECK(!started_runs(out,1));
#if HV_APSTART_OBSERVE
    CHECK(board.stop.reason && strcmp(board.stop.reason,"IOIO REFUSED"));
#else
    CHECK(harness_entries==1 && board.stop.reason && !strcmp(board.stop.reason,"IOIO REFUSED"));
    CHECK(strstr(harness_serial,":WHY=IOIO PRECONDITION"));
#endif
    for (unsigned n=0;n<=STOCK_APSTART_PAGES;++n)
        pages[n]=(HarnessExit){0x400,(UINT64_C(1)<<32)|0x15,LeadGpa(n),0,next_lead_page};
    CHECK(!started_runs(pages,STOCK_APSTART_PAGES+1));
#if HV_APSTART_OBSERVE
    CHECK(stock_apstart_grant_count==STOCK_APSTART_PAGES+1);
#else
    CHECK(harness_entries==STOCK_APSTART_PAGES+1 && board.stop.reason && !strcmp(board.stop.reason,"AP START PAGE LIMIT"));
    CHECK(stock_apstart_grant_count==STOCK_APSTART_PAGES && low_leaf(0x27000)==((stock_ram.backing_pa+0x27000)|5) &&
          low_leaf(0x28000)==((stock_ram.backing_pa+0x28000)|W01_NX|7));
    CHECK(strstr(harness_serial,"HV:SMP:STOP:AP START:VCPU=0000000000000001:GPA=0000000000028000:PAGES=0000000000000008:"
                                "HIGH=0000000000000000:FLIPS=0000000000000000\r\n") && !count_of("HV:NPF:GPA="));
#endif
    return 0;
}
#if HV_APSTART_OBSERVE
/* INIT ends a start with its totals; a write to a start page by a vCPU past its
 * start is told. */
static const HarnessExit write_start_page[1]={{0x400,(UINT64_C(1)<<32)|7,StartGpa+0x40,0,0}};
static int observed_around_the_start(void)
{
    static const HarnessExit two[2]={{0x400,(UINT64_C(1)<<32)|0x15,StartGpa,0,0},{0x61,0,0,0,0}};
    CHECK(!started_runs(two,1) && stock_apstart_grant_count==1);
    memset(&board.stop,0,sizeof board.stop); memset(&board.lock,0,sizeof board.lock); harness_serial[0]=0; StockNmiBoardStop=0;
    w01_table(arena,W01PtRam)[StartGpa>>12]=(stock_ram.backing_pa+StartGpa)|5;
    vcpu[1].words.state=StockVcpuHost; vcpu[0].words.request=0; harness_on_entry=0;
    (void)harness_run(&board,&cpu[0],&vcpu[0],write_start_page,1);
    CHECK(count_of("HV:APSTART:V=0000000000000000:N=0000000000000001:PEER-WRITE:MODE=long:")==1);

    CHECK(setup(2));
    vcpu[0].words.state=StockVcpuInGuest;
    sleeps=0; harness_on_sleep=startup_while_asleep; harness_on_entry=look_at_start;
    static const HarnessExit kicked[1]={{0x61,0,0,0,left_by_kick}};
    harness_script=kicked; harness_exits=1; harness_entries=0;
    if (!setjmp(harness_parked)) { (void)stock_run_vcpu(&board,&cpu[1],&vcpu[1]); CHECK(!"the other processor returns"); }
    CHECK(count_of(":STARTUP:MODE=real:")==2 && count_of(":INIT:MODE=")==1);
    return 0;
}
#endif

#if HV_FORCED_EXIT
/* ---- the forced exit with several vCPUs ---- */
/** setup() with the timer of vCPU 0's processor set up before the test's hooks
 * are in place; as in harness_run() it costs the board no time. */
static int forced_setup_of(unsigned vcpus)
{
    if (!setup(vcpus)) return 0;
    const UINT64 clock=harness_clock, reads=harness_clock_reads;
    if (harness_fexit_start(&cpu[0])) return 0;
    harness_clock=clock; harness_clock_reads=reads;
    return 1;
}
static int forced_setup(void) { return forced_setup_of(2); }
static unsigned if_wrong, lock_in_window;
static void look_at_the_window(void) { if (board.lock.next!=board.lock.serving) ++lock_in_window; }
static void look_at_the_take(void) { if (harness_if) ++if_wrong; }
static void timer_and_kick(unsigned n)
{
    if (!harness_if) ++if_wrong; /* VMRUN saves IF = 1, everything else runs with 0 */
    if (n<2) harness_apic.pending=1;
    if (!n) rang=ring();
}
static void timer_and_foreign_nmi(unsigned n) { if (!n) { harness_apic.pending=1; harness_nmi_pending=1; } }
/* A kick that is pending at an exit 60h is taken in the timer's window and is
 * the kick that was sent; the exit 60h after it is judged by itself. The same
 * NMI without a kick is a stop. The window opens before the lock is taken. */
static int kick_in_the_timer_window(void)
{
    static const HarnessExit script[2]={{0x60,0,0,0,0},{0x60,0,0,0,0}};
    CHECK(forced_setup());
    if_wrong=lock_in_window=0;
    harness_on_entry=timer_and_kick; harness_on_window=look_at_the_window; on_taken=look_at_the_take;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,2);
    harness_on_window=0;
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3 && rang==StockKickSent);
    CHECK(cpu[0].kick.sent==1 && cpu[0].kick.taken==1 && !cpu[0].kick.pending && cpu[0].fexit.exits==2);
    CHECK(!if_wrong && !lock_in_window);
#if HV_DBG_COUNTERS
    CHECK(!cpu[0].fexit.kicks); /* the timer ended both runs */
#endif
    CHECK(forced_setup());
    harness_on_entry=timer_and_foreign_nmi;
    stop=harness_run(&board,&cpu[0],&vcpu[0],script,1);
    CHECK(stop && !strcmp(stop,"PHYSICAL NMI") && harness_entries==1);
    return 0;
}

static void timer_in_second_guest(unsigned n) { if (n==1) harness_apic.pending=1; }
static void taken_during_the_timer_exit(void) { if (harness_entries==2) take_execute_away(); }
/* An exit 60h between two reports of one nested fault says nothing about the
 * guest: an owner that does not grant is still found at the second report. When
 * another vCPU takes the right away during that exit, the fault is answered
 * again, because the look before the entry that ended in 60h saw the right. */
static int forced_exit_between_two_reports(void)
{
    static const HarnessExit script[3]={FETCH_AGAIN,{0x60,0,0,0,0},FETCH_AGAIN};
    for (unsigned lost=0;lost<2;++lost) {
        CHECK(forced_setup() && harness_ram(PageGpa,EFI_PAGE_SIZE));
        { UINT8 *vmcb=page0; FIELD(UINT64,Rip)=FaultRip; }
        if (lost) on_taken=taken_during_the_timer_exit; else on_exchange=take_execute_away;
        harness_on_entry=timer_in_second_guest;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,3);
        CHECK(stop && !strcmp(stop,lost ? "INVALID VMCB" : "NPF NOT GRANTED REPEAT") && harness_entries==(lost ? 4u : 3u));
        CHECK(cpu[0].fexit.exits==1 && vcpu[0].npf_retry.reports==2 && vcpu[0].npf_retry.longest==lost);
    }
    return 0;
}

enum { Higher=0x71 };
static unsigned back_too_soon, waits_at_entry;
static void higher_at_the_first_release(void)
{
    if (unlocks==1) { stock_smp_ipi_request(&smp.record[0],Higher); rang=ring(); }
}
static void look_at_the_retake(void)
{
    look_at_the_take();
    if (unlocks==1 && BIT_OF(vcpu[0].apic.irr)) ++back_too_soon;
}
static void look_at_what_is_armed(unsigned n)
{
    look_at_control(n);
    if (!n) waits_at_entry=BIT_OF(vcpu[0].apic.irr);
}
/* The request that makes the loop give an entry up is of a higher class than
 * the vector armed for it: the entry that runs carries the higher one, and the
 * first waits in IRR. It goes back there only with the board lock held. */
static int higher_vector_at_a_given_up_entry(void)
{
    static const HarnessExit script[2]={{0x61,0,0,0,0},{0x72,0,0,2,cpuid0}};
    CHECK(forced_setup());
    vcpu[0].apic.svr=0x1ff; vcpu[0].apic.irr[Vector>>5]=1u<<(Vector&31);
    if_wrong=back_too_soon=waits_at_entry=harness_absorb_if=0; rang=StockKickNotNeeded;
    on_unlock=higher_at_the_first_release; on_taken=look_at_the_retake; harness_on_entry=look_at_what_is_armed;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,2);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3 && rang==StockKickSent);
    CHECK((control_at[0]&StockEvtVIrq) && ((control_at[0]&StockEvtVPrio)>>16)==(Higher>>4) && waits_at_entry);
    CHECK(!back_too_soon && !if_wrong);
    CHECK(cpu[0].kick.taken==1 && !harness_absorb_if); /* the exit 61h took the kick in the absorb window */
#if HV_DBG_COUNTERS
    CHECK(cpu[0].fexit.kicks==1 && !cpu[0].fexit.hlts);
#endif
    return 0;
}

static unsigned looks_in_wait, counts_in_wait, count_at_entry;
static void look_in_the_wait(void)
{
    time_passes();
    if (smp.wait.timekeeper) return; /* vCPU 0 has the role only while it polls */
    ++looks_in_wait;
    if (harness_apic.reg[StockFexitInitialCount/16] || cpu[0].fexit.armed) ++counts_in_wait;
}
static void look_at_the_count(unsigned n) { if (!n) count_at_entry=harness_apic.reg[StockFexitInitialCount/16]; }
/* The count that ran for the guest is stopped before a halted vCPU waits. */
static int no_count_in_the_wait(void)
{
    CHECK(forced_setup());
    arm_timer();
    clock_calls=looks_in_wait=counts_in_wait=count_at_entry=0;
    harness_on_clock=look_in_the_wait; harness_on_entry=look_at_the_count;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],hlt_on,1);
    harness_on_clock=0;
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
    CHECK(count_at_entry && looks_in_wait && !counts_in_wait);
#if HV_DBG_COUNTERS
    CHECK(cpu[0].fexit.hlts==1 && !cpu[0].fexit.kicks);
#endif
    return 0;
}

static UINT64 count_ends;
static void look_at_the_end_of_the_count(unsigned n)
{
    if (!n) count_ends=harness_apic.loaded_at+harness_apic.reg[StockFexitInitialCount/16]/5;
}
/* Another processor's reading has put the board clock ahead of this one's by
 * 0.3 ms. The count is for the 1 ms to the deadline on the own clock: one for
 * the 0.7 ms on the board's would end the guest's run too early. */
static int count_from_the_own_reading(void)
{
    CHECK(forced_setup());
    arm_timer(); board.clock.floor+=3000;
    count_ends=0; harness_on_entry=look_at_the_end_of_the_count;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
    CHECK(count_ends>=board.clock.epoch+10000 && count_ends<board.clock.epoch+10100);
    return 0;
}

static StockFexit record_at_release;
static void remember_the_record(void) { memcpy(&record_at_release,&cpu[0].fexit,sizeof record_at_release); }
static void compare_the_record(unsigned n)
{
    (void)n;
    if (memcmp(&record_at_release,&cpu[0].fexit,sizeof record_at_release)) ++moved;
}
/* As nothing_after_the_release(), for the timer's record: another processor
 * prints it in a snapshot as soon as it has the lock. */
static int timer_written_before_the_release(void)
{
    CHECK(forced_setup());
    arm_timer(); moved=0;
    on_unlock=remember_the_record; harness_on_entry=compare_the_record;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,2);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3 && cpu[0].fexit.arms && !moved);
    return 0;
}

/* The RTC is on. While a waiting processor polls the clock and raises its
 * edges, a vCPU that enters the guest arms nothing for them; when nobody polls
 * it does. */
static int rtc_while_somebody_polls(void)
{
    for (unsigned polls=0;polls<2;++polls) {
        CHECK(forced_setup());
        second_runs(); rtc_entry(Vector,0); board.rtc_next_ns=1000000;
        if (polls) { smp.wait.timekeeper=1; vcpu[1].words.state=StockVcpuPolling; }
        count_at_entry=0; harness_on_entry=look_at_the_count;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,1);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK(polls ? !count_at_entry : count_at_entry!=0);
    }
    return 0;
}

#if STOCK_HOLD_LINES
static unsigned readings_held;
static void timer_while_held(unsigned n)
{
    if (n) return;
    harness_apic.pending=1;
    stock_board_lock_draw(&board.lock,&other,1,0); other_holds=1; readings_held=0;
}
/* The exit reads the clock once before it asks for the lock. */
static void release_after_a_millisecond(void)
{
    if (!other_holds || !readings_held++) return;
    harness_clock+=10000; other_holds=0; tsc_now+=50000000;
    stock_board_lock_release(&board.lock);
}
/* LOCKWAIT shows that another processor held the lock when the timer ended the
 * guest's run. That wait is no hold of the processor that waited. */
static int lock_wait_of_a_timer_exit(void)
{
    static const HarnessExit timer_exit[1]={{0x60,0,0,0,0}};
    CHECK(forced_setup());
    other_holds=0; harness_on_entry=timer_while_held; harness_on_clock=release_after_a_millisecond;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],timer_exit,1);
    harness_on_clock=0;
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2 && cpu[0].fexit.exits==1);
    CHECK(cpu[0].fexit.lockwait>=1000000 && cpu[0].fexit.lockwait<1100000);
    CHECK(vcpu[0].hold.tsc && vcpu[0].hold.tsc<50000000);
    return 0;
}
static UINT64 rip_of_the_long_exit;
static void long_second_exit(void)
{
    if (harness_entries!=2) return;
    tsc_now+=1000000; stock_hold_disk+=300000; stock_hold_picture+=200000;
    rip_of_the_long_exit=vcpu[0].run.rip;
}
/* The longest hold of the lock is kept with the exit it followed and with its
 * parts; a shorter one behind it changes nothing and starts with no parts. */
static int longest_hold_is_named(void)
{
    CHECK(forced_setup());
    rip_of_the_long_exit=0; harness_on_ramfb=long_second_exit;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],two_cpuid,2);
    const StockHold *h=&vcpu[0].hold;
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3);
    CHECK(h->tsc>=1000000 && h->tsc<1100000 && h->disk==300000 && h->picture==200000);
    CHECK(h->exitcode==0x72 && rip_of_the_long_exit && h->rip==rip_of_the_long_exit);
    CHECK(!stock_hold_disk && !stock_hold_picture && !vcpu[1].hold.tsc);
    return 0;
}
#endif

/* ---- a count whose edge somebody has raised before its interrupt was taken ---- */
enum { ByKick, ByExit, BeforeEntry, ByHalt, Edges=4 }; /* what comes between the edge and the interrupt */
static unsigned between, edges;
static HarnessExit edge_exits[Edges+2];
static void (*route_pin)(void *context, StockXapic *apic, unsigned pin);
static void count_the_edge(void *context, StockXapic *apic, unsigned pin) { ++edges; route_pin(context,apic,pin); }
/* The clock sample of an exit of vCPU 1, under the board lock. */
static void second_samples(void)
{
    StockBoardLockWaiter w;
    stock_board_lock_draw(&board.lock,&w,1,0);
    if (stock_clock_sample(&board.clock,&cpu[1].clock)) { fprintf(stderr,"the clock of vCPU 1\n"); exit(1); }
    stock_rtc_tick(&board.ports,&vcpu[1].apic,stock_clock_elapsed_ns(&board.clock),&board.rtc_next_ns);
    stock_board_lock_release(&board.lock);
}
static int past_the_edge(void) { return (harness_clock-board.clock.epoch)*100u>=board.rtc_next_ns; }
/* vCPU 0 computes until its count ends or a kick comes. */
static void computes(unsigned n)
{
    static const HarnessExit script_over={~0ull,0,0,0,0}, timer={0x60,0,0,0,0}, kick={0x61,0,0,0,0},
                             own[2]={{0x72,0,0,2,cpuid0},{0x78,0,0,1,halt_on}};
    harness_script=edge_exits; harness_exits=n+1;
    if (n>=Edges || (between==ByHalt && n)) { edge_exits[n]=script_over; return; }
    if (harness_timer_due()) { edge_exits[n]=timer; return; } /* requested before the entry: the run ends at once */
    while (!harness_timer_due() && !harness_nmi_pending) {
        harness_clock+=10;
        if (between==ByKick && past_the_edge()) { second_samples(); harness_clock+=50; }
    }
    (void)harness_timer_due();
    edge_exits[n]=harness_nmi_pending ? kick : between==ByExit ? own[0] : between==ByHalt ? own[1] : timer;
}
static void edge_behind_the_first_release(void)
{
    if (unlocks!=1) return;
    while (!past_the_edge()) harness_clock+=10;
    harness_clock+=50;
    (void)harness_timer_due();
    second_samples();
}
/* vCPU 0 is armed for the RTC, whose edges go to vCPU `to`. */
static int edge_setup(unsigned how, unsigned to)
{
    if (!forced_setup()) return 0;
    between=how; edges=0; clock_calls=0;
    second_runs(); vcpu[0].apic.svr=vcpu[1].apic.svr=0x1ff; rtc_entry(Vector,to); board.rtc_next_ns=1000000;
    route_pin=board.ports.interrupt; board.ports.interrupt=count_the_edge;
    harness_on_entry=computes;
    return 1;
}
static const char *edge_run(void) { return harness_run(&board,&cpu[0],&vcpu[0],edge_exits,1); }
/* Another processor's exit raises the edge and kicks, vCPU 0 leaves by an exit
 * of its own, or the entry is given up: the interrupt of the count is still
 * requested when the next count is written. It is taken there and ends no run
 * of the guest, whose edge comes once. The same when the vCPU halts and its
 * count is stopped. */
static int interrupt_behind_its_edge(void)
{
    for (unsigned how=ByKick;how<=ByHalt;++how) {
        CHECK(edge_setup(how,how==ByHalt));
        if (how==BeforeEntry) on_unlock=edge_behind_the_first_release;
        if (how==ByHalt) { arm_timer(); vcpu[0].apic.initial=1500000; harness_on_clock=time_passes; }
        const char *stop=edge_run();
        harness_on_clock=0;
        const StockFexit *s=&cpu[0].fexit;
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==(how==ByHalt ? 2u : Edges+1u));
        CHECK(!s->early && !s->stale && !s->lost && s->exits==(how==BeforeEntry ? Edges : 0u));
        CHECK(how==ByHalt ? edges>=1 : edges==(how==BeforeEntry ? Edges+1u : (unsigned)Edges));
        CHECK(harness_apic.eois==(how==ByHalt ? 1u : edges) && !harness_apic.pending && !harness_apic.open_if);
        CHECK(cpu[0].kick.taken==cpu[0].kick.sent && !cpu[0].kick.pending);
#if HV_DBG_COUNTERS
        CHECK(!s->over && s->taken==harness_apic.eois-s->exits);
#endif
    }
    /* the platform drops the interrupts: each is a loss, and no window opens.
     * The board has waited for its two already: during a wait of 10 ms the
     * next edges would pass, and their counts would not have ended. */
    CHECK(edge_setup(ByKick,0));
    harness_apic.lost=1; cpu[0].fexit.lost_others=StockFexitNows;
    const char *stop=edge_run();
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==Edges+1);
    CHECK(cpu[0].fexit.lost==Edges && !cpu[0].fexit.exits && !harness_apic.windows && !harness_apic.eois);
    return 0;
}
static void a_second_kick(void) { if (harness_entries==1) rang=ring(); }
static void an_nmi(void) { if (harness_entries==1) harness_nmi_pending=1; }
static void a_stray_vector(void) { if (harness_entries==1) harness_apic.stray=1; }
static void init_arrives(void) { ++cpu[0].fexit.counts.sx; }
static void an_init(void) { if (harness_entries==1) harness_on_window=init_arrives; }
/* What else that window takes is judged as at an exit 60h: a kick is accepted
 * and answered, anything nobody sent is a stop. */
static int others_behind_the_edge(void)
{
    static const struct { void (*comes)(void); const char *stop; } rows[4]={
        {a_second_kick,"INVALID VMCB"}, {an_nmi,"PHYSICAL NMI"}, {a_stray_vector,"HOST VECTOR"}, {an_init,"PHYSICAL INIT"}};
    for (unsigned i=0;i<4;++i) {
        CHECK(edge_setup(ByKick,0));
        harness_on_ramfb=rows[i].comes; rang=StockKickNotNeeded;
        const char *stop=edge_run();
        harness_on_window=0;
        CHECK(stop && !strcmp(stop,rows[i].stop) && harness_entries==(i ? 1u : Edges+1u));
        if (!i) CHECK(cpu[0].kick.taken==cpu[0].kick.sent && !cpu[0].kick.pending && !cpu[0].fexit.early);
        CHECK(count_of("HV:FEXIT:STRAY:VECTOR=")==(i==2 ? 1u : 0u));
    }
    return 0;
}

static void past_the_own_edge(UINT8 *vmcb, UINT64 *frame)
{
    cpuid0(vmcb,frame);
    harness_clock=board.clock.epoch+11000; /* arm_timer() is for 1 ms */
    (void)harness_timer_due();
}
/* The same image with one vCPU, which leaves by an exit of its own: nobody
 * sends it a kick, so an NMI in that window is a stop. */
static int one_vcpu_behind_its_edge(void)
{
    static const HarnessExit own[1]={{0x72,0,0,2,past_the_own_edge}};
    for (unsigned foreign=0;foreign<2;++foreign) {
        CHECK(forced_setup_of(1));
        arm_timer();
        if (foreign) harness_on_ramfb=an_nmi;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],own,1);
        CHECK(stop && !strcmp(stop,foreign ? "PHYSICAL NMI" : "INVALID VMCB") && harness_entries==(foreign ? 1u : 2u));
        CHECK(foreign || (harness_apic.eois==1 && !harness_apic.pending && !cpu[0].fexit.exits));
    }
    return 0;
}

enum { OwnTimer=0x61, OwnEdge=1020000 };
static UINT64 own_raised;
/* vCPU 0 is about to enter, armed for the RTC's edge at 1 ms. The sample of
 * vCPU 1 passes that edge and vCPU 0's own timer, and the entry is given up. */
static void two_edges_behind_the_release(void)
{
    if (unlocks!=1) return;
    while ((harness_clock-board.clock.epoch)*100u<OwnEdge+40000) harness_clock+=10;
    (void)harness_timer_due();
    second_samples();
}
static void computes_once(unsigned n)
{
    static const HarnessExit script_over={~0ull,0,0,0,0}, timer={0x60,0,0,0,0}, kick={0x61,0,0,0,0};
    harness_script=edge_exits; harness_exits=n+1;
    if (n) { own_raised=(harness_clock-board.clock.epoch)*100u; edge_exits[n]=script_over; return; }
    while (!harness_timer_due() && !harness_nmi_pending) harness_clock+=10;
    edge_exits[n]=harness_nmi_pending ? kick : timer;
}
/* Only an exit of vCPU 0 raises its own edge. What waits when that edge has
 * passed too brings the exit at once; taken before the entry, it would leave the
 * guest to a new count of 0.2 ms. */
static int own_edge_not_put_off(void)
{
    CHECK(edge_setup(BeforeEntry,0));
    StockXapic *a=&vcpu[0].apic;
    a->lvt=OwnTimer; a->divide=0xb; a->initial=OwnEdge; a->load_ns=a->last_ns=0;
    own_raised=0; on_unlock=two_edges_behind_the_release; harness_on_entry=computes_once;
    const char *stop=edge_run();
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
    CHECK(own_raised>=OwnEdge && own_raised<OwnEdge+100000);
    CHECK((((a->irr[OwnTimer>>5]|a->isr[OwnTimer>>5])>>(OwnTimer&31))&1u) && edges==1);
    CHECK(harness_apic.eois==1 && !harness_apic.pending && !cpu[0].fexit.early && !cpu[0].fexit.stale && !cpu[0].fexit.lost);
    return 0;
}

/** Both processors with a timer of their own and numbered, as the join leaves
 * them. */
static int both_set_up(void)
{
    if (!forced_setup()) return 0;
    const UINT64 clock=harness_clock, reads=harness_clock_reads;
    harness_processor=1;
    const char *stop=harness_fexit_start(&cpu[1]);
    harness_processor=0;
    harness_clock=clock; harness_clock_reads=reads;
    for (unsigned k=0;k<2;++k) { cpu[k].fexit.vcpu=(uint8_t)k; cpu[k].fexit.numbered=1; }
    harness_serial[0]=0;
    return !stop;
}
static unsigned stopped_before_parked, stopped_after_parked;
static void look_at_the_timer_stop(unsigned offset, UINT32 value)
{
    if (offset!=StockFexitInitialCount || value) return;
    if (vcpu[1].words.state==StockVcpuParked) ++stopped_after_parked; else ++stopped_before_parked;
}
/* "Parked" says that the totals of a processor are final and that its timer is
 * stopped: the first processor prints the ones and resets the machine on the
 * other. So a processor writes the count of 0 before it says so. */
static int timer_stopped_before_parked(void)
{
    CHECK(both_set_up());
    stopped_before_parked=stopped_after_parked=0;
    harness_processor=1; harness_on_apic_write=look_at_the_timer_stop;
    const char *stop=run_second(NULL,0);
    harness_processor=0; harness_on_apic_write=0;
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1 && vcpu[1].words.state==StockVcpuParked);
    CHECK(stopped_before_parked && !stopped_after_parked);
    CHECK(!harness_apics[1].reg[StockFexitInitialCount/16] && (harness_apics[1].reg[StockFexitTimerLvt/16]&0x10000u));
    return 0;
}
/* A lost interrupt is waited for and told twice in a run of the board, not
 * twice per processor. */
static int losses_of_the_board(void)
{
    CHECK(both_set_up());
    cpu[0].fexit.lost=1;
    stock_fexit_lost_now(&board,&cpu[0].fexit,5000,6000,0x72,1);
    CHECK(cpu[1].fexit.lost_others==1 && !cpu[0].fexit.lost_others);
    cpu[1].fexit.lost=1;
    stock_fexit_lost_now(&board,&cpu[1].fexit,5000,6000,0x72,1);
    CHECK(count_of("HV:FEXIT:LOST:NOW=0000000000000001:")==1 && count_of("HV:FEXIT:LOST:NOW=0000000000000002:")==1);
    const UINT64 waits=cpu[1].fexit.waits;
    cpu[1].fexit.armed=5000;
    harness_processor=1;
    const int lost=stock_fexit_lost(&cpu[1].fexit,6000);
    harness_processor=0;
    CHECK(lost && cpu[1].fexit.lost==2 && cpu[1].fexit.waits==waits);
    stock_fexit_lost_now(&board,&cpu[1].fexit,5000,6000,0x72,1);
    CHECK(count_of("HV:FEXIT:LOST:NOW=")==2 && cpu[0].fexit.lost_others==2);
    return 0;
}
#if STOCK_HOLD_LINES
/* A snapshot has the lines of every vCPU with its number, takes its time out of
 * the lateness of each and out of the hold, gives the lock's waiters a new
 * bound behind each and comes four times in a run, whoever asks. EARLYMAX and
 * the longest hold start again behind it. */
static int snapshot_of_all(void)
{
    CHECK(both_set_up());
    vcpu[0].hold=(StockHold){0x100,0x20,0x10,0x7b,0x1234}; vcpu[1].hold=(StockHold){0x200,0,0,0x78,0x5678};
    const long steps=board.lock.steps;
    cpu[0].fexit.earlymax=0x7000; cpu[1].fexit.earlymax=0x8000;
    for (unsigned i=0;i<6;++i) {
        harness_processor=i&1;
        stock_fexit_snapshot(&board,&cpu[i&1].fexit);
        if (!i) {
            CHECK(count_of("HV:FEXIT:TOTAL:")==2 && board.lock.steps-steps==2);
            CHECK(count_of(":VCPU=0000000000000000\r\n")==2 && count_of(":VCPU=0000000000000001\r\n")==2);
            CHECK(count_of("HV:FEXIT:HOLD:TSC=0000000000000100:DISK=0000000000000020:PICTURE=0000000000000010:"
                           "EXIT=000000000000007B:RIP=0000000000001234:SINCE=")==1);
            CHECK(count_of("HV:FEXIT:HOLD:TSC=0000000000000200:DISK=0000000000000000:PICTURE=0000000000000000:"
                           "EXIT=0000000000000078:RIP=0000000000005678:SINCE=")==1);
            CHECK(board.hold_from==tsc_now); /* the last reading, behind the lines */
            CHECK(!vcpu[0].hold.tsc && !vcpu[1].hold.tsc);
            CHECK(count_of(":EARLYMAX=0000000000007000:")==1 && count_of(":EARLYMAX=0000000000008000:")==1);
            CHECK(!cpu[0].fexit.earlymax && !cpu[1].fexit.earlymax);
            CHECK(cpu[0].fexit.print_to>cpu[0].fexit.print_from && cpu[0].fexit.print_from==cpu[1].fexit.print_from &&
                  cpu[0].fexit.print_to==cpu[1].fexit.print_to);
        }
    }
    harness_processor=0;
    CHECK(count_of("HV:FEXIT:TOTAL:")==2*StockFexitSnapshots && count_of("HV:FEXIT:HOLD:")==2*StockFexitSnapshots);
    return 0;
}
#endif
#endif

static void second_leaves_at_the_line(const char *s)
{
    if (strstr(s,"NPT EDIT:BY=")) stock_vcpu_set_state(&vcpu[1].words,StockVcpuHost);
}

/* RDPMC on vCPU 1 reads the counters of vCPU 1. */
static unsigned counter;
static void ask_counter(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; frame[1]=counter; }
static int counters_of_the_second(void)
{
    static const HarnessExit rdpmc[1]={{0x6f,0,0,2,ask_counter}};
    const UINT8 *vmcb=page1;
    for (counter=0;counter<4;++counter) {
        CHECK(setup(2));
        for (unsigned i=0;i<4;++i) {
            vcpu[0].msr.slot[StockMsrSlotAmd+4+i]=UINT64_C(0xaaaa00000000)+i;
            vcpu[1].msr.slot[StockMsrSlotAmd+4+i]=UINT64_C(0xbbbb00000010)+i;
        }
        const char *stop=run_second(rdpmc,1);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK(FIELD(UINT64,Rax)==0x10+counter && frame1[2]==0xbbbb);
    }
    return 0;
}

/* The image clock-fault-cross: a program on vCPU 1 reads the TSC 250,000 ticks
 * late, in both halves of the value. Its kernel and vCPU 0 read the board's. */
static unsigned reader_cpl;
static UINT64 clock_at_the_exit;
static void read_the_tsc(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT8,0x4cb)=(UINT8)reader_cpl; }
/* The entry behind the RDTSC. The exit that ends the script samples the board
 * clock again, so afterwards it is too late to ask. */
static void look_at_the_clock(unsigned n) { if (n==1) clock_at_the_exit=stock_clock_tsc_base(&board.clock); }
static int second_clock_is_late(void)
{
    static const HarnessExit rdtsc[1]={{0x6e,0,0,2,read_the_tsc}};
    for (unsigned k=0;k<2;++k) for (reader_cpl=0;reader_cpl<=3;reader_cpl+=3) {
        CHECK(setup(2));
        /* The borrow of the subtraction reaches EDX. */
        vcpu[k].msr.slot[StockMsrSlotTscBias]=UINT64_C(0x5000000100)-stock_clock_tsc_base(&board.clock);
        harness_on_entry=look_at_the_clock;
        const char *stop=k ? run_second(rdtsc,1) : harness_run(&board,&cpu[0],&vcpu[0],rdtsc,1);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        const UINT8 *vmcb=vcpu[k].vmcb;
        const UINT64 clock=clock_at_the_exit+vcpu[k].msr.slot[StockMsrSlotTscBias];
        const UINT64 seen=vcpu[k].frame[2]<<32|FIELD(UINT64,Rax);
        const int late=k==1 && reader_cpl==3;
        CHECK(clock>>32==0x50 && seen==clock-(late ? 250000u : 0u) && FIELD(UINT64,Rax)<=0xffffffffu);
        CHECK((strstr(harness_serial,"HV:FAULT:LAG:N=0000000000000001:")!=0)==late);
        CHECK(!late || strstr(harness_serial,":VCPU=0000000000000001\r\n"));
    }
    return 0;
}

/* The WRMSR of the multiprocessor fixture's part 11: EFER with SVME and SCE by a
 * started vCPU in real mode. The #GP goes in at the WRMSR without an error code
 * (EVENTINJ bit 11), and EFER stays. The image `wrongfault` does neither. */
static UINT64 real_event, real_rip, real_efer;
static void look_at_real_event(unsigned n)
{
    const UINT8 *vmcb=page1;
    if (n==1) { real_event=FIELD(UINT64,0xa8); real_rip=FIELD(UINT64,Rip); real_efer=FIELD(UINT64,GuestEfer); }
}
static void write_efer_in_real_mode(UINT8 *vmcb, UINT64 *frame)
{
    FIELD(UINT64,Rip)=0x128; FIELD(UINT64,Rax)=0x1001; frame[1]=0xc0000080u; frame[2]=0;
}
static int fault_in_real_mode(void)
{
    static const HarnessExit wrmsr[1]={{0x7c,1,0,2,write_efer_in_real_mode}};
    CHECK(setup(2));
    smp.record[1].life=StockVcpuStarted; smp.record[1].startup_req=1; smp.record[1].startup_vector=9;
    harness_script=wrmsr; harness_exits=1; harness_entries=0; harness_on_entry=look_at_real_event;
    if (!setjmp(harness_parked)) {
        (void)stock_run_vcpu(&board,&cpu[1],&vcpu[1]);
        CHECK(!"the other processor returns");
    }
    CHECK(harness_entries==2 && real_rip==0x128);
    CHECK(real_event==(HV_FAULT_REG ? 0x80000b0du : 0x8000030du) && real_efer==(HV_FAULT_REG ? SVME|1 : SVME));
    return 0;
}

static int fault_image=HV_FAULT_SMP;
/* Each fault image stops by its own name, with the line that says what
 * happened, and before a table is changed or a guest entered on it. */
static int fault_stops(void)
{
    CHECK(setup(2) && harness_ram(PageGpa,EFI_PAGE_SIZE));
    const UINT64 cold=leaf();
    on_send=second_leaves;
    if (fault_image==3) {
        harness_on_entry=other_changes_the_table;
        const char *stop=harness_run(&board,&cpu[0],&vcpu[0],three_cpuid,3);
        CHECK(stop && !strcmp(stop,"ENTRY WITH STALE EPOCH") && harness_entries==2);
        CHECK(strstr(harness_serial,"HV:SMP:STOP:STALE EPOCH:VCPU=0000000000000000:SEEN=0000000000000000:"
                                    "EPOCH=0000000000000001:BY=0000000000000001\r\n"));
        /* Its own change is flushed and recorded: the entry after it goes on. */
        static const HarnessExit own_change[2]={EXEC_FAULT,{0x72,0,0,2,cpuid0}};
        CHECK(setup(2));
        on_send=second_leaves; harness_on_entry=look_at_entry;
        stop=harness_run(&board,&cpu[0],&vcpu[0],own_change,2);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3 && flush_at[1] && smp.shoot.epoch==1);
        return 0;
    }
    clock_calls=0; harness_on_clock=time_passes;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],exec_fault,1);
    harness_on_clock=0;
    CHECK(stop && harness_entries==1 && leaf()==cold && !smp.shoot.epoch);
    CHECK(sends==1); /* the stop's own kick is sent, and the only one */
    if (fault_image==1) {
        CHECK(!strcmp(stop,"PROCESSOR NO ANSWER"));
        CHECK(strstr(harness_serial,"HV:SMP:STOP:NO ANSWER:CPU=0000000000000001:VCPU=0000000000000001:REQ=0000000000000008:"
                                    "STATE=0000000000000001:SENT=0000000000000000:TAKEN=0000000000000000\r\n"));
    } else {
        CHECK(!strcmp(stop,"NPT EDIT WITH PROCESSOR IN GUEST"));
        CHECK(strstr(harness_serial,"HV:SMP:STOP:NPT EDIT:BY=0000000000000000:VCPU=0000000000000001\r\n"));
        /* It leaves guest mode between the check and the line, which names it
         * all the same. */
        CHECK(setup(2));
        clock_calls=0; harness_on_clock=time_passes; harness_on_uart=second_leaves_at_the_line;
        stop=harness_run(&board,&cpu[0],&vcpu[0],exec_fault,1);
        harness_on_clock=0; harness_on_uart=0;
        CHECK(stop && !strcmp(stop,"NPT EDIT WITH PROCESSOR IN GUEST") && vcpu[1].words.state!=StockVcpuInGuest);
        CHECK(strstr(harness_serial,"HV:SMP:STOP:NPT EDIT:BY=0000000000000000:VCPU=0000000000000001\r\n"));
    }
    return 0;
}

int main(void)
{
    if (HV_FAULT_CLOCK) {
        CHECK(!second_clock_is_late());
        puts("stock run smp: PASS (the image clock-fault-cross: a program on vCPU 1 reads a TSC 250000 ticks late, its kernel and vCPU 0 do not)");
        return 0;
    }
    if (HV_FAULT_REG) {
        CHECK(!fault_in_real_mode());
        puts("stock run smp: PASS (the image wrongfault gives a #GP in real mode an error code and keeps a bit of the refused value)");
        return 0;
    }
    if (fault_image==4) {
        CHECK(!fault_drops_event());
        puts("stock run smp: PASS (fault image 4 loses an exception when a kick is outstanding at the entry, and only then)");
        return 0;
    }
    if (fault_image==5) {
        CHECK(!fault_keeps_vector());
        puts("stock run smp: PASS (fault image 5 keeps the interrupt requests across an INIT, and nothing else of the local APIC)");
        return 0;
    }
    if (fault_image==6) {
        CHECK(!fault_flushes_near());
        puts("stock run smp: PASS (fault image 6 flushes only behind the vCPU that changed the table, and enters elsewhere)");
        return 0;
    }
    if (fault_image) {
        CHECK(!fault_stops());
        printf("stock run smp: PASS (fault image %d stops by its name)\n",fault_image);
        return 0;
    }
    CHECK(!change_with_other_in_guest());
    CHECK(!faults_that_stop_nobody());
    CHECK(!change_refused());
    CHECK(!owner_never_grants());
    CHECK(!right_taken_before_the_entry());
    CHECK(!two_faults_undo_each_other());
    CHECK(!grants_and_faults());
    CHECK(!mapped_after_the_report());
    CHECK(!guest_went_on());
    CHECK(!polls());
    CHECK(!init_ends_the_record());
    CHECK(!guest_table_changed());
    CHECK(!flush_after_a_change());
    CHECK(!guest_entry_kept());
    CHECK(!lines_name_the_vcpu());
    CHECK(!start_on_a_fresh_page());
    CHECK(!start_page_in_a_rebuilt_block());
    CHECK(!devices_before_long_mode());
    CHECK(!stops_of_the_negative_guests());
#if HV_APSTART_OBSERVE
    CHECK(!observed_around_the_start());
#endif
    CHECK(!refused_after_a_given_up_entry());
    CHECK(!clock_stop_in_the_wait());
    CHECK(!blocked_send_in_the_wait());
    CHECK(!stop_before_the_waits_exchange());
    CHECK(!wake_by_message());
    CHECK(!wake_at_release());
    CHECK(!stop_as_a_sleeper_wakes());
    CHECK(!wake_by_nmi());
    CHECK(!wake_by_timer());
    CHECK(!silent_successor());
    CHECK(!guest_halts());
    CHECK(!foreign_nmi_in_sleep());
    CHECK(!cover_before_entry());
    CHECK(!deadline_at_exit());
    CHECK(!blocked_send());
    CHECK(!message_to_other());
    CHECK(!message_to_self());
    CHECK(!message_dropped());
    CHECK(!message_blocked());
    CHECK(!init_and_startup());
    CHECK(!counters_of_the_second());
    CHECK(!fault_in_real_mode());
    CHECK(!rtc_from_the_timekeeper());
    CHECK(!device_to_other());
    CHECK(!device_to_self());
    CHECK(!message_before_the_exit());
    CHECK(!device_dropped());
    CHECK(!device_from_the_poll());
    CHECK(!device_blocked());
    CHECK(!periodic_enabled_late());
    CHECK(!waits_for_startup());
#if HV_FORCED_EXIT
    CHECK(!kick_in_the_timer_window());
    CHECK(!forced_exit_between_two_reports());
    CHECK(!higher_vector_at_a_given_up_entry());
    CHECK(!no_count_in_the_wait());
    CHECK(!count_from_the_own_reading());
    CHECK(!timer_written_before_the_release());
    CHECK(!rtc_while_somebody_polls());
    CHECK(!interrupt_behind_its_edge());
    CHECK(!others_behind_the_edge());
    CHECK(!one_vcpu_behind_its_edge());
    CHECK(!own_edge_not_put_off());
    CHECK(!losses_of_the_board());
    CHECK(!timer_stopped_before_parked());
#if STOCK_HOLD_LINES
    CHECK(!lock_wait_of_a_timer_exit());
    CHECK(!longest_hold_is_named());
    CHECK(!snapshot_of_all());
#endif
#endif
    CHECK(!one_vcpu());
    CHECK(!count_is_the_boards());
    CHECK(!kick_in_guest());
    CHECK(!exit_while_held(0));
    CHECK(!exit_while_held(0xfffffffeu)); /* the holder has the last ticket, this vCPU waits with ticket 0 */
    CHECK(!entries_without_end());
    CHECK(!given_up_entry());
#if STOCK_EVENT_KICKS
    CHECK(!events_met_by_kicks());
#endif
    CHECK(!stop_at_the_top());
    CHECK(!stop_as_the_lock_comes_back());
    CHECK(!stop_before_the_exchange());
    CHECK(!other_nmis());
    CHECK(!nothing_after_the_release());
    CHECK(!lock_never_freed());
    puts("stock run smp: PASS (one vCPU unchanged; a kick ends the guest and resumes, host published before the lock; an entry given up keeps event and flush and is booked; a stop is seen before VMRUN; a foreign and an untaken NMI stop; nothing moves after the release; a lock never freed stops; a halted vCPU wakes by message, NMI or its timer, the role is covered and handed over, GUEST HLT once; a blocked send ends the run; a guest's messages reach the other vCPU with their doorbell and itself once, INIT and STARTUP are applied before the wait; RTC and AHCI interrupts go where their entries say; a change of the nested table waits for the other vCPU, moves the epoch and is flushed at the next entry; the same nested fault again is answered when another vCPU took the right away and stops by name when nothing explains it; a line about an exit names its vCPU; no number of entries ends the run, lock tickets and counts go on past 32 bits; a started vCPU's first page is admitted until its first 64-bit exit)");
    return 0;
}
