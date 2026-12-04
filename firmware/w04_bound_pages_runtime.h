/** @file w04_bound_pages_runtime.h A single guest AllocateAnyPages operation. The monitor never allocates or edits guest memory. */
#ifndef HV_W04_BOUND_PAGES_RUNTIME_H
#define HV_W04_BOUND_PAGES_RUNTIME_H
static BOOLEAN w04_bound_external(W02State *s,UINT64 a,UINTN n)
{
    return !w04_map_overlap(a,n,s->boot_rsp&~4095u,4096) && !w04_map_overlap(a,n,s->boot_base,W03_IMAGE_SIZE) &&
        !w04_map_overlap(a,n,s->relocated[W02Peims],0x22000) && !w04_map_overlap(a,n,s->boot_table,sizeof(EFI_SYSTEM_TABLE)) &&
        !w04_map_overlap(a,n,s->dt.base[0],(UINT64)s->dt.limit[0]+1) && !w04_map_overlap(a,n,s->dt.base[1],(UINT64)s->dt.limit[1]+1) &&
        !w04_map_overlap(a,n,s->w04_bs,sizeof(EFI_BOOT_SERVICES)) && !w04_map_overlap(a,n,s->w04_loaded,sizeof(EFI_LOADED_IMAGE_PROTOCOL));
}
static BOOLEAN w04_bound_node(const W04DxeBinding *b,UINT64 a,UINTN n)
{
    for (unsigned i=0;i<b->owner_count;++i) if (w04_bind_member(a,n,b->owner_page[i],b->node_mask[i])) return TRUE;
    return FALSE;
}
/** Bind each existing 64-byte DxeCore descriptor to the active/free circular lists at entry. Both
 * link directions, mmap signature, uniqueness, exact reservation and separation from guest page
 * tables are required. Later audit passes cannot admit a new object from a changed pointer. */
