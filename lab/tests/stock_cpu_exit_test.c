/* Host-only authored VMCB exits: control-area policy check and the CPU
 * instruction handlers (CPUID, MOV CR, MOV DR, RDTSC, exceptions, XSETBV,
 * SVM instructions). The MSR handler has its own test (stock_exit_msr_test).
 * The VMCB is not a page of the control arena: the gate must find the board's
 * permission maps through the arena base alone, and the arena's first page,
 * poisoned, must stay as it was.
 * No privileged instructions, media or VM.
 * cl /nologo /std:c11 /W4 /WX /O2 lab\tests\stock_cpu_exit_test.c */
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
#ifdef _MSC_VER
/* The processor stock_cpu_host_ready() asks: the CPUID words it reads and
 * TSC_AUX. Every other word is zero. */
static UINT32 host_ext_edx;
/* While `on`, another processor answers instead, the one stock_cpuid_capture()
 * reads: a different word in every register, and the ends of the lists of
 * 8000_001Dh and 8000_0026h at subleaves `caches` and `levels`. */
static struct { int on; UINT32 max_std, max_ext, ext_ecx; int caches, levels; unsigned beyond, asked_1d, asked_26; } other;
static void other_cpuid(int r[4], UINT32 leaf, int sub)
{
    for (unsigned i=0;i<4;++i) r[i]=(int)(0xb0000000u|(leaf&0xffu)<<8|(leaf>>31)<<4|i);
    if (leaf>(leaf>=0x80000000u ? other.max_ext : other.max_std)) ++other.beyond;
    if (!leaf) r[0]=(int)other.max_std;
    if (leaf==0x80000000u) r[0]=(int)other.max_ext;
    if (leaf==0x80000001u) r[2]=(int)other.ext_ecx;
    if (leaf==0x8000001du) {
        ++other.asked_1d;
        r[0]=sub==other.caches ? 0x7fffffe0 : 0x143; /* type 0 is the end, whatever else is set */
        r[1]=0x100+sub; r[2]=0x200+sub; r[3]=0x300+sub;
    }
    if (leaf==0x80000026u) {
        ++other.asked_26;
        r[2]=sub==other.levels ? (int)0xffff00ffu : (sub+1)<<8|sub;
    }
}
static void test_cpuid(int r[4], int leaf, int sub)
{
    if (other.on) { other_cpuid(r,(UINT32)leaf,sub); return; }
    r[0]=r[1]=r[2]=r[3]=0;
    switch ((unsigned)leaf) {
    case 0: r[0]=7; r[1]=0x68747541; r[3]=0x69746e65; r[2]=0x444d4163; break;
    case 1: r[3]=(int)(0x0789f3fdu|0x80u); break;
    case 0x80000000u: r[0]=(int)0x8000000au; break;
    case 0x80000001u: r[2]=4; r[3]=(int)host_ext_edx; break;
    case 0x8000000au: r[1]=0x8000; r[3]=0x89; break;
    }
}
#define __cpuid(r,leaf) test_cpuid(r,leaf,0)
#define __cpuidex(r,leaf,sub) test_cpuid(r,leaf,sub)
#define __readmsr(index) ((void)(index),0ull)
#endif
#include "../../firmware/stock_cpu_exit.h"
#ifdef _MSC_VER
#undef __cpuid
#undef __cpuidex
#undef __readmsr
#endif
static unsigned stock_inject_vec=0xffffffffu; /* the one vCPU's dropped exception intercept (StockVcpu.inject_vec) */

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
typedef struct { UINT8 vmcb[EFI_PAGE_SIZE]; UINT8 control[Pages*EFI_PAGE_SIZE]; UINT64 frame[14]; } Bsp;
static _Alignas(4096) Bsp one;
static UINT8 *const vmcb=one.vmcb;       /* the VMCB of the vCPU under test */
static StockArena *const arena=(StockArena *)one.control; /* the control arena: it holds the maps */
static UINT64 *const regs=one.frame;
enum { Poison=0xe7 };                    /* fills arena page Vmcb, which no call here owns */
static int poison_kept(void)
{
    for (unsigned i=0;i<EFI_PAGE_SIZE;++i) if (w01_page(arena,Vmcb)[i]!=Poison) return 0;
    return 1;
}
static UINT32 tpr;
static StockEvents ev;   /* the vCPU's event state: no window, no NMI; the only writer of EVENTINJ */
static StockXapic apic;  /* software-disabled: no vector of its own joins an entry */
enum { Nrips=1u<<3 };

#ifdef _MSC_VER
/* What stock_cpuid_capture() reads of the other processor: nothing above its
 * largest functions, 8000_001Dh with TopologyExtensions only, and each list up
 * to its end or the subleaves the board keeps. */
