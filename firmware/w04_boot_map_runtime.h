/** @file w04_boot_map_runtime.h Execute the original relocated CoreGetMemoryMap; never provide an L1 memory map. */
#ifndef HV_W04_BOOT_MAP_RUNTIME_H
#define HV_W04_BOOT_MAP_RUNTIME_H
_Static_assert(offsetof(EFI_BOOT_SERVICES,GetMemoryMap)==0x38 && sizeof(EFI_MEMORY_DESCRIPTOR)==40,"x64 EFI map ABI");
static BOOLEAN w04_map_private(UINT8 *vmcb,UINT64 a,UINTN n)
{
    if (!n || !w04_source_private(vmcb,a,n)) return FALSE;
    for (UINT64 p=a&~4095ull;p<a+n;p+=4096) if (!w04_root_owned(vmcb,p,W01_NX|7)) return FALSE;
    return TRUE;
}
/* Prove a proposed Windows heap buffer does not overlap any present guest paging structure.
 * The only lookup is into this VM's own fixed RAM reservation. Depth decreases at every
 * non-leaf; a foreign table or exhausted visit budget fails closed. Never follow leaf data. */
static BOOLEAN w04_map_tables(UINT8 *vmcb,UINT64 table,unsigned level,UINT64 a,UINTN n,unsigned *budget)
{
    if (!*budget || w04_map_overlap(a,n,table,4096) || !w04_root_owned(vmcb,table,W01_NX|7)) return FALSE;
    --*budget;
    if (!level) return TRUE;
    const UINT64 *ent=(const UINT64 *)w02_back(vmcb,table,4096);
    for (unsigned i=0;i<512;++i) if ((ent[i]&1) && !(level<3 && (ent[i]&128))) {
        if (!w04_map_tables(vmcb,ent[i]&0xffffffffff000ull,level-1,a,n,budget)) return FALSE;
    }
    return TRUE;
}
#ifdef HV_W04_MAP_POPULATION
static const char *w04_pop_enroll(UINT8 *vmcb,W02State *s);
static const char *w04_pop_source(UINT8 *vmcb,W02State *s,UINT32 r,UINT64 ea,UINTN n,UINT64 rsp);
#endif
static BOOLEAN w04_map_output(UINT8 *vmcb,W02State *s,unsigned i,UINTN n)
{
    W04BootMap *m=&s->map; UINT64 a=m->arg[i];
    if (!w04_map_private(vmcb,a,n)) return FALSE;
#ifdef HV_W04_AFTER_BOUND
    if (i==1 && s->aba.retry && m->call==s->aba.retry)
        return w04_aba_retry_range(s->binding.output,s->binding.args[2],a,n) && w04_aba_map_owner(vmcb,s,a,n);
#endif
    if (w04_map_span(a,n,m->frame+48,s->boot_rsp>=m->frame+48?s->boot_rsp-(m->frame+48):0)) {
        for (unsigned j=0;j<s->post_depth;++j) if (w04_map_overlap(a,n,s->post_sp[j],8)) return FALSE;
        return TRUE;
    }
    if (i!=1 || !m->heap_base || !w04_map_span(a,n,m->heap_base,m->heap_size) ||
        w04_map_overlap(a,n,s->boot_rsp&~4095u,4096) || w04_map_overlap(a,n,s->boot_base,W03_IMAGE_SIZE) ||
        w04_map_overlap(a,n,s->relocated[W02Peims],0x22000) || w04_map_overlap(a,n,s->boot_table,sizeof(EFI_SYSTEM_TABLE)) ||
        w04_map_overlap(a,n,s->w04_bs,sizeof(EFI_BOOT_SERVICES))) return FALSE;
    unsigned budget=128; return w04_map_tables(vmcb,FIELD(UINT64,Cr3),3,a,n,&budget);
}
static const char *w04_map_begin(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 pc,UINT32 frame,UINT32 caller,UINT64 target)
{
    W04BootMap *m=&s->map;
    if (m->active || m->calls>=W04MapCalls) return "W04 MAP INVOCATION LIMIT";
    ++m->calls; m->call=pc; m->caller=caller; m->frame=frame; m->entry=(UINT32)target;
    m->capacity_seen=m->fifth=m->stores=m->valid=m->returned=m->resumed=m->key_load=m->data_seen=m->status_read=m->read_mask=0;
    m->first_size_read=m->decision=m->decision_next=m->desc_count=m->descriptor_read=m->decode=0;
    m->arg[0]=g[1]; m->arg[1]=g[2]; m->arg[2]=w02_reg(vmcb,g,8); m->arg[3]=w02_reg(vmcb,g,9); m->arg[4]=0;
#ifdef HV_W04_AFTER_BOUND
    if (pc==(UINT64)s->boot_base+W04AbaMapCall) {
        W04DxeBinding *b=&s->binding;
        if (s->aba.retry || s->aba.kind!=W04AbaFixed || !b->is_loader || b->status || b->read_pc!=(UINT64)s->boot_base+0x9b244 ||
            !s->post_depth || s->post_sp[s->post_depth-1]!=b->parent || m->arg[1]!=b->output || caller!=s->boot_base+W04AbaMapRet)
            return "W04 ABA MAP CALLER OWNER";
        s->aba.retry=pc;
    }
#endif
    /* A heap receipt authorizes only the immediate retry through the same upper Windows frame.
     * All other caller storage must be on the previously verified Windows stack. */
    if (s->post_depth<2 || s->post_ret[s->post_depth-1]!=s->boot_base+0x32514 ||
        s->post_sp[s->post_depth-2]!=m->heap_parent || m->arg[1]!=m->heap_base) m->heap_base=0;
    if (!s->post_depth || !s->boot_cpu.returns || !w04_stage_text(vmcb,s,caller) || !w04_if_isolated(vmcb,s) ||
        FIELD(UINT64,Rip)!=target || target!=(UINT64)s->relocated[W02Peims]+W04MapEntry || !w03_dxe_pc(vmcb,s,target) ||
        w04_slot(vmcb,s,(UINT64)s->w04_bs+0x38)!=target || !w04_stack_page(vmcb,s) || !w04_stack_word(s,frame) ||
        (frame&15)!=8 || !w04_stack_word(s,(UINT64)frame+40) || frame+48>s->post_sp[s->post_depth-1] ||
        !w04_map_private(vmcb,frame,48) || w03_le64(w02_back(vmcb,frame,8))!=caller) return "W04 MAP CALL FRAME";
    m->arg[4]=w03_le64(w02_back(vmcb,frame+40,8)); m->fifth=frame+40;
    if (!w04_map_shape(m->arg,0,frame)) return "W04 MAP ARG SHAPE";
    m->capacity=0;
    if (m->arg[0]) {
        if (!w04_map_output(vmcb,s,0,8)) return "W04 MAP SIZE OWNER";
        m->capacity=w03_le64(w02_back(vmcb,m->arg[0],8)); m->capacity_seen=1;
    }
    if (!w04_map_shape(m->arg,m->capacity,frame)) return "W04 MAP CAPACITY OR ALIAS";
    for (unsigned i=1;i<5;++i) if (m->arg[i] && !w04_map_output(vmcb,s,i,(UINTN)w04_map_len(i,m->capacity))) {
        m->ea=m->arg[i]; m->data_seen=1; return "W04 MAP OUTPUT OWNER";
    }
#ifdef HV_W04_AFTER_BOUND
    if (s->aba.retry && pc==s->aba.retry) {
        if (!m->capacity_seen || !m->capacity || !m->arg[1]) return "W04 ABA FIXED MAP BUFFER";
        s->aba.buffer_ok=1; s->aba.result.capacity=m->capacity;
#ifdef HV_W04_MAP_POPULATION
        const char *stop=w04_pop_enroll(vmcb,s); if (stop) return stop;
#endif
    }
#endif
    for (unsigned i=0;i<8;++i) m->saved[i]=w02_reg(vmcb,g,w04_preserved[i]);
    m->flags=FIELD(UINT64,Flags)&0x600; m->active=1; m->depth=0; return NULL;
}
/* Only reviewed pinned function extents, including tail-called helpers. Stop before async event
 * dispatch or an indirect firmware/device call. Bytes must independently have sealed guest RX backing. */
