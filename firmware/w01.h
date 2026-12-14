#ifndef HV_W01_H
#define HV_W01_H
#include "w01_step.h"
#ifdef HV_W02
#include "w02_cpu_model.h"
static inline void w02_cpu_install(UINT8 *vmcb,UINT64 *g,const W02CpuReply *r)
{
    FIELD(UINT64,Rax)=r->reg[0]; g[0]=r->reg[1]; g[1]=r->reg[2]; g[2]=r->reg[3];
}
#endif

extern void W01Switch(UINTN pa, UINT64 gpr[14], UINTN host_ext_pa);
extern int W01PrepareHostGdt(UINT8 *page, UINT8 gdtrs[20]);
extern void W01LoadGdtr(const UINT8 *gdtr);

typedef struct {
    UINT64 entries, steps, reset_pc, reset_raw, reset_info, reset_exit, before, bytes;
    UINT64 cpuid, efer_io, reached32, reached64;
#ifdef HV_W04_FIRMWARE_GDT
    UINT64 vtf_gdt;
    UINT32 vtf_gdt_limit; /**< Guest GDTR sampled at the reviewed VTF's first native protected-mode landing. */
#endif
} W01Evidence;

static void w01_reset(UINT8 *vmcb)
{
#ifdef HV_W03
    /* Only original admitted file bytes survive reset, not descriptor/slack. */
    UINT8 *ram=w01_page(vmcb,W02Ram), *file=ram+W03FileGpa;
    __stosb(vmcb,0,(UINTN)(file-vmcb));
    __stosb(file+W03_FILE_SIZE,0,W02RamBytes-W03FileGpa-W03_FILE_SIZE);
    ((UINT32 *)(ram+W03DescriptorGpa))[0]=W03DescriptorTag;
    ((UINT32 *)(ram+W03DescriptorGpa))[1]=W03_FILE_SIZE;
#else
    __stosb(vmcb,0,W01Flash*W01Page); /* retained flash is above this region */
#endif
    __stosb(w01_page(vmcb,Iopm),0xff,5*W01Page); /* complete IOPM and MSRPM */
    w01_memory(vmcb);
    fixed_vmcb_defaults(vmcb,(UINTN)vmcb);
    FIELD(UINT32,0x004)=0xffffffffu; /* all DR reads/writes */
    FIELD(UINT32,Intercepts)|=(1u<<18)|(1u<<22)|(1u<<26)|(1u<<29)|(1u<<30);
    FIELD(UINT32,SvmIntercepts)=0x3fffu; /* also WBINVD, MONITOR/MWAIT, XSETBV */
    FIELD(UINT64,Pat)=0x0007040600070406ull;
    for (UINTN seg=Es;seg<=0x450;seg+=16) { /* ES..GS */
        FIELD(UINT16,seg+2)=seg==Cs ? 0x9b : 0x93;
        FIELD(UINT32,seg+4)=0xffff;
    }
    FIELD(UINT16,Cs)=0xf000;
    FIELD(UINT64,Cs+8)=0xffff0000ull;
    FIELD(UINT32,0x464)=FIELD(UINT32,0x484)=0xffff; /* GDTR, IDTR */
    FIELD(UINT16,0x472)=0x82; FIELD(UINT16,0x492)=0x8b; /* LDTR, TR */
    FIELD(UINT32,0x474)=FIELD(UINT32,0x494)=0xffff;
    FIELD(UINT64,Rip)=0xfff0;
    FIELD(UINT64,Cr0)=0x60000010u;
    FIELD(UINT64,GuestEfer)=SVME; /* required internally by AMD VMRUN */
    FIELD(UINT64,Flags)=2; /* no TF until after actual denied reset fetch */
}
static void w01_prepare_entry(UINT8 *vmcb, W01Evidence *e)
{
    FIELD(UINT8,TlbControl)=1;
    FIELD(UINT32,0xc0)=0; /* no cached VMCB fields */
    FIELD(UINT64,ExitCode)=~0ull;
    FIELD(UINT64,Info1)=FIELD(UINT64,Info2)=0;
    ++e->entries;
    FIELD(UINT64,Dr6)=0xffff0ff0u; /* fresh BS evidence for each #DB */
}
static void w01_enter(UINT8 *vmcb, UINT64 *gpr, W01Evidence *e)
{
    w01_prepare_entry(vmcb,e);
    W01Switch((UINTN)vmcb,gpr,(UINTN)w01_page(vmcb,W01ExtHost));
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
#ifdef HV_W04_BOOT_CPUID
        W02CpuReply reply=w02_cpu_reply(leaf); w02_cpu_install(vmcb,gpr,&reply);
#else
        FIELD(UINT64,Rax)=leaf ? 0x80000001u : 1u;
        gpr[0]=leaf ? 0 : 0x68747541u; gpr[1]=leaf ? 0 : 0x444d4163u; gpr[2]=leaf ? 0 : 0x69746e65u;
#endif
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
        (FIELD(UINT64,Cr0)&((1ull<<31)|1)) || !w01_fetch(vmcb,W01_RESET_GPA)) return "RESET FETCH";
    *w01_code_leaf(vmcb,W01_RESET_GPA)&=~W01_NX; /* only VTF. SEC stays RO/NX. */
    BOOLEAN jumped=FALSE;
    /* Bound every VMRUN as well as the overall count. At most one scalar
     * instruction (two for MOV SS/direct JMP), or an intercepted fetch/op.
     * The 2,048-entry fill and 6,144-dword clear are genuine guest loops. */
    while (e->entries<131072) {
        UINT32 pc;
        if (!w01_pc(vmcb,&pc)) return "CODE TRANSLATION";
        e->before=pc;
        if (pc/W01Page==W01_SEC_GPA/W01Page) {
            w01_enter(vmcb,gpr,e); /* always NX, regardless of byte offset */
            return jumped && e->reached64 && pc==W01_SEC_GPA && w01_fetch(vmcb,W01_SEC_GPA)
                ? NULL : "SEC FETCH";
        }
        const UINT8 *code=w01_page(vmcb,W01Flash)+(pc-W01_FLASH_GPA);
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
            if (k==W01JumpSec && e->reached64 && w01_fetch(vmcb,W01_SEC_GPA)) return NULL;
            return "UNEXPECTED NPF";
        }
        if (k==W01Scalar || k==W01JumpSec) {
            if (x!=0x41 || !(FIELD(UINT64,Flags)&0x100) ||
                (FIELD(UINT64,Dr6)&0xe00fu)!=0x4000) return "EXPECTED STEP";
            ++e->steps;
#ifdef HV_W04_FIRMWARE_GDT
            if (!e->vtf_gdt && e->reached32 && FIELD(UINT16,Cs)==0x10 && FIELD(UINT64,Rip)==e->reached32) {
                e->vtf_gdt=FIELD(UINT64,0x468); e->vtf_gdt_limit=FIELD(UINT32,0x464);
            }
#endif
        } else {
            if (FIELD(UINT64,Rip)!=before_ip) return "INTERCEPT RIP";
            const char *error=w01_intercept(vmcb,gpr,code,k,e);
            if (error) return error;
        }
    }
    return "ENTRY BUDGET";
}
#ifdef HV_W02
#include "w02_run.h"
#endif

