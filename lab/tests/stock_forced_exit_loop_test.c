/* Host check of the forced exit inside the firmware's own run loop
 * (stock_run_vcpu through stock_vcpu_harness.h): the processor's timer is
 * armed for the guest's next timer edge before the entry, host RFLAGS.IF is 1
 * across the entry and 0 after it, exit 60h is taken and resumes the guest as
 * it was, the halted wait stops the timer first, and the serial lines and
 * stop names. The gates of stock_forced_exit.asm have a test of their own
 * (stock_forced_exit_gate_test.c); its window is privileged code that no host
 * test runs.
 *
 * Needs the staged build inputs of the harness. From the checkout root, also
 * with /DHV_BUILD_DEBUG=0, where the lines of a sound run are left out:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_FORCED_EXIT=1 /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_forced_exit_loop_test.c */
static void taken(void);
#define STOCK_BOARD_TAKEN(board) ((void)(board), taken())
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n%s",__LINE__,#e,harness_serial); return 1; } } while (0)

enum { TimerVector=0x40, Shadow=0x068, ExitIntInfo=0x088, EventInj=0x0a8 };
/* One-shot of 1 ms of the guest's timer, divide by 1: the edge is 1 ms after
 * the board's epoch. */
#define TIMER_NS UINT64_C(1000000)

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 vmcb_page[EFI_PAGE_SIZE];
static StockBoard board;
static StockCpu cpu;
static StockVcpu vcpu;

/* Which lines this image has: those of the setup, and those of the run. */
static const int boot_lines=HV_DBG_BOOT, run_lines=HV_DBG_COUNTERS;

/* Every take of the board lock, and those with host RFLAGS.IF still 1. */
static unsigned takes, takes_if;
static UINT64 lock_delay; /* how long the next take of the lock waits, 100 ns units */
static void taken(void) { ++takes; takes_if+=harness_if!=0; harness_clock+=lock_delay; lock_delay=0; }

/* Window passes with the board lock held, and the TSC at the last one. */
static unsigned window_locked;
static UINT64 window_tsc;
static void at_window(void) { window_locked+=board.lock.next!=board.lock.serving; window_tsc=__rdtsc(); }

static struct {
    unsigned host_if, writes;
    UINT64 rip, shadow, intctl, eventinj, armed, rtc_next, flags, dr6, now;
    UINT32 isr, irr, intercepts;
#if HV_WITH_EXIT_PROFILE
    UINT64 exit_tsc; /* where the profile lets the last exit's work begin */
#endif
} entry[8];
static void seen(unsigned n)
{
    UINT8 *vmcb=vcpu.vmcb;
    if (n>=8) return;
    entry[n].host_if=harness_if; entry[n].writes=harness_apic.writes;
    entry[n].rip=FIELD(UINT64,Rip); entry[n].shadow=FIELD(UINT32,Shadow);
    entry[n].intctl=FIELD(UINT64,IntControl); entry[n].eventinj=FIELD(UINT64,EventInj);
    entry[n].isr=vcpu.apic.isr[TimerVector>>5]; entry[n].irr=vcpu.apic.irr[TimerVector>>5];
    entry[n].flags=FIELD(UINT64,Flags); entry[n].dr6=FIELD(UINT64,Dr6); entry[n].intercepts=FIELD(UINT32,Intercepts);
    entry[n].armed=cpu.fexit.armed; entry[n].rtc_next=board.rtc_next_ns; entry[n].now=stock_elapsed_ns(&board);
#if HV_WITH_EXIT_PROFILE
    entry[n].exit_tsc=vcpu.xprof.exit_tsc;
#endif
}

/** A cold board and vCPU with the forced exit set up, and the guest's timer
 * armed for TIMER_NS. Returns 0 on success. */
static int cold(void)
{
    memset(entry,0,sizeof entry); harness_serial[0]=0; harness_xcr0=7; takes=takes_if=0;
    if (harness_arena_cold(vmcb_page,arena)) return 1;
    stock_cpu_bind_first(&cpu,arena,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&vcpu,arena);
    vcpu.vmcb=vmcb_page;
    if (harness_fexit_start(&cpu)) return 2;
    if (stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,1,harness_records,&cpu.clock)) return 3;
    vcpu.apic.svr=0x1ff; vcpu.apic.lvt=TimerVector; vcpu.apic.divide=0xb; vcpu.apic.initial=(uint32_t)TIMER_NS;
    harness_on_entry=seen;
    return 0;
}
static const char *run(const HarnessExit *script, unsigned count)
{
    return harness_run(&board,&cpu,&vcpu,script,count);
}
static UINT64 guest_rip(void)
{
    UINT8 *const vmcb=vmcb_page;
    return FIELD(UINT64,Rip);
}

/* The processor's timer expired while the guest ran, past the guest's edge. */
static void expired(UINT8 *vmcb, UINT64 *frame)
{
    (void)vmcb; (void)frame;
    harness_clock=board.clock.epoch+TIMER_NS/100+50;
    harness_apic.pending=1;
}
static void expired_in_shadow(UINT8 *vmcb, UINT64 *frame) { expired(vmcb,frame); FIELD(UINT32,Shadow)=1; }
/* A leftover of an earlier count: taken before the armed deadline. */
static void left_over(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_apic.pending=1; }
/* The same, and the guest has no timer any more. */
static void left_over_stopped(UINT8 *vmcb, UINT64 *frame) { left_over(vmcb,frame); vcpu.apic.initial=0; }
/* EXITINTINFO has a type the manual reserves (APM vol. 2, 24593 Rev. 3.46,
 * Table 15-1, physical p. 994): the run stops before the exit is handled. */
static void expired_reserved(UINT8 *vmcb, UINT64 *frame) { expired(vmcb,frame); FIELD(UINT64,ExitIntInfo)=(1ull<<31)|(1u<<8); }
static void spurious(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_apic.spurious=1; }
static void nothing(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_apic.take_nothing=1; harness_apic.pending=1; }
static void stray(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_apic.stray=1; }
static void nmi(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_apic.nmi=1; }
/* The exit cut the delivery of the event that was injected at this entry. */
static void cut(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,ExitIntInfo)=FIELD(UINT64,EventInj);
    harness_apic.spurious=1;
}
/* A resumable exit after which XCR0 is not the cold value: the next entry is refused. */
static void lose_xcr0(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_xcr0=3; harness_apic.spurious=1; }
static UINT64 reads_at_halt;
static void halt(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; reads_at_halt=harness_clock_reads; }