static BOOLEAN w04_map_code(unsigned r)
{
    return w04_pop_end(r)!=0;
}
/* Width zero is a read. All unsupported explicit memory forms are terminal. The store allowlist
 * is deliberately narrower than the decoder: only operations used by the original service. */
static int w04_map_write(W02Insn d)
{
    unsigned op=d.op,sub=(d.modrm>>3)&7,w=(d.rex&8)?8:d.op16?2:4;
    if (op==0x89 || op==0xc7) return (int)w;
    if (op==0x88 || op==0xc6) return 1;
    if (op==0x80 || op==0x81 || op==0x83) return sub==7?0:op==0x80?1:(int)w;
    if (op==0xfe || op==0xff) return sub<=1?(op==0xfe?1:(int)w):-1;
    if (op==0x8b || op==0x8a || op==0x85 || op==0x84 || op==0x63 || op==0x69 || op==0x6b ||
        ((op==0xf6 || op==0xf7) && (sub==0 || sub>=4)) || (op<=0x3b && ((op&7)==2 || (op&7)==3 || op>=0x38))) return 0;
    if (op<=0x33 && (op&7)<=1) return (op&1)?(int)w:1;
    if (op==0x0f && ((d.op2>=0x40 && d.op2<=0x4f) || d.op2==0xb6 || d.op2==0xb7 || d.op2==0xbe || d.op2==0xbf)) return 0;
    return -1;
}
static BOOLEAN w04_map_local(const W04BootMap *m,UINT64 a,UINTN n,UINT64 rsp)
{
    if (!w04_map_span(a,n,rsp,m->frame>=rsp?m->frame-rsp:0)) return FALSE;
    for (unsigned i=0;i<m->depth;++i) if (w04_map_overlap(a,n,m->sp[i],8)) return FALSE;
    return TRUE;
}
static int w04_map_metadata(unsigned r)
{ return r==0x3617?0:r==0x3603?2:r==0x2f34?3:r==0x2f40?4:-1; }
static BOOLEAN w04_map_dest(W04BootMap *m,UINT64 base,unsigned r,UINT64 a,UINTN n,UINT64 rsp)
{
    int field=w04_map_metadata(r);
    if (field>=0) return m->arg[field] && a==m->arg[field] && n==(field==4?4u:8u);
    if (r==0x2ebc || r==0x2ec4) return n==8 && a==m->frame+(r==0x2ebc?24u:32u);
    if (r==0xa837 || r==0xec59) return n==8 && a==base+0x17820; /* gEfiCurrentTpl */
    if (r==0x1b3f || r==0x1b65) return n==4 && (a==base+0x176c0 || a==base+0x174c0);
    if (r==0x1b4a) return n==8 && (a==base+0x176b8 || a==base+0x174b8);
    if (w04_map_local(m,a,n,rsp)) return TRUE;
    return m->arg[1] && w04_map_span(a,n,m->arg[1],m->capacity);
}
#ifdef HV_W04_MAP_POPULATION
#include "w04_population_runtime.h"
#endif
/** Re-read the actual output storage at RET. Never follow an address encoded in a descriptor.
 * DescriptorVersion 1's 40-byte prefix is standard; stride and count come from the guest. */