#ifdef HV_W04
/* W04 report labels are literals. Check their encoded bytes, including
 * spaces but excluding the terminator, before they reach the writer. */
#define pkg_observe(label, value) do { \
    _Static_assert(sizeof("" label) - 1 <= PKG_OBSERVE_LABEL_MAX, "W04 observation label too long"); \
    (pkg_observe)(label, value); \
} while (0)
#endif
#ifdef HV_W04_AFTER_BOUND
#include "w04_after_bound_evidence.h"
#endif
#ifdef HV_W04_MAP_POPULATION
#include "w04_population_evidence.h"
#endif

static const char *run_standalone_l2(void *reservation)
{
    static const UINT8 code_pin[]=W01_CODE_SHA256, vars_pin[]=W01_VARS_SHA256;
    _Static_assert(sizeof(code_pin)==32 && sizeof(vars_pin)==32,"digest length");
    UINT8 *vmcb=(UINT8 *)reservation, *flash=w01_page(vmcb,W01Flash);
    if (!w01_digest(flash+W01VarsBytes,W01CodeBytes,code_pin)) return "CODE HASH";
    if (!w01_digest(flash,W01VarsBytes,vars_pin)) return "VARS HASH";
#ifdef HV_W03
    static const UINT8 file_pin[]=W03_FILE_SHA256;
    _Static_assert(sizeof(file_pin)==32,"WinBoot digest length");
    if (!w01_digest(w01_page(vmcb,W02Ram)+W03FileGpa,W03_FILE_SIZE,file_pin)) return "BOOT FILE HASH";
#endif
    pkg_observe("SEC PIN ",W01_SEC_GPA);
    int r[4];
    __cpuid(r,0);
    if (r[0]<1 || r[1]!=0x68747541 || r[3]!=0x69746e65 || r[2]!=0x444d4163) return "AMD REQUIRED";
    __cpuid(r,1);
    if (!((UINT32)r[2]&(1u<<31)) || !(r[3]&(1u<<16)) || !(r[3]&(1u<<5))) return "VM PAT MSR REQUIRED";
    if (!(r[3]&(1u<<9)) || !(__readmsr(0x1b)&(1u<<8))) return "BSP REQUIRED";
    __cpuid(r,0x40000000);
    if (r[1]!=0x7263694d || r[2]!=0x666f736f || r[3]!=0x76482074) return "HYPER V REQUIRED";
#ifdef HV_W02
    __cpuid(r,0x40000003);
    if (!(r[0]&2)) return "REFERENCE CLOCK";
#ifdef HV_W04_DXE_BINDING
    static /* single BSP, explicitly zeroed on every run; keep the descriptor registry off the EFI stack */
#endif
    W02State w02; __stosb((UINT8 *)&w02,0,sizeof(w02));
    w02.start=__readmsr(0x40000020); /* Hyper-V partition reference time in 100 ns */
#endif
    __cpuid(r,(int)0x80000000u);
    if ((UINT32)r[0]>=0x80000022u) {
        int ext[4]; __cpuid(ext,(int)0x80000022u);
        if ((ext[0]&2) && (__readmsr(0xc000010fu)&0x40)) return "HOST LBR STACK";
    }
    if ((UINT32)r[0]<0x8000000au) return "NO SVM LEAF";
    __cpuid(r,(int)0x80000001u);
    if (!(r[2]&4) || !(r[3]&(1u<<20))) return "SVM NX REQUIRED";
    __cpuid(r,(int)0x8000000au);
    if ((r[3]&9)!=9 || (UINT32)r[1]<2) return "NPT NRIP ASID";
#ifdef HV_W04_GUEST_CR0
    w02.paging.assists=(r[3]&(1u<<7))!=0; /* MOV CRx EXITINFO1 is defined only with SVM DecodeAssists */
#endif
    if ((__readcr4()&((1u<<12)|(1u<<23))) || (__readmsr(MSR_VM_CR)&(1u<<4))) return "HOST SVM MODE";
    UINT64 efer=__readmsr(MSR_EFER);
    if ((efer&(SVME|0x800))!=0x800) return "HOST EFER";
    if ((__readeflags()&(0x100u|0x200u)) || __readmsr(0x1d9)!=0) return "HOST DEBUG OR IF";
    w01_reset(vmcb);
    if (!w01_review(vmcb)) return "VTF REVIEW HASH";
    UINT64 gpr[14]; __stosb((UINT8 *)gpr,0,sizeof(gpr));
    gpr[2]=0x00020f32; /* existing fixed AMD CPU floor reset signature */
    W01Evidence ev; __stosb((UINT8 *)&ev,0,sizeof(ev));
    UINT8 gdtrs[20];
    if (!W01PrepareHostGdt(w01_page(vmcb,W01HostGdt),gdtrs)) return "HOST GDT";
    UINT64 cr2=__readcr2(), dr6=__readdr(6), dr7=__readdr(7);
    __writemsr(MSR_EFER,efer|SVME);
    UINT64 old_hsave=__readmsr(MSR_HSAVE);
    __svm_clgi();
    W01LoadGdtr(gdtrs+10);
    __writemsr(MSR_HSAVE,(UINTN)w01_page(vmcb,HostSave));
    const char *reason=w01_trace(vmcb,gpr,&ev);
#ifdef HV_W02
    if (!reason) reason=w02_run(vmcb,gpr,&ev,&w02);
#endif
    __writecr2(cr2); __writedr(6,dr6); __writedr(7,dr7);
    __writemsr(MSR_HSAVE,old_hsave); W01LoadGdtr(gdtrs);
    __svm_stgi(); __writemsr(MSR_EFER,efer);
#ifdef HV_W04
    /* Absolute guest PCs and exit metadata only. Do not publish image bytes. */
#ifndef HV_W04_SOURCE_DEVICE
    pkg_observe("SEC FETCH ",w02.sec_pc); pkg_observe("PEI PAGE ",w02.pei_page);
    pkg_observe("DXE OUT PC ",w02.dxe_pc); pkg_observe("READY PC ",w02.ready_pc);
#endif
#ifdef HV_W04_APP_HANDOFF
#ifdef HV_W04_SEGMENT_STATE
#ifdef HV_W04_SEGMENT_LIMIT
#ifdef HV_W04_GUEST_IF
#ifdef HV_W04_BOOT_CPUID
    pkg_observe("FW HVP:HV ID",((UINT64)w02.boot_cpu.fw_hvp<<32)|w02.boot_cpu.fw_id);
#ifdef HV_W04_BOOT_MAP
#ifdef HV_W04_DXE_BINDING
#ifdef HV_W04_MAP_POPULATION
#ifdef HV_W04_CALL_STOP
    if (w02.call_stop.stopped) w04_call_report(&w02); else
#endif
    if (w02.aba.retry) w04_pop_report(&w02); else
#endif
#ifdef HV_W04_AFTER_BOUND
    if (w02.aba.kind!=W04AbaInitial) w04_aba_report(vmcb,&w02); else
#endif
    if (w02.binding.upper) {
        const W04DxeBinding *b=&w02.binding;
        const UINT64 *args=b->at_call?b->actual:b->args;
        pkg_observe("MAP REQUIRED",w02.map.value[0]); pkg_observe("RAW STRIDE ",w02.map.value[3]);
        pkg_observe("UPPER:FRAME ",((UINT64)b->upper<<32)|b->wrapper);
        pkg_observe("GLOBAL:LOAD ",(b->origin<<32)|b->global_pc); pkg_observe("TABLE:SLOT ",(b->table<<32)|(UINT32)b->slot);
        pkg_observe("SLOT PC:TRG ",((UINT64)b->slot_pc<<32)|(UINT32)b->target); pkg_observe("PHASE:NEXT ",((UINT64)b->phase<<32)|b->next);
        pkg_observe("CALL:ENTRY ",((UINT64)b->call<<32)|b->entry); pkg_observe("DXE FRAME ",b->frame);
        pkg_observe("ARG SITE ",b->at_call?b->at_call:b->upper); pkg_observe("ALLOC TYPE ",args[0]); pkg_observe("MEM TYPE ",args[1]);
        pkg_observe("PAGE COUNT ",args[2]); pkg_observe("MEM WORD PTR",args[3]);
        if (b->sampled) pkg_observe("WORD BEFORE ",b->initial);
        if (b->call) {
            pkg_observe("NODES:STEPS ",((UINT64)b->nodes<<32)|b->steps); pkg_observe("DXE DECODE ",b->decode);
            if (b->ea) pkg_observe("CHECKED EA ",b->ea);
            if (b->denied) {
                pkg_observe("LIST DENIAL ",b->denied);
                if (b->denied==4 && w04_map_private(vmcb,b->ea,8))
                    pkg_observe("OBJECT WORD ",w03_le64(w02_back(vmcb,b->ea,8)));
            }
            if (b->selected) { pkg_observe("SELECT PC ",b->selected); pkg_observe("CANDIDATE ",b->candidate); }
            if (b->store) { pkg_observe("STORE PC ",b->store); pkg_observe("STORED BASE ",b->written); }
            if (b->returned) { pkg_observe("RETURN:STEP ",((UINT64)b->returned<<32)|b->caller_step); pkg_observe("EFI STATUS ",b->status);
                pkg_observe("RETURN WORD ",b->output); pkg_observe("FREE:LOADER ",((UINT64)b->was_free<<32)|b->is_loader); }
            if (b->nt_return) pkg_observe("NT RET:CODE ",((UINT64)b->nt_return<<32)|b->nt_status);
            if (b->upper_return) pkg_observe("COPY:UP RET ",((UINT64)b->win_copy<<32)|b->upper_return);
            if (b->branch) pkg_observe("BRANCH:NEXT ",((UINT64)b->branch<<32)|b->branch_to);
            if (b->read_pc) pkg_observe("BASE READ PC",b->read_pc);
        }
    } else
#endif
    if (w02.map.calls) {
        const W04BootMap *m=&w02.map;
        pkg_observe("CALL:ENTRY ",((UINT64)m->call<<32)|m->entry); pkg_observe("FRAME:CALLER",((UINT64)m->frame<<32)|m->caller);
        pkg_observe("SIZE PTR ",m->arg[0]); pkg_observe("MAP PTR ",m->arg[1]); pkg_observe("KEY PTR ",m->arg[2]); pkg_observe("STRIDE PTR ",m->arg[3]);
        if (m->fifth) { pkg_observe("FIFTH SLOT ",m->fifth); pkg_observe("VERSION PTR ",m->arg[4]); }
        if (m->capacity_seen) pkg_observe("INPUT BYTES ",m->capacity);
        pkg_observe("CALLS:RETS ",((UINT64)m->calls<<32)|m->returns); pkg_observe("STEPS:DECODE",((UINT64)m->steps<<32)|m->decode);
        if (m->data_seen) pkg_observe("MAP DATA EA ",m->ea);
        pkg_observe("STORE:VALID ",((UINT64)m->stores<<32)|m->valid);
        if (m->stores&1) pkg_observe("DXE SIZE ",m->value[0]);
        if (m->stores&4) pkg_observe("DXE KEY ",m->value[2]);
        if (m->stores&8) pkg_observe("DXE STRIDE ",m->value[3]);
        if (m->stores&16) pkg_observe("DXE VERSION ",m->value[4]);
        if (m->desc_count) {
            pkg_observe("COUNT:TYPE0 ",((UINT64)m->desc_count<<32)|m->first_type);
            pkg_observe("PHYS0 ",m->first_phys); pkg_observe("PAGES0 ",m->first_pages);
            if (m->descriptor_read) pkg_observe("DESC READ PC",m->descriptor_read);
        }
        if (m->returned) { pkg_observe("RETURN:STEP ",((UINT64)m->returned<<32)|m->resumed); pkg_observe("EFI STATUS ",m->status); }
        if (!m->active && w02.guest_if.decoded_pc==w02.w04_pc)
            pkg_observe("WIN PC:OP ",((UINT64)w02.w04_pc<<32)|w02.guest_if.decoded_op);
        if (m->status_read || m->read_mask) pkg_observe("STATUS:READS",((UINT64)m->status_read<<32)|m->read_mask);
        if (m->first_size_read) pkg_observe("SIZE READ PC",m->first_size_read);
        if (m->decision) pkg_observe("BRANCH:NEXT ",((UINT64)m->decision<<32)|m->decision_next);
        if (m->calls>1 && m->first_return) { pkg_observe("FIRST STATUS",m->first_status); if (m->first_stores&1) pkg_observe("FIRST SIZE ",m->first_size);
            pkg_observe("FIRST RET:PC",((UINT64)m->first_return<<32)|m->first_step); }
        if (w02.stage_target) pkg_observe("CALL DEST ",w02.stage_target);
        if (w02.stage_result_seen) pkg_observe("NT STATUS ",w02.stage_result);
    } else
#endif
    if (w02.boot_cpu.calls) {
        const W04BootCpu *q=&w02.boot_cpu;
        pkg_observe("ARCH RETURN ",w02.guest_if.arch_return);
        pkg_observe("CPUID CALL ",q->call); pkg_observe("CPU FRAME ",q->frame); pkg_observe("CPU BUFFER ",q->out);
        pkg_observe("CPU CALLER ",q->caller); pkg_observe("LEAF:SUBLEAF",((UINT64)q->leaf<<32)|q->sub);
        pkg_observe("CALLS:REPLY ",((UINT64)q->calls<<32)|q->replies); pkg_observe("CPU RETURNS ",q->returns);
        if (q->tried) {
            pkg_observe("CPUID EXIT ",q->exitcode); pkg_observe("TRAPPED RIP ",q->exitrip); pkg_observe("EXIT NRIP ",q->exitnext);
        }
        if (q->nrip) {
            pkg_observe("ANS EAX:EBX ",((UINT64)q->reply.reg[0]<<32)|q->reply.reg[1]);
            pkg_observe("ANS ECX:EDX ",((UINT64)q->reply.reg[2]<<32)|q->reply.reg[3]);
            pkg_observe("NEXT STORE ",q->first_store); pkg_observe("OUT MASK ",q->stores);
        }
        if (q->replies>1 || (q->replies && !q->nrip)) {
            pkg_observe("FIRST LEAF:S",q->first_input);
            pkg_observe("FIRST AX:BX ",((UINT64)q->first_reply.reg[0]<<32)|q->first_reply.reg[1]);
            pkg_observe("FIRST CX:DX ",((UINT64)q->first_reply.reg[2]<<32)|q->first_reply.reg[3]);
        }
        if (q->first_return) pkg_observe("FIRST RETURN",q->first_return);
        if (q->first_read) pkg_observe("FIRST READ ",q->first_read);
        if (q->returned) pkg_observe("CPU RETURN ",q->returned);
        if (q->resumed) pkg_observe("CALLER STEP ",q->resumed);
        if (q->consumed) pkg_observe("READ PC:SLOT",((UINT64)q->consumed<<32)|q->usage);
        pkg_observe("QUERY MASK ",q->seen);
        pkg_observe("PC:DECODE ",((UINT64)w02.guest_if.decoded_pc<<32)|w02.guest_if.decoded_op);
        if (w02.stage_kind_seen) pkg_observe("CPU CLASS ",w02.stage_kind);
        if (w02.stage_arg_seen) pkg_observe("REQUEST ARG ",w02.stage_arg);
        if (w02.stage_msr_seen) pkg_observe("MSR INDEX ",w02.stage_msr);
        if (w02.stage_target) pkg_observe("CALL DEST ",w02.stage_target);
        if (w02.alloc_mem) pkg_observe("LAST DATA EA",w02.alloc_ea);
        if (w02.stage_result_seen) pkg_observe("NT STATUS ",w02.stage_result);
    } else
#endif
    if (w02.guest_if.call || w02.guest_if.site) {
        const W04GuestIf *wi=&w02.guest_if;
        pkg_observe("SEG RETURN ",w02.dt.seg_return); pkg_observe("STI CALL ",wi->call); pkg_observe("STI FRAME ",wi->frame);
        pkg_observe("STI CALLER ",wi->caller); pkg_observe("STI SITE ",wi->site);
        if (wi->site) {
            pkg_observe("FLAGS BEFORE",wi->initial); pkg_observe("SHAD BEFORE ",wi->before_shadow);
        }
        if (wi->ctrl_seen) {
            pkg_observe("INT CONTROL ",wi->ctrl); pkg_observe("EVENT INJ ",wi->event);
            pkg_observe("CONTROL FAIL",wi->ctrl_bad);
            if (wi->ctrl_bad) { pkg_observe("INTERCEPTS ",wi->intercepts); pkg_observe("EXITINTINFO ",wi->exit_event); }
        }
        pkg_observe("TRIES:EDGES ",((UINT64)wi->tries<<32)|wi->accepted);
        if (wi->tries) {
            pkg_observe("EXIT1 RIP ",wi->exit_ip[0]); pkg_observe("EXIT1 FLAGS ",wi->flags[0]); pkg_observe("EXIT1 SHADOW",wi->shadow[0]);
        }
        if (wi->tries==2) {
            pkg_observe("EXIT2 RIP ",wi->exit_ip[1]); pkg_observe("EXIT2 FLAGS ",wi->flags[1]); pkg_observe("EXIT2 SHADOW",wi->shadow[1]);
        }
        if (wi->accepted) pkg_observe("IF OLD:NEW ",((UINT64)((wi->initial>>9)&1)<<32)|((wi->flags[0]>>9)&1));
        if (wi->returned) { pkg_observe("STI RETURN ",wi->returned); pkg_observe("RETURN RSP ",wi->after_rsp); }
        if (wi->continued) pkg_observe("CALLER STEP ",wi->continued);
        if (wi->arch_return) pkg_observe("ARCH RETURN ",wi->arch_return);
        if (wi->decoded_pc) pkg_observe("PC:DECODE ",((UINT64)wi->decoded_pc<<32)|wi->decoded_op);
        if (w02.stage_kind_seen) pkg_observe("CPU CLASS ",w02.stage_kind);
        if (w02.stage_arg_seen) pkg_observe("REQUEST ARG ",w02.stage_arg);
        if (w02.stage_msr_seen) pkg_observe("MSR INDEX ",w02.stage_msr);
        if (w02.stage_target) pkg_observe("CALL DEST ",w02.stage_target);
        if (w02.stage_result_seen) pkg_observe("NT STATUS ",w02.stage_result);
    } else
#endif
    if (w02.dt.state.attempted) {
        const W04SegState *audit=&w02.dt.state;
        pkg_observe("ATT:RD:OK:DB",((UINT64)audit->attempted<<48)|((UINT64)audit->sampled<<32)|
                    ((UINT64)audit->valid<<16)|audit->exited);
        if (audit->exited) {
            pkg_observe("AUDIT PC:IDX",((UINT64)audit->site<<32)|audit->index);
            pkg_observe("FAILED BITS ",audit->failed); pkg_observe("NOT READ ",audit->unavailable);
            if (audit->failed) {
                pkg_observe("FIRST FIELD ",audit->first); pkg_observe("EXPECTED ",audit->expected); pkg_observe("OBSERVED ",audit->observed);
            }
            pkg_observe("PREPOST CPL ",((UINT64)audit->pre_cpl<<32)|audit->post_cpl);
        }
#define W04_LIMIT_ROWS(i,name) do { \
    if (audit->sampled&(1u<<(i))) pkg_observe(name " GDT ",audit->limits[i].source); \
    if (audit->attempted&(1u<<(i))) pkg_observe(name " BEFORE ",audit->limits[i].before); \
    if (audit->exited&(1u<<(i))) pkg_observe(name " AFTER ",audit->limits[i].after); \
} while (0)
        W04_LIMIT_ROWS(0,"CS"); W04_LIMIT_ROWS(1,"DS"); W04_LIMIT_ROWS(2,"ES");
        W04_LIMIT_ROWS(4,"GS"); W04_LIMIT_ROWS(3,"FS"); W04_LIMIT_ROWS(5,"SS");
#undef W04_LIMIT_ROWS
        if (w02.dt.seg_landing) pkg_observe("FAR LANDED ",w02.dt.seg_landing);
        pkg_observe("SEG RESTORED",w02.dt.seg_count);
        if (w02.dt.seg_return) pkg_observe("SEG RETURN ",w02.dt.seg_return);
        if (!audit->exited || w02.dt.seg_index!=audit->index)
            pkg_observe("NEXT SEL:IDX",((UINT64)w02.dt.seg_operand<<32)|w02.dt.seg_index);
        if (w02.stage_kind_seen) pkg_observe("CPU CLASS ",w02.stage_kind);
        if (w02.stage_msr_seen) pkg_observe("MSR INDEX ",w02.stage_msr);
        if (w02.stage_arg_seen) pkg_observe("REQUEST ARG ",w02.stage_arg);
        if (w02.stage_target || w02.stage_efi_push) pkg_observe("CALL DEST ",w02.stage_target);
    } else