static int check_start_and_end(void)
{
    CHECK(!cold());
    CHECK((strstr(harness_serial,"HV:FEXIT:SETUP:APIC\r\nHV:FEXIT:SETUP:VMCR\r\nHV:FEXIT:SETUP:TEST\r\n"
        "HV:FEXIT:ON:X2=0000000000000000:VECTOR=00000000000000F0:RLO=")!=NULL)==boot_lines);
    CHECK((strstr(harness_serial,":PASSES=0000000000000001:TIME=")!=NULL)==boot_lines);
    CHECK((strstr(harness_serial,"HV:FEXIT:")!=NULL)==boot_lines);
    CHECK(cpu.fexit.test_units>=1000 && cpu.fexit.test_units<2000); /* the one-shot is 100 us */
    CHECK(cpu.fexit.installed==1);
    CHECK(harness_apic.reg[StockFexitTpr/16]==StockFexitPriority);
    harness_serial[0]=0;
    stock_fexit_count_exit(&cpu.fexit,0x1234,(StockFexitHit){0x50,6,0});
    cpu.fexit.arms=2; cpu.fexit.early=3; cpu.fexit.stale=4; cpu.fexit.maxlate=5; cpu.fexit.lost=6; cpu.fexit.waits=7;
    cpu.fexit.lockwait=8;
#if HV_DBG_COUNTERS
    cpu.fexit.earlymax=9; cpu.fexit.over=10; cpu.fexit.kicks=11; cpu.fexit.hlts=12; cpu.fexit.taken=13;
#endif
    stock_fexit_end(&cpu.fexit,board.clock.epoch);
    char lines[600];
    snprintf(lines,sizeof lines,"HV:FEXIT:N=0000000000000001:RIP=0000000000001234:D=0000000000000050:"
        "LATE=0000000000000006:EARLY=0000000000000000\r\n"
        "HV:FEXIT:TOTAL:EXITS=0000000000000001:ARMS=0000000000000002:"
        "EARLY=0000000000000003:STALE=0000000000000004:MAXLATE=0000000000000005:LOCKWAIT=0000000000000008:"
        "SAMERIP=0000000000000000:"
        "LOST=0000000000000006:WAITS=0000000000000007:EARLYMAX=0000000000000009:OVER=000000000000000A:"
        "TAKEN=000000000000000D:KICKS=000000000000000B:HLT=000000000000000C:TIME=%016llX\r\n",
        (unsigned long long)(harness_clock-board.clock.epoch)*100);
    CHECK(!strcmp(harness_serial,run_lines ? lines : ""));
    CHECK(harness_apic.reg[StockFexitTpr/16]==0);
    harness_serial[0]=0;
    stock_fexit_end(&cpu.fexit,board.clock.epoch); /* not started, or ended: no line */
    CHECK(!harness_serial[0]);
    /* a refused setup puts back what it changed and names the stop */
    harness_apic.reg[StockFexitVersion/16]=0x00030010u;
    memset(&cpu.fexit,0,sizeof cpu.fexit);
    static UINT8 idt[4096];
    const char *stop=stock_fexit_start(&cpu.fexit,&harness_fexit_ops,idt,StockDlGateTargets,0);
    CHECK(stop && !strcmp(stop,"HOST TIMER LVT"));
    CHECK(!cpu.fexit.installed);
    CHECK(!strcmp(harness_serial,boot_lines ? "HV:FEXIT:SETUP:APIC\r\n" : ""));
    /* the self-test fails after TPR and the masks have been written */
    harness_apic.reg[StockFexitVersion/16]=0x00050010u;
    harness_apic.take_nothing=1;
    memset(&cpu.fexit,0,sizeof cpu.fexit);
    stop=stock_fexit_start(&cpu.fexit,&harness_fexit_ops,idt,StockDlGateTargets,0);
    CHECK(stop && !strcmp(stop,"HOST TIMER"));
    CHECK(!cpu.fexit.installed);
    CHECK(harness_apic.reg[StockFexitTpr/16]==0);
    CHECK(!strstr(harness_serial,"HV:FEXIT:ON"));
    CHECK(!strstr(harness_serial,"HV:FEXIT:STRAY"));
    /* why: the count ran down and the window found nothing */
    char why[128];
    snprintf(why,sizeof why,"HV:FEXIT:TEST:PASSES=%016llX:TIME=%016llX:COUNT=0000000000000000\r\n",
        (unsigned long long)cpu.fexit.passes,(unsigned long long)cpu.fexit.test_units*100);
    CHECK(cpu.fexit.passes>=16 && cpu.fexit.test_units>=STOCK_FEXIT_WAIT_UNITS);
    CHECK(strstr(harness_serial,why));
    /* a foreign vector in the self-test: the stop, and which vector it was */
    harness_serial[0]=0;
    harness_apic.take_nothing=0; harness_apic.stray=1;
    memset(&cpu.fexit,0,sizeof cpu.fexit);
    stop=stock_fexit_start(&cpu.fexit,&harness_fexit_ops,idt,StockDlGateTargets,0);
    CHECK(stop && !strcmp(stop,"HOST VECTOR"));
    CHECK(strstr(harness_serial,"HV:FEXIT:STRAY:VECTOR=00000000000000F5\r\n"));
    harness_serial[0]=0;
    StockFexitGateReport(2,0x1234,0x5678); /* on a line of its own, whatever the event cut */
    CHECK(!strcmp(harness_serial,"\r\nHV:FEXIT:GATE:VECTOR=0000000000000002:RIP=0000000000001234:W0=0000000000005678\r\n"));
    return 0;
}

static int check_interrupt(void)
{
    static const HarnessExit script[]={ {0x60,0,0,0,expired} };
    CHECK(!cold());
    harness_serial[0]=0;
    const UINT64 rip=guest_rip();
    harness_stis=0; window_locked=0; window_tsc=0;
    harness_on_window=at_window;
    const char *stop=run(script,1);
    harness_on_window=NULL;
    CHECK(stop && !strcmp(stop,"INVALID VMCB")); /* the script ran out: exit 60h did not end the run */
    /* the interrupt is taken with the board lock free, and the profile counts
     * the window as work of the exit */
    CHECK(window_tsc && !window_locked);
#if HV_WITH_EXIT_PROFILE
    CHECK(entry[1].exit_tsc && entry[1].exit_tsc<=window_tsc);
#endif
    CHECK(harness_entries==2);
    /* IF = 1 at each VMRUN, 0 once the call is back */
    CHECK(entry[0].host_if==1);
    CHECK(entry[1].host_if==1);
    CHECK(harness_if==0);
    CHECK(harness_stis==2);
    /* before the lock is taken: at the start of the run and behind each entry */
    CHECK(takes==3 && !takes_if);
    /* and 0 already when the window is opened for the exit */
    CHECK(harness_apic.windows==1 && harness_apic.open_if==0);
    /* armed once before the first entry, for the edge 1 ms after the board's
     * epoch: the 50000 counts of 1 ms less the little time already gone */
    CHECK(entry[0].writes==1);
    CHECK(harness_apic.log[0].offset==StockFexitInitialCount);
    CHECK(harness_apic.log[0].value>49000u);
    CHECK(harness_apic.log[0].value<=50500u);
    /* the guest resumes where it was and its timer vector is delivered */
    CHECK(entry[1].rip==rip);
    CHECK((entry[1].intctl&(1u<<8)) && ((entry[1].intctl>>32)&0xff)==TimerVector);
    CHECK(entry[1].isr==1u<<(TimerVector&31));
    CHECK(harness_apic.eois==1);
    CHECK(cpu.fexit.exits==1);
    CHECK(cpu.fexit.early==0);
    CHECK(cpu.fexit.maxlate>=5000);
    /* nothing went out at the exit, where the guest would wait for the serial
     * port; the end of the run prints it */
    CHECK(!strstr(harness_serial,"HV:FEXIT:"));
    stock_fexit_end(&cpu.fexit,board.clock.epoch);
    CHECK((strstr(harness_serial,"HV:FEXIT:N=0000000000000001:RIP=FFFFF80000001000:D=00000000000F4240:LATE=")!=NULL)==run_lines);
    CHECK(cpu.fexit.exits==1); /* the end of the run does not count it again */
    /* the spent one-shot is no deadline any more: nothing is left armed */
    CHECK(cpu.fexit.armed==0);
    return 0;
}

