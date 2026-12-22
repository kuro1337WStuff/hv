/* Host check of the board's side of the forced-exit guest
 * (firmware/fexit_fixture.h): the commands and their refusals, which entry is
 * held back and for how long, which exits 60h count as having met a part, the
 * serial lines, and in the negative image the one defect of each part.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_FEXIT_EVENTS=1 /DHV_FORCED_EXIT=1 lab\tests\fexit_fixture_test.c
 * and with HV_FEXIT_EVENTS=2, each also without HV_FORCED_EXIT. */
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef HV_FEXIT_EVENTS
#define HV_FEXIT_EVENTS 1
#endif
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef int64_t INT64;
typedef uintptr_t UINTN;
typedef int BOOLEAN;
#define TRUE 1
#define FALSE 0
#define EFI_PAGE_SIZE 4096

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n%s",__LINE__,#e,serial); return 1; } } while (0)

#include "../../firmware/hv_config.h"
#include "../../firmware/stock_cpu_exit.h"
#include "../../firmware/stock_xapic.h"
#if HV_FORCED_EXIT
#include "../../firmware/stock_forced_exit.h"
#endif

static char serial[1<<14];
static void stock_uart(const char *s)
{
    const size_t used=strlen(serial), more=strlen(s);
    if (used+more<sizeof serial) memcpy(serial+used,s,more+1);
}
static void stock_uart_hex(UINT64 v)
{
    char b[17];
    snprintf(b,sizeof b,"%016llX",(unsigned long long)v);
    stock_uart(b);
}
#define STOCK_FEVT_HOLD_POLLS 1000
#include "../../firmware/fexit_fixture.h"

static _Alignas(4096) UINT8 page[EFI_PAGE_SIZE];
static UINT8 *const vmcb=page;
static UINT64 frame[14];

#define SoftInt 0x80000441u /* EVENTINJ / EXITINTINFO: INT 41h */
#define Trap    0x80000301u /* the #DB of a single step */

static void reset(void)
{
    memset(page,0,sizeof page); memset(frame,0,sizeof frame); memset(&stock_fevt,0,sizeof stock_fevt); serial[0]=0;
}
/** A VMMCALL exit of the guest. */
static StockExitResult call(UINT64 command, UINT64 rcx, UINT64 reason)
{
    FIELD(UINT64,ExitCode)=0x81;
    FIELD(UINT64,0x88)=FIELD(UINT64,0xa8)=0; /* as stock_event_exited() leaves them behind a finished delivery */
    FIELD(UINT64,Rip)=0x1000; FIELD(UINT64,NextRip)=0x1003;
    FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT16,Cs+2)=0x29b; FIELD(UINT8,0x4cb)=0;
    FIELD(UINT64,Flags)=2; FIELD(UINT64,Dr7)=0x400;
    FIELD(UINT64,Rax)=command;
    *stock_cpu_gpr(vmcb,frame,1)=rcx; *stock_cpu_gpr(vmcb,frame,7)=reason;
    *stock_cpu_gpr(vmcb,frame,8)=0x11; *stock_cpu_gpr(vmcb,frame,9)=0x12; *stock_cpu_gpr(vmcb,frame,10)=0x13;
    *stock_cpu_gpr(vmcb,frame,11)=0x14; *stock_cpu_gpr(vmcb,frame,6)=0x15;
    return stock_fevt_call(&stock_fevt,vmcb,frame);
}
static int vector_requested; /* what the wait of a held entry finds */
/** One entry with EVENTINJ `event` that ends with `code`. Returns 1 when it was to be held back. */
static int run(UINT64 event, UINT64 code, UINT32 cut, UINT64 flags, UINT32 shadow, UINT32 tpr)
{
    FIELD(UINT64,0xa8)=event;
    const int hold=stock_fevt_enter(&stock_fevt,vmcb);
    if (hold) stock_fevt_waited(&stock_fevt,vector_requested);
    FIELD(UINT64,ExitCode)=code; FIELD(UINT64,0x88)=cut; FIELD(UINT64,Flags)=flags;
    FIELD(UINT32,0x68)=shadow; FIELD(UINT32,IntControl)=(1u<<24)|tpr;
    stock_fevt_exit(&stock_fevt,vmcb);
    return hold;
}
static int refused(StockExitResult r)
{
    const StockExitResult ud=stock_exit_vmmcall();
    return !memcmp(&r,&ud,sizeof r);
}
static int advanced(StockExitResult r)
{
    const StockExitResult next=stock_exit_advance();
    return !memcmp(&r,&next,sizeof r);
}