#else
    if (w02.dt.state.site) {
        const W04SegState *audit=&w02.dt.state;
        pkg_observe("AUDIT PC ",audit->site); pkg_observe("AUDIT INDEX ",audit->index);
        pkg_observe("FAILED BITS ",audit->failed); pkg_observe("NOT READ ",audit->unavailable);
        if (audit->failed) {
            pkg_observe("FIRST FIELD ",audit->first); pkg_observe("EXPECTED ",audit->expected); pkg_observe("OBSERVED ",audit->observed);
        }
        pkg_observe("WANT SELATTR",((UINT64)audit->want_sel<<32)|audit->want_attr);
        pkg_observe("PRE SELATTR ",((UINT64)audit->pre_sel<<32)|audit->pre_attr);
        pkg_observe("POST SELATTR",((UINT64)audit->post_sel<<32)|audit->post_attr);
        pkg_observe("PRE BASE ",audit->pre_base); pkg_observe("POST BASE ",audit->post_base);
        pkg_observe("PREPOST CPL ",((UINT64)audit->pre_cpl<<32)|audit->post_cpl);
        pkg_observe("WANT IP ",audit->want_ip); pkg_observe("AUDIT IP ",audit->got_ip);
        pkg_observe("WANT SP ",audit->want_sp); pkg_observe("AUDIT SP ",audit->got_sp);
        if (w02.dt.seg_landing) pkg_observe("FAR LANDED ",w02.dt.seg_landing);
        if (audit->index) {
            pkg_observe("FAR D:B:A ",((UINT64)w02.dt.far_attr<<32)|((UINT64)audit->far_pre_attr<<16)|audit->far_post_attr);
            pkg_observe("FAR SEL:CPL ",((UINT64)audit->far_post_sel<<32)|audit->far_post_cpl);
        }
        pkg_observe("SEG RESTORED",w02.dt.seg_count);
        if (w02.dt.seg_return) pkg_observe("SEG RETURN ",w02.dt.seg_return);
        if (w02.dt.seg_operand!=audit->want_sel || w02.dt.seg_index!=audit->index) {
            pkg_observe("NEXT SEL:IDX",((UINT64)w02.dt.seg_operand<<32)|w02.dt.seg_index);
        }
        if (w02.stage_kind_seen) pkg_observe("CPU CLASS ",w02.stage_kind);
        if (w02.stage_msr_seen) pkg_observe("MSR INDEX ",w02.stage_msr);
        if (w02.stage_arg_seen) pkg_observe("REQUEST ARG ",w02.stage_arg);
        if (w02.stage_target || w02.stage_efi_push) pkg_observe("CALL DEST ",w02.stage_target);
    } else
