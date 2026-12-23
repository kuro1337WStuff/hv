/* Host-only: MSR contract table, MSRPM builder and the MSR exit handler on
 * an authored VMCB. AMD APM vol. 2 (24593 r3.46) §15.11, Table 15-8, §15.20.
 * No privileged instruction, media or VM.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_exit_msr_test.c */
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
#include "../../firmware/stock_cpu_exit.h"
static unsigned stock_inject_vec=0xffffffffu; /* the one vCPU's dropped exception intercept (StockVcpu.inject_vec) */

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
static _Alignas(4096) UINT8 control[Pages*EFI_PAGE_SIZE];
static UINT8 *const vmcb=control;
static UINT64 regs[14];
static StockMsrBank bank;
static StockEvents ev;   /* the vCPU's event state: the only writer of EVENTINJ */
static StockXapic apic;  /* software-disabled: no vector of its own joins an entry */
static UINT8 map[StockMsrpmBytes+8];

/* 64-bit CPL0 guest stopped on a two-byte RDMSR/WRMSR at 0x1000. */
static void stopped(UINT32 msr, UINT64 dir, UINT64 value)
{
    FIELD(UINT64,ExitCode)=0x7c; FIELD(UINT64,Info1)=dir;
    FIELD(UINT64,Rip)=0x1000; FIELD(UINT64,NextRip)=0x1002;
    FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT64,Cr0)=0x80000033u; FIELD(UINT16,Cs+2)=0x29b;
    FIELD(UINT32,0xa8)=0; FIELD(UINT32,0xac)=0; FIELD(UINT32,0x88)=0; FIELD(UINT32,0x68)=0;
    FIELD(UINT64,Flags)=2; FIELD(UINT64,Dr7)=0x400; FIELD(UINT8,0x4cb)=0; FIELD(UINT8,TlbControl)=0;
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; stock_inject_vec=0xffffffffu;
    regs[1]=msr; regs[2]=value>>32; FIELD(UINT64,Rax)=(UINT32)value;
}
static UINT64 result64(void) { return ((UINT64)(UINT32)regs[2]<<32)|(UINT32)FIELD(UINT64,Rax); }
/* The handler must leave the guest (VMCB page, GPR bank, MSR bank) untouched. */
static int unchanged_by(StockExitResult *out)
{
    static UINT8 save[EFI_PAGE_SIZE]; UINT64 frame[14]; StockMsrBank b=bank;
    memcpy(save,vmcb,sizeof(save)); memcpy(frame,regs,sizeof(frame));
    *out=stock_exit_msr(vmcb,regs,&bank,0,0);
    return !memcmp(save,vmcb,sizeof(save)) && !memcmp(frame,regs,sizeof(frame)) && !memcmp(&b,&bank,sizeof(b));
}

