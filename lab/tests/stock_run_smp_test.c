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
 */
#define HV_STOCK_SMP 2
static void seam_unlock(void);
#define STOCK_BOARD_UNLOCKED(board) ((void)(board), seam_unlock())
#include "stock_vcpu_harness.h"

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
static unsigned unlocks;
static void seam_unlock(void)
{
    if (++unlocks>64) { fprintf(stderr,"the loop gives the lock up without end\n"); exit(1); }
    if (on_unlock) on_unlock();
}

static unsigned sends;
static int message_ready(void *ctx) { (void)ctx; return 1; }
static void message_send(void *ctx) { (void)ctx; ++sends; harness_nmi_pending=1; }
static const StockKickOps test_ops={message_ready,message_send};
/* The other processor rings vCPU 0, as a sender does after it wrote what the
 * bit refers to. */
static StockKickSendResult ring(void)
{
    return stock_kick(&vcpu[0].words,&cpu[0].kick,STOCK_REQ_EVENT,&test_ops,0);
}

/* A board of one or two vCPUs, ready to run vCPU 0. */
static int setup(unsigned vcpus)
{
    on_unlock=0; unlocks=0; sends=0;
    harness_on_entry=0; harness_on_ramfb=0; harness_on_clock=0; harness_nmi_pending=0; harness_serial[0]=0;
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
    if (vcpus>1) board.smp=&smp;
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
static void look_and_release(void)
{
    if (!other_holds) return;
    other_holds=0;
    state_seen=(StockVcpuState)vcpu[0].words.state; taken_while_waiting=(uint32_t)cpu[0].kick.taken;
    stock_board_lock_release(&board.lock);
}
/* "Host" is published and the NMI is taken before the lock is waited for: a
 * holder that posts to this vCPU meanwhile sends nothing. */
static int exit_while_held(void)
{
    static const HarnessExit script[2]={{0x61,0,0,0,0},{0x72,0,0,2,cpuid0}};
    CHECK(setup(2));
    harness_on_entry=hold_from_the_guest; harness_on_clock=look_and_release; other_holds=0; state_seen=StockVcpuInGuest;
    const char *stop=harness_run(&board,&cpu[0],&vcpu[0],script,2);
    harness_on_clock=0;
    CHECK(state_seen==StockVcpuHost && taken_while_waiting==1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3);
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
#if HV_WITH_EXIT_PROFILE
    CHECK(vcpu[0].xprof.live.kind[STOCK_XPROF_ABORTED].count==1);
#endif
    return 0;
}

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

int main(void)
{
    CHECK(!one_vcpu());
    CHECK(!kick_in_guest());
    CHECK(!exit_while_held());
    CHECK(!given_up_entry());
    CHECK(!stop_at_the_top());
    CHECK(!other_nmis());
    CHECK(!nothing_after_the_release());
    CHECK(!lock_never_freed());
    puts("stock run smp: PASS (one vCPU unchanged; a kick ends the guest and resumes, host published before the lock; an entry given up keeps event and flush and is booked; a stop is seen before VMRUN; a foreign and an untaken NMI stop; nothing moves after the release; a lock never freed stops)");
    return 0;
}
