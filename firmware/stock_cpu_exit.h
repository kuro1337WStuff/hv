/** @file Stopped, ordinary single-BSP CPU for the cold stock OVMF board.
 * AMD APM vol. 2 §§15.5–15.11, Appendix B; vol. 3 CPUID, MOV CR, RDMSR,
 * WRMSR. State is the guest VMCB plus RunGprGuest's private integer bank.
 * An unsupported operation stops at its faulting instruction: not #GP
 * injection, dummy data, a host MSR/I/O operation or a successful resume.
 */
#ifndef HV_STOCK_CPU_EXIT_H
#define HV_STOCK_CPU_EXIT_H
#include "stock_gpr.h"
#include "stock_xapic.h"

#define STOCK_CPU_SIGNATURE 0x00020f32u /* virtual FMS, also cold EDX */
/* FPU, MSR, PAE, CX8, APIC, CMOV, FXSR, SSE, SSE2. AMD's extended
 * EDX repeats the shared features, not SSE/SSE2; its bits 20/29 are NX/LM. */
#define STOCK_CPU_BASIC_EDX 0x07008361u
#define STOCK_CPU_EXT_EDX   0x21108361u
#define STOCK_CPU_CR4       0x660u /* VTF: PAE, MCE, OSFXSR, OSXMMEXCPT */
#define STOCK_CPU_EFER      (SVME|0xd00ull) /* LME, LMA, NXE; SVME internal only */
#define STOCK_CPU_VECTOR3   (0x0fu|(3u<<14)|(1u<<18)|(1u<<19)|(1u<<22)|(1u<<24)|(0x3fu<<26))
#define STOCK_CPU_VECTOR4   0x7fffu /* VMRUN through RDPRU, no post-write traps */

/* Cold BSP admission only. The caller also owns CPU identity, actual host
 * SVM/XSAVE/debug/interrupt/GDT admission and lifetime of the BSP. No host
 * CPUID word is returned as a guest leaf. A non-SEV VMLOAD does not switch
 * TSC_AUX and there is no RDPID intercept: require the actual dedicated
 * BSP's auxiliary value to equal the board's ID. Refuse when we cannot
 * check it. All explicit TSC/TSC_AUX and RDTSCP accesses remain denied. */
#ifdef _MSC_VER
static inline int stock_cpu_host_ready(UINT32 *vector5)
{
    int h[4];
    __cpuid(h,0);
    if (!vector5 || (UINT32)h[0]<7 || h[1]!=0x68747541 || h[3]!=0x69746e65 || h[2]!=0x444d4163) return 0;
    __cpuid(h,1);
    if (((UINT32)h[3]&(STOCK_CPU_BASIC_EDX|0x80u))!=(STOCK_CPU_BASIC_EDX|0x80u)) return 0;
    __cpuidex(h,7,0);
    UINT32 mask=(h[1]&(1u<<10))?(1u<<2):0; /* INVPCID */
    int rdpid=(h[2]&(1u<<22))!=0;
    __cpuid(h,(int)0x80000000u);
    if ((UINT32)h[0]<0x8000000au) return 0;
    __cpuid(h,(int)0x80000001u);
    if (((UINT32)h[3]&STOCK_CPU_EXT_EDX)!=STOCK_CPU_EXT_EDX || !(h[2]&4) ||
        (!rdpid && !(h[3]&(1u<<27)))) return 0;
    __cpuid(h,(int)0x80000008u);
    if (h[1]&(1u<<3)) mask|=1u; /* INVLPGB */
    __cpuid(h,(int)0x8000000au);
    if ((h[3]&0x89)!=0x89 || (UINT32)h[1]<2 || ((mask&1) && !(h[3]&(1u<<24)))) return 0;
    if (h[3]&(1u<<24)) mask|=1u<<4; /* TLBSYNC intercept present */
    if (__readmsr(0xc0000103u)!=0) return 0;
    *vector5=mask;
    return 1;
}
#endif