/* The guest runs for 190 ms without an exit and leaves by another one, whose
 * clock sample raises its edge: the timer's interrupt is still pending and is
 * taken before the next entry, which it would end for nothing. */
static void ran_past(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    harness_clock=board.clock.epoch+1900000; FIELD(UINT64,Rax)=0;
    harness_apic.pending=1;
}
/* The same with a periodic timer whose vector the guest's TPR holds back, and
 * the guest halts: the wait stops the count. At an exit the TPR is V_TPR. */
static void ran_past_to_a_halt(UINT8 *vmcb, UINT64 *frame) { ran_past(vmcb,frame); FIELD(UINT32,IntControl)|=0xfu; }
/* The same, and the window that takes the interrupt finds something else too,
 * or does not find the interrupt. */
static void init_arrives(void) { ++cpu.fexit.counts.sx; }
static void ran_past_nmi(UINT8 *vmcb, UINT64 *frame) { ran_past(vmcb,frame); harness_apic.nmi=1; }
static void ran_past_init(UINT8 *vmcb, UINT64 *frame) { ran_past(vmcb,frame); harness_on_window=init_arrives; }
static void ran_past_stray(UINT8 *vmcb, UINT64 *frame) { ran_past(vmcb,frame); harness_apic.stray=1; }
static void ran_past_untaken(UINT8 *vmcb, UINT64 *frame) { ran_past(vmcb,frame); harness_apic.take_nothing=1; }
static int check_missed_exit(void)
{
    static const HarnessExit script[]={ {0x72,0,0,2,ran_past} }, halted[]={ {0x78,0,0,1,ran_past_to_a_halt} };
    CHECK(!cold());
    run(script,1);
    CHECK(harness_entries==2 && !harness_apic.pending);
    CHECK(harness_apic.windows==1 && harness_apic.eois==1 && !harness_apic.open_if);
    CHECK(!cpu.fexit.exits && !cpu.fexit.stale && !cpu.fexit.early && !cpu.fexit.lost);
    CHECK((entry[1].intctl&(1u<<8)) && ((entry[1].intctl>>32)&0xff)==TimerVector && !entry[1].irr); /* one edge */
    CHECK(cpu.fexit.maxlate>=189000000 && cpu.fexit.maxlate<189100000);

    CHECK(!cold());
    vcpu.apic.lvt=(uint32_t)TimerVector|(uint32_t)StockApicPeriodic;
    run(halted,1);
    CHECK(harness_entries==2 && !harness_apic.pending && harness_apic.windows==1);
    CHECK(!cpu.fexit.exits && !cpu.fexit.stale && !cpu.fexit.early);

    /* what nobody here sent is a stop, as at an exit 60h */
    static const struct { HarnessExit exit; const char *stop; } others[3]={ { {0x72,0,0,2,ran_past_nmi}, "PHYSICAL NMI" },
        { {0x72,0,0,2,ran_past_init}, "PHYSICAL INIT" }, { {0x72,0,0,2,ran_past_stray}, "HOST VECTOR" } };
    for (unsigned i=0;i<3;++i) {
        CHECK(!cold());
        const char *stop=run(&others[i].exit,1);
        harness_on_window=NULL;
        CHECK(stop && !strcmp(stop,others[i].stop) && harness_entries==1);
    }

    /* requested and not taken: the new count is written over it, and OVER says so */
    static const HarnessExit untaken[]={ {0x72,0,0,2,ran_past_untaken} };
    CHECK(!cold());
    vcpu.apic.lvt=(uint32_t)TimerVector|(uint32_t)StockApicPeriodic;
    run(untaken,1);
    CHECK(harness_entries==2 && harness_apic.windows==StockFexitWindows && !harness_apic.eois && entry[1].armed);
#if HV_DBG_COUNTERS
    CHECK(cpu.fexit.over==1 && !cpu.fexit.taken);
#endif

    /* only a request found behind a passed deadline that is replaced by none or
     * a later one; in every other case no register is read */
    CHECK(!cold());
    cpu.fexit.armed=5000; harness_apic.pending=1;
    unsigned reads=harness_apic.reads;
    CHECK(!stock_fexit_left_over(&cpu.fexit,9000,4999) && !stock_fexit_left_over(&cpu.fexit,5000,6000));
    CHECK(!stock_fexit_left_over(&cpu.fexit,5500,6000) && !stock_fexit_left_over(&cpu.fexit,6000,6000));
    CHECK(harness_apic.reads==reads);
    CHECK(stock_fexit_left_over(&cpu.fexit,9000,5000) && stock_fexit_left_over(&cpu.fexit,0,6000));
    harness_apic.pending=0;
    CHECK(!stock_fexit_left_over(&cpu.fexit,9000,6000));
    cpu.fexit.armed=0; harness_apic.pending=1; reads=harness_apic.reads;
    CHECK(!stock_fexit_left_over(&cpu.fexit,9000,6000) && harness_apic.reads==reads);
    return 0;
}

/* The RTC's periodic interrupt is the only timer: 1024 Hz, IRQ8 unmasked,
 * enabled by the guest before its first exit. */
static void rtc_on(UINT8 *vmcb, UINT64 *frame)
{
    (void)vmcb; (void)frame;
    stock_ram.cmos[0x0b]=0x42; stock_ram.cmos_written[0x0b]=1;
    board.ports.ioapic.redir[16]=0x28;
}
static int check_rtc(void)
{
    static const HarnessExit script[]={ {0x81,0,0,3,rtc_on}, {0x81,0,0,3,0} };
    CHECK(!cold());
    vcpu.apic.initial=0;
    run(script,2);
    CHECK(harness_entries==3);
    CHECK(!entry[0].armed && !entry[0].writes); /* no timer yet: nothing is touched */
    /* the board's own next edge, one period (976562 ns) behind the first exit */
    CHECK(entry[1].rtc_next>900000);
    CHECK(entry[1].armed==entry[1].rtc_next);
    CHECK(entry[2].armed==entry[1].armed && entry[2].writes==entry[1].writes);
    return 0;
}

static int check_unchanged_state(void)
{
    /* the interrupt shadow and RIP come back as the exit left them */
    static const HarnessExit shadowed[]={ {0x60,0,0,0,expired_in_shadow} };
    CHECK(!cold());
    const UINT64 rip=guest_rip();
    run(shadowed,1);
    CHECK(entry[1].shadow==1);
    CHECK(entry[1].rip==rip);
    CHECK(guest_rip()==rip);

    /* a vector armed as V_IRQ and not taken is armed again, and no second one is accepted */
    static const HarnessExit stale[]={ {0x60,0,0,0,left_over}, {0x60,0,0,0,left_over} };
    CHECK(!cold());
    vcpu.apic.irr[TimerVector>>5]=1u<<(TimerVector&31);
    run(stale,2);
    CHECK((entry[0].intctl&(1u<<8)) && ((entry[0].intctl>>32)&0xff)==TimerVector);
    CHECK(entry[1].intctl==entry[0].intctl);
    CHECK(entry[2].intctl==entry[0].intctl);
    CHECK(entry[2].isr==1u<<(TimerVector&31));
    CHECK(!entry[1].irr && !entry[2].irr); /* one request: armed again, and none left behind */
    CHECK(harness_apic.eois==2);
    /* taken before the deadline: early, and the unchanged deadline is armed again */
    CHECK(cpu.fexit.early==2);
    CHECK(entry[1].writes==entry[0].writes+1+1); /* the EOI and the new count */

    /* nothing is requested and the guest's edge is not due yet: exit 60h raises
     * no tick of its own. The case above cannot show it, its vector is
     * requested anyway. */
    static const HarnessExit early[]={ {0x60,0,0,0,left_over} };
    CHECK(!cold());
    run(early,1);
    CHECK(harness_entries==2 && cpu.fexit.early==1);
    CHECK(!entry[1].irr && !entry[1].isr && !(entry[1].intctl&(1u<<8)));
    return 0;
}

