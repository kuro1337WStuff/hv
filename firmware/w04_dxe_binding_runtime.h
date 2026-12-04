/** @file w04_dxe_binding_runtime.h Prove the guest pointer's source and register lifetime before entering DXE. */
#ifndef HV_W04_DXE_BINDING_RUNTIME_H
#define HV_W04_DXE_BINDING_RUNTIME_H
_Static_assert(offsetof(EFI_BOOT_SERVICES,AllocatePages)==0x28 && AllocateAnyPages==0 && EfiLoaderData==2 &&
    EfiConventionalMemory==7 && W04BindCode==(unsigned)W04PagesDxe,"pinned x64 AllocatePages ABI");
static BOOLEAN w04_bind_word(UINT8 *vmcb,W02State *s,UINT64 a,UINT32 wrapper,UINT32 parent)
{
    if (!w04_stack_word(s,a) || !w04_map_span(a,8,(UINT64)wrapper+40,parent>wrapper+40?parent-wrapper-40:0) ||
        !w04_map_private(vmcb,a,8)) return FALSE;
    for (unsigned i=0;i<s->post_depth;++i) if (w04_map_overlap(a,8,s->post_sp[i],8)) return FALSE;
    for (unsigned i=0;i<5;++i) if (s->map.arg[i] && w04_map_overlap(a,8,s->map.arg[i],w04_map_len(i,s->map.capacity))) return FALSE;
    return TRUE;
}
#ifdef HV_W04_AFTER_BOUND
_Static_assert(offsetof(EFI_BOOT_SERVICES,FreePages)==0x30 && AllocateAddress==2 && W04AbaFreeCall==0x33506,"pinned free/fixed ABI");
static const char *w04_bind_successor(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 pc,UINT32 wrapper,UINT32 parent,UINT64 dst)
{
    W04DxeBinding *b=&s->binding; UINT64 base=s->boot_base;
    BOOLEAN release=pc==base+W04AbaFreeUpper;
    /* The upper call site selects the operation, never its apparent service destination.
     * Do not replace even a partial binding on an out-of-order or unrelated frame. */
    if (!parent || parent!=b->parent || b->active || b->status || (b->nt_status>>31) ||
        dst!=base+(release?W04AbaFreeWrapper:W04BindWrapper)) return "W04 ABA UPPER FRAME";
    if (release) {
        if (s->aba.kind!=W04AbaInitial || b->upper!=base+W04BindUpper || b->call!=base+W04BindCall ||
            b->returned!=base+W04BindRet || b->upper_return!=base+W04BindUpperRet || !b->is_loader ||
            b->branch!=base+0x9b1e4 || b->branch_to!=base+0x9b1ea || b->read_pc!=b->branch_to)
            return "W04 ABA INITIAL RECEIPT";
    } else if (pc!=base+W04AbaFixedUpper || s->aba.kind!=W04AbaFree || s->aba.first.parent!=parent ||
        b->upper!=base+W04AbaFreeUpper || b->call!=base+W04AbaFreeCall || b->returned!=base+W04AbaFreeRet ||
        b->upper_return!=base+W04AbaFreeUpperRet || b->branch!=base+0x9b1fa || b->branch_to!=base+0x9b205 ||
        b->read_pc!=b->branch_to || !s->aba.after_free) return "W04 ABA RELEASE RECEIPT";

    w04_aba_transition(s,release?W04AbaFree:W04AbaFixed);
    b->upper=pc; b->wrapper=wrapper; b->parent=parent;
    b->args[0]=g[1]; b->args[1]=g[2];
    if (release) {
        /* RCX is the physical base itself, not an address to dereference. */
        if (!w04_aba_subset(s->aba.first.base,s->aba.first.pages,b->args[0],b->args[1]))
            return "W04 ABA RELEASE RANGE";
        return NULL;
    }
    b->args[2]=w02_reg(vmcb,g,8); b->args[3]=w02_reg(vmcb,g,9);
    if (b->args[3]!=s->aba.first.word || b->args[3]!=w02_reg(vmcb,g,5)-0x61 ||
        !w04_bind_word(vmcb,s,b->args[3],wrapper,parent)) return "W04 ABA FIXED WORD";
    b->initial=w03_le64(w02_back(vmcb,b->args[3],8)); b->sampled=1;
    if (b->args[0]!=AllocateAddress || b->args[1]!=EfiLoaderData ||
        !w04_aba_subset(s->aba.release.base,s->aba.release.pages,b->initial,b->args[2])) return "W04 ABA FIXED REQUEST";
    return NULL;
}
#endif
/** Actual upper CALL supplies the original arguments. The value in *Memory is sampled, not treated
 * as a requested physical address: UEFI 2.11 §7.2.1 says AllocateAnyPages ignores it on input. */