/** On a private cold VMCB. Use the all-ones IOPM/MSRPM covering the entire
 * architectural maps; guest writes to either allocation must be impossible.
 * CR0/3 and descriptor tables execute normally under NPT. CR8 cannot touch
 * physical TPR or silently diverge from the board MMIO TPR. Physical events,
 * all DR accesses, RDTSC, performance counters, SVM, global cache operations
 * and unhandled modes stop; MCOMMIT is disabled by guest EFER. */
static inline void stock_cpu_controls(UINT8 *vmcb, UINT32 vector5)
{
    FIELD(UINT32,0)=(1u<<8)|(1u<<20)|(1u<<24); /* CR8 read, CR4/CR8 writes */
    FIELD(UINT32,4)=0xffffffffu;
    FIELD(UINT32,Exceptions)=0xffffffffu;
    FIELD(UINT32,Intercepts)=STOCK_CPU_VECTOR3;
    FIELD(UINT32,SvmIntercepts)=STOCK_CPU_VECTOR4;
    FIELD(UINT32,0x14)=vector5;
}

/** Cheap per-entry check. vector5 is the immutable result of BSP admission.
 * Caller separately owns the NPT, full-flush policy, XSAVE and backing. */
static inline int stock_cpu_controls_ready(UINT8 *vmcb, UINT32 vector5)
{
    return vmcb && !(vector5&~0x15u) && (!(vector5&1) || (vector5&16)) &&
           FIELD(UINT32,0)==((1u<<8)|(1u<<20)|(1u<<24)) && FIELD(UINT32,4)==0xffffffffu &&
           FIELD(UINT32,Exceptions)==0xffffffffu && FIELD(UINT32,Intercepts)==STOCK_CPU_VECTOR3 &&
           FIELD(UINT32,SvmIntercepts)==STOCK_CPU_VECTOR4 && FIELD(UINT32,0x14)==vector5 &&
           FIELD(UINT64,IopmPa)==(UINTN)vmcb+Iopm*EFI_PAGE_SIZE &&
           FIELD(UINT64,MsrpmPa)==(UINTN)vmcb+Msrpm*EFI_PAGE_SIZE &&
           FIELD(UINT64,NpEnable)==1 && FIELD(UINT32,Asid)==1 &&
           FIELD(UINT32,IntControl)==(1u<<24) && FIELD(UINT64,0xb8)==0 && FIELD(UINT32,0xc0)==0 &&
           !(FIELD(UINT64,GuestEfer)&~STOCK_CPU_EFER) && (FIELD(UINT64,GuestEfer)&SVME) &&
           !(FIELD(UINT64,Cr4)&~(UINT64)STOCK_CPU_CR4);
}

/* A 32-bit result clears the high half in 64-bit code. Preserve the
 * invisible high half when the architectural operand is a legacy E-register. */
static inline void stock_cpu_put32(volatile UINT64 *reg, UINT32 value, int wide)
{
    *reg=wide ? value : (*reg&0xffffffff00000000ull)|value;
}

/** One fresh stopped instruction exit on an admitted BSP. Only CPUID, MSR
 * and MOV-to-CR4 have retirement semantics here. Hardware NRIPS (and MOV
 * decode assists) supply the operand/length, never a firmware site table.
 * Never consume unspecified EXITINFO fields. Unsupported debug, interrupt
 * shadow or interrupted delivery is terminal, not silently discarded. */