static int check_eoi_and_lines(void)
{
    static const HarnessExit script[]={ {0x60,0,0,0,spurious} };
    CHECK(!cold());
    run(script,1);
    CHECK(harness_entries==2);
    CHECK(harness_apic.eois==0); /* nothing of the board's was taken */
    CHECK(cpu.fexit.armed==TIMER_NS);
    CHECK(entry[1].writes==entry[0].writes+1); /* it may have come in the timer's place: armed again */

    /* the first four INTR exits of a run have a line, the rest are counted */
    static const HarnessExit many[]={ {0x60,0,0,0,left_over}, {0x60,0,0,0,left_over}, {0x60,0,0,0,left_over},
        {0x60,0,0,0,left_over}, {0x60,0,0,0,left_over} };
    CHECK(!cold());
    harness_serial[0]=0;
    run(many,5);
    CHECK(cpu.fexit.exits==5);
    stock_fexit_end(&cpu.fexit,board.clock.epoch);
    CHECK((strstr(harness_serial,"HV:FEXIT:N=0000000000000004:")!=NULL)==run_lines);
    CHECK(!strstr(harness_serial,"HV:FEXIT:N=0000000000000005:"));
    return 0;
}

static int check_cut_delivery(void)
{
    /* VMMCALL raises an event into the guest; 60h cuts its delivery */
    static const HarnessExit script[]={ {0x81,0,0,3,0}, {0x60,0,0,0,cut} };
    CHECK(!cold());
    run(script,2);
    CHECK(entry[1].eventinj&(1ull<<31));
    CHECK(entry[2].eventinj==entry[1].eventinj);
    return 0;
}

static int check_stops(void)
{
    static const struct { void (*prepare)(UINT8 *, UINT64 *); const char *stop; unsigned windows; } rows[]={
        {nothing,"INTR NOT TAKEN",StockFexitWindows}, {stray,"HOST VECTOR",1},
        {nmi,"PHYSICAL NMI",StockFexitWindows} }; /* an NMI alone: the interrupt is still looked for */
    for (unsigned i=0;i<3;++i) {
        const HarnessExit script[]={ {0x60,0,0,0,rows[i].prepare} };
        CHECK(!cold());
        harness_serial[0]=0;
        const char *stop=run(script,1);
        CHECK(stop && !strcmp(stop,rows[i].stop));
        CHECK(harness_entries==1);
        CHECK(strstr(harness_serial,"HV:UNH:EX=0000000000000060:"));
        /* the vector's number goes with HOST VECTOR and with no other stop */
        CHECK((strstr(harness_serial,"HV:FEXIT:STRAY:VECTOR=00000000000000F5\r\n")!=NULL)==(rows[i].prepare==stray));
        CHECK(harness_apic.windows==rows[i].windows);
        stock_fexit_end(&cpu.fexit,board.clock.epoch);
        CHECK(cpu.fexit.exits==1); /* the exit the run stopped at is one of them */
    }

    /* a stop between the window and the handler: the end of the run counts it */
    static const HarnessExit reserved[]={ {0x60,0,0,0,left_over}, {0x60,0,0,0,expired_reserved} };
    CHECK(!cold());
    harness_serial[0]=0;
    const char *cut_short=run(reserved,2);
    CHECK(cut_short && !strcmp(cut_short,"EXITINTINFO RESERVED"));
    CHECK(harness_apic.eois==2 && cpu.fexit.exits==1);
    stock_fexit_end(&cpu.fexit,board.clock.epoch);
    CHECK(cpu.fexit.exits==2);
    CHECK((strstr(harness_serial,"HV:FEXIT:N=0000000000000002:RIP=FFFFF80000001000:D=0000000000000000:")!=NULL)==run_lines);
    CHECK((strstr(harness_serial,"HV:FEXIT:TOTAL:EXITS=0000000000000002:")!=NULL)==run_lines);

    /* an entry refused after STI: IF is 0 again */
    static const HarnessExit refused[]={ {0x60,0,0,0,lose_xcr0} };
    CHECK(!cold());
    harness_stis=0;
    const char *stop=run(refused,1);
    CHECK(stop && !strcmp(stop,"CPU ENTRY REFUSED"));
    CHECK(harness_entries==1);
    CHECK(harness_stis==2);
    CHECK(harness_if==0 && !takes_if);
    harness_xcr0=7;
    return 0;
}

/* Exit 60h while the guest single-steps (RFLAGS.TF). */
enum { Tf=0x100, Db=0x301 };
#define Dr6Cold UINT64_C(0xffff0ff0)
#define Dr6Step UINT64_C(0xffff4ff0)
static void step(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Flags)|=Tf; FIELD(UINT64,Dr6)=Dr6Cold; FIELD(UINT64,Rax)=0; }
static void in_db_handler(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Rip)=0x7000; FIELD(UINT64,Flags)&=~(UINT64)Tf; harness_apic.spurious=1; }
static void stepping(UINT8 *vmcb, UINT64 *frame) { step(vmcb,frame); harness_apic.spurious=1; }
static void stepping_in_shadow(UINT8 *vmcb, UINT64 *frame) { step(vmcb,frame); expired_in_shadow(vmcb,frame); }
#define NewPage UINT64_C(0x600000)
static void user_step(UINT8 *vmcb, UINT64 *frame) { step(vmcb,frame); FIELD(UINT8,0x4cb)=3; FIELD(UINT16,Cs+2)=0x2fb; }
static int check_step(void)
{
    /* the board completes a stepped CPUID and injects its #DB; 60h cuts that
     * delivery: the same #DB again, once, with DR6 as it was */
    static const HarnessExit cut_db[]={ {0x72,0,0,2,step}, {0x60,0,0,0,cut}, {0x60,0,0,0,in_db_handler} };
    CHECK(!cold());
    const UINT64 rip=guest_rip();
    run(cut_db,3);
    CHECK(harness_entries==4);
    for (unsigned i=1;i<3;++i) {
        CHECK(entry[i].eventinj==((1ull<<31)|Db));
        CHECK(entry[i].rip==rip+2 && entry[i].dr6==Dr6Step);
    }
    CHECK(!entry[3].eventinj && entry[3].dr6==Dr6Step);
    CHECK(cpu.fexit.samerip==0);

    /* the guest steps by itself: 60h completes no instruction, so no #DB is made */
    static const HarnessExit alone[]={ {0x60,0,0,0,stepping} };
    CHECK(!cold());
    run(alone,1);
    CHECK(harness_entries==2);
    CHECK(!entry[1].eventinj && entry[1].rip==rip && (entry[1].flags&Tf) && entry[1].dr6==Dr6Cold);

    /* a user program steps onto a page nobody has executed while the board's
     * timer is armed, and the timer ends the restarted entry: TF stays through
     * both, no #DB is made, and the guest's own timer vector is delivered */
    static const HarnessExit new_page[]={ {0x400,(1ull<<32)|0x15,NewPage,0,user_step}, {0x60,0,0,0,expired} };
    CHECK(!cold() && harness_ram(NewPage,EFI_PAGE_SIZE));
    { const char *stop=run(new_page,2); CHECK(stop && !strcmp(stop,"INVALID VMCB")); }
    CHECK(harness_entries==3 && entry[1].armed);
    for (unsigned i=1;i<3;++i)
        CHECK(!entry[i].eventinj && entry[i].rip==rip && (entry[i].flags&Tf) && entry[i].dr6==Dr6Cold);
    CHECK((entry[2].intctl&(1u<<8)) && ((entry[2].intctl>>32)&0xff)==TimerVector);

    /* in an interrupt shadow, with the timer's edge due: the shadow stays, and
     * the edge waits in IRR for the VINTR window (V_IRQ without a vector) */
    static const HarnessExit shadowed[]={ {0x60,0,0,0,stepping_in_shadow} };
    CHECK(!cold());
    run(shadowed,1);
    CHECK(harness_entries==2);
    CHECK(entry[1].shadow==1 && !entry[1].eventinj && (entry[1].flags&Tf) && entry[1].dr6==Dr6Cold);
    CHECK((entry[1].irr&(1u<<(TimerVector&31))) && !entry[1].isr);
    CHECK((entry[1].intercepts&(1u<<4)) && (entry[1].intctl&(1u<<8)) && !((entry[1].intctl>>32)&0xff));
    return 0;
}