static const char *w04_bind_upper(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 pc,UINT32 wrapper,UINT32 parent,UINT64 dst)
{
    W04DxeBinding *b=&s->binding; W04BootMap *m=&s->map;
#ifdef HV_W04_AFTER_BOUND
    if (pc!=s->boot_base+W04BindUpper) return w04_bind_successor(vmcb,g,s,pc,wrapper,parent,dst);
#endif
    if (b->upper) return "W04 BIND SECOND REQUEST";
    b->upper=pc; b->wrapper=wrapper; b->parent=parent;
    b->args[0]=g[1]; b->args[1]=g[2]; b->args[2]=w02_reg(vmcb,g,8); b->args[3]=w02_reg(vmcb,g,9);
    if (dst!=(UINT64)s->boot_base+W04BindWrapper || !parent || !m->returned || m->status!=W04_MAP_SHORT || m->valid!=1 ||
        (m->read_mask&9)!=9 || m->decision!=(UINT64)s->boot_base+0x9b18c || m->decision_next!=(UINT64)s->boot_base+0x9b1a0 ||
        m->first_size_read!=m->decision_next || b->args[0]!=AllocateAnyPages || b->args[1]!=EfiLoaderData ||
        !w04_bind_pages(m->value[0],m->value[3],b->args[2]) || b->args[3]!=w02_reg(vmcb,g,5)-0x61 ||
        !w04_bind_word(vmcb,s,b->args[3],wrapper,parent)) return "W04 BIND UPPER ARGUMENTS";
    b->initial=w03_le64(w02_back(vmcb,b->args[3],8)); b->sampled=1; return NULL;
}
/* Owned NPT backing independent of the table's contents. w04_slot additionally revalidates the
 * system-table owner, service header and entire ready-time guest table digest before sampling. */
