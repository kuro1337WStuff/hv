/* Host check of the debug register probe (firmware/stock_dr_probe.h). The
 * firmware's functions run; the debug registers under them are an array.
 *
 * Checked: the VMCB is changed for the VMRUNs of a case only and is the
 * board's again behind every exit, with the guest's DR7 kept aside; which
 * intercepts each kind of case clears; every name an answer can get, the
 * unexpected ones too; the order of the commands; that the board's own
 * DR0-DR3 are back at both ends of the run.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_DR_PROBE=1 lab\tests\stock_dr_probe_test.c */
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef HV_DR_PROBE
#define HV_DR_PROBE 1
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

static UINT64 debug_register[4];
#define __readdr(index) debug_register[index]
#define __writedr(index,value) ((void)(debug_register[index]=(value)))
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
#include "../../firmware/stock_dr_probe.h"

static _Alignas(4096) UINT8 page[Pages*EFI_PAGE_SIZE];
static UINT8 *const vmcb=page;
static UINT64 frame[14];

enum { Db=1u<<1, Rf=0x10000 };
static const UINT64 host[4]={0x1111,0x2222,0x3333,0x4444};

static int said(const char *text) { return strstr(serial,text)!=0; }
static unsigned lines(const char *text)
{
    unsigned n=0;
    for (const char *at=serial; (at=strstr(at,text))!=0; ++at) ++n;
    return n;
}

static void reset(void)
{
    memset(page,0,sizeof page); memset(&stock_dr_probe,0,sizeof stock_dr_probe); memset(frame,0,sizeof frame); serial[0]=0;
    memcpy(debug_register,host,sizeof host);
    FIELD(UINT32,4)=STOCK_POLICY_VECTOR1; FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2;
    FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT16,Cs+2)=0x29b;
    FIELD(UINT64,Flags)=2; FIELD(UINT64,Dr7)=0x400; FIELD(UINT64,Dr6)=0xffff0ff0u;
}
/** The control area is the board's and its gates see no breakpoint. */
static int board_state(void)
{
    return FIELD(UINT32,4)==STOCK_POLICY_VECTOR1 && FIELD(UINT32,Exceptions)==STOCK_POLICY_VECTOR2 && FIELD(UINT64,Dr7)==0x400;
}

/** One VMRUN that ends in `code`; the guest has left `dr7` and `rflags`. */
static int vmrun(UINT64 code, UINT64 rip, UINT64 dr7, UINT64 rflags)
{
    stock_dr_probe_enter(vmcb);
    FIELD(UINT64,ExitCode)=code; FIELD(UINT64,Rip)=rip; FIELD(UINT64,NextRip)=rip+(code==0x81?3:2);
    if (stock_dr_probe.open) FIELD(UINT64,Dr7)=dr7;
    FIELD(UINT64,Flags)=rflags;
    stock_dr_probe_exit(vmcb);
    return board_state();
}
static StockExitResult call(UINT64 command, UINT64 rcx, UINT64 rdx, UINT64 r8, UINT64 r9)
{
    if (!vmrun(0x81,0x1000,0x400,2)) return stock_exit_terminal("VMCB NOT PUT BACK",0);
    FIELD(UINT64,Rax)=command;
    *stock_cpu_gpr(vmcb,frame,1)=rcx; *stock_cpu_gpr(vmcb,frame,2)=rdx;
    *stock_cpu_gpr(vmcb,frame,8)=r8; *stock_cpu_gpr(vmcb,frame,9)=r9;
    return stock_dr_probe_call(vmcb,frame);
}
#define ADVANCES(r) ((r).outcome==StockOutcomeAdvance)

static int check_vmcb(void)
{
    reset();
    CHECK(STOCK_POLICY_VECTOR1 && (STOCK_POLICY_VECTOR2&Db));
    stock_dr_probe_enter(vmcb);
    CHECK(board_state());               /* no case: nothing changes */
    stock_dr_probe_exit(vmcb);
    CHECK(board_state() && !stock_dr_probe.exits);

    CHECK(ADVANCES(call(StockDrpCallCase,0,7,0,0)) && *stock_cpu_gpr(vmcb,frame,2)==7);
    CHECK(vmrun(0x72,0x2000,0x401,2));  /* the guest armed it; the board does not see that */
    stock_dr_probe_enter(vmcb);
    CHECK(!FIELD(UINT32,4) && FIELD(UINT32,Exceptions)==STOCK_POLICY_VECTOR2 && FIELD(UINT64,Dr7)==0x401);
    stock_dr_probe_exit(vmcb);
    CHECK(board_state());
    /* The board drops the #DB intercept for the entry that injects one. */
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2&~(UINT32)Db;
    stock_dr_probe_enter(vmcb);
    FIELD(UINT64,ExitCode)=0x72;
    stock_dr_probe_exit(vmcb);
    CHECK(FIELD(UINT32,Exceptions)==(STOCK_POLICY_VECTOR2&~(UINT32)Db));
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2;
    CHECK(ADVANCES(call(StockDrpCallEnd,0,0,0,0)) && !stock_dr_probe.active);

    CHECK(ADVANCES(call(StockDrpCallCase,StockDrpNative|3,0,0,0)));
    stock_dr_probe_enter(vmcb);
    CHECK(!FIELD(UINT32,4) && FIELD(UINT32,Exceptions)==(STOCK_POLICY_VECTOR2&~(UINT32)Db));
    stock_dr_probe_exit(vmcb);
    CHECK(board_state());
    return 0;
}