/* AMD APM vol. 2 §4.5.3 (canonical addresses), §6.1.1 (SFMASK) and §7.8.1 (PAT). */
static int value_checks(void)
{
    StockExitResult r;
    static const struct { UINT32 msr; UINT16 off; } canon[]={
        {0xc0000100u,0x448},{0xc0000101u,0x458},{0xc0000102u,0x620},{0xc0000082u,0x608},{0xc0000083u,0x610}};
    static const UINT64 accepted[]={0,0x00007fffffffffffull,0xffff800000000000ull,UINT64_MAX};
    static const UINT64 refused[]={0x0000800000000000ull,0xffff7fffffffffffull};
    for (unsigned i=0;i<sizeof(canon)/sizeof(canon[0]);++i) {
        for (unsigned j=0;j<sizeof(accepted)/sizeof(accepted[0]);++j) {
            stopped(canon[i].msr,1,accepted[j]);
            CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && FIELD(UINT64,canon[i].off)==accepted[j]);
            stopped(canon[i].msr,0,0);
            CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==accepted[j]);
        }
        for (unsigned j=0;j<sizeof(refused)/sizeof(refused[0]);++j) {
            stopped(canon[i].msr,1,UINT64_C(0x12345000));
            CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
            stopped(canon[i].msr,1,refused[j]);
            CHECK(unchanged_by(&r));
            CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 && !strcmp(r.marker,"MSR:DENIED"));
            CHECK(!stock_exit_complete(vmcb,1u<<3,r,&ev,&apic,&stock_inject_vec) && !stock_event_enter(&ev,vmcb,&apic));
            CHECK(FIELD(UINT32,0xa8)==(13u|(3u<<8)|(1u<<11)|(1u<<31)) && FIELD(UINT32,0xac)==0 &&
                  !ev.queued && FIELD(UINT64,Rip)==0x1000 && FIELD(UINT64,canon[i].off)==UINT64_C(0x12345000));
            /* The #VMEXIT after that entry: until then the event stays submitted. */
            CHECK(!stock_event_exited(&ev,vmcb,&apic) && !FIELD(UINT32,0xa8) && !ev.submitted && !ev.queued);
        }
    }
    stopped(0xc0000084u,1,UINT64_C(0xffffffff00047700));
    CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && FIELD(UINT64,0x618)==0x47700);
    stopped(0xc0000084u,0,0);
    CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==0x47700);
    stopped(0xc0000084u,1,UINT64_MAX);
    CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && FIELD(UINT64,0x618)==0xffffffff);
    stopped(0xc0000084u,0,0);
    CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==0xffffffff);
    const UINT64 pat_reset=UINT64_C(0x0007040600070406);
    for (unsigned at=0;at<8;++at) for (unsigned type=0;type<256;++type) {
        stopped(0x277,1,pat_reset);
        CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
        const UINT64 value=(pat_reset&~(UINT64_C(0xff)<<(at*8)))|((UINT64)type<<(at*8));
        const int legal=(type==0 || type==1 || type==4 || type==5 || type==6 || type==7);
        stopped(0x277,1,value);
        if (legal)
            CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && FIELD(UINT64,Pat)==value);
        else {
            CHECK(unchanged_by(&r));
            CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 && !strcmp(r.marker,"MSR:DENIED"));
            CHECK(!stock_exit_complete(vmcb,1u<<3,r,&ev,&apic,&stock_inject_vec) && !stock_event_enter(&ev,vmcb,&apic));
            CHECK(FIELD(UINT32,0xa8)==(13u|(3u<<8)|(1u<<11)|(1u<<31)) && FIELD(UINT32,0xac)==0 &&
                  !ev.queued && FIELD(UINT64,Rip)==0x1000 && FIELD(UINT64,Pat)==pat_reset);
            CHECK(!stock_event_exited(&ev,vmcb,&apic) && !FIELD(UINT32,0xa8) && !ev.submitted && !ev.queued);
        }
    }
    /* The value check is made for WRMSR alone, of EDX:EAX alone, after the
     * instruction gate, in every mode, and on the rows that name it only. */
    static const UINT32 gated[]={0xc0000100u,0xc0000101u,0xc0000102u,0xc0000082u,0xc0000083u,0x277u};
    for (unsigned i=0;i<6;++i) { /* RDMSR ignores what EDX:EAX hold */
        stopped(gated[i],0,UINT64_C(0x0000800000000002));
        CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance); }
    stopped(0xc0000100u,1,0x1000); regs[2]|=UINT64_C(0xdead0000)<<32; FIELD(UINT64,Rax)|=UINT64_C(0xbeef)<<32;
    CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && FIELD(UINT64,0x448)==0x1000);
    stopped(0xc0000100u,1,UINT64_C(0x8000000000000000)); CHECK(unchanged_by(&r) && r.outcome==StockOutcomeInject);
    stopped(0x277,1,UINT64_C(0x0202020202020202)); CHECK(unchanged_by(&r) && r.outcome==StockOutcomeInject);
    stopped(0xc0000100u,1,UINT64_C(0x0000800000000000)); FIELD(UINT16,Cs+2)=0xc9b; FIELD(UINT32,Cs+4)=0xffffffffu;
    CHECK(unchanged_by(&r) && r.outcome==StockOutcomeInject);   /* compatibility mode */
    stopped(0xc0000100u,1,UINT64_C(0x0000800000000000)); FIELD(UINT64,Flags)=0x20002; /* VM: the gate precedes the value check */
    CHECK(unchanged_by(&r) && r.outcome==StockOutcomeTerminal);
    /* A handler that returns to the refused WRMSR starts it again with RF
     * set: still #GP while the value is bad, stored once it is repaired, and
     * the completion clears RF. */
    stopped(0xc0000100u,1,UINT64_C(0x0000800000000000)); FIELD(UINT64,Flags)=0x10002;
    CHECK(unchanged_by(&r) && r.outcome==StockOutcomeInject && r.vector==13);
    stopped(0xc0000100u,1,0x7000); FIELD(UINT64,Flags)=0x10002; r=stock_exit_msr(vmcb,regs,&bank,0,0);
    CHECK(r.outcome==StockOutcomeAdvance && FIELD(UINT64,0x448)==0x7000);
    CHECK(!stock_exit_complete(vmcb,1u<<3,r,&ev,&apic,&stock_inject_vec) && FIELD(UINT64,Rip)==0x1002 && FIELD(UINT64,Flags)==2);
    stopped(0xc0000100u,1,UINT64_C(0x0000800000000000)); FIELD(UINT32,0x68)=1; /* the gate lets a shadow pass, the value check does not */
    CHECK(unchanged_by(&r) && r.outcome==StockOutcomeInject);
    static const UINT32 unchecked[]={0x175u,0x176u,0x200u,0xc0010015u};
    for (unsigned i=0;i<4;++i) { stopped(unchecked[i],1,UINT64_C(0x0000800000000000));
        CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance); }
    return 0;
}