static BOOLEAN w04_bind_owner_for(UINT8 *vmcb,W02State *s,UINT64 addr,UINT64 value,unsigned offset,unsigned entryRva)
{
    if (!(offset==0x28 && entryRva==W04BindCode)
#ifdef HV_W04_AFTER_BOUND
        && !(offset==0x30 && entryRva==W04AbaFreeCode) && !(offset==0x38 && entryRva==W04MapEntry)
#endif
        ) return FALSE;
    return (s->stage_marks&W04Installed) && addr==(UINT64)s->w04_bs+offset && w04_map_private(vmcb,s->boot_table,sizeof(EFI_SYSTEM_TABLE)) &&
        w04_map_private(vmcb,s->w04_bs,sizeof(EFI_BOOT_SERVICES)) && value==(UINT64)s->relocated[W02Peims]+entryRva &&
        w04_slot(vmcb,s,addr)==value && w03_dxe_pc(vmcb,s,value) && w04_root_owned(vmcb,value&~4095ull,5);
}
static BOOLEAN w04_bind_owner(UINT8 *vmcb,W02State *s,UINT64 addr,UINT64 value)
{
#ifdef HV_W04_AFTER_BOUND
    if (s->aba.kind==W04AbaFree) return w04_bind_owner_for(vmcb,s,addr,value,0x30,W04AbaFreeCode);
#endif
    return w04_bind_owner_for(vmcb,s,addr,value,0x28,W04BindCode);
}
typedef struct {
    unsigned primary,reload,slot,call,switch_call;
    UINT8 reg,global_modrm,slot_modrm,offset,call_phase;
} W04BindPath;
static const W04BindPath *w04_bind_path(const W02State *s)
{
    static const W04BindPath allocate={W04BindPrimary,W04BindReload,W04BindSlot,W04BindCall,0x33464,10,0x15,0x42,0x28,5};
#ifdef HV_W04_AFTER_BOUND
    static const W04BindPath release={0x334c7,0x334f5,0x334fc,W04AbaFreeCall,0x334f0,8,0x05,0x40,0x30,3};
    if (s->aba.kind==W04AbaFree) return &release;
#else
    (void)s;
#endif
    return &allocate;
}
static const char *w04_bind_before(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,W02Insn d,const UINT8 *p,UINT64 frame,UINT64 *slot)
{
    W04DxeBinding *b=&s->binding; UINT32 r=pc-s->boot_base;
    if (!b->upper || b->call) return NULL;
    const W04BindPath *path=w04_bind_path(s); BOOLEAN release=path->offset==0x30;
    if (r==path->primary || r==path->reload) {
        if (release && (r==path->primary ? b->global_pc!=0 :
            b->global_pc!=s->boot_base+path->primary || b->global_live || b->next!=pc || b->phase))
            return "W04 BIND RELEASE GLOBAL ORDER";
        b->origin=s->alloc_ea; b->global_live=0;
        if (frame!=b->wrapper || d.n!=7 || d.rex!=0x4c || d.op!=0x8b || d.modrm!=path->global_modrm || !s->alloc_mem ||
            b->origin!=(UINT64)s->boot_base+W04BindGlobal || !w04_map_private(vmcb,b->origin,8) ||
            w03_le64(w02_back(vmcb,b->origin,8))!=s->w04_bs) return "W04 BIND GLOBAL SOURCE";
    } else if (r==path->slot) {
        b->slot=s->alloc_ea;
        if (!b->global_live || b->next!=pc || e->steps!=b->receipt || frame!=b->wrapper || d.n!=4 || d.rex!=0x49 ||
            d.op!=0x8b || d.modrm!=path->slot_modrm || d.disp!=path->offset || !s->alloc_mem || w02_reg(vmcb,g,path->reg)!=b->table ||
            b->slot!=b->table+path->offset || !w04_map_private(vmcb,b->slot,8)) return "W04 BIND SLOT SOURCE";
        b->target=w03_le64(w02_back(vmcb,b->slot,8));
        if (!w04_bind_owner(vmcb,s,b->slot,b->target)) return "W04 BIND SLOT OWNER";
    } else if (b->phase || r==path->call) {
        if (r==path->call) {
            b->at_call=pc; b->actual[0]=g[1]; b->actual[1]=g[2];
            if (!release) { b->actual[2]=w02_reg(vmcb,g,8); b->actual[3]=w02_reg(vmcb,g,9); }
        }
        if (b->next!=pc || b->receipt!=e->steps || frame!=b->wrapper || w02_reg(vmcb,g,path->reg)!=b->table ||
            FIELD(UINT64,Rax)!=b->target || !(release?w04_bind_free_form(b->phase,r,p,d.n):w04_bind_form(b->phase,r,p,d.n)))
            return "W04 BIND SHUFFLE INPUT";
        if (r==path->call) {
            if (release) {
                if (!w04_bind_table_link(b->phase,b->next,pc,b->receipt,e->steps,s->w04_bs,
                    w02_reg(vmcb,g,path->reg),b->slot,0x30,b->target,FIELD(UINT64,Rax))) return "W04 BIND RELEASE LINK";
            } else if (!w04_bind_link(b->phase,b->next,pc,b->receipt,e->steps,s->w04_bs,w02_reg(vmcb,g,path->reg),b->slot,b->target,FIELD(UINT64,Rax)) ||
                !w04_bind_word(vmcb,s,b->args[3],b->wrapper,b->parent) || w03_le64(w02_back(vmcb,b->args[3],8))!=b->initial ||
                w02_reg(vmcb,g,8)!=b->args[2] || w02_reg(vmcb,g,9)!=b->args[3]) return "W04 BIND CALL INPUT";
            if (!w04_bind_owner(vmcb,s,b->slot,b->target) || FIELD(UINT64,Rsp)+0x28!=frame ||
                g[1]!=b->args[0] || g[2]!=b->args[1]) return "W04 BIND CALL INPUT";
            *slot=b->slot; /* only this live receipt can replace the inherited adjacent-load proof */
        }
    } else if (b->global_live && (b->next!=pc || b->receipt!=e->steps || frame!=b->wrapper ||
               r<path->primary+7 || r>path->switch_call || w02_reg(vmcb,g,path->reg)!=b->table)) return "W04 BIND GLOBAL LIFETIME";
    return NULL;
}
static const char *w04_bind_after(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,UINT64 next,UINT64 rsp,UINT64 after,W02Insn d)
{
    W04DxeBinding *b=&s->binding; UINT32 r=pc-s->boot_base;
    if (!b->upper || b->call) return NULL;
    const W04BindPath *path=w04_bind_path(s);
    if (r==path->primary || r==path->reload) {
        if (next!=pc+7 || rsp!=after || !w04_map_private(vmcb,b->origin,8) || w02_reg(vmcb,g,path->reg)!=s->w04_bs ||
            w03_le64(w02_back(vmcb,b->origin,8))!=s->w04_bs) return "W04 BIND GLOBAL RECEIPT";
        b->global_pc=pc; b->table=w02_reg(vmcb,g,path->reg); b->global_live=1;
    } else if (r==path->slot) {
        if (next!=pc+4 || after!=rsp || FIELD(UINT64,Rax)!=b->target) return "W04 BIND SLOT RECEIPT";
        b->global_live=0; b->slot_pc=pc; b->phase=1;
    } else if (b->phase && b->phase<path->call_phase) {
        static const UINT8 regs[]={1,2,8,9};
        unsigned arg=path->call_phase-1-b->phase;
        if (next!=pc+d.n || after!=rsp || FIELD(UINT64,Rax)!=b->target || w02_reg(vmcb,g,path->reg)!=b->table ||
            w02_reg(vmcb,g,regs[arg])!=b->args[arg]) return "W04 BIND MOVE RECEIPT";
        ++b->phase;
    } else if (b->global_live) {
        /* A switch CALL kills the volatile table register even if its numeric value survives.
         * Only the genuine RIP-relative EfiBS reload may establish the next slot receipt. */
        if (r==path->switch_call && d.op==0xe8) {
            b->global_live=0;
            if (path->offset==0x30) b->next=pc+d.n; /* pending reload, not a live register receipt */
            return NULL;
        }
        if (next<=pc || next>(UINT64)s->boot_base+path->slot || after!=rsp || w02_reg(vmcb,g,path->reg)!=b->table)
            return "W04 BIND GLOBAL EDGE";
    } else return NULL;
    b->next=(UINT32)next; b->receipt=e->steps; return NULL;
}
#endif
