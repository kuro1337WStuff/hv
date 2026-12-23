/* Host-only: dispatch and completion steps of the stock exit loop on an
 * authored VMCB. AMD APM vol. 2 (24593 r3.46) Appendix C, §15.7.1, §15.20.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_exit_dispatch_test.c */
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#ifdef _MSC_VER
#include <intrin.h>
#else
extern uint64_t __readmsr(unsigned);
#endif
#define EFI_PAGE_SIZE 4096
#define TRUE 1
#define FALSE 0
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef int BOOLEAN;
#include "../../firmware/stock_exit_dispatch.h"
static unsigned stock_inject_vec=0xffffffffu; /* the one vCPU's dropped exception intercept (StockVcpu.inject_vec) */

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
static _Alignas(4096) UINT8 page[EFI_PAGE_SIZE];
static UINT8 *const vmcb=page;
static UINT64 regs[14];
static StockEvents ev;   /* the vCPU's event state: the only writer of EVENTINJ */
static StockXapic apic;  /* software-disabled: no vector of its own joins an entry */
enum { Nrips=1u<<3 };

/* One stub per kind: records which kind's handler ran and how often. */
typedef struct { unsigned calls; int kind; } Seen;
#define STUB(k) static StockExitResult stub_##k(void *context, UINT8 *v, UINT64 f[14]) \
    { Seen *s=context; (void)v; (void)f; ++s->calls; s->kind=k; return stock_exit_advance(); }
STUB(1) STUB(2) STUB(3) STUB(4) STUB(5) STUB(6) STUB(7) STUB(8) STUB(9) STUB(10) STUB(11) STUB(12) STUB(13) STUB(14)
STUB(15) STUB(16) STUB(17) STUB(18) STUB(19) STUB(20) STUB(21) STUB(22) STUB(23) STUB(24) STUB(25) STUB(26) STUB(27)
STUB(28) STUB(29) STUB(30) STUB(31) STUB(32) STUB(33)
static const StockExitHandler stubs[StockExitKindCount]={0,stub_1,stub_2,stub_3,stub_4,stub_5,stub_6,stub_7,stub_8,
    stub_9,stub_10,stub_11,stub_12,stub_13,stub_14,stub_15,stub_16,stub_17,stub_18,stub_19,stub_20,stub_21,stub_22,
    stub_23,stub_24,stub_25,stub_26,stub_27,stub_28,stub_29,stub_30,stub_31,stub_32,stub_33};
_Static_assert(StockExitKindCount==34,"add a stub for the new kind");

static int unchanged_complete(UINT32 features, StockExitResult r, const char *want)
{
    UINT8 save[EFI_PAGE_SIZE]; unsigned vec=stock_inject_vec; StockEvents before=ev;
    memcpy(save,page,sizeof(save));
    const char *got=stock_exit_complete(vmcb,features,r,&ev,&apic,&stock_inject_vec);
    return got && !strcmp(got,want) && !memcmp(save,page,sizeof(save)) && stock_inject_vec==vec &&
           !memcmp(&before,&ev,sizeof(ev));
}