#endif
#endif
    if (w02.stage_start) {
        pkg_observe("IMAGE BASE ",w02.boot_base); pkg_observe("EMPTY PATH ",w02.post_empty);
        pkg_observe("PAGE STATUS ",w02.alloc_status); pkg_observe("STAGE OPS ",w02.w04_steps-w02.stage_start);
        pkg_observe("STAGE MARKS ",w02.stage_marks); pkg_observe("CALL DEPTH ",w02.post_depth);
#ifndef HV_W04_GUEST_TSC_READ
        pkg_observe("CONTEXT OPS ",w02.stage_ctx.receipts);
        if (w02.stage_ctx.receipts) pkg_observe("GUEST CR3 ",w02.stage_ctx.cr3);
        if (w02.stage_block) pkg_observe("PARAM BLOCK ",w02.stage_block);
        if (w02.stage_fw) pkg_observe("FW PARAMS ",w02.stage_fw);
        if (w02.stage_marks&W04Library) pkg_observe("LIB FLAGS ",w02.stage_libflags);
        if (w02.stage_fwret) pkg_observe("FW STATUS ",w02.stage_fwstatus);
        pkg_observe("CLOCK READS ",w02.stage_tsc_reads);
#else
#ifdef HV_W04_GUEST_CR0
#ifdef HV_W04_GUEST_CR3
#ifdef HV_W04_GUEST_GDTR
        if (w02.dt.context) {
            pkg_observe("DT CONTEXT ",w02.dt.context); pkg_observe("DT TRAPPED ",w02.dt.trapped);
            pkg_observe("DT LOADED ",w02.dt.loaded); pkg_observe("DT PERSIST ",w02.dt.survived);
#ifdef HV_W04_FIRMWARE_GDT
            if (w02.dt.sampled&1) pkg_observe("VTF GDT RO ",w02.dt.firmware_gdt);
            if (w02.dt.firmware_walk_error) {
                pkg_observe("GDT WALK ERR",w02.dt.firmware_walk_error); pkg_observe("WALK LEVEL ",w02.root.level);
                pkg_observe("WALK TABLE ",w02.root.bad_table);
            }
#endif
#ifdef HV_W04_SEGMENT_RESTORE
            if (w02.dt.far_seen) {
                pkg_observe("FAR TARGET ",w02.dt.far_ip); pkg_observe("FAR CS WORD ",w02.dt.far_cs);
                if (w02.dt.far_attr_seen) pkg_observe("FAR CS ATTR ",w02.dt.far_attr);
                if (w02.dt.seg_landing) pkg_observe("FAR LANDED ",w02.dt.seg_landing);
                pkg_observe("SEG RESTORED",w02.dt.seg_count); pkg_observe("SEG INDEX ",w02.dt.seg_index);
                pkg_observe("SEG SELECTOR",w02.dt.seg_operand);
                if (w02.dt.seg_return) pkg_observe("SEG RETURN ",w02.dt.seg_return);
            } else
#endif
            {
            if (w02.dt.sampled&1) {
                pkg_observe("GDTR BASE ",w02.dt.base[0]); pkg_observe("GDTR LIMIT ",w02.dt.limit[0]);
            }
            if (w02.dt.trapped&1) pkg_observe("GDTR NRIP ",w02.dt.nrip[0]);
            if (w02.dt.sampled&2) {
                pkg_observe("IDTR BASE ",w02.dt.base[1]); pkg_observe("IDTR LIMIT ",w02.dt.limit[1]);
            }
            if (w02.dt.trapped&2) pkg_observe("IDTR NRIP ",w02.dt.nrip[1]);
            if (w02.dt.local_seen) pkg_observe("LDT SELECTOR",w02.dt.selector);
            if (w02.dt.local_after) pkg_observe("LDTR RETIRED",w02.dt.local_after);
            if (w02.dt.far_seen) {
                pkg_observe("FAR TARGET ",w02.dt.far_ip); pkg_observe("FAR CS WORD ",w02.dt.far_cs);
            }
            }
        } else
#endif
        if (w02.root.seen) {
            pkg_observe("ROOT SLOT ",w02.root.origin); pkg_observe("CR3 BEFORE ",w02.root.old);
            pkg_observe("CR3 FROM RAX",w02.root.requested); pkg_observe("CR3 TRAPPED ",w02.root.trapped);
            if (w02.root.trapped) pkg_observe("CR3 NRIP ",w02.root.nrip);
            pkg_observe("CR3 ACCEPTED",w02.root.accepted);
            if (w02.root.retired) pkg_observe("CR3 RETIRED ",w02.root.retired);
            if (w02.root.returned) pkg_observe("CR3 RETURN ",w02.root.returned);
            if (w02.root.fault) {
                pkg_observe("WALK REASON ",w02.root.fault); pkg_observe("WALK VA ",w02.root.bad_va);
                pkg_observe("WALK TABLE ",w02.root.bad_table); pkg_observe("WALK LEVEL ",w02.root.level);
            }
        } else
#endif
        {
        if (w02.w04_pc-w02.boot_base==W04PagingCr0 || w02.w04_pc-w02.boot_base==W04PagingCr4) {
            pkg_observe("EXIT NRIP ",FIELD(UINT64,NextRip)); pkg_observe("ASSISTS ",(UINT32)w02.paging.assists);
        }
        if (w02.paging.nrip[W04ReadCr0]) {
            pkg_observe("CR0 TO RAX ",w02.paging.value[W04ReadCr0]); pkg_observe("CR0 NRIP ",w02.paging.nrip[W04ReadCr0]);
            if (w02.paging.retired[W04ReadCr0]) pkg_observe("CR0 RETIRED ",w02.paging.retired[W04ReadCr0]);
        }
        if (w02.paging.nrip[W04ReadEfer]) {
            pkg_observe("EFER EDX:EAX",w02.paging.value[W04ReadEfer]); pkg_observe("EFER NRIP ",w02.paging.nrip[W04ReadEfer]);
            if (w02.paging.retired[W04ReadEfer]) pkg_observe("EFER RETIRED",w02.paging.retired[W04ReadEfer]);
        }
        if (w02.paging.nrip[W04ReadCr4]) {
            pkg_observe("CR4 TO RAX ",w02.paging.value[W04ReadCr4]); pkg_observe("CR4 NRIP ",w02.paging.nrip[W04ReadCr4]);
            if (w02.paging.retired[W04ReadCr4]) pkg_observe("CR4 RETIRED ",w02.paging.retired[W04ReadCr4]);
        }
        }
        if (w02.paging.returns) {
            pkg_observe("QUERY RETURN",w02.paging.first_return); pkg_observe("QUERY AL ",w02.paging.first_al);
        }
#else
        pkg_observe("RDTSC READS ",w02.stage_tsc_reads); pkg_observe("MSR TSC READ",w02.tsc_answers);
        if (w02.tsc_answers) {
            pkg_observe("TSC PC ",w02.tsc_pc); pkg_observe("TSC NRIP ",w02.tsc_nrip);
            pkg_observe("TSC EDX:EAX ",w02.tsc_value);
            if (w02.tsc_retired) pkg_observe("AFTER RETIRE",w02.tsc_retired);
        }
#endif
        if (w02.stage_arg_seen) pkg_observe("REQUEST ARG ",w02.stage_arg);
#endif
        if (w02.stage_msr_seen) pkg_observe("MSR INDEX ",w02.stage_msr);
        if (w02.stage_kind_seen) pkg_observe("CPU CLASS ",w02.stage_kind);
        if (w02.stage_target || w02.stage_efi_push) pkg_observe("CALL DEST ",w02.stage_target);
        if (w02.stage_efi_push) pkg_observe("EFI PUSH ",w02.stage_efi_push);
        if (w02.stage_result_seen) pkg_observe("NT STATUS ",w02.stage_result);
        if (w02.alloc_mem) pkg_observe("DATA EA ",w02.alloc_ea);
    } else
