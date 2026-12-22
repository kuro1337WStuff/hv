/* Host check of the TSC probe's judgements (firmware/stock_tsc_probe.h). The
 * firmware's functions run; the processor under them is scripted. One VMRUN
 * of the probe guest is modelled by what the VMCB asks for: with the RDTSC
 * intercept clear the guest reads host TSC + TSC_OFFSET, with it set the
 * instruction exits and gets the board's value.
 *
 * Built twice. /DHV_TSC_PROBE=1: every case of an honest processor passes, and
 * each judgement fails one step past its bound. /DHV_TSC_PROBE=2, the negative
 * image: the same honest processor yields the failure line of each kind.
 * The other processor's exchange runs on two host threads whose "TSC" is one
 * shared counter plus an offset per thread.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_TSC_PROBE=1 lab\tests\stock_tsc_probe_test.c */
#include <intrin.h>
#include <process.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef HV_TSC_PROBE
#define HV_TSC_PROBE 1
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

/* ---- the scripted processor ---- */
static volatile long long counter = 1000000;          /* one TSC all host threads read */
static __declspec(thread) long long thread_offset;    /* what this thread's processor adds */
static UINT64 scripted_rdtsc(void)
{
    return (UINT64)(_InterlockedExchangeAdd64(&counter,100)+100+thread_offset);
}
static struct { UINT32 top, power, extended; } leaves = { 0x80000021u, 1u<<8, 1u<<2 };
static void scripted_cpuid(int r[4], int leaf)
{
    r[0]=r[1]=r[2]=r[3]=0;
    if ((UINT32)leaf==0x80000000u) r[0]=(int)leaves.top;
    if ((UINT32)leaf==0x80000007u) r[3]=(int)leaves.power;
    if ((UINT32)leaf==0x80000021u) r[0]=(int)leaves.extended;
}
static volatile UINT64 poll_limit=UINT64_C(1)<<40;
#define STOCK_TSC_POLLS poll_limit
#define __rdtsc() scripted_rdtsc()
#define __cpuid(r,leaf) scripted_cpuid((r),(int)(leaf))
#include "../../firmware/stock_cpu_exit.h"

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
#include "../../firmware/stock_tsc_probe.h"

static _Alignas(4096) UINT8 page[Pages*EFI_PAGE_SIZE];
static UINT8 *const vmcb=page;
static UINT64 frame[14];
static StockMsrBank bank;

static int said(const char *text) { return strstr(serial,text)!=0; }
/** The value of `KEY=` in the latest line holding `line`. */
static UINT64 field(const char *line, const char *key)
{
    const char *at=0, *next=serial;
    while ((next=strstr(next,line))!=0) at=next++;
    if (!at) return ~0ull;
    const char *value=strstr(at,key);
    return value ? strtoull(value+strlen(key),0,16) : ~0ull;
}

/** A VMMCALL exit of the probe guest with `command` and arguments. */
static StockExitResult call(UINT64 command, UINT64 rcx, UINT64 rdx, UINT64 r8, UINT64 ref_now)
{
    FIELD(UINT64,ExitCode)=0x81;
    FIELD(UINT64,Rip)=0x1000; FIELD(UINT64,NextRip)=0x1003;
    FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT16,Cs+2)=0x29b; FIELD(UINT8,0x4cb)=0;
    FIELD(UINT64,Flags)=2; FIELD(UINT64,Dr7)=0x400;
    FIELD(UINT64,Rax)=command;
    *stock_cpu_gpr(vmcb,frame,1)=rcx; *stock_cpu_gpr(vmcb,frame,2)=rdx; *stock_cpu_gpr(vmcb,frame,8)=r8;
    return stock_tsc_probe_call(vmcb,frame,ref_now);
}

/** One VMRUN in which the guest reads the TSC once; returns what it read. */
static UINT64 measured_run(void)
{
    UINT64 value;
    stock_tsc_probe_enter(vmcb);
    if (FIELD(UINT32,Intercepts)&STOCK_TSC_INTERCEPT) { /* the board's answer at an RDTSC exit */
        value=25*1000;
        FIELD(UINT64,ExitCode)=0x6e;
        stock_tsc_probe_exit(vmcb);
        stock_tsc_probe_enter(vmcb);
    } else {
        value=scripted_rdtsc()+FIELD(UINT64,STOCK_TSC_VMCB_OFFSET);
    }
    FIELD(UINT64,ExitCode)=0x81;
    stock_tsc_probe_exit(vmcb);
    return value;
}

