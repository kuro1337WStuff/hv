/** @file w04_post_runtime.h Observe the loader building an application entry from its real source. */
#ifndef HV_W04_POST_RUNTIME_H
#define HV_W04_POST_RUNTIME_H
_Static_assert(W04ScratchEnd<=W03_IMAGE_SIZE && offsetof(EFI_LOADED_IMAGE_PROTOCOL,FilePath)==0x20,
               "reviewed image scratch and EFI ABI");
extern void W04SwitchXmm0(UINTN vmcb_pa, UINT64 *g, UINTN host_ext_pa, UINT8 *private_xmm0);

static BOOLEAN w04_post_scratch(UINT8 *vmcb, W02State *s, UINT64 a, UINT32 n)
{
    return w04_post_span(a,n,(UINT64)s->boot_base+W04AppData,W04ScratchEnd-W04AppData) && w04_source_private(vmcb,a,n);
}
/* Read only the fixed private EFI path object; never follow addresses in the MemMap node. */
static BOOLEAN w04_post_source_node(UINT8 *vmcb, W02State *s, UINT64 a)
{
    if (a!=s->w04_registered_path || !w04_source_private(vmcb,a,28)) return FALSE;
    const UINT8 *p=w02_back(vmcb,a,28);
    return (BOOLEAN)w04_post_source(w04_post_u32(p),w04_post_u32(p+4),w03_le64(p+8),w03_le64(p+16),
                           w04_post_u32(p+24),W03FileGpa,W03_FILE_SIZE);
}

static const char *w04_post_call_input(UINT8 *vmcb, UINT64 *g, W02State *s, UINT32 rva, UINT64 rsp)
{
    UINT64 base=s->boot_base;
    switch (rva) {
    case W04PostAppCall: {
        const EFI_LOADED_IMAGE_PROTOCOL *li=w04_source_image(vmcb,s);
        if (s->post_depth || rsp!=s->w04_second_rsp || !li || g[1]!=s->boot_table ||
            g[2]!=base+W04AppData || g[6]!=W04ScratchEnd-W04AppData || !w04_post_source_node(vmcb,s,g[7]))
            return "W04 APP ENTRY INPUT";
        s->post_file=(UINTN)li->FilePath; /* retained for comparison, including null */
        s->post_file_seen=TRUE;
        if (!w04_stack_word(s,rsp+0x20) || w03_le64(w02_back(vmcb,rsp+0x20,8))!=s->post_file)
            return "W04 APP FILE ARGUMENT";
        break;
    }
    case W04PostDevCall:
        if (s->post_depth!=1 || s->post_dev_out || g[2]!=0x11000001 || !w04_post_source_node(vmcb,s,g[1]) ||
            g[6]!=base+W04AppData+0x2c || !w04_post_scratch(vmcb,s,g[6],0x70) ||
            g[7]<0x70 || !w04_post_span(g[6],g[7],base+W04AppData,W04ScratchEnd-W04AppData))
            return "W04 DEVICE OPTION INPUT";
        s->post_dev_out=(UINT32)g[6];
        break;
    case W04PostFileCall:
        if (s->post_depth!=1 || !s->post_dev_return || s->post_dev_status || s->post_file_out ||
            g[1]!=s->post_file || g[2]!=0x12000002 || g[7]<0x1a || !w04_post_scratch(vmcb,s,g[6],0x1a) ||
            !w04_post_span(g[6],g[7],base+W04AppData,W04ScratchEnd-W04AppData))
            return "W04 FILE OPTION INPUT";
        if (!g[1]) return "W04 LOADED FILE PATH NULL";
        if (!w04_source_private(vmcb,g[1],4)) return "W04 FILE PATH MAPPING";
        s->post_file_header=w04_post_u32(w02_back(vmcb,g[1],4));
        s->post_header_seen=TRUE;
        if (s->post_file_header!=0x0004ff7f) return "W04 FILE PATH NOT END";
        s->post_file_out=(UINT32)g[6];
        break;
    }
    return NULL;
}

