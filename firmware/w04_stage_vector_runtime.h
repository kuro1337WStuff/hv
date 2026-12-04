/** Native, single-instruction vector retirement inside the W04 TF/budget loop. */
#ifndef HV_W04_STAGE_VECTOR_RUNTIME_H
#define HV_W04_STAGE_VECTOR_RUNTIME_H
#include "w04_stage_vector.h"
extern void W04SwitchStageVectors(UINTN vmcb_pa, UINT64 *g, UINTN host_ext_pa, UINT8 lanes[5][16]);

static BOOLEAN w04_vec_memory(UINT8 *vmcb, const W02State *s, UINT64 a, unsigned aligned, BOOLEAN store)
{
    if (!w04_vec_extent(a,aligned,W02Permanent,s->boot_base,W03_IMAGE_SIZE,s->boot_rsp) ||
        !w02_ram(a,16)) return FALSE;
    if ((a>>12)==(s->boot_rsp>>12)) return w04_stack_page(vmcb,s);
    for (UINT64 q=a&~0xfffull;q<a+16;q+=W01Page) {
        /* Only private identity RAM. Never make a leaf writable; in particular
         * the sealed executable pages are readable operands but never destinations. */
        if (!w02_identity(vmcb,q,store,FALSE) ||
            !(w04_ram_leaf(vmcb,(UINT32)q,W01_NX|7) ||
              (!store && (w04_ram_leaf(vmcb,(UINT32)q,W01_NX|5) || w04_ram_leaf(vmcb,(UINT32)q,5)))))
            return FALSE;
    }
    return TRUE;
}

static const char *w04_stage_vector(UINT8 *vmcb, UINT64 *g, W01Evidence *e, W02State *s,
                                    UINT32 pc, const UINT8 *p, UINT32 avail, BOOLEAN *handled)
{
    W04VecInsn d;
    enum W04VecOp op=w04_vec_decode(p,avail,&d);
    *handled=(BOOLEAN)(op!=W04VecOther);
    if (!*handled) return NULL;
    if (op==W04VecReject) return "W04 STAGE VECTOR FORM";
    UINT32 text=s->boot_base+W03_TEXT_RVA;
    if (FIELD(UINT64,Rip)!=pc || !w04_post_span(pc,d.n,text,W03_TEXT_LEN) || !w04_one_page(pc,d.n) ||
        !w02_ram(pc,d.n) || w02_back(vmcb,pc,d.n)!=p || !w02_identity(vmcb,pc,FALSE,TRUE) ||
        !w04_ram_leaf(vmcb,pc&~0xfffu,5)) return "W04 STAGE VECTOR FETCH";
    if (!w04_vec_ready(&s->stage_vec,&d)) return "W04 STAGE VECTOR SOURCE";
    UINT64 next=(UINT64)pc+d.n;
    if (op!=W04VecRegister) {
        UINT64 a=d.disp;
        if (d.base==W04VecRip) a+=next;
        else if (d.base!=W04VecNoGpr) a+=w02_reg(vmcb,g,d.base);
        if (d.index!=W04VecNoGpr) a+=w02_reg(vmcb,g,d.index)<<d.shift;
        s->alloc_ea=a; s->alloc_mem=TRUE;
        if (!w04_vec_memory(vmcb,s,a,d.aligned,(BOOLEAN)(op==W04VecStore))) return "W04 STAGE VECTOR OPERAND";
    }
    if ((__readcr0()&12) || !(__readcr4()&0x200) || (FIELD(UINT64,Cr0)&12) ||
        !(FIELD(UINT64,Cr4)&0x200)) return "W04 STAGE VECTOR SSE STATE";
    UINT64 rsp=FIELD(UINT64,Rsp), flags=FIELD(UINT64,Flags);
    ++s->ops;
    w01_prepare_entry(vmcb,e);
    W04SwitchStageVectors((UINTN)vmcb,g,(UINTN)w01_page(vmcb,W01ExtHost),s->stage_vec.lane);
    const char *error=w04_retired_exit(vmcb,e,s);
    if (error) return error;
    if (FIELD(UINT64,Rip)!=next || FIELD(UINT64,Rsp)!=rsp || FIELD(UINT64,Flags)!=flags ||
        !w02_inside(next,text,W03_TEXT_LEN) || !w02_identity(vmcb,next,FALSE,TRUE) ||
        !w04_ram_leaf(vmcb,(UINT32)next&~0xfffu,5)) return "W04 STAGE VECTOR EDGE";
    s->stage_vec.ready|=d.defines;
    return NULL;
}
#endif
