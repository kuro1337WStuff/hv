/** @file w04_stage_runtime.h Continue the sealed Windows stage until a real service, CPU requirement, or return. */
#ifndef HV_W04_STAGE_RUNTIME_H
#define HV_W04_STAGE_RUNTIME_H
#include "w04_stage_context_runtime.h"
#include "w04_stage_vector_runtime.h"
#ifdef HV_W04_GUEST_TSC_READ
#include "w04_guest_tsc.h"
#endif
/* Implemented by the inherited W02 platform. Only its already-established RDTSC model is reachable here. */
static const char *w02_sys(UINT8 *vmcb, UINT64 *g, W02State *s, W02Insn d);

static BOOLEAN w04_stage_text(UINT8 *vmcb,W02State *s,UINT64 ip)
{
    return w02_inside(ip,s->boot_base+W03_TEXT_RVA,W03_TEXT_LEN) && w02_identity(vmcb,ip,FALSE,TRUE) &&
           w04_ram_leaf(vmcb,(UINT32)ip&~0xfffu,5);
}
#ifdef HV_W04_GUEST_CR0
#include "w04_guest_cr_runtime.h"
#endif
#ifdef HV_W04_GUEST_CR3
#include "w04_guest_cr3_runtime.h"
#endif
#ifdef HV_W04_GUEST_GDTR
#include "w04_guest_dt_runtime.h"
#endif
static const char *w04_stage_call_input(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 rva,UINT64 target)
{
    UINT32 base=s->boot_base;
    switch (rva) {
    case W04MainCall:
        if (s->stage_marks!=W04Built || s->post_depth || target!=base+W04MainEntry || g[1]!=s->stage_block ||
            FIELD(UINT64,Rax)!=s->stage_block) return "W04 MAIN HANDOFF INPUT";
        break;
    case W04LibCall:
        if (s->stage_marks!=(W04Built|W04Main) || target!=base+W04LibEntry || g[1]!=s->stage_block ||
            !w04_stack_word(s,g[2]) || g[2]+64>s->boot_rsp || !w04_one_page(g[2],64)) return "W04 LIBRARY HANDOFF INPUT";
        s->stage_libflags=w04_post_u32(w02_back(vmcb,g[2],64));
        break;
    case W04FwCall:
        if (!(s->stage_marks&W04Library) || target!=base+W04FwEntry || g[1] || g[2]!=s->stage_fw) return "W04 FW INIT INPUT";
        break;
    case W04ArchCall:
        if (!(s->stage_marks&W04Installed) || target!=base+W04ArchEntry || g[1]) return "W04 ARCH INIT INPUT";
        break;
    }
    return NULL;
}
static const char *w04_stage_returned(UINT8 *vmcb,W02State *s,UINT32 rva)
{
    UINT64 ax=FIELD(UINT64,Rax);
    switch (rva) {
    case W04InputRet: {
        if (s->post_depth || FIELD(UINT64,Rsp)!=s->boot_rsp-40u) return "W04 INPUT RETURN FRAME";
        s->stage_block=ax;
        if (!ax) return "W04 WINDOWS PARAMETER NULL";
        if (!w04_stage_parameters(vmcb,s,ax)) return "W04 WINDOWS PARAMETER BLOCK";
        s->stage_fw=(UINT32)ax+w04_post_u32(w02_back(vmcb,ax+0x30,4));
        s->stage_marks|=W04Built; break;
    }
    case W04FwRet: {
        if (!(s->stage_marks&W04Firmware)) return "W04 FW RETURN ORDER";
        s->stage_fwstatus=(UINT32)ax; s->stage_fwret=TRUE;
        if ((INT32)ax<0) return "W04 FW INIT RETURNED ERROR";
        /* Private Windows globals, sampled after the real phase-zero return. */
        UINT32 q=s->boot_base+0x19ff70;
        if (!w04_source_private(vmcb,q,0x20)) return "W04 FW GLOBAL MAPPING";
        const UINT8 *p=w02_back(vmcb,q,0x20);
        if (w03_le64(p)!=s->w04_bs || w03_le64(p+8)!=s->boot_table || w03_le64(p+0x18)!=s->boot_handle)
            return "W04 FW GLOBAL MISMATCH";
        s->stage_marks|=W04Installed; break;
    }
    case W04LibRet:
        s->stage_result=(UINT32)ax; s->stage_result_seen=TRUE; return "W04 BOOT LIBRARY RETURN";
    case W04MainRet:
        s->stage_result=(UINT32)ax; s->stage_result_seen=TRUE; return "W04 BOOT MANAGER RETURN";
    }
    return NULL;
}
#ifdef HV_W04_SEGMENT_RESTORE
#include "w04_segment_runtime.h"
#endif
#ifdef HV_W04_GUEST_IF
#include "w04_guest_if_runtime.h"
#endif
#ifdef HV_W04_BOOT_CPUID
#include "w04_boot_cpuid_runtime.h"
#endif
#ifdef HV_W04_AFTER_BOUND
#include "w04_after_bound_runtime.h"
#endif
#ifdef HV_W04_BOOT_MAP
#include "w04_boot_map_runtime.h"
#endif
#ifdef HV_W04_DXE_BINDING
#include "w04_dxe_binding_runtime.h"
#include "w04_bound_pages_runtime.h"
#endif
#ifdef HV_W04_MAP_POPULATION
#include "w04_population_owner_runtime.h"
#include "w04_population_windows_runtime.h"
#endif
#ifdef HV_W04_CALL_STOP
/** Called only on a terminal path, before the proposed CALL. The existing
 * stage guard checked the live RSP and stack page. Require an independent
 * walk from the recorded root before comparing return words. A valid push
 * slot is on that same page. Do not follow an indirect operand.
 * AMD64 APM Vol. 3, CALL (near): the push is eight bytes in 64-bit mode;
 * rel32 is signed and relative to the end of the instruction.
 */
