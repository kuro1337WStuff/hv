/** @file w04_guest_dt_runtime.h Reuse W02's architectural GDTR/IDTR model after an original guest intercept. */
#ifndef HV_W04_GUEST_DT_RUNTIME_H
#define HV_W04_GUEST_DT_RUNTIME_H
static BOOLEAN w04_dt_private(UINT8 *vmcb,UINT64 a,UINTN n)
{
    if (!w02_ram(a,n)) return FALSE;
    for (UINT64 page=a&~4095ull;page<a+n;page+=W01Page) {
        if (!w02_identity(vmcb,page,FALSE,FALSE) || (!w04_root_owned(vmcb,page,W01_NX|7) &&
            !w04_root_owned(vmcb,page,W01_NX|5))) return FALSE;
    }
    return TRUE;
}
#ifdef HV_W04_FIRMWARE_GDT
#include "w04_firmware_gdt.h"
_Static_assert((UINT64)W01_FLASH_GPA+W01VarsBytes==W01_CODE_GPA &&
               (UINT64)W01_CODE_GPA+W01CodeBytes==0x100000000ull,"pinned split flash extent");
/** Prove a read through the live guest root and the fixed split-flash NPT for each page. The
 * early CODE hash and VTF page pin cover these reservation bytes. This predicate changes no mapping. */
