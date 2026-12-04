/** @file w04_boot_cpuid_runtime.h Service a real SVM CPUID intercept at the original Windows helper only. */
#ifndef HV_W04_BOOT_CPUID_RUNTIME_H
#define HV_W04_BOOT_CPUID_RUNTIME_H
static BOOLEAN w04_cpu_memory(UINT8 *vmcb,W02State *s,const W04BootCpu *q)
{
    return w04_cpu_buffer(q->frame,q->parent,q->out) && w04_stack_page(vmcb,s) && w04_stack_word(s,q->parent) &&
           w04_stack_word(s,(UINT64)q->frame-8) && w04_stack_word(s,q->frame) && w02_span(vmcb,q->out,16,TRUE)!=NULL;
}
/* Called after the inherited native direct-CALL/#DB/stack-word validator, never from static xrefs. */
static const char *w04_cpu_begin(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 pc,UINT32 frame,UINT32 caller,UINT32 parent)
{
    W04BootCpu *q=&s->boot_cpu;
    if (q->active) return "W04 CPUID NESTED HELPER";
    ++q->calls; q->call=pc; q->frame=frame; q->caller=caller; q->parent=parent; q->out=w02_reg(vmcb,g,8);
    q->leaf=(UINT32)g[1]; q->sub=(UINT32)g[2]; q->saved_bx=g[0]; q->flags=FIELD(UINT64,Flags);
    q->phase=q->tried=q->nrip=q->stores=q->first_store=q->returned=q->resumed=q->consumed=0;
    q->exitcode=q->exitrip=q->exitnext=0;
    UINT64 entry=(UINT64)s->boot_base+W04CpuEntry;
    if (!s->guest_if.arch_return || !w04_if_isolated(vmcb,s) || !w04_one_page(entry,W04CpuSize) ||
        !w04_stage_text(vmcb,s,entry) || !w04_stage_text(vmcb,s,entry+W04CpuSize-1) ||
        !w04_cpu_helper(w02_back(vmcb,entry,W04CpuSize),W04CpuSize) || !w04_stage_text(vmcb,s,caller) ||
        !w04_cpu_memory(vmcb,s,q)) return "W04 CPUID CALL ABI";
    q->active=1; return NULL;
}
static BOOLEAN w04_cpu_environment(UINT8 *vmcb,UINT64 *g,W02State *s,W04BootCpu *q,UINT64 frame,UINT64 caller)
{
    return q->active && frame==q->frame && caller==q->caller && s->post_depth>=2 &&
           s->post_sp[s->post_depth-2]==q->parent && w04_if_isolated(vmcb,s) && !FIELD(UINT64,0x068) &&
           FIELD(UINT16,Cs)==s->stage_ctx.selectors[0] && !FIELD(UINT64,Cs+8) && FIELD(UINT64,Flags)==q->flags &&
           w04_dt_live(vmcb,&s->dt,0) && w04_dt_live(vmcb,&s->dt,1) && w04_cpu_memory(vmcb,s,q) &&
           w02_reg(vmcb,g,8)==q->out && w02_reg(vmcb,g,9)==q->out &&
           w03_le64(w02_back(vmcb,q->frame,8))==caller && w03_le64(w02_back(vmcb,(UINT64)q->frame-8,8))==q->saved_bx;
}
/** Service only the pinned CPUID site: AMD APM vol. 2 §15.7.1 and table C-1 specify the
 * pre-instruction intercept and nRIP; vol. 3, CPUID, specifies four zero-extended results.
 * A reply advances guest RIP only. Stores, POP and RET need independent native #DB receipts;
 * stop at the first mismatch rather than advancing or synthesizing a caller observation. */
