/** @file w04_guest_cr3_runtime.h A prospective guest-root walk never installs the candidate just to inspect it. */
#ifndef HV_W04_GUEST_CR3_RUNTIME_H
#define HV_W04_GUEST_CR3_RUNTIME_H
/** Verify all three fixed NPT ancestors and the 4 KiB leaf, including its exact reservation backing.
 * No guest address is used as a supervisor pointer or index before the assigned-RAM extent check. */
static BOOLEAN w04_root_owned(UINT8 *vmcb,UINT64 page,UINT64 perm)
{
    if ((page&4095) || !w02_ram(page,W01Page)) return FALSE;
    UINTN pt=(UINTN)(page>>21);
    return w04_root_link(w01_table(vmcb,Pml4)[0],(UINTN)w01_page(vmcb,W01Pdpt),7) &&
        w04_root_link(w01_table(vmcb,W01Pdpt)[0],(UINTN)w01_page(vmcb,W01PdRam),7) &&
        w04_root_link(w01_table(vmcb,W01PdRam)[pt],(UINTN)w01_page(vmcb,W02PtRam+pt),7) &&
        w04_root_link(*w02_leaf(vmcb,page),(UINTN)w02_back(vmcb,page,W01Page),perm);
}
static int w04_root_word(void *ctx,unsigned long long tab,unsigned index,unsigned long long *entry)
{
    UINT8 *vmcb=(UINT8 *)ctx;
    if (!w04_root_owned(vmcb,tab,W01_NX|7)) return 0;
    *entry=((const UINT64 *)w02_back(vmcb,tab,W01Page))[index]; return 1;
}
static BOOLEAN w04_root_guard(UINT8 *vmcb)
{
    return w04_query_mode(vmcb) && !(FIELD(UINT64,Cr4)&~0x7ffull) && FIELD(UINT32,0)==0xffffffffu &&
           FIELD(UINT64,NpEnable)==1 && FIELD(UINT64,NestedCr3)==(UINTN)w01_page(vmcb,Pml4) &&
           FIELD(UINT32,Asid)==1 && FIELD(UINT8,TlbControl)==1 && !FIELD(UINT32,0xc0);
}
static const char *w04_root_cr3(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,W02Insn d,
                                UINT64 frame,UINT64 caller)
{
    W04RootSwitch *r=&s->root;
    UINT64 value=FIELD(UINT64,Rax), rsp=FIELD(UINT64,Rsp), current=FIELD(UINT64,Cr3);
    if (r->accepted) { s->stage_arg=value; s->stage_arg_seen=TRUE; return "W04 NEXT CR3 REQUEST"; }
    r->requested=value; r->old=current; r->seen=1;
    if (!r->armed || !s->paging.returns || s->paging.first_al || !frame || rsp+0x28!=frame ||
        !w04_stack_word(s,rsp) || !w04_stack_word(s,frame) || !w04_stage_text(vmcb,s,caller) ||
        d.k!=W02Cr || d.n!=3 || d.op!=0x0f || d.op2!=0x22 || d.modrm!=0xd8 || d.rex || d.rep || d.op16 || d.a32 ||
        r->loaded!=value || !w04_source_private(vmcb,r->origin,8) || w03_le64(w02_back(vmcb,r->origin,8))!=value ||
        FIELD(UINT64,Rip)!=pc || !w04_root_guard(vmcb)) return "W04 CR3 INPUT";
    ++s->ops; w01_enter(vmcb,g,e); /* leave all read/write intercepts active; hardware does not write CR3 */
    UINT64 nrip=FIELD(UINT64,NextRip);
    if (FIELD(UINT64,ExitCode)==0x4d && FIELD(UINT64,Rip)==pc && FIELD(UINT64,Cr3)==current)
        return "W04 CR3 GUEST GP";
    if (!w04_root_receipt(pc,FIELD(UINT64,Rip),nrip,FIELD(UINT64,ExitCode),FIELD(UINT64,Info1),s->paging.assists,
                         FIELD(UINT8,0x4cb),FIELD(UINT32,0)) || !w04_root_guard(vmcb) || FIELD(UINT64,Rax)!=value ||
        FIELD(UINT64,Rsp)!=rsp || FIELD(UINT64,Cr3)!=current) return "W04 CR3 EXIT";
    r->trapped=1; r->nrip=(UINT32)nrip; r->armed=0;
    if (value&4095) return "W04 CR3 ROOT FLAGS"; /* this profile has no PCID, PCD or PWT contract */
    if (!w02_ram(value,W01Page)) return "W04 CR3 OUTSIDE RAM";
    if (!w04_root_owned(vmcb,value,W01_NX|7)) return "W04 CR3 ROOT NPT";
    /* ADD RSP,28h; RET; caller. ADD and RET lie on one sealed page. The entire active stack is one
     * independent NX page, distinct from the admitted tables. Validate the actual pushed return PC. */
    if ((nrip>>12)!=((nrip+4)>>12) || !w04_stage_text(vmcb,s,nrip) || !w04_stage_text(vmcb,s,nrip+4) ||
        !w04_root_owned(vmcb,nrip&~4095ull,5) || !w04_root_owned(vmcb,caller&~4095ull,5)) return "W04 CR3 CODE NPT";
    UINT32 stack=(UINT32)frame&~4095u;
    if (!w04_root_owned(vmcb,stack,W01_NX|7)) return "W04 CR3 STACK NPT";
    const unsigned target[]={(UINT32)nrip,(UINT32)frame,(UINT32)caller};
    for (unsigned i=0;i<3;++i) {
        r->fault=w04_root_walk(r,value,target[i],stack,i==1,i!=1,(FIELD(UINT64,GuestEfer)&0x800)!=0,w04_root_word,vmcb);
        if (r->fault) return "W04 CR3 GUEST WALK";
    }
    /* Both same-root reload and genuine switch require a flush. The existing w01_prepare_entry forces
     * full TLB_CONTROL=1 and clears all clean bits before every VMRUN, including the very next one. */
    const char *error=w02_soft_step(vmcb,g,s,d); if (error) return error;
    if (FIELD(UINT64,Cr3)!=value || FIELD(UINT64,Rip)!=nrip || !w04_root_guard(vmcb)) return "W04 CR3 COMMIT";
    r->accepted=1; r->stack=(UINT32)frame; r->caller=(UINT32)caller;
    s->w04_target=(UINT32)nrip; ++s->w04_steps; return NULL;
}
#endif
