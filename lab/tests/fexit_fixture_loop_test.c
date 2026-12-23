/* Host check of the forced-exit guest's hooks inside the firmware's own run
 * loop (stock_run_vcpu through stock_vcpu_harness.h): the VMMCALL reaches
 * firmware/fexit_fixture.h, an entry is held back only after its timer has been
 * armed and only while the vector is not requested, an exit is counted before
 * the event layer forgets the interrupted delivery, the negative image's
 * defects reach the next entry, and fexit_guest.asm is a guest that
 * event_fixture_cold() accepts.
 *
 * Needs the staged build inputs of the harness. From the checkout root, also
 * with HV_FEXIT_EVENTS=2 and 3:
 * ml64 /nologo /c /Fobuild\fexit_guest_test.obj firmware\fexit_guest.asm
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_FEXIT_EVENTS=1 /DHV_FORCED_EXIT=1
 *    /Ibuild\tools\edk2\MdePkg\Include /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\fexit_fixture_loop_test.c /link build\fexit_guest_test.obj */
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n%s",__LINE__,#e,harness_serial); return 1; } } while (0)

#define TIMER_NS UINT64_C(1000000)
#define SoftInt 0x80000441u
#define StepDb  0x80000301u
enum { Shadow=0x068, ExitIntInfo=0x088, EventInj=0x0a8, HostIrr=0x270 };

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 vmcb_page[EFI_PAGE_SIZE];
static StockBoard board;
static StockCpu cpu;
static StockVcpu vcpu;

#define ALL(what) stock_fevt.n[StockFevtAll][StockFevtCnt##what]
static struct { UINT64 rip, flags, eventinj, intctl, held, clock, armed; } entry[32];
static void seen(unsigned n)
{
    UINT8 *vmcb=vcpu.vmcb;
    if (n>=32) return;
    entry[n].rip=FIELD(UINT64,Rip); entry[n].flags=FIELD(UINT64,Flags); entry[n].eventinj=FIELD(UINT64,EventInj);
    entry[n].intctl=FIELD(UINT64,IntControl); entry[n].held=ALL(Held); entry[n].clock=harness_clock;
    entry[n].armed=cpu.fexit.armed;
}

/** A cold board whose guest has armed its one-shot (vector 42h, TIMER_NS). */
static int cold(void)
{
    memset(entry,0,sizeof entry); memset(&stock_fevt,0,sizeof stock_fevt); harness_serial[0]=0;
    if (harness_arena_cold(vmcb_page,arena)) return 1;
    stock_cpu_bind_first(&cpu,arena,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&vcpu,arena);
    vcpu.vmcb=vmcb_page;
    if (harness_fexit_start(&cpu)) return 2;
    if (stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,1,harness_records,&cpu.clock)) return 3;
    vcpu.apic.svr=0x1ff; vcpu.apic.lvt=StockFevtTimerVector; vcpu.apic.divide=0xb; vcpu.apic.initial=(uint32_t)TIMER_NS;
    harness_on_entry=seen;
    return 0;
}
static const char *run(const HarnessExit *script, unsigned count) { return harness_run(&board,&cpu,&vcpu,script,count); }