#endif
#ifdef HV_W04_POST_ALLOCATE
    if (w02.post_start) {
        pkg_observe("IMAGE BASE ",w02.boot_base); pkg_observe("PAGE STATUS ",w02.alloc_status);
        pkg_observe("PAGE STORED ",w02.alloc_stored); pkg_observe("RETURN WORD ",w02.alloc_output);
        pkg_observe("APP STEPS ",w02.w04_steps-w02.post_start); pkg_observe("CALL DEPTH ",w02.post_depth);
        pkg_observe("SOURCE PATH ",w02.w04_registered_path);
        if (w02.post_file_seen) pkg_observe("FILE PATH ",w02.post_file);
        pkg_observe("NODE READS ",w02.post_reads);
        if (FIELD(UINT64,ExitCode)==0x46 || FIELD(UINT64,ExitCode)==0x47) {
            pkg_observe("GUEST CR0 ",FIELD(UINT64,Cr0)); pkg_observe("GUEST CR4 ",FIELD(UINT64,Cr4));
        }
        if (w02.post_dev_out) pkg_observe("DEV OPTION ",w02.post_dev_out);
        if (w02.post_dev_return) pkg_observe("DEV STATUS ",w02.post_dev_status);
        if (w02.post_range_seen) {
            pkg_observe("SOURCE BASE ",w02.post_address); pkg_observe("END - START ",w02.post_length);
        }
        if (w02.post_header_seen) pkg_observe("FILE HEADER ",w02.post_file_header);
        if (w02.post_file_out) pkg_observe("FILE OPTION ",w02.post_file_out);
        if (w02.post_file_return) {
            pkg_observe("FILE STATUS ",w02.post_file_status); pkg_observe("EMPTY PATH ",w02.post_empty);
        }
        pkg_observe("APP RETURN ",w02.post_app_return);
        if (w02.alloc_mem) pkg_observe("DATA EA ",w02.alloc_ea);
    } else
