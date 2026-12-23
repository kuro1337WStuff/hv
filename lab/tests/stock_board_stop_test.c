/* Host check of the board stop of a board with three vCPUs (firmware/stock_uefi.h
 * with HV_STOCK_SMP = 2): who is told, who parks, who prints the one stop line.
 *
 * One thread runs one vCPU's loop. The other processors are scripted: they
 * park when their kick is sent, take the printing of the stop line while the
 * stopping one waits, or stay silent. A processor that parks for good comes
 * back to the test through the harness's StockApPark().
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_board_stop_test.c
 */
#define HV_STOCK_SMP 2
static void seam_unlock(void);
#define STOCK_BOARD_UNLOCKED(board) ((void)(board), seam_unlock())
static void seam_recorded(long raised);
#define STOCK_BOARD_STOP_RECORDED(s) seam_recorded((s)->raised)
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
enum { Vcpus=3, Slots=4 };

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 pages[Vcpus][EFI_PAGE_SIZE];
static _Alignas(4096) StockXstatePair banks[Vcpus];
static UINT64 frames[Vcpus][14];
static StockBoard board;
static StockBoardSmp smp;
static StockCpu cpu[Vcpus];
static StockVcpu vcpu[Vcpus];
static StockSmpCpu records[Slots];

/* Slot 1 cannot run a vCPU: vCPU 1 is slot 2 and vCPU 2 is slot 3. */
static int bindable(void *ctx, uint32_t slot) { (void)ctx; return slot!=1; }
static uint64_t clock_of(void *ctx) { (void)ctx; return stock_clock_read(); }

static void (*on_unlock)(void);
static void seam_unlock(void) { if (on_unlock) on_unlock(); }
static unsigned raised_early;
static void seam_recorded(long raised) { if (raised) ++raised_early; }

static unsigned readies, sends, parks_on_kick, unguarded;
static int ready_answer;
static int message_ready(void *ctx) { (void)ctx; ++readies; return ready_answer; }
static void message_send(void *ctx)
{
    const unsigned k=(unsigned)((StockKickIpi *)ctx-smp.ipi);
    ++sends;
    if (!StockNmiBoardStop) ++unguarded;
    if (parks_on_kick&(1u<<k)) stock_vcpu_set_state(&vcpu[k].words,StockVcpuParked);
}
static const StockKickOps test_ops={message_ready,message_send};

static void (*on_clock)(void);
static void slow_clock(void) { harness_clock+=100000; if (on_clock) on_clock(); }

static int setup(void)
{
    on_unlock=0; on_clock=0; raised_early=0; readies=sends=parks_on_kick=unguarded=0; ready_answer=1;
    StockNmiBoardStop=0; harness_on_entry=0; harness_on_ramfb=0; harness_on_clock=slow_clock;
    harness_script=0; harness_exits=0; harness_entries=0; harness_board=0;
    if (harness_arena_cold(pages[0],arena)) return 0;
    memset(&smp,0,sizeof smp);
    memset(records,0,sizeof records); stock_smp.cpu=records; stock_smp.cpus=Slots;
    stock_board_join_number(&smp,Slots,bindable,0);
    if (smp.count!=Vcpus) return 0;
    for (unsigned k=0;k<Vcpus;++k) stock_cpu_bind_first(&cpu[k],arena,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&vcpu[0],arena);
    vcpu[0].vmcb=pages[0];
    stock_board_join_vcpu(&smp,0,&vcpu[0],&cpu[0],10,0,clock_of);
    for (unsigned k=1;k<Vcpus;++k) {
        stock_board_join_vmcb(pages[k],pages[0]);
        stock_vcpu_cold_waiting(&vcpu[k],pages[k],frames[k],&banks[k],k);
        stock_board_join_vcpu(&smp,k,&vcpu[k],&cpu[k],10+k,0,clock_of);
    }
    memset(&board,0,sizeof board);
    if (stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,smp.count,smp.record,&cpu[0].clock)) return 0;
    stock_board_share(&board,&smp);
    smp.ops=test_ops;
    for (unsigned k=0;k<Vcpus;++k) if (stock_vcpu_ready(&board,&vcpu[k])) return 0;
    for (unsigned k=1;k<Vcpus;++k) smp.record[k].life=StockVcpuStarted; /* each has had its STARTUP */
    harness_serial[0]=0;
    return 1;
}

/* Run vCPU k until its processor leaves the loop: the reason on a return,
 * NULL when it parked for good. No scripted exit: the first entry ends in
 * INVALID VMCB. */
static const char *run(unsigned k)
{
    if (setjmp(harness_parked)) return 0;
    return stock_run_vcpu(&board,&cpu[k],&vcpu[k]);
}
static unsigned count(const char *text)
{
    unsigned n=0;
    for (const char *p=harness_serial;(p=strstr(p,text))!=0;++p) ++n;
    return n;
}