static void command(UINT8 *vmcb, UINT64 *frame, UINT64 rax, UINT64 rcx)
{
    *stock_cpu_gpr(vmcb,frame,0)=rax; *stock_cpu_gpr(vmcb,frame,1)=rcx; *stock_cpu_gpr(vmcb,frame,7)=0;
}
/* BEGIN with a stretch that holds every address. */
static void begin(UINT8 *vmcb, UINT64 *frame, UINT64 part)
{
    command(vmcb,frame,StockFevtCallBegin,part);
    *stock_cpu_gpr(vmcb,frame,2)=0; *stock_cpu_gpr(vmcb,frame,8)=~0ull;
}
static void begin_inject(UINT8 *vmcb, UINT64 *frame) { begin(vmcb,frame,StockFevtInject); }
static void begin_step(UINT8 *vmcb, UINT64 *frame) { begin(vmcb,frame,StockFevtStep); }
/* A pass of the first kind: hold back the entry with the next event. */
static void stall(UINT8 *vmcb, UINT64 *frame)
{
    command(vmcb,frame,StockFevtCallPass,0);
    *stock_cpu_gpr(vmcb,frame,2)=1; *stock_cpu_gpr(vmcb,frame,8)=0;
}
static void end_inject(UINT8 *vmcb, UINT64 *frame) { command(vmcb,frame,StockFevtCallEnd,StockFevtInject); }
static void done(UINT8 *vmcb, UINT64 *frame) { command(vmcb,frame,StockFevtCallDone,0); }
static void stranger(UINT8 *vmcb, UINT64 *frame) { command(vmcb,frame,77,0); }
/* The board's own timer ended the guest while it was delivering INT 41h. */
static void cut_int(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,ExitIntInfo)=SoftInt;
    harness_apic.spurious=1;
}
static void forced(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_apic.spurious=1; }
static void step(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Flags)|=0x100; FIELD(UINT64,Rax)=0; }

static const int dead=HV_FEXIT_EVENTS==3; /* the board's own timer behind its self-test */
static void begin_loop(UINT8 *vmcb, UINT64 *frame) { begin(vmcb,frame,StockFevtLoop); }
/* The guest runs past its edge and leaves by a CPUID. */
static void past(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    harness_clock=board.clock.epoch+TIMER_NS/100+50; FIELD(UINT64,Rax)=0;
}
static int check_dead(void)
{
    /* the count has ended: its request is there, unless the entry is masked */
    static const HarnessExit script[]={ {0x81,0,0,3,begin_loop}, {0x72,0,0,2,past} };
    CHECK(!cold());
    run(script,2);
    CHECK(harness_entries==3 && !cpu.fexit.exits);
    CHECK(cpu.fexit.lost==(UINT64)dead);
    CHECK(!strstr(harness_serial,"HV:FEXIT:LOST:NOW=0000000000000001:")==!dead);

    /* a dead timer holds no entry back */
    static const HarnessExit injected[]={ {0x81,0,0,3,begin_inject}, {0x81,0,0,3,stall}, {0x81,0,0,3,stranger} };
    CHECK(!cold());
    harness_apic.reg[HostIrr/16]=1u<<(StockFexitTimerVector&31);
    run(injected,3);
    CHECK((entry[3].eventinj&0x800007ffu)==0x80000306u && entry[3].held==(UINT64)!dead);
    return 0;
}