#endif
#ifdef HV_W04_ALLOCATE_RETURN
    if (w02.w04_after_steps==W04AfterSetupSteps+1) {
        /* Do not label volatile R8/R9 as the original arguments after DXE ran. */
        pkg_observe("IMAGE BASE ",w02.boot_base); pkg_observe("DXE BASE ",w02.relocated[W02Peims]);
        pkg_observe("PAGE ENTRY ",w02.relocated[W02Peims]+W04PagesDxe);
        pkg_observe("PRECALL RSP ",w02.w04_second_rsp); pkg_observe("PAGE PUSH ",w02.w04_pages_push);
        pkg_observe("PAGE WORD ",w02.w04_second_rsp+W04PagesWord); pkg_observe("PAGE INPUT ",w02.w04_pages_input);
        pkg_observe("ALLOC STEPS ",w02.w04_steps-w02.alloc_start);
        if (w02.alloc_mem) pkg_observe("DATA EA ",w02.alloc_ea);
        pkg_observe("PAGE STORED ",w02.alloc_stored);
        if (w02.alloc_stored) pkg_observe("STORED WORD ",w02.alloc_written);
        pkg_observe("PAGE RETURN ",w02.alloc_returned);
        if (w02.alloc_returned) {
            pkg_observe("PAGE STATUS ",w02.alloc_status); pkg_observe("RETURN RSP ",w02.alloc_rsp);
            pkg_observe("RETURN WORD ",w02.alloc_output);
        }
        if (w02.alloc_compared) {
            pkg_observe("CMP RDX ",gpr[2]); pkg_observe("CMP RCX ",gpr[1]); pkg_observe("CF ",FIELD(UINT64,Flags)&1);
        }
    } else {
#endif
    pkg_observe("IMAGE BASE ",w02.boot_base); pkg_observe("ENTRY PC ",w02.boot_pc);
    pkg_observe("ENTRY NEXT ",w02.boot_next); pkg_observe("ENTRY STEPS ",w02.boot_steps);
    pkg_observe("EFI TABLE ",w02.boot_table); pkg_observe("PHASE ",w02.phase);
#ifdef HV_W04_RETURN
    pkg_observe("BOOT SVCS ",w02.w04_bs);
    if (w02.w04_service) {
        pkg_observe("CALL TARGET ",w02.w04_callee); pkg_observe("PRECALL RSP ",w02.w04_pre_rsp);
        pkg_observe("PUSHED PC ",w02.w04_pushed_pc);
    }
    pkg_observe("RETURNED ",w02.w04_returned);
    if (w02.w04_returned) pkg_observe("EFI STATUS ",w02.w04_efi_status);
#ifdef HV_W04_CALLER
    pkg_observe("CALLER STEPS",w02.w04_caller_steps); pkg_observe("BRANCH RVA ",w02.w04_branch_rva);
#ifdef HV_W04_SOURCE_DEVICE
    pkg_observe("SOURCE STEPS",w02.w04_source_steps);
    if (w02.w04_first_out) pkg_observe("FIRST OUT ",w02.w04_first_out);
    if (w02.w04_loaded_seen) pkg_observe("LOADED PTR ",w02.w04_loaded);
    if (w02.w04_device_seen) pkg_observe("DEVICE ",w02.w04_device);
#ifdef HV_W04_BUFFER_SOURCE
    pkg_observe("SRC HANDLE ",w02.w04_registered_device); pkg_observe("PATH WRITTEN",w02.w04_path_written);
#endif
#ifdef HV_W04_AFTER_SOURCE
    /* Reuse the five argument/GUID rows once the caller actually advances.
     * Keep the earlier diagnostics on every stop before that point. */
    if (w02.w04_after_steps) {
        pkg_observe("AFTER STEPS ",w02.w04_after_steps);
        if (w02.w04_after_steps>=5) pkg_observe("PAGE WORD ",gpr[7]); /* observed R9 */
        if (w02.w04_after_steps>=7) pkg_observe("PAGE INPUT ",w02.w04_pages_input);
        if (w02.w04_after_steps>=10) pkg_observe("PAGE COUNT ",gpr[6]); /* observed R8 */
        if (w02.w04_after_steps==W04AfterSetupSteps+1) pkg_observe("PAGE PUSH ",w02.w04_pages_push);
    } else
#endif
    {
        if (w02.w04_second_seen) {
            pkg_observe("SECOND RCX ",w02.w04_second_rcx); pkg_observe("SECOND RDX ",w02.w04_second_rdx);
            pkg_observe("SECOND OUT ",w02.w04_second_out);
        }
        if (w02.w04_guid_seen) { pkg_observe("GUID LO ",w02.w04_guid_lo); pkg_observe("GUID HI ",w02.w04_guid_hi); }
    }
    if (w02.w04_second_target) {
        pkg_observe("SECOND ENTRY",w02.w04_second_target); pkg_observe("SECOND PUSH ",w02.w04_second_push);
        pkg_observe("SECOND RSP ",w02.w04_second_rsp);
    }
    pkg_observe("RETURN TWO ",w02.w04_second_returned);
    if (w02.w04_second_returned) pkg_observe("STATUS TWO ",w02.w04_second_status);
#endif
#endif
#endif
#ifdef HV_W04_ALLOCATE_RETURN
    }