/* DebugCtl and the branch records: AMD APM vol. 2 Figure 13-4 (p. 862),
 * §13.1.1.7 (p. 863), Table 8-6 (p. 720); cleared by a #DB: pp. 873-874. */
static int debugctl(void)
{
    StockExitResult r;
    StockMsrBank own, other;
    memset(&own,0,sizeof own); memset(&other,0,sizeof other);
    stopped(0x1d9,0,UINT64_C(0x5555555555555555));
    CHECK(stock_exit_msr(vmcb,regs,&own,0,0).outcome==StockOutcomeAdvance && result64()==0);
    /* Every bit alone: 1:0 kept, 6:3 #GP(0) with the old value kept, the rest dropped. */
    for (unsigned b=0;b<64;++b) {
        const UINT64 value=UINT64_C(1)<<b;
        stopped(0x1d9,1,3); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
        stopped(0x1d9,1,value);
        if (b>=3 && b<=6) {
            CHECK(unchanged_by(&r));
            CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 && !strcmp(r.marker,"MSR:DENIED"));
        } else CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
        stopped(0x1d9,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
        CHECK(result64()==(b<2?value:b>=3 && b<=6?3u:0u));
    }
    /* One register per vCPU. */
    stopped(0x1d9,1,2); CHECK(stock_exit_msr(vmcb,regs,&own,0,0).outcome==StockOutcomeAdvance);
    stopped(0x1d9,0,0); CHECK(stock_exit_msr(vmcb,regs,&other,0,1).outcome==StockOutcomeAdvance && result64()==0);
    stopped(0x1d9,0,0); CHECK(stock_exit_msr(vmcb,regs,&own,0,0).outcome==StockOutcomeAdvance && result64()==2);
    /* The records read 0 and refuse every write, that of the value they read too. */
    for (UINT32 m=0x1db;m<=0x1de;++m) {
        stopped(m,0,UINT64_C(0x5555555555555555));
        CHECK(stock_exit_msr(vmcb,regs,&own,0,0).outcome==StockOutcomeAdvance && result64()==0);
        for (UINT64 value=0;value<2;++value) {
            stopped(m,1,value); CHECK(unchanged_by(&r));
            CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 && !strcmp(r.marker,"MSR:DENIED"));
        }
    }
    /* Only a #DB clears it: not no event, an image without V, another
     * exception, an NMI, or INT 1 and an interrupt of the same vector. */
    static const UINT64 keep[]={0,0x301,0x80000b0du,0x80000306u,0x80000202u,0x80000401u,0x80000001u};
    for (unsigned i=0;i<sizeof(keep)/sizeof(keep[0]);++i) {
        stock_msr_event_entered(&own,keep[i]); CHECK(own.slot[StockMsrSlotDebugCtl]==2); }
    other=own; other.slot[StockMsrSlotDebugCtl]=0;
    stock_msr_event_entered(&own,0x80000301u); CHECK(!memcmp(&own,&other,sizeof own));
    return 0;
}

/* Which refused accesses get the line HV:MSR:NEW: each MSR and direction once,
 * MSR 0 and the entry of bit 31 included, then one word that the log is full
 * and nothing after it. */
static int refused_once(void)
{
    static StockMsrRefusedLog log;
    CHECK(stock_msr_refused_note(&log,0,0)==StockMsrRefusedNew && stock_msr_refused_note(&log,0,0)==StockMsrRefusedKnown);
    CHECK(stock_msr_refused_note(&log,0,1)==StockMsrRefusedNew && stock_msr_refused_note(&log,0,7)==StockMsrRefusedKnown);
    for (unsigned i=2;i<StockMsrRefusedLimit;++i) {
        CHECK(stock_msr_refused_note(&log,0xc0010000u+i,i&1)==StockMsrRefusedNew);
        CHECK(stock_msr_refused_note(&log,0xc0010000u+i,i&1)==StockMsrRefusedKnown);
    }
    for (unsigned again=0;again<2;++again) { /* before and after the end is reported */
        for (unsigned i=2;i<StockMsrRefusedLimit;++i) CHECK(stock_msr_refused_note(&log,0xc0010000u+i,i&1)==StockMsrRefusedKnown);
        CHECK(stock_msr_refused_note(&log,0,0)==StockMsrRefusedKnown && stock_msr_refused_note(&log,0,1)==StockMsrRefusedKnown);
        CHECK(stock_msr_refused_note(&log,0xc0010002u,1)==(again ? StockMsrRefusedKnown : StockMsrRefusedFull));
    }
    for (unsigned i=0;i<100000;++i) CHECK(stock_msr_refused_note(&log,0x5000+i,0)==StockMsrRefusedKnown);
    CHECK(log.count==StockMsrRefusedLimit+1);
    return 0;
}