static int captured(void)
{
    StockCpuidMachine m;
    static const struct { UINT32 max_std, max_ext, ecx; int caches, levels; unsigned taken, asked_1d, asked_26, kept_1d, kept_26; } t[]={
        {0x10,0x80000028u,1u<<22, 4, 3,5,5,4,4,3},
        {0x10,0x80000028u,1u<<22, 0, 0,5,1,1,0,0},    /* empty lists */
        {0x0b,0x80000028u,1u<<22,-1,-1,5,8,8,8,8},    /* lists without an end */
        {0x0a,0x80000028u,1u<<22, 8, 7,5,8,8,8,7},    /* no 0Bh; eight caches fit */
        {0x10,0x80000028u,~(1u<<22),4,3,5,0,4,0,3},   /* no TopologyExtensions: 1Dh is reserved */
        {0x10,0x80000026u,1u<<22, 4, 3,5,5,4,4,3},
        {0x10,0x80000025u,1u<<22, 4, 3,5,5,0,4,0},
        {0x10,0x80000020u,1u<<22, 4, 3,5,5,0,4,0},
        {0x10,0x8000001du,1u<<22, 4, 3,5,5,0,4,0},
        {0x10,0x8000001cu,1u<<22, 4, 3,5,0,0,0,0},
        {0x10,0x80000007u,1u<<22, 4, 3,5,0,0,0,0},
        {0x10,0x80000005u,1u<<22, 4, 3,4,0,0,0,0},
        {0x10,0x80000001u,1u<<22, 4, 3,0,0,0,0,0},
        {0x01,0x80000000u,1u<<22, 4, 3,0,0,0,0,0}};
    for (unsigned n=0;n<sizeof(t)/sizeof(t[0]);++n) {
        memset(&m,0x5a,sizeof m); memset(&other,0,sizeof other);
        other.on=1; other.max_std=t[n].max_std; other.max_ext=t[n].max_ext; other.ext_ecx=t[n].ecx;
        other.caches=t[n].caches; other.levels=t[n].levels;
        stock_cpuid_capture(&m);
        other.on=0;
        CHECK(!other.beyond && other.asked_1d==t[n].asked_1d && other.asked_26==t[n].asked_26);
        CHECK(m.max_std==t[n].max_std && m.max_ext==t[n].max_ext && m.signature==0xb0000100u && m.basic_ecx==0xb0000102u && m.basic_edx==0xb0000103u);
        CHECK(m.ext_ecx==(t[n].max_ext>0x80000000u ? t[n].ecx : 0) && m.ext_edx==(t[n].max_ext>0x80000000u ? 0xb0000113u : 0));
        CHECK(m.topology_ebx==(t[n].max_std>=0xb ? 0xb0000b01u : 0));
        CHECK(m.ext8_ebx==(t[n].max_ext>=0x80000008u ? 0xb0000811u : 0) && m.ext21_eax==(t[n].max_ext>=0x80000021u ? 0xb0002110u : 0));
        for (unsigned i=0;i<StockCpuidTakenLeaves;++i)
            for (unsigned k=0;k<4;++k) CHECK(m.word[i][k]==(i<t[n].taken ? 0xb0000010u|(2+i)<<8|k : 0));
        for (unsigned i=0;i<StockCpuidListed;++i) {
            CHECK(m.cache[i][0]==(i<t[n].kept_1d ? 0x143u : 0));
            for (unsigned k=1;k<4;++k) CHECK(m.cache[i][k]==(i<t[n].kept_1d ? k*0x100+i : 0));
            CHECK(m.level_ecx[i]==(i<t[n].kept_26 ? (i+1)<<8|i : 0));
        }
    }
    return 0;
}
#endif

static int cold(void)
{
    memset(one.vmcb,0,sizeof(one.vmcb)); memset(one.frame,0,sizeof(one.frame));
    memset(one.control,0,sizeof(one.control));
    memset(w01_page(arena,Vmcb),Poison,EFI_PAGE_SIZE);
    FIELD(UINT32,Cs+4)=0xffffffffu;
    FIELD(UINT64,GuestEfer)=SVME;
    FIELD(UINT64,Cr0)=0x60000010u;
    FIELD(UINT64,Dr7)=0x400;
    FIELD(UINT64,Flags)=2;
    FIELD(UINT64,IopmPa)=(UINTN)arena+Iopm*EFI_PAGE_SIZE;
    FIELD(UINT64,MsrpmPa)=(UINTN)arena+Msrpm*EFI_PAGE_SIZE;
    FIELD(UINT64,NpEnable)=1; FIELD(UINT32,Asid)=1;
    FIELD(UINT32,IntControl)=1u<<24;
    return stock_cpu_controls(vmcb,arena,0x15);
}
static void long_mode(void)
{
    FIELD(UINT64,Cr0)=0x80000033u; FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT16,Cs+2)=0x29b;
    FIELD(UINT64,Cr4)=0x6f8;
}
static void stopped(UINT64 code, UINT64 info, unsigned len)
{
    FIELD(UINT64,ExitCode)=code;
    FIELD(UINT64,Info1)=info;
    FIELD(UINT64,NextRip)=FIELD(UINT64,Rip)+len;
    FIELD(UINT8,TlbControl)=0;
}
/* A refusing or injecting handler must change neither guest state nor
 * controls: VMCB page, GPR bank, TPR. */
static UINT8 saved[EFI_PAGE_SIZE]; static UINT64 saved_frame[14]; static UINT32 saved_tpr;
static void snapshot(void) { memcpy(saved,vmcb,sizeof(saved)); memcpy(saved_frame,regs,sizeof(saved_frame)); saved_tpr=tpr; }
static int unchanged(void) { return !memcmp(saved,vmcb,sizeof(saved)) && !memcmp(saved_frame,regs,sizeof(saved_frame)) && saved_tpr==tpr; }
static int cpu_marker(StockExitResult r, const char *name)
{
#if HV_DBG_CPU
    return r.marker && !strcmp(r.marker,name);
#else
    (void)name;
    return !r.marker;
#endif
}
static int terminal(StockExitResult r, const char *reason)
{
    return r.outcome==StockOutcomeTerminal && r.reason && !strcmp(r.reason,reason) && r.marker && !strncmp(r.marker,"UNH",3) && unchanged();
}

int main(void)
{
    StockExitResult r;
#ifdef _MSC_VER
    /* Admission requires every extended flag the guest is told: a processor
     * with all of them (and RDTSCP) is admitted, one that lacks any one of
     * them is refused. */
    { UINT32 vector5=0;
      host_ext_edx=0x2191fbfdu|(1u<<27);
      CHECK(stock_cpu_host_ready(&vector5)==1);
      for (unsigned bit=0;bit<32;++bit) {
          if (!(0x2191fbfdu&(1u<<bit))) continue;
          host_ext_edx=(0x2191fbfdu|(1u<<27))&~(1u<<bit);
          CHECK(!stock_cpu_host_ready(&vector5));
      } }
#endif
    /* Control area = policy table; maps built by stock_cpu_controls. */
    stock_event_init(&ev,Nrips);
    CHECK(cold() && stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    CHECK(FIELD(UINT32,0)==STOCK_POLICY_VECTOR0 && FIELD(UINT32,4)==STOCK_POLICY_VECTOR1 && FIELD(UINT32,Exceptions)==STOCK_POLICY_VECTOR2 &&
          FIELD(UINT32,Intercepts)==STOCK_POLICY_VECTOR3 && FIELD(UINT32,SvmIntercepts)==STOCK_POLICY_VECTOR4 && FIELD(UINT32,0x14)==0x15);
    for (unsigned i=0;i<(StockIopmBytes+StockMsrpmBytes);++i) CHECK(w01_page(arena,Iopm)[i]==0xff);
    CHECK(poison_kept());
    CHECK(Msrpm==Iopm+3 && Pages==Msrpm+2); /* the builders fill exactly the five map pages */
    /* Any single flipped intercept bit, in any of the six vectors, is seen. */
    static const unsigned offsets[]={0x00,0x04,Exceptions,Intercepts,SvmIntercepts,0x14};
    for (unsigned o=0;o<6;++o) for (unsigned bit=0;bit<32;++bit) {
        FIELD(UINT32,offsets[o])^=1u<<bit; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
        FIELD(UINT32,offsets[o])^=1u<<bit;
    }
    FIELD(UINT32,Intercepts)|=1u<<17; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec)); /* the base's POPF bit is not policy */
    FIELD(UINT32,Intercepts)&=~(1u<<17);
    FIELD(UINT32,0x14)=1; CHECK(!stock_cpu_controls_ready(vmcb,arena,1,&ev,stock_inject_vec)); /* INVLPGB without TLBSYNC */
    FIELD(UINT32,0x14)=2; CHECK(!stock_cpu_controls_ready(vmcb,arena,2,&ev,stock_inject_vec)); /* bit outside the gated set */
    FIELD(UINT32,0x14)=0x15;
    FIELD(UINT64,MsrpmPa)-=EFI_PAGE_SIZE; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    FIELD(UINT64,MsrpmPa)+=EFI_PAGE_SIZE;
    FIELD(UINT64,IopmPa)+=EFI_PAGE_SIZE; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    FIELD(UINT64,IopmPa)-=EFI_PAGE_SIZE;
    /* What else VMRUN refuses or would act on (APM vol. 2 physical pp. 989,
     * 1012, 1034-1037, 1042, 1076, 1120), one field at a time. 090h: NP_ENABLE
     * alone, not SEV, SSS, GMET, GAAT or paging-write; ASID 1; no clean bit;
     * EFER with SVME and CR4, both inside the virtual CPU. */