#endif
    pkg_observe("POST STEPS ",w02.w04_steps); pkg_observe("POST PC ",w02.w04_pc);
    pkg_observe("NEXT TARGET ",w02.w04_target); pkg_observe("SERVICE OFF ",w02.w04_service);
    pkg_observe("RIP ",FIELD(UINT64,Rip)); pkg_observe("RSP ",FIELD(UINT64,Rsp));
    pkg_observe("EXIT ",FIELD(UINT64,ExitCode)); pkg_observe("INFO1 ",FIELD(UINT64,Info1));
    pkg_observe("INFO2 ",FIELD(UINT64,Info2)); pkg_observe("DR6 ",FIELD(UINT64,Dr6));
#else
    if (ev.before>=W01_CODE_GPA && ev.before<=0xffffffffu) {
        const UINT8 *p=flash+(UINTN)(ev.before-W01_FLASH_GPA);
        for (unsigned i=0;i<8 && ev.before+i<=0xffffffffu;++i) ev.bytes|=(UINT64)p[i]<<(i*8);
    }
    pkg_observe("RESET EXIT ",ev.reset_exit); pkg_observe("RESET INFO ",ev.reset_info);
    pkg_observe("RESET RAW ",ev.reset_raw); pkg_observe("RESET PC ",ev.reset_pc);
    pkg_observe("PM32 RIP ",ev.reached32); pkg_observe("LONG RIP ",ev.reached64);
