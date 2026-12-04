/** @file w04_after_bound_runtime.h Keep allocation/release receipts separate as the original Windows caller advances. */
#ifndef HV_W04_AFTER_BOUND_RUNTIME_H
#define HV_W04_AFTER_BOUND_RUNTIME_H
/* Existing map and allocation executors share ownership checks but are included in opposite order. */
static BOOLEAN w04_aba_map_owner(UINT8 *vmcb,W02State *s,UINT64 address,UINTN bytes);
static void w04_aba_transition(W02State *s,unsigned kind)
{
    W04AfterBound *a=&s->aba; W04DxeBinding *b=&s->binding;
    W04AbaReceipt *old=kind==W04AbaFree?&a->first:&a->release;
    old->base=kind==W04AbaFree?b->output:b->args[0]; old->pages=kind==W04AbaFree?b->args[2]:b->args[1];
    old->word=kind==W04AbaFree?b->args[3]:0; old->status=b->status; old->parent=b->parent; old->wrapper=b->wrapper;
    old->call=b->call; old->returned=b->returned; old->upper_return=b->upper_return; old->branch=b->branch;
    old->branch_to=b->branch_to; old->read_pc=b->read_pc; old->nt_status=b->nt_status; old->slot=b->slot; old->slot_pc=b->slot_pc; old->frame=b->frame;
    a->spent+=b->steps; a->kind=kind; a->nt_test=0; a->nt_call=0;
    __stosb((UINT8 *)b,0,sizeof(*b)); /* Fresh provenance, stack, node registry and return evidence on every authorized call. */
}
/* Called only after a native Windows #DB in the sealed stage. Do not stop merely because a receipt
 * completed: later EFI requests still pass the normal slot, frame and service-specific gates. */
