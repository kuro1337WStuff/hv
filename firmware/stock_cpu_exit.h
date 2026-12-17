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
#include "stock_hypercall.h"

#define STOCK_CPU_SIGNATURE 0x00020f32u /* virtual FMS, also cold EDX */
/* FPU, MSR, PAE, CX8, APIC, CMOV, FXSR, SSE, SSE2. AMD's extended
 * EDX repeats the shared features, not SSE/SSE2; its bits 20/29 are NX/LM. */
#define STOCK_CPU_BASIC_EDX 0x0789F3FDu
#define STOCK_CPU_BASIC_ECX (0x1u|0x200u|0x2000u|0x80000u|0x100000u|0x800000u)
#define STOCK_CPU_EXT_ECX 0x00000001u /* LAHF/SAHF */
#define STOCK_CPU_EXT_EDX   0x21108b61u
#define STOCK_CPU_CR4       0x6f8u /* DE, PAE, MCE, PGE, OSFXSR, OSXMMEXCPT */
#define STOCK_CPU_EFER      (SVME|0xd01ull) /* LME, LMA, NXE, SCE; SVME internal only */
/* VMCB 00Ch intercepts (AMD APM Vol. 2 Table B-1): INTR, NMI, SMI, INIT,
 * RDTSC, RDPMC, CPUID, RSM, INVD, HLT, INVLPGA, IOIO_PROT, MSR_PROT, task
 * switch, FERR_FREEZE and shutdown. Bits 16 and 17 are PUSHF and POPF.
 * Neither is requested: no handler retires EXITCODE 70h or 71h, so a single
 * guest POPF would stop the board. VMMCALL is 010h bit 1, already part of
 * STOCK_CPU_VECTOR4. */
