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
/** Actual upper CALL supplies the original arguments. The value in *Memory is sampled, not treated
 * as a requested physical address: UEFI 2.11 §7.2.1 says AllocateAnyPages ignores it on input. */
static const char *w04_bind_upper(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 pc,UINT32 wrapper,UINT32 parent,UINT64 dst)
{
    W04DxeBinding *b=&s->binding; W04BootMap *m=&s->map;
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
static BOOLEAN w04_bind_owner(UINT8 *vmcb,W02State *s,UINT64 addr,UINT64 value)
{
    return (s->stage_marks&W04Installed) && addr==(UINT64)s->w04_bs+0x28 && w04_map_private(vmcb,s->boot_table,sizeof(EFI_SYSTEM_TABLE)) &&
        w04_map_private(vmcb,s->w04_bs,sizeof(EFI_BOOT_SERVICES)) && value==(UINT64)s->relocated[W02Peims]+W04BindCode &&
        w04_slot(vmcb,s,addr)==value && w03_dxe_pc(vmcb,s,value) && w04_root_owned(vmcb,value&~4095ull,5);
}
static const char *w04_bind_before(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,W02Insn d,const UINT8 *p,UINT64 frame,UINT64 *slot)
{
    W04DxeBinding *b=&s->binding; UINT32 r=pc-s->boot_base;
    if (!b->upper || b->call) return NULL;
    if (r==W04BindPrimary || r==W04BindReload) {
        b->origin=s->alloc_ea; b->global_live=0;
        if (frame!=b->wrapper || d.n!=7 || d.rex!=0x4c || d.op!=0x8b || d.modrm!=0x15 || !s->alloc_mem ||
            b->origin!=(UINT64)s->boot_base+W04BindGlobal || !w04_map_private(vmcb,b->origin,8) ||
            w03_le64(w02_back(vmcb,b->origin,8))!=s->w04_bs) return "W04 BIND GLOBAL SOURCE";
    } else if (r==W04BindSlot) {
        b->slot=s->alloc_ea;
        if (!b->global_live || b->next!=pc || e->steps!=b->receipt || frame!=b->wrapper || d.n!=4 || d.rex!=0x49 ||
            d.op!=0x8b || d.modrm!=0x42 || d.disp!=0x28 || !s->alloc_mem || w02_reg(vmcb,g,10)!=b->table ||
            b->slot!=b->table+0x28 || !w04_map_private(vmcb,b->slot,8)) return "W04 BIND SLOT SOURCE";
        b->target=w03_le64(w02_back(vmcb,b->slot,8));
        if (!w04_bind_owner(vmcb,s,b->slot,b->target)) return "W04 BIND SLOT OWNER";
    } else if (b->phase || r==W04BindCall) {
        if (r==W04BindCall) {
            b->at_call=pc; b->actual[0]=g[1]; b->actual[1]=g[2]; b->actual[2]=w02_reg(vmcb,g,8); b->actual[3]=w02_reg(vmcb,g,9);
        }
        if (b->next!=pc || b->receipt!=e->steps || frame!=b->wrapper || w02_reg(vmcb,g,10)!=b->table ||
            FIELD(UINT64,Rax)!=b->target || !w04_bind_form(b->phase,r,p,d.n)) return "W04 BIND SHUFFLE INPUT";
        if (r==W04BindCall) {
            if (!w04_bind_link(b->phase,b->next,pc,b->receipt,e->steps,s->w04_bs,w02_reg(vmcb,g,10),b->slot,b->target,FIELD(UINT64,Rax)) ||
                !w04_bind_owner(vmcb,s,b->slot,b->target) || !w04_bind_word(vmcb,s,b->args[3],b->wrapper,b->parent) ||
                w03_le64(w02_back(vmcb,b->args[3],8))!=b->initial || FIELD(UINT64,Rsp)+0x28!=frame ||
                g[1]!=b->args[0] || g[2]!=b->args[1] || w02_reg(vmcb,g,8)!=b->args[2] || w02_reg(vmcb,g,9)!=b->args[3]) return "W04 BIND CALL INPUT";
            *slot=b->slot; /* only this live receipt can replace the inherited adjacent-load proof */
        }
    } else if (b->global_live && (b->next!=pc || b->receipt!=e->steps || frame!=b->wrapper ||
               r<0x33438 || r>0x33464 || w02_reg(vmcb,g,10)!=b->table)) return "W04 BIND GLOBAL LIFETIME";
    return NULL;
}
static const char *w04_bind_after(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,UINT64 next,UINT64 rsp,UINT64 after,W02Insn d)
{
    W04DxeBinding *b=&s->binding; UINT32 r=pc-s->boot_base;
    if (!b->upper || b->call) return NULL;
    if (r==W04BindPrimary || r==W04BindReload) {
        if (next!=pc+7 || rsp!=after || !w04_map_private(vmcb,b->origin,8) || w02_reg(vmcb,g,10)!=s->w04_bs ||
            w03_le64(w02_back(vmcb,b->origin,8))!=s->w04_bs) return "W04 BIND GLOBAL RECEIPT";
        b->global_pc=pc; b->table=w02_reg(vmcb,g,10); b->global_live=1;
    } else if (r==W04BindSlot) {
        if (next!=pc+4 || after!=rsp || FIELD(UINT64,Rax)!=b->target) return "W04 BIND SLOT RECEIPT";
        b->global_live=0; b->slot_pc=pc; b->phase=1;
    } else if (b->phase && b->phase<5) {
        static const UINT8 regs[]={9,8,2,1};
        if (next!=pc+d.n || after!=rsp || FIELD(UINT64,Rax)!=b->target || w02_reg(vmcb,g,10)!=b->table ||
            w02_reg(vmcb,g,regs[b->phase-1])!=b->args[4-b->phase]) return "W04 BIND MOVE RECEIPT";
        ++b->phase;
    } else if (b->global_live) {
        /* A context-switch CALL kills volatile R10 provenance even if its numeric value survives.
         * This wrapper has a separate RIP-relative EfiBS reload after that genuine return. */
        if (r==0x33464 && d.op==0xe8) { b->global_live=0; return NULL; }
        if (next<=pc || next>(UINT64)s->boot_base+W04BindSlot || after!=rsp || w02_reg(vmcb,g,10)!=b->table)
            return "W04 BIND GLOBAL EDGE";
    } else return NULL;
    b->next=(UINT32)next; b->receipt=e->steps; return NULL;
}
#endif