/* An entry that injects an event ends with 60h at the same RIP, with nothing
 * in EXITINTINFO: the event was dropped, or its handler ran and came back. */
static void dropped(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_apic.spurious=1; }
/* The handler changed RCX and returned to the RIP it came from. */
static void handler_returned(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; frame[1]=0x5000; harness_apic.spurious=1; }
static void in_handler(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Rip)=0x5000; harness_apic.spurious=1; }
/* The event came at its handler's first instruction: that RIP again, with the
 * new frame of five quadwords on the stack. */
static void at_handler_start(UINT8 *vmcb, UINT64 *frame) { *stock_cpu_gpr(vmcb,frame,4)-=0x28; harness_apic.spurious=1; }
static unsigned count_of(const char *what)
{
    unsigned n=0;
    for (const char *p=harness_serial;(p=strstr(p,what))!=NULL;++p) ++n;
    return n;
}
static int check_same_rip(void)
{
    static const struct { UINT64 exitcode; void (*prepare)(UINT8 *, UINT64 *); unsigned counted; } rows[]={
        {0x60,dropped,1}, {0x60,handler_returned,1}, /* counted alike: L1 cannot tell them apart */
        {0x60,in_handler,0}, {0x60,at_handler_start,0}, {0x60,cut,0}, {0x81,0,0} };
    for (unsigned i=0;i<6;++i) {
        /* VMMCALL raises an event into the guest at its RIP */
        const HarnessExit script[]={ {0x81,0,0,3,0}, {rows[i].exitcode,0,0,3,rows[i].prepare}, {0x60,0,0,0,spurious} };
        CHECK(!cold());
        const UINT64 rip=guest_rip();
        run(script,3);
        CHECK(harness_entries==4); /* it does not end the run */
        CHECK(entry[1].eventinj&(1ull<<31));
        if (!rows[i].counted) continue;
        CHECK(entry[2].eventinj==0); /* and is not injected again */
        CHECK(cpu.fexit.samerip==1);
        CHECK(cpu.fexit.same[0].event==entry[1].eventinj && cpu.fexit.same[0].rip==rip);
        CHECK((vcpu.run.rcx==0x5000)==(rows[i].prepare==handler_returned));
    }
    for (unsigned i=2;i<6;++i) {
        const HarnessExit script[]={ {0x81,0,0,3,0}, {rows[i].exitcode,0,0,3,rows[i].prepare} };
        CHECK(!cold());
        run(script,2);
        CHECK(cpu.fexit.samerip==0);
    }

    /* four have a line each, all are counted */
    HarnessExit many[10];
    for (unsigned i=0;i<10;++i) many[i]=i&1 ? (HarnessExit){0x60,0,0,0,dropped} : (HarnessExit){0x81,0,0,3,0};
    CHECK(!cold());
    harness_serial[0]=0;
    run(many,10);
    stock_fexit_end(&cpu.fexit,board.clock.epoch);
    CHECK(cpu.fexit.samerip==5);
    CHECK(count_of("HV:FEXIT:")==(run_lines ? 4u+4u+1u : 0u)); /* N, SAMERIP and TOTAL */
    if (!run_lines) return 0;
    CHECK(strstr(harness_serial,"HV:FEXIT:SAMERIP=0000000000000001:EVENT=0000000080000306:RIP=FFFFF80000001000\r\n"));
    CHECK(strstr(harness_serial,"HV:FEXIT:SAMERIP=0000000000000004:EVENT=0000000080000306:RIP=FFFFF80000001000\r\n"));
    CHECK(!strstr(harness_serial,"HV:FEXIT:SAMERIP=0000000000000005:"));
    CHECK(strstr(harness_serial,":SAMERIP=0000000000000005:LOST=0000000000000000:"));
    return 0;
}

/* The delivery of vector 40h was cut: it is queued for the next entry. The
 * second one was never in service. */
static void cut_timer(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,ExitIntInfo)=(1ull<<31)|TimerVector; FIELD(UINT64,IntControl)&=~(1ull<<8);
    harness_apic.pending=1;
}
static void cut_foreign(UINT8 *vmcb, UINT64 *frame) { cut_timer(vmcb,frame); FIELD(UINT64,ExitIntInfo)=(1ull<<31)|0x50; }
static void cut_nmi(UINT8 *vmcb, UINT64 *frame) { cut_timer(vmcb,frame); FIELD(UINT64,ExitIntInfo)=(1ull<<31)|(2u<<8)|2u; }
/* The line takes 2 ms on the serial port, past the guest's edge at 1 ms. */
static void slow_now(const char *s) { if (!strcmp(s,"HV:FEXIT:SAMERIP:NOW=")) harness_clock+=20000; }
static int check_unreturned(void)
{
#define ROW(nmi,vnmi,counted,event,...) { nmi,vnmi,counted,event,{ __VA_ARGS__ } }
    static const struct { int nmi, vnmi; unsigned counted; const char *event; HarnessExit script[3]; } rows[]={
        /* vector 40h, in service, and an NMI: their handlers could not have returned without an exit */
        ROW(0,0,1,"80000040", {0x60,0,0,0,expired}, {0x60,0,0,0,cut_timer}, {0x60,0,0,0,dropped}),
        ROW(1,0,1,"80000202", {0x60,0,0,0,dropped}, {0x60,0,0,0,spurious}, {0x60,0,0,0,spurious}),
        /* inside the handler, on its frame of 28h bytes */
        ROW(0,0,0,NULL, {0x60,0,0,0,expired}, {0x60,0,0,0,cut_timer}, {0x60,0,0,0,at_handler_start}),
        /* the NMI handler reached its IRET */
        ROW(1,0,0,NULL, {0x74,0,0,0,0}, {0x60,0,0,0,dropped}, {0x60,0,0,0,spurious}),
        /* an exception's handler returns without any exit */
        ROW(0,0,1,NULL, {0x81,0,0,3,0}, {0x60,0,0,0,dropped}, {0x60,0,0,0,spurious}),
        /* a vector that is not in service */
        ROW(0,0,1,NULL, {0x60,0,0,0,cut_foreign}, {0x60,0,0,0,dropped}, {0x60,0,0,0,spurious}),
        /* with vNMI the entry does not intercept IRET */
        ROW(0,1,1,NULL, {0x60,0,0,0,cut_nmi}, {0x60,0,0,0,dropped}, {0x60,0,0,0,spurious}) };
#undef ROW
    for (unsigned i=0;i<sizeof rows/sizeof rows[0];++i) {
        CHECK(!cold());
        vcpu.apic.nmi=(uint32_t)rows[i].nmi;
        if (rows[i].vnmi) board.features|=1u<<25;
        harness_serial[0]=0;
        run(rows[i].script,3);
        CHECK(harness_entries==4); /* it does not end the run */
        CHECK(vcpu.events.vnmi==rows[i].vnmi);
        CHECK(cpu.fexit.samerip==rows[i].counted);
        CHECK(count_of("HV:FEXIT:")==(rows[i].event ? 1u : 0u)); /* printed at the exit, not at the end */
        if (!rows[i].event) continue;
        char line[96];
        snprintf(line,sizeof line,"HV:FEXIT:SAMERIP:NOW=0000000000000001:EVENT=00000000%s:RIP=FFFFF80000001000\r\n",rows[i].event);
        CHECK(strstr(harness_serial,line));
        /* the first entry after it injects nothing again */
        CHECK(!entry[i==0 ? 3 : 1].eventinj);
    }

    /* two lines in a run, however many there are */
    HarnessExit many[7]={ {0x60,0,0,0,expired} };
    for (unsigned i=1;i<7;++i) many[i]=(HarnessExit){0x60,0,0,0,i&1 ? cut_timer : dropped};
    CHECK(!cold());
    harness_serial[0]=0;
    run(many,7);
    CHECK(cpu.fexit.samerip==3);
    CHECK(count_of("HV:FEXIT:SAMERIP:NOW=")==2 && strstr(harness_serial,"NOW=0000000000000002:"));

    /* the guest's edge falls due while the line goes out: that is no lateness */
    static const HarnessExit slow[]={ {0x60,0,0,0,dropped} };
    CHECK(!cold());
    vcpu.apic.nmi=1;
    harness_on_uart=slow_now;
    run(slow,1);
    harness_on_uart=NULL;
    CHECK(harness_clock-board.clock.epoch>20000);
    CHECK(cpu.fexit.maxlate>0 && cpu.fexit.maxlate<100000);
    return 0;
}