static BOOLEAN w04_bound_list(UINT8 *vmcb,W02State *s,UINT32 head,int capture,UINT32 type,UINT64 candidate)
{
    W04DxeBinding *b=&s->binding; UINT64 prev=head,curr; unsigned visits=0,matching=0;
    UINT64 scratch=(UINT64)s->relocated[W02Peims]+0x185e0;
    b->denied=1; b->ea=head;
    if (!w04_map_private(vmcb,head,16)) return FALSE;
    curr=w03_le64(w02_back(vmcb,head,8));
    while (curr!=head) {
        b->denied=2; b->ea=curr;
        if (curr<8 || (curr&7) || ++visits>W04BindNodes) return FALSE;
        UINT64 a=curr-8; b->ea=a;
        b->denied=3;
        if (!w04_map_private(vmcb,a,64) || !w04_one_page(a,64)) return FALSE;
        const UINT8 *p=w02_back(vmcb,a,64);
        b->denied=4; if (w03_le64(p)!=0x70616d6d) return FALSE;
        b->denied=5; if (w03_le64(p+16)!=prev) return FALSE;
        BOOLEAN local=w04_map_span(a,64,scratch,6*64) && !((a-scratch)&63);
        if (capture) {
            b->denied=6; if (b->nodes==W04BindNodes) return FALSE;
            if (local) {
                unsigned mask=1u<<(unsigned)((a-scratch)/64);
                if (b->scratch_mask&mask) return FALSE;
                b->scratch_mask|=mask;
            } else {
                if (!w04_bound_external(s,a,64) || (a&63) || w04_bound_node(b,a,64)) return FALSE;
                UINT32 pg=(UINT32)a&~4095u; unsigned i=0;
                while (i<b->owner_count && b->owner_page[i]!=pg) ++i;
                if (i==b->owner_count) {
                    b->denied=7; unsigned budget=128;
                    if (i==W04BindPools || !w04_map_tables(vmcb,FIELD(UINT64,Cr3),3,pg,4096,&budget)) return FALSE;
                    b->owner_page[b->owner_count++]=pg;
                }
                b->node_mask[i]|=1ull<<((a-pg)/64);
            }
            ++b->nodes;
        } else {
            b->denied=8; if (!local && !w04_bound_node(b,a,64)) return FALSE;
            int cover=w04_bind_coverage(candidate,b->args[2]*4096,type,w03_le64(p+32),w03_le64(p+40),w04_post_u32(p+0x1c));
            if (cover<0) { b->denied=11; return FALSE; }
            matching+=(unsigned)cover;
        }
        prev=curr; curr=w03_le64(p+8);
    }
    b->ea=head; b->denied=9; if (w03_le64(w02_back(vmcb,head+8,8))!=prev) return FALSE;
    b->denied=10; if (!capture && matching!=1) return FALSE;
    b->denied=0; return TRUE;
}
static BOOLEAN w04_bound_candidate(UINT8 *vmcb,W02State *s,UINT64 a)
{
    W04DxeBinding *b=&s->binding; UINTN bytes=(UINTN)b->args[2]*4096;
    if ((a&4095) || !w04_map_private(vmcb,a,bytes) || !w04_bound_external(s,a,bytes)) return FALSE;
    for (unsigned i=0;i<b->owner_count;++i) if (w04_map_overlap(a,bytes,b->owner_page[i],4096)) return FALSE;
    unsigned budget=128;
    return w04_map_tables(vmcb,FIELD(UINT64,Cr3),3,a,bytes,&budget) && w04_bound_list(vmcb,s,s->relocated[W02Peims]+0x17450,0,EfiConventionalMemory,a);
}
static const char *w04_bound_begin(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 pc,UINT64 next,UINT32 frame,UINT32 caller)
{
    W04DxeBinding *b=&s->binding; UINT32 base=s->relocated[W02Peims];
    b->call=pc; b->entry=(UINT32)next; b->frame=frame;
    if (!b->slot_pc || b->phase!=5 || b->target!=next || frame+0x30!=b->wrapper || (frame&15)!=8 ||
        caller!=s->boot_base+W04BindRet || !w04_stage_text(vmcb,s,caller) || !w04_map_private(vmcb,frame,40) ||
        w03_le64(w02_back(vmcb,frame,8))!=caller || !w04_bind_owner(vmcb,s,b->slot,next) || !w04_if_isolated(vmcb,s)) return "W04 BIND NATIVE FRAME";
    if (!w04_bound_list(vmcb,s,base+0x17450,1,0,0)) return "W04 BIND LIVE DESCRIPTOR OWNER";
    if (!w04_bound_list(vmcb,s,base+0x17470,1,0,0)) return "W04 BIND FREE DESCRIPTOR OWNER";
    for (unsigned i=0;i<8;++i) b->saved[i]=w02_reg(vmcb,g,w04_preserved[i]);
    b->flags=FIELD(UINT64,Flags)&0x600; b->active=1; return NULL;
}
/* Reviewed original function extents. Never enter a replenishment allocation, asynchronous
 * callback, GCD reclaim path or protocol method as a side effect of admitting this service. */