static int reset(void)
{
    memset(page,0,sizeof page); memset(&stock_tsc_probe,0,sizeof stock_tsc_probe); serial[0]=0;
    FIELD(UINT32,Intercepts)=STOCK_POLICY_VECTOR3;
    return 0;
}

static int check_policy_bit(void)
{
    CHECK(STOCK_POLICY_VECTOR3&STOCK_TSC_INTERCEPT);
    return 0;
}

/** The VMCB is changed for the VMRUN only, and only while a case runs. */
static int check_hooks(void)
{
    reset();
    stock_tsc_probe_enter(vmcb);
    CHECK(FIELD(UINT32,Intercepts)==STOCK_POLICY_VECTOR3 && !FIELD(UINT64,0x50) && !stock_tsc_probe.h0);
    stock_tsc_probe_exit(vmcb);
    CHECK(!stock_tsc_probe.exits && !stock_tsc_probe.h1);

    stock_tsc_probe_begin(&stock_tsc_probe,0,0);
    stock_tsc_probe.free_tsc=1; stock_tsc_probe.vmcb_offset=77;
    stock_tsc_probe_enter(vmcb);
    CHECK(FIELD(UINT32,Intercepts)==(STOCK_POLICY_VECTOR3&~STOCK_TSC_INTERCEPT) && FIELD(UINT64,0x50)==77);
    const UINT64 h0=stock_tsc_probe.h0;
    CHECK(h0);
    FIELD(UINT64,ExitCode)=0x400;
    stock_tsc_probe_exit(vmcb);
    CHECK(FIELD(UINT32,Intercepts)==STOCK_POLICY_VECTOR3 && !FIELD(UINT64,0x50));
    CHECK(stock_tsc_probe.exits==1 && !stock_tsc_probe.rdtsc_exits && stock_tsc_probe.h1>h0);
    stock_tsc_probe_enter(vmcb); /* a second VMRUN of the case keeps the first reading */
    FIELD(UINT64,ExitCode)=0x6e;
    stock_tsc_probe_exit(vmcb);
    CHECK(stock_tsc_probe.h0==h0 && stock_tsc_probe.exits==2 && stock_tsc_probe.rdtsc_exits==1);

    stock_tsc_probe.free_tsc=0;
    stock_tsc_probe_enter(vmcb);
    CHECK(FIELD(UINT32,Intercepts)==STOCK_POLICY_VECTOR3); /* a trapped case keeps the intercept */
    return 0;
}

/** The value judgement at its bounds, also where the offset wraps it. */
static int check_value_bounds(void)
{
    static const struct { UINT64 offset, h0, h1, value; int inside; } rows[]={
        {0,500,900,500,1}, {0,500,900,900,1}, {0,500,900,499,0}, {0,500,900,901,0},
        {1000,500,900,1500,1}, {1000,500,900,1900,1}, {1000,500,900,1499,0}, {1000,500,900,1901,0},
        {0-UINT64_C(700),500,900,UINT64_MAX-199,1},  /* 500 - 700 wraps */
        {0-UINT64_C(700),500,900,200,1}, {0-UINT64_C(700),500,900,201,0},
        {0-UINT64_C(700),500,900,UINT64_MAX-200,0},
        {UINT64_C(1)<<48,1000,999,12345,0} };       /* the host's counter went back: no value passes */
    for (unsigned i=0;i<sizeof rows/sizeof rows[0];++i) {
        reset();
        stock_tsc_probe.offset=rows[i].offset; stock_tsc_probe.h0=rows[i].h0; stock_tsc_probe.h1=rows[i].h1;
        stock_tsc_report_read(&stock_tsc_probe,rows[i].value,3);
        CHECK(said(rows[i].inside ? "HV:TSCP:OFFSET:PASS:" : "HV:TSCP:OFFSET:FAIL:"));
        CHECK(said("HV:TSCP:NOEXIT:PASS:") && stock_tsc_probe.failed==(rows[i].inside?0u:1u));
    }
    reset();
    stock_tsc_probe.h1=10; stock_tsc_probe.rdtsc_exits=2;
    stock_tsc_report_read(&stock_tsc_probe,5,3);
    CHECK(said("HV:TSCP:NOEXIT:FAIL:CASE=0000000000000000:RDTSCEXITS=0000000000000002") && stock_tsc_probe.failed==1);
    return 0;
}

