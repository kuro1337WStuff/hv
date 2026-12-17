/* Host-only authored VMCB exits. No privileged instructions, media or VM.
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
#include "../../firmware/stock_cpu_exit.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
typedef struct { UINT8 control[Pages*EFI_PAGE_SIZE]; UINT64 frame[14]; } Bsp;
static _Alignas(4096) Bsp one,other;

static void cold(Bsp *b)
{
    UINT8 *vmcb=b->control;
    memset(b,0,sizeof(*b));
    FIELD(UINT32,Cs+4)=0xffffffffu;
    FIELD(UINT64,GuestEfer)=SVME;
    FIELD(UINT64,Cr0)=0x60000010u;
    FIELD(UINT64,Dr7)=0x400;
    FIELD(UINT64,IopmPa)=(UINTN)vmcb+Iopm*EFI_PAGE_SIZE;
    FIELD(UINT64,MsrpmPa)=(UINTN)vmcb+Msrpm*EFI_PAGE_SIZE;
    FIELD(UINT64,NpEnable)=1; FIELD(UINT32,Asid)=1;
    FIELD(UINT32,IntControl)=1u<<24;
    stock_cpu_controls(vmcb,0x15);
}
static UINT8 *const vmcb=one.control;
static UINT64 *const regs=one.frame;

static void stopped(UINT64 code, UINT64 info, unsigned len)
{
    FIELD(UINT64,ExitCode)=code;
    FIELD(UINT64,Info1)=info;
    FIELD(UINT64,NextRip)=FIELD(UINT64,Rip)+len;
    FIELD(UINT8,TlbControl)=0;
}

/* A refusal must change neither guest state nor controls, including nRIP,
 * event state, guest GPRs and TLB invalidation request. */
static int refused(void)
{
    UINT64 save[512], frame[14];
    memcpy(save,vmcb,sizeof(save)); memcpy(frame,regs,sizeof(frame));
    return !stock_cpu_exit(vmcb,regs) && !memcmp(save,vmcb,sizeof(save)) && !memcmp(frame,regs,sizeof(frame));
}