static const char *w04_aba_resume(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 pc,UINT64 next,UINT64 rsp,UINT64 after,W02Insn d)
{
    W04DxeBinding *b=&s->binding; W04AfterBound *a=&s->aba; UINT32 r=pc-s->boot_base; unsigned kind=a->kind;
    if (!b->returned) return NULL;
    if (pc==b->returned && !b->caller_step) {
        if (d.op!=0x0f || d.op2!=0x1f || d.n!=3 || next!=pc+3 || rsp!=after) return "W04 ABA WINDOWS NOP";
        b->caller_step=(UINT32)next;
    } else if (r==(kind==W04AbaFree?0x3350bu:0x33484u) && pc==b->caller_step) {
        if (d.op!=0x8b || d.rex!=0x48 || d.modrm!=0xf8 || next!=pc+3 || g[5]!=b->status) return "W04 ABA STATUS COPY";
        b->win_copy=pc;
    } else if (!a->nt_call && b->win_copy && r==(kind==W04AbaFree?0x3351du:0x33496u)) {
        if (d.op!=0xe8 || d.n!=5 || next!=(UINT64)s->boot_base+0x31e88 || g[1]!=b->status || after+8!=rsp)
            return "W04 ABA STATUS TRANSLATOR CALL";
        a->nt_call=pc;
    } else if (r==(kind==W04AbaInitial?0x9b1e2u:kind==W04AbaFree?0x9b1f8u:0x9b240u) && b->upper_return) {
        if (d.op!=0x85 || d.modrm!=0xc0 || d.n!=2 || (UINT32)FIELD(UINT64,Rax)!=b->nt_status || next!=pc+2) return "W04 ABA STATUS TEST";
        a->nt_test=pc;
    } else if (r==(kind==W04AbaInitial?0x9b1e4u:kind==W04AbaFree?0x9b1fau:0x9b242u) && b->upper_return) {
        if (a->nt_test+2!=pc || !w04_aba_branch(kind,r,d.op,d.op2,d.n,b->nt_status,FIELD(UINT64,Flags),next-s->boot_base)) return "W04 ABA STATUS BRANCH";
        b->branch=pc; b->branch_to=(UINT32)next;
    } else if (pc==b->branch_to && r==(kind==W04AbaInitial?0x9b1eau:kind==W04AbaFree?0x9b205u:0x9b244u)) {
        /* FreePages has no output word. Windows is re-reading the saved numeric base of its prior allocation. */
        UINT64 word=kind==W04AbaFree?a->first.word:b->args[3], value=kind==W04AbaFree?a->first.base:b->output;
        unsigned reg=kind==W04AbaInitial?1:kind==W04AbaFree?0:14;
        if ((kind==W04AbaFree?!a->after_free:!b->is_loader) || d.op!=0x8b || d.rex!=(kind==W04AbaFixed?0x4c:0x48) ||
            d.modrm!=(kind==W04AbaInitial?0x4d:kind==W04AbaFree?0x45:0x75) || d.n!=4 || next!=pc+4 || !s->alloc_mem ||
            s->alloc_ea!=word || w02_reg(vmcb,g,reg)!=value) return "W04 ABA SAVED BASE LOAD";
        b->read_pc=pc;
    }
    if (a->retry && s->map.call==a->retry && s->map.returned && !s->map.active) {
        if (r==0x9b2aa && !a->map_nt_call) {
            if (!s->map.status_read || d.op!=0xe8 || d.n!=5 || next!=(UINT64)s->boot_base+0x31e88 ||
                g[1]!=s->map.status || after+8!=rsp) return "W04 ABA MAP TRANSLATOR CALL";
            a->map_nt_call=pc;
        } else if (r==0x9b311 && !a->map_test) {
            if (!a->nt_map_return || d.op!=0x85 || d.modrm!=0xc0 || d.n!=2 || next!=pc+2 ||
                (UINT32)FIELD(UINT64,Rax)!=a->nt_map_status) return "W04 ABA MAP STATUS TEST";
            a->map_test=pc;
        } else if (r==0x9b313 && !a->result.branch) {
            unsigned neg=a->nt_map_status>>31;
            if (a->map_test+2!=pc || d.op!=15 || d.op2!=0x88 || d.n!=6 || ((FIELD(UINT64,Flags)>>7)&1)!=neg ||
                next!=(UINT64)s->boot_base+(neg?0x9b76bu:0x9b319u)) return "W04 ABA MAP STATUS BRANCH";
            a->result.branch=pc; a->result.successor=(UINT32)next;
        } else if (r==0x9b323 && s->map.valid==31) {
            if (a->result.successor!=(UINT64)s->boot_base+0x9b319 || (s->map.read_mask&9)!=9 || d.op!=0xf7 ||
                d.rex!=0x48 || d.modrm!=0xf1 || d.n!=3 || next!=pc+3 || g[1]!=s->map.value[3] || g[2] ||
                FIELD(UINT64,Rax)!=s->map.desc_count) return "W04 ABA MAP DIVIDE";
            a->divide=pc;
        }
    }
    return NULL;
}
/** RET has also passed the original Windows shadow-stack receipt before reaching this function. */
static const char *w04_aba_win_ret(UINT8 *vmcb,W02State *s,UINT32 r,UINT64 frame,UINT64 next)
{
    W04DxeBinding *b=&s->binding; W04AfterBound *a=&s->aba; BOOLEAN releasing=a->kind==W04AbaFree;
    if (b->returned && a->nt_call && !b->nt_return && next==(UINT64)s->boot_base+(releasing?0x33522u:0x3349bu)) {
        b->nt_return=(UINT32)next; b->nt_status=(UINT32)FIELD(UINT64,Rax);
    }
    if (r==(releasing?0x33531u:0x334b5u) && b->nt_return && !b->upper_return) {
        unsigned upper=a->kind==W04AbaInitial?W04BindUpperRet:releasing?W04AbaFreeUpperRet:W04AbaFixedUpperRet;
        if (frame!=b->wrapper || next!=(UINT64)s->boot_base+upper || (UINT32)FIELD(UINT64,Rax)!=b->nt_status) return "W04 ABA WRAPPER RET";
        b->upper_return=(UINT32)next;
    }
    if (a->map_nt_call && s->map.call==a->retry && s->map.returned && !a->nt_map_return && next==(UINT64)s->boot_base+0x9b2af) {
        a->nt_map_return=(UINT32)next; a->nt_map_status=(UINT32)FIELD(UINT64,Rax);
    }
    return NULL;
}
#endif