/* A second passes, and the platform posts no interrupt of the board's timer. */
static void begin_after_a_second(UINT8 *vmcb, UINT64 *frame)
{
    begin_inject(vmcb,frame);
    harness_clock+=10000000; harness_apic.lost=1;
}
static int check_hold(void)
{
    /* the entry behind the interrupted INT is the held one: the vector is requested */
    static const HarnessExit script[]={ {0x81,0,0,3,begin_inject}, {0x81,0,0,3,stall}, {0x60,0,0,0,cut_int},
        {0x81,0,0,3,end_inject}, {0x81,0,0,3,done} };
    CHECK(!cold());
    harness_apic.reg[HostIrr/16]=1u<<(StockFexitTimerVector&31);
    const char *stop=run(script,5);
    CHECK(stop && !strcmp(stop,"FEXIT EVENTS COMPLETE") && harness_entries==5);
    CHECK(!entry[2].held && entry[3].held==1 && entry[4].held==1);
    CHECK(strstr(harness_serial,"HV:FEVT:INJECT:NOTSHOWN:")); /* an INT is repeated, not injected */
    CHECK(strstr(harness_serial,":FORCED=0000000000000001:MET=0000000000000001:HELD=0000000000000001:CUT=0000000000000001:"));
    CHECK(strstr(harness_serial,"HV:FEVT:DONE:FAIL=0000000000000000:NOTSHOWN=0000000000000001\r\n"));

    /* never requested: the wait ends behind the armed deadline and is not counted */
    CHECK(!cold());
    run(script,3);
    CHECK(harness_entries==4 && !entry[3].held);
    CHECK(entry[3].clock-board.clock.epoch>=TIMER_NS/100+STOCK_FEVT_HOLD_UNITS);
    CHECK(entry[3].clock-board.clock.epoch<TIMER_NS/100+STOCK_FEVT_HOLD_UNITS+1000);

    /* the same at a board time of 1 s, where the board's epoch and its last
     * clock sample are far apart */
    static const HarnessExit later[]={ {0x81,0,0,3,begin_after_a_second}, {0x81,0,0,3,stall}, {0x81,0,0,3,stranger} };
    CHECK(!cold());
    vcpu.apic.lvt=(uint32_t)StockFevtTimerVector|(uint32_t)StockApicPeriodic;
    run(later,3);
    CHECK(harness_entries==4 && !entry[3].held && entry[3].armed>UINT64_C(1000000000));
    CHECK(entry[3].clock-board.clock.epoch>=entry[3].armed/100+STOCK_FEVT_HOLD_UNITS);
    CHECK(entry[3].clock-board.clock.epoch<entry[3].armed/100+STOCK_FEVT_HOLD_UNITS+1000);

    /* an injected #UD (an unknown command) on a held entry that ends with 60h:
     * met when the vector was requested before the entry, else not */
    static const HarnessExit injected[]={ {0x81,0,0,3,begin_inject}, {0x81,0,0,3,stall}, {0x81,0,0,3,stranger},
        {0x60,0,0,0,forced} };
    for (UINT64 requested=0;requested<2;++requested) {
        CHECK(!cold());
        harness_apic.reg[HostIrr/16]=(UINT32)requested<<(StockFexitTimerVector&31);
        run(injected,4);
        CHECK((entry[3].eventinj&0x800007ffu)==0x80000306u);
        CHECK(ALL(Forced)==1 && ALL(Held)==requested && ALL(Met)==requested && !ALL(Cut));
    }

    /* a second forced exit on the entry that repeats the INT meets it */
    static const HarnessExit twice[]={ {0x81,0,0,3,begin_inject}, {0x60,0,0,0,cut_int}, {0x60,0,0,0,cut_int} };
    CHECK(!cold());
    run(twice,3);
    CHECK(ALL(Forced)==2 && ALL(Met)==2 && ALL(Cut)==2 && !ALL(Held));
#if HV_FEXIT_EVENTS == 2
    CHECK(entry[3].rip==entry[2].rip+2);
#else
    CHECK(entry[3].rip==entry[2].rip);
#endif
    CHECK(!entry[3].eventinj); /* a software interrupt is executed again, not injected */

    static const HarnessExit unknown[]={ {0x81,0,0,3,stranger} };
    CHECK(!cold());
    run(unknown,1);
    CHECK((entry[1].eventinj&0x800007ffu)==0x80000306u && !strstr(harness_serial,"HV:FEVT:"));
    return 0;
}

static int check_steps(void)
{
    /* entry n+1 injects the trap of the n-th stepped CPUID */
    HarnessExit script[24]={ {0x81,0,0,3,begin_step} };
    for (unsigned i=1;i<24;++i) script[i]=(HarnessExit){0x72,0,0,2,step};
    CHECK(!cold());
    run(script,24);
    CHECK(harness_entries==25);
    for (unsigned n=1;n<=23;++n)
        CHECK(entry[n+1].eventinj==(HV_FEXIT_EVENTS==2 && n==20 ? 0u : StepDb));
    return 0;
}

/* STEP when another exit comes first, as in journal trial 291 (there the
 * handler's read of DR6, which no longer exits): the entry that injects the #DB
 * is held until the vector is requested, the other exit ends it, and the
 * interrupt ends the entry behind that. The clock sample of the first has raised
 * the guest's tick and left nothing armed, so the interrupt counts as stale. */