int main(void)
{
    cold(&one); cold(&other);
    CHECK(stock_cpu_controls_ready(vmcb,0x15));
    const unsigned v3[]={0,1,2,3,14,15,18,19,22,24,26,27,28,29,30,31};
    for (unsigned i=0;i<sizeof(v3)/sizeof(v3[0]);++i) {
        FIELD(UINT32,Intercepts)^=1u<<v3[i]; CHECK(!stock_cpu_controls_ready(vmcb,0x15));
        FIELD(UINT32,Intercepts)^=1u<<v3[i];
    }
    for (unsigned i=0;i<15;++i) {
        FIELD(UINT32,SvmIntercepts)^=1u<<i; CHECK(!stock_cpu_controls_ready(vmcb,0x15));
        FIELD(UINT32,SvmIntercepts)^=1u<<i;
    }
    FIELD(UINT32,0x14)=1; CHECK(!stock_cpu_controls_ready(vmcb,1));
    FIELD(UINT32,0x14)=0x15;
    FIELD(UINT64,MsrpmPa)-=EFI_PAGE_SIZE; CHECK(!stock_cpu_controls_ready(vmcb,0x15));
    FIELD(UINT64,MsrpmPa)+=EFI_PAGE_SIZE;
    FIELD(UINT64,IopmPa)+=EFI_PAGE_SIZE; CHECK(!stock_cpu_controls_ready(vmcb,0x15));
    FIELD(UINT64,IopmPa)-=EFI_PAGE_SIZE;
    CHECK(stock_cpu_controls_ready(vmcb,0x15));

    /* Real/protected modes retain the hidden upper halves. Compare the
     * private vendor and non-indexed leaf semantics with nonzero input ECX. */
    const UINT64 upper=UINT64_C(0xcafeabcd00000000);
    FIELD(UINT64,Rip)=0x2310; FIELD(UINT64,Rax)=upper;
    regs[0]=regs[1]=regs[2]=upper|0xfeedu;
    stopped(0x72,~UINT64_C(0),2); CHECK(stock_cpu_exit(vmcb,regs));
    CHECK(FIELD(UINT64,Rax)==(upper|1) && regs[0]==(upper|0x68747541) &&
          regs[1]==(upper|0x444d4163) && regs[2]==(upper|0x69746e65) && FIELD(UINT64,Rip)==0x2312);
    FIELD(UINT64,Rax)=0x80000000u; stopped(0x72,0,2); CHECK(stock_cpu_exit(vmcb,regs));
    CHECK(FIELD(UINT64,Rax)==0x80000001u);
    FIELD(UINT64,Rax)=1; stopped(0x72,0,2); CHECK(stock_cpu_exit(vmcb,regs));
    CHECK(FIELD(UINT64,Rax)==STOCK_CPU_SIGNATURE && (UINT32)regs[0]==0x10000 &&
          (UINT32)regs[1]==0x80000000u && (UINT32)regs[2]==0x07008361u);
    FIELD(UINT64,Rax)=0x80000001u; stopped(0x72,0,2); CHECK(stock_cpu_exit(vmcb,regs));
    CHECK((UINT32)regs[1]==0 && (UINT32)regs[2]==0x21108361u);
    FIELD(UINT64,Rax)=0x8000000au; stopped(0x72,0,2); CHECK(refused());

    /* Real VTF programs CR4 before long mode. Exercise every legacy GPR
     * number (including VMCB RSP) without embedding an instruction site. */
    volatile UINT64 *legacy[]={&FIELD(UINT64,Rax),&regs[1],&regs[2],&regs[0],&FIELD(UINT64,Rsp),&regs[3],&regs[4],&regs[5]};
    for (unsigned i=0;i<8;++i) {
        UINT64 cr4=i&1?0x660:0x640;
        *legacy[i]=upper|cr4; stopped(0x14,(UINT64_C(1)<<63)|i,3);
        CHECK(stock_cpu_exit(vmcb,regs) && FIELD(UINT64,Cr4)==cr4 && FIELD(UINT8,TlbControl)==1);
    }
    stopped(0x14,0,3); CHECK(refused());
    stopped(0x14,(UINT64_C(1)<<63)|8,3); CHECK(refused());
    FIELD(UINT64,Rax)=0x40020; stopped(0x14,UINT64_C(1)<<63,3); CHECK(refused()); /* OSXSAVE */
    regs[1]=MSR_EFER; stopped(0x7c,0,2); CHECK(stock_cpu_exit(vmcb,regs));
    CHECK((UINT32)FIELD(UINT64,Rax)==0 && (UINT32)regs[2]==0);
    FIELD(UINT64,Rax)=0x100; stopped(0x7c,1,2); CHECK(stock_cpu_exit(vmcb,regs));
    CHECK(FIELD(UINT64,GuestEfer)==(SVME|0x100) && FIELD(UINT8,TlbControl)==1 &&
          *(UINT64 *)(other.control+GuestEfer)==SVME);
    FIELD(UINT64,Cr0)=0x80000033; FIELD(UINT64,GuestEfer)|=0x400; FIELD(UINT16,Cs+2)=0x29b;
    regs[2]=upper; FIELD(UINT64,Rax)=upper; stopped(0x7c,0,2); CHECK(stock_cpu_exit(vmcb,regs));
    CHECK(regs[2]==0 && FIELD(UINT64,Rax)==0x500);
    FIELD(UINT64,Rax)=0xd00; stopped(0x7c,1,2); CHECK(stock_cpu_exit(vmcb,regs));
    CHECK(FIELD(UINT64,GuestEfer)==(SVME|0xd00));
    const UINT64 bad_efer[]={0xc00,0x900,0x1d00,0xd01}; /* LME under PG, LMA, SVME, SCE */
    for (unsigned i=0;i<4;++i) { FIELD(UINT64,Rax)=bad_efer[i]; stopped(0x7c,1,2); CHECK(refused()); }
    regs[13]=0x620; stopped(0x14,(UINT64_C(1)<<63)|15,4); CHECK(stock_cpu_exit(vmcb,regs) && FIELD(UINT64,Cr4)==0x620);
    regs[13]=0x600; stopped(0x14,(UINT64_C(1)<<63)|15,4); CHECK(refused());
    regs[1]=0x1b; stopped(0x7c,0,2); CHECK(stock_cpu_exit(vmcb,regs));
    CHECK(FIELD(UINT64,Rax)==UINT64_C(0xfee00900) && regs[2]==0);
    stopped(0x7c,1,2); CHECK(refused()); /* no APIC relocation or x2 mode */
    const UINT32 unknown[]={0x10,0x277,0x2ff,0x802,MSR_HSAVE,0xc0010131u,0xc0000103u,0x40000020};
    for (unsigned i=0;i<sizeof(unknown)/sizeof(unknown[0]);++i) for (unsigned dir=0;dir<=1;++dir) {
        regs[1]=unknown[i]; stopped(0x7c,dir,2); CHECK(refused());
    }
    const UINT32 denied[]={0x6e,0x6f,0x78,0x80,0x87,0x8d,0x8e}; /* RDTSC/RDPMC/HLT/SVM/RDTSCP/XSETBV/RDPRU */
    for (unsigned i=0;i<sizeof(denied)/sizeof(denied[0]);++i) { stopped(denied[i],0,3); CHECK(refused()); }
    regs[1]=MSR_EFER; stopped(0x7c,2,2); CHECK(refused());
    stopped(0x7c,0,1); CHECK(refused()); stopped(0x7c,0,16); CHECK(refused());
    stopped(0x7c,0,2); FIELD(UINT32,0x88)=1u<<31; CHECK(refused()); FIELD(UINT32,0x88)=0;
    FIELD(UINT32,0x68)=1; CHECK(refused()); FIELD(UINT32,0x68)=0;
    FIELD(UINT8,0x4cb)=3; CHECK(refused()); FIELD(UINT8,0x4cb)=0;
    puts("stock BSP: private CPUID, pre-effect CR4, EFER and xAPIC base; unsupported exits unchanged");
    return 0;
}