#if HV_WIRE
/* A user program's wire session: establish and retire (stock_hypercall.h). */
static void wire(UINT8 *vmcb, UINT64 *frame, UINT64 data, UINT64 tag)
{
    *stock_cpu_gpr(vmcb,frame,0)=1; *stock_cpu_gpr(vmcb,frame,1)=stock_wire_pack(HV_WIRE_SLOT_SESSION,0,data);
    *stock_cpu_gpr(vmcb,frame,2)=HV_WIRE_CLASS_DIAG; *stock_cpu_gpr(vmcb,frame,8)=HV_WIRE_VERSION;
    *stock_cpu_gpr(vmcb,frame,10)=HV_WIRE_SENTINEL; *stock_cpu_gpr(vmcb,frame,11)=tag;
}
static void establish(UINT8 *vmcb, UINT64 *frame) { wire(vmcb,frame,0,0x77); }
static void retire(UINT8 *vmcb, UINT64 *frame) { wire(vmcb,frame,1,0x77); }
static void retire_other(UINT8 *vmcb, UINT64 *frame) { wire(vmcb,frame,1,0x78); }
/* The totals take 2 ms on the serial port, past the guest's edge at 1 ms. */
static void slow_totals(const char *s) { if (!strcmp(s,"HV:FEXIT:TOTAL:EXITS=")) harness_clock+=20000; }
static int check_snapshot(void)
{
    /* an INTR exit, then a session: the lines go out before the receipt of
     * the retire, and with no other request */
    static const HarnessExit script[]={ {0x60,0,0,0,expired}, {0x72,0,0,2,establish}, {0x72,0,0,2,retire_other},
        {0x72,0,0,2,retire} };
    CHECK(!cold());
    harness_serial[0]=0;
    run(script,4);
    CHECK(harness_entries==5);
    CHECK(count_of("HV:WIRE:RCX=")==3);
    if (!run_lines) {
        stock_fexit_end(&cpu.fexit,board.clock.epoch);
        CHECK(!cpu.fexit.installed && !count_of("HV:FEXIT:"));
        return 0;
    }
    CHECK(count_of("HV:FEXIT:N=")==1 && count_of("HV:FEXIT:TOTAL:")==1);
    const char *refused=strstr(harness_serial,"HV:WIRE:RCX=3000000000000001");
    const char *lines=strstr(harness_serial,"HV:FEXIT:N=0000000000000001:RIP=FFFFF80000001000:");
    CHECK(refused && lines && refused<lines);
    const char *total=strstr(lines,"HV:FEXIT:TOTAL:EXITS=0000000000000001:");
    CHECK(total && strstr(total,"HV:WIRE:RCX=3000000000000001"));
    /* the run goes on, and its end still has lines of its own */
    CHECK(cpu.fexit.installed==1);
    stock_fexit_end(&cpu.fexit,board.clock.epoch);
    CHECK(count_of("HV:FEXIT:TOTAL:")==2);
    CHECK(cpu.fexit.installed==0);

    /* the guest's edge falls due during the print: that is no lateness */
    static const HarnessExit slow[]={ {0x72,0,0,2,establish}, {0x72,0,0,2,retire}, {0x60,0,0,0,left_over} };
    CHECK(!cold());
    harness_on_uart=slow_totals;
    run(slow,3);
    harness_on_uart=NULL;
    CHECK(harness_entries==4);
    CHECK(harness_clock-board.clock.epoch>20000);
    CHECK(cpu.fexit.exits==1 && cpu.fexit.stale==0 && cpu.fexit.early==0);
    CHECK(cpu.fexit.maxlate<100000);
    CHECK(cpu.fexit.first[0].hit.late==cpu.fexit.maxlate);

    /* at most four in a run */
    HarnessExit many[10];
    for (unsigned i=0;i<10;++i) many[i]=(HarnessExit){0x72,0,0,2,i&1 ? retire : establish};
    CHECK(!cold());
    harness_serial[0]=0;
    run(many,10);
    CHECK(count_of("HV:WIRE:RCX=3000000000000001")==5);
    CHECK(count_of("HV:FEXIT:TOTAL:")==4);
    return 0;
}
#endif

/* At a board time of 1 s. Near its start the board's epoch and its last clock
 * sample hardly differ, so a line that is timed against the wrong one of the
 * two looks right there. */
