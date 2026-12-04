/** @file w04_population_owner_runtime.h Owner of each native filled-map source.
 * This monitor samples only private backing through checked guest addresses. */
#ifndef HV_W04_POPULATION_OWNER_RUNTIME_H
#define HV_W04_POPULATION_OWNER_RUNTIME_H
/* Existing allocator owner registry, populated before the authenticated retry. */
static BOOLEAN w04_bound_external(W02State *s,UINT64 a,UINTN n);
static BOOLEAN w04_bound_node(const W04DxeBinding *b,UINT64 a,UINTN n);
static BOOLEAN w04_map_local(const W04BootMap *m,UINT64 a,UINTN n,UINT64 rsp);

/* Called after the native ABI, actual allocation/capacity, all four output
 * words and their aliases have been proved at entry. No list expectation is
 * derived from a descriptor's PhysicalStart, length, handle or other value. */
static const char *w04_pop_enroll(UINT8 *vmcb,W02State *s)
{
    W04PopOwner *o=&s->pop.owner; const W04BootMap *m=&s->map;
    if (o->call || !s->aba.buffer_ok || s->aba.kind!=W04AbaFixed || !s->aba.retry || m->call!=s->aba.retry ||
        m->call!=(UINT64)s->boot_base+W04AbaMapCall || !s->binding.is_loader || s->binding.status ||
        m->arg[1]!=s->binding.output || !m->capacity_seen || !m->capacity || m->capacity>W04MapMax ||
        m->capacity!=s->aba.result.capacity || !w04_map_private(vmcb,m->arg[1],(UINTN)m->capacity))
        return "W04 POP SOURCE CALL OWNER";
    o->call=m->call; o->ordinal=m->calls; o->frame=m->frame; o->base=s->relocated[W02Peims];
    o->buffer=(unsigned)m->arg[1]; o->capacity=(unsigned)m->capacity;
    return NULL;
}
/* The only candidate address used here is a forward LIST_ENTRY from the live
 * head or previously admitted object. +0x10 from object base is its Blink.
 * At 195b/24cc DxeCore also constructs six temporary 64-byte mmap entries
 * at 185e0. 13296..132ec constructs a 0x50-byte pool entry for the GCD head.
 * Header checks do not make arbitrary signature-shaped private RAM an owner. */