static int check_commands(void)
{
    reset();
    CHECK(refused(call(0,1,0)) && refused(call(6,1,0)));
    CHECK(refused(call(StockFevtCallStall,0,0)) && refused(call(StockFevtCallEnd,0,0))); /* no part runs */
    CHECK(refused(call(StockFevtCallBegin,0,0)) && refused(call(StockFevtCallBegin,6,0)));
    CHECK(advanced(call(StockFevtCallBegin,StockFevtStep,0)));
    CHECK(*stock_cpu_gpr(vmcb,frame,2)==STOCK_FEVT_BOUND && *stock_cpu_gpr(vmcb,frame,8)==STOCK_FEVT_SPIN);
    CHECK(refused(call(StockFevtCallBegin,StockFevtTpr,0)));            /* one is running */
    CHECK(refused(call(StockFevtCallStall,0x100,0)) && !stock_fevt.hold);
    CHECK(advanced(call(StockFevtCallStall,2,0)) && stock_fevt.hold==3);
    CHECK(refused(call(StockFevtCallEnd,StockFevtTpr,0)) && refused(call(StockFevtCallEnd,StockFevtStep,11)));
    CHECK(!serial[0] && stock_fevt.part==StockFevtStep);
    CHECK(advanced(call(StockFevtCallEnd,StockFevtStep,0)) && !stock_fevt.part);
    CHECK(refused(call(StockFevtCallEnd,StockFevtStep,0)));
    /* a call that is not at CPL 0 in 64-bit mode ends the board like any other */
    FIELD(UINT8,0x4cb)=3;
    CHECK(stock_cpu_insn_gate(vmcb,0x81)!=0);
    return 0;
}

static int check_hold(void)
{
    reset();
    CHECK(!run(SoftInt,0x81,0,2,0,0) && !stock_fevt.completing);        /* outside a part */
    CHECK(advanced(call(StockFevtCallBegin,StockFevtInject,0)) && advanced(call(StockFevtCallStall,1,0)));
    CHECK(!run(0,0x400,SoftInt,2,0,0));              /* no event yet; this exit cuts one */
    CHECK(!run(0,0x81,0,2,0,0) && stock_fevt.hold==1); /* the entry that repeats it is event 0 */
    CHECK(!run(0,0x81,0,2,0,0) && stock_fevt.hold==1); /* no event */
    CHECK(run(SoftInt,0x81,0,2,0,0) && !stock_fevt.hold); /* event 1 */
    CHECK(!run(SoftInt,0x81,0,2,0,0));               /* asked once */
    CHECK(advanced(call(StockFevtCallStall,5,0)) && advanced(call(StockFevtCallEnd,StockFevtInject,0)));
    CHECK(advanced(call(StockFevtCallBegin,StockFevtStep,0)) && !stock_fevt.hold); /* a request ends with its part */
    return 0;
}

static int check_met(void)
{
    static const struct { UINT32 part; UINT64 event, flags; UINT32 shadow, tpr, met; } cases[]={
        { StockFevtLoop,0,0x202,0,0,1 },
        { StockFevtInject,0,0x202,0,0,0 }, { StockFevtInject,SoftInt,0x202,0,0,0 }, /* the guest may have run on */
        { StockFevtStep,0,0x202,0,0,0 }, { StockFevtStep,0,0x302,0,0,1 }, { StockFevtStep,0x80000306,0x2,0,0,0 },
        { StockFevtShadow,0,0x202,0,0,0 }, { StockFevtShadow,0,0x2,0,0,1 }, { StockFevtShadow,0,0x202,1,0,1 },
        { StockFevtTpr,0,0x202,0,3,0 }, { StockFevtTpr,0,0x202,0,4,1 }, { StockFevtTpr,0,0x202,0,15,1 },
    };
    for (unsigned i=0;i<sizeof cases/sizeof *cases;++i) {
        reset();
        CHECK(advanced(call(StockFevtCallBegin,cases[i].part,0)));
        run(cases[i].event,0x7b,0,cases[i].flags,cases[i].shadow,cases[i].tpr);
        CHECK(!stock_fevt.forced && !stock_fevt.met);                    /* only an exit 60h counts */
        run(cases[i].event,0x60,0,cases[i].flags,cases[i].shadow,cases[i].tpr);
        if (stock_fevt.forced!=1 || stock_fevt.met!=cases[i].met || stock_fevt.shadows!=cases[i].shadow) {
            fprintf(stderr,"case %u\n",i);
            CHECK(!"met");
        }
    }
    for (UINT32 part=StockFevtInject;part<=StockFevtStep;++part) {
        /* cut by the forced exit; the entry that repeats the event may run on */
        reset();
        CHECK(advanced(call(StockFevtCallBegin,part,0)));
        run(SoftInt,0x60,0x80000306,2,0,0);
        CHECK(stock_fevt.cuts==1 && stock_fevt.met==1);
        run(0,0x60,0,2,0,0);
        CHECK(stock_fevt.cuts==1 && stock_fevt.met==1 && stock_fevt.forced==2);
        /* held back: only when the vector was requested, and only this entry */
        for (vector_requested=0;vector_requested<2;++vector_requested) {
            reset();
            CHECK(advanced(call(StockFevtCallBegin,part,0)) && advanced(call(StockFevtCallStall,0,0)));
            CHECK(run(SoftInt,0x60,0,2,0,0));
            CHECK(stock_fevt.met==(UINT64)vector_requested && stock_fevt.held==(UINT64)vector_requested);
            run(SoftInt,0x60,0,2,0,0);
            CHECK(stock_fevt.met==(UINT64)vector_requested && stock_fevt.forced==2);
        }
        vector_requested=0;
    }
    return 0;
}