int main(void)
{
    CHECK(!refused_once());
    /* Table shape: ascending, disjoint, named; one disposition per MSR. */
    for (unsigned i=0;i<StockMsrRowCount;++i) {
        const StockMsrRow *r=&stock_msr_rows[i];
        CHECK(r->first<=r->last && r->name && r->name[0] && r->backing<=StockMsrGp && r->write<=StockMsrWriteReadOnly);
        CHECK((r->write!=StockMsrWriteSame && r->write!=StockMsrWriteReadOnly) || r->backing==StockMsrConst);
        if (i) CHECK(stock_msr_rows[i-1].last<r->first);
        if (r->backing==StockMsrVmcb) CHECK(r->first==r->last && r->where>=0x400 && r->where<0x1000-7 && !(r->where&7));
        if (r->backing==StockMsrSlot) CHECK((unsigned)r->where+(r->last-r->first)<StockMsrSlotCount);
        if (r->backing==StockMsrVmcb || r->backing==StockMsrSlot) CHECK(r->write>StockMsrWritePat || r->value);
        if (r->backing==StockMsrConst) CHECK(r->write>StockMsrWritePat);
        CHECK(r->backing!=StockMsrPass); /* no pass-through today: no hardware MSR is exposed */
        for (UINT32 m=r->first;;++m) { CHECK(stock_msr_find(m)==r); if (m==r->last) break; }
    }
    /* Slot rows never share storage. */
    static UINT8 used[StockMsrSlotCount];
    for (unsigned i=0;i<StockMsrRowCount;++i) {
        const StockMsrRow *r=&stock_msr_rows[i];
        if (r->backing!=StockMsrSlot && r->backing!=StockMsrTsc) continue;
        for (UINT32 m=r->first;;++m) { CHECK(!used[r->where+(m-r->first)]++); if (m==r->last) break; }
    }
    /* The MSRs base c26ac33 answered keep a row; a sample outside has none. */
    static const UINT32 listed[]={0x10,0x1b,0x8b,0xfe,0x174,0x175,0x176,0x179,0x17a,0x17b,0x200,0x20f,0x250,0x277,
        0x2ff,0x400,0x4ff,0xc0000080u,0xc0000081u,0xc0000082u,0xc0000083u,0xc0000084u,0xc0000100u,0xc0000101u,
        0xc0000102u,0xc0000103u,0xc0010000u,0xc0010015u,0xc001003fu,0xc0010114u,0xc0011029u};
    for (unsigned i=0;i<sizeof(listed)/sizeof(listed[0]);++i) {
        const StockMsrRow *r=stock_msr_find(listed[i]);
        CHECK(r && r->backing!=StockMsrGp);
    }
    static const UINT32 unlisted[]={0x0,0x11,0x1a,0x1c,0x3a,0x48,0x49,0xc1,0xe7,0xe8,0x1a0,0x1d8,0x1da,0x1df,0x1ff,0x300,0x3ff,0x500,
        0x7ff,0x900,0xda0,0x1fff,0x2000,0x3fffffffu,0x40000100u,0xbfffffffu,0xc000007fu,0xc0000085u,0xc00000ffu,
        0xc0000105u,0xc000ffffu,0xc0010040u,0xc0010113u,0xc0010115u,0xc0010118u,0xc0011000u,0xc0011028u,0xc001102au,0xc001102cu,0xffffffffu};
    for (unsigned i=0;i<sizeof(unlisted)/sizeof(unlisted[0]);++i) CHECK(!stock_msr_find(unlisted[i]));
    CHECK(stock_msr_find(0x802)->backing==StockMsrGp && stock_msr_find(0x40000020u)->backing==StockMsrGp &&
          stock_msr_find(0xc0000104u)->backing==StockMsrGp && stock_msr_find(MSR_HSAVE)->backing==StockMsrGp);

    /* MSRPM (Table 15-8): the contract has no Pass row, so every bit of the
     * 8 KiB map is 1 and nothing past it is written. */
    memset(map,0x5a,sizeof(map));
    CHECK(stock_msrpm_build(map,stock_msr_rows,StockMsrRowCount));
    for (unsigned i=0;i<StockMsrpmBytes;++i) CHECK(map[i]==0xff);
    for (unsigned i=StockMsrpmBytes;i<sizeof(map);++i) CHECK(map[i]==0x5a);
    UINT32 bit;
    CHECK(stock_msrpm_bit(0,&bit) && bit==0 && stock_msrpm_bit(0x1fff,&bit) && bit==0x7ff*8+6);
    CHECK(stock_msrpm_bit(0xc0000000u,&bit) && bit==0x800*8 && stock_msrpm_bit(0xc0000080u,&bit) && bit==0x800*8+0x100);
    CHECK(stock_msrpm_bit(0xc0010000u,&bit) && bit==0x1000*8 && stock_msrpm_bit(0xc0011fffu,&bit) && bit==0x17ff*8+6);
    CHECK(!stock_msrpm_bit(0x2000,&bit) && !stock_msrpm_bit(0x40000000u,&bit) && !stock_msrpm_bit(0xc0002000u,&bit) &&
          !stock_msrpm_bit(0xc0012000u,&bit) && !stock_msrpm_bit(0xbfffffffu,&bit));
    /* A Pass row opens exactly its MSRs, read and write, and nothing else. */
    static const StockMsrRow pass[]={
        {0x00000174u,0x00000176u,StockMsrPass,StockMsrWriteStore,0,0,"test"},
        {0xc0000100u,0xc0000102u,StockMsrPass,StockMsrWriteStore,0,0,"test"},
        {0xc0010015u,0xc0010015u,StockMsrPass,StockMsrWriteStore,0,0,"test"}};
    CHECK(stock_msrpm_build(map,pass,3));
    unsigned open=0;
    for (UINT32 range=0;range<3;++range) for (UINT32 low=0;low<0x2000;++low) {
        UINT32 m=(range==0?0u:range==1?0xc0000000u:0xc0010000u)+low;
        int is_pass=(m>=0x174 && m<=0x176) || (m>=0xc0000100u && m<=0xc0000102u) || m==0xc0010015u;
        CHECK(stock_msrpm_intercepts(map,m,0)==!is_pass && stock_msrpm_intercepts(map,m,1)==!is_pass);
        open+=is_pass;
    }
    CHECK(open==7);
    for (unsigned i=0x1800;i<StockMsrpmBytes;++i) CHECK(map[i]==0xff); /* reserved vector stays set */
    CHECK(stock_msrpm_intercepts(map,0x40000000u,0) && stock_msrpm_intercepts(map,0x2000,1));
    /* A Pass row the map cannot express refuses and leaves intercept-all. */
    static const StockMsrRow bad[]={{0x00000174u,0x00000174u,StockMsrPass,0,0,0,"ok"},{0x40000000u,0x40000000u,StockMsrPass,0,0,0,"bad"}};
    CHECK(!stock_msrpm_build(map,bad,2));
    for (unsigned i=0;i<StockMsrpmBytes;++i) CHECK(map[i]==0xff);

    /* Handler: an unlisted MSR, read or write, injects #GP(0), names the
     * marker and changes no guest state. Completion queues the exception. */
    StockExitResult r;
    for (unsigned i=0;i<sizeof(unlisted)/sizeof(unlisted[0]);++i) for (UINT64 dir=0;dir<=1;++dir) {
        stopped(unlisted[i],dir,UINT64_C(0x1122334455667788));
        CHECK(unchanged_by(&r));
        CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 && !strcmp(r.marker,"MSR:UNLISTED"));
        CHECK(!stock_exit_complete(vmcb,1u<<3,r,&ev,&apic,&stock_inject_vec) && !stock_event_enter(&ev,vmcb,&apic));
        CHECK(FIELD(UINT32,0xa8)==(13u|(3u<<8)|(1u<<11)|(1u<<31)) && FIELD(UINT32,0xac)==0 &&
              FIELD(UINT64,Rip)==0x1000 && FIELD(UINT32,Exceptions)==(STOCK_POLICY_VECTOR2&~(1u<<13)) && stock_inject_vec==13);
        CHECK(!stock_event_exited(&ev,vmcb,&apic) && !FIELD(UINT32,0xa8) && !ev.submitted && !ev.queued);
    }
    /* A listed-as-absent MSR does the same under its own marker. */
    stopped(0x802,0,0); CHECK(unchanged_by(&r) && r.outcome==StockOutcomeInject && r.vector==13 && !strcmp(r.marker,"MSR:DENIED"));
    stopped(MSR_HSAVE,1,0x1000); CHECK(unchanged_by(&r) && r.outcome==StockOutcomeInject && !strcmp(r.marker,"MSR:DENIED"));
    /* Never a default success: an unlisted read does not zero EDX:EAX. */
    stopped(0x1a0,0,UINT64_C(0xa5a5a5a5a5a5a5a5)); CHECK(unchanged_by(&r) && result64()==UINT64_C(0xa5a5a5a5a5a5a5a5));

    CHECK(!value_checks());
    CHECK(!debugctl());
    /* Listed MSRs: one case per backing. Vmcb: STAR round trip. */
    stopped(0xc0000081u,1,UINT64_C(0x0023001000000000)); r=stock_exit_msr(vmcb,regs,&bank,0,0);
    CHECK(r.outcome==StockOutcomeAdvance && !r.marker && FIELD(UINT64,0x600)==UINT64_C(0x0023001000000000));
    CHECK(!stock_exit_complete(vmcb,1u<<3,r,&ev,&apic,&stock_inject_vec) && FIELD(UINT64,Rip)==0x1002);
    stopped(0xc0000081u,0,0); r=stock_exit_msr(vmcb,regs,&bank,0,0);
    CHECK(r.outcome==StockOutcomeAdvance && result64()==UINT64_C(0x0023001000000000));
    /* SYSENTER_CS keeps 32 bits; KernelGsBase, FS.base, GS.base, PAT are whole. */
    stopped(0x174,1,UINT64_C(0xffffffff00000008)); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && FIELD(UINT64,0x628)==8);
    stopped(0xc0000102u,1,UINT64_C(0xffff800012345000)); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && FIELD(UINT64,0x620)==UINT64_C(0xffff800012345000));
    stopped(0xc0000100u,1,UINT64_C(0x7ff012345000)); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && FIELD(UINT64,0x448)==UINT64_C(0x7ff012345000));
    stopped(0xc0000101u,1,UINT64_C(0xfffff80012340000)); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && FIELD(UINT64,0x458)==UINT64_C(0xfffff80012340000));
    stopped(0x277,1,UINT64_C(0x0007010600070106)); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && FIELD(UINT64,Pat)==UINT64_C(0x0007010600070106));
    /* Slot: MTRR base 0 and default type are distinct; TSC_AUX keeps 32 bits. */
    stopped(0x200,1,0x6); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
    stopped(0x2ff,1,0xc06); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
    stopped(0x200,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==0x6);
    stopped(0x2ff,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==0xc06);
    stopped(0x276,1,0x11); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
    stopped(0x278,1,0x22); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
    CHECK(bank.slot[StockMsrSlotMtrr+0x76]==0x11 && bank.slot[StockMsrSlotMtrr+0x78]==0x22 && !bank.slot[StockMsrSlotMtrr+0x77]);
    stopped(0xc0000103u,1,UINT64_C(0x1234567800000007)); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
    stopped(0xc0000103u,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==7);
    stopped(0xc0010015u,1,UINT64_C(0x9000011)); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
    stopped(0xc0010015u,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==0x9000011);
    /* Const: MTRRcap reads 8 and ignores a write; APIC_BASE reads the board
     * value and a write that would change it is a containment stop that
     * changes nothing. */
    stopped(0xfe,1,0x508); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
    stopped(0xfe,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==8);
    stopped(0x400,0,UINT64_C(0x5555555555555555)); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==0);
    stopped(0x1b,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==UINT64_C(0xfee00900));
    stopped(0x1b,1,UINT64_C(0xfee00100)); CHECK(unchanged_by(&r) && r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"MSR WRITE REFUSED") && !strcmp(r.marker,"UNH"));
    /* Every bit flipped alone (APM vol. 2 Figure 16-2, p. 1124; §16.8,
     * p. 1148): a reserved bit, and x2APIC mode, which the CPUID does not
     * offer, is #GP(0); the base, the enable bit and BSC are the stop. */
    for (unsigned at=0;at<64;++at) {
        stopped(0x1b,1,UINT64_C(0xfee00900)^(UINT64_C(1)<<at)); CHECK(unchanged_by(&r));
        if (at>=52 || at==10 || at==9 || at<=7)
            CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 && !strcmp(r.marker,"MSR:DENIED"));
        else CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"MSR WRITE REFUSED"));
    }
    /* Rewriting the board value changes nothing and retires. Clearing the
     * enable bit, moving the base or dropping the BSP flag is still the stop
     * above, with nothing changed. */
    stopped(0x1b,1,UINT64_C(0xfee00900)); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
    stopped(0x1b,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==UINT64_C(0xfee00900));
    {
        static const UINT64 other[]={UINT64_C(0xfee00100),UINT64_C(0xfed00900),UINT64_C(0xfee00800),UINT64_C(0x1fee00900),0};
        for (unsigned i=0;i<sizeof(other)/sizeof(other[0]);++i) {
            stopped(0x1b,1,other[i]);
            CHECK(unchanged_by(&r) && r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"MSR WRITE REFUSED"));
        }
    }
    /* BSC (bit 8) is the boot processor's alone (APM vol. 2 §16.3.1): vCPU
     * k >= 1 reads FEE0_0800h and may rewrite exactly that; vCPU 0's value is
     * the stop for it, as its value is for vCPU 0 above. Other Const rows
     * read the same on every vCPU. */
    {
        static const unsigned ap[]={1,2,8,254};
        for (unsigned i=0;i<sizeof(ap)/sizeof(ap[0]);++i) {
            stopped(0x1b,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,ap[i]).outcome==StockOutcomeAdvance && result64()==UINT64_C(0xfee00800));
            stopped(0x1b,1,UINT64_C(0xfee00800)); CHECK(stock_exit_msr(vmcb,regs,&bank,0,ap[i]).outcome==StockOutcomeAdvance);
            stopped(0x1b,1,UINT64_C(0xfee00900)); r=stock_exit_msr(vmcb,regs,&bank,0,ap[i]);
            CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"MSR WRITE REFUSED"));
            stopped(0x1b,1,UINT64_C(0xfee00000)); r=stock_exit_msr(vmcb,regs,&bank,0,ap[i]);
            CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"MSR WRITE REFUSED"));
            stopped(0xfe,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,ap[i]).outcome==StockOutcomeAdvance && result64()==8);
        }
    }
    /* Accepted same-value writes are counted, with their MSR, for the
     * bounded HV:MSR:SAME serial line. Nothing else moves the count: a
     * read, an ignored or stored write, an injected #GP, a refused value. */
    {
        StockMsrBank fresh; memset(&fresh,0,sizeof(fresh));
        stopped(0x1b,0,0); CHECK(stock_exit_msr(vmcb,regs,&fresh,0,0).outcome==StockOutcomeAdvance && !fresh.same_writes);
        stopped(0xfe,1,0x508); CHECK(stock_exit_msr(vmcb,regs,&fresh,0,0).outcome==StockOutcomeAdvance && !fresh.same_writes);
        stopped(0xc0000081u,1,1); CHECK(stock_exit_msr(vmcb,regs,&fresh,0,0).outcome==StockOutcomeAdvance && !fresh.same_writes);
        stopped(0x1a0,1,0); CHECK(stock_exit_msr(vmcb,regs,&fresh,0,0).outcome==StockOutcomeInject && !fresh.same_writes);
        stopped(0x1b,1,UINT64_C(0xfee00100));
        CHECK(stock_exit_msr(vmcb,regs,&fresh,0,0).outcome==StockOutcomeTerminal && !fresh.same_writes && !fresh.same_msr);
        /* One line for each of the first StockMsrSameLogLimit, none after. */
        for (unsigned n=1;n<=StockMsrSameLogLimit+2;++n) {
            const UINT64 before=fresh.same_writes;
            stopped(0x1b,1,UINT64_C(0xfee00900));
            CHECK(stock_exit_msr(vmcb,regs,&fresh,0,0).outcome==StockOutcomeAdvance && fresh.same_writes==n && fresh.same_msr==0x1b);
            CHECK(stock_msr_same_log_due(before,fresh.same_writes)==(n<=StockMsrSameLogLimit));
        }
        /* An exit that accepted no such write logs nothing, early or late. */
        CHECK(!stock_msr_same_log_due(0,0) && !stock_msr_same_log_due(1,1) &&
              !stock_msr_same_log_due(StockMsrSameLogLimit,StockMsrSameLogLimit));
    }
    /* EFER: SVME hidden on read; legal write keeps SVME. */
    stopped(MSR_EFER,0,0); CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance && result64()==0xd01);
    stopped(MSR_EFER,1,0xd00); r=stock_exit_msr(vmcb,regs,&bank,0,0);
    CHECK(r.outcome==StockOutcomeAdvance && FIELD(UINT64,GuestEfer)==(SVME|0xd00) && FIELD(UINT8,TlbControl)==1);
    /* Every bit flipped alone, with paging on and with paging off (APM vol. 2
     * pp. 518-520 and Table 14-5, p. 975): SCE and NXE may change, LME only
     * without paging, bits 7:1 are dropped, every other bit and a different
     * LMA is #GP(0) and changes nothing. */
    {
        for (unsigned paging=0;paging<2;++paging) {
            const UINT64 old=paging?0xd01:0x901;
            for (unsigned at=0;at<64;++at) {
                const UINT64 want=old^(UINT64_C(1)<<at);
                stopped(MSR_EFER,1,want); FIELD(UINT64,GuestEfer)=SVME|old;
                if (!paging) { FIELD(UINT64,Cr0)=0x33u; FIELD(UINT16,Cs+2)=0xc9b; FIELD(UINT32,Cs+4)=0xffffffffu; }
                if (at==0 || at==11 || (at==8 && !paging)) {
                    CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance &&
                          FIELD(UINT64,GuestEfer)==(SVME|want) && FIELD(UINT8,TlbControl)==1);
                } else if (at>=1 && at<=7) {
                    CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance &&
                          FIELD(UINT64,GuestEfer)==(SVME|old) && !FIELD(UINT8,TlbControl));
                } else {
                    CHECK(unchanged_by(&r) && r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 &&
                          !strcmp(r.marker,"MSR:DENIED"));
                }
            }
        }
    }
    /* A write at +40 reference ticks must be visible through both read
     * paths. The next exit has a new sample, not the previous exit's. */
    const UINT64 start=UINT64_C(0x100000002);
    stopped(0x10,1,UINT64_C(0x500000000));
    CHECK(stock_exit_msr(vmcb,regs,&bank,stock_tsc_base(start,start+40),0).outcome==StockOutcomeAdvance);
    stopped(0x10,0,0);
    CHECK(stock_exit_msr(vmcb,regs,&bank,stock_tsc_base(start,start+50),0).outcome==StockOutcomeAdvance &&
          result64()==UINT64_C(0x500000000)+250);
    FIELD(UINT64,ExitCode)=0x6e;
    CHECK(stock_exit_rdtsc(vmcb,regs,&bank,stock_tsc_base(start,start+51)).outcome==StockOutcomeAdvance &&
          result64()==UINT64_C(0x500000000)+275);
    /* Bias addition wraps, unlike the checked reference time conversion. */
    stopped(0x10,1,UINT64_MAX-9);
    CHECK(stock_exit_msr(vmcb,regs,&bank,stock_tsc_base(start,start+52),0).outcome==StockOutcomeAdvance);
    FIELD(UINT64,ExitCode)=0x6e;
    CHECK(stock_exit_rdtsc(vmcb,regs,&bank,stock_tsc_base(start,start+53)).outcome==StockOutcomeAdvance &&
          FIELD(UINT64,Rax)==15 && regs[2]==0);

    /* Refused preconditions and encodings stop, unchanged, with a reason. */
    stopped(0xc0000081u,2,0); CHECK(unchanged_by(&r) && r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"MSR EXITINFO1"));
    stopped(0xc0000081u,0,0); FIELD(UINT8,0x4cb)=3; CHECK(unchanged_by(&r) && r.outcome==StockOutcomeTerminal);
    /* A shadow and TF are no refusal: the completion handles both. */
    stopped(0xc0000081u,0,0); FIELD(UINT32,0x68)=1; CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
    stopped(0xc0000081u,0,0); FIELD(UINT32,0x88)=1u<<31; CHECK(unchanged_by(&r) && r.outcome==StockOutcomeTerminal);
    stopped(0xc0000081u,0,0); FIELD(UINT64,Flags)=0x102; CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance);
    stopped(0xc0000081u,0,0); FIELD(UINT64,Flags)=0x10002; CHECK(stock_exit_msr(vmcb,regs,&bank,0,0).outcome==StockOutcomeAdvance); /* RF */
    stopped(0xc0000081u,0,0); FIELD(UINT64,Flags)=0x20002; CHECK(unchanged_by(&r) && r.outcome==StockOutcomeTerminal); /* VM */
    stopped(0xc0000081u,0,0); FIELD(UINT64,NextRip)=0x1001; CHECK(unchanged_by(&r) && r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"NRIP OUT OF RANGE"));
    stopped(0x1a0,0,0); FIELD(UINT8,0x4cb)=3; CHECK(unchanged_by(&r) && r.outcome==StockOutcomeTerminal); /* gate precedes #GP */
    /* An exception cannot be queued on top of another one. */
    stopped(0x1a0,0,0); r=stock_exit_msr(vmcb,regs,&bank,0,0); FIELD(UINT32,0xa8)=14u|(3u<<8)|(1u<<11)|(1u<<31);
    CHECK(!strcmp(stock_exit_complete(vmcb,1u<<3,r,&ev,&apic,&stock_inject_vec),"EVENT ALREADY QUEUED") && (FIELD(UINT32,0xa8)&0xff)==14 && !ev.queued);
    /* Nor on top of one that is still in the event layer's queue. */
    stopped(0x1a0,0,0); r=stock_exit_msr(vmcb,regs,&bank,0,0); ev.queued=14u|(3u<<8)|(1u<<11)|(1u<<31);
    CHECK(!strcmp(stock_exit_complete(vmcb,1u<<3,r,&ev,&apic,&stock_inject_vec),"EVENT ALREADY QUEUED") && (ev.queued&0xff)==14 && !FIELD(UINT32,0xa8));
    puts("stock exit msr: PASS (one disposition per MSR; unlisted -> #GP(0) + MSR:UNLISTED; MSRPM from table)");
    return 0;
}