#ifndef HV_W03
    pkg_observe("CPUID COUNT ",ev.cpuid); pkg_observe("EFER COUNT ",ev.efer_io);
#endif
    pkg_observe("ENTRIES ",ev.entries); pkg_observe("STEPS ",ev.steps);
    pkg_observe("BEFORE PC ",ev.before); pkg_observe("BYTES LE ",ev.bytes);
    pkg_observe("EXIT ",FIELD(UINT64,ExitCode)); pkg_observe("INFO1 ",FIELD(UINT64,Info1));
#ifndef HV_W03
    pkg_observe("RAW GPA ",FIELD(UINT64,Info2)); pkg_observe("CS BASE ",FIELD(UINT64,Cs+8));
    pkg_observe("CS ",FIELD(UINT16,Cs)); pkg_observe("RIP ",FIELD(UINT64,Rip));
#else
    pkg_observe("RAW GPA ",FIELD(UINT64,Info2)); pkg_observe("RIP ",FIELD(UINT64,Rip));
#endif
    pkg_observe("CR0 ",FIELD(UINT64,Cr0)); pkg_observe("CR3 ",FIELD(UINT64,Cr3));
    pkg_observe("CR4 ",FIELD(UINT64,Cr4)); pkg_observe("RAX ",FIELD(UINT64,Rax));
    pkg_observe("RCX ",gpr[1]); pkg_observe("DR6 ",FIELD(UINT64,Dr6));
#ifdef HV_W02
    pkg_observe("SEC FETCH ",w02.sec_pc); pkg_observe("PHASE ",w02.phase);
    pkg_observe("FV HASHED ",w02.fvs); pkg_observe("PEI OUT PC ",w02.pei_pc);
    pkg_observe("PEI PAGE ",w02.pei_page); pkg_observe("DXE OUT PC ",w02.dxe_pc);
    pkg_observe("W02 OPS ",w02.ops);
    pkg_observe("IO COUNT ",w02.io); pkg_observe("RDX ",gpr[2]); pkg_observe("RSP ",FIELD(UINT64,Rsp));
    pkg_observe("ELAPSED100NS",__readmsr(0x40000020)-w02.start);
#ifdef HV_W03
    pkg_observe("READY PC ",w02.ready_pc); pkg_observe("IMAGE BASE ",w02.boot_base);
    pkg_observe("ENTRY RVA ",W03_ENTRY_RVA); pkg_observe("ENTRY PC ",w02.boot_pc);
    pkg_observe("ENTRY NEXT ",w02.boot_next); pkg_observe("EFI HANDLE ",w02.boot_handle);
    pkg_observe("EFI TABLE ",w02.boot_table); pkg_observe("ENTRY RSP ",w02.boot_rsp);
    pkg_observe("ENTRY STEPS ",w02.boot_steps);
#endif
#endif
#endif
    return reason;
}
#ifdef HV_W04
#undef pkg_observe
#endif
#endif