#if HV_WIRE
static void after_a_second(UINT8 *vmcb, UINT64 *frame) { establish(vmcb,frame); harness_clock+=10000000; }
static UINT64 clock_at_total;
static void note_total(const char *s) { if (!strcmp(s,"HV:FEXIT:TOTAL:EXITS=")) clock_at_total=harness_clock; }
#endif
static void nmi_after_a_second(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    harness_clock+=10000000; vcpu.apic.nmi=1; FIELD(UINT64,Rax)=0;
}
/* The timer's exit, with the board lock taken only a second later. */
static void expired_lock_busy(UINT8 *vmcb, UINT64 *frame) { expired(vmcb,frame); lock_delay=10000000; }
/* The line takes 2 ms; what was late before it does not count here. */
static void only_the_print(const char *s)
{
    if (!strcmp(s,"HV:FEXIT:SAMERIP:NOW=")) { cpu.fexit.maxlate=0; harness_clock+=20000; }
}
static int check_late_board(void)
{
#if HV_WIRE
    /* the lines of a run that goes on carry the board's time */
    static const HarnessExit session[]={ {0x72,0,0,2,after_a_second}, {0x72,0,0,2,retire} };
    CHECK(!cold());
    harness_on_uart=note_total;
    run(session,2);
    harness_on_uart=NULL;
    char time[40];
    snprintf(time,sizeof time,":TIME=%016llX\r\n",(unsigned long long)(clock_at_total-board.clock.epoch)*100);
    if (run_lines) CHECK(clock_at_total-board.clock.epoch>10000000 && strstr(harness_serial,time));
#endif

    /* an edge that falls due while SAMERIP:NOW goes out is not late by the print */
    static const HarnessExit same[]={ {0x72,0,0,2,nmi_after_a_second}, {0x60,0,0,0,dropped} };
    CHECK(!cold());
    vcpu.apic.lvt=(uint32_t)TimerVector|(uint32_t)StockApicPeriodic;
    harness_on_uart=only_the_print;
    run(same,2);
    harness_on_uart=NULL;
    CHECK(strstr(harness_serial,"HV:FEXIT:SAMERIP:NOW=0000000000000001:EVENT=0000000080000202:"));
    CHECK(cpu.fexit.maxlate<200000);
    CHECK(cpu.fexit.lockwait<200000); /* nor did the exit wait for the lock that long */

    /* a second's wait for the lock: the guest's edge is late by it, and
     * LOCKWAIT says that the lock was the reason */
    static const HarnessExit busy[]={ {0x60,0,0,0,expired_lock_busy} };
    CHECK(!cold());
    run(busy,1);
    CHECK(cpu.fexit.exits==1 && cpu.fexit.maxlate>=1000000000u);
    CHECK(run_lines ? cpu.fexit.lockwait>=1000000000u && cpu.fexit.lockwait<=cpu.fexit.maxlate : !cpu.fexit.lockwait);
    return 0;
}

#if HV_WIRE
/* The receipts end at their limit, with one line that says so. The requests
 * behind it are answered as before, and the other kind still has its lines. */
static int check_receipt_limit(void)
{
    static const HarnessExit script[]={ {0x72,0,0,2,establish}, {0x72,0,0,2,retire}, {0x72,0,0,2,retire_other},
        {0x72,0,0,2,retire_other}, {0x72,0,0,2,establish} };
    CHECK(!cold());
    harness_serial[0]=0;
    stock_wire_stats.receipts[0]=StockWireRefusedLines-1u;
    stock_wire_stats.receipts[1]=StockWireAcceptedLines-1u;
    run(script,5);
    CHECK(harness_entries==6);
    CHECK(count_of("HV:WIRE:RCX=")==2);
    CHECK(count_of("HV:WIRE:LIMIT:ACCEPTED=0000000000000001")==1 && count_of("HV:WIRE:LIMIT:ACCEPTED=0000000000000000")==1);
    CHECK(stock_wire_session.valid && stock_wire_session.tag==0x77);
    stock_wire_stats.receipts[0]=stock_wire_stats.receipts[1]=0;
    return 0;
}
#endif

static int check_halt(void)
{
    static const HarnessExit script[]={ {0x78,0,0,1,halt} };
    CHECK(!cold());
    run(script,1);
    CHECK(harness_entries==2);
    CHECK(harness_apic.log[0].offset==StockFexitInitialCount && harness_apic.log[0].value);
    CHECK(harness_apic.log[1].offset==StockFexitInitialCount && !harness_apic.log[1].value);
    /* stopped before the poll: only the exit's own clock sample lies between */
    CHECK(harness_apic.log[1].clock_reads==reads_at_halt+1);
    CHECK(entry[1].writes==2); /* woken with the one-shot spent: nothing to arm */
    CHECK(((entry[1].intctl>>32)&0xff)==TimerVector);
    return 0;
}

/* The guest's periodic timer of 1 ms. Its count ends with exit 60h, or the
 * guest runs past the edge and leaves by another exit: the platform dropped
 * the interrupt, posts it later, or still shows it as on its way. */
static void on_time(UINT8 *vmcb, UINT64 *frame)
{
    (void)vmcb; (void)frame;
    harness_clock+=10000; harness_apic.lost=0; harness_apic.pending=1;
}
static void dropped_by_platform(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_clock+=20000; harness_apic.lost=1; }
static void posted_later(UINT8 *vmcb, UINT64 *frame) { dropped_by_platform(vmcb,frame); harness_apic.post_in=5; }
static void on_its_way(UINT8 *vmcb, UINT64 *frame) { dropped_by_platform(vmcb,frame); harness_apic.reg[StockFexitTimerLvt/16]|=0x1000u; }
static void spurious_instead(UINT8 *vmcb, UINT64 *frame) { dropped_by_platform(vmcb,frame); harness_apic.spurious=1; }
/* 50 ms without an exit, and the line about the loss takes 100 ms. */
static void lost_for_long(UINT8 *vmcb, UINT64 *frame) { dropped_by_platform(vmcb,frame); harness_clock+=480000; }
static void slow_lost(const char *s) { if (!strcmp(s,"HV:FEXIT:LOST:NOW=")) harness_clock+=1000000; }
static int check_lost(void)
{
#define TOOK {0x60,0,0,0,on_time}
#define PAST(how) {0x81,0,0,3,how}
    static const struct { unsigned lost, waits, exits, lines; HarnessExit script[6]; } rows[]={
        { 0,0,6,0, { TOOK, TOOK, TOOK, TOOK, TOOK, TOOK } },
        { 1,1,5,1, { TOOK, TOOK, PAST(dropped_by_platform), TOOK, TOOK, TOOK } },
        /* waited for twice, then only looked for */
        { 3,2,3,2, { TOOK, TOOK, TOOK, PAST(dropped_by_platform), PAST(dropped_by_platform), PAST(dropped_by_platform) } },
        { 0,1,5,0, { TOOK, TOOK, PAST(posted_later), TOOK, TOOK, TOOK } },
        { 0,0,5,0, { TOOK, TOOK, PAST(on_its_way), TOOK, TOOK, TOOK } },
        /* taken as the spurious vector: the count is spent and armed again, not lost */
        { 0,0,6,0, { TOOK, TOOK, {0x60,0,0,0,spurious_instead}, TOOK, TOOK, TOOK } } };
#undef PAST
#undef TOOK
    for (unsigned i=0;i<sizeof rows/sizeof rows[0];++i) {
        CHECK(!cold());
        vcpu.apic.lvt=(uint32_t)TimerVector|(uint32_t)StockApicPeriodic;
        harness_serial[0]=0;
        run(rows[i].script,6);
        CHECK(harness_entries==7); /* it ends nothing */
        CHECK(cpu.fexit.lost==rows[i].lost && cpu.fexit.waits==rows[i].waits && cpu.fexit.exits==rows[i].exits);
        CHECK(count_of("HV:FEXIT:")==rows[i].lines && count_of("HV:FEXIT:LOST:NOW=")==rows[i].lines);
        for (unsigned n=1;n<7;++n) CHECK(entry[n].armed); /* the next entry has a count again */
        if (rows[i].lines) CHECK(strstr(harness_serial,":EXIT=0000000000000081:RIP="));
    }

    /* the line names the deadline that was missed; its lateness is in MAXLATE,
     * the time of the print is not */
    static const HarnessExit late[]={ {0x60,0,0,0,on_time}, {0x81,0,0,3,lost_for_long}, {0x60,0,0,0,left_over} };
    CHECK(!cold());
    vcpu.apic.lvt=(uint32_t)TimerVector|(uint32_t)StockApicPeriodic;
    harness_serial[0]=0;
    harness_on_uart=slow_lost;
    run(late,3);
    harness_on_uart=NULL;
    CHECK(entry[1].armed==2*TIMER_NS);
    CHECK(strstr(harness_serial,"HV:FEXIT:LOST:NOW=0000000000000001:D=00000000001E8480:T="));
    CHECK(cpu.fexit.maxlate>=48900000 && cpu.fexit.maxlate<50000000);

    /* no register is read before the deadline has passed or with nothing
     * armed, and a count that still runs has lost nothing */
    CHECK(!cold());
    cpu.fexit.armed=5000;
    const unsigned reads=harness_apic.reads;
    CHECK(!stock_fexit_lost(&cpu.fexit,5000) && harness_apic.reads==reads);
    harness_apic.lost=1;
    harness_apic_write(NULL,StockFexitInitialCount,1000000);
    CHECK(!stock_fexit_lost(&cpu.fexit,5001) && harness_apic.reads==reads+1);
    CHECK(!cpu.fexit.lost && !cpu.fexit.waits && cpu.fexit.armed==5000);
    cpu.fexit.armed=0;
    CHECK(!stock_fexit_lost(&cpu.fexit,5001) && harness_apic.reads==reads+1);
    return 0;
}

