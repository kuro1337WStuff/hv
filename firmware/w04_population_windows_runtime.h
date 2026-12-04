/** @file w04_population_windows_runtime.h Follow the returned, fixed-buffer call. No map construction or descriptor-address dereference. */
#ifndef HV_W04_POPULATION_WINDOWS_RUNTIME_H
#define HV_W04_POPULATION_WINDOWS_RUNTIME_H
#include "w04_population_windows.h"

static BOOLEAN w04_pop_win_returned(const W02State *s)
{
    return !s->pop.win.closed && s->aba.buffer_ok && s->aba.retry==s->boot_base+W04AbaMapCall &&
        s->map.call==s->aba.retry && !s->map.active && s->map.returned==s->boot_base+W04AbaMapRet &&
        s->aba.result.returned==s->map.returned;
}
/* Original map proof at RET is for a whole allocation; re-check the live identity walk and the
 * designated backing of EVERY page of each new native operand. Both page tables and leaves are
 * within the reservation. A descriptor PhysicalStart never participates in address arithmetic. */
static BOOLEAN w04_pop_win_pages(UINT8 *vmcb,const W02State *s,UINT64 a,UINTN n,BOOLEAN wr,BOOLEAN ex)
{
    if (a<W02Permanent || !w02_ram(a,n) || FIELD(UINT64,Cr3)!=s->root.requested) return FALSE;
    W04RootSwitch walk;
    for (UINT64 q=a&~4095ull;q<a+n;q+=W01Page) {
        if (!w04_root_owned(vmcb,q,ex?5:W01_NX|7) || w04_root_walk(&walk,s->root.requested,(UINT32)q,
            s->boot_rsp&~4095u,wr,ex,(FIELD(UINT64,GuestEfer)&0x800)!=0,w04_root_word,vmcb)) return FALSE;
    }
    return TRUE;
}
static BOOLEAN w04_pop_vector_site(const W02State *s,UINT32 pc)
{
    unsigned r=pc-s->boot_base;
    return r>=0x9b3ad && r<=0x9b3c5 && w04_pop_win_returned(s);
}
/* Bind the original caller-local block to the exact RBP-relative ABI outputs at 9b280..9b28f.
 * In particular the copy at RBP-29h cannot be an outgoing argument, return word or map alias. */