/** Runs a KEEP case whose guest reads `d`; the board's exit is in between. */
static int keep(unsigned n, const UINT64 d[4], UINT64 dr7)
{
    CHECK(ADVANCES(call(StockDrpCallCase,StockDrpKeep|n,0,0,0)) && *stock_cpu_gpr(vmcb,frame,2)==dr7);
    CHECK(vmrun(0x72,0x2000,dr7,2));
    CHECK(ADVANCES(call(StockDrpCallKeep,d[0],d[1],d[2],d[3])));
    return 0;
}

static int check_keep(void)
{
    const UINT64 guest[4]={STOCK_DRP_GUEST(0),STOCK_DRP_GUEST(1),STOCK_DRP_GUEST(2),STOCK_DRP_GUEST(3)};
    const UINT64 board[4]={STOCK_DRP_BOARD(0),STOCK_DRP_BOARD(1),STOCK_DRP_BOARD(2),STOCK_DRP_BOARD(3)};
    const UINT64 zero[4]={0,0,0,0}, mixed[4]={STOCK_DRP_GUEST(0),STOCK_DRP_GUEST(1),STOCK_DRP_GUEST(2),0};
    reset();
    if (keep(0,zero,0x400)) return 1;
    CHECK(said("HV:DRP:HOST:D0=0000000000001111:D1=0000000000002222:D2=0000000000003333:D3=0000000000004444\r\n"));
    CHECK(said("HV:DRP:BEGIN=CONTROL\r\n") && said("HV:DRP:KEEP=CONTROL:GUEST=ZERO:D0=0000000000000000:"));
    if (keep(1,guest,0x400)) return 1;
    CHECK(said("HV:DRP:KEEP=PLAIN:GUEST=KEPT:D0=00002A0000001000:") && !said(":SEEN="));
    if (keep(2,host,0x455)) return 1;
    CHECK(said("HV:DRP:KEEP=PLAIN-ARMED:GUEST=HOST:"));
    CHECK(!memcmp(debug_register,host,sizeof host)); /* nothing so far has written them */
    memcpy(debug_register,guest,sizeof guest);
    if (keep(3,mixed,0x400)) return 1;
    CHECK(said("HV:DRP:KEEP=BOARD-READS:GUEST=OTHER:") && said(":SEEN=KEPT:D0=00002A0000001000:"));
    memcpy(debug_register,host,sizeof host);
    if (keep(4,guest,0x455)) return 1;
    CHECK(said("HV:DRP:KEEP=BOARD-READS-ARMED:GUEST=KEPT:") && said(":SEEN=HOST:"));
    if (keep(5,board,0x400)) return 1;
    CHECK(said("HV:DRP:KEEP=BOARD-WRITES:GUEST=BOARD:D0=00002B0000001000:") && !memcmp(debug_register,board,sizeof board));
    if (keep(6,guest,0x455)) return 1;
    CHECK(said("HV:DRP:KEEP=BOARD-WRITES-ARMED:GUEST=KEPT:"));
    CHECK(lines("HV:DRP:HOST")==1 && stock_dr_probe.cases==7);
    /* CONTROL leaves the intercepts alone */
    CHECK(ADVANCES(call(StockDrpCallCase,StockDrpKeep,0,0,0)));
    stock_dr_probe_enter(vmcb);
    CHECK(board_state());
    stock_dr_probe_exit(vmcb);
    CHECK(ADVANCES(call(StockDrpCallKeep,0,0,0,0)));
    const StockExitResult r=call(StockDrpCallDone,0,0,0,0);
    CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"DR PROBE COMPLETE"));
    CHECK(said("HV:DRP:DONE:CASES=0000000000000008\r\n") && !memcmp(debug_register,host,sizeof host));
    return 0;
}

