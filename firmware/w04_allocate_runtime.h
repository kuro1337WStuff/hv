/** @file w04_allocate_runtime.h Native, bounded continuation from the already authenticated Windows CALL. */
#ifndef HV_W04_ALLOCATE_RUNTIME_H
#define HV_W04_ALLOCATE_RUNTIME_H
#include "w04_allocate_edge.h"
_Static_assert(W04CopyB<W02_DXE_TEXT_RVA+W02_DXE_TEXT_LEN && W04AllocStore>=W02_DXE_TEXT_RVA &&
               W04AllocTaken<W03_TEXT_RVA+W03_TEXT_LEN,"allocation sites outside measured text");

static const UINT8 w04_preserved[]={3,5,6,7,12,13,14,15}; /* RBX,RBP,RSI,RDI,R12..15; no FP/SIMD admitted */
static void w04_alloc_arm(UINT8 *vmcb, UINT64 *g, W02State *s)
{
    for (unsigned i=0;i<sizeof(w04_preserved);++i) s->alloc_saved[i]=w02_reg(vmcb,g,w04_preserved[i]);
    s->alloc_df=FIELD(UINT64,Flags)&0x400;
    s->alloc_start=s->w04_steps; /* Nonzero: the real caller has already retired its CALL. Set once. */
}

/* Only this firmware's descriptor copy helper requires repeated string ops. Both ranges must be
 * writable NX private permanent memory outside the Windows image and its original stack page.
 * Native VMRUN does the copy; L1 never reads/writes either buffer or handles a fault. */
static BOOLEAN w04_alloc_buffer(UINT8 *vmcb, const W02State *s, UINT64 ptr, UINT64 count, unsigned width, int back)
{
    if (!count) return TRUE;
    unsigned long long lo;
    if (!w04_alloc_copy_range(ptr,count,width,back,&lo) || !w04_source_private(vmcb,lo,(UINTN)(count*width))) return FALSE;
    UINT64 end=lo+count*width, stack=s->boot_rsp&~0xfffull;
    return (end<=stack || lo>=stack+W01Page) && (end<=s->boot_base || lo>=(UINT64)s->boot_base+W03_IMAGE_SIZE);
}

/** One instruction of the fixed service or the bounded linear Windows continuation. The caller
 * checks the global entry/time/step budgets, instruction extent, sealed RX leaf, identity and
 * TF/intercept state before every dispatch. No new mapping, register result or synthetic RET. */
