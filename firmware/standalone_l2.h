#ifndef HV_STANDALONE_L2_H
#define HV_STANDALONE_L2_H
#include "fixed_vmcb.h"

#if defined(HV_W02)
static void pkg_observe(const char *label, UINT64 value);
#if HV_WITH_EXIT_TRACE
static void w02_progress(const char *phase, UINT64 pc, UINT64 entries);
#else
/* Optional progress redraw only; never evaluate its arguments on the release path. */
#define w02_progress(phase, pc, entries) ((void)0)
#endif
#include "w02.h"
#elif defined(HV_W01)
static void pkg_observe(const char *label, UINT64 value);
#include "w01.h"
#else

#if defined(HV_CPU_CONTRACT) || defined(HV_SERIAL_CONTRACT) || defined(HV_TICK_CONTRACT) || \
    defined(HV_TX_CONTRACT) || defined(HV_POWER_CONTRACT) || defined(HV_PAGE_PAIR) || \
    defined(HV_PAGE_TRANSITION) || defined(HV_CR4_GUARD) || defined(HV_CR4_GP)
#define HV_STANDALONE_CONTRACT
#endif
#ifdef HV_PACKAGE
#include "package.h"
#elif defined(HV_LINUX_ADMISSION)
static void pkg_observe(const char *label, UINT64 value);
#include "linux_admission.h"
#elif defined(HV_NPT_WRITE)
#include "fixed_npt_write.h"
enum { StandaloneGuestPages=Data+1 };
typedef struct {
    UINT64 rw_exit, rw_rip, rw_byte, ro_exit, ro_rip, info1, gpa, before, after, entries;
} StandaloneSample;

static const char *standalone_store_run(UINT8 *vmcb, StandaloneSample *s)
{
    volatile UINT8 *target=vmcb+Data*EFI_PAGE_SIZE; /* owned backing, never EXITINFO2 */
    volatile UINT64 *leaf=&((FixedNpt *)(vmcb+Pml4*EFI_PAGE_SIZE))->table[3][DataGpa/NptPageBytes];
    *target=InitialByte;
    *leaf=(UINTN)target|7;
    if (*target!=InitialByte) return "RW INITIAL BYTE";
    s->entries=1;
    __svm_vmrun((UINTN)vmcb);
    s->rw_exit=FIELD(UINT64,ExitCode);
    s->rw_rip=FIELD(UINT64,Rip);
    s->rw_byte=*target;
    if (s->rw_exit!=0x78 || s->rw_rip!=FixedGuestGpa+sizeof(fixed_store_hlt)-1 ||
        s->rw_byte!=StoredByte) return "RW CONTROL";

    *target=InitialByte;
    s->before=*target;
    if (s->before!=InitialByte) return "RO RESET BYTE";
    *leaf &= ~2ull; /* retain the frame, including any hardware A/D updates */
    FIELD(UINT64,Rip)=FixedGuestGpa;
    FIELD(UINT8,TlbControl)=1; /* full local flush at the next VMRUN */
    FIELD(UINT64,ExitCode)=~0ull;
    FIELD(UINT64,Info1)=FIELD(UINT64,Info2)=0;
    s->entries=2;
    __svm_vmrun((UINTN)vmcb);
    s->ro_exit=FIELD(UINT64,ExitCode);
    s->ro_rip=FIELD(UINT64,Rip);
    s->info1=FIELD(UINT64,Info1);
    s->gpa=FIELD(UINT64,Info2);
    s->after=*target;
    if (!final_write_fault(s->ro_exit,s->info1) || s->ro_rip!=FixedGuestGpa ||
        s->gpa!=DataGpa) return "RO FAULT";
    if (s->after!=s->before) return "RO BYTE CHANGED";
    return NULL;
}
#elif defined(HV_NPT_REMAP)
#include "fixed_npt_remap.h"
enum { StandaloneGuestPages=RemapPages };
typedef RemapSample StandaloneSample;
#else
enum { StandaloneGuestPages=Pages };
#ifdef HV_CPUID_RESUME
#include "fixed_cpuid.h"
typedef CpuidSample StandaloneSample;
#else
typedef struct { UINT64 exitcode, rip, rax; } StandaloneSample;
#endif
#endif

