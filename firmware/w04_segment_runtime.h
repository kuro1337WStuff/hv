/** @file w04_segment_runtime.h No software segment loads: validated instructions execute only in the guest. */
#ifndef HV_W04_SEGMENT_RUNTIME_H
#define HV_W04_SEGMENT_RUNTIME_H
#include "w04_segment.h"
static BOOLEAN w04_segment_environment(UINT8 *vmcb,UINT64 *g,W02State *s,UINT64 frame,UINT64 caller)
{
    W04GuestDt *t=&s->dt;
    return t->firmware_gdt && t->loaded==3 && t->survived==3 && t->local_after && !FIELD(UINT16,0x470) &&
        frame==t->frame && caller==s->boot_base+W04DtCaller && g[1]==t->context && s->post_depth &&
        w04_dt_live(vmcb,t,0) && w04_dt_live(vmcb,t,1) && w04_root_guard(vmcb) &&
        FIELD(UINT64,Cr3)==s->root.requested && !FIELD(UINT64,Cs+8) && FIELD(UINT16,Cs)==s->stage_ctx.selectors[0];
}
#ifdef HV_W04_SEGMENT_STATE
#include "w04_segment_state_runtime.h"
#endif
/** Obtain the entry from the validated, immutable *guest* GDT. No A-bit write is attempted or emulated. */
static BOOLEAN w04_segment_entry(UINT8 *vmcb,W02State *s,UINT64 sel,unsigned idx,UINT64 *entry)
{
    if (!w04_seg_slot(sel,s->stage_ctx.selectors[idx],s->dt.limit[0])) return FALSE;
    const UINT8 *p=w02_span(vmcb,s->dt.base[0]+sel,8,FALSE);
    if (!p) return FALSE;
    *entry=w04_ctx_u64(p);
#ifdef HV_W04_SEGMENT_LIMIT
    s->dt.state.limits[idx].source=w04_limit_word((unsigned)sel,w04_seg_attr(*entry),w04_limit_bytes(*entry));
    s->dt.state.sampled|=1u<<idx; /* a real in-bounds read, even if a hole or rejected descriptor */
#endif
    if (!idx) { s->dt.far_attr=w04_seg_attr(*entry); s->dt.far_attr_seen=1; }
    return w04_seg_desc(*entry,idx==0)!=0;
}
static const char *w04_segment_step(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,
                                    UINT64 frame,UINT64 caller,const UINT8 *p,unsigned avail)
{
    W04GuestDt *t=&s->dt; UINT32 rva=pc-s->boot_base;
    UINT64 rsp=FIELD(UINT64,Rsp), landing=(UINT64)s->boot_base+W04SegLanding, sel, desc=0;
    if (!w04_segment_environment(vmcb,g,s,frame,caller) || !w04_stack_word(s,frame+8) ||
        !w04_stage_text(vmcb,s,landing) || !w04_stage_text(vmcb,s,caller)) return "W04 SEG CONTEXT";
    unsigned idx=0; UINTN seg=Cs;
    if (rva==W04DtFar) {
        if (!t->far_seen || t->seg_landing || avail<2 || p[0]!=0x48 || p[1]!=0xcb ||
            !w04_one_page(pc,2) || !w04_seg_far_frame(frame,rsp,t->far_ip,landing,t->far_cs,s->stage_ctx.selectors[0],FIELD(UINT16,Cs)))
            return "W04 FAR TARGET";
        /* Re-establish the GDT's guest identity and expected, non-writable NPT backing immediately
         * before any selector load. Subsequent guest instructions in this leaf never modify tables. */
        const char *stop=w04_dt_firmware(vmcb,e,s,0); if (stop) return stop;
        sel=t->far_cs;
    } else {
        if (t->seg_landing!=landing || t->seg_count>=W04SegDataCount || pc!=landing+3*t->seg_count || rsp!=frame)
            return "W04 SEG MOV ORDER";
        idx=w04_seg_mov(t->seg_count,p,avail);
        if (!idx || !w04_one_page(pc,idx==5?4:3)) return "W04 SEG MOV FORM";
        UINT64 ea=t->context+p[2];
        if (!w04_dt_private(vmcb,ea,2)) return "W04 SEG MOV OPERAND";
        sel=w04_ctx_u16(w02_back(vmcb,ea,2));
        static const UINTN segments[]={Cs,Ds,Es,0x440,0x450,Ss}; seg=segments[idx];
        if (idx==5 && (!w04_stage_text(vmcb,s,(UINT64)pc+3) || !w04_stack_word(s,rsp) ||
                       w03_le64(w02_back(vmcb,rsp,8))!=caller)) return "W04 SS RET FRAME";
    }
    t->seg_operand=(UINT32)sel; t->seg_index=idx;
#ifdef HV_W04_SEGMENT_LIMIT
    t->state.limits[idx].before=w04_limit_word(FIELD(UINT16,seg),FIELD(UINT16,seg+2),FIELD(UINT32,seg+4));
    t->state.attempted|=1u<<idx;
#endif
    if (sel!=s->stage_ctx.selectors[idx] || sel!=FIELD(UINT16,seg) || FIELD(UINT64,seg+8)) return "W04 SEG SELECTOR";
    if (sel && !w04_segment_entry(vmcb,s,sel,idx,&desc)) return "W04 SEG DESCRIPTOR";
#ifdef HV_W04_SEGMENT_LIMIT
    if (sel) t->state.valid|=1u<<idx; /* only after w04_segment_entry accepted this exact original entry */
#endif
    /* The inherited switch banks FS/GS/LDTR with VMLOAD/VMSAVE. For SS, RET is prevalidated before
     * VMRUN because MOV SS can defer the TF debug trap through the following instruction. */
#ifdef HV_W04_SEGMENT_STATE
    UINT16 pre_sel=FIELD(UINT16,seg), pre_attr=FIELD(UINT16,seg+2);
    UINT64 pre_base=FIELD(UINT64,seg+8); UINT8 pre_cpl=FIELD(UINT8,0x4cb);
#endif
    const char *stop=w04_retire(vmcb,g,e,s);
    if (stop) return FIELD(UINT64,ExitCode)==0x400?"W04 SEG NESTED FAULT":"W04 SEG NATIVE EXIT";
    UINT64 next=FIELD(UINT64,Rip), after=FIELD(UINT64,Rsp);
#ifdef HV_W04_SEGMENT_STATE
    W04SegState *r=&t->state;
    r->site=pc; r->index=idx; r->want_sel=(unsigned)sel; r->want_attr=w04_seg_attr(desc);
    r->pre_sel=pre_sel; r->pre_attr=pre_attr; r->pre_base=pre_base; r->pre_cpl=pre_cpl;
    w04_seg_audit(vmcb,g,s,frame,caller,rsp,seg,!idx?landing:idx==5?caller:(UINT64)pc+3,
                  idx==5?frame+8:frame,next,after);
    if (!idx) {
        r->far_pre_attr=r->pre_attr; r->far_post_attr=r->post_attr;
        r->far_post_sel=r->post_sel; r->far_post_cpl=r->post_cpl;
    }
    if (r->failed || r->unavailable) return "W04 SEG STATE DIFF";
#else
    if (!w04_segment_environment(vmcb,g,s,frame,caller) || FIELD(UINT16,seg)!=sel || FIELD(UINT64,seg+8) ||
        (sel && (FIELD(UINT16,seg+2)&0xfffu)!=w04_seg_attr(desc)) || !w04_stack_page(vmcb,s) || !w04_stage_text(vmcb,s,next))
        return "W04 SEG SAVED STATE";
#endif
    if (!idx) {
#ifndef HV_W04_SEGMENT_STATE
        if (next!=landing || after!=frame || w03_le64(w02_back(vmcb,frame,8))!=caller) return "W04 FAR RETURN EDGE";
#endif
        t->seg_landing=(UINT32)next;
    } else if (idx==5) {
#ifndef HV_W04_SEGMENT_STATE
        if (!w04_seg_pair(frame,rsp,s->post_ret[s->post_depth-1],caller,next,after,FIELD(UINT32,0x068)))
            return "W04 SS RET EDGE";
#endif
        ++t->seg_count; t->seg_return=(UINT32)next; --s->post_depth;
        return w04_stage_returned(vmcb,s,(UINT32)next-s->boot_base);
    } else {
#ifndef HV_W04_SEGMENT_STATE
        if (next!=(UINT64)pc+3 || after!=frame) return "W04 SEG MOV EDGE";
#endif
        ++t->seg_count;
    }
    return NULL;
}
#endif
