/** @file w04_segment_state_runtime.h Audit one genuine guest #DB, before issuing any landing/return receipt. */
#ifndef HV_W04_SEGMENT_STATE_RUNTIME_H
#define HV_W04_SEGMENT_STATE_RUNTIME_H
/* Decompose a failed inherited environment predicate. For reservation addresses the comparison is a
 * boolean identity proof; never store or print host addresses. A new inherited denial stays terminal. */
static void w04_seg_env_detail(UINT8 *vmcb,UINT64 *g,W02State *s,UINT64 frame,UINT64 caller,W04SegState *r)
{
    W04GuestDt *t=&s->dt;
#define W04_CHECK(f,w,v) w04_seg_compare(r,W04S##f,(w),(v))
    W04_CHECK(Flash,1,!!t->firmware_gdt); W04_CHECK(Loaded,3,t->loaded); W04_CHECK(Survived,3,t->survived);
    W04_CHECK(Local,1,!!t->local_after); W04_CHECK(Ldtr,0,FIELD(UINT16,0x470)); W04_CHECK(Frame,t->frame,frame);
    W04_CHECK(Caller,(UINT64)s->boot_base+W04DtCaller,caller); W04_CHECK(Rcx,t->context,g[1]); W04_CHECK(Depth,1,!!s->post_depth);
    W04_CHECK(GdtBase,t->base[0],FIELD(UINT64,0x468)); W04_CHECK(GdtLimit,t->limit[0],FIELD(UINT32,0x464));
    W04_CHECK(IdtBase,t->base[1],FIELD(UINT64,0x488)); W04_CHECK(IdtLimit,t->limit[1],FIELD(UINT32,0x484));
    W04_CHECK(Cpl,0,FIELD(UINT8,0x4cb)); W04_CHECK(CsRpl,0,FIELD(UINT16,Cs)&3);
    W04_CHECK(Cr0,0x80000001u,FIELD(UINT64,Cr0)&0x80000001ull); W04_CHECK(Cr4Mode,0x20,FIELD(UINT64,Cr4)&0x1020);
    W04_CHECK(CsMode,0x200,FIELD(UINT16,Cs+2)&0x600); W04_CHECK(Efer,0x1500,FIELD(UINT64,GuestEfer)&~0x800ull);
    W04_CHECK(Cr4Floor,0,FIELD(UINT64,Cr4)&~0x7ffull); W04_CHECK(CrMask,0xffffffffu,FIELD(UINT32,0));
    W04_CHECK(Npt,1,FIELD(UINT64,NpEnable)); W04_CHECK(NestedRoot,1,FIELD(UINT64,NestedCr3)==(UINTN)w01_page(vmcb,Pml4));
    W04_CHECK(Asid,1,FIELD(UINT32,Asid)); W04_CHECK(Tlb,1,FIELD(UINT8,TlbControl)); W04_CHECK(Clean,0,FIELD(UINT32,0xc0));
    W04_CHECK(Cr3,s->root.requested,FIELD(UINT64,Cr3)); W04_CHECK(CsBase,0,FIELD(UINT64,Cs+8));
    W04_CHECK(Cs,s->stage_ctx.selectors[0],FIELD(UINT16,Cs));
    if (!r->failed) W04_CHECK(Environment,1,0);
}
/** Called only after the existing retirement verifier accepted the hardware exit. Pre-state comes from
 * the same VMCB immediately before entry, not file contents. Do not read a frame through a failed proof. */
static void w04_seg_audit(UINT8 *vmcb,UINT64 *g,W02State *s,UINT64 frame,UINT64 caller,UINT64 rsp,UINTN seg,
                          UINT64 want_ip,UINT64 want_sp,UINT64 next,UINT64 after)
{
    W04SegState *r=&s->dt.state;
    r->failed=0; r->unavailable=0; r->want_ip=want_ip; r->want_sp=want_sp;
    r->post_sel=FIELD(UINT16,seg); r->post_attr=FIELD(UINT16,seg+2); r->post_base=FIELD(UINT64,seg+8); r->post_cpl=FIELD(UINT8,0x4cb);
#ifdef HV_W04_SEGMENT_LIMIT
    r->limits[r->index].after=w04_limit_word(r->post_sel,r->post_attr,FIELD(UINT32,seg+4));
    r->exited|=1u<<r->index; /* accepted fresh #DB, not yet a verified edge */
#endif
    if (!w04_segment_environment(vmcb,g,s,frame,caller)) w04_seg_env_detail(vmcb,g,s,frame,caller,r);
    r->got_ip=next; r->got_sp=after; w04_seg_exit_fields(r);
    UINT32 page=s->boot_rsp&~0xfffu;
    int stack=w04_stack_page(vmcb,s);
    if (!stack) {
        int range=page>=W02Permanent && w02_ram(page,W01Page) && !w02_inside(page,s->boot_base,W03_IMAGE_SIZE);
        W04_CHECK(StackRange,1,range);
        if (range) { W04_CHECK(StackIdentity,1,w02_identity(vmcb,page,TRUE,FALSE)); W04_CHECK(StackNpt,1,w04_ram_leaf(vmcb,page,W01_NX|7)); }
        else r->unavailable|=(1ull<<W04SStackIdentity)|(1ull<<W04SStackNpt);
    }
    int text=w04_stage_text(vmcb,s,next);
    if (!text) {
        int range=w02_inside(next,s->boot_base+W03_TEXT_RVA,W03_TEXT_LEN) && next<=0xffffffffu && w02_ram(next,1);
        W04_CHECK(TextRange,1,range);
        if (range) { W04_CHECK(TextIdentity,1,w02_identity(vmcb,next,FALSE,TRUE)); W04_CHECK(TextNpt,1,w04_ram_leaf(vmcb,(UINT32)next&~0xfffu,5)); }
        else r->unavailable|=(1ull<<W04STextIdentity)|(1ull<<W04STextNpt);
    }
    /* A failed inherited aggregate always denies, even if its implementation gains a requirement. */
    if ((!stack && !(r->failed&(7ull<<W04SStackRange))) || (!text && !(r->failed&(7ull<<W04STextRange))))
        W04_CHECK(Environment,1,0);
    if (!r->index) {
        int word=w04_stack_word(s,frame); W04_CHECK(StackWord,1,word);
        if (word && stack) W04_CHECK(ReturnWord,caller,w03_le64(w02_back(vmcb,frame,8)));
        else r->unavailable|=1ull<<W04SReturnWord;
    } else if (r->index==5) {
        W04_CHECK(FrameWidth,0,frame>>32); W04_CHECK(PreRsp,frame,rsp); W04_CHECK(Shadow,0,FIELD(UINT32,0x068)&1);
        if (s->post_depth && s->post_depth<=W04PostDepth) W04_CHECK(Pushed,caller,s->post_ret[s->post_depth-1]);
        else { W04_CHECK(Depth,1,0); r->unavailable|=1ull<<W04SPushed; }
    }
}
#undef W04_CHECK
#endif