static const char *w04_map_finish(UINT8 *vmcb,W02State *s)
{
    W04BootMap *m=&s->map; unsigned valid=0;
    if (!w04_map_private(vmcb,m->fifth,8) || w03_le64(w02_back(vmcb,m->fifth,8))!=m->arg[4] ||
        w04_slot(vmcb,s,(UINT64)s->w04_bs+0x38)!=m->entry) return "W04 MAP RETURN BINDING";
#ifdef HV_W04_AFTER_BOUND
    W04AfterBound *a=&s->aba;
    BOOLEAN retry=a->retry && m->call==a->retry;
    if (retry) {
        a->result.returned=m->returned; a->result.status=m->status; a->result.stores=m->stores;
        a->result.size=m->value[0]; a->result.key=m->value[2]; a->result.stride=m->value[3]; a->result.version=m->value[4];
    }
#endif
    for (unsigned i=0;i<5;++i) if (i!=1 && (m->stores&(1u<<i))) {
        UINTN n=i==4?4:8;
        if (!w04_map_output(vmcb,s,i,n)) return "W04 MAP RETURN OWNER";
        const UINT8 *p=w02_back(vmcb,m->arg[i],n);
        if ((i==4?w04_post_u32(p):w03_le64(p))!=m->value[i]) return "W04 MAP RETURN VALUE";
    }
    if (!w04_map_result(m,&valid)) return "W04 MAP OUTPUT CONTRACT";
    if (valid==31) {
        if (!w04_map_output(vmcb,s,1,(UINTN)m->value[0])) return "W04 MAP BUFFER OWNER";
        const UINT8 *p=w02_back(vmcb,m->arg[1],(UINTN)m->value[0]);
#ifdef HV_W04_MAP_POPULATION
        if (retry) {
            const char *stop=w04_pop_output(s,p); if (stop) return stop;
        }
#endif
        for (UINTN off=0;off<m->value[0];off+=(UINTN)m->value[3]) {
            UINT64 phys=w03_le64(p+off+8), pages=w03_le64(p+off+24);
            if (!w04_map_descriptor(phys,pages)) { m->ea=m->arg[1]+off; m->data_seen=1; return "W04 MAP DESCRIPTOR RANGE"; }
            if (!off) { m->first_type=w04_post_u32(p); m->first_phys=phys; m->first_pages=pages; }
#ifdef HV_W04_AFTER_BOUND
            if (retry) {
                W04AbaMapReceipt *q=&a->result; unsigned type=w04_post_u32(p+off);
                unsigned bits=w04_aba_mask(a->first.base,a->first.pages,phys,pages);
                q->conflict|=bits&(q->loader|q->conventional);
                if (type==EfiLoaderData) q->loader|=bits;
                else if (type==EfiConventionalMemory) q->conventional|=bits;
                else q->conflict|=bits;
            }
#endif
        }
        m->desc_count=(unsigned)(m->value[0]/m->value[3]);
    }
#ifdef HV_W04_AFTER_BOUND
    if (retry) {
        W04AbaMapReceipt *q=&a->result; q->count=m->desc_count;
        if (valid==31) {
            unsigned full=w04_aba_mask(a->first.base,a->first.pages,a->first.base,a->first.pages);
            unsigned freed=w04_aba_mask(a->first.base,a->first.pages,a->release.base,a->release.pages);
            unsigned fixed=w04_aba_mask(a->first.base,a->first.pages,s->binding.output,s->binding.args[2]);
            if (!w04_aba_types(full,freed,fixed,q->loader,q->conventional,q->conflict)) return "W04 ABA SERIALIZED MAP TYPES";
        }
        q->valid=valid;
    }
#endif
    m->valid=valid;
    return NULL;
}
/** Execute at most one original DXE instruction under the inherited native #DB guard.
 * PC and stack addresses are guest addresses. REP may return to the same PC, but its count
 * must decrease. Do not synthesize EFI status or resume Windows until its native RET. */