/* The first processor stops: every other vCPU gets STOP, the one in guest
 * mode and the sleeper a kick, and both park. */
static int first_stops(void)
{
    CHECK(setup());
    vcpu[1].words.state=StockVcpuInGuest; vcpu[2].words.state=StockVcpuAsleep; parks_on_kick=6;
    const char *stop=run(0);
    CHECK(stop && !strcmp(stop,"INVALID VMCB"));
    CHECK(sends==2 && !unguarded && StockNmiBoardStop && !raised_early && board.stop.vcpu==0);
    CHECK((vcpu[1].words.request&STOCK_REQ_STOP) && (vcpu[2].words.request&STOCK_REQ_STOP));
    CHECK(!cpu[0].kick_blocked && board.stop.line && !count("HV:SMP:STOP") && !count("HV:STOCK:STOP"));
    CHECK(!board.stop.silent);
    return 0;
}

/* Processors that do not park are named with their fail-stop marks, after the
 * bound. */
static int silent_processors(void)
{
    CHECK(setup());
    vcpu[1].words.state=StockVcpuInGuest;
    records[2].mark=StockSmpMarkForeignNmi;
    const UINT64 before=harness_clock;
    const char *stop=run(0);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_clock-before>=10000000u);
    CHECK(count("HV:SMP:STOP:SILENT=0000000000000002:MARK=0000000000000002,0000000000000003:MARK=0000000000000000\r\n")==1);
    CHECK(board.stop.silent==2); /* the machine is not reset then (stock_machine_end.h) */
    /* One of the two parks: the other alone counts, and is named. */
    CHECK(setup());
    vcpu[1].words.state=StockVcpuInGuest; vcpu[2].words.state=StockVcpuInGuest; parks_on_kick=2;
    stop=run(0);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && board.stop.silent==1);
    CHECK(count("HV:SMP:STOP:SILENT=0000000000000003:MARK=0000000000000000\r\n")==1);
    return 0;
}

/* A sender whose ICR stays busy sends nothing more; the stop keeps its name
 * and every vCPU still finds STOP. */
static int blocked_sender(void)
{
    CHECK(setup());
    vcpu[1].words.state=StockVcpuInGuest; vcpu[2].words.state=StockVcpuInGuest; ready_answer=0;
    const char *stop=run(0);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && readies==1 && !sends && cpu[0].kick_blocked);
    CHECK((vcpu[1].words.request&STOCK_REQ_STOP) && (vcpu[2].words.request&STOCK_REQ_STOP));
    return 0;
}

/* Another processor stops and the first one does not take it: the stopping one
 * prints the line, once, with what a fail-stop of the first one left in its
 * record; the first one, late, prints nothing and parks. */
static int other_stops_unanswered(void)
{
    static const struct { UINT32 mark; const char *line; } first[]={
        {StockSmpMarkNone,"HV:SMP:STOP:CPU=0:NO ANSWER:MARK=0000000000000000\r\nHV:STOCK:STOP:INVALID VMCB\r\n"},
        {StockSmpMarkHostFault,"HV:SMP:STOP:CPU=0:NO ANSWER:MARK=0000000000000001\r\nHV:STOCK:STOP:INVALID VMCB\r\n"},
        {StockSmpMarkForeignNmi,"HV:SMP:STOP:CPU=0:NO ANSWER:MARK=0000000000000002\r\nHV:STOCK:STOP:INVALID VMCB\r\n"}};
    for (unsigned i=0;i<sizeof(first)/sizeof(first[0]);++i) {
        CHECK(setup());
        records[0].mark=first[i].mark;
        CHECK(!run(1));
        CHECK(vcpu[1].words.state==StockVcpuParked && board.stop.vcpu==1);
        CHECK(!strcmp(harness_serial,first[i].line));
        CHECK(!run(0));
        CHECK(count("HV:STOCK:STOP")==1 && !count("SILENT"));
        CHECK(stock_board_stopped_vcpu(&board,&vcpu[0])==&vcpu[1]);
    }
    return 0;
}

/* A vCPU refused because its number is past the tables is the stopper all the
 * same: the others are told, and nothing is looked up by that number. */
static int stopper_beyond_the_tables(void)
{
    CHECK(setup());
    vcpu[2].index=Vcpus;
    CHECK(!run(2));
    CHECK(count("HV:STOCK:STOP:VCPU NOT READY\r\n")==1 && !count("LOCK HOLDER"));
    CHECK(stock_board_stopped_vcpu(&board,&vcpu[0])==&vcpu[0]);
    return 0;
}

static unsigned reads;
static void first_answers(void) { if (++reads==3) (void)stock_board_stop_take_line(&board.stop); }
/* The first processor takes the stop while the other waits: nothing printed
 * there. */