static BOOLEAN w04_pop_win_local(const W02State *s,UINT64 bp,UINT64 rsp,UINT64 *local)
{
    const W04BootMap *m=&s->map;
    if (bp<0x69 || rsp!=(UINT64)m->frame+8 || bp-0x69!=m->arg[0] || bp-0x51!=m->arg[3] ||
        !s->post_depth || s->post_depth>W04PostDepth || s->post_sp[s->post_depth-1]!=s->binding.parent) return FALSE;
    UINT64 a=bp-0x29,frame=s->binding.parent;
    if (frame<rsp+32 || !w04_map_span(a,40,rsp+32,frame-(rsp+32)) ||
        !w04_map_span(a,40,s->boot_rsp&~4095u,W01Page) || w04_map_overlap(a,40,m->arg[1],m->capacity)) return FALSE;
    *local=a; return TRUE;
}
static const char *w04_pop_vector(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,const UINT8 *p,UINT32 avail)
{
    W04PopWindows *w=&s->pop.win; W04BootMap *m=&s->map;
    unsigned part=w->part,index=w->descriptors;
    UINT64 rsp=FIELD(UINT64,Rsp),flags=FIELD(UINT64,Flags),cursor=w02_reg(vmcb,g,14),local;
    if (!w04_pop_win_returned(s) || !w04_win_vec_form(part,pc-s->boot_base,p,avail) || !w->nonempty_branch ||
        s->aba.divide!=s->boot_base+0x9b323 || !w04_win_cursor(m,index,cursor) || s->aba.result.valid!=31 ||
        s->pop.formed!=m->desc_count || s->pop.range_ok!=m->desc_count || s->pop.owner.call!=m->call ||
        s->pop.owner.ordinal!=m->calls || s->pop.owner.frame!=m->frame || s->pop.owner.buffer!=m->arg[1] ||
        m->arg[1]!=s->binding.output || !w04_aba_retry_range(s->binding.output,s->binding.args[2],m->arg[1],m->capacity) ||
        !w04_pop_win_local(s,w02_reg(vmcb,g,5),rsp,&local)) return "W04 POP WIN COPY OWNER";
    const W04WinVector *v=&w04_win_vectors[part];
    UINT64 next=(UINT64)pc+v->n,a=(v->store?local:cursor)+v->offset;
    s->alloc_mem=TRUE; s->alloc_ea=a;
    if (FIELD(UINT64,Rip)!=pc || !w04_if_isolated(vmcb,s) || !w04_one_page(pc,v->n+1) ||
        !w04_post_span(pc,v->n+1,s->boot_base+W03_TEXT_RVA,W03_TEXT_LEN) ||
        !w04_pop_win_pages(vmcb,s,pc,v->n+1,FALSE,TRUE) || w02_back(vmcb,pc,v->n)!=p ||
        (part && (local!=w->local_ea || cursor!=w->map_ea)) || !w04_pop_win_pages(vmcb,s,a,v->width,(BOOLEAN)v->store,FALSE) ||
        (v->store && !(s->stage_vec.ready&(1u<<v->xmm)))) return "W04 POP WIN COPY PAGE";
    if ((__readcr0()&12) || !(__readcr4()&0x200) || (FIELD(UINT64,Cr0)&12) || !(FIELD(UINT64,Cr4)&0x200))
        return "W04 POP WIN COPY SSE";
    /* The source and the CPU result are sampled on opposite sides of VMRUN. Store forms must
     * have the exact previously loaded lane; a stack store by itself is never a map read. */
    UINT8 *lane=s->stage_vec.lane[v->xmm]; const UINT8 *mem=w02_back(vmcb,a,v->width);
    const UINT8 *src=v->store?lane:mem;
    UINT64 low=w03_le64(src),high=v->width==16?w03_le64(src+8):0;
    if (!index && !v->store && (w03_le64(w->returned_prefix+v->offset)!=low ||
        (v->width==16 && w03_le64(w->returned_prefix+v->offset+8)!=high))) return "W04 POP WIN RETURN BYTES";
    if (v->store && (w->raw[v->offset/8]!=low || (v->width==16 && w->raw[v->offset/8+1]!=high)))
        return "W04 POP WIN COPY SOURCE";
    ++s->ops; w01_prepare_entry(vmcb,e);
    W04SwitchStageVectors((UINTN)vmcb,g,(UINTN)w01_page(vmcb,W01ExtHost),s->stage_vec.lane);
    const char *stop=w04_retired_exit(vmcb,e,s); if (stop) return stop;
    if (FIELD(UINT64,Rip)!=next || FIELD(UINT64,Rsp)!=rsp || FIELD(UINT64,Flags)!=flags ||
        !w04_if_isolated(vmcb,s)) return "W04 POP WIN COPY EDGE";
    const UINT8 *dest=v->store?mem:lane;
    UINT64 post_low=w03_le64(dest),post_high=v->width==16?w03_le64(dest+8):0;
    if (low!=post_low || high!=post_high || (!v->store && v->width==8 && w03_le64(lane+8)))
        return "W04 POP WIN COPY RESULT";
    if (!part) { w->local_ea=(UINT32)local; w->map_ea=(UINT32)cursor; w->type_used=w->attr_used=0; }
    if (!v->store) {
        s->stage_vec.ready|=1u<<v->xmm; w->raw[v->offset/8]=post_low;
        if (v->width==16) w->raw[v->offset/8+1]=post_high;
    }
    /* Retain every first-descriptor field, not a made-up series of scalar loads. Type is
     * the low DWORD at byte 0 of a 16-byte MOVUPS; its high DWORD is reserved padding. */
    if (!index) for (unsigned lane_off=0;lane_off<v->width;lane_off+=8) {
        unsigned offset=v->offset+lane_off, width=offset?8:4, f,idx;
        if (!w04_win_field(m->arg[1],m->value[0],m->value[3],cursor+offset,width,0,&idx,&f) || idx!=index)
            return "W04 POP WIN FIELD OFFSET";
        W04PopWinField *q=&w->field[f];
        if (v->store) { q->copy_pc=pc; q->copy_ea=(UINT32)(a+lane_off); }
        else {
            q->pc=pc; q->ea=(UINT32)(a+lane_off); q->offset=(UINT32)(a+lane_off-m->arg[1]); q->index=idx;
            q->field_offset=offset; q->width=width; q->load_width=v->width; q->xmm=v->xmm; q->lane_offset=lane_off;
            q->source=lane_off?high:offset?low:(UINT32)low; q->result=lane_off?post_high:offset?post_low:(UINT32)post_low;
        }
    }
    if (!m->descriptor_read && !v->store) { m->descriptor_read=pc; s->aba.result.read=pc; }
    if (++w->part==6) { w->part=0; ++w->descriptors; }
    return NULL;
}
/* A following call receipt is not a firmware service receipt. Check the actual pushed site
 * independently, as the scalar post-retire observer can precede the stage shadow-stack update. */