static const char *w04_map_step(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,W02Insn d)
{
    W04BootMap *m=&s->map; UINT64 base=s->relocated[W02Peims],rsp=FIELD(UINT64,Rsp); unsigned r=pc-(UINT32)base;
    unsigned depth=m->depth,frame=depth?m->sp[depth-1]:m->frame,ret=depth?m->ret[depth-1]:m->caller;
    m->decode=((unsigned)d.k<<24)|((unsigned)d.op<<16)|((unsigned)d.op2<<8)|d.modrm; m->data_seen=0;
    if (m->steps>=W04MapSteps) return "W04 MAP STEP LIMIT";
#ifdef HV_W04_MAP_POPULATION
    BOOLEAN population=s->aba.retry && s->aba.retry==m->call && s->aba.buffer_ok;
    W04Population *pop=&s->pop; UINT64 serialized=0; BOOLEAN in_buffer=FALSE;
    if (population) {
        const char *stop=w04_pop_fetch(vmcb,s,pc,r,d); if (stop) return stop;
    } else
#endif
    if (!d.n || !w04_map_code(r) || !w04_map_code(r+d.n-1) || !w04_one_page(pc,d.n) ||
        !w03_dxe_pc(vmcb,s,pc) || !w04_root_owned(vmcb,pc&~4095u,5)) return "W04 MAP CODE EXTENT";
    if (!w04_stack_page(vmcb,s) || !w04_stack_word(s,rsp) || rsp>frame || w03_le64(w02_back(vmcb,frame,8))!=ret ||
        w03_le64(w02_back(vmcb,m->frame,8))!=m->caller) return "W04 MAP SAVED FRAME";
    BOOLEAN call=d.op==0xe8,leave=d.op==0xc3,moves=d.op==0xa4 || d.op==0xa5,back=(FIELD(UINT64,Flags)&0x400)!=0;
    unsigned w=0; int field=w04_map_metadata(r); UINT64 count=g[1],src=g[4],dst=g[5],lo=0,bytes=0,ea=0,expected=0;
    if (d.op==0xff && (((d.modrm>>3)&7)==2 || ((d.modrm>>3)&7)==4)) {
        s->stage_target=0;
        if (d.modrm<0xc0) { m->ea=w02_ea(vmcb,g,d); m->data_seen=1;
#ifdef HV_W04_MAP_POPULATION
            if (population) return "W04 POP INDIRECT SLOT NOT READ";
#endif
            if (w04_map_private(vmcb,m->ea,8)) s->stage_target=w03_le64(w02_back(vmcb,m->ea,8));
        } else s->stage_target=w02_reg(vmcb,g,(d.modrm&7)+((d.rex&1)?8:0));
        return "W04 MAP INDIRECT REQUEST"; /* decoded, not executed */
    }
    if ((call && depth==W04MapDepth) || (leave && (rsp!=frame || (!depth && r!=W04MapRet)))) return "W04 MAP TRANSFER FRAME";
    if (d.k==W02String) {
        if (d.rep!=0xf3 || d.a32 || d.op16) return "W04 MAP STRING FORM";
        if ((r==0x14533 && d.op==0xab) || (r==0x145a5 && d.op==0xa5)) w=8;
        else if ((r==0x14538 && d.op==0xaa) || (r==0x145b6 && d.op==0xa4)) w=1;
        if (!w || d.rex!=(w==8?0x48:0) || d.n!=(w==8?3:2) || (!moves && back)) return "W04 MAP STRING SITE";
        if (count) {
            m->data_seen=1; m->ea=dst;
            if (!w04_map_rep(dst,count,w,back,&lo)) return "W04 MAP STRING RANGE";
            bytes=count*w;
            if (!w04_map_private(vmcb,lo,(UINTN)bytes) || !w04_map_dest(m,base,r,lo,(UINTN)bytes,rsp)) return "W04 MAP STRING DEST";
#ifdef HV_W04_MAP_POPULATION
            if (population) {
                unsigned caller=ret-(UINT32)base;
                in_buffer=w04_map_span(lo,bytes,m->arg[1],m->capacity)!=0;
                if (!depth || (in_buffer ? (moves ? caller!=0x2e48 && caller!=0x31e4 && caller!=0x3274 && caller!=0x3309 :
                    caller!=0x2ffa) : (!w04_map_span(lo,bytes,m->frame-0x98u,0x50) || caller!=(moves?0x357du:0x339cu))))
                    return "W04 POP STRING FRAME OR DEST";
                if (!moves && FIELD(UINT64,Rax)) return "W04 POP NONZERO CLEAR";
            }
#endif
            if (moves) { m->ea=src; if (!w04_map_rep(src,count,w,back,&lo) || !w04_map_private(vmcb,lo,(UINTN)bytes)) return "W04 MAP STRING SOURCE"; }
#ifdef HV_W04_MAP_POPULATION
            if (population && moves) {
                pop->read_pc=pc; pop->read_ea=lo; pop->read_width=(unsigned)bytes;
                const char *stop=w04_pop_source(vmcb,s,r,lo,(UINTN)bytes,rsp); if (stop) return stop;
                if (in_buffer && !w04_map_span(lo,bytes,m->arg[1],m->capacity)) return "W04 POP MOVE NOT DESCRIPTORS";
                serialized=w04_pop_value(w02_back(vmcb,src,w),w);
            }
#endif
        }
    } else {
        const char *stop=w04_operands(vmcb,g,d,s,frame); if (stop) return stop;
        if (s->alloc_mem) {
            ea=s->alloc_ea; m->ea=ea; m->data_seen=1;
            int n=w04_map_write(d);
            if (n<0 || ea<W02Permanent) return "W04 MAP SCALAR FORM";
            if (n && (!w04_map_private(vmcb,ea,(UINTN)n) || !w04_map_dest(m,base,r,ea,(UINTN)n,rsp))) return "W04 MAP STORE OWNER";
#ifdef HV_W04_MAP_POPULATION
            if (population) {
                int width=w04_pop_width(d,n);
                if (width<0) return "W04 POP SOURCE WIDTH";
                if (width) {
                    pop->read_pc=pc; pop->read_ea=ea; pop->read_width=(unsigned)width;
                    const char *why=w04_pop_source(vmcb,s,r,ea,(unsigned)width,rsp); if (why) return why;
                    if (w04_pop_operand(r).kind==W04PoBuffer) {
                        unsigned off=(unsigned)(ea-m->arg[1]); /* source gate has authenticated the complete field */
                        for (unsigned j=0;j<(unsigned)width;++j) if (!w04_pop_bit(&pop->provenance,off+j))
                            return "W04 POP SERIAL READ BEFORE WRITE";
                    }
                }
                if (r==W04PopHead) {
                    if (d.n!=7 || d.op!=0x8b || d.rex!=0x4c || d.modrm!=0x15 || d.disp!=0x1444f || ea!=base+W04PopMmap)
                        return "W04 POP MMAP HEAD OPERAND";
                    pop->head_pc=pc; pop->head_cell=ea; pop->head_value=w03_le64(w02_back(vmcb,ea,8));
                }
                const char *why=w04_pop_scalar(vmcb,g,s,pc,r,d,ea,n,&serialized); if (why) return why;
            }
#endif
            if (field>=0) {
                if (n!=(field==4?4:8)) return "W04 MAP FIELD FORM";
                expected=field==3?48:field==4?1:FIELD(UINT64,Rax);
                if (field==2 && (!m->key_load || m->key!=expected)) return "W04 MAP KEY SOURCE";
            } else if (r==0x35f8) {
                if (d.op!=0x8b || d.rex!=0x48 || d.modrm!=5 || ea!=base+0x18768 || !w04_map_private(vmcb,ea,8)) return "W04 MAP KEY LOAD";
                expected=w03_le64(w02_back(vmcb,ea,8));
            } else if (n && m->arg[1] && w04_map_span(ea,(unsigned)n,m->arg[1],m->capacity)) bytes=(unsigned)n;
        } else if (field>=0 || r==0x35f8) return "W04 MAP FIELD ADDRESS";
    }
#ifdef HV_W04_MAP_POPULATION
    if (population && !s->alloc_mem && (r==W04PopHead || w04_pop_field(r)>=0)) return "W04 POP SERIAL OPERAND MISSING";
#endif
    const char *stop=w04_retire(vmcb,g,e,s); if (stop) return stop; ++m->steps;
    UINT64 next=FIELD(UINT64,Rip),after=FIELD(UINT64,Rsp);
    if (!w04_stack_word(s,after)) return "W04 MAP STACK ESCAPE";
#ifdef HV_W04_MAP_POPULATION
    if (population) {
        int reg=w04_pop_cursor_reg(r);
        if (reg>=0) {
            if (!s->alloc_mem || d.op!=0x8b || !(d.rex&8) || ((d.modrm>>3)&7)+((d.rex&4)?8:0)!=reg ||
                next!=pc+d.n || after!=rsp || w02_reg(vmcb,g,(unsigned)reg)!=pop->owner.link) return "W04 POP LIST LOAD RECEIPT";
            ++pop->cursor_reads;
            if (r==W04PopHead) {
                if (pop->head_value!=pop->owner.link) return "W04 POP MMAP HEAD RECEIPT";
                pop->head_after=(unsigned)next;
            }
        }
    }
#endif
    if (w) {
        UINT64 remaining=g[1]; if (remaining>count || (count && remaining==count) ||
            next!=(remaining?pc:pc+d.n)) return "W04 MAP REP EDGE";
        UINT64 delta=(count-remaining)*w; if (back) delta=0-delta;
        if (g[5]!=dst+delta || g[4]!=src+(moves?delta:0) || after!=rsp) return "W04 MAP REP REGS";
#ifdef HV_W04_MAP_POPULATION
        if (population && count) {
            if (w04_pop_value(w02_back(vmcb,dst,w),w)!=serialized) return "W04 POP STRING READBACK";
            if (in_buffer) {
                unsigned done=(unsigned)((count-remaining)*w),ofs=(unsigned)(dst-m->arg[1]),from=moves?(unsigned)(src-m->arg[1]):0;
                if (back) { ofs-=done-w; from-=done-w; }
                if (!w04_pop_transfer(&pop->provenance,(unsigned)m->capacity,ofs,from,done,moves,back)) return "W04 POP STRING RECEIPT";
                if (moves) pop->copy_bytes+=done; else pop->clear_bytes+=done;
            }
        }
#endif
        if (count && m->arg[1] && w04_map_span(dst,w,m->arg[1],m->capacity)) m->stores|=2;
    } else if (bytes) {
#ifdef HV_W04_MAP_POPULATION
        if (population) {
            if (next!=pc+d.n || after!=rsp || w04_pop_value(w02_back(vmcb,ea,(UINTN)bytes),(unsigned)bytes)!=serialized)
                return "W04 POP SERIAL STORE RECEIPT";
            pop->store_pc=pc; pop->store_off=(unsigned)(ea-m->arg[1]); pop->store_n=(unsigned)bytes; pop->store_value=serialized;
            for (unsigned j=0;j<(unsigned)bytes;++j) w04_pop_set(&pop->provenance,pop->store_off+j,1);
            ++pop->scalar_stores;
        }
#endif
        m->stores|=2;
    }
    if (field>=0) {
        UINT64 value=field==4?w04_post_u32(w02_back(vmcb,ea,4)):w03_le64(w02_back(vmcb,ea,8));
        if (next!=pc+d.n || after!=rsp || value!=expected) return "W04 MAP FIELD RECEIPT";
        m->stores|=1u<<field; m->value[field]=value;
    } else if (r==0x35f8) {
        if (next!=pc+d.n || FIELD(UINT64,Rax)!=expected) return "W04 MAP KEY RECEIPT";
        m->key_load=pc; m->key=expected;
    }
    if (leave) {
        if (!w04_map_pop(frame,rsp,w03_le64(w02_back(vmcb,frame,8)),ret,next,after)) return "W04 MAP RET EDGE";
        if (depth) --m->depth;
        else {
            if (!w04_stage_text(vmcb,s,next) || (FIELD(UINT64,Flags)&0x600)!=m->flags) return "W04 MAP RETURN STATE";
            for (unsigned i=0;i<8;++i) if (w02_reg(vmcb,g,w04_preserved[i])!=m->saved[i]) return "W04 MAP RETURN GPR";
            m->returned=(UINT32)next; m->status=FIELD(UINT64,Rax); ++m->returns;
            if (!m->first_return) { m->first_return=m->returned; m->first_status=m->status; m->first_stores=m->stores;
                if (m->stores&1) m->first_size=m->value[0]; }
            stop=w04_map_finish(vmcb,s); if (stop) return stop;
            m->active=0; m->heap_base=0; return NULL;
        }
    } else if (call) {
        if (after!=rsp-8 || w03_le64(w02_back(vmcb,after,8))!=pc+d.n) return "W04 MAP PUSH EDGE";
        m->sp[depth]=(UINT32)after; m->ret[depth]=pc+d.n; ++m->depth;
    } else if (after>frame) return "W04 MAP FRAME ESCAPE";
    if (!w03_dxe_pc(vmcb,s,next) || !w04_map_code((UINT32)(next-base))) return "W04 MAP HELPER BOUNDARY";
    return NULL;
}
#endif