static int other_stops_answered(void)
{
    CHECK(setup());
    vcpu[0].words.state=StockVcpuInGuest; reads=0; on_clock=first_answers;
    CHECK(!run(1));
    CHECK(sends==1 && !unguarded && (vcpu[0].words.request&STOCK_REQ_STOP));
    CHECK(vcpu[1].words.state==StockVcpuParked && !harness_serial[0]);
    return 0;
}

/* A processor that only finds the board stopped kicks nobody and parks. */
static int follower_parks(void)
{
    CHECK(setup());
    vcpu[0].words.state=StockVcpuInGuest;
    (void)stock_board_stop_claim(&board.stop,"OTHER PROCESSOR",2);
    CHECK(!run(1));
    CHECK(vcpu[1].words.state==StockVcpuParked && !sends && !harness_serial[0] && StockNmiBoardStop);
    return 0;
}

static StockBoardLockWaiter waiter;
static int waiting;
static unsigned exits_seen;
static StockBoardLockResult waiter_got;
/* In the host side of the second exit, the one that ends the run. */
static void queue_up(void) { if (++exits_seen==2) { stock_board_lock_draw(&board.lock,&waiter,2,STOCK_BOARD_LOCK_HOLD_TICKS); waiting=1; } }
static void poll_waiter(void)
{
    if (waiting) waiter_got=stock_board_lock_poll(&board.lock,&waiter,0,stock_board_lock_serving(&board.lock),
                                                  stock_board_stop_raised(&board.stop));
}
/* A vCPU queued for the lock does not get it from the stopping one. */
static int waiter_never_enters(void)
{
    static const HarnessExit one[1]={{0x72,0,0,2,0}};
    CHECK(setup());
    waiting=0; exits_seen=0; waiter_got=StockBoardLockWaiting; parks_on_kick=6;
    vcpu[1].words.state=StockVcpuInGuest; vcpu[2].words.state=StockVcpuInGuest;
    harness_on_ramfb=queue_up; on_unlock=poll_waiter; harness_script=one; harness_exits=1;
    const char *stop=run(0);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && waiting && waiter_got==StockBoardLockStopped);
    return 0;
}

/* One byte written to CF9h or 64h, 64-bit addressing (EXITINFO1: AMD APM vol. 2,
 * 24593 Rev. 3.46, Figure 15-2, physical p. 1001). */
enum { OutCf9=(0xcf9<<16)|0x210, Out64=(0x64<<16)|0x210 };
static void al_06(UINT8 *vmcb, UINT64 *frame) { *stock_cpu_gpr(vmcb,frame,0)=0x06; }
static void al_fe(UINT8 *vmcb, UINT64 *frame) { *stock_cpu_gpr(vmcb,frame,0)=0xfe; }
static const char *earlier;
static void other_asks_first(unsigned n) { if (!n) (void)stock_board_stop_claim(&board.stop,earlier,1); }
static unsigned samples;
static void other_stops_meanwhile(void) { if (!samples++) (void)stock_board_stop_claim(&board.stop,earlier,1); }
/* Two requests at once: the first one names the stop, and the other is dropped
 * whether its processor still waits for the lock or already serves the write.
 * A stop that is no reset wins in the same way, and nothing is reset then. */
static int two_requests(void)
{
    static const char *const before[2]={"GUEST RESET CF9","DISK TIMEOUT"};
    HarnessExit kbc[1]={{0x7b,Out64,0,2,al_fe}}, cf9[1]={{0x7b,OutCf9,0,2,al_06}};
    const UINT8 *vmcb=pages[0];
    CHECK(setup());
    cf9[0].info2=FIELD(UINT64,Rip)+2;
    harness_script=cf9; harness_exits=1; parks_on_kick=6;
    const char *stop=run(0);
    CHECK(stop && !strcmp(stop,"GUEST RESET CF9") && board.stop.vcpu==0 && board.ports.power==StockPowerCf9 && harness_entries==1);
    for (unsigned i=0;i<4;++i) {
        CHECK(setup());
        earlier=before[i&1]; samples=0;
        kbc[0].info2=FIELD(UINT64,Rip)+2;
        harness_script=kbc; harness_exits=1; parks_on_kick=6;
        if (i<2) harness_on_entry=other_asks_first; else harness_on_ramfb=other_stops_meanwhile;
        stop=run(0);
        CHECK(stop==earlier && board.stop.vcpu==1 && harness_entries==1);
        CHECK(board.ports.power==(i<2 ? StockPowerNone : StockPowerKbc)); /* the waiting one's write is never served */
    }
    return 0;
}

/* The stop of a lock that is never freed says who held it, whichever vCPU ran
 * into it. */