/* BSP only, interrupts already disabled. reservation is a contiguous identity
 * mapping retained by L1 after ExitBootServices; no firmware calls below. */
#if defined(HV_LINUX_ADMISSION) || defined(HV_STANDALONE_CONTRACT)
static const char *run_standalone_l2(void *reservation)
#else
static const char *run_standalone_l2(void *reservation, StandaloneSample *sample)
#endif
{
    UINTN base=(UINTN)reservation;
    UINT8 *vmcb=(UINT8 *)reservation;
    int r[4];
#if defined(HV_PACKAGE) && !defined(HV_STANDALONE_CONTRACT)
    sample->completed=0;
#elif defined(HV_NPT_WRITE)
    __stosb((UINT8 *)sample,0,sizeof(*sample));
    sample->rw_exit=sample->ro_exit=~0ull;
#elif defined(HV_NPT_REMAP)
    fixed_remap_init_sample(sample);
#elif !defined(HV_LINUX_ADMISSION) && !defined(HV_STANDALONE_CONTRACT)
    sample->exitcode=~0ull;
    sample->rip=sample->rax=0;
#ifdef HV_CPUID_RESUME
    sample->first_exit=~0ull;
    sample->first_rip=sample->leaf=sample->subleaf=sample->resume_rip=sample->entries=0;
    sample->nrips=FALSE;
    UINTN length=(UINTN)L2End-(UINTN)L2Start;
    if (!cpuid_layout_ok(length)) return "CPUID GUEST LAYOUT";
#endif
#endif
    if (!base || (base & (EFI_PAGE_SIZE-1)) || base>MAX_UINTN-(StandaloneGuestPages*EFI_PAGE_SIZE-1))
        return "GUEST RESERVATION";
    __cpuid(r,0);
    if (r[0]<1 || r[1]!=0x68747541 || r[3]!=0x69746e65 || r[2]!=0x444d4163) return "AMD REQUIRED";
    __cpuid(r,1);
    if (!((UINT32)r[2] & (1u<<31))) return "VM REQUIRED";
    if (!(r[3] & (1u<<16))) return "PAT REQUIRED";
    __cpuid(r,0x40000000);
    if (r[1]!=0x7263694d || r[2]!=0x666f736f || r[3]!=0x76482074) return "HYPER V REQUIRED";
    __cpuid(r,(int)0x80000000u);
    if ((UINT32)r[0]<0x8000000au) return "NO SVM LEAF";
    __cpuid(r,(int)0x80000001u);
    if (!(r[2]&4)) return "NO SVM";
#if defined(HV_LINUX_ADMISSION) || defined(HV_PAGE_PAIR) || defined(HV_PAGE_TRANSITION)
    if (!(r[3] & (1u<<20))) return "NX REQUIRED";
#endif
    __cpuid(r,(int)0x8000000au);
#ifdef HV_CPUID_RESUME
    sample->nrips=(r[3] & (1u<<3))!=0;
#endif
    if (!(r[3]&1)) return "NO NESTED PAGING";
    if ((UINT32)r[1]<2) return "NO GUEST ASID";
    if (__readcr4() & (1u<<12)) return "HOST PAGING";
    if (__readmsr(MSR_VM_CR) & (1u<<4)) return "SVM DISABLED";
    UINT64 efer=__readmsr(MSR_EFER);
    if (efer & SVME) return "SVM IN USE";
#if defined(HV_PAGE_PAIR) || defined(HV_PAGE_TRANSITION) || defined(HV_RANGE_AUDIT)
    if (!(efer & (1u<<11))) return "HOST NXE REQUIRED";
#endif

#ifdef HV_RANGE_AUDIT
    /* Map bytes only: leave EFER, HSAVE and the interrupt shadow untouched. */
    return linux_range_audit(vmcb);
#else
#if defined(HV_PACKAGE) || defined(HV_LINUX_ADMISSION)
    __stosb(vmcb+HostSave*EFI_PAGE_SIZE,0,EFI_PAGE_SIZE);
#else
    __stosb(vmcb,0,Iopm*EFI_PAGE_SIZE);
    __stosb(vmcb+Iopm*EFI_PAGE_SIZE,0xff,(Pages-Iopm)*EFI_PAGE_SIZE);
    build_fixed_npt((FixedNpt *)(vmcb+Pml4*EFI_PAGE_SIZE),base+Pml4*EFI_PAGE_SIZE,base+Code*EFI_PAGE_SIZE);
#ifdef HV_CPUID_RESUME
    __movsb(vmcb+Code*EFI_PAGE_SIZE,L2Start,length);
#elif defined(HV_NPT_WRITE)
    __stosb(vmcb+Data*EFI_PAGE_SIZE,0,EFI_PAGE_SIZE);
    __movsb(vmcb+Code*EFI_PAGE_SIZE,fixed_store_hlt,sizeof(fixed_store_hlt));
#elif defined(HV_NPT_REMAP)
    __stosb(vmcb+FrameA*EFI_PAGE_SIZE,0,(RemapPages-FrameA)*EFI_PAGE_SIZE);
    fixed_remap_prepare(vmcb);
#else
    __movsb(vmcb+Code*EFI_PAGE_SIZE,fixed_mov_hlt,sizeof(fixed_mov_hlt));
#endif
    fixed_vmcb_defaults(vmcb,base);
#ifdef HV_CPUID_RESUME
    FIELD(UINT32,Intercepts)|=1u<<18;
#endif
    fixed_real_mode_state(vmcb);
#endif

    UINT64 cr2=__readcr2(), dr6=__readdr(6), dr7=__readdr(7);
    __writemsr(MSR_EFER,efer|SVME);
    UINT64 hsave=__readmsr(MSR_HSAVE);
    __svm_clgi();
    __writemsr(MSR_HSAVE,base+HostSave*EFI_PAGE_SIZE);
#if defined(HV_PAGE_PAIR)
    const char *error=page_pair_run(vmcb);
#elif defined(HV_PAGE_TRANSITION)
    const char *error=transition_run(vmcb);
#elif defined(HV_CR4_GUARD)
    const char *error=cr4_guard_run(vmcb);
#elif defined(HV_CR4_GP)
    const char *error=cr4_gp_run(vmcb);
#elif defined(HV_FLOOR_CONTRACT)
    const char *error=floor_contract_run(vmcb);
#elif defined(HV_CPU_CONTRACT)
    const char *error=cpu_contract_run(vmcb);
#elif defined(HV_SERIAL_CONTRACT)
    const char *error=serial_contract_run(vmcb);
#elif defined(HV_TICK_CONTRACT)
    const char *error=tick_contract_run(vmcb);
#elif defined(HV_TX_CONTRACT)
    const char *error=tx_contract_run(vmcb);
#elif defined(HV_POWER_CONTRACT)
    const char *error=power_fixture_run(vmcb);
#elif defined(HV_PACKAGE)
    const char *error=pkg_run(vmcb,sample);
#elif defined(HV_LINUX_ADMISSION)
    const char *error=linux_admit(vmcb);
#elif defined(HV_CPUID_RESUME)
    const char *error=fixed_cpuid_run(vmcb,sample);
#elif defined(HV_NPT_WRITE)
    const char *error=standalone_store_run(vmcb,sample);
#elif defined(HV_NPT_REMAP)
    const char *error=fixed_remap_run(vmcb,sample);
#else
    __svm_vmrun(base);
#endif
    __writecr2(cr2);
    __writedr(6,dr6);
    __writedr(7,dr7);
    __writemsr(MSR_HSAVE,hsave);
    __svm_stgi();
    __writemsr(MSR_EFER,efer);

#if defined(HV_PACKAGE) || defined(HV_LINUX_ADMISSION) || defined(HV_CPUID_RESUME) || defined(HV_NPT_WRITE) || defined(HV_NPT_REMAP)
    return error;
#else
    sample->exitcode=FIELD(UINT64,ExitCode);
    sample->rip=FIELD(UINT64,Rip);
    sample->rax=FIELD(UINT64,Rax);
    if (sample->exitcode!=0x78) return "EXPECTED HLT";
    if (sample->rip!=FixedGuestGpa+sizeof(fixed_mov_hlt)-1) return "UNEXPECTED RIP";
    if (sample->rax!=MARKER) return "UNEXPECTED RAX";
    return NULL;
#endif
#endif /* !HV_RANGE_AUDIT */
}
#endif /* firmware trace profiles or fixed guest */
#endif