static const char *w04_pop_advance(UINT8 *vmcb,W02State *s,UINT64 from)
{
    W04PopOwner *o=&s->pop.owner; const W04DxeBinding *b=&s->binding;
    int gcd=w04_pop_gcd(o->phase); UINTN bytes=gcd?W04PopGcdBytes:W04PopMmapBytes;
    if (!w04_map_private(vmcb,from,8)) return "W04 POP LINK SOURCE BACKING";
    UINT64 next=w03_le64(w02_back(vmcb,from,8));
    if (next==o->head) {
        if (!w04_map_private(vmcb,o->head,16) || w03_le64(w02_back(vmcb,(UINT64)o->head+8,8))!=from)
            return "W04 POP LIST TAIL";
    } else {
        if (next<8 || next>0xffffffffu || (next&7) || o->visits>=W04PopNodeLimit) return "W04 POP LIST LINK OR LIMIT";
        UINT64 object=next-8;
        if (w04_map_overlap(object,bytes,o->buffer,o->capacity) || !w04_map_private(vmcb,object,bytes))
            return "W04 POP NODE BACKING OR BUFFER ALIAS";
        if (gcd) {
            if (!w04_bound_external(s,object,bytes)) return "W04 POP GCD OWNER ALIAS";
            for (unsigned i=0;i<b->owner_count;++i)
                if (w04_map_overlap(object,bytes,b->owner_page[i],4096)) return "W04 POP GCD MMAP POOL ALIAS";
            if (o->phase==1) {
                unsigned budget=128;
                if (!w04_map_tables(vmcb,FIELD(UINT64,Cr3),3,object,bytes,&budget)) return "W04 POP GCD PAGING ALIAS";
            }
        } else {
            UINT64 scratch=(UINT64)o->base+0x185e0;
            BOOLEAN temp=w04_map_span(object,bytes,scratch,6*W04PopMmapBytes) && !((object-scratch)&63);
            if (!temp && !w04_bound_node(b,object,bytes)) return "W04 POP MMAP CELL OWNER";
        }
        const UINT8 *p=w02_back(vmcb,object,bytes);
        if (!w04_pop_signed_node(o->phase,w03_le64(p),w03_le64(p+16),(unsigned)from)) return "W04 POP NODE SIGNATURE OR BACKLINK";
    }
    if (!w04_pop_visit(o,(unsigned)next)) return "W04 POP LIST OVERLAP OR REPLAY";
    o->link=(unsigned)next; return NULL;
}
static const char *w04_pop_source(UINT8 *vmcb,W02State *s,UINT32 r,UINT64 ea,UINTN n,UINT64 rsp)
{
    W04PopOwner *o=&s->pop.owner; const W04BootMap *m=&s->map;
    if (!m->active || !o->call || o->call!=s->aba.retry || o->call!=m->call || o->ordinal!=m->calls ||
        o->frame!=m->frame || o->base!=s->relocated[W02Peims] || o->buffer!=m->arg[1] || o->capacity!=m->capacity)
        return "W04 POP SOURCE INVOCATION";
    unsigned phase=w04_pop_head_phase(r);
    if (phase) {
        if (!w04_pop_next_head(o,phase) || n!=8 || ea!=(UINT64)o->base+w04_pop_head_rva(phase) ||
            !w04_map_private(vmcb,ea,16)) return "W04 POP LIST HEAD";
        /* The count walk and its replay take place under this list's EFI_LOCK.
         * sub_1b2b stores acquired=2; sub_1b60 releases after serialization. */
        UINT64 state=(UINT64)o->base+(w04_pop_gcd(phase)?0x176c0:0x174c0);
        if (!w04_map_private(vmcb,state,4) || w04_post_u32(w02_back(vmcb,state,4))!=2) return "W04 POP LIST NOT LOCKED";
        o->phase=phase; o->head=(unsigned)ea; o->visits=0;
        return w04_pop_advance(vmcb,s,ea);
    }
    W04PopOperand k=w04_pop_operand(r);
    if (k.kind==W04PoDeny) return "W04 POP UNREVIEWED SOURCE";
    if (!n || (k.width && n!=k.width)) return "W04 POP SOURCE WIDTH";
    if (!w04_map_private(vmcb,ea,n)) return "W04 POP SOURCE BACKING";
    switch (k.kind) {
    case W04PoLink:
        if (!w04_pop_link_field(o,r,ea,n)) return "W04 POP CURRENT NODE FIELD";
        return k.offset==0?w04_pop_advance(vmcb,s,ea):NULL;
    case W04PoCell:
        return ea==(UINT64)o->base+(unsigned)k.offset?NULL:"W04 POP STATIC CELL";
    case W04PoStat:
        return w04_pop_row(ea,n,(UINT64)o->base+W04PopStats,16*0x30,(unsigned)k.offset)?NULL:"W04 POP TYPE STAT FIELD";
    case W04PoBuffer:
        return w04_pop_row(ea,n,o->buffer,o->capacity,(unsigned)k.offset)?NULL:"W04 POP BUFFER FIELD";
    case W04PoHome:
        return ea==(UINT64)o->frame+(unsigned)k.offset?NULL:"W04 POP ABI HOME";
    case W04PoArg:
        return m->arg[k.offset] && ea==m->arg[k.offset]?NULL:"W04 POP ABI WORD";
    case W04PoFrame: case W04PoHelper: {
        UINT64 entry=o->frame;
        if (k.kind==W04PoHelper) {
            if (!m->depth) return "W04 POP HELPER FRAME";
            entry=m->sp[m->depth-1];
        }
        /* Both checked native prologues begin PUSH RBP; MOV RBP,RSP. */
        return ea==entry-8-(unsigned)-k.offset && w04_map_local(m,ea,n,rsp)?NULL:"W04 POP FRAME FIELD";
    }
    case W04PoLock: {
        /* Tail calls 1b54/2376 (acquire) and 2382/1b7e (release) preserve
         * the real return address identifying which of the two locks is live. */
        if (m->depth!=1 || m->ret[0]<o->base) return "W04 POP LOCK FRAME";
        unsigned cell=w04_pop_lock_cell(m->depth,m->ret[0]-o->base,(unsigned)k.offset);
        if (!cell) return "W04 POP LOCK CALLER";
        return ea==(UINT64)o->base+cell?NULL:"W04 POP LOCK FIELD";
    }
    case W04PoCopy:
        if (!m->depth || m->ret[m->depth-1]<o->base ||
            !w04_pop_copy(o,m->ret[m->depth-1]-o->base,r,ea,n)) return "W04 POP COPY SOURCE OWNER";
        return NULL;
    default: return "W04 POP UNREVIEWED SOURCE";
    }
}
#endif
