/** @file w04_guest_cr_runtime.h Complete only the frozen Windows leaf's read-only paging-mode query. */
#ifndef HV_W04_GUEST_CR_RUNTIME_H
#define HV_W04_GUEST_CR_RUNTIME_H
static BOOLEAN w04_query_mode(UINT8 *vmcb)
{
    return !FIELD(UINT8,0x4cb) && !(FIELD(UINT16,Cs)&3) &&
           w04_query_long_mode(FIELD(UINT64,Cr0),FIELD(UINT64,Cr4),FIELD(UINT16,Cs+2),FIELD(UINT64,GuestEfer));
}
static const char *w04_query_cr(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,UINT64 frame,W02Insn d)
{
    unsigned cr,reg,rva=pc-s->boot_base,which=rva==W04PagingCr0?W04ReadCr0:W04ReadCr4;
    W04PagingQuery *q=&s->paging;
    if (!w04_query_site(q,which,rva,frame,FIELD(UINT64,Rsp)) || d.k!=W02Cr || d.op!=0x0f ||
        d.rep || d.op16 || d.a32 || !w04_cr_read_form(d.op2,d.rex,d.modrm,d.n,&cr,&reg) ||
        reg!=0 || cr!=(which==W04ReadCr0?0u:4u) || FIELD(UINT32,0)!=0xffffffffu || !w04_query_mode(vmcb) ||
        !w04_stage_text(vmcb,s,(UINT64)pc+d.n)) return "W04 PAGING CR INPUT";
    UINTN off=cr==0?Cr0:Cr4;
    UINT64 value=FIELD(UINT64,off), dst=w02_reg(vmcb,g,reg);
    ++s->ops; w01_enter(vmcb,g,e); /* mandatory intercept, not execution of MOV CR on the host */
    UINT64 nrip=FIELD(UINT64,NextRip);
    if (!w04_cr_read_receipt(cr,reg,d.n,FIELD(UINT8,0x4cb),FIELD(UINT32,0),q->assists,pc,FIELD(UINT64,Rip),
                             nrip,FIELD(UINT64,ExitCode),FIELD(UINT64,Info1)) || !w04_query_mode(vmcb) ||
        FIELD(UINT64,off)!=value || w02_reg(vmcb,g,reg)!=dst || FIELD(UINT64,Rsp)!=frame) return "W04 PAGING CR EXIT";
    /* Only MOV FROM an admitted VMCB field can reach the W02 model. No CR write or host CR intrinsic. */
    const char *error=w02_soft_step(vmcb,g,s,d); if (error) return error;
    if (w02_reg(vmcb,g,reg)!=value || FIELD(UINT64,Rip)!=nrip) return "W04 PAGING CR RESULT";
    w04_query_sample(q,which,(UINT32)frame,(UINT32)nrip,value);
    s->w04_target=(UINT32)nrip; ++s->w04_steps; return NULL;
}
/** Called only after the stage's verified MSR read trap, with unchanged ECX and owned intercept map. */
static const char *w04_query_efer(UINT8 *vmcb,UINT64 *g,W02State *s,UINT32 pc,W02Insn d)
{
    UINT32 frame=s->post_depth?s->post_sp[s->post_depth-1]:0;
    UINT64 nrip=FIELD(UINT64,NextRip), backing=FIELD(UINT64,GuestEfer);
    if (!w04_query_site(&s->paging,W04ReadEfer,pc-s->boot_base,frame,FIELD(UINT64,Rsp)) ||
        d.k!=W02Msr || d.op!=0x0f || d.op2!=0x32 || d.n!=2 ||
        !w04_query_efer_read((UINT32)g[1],FIELD(UINT8,0x4cb),pc,FIELD(UINT64,Rip),nrip,FIELD(UINT64,ExitCode),FIELD(UINT64,Info1)) ||
        !w04_query_mode(vmcb) || !w04_stage_text(vmcb,s,nrip)) return "W04 PAGING EFER INPUT";
    const char *error=w02_sys(vmcb,g,s,d); if (error) return error;
    UINT64 value=FIELD(UINT64,Rax);
    if (g[2] || value!=(backing&~SVME) || FIELD(UINT64,GuestEfer)!=backing) return "W04 PAGING EFER RESULT";
    FIELD(UINT64,Rip)=nrip; s->w04_target=(UINT32)nrip; ++s->w04_steps;
    w04_query_sample(&s->paging,W04ReadEfer,frame,(UINT32)nrip,value); return NULL;
}
#endif