static const char *w04_post_return(UINT8 *vmcb, W02State *s, UINT32 rva)
{
    const UINT8 *p;
    if (rva==W04PostDevRet && s->post_dev_out && s->post_depth==1) {
        s->post_dev_status=(UINT32)FIELD(UINT64,Rax); s->post_dev_return=TRUE;
        if ((INT32)s->post_dev_status<0) return "W04 DEVICE OPTION ERROR";
        if (!(s->post_reads&1)) return "W04 DEVICE NODE NOT READ";
        if (!w04_post_scratch(vmcb,s,s->post_dev_out,0x70)) return "W04 DEVICE OPTION MAPPING";
        p=w02_back(vmcb,s->post_dev_out,0x70);
        s->post_address=w03_le64(p+0x3c); s->post_length=w03_le64(p+0x44);
        s->post_range_seen=TRUE;
        if (!w04_post_device_option(p,s->post_address,s->post_length,W03FileGpa,W03_FILE_SIZE)) return "W04 DEVICE OPTION VALUE";
    } else if (rva==W04PostFileRet && s->post_file_out && s->post_depth==1) {
        s->post_file_status=(UINT32)FIELD(UINT64,Rax); s->post_file_return=TRUE;
        if ((INT32)s->post_file_status<0) return "W04 FILE OPTION ERROR";
        if (!(s->post_reads&2)) return "W04 FILE END NOT READ";
        if (!w04_post_scratch(vmcb,s,s->post_file_out,0x1a)) return "W04 FILE OPTION MAPPING";
        s->post_empty=(BOOLEAN)w04_post_empty_option(w02_back(vmcb,s->post_file_out,0x1a));
        if (!s->post_empty) return "W04 FILE OPTION VALUE";
    } else if (!s->post_depth) {
        if (rva!=W04PostAppRet || FIELD(UINT64,Rsp)!=s->w04_second_rsp) return "W04 APP RETURN EDGE";
        s->post_app_return=TRUE;
#ifdef HV_W04_APP_HANDOFF
        if (s->post_empty && s->post_reads==3 && s->post_dev_return && s->post_file_return &&
            !s->post_dev_status && !s->post_file_status) {
            /* Reattach to the outer frame actually pushed by EfiEntry before W04's first service. */
            UINT32 sp=s->stage_outer, retpc=s->boot_base+W04InputRet;
            if (!sp || !w04_stack_word(s,sp) || !w04_stack_page(vmcb,s) || w03_le64(w02_back(vmcb,sp,8))!=retpc)
                return "W04 OUTER FRAME NOT RETAINED";
            s->post_sp[0]=sp; s->post_ret[0]=retpc; s->post_depth=1;
            s->stage_start=s->w04_steps; s->w04_service=0; /* no new EFI request yet */
            return NULL;
        }
#endif
        return s->post_empty?"W04 APP RETURN EMPTY PATH":"W04 APP RETURNED";
    }
    return NULL;
}

/** Execute one genuine sealed Windows instruction. Fixed entry, bounded LIFO of native CALL frames,
 * no indirect transfer, no data-fault repair. The shared dispatcher checks budgets/ASID/NPT/TF each time. */