#define READY() stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec)
    CHECK(READY());
    for (unsigned bit=0;bit<64;++bit) {
        const UINT64 one_bit=UINT64_C(1)<<bit;
        FIELD(UINT64,NpEnable)=1^one_bit; CHECK(!READY()); FIELD(UINT64,NpEnable)=1;
        if (bit<32) {
            FIELD(UINT32,Asid)=1^(UINT32)one_bit; CHECK(!READY()); FIELD(UINT32,Asid)=1;
            FIELD(UINT32,0xc0)=(UINT32)one_bit; CHECK(!READY()); FIELD(UINT32,0xc0)=0;
        }
        FIELD(UINT64,0xb8)=one_bit; CHECK(!READY()); FIELD(UINT64,0xb8)=0;
        FIELD(UINT64,GuestEfer)=SVME^one_bit; CHECK(READY()==(bit==0 || bit==8 || bit==10 || bit==11));
        FIELD(UINT64,GuestEfer)=SVME;
        FIELD(UINT64,Cr4)=one_bit; CHECK(READY()==((0x7fcu>>bit&1) && bit<32)); FIELD(UINT64,Cr4)=0;
    }
    CHECK(READY());
#undef READY
    /* The maps are the board's, in the arena, wherever the VMCB lies: this one
     * is outside it and passes above. A VMCB that names a map at its own
     * address plus the arena's offset, or anywhere else, is refused, for each
     * of the two maps on its own. */
    { const UINT64 io=(UINTN)arena+Iopm*EFI_PAGE_SIZE, msr=(UINTN)arena+Msrpm*EFI_PAGE_SIZE;
      const UINT64 not_io[]={(UINTN)vmcb+Iopm*EFI_PAGE_SIZE,msr,(UINTN)arena,0};
      const UINT64 not_msr[]={(UINTN)vmcb+Msrpm*EFI_PAGE_SIZE,io,(UINTN)arena,0};
      CHECK(not_io[0]!=io && not_msr[0]!=msr);
      for (unsigned i=0;i<4;++i) {
          FIELD(UINT64,IopmPa)=not_io[i]; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
          FIELD(UINT64,IopmPa)=io;
          FIELD(UINT64,MsrpmPa)=not_msr[i]; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
          FIELD(UINT64,MsrpmPa)=msr;
      } }
    /* One dropped exception intercept is accepted only for the queued vector. */
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2&~(1u<<13); CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    stock_inject_vec=13; CHECK(stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    stock_inject_vec=12; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    stock_inject_vec=0xffffffffu; FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2;
    CHECK(stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    /* An intercept the policy does not request is refused as well: every
     * exception vector, #PF, #BP, #OF or an undefined bit (2, 9) alone, with or
     * without an injection. */
    FIELD(UINT32,Exceptions)=0xffffffffu; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    static const unsigned guest_owned[]={14,3,4,2,9};
    for (unsigned n=0;n<5;++n) {
        FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2|(1u<<guest_owned[n]); CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
        stock_inject_vec=guest_owned[n]; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
        stock_inject_vec=0xffffffffu;
    }
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; CHECK(stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    /* The VINTR and IRET intercepts are the event layer's: each is accepted
     * exactly while its state requests it, together with the control shape
     * stock_event_enter() writes, and refused again once the state is gone. */
    ev.window=1; FIELD(UINT32,Intercepts)|=1u<<4; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec)); /* intercept without V_IRQ|V_IGN_TPR */
    FIELD(UINT32,IntControl)=(1u<<24)|(1u<<8)|(1u<<20)|(0xfu<<16); CHECK(stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    ev.window=0; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    FIELD(UINT32,Intercepts)&=~(1u<<4); FIELD(UINT32,IntControl)=1u<<24; CHECK(stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    ev.nmi_blocked=1; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec)); /* NMI handler running, IRET not watched */
    FIELD(UINT32,Intercepts)|=1u<<20; CHECK(stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    ev.iret_wait=1; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec)); /* IRET already seen: the intercept must be gone */
    ev.nmi_blocked=ev.iret_wait=0; FIELD(UINT32,Intercepts)&=~(1u<<20); CHECK(stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec));
    FIELD(UINT32,IntControl)=0; CHECK(!stock_cpu_controls_ready(vmcb,arena,0x15,&ev,stock_inject_vec)); /* V_INTR_MASKING is not optional */
    FIELD(UINT32,IntControl)=1u<<24;

    /* CPUID in real/protected mode keeps the hidden upper halves. */
    const UINT64 upper=UINT64_C(0xcafeabcd00000000);
    FIELD(UINT64,Rip)=0x2310; FIELD(UINT64,Rax)=upper;
    regs[0]=regs[1]=regs[2]=upper|0xfeedu;
    stopped(0x72,~UINT64_C(0),2); r=stock_exit_cpuid(vmcb,regs,0,0,1);
    CHECK(r.outcome==StockOutcomeAdvance && !r.marker);
    CHECK(FIELD(UINT64,Rax)==(upper|6) && regs[0]==(upper|0x68747541) &&
          regs[1]==(upper|0x444d4163) && regs[2]==(upper|0x69746e65) && FIELD(UINT64,Rip)==0x2310);
    CHECK(!stock_exit_complete(vmcb,Nrips,r,&ev,&apic,&stock_inject_vec) && FIELD(UINT64,Rip)==0x2312);
    FIELD(UINT64,Rax)=0x80000000u; stopped(0x72,0,2); CHECK(stock_exit_cpuid(vmcb,regs,0,0,1).outcome==StockOutcomeAdvance);
    CHECK((UINT32)FIELD(UINT64,Rax)==0x80000008u);
    stock_cpuid_image.signature=0x00a40f41u; /* the machine's, in leaves 1 and 8000_0001h */
    FIELD(UINT64,Rax)=1; stopped(0x72,0,2); CHECK(stock_exit_cpuid(vmcb,regs,0,0,1).outcome==StockOutcomeAdvance);
    CHECK((UINT32)FIELD(UINT64,Rax)==0x00a40f41u && (UINT32)regs[0]==0x10800 &&
          (UINT32)regs[1]==0x00982201u && (UINT32)regs[2]==0x0789f3fdu);
    FIELD(UINT64,Rax)=0x80000001u; stopped(0x72,0,2); CHECK(stock_exit_cpuid(vmcb,regs,0,0,1).outcome==StockOutcomeAdvance);
    CHECK((UINT32)FIELD(UINT64,Rax)==0x00a40f41u && (UINT32)regs[1]==1 && (UINT32)regs[2]==0x2191fbfdu);
    /* The answer is that of the asking vCPU: vCPU 2 of 3. An index that is
     * not below the count stops by name and writes nothing. */
    FIELD(UINT64,Rax)=1; stopped(0x72,0,2); CHECK(stock_exit_cpuid(vmcb,regs,0,2,3).outcome==StockOutcomeAdvance);
    CHECK((UINT32)FIELD(UINT64,Rax)==0x00a40f41u && (UINT32)regs[0]==0x02030800u &&
          (UINT32)regs[1]==0x00982201u && (UINT32)regs[2]==0x1789f3fdu);
    FIELD(UINT64,Rax)=1; stopped(0x72,0,2); snapshot(); CHECK(terminal(stock_exit_cpuid(vmcb,regs,0,3,3),"CPUID VCPU OUT OF RANGE"));
    /* A leaf taken from the machine comes from the board's image. */
    for (unsigned i=0;i<4;++i) stock_cpuid_image.word[1][i]=0xc0de0000u+i;
    FIELD(UINT64,Rax)=0x80000003u; stopped(0x72,0,2); r=stock_exit_cpuid(vmcb,regs,0,0,1);
    CHECK(r.outcome==StockOutcomeAdvance && !r.marker && (UINT32)FIELD(UINT64,Rax)==0xc0de0000u && (UINT32)regs[0]==0xc0de0001u &&
          (UINT32)regs[1]==0xc0de0002u && (UINT32)regs[2]==0xc0de0003u);
    for (unsigned i=0;i<4;++i) stock_cpuid_image.word[1][i]=0;
    /* ECX selects the subleaf, the upper half of RCX does not: the core level
     * as vCPU 2 of 3 reads it, on a machine with leaf 0Bh. */
    stock_cpuid_image.topology=1;
    FIELD(UINT64,Rax)=0xb; regs[1]=upper|1; stopped(0x72,0,2); r=stock_exit_cpuid(vmcb,regs,0,2,3);
    CHECK(r.outcome==StockOutcomeAdvance && !r.marker && (UINT32)FIELD(UINT64,Rax)==2 && (UINT32)regs[0]==3 &&
          (UINT32)regs[1]==0x201 && (UINT32)regs[2]==2);
    stock_cpuid_image.topology=0;
    /* The name of a hypervisor: none, and no leaf outside the policy either. */
    FIELD(UINT64,Rax)=0x40000000u; stopped(0x72,0,2); r=stock_exit_cpuid(vmcb,regs,0,0,1);
    CHECK(r.outcome==StockOutcomeAdvance && !r.marker && !(UINT32)FIELD(UINT64,Rax) && !(UINT32)regs[0] && !(UINT32)regs[1] && !(UINT32)regs[2]);
    /* A declared-empty leaf reads zero; in 64-bit code the upper halves clear. */
    long_mode(); FIELD(UINT64,Rip)=0xfffff80000002310ull;
    FIELD(UINT64,Rax)=upper|0x8000000au; regs[0]=regs[1]=regs[2]=upper|0xfeedu; stopped(0x72,0,2);
    CHECK(stock_exit_cpuid(vmcb,regs,0,0,1).outcome==StockOutcomeAdvance && !FIELD(UINT64,Rax) && !regs[0] && !regs[1] && !regs[2]);
    /* CPL3 CPUID is served; CPL1 is not. */
    FIELD(UINT8,0x4cb)=3; FIELD(UINT64,Rax)=0; stopped(0x72,0,2); CHECK(stock_exit_cpuid(vmcb,regs,0,0,1).outcome==StockOutcomeAdvance && FIELD(UINT64,Rax)==6);
    FIELD(UINT8,0x4cb)=1; FIELD(UINT64,Rax)=0; stopped(0x72,0,2); snapshot(); CHECK(terminal(stock_exit_cpuid(vmcb,regs,0,0,1),"INSTRUCTION EXIT ABOVE CPL0"));
    FIELD(UINT8,0x4cb)=0;
    /* A leaf outside every row reads zero in all four registers and the
     * instruction retires; the neighbouring listed leaf does not. In 64-bit
     * code the upper halves clear, at CPL 0 and 3. */
    static const UINT32 outside[]={0x00010000u,0x20000000u,0x40010000u,0x80860000u,0x8fffffffu,0xc0000000u,0xffffffffu};
    for (unsigned i=0;i<sizeof(outside)/sizeof(outside[0]);++i) {
        FIELD(UINT8,0x4cb)=i&1?3:0; FIELD(UINT64,Rip)=0xfffff80000002310ull;
        FIELD(UINT64,Rax)=upper|outside[i]; regs[0]=regs[1]=regs[2]=upper|0xfeedu; regs[9]=upper; stopped(0x72,0,2);
        r=stock_exit_cpuid(vmcb,regs,0,0,1);
        CHECK(r.outcome==StockOutcomeAdvance && cpu_marker(r,"CPUID:ZERO"));
        CHECK(!FIELD(UINT64,Rax) && !regs[0] && !regs[1] && !regs[2] && regs[9]==upper);
        CHECK(!stock_exit_complete(vmcb,Nrips,r,&ev,&apic,&stock_inject_vec) && FIELD(UINT64,Rip)==0xfffff80000002312ull);
    }
    FIELD(UINT8,0x4cb)=0;
    FIELD(UINT64,Rax)=0x80000000u; stopped(0x72,0,2); r=stock_exit_cpuid(vmcb,regs,0,0,1);
    CHECK(r.outcome==StockOutcomeAdvance && !r.marker && FIELD(UINT64,Rax)==0x80000008u);
    /* Legacy operands keep the invisible upper halves. */
    FIELD(UINT16,Cs+2)=0x9b; FIELD(UINT64,Rip)=0x2310;
    FIELD(UINT64,Rax)=upper|0x20000000u; regs[0]=regs[1]=regs[2]=upper|0xfeedu; stopped(0x72,0,2);
    CHECK(stock_exit_cpuid(vmcb,regs,0,0,1).outcome==StockOutcomeAdvance &&
          FIELD(UINT64,Rax)==upper && regs[0]==upper && regs[1]==upper && regs[2]==upper);
    FIELD(UINT16,Cs+2)=0x29b;
    /* The preconditions hold for such a leaf as for any other. */
    FIELD(UINT64,Rax)=0x20000000u; stopped(0x72,0,2);
    FIELD(UINT32,0x88)=1u<<31; snapshot(); CHECK(terminal(stock_exit_cpuid(vmcb,regs,0,0,1),"INSTRUCTION EXIT WITH EVENT")); FIELD(UINT32,0x88)=0;
    FIELD(UINT64,Flags)=0x20002; snapshot(); CHECK(terminal(stock_exit_cpuid(vmcb,regs,0,0,1),"INSTRUCTION EXIT WITH DEBUG STATE")); FIELD(UINT64,Flags)=2;
    /* A diagnostic-wire request comes first: it is answered in RAX and R10,
     * and EBX, ECX and EDX are not written. The same R10 and R11 with another
     * leaf are no request. */
    FIELD(UINT64,Rax)=1; regs[0]=upper; regs[1]=stock_wire_pack(HV_WIRE_SLOT_SESSION,0,0); regs[2]=HV_WIRE_CLASS_DIAG;
    regs[6]=HV_WIRE_VERSION; regs[8]=HV_WIRE_SENTINEL; regs[9]=0x77; stopped(0x72,0,2);
    r=stock_exit_cpuid(vmcb,regs,0,0,1);
    CHECK(r.outcome==StockOutcomeAdvance && !r.marker && FIELD(UINT64,Rax)==HV_WIRE_ACK && regs[8]==HV_WIRE_ACCEPTED &&
          regs[0]==upper && regs[1]==stock_wire_pack(HV_WIRE_SLOT_SESSION,0,0) && regs[2]==HV_WIRE_CLASS_DIAG);
    FIELD(UINT64,Rax)=0x20000000u; regs[8]=HV_WIRE_SENTINEL; stopped(0x72,0,2);
    r=stock_exit_cpuid(vmcb,regs,0,0,1);
    CHECK(r.outcome==StockOutcomeAdvance && !FIELD(UINT64,Rax) && !regs[1] && regs[8]==HV_WIRE_SENTINEL);
    /* Preconditions: interrupted delivery, queued event, VM, bad nRIP. An
     * interrupt shadow and TF are none: the completion handles both
     * (stock_step_trap_test.c). */
    FIELD(UINT64,Rax)=0; stopped(0x72,0,2);
    FIELD(UINT32,0x68)=1; CHECK(stock_exit_cpuid(vmcb,regs,0,0,1).outcome==StockOutcomeAdvance); FIELD(UINT32,0x68)=0; FIELD(UINT64,Rax)=0;
    FIELD(UINT32,0x88)=1u<<31; snapshot(); CHECK(terminal(stock_exit_cpuid(vmcb,regs,0,0,1),"INSTRUCTION EXIT WITH EVENT")); FIELD(UINT32,0x88)=0;
    FIELD(UINT32,0xa8)=1u<<31; snapshot(); CHECK(terminal(stock_exit_cpuid(vmcb,regs,0,0,1),"INSTRUCTION EXIT WITH EVENT")); FIELD(UINT32,0xa8)=0;
    FIELD(UINT64,Flags)=0x102; CHECK(stock_exit_cpuid(vmcb,regs,0,0,1).outcome==StockOutcomeAdvance); FIELD(UINT64,Flags)=2; FIELD(UINT64,Rax)=0;
    FIELD(UINT64,Flags)=0x20002; snapshot(); CHECK(terminal(stock_exit_cpuid(vmcb,regs,0,0,1),"INSTRUCTION EXIT WITH DEBUG STATE")); FIELD(UINT64,Flags)=2;
    FIELD(UINT64,Flags)=0x10002; CHECK(stock_exit_cpuid(vmcb,regs,0,0,1).outcome==StockOutcomeAdvance); FIELD(UINT64,Flags)=2; /* RF is no refusal */
    FIELD(UINT64,Rax)=0; stopped(0x72,0,1); snapshot(); CHECK(terminal(stock_exit_cpuid(vmcb,regs,0,0,1),"NRIP OUT OF RANGE"));
    stopped(0x72,0,16); snapshot(); CHECK(terminal(stock_exit_cpuid(vmcb,regs,0,0,1),"NRIP OUT OF RANGE"));
    FIELD(UINT64,NextRip)=0x0000900000000000ull; snapshot(); CHECK(terminal(stock_exit_cpuid(vmcb,regs,0,0,1),"NRIP OUT OF RANGE")); /* far away */
    /* The last instruction of the lower canonical half, of the 32-bit address
     * space (nRIP with and without the carry) and of a segment, at CPL 3: it
     * completes, and the next RIP is left to the processor's fetch. */
    { static const struct { UINT64 ip, next, want; UINT16 cs; UINT32 limit; } edge[]={
          {0x7ffffffffffeull,0x800000000000ull,0x800000000000ull,0x2fb,0xffffffffu},
          {0xfffffffeull,0x100000000ull,0,0x4fb,0xffffffffu},
          {0xfffffffeull,0,0,0x4fb,0xffffffffu},
          {0x1ffeull,0x2000,0x2000,0x4fb,0x1fff}};
      for (unsigned i=0;i<sizeof(edge)/sizeof(edge[0]);++i) {
          FIELD(UINT8,0x4cb)=3; FIELD(UINT16,Cs+2)=edge[i].cs; FIELD(UINT32,Cs+4)=edge[i].limit;
          FIELD(UINT64,Rip)=edge[i].ip; FIELD(UINT64,Rax)=0; stopped(0x72,0,2); FIELD(UINT64,NextRip)=edge[i].next;
          r=stock_exit_cpuid(vmcb,regs,0,0,1);
          CHECK(r.outcome==StockOutcomeAdvance && (UINT32)FIELD(UINT64,Rax)==6);
          CHECK(!stock_exit_complete(vmcb,Nrips,r,&ev,&apic,&stock_inject_vec));
          CHECK(FIELD(UINT64,Rip)==edge[i].want && !ev.queued);
      } }

    /* MOV to CR4 before long mode: every legacy GPR number (incl. VMCB RSP). */
    CHECK(cold());
    FIELD(UINT64,Rip)=0x2310;
    volatile UINT64 *legacy[]={&FIELD(UINT64,Rax),&regs[1],&regs[2],&regs[0],&FIELD(UINT64,Rsp),&regs[3],&regs[4],&regs[5]};
    for (unsigned i=0;i<8;++i) {
        UINT64 cr4=i&1?0x660:0x640;
        *legacy[i]=upper|cr4; stopped(0x14,(UINT64_C(1)<<63)|i,3);
        r=stock_exit_cr(vmcb,regs,&tpr);
        CHECK(r.outcome==StockOutcomeAdvance && FIELD(UINT64,Cr4)==cr4 && FIELD(UINT8,TlbControl)==1);
    }
    stopped(0x14,0,3); snapshot(); CHECK(terminal(stock_exit_cr(vmcb,regs,&tpr),"CR4 EXITINFO1"));
    stopped(0x14,(UINT64_C(1)<<63)|8,3); snapshot(); CHECK(terminal(stock_exit_cr(vmcb,regs,&tpr),"CR4 EXITINFO1")); /* R8 in legacy mode */
    stopped(0x14,UINT64_C(1)<<63,2); snapshot(); CHECK(terminal(stock_exit_cr(vmcb,regs,&tpr),"NRIP OUT OF RANGE")); /* MOV CR is 3+ bytes */
    long_mode(); FIELD(UINT64,Rip)=0xfffff80000002310ull;
    regs[13]=0x6b8; stopped(0x14,(UINT64_C(1)<<63)|15,4); CHECK(stock_exit_cr(vmcb,regs,&tpr).outcome==StockOutcomeAdvance && FIELD(UINT64,Cr4)==0x6b8);
    regs[13]=0x6f8; stopped(0x14,(UINT64_C(1)<<63)|15,4); FIELD(UINT64,Flags)=0x10002; /* restarted after a fault: RF */
    CHECK(stock_exit_cr(vmcb,regs,&tpr).outcome==StockOutcomeAdvance && FIELD(UINT64,Cr4)==0x6f8);
    regs[13]=0x6b8; stopped(0x14,(UINT64_C(1)<<63)|15,4); FIELD(UINT64,Flags)=0x20002; snapshot();
    CHECK(terminal(stock_exit_cr(vmcb,regs,&tpr),"INSTRUCTION EXIT WITH DEBUG STATE"));
    FIELD(UINT64,Flags)=2; CHECK(stock_exit_cr(vmcb,regs,&tpr).outcome==StockOutcomeAdvance && FIELD(UINT64,Cr4)==0x6b8);
    /* Every CR4 bit flipped alone, in 64-bit, compatibility and protected
     * mode (APM vol. 2 pp. 509-510, Table 14-5 on p. 975; vol. 3 p. 1753).
     * The bits of the virtual CPU may change, TSD and PCE among them, PAE
     * only outside long mode; every other bit is #GP(0) and changes
     * nothing. Outside 64-bit code bits 63:32 of the register do not count. */
    for (unsigned mode=0;mode<3;++mode) for (unsigned at=0;at<64;++at) {
        const UINT64 old=0x6b8, want=old^(UINT64_C(1)<<at);
        FIELD(UINT64,Cr0)=mode==2?0x33u:0x80000033u;
        FIELD(UINT64,GuestEfer)=mode==2?SVME:SVME|0xd01;
        FIELD(UINT16,Cs+2)=mode==0?0x29b:0xc9b;
        FIELD(UINT64,Rip)=mode==0?0xfffff80000002310ull:0x2310;
        FIELD(UINT64,Cr4)=old; FIELD(UINT64,Rax)=want; stopped(0x14,UINT64_C(1)<<63,3); snapshot();
        r=stock_exit_cr(vmcb,regs,&tpr);
        if (at>=32 && mode) CHECK(r.outcome==StockOutcomeAdvance && FIELD(UINT64,Cr4)==old && !FIELD(UINT8,TlbControl));
        else if (at<32 && ((0x7dcu>>at)&1 || (at==5 && mode==2)))
            CHECK(r.outcome==StockOutcomeAdvance && FIELD(UINT64,Cr4)==want && FIELD(UINT8,TlbControl)==1);
        else CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 && cpu_marker(r,"CR4:GP") && unchanged());
    }
    long_mode(); FIELD(UINT64,Rip)=0xfffff80000002310ull;
    /* CR8 write, the one CR8 exit left (requested only while the xAPIC TPR
     * has a sub-class): the class from the register, the sub-class cleared,
     * the register untouched; 64-bit code only. Reserved bits are #GP(0), as
     * they are when the write is not intercepted. */
    tpr=0xd7; FIELD(UINT64,Rax)=3; stopped(0x18,UINT64_C(1)<<63,3);
    CHECK(stock_exit_cr(vmcb,regs,&tpr).outcome==StockOutcomeAdvance && tpr==0x30 && FIELD(UINT64,Rax)==3);
    tpr=0xd7; regs[6]=0xf; stopped(0x18,(UINT64_C(1)<<63)|8,4);
    CHECK(stock_exit_cr(vmcb,regs,&tpr).outcome==StockOutcomeAdvance && tpr==0xf0 && regs[6]==0xf);
    tpr=0xd7; FIELD(UINT64,Rax)=0x10; stopped(0x18,UINT64_C(1)<<63,3); snapshot();
    r=stock_exit_cr(vmcb,regs,&tpr);
    CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 && cpu_marker(r,"CR8:GP") && unchanged());
    FIELD(UINT64,Rax)=upper|3; snapshot(); r=stock_exit_cr(vmcb,regs,&tpr);
    CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 && cpu_marker(r,"CR8:GP") && unchanged());
    FIELD(UINT64,Rax)=3;
    FIELD(UINT16,Cs+2)=0x9b; stopped(0x18,UINT64_C(1)<<63,3); snapshot(); CHECK(terminal(stock_exit_cr(vmcb,regs,&tpr),"CR8 OUTSIDE LONG MODE"));
    FIELD(UINT16,Cs+2)=0x29b;
    /* A CR code the board never requests has no emulation here; that
     * includes every CR8 read (the processor answers it from V_TPR). */
    static const UINT64 other_cr[]={0x00,0x03,0x04,0x08,0x10,0x13,0x65,0x90,0x93,0x94};
    for (unsigned i=0;i<sizeof(other_cr)/sizeof(other_cr[0]);++i) {
        stopped(other_cr[i],UINT64_C(1)<<63,3); snapshot(); CHECK(terminal(stock_exit_cr(vmcb,regs,&tpr),"CR ACCESS WITHOUT HANDLER"));
    }

    /* MOV DR: DR6/DR7 live in the VMCB; DR0-3 read zero and drop writes. */
    FIELD(UINT64,Dr6)=0xffff0ff0u; FIELD(UINT64,Dr7)=0x400;
    regs[1]=~UINT64_C(0); stopped(0x26,1,3); CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && regs[1]==0xffff0ff0u);
    regs[1]=~UINT64_C(0); stopped(0x27,1,3); CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && regs[1]==0x400);
    for (unsigned n=0;n<6;++n) if (n!=4 && n!=5) { regs[2]=~UINT64_C(0); stopped(0x20+n,2,3); CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && !regs[2]); }
    regs[0]=0xffff4ff1u; stopped(0x36,3,3); CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && FIELD(UINT64,Dr6)==0xffff4ff1u);
    regs[0]=0x2400; stopped(0x37,3,3); CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && FIELD(UINT64,Dr7)==0x2400);
    regs[0]=0xfffff80012345678ull; stopped(0x30,3,3); snapshot();
    CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && unchanged()); /* DR0 write dropped */
    regs[0]=0x401; stopped(0x37,3,3); snapshot(); CHECK(terminal(stock_exit_dr(vmcb,regs),"DEBUG BREAKPOINT"));
    stopped(0x34,3,3); snapshot(); CHECK(terminal(stock_exit_dr(vmcb,regs),"DR4/DR5"));
    stopped(0x35,3,3); snapshot(); CHECK(terminal(stock_exit_dr(vmcb,regs),"DR4/DR5"));
    static const UINT64 high_dr[]={0x28,0x2f,0x38,0x3f};
    for (unsigned i=0;i<4;++i) { stopped(high_dr[i],3,3); snapshot(); CHECK(terminal(stock_exit_dr(vmcb,regs),"DR8-DR15 ACCESS")); }

    /* Outside 64-bit code MOV DRn moves 32 bits (APM vol. 3 p. 1754) and the
     * register's upper half is undefined (vol. 1 §3.4.5): compatibility
     * mode, legacy protected mode, and legacy mode with the L bit, which is
     * reserved there, also with EFER.LME set and LMA clear. */
    static const struct { UINT64 efer; UINT16 cs; } narrow[]={{SVME|0xd01,0xc9b},{SVME,0xc9b},{SVME,0x29b},{SVME|0x100,0x29b}};
    for (unsigned i=0;i<sizeof narrow/sizeof narrow[0];++i) {
        FIELD(UINT64,GuestEfer)=narrow[i].efer; FIELD(UINT16,Cs+2)=narrow[i].cs;
        FIELD(UINT64,Dr6)=0xffff0ff0u; FIELD(UINT64,Dr7)=0x400;
        regs[0]=UINT64_C(0xdeadbeefffff4ff1); stopped(0x36,3,3);
        CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && FIELD(UINT64,Dr6)==0xffff4ff1u);
        regs[0]=UINT64_C(0xdeadbeef00002400); stopped(0x37,3,3);
        CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && FIELD(UINT64,Dr7)==0x2400);
        regs[1]=~UINT64_C(0); stopped(0x26,1,3);
        CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && regs[1]==0xffff4ff1u);
        regs[1]=~UINT64_C(0); stopped(0x27,1,3);
        CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && regs[1]==0x2400);
    }
    /* 64-bit code takes the whole register. A processor raises #GP for ones
     * above bit 31 before the intercept, so the handler does not mask them. */
    FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT16,Cs+2)=0x29b;
    regs[0]=UINT64_C(0x1ffff4ff1); stopped(0x36,3,3);
    CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && FIELD(UINT64,Dr6)==UINT64_C(0x1ffff4ff1));
    regs[0]=UINT64_C(0x100002400); stopped(0x37,3,3);
    CHECK(stock_exit_dr(vmcb,regs).outcome==StockOutcomeAdvance && FIELD(UINT64,Dr7)==UINT64_C(0x100002400));
    FIELD(UINT64,Dr6)=0xffff0ff0u; FIELD(UINT64,Dr7)=0x400;

    /* RDTSC writes EDX:EAX whole. */
    FIELD(UINT64,Rax)=upper; regs[2]=upper; stopped(0x6e,0,2);
    static const StockMsrBank reset_bank={0};
    CHECK(stock_exit_rdtsc(vmcb,regs,&reset_bank,UINT64_C(0x123456789abcdef0)).outcome==StockOutcomeAdvance &&
          FIELD(UINT64,Rax)==0x9abcdef0u && regs[2]==0x12345678u);

    /* Exception intercepts re-inject the same vector at the saved RIP, with
     * an error code only where the vector defines one. The handler changes
     * no guest state: CR2 keeps its value whatever EXITINFO2 holds and RIP
     * does not move, for every vector. */
    FIELD(UINT64,Rip)=0xfffff80000003000ull; FIELD(UINT64,0x640)=0x1234;
    FIELD(UINT64,ExitCode)=0x4d; FIELD(UINT64,Info1)=0x2; FIELD(UINT64,Info2)=0xffff978b15200000ull;
    r=stock_exit_exception(vmcb);
    CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==2 && !r.marker &&
          FIELD(UINT64,0x640)==0x1234 && FIELD(UINT64,Rip)==0xfffff80000003000ull);
    CHECK(!stock_exit_complete(vmcb,Nrips,r,&ev,&apic,&stock_inject_vec) && !stock_event_enter(&ev,vmcb,&apic) &&
          FIELD(UINT32,0xa8)==(13u|(3u<<8)|(1u<<11)|(1u<<31)) && FIELD(UINT32,0xac)==2);
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; stock_inject_vec=0xffffffffu;
    CHECK(!stock_event_exited(&ev,vmcb,&apic) && !FIELD(UINT32,0xa8) && !ev.submitted && !ev.queued);
    FIELD(UINT64,ExitCode)=0x46; FIELD(UINT64,Info1)=0x55; r=stock_exit_exception(vmcb);
    CHECK(r.outcome==StockOutcomeInject && r.vector==6 && !r.has_error && FIELD(UINT64,0x640)==0x1234);
    CHECK(!stock_exit_complete(vmcb,Nrips,r,&ev,&apic,&stock_inject_vec) && !stock_event_enter(&ev,vmcb,&apic) &&
          FIELD(UINT32,0xa8)==(6u|(3u<<8)|(1u<<31)) && FIELD(UINT32,0xac)==0);
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; stock_inject_vec=0xffffffffu;
    CHECK(!stock_event_exited(&ev,vmcb,&apic) && !FIELD(UINT32,0xa8) && !ev.submitted && !ev.queued);
    { static UINT8 before[EFI_PAGE_SIZE];
      for (unsigned vec=0;vec<32;++vec) {
          FIELD(UINT64,ExitCode)=0x40+vec; memcpy(before,vmcb,sizeof before); r=stock_exit_exception(vmcb);
          CHECK(r.outcome==StockOutcomeInject && r.vector==vec && r.has_error==stock_exception_rows[vec].has_error);
          CHECK(!memcmp(before,vmcb,sizeof before));
      } }
    FIELD(UINT64,ExitCode)=0x60; snapshot(); CHECK(terminal(stock_exit_exception(vmcb),"EXCEPTION VECTOR"));

    /* Features outside the virtual CPU are undefined opcodes for the guest:
     * #UD, named, no state change. XSETBV with CR4.OSXSAVE set contradicts
     * the CR4 policy and stops instead. */
    snapshot();
    r=stock_exit_svm_insn(); CHECK(r.outcome==StockOutcomeInject && r.vector==6 && !r.has_error && cpu_marker(r,"SVM:UD"));
    r=stock_exit_vmmcall(); CHECK(r.outcome==StockOutcomeInject && r.vector==6 && cpu_marker(r,"VMMCALL:UD"));
    r=stock_exit_rdtscp(); CHECK(r.outcome==StockOutcomeInject && r.vector==6 && cpu_marker(r,"RDTSCP:UD"));
    r=stock_exit_xsetbv(vmcb); CHECK(r.outcome==StockOutcomeInject && r.vector==6 && cpu_marker(r,"XSETBV:UD") && unchanged());
    CHECK(!stock_exit_complete(vmcb,Nrips,r,&ev,&apic,&stock_inject_vec) && !stock_event_enter(&ev,vmcb,&apic) &&
          FIELD(UINT32,0xa8)==(6u|(3u<<8)|(1u<<31)) && FIELD(UINT64,Rip)==0xfffff80000003000ull);
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; stock_inject_vec=0xffffffffu;
    CHECK(!stock_event_exited(&ev,vmcb,&apic) && !FIELD(UINT32,0xa8) && !ev.submitted && !ev.queued);
    FIELD(UINT64,Cr4)|=1u<<18; snapshot(); CHECK(terminal(stock_exit_xsetbv(vmcb),"XSETBV WITH OSXSAVE"));
    FIELD(UINT64,Cr4)&=~(UINT64)(1u<<18);
    /* RSM, RDPRU, MONITOR/MONITORX and MWAIT/MWAITX: the same #UD. Taken
     * behind an STI, neither the handler nor the completion touches RIP or
     * the interrupt shadow; the next entry carries vector 6 without an error
     * code. */
    { static StockExitResult (*const absent[])(void)={stock_exit_rsm,stock_exit_rdpru,stock_exit_monitor,stock_exit_mwait};
      static const char *const marks[]={"RSM:UD","RDPRU:UD","MONITOR:UD","MWAIT:UD"};
      FIELD(UINT32,0x68)=1;
      for (unsigned i=0;i<4;++i) {
          snapshot(); r=absent[i]();
          CHECK(r.outcome==StockOutcomeInject && r.vector==6 && !r.has_error && cpu_marker(r,marks[i]) && unchanged());
          CHECK(!stock_exit_complete(vmcb,Nrips,r,&ev,&apic,&stock_inject_vec) && !stock_event_enter(&ev,vmcb,&apic) &&
                FIELD(UINT32,0xa8)==(6u|(3u<<8)|(1u<<31)) && FIELD(UINT64,Rip)==0xfffff80000003000ull &&
                FIELD(UINT32,0x68)==1);
          FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; stock_inject_vec=0xffffffffu;
          CHECK(!stock_event_exited(&ev,vmcb,&apic) && !FIELD(UINT32,0xa8) && !ev.submitted && !ev.queued);
      }
      FIELD(UINT32,0x68)=0; }

    /* Carry a reserved-bit MOV CR8 all the way to the next entry. The
     * diagnostic name is optional, the precise fault and priority are not. */
    CHECK(cold());
    long_mode();
    memset(&ev,0,sizeof ev);
    apic.tpr=0xd7;
    FIELD(UINT64,Rip)=0xfffff80000002310ull;
    FIELD(UINT64,Rax)=0x10;
    stopped(0x18,UINT64_C(1)<<63,4);
    r=stock_exit_cr(vmcb,regs,&apic.tpr);
    CHECK(r.outcome==StockOutcomeInject && cpu_marker(r,"CR8:GP"));
    CHECK(!stock_exit_complete(vmcb,Nrips,r,&ev,&apic,&stock_inject_vec) && !stock_event_enter(&ev,vmcb,&apic));
    CHECK(FIELD(UINT64,0xa8)==(13u|(3u<<8)|(1u<<11)|(1u<<31)));
    CHECK(FIELD(UINT64,Rip)==0xfffff80000002310ull && FIELD(UINT64,Rax)==0x10 && apic.tpr==0xd7);
    CHECK(poison_kept());
#ifdef _MSC_VER
    CHECK(!captured());
#endif
    puts("stock cpu exit: PASS (policy controls; CPUID table and the machine's leaves, zero outside, wire first; CR4/CR8; DR; exceptions re-injected; absent features #UD)");
    return 0;
}