static const char *w04_alloc_step(UINT8 *vmcb, UINT64 *g, W01Evidence *e, W02State *s, UINT32 pc, W02Insn d)
{
    UINT64 rsp=FIELD(UINT64,Rsp), pre=s->w04_second_rsp, frame=pre-8, ret=(UINT64)s->boot_base+W04PagesReturn;
    UINT64 word=pre+W04PagesWord, dxe=s->relocated[W02Peims];
    BOOLEAN caller=s->alloc_returned, store=!caller && pc==dxe+W04AllocStore;
    unsigned rva=pc-s->boot_base, width=0;
    UINT64 count=0,src=0,dst=0,stored=0,stacked=0;
    int back=(FIELD(UINT64,Flags)&0x400)!=0;
    if (!w04_stack_page(vmcb,s) || !w04_stack_word(s,rsp) || !w04_stack_word(s,frame) ||
        !w04_pages_word(pre,s->boot_rsp,word)) return "W04 ALLOC STACK PAGE";
    if (caller) {
        if (rsp!=pre || rva<W04PagesReturn || rva>W04AllocJb) return "W04 ALLOC CALLER EXTENT";
        if (rva==W04AllocCmp && !(d.op==0x3b && d.rex==0x48 && d.modrm==0xd1 && d.n==3))
            return "W04 ALLOC CMP INPUT";
        if (rva==W04AllocJb && (!s->alloc_compared || d.op!=0x0f || d.op2!=0x82 || d.n!=6))
            return "W04 ALLOC JB INPUT";
    } else {
        stacked=w03_le64(w02_back(vmcb,frame,8));
        if (rsp>frame || stacked!=ret || stacked!=s->w04_pages_push) return "W04 ALLOC SAVED FRAME";
        if (store) {
            if (d.k!=W02Native || d.rex!=0x48 || d.op!=0x89 || d.modrm!=0x18 || d.n!=3 ||
                w02_ea(vmcb,g,d)!=word) return "W04 ALLOC STORE ADDRESS";
            stored=g[0]; /* source RBX before the original guest MOV [RAX],RBX */
        }
        if (d.k==W02String) {
            if (d.a32 || d.op16 || d.rep!=0xf3) return "W04 ALLOC STRING FORM";
            if (pc==dxe+W04CopyQ && d.op==0xa5 && d.rex==0x48 && d.n==3) width=8;
            else if (pc==dxe+W04CopyB && d.op==0xa4 && !d.rex && d.n==2) width=1;
            else return "W04 ALLOC STRING SITE";
            count=g[1]; src=g[4]; dst=g[5];
            if (!w04_alloc_buffer(vmcb,s,src,count,width,back)) return "W04 ALLOC COPY SOURCE";
            if (!w04_alloc_buffer(vmcb,s,dst,count,width,back)) return "W04 ALLOC COPY DEST";
        }
    }
    if (!width) {
        const char *stop=w04_operands(vmcb,g,d,s,caller?0:frame);
        if (stop) return stop;
    }
    const char *stop=w04_retire(vmcb,g,e,s);
    if (stop) return stop;
    UINT64 next=FIELD(UINT64,Rip), after=FIELD(UINT64,Rsp);
    if (!w04_stack_page(vmcb,s)) return "W04 ALLOC STACK MAPPING";
    if (caller) {
        if (after!=pre || !w02_inside(next,s->boot_base+W03_TEXT_RVA,W03_TEXT_LEN) ||
            !w02_identity(vmcb,next,FALSE,TRUE) || !w04_ram_leaf(vmcb,(UINT32)next&~0xfffu,5)) return "W04 ALLOC CALLER EDGE";
        if (rva==W04AllocJb) {
            if (!w04_alloc_decision(rva,next-s->boot_base,g[2],g[1],FIELD(UINT64,Flags))) return "W04 ALLOC JB EDGE";
#ifdef HV_W04_POST_ALLOCATE
            if (w04_post_arm(s->alloc_status,s->alloc_stored,s->alloc_output,next-s->boot_base)) {
                s->post_start=s->w04_steps; return NULL; /* Same invocation, no budget reset or NPT change. */
            }
#endif
            return next-s->boot_base==W04AllocTaken?"W04 ALLOC CALLER TAKEN":"W04 ALLOC CALLER FALLTHROUGH";
        }
        if (next!=(UINT64)pc+d.n || next>(UINT64)s->boot_base+W04AllocJb) return "W04 ALLOC CALLER LINEAR";
        if (rva==W04AllocCmp) s->alloc_compared=TRUE;
        return NULL;
    }
    if (width && !w04_alloc_copy_edge(pc,d.n,next,count,g[1],width,back,src,dst,g[4],g[5])) return "W04 ALLOC COPY EDGE";
    if (store) {
        if (next!=pc+3u || after!=rsp || w03_le64(w02_back(vmcb,word,8))!=stored) return "W04 ALLOC STORE EDGE";
        s->alloc_stored=TRUE; s->alloc_written=stored;
    }
    if (next==ret) {
        if (!w04_handle_return_edge(frame,ret,rsp,stacked,d.n==1 && d.op==0xc3,next,after) ||
            !w02_identity(vmcb,next,FALSE,TRUE) || !w04_ram_leaf(vmcb,(UINT32)next&~0xfffu,5)) return "W04 ALLOC RET EDGE";
        if ((FIELD(UINT64,Flags)&0x400)!=s->alloc_df) return "W04 ALLOC RETURN DF";
        for (unsigned i=0;i<sizeof(w04_preserved);++i)
            if (w02_reg(vmcb,g,w04_preserved[i])!=s->alloc_saved[i]) return "W04 ALLOC RETURN GPR";
        s->alloc_returned=TRUE; s->alloc_rsp=after; s->alloc_status=FIELD(UINT64,Rax);
        s->alloc_output=w03_le64(w02_back(vmcb,word,8));
        if (!w04_alloc_output(s->alloc_status,s->alloc_stored,s->alloc_written,s->alloc_output,s->w04_pages_input))
            return "W04 ALLOC OUTPUT MISMATCH";
        return NULL;
    }
    if (!w02_inside(next,(UINT32)dxe+w02_dxe.rva,w02_dxe.len)) return "W04 ALLOC DXE ESCAPE";
    if (after>frame || !w04_stack_word(s,after)) return "W04 ALLOC STACK ESCAPE";
    return NULL;
}
#endif
