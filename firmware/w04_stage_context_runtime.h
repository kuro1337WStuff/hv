#ifndef HV_W04_STAGE_CONTEXT_RUNTIME_H
#define HV_W04_STAGE_CONTEXT_RUNTIME_H
#include "w04_stage_context.h"
_Static_assert(W04CtxSize<=W04ScratchEnd-W04Scratch,"fixed parameter extent");

static const char *w04_stage_context(UINT8 *vmcb,UINT64 *g,W01Evidence *e,W02State *s,UINT32 pc,
                                     const UINT8 *p,UINT32 avail,W02Insn d,BOOLEAN *handled)
{
    unsigned site=w04_ctx_site(pc-s->boot_base);
    *handled=site!=0;
    if (!site) return NULL;
    W04StageContext *c=&s->stage_ctx;
    unsigned n=w04_ctx_decode(site,p,avail);
    UINT64 scratch=(UINT64)s->boot_base+W04Scratch;
    if (!n || !w04_one_page(pc,n) || FIELD(UINT64,Rip)!=pc || c->receipts!=site-1 ||
        FIELD(UINT32,0)!=0xffffffffu || !(FIELD(UINT64,Flags)&0x100)) return "W04 CONTEXT SITE";
    if (site==1) {
        UINT64 root=FIELD(UINT64,Cr3);
        if (d.k!=W02Cr || d.n!=3 || d.op2!=0x20 || d.modrm!=0xd9 || d.rex ||
            g[0]!=scratch+W04CtxEfi || (root&4095) || !w02_ram(root,W01Page) ||
            !w02_identity(vmcb,pc,FALSE,TRUE)) return "W04 CONTEXT CR3 INPUT";
        ++s->ops; w01_enter(vmcb,g,e);
        if (!w04_ctx_receipt(FIELD(UINT64,ExitCode),FIELD(UINT64,Rip),pc,FIELD(UINT32,0)) ||
            FIELD(UINT64,Cr3)!=root || !(FIELD(UINT64,Flags)&0x100)) return "W04 CONTEXT CR3 EXIT";
        const char *error=w02_soft_step(vmcb,g,s,d);
        if (error) return error;
        if (g[1]!=root || FIELD(UINT64,Rip)!=(UINT64)pc+n) return "W04 CONTEXT CR3 RESULT";
        c->cr3=root; ++s->w04_steps; s->w04_target=pc+n; /* modeled read; not a TF retirement */
    } else {
        /* SLDT uses our fixed four-byte decoder: the general W02 decoder intentionally rejects 0f 00. */
        unsigned off=(site-2)*10, width=site==4?2:10;
        if (g[1]!=scratch+W04CtxArch || !w04_ctx_range(scratch,g[1]+off,width) ||
            !w04_source_private(vmcb,g[1]+off,width)) return "W04 CONTEXT DESTINATION";
        UINT64 dst=g[1]+off, base=0;
        UINT32 limit=0;
        UINT16 ldt=FIELD(UINT16,0x470);
        if (site!=4) {
            unsigned seg=site==2?0x460:0x480;
            base=FIELD(UINT64,seg+8); limit=FIELD(UINT32,seg+4);
        }
        const char *error=w04_retire(vmcb,g,e,s);
        if (error) return error;
        if (FIELD(UINT64,Rip)!=(UINT64)pc+n || !w04_source_private(vmcb,dst,width)) return "W04 CONTEXT EDGE";
        const UINT8 *bytes=w02_back(vmcb,dst,width);
        if (site==4) {
            if (w04_ctx_u16(bytes)!=ldt || FIELD(UINT16,0x470)!=ldt) return "W04 CONTEXT LDTR";
            c->ldt=ldt;
            static const unsigned selectors[]={0x410,0x430,0x400,0x440,0x450,0x420};
            for (unsigned i=0;i<6;++i) c->selectors[i]=FIELD(UINT16,selectors[i]);
        } else {
            if (!w04_ctx_desc(bytes,limit,base)) return "W04 CONTEXT TABLE";
            if (site==2) { c->gdlim=(UINT16)limit; c->gdt=base; }
            else { c->idlim=(UINT16)limit; c->idt=base; }
        }
    }
    ++c->receipts;
    return NULL;
}
static BOOLEAN w04_stage_parameters(UINT8 *vmcb,W02State *s,UINT64 addr)
{
    UINT64 scratch=(UINT64)s->boot_base+W04Scratch;
    W04StageContext *c=&s->stage_ctx;
    if (addr!=scratch || !w04_ctx_range(scratch,addr,W04CtxSize) || !w04_source_private(vmcb,addr,W04CtxSize) ||
        !s->post_app_return || !s->post_empty || !s->post_range_seen || s->post_dev_out!=addr+W04CtxDev ||
        s->post_file_out!=addr+W04CtxFile || FIELD(UINT64,Cr3)!=c->cr3 ||
        !w04_ctx_block(w02_back(vmcb,addr,W04CtxSize),W04CtxSize,c,s->boot_base,W03_IMAGE_SIZE,
                       s->boot_handle,s->boot_table,W03FileGpa,W03_FILE_SIZE)) return FALSE;
    c->parameters=(UINT32)addr;
    return TRUE;
}
#endif