static void w04_call_snapshot(UINT8 *vmcb,W02State *s,UINT32 pc,const UINT8 *p,UINT64 rsp,BOOLEAN direct,unsigned stopped)
{
    W04CallStop *q=&s->call_stop;
    q->stopped=stopped;
    q->slot=rsp-8;
    q->blockers=w04_call_blockers(s->post_depth,w04_stack_word(s,q->slot));
    if (direct) {
        q->direct=1;
        q->destination=(UINT64)pc+5+(INT64)(INT32)w04_post_u32(p+1);
        q->in_text=w04_stage_text(vmcb,s,q->destination);
    }
    UINT32 page=s->boot_rsp&~0xfffu;
    q->stack_proven=w04_pop_win_pages(vmcb,s,page,W01Page,TRUE,FALSE);
    if (!q->stack_proven) return;
    const UINT64 *words=(const UINT64 *)w02_back(vmcb,page,W01Page);
    q->verified=w04_call_prefix(words,s->boot_rsp,rsp,s->post_depth,s->post_sp,s->post_ret);
}
#endif

/** RDTSC uses the inherited W02 device. Other than the opt-in CPL0 TSC read alias, MSRs are terminal. */
static const char *w04_stage_clock(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,W02Insn d)
{
    BOOLEAN rdmsr=d.k==W02Msr && d.op2==0x32;
#ifdef HV_W04_GUEST_TSC_READ
    const UINT32 index=(UINT32)g[1];
    if (d.k==W02Msr && d.n==2 && d.op2==0x30) {
        s->stage_arg=(UINT32)g[1]; s->stage_arg_seen=TRUE; return "W04 WRMSR NOT EXECUTED";
    }
#endif
    if (d.n!=2 || (!rdmsr && d.k!=W02Tsc)) return "W04 STAGE SYSTEM FORM";
    if (rdmsr) {
        if (!(FIELD(UINT32,Intercepts)&(1u<<28)) || FIELD(UINT64,MsrpmPa)!=(UINTN)w01_page(vmcb,Msrpm)) return "W04 STAGE MSR GUARD";
#ifdef HV_W04_GUEST_TSC_READ
        if (FIELD(UINT8,0x4cb) || (FIELD(UINT16,Cs)&3) ||
            !w04_msr_trapped(index,w01_page(vmcb,Msrpm))) return "W04 STAGE MSR PERMISSION";
#endif
    } else if (!(FIELD(UINT32,Intercepts)&(1u<<14))) return "W04 STAGE TSC GUARD";
    ++s->ops; w01_enter(vmcb,g,e);
    if (rdmsr) {
        const UINT64 rip=FIELD(UINT64,Rip), nrip=FIELD(UINT64,NextRip), code=FIELD(UINT64,ExitCode), info=FIELD(UINT64,Info1);
        if (!w04_stage_msr_receipt(pc,rip,nrip,code,info))
            return "W04 STAGE RDMSR EXIT";
#ifdef HV_W04_GUEST_TSC_READ
        if ((UINT32)g[1]!=index) return "W04 STAGE MSR INDEX CHANGED";
#endif
        s->stage_msr=(UINT32)g[1]; s->stage_msr_seen=TRUE;
#ifdef HV_W04_GUEST_TSC_READ
        if (s->stage_msr==0x10) {
            UINT64 ax, dx;
            if ((FIELD(UINT16,Cs)&3) || !w04_guest_tsc(s->stage_msr,FIELD(UINT8,0x4cb),pc,rip,nrip,code,info,
                    &s->timer,&ax,&dx)) return "W04 TSC READ RECEIPT";
            FIELD(UINT64,Rax)=ax; g[2]=dx; FIELD(UINT64,Rip)=nrip;
            s->w04_target=s->tsc_nrip=(UINT32)nrip; s->tsc_pc=pc; s->tsc_value=(dx<<32)|ax;
            s->tsc_retired=0; s->tsc_resume_pending=TRUE; ++s->tsc_answers; ++s->w04_steps;
            return NULL;
        }
#endif
#ifdef HV_W04_GUEST_CR0
        if (s->stage_msr==MSR_EFER && pc-s->boot_base==W04PagingEfer) return w04_query_efer(vmcb,g,s,pc,d);
#endif
        return "W04 GUEST RDMSR REQUEST";
    }
    if (FIELD(UINT64,Rip)!=pc || FIELD(UINT64,ExitCode)!=0x6e) return "W04 STAGE RDTSC EXIT";
    const char *stop=w02_sys(vmcb,g,s,d); if (stop) return stop;
    FIELD(UINT64,Rip)=s->w04_target=pc+2; ++s->w04_steps; ++s->stage_tsc_reads;
    return NULL; /* modeled read, not a native #DB retirement; e->steps unchanged */
}