static const char *w04_post_step(UINT8 *vmcb, UINT64 *g, W01Evidence *e, W02State *s,
                                 UINT32 pc, const UINT8 *p, UINT32 avail, W02Insn d)
{
    UINT64 rsp=FIELD(UINT64,Rsp), frame=0, stacked=0;
    UINT32 rva=pc-s->boot_base, depth=s->post_depth;
    if (!w04_stack_page(vmcb,s) || !w04_stack_word(s,rsp)) return "W04 APP STACK";
    if (depth) {
        frame=s->post_sp[depth-1]; stacked=w03_le64(w02_back(vmcb,frame,8));
        if (rsp>frame || stacked!=s->post_ret[depth-1]) return "W04 APP SAVED FRAME";
    } else if (rsp!=s->w04_second_rsp || rva<W04AllocFall || rva>W04PostAppCall) return "W04 APP LINEAR INPUT";
    unsigned vec=w04_post_xmm(rva,p,avail);
    unsigned read_bit=rva==0x31489?1u:rva==0x31b9d?2u:0u;
    if (read_bit && (d.k!=W02Native || d.op!=0x8a || d.modrm!=0x09 || d.n!=2 ||
        g[1]!=(read_bit==1?s->w04_registered_path:s->post_file) ||
        (read_bit==1?!s->post_dev_out:!s->post_file_out))) return "W04 PATH BYTE INPUT";
    BOOLEAN call=d.k==W02Native && d.op==0xe8 && d.n==5;
    BOOLEAN ret=d.k==W02Native && d.op==0xc3 && d.n==1;
    if (d.op==0xff && ((d.modrm>>3)&7)>=2 && ((d.modrm>>3)&7)<=5) return "W04 APP INDIRECT TRANSFER";
    if (call) {
        if (depth>=W04PostDepth || (!depth && rva!=W04PostAppCall) || !w04_stack_word(s,rsp-8)) return "W04 APP CALL DEPTH";
        const char *error=w04_post_call_input(vmcb,g,s,rva,rsp); if (error) return error;
    }
    if (ret && (!frame || rsp!=frame)) return "W04 APP RET FRAME";
    const char *error=NULL;
    if (vec) {
        BOOLEAN device=(rva==0x31af4 || rva==0x31af7);
        UINT32 out=device?s->post_dev_out:s->post_file_out;
        if (!out || depth!=2 || s->post_ret[1]!=s->boot_base+(device?W04PostDevRet:W04PostFileRet) ||
            g[6]!=out || !w04_post_scratch(vmcb,s,out,16) || (vec==4 && !s->post_xmm_ready))
            return "W04 PATH VECTOR INPUT";
        if (!w04_one_page(pc,vec) || (__readcr0()&12) || !(__readcr4()&0x200)) return "W04 PATH VECTOR HOST";
        ++s->ops; w01_prepare_entry(vmcb,e);
        W04SwitchXmm0((UINTN)vmcb,g,(UINTN)w01_page(vmcb,W01ExtHost),s->post_xmm);
        error=w04_retired_exit(vmcb,e,s);
        if (error && FIELD(UINT64,ExitCode)==0x46) return "W04 PATH VECTOR UD";
        if (error && FIELD(UINT64,ExitCode)==0x47) return "W04 PATH VECTOR NM";
    } else {
        /* Immediate BTS is bounded inside its dword (no bit-string indexing). */
        if (d.k==W02Native && d.op==0x0f && d.op2==0xba && ((d.modrm>>3)&7)==5 && d.modrm<0xc0 &&
            !d.op16 && !d.a32 && !d.rep && !(d.rex&8) && p[d.n-1]<32) {
            s->alloc_ea=w02_ea(vmcb,g,d); s->alloc_mem=TRUE;
            if (!w04_post_scratch(vmcb,s,s->alloc_ea,4)) return "W04 APP BIT OPERAND";
        } else error=w04_operands(vmcb,g,d,s,frame);
        if (error) return error;
        if (s->alloc_mem && s->alloc_ea<W02Permanent) return "W04 APP LOW OPERAND";
        error=w04_retire(vmcb,g,e,s);
    }
    if (error) return error;
    UINT64 next=FIELD(UINT64,Rip), after=FIELD(UINT64,Rsp);
    if (!w02_inside(next,s->boot_base+W03_TEXT_RVA,W03_TEXT_LEN) || !w02_identity(vmcb,next,FALSE,TRUE) ||
        !w04_ram_leaf(vmcb,(UINT32)next&~0xfffu,5)) return "W04 APP TEXT ESCAPE";
    if (!w04_stack_page(vmcb,s) || !w04_stack_word(s,after)) return "W04 APP STACK ESCAPE";
    if (read_bit) {
        if (next!=pc+d.n || after!=rsp || (UINT8)g[1]!=(read_bit==1?1:0x7f)) return "W04 PATH BYTE EDGE";
        s->post_reads|=read_bit;
    }
    if (vec) {
        if (next!=pc+vec || after!=rsp) return "W04 PATH VECTOR EDGE";
        s->post_xmm_ready=(BOOLEAN)(vec==3);
    } else if (call) {
        UINT32 target=(UINT32)next-s->boot_base;
        if ((rva==W04PostAppCall && target!=W04PostApp) || (rva==W04PostDevCall && target!=W04PostDev) ||
            (rva==W04PostFileCall && target!=W04PostFile)) return "W04 APP CALL TARGET";
        if (after!=rsp-8 || w03_le64(w02_back(vmcb,after,8))!=(UINT64)pc+d.n) return "W04 APP CALL PUSH";
        s->post_ret[depth]=pc+d.n; s->post_sp[depth]=(UINT32)after; ++s->post_depth;
    } else if (ret) {
        if (!w04_handle_return_edge(frame,s->post_ret[depth-1],rsp,stacked,1,next,after)) return "W04 APP RET EDGE";
        --s->post_depth;
        return w04_post_return(vmcb,s,(UINT32)next-s->boot_base);
    } else if (!depth && next!=pc+d.n) return "W04 APP SETUP EDGE";
    return NULL;
}
#endif