static int check_lines(void)
{
    reset();
    CHECK(advanced(call(StockFevtCallBegin,StockFevtLoop,0)));
    run(0,0x60,0,0x202,0,0);
    stock_fevt.held=2;
    CHECK(advanced(call(StockFevtCallEnd,StockFevtLoop,0)));
    CHECK(!strcmp(serial,"HV:FEVT:LOOP:PASS:ARMS=0000000000000011:TICKS=0000000000000012:EVENTS=0000000000000013"
        ":FORCED=0000000000000001:MET=0000000000000001:HELD=0000000000000002:CUT=0000000000000000:SH=0000000000000000\r\n"));
    serial[0]=0;
    CHECK(advanced(call(StockFevtCallBegin,StockFevtTpr,0)));
    run(0,0x60,0,0x202,0,0);                                             /* forced, but not under a raised TPR */
    CHECK(advanced(call(StockFevtCallEnd,StockFevtTpr,0)));
    CHECK(strstr(serial,"HV:FEVT:TPR:NOTSHOWN:") && strstr(serial,":FORCED=0000000000000001:MET=0000000000000000:"));
    CHECK(!strstr(serial,":FOUND="));
    static const char *const part[]={ "LOOP","INJECT","STEP","SHADOW","TPR" };
    static const char *const why[]={ "LOST","EXTRA","INSIDE","EARLY","EVENT","RIP","RSP","ERROR","CR2","DR6" };
    for (UINT64 reason=1;reason<=10;++reason) {
        const UINT64 n=(reason-1)%5+1;
        char head[64];
        serial[0]=0;
        CHECK(advanced(call(StockFevtCallBegin,n,0)) && advanced(call(StockFevtCallEnd,n,reason)));
        snprintf(head,sizeof head,"HV:FEVT:%s:FAIL:%s:ARMS=",part[n-1],why[reason-1]);
        CHECK(!strncmp(serial,head,strlen(head)));
        CHECK(strstr(serial,":SH=0000000000000000:FOUND=0000000000000014:WANT=0000000000000015\r\n"));
    }
    serial[0]=0;
    StockExitResult r=call(StockFevtCallDone,0,0), want=stock_exit_terminal("FEXIT EVENTS COMPLETE",0);
    CHECK(!memcmp(&r,&want,sizeof r));
    CHECK(!strcmp(serial,"HV:FEVT:DONE:FAIL=000000000000000A:NOTSHOWN=0000000000000001\r\n"));
    serial[0]=0;
    r=call(StockFevtCallTrap,0x77,0); want=stock_exit_terminal("FEXIT EVENTS TRAP",0);
    CHECK(!memcmp(&r,&want,sizeof r) && !strcmp(serial,"HV:FEVT:TRAP:FRAME=0000000000000077\r\n"));
    return 0;
}

#if HV_FORCED_EXIT
static struct { UINT64 clock; UINT32 irr; unsigned reads, set_at; unsigned offset; int still; } host;
static uint32_t host_read(void *c, unsigned offset)
{
    (void)c;
    host.offset=offset;
    if (++host.reads==host.set_at) host.irr|=1u<<(StockFexitTimerVector&31);
    return host.irr;
}
static uint64_t host_clock(void *c) { (void)c; return host.still ? host.clock : (host.clock+=10); }
static const StockFexitOps host_ops={ .read=host_read, .clock=host_clock };