static BOOLEAN w04_bound_code(unsigned r)
{
    return (r>=W04BindCode && r<=W04BindEnd) || (r>=0x27f3 && r<=0x299b) || (r>=0x3d4b && r<=0x402c) ||
        (r>=0x2425 && r<0x2751) || (r>=0x159c && r<=0x15ee) || (r>=0x195b && r<=0x1a9a) ||
        (r>=0x402d && r<0x4094) || (r>=0x40f6 && r<=0x41dc) || (r>=0x4fae && r<=0x4fc4) ||
        (r>=0x1b2b && r<0x1b7e) || (r>=0x2376 && r<0x238e) || (r>=0xa7ba && r<=0xa844) ||
        (r>=0xebf9 && r<0xec79) || (r>=0xed29 && r<0xed97) || (r>=0xc008 && r<0xc020) ||
        (r>=0xebe2 && r<=0xebf8) || (r>=0xea7f && r<=0xea90) || (r>=0xc032 && r<=0xc044) || (r>=0x14580 && r<=0x145bb);
}
static BOOLEAN w04_bound_cell(W02State *s,UINT64 a,UINTN n)
{
    UINT64 scratch=(UINT64)s->relocated[W02Peims]+0x185e0;
    return w04_bound_node(&s->binding,a,n) ||
        (w04_map_span(a,n,scratch,6*64) && n<=64-((a-scratch)&63));
}
static BOOLEAN w04_bound_metadata(W02State *s,UINT64 a,UINTN n)
{
    UINT64 base=s->relocated[W02Peims];
    if (w04_bound_cell(s,a,n)) return TRUE;
    if (a<base) return FALSE;
    UINT64 r=a-base;
    return w04_map_span(r,n,0x17450,16) || w04_map_span(r,n,0x17470,16) || /* list heads */
        w04_map_span(r,n,0x174b8,12) || w04_map_span(r,n,0x18478,12) || w04_map_span(r,n,0x17820,8) || /* TPL/locks */
        w04_map_span(r,n,0x185d8,8) || w04_map_span(r,n,0x18760,16) || /* stack count and key */
        w04_map_span(r,n,0x17050,8) || w04_map_span(r,n,0x17080+2*48+16,8) || w04_map_span(r,n,0x17080+7*48+16,8) ||
        (r>=0x173c4 && r<0x17440 && (r&7)==4 && n==4);
}
static BOOLEAN w04_bound_dest(W02State *s,UINT64 rsp,UINT64 a,UINTN n)
{
    W04DxeBinding *b=&s->binding;
    if (w04_map_span(a,n,rsp,b->frame>=rsp?b->frame-rsp:0)) {
        for (unsigned i=0;i<b->depth;++i) if (w04_map_overlap(a,n,b->sp[i],8)) return FALSE;
        return TRUE;
    }
    return w04_bound_metadata(s,a,n);
}
static const char *w04_bound_step(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,W02Insn d)
{
    W04DxeBinding *b=&s->binding; UINT32 base=s->relocated[W02Peims], r=pc-base, depth=b->depth;
    UINT64 rsp=FIELD(UINT64,Rsp), frame=depth?b->sp[depth-1]:b->frame, ret=depth?b->ret[depth-1]:s->boot_base+W04BindRet;
    BOOLEAN call=d.op==0xe8,leave=d.op==0xc3,store=r==W04BindStore; unsigned w=0; UINT64 count=g[1],src=g[4],dst=g[5],v=0;
    int backward=(FIELD(UINT64,Flags)&0x400)!=0;
    b->decode=((unsigned)d.k<<24)|((unsigned)d.op<<16)|((unsigned)d.op2<<8)|d.modrm; b->ea=0;
    if (b->steps>=W04BindSteps) return "W04 BIND DXE BUDGET";
    if (!d.n || !w04_bound_code(r) || !w04_bound_code(r+d.n-1) || !w04_one_page(pc,d.n) ||
        !w03_dxe_pc(vmcb,s,pc) || !w04_root_owned(vmcb,pc&~4095u,5)) return "W04 BIND CODE EXTENT";
    if (!w04_stack_page(vmcb,s) || !w04_stack_word(s,rsp) || rsp>frame || w03_le64(w02_back(vmcb,frame,8))!=ret ||
        w03_le64(w02_back(vmcb,b->frame,8))!=s->boot_base+W04BindRet) return "W04 BIND SAVED FRAME";
    if (d.op==0xff && (((d.modrm>>3)&7)==2 || ((d.modrm>>3)&7)==4)) return "W04 BIND DXE INDIRECT";
    if ((call && depth==W04BindDepth) || (leave && (rsp!=frame || (!depth && r!=W04BindEnd)))) return "W04 BIND TRANSFER FRAME";
    if (r==0x2905 && (!b->was_free || g[0]!=b->candidate || !b->candidate)) return "W04 BIND CONVERSION INPUT";
    if (d.k==W02String) {
        if (d.rep!=0xf3 || d.a32 || d.op16) return "W04 BIND COPY FORM";
        if (r==W04CopyQ && d.op==0xa5 && d.rex==0x48 && d.n==3) w=8;
        else if (r==W04CopyB && d.op==0xa4 && !d.rex && d.n==2) w=1;
        else return "W04 BIND COPY SITE";
        if (count) {
            unsigned long long lo=0; b->ea=src;
            if (!w04_alloc_copy_range(src,count,w,backward,&lo) || !w04_map_private(vmcb,lo,(UINTN)(count*w)) ||
                !w04_bound_cell(s,lo,(UINTN)(count*w))) return "W04 BIND COPY SOURCE";
            b->ea=dst;
            if (!w04_alloc_copy_range(dst,count,w,backward,&lo) || !w04_map_private(vmcb,lo,(UINTN)(count*w)) ||
                !w04_bound_cell(s,lo,(UINTN)(count*w))) return "W04 BIND COPY DEST";
        }
    } else {
        const char *stop=w04_operands(vmcb,g,d,s,frame); if (stop) return stop;
        if (s->alloc_mem) {
            UINT64 a=s->alloc_ea; b->ea=a; int n=w04_map_write(d);
            if (d.op==0x0f && d.op2>=0x90 && d.op2<=0x9f) n=1; /* SETcc */
            if (d.op==0xff && ((d.modrm>>3)&7)==6) n=0; /* PUSH mem reads source; w04_operands checks implicit stack */
            if (n<0 || a<W02Permanent) return "W04 BIND SCALAR SOURCE";
            if (store) {
                if (n!=8 || d.op!=0x89 || d.rex!=0x48 || d.modrm!=0x18 || d.n!=3 || a!=b->args[3] || !b->was_free ||
                    g[0]!=b->candidate || !w04_bind_word(vmcb,s,a,b->wrapper,b->parent)) return "W04 BIND OUT STORE INPUT";
                v=g[0];
            } else if (n && (!w04_bound_dest(s,rsp,a,(UINTN)n) || !w04_map_private(vmcb,a,(UINTN)n))) return "W04 BIND SCALAR DEST";
        } else if (store) return "W04 BIND MISSING OUT STORE";
    }
    const char *stop=w04_retire(vmcb,g,e,s); if (stop) return stop; ++b->steps;
    UINT64 next=FIELD(UINT64,Rip),after=FIELD(UINT64,Rsp);
    if (!w04_stack_word(s,after)) return "W04 BIND STACK ESCAPE";
    if (w && !w04_alloc_copy_edge(pc,d.n,next,count,g[1],w,backward,src,dst,g[4],g[5])) return "W04 BIND COPY EDGE";
    if (r==0x28e9) {
        if (next!=pc+3 || g[0]!=FIELD(UINT64,Rax) || after!=rsp) return "W04 BIND SELECTION EDGE";
        b->selected=pc; b->candidate=g[0];
        if (b->candidate) { if (!w04_bound_candidate(vmcb,s,b->candidate)) return "W04 BIND CONVENTIONAL OWNER"; b->was_free=1; }
    }
    if (store) {
        if (next!=pc+3 || after!=rsp || w03_le64(w02_back(vmcb,b->args[3],8))!=v) return "W04 BIND OUT STORE EDGE";
        b->store=pc; b->written=v;
    }
    if (leave) {
        if (!w04_map_pop(frame,rsp,w03_le64(w02_back(vmcb,frame,8)),ret,next,after)) return "W04 BIND RET EDGE";
        if (depth) --b->depth;
        else {
            if (!w04_stage_text(vmcb,s,next) || (FIELD(UINT64,Flags)&0x600)!=b->flags ||
                !w04_bind_word(vmcb,s,b->args[3],b->wrapper,b->parent) || !w04_bind_owner(vmcb,s,b->slot,b->target)) return "W04 BIND RETURN STATE";
            for (unsigned i=0;i<8;++i) if (w02_reg(vmcb,g,w04_preserved[i])!=b->saved[i]) return "W04 BIND RETURN GPR";
            b->returned=(UINT32)next; b->status=FIELD(UINT64,Rax); b->output=w03_le64(w02_back(vmcb,b->args[3],8));
            if (!b->status) {
                if (!b->store || !b->was_free || b->written!=b->output || b->output!=b->candidate ||
                    !w04_bound_list(vmcb,s,base+0x17450,0,EfiLoaderData,b->output)) return "W04 BIND LOADER DATA OWNER";
                b->is_loader=1;
            } else if (!(b->status>>63)) return "W04 BIND UNKNOWN STATUS";
            b->active=0; return NULL;
        }
    } else if (call) {
        if (after!=rsp-8 || w03_le64(w02_back(vmcb,after,8))!=pc+d.n) return "W04 BIND DXE PUSH";
        b->sp[depth]=(UINT32)after; b->ret[depth]=pc+d.n; ++b->depth;
    } else if (after>frame) return "W04 BIND FRAME ESCAPE";
    if (!w03_dxe_pc(vmcb,s,next) || !w04_bound_code((UINT32)next-base)) return "W04 BIND HELPER BOUNDARY";
    return NULL;
}
#endif