static int check_read_cases(void)
{
    reset();
    for (UINT64 which=0;which<StockTscCases;++which) {
        CHECK(call(StockTscCallRead,which,0,0,0).outcome==StockOutcomeAdvance);
        const UINT64 value=measured_run();
        CHECK(call(StockTscCallReadDone,0,value,7,0).outcome==StockOutcomeAdvance);
        CHECK(!stock_tsc_probe.active && FIELD(UINT32,Intercepts)==STOCK_POLICY_VECTOR3 && !FIELD(UINT64,0x50));
        CHECK(field("HV:TSCP:OFFSET:","PAIR=")==7);
#if HV_TSC_PROBE == 1
        CHECK(field("HV:TSCP:OFFSET:PASS:","CASE=")==which);
        CHECK(field("HV:TSCP:NOEXIT:PASS:","RDTSCEXITS=")==0);
        CHECK(field("HV:TSCP:OFFSET:","G=")==value);
        /* the three offsets are what they are said to be */
        const UINT64 o=field("HV:TSCP:OFFSET:","O=");
        CHECK(which==0 ? !o : which==1 ? o==STOCK_TSC_PLUS : value<100000);
#else
        CHECK(field("HV:TSCP:OFFSET:FAIL:","CASE=")==which);
        CHECK(which==0 ? said("HV:TSCP:NOEXIT:FAIL:CASE=0000000000000000")
                       : field("HV:TSCP:NOEXIT:PASS:","CASE=")==which);
#endif
    }
    CHECK(said("HV:TSCP:CPU0:INV=0000000000000001:LFS=0000000000000001"));
    CHECK(strstr(strstr(serial,"HV:TSCP:CPU0:")+1,"HV:TSCP:CPU0:")==0); /* once */
    CHECK(stock_tsc_probe.failed==(HV_TSC_PROBE==1 ? 0u : 4u));
    CHECK(said("HV:TSCP:OFFSET:PASS:")==(HV_TSC_PROBE==1));
    /* the two bits of the line, told apart */
    reset(); leaves.extended=0;
    CHECK(call(StockTscCallRead,0,0,0,0).outcome==StockOutcomeAdvance);
    CHECK(said("HV:TSCP:CPU0:INV=0000000000000001:LFS=0000000000000000"));
    reset(); leaves.extended=1u<<2; leaves.power=0;
    CHECK(call(StockTscCallRead,0,0,0,0).outcome==StockOutcomeAdvance);
    CHECK(said("HV:TSCP:CPU0:INV=0000000000000000:LFS=0000000000000001"));
    leaves.power=1u<<8;
    return 0;
}

static int check_timer_cases(void)
{
    reset();
    for (UINT64 which=0;which<StockTscCases;++which) {
        CHECK(call(StockTscCallTimer,which,0,0,1000).outcome==StockOutcomeAdvance);
        const UINT64 turns=*stock_cpu_gpr(vmcb,frame,2), count=*stock_cpu_gpr(vmcb,frame,8),
                     lvt=*stock_cpu_gpr(vmcb,frame,9);
        CHECK(turns==stock_tsc_turns((UINT32)which) && count==STOCK_TSC_TIMER_COUNT);
        CHECK(lvt==(HV_TSC_PROBE==1 ? STOCK_TSC_VECTOR : STOCK_TSC_VECTOR|0x10000u));
        stock_tsc_probe_enter(vmcb);
        CHECK(!(FIELD(UINT32,Intercepts)&STOCK_TSC_INTERCEPT)==(which==StockTscTimerFree) && !FIELD(UINT64,0x50));
        FIELD(UINT64,ExitCode)=which==StockTscTimerTrapped ? 0x6e : 0x81;
        stock_tsc_probe_exit(vmcb);
        /* a masked timer never runs the handler; an honest one only where the board sampled it */
        const int ran=HV_TSC_PROBE==1 && which==StockTscTimerTrapped;
        CHECK(call(StockTscCallTimerDone,(UINT64)ran,ran ? turns-40 : 0,0,1000+500000).outcome==StockOutcomeAdvance);
    }
    CHECK(said("HV:TSCP:TIMER:NOEXIT:RESULT:RAN=0000000000000000:TURNS=0000000040000000:BOUND=0000000040000000:"
               "PERIOD=0000000000002710:LOOP=000000000007A120:"));
    CHECK(said("HV:TSCP:TIMER:FREE:RESULT:RAN=0000000000000000:") && !said(":SHORT"));
#if HV_TSC_PROBE == 1
    CHECK(said("HV:TSCP:TIMER:TRAPPED:PASS:RAN=0000000000000001:TURNS=0000000000000028:"));
    CHECK(!stock_tsc_probe.failed);
#else
    CHECK(said("HV:TSCP:TIMER:TRAPPED:FAIL:RAN=0000000000000000:") && !said("TIMER:TRAPPED:PASS"));
    CHECK(stock_tsc_probe.failed==1);
#endif
    /* the trapped loop is the one with an expected outcome: without the interrupt it fails */
    { const UINT32 before=stock_tsc_probe.failed;
      CHECK(call(StockTscCallTimer,StockTscTimerTrapped,0,0,0).outcome==StockOutcomeAdvance);
      CHECK(call(StockTscCallTimerDone,0,0,0,500000).outcome==StockOutcomeAdvance);
      CHECK(stock_tsc_probe.failed==before+1); }
    /* a loop that ran out before ten periods shows nothing */
    for (UINT64 loop=99999;loop<=100000;++loop) {
        serial[0]=0;
        CHECK(call(StockTscCallTimer,StockTscTimerNoExit,0,0,0).outcome==StockOutcomeAdvance);
        CHECK(call(StockTscCallTimerDone,0,0,0,loop).outcome==StockOutcomeAdvance);
        CHECK(said(":SHORT")==(loop==99999));
    }
    serial[0]=0; /* an interrupt that came, however early, is not short */
    CHECK(call(StockTscCallTimer,StockTscTimerFree,0,0,0).outcome==StockOutcomeAdvance);
    CHECK(call(StockTscCallTimerDone,1,5,0,3).outcome==StockOutcomeAdvance);
    CHECK(said("RAN=0000000000000001:") && !said(":SHORT"));
    return 0;
}