#define STOCK_CPU_VECTOR3   (0x0fu|(3u<<14)|(1u<<18)|(1u<<19)|(1u<<22)|(1u<<24)|(0x3fu<<26))
_Static_assert(!(STOCK_CPU_VECTOR3 & (3u<<16)), "PUSHF/POPF intercepts have no handler");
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
static unsigned stock_inject_vec = 0xffffffffu;
static inline int stock_cpu_controls_ready(UINT8 *vmcb, UINT32 vector5)
{
    return vmcb && !(vector5&~0x15u) && (!(vector5&1) || (vector5&16)) &&
           FIELD(UINT32,0)==((1u<<8)|(1u<<20)|(1u<<24)) && FIELD(UINT32,4)==0xffffffffu &&
           FIELD(UINT32,Exceptions)==(0xffffffffu & ~(stock_inject_vec<32u ? (1u<<stock_inject_vec) : 0u)) && FIELD(UINT32,Intercepts)==STOCK_CPU_VECTOR3 &&
           FIELD(UINT32,SvmIntercepts)==STOCK_CPU_VECTOR4 && FIELD(UINT32,0x14)==vector5 &&
           FIELD(UINT64,IopmPa)==(UINTN)vmcb+Iopm*EFI_PAGE_SIZE &&
           FIELD(UINT64,MsrpmPa)==(UINTN)vmcb+Msrpm*EFI_PAGE_SIZE &&
           FIELD(UINT64,NpEnable)==1 && FIELD(UINT32,Asid)==1 &&
           (FIELD(UINT64,IntControl)==(1ull<<24) ||
            (((UINT32)(FIELD(UINT64,IntControl)>>32))>0 && ((UINT32)(FIELD(UINT64,IntControl)>>32))<256 &&
             (UINT32)FIELD(UINT64,IntControl)==((1u<<24)|(1u<<8)|((((UINT32)(FIELD(UINT64,IntControl)>>32))>>4)<<16)) &&
             (((UINT32)(FIELD(UINT64,IntControl)>>32))>>4)!=0)) &&
           FIELD(UINT64,0xb8)==0 && FIELD(UINT32,0xc0)==0 &&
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
static UINT32 stock_guest_tsc_aux;
static UINT64 stock_mtrr_msrs[256];
static UINT64 stock_mtrr_def;
static UINT64 stock_mcg_ctl;
static UINT64 stock_vm_cr;
static UINT64 stock_amd_msrs[64];
static StockHvSession stock_wire_session;
static StockHvStats stock_wire_stats;
static inline int stock_cpu_exit(UINT8 *vmcb, UINT64 frame[14])
{
    if (!vmcb || !frame) return 0;
    UINT64 code=FIELD(UINT64,ExitCode);
    UINT8 cpl=FIELD(UINT8,0x4cb);
    /* CPUID also runs in CPL3 user code; MSR/CR4 exits stay CPL0. RF is
     * consumed by CPUID after a user fault. */
    if (cpl!=0 && !(code==0x72 && cpl==3)) return 0;
    if ((FIELD(UINT32,0x88)&(1u<<31)) || (FIELD(UINT32,0xa8)&(1u<<31)) ||
        (FIELD(UINT32,0x68)&1) ||
        (FIELD(UINT64,Flags)&(code==0x72?0x20100u:0x30100u)) ||
        (cpl==0 && (FIELD(UINT64,Dr7)&0xff))) return 0;
    UINT64 ip=FIELD(UINT64,Rip), next=FIELD(UINT64,NextRip);
    UINT64 efer=FIELD(UINT64,GuestEfer);
    int wide=(FIELD(UINT16,Cs+2)&0x200)!=0;
    if ((wide && (!(efer&0x400) || (next>>47!=0 && next>>47!=0x1ffffu))) ||
        (!wide && next>FIELD(UINT32,Cs+4)) || next<=ip || next-ip>15 || next-ip<(code==0x14?3u:2u)) return 0;
    if (code==0x72) {
        /* Diagnostic wire v5: CPUID with EAX=1, R10 sentinel and nonzero
         * R11 tag is consumed before ordinary CPUID.1. */
        volatile UINT64 *rax=stock_cpu_gpr(vmcb,frame,0);
        volatile UINT64 *rcx=stock_cpu_gpr(vmcb,frame,1);
        volatile UINT64 *rdx=stock_cpu_gpr(vmcb,frame,2);
        volatile UINT64 *r8=stock_cpu_gpr(vmcb,frame,8);
        volatile UINT64 *r10=stock_cpu_gpr(vmcb,frame,10);
        volatile UINT64 *r11=stock_cpu_gpr(vmcb,frame,11);
        if (stock_wire_dispatch(rax,rcx,rdx,r8,r10,r11,cpl,&stock_wire_session,&stock_wire_stats)) {
            FIELD(UINT64,Rip)=next;
            return 1;
        }
        UINT32 a=0,b=0,c=0,d=0;
        /* Non-indexed leaves ignore incoming ECX. Keep the small explicit
         * virtual CPU (incl. the lab's own hypervisor ID, no PV facilities).
         * No MTRR, TSC, XSAVE, x2APIC, SEV, SVM, 1-GiB pages or host IDs.
         * PlatformAddressWidthFromCpuid uses its legacy 36-bit fallback. */
        switch ((UINT32)FIELD(UINT64,Rax)) {
        case 0:
            a=6u; b=0x68747541; d=0x69746e65; c=0x444d4163; break;
        case 0x80000000u:
            a=0x80000008u; b=0x68747541; d=0x69746e65; c=0x444d4163; break;
        case 1: a=STOCK_CPU_SIGNATURE; b=(1u<<16)|(8u<<8); c=STOCK_CPU_BASIC_ECX; d=STOCK_CPU_BASIC_EDX; break; /* 64-byte CLFLUSH line */
        case 0x80000001u: a=STOCK_CPU_SIGNATURE; c=STOCK_CPU_EXT_ECX; d=STOCK_CPU_EXT_EDX; break;
        case 0x40000000u: a=0x40000000; b=0x614c7648; c=0x444d4162; d=0x74736554; break;
        case 0x40000001u: break; /* no Hyper-V feature leaves */
        case 6: a=0x4u; break; /* ARAT: always running APIC timer */
        case 7: break; /* structured extended features: none advertised */
        case 0x80000008u: a=0x3020; break; /* 48-bit VA, 32-bit PA */
        default: break; /* unsupported CPUID leaves read as zero */
        }
        stock_cpu_put32(&FIELD(UINT64,Rax),a,wide); stock_cpu_put32(&frame[0],b,wide);
        stock_cpu_put32(&frame[1],c,wide); stock_cpu_put32(&frame[2],d,wide);
    } else if (code==0x7c) {
        UINT64 dir=FIELD(UINT64,Info1), value;
        UINT32 msr=(UINT32)frame[1];
        const BOOLEAN star_msr=(msr==0xc0000081u || msr==0xc0000082u || msr==0xc0000083u || msr==0xc0000084u);
        if (msr==MSR_EFER) {
            if (!(efer&SVME) || (efer&~STOCK_CPU_EFER)) return 0;
            value=efer&~SVME;
        } else if (msr==0x1b) value=STOCK_APIC_BASE|0x900u; /* enabled xAPIC, BSP 0 */
        else if (msr==0x8b) value=0; /* IA32_BIOS_SIGN_ID: no microcode signature */
        else if (msr==0xc0000081u) value=FIELD(UINT64,0x600);
        else if (msr==0xc0000082u) value=FIELD(UINT64,0x608);
        else if (msr==0xc0000083u) value=FIELD(UINT64,0x610);
        else if (msr==0xc0000084u) value=FIELD(UINT64,0x618);
        else if (msr==0xc0000101u) value=FIELD(UINT64,0x458); /* GS.base */
        else if (msr==0xc0000102u) value=FIELD(UINT64,0x620); /* KernelGsBase */
        else if (msr==0xc0000103u) value=stock_guest_tsc_aux;
        else if (msr==0x174u) value=FIELD(UINT64,0x628);
        else if (msr==0x175u) value=FIELD(UINT64,0x630);
        else if (msr==0x176u) value=FIELD(UINT64,0x638);
        else if (msr==0xc0000100u) value=FIELD(UINT64,0x448);
        else if (msr==0x277u) value=FIELD(UINT64,Pat);
        else if (msr==0xfeu) value=0x8u; /* MTRRcap: no fixed ranges, 8 variable */
        else if (msr==0x2ffu) value=stock_mtrr_def;
        else if (msr>=0x200u && msr<0x300u) value=stock_mtrr_msrs[msr-0x200u];
        else if (msr==0xc0010114u) value=stock_vm_cr; /* VM_CR guest view */
        else if (msr>=0xc0010000u && msr<0xc0010040u) value=stock_amd_msrs[msr-0xc0010000u];
        else if (msr==0x179u) value=0; /* IA32_MCG_CAP */
        else if (msr==0x17au) value=0; /* IA32_MCG_STATUS */
        else if (msr==0x17bu) value=stock_mcg_ctl;
        else if (msr>=0x400u && msr<0x500u) value=0;
        else return 0;
        if (!dir) {
            stock_cpu_put32(&FIELD(UINT64,Rax),(UINT32)value,wide);
            stock_cpu_put32(&frame[2],(UINT32)(value>>32),wide);
        } else if (dir==1 && msr==MSR_EFER) {
            UINT64 requested=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
            if ((requested&~0xd01ull) || ((requested^value)&0x400) ||
                (((requested^value)&0x100) && (FIELD(UINT64,Cr0)&(1ull<<31)))) return 0;
            FIELD(UINT64,GuestEfer)=requested|SVME;
            if (requested!=value) FIELD(UINT8,TlbControl)=1;
        } else if (dir==1 && star_msr) {
            UINT64 requested=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
            if (msr==0xc0000081u) FIELD(UINT64,0x600)=requested;
            else if (msr==0xc0000082u) FIELD(UINT64,0x608)=requested;
            else if (msr==0xc0000083u) FIELD(UINT64,0x610)=requested;
            else FIELD(UINT64,0x618)=requested;
        } else if (dir==1 && (msr==0xc0000101u || msr==0xc0000102u)) {
            UINT64 requested=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
            if (msr==0xc0000101u) FIELD(UINT64,0x458)=requested;
            else FIELD(UINT64,0x620)=requested;
        } else if (dir==1 && msr==0xc0000103u) {
            stock_guest_tsc_aux=(UINT32)FIELD(UINT64,Rax);
        } else if (dir==1 && msr==0x8b) { /* accept ignored write */
        } else if (dir==1 && msr==0x277u) {
            FIELD(UINT64,Pat)=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
        } else if (dir==1 && msr==0xfeu) { /* read-only capability */
        } else if (dir==1 && msr==0x2ffu) {
            stock_mtrr_def=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
        } else if (dir==1 && msr>=0x200u && msr<0x300u) {
            stock_mtrr_msrs[msr-0x200u]=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
        } else if (dir==1 && (msr==0x174u || msr==0x175u || msr==0x176u)) {
            UINT64 requested=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
            if (msr==0x174u) FIELD(UINT64,0x628)=requested&0xffffffffull;
            else if (msr==0x175u) FIELD(UINT64,0x630)=requested;
            else FIELD(UINT64,0x638)=requested;
        } else if (dir==1 && msr==0xc0000100u) {
            FIELD(UINT64,0x448)=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
        } else if (dir==1 && msr==0xc0010114u) {
            stock_vm_cr=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
        } else if (dir==1 && msr>=0xc0010000u && msr<0xc0010040u) {
            stock_amd_msrs[msr-0xc0010000u]=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
        } else if (dir==1 && msr==0x17bu) {
            stock_mcg_ctl=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
        } else if (dir==1 && ((msr>=0x400u && msr<0x500u) || msr==0x179u || msr==0x17au)) { /* ignore MCE bank */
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
    } else if (code==0x89) {
        int r[4]; __cpuid(r,0x40000000);
        if (r[1]!=0x61774d56 || r[2]!=0x4d566572 || r[3]!=0x65726177) return 0;
    } else return 0;
    FIELD(UINT64,Rip)=next;
    return 1;
}
#endif