/* What waits in the guest and has no timer edge of its own. */
enum { NmiImage=0x202, Iret=1u<<20, Vintr=1u<<4 };
#define NMI_INJECTED ((1ull<<31)|NmiImage)
/* CPUID in the handler of the first NMI, and a second one arrives. */
static void second_nmi(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Rax)=0; vcpu.apic.nmi=1; }
static void nmi_comes(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; vcpu.apic.nmi=1; }
static void nmi_in_shadow(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    vcpu.apic.nmi=1; harness_apic.spurious=1; FIELD(UINT32,Shadow)=1; FIELD(UINT64,Flags)=2;
}
/* The guest is behind the IRET. */
static void returned(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Rip)=0x6000; }
static void looked(UINT8 *vmcb, UINT64 *frame) { returned(vmcb,frame); harness_clock+=STOCK_FEXIT_LOOK_NS/100+50; harness_apic.pending=1; }
static int check_waiting(void)
{
    /* the second of two NMIs: IRET is intercepted, so no look is needed; behind
     * that exit the board looks again 1 ms later and finds the IRET retired */
    static const HarnessExit twice[]={ {0x72,0,0,2,second_nmi}, {0x74,0,0,0,0}, {0x60,0,0,0,looked} };
    CHECK(!cold());
    vcpu.apic.initial=0; vcpu.apic.nmi=1;
    run(twice,3);
    CHECK(harness_entries==4);
    CHECK(entry[0].eventinj==NMI_INJECTED && !entry[0].armed);
    CHECK((entry[1].intercepts&Iret) && !entry[1].eventinj && !entry[1].armed);
    CHECK(!(entry[2].intercepts&(Iret|Vintr)) && !entry[2].eventinj);
    CHECK(entry[2].armed==entry[2].now+STOCK_FEXIT_LOOK_NS);
    CHECK(entry[3].eventinj==NMI_INJECTED && !entry[3].armed);

    /* the guest's own edge comes first: that one is armed */
    CHECK(!cold());
    vcpu.apic.nmi=1;
    run(twice,2);
    CHECK(entry[2].now && entry[2].armed==TIMER_NS);

    /* it ends a HLT behind the IRET, with no timer that could; not one in the handler */
    static const HarnessExit halted[]={ {0x72,0,0,2,second_nmi}, {0x74,0,0,0,0}, {0x78,0,0,1,returned} };
    CHECK(!cold());
    vcpu.apic.initial=0; vcpu.apic.nmi=1;
    const char *stop=run(halted,3);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==4);
    CHECK(entry[3].eventinj==NMI_INJECTED && entry[3].rip==0x6001);
    static const HarnessExit inside[]={ {0x78,0,0,1,nmi_comes} };
    CHECK(!cold());
    vcpu.apic.initial=0; vcpu.apic.nmi=1;
    stop=run(inside,1);
    CHECK(stop && !strcmp(stop,"GUEST HLT") && harness_entries==1);

    /* behind an injected #UD, whose handler may run with IF = 0, with and without vNMI */
    static const HarnessExit behind[]={ {0x81,0,0,3,nmi_comes}, {0x60,0,0,0,in_handler} };
    for (unsigned vnmi=0;vnmi<2;++vnmi) {
        CHECK(!cold());
        vcpu.apic.initial=0;
        if (vnmi) board.features|=1u<<25;
        run(behind,2);
        CHECK(harness_entries==3 && vcpu.events.vnmi==vnmi);
        CHECK(entry[1].eventinj==((1ull<<31)|0x306) && entry[1].armed==entry[1].now+STOCK_FEXIT_LOOK_NS);
        CHECK(vnmi ? (entry[2].intctl&(1u<<11))!=0 : entry[2].eventinj==NMI_INJECTED);
        CHECK(!entry[2].armed);
    }

    /* in an interrupt shadow with IF = 0: the window that is there may never open */
    static const HarnessExit shadowed[]={ {0x60,0,0,0,nmi_in_shadow} };
    CHECK(!cold());
    vcpu.apic.initial=0;
    run(shadowed,1);
    CHECK((entry[1].intercepts&Vintr) && !entry[1].eventinj && entry[1].armed==entry[1].now+STOCK_FEXIT_LOOK_NS);

    /* a vector armed and not taken when the timer's higher class falls due:
     * the timer's goes first, and the other one is requested, not in service */
    static const HarnessExit overtaken[]={ {0x60,0,0,0,expired} };
    CHECK(!cold());
    vcpu.apic.irr[1]=1u<<17;
    run(overtaken,1);
    CHECK((entry[0].intctl&(1u<<8)) && ((entry[0].intctl>>32)&0xff)==0x31);
    CHECK((entry[1].intctl&(1u<<8)) && ((entry[1].intctl>>32)&0xff)==TimerVector);
    CHECK(vcpu.apic.irr[1]==1u<<17 && !vcpu.apic.isr[1]);

    /* an early interrupt, and the guest's timer is off: the count written for
     * it is stopped, although no exit is owed */
    static const HarnessExit stopped[]={ {0x60,0,0,0,left_over_stopped} };
    CHECK(!cold());
    run(stopped,1);
    CHECK(cpu.fexit.early==1 && !entry[1].armed && entry[1].writes==entry[0].writes+2); /* the EOI and the 0 */
    CHECK(harness_apic.log[entry[1].writes-1].offset==StockFexitInitialCount && !harness_apic.log[entry[1].writes-1].value);
    return 0;
}

int main(void)
{
    if (check_start_and_end() || check_interrupt() || check_missed_exit() || check_rtc() || check_unchanged_state() ||
        check_eoi_and_lines() || check_cut_delivery() || check_step() || check_same_rip() || check_unreturned() ||
        check_stops() || check_late_board() || check_halt() || check_lost() || check_waiting()) return 1;
#if HV_WIRE
    if (check_snapshot() || check_receipt_limit()) return 1;
#endif
    CHECK(harness_poison_kept(arena));
    puts("stock forced exit loop: PASS");
    return 0;
}