static int check_other_calls(void)
{
    reset();
    stock_tsc_probe.failed=3; stock_tsc_probe.peers=2;
    StockExitResult r=call(StockTscCallDone,0,0,0,0);
    CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"TSC PROBE COMPLETE"));
    CHECK(said("HV:TSCP:DONE:FAIL=0000000000000003:PEERS=0000000000000002"));
    r=call(StockTscCallTrap,0x1234,0,0,0);
    CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"TSC PROBE TRAP"));
    CHECK(said("HV:TSCP:TRAP:FRAME=0000000000001234"));
    /* no command: the board's answer to VMMCALL, an injected #UD, and no case starts */
    static const struct { UINT64 command, rcx; } none[]={
        {0,0}, {StockTscCallTrap+1,0}, {StockTscCallRead,StockTscCases}, {StockTscCallTimer,StockTscCases},
        {StockTscCallReadDone,0}, {StockTscCallTimerDone,0} };
    for (unsigned i=0;i<sizeof none/sizeof none[0];++i) {
        serial[0]=0;
        r=call(none[i].command,none[i].rcx,0,0,0);
        CHECK(r.outcome==StockOutcomeInject && !stock_tsc_probe.active && !serial[0]);
    }
    FIELD(UINT64,Rax)=StockTscCallDone; /* and CPL 3 may not call */
    FIELD(UINT8,0x4cb)=3;
    CHECK(stock_tsc_probe_call(vmcb,frame,0).outcome==StockOutcomeTerminal);
    return 0;
}

static int check_facts(void)
{
    CHECK(stock_tsc_facts()==3);
    leaves.power=~(1u<<8); CHECK(stock_tsc_facts()==2); leaves.power=1u<<8;
    leaves.extended=~(1u<<2); CHECK(stock_tsc_facts()==1); leaves.extended=1u<<2;
    leaves.top=0x80000020u; CHECK(stock_tsc_facts()==1);
    leaves.top=0x80000006u; CHECK(stock_tsc_facts()==0);
    leaves.top=0x80000021u;
    return 0;
}

static int check_bounds_of_difference(void)
{
    StockTscSkew s;
    stock_tsc_skew_cold(&s);
    stock_tsc_skew_add(&s,1000,1040,1100); /* -60 <= d <= 40 */
    CHECK(s.lo==-60 && s.hi==40 && s.width==100 && s.rounds==1 && !s.back);
    stock_tsc_skew_add(&s,2000,2090,2100); /* -10 <= d <= 90: the intersection is -10..40 */
    CHECK(s.lo==-10 && s.hi==40 && s.width==100 && s.rounds==2 && !s.back);
    stock_tsc_skew_add(&s,2500,2540,2600); /* a wider round, -60..40, narrows nothing */
    CHECK(s.lo==-10 && s.hi==40 && s.width==100 && s.rounds==3 && !s.back);
    stock_tsc_skew_add(&s,3000,3005,3010); /* a narrower round */
    CHECK(s.lo==-5 && s.hi==5 && s.width==10 && !s.back);
    stock_tsc_skew_add(&s,4000,3999,4100); /* handed forward 4000, read 3999 */
    CHECK(s.back==1 && s.hi==-1);
    stock_tsc_skew_add(&s,5000,5101,5100); /* handed back 5101, read 5100 */
    CHECK(s.back==2 && s.lo==1);
    stock_tsc_skew_cold(&s);
    stock_tsc_skew_add(&s,100,100,100); /* equal values are not backwards */
    CHECK(!s.back && !s.lo && !s.hi);
    return 0;
}