static inline int stock_cpu_exit(UINT8 *vmcb, UINT64 frame[14])
{
    if (!vmcb || !frame || FIELD(UINT8,0x4cb)!=0 || (FIELD(UINT32,0x88)&(1u<<31)) ||
        (FIELD(UINT32,0xa8)&(1u<<31)) || (FIELD(UINT32,0x68)&1) ||
        (FIELD(UINT64,Flags)&0x30100u) || (FIELD(UINT64,Dr7)&0xff)) return 0;
    UINT64 ip=FIELD(UINT64,Rip), next=FIELD(UINT64,NextRip), code=FIELD(UINT64,ExitCode);
    UINT64 efer=FIELD(UINT64,GuestEfer);
    int wide=(FIELD(UINT16,Cs+2)&0x200)!=0;
    if ((wide && (!(efer&0x400) || (next>>47!=0 && next>>47!=0x1ffffu))) ||
        (!wide && next>FIELD(UINT32,Cs+4)) || next<=ip || next-ip>15 || next-ip<(code==0x14?3u:2u)) return 0;
    if (code==0x72) {
        UINT32 a=0,b=0,c=0,d=0;
        /* Non-indexed leaves ignore incoming ECX. Keep the small explicit
         * virtual CPU (incl. the lab's own hypervisor ID, no PV facilities).
         * No MTRR, TSC, XSAVE, x2APIC, SEV, SVM, 1-GiB pages or host IDs.
         * PlatformAddressWidthFromCpuid uses its legacy 36-bit fallback. */
        switch ((UINT32)FIELD(UINT64,Rax)) {
        case 0: case 0x80000000u:
            a=(UINT32)FIELD(UINT64,Rax)+1; b=0x68747541; d=0x69746e65; c=0x444d4163; break;
        case 1: a=STOCK_CPU_SIGNATURE; b=1u<<16; c=1u<<31; d=STOCK_CPU_BASIC_EDX; break;
        case 0x80000001u: a=STOCK_CPU_SIGNATURE; d=STOCK_CPU_EXT_EDX; break;
        case 0x40000000u: a=0x40000000; b=0x614c7648; c=0x444d4162; d=0x74736554; break;
        default: return 0;
        }
        stock_cpu_put32(&FIELD(UINT64,Rax),a,wide); stock_cpu_put32(&frame[0],b,wide);
        stock_cpu_put32(&frame[1],c,wide); stock_cpu_put32(&frame[2],d,wide);
    } else if (code==0x7c) {
        UINT64 dir=FIELD(UINT64,Info1), value;
        UINT32 msr=(UINT32)frame[1];
        if (msr==MSR_EFER) {
            if (!(efer&SVME) || (efer&~STOCK_CPU_EFER)) return 0;
            value=efer&~SVME;
        } else if (msr==0x1b) value=STOCK_APIC_BASE|0x900u; /* enabled xAPIC, BSP 0 */
        else return 0;
        if (!dir) {
            stock_cpu_put32(&FIELD(UINT64,Rax),(UINT32)value,wide);
            stock_cpu_put32(&frame[2],(UINT32)(value>>32),wide);
        } else if (dir==1 && msr==MSR_EFER) {
            UINT64 requested=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
            if ((requested&~0xd00ull) || ((requested^value)&0x400) ||
                (((requested^value)&0x100) && (FIELD(UINT64,Cr0)&(1ull<<31)))) return 0;
            FIELD(UINT64,GuestEfer)=requested|SVME;
            if (requested!=value) FIELD(UINT8,TlbControl)=1;
        } else return 0;
    } else if (code==0x14) {
        /* APM Table 15-2: bit 63 plus four-bit register, unlike LMSW/CLTS.
         * The CR4 intercept is pre-effect; all normal CPU exceptions precede
         * it. Do not load the host CR4. Match legacy vs 64-bit MOV width. */
        UINT64 info=FIELD(UINT64,Info1);
        if ((info&~15ull)!=(1ull<<63) || (!wide && (info&8))) return 0;
        UINT64 value=*stock_cpu_gpr(vmcb,frame,(unsigned)(info&15));
        if (!wide) value=(UINT32)value;
        if ((value&~(UINT64)STOCK_CPU_CR4) || ((efer&0x400) && !(value&0x20))) return 0;
        if (value!=FIELD(UINT64,Cr4)) FIELD(UINT8,TlbControl)=1;
        FIELD(UINT64,Cr4)=value;
    } else return 0;
    FIELD(UINT64,Rip)=next;
    return 1;
}
#endif
