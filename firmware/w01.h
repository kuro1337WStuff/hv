#ifndef HV_W01_H
#define HV_W01_H
#include "w01_step.h"
#include "w01_cold.h"

extern void W01Switch(UINTN pa, UINT64 gpr[14], UINTN host_ext_pa);

typedef struct {
    UINT64 entries, steps, reset_pc, reset_raw, reset_info, reset_exit, before, bytes;
    UINT64 cpuid, efer_io, reached32, reached64;
} W01Evidence;

static void w01_reset(UINT8 *vmcb)
{
    w01_reset_state(w01_arena_of(vmcb));
    FIELD(UINT32,0x004)=0xffffffffu; /* all DR reads/writes */
    FIELD(UINT32,Intercepts)|=(1u<<18)|(1u<<22)|(1u<<26)|(1u<<29)|(1u<<30);
    FIELD(UINT32,SvmIntercepts)=0x3fffu; /* also WBINVD, MONITOR/MWAIT, XSETBV */
}
static void w01_enter(UINT8 *vmcb, UINT64 *gpr, W01Evidence *e)
{
    FIELD(UINT8,TlbControl)=1;
    FIELD(UINT32,0xc0)=0; /* no cached VMCB fields */
    FIELD(UINT64,ExitCode)=~0ull;
    FIELD(UINT64,Info1)=FIELD(UINT64,Info2)=0;
    ++e->entries;
    FIELD(UINT64,Dr6)=0xffff0ff0u; /* fresh BS evidence for each #DB */
    W01Switch((UINTN)vmcb,gpr,(UINTN)w01_page(w01_arena_of(vmcb),W01ExtHost));
}
static const char *w01_intercept(UINT8 *vmcb, UINT64 *gpr, const UINT8 *code, enum W01Kind k,
                                W01Evidence *e)
{
    /* Bind both bytes, unprefixed, and the hardware nRIP. Only VTF's
     * fixed non-CoCo requests, no host-derived CPUID/MSR data or accesses. */
    UINT64 exitcode=FIELD(UINT64,ExitCode), ip=FIELD(UINT64,Rip);
    if (code[0]!=0x0f || FIELD(UINT64,NextRip)!=ip+2) return "INTERCEPT NRIP";
    if (k==W01Cpuid && exitcode==0x72 && code[1]==0xa2) {
        /* floor_contract.h: the two non-indexed identification leaves used
         * to exclude TDX and SEV; ECX input ignored by this CPU contract. */
        UINT32 leaf=(UINT32)FIELD(UINT64,Rax);
        if (leaf!=(ip==0xfffff93du ? 0u : 0x80000000u) || e->cpuid!=(leaf ? 1u : 0u))
            return "CPUID LEAF";
        FIELD(UINT64,Rax)=leaf ? 0x80000001u : 1u;
        gpr[0]=leaf ? 0 : 0x68747541u; gpr[1]=leaf ? 0 : 0x444d4163u; gpr[2]=leaf ? 0 : 0x69746e65u;
        ++e->cpuid;
    } else if ((k==W01ReadEfer || k==W01WriteEfer) && exitcode==0x7c &&
               (UINT32)gpr[1]==MSR_EFER && FIELD(UINT64,GuestEfer)==SVME) {
        if (k==W01ReadEfer && code[1]==0x32 && FIELD(UINT64,Info1)==0 && !e->efer_io) {
            FIELD(UINT64,Rax)=gpr[2]=0; /* guest-visible reset EFER */
        } else if (k==W01WriteEfer && code[1]==0x30 && FIELD(UINT64,Info1)==1 && e->efer_io==1 &&
                   (UINT32)FIELD(UINT64,Rax)==0x100 && (UINT32)gpr[2]==0 &&
                   !(FIELD(UINT64,Cr0)&(1ull<<31)) && (FIELD(UINT64,Cr4)&0x20)) {
            FIELD(UINT64,GuestEfer)=SVME|0x100u; /* guest-only LME */
        } else return "EFER OPERATION";
        ++e->efer_io;
    } else return "UNHANDLED EXIT";
    FIELD(UINT64,Rip)=ip+2;
    return NULL;
}
static const char *w01_trace(UINT8 *vmcb, UINT64 *gpr, W01Evidence *e)
{
    e->before=W01_RESET_GPA;
    w01_enter(vmcb,gpr,e);
    e->reset_exit=FIELD(UINT64,ExitCode); e->reset_raw=FIELD(UINT64,Info2); e->reset_info=FIELD(UINT64,Info1);
    e->reset_pc=FIELD(UINT64,Cs+8)+FIELD(UINT64,Rip);
    if (FIELD(UINT16,Cs)!=0xf000 || FIELD(UINT64,Cs+8)!=0xffff0000u || FIELD(UINT64,Rip)!=0xfff0 ||
        (FIELD(UINT64,Cr0)&((1ull<<31)|1)) || !w01_fetch(vmcb,w01_arena_of(vmcb),W01_RESET_GPA)) return "RESET FETCH";
    *w01_code_leaf(w01_arena_of(vmcb),W01_RESET_GPA)&=~W01_NX; /* only VTF. SEC stays RO/NX. */
    BOOLEAN jumped=FALSE;
    /* Bound every VMRUN as well as the overall count. At most one scalar
     * instruction (two for MOV SS/direct JMP), or an intercepted fetch/op.
     * The 2,048-entry fill and 6,144-dword clear are genuine guest loops. */
    while (e->entries<131072) {
        UINT32 pc;
        if (!w01_pc(vmcb,w01_arena_of(vmcb),&pc)) return "CODE TRANSLATION";
        e->before=pc;
        if (pc/W01Page==W01_SEC_GPA/W01Page) {
            w01_enter(vmcb,gpr,e); /* always NX, regardless of byte offset */
            return jumped && e->reached64 && pc==W01_SEC_GPA && w01_fetch(vmcb,w01_arena_of(vmcb),W01_SEC_GPA)
                ? NULL : "SEC FETCH";
        }
        const UINT8 *code=w01_page(w01_arena_of(vmcb),W01Flash)+(pc-W01_FLASH_GPA);
        if ((FIELD(UINT64,0x068)&1) || (FIELD(UINT64,Flags)&(1u<<17))) return "DEBUG SHADOW";
        enum W01Kind k=w01_kind(vmcb,pc,gpr);
        if (k==W01Reject) return "UNREVIEWED INSN";
        FIELD(UINT64,Flags)|=0x100u;
        UINT64 before_ip=FIELD(UINT64,Rip);
        w01_enter(vmcb,gpr,e);
        if (FIELD(UINT16,Cs)==0x10 && (FIELD(UINT64,Cr0)&1) && !e->reached32) e->reached32=FIELD(UINT64,Rip);
        if (FIELD(UINT16,Cs)==0x38 && (FIELD(UINT16,Cs+2)&0x200) && (FIELD(UINT64,GuestEfer)&0x400) &&
            !e->reached64) e->reached64=FIELD(UINT64,Rip);
        if (k==W01JumpSec) jumped=TRUE;
        UINT64 x=FIELD(UINT64,ExitCode);
        if (x==0x400) {
            if (k==W01JumpSec && e->reached64 && w01_fetch(vmcb,w01_arena_of(vmcb),W01_SEC_GPA)) return NULL;
            return "UNEXPECTED NPF";
        }
        if (k==W01Scalar || k==W01JumpSec) {
            if (x!=0x41 || !(FIELD(UINT64,Flags)&0x100) ||
                (FIELD(UINT64,Dr6)&0xe00fu)!=0x4000) return "EXPECTED STEP";
            ++e->steps;
        } else {
            if (FIELD(UINT64,Rip)!=before_ip) return "INTERCEPT RIP";
            const char *error=w01_intercept(vmcb,gpr,code,k,e);
            if (error) return error;
        }
    }
    return "ENTRY BUDGET";
}
static const char *run_standalone_l2(void *reservation)
{
    static const UINT8 code_pin[]=W01_CODE_SHA256, vars_pin[]=W01_VARS_SHA256;
    _Static_assert(sizeof(code_pin)==32 && sizeof(vars_pin)==32,"digest length");
    UINT8 *vmcb=(UINT8 *)reservation, *flash=w01_page(w01_arena_of(vmcb),W01Flash);
    if (!w01_digest(flash+W01VarsBytes,W01CodeBytes,code_pin)) return "CODE HASH";
    if (!w01_digest(flash,W01VarsBytes,vars_pin)) return "VARS HASH";
    pkg_observe("SEC PIN ",W01_SEC_GPA);
    UINT64 efer;
    const char *preflight=w01_host_ready(&efer);
    if (preflight) return preflight;
    w01_reset(vmcb);
    if (!w01_review(vmcb)) return "VTF REVIEW HASH";
    UINT64 gpr[14]; __stosb((UINT8 *)gpr,0,sizeof(gpr));
    gpr[2]=0x00020f32; /* existing fixed AMD CPU floor reset signature */
    W01Evidence ev; __stosb((UINT8 *)&ev,0,sizeof(ev));
    UINT8 gdtrs[20];
    if (!W01PrepareHostGdt(w01_page(w01_arena_of(vmcb),W01HostGdt),gdtrs)) return "HOST GDT";
    UINT64 cr2=__readcr2(), dr6=__readdr(6), dr7=__readdr(7);
    __writemsr(MSR_EFER,efer|SVME);
    UINT64 old_hsave=__readmsr(MSR_HSAVE);
    __svm_clgi();
    W01LoadGdtr(gdtrs+10);
    __writemsr(MSR_HSAVE,(UINTN)w01_page(w01_arena_of(vmcb),HostSave));
    const char *reason=w01_trace(vmcb,gpr,&ev);
    __writecr2(cr2); __writedr(6,dr6); __writedr(7,dr7);
    __writemsr(MSR_HSAVE,old_hsave); W01LoadGdtr(gdtrs);
    __svm_stgi(); __writemsr(MSR_EFER,efer);
    if (ev.before>=W01_CODE_GPA && ev.before<=0xffffffffu) {
        const UINT8 *p=flash+(UINTN)(ev.before-W01_FLASH_GPA);
        for (unsigned i=0;i<8 && ev.before+i<=0xffffffffu;++i) ev.bytes|=(UINT64)p[i]<<(i*8);
    }
    pkg_observe("RESET EXIT ",ev.reset_exit); pkg_observe("RESET INFO ",ev.reset_info);
    pkg_observe("RESET RAW ",ev.reset_raw); pkg_observe("RESET PC ",ev.reset_pc);
    pkg_observe("PM32 RIP ",ev.reached32); pkg_observe("LONG RIP ",ev.reached64);
    pkg_observe("CPUID COUNT ",ev.cpuid); pkg_observe("EFER COUNT ",ev.efer_io);
    pkg_observe("ENTRIES ",ev.entries); pkg_observe("STEPS ",ev.steps);
    pkg_observe("BEFORE PC ",ev.before); pkg_observe("BYTES LE ",ev.bytes);
    pkg_observe("EXIT ",FIELD(UINT64,ExitCode)); pkg_observe("INFO1 ",FIELD(UINT64,Info1));
    pkg_observe("RAW GPA ",FIELD(UINT64,Info2)); pkg_observe("CS BASE ",FIELD(UINT64,Cs+8));
    pkg_observe("CS ",FIELD(UINT16,Cs)); pkg_observe("RIP ",FIELD(UINT64,Rip));
    pkg_observe("CR0 ",FIELD(UINT64,Cr0)); pkg_observe("CR3 ",FIELD(UINT64,Cr3));
    pkg_observe("CR4 ",FIELD(UINT64,Cr4)); pkg_observe("RAX ",FIELD(UINT64,Rax));
    pkg_observe("RCX ",gpr[1]); pkg_observe("DR6 ",FIELD(UINT64,Dr6));
    return reason;
}
#endif