static const char *w04_dt_firmware(UINT8 *vmcb,const W01Evidence *e,W02State *s,unsigned which)
{
    W04GuestDt *t=&s->dt;
    UINT64 base=t->base[which]; unsigned limit=t->limit[which];
    if (!w04_fw_gdt_matches(which,base,limit,e->vtf_gdt,e->vtf_gdt_limit,s->stage_ctx.gdt,s->stage_ctx.gdlim))
        return "W04 DT NOT VTF GDT";
    if (!w04_fw_gdt_span(base,limit,W01_CODE_GPA,W01CodeBytes)) return "W04 GDT CODE RANGE";
    for (UINT64 q=base&~4095ull;q<=base+limit;q+=W01Page) {
        UINTN k=(UINTN)((q-W01_FLASH_GPA)/W01Page), pt=k/512;
        if (!w04_fw_gdt_npt(w01_table(vmcb,Pml4)[0],w01_table(vmcb,W01Pdpt)[3],w01_table(vmcb,W01PdFlash)[510+pt],
                *w01_code_leaf(vmcb,(UINT32)q),(UINTN)w01_page(vmcb,W01Pdpt),(UINTN)w01_page(vmcb,W01PdFlash),
                (UINTN)w01_page(vmcb,W01PtFlash+pt),(UINTN)w01_page(vmcb,W01Flash+k))) return "W04 GDT FLASH NPT";
        /* Follow only guest RAM tables with their independently verified, private NPT backing.
         * No execute or write request: this is a read of the guest's table. */
        t->firmware_walk_error=w04_root_walk(&s->root,FIELD(UINT64,Cr3),(UINT32)q,s->boot_rsp&~4095u,0,0,
                                            (FIELD(UINT64,GuestEfer)&0x800)!=0,w04_root_word,vmcb);
        if (t->firmware_walk_error) return "W04 GDT GUEST WALK";
    }
    t->firmware_gdt=1;
    return NULL;
}
#endif
static BOOLEAN w04_dt_live(UINT8 *vmcb,const W04GuestDt *t,unsigned which)
{
    UINTN off=which?0x480:0x460;
    return FIELD(UINT64,off+8)==t->base[which] && FIELD(UINT32,off+4)==t->limit[which];
}
static const char *w04_dt_step(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,UINT64 frame,
                               UINT64 caller,const UINT8 *p,UINT32 avail,W02Insn d)
{
    W04GuestDt *t=&s->dt; UINT32 rva=pc-s->boot_base;
    if (s->root.returned!=s->boot_base+0x10dc51 || s->root.old!=s->root.requested || FIELD(UINT64,Cr3)!=s->root.requested ||
        !w04_root_guard(vmcb) || s->stage_ctx.receipts!=4 || !frame || FIELD(UINT64,Rsp)!=frame ||
        caller!=s->boot_base+W04DtCaller || FIELD(UINT64,Rip)!=pc) return "W04 DT CALL FRAME";
    if (rva==W04DtLocal) {
        if (t->loaded!=3 || frame!=t->frame || g[1]!=t->context || !w04_dt_live(vmcb,t,0) || !w04_dt_live(vmcb,t,1) ||
            (FIELD(UINT32,Intercepts)&W04DtWrites)!=W04DtWrites || avail<4 || !w04_one_page(pc,4) ||
            !w04_dt_private(vmcb,t->context+20,2)) return "W04 LDTR CONTEXT";
        t->selector=w04_ctx_u16(w02_back(vmcb,t->context+20,2)); t->local_seen=1;
        /* Keep the original intercept policy. Only the exact null selector can execute: no GDT lookup
         * or arbitrary local descriptor is possible. W01Switch saves/restores LDTR with VMLOAD/VMSAVE. */
        if (!w04_dt_local(p,avail,t->selector,s->stage_ctx.ldt,FIELD(UINT16,0x470)) || (FIELD(UINT32,Intercepts)&W04DtLocalWrite))
            return "W04 LLDT NOT EXECUTED";
        const char *stop=w04_retire(vmcb,g,e,s); if (stop) return stop;
        if (FIELD(UINT64,Rip)!=(UINT64)pc+4 || FIELD(UINT16,0x470) || FIELD(UINT64,Rsp)!=frame ||
            !w04_dt_live(vmcb,t,0) || !w04_dt_live(vmcb,t,1) || !w04_stage_text(vmcb,s,FIELD(UINT64,Rip)))
            return "W04 NULL LDTR EDGE";
        t->survived|=2; t->local_after=pc+4; return NULL;
    }
    unsigned which=rva==W04DtEntry?0:1, bit=1u<<which;
    if (!w04_dt_form(which,p,avail) || !w04_one_page(pc,3+which) || d.k!=W02Desc || d.n!=3+which ||
        ((d.modrm>>3)&7u)!=2+which || t->loaded!=bit-1 || !w04_dt_context(s->root.origin,g[1],w02_ea(vmcb,g,d),which) ||
        (which && (t->context!=g[1] || frame!=t->frame || !w04_dt_live(vmcb,t,0)))) return "W04 DT OPERAND FORM";
    if (!which) {
        t->context=g[1]; t->frame=(UINT32)frame;
        FIELD(UINT32,Intercepts)|=W04DtWrites; /* tighten only after reaching this original guest routine */
    }
    if ((FIELD(UINT32,Intercepts)&W04DtWrites)!=W04DtWrites) return "W04 DT INTERCEPT GUARD";
    UINTN off=which?0x480:0x460; UINT64 old_base=FIELD(UINT64,off+8); UINT32 old_limit=FIELD(UINT32,off+4);
    ++s->ops; w01_enter(vmcb,g,e);
    UINT64 nrip=FIELD(UINT64,NextRip);
    if (!w04_dt_receipt(which,FIELD(UINT8,0x4cb),FIELD(UINT32,Intercepts),pc,FIELD(UINT64,Rip),nrip,FIELD(UINT64,ExitCode)) ||
        !w04_root_guard(vmcb) || FIELD(UINT64,Rsp)!=frame || g[1]!=t->context || FIELD(UINT64,Cr3)!=s->root.requested ||
        FIELD(UINT64,off+8)!=old_base || FIELD(UINT32,off+4)!=old_limit || (which && !w04_dt_live(vmcb,t,0))) return "W04 DT EXIT";
    t->trapped|=bit; t->nrip[which]=(UINT32)nrip;
    if (which) t->survived|=1; /* the next genuine intercept observed the accepted GDTR */
    UINT64 ea=t->context+10*which;
    if (!w04_dt_private(vmcb,ea,10)) return "W04 DT SOURCE RANGE";
    const UINT8 *bytes=w02_back(vmcb,ea,10);
    t->limit[which]=w04_ctx_u16(bytes); t->base[which]=w04_ctx_u64(bytes+2); t->sampled|=bit;
#ifdef HV_W04_FIRMWARE_GDT
    if (!w02_ram(t->base[which],(UINTN)t->limit[which]+1)) {
        const char *error=w04_dt_firmware(vmcb,e,s,which); if (error) return error;
    } else
#endif
    if (!w04_dt_extent(t->base[which],t->limit[which],W02RamBytes) ||
        !w04_dt_private(vmcb,t->base[which],(UINTN)t->limit[which]+1)) return "W04 DT TABLE RANGE";
    if (!w04_ctx_desc(bytes,which?s->stage_ctx.idlim:s->stage_ctx.gdlim,which?s->stage_ctx.idt:s->stage_ctx.gdt))
        return "W04 DT CONTEXT CHANGED"; /* scoped to this captured guest firmware context */
    const char *stop=w02_soft_step(vmcb,g,s,d); if (stop) return stop;
    if (!w04_dt_live(vmcb,t,which) || FIELD(UINT64,Rip)!=nrip || !w04_stage_text(vmcb,s,nrip)) return "W04 DT RESULT";
    t->loaded|=bit; ++s->w04_steps; s->w04_target=(UINT32)nrip; return NULL;
}
#endif