static int check_wait(void)
{
    StockFexit f={0};
    f.ops=&host_ops;
    memset(&host,0,sizeof host);
    CHECK(!stock_fevt_hold(&f,1000) && !host.reads);                     /* nothing armed */
    f.armed=1000000;
    host.clock=1000; host.set_at=5;
    CHECK(stock_fevt_hold(&f,1000)==1 && host.reads==5 && host.offset==0x270);
    /* other vectors of the same register are not the timer */
    memset(&host,0,sizeof host); host.clock=1000; host.irr=~(1u<<(StockFexitTimerVector&31)); host.still=1;
    CHECK(!stock_fevt_hold(&f,1000) && host.reads==STOCK_FEVT_HOLD_POLLS); /* a clock that stands still */
    memset(&host,0,sizeof host);
    host.clock=1000+10000+STOCK_FEVT_HOLD_UNITS-15;                      /* the bound is behind the deadline */
    CHECK(!stock_fevt_hold(&f,1000) && host.reads==2);
    return 0;
}
#endif

#if HV_FEXIT_EVENTS == 2
static int check_defects(void)
{
    static StockXapic apic;
    uint32_t *const irr=&apic.irr[StockFevtTimerVector>>5];
    const uint32_t bit=1u<<(StockFevtTimerVector&31);
    reset(); memset(&apic,0,sizeof apic);
    CHECK(advanced(call(StockFevtCallBegin,StockFevtLoop,0)));
    for (unsigned n=1;n<=6;++n) {
        *irr=bit; stock_fevt_sampled(&stock_fevt,vmcb,&apic);
        CHECK(!*irr==(n==4));
        *irr=0; stock_fevt_sampled(&stock_fevt,vmcb,&apic);              /* no edge: not counted */
    }
    reset();
    CHECK(advanced(call(StockFevtCallBegin,StockFevtInject,0)));
    for (unsigned n=1;n<=3;++n) {
        FIELD(UINT64,Rip)=0x5000;
        run(0,0x400,0x8000030e,2,0,0);                                   /* a cut #PF is not the case */
        CHECK(FIELD(UINT64,Rip)==0x5000 && FIELD(UINT64,0x88));
        run(0,0x400,SoftInt,2,0,0);
        CHECK(FIELD(UINT64,Rip)==(n==2 ? 0x5002u : 0x5000u) && !FIELD(UINT64,0x88)==(n==2));
    }
    reset();
    CHECK(advanced(call(StockFevtCallBegin,StockFevtStep,0)));
    for (unsigned n=1;n<=22;++n) {
        FIELD(UINT64,0xa8)=Trap;
        stock_fevt_enter(&stock_fevt,vmcb);
        CHECK(!FIELD(UINT64,0xa8)==(n==20));
        FIELD(UINT64,0xa8)=0x80000306; stock_fevt_enter(&stock_fevt,vmcb);
        CHECK(FIELD(UINT64,0xa8)==0x80000306);
    }
    reset(); memset(&apic,0,sizeof apic); *irr=bit;
    CHECK(advanced(call(StockFevtCallBegin,StockFevtShadow,0)));
    run(0,0x7b,0,2,0,0); stock_fevt_sampled(&stock_fevt,vmcb,&apic); CHECK(FIELD(UINT64,Flags)==2);
    run(0,0x60,0,0x202,0,0); stock_fevt_sampled(&stock_fevt,vmcb,&apic); CHECK(!stock_fevt.planted);
    run(0,0x60,0,2,0,0); stock_fevt_sampled(&stock_fevt,vmcb,&apic); CHECK(FIELD(UINT64,Flags)==0x202);
    run(0,0x60,0,2,0,0); stock_fevt_sampled(&stock_fevt,vmcb,&apic); CHECK(FIELD(UINT64,Flags)==2);
    reset();
    CHECK(advanced(call(StockFevtCallBegin,StockFevtTpr,0)));
    apic.tpr=0x40;
    run(0,0x7b,0,0x202,0,4); stock_fevt_sampled(&stock_fevt,vmcb,&apic); CHECK(apic.tpr==0x40);
    run(0,0x60,0,0x202,0,4); stock_fevt_sampled(&stock_fevt,vmcb,&apic); CHECK(!apic.tpr && *irr==bit);
    apic.tpr=0x40;
    run(0,0x60,0,0x202,0,4); stock_fevt_sampled(&stock_fevt,vmcb,&apic); CHECK(apic.tpr==0x40);
    return 0;
}
#endif

int main(void)
{
    if (check_commands() || check_hold() || check_met() || check_lines()) return 1;
#if HV_FORCED_EXIT
    if (check_wait()) return 1;
#endif
#if HV_FEXIT_EVENTS == 2
    if (check_defects()) return 1;
#endif
    puts("fexit fixture: PASS");
    return 0;
}