int main(void)
{
    UINT32 policy[6], all[6]={~0u,~0u,~0u,~0u,~0u,~0u};
    CHECK(stock_policy_vectors(0x15,policy));
    Seen seen={0,-1};
    StockExitResult r;
    FIELD(UINT64,Cr0)=0x80000033u; /* protected mode: exceptions have their error codes */
    stock_event_init(&ev,Nrips);

    /* 1. An EXITCODE with no Table C-1 row is contained before any handler,
     *    even if every intercept bit were set. */
    static const UINT64 unlisted[]={0x91,0x92,0x95,0x9f,0xa7,0xbf,0x3ff,0x404,0x408,0xffffffffull,0x100000072ull,~UINT64_C(6)};
    for (unsigned i=0;i<sizeof(unlisted)/sizeof(unlisted[0]);++i) {
        FIELD(UINT64,ExitCode)=unlisted[i];
        r=stock_exit_dispatch(stubs,all,&seen,vmcb,regs);
        CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"UNLISTED EXITCODE") && !strcmp(r.marker,"UNH:UNLISTED") && !seen.calls);
        CHECK(!strcmp(stock_exit_complete(vmcb,Nrips,r,&ev,&apic,&stock_inject_vec),"UNLISTED EXITCODE"));
    }
    /* 2. A listed code whose intercept the policy never set is contained too. */
    static const UINT64 unrequested[]={0x08,0x18,0x71,0x70,0x88,0x4e,0x42,0x43,0x44,0x49,0x00,0x10,0x13,0x65,0x66,0x6d,0x74,0x75,0x77,0x79,0x64,0x8f,0x90,0x94,
        0xa5,0xa6,0x401,0x402,0x403,0x407,0xf0000000ull,~UINT64_C(1)};
    for (unsigned i=0;i<sizeof(unrequested)/sizeof(unrequested[0]);++i) {
        FIELD(UINT64,ExitCode)=unrequested[i];
        CHECK(stock_exit_find(unrequested[i]));
        r=stock_exit_dispatch(stubs,policy,&seen,vmcb,regs);
        CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"EXIT NOT IN INTERCEPT POLICY") && !strcmp(r.marker,"UNH:UNREQUESTED") && !seen.calls);
    }
    /* 3. Every requested Table C-1 code reaches exactly the handler of its kind. */
    unsigned routed=0;
    for (unsigned i=0;i<StockExitRowCount;++i) for (UINT64 code=stock_exit_rows[i].first;;++code) {
        if (stock_policy_requested(code,policy)) {
            FIELD(UINT64,ExitCode)=code; seen.calls=0; seen.kind=-1;
            r=stock_exit_dispatch(stubs,policy,&seen,vmcb,regs);
            CHECK(r.outcome==StockOutcomeAdvance && seen.calls==1 && seen.kind==(int)stock_exit_rows[i].kind);
            ++routed;
        }
        if (code==stock_exit_rows[i].last) break;
    }
    CHECK(routed==93+2); /* 93 requested vector bits + NPF + VMEXIT_INVALID */
    /* #PF (4Eh), #BP (43h) and #OF (44h) are not intercepted. An exit with
     * one of those codes is the named stop above: no handler runs, CR2 is
     * not loaded from EXITINFO2, and completing the verdict changes
     * nothing. With the bit set, the code reaches the exception handler. */
    { static const UINT64 guest_owned[]={0x4e,0x43,0x44};
      for (unsigned i=0;i<3;++i) {
          FIELD(UINT64,ExitCode)=guest_owned[i]; FIELD(UINT64,Info1)=2; FIELD(UINT64,Info2)=0xffff978b15200000ull;
          FIELD(UINT64,0x640)=0x1234; seen.calls=0;
          r=stock_exit_dispatch(stubs,policy,&seen,vmcb,regs);
          CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"EXIT NOT IN INTERCEPT POLICY") &&
                !strcmp(r.marker,"UNH:UNREQUESTED") && !seen.calls);
          CHECK(unchanged_complete(Nrips,r,"EXIT NOT IN INTERCEPT POLICY") && FIELD(UINT64,0x640)==0x1234);
          UINT32 again[6]; memcpy(again,policy,sizeof(again)); again[2]|=1u<<(guest_owned[i]-0x40); seen.kind=-1;
          r=stock_exit_dispatch(stubs,again,&seen,vmcb,regs);
          CHECK(r.outcome==StockOutcomeAdvance && seen.calls==1 && seen.kind==StockExitException);
      }
      /* The same exit while interrupt 51h was being delivered. As in the run
       * loop, stock_event_exited() runs before the dispatcher and queues the
       * interrupt, which is in service, for the next entry. The stop leaves
       * both as they are. Completing the verdict of an exception handler
       * instead moves the vector from ISR back to IRR and queues the #PF. */
      const UINT32 bit51=1u<<(0x51&31);
      for (unsigned i=0;i<3;++i) {
          stock_event_init(&ev,Nrips); apic.isr[0x51>>5]=bit51;
          FIELD(UINT64,ExitCode)=guest_owned[i]; FIELD(UINT64,0x88)=UINT64_C(0x80000051); seen.calls=0;
          CHECK(!stock_event_exited(&ev,vmcb,&apic) && ev.queued==UINT64_C(0x80000051));
          const StockXapic held=apic;
          r=stock_exit_dispatch(stubs,policy,&seen,vmcb,regs);
          CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"EXIT NOT IN INTERCEPT POLICY") && !seen.calls);
          CHECK(unchanged_complete(Nrips,r,"EXIT NOT IN INTERCEPT POLICY"));
          CHECK(ev.queued==UINT64_C(0x80000051) && !ev.requeued && !memcmp(&held,&apic,sizeof(apic)));
      }
      { const StockExitResult reflect={StockOutcomeInject,0,0,14,1,2};
        const UINT32 exceptions=FIELD(UINT32,Exceptions);
        FIELD(UINT64,ExitCode)=0x4e;
        CHECK(!stock_exit_complete(vmcb,Nrips,reflect,&ev,&apic,&stock_inject_vec) && ev.requeued==1 &&
              !(apic.isr[0x51>>5]&bit51) && (apic.irr[0x51>>5]&bit51) && ev.queued==UINT64_C(0x0000000280000b0e));
        FIELD(UINT32,Exceptions)=exceptions; stock_inject_vec=0xffffffffu; apic.irr[0x51>>5]=0; }
      stock_event_init(&ev,Nrips);
      FIELD(UINT64,0x88)=0; FIELD(UINT64,Info1)=0; FIELD(UINT64,Info2)=0; FIELD(UINT64,0x640)=0; seen.calls=0; }
    /* ICEBP (88h) is not requested. An exit with that code is the named,
     * contained stop above and reaches no handler, and completing that
     * verdict never resumes or retires. Were the bit set again, the code
     * would go to the refusal kind, not to an emulation. */
    FIELD(UINT64,ExitCode)=0x88; seen.calls=0;
    r=stock_exit_dispatch(stubs,policy,&seen,vmcb,regs);
    CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.marker,"UNH:UNREQUESTED") && !seen.calls);
    CHECK(unchanged_complete(Nrips,r,"EXIT NOT IN INTERCEPT POLICY"));
    { UINT32 again[6]; memcpy(again,policy,sizeof(again)); again[4]|=1u<<8; seen.kind=-1;
      r=stock_exit_dispatch(stubs,again,&seen,vmcb,regs);
      CHECK(r.outcome==StockOutcomeAdvance && seen.calls==1 && seen.kind==StockExitOther); }
    /* The VINTR and IRET intercepts (vector 3) and the CR8-write intercept
     * (vector 0) are per-entry requests of the event layer, not policy
     * rows. With the bit of the entry just left added to its vector,
     * exactly that one code becomes requested and reaches the handler of
     * its kind; the CR8-read code never does. */
    static const struct { unsigned vector, bit; UINT64 code; int kind; } dynamic[]={
        {3,4,0x64,StockExitVintr},{3,20,0x74,StockExitNmiWindow},{0,24,0x18,StockExitCrAccess}};
    CHECK(STOCK_EVENT_DYNAMIC_INTERCEPTS==((1u<<4)|(1u<<20)) && STOCK_EVENT_DYNAMIC_CR_INTERCEPTS==(1u<<24));
    for (unsigned i=0;i<3;++i) {
        UINT32 entry[6]; unsigned widened=0;
        memcpy(entry,policy,sizeof(entry)); entry[dynamic[i].vector]|=1u<<dynamic[i].bit;
        CHECK(!stock_policy_requested(0x08,entry));
        for (UINT64 code=0;code<0x500;++code) widened+=stock_policy_requested(code,entry)!=stock_policy_requested(code,policy);
        CHECK(widened==1 && stock_policy_requested(dynamic[i].code,entry));
        FIELD(UINT64,ExitCode)=dynamic[i].code; seen.calls=0; seen.kind=-1;
        r=stock_exit_dispatch(stubs,entry,&seen,vmcb,regs);
        CHECK(r.outcome==StockOutcomeAdvance && seen.calls==1 && seen.kind==dynamic[i].kind);
    }
    seen.calls=0;
    /* 4. A kind without an owner is contained, and the table check sees it. */
    StockExitHandler holed[StockExitKindCount];
    memcpy(holed,stubs,sizeof(holed));
    CHECK(stock_exit_handlers_complete(stubs));
    holed[StockExitCpuid]=0;
    CHECK(!stock_exit_handlers_complete(holed));
    FIELD(UINT64,ExitCode)=0x72;
    r=stock_exit_dispatch(holed,policy,&seen,vmcb,regs);
    CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"EXIT KIND WITHOUT OWNER") && !strcmp(r.marker,"UNH:UNOWNED") && !seen.calls);
    for (unsigned k=StockExitUnlisted+1;k<StockExitKindCount;++k) {
        memcpy(holed,stubs,sizeof(holed)); holed[k]=0; CHECK(!stock_exit_handlers_complete(holed));
    }

    /* 5. Retirement: RIP <- nRIP only with NRIPS and a 1..15 byte step. */
    FIELD(UINT64,GuestEfer)=0x500; FIELD(UINT16,Cs+2)=0x29b;
    FIELD(UINT64,Rip)=0xfffff80000001000ull; FIELD(UINT64,NextRip)=0xfffff80000001002ull;
    CHECK(!stock_exit_complete(vmcb,Nrips,stock_exit_advance(),&ev,&apic,&stock_inject_vec) && FIELD(UINT64,Rip)==0xfffff80000001002ull);
    FIELD(UINT64,NextRip)=FIELD(UINT64,Rip)+15;
    CHECK(!stock_exit_retire(vmcb,Nrips|0x81,&ev) && FIELD(UINT64,Rip)==0xfffff80000001011ull);
    FIELD(UINT64,Rip)=0x1000; FIELD(UINT64,NextRip)=0x1002;
    CHECK(unchanged_complete(0,stock_exit_advance(),"NRIPS ABSENT"));
    CHECK(unchanged_complete(~(UINT32)Nrips,stock_exit_advance(),"NRIPS ABSENT")); /* NP + decode assists do not imply NRIPS */
    static const UINT64 bad_next[]={0,0x1000,0xfff,0x1010,0x2000,~UINT64_C(0)}; /* reset nRIP, no step, backwards, 16 bytes, far */
    for (unsigned i=0;i<sizeof(bad_next)/sizeof(bad_next[0]);++i) {
        FIELD(UINT64,NextRip)=bad_next[i];
        CHECK(unchanged_complete(Nrips,stock_exit_advance(),"NRIP OUT OF RANGE"));
        FIELD(UINT16,Cs+2)=0x49b; /* 32-bit code: the step is counted in 32 bits, and none of these is 1..15 there either */
        CHECK(unchanged_complete(Nrips,stock_exit_advance(),"NRIP OUT OF RANGE"));
        FIELD(UINT16,Cs+2)=0x29b;
    }
    /* Resume leaves RIP alone even with a usable nRIP. */
    FIELD(UINT64,NextRip)=0x1002;
    CHECK(!stock_exit_complete(vmcb,Nrips,stock_exit_resume(),&ev,&apic,&stock_inject_vec) && FIELD(UINT64,Rip)==0x1000);

    /* 6. Injection: EVENTINJ = vector | type 3 | EV | V, error code in 0ACh,
     *    RIP unchanged, that vector's intercept dropped for one entry. The
     *    completion hands the exception to the event layer; the next
     *    stock_event_enter() is what writes it into the VMCB. */
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2;
    CHECK(!stock_exit_complete(vmcb,Nrips,stock_exit_inject_ud("X"),&ev,&apic,&stock_inject_vec));
    CHECK(!FIELD(UINT32,0xa8) && ev.queued==(6u|(3u<<8)|(1u<<31)));
    /* A handler-made event cannot join or replace the one still in the queue. */
    CHECK(unchanged_complete(Nrips,stock_exit_inject_gp0("X"),"EVENT ALREADY QUEUED"));
    CHECK(!stock_event_enter(&ev,vmcb,&apic) && !ev.queued);
    CHECK(FIELD(UINT32,0xa8)==(6u|(3u<<8)|(1u<<31)) && FIELD(UINT32,0xac)==0 && FIELD(UINT64,Rip)==0x1000 &&
          FIELD(UINT32,Exceptions)==(STOCK_POLICY_VECTOR2&~(1u<<6)) && stock_inject_vec==6);
    /* A second event cannot overwrite the queued one. */
    CHECK(unchanged_complete(Nrips,stock_exit_inject_gp0("X"),"EVENT ALREADY QUEUED"));
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; stock_inject_vec=0xffffffffu;
    CHECK(!stock_event_exited(&ev,vmcb,&apic) && !FIELD(UINT32,0xa8) && !ev.submitted && !ev.queued);
    StockExitResult gp={StockOutcomeInject,0,0,13,1,0x6};
    CHECK(!stock_exit_complete(vmcb,Nrips,gp,&ev,&apic,&stock_inject_vec) && !stock_event_enter(&ev,vmcb,&apic));
    CHECK(FIELD(UINT32,0xa8)==(13u|(3u<<8)|(1u<<11)|(1u<<31)) && FIELD(UINT32,0xac)==6 && stock_inject_vec==13);
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; stock_inject_vec=0xffffffffu;
    CHECK(!stock_event_exited(&ev,vmcb,&apic) && !FIELD(UINT32,0xa8) && !ev.submitted && !ev.queued);
    /* Whatever exit the exception answers, the guest's saved state goes into the
     * entry as it was: the processor builds the frame from its RIP, RFLAGS, CS,
     * SS and RSP (APM vol. 2 §8.9.3, pp. 746-747; an injected event is taken as
     * one that occurred in the guest, §15.20, p. 1016). */
    for (unsigned code=0;code<0xc0;++code) for (unsigned ud=0;ud<2;++ud) {
        static UINT8 state[EFI_PAGE_SIZE-0x400];
        FIELD(UINT64,ExitCode)=code; FIELD(UINT64,Flags)=code&1?0x10093:0x93;
        memcpy(state,page+0x400,sizeof(state));
        CHECK(!stock_exit_complete(vmcb,Nrips,ud?stock_exit_inject_ud("X"):stock_exit_inject_gp0("X"),&ev,&apic,&stock_inject_vec) &&
              !stock_event_enter(&ev,vmcb,&apic) && (FIELD(UINT32,0xa8)&0xff)==(ud?6u:13u));
        CHECK(!memcmp(state,page+0x400,sizeof(state)));
        FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; stock_inject_vec=0xffffffffu;
        CHECK(!stock_event_exited(&ev,vmcb,&apic) && !ev.submitted && !ev.queued);
    }
    FIELD(UINT64,Flags)=2;
    /* The one exception that may meet a queued event is the one this exit
     * intercepted while that event was being delivered (EXITINTINFO): the
     * event layer combines them. The interrupted event here is a #PF the
     * processor was delivering by itself, since #PF is not intercepted;
     * #GP during the delivery of #PF is #DF(0), and a further intercepted
     * fault during #DF is the triple-fault stop. A handler-made exception
     * at the same point is still refused. */
    FIELD(UINT64,ExitCode)=0x4d; FIELD(UINT32,0x88)=14u|(3u<<8)|(1u<<11)|(1u<<31); FIELD(UINT32,0x8c)=2;
    CHECK(!stock_event_exited(&ev,vmcb,&apic) && ev.queued);
    CHECK(unchanged_complete(Nrips,stock_exit_inject_ud("X"),"EVENT ALREADY QUEUED"));
    CHECK(!stock_exit_complete(vmcb,Nrips,gp,&ev,&apic,&stock_inject_vec) && stock_inject_vec==13 && !stock_event_enter(&ev,vmcb,&apic));
    CHECK(FIELD(UINT32,0xa8)==(8u|(3u<<8)|(1u<<11)|(1u<<31)) && FIELD(UINT32,0xac)==0 &&
          FIELD(UINT32,Exceptions)==(STOCK_POLICY_VECTOR2&~(1u<<13)));
    FIELD(UINT32,0x88)=8u|(3u<<8)|(1u<<11)|(1u<<31); FIELD(UINT32,0x8c)=0;
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; stock_inject_vec=0xffffffffu;
    CHECK(!stock_event_exited(&ev,vmcb,&apic) && !FIELD(UINT32,0xa8));
    CHECK(!strcmp(stock_exit_complete(vmcb,Nrips,gp,&ev,&apic,&stock_inject_vec),"GUEST TRIPLE FAULT") && stock_inject_vec==0xffffffffu);
    FIELD(UINT32,0x88)=0; FIELD(UINT32,0x8c)=0; FIELD(UINT64,ExitCode)=0x72;
    CHECK(!stock_event_exited(&ev,vmcb,&apic)); stock_event_init(&ev,Nrips);
    /* Wrong shape refuses unchanged: vector outside 0-31, NMI, EV mismatch either way. */
    StockExitResult bad={StockOutcomeInject,0,0,32,0,0};
    CHECK(unchanged_complete(Nrips,bad,"INJECT VECTOR"));
    bad.vector=255; CHECK(unchanged_complete(Nrips,bad,"INJECT VECTOR"));
    bad.vector=2; CHECK(unchanged_complete(Nrips,bad,"INJECT VECTOR"));
    bad.vector=13; bad.has_error=0; CHECK(unchanged_complete(Nrips,bad,"INJECT ERROR CODE"));
    bad.vector=6; bad.has_error=1; CHECK(unchanged_complete(Nrips,bad,"INJECT ERROR CODE"));
    /* Error-code vectors per APM vol. 2 §8.2: #DF #TS #NP #SS #GP #PF #AC #CP #VC #SX. */
    for (unsigned v=0;v<32;++v) {
        int want=(v==8||v==10||v==11||v==12||v==13||v==14||v==17||v==21||v==29||v==30);
        CHECK(stock_exception_rows[v].has_error==want && stock_exception_rows[v].name);
    }
    CHECK(!strcmp(stock_exception_rows[6].name,"#UD") && !strcmp(stock_exception_rows[13].name,"#GP") && !strcmp(stock_exception_rows[14].name,"#PF"));

    /* 7. Terminal: the reason is returned; a missing reason or an outcome
     *    outside the enum is itself a named stop, never a resume. */
    CHECK(unchanged_complete(Nrips,stock_exit_terminal("WHY",0),"WHY"));
    CHECK(unchanged_complete(Nrips,stock_exit_terminal(0,0),"TERMINAL WITHOUT REASON"));
    StockExitResult odd={(StockExitOutcome)7,0,0,0,0,0};
    CHECK(unchanged_complete(Nrips,odd,"UNKNOWN OUTCOME"));

    /* 8. Marker throttle: every marker logs from its first use, however many
     *    other markers came before; a repeated one thins out but never stops. */
    static const char *const names[]={"MSR:UNLISTED","MSR:DENIED","CR8:GP","CR4:GP","RDPMC:GP","SVM:UD","VMMCALL:UD","RDTSCP:UD",
        "XSETBV:UD","RSM:UD","RDPRU:UD","MONITOR:UD","MWAIT:UD","TLB:UD","CPUID:ZERO"}; /* every resumable marker */
    enum { Names=sizeof(names)/sizeof(names[0]) };
    StockMarkLog log; memset(&log,0,sizeof(log));
    unsigned logged=0;
    for (unsigned n=1;n<=100000;++n) {
        int due=stock_exit_mark_due(&log,names[0]);
        CHECK(due==(n<=16 || !(n&(n-1))));
        logged+=due;
    }
    CHECK(logged==16+12); /* 1..16, then 32, 64, ... 65536 */
    /* A run has no last exit: the rule holds past 32 bits. */
    log.count[0]=UINT64_C(0xfffffff0);
    for (UINT64 n=UINT64_C(0xfffffff1);n<=UINT64_C(0x100000020);++n)
        CHECK(stock_exit_mark_due(&log,names[0])==(n==UINT64_C(0x100000000)));
    for (unsigned i=1;i<Names;++i) {
        CHECK(stock_exit_mark_due(&log,names[i]));          /* first use after 100000 others: logged */
        for (unsigned n=2;n<=16;++n) CHECK(stock_exit_mark_due(&log,names[i]));
        CHECK(!stock_exit_mark_due(&log,names[i]));         /* 17th */
    }
    /* More distinct markers than slots: the overflow is always logged. */
    static const char extra[StockMarkSlots][2]={{0}};
    for (unsigned i=0;i<StockMarkSlots-Names+2;++i) for (unsigned n=0;n<40;++n)
        CHECK(stock_exit_mark_due(&log,extra[i])==(i>=StockMarkSlots-Names || n<16 || n==31));
    puts("stock exit dispatch: PASS (unlisted/unrequested/unowned contained; nRIP retire; EVENTINJ; terminal)");
    return 0;
}
