#ifndef HV_W04_AFTER_SOURCE_RUNTIME_H
#define HV_W04_AFTER_SOURCE_RUNTIME_H
#include "w04_after_source_edge.h"
_Static_assert((unsigned)W04AfterStart==(unsigned)W04SourceReturn && W04PagesReturn<W03_TEXT_RVA+W03_TEXT_LEN &&
               W04PagesDxe>=W02_DXE_TEXT_RVA && W04PagesDxe<W02_DXE_TEXT_RVA+W02_DXE_TEXT_LEN,
               "allocation witness outside measured code");
_Static_assert(offsetof(EFI_BOOT_SERVICES,AllocatePages)==0x28 && AllocateAddress==2 && EfiLoaderData==2,
               "reviewed x64 UEFI AllocatePages ABI");

/* Repaired DXE template: BootServices RVA 0x17a00, DIR64 at 0x17a28.
 * Require the runtime table digest and that exact executable destination. */
static BOOLEAN w04_pages_slot(UINT8 *vmcb, W02State *s, UINT64 entry)
{
    return w04_slot(vmcb,s,(UINT64)s->w04_bs+offsetof(EFI_BOOT_SERVICES,AllocatePages))==entry &&
           w03_dxe_pc(vmcb,s,entry) && w04_ram_leaf(vmcb,(UINT32)entry&~0xfffu,5);
}
static const char *w04_after_input(UINT8 *vmcb, UINT64 *g, W02State *s, UINT32 pc, W02Insn d)
{
    unsigned step=s->w04_after_steps;
    UINT64 rsp=FIELD(UINT64,Rsp), entry=(UINT64)s->relocated[W02Peims]+W04PagesDxe;
    if (!w04_after_step(step,pc-s->boot_base,d.n) || d.k!=W02Native || d.a32 || d.rep || d.op16 ||
        rsp!=s->w04_second_rsp) return "W04 AFTER SOURCE INPUT";
    /* w04_continue has just checked this exact private writable NX stack
     * page and sealed Windows PC. The two table reads also pass w04_operands.
     * The numerical physical address requested by Windows is never followed. */
    switch (step) {
    case 0: case 1: case 2:
        if (FIELD(UINT64,Rax) || (step==2 && !(FIELD(UINT64,Flags)&0x40))) return "W04 AFTER SOURCE STATUS";
        break;
    case 3:
        if (w02_ea(vmcb,g,d)!=(UINT64)s->boot_table+offsetof(EFI_SYSTEM_TABLE,BootServices)) return "W04 AFTER SOURCE TABLE";
        break;
    case 4: case 6:
        if (!w04_pages_word(rsp,s->boot_rsp,w02_ea(vmcb,g,d))) return "W04 PAGE WORD ADDRESS";
        break;
    case 8:
        if (w02_ea(vmcb,g,d)!=(UINT64)s->w04_bs+offsetof(EFI_BOOT_SERVICES,AllocatePages) ||
            !w04_pages_slot(vmcb,s,entry)) return "W04 PAGE SLOT";
        break;
    case W04AfterSetupSteps:
        if (d.op!=0xff || d.modrm!=0xd0 || FIELD(UINT64,Rax)!=entry || !w04_pages_slot(vmcb,s,entry))
            return "W04 PAGE CALL TARGET";
        if (!w04_pages_word(rsp,s->boot_rsp,g[7]) ||
            !w04_pages_args(rsp,s->boot_rsp,g[1],g[2],g[6],g[7],w03_le64(w02_back(vmcb,g[7],8))))
            return "W04 PAGE CALL ARGUMENTS";
        if (!w04_stack_word(s,rsp-8) || !w04_one_page(rsp-8,40)) return "W04 PAGE CALL STACK";
        break;
    }
    return NULL;
}
static const char *w04_after_retired(UINT8 *vmcb, UINT64 *g, W02State *s, UINT32 pc, UINT32 next)
{
    unsigned step=s->w04_after_steps;
    UINT64 rsp=FIELD(UINT64,Rsp), pre=s->w04_second_rsp, rax=FIELD(UINT64,Rax);
    UINT64 entry=(UINT64)s->relocated[W02Peims]+W04PagesDxe;
    if (step==W04AfterSetupSteps) {
        if (rsp!=pre-8 || !w04_stack_word(s,rsp) || !w04_stack_page(vmcb,s)) return "W04 PAGE FRAME STACK";
        s->w04_pages_push=w03_le64(w02_back(vmcb,rsp,8));
        if (!w04_pages_frame(entry,next,pre,rsp,(UINT64)s->boot_base+W04PagesReturn,s->w04_pages_push) ||
            !w03_dxe_pc(vmcb,s,next) || !w04_ram_leaf(vmcb,next&~0xfffu,5)) return "W04 PAGE CALL EDGE";
        ++s->w04_after_steps;
        s->w04_service=offsetof(EFI_BOOT_SERVICES,AllocatePages);
#ifdef HV_W04_ALLOCATE_RETURN
        return NULL; /* Caller may now arm only this authenticated invocation. */
#else
        return "W04 ALLOCATE PAGES CALL"; /* No instruction in the allocator has been run. */
#endif
    }
    if (!w02_inside(next,s->boot_base+W03_TEXT_RVA,W03_TEXT_LEN) || !w02_identity(vmcb,next,FALSE,TRUE) ||
        !w04_ram_leaf(vmcb,next&~0xfffu,5) ||
        !w04_after_edge(step,pc-s->boot_base,next-s->boot_base,pre,rsp,rax,FIELD(UINT64,Flags)))
        return "W04 AFTER SOURCE EDGE";
    switch (step) {
    case 3: if (rax!=s->w04_bs) return "W04 PAGE TABLE RELOAD"; break;
    case 4: if (!w04_pages_word(pre,s->boot_rsp,g[7])) return "W04 PAGE WORD POINTER"; break;
    case 5: if (g[2]!=EfiLoaderData) return "W04 PAGE MEMORY TYPE"; break;
    case 6:
        if (!w04_stack_page(vmcb,s)) return "W04 PAGE WORD MAPPING";
        s->w04_pages_input=w03_le64(w02_back(vmcb,pre+W04PagesWord,8));
        if (s->w04_pages_input!=W04PagesAddress) return "W04 PAGE WORD VALUE";
        break;
    case 7: if (g[1]!=AllocateAddress) return "W04 PAGE ALLOC TYPE"; break;
    case 8: if (rax!=entry) return "W04 PAGE ENTRY RELOAD"; break;
    case 9: if (g[6]!=1) return "W04 PAGE COUNT"; break;
    }
    ++s->w04_after_steps;
    return NULL;
}
#endif