static void exits_first(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT64,Rax)=0;
    FIELD(UINT64,Flags)&=~UINT64_C(0x300);
    harness_clock=board.clock.epoch+TIMER_NS/100+50;
}
static void late(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_apic.pending=1; }
static void end_step(UINT8 *vmcb, UINT64 *frame) { command(vmcb,frame,StockFevtCallEnd,StockFevtStep); }
static int check_late_interrupt(void)
{
    static const HarnessExit script[]={ {0x81,0,0,3,begin_step}, {0x81,0,0,3,stall}, {0x72,0,0,2,step},
        {0x72,0,0,2,exits_first}, {0x60,0,0,0,late}, {0x81,0,0,3,end_step} };
    CHECK(!cold());
    harness_apic.reg[HostIrr/16]=1u<<(StockFexitTimerVector&31);
    run(script,6);
    CHECK(harness_entries==7 && entry[3].eventinj==StepDb && entry[4].held==1);
    CHECK(ALL(Held)==1 && ALL(Forced)==1 && !ALL(Met) && !ALL(Cut));
    CHECK(cpu.fexit.exits==1 && cpu.fexit.stale==1 && !cpu.fexit.samerip);
    CHECK(strstr(harness_serial,"HV:FEVT:STEP:NOTSHOWN:"));
    CHECK(strstr(harness_serial,"HV:FEVT:HELD:DR6:EVENT=0000000080000301:"));
    CHECK(strstr(harness_serial,":EXIT=0000000000000072:") && strstr(harness_serial,":BEHIND=0000000000000001:"));
    return 0;
}

/* The guest's timer is due at a forced exit with IF = 0, in the shadow of an STI,
 * or under a raised TPR. */
static UINT32 part;
static void begin_part(UINT8 *vmcb, UINT64 *frame) { begin(vmcb,frame,part); }
static void due(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    harness_clock=board.clock.epoch+TIMER_NS/100+50;
    harness_apic.pending=1;
    if (part==StockFevtCli) FIELD(UINT64,Flags)&=~UINT64_C(0x200);
    else if (part==StockFevtShadow) FIELD(UINT32,Shadow)|=1u;
    else FIELD(UINT32,IntControl)=(FIELD(UINT32,IntControl)&~0xfu)|(StockFevtTimerVector>>4);
}
static int check_masked(void)
{
    static const HarnessExit script[]={ {0x81,0,0,3,begin_part}, {0x60,0,0,0,due} };
    for (part=StockFevtCli;part<=StockFevtTpr;++part) {
        CHECK(!cold());
        run(script,2);
        CHECK(harness_entries==3 && ALL(Forced)==1 && ALL(Met)==1);
        /* the vector goes to the processor as a virtual interrupt: may the guest take it now? */
        const int offered=((entry[2].intctl>>32)&0xff)==StockFevtTimerVector && (entry[2].intctl&(1u<<8));
        const int taken=offered && (entry[2].flags&0x200) && (entry[2].intctl&0xf)<(StockFevtTimerVector>>4);
        CHECK(taken==(HV_FEXIT_EVENTS==2));
    }
    return 0;
}

static int check_guest(void)
{
    UINT8 *vmcb=vcpu.vmcb;
    CHECK(!cold());
    CHECK(harness_ram(EF_G_BASE,event_fixture_pages((UINTN)(FxEnd-FxStart))*EF_PAGE));
    CHECK(!event_fixture_cold(vmcb,arena,FxStart,(UINTN)(FxEnd-FxStart),FxGates,(UINTN)(FxGatesEnd-FxGates),EF_MODE_RUN));
    CHECK(FIELD(UINT64,Rip)==EF_G_BASE+(UINT64)EF_P_CODE*EF_PAGE);
    CHECK(*stock_cpu_gpr(vmcb,vcpu.frame,3)==EF_APIC_VA);
    CHECK(event_fixture_pages((UINTN)(FxEnd-FxStart))<=64); /* the guest arms pages from 64 on */
    return 0;
}

int main(void)
{
    if (!dead && (check_hold() || check_late_interrupt())) return 1; /* both need a held entry */
    if (check_dead() || check_steps() || check_masked() || check_guest()) return 1;
    puts("fexit fixture loop: PASS");
    return 0;
}