typedef struct { StockTscBox box; long long offset; } Peer;
static unsigned __stdcall respond(void *argument)
{
    Peer *peer=argument;
    thread_offset=peer->offset;
    stock_tsc_probe_respond(&peer->box);
    return 0;
}
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void *handle, unsigned long ms);
__declspec(dllimport) int __stdcall CloseHandle(void *handle);

static int exchange(long long offset, StockTscSkew *s, UINT32 *facts)
{
    static Peer peer;
    memset((void *)&peer,0,sizeof peer);
    peer.offset=offset;
    const uintptr_t thread=_beginthreadex(0,0,respond,&peer,0,0);
    if (!thread) return 1;
    stock_tsc_probe_measure(&peer.box,s);
    WaitForSingleObject((void *)thread,0xffffffffu);
    CloseHandle((void *)thread);
    *facts=peer.box.facts;
    return 0;
}

static int check_processors(void)
{
    const long long wrong=HV_TSC_PROBE==2 ? (long long)STOCK_TSC_WRONG : 0;
    StockTscSkew s;
    UINT32 facts;
    reset();
    CHECK(!exchange(0,&s,&facts));
    CHECK(s.rounds==StockTscRounds && facts==(StockTscFactsRead|3));
    stock_tsc_probe_peer(1,9,facts,&s);
#if HV_TSC_PROBE == 1
    CHECK(!s.back && s.lo<=0 && s.hi>=0);
    CHECK(said("HV:TSCP:SMP:AGREE:CPU=0000000000000001:APIC=0000000000000009:INV=0000000000000001:"));
    CHECK(!stock_tsc_probe.failed && stock_tsc_probe.peers==1);
    static const long long apart[]={ 100000000, -100000000 };
    for (unsigned i=0;i<2;++i) {
        serial[0]=0;
        CHECK(!exchange(apart[i],&s,&facts));
        stock_tsc_probe_peer(2,3,facts,&s);
        CHECK(s.back==StockTscRounds && s.lo<=apart[i] && s.hi>=apart[i]);
        CHECK(said("HV:TSCP:SMP:DISAGREE:CPU=0000000000000002:") && stock_tsc_probe.failed==1+i);
        CHECK(stock_tsc_probe.peers==2+i); /* a processor that disagrees was measured: PEERS counts it */
    }
#else
    /* the other processor adds 2^40 in the negative image */
    CHECK(s.back==StockTscRounds && s.lo<=wrong && s.hi>=wrong);
    CHECK(said("HV:TSCP:SMP:DISAGREE:CPU=0000000000000001:") && stock_tsc_probe.failed==1);
    CHECK(stock_tsc_probe.peers==1); /* a processor that disagrees was measured: PEERS counts it */
#endif
    (void)wrong;

    /* nobody answers: the line says so and the rounds are short */
    static StockTscBox silent, unasked;
    reset();
    poll_limit=1000;
    stock_tsc_probe_measure(&silent,&s);
    CHECK(!s.rounds);
    stock_tsc_probe_peer(1,9,silent.facts,&s);
    CHECK(said("HV:TSCP:SMP:NOANSWER:CPU=") && stock_tsc_probe.failed==1 && !stock_tsc_probe.peers);
    CHECK(!said(":INV=") && !said(":LFS=")); /* never read, so not printed as 0 */
    stock_tsc_probe_respond(&unasked); /* and a responder nobody asks returns */
    CHECK(!unasked.turn);
    poll_limit=UINT64_C(1)<<40;
    return 0;
}

int main(void)
{
    if (check_policy_bit() || check_hooks() || check_value_bounds() || check_read_cases() ||
        check_timer_cases() || check_other_calls() || check_facts() || check_bounds_of_difference() ||
        check_processors()) return 1;
    printf("stock tsc probe %s: PASS\n",HV_TSC_PROBE==1 ? "image" : "negative image");
    return 0;
}
