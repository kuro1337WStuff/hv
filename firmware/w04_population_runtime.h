/** @file w04_population_runtime.h Guard the existing CoreGetMemoryMap graph. No mapping, service effect or output is supplied by L1. */
#ifndef HV_W04_POPULATION_RUNTIME_H
#define HV_W04_POPULATION_RUNTIME_H
typedef struct { UINT8 *vmcb; W02State *s; } W04PopFetchContext;
static unsigned w04_pop_page(void *v,unsigned va)
{
    W04PopFetchContext *ctx=v; UINT8 *vmcb=ctx->vmcb; W02State *s=ctx->s;
    if (!w03_dxe_pc(vmcb,s,va)) return 0;
    if (!w04_root_owned(vmcb,va&~4095u,5)) return 1;
    W04RootSwitch walk;
    s->pop.walk_error=w04_root_walk(&walk,FIELD(UINT64,Cr3),va,s->boot_rsp&~4095u,0,1,
        (FIELD(UINT64,GuestEfer)&0x800)!=0,w04_root_word,vmcb);
    if (s->pop.walk_error) { s->pop.walk_va=va; return 3; }
    return 7;
}
static const char *w04_pop_fetch(UINT8 *vmcb,W02State *s,UINT32 pc,unsigned r,W02Insn d)
{
    W04Population *p=&s->pop;
    if (d.k==W02Bad || !w04_pop_text(r,d.n)) return "W04 POP FETCH FORM OR EXTENT";
    if (pc>0xffffffffu-(d.n-1u)) return "W04 POP FETCH WRAP";
    UINT32 last=pc+d.n-1;
    if ((last>>12)==(pc>>12)) {
        if (!w03_dxe_pc(vmcb,s,pc) || !w04_root_owned(vmcb,pc&~4095u,5)) return "W04 POP FETCH FIRST PAGE";
        return NULL;
    }
    p->cross=pc; p->cross_end=last; p->fetch_mask=0; p->walk_error=0; p->walk_va=0;
    W04PopFetchContext ctx={vmcb,s};
    if (!w04_pop_split(pc,d.n,w04_pop_page,&ctx,&p->fetch_mask)) {
        switch (p->fetch_mask) {
        case 0: return "W04 POP FETCH FIRST TEXT";
        case 1: return "W04 POP FETCH FIRST NPT";
        case 3: return "W04 POP FETCH FIRST WALK";
        case 7: return "W04 POP FETCH LAST TEXT";
        case 15: return "W04 POP FETCH LAST NPT";
        default: return "W04 POP FETCH LAST WALK";
        }
    }
    /* The caller still has to bind and retire the decoded instruction. */
    return NULL;
}
/** Zero means no source (pure store); -1 is unclassified. Never substitute maximum decoder width for a source object's field width. */
static int w04_pop_width(W02Insn d,int write)
{
    unsigned op=d.op,sub=(d.modrm>>3)&7,w=(d.rex&8)?8:d.op16?2:4;
    if (op==0x89 || op==0x88 || op==0xc6 || op==0xc7) return 0;
    if (write>0) return write; /* read/modify/write */
    if (op==0x80 || op==0xf6 || op==0x84 || op==0x8a || (op<0x40 && !(op&1))) return 1;
    if (op==0x63) return 4;
    if (op==0x0f) {
        if (d.op2==0xb6 || d.op2==0xbe) return 1;
        if (d.op2==0xb7 || d.op2==0xbf) return 2;
        return d.op2>=0x40 && d.op2<=0x4f?(int)w:-1;
    }
    if (op<=0x3b || op==0x81 || op==0x83 || op==0x8b || op==0x85 || op==0x69 || op==0x6b ||
        (op==0xf7 && (!sub || sub>=4))) return (int)w;
    return -1;
}
static UINT64 w04_pop_value(const UINT8 *p,unsigned n)
{ return n==8?w03_le64(p):n==4?w04_post_u32(p):p[0]; }
static const char *w04_pop_scalar(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 pc,unsigned r,W02Insn d,UINT64 ea,int n,UINT64 *expected)
{
    W04BootMap *m=&s->map; W04Population *p=&s->pop; int f=w04_pop_field(r);
    if (f<0 && (!n || !w04_map_span(ea,(unsigned)n,m->arg[1],m->capacity))) return NULL;
    if (n<=0 || !w04_map_span(ea,(unsigned)n,m->arg[1],m->capacity) || !w04_pop_slot(r,(unsigned)(ea-m->arg[1]),(unsigned)n,(unsigned)m->capacity))
        return "W04 POP SERIAL STORE SLOT";
    unsigned off=(unsigned)(ea-m->arg[1]); const UINT8 *op=w02_back(vmcb,pc,d.n);
    if (d.op==0x89) *expected=w02_reg(vmcb,g,((d.modrm>>3)&7)+((d.rex&4)?8:0));
    else if (d.op==0xc7 && n==4 && d.n>=6) *expected=w04_post_u32(op+d.n-4);
    else if (r==0x359b && d.op==0x81 && ((d.modrm>>3)&7)==4 && n==8 && d.n>=7) {
        for (unsigned j=0;j<8;++j) if (!w04_pop_bit(&p->provenance,off+j)) return "W04 POP ATTR BEFORE STORE";
        *expected=w03_le64(w02_back(vmcb,ea,8))&(UINT64)(INT64)(INT32)w04_post_u32(op+d.n-4);
    } else return "W04 POP SERIAL STORE FORM";
    if (n==4) *expected=(UINT32)*expected;
    return NULL;
}
static const char *w04_pop_output(W02State *s,const UINT8 *buf)
{
    W04BootMap *m=&s->map; W04Population *p=&s->pop;
    if (m->value[3]!=W04PopStride || m->value[4]!=1 || !m->value[0] || m->value[0]>W04MapMax || m->value[0]%W04PopStride)
        return "W04 POP SERIALIZED SHAPE";
    if (!p->head_after || p->owner.phase!=4 || p->owner.link!=p->owner.head || p->owner.visits!=p->owner.count[1])
        return "W04 POP SERIAL LIST NOT CLOSED";
    unsigned count=(unsigned)m->value[0]/W04PopStride;
    for (unsigned i=0;i<count;++i) {
        if (!w04_pop_formed(&p->provenance,i*W04PopStride,&p->missing)) { p->failure=1; return "W04 POP DESCRIPTOR UNWRITTEN"; }
        ++p->formed;
    }
    if (!w04_pop_ranges(buf,count,p->provenance.order,&p->bad,&p->other)) { p->failure=2; return "W04 POP DESCRIPTOR INTERVALS"; }
    w04_win_snapshot(&p->win,buf); /* Not a Windows read; not ABI-valid until the post-allocation type checks also pass. */
    p->range_ok=count; return NULL;
}
#endif