static int check_breaks(void)
{
    static const char *const names[]={"INSN","INSN-EXIT","INSN-PAGE","DATA-W","DATA-R","IO","SS-NOP","SS-EXIT","INT-STACK","GD"};
    static const struct { UINT64 count, rip, pushed, saved; UINT64 code; const char *want; } answers[]={
        {0,0,0,2,0x81,":HITS=NONE:RIP=NONE:RFPUSHED=NONE:RFEXIT=NONE:COUNT=0000000000000000:WANT=0000000000005000:"},
        {1,0x5000,2,Rf|2,0x72,":HITS=ONCE:RIP=WANT:RFPUSHED=CLEAR:RFEXIT=SET:"},
        {2,0x5000,Rf|2,2,0x400,":HITS=TWICE:RIP=WANT:RFPUSHED=SET:RFEXIT=CLEAR:"},
        {4,0x5002,2,Rf|2,0x41,":HITS=MORE:RIP=ELSEWHERE:RFPUSHED=CLEAR:RFEXIT=NONE:"}};
    char want[200];
    for (unsigned k=0;k<sizeof answers/sizeof answers[0];++k) for (unsigned n=0;n<10;++n) for (unsigned native=0;native<2;++native) {
        const char *how=native?"NATIVE":"INTERCEPTED";
        reset();
        CHECK(ADVANCES(call(StockDrpCallCase,n|(native?StockDrpNative:0),0,0,0)));
        snprintf(want,sizeof want,"HV:DRP:BEGIN=%s:%s\r\n",names[n],how); CHECK(said(want));
        CHECK(vmrun(answers[k].code,0x5000,0x401,answers[k].saved));
        for (UINT64 hit=1;hit<=answers[k].count;++hit)
            CHECK(ADVANCES(call(StockDrpCallHit,hit,hit==1?answers[k].rip:0x9999,hit==1?answers[k].pushed:0,0xffff0ff1u)));
        CHECK(lines("HV:DRP:HIT:N=")==answers[k].count);
        CHECK(ADVANCES(call(StockDrpCallEnd,answers[k].count,0x5000,0,0)));
        snprintf(want,sizeof want,"HV:DRP:CASE=%s:%s%s",names[n],how,answers[k].want); CHECK(said(want));
        CHECK(!stock_dr_probe.active && stock_dr_probe.cases==1);
    }
    /* Only the first eight exits are logged; all are counted. */
    reset();
    CHECK(ADVANCES(call(StockDrpCallCase,0,0,0,0)));
    for (unsigned n=0;n<12;++n) CHECK(vmrun(0x72,0x5000+n,0x401,n<8?2:Rf|2));
    CHECK(ADVANCES(call(StockDrpCallEnd,0,0x5000,0,0)));
    CHECK(lines("HV:DRP:EXIT:N=")==8 && said(":RFEXIT=CLEAR:") && said(":EXITS=000000000000000D\r\n"));
    CHECK(said("HV:DRP:EXIT:N=0000000000000001:CODE=0000000000000072:RFL=0000000000000002:DR6=00000000FFFF0FF0"
               ":DR7=0000000000000401:RIP=0000000000005001:EII=0000000000000000\r\n"));
    return 0;
}

/** What is no command, or comes at the wrong time, is the board's #UD. */
static int check_refusals(void)
{
    static const UINT64 words[]={10,StockDrpNative|10,StockDrpKeep|7,StockDrpKeep|StockDrpNative,0x400,UINT64_C(1)<<32};
#define UD(r) ((r).outcome==StockOutcomeInject && (r).vector==6)
    reset();
    CHECK(UD(call(0,0,0,0,0)) && UD(call(7,0,0,0,0)));
    CHECK(UD(call(StockDrpCallKeep,0,0,0,0)) && UD(call(StockDrpCallHit,1,0,0,0)) && UD(call(StockDrpCallEnd,0,0,0,0)));
    for (unsigned n=0;n<sizeof words/sizeof words[0];++n) CHECK(UD(call(StockDrpCallCase,words[n],0,0,0)));
    CHECK(!serial[0] && !stock_dr_probe.active);
    CHECK(ADVANCES(call(StockDrpCallCase,0,0,0,0)));
    CHECK(UD(call(StockDrpCallCase,1,0,0,0)) && UD(call(StockDrpCallKeep,0,0,0,0)));
    debug_register[0]=debug_register[3]=5;
    StockExitResult r=call(StockDrpCallTrap,0xabcd,0,0,0);
    CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"DR PROBE TRAP"));
    CHECK(said("HV:DRP:TRAP:FRAME=000000000000ABCD\r\n") && !memcmp(debug_register,host,sizeof host));
    /* The gate of the board's other instruction exits stands in front. */
    reset(); FIELD(UINT8,0x4cb)=3;
    r=call(StockDrpCallCase,0,0,0,0);
    CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"INSTRUCTION EXIT ABOVE CPL0"));
    return 0;
}

int main(void)
{
    if (check_vmcb() || check_keep() || check_breaks() || check_refusals()) return 1;
    puts("stock dr probe: PASS");
    return 0;
}