static BOOLEAN w04_pop_win_call(UINT8 *vmcb,W02State *s,UINT32 pc,UINT64 next,W02Insn d,unsigned dst)
{
    UINT64 sp=FIELD(UINT64,Rsp);
    return d.op==0xe8 && d.n==5 && next==(UINT64)s->boot_base+dst && sp==s->map.frame &&
        w04_stack_word(s,sp) && w04_pop_win_pages(vmcb,s,sp,8,FALSE,FALSE) && w03_le64(w02_back(vmcb,sp,8))==(UINT64)pc+5;
}
static const char *w04_pop_consume(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 pc,UINT64 next,W02Insn d)
{
    if (!w04_pop_win_returned(s)) return NULL;
    W04PopWindows *w=&s->pop.win; const W04BootMap *m=&s->map; const W04AfterBound *a=&s->aba;
    unsigned r=pc-s->boot_base,f,reg,rex,modrm; UINT64 flags=FIELD(UINT64,Flags),nr=next-s->boot_base;
    /* The existing observer binds the NOP, status copy, translator call/RET, TEST/JS and
     * DIV RCX. A negative NTSTATUS takes cleanup, never the descriptor loop. */
    if (!a->result.branch) return NULL;
    if (r==0x9b7c3) { w->closed=pc; return NULL; }
    unsigned cleanup=r==0x9b6cb || r==0x9b784?0x334b8:r==0x9b792?0x9538c:r==0x9b79e?0x985f0:0;
    if (cleanup && !w->cleanup_pc) {
        if (!w04_pop_win_call(vmcb,s,pc,next,d,cleanup)) return "W04 POP WIN CLEANUP CALL";
        w->cleanup_pc=pc; w->cleanup_next=(UINT32)next;
    }
    if (a->nt_map_status>>31 || m->valid!=31 || m->status || !a->divide) return NULL;
    if (r==0x9b329) {
        if (d.op!=15 || d.op2!=0x85 || d.n!=6 || g[2] || !(flags&0x40) || nr!=0x9b32f)
            return "W04 POP WIN REMAINDER BRANCH";
        w->rem_branch=pc;
    } else if (r==0x9b333) {
        if (w->rem_branch!=s->boot_base+0x9b329 || d.op!=15 || d.op2!=0x82 || d.n!=6 ||
            g[1]!=m->value[3] || g[1]<40 || (flags&1) || nr!=0x9b339) return "W04 POP WIN STRIDE BRANCH";
        w->stride_branch=pc;
    } else if (r==0x9b38e) {
        if (!w->stride_branch || d.op!=15 || d.op2!=0x84 || d.n!=6 || !m->value[0] || (flags&0x40) || nr!=0x9b394)
            return "W04 POP WIN EMPTY BRANCH";
        w->nonempty_branch=pc;
    } else if (w04_win_use(r,&f,&reg,&rex,&modrm)) {
        unsigned width=f?8:4; UINT64 local=0,ea=s->alloc_ea;
        if (!w->descriptors || w->part || !w04_pop_win_local(s,w02_reg(vmcb,g,5),FIELD(UINT64,Rsp),&local) ||
            local!=w->local_ea || !w04_win_cursor(m,w->descriptors-1,w->map_ea) || !s->alloc_mem || ea!=local+8u*f ||
            d.k!=W02Native || d.op!=0x8b || d.rex!=rex || d.modrm!=modrm || d.disp!=(INT32)(8u*f)-0x29 ||
            d.rep || d.a32 || d.op16 || d.n!=(f?4:3) || next!=(UINT64)pc+d.n || !w04_pop_win_pages(vmcb,s,ea,width,FALSE,FALSE))
            return "W04 POP WIN FIELD LOAD";
        const UINT8 *p=w02_back(vmcb,ea,width); UINT64 value=f?w03_le64(p):w04_post_u32(p),result=w02_reg(vmcb,g,reg);
        if (!w04_win_loaded(f,d.op,width,local,ea,w->raw[f],value,result)) return "W04 POP WIN FIELD VALUE";
        if (f==W04WinType) w->type_used=pc;
        if (f==W04WinAttribute) w->attr_used=pc;
        if (w->descriptors==1 && !w->field[f].use_pc) {
            W04PopWinField *q=&w->field[f];
            if (!q->copy_pc || q->copy_ea!=ea || q->result!=value) return "W04 POP WIN FIELD COPY";
            q->use_pc=pc; q->use_reg=reg; q->use_result=result;
        }
    } else if (r==0x9b3dc) {
        if (w->type_used+3!=pc || g[1]!=(UINT32)w->raw[0] || !w04_pop_win_call(vmcb,s,pc,next,d,0x98330))
            return "W04 POP WIN TYPE CALL";
        if (!w->type_call) w->type_call=pc;
    } else if (r==0x98333 && s->post_depth && s->post_ret[s->post_depth-1]==s->boot_base+0x9b3e1) {
        if (!w->type_used || !w->type_call || d.op!=0x7f || d.n!=2 || g[1]!=(UINT32)w->raw[0] ||
            !w04_win_type_edge((UINT32)g[1],flags,nr)) return "W04 POP WIN TYPE DECISION";
        if (!w->type_branch) { w->type_branch=pc; w->type_next=(UINT32)next; }
    } else if (nr==0x9b3e1 && d.op==0xc3 && w->type_call && !w->type_ret) {
        if (!w->type_branch || r<0x98330 || r>0x983e1 || d.n!=1 || FIELD(UINT64,Rsp)!=(UINT64)m->frame+8 ||
            !w04_pop_win_pages(vmcb,s,m->frame,8,FALSE,FALSE) || w03_le64(w02_back(vmcb,m->frame,8))!=next)
            return "W04 POP WIN TYPE RETURN";
        w->type_ret=pc; w->translated=(UINT32)FIELD(UINT64,Rax);
    } else if (r==0x9b3fb && !w->align_branch) {
        unsigned mask=(UINT32)g[1]&0xfffffffbu;
        if (!w->type_ret || d.op!=0x75 || d.n!=2 || (UINT32)g[1]!=w->translated+0x0fffffffu ||
            !!(flags&0x40)!=!mask || nr!=(mask?0x9b404u:0x9b3fdu)) return "W04 POP WIN TYPE ALIGNMENT";
        w->align_branch=pc; w->align_next=(UINT32)next;
    } else if (!w->follow_pc && (r==0x9b42c || r==0x9b48c || r==0x9b50d || r==0x9b564 || r==0x9b60c)) {
        if (!w->attr_used || g[1]!=w->raw[W04WinAttribute] || !w04_pop_win_call(vmcb,s,pc,next,d,0x9bcc8))
            return "W04 POP WIN ATTRIBUTE CALL";
        w->follow_pc=pc; w->follow_next=(UINT32)next;
    }
    return NULL; /* A later service, unsupported instruction or fault remains the inherited gate's decision. */
}
#endif
