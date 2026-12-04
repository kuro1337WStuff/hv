/** @file w04_guest_if_runtime.h No software writes to IF, RIP, RSP, event injection, virtual IRQ or shadow. */
#ifndef HV_W04_GUEST_IF_RUNTIME_H
#define HV_W04_GUEST_IF_RUNTIME_H
/** Reapply before every subsequent staged entry, not just STI. Never read a host IRQ controller or
 * change host IF/GIF. W01 keeps its CLGI/VMRUN/VMEXIT envelope and restores its host state on leave. */
static BOOLEAN w04_if_isolated(UINT8 *vmcb,W02State *s)
{
    W04GuestIf *i=&s->guest_if;
    i->ctrl=FIELD(UINT64,IntControl); i->event=FIELD(UINT64,0xa8);
    i->intercepts=FIELD(UINT32,Intercepts); i->exit_event=FIELD(UINT32,0x088); i->ctrl_seen=1;
    i->ctrl_bad=w04_if_control_fail(i->ctrl,i->event,i->exit_event,i->intercepts,FIELD(UINT32,Exceptions),
                   FIELD(UINT32,SvmIntercepts),FIELD(UINT32,0xc0),__readeflags()) |
               (FIELD(UINT32,0x004)!=0xffffffffu?0x100u:0u)|
               (FIELD(UINT64,IopmPa)!=(UINTN)w01_page(vmcb,Iopm)?0x200u:0u)|
               (FIELD(UINT64,MsrpmPa)!=(UINTN)w01_page(vmcb,Msrpm)?0x400u:0u)|
               (!w04_root_guard(vmcb)?0x800u:0u)|(FIELD(UINT64,Cr3)!=s->root.requested?0x1000u:0u)|
               (!w04_if_flags(FIELD(UINT8,0x4cb),FIELD(UINT64,Flags))?0x2000u:0u);
    return !i->ctrl_bad;
}
static const char *w04_if_step(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,UINT64 frame,UINT64 word)
{
    W04GuestIf *i=&s->guest_if; unsigned second=i->split;
    UINT64 sti=(UINT64)s->boot_base+W04IfSti, caller=(UINT64)s->boot_base+W04IfCaller;
    UINT64 f=FIELD(UINT64,Flags), shadow=FIELD(UINT64,0x068);
    if (!second && !i->site) { i->site=pc; i->initial=f; i->before_shadow=shadow; }
    if (i->returned || second>1 || i->tries!=second || !s->post_depth || s->post_depth>W04PostDepth ||
        s->dt.seg_count!=5 || s->dt.seg_return!=s->boot_base+W04DtCaller || !s->dt.seg_landing ||
        i->caller!=caller || i->site!=sti || pc!=sti+second || FIELD(UINT64,Rip)!=pc ||
        !w04_if_frame(s->boot_base,frame,FIELD(UINT64,Rsp),word,s->post_ret[s->post_depth-1],i->call,i->frame)) return "W04 STI CALL FRAME";
    if (!w04_if_isolated(vmcb,s)) return "W04 STI CONTROL";
    if (second?(f!=i->flags[0] || shadow!=i->shadow[0] || i->accepted!=1):shadow!=0) return "W04 STI INPUT STATE";
    if (!w04_dt_live(vmcb,&s->dt,0) || !w04_dt_live(vmcb,&s->dt,1) || !w04_stack_page(vmcb,s) ||
        !w04_stack_word(s,frame) || !w04_stack_word(s,frame+8) || !w04_stage_text(vmcb,s,sti) ||
        !w04_one_page(sti,2) || !w04_stage_text(vmcb,s,sti+1) || !w04_stage_text(vmcb,s,caller) ||
        !w04_if_form((UINT32)(sti-s->boot_base),w02_back(vmcb,sti,2),2) || w03_le64(w02_back(vmcb,frame,8))!=caller)
        return "W04 STI RET INPUT";
    /* If STI masks the next BS trap the CPU may consume RET before VMEXIT; never enter without
     * having checked BOTH instructions, the exact tracked frame and its sealed caller. */
    ++i->tries;
    const char *stop=w04_retire(vmcb,g,e,s);
    i->exit_ip[second]=FIELD(UINT64,Rip); i->flags[second]=FIELD(UINT64,Flags); i->shadow[second]=FIELD(UINT64,0x068);
    i->after_rsp=FIELD(UINT64,Rsp);
    if (stop) return "W04 STI NATIVE EXIT";
    if (!w04_if_isolated(vmcb,s) || !w04_if_flags(FIELD(UINT8,0x4cb),i->flags[second]) ||
        !w04_dt_live(vmcb,&s->dt,0) || !w04_dt_live(vmcb,&s->dt,1) || !w04_stack_page(vmcb,s) ||
        w03_le64(w02_back(vmcb,frame,8))!=caller || !w04_stage_text(vmcb,s,i->exit_ip[second])) return "W04 STI SAVED STATE";
    unsigned edge=w04_if_edge(second,i->initial,i->flags[second],i->shadow[second],i->exit_ip[second],i->after_rsp,sti,frame,caller);
    if (!edge) return "W04 STI RET EDGE";
    ++i->accepted;
    if (edge==W04IfAtRet) { i->split=1; return NULL; } /* Re-enter only via the normal time/ops/step checks. */
    i->returned=(UINT32)caller; --s->post_depth;
    return w04_stage_returned(vmcb,s,(UINT32)(caller-s->boot_base));
}
#endif