static const char *w04_cpu_step(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,UINT64 frame,UINT64 caller,W02Insn d)
{
    W04BootCpu *q=&s->boot_cpu; unsigned phase=q->phase;
    UINT64 sp=FIELD(UINT64,Rsp), entry=(UINT64)s->boot_base+W04CpuEntry;
    if (phase>6 || pc!=entry+w04_cpu_offset(phase) || FIELD(UINT64,Rip)!=pc || sp!=(phase==6?frame:frame-8) ||
        !w04_cpu_environment(vmcb,g,s,q,frame,caller)) return "W04 CPUID HELPER STATE";
    if (!phase) {
        if (d.k!=W02Cpuid || d.n!=2 || d.op!=0x0f || d.op2!=0xa2 ||
            !w04_cpu_args(q->leaf,q->sub,FIELD(UINT64,Rax),g[1],g[2]) || g[0]!=q->saved_bx ||
            !w04_stage_text(vmcb,s,(UINT64)pc+2)) return "W04 CPUID INPUT";
        UINT64 dx=g[2]; q->tried=1; ++s->ops; w01_enter(vmcb,g,e);
        q->exitcode=FIELD(UINT64,ExitCode); q->exitrip=FIELD(UINT64,Rip); q->exitnext=FIELD(UINT64,NextRip);
        if (!w04_cpu_receipt(pc,q->exitcode,q->exitrip,q->exitnext,q->flags,FIELD(UINT64,Flags),FIELD(UINT64,Rsp),sp) ||
            !w04_cpu_environment(vmcb,g,s,q,frame,caller) || FIELD(UINT64,Rax)!=q->leaf || g[1]!=q->sub || g[2]!=dx || g[0]!=q->saved_bx)
            return "W04 CPUID EXIT";
        q->reply=w02_cpu_reply(q->leaf); w02_cpu_install(vmcb,g,&q->reply);
        if (!w02_cpu_matches(&q->reply,FIELD(UINT64,Rax),g[0],g[1],g[2])) return "W04 CPUID RESULT REGS";
        FIELD(UINT64,Rip)=q->exitnext; q->nrip=(UINT32)q->exitnext; q->phase=1; ++q->replies;
        if (q->replies==1) { q->first_input=((UINT64)q->leaf<<32)|q->sub; q->first_reply=q->reply; }
        q->seen|=w04_cpu_class(q->leaf);
        ++s->w04_steps; s->w04_target=q->nrip; return NULL; /* modeled, not a native #DB */
    }
    if (d.k!=W02Native || (phase<6 && !w02_cpu_matches(&q->reply,FIELD(UINT64,Rax),g[0],g[1],g[2])) ||
        (phase<=4 && (d.op!=0x89 || w02_ea(vmcb,g,d)!=q->out+4*(phase-1))) ||
        (phase==5 && d.op!=0x5b) || (phase==6 && (d.op!=0xc3 || g[0]!=q->saved_bx))) return "W04 CPUID OUTPUT INPUT";
    const char *stop=w04_retire(vmcb,g,e,s); if (stop) return stop;
    UINT64 next=FIELD(UINT64,Rip);
    if (!w04_cpu_edge(phase,s->boot_base,q->frame,q->caller,next,FIELD(UINT64,Rsp)) ||
        !w04_cpu_environment(vmcb,g,s,q,frame,caller) || !w04_stage_text(vmcb,s,next)) return "W04 CPUID NATIVE EDGE";
    if (phase<=4) {
        if (!w02_cpu_matches(&q->reply,FIELD(UINT64,Rax),g[0],g[1],g[2]) ||
            w04_post_u32(w02_back(vmcb,q->out+4*(phase-1),4))!=q->reply.reg[phase-1]) return "W04 CPUID OUTPUT STORE";
        q->stores|=1u<<(phase-1); if (phase==1) q->first_store=(UINT32)next;
    } else if (g[0]!=q->saved_bx) return "W04 CPUID RESTORE RBX";
    if (phase==6) {
        for (unsigned j=0;j<4;++j) if (w04_post_u32(w02_back(vmcb,q->out+4*j,4))!=q->reply.reg[j]) return "W04 CPUID OUTPUT ARRAY";
        if (q->stores!=15) return "W04 CPUID MISSING STORES";
        q->returned=(UINT32)next; if (!q->returns) q->first_return=q->returned; ++q->returns; q->active=0; --s->post_depth;
        return w04_stage_returned(vmcb,s,q->returned-s->boot_base);
    }
    ++q->phase; return NULL;
}
#endif