/* No emulation of control flow or service results. Vector and architecture handlers certify their own
 * widths, full operand ranges and hardware receipts; the scalar path uses the shared W04 operand gate. */
static const char *w04_stage_step(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,const UINT8 *p,UINT32 avail,W02Insn d)
{
    UINT32 depth=s->post_depth, rva=pc-s->boot_base;
    UINT64 rsp=FIELD(UINT64,Rsp), frame=0, stacked=0;
    if (depth>W04PostDepth || !w04_stack_page(vmcb,s) || !w04_stack_word(s,rsp)) return "W04 STAGE STACK PAGE";
    if (depth) {
        frame=s->post_sp[depth-1];
        if (rsp>frame || !w04_stack_word(s,frame)) return "W04 STAGE FRAME RANGE";
        stacked=w03_le64(w02_back(vmcb,frame,8));
        if (stacked!=s->post_ret[depth-1]) return "W04 STAGE CHANGED FRAME";
    } else if (rsp!=s->boot_rsp-40u || rva<W04InputRet || rva>W04MainCall) return "W04 EFI ENTRY PATH";
#ifdef HV_W04_GUEST_CR3
    W04RootSwitch *root=&s->root;
    if (root->armed && rva!=W04RootWrite) root->armed=0;
    if (root->accepted && !root->returned) {
        if (!w04_root_guard(vmcb) || FIELD(UINT64,Cr3)!=root->requested || frame!=root->stack || stacked!=root->caller ||
            (!root->retired ? (rva!=W04RootAdd || rsp+0x28!=frame || avail<4 ||
                p[0]!=0x48 || p[1]!=0x83 || p[2]!=0xc4 || p[3]!=0x28) :
                (rva!=W04RootRet || rsp!=frame || !avail || p[0]!=0xc3))) return "W04 CR3 EPILOGUE";
    }
#endif
#ifdef HV_W04_SEGMENT_RESTORE
    if (s->dt.seg_landing && !s->dt.seg_return)
        return w04_segment_step(vmcb,g,e,s,pc,frame,stacked,p,avail);
#endif
#ifdef HV_W04_BOOT_CPUID
    if (s->boot_cpu.active) {
        if (rva>=W04CpuOp && rva<=W04CpuRet) return w04_cpu_step(vmcb,g,e,s,pc,frame,stacked,d);
        if (s->boot_cpu.phase || (rva!=W04CpuEntry && rva!=W04CpuEntry+2 && rva!=W04CpuEntry+4 && rva!=W04CpuEntry+6))
            return "W04 CPUID HELPER ESCAPE";
    }
#endif
    BOOLEAN handled=FALSE;
    const char *stop=w04_stage_context(vmcb,g,e,s,pc,p,avail,d,&handled);
    if (handled || stop) return stop;
#ifdef HV_W04_MAP_POPULATION
    if (w04_pop_vector_site(s,pc)) return w04_pop_vector(vmcb,g,e,s,pc,p,avail);
#endif
    stop=w04_stage_vector(vmcb,g,e,s,pc,p,avail,&handled);
    if (handled || stop) return stop;
    if (!d.n || d.n>avail || (!w04_one_page(pc,d.n) && !w04_stage_text(vmcb,s,(UINT64)pc+d.n-1))) return "W04 STAGE FETCH EXTENT";
#ifdef HV_W04_GUEST_CR0
    if (rva==W04PagingCr0 || rva==W04PagingCr4) return w04_query_cr(vmcb,g,e,s,pc,frame,d);
#endif
#ifdef HV_W04_GUEST_CR3
    if (rva==W04RootWrite) return w04_root_cr3(vmcb,g,e,s,pc,d,frame,stacked);
#ifdef HV_W04_GUEST_GDTR
    if (rva==W04DtEntry || rva==W04DtEntry+3 || rva==W04DtLocal)
        return w04_dt_step(vmcb,g,e,s,pc,frame,stacked,p,avail,d);
    if (s->dt.local_after && rva==W04DtFar) {
        if (avail<2 || p[0]!=0x48 || p[1]!=0xcb || frame!=s->dt.frame || rsp+16!=frame ||
            !w04_stack_word(s,rsp+8) || !w04_dt_private(vmcb,rsp,16)) return "W04 FAR FRAME";
        const UINT8 *words=w02_back(vmcb,rsp,16);
        s->dt.far_ip=w03_le64(words); s->dt.far_cs=w03_le64(words+8); s->dt.far_seen=1;
#ifdef HV_W04_SEGMENT_RESTORE
        return w04_segment_step(vmcb,g,e,s,pc,frame,stacked,p,avail);
#else
        return "W04 FAR RET NOT EXECUTED";
#endif
    }
#endif
    if (root->returned && d.k==W02Desc) {
        s->stage_arg=w02_ea(vmcb,g,d); s->stage_arg_seen=TRUE;
        switch ((d.modrm>>3)&7) {
        case 0: return "W04 SGDT NOT EXECUTED"; case 1: return "W04 SIDT NOT EXECUTED";
        case 2: return "W04 LGDT NOT EXECUTED"; default: return "W04 LIDT NOT EXECUTED";
        }
    }
#endif
#ifdef HV_W04_GUEST_IF
    if (s->dt.seg_return && (rva==W04IfSti || (s->guest_if.split && !s->guest_if.returned))) {
        if (rva==W04IfSti ? (d.k!=W02Flags || d.n!=1 || !w04_if_form(rva,p,avail)) :
            (rva!=W04IfSti+1 || d.k!=W02Native || d.n!=1 || d.op!=0xc3)) return "W04 STI INSN FORM";
        return w04_if_step(vmcb,g,e,s,pc,frame,stacked);
    }
#endif
#ifdef HV_W04_SEGMENT_RESTORE
    if (s->dt.seg_return && d.k==W02Flags && d.n==1 && (d.op==0xfa || d.op==0xfb))
        return d.op==0xfb?"W04 STI NOT EXECUTED":"W04 CLI NOT EXECUTED";
#endif
    if (d.k==W02Tsc || d.k==W02Msr) return w04_stage_clock(vmcb,g,e,s,pc,d);
#ifdef HV_W04_GUEST_TSC_READ
    /* Decode evidence only: no host/device request or state change, and no claim of a fresh VMEXIT. */
    if (d.k==W02Cr || d.k==W02Cpuid || d.k==W02Io) {
        s->stage_kind=d.k; s->stage_kind_seen=TRUE; s->stage_arg_seen=TRUE;
        if (d.k==W02Cr) {
            s->stage_arg=((d.modrm>>3)&7)+((d.rex&4)?8:0);
            return d.op2==0x20?"W04 CR READ NOT EXECUTED":"W04 CR WRITE NOT EXECUTED";
        }
        if (d.k==W02Cpuid) {
            s->stage_arg=((UINT64)(UINT32)g[1]<<32)|(UINT32)FIELD(UINT64,Rax); return "W04 CPUID NOT EXECUTED";
        }
        s->stage_arg=d.op<0xec?p[d.n-1]:(UINT16)g[2]; return "W04 IO NOT EXECUTED";
    }
#endif
    if (d.k!=W02Native) { s->stage_kind=d.k; s->stage_kind_seen=TRUE; return "W04 STAGE CPU REQUIREMENT"; }
    unsigned sub=(d.modrm>>3)&7, reg=(d.modrm&7)+((d.rex&1)?8:0);
    BOOLEAN direct=d.op==0xe8 && d.n==5, indirect=d.op==0xff && sub==2, ret=d.op==0xc3 && d.n==1;
    stop=w04_operands(vmcb,g,d,s,frame);
    if (stop) {
#ifdef HV_W04_CALL_STOP
        if (direct || indirect) w04_call_snapshot(vmcb,s,pc,p,rsp,direct,W04CallOperands);
#endif
        return stop;
    }
    if (s->alloc_mem && s->alloc_ea<W02Permanent) return "W04 STAGE LOW OPERAND";
    UINT64 dst=0, slot=0, service=0, load_ea=0, load_value=0;
    BOOLEAN external=FALSE;
#ifdef HV_W04_DXE_BINDING
    W04DxeBinding *bound=&s->binding;
    stop=w04_bind_before(vmcb,g,e,s,pc,d,p,frame,&slot); if (stop) return stop;
#endif
    if (direct || indirect) {
        if (depth>=W04PostDepth || !w04_stack_word(s,rsp-8)) {
#ifdef HV_W04_CALL_STOP
            w04_call_snapshot(vmcb,s,pc,p,rsp,direct,W04CallStage);
#endif
            return "W04 STAGE CALL DEPTH";
        }
        if (direct) dst=(UINT64)pc+d.n+(INT64)(INT32)w04_post_u32(p+1);
        else if (d.modrm<0xc0) { dst=w03_le64(w02_back(vmcb,s->alloc_ea,8)); slot=s->alloc_ea; }
        else {
            dst=w02_reg(vmcb,g,reg);
            if (w04_stage_slot_link(pc,s->stage_load_next,reg,s->stage_load_reg,dst,s->stage_load_value)) slot=s->stage_load_ea;
        }
        if (!w04_stage_text(vmcb,s,dst)) {
            s->stage_target=dst;
            if (!indirect || !w03_dxe_pc(vmcb,s,dst) || !w04_ram_leaf(vmcb,(UINT32)dst&~0xfffu,5)) return "W04 STAGE CALL OUTSIDE TEXT";
            if ((rsp&15) || rsp+32>s->boot_rsp || !w04_one_page(rsp-8,40)) return "W04 STAGE EFI FRAME";
            external=TRUE;
            if (slot && w04_slot(vmcb,s,slot)==dst) service=slot-s->w04_bs;
        }
        stop=w04_stage_call_input(vmcb,g,s,rva,dst); if (stop) return stop;
    } else if (ret && (!depth || rsp!=frame)) return "W04 STAGE RET FRAME";
    else if (d.op==0xff && sub==4) {
        dst=d.modrm<0xc0?w03_le64(w02_back(vmcb,s->alloc_ea,8)):w02_reg(vmcb,g,reg);
        if (!w04_stage_text(vmcb,s,dst)) { s->stage_target=dst; return "W04 STAGE INDIRECT JUMP"; }
    }
    if (d.op==0x8b && (d.rex&8) && s->alloc_mem && s->alloc_ea>=s->w04_bs && s->alloc_ea-s->w04_bs<sizeof(EFI_BOOT_SERVICES)) {
        load_ea=s->alloc_ea; load_value=w04_slot(vmcb,s,load_ea);
    }
    s->stage_load_next=0;
#ifdef HV_W04_BOOT_MAP
    W04BootMap *map=&s->map;
    UINT64 heap_size=(rva==0x324e0 && direct)?g[1]:0;
#endif
    stop=w04_retire(vmcb,g,e,s); if (stop) return stop;
    UINT64 next=FIELD(UINT64,Rip), after=FIELD(UINT64,Rsp);
    if (!w04_stack_page(vmcb,s) || !w04_stack_word(s,after)) return "W04 STAGE STACK ESCAPE";
    if (!external && !w04_stage_text(vmcb,s,next)) return "W04 STAGE TEXT ESCAPE";
#ifdef HV_W04_DXE_BINDING
    stop=w04_bind_after(vmcb,g,e,s,pc,next,rsp,after,d); if (stop) return stop;
#ifdef HV_W04_AFTER_BOUND
    stop=w04_aba_resume(vmcb,g,s,pc,next,rsp,after,d); if (stop) return stop;
#else
    if (bound->returned) {
        if (pc==bound->returned && !bound->caller_step) {
            if (d.op!=0x0f || d.op2!=0x1f || d.n!=3 || next!=pc+3 || rsp!=after) return "W04 BIND CALLER NOP";
            bound->caller_step=(UINT32)next;
        } else if (rva==0x33484 && pc==bound->caller_step) {
            if (d.op!=0x8b || d.rex!=0x48 || d.modrm!=0xf8 || next!=pc+3 || g[5]!=bound->status) return "W04 BIND STATUS COPY";
            bound->win_copy=pc;
        } else if (rva==0x9b1e4 && bound->upper_return) {
            unsigned neg=bound->nt_status>>31;
            if (d.op!=0x0f || d.op2!=0x88 || d.n!=6 || ((FIELD(UINT64,Flags)>>7)&1)!=neg ||
                next!=(UINT64)s->boot_base+(neg?0x9b76b:0x9b1ea)) return "W04 BIND NT BRANCH";
            bound->branch=pc; bound->branch_to=(UINT32)next;
        } else if (rva==0x9b1ea && pc==bound->branch_to) {
            if (!bound->is_loader || d.op!=0x8b || d.rex!=0x48 || d.modrm!=0x4d || next!=pc+4 ||
                !s->alloc_mem || s->alloc_ea!=bound->args[3] || g[1]!=bound->output) return "W04 BIND WINDOWS OUTPUT";
            bound->read_pc=pc; /* Continue the original Windows path; this receipt admits no new service. */
        }
    }
#endif
#endif
#ifdef HV_W04_BOOT_MAP
    if (map->returned && !external) {
        if (pc==map->returned && !map->resumed) {
            map->resumed=(UINT32)next; if (!map->first_step) map->first_step=(UINT32)next;
        }
        if ((rva==0x333e5 || rva==0x9b298) && d.op==0x8b && d.rex==0x48 && d.modrm==0xd8 &&
            next==pc+d.n && g[0]==map->status) map->status_read=pc;
        if (d.op==0x8b && (d.rex&8) && s->alloc_mem && next==pc+d.n) {
            unsigned rd=((d.modrm>>3)&7)+((d.rex&4)?8:0);
            for (unsigned j=0;j<4;++j) if (j!=1 && (map->stores&(1u<<j)) && s->alloc_ea==map->arg[j] &&
                w02_reg(vmcb,g,rd)==map->value[j]) {
                map->read_mask|=1u<<j; if (!j && !map->first_size_read) map->first_size_read=pc;
            }
#ifdef HV_W04_MAP_POPULATION
            if (!(s->aba.retry && map->call==s->aba.retry))
#endif
            if (map->valid==31 && !map->descriptor_read && w04_map_span(s->alloc_ea,8,map->arg[1],map->value[0]) &&
                w02_reg(vmcb,g,rd)==w03_le64(w02_back(vmcb,s->alloc_ea,8))) map->descriptor_read=pc;
        }
        if (!map->decision && (rva==0x324cf || rva==0x9b18c || rva==0x32518 || rva==0x9b313) &&
            ((d.op>=0x70 && d.op<=0x7f) || (d.op==0x0f && d.op2>=0x80 && d.op2<=0x8f))) {
            map->decision=pc; map->decision_next=(UINT32)next;
        }
    }
#ifdef HV_W04_AFTER_BOUND
    if (s->aba.retry && map->call==s->aba.retry && map->returned) {
        s->aba.result.resumed=map->resumed; s->aba.result.read=map->descriptor_read;
        s->aba.result.status_read=map->status_read; s->aba.result.read_mask=map->read_mask;
#ifdef HV_W04_MAP_POPULATION
        if (!external) { stop=w04_pop_consume(vmcb,g,s,pc,next,d); if (stop) return stop; }
#endif
    }
#endif
#endif
#ifdef HV_W04_BOOT_CPUID
    W04BootCpu *query=&s->boot_cpu;
    if (query->returned && !query->resumed && pc==query->returned) {
        query->resumed=(UINT32)next; /* genuine caller #DB, not necessarily a read from the output */
        if (d.op==0x8b && d.modrm<0xc0 && !d.op16 && !(d.rex&8) && s->alloc_mem && s->alloc_ea>=query->out &&
            s->alloc_ea-query->out<=12 && !((s->alloc_ea-query->out)&3)) {
            unsigned j=(unsigned)(s->alloc_ea-query->out)/4, dstreg=((d.modrm>>3)&7)+((d.rex&4)?8:0);
            if (next!=(UINT64)pc+d.n || w02_reg(vmcb,g,dstreg)!=query->reply.reg[j]) return "W04 CPUID CALLER LOAD";
            query->consumed=pc; query->usage=j; if (!query->first_read) query->first_read=pc;
        }
    }
#endif
#ifdef HV_W04_GUEST_CR3
    if (rva==W04RootLoad && !root->accepted) {
        if (d.op!=0x8b || d.rex!=0x49 || d.modrm!=0x41 || d.disp!=8 || d.n!=4 || !s->alloc_mem ||
            next!=(UINT64)pc+4 || !w04_source_private(vmcb,s->alloc_ea,8) ||
            w03_le64(w02_back(vmcb,s->alloc_ea,8))!=FIELD(UINT64,Rax)) return "W04 CR3 CONTEXT LOAD";
        root->armed=1; root->origin=s->alloc_ea; root->loaded=FIELD(UINT64,Rax);
    }
    if (root->accepted && !root->returned && rva==W04RootAdd) {
        if (FIELD(UINT64,Cr3)!=root->requested || next!=(UINT64)pc+4 || after!=root->stack) return "W04 CR3 ADD EDGE";
        root->retired=(UINT32)next;
    }
#endif
    if (direct || indirect) {
        if (next!=dst || after!=rsp-8 || w03_le64(w02_back(vmcb,after,8))!=(UINT64)pc+d.n) return "W04 STAGE CALL EDGE";
        if (external) {
            s->w04_service=(UINT32)service; s->stage_efi_push=pc+d.n;
#ifdef HV_W04_DXE_BINDING
#ifdef HV_W04_AFTER_BOUND
            if (bound->upper && !bound->call && bound->at_call==pc &&
                ((s->aba.kind==W04AbaFree && rva==W04AbaFreeCall && service==offsetof(EFI_BOOT_SERVICES,FreePages)) ||
                 (s->aba.kind!=W04AbaFree && rva==W04BindCall && service==offsetof(EFI_BOOT_SERVICES,AllocatePages))))
                return w04_bound_begin(vmcb,g,s,pc,next,(UINT32)after,pc+d.n);
#else
            if (rva==W04BindCall && bound->upper && service==offsetof(EFI_BOOT_SERVICES,AllocatePages))
                return w04_bound_begin(vmcb,g,s,pc,next,(UINT32)after,pc+d.n);
#endif
#endif
#ifdef HV_W04_BOOT_MAP
            if (service==offsetof(EFI_BOOT_SERVICES,GetMemoryMap))
                return w04_map_begin(vmcb,g,s,pc,(UINT32)after,pc+d.n,next);
#endif
            return service?"W04 BOOT SERVICE REQUEST":"W04 DXE CALL SLOT UNKNOWN";
        }
        s->post_sp[depth]=(UINT32)after; s->post_ret[depth]=pc+d.n; ++s->post_depth;
#ifdef HV_W04_DXE_BINDING
#ifdef HV_W04_AFTER_BOUND
        if (direct && (rva==W04AbaFreeUpper || rva==W04AbaFixedUpper))
            return w04_bind_upper(vmcb,g,s,pc,(UINT32)after,(UINT32)frame,next);
#endif
        if (rva==W04BindUpper && direct) return w04_bind_upper(vmcb,g,s,pc,(UINT32)after,(UINT32)frame,next);
#endif
#ifdef HV_W04_BOOT_MAP
        if (depth && rva==0x324e0 && direct && dst==(UINT64)s->boot_base+0x94bf4 && map->valid==1 &&
            heap_size==map->value[0] && heap_size<=W04MapMax) {
            map->heap_size=heap_size; map->heap_base=0; map->heap_frame=(UINT32)after; map->heap_ret=pc+d.n;
            map->heap_parent=s->post_sp[depth-1];
        }
#endif
#ifdef HV_W04_BOOT_CPUID
        if (direct && dst==(UINT64)s->boot_base+W04CpuEntry && s->guest_if.arch_return)
            return w04_cpu_begin(vmcb,g,s,pc,(UINT32)after,pc+d.n,depth?s->post_sp[depth-1]:0);
#endif
#ifdef HV_W04_GUEST_IF
        if (rva==W04IfCall && direct && dst==(UINT64)s->boot_base+W04IfSti && s->dt.seg_return==(UINT64)s->boot_base+W04DtCaller) {
            if (s->guest_if.call) return "W04 STI REPEATED CALL";
            s->guest_if.call=pc; s->guest_if.caller=pc+d.n; s->guest_if.frame=(UINT32)after;
        }
#endif
        switch (rva) {
        case W04MainCall: s->stage_marks|=W04Main; break;
        case W04LibCall: s->stage_marks|=W04Library; break;
        case W04FwCall: s->stage_marks|=W04Firmware; break;
        case W04ArchCall: s->stage_marks|=W04Architecture; break;
        }
    } else if (ret) {
        if (!w04_handle_return_edge(frame,s->post_ret[depth-1],rsp,stacked,1,next,after)) return "W04 STAGE RETURN EDGE";
#ifdef HV_W04_DXE_BINDING
#ifdef HV_W04_AFTER_BOUND
        stop=w04_aba_win_ret(vmcb,s,rva,frame,next); if (stop) return stop;
#else
        if (bound->returned && next==(UINT64)s->boot_base+0x3349b && bound->win_copy) {
            bound->nt_return=(UINT32)next; bound->nt_status=(UINT32)FIELD(UINT64,Rax);
        }
        if (rva==0x334b5 && bound->nt_return) {
            if (frame!=bound->wrapper || next!=(UINT64)s->boot_base+W04BindUpperRet ||
                (UINT32)FIELD(UINT64,Rax)!=bound->nt_status) return "W04 BIND WRAPPER RET";
            bound->upper_return=(UINT32)next;
        }
#endif
#endif
#ifdef HV_W04_BOOT_MAP
        if (map->heap_frame && frame==map->heap_frame && next==map->heap_ret) {
            map->heap_base=FIELD(UINT64,Rax); map->heap_frame=0;
        }
#endif
#ifdef HV_W04_GUEST_CR3
        if (root->accepted && !root->returned && rva==W04RootRet) {
            if (next!=root->caller || FIELD(UINT64,Cr3)!=root->requested) return "W04 CR3 RETURN EDGE";
            root->returned=(UINT32)next;
            if (root->old!=root->requested) { --s->post_depth; return "W04 NEW ROOT RETURN"; }
        }
#endif
#ifdef HV_W04_GUEST_CR0
        if (rva==W04PagingRet && !w04_query_return(&s->paging,frame,(UINT32)next,(UINT8)FIELD(UINT64,Rax)))
            return "W04 PAGING QUERY RETURN";
#endif
#ifdef HV_W04_GUEST_IF
        if (s->guest_if.returned && rva==W04IfArchRet && !s->guest_if.arch_return)
            s->guest_if.arch_return=(UINT32)next;
#endif
        --s->post_depth; return w04_stage_returned(vmcb,s,(UINT32)next-s->boot_base);
    } else if (load_value && next==pc+d.n) {
        unsigned rd=((d.modrm>>3)&7)+((d.rex&4)?8:0);
        if (w02_reg(vmcb,g,rd)==load_value) {
            s->stage_load_next=(UINT32)next; s->stage_load_reg=rd; s->stage_load_value=load_value; s->stage_load_ea=load_ea;
        }
    }
    return NULL;
}
#endif