static int names_the_holder(void)
{
    static const char line[]="HV:SMP:STOP:LOCK HOLDER:CPU=0000000000000003\r\n";
    static StockBoardLockWaiter holder;
    for (unsigned k=0;k<2;++k) {
        CHECK(setup());
        stock_board_lock_draw(&board.lock,&holder,2,1);
        CHECK(stock_board_lock_poll(&board.lock,&holder,0,0,0)==StockBoardLockHeld);
        parks_on_kick=6; vcpu[1].words.state=StockVcpuInGuest; vcpu[2].words.state=StockVcpuInGuest;
        const char *stop=run(k);
        CHECK(k ? !stop : (stop && !strcmp(stop,"BOARD LOCK TIMEOUT")));
        CHECK(board.stop.vcpu==k && !strcmp(board.stop.reason,"BOARD LOCK TIMEOUT") && count(line)==1);
        /* vCPU 1 prints the stop itself: the first processor has not taken it. */
        CHECK(count("HV:SMP:STOP")==k+1 && count("HV:SMP:STOP:CPU=0:NO ANSWER:MARK=0000000000000000\r\n")==k);
    }
    return 0;
}

/* What the run counted, after the others have parked: a boot receipt. */
static int counters_of_the_run(void)
{
    CHECK(setup());
    vcpu[1].words.state=StockVcpuInGuest; vcpu[2].words.state=StockVcpuInGuest; parks_on_kick=6;
    cpu[0].kick.sent=5; cpu[0].kick.taken=4; vcpu[1].npf_retry.longest=7;
#if STOCK_EVENT_KICKS
    vcpu[1].run.event_kicks=(StockEventKicks){7,3,2};
#endif
    board.clock.clamped=3; board.clock.max_lag=0x21;
    board.router.sent=9; board.router.dropped=4; board.router.sipi_accepted=2; board.router.sipi_ignored=1; board.router.init_accepted=6;
    stock_apstart_grants[0]=(StockApstartGrant){0x9f,2}; stock_apstart_grants[1]=(StockApstartGrant){0x7e000,2};
    stock_apstart_grant_count=2; vcpu[2].start_flips=3;
    const char *stop=run(0);
    stock_apstart_grant_count=0;
    CHECK(stop && !strcmp(stop,"INVALID VMCB"));
    CHECK(!strcmp(harness_serial,HV_DBG_BOOT ?
        "HV:SMP:RUN:VCPU=0000000000000000:ENTRIES=0000000000000001:SENT=0000000000000005:TAKEN=0000000000000004:PENDING=0000000000000000:REFAULTS=0000000000000000\r\n"
        "HV:SMP:EVENTS:VCPU=0000000000000000:INJECTED=0000000000000000:KICKED=0000000000000000:CUT=0000000000000000\r\n"
        "HV:SMP:RUN:VCPU=0000000000000001:ENTRIES=0000000000000000:SENT=0000000000000001:TAKEN=0000000000000000:PENDING=0000000000000001:REFAULTS=0000000000000007\r\n"
        "HV:SMP:EVENTS:VCPU=0000000000000001:INJECTED=0000000000000007:KICKED=0000000000000003:CUT=0000000000000002\r\n"
        "HV:SMP:RUN:VCPU=0000000000000002:ENTRIES=0000000000000000:SENT=0000000000000001:TAKEN=0000000000000000:PENDING=0000000000000001:REFAULTS=0000000000000000\r\n"
        "HV:SMP:EVENTS:VCPU=0000000000000002:INJECTED=0000000000000000:KICKED=0000000000000000:CUT=0000000000000000\r\n"
        "HV:SMP:APSTART:VCPU=0000000000000002:PAGES=0000000000000002:HIGH=0000000000000001:FLIPS=0000000000000003\r\n"
        "HV:SMP:CLOCK:CLAMPED=0000000000000003:MAXLAG=0000000000000021\r\n"
        "HV:SMP:IPI:SENT=0000000000000009:DROPPED=0000000000000004:STARTUP=0000000000000002:IGNORED=0000000000000001:INIT=0000000000000006\r\n"
        : ""));
    return 0;
}

int main(void)
{
    CHECK(!first_stops());
    CHECK(!silent_processors());
    CHECK(!blocked_sender());
    CHECK(!other_stops_unanswered());
    CHECK(!stopper_beyond_the_tables());
    CHECK(!other_stops_answered());
    CHECK(!follower_parks());
    CHECK(!waiter_never_enters());
    CHECK(!two_requests());
    CHECK(!names_the_holder());
    CHECK(!counters_of_the_run());
    puts("stock board stop: PASS (STOP and kicks to every other vCPU; silent ones named with their marks; no send after a blocked one; one stop line, by the stopping processor only when the first one is silent; followers park; a queued vCPU never enters; of two requests for a reset the first one counts; the lock holder named; the run's counters once)");
    return 0;
}
