/** @file w04_release_pages_runtime.h Receipts for the pinned FreePages / AllocateAddress successor. */
#ifndef HV_W04_RELEASE_PAGES_RUNTIME_H
#define HV_W04_RELEASE_PAGES_RUNTIME_H
_Static_assert(offsetof(EFI_BOOT_SERVICES,FreePages)==0x30 && W04AbaFreeEnd<W02_DXE_TEXT_RVA+W02_DXE_TEXT_LEN,
    "pinned FreePages slot and extent");
static UINT32 w04_bound_caller(const W02State *s)
{
    return s->boot_base+(s->aba.kind==W04AbaFree?W04AbaFreeRet:W04BindRet);
}
static BOOLEAN w04_aba_before_release(UINT8 *vmcb,W02State *s)
{
    W04AfterBound *q=&s->aba; W04DxeBinding *b=&s->binding; const W04AbaReceipt *first=&q->first;
    UINT64 a=b->args[0],pages=b->args[1];
    if (q->before_loader || q->fill_steps || q->fill_bytes || first->status || first->nt_status || !first->read_pc ||
        first->upper_return!=s->boot_base+W04BindUpperRet || b->parent!=first->parent || b->args[2] || b->args[3] ||
        !w04_aba_subset(first->base,first->pages,a,pages) || !w04_bound_backing(vmcb,s,first->base,first->pages*4096) ||
        !w04_bound_type(vmcb,s,first->base,first->pages*4096,EfiLoaderData)) return FALSE;
    /* Unique coverage of the whole original owner implies coverage of every byte of the subset. */
    q->left_pages=(unsigned)((a-first->base)/4096);
    q->right_pages=(unsigned)(first->pages-pages-q->left_pages);
    q->before_loader=1; return TRUE;
}
static BOOLEAN w04_aba_fill_input(W02State *s,UINT64 dst,UINT64 count)
{
    W04AfterBound *q=&s->aba; W04DxeBinding *b=&s->binding;
    UINT64 bytes=b->args[1]*4096;
    /* FreePages in this pinned DXE actually poisons the released bytes; this is not a UEFI output. */
    return q->before_loader && b->selected && q->fill_bytes<bytes && count==bytes-q->fill_bytes &&
        dst==b->args[0]+q->fill_bytes;
}
static BOOLEAN w04_aba_after_release(UINT8 *vmcb,W02State *s)
{
    W04AfterBound *q=&s->aba; W04DxeBinding *b=&s->binding; UINT64 a=b->args[0],bytes=b->args[1]*4096;
    if (!q->before_loader || !b->selected || !q->fill_steps || q->fill_bytes!=bytes) return FALSE;
    W04BoundSpan spans[3]={{a,bytes,EfiConventionalMemory}}; unsigned nr=1;
    if (q->left_pages) spans[nr++]=(W04BoundSpan){q->first.base,(UINT64)q->left_pages*4096,EfiLoaderData};
    if (q->right_pages) spans[nr++]=(W04BoundSpan){a+bytes,(UINT64)q->right_pages*4096,EfiLoaderData};
    if (!w04_bound_list(vmcb,s,s->relocated[W02Peims]+0x17450,spans,nr)) return FALSE;
    q->after_free=1; q->retained=1; return TRUE;
}
static BOOLEAN w04_aba_fixed_request(const W02State *s)
{
    const W04AfterBound *q=&s->aba; const W04DxeBinding *b=&s->binding;
    return q->after_free && q->retained && !q->release.status && !q->release.nt_status &&
        q->release.upper_return==s->boot_base+W04AbaFreeUpperRet && b->parent==q->release.parent &&
        b->parent==q->first.parent && b->args[0]==AllocateAddress && b->args[1]==EfiLoaderData &&
        w04_aba_subset(q->release.base,q->release.pages,b->initial,b->args[2]);
}
/** The caller binds the retry's ABI/frame. The returned pointer is exact, but GetMemoryMap's
 * byte capacity can be smaller than the allocation. Audit all fixed pages, not just that capacity. */
static BOOLEAN w04_aba_map_owner(UINT8 *vmcb,W02State *s,UINT64 a,UINTN n)
{
    W04DxeBinding *b=&s->binding;
    if (s->aba.kind!=W04AbaFixed || !w04_aba_fixed_request(s) || !b->returned || b->status ||
        !b->was_free || !b->is_loader || !b->store || a!=b->written || a!=b->output || a!=b->initial) return FALSE;
    UINTN bytes=(UINTN)b->args[2]*4096;
    return n && n<=bytes && w04_bound_backing(vmcb,s,a,bytes) && w04_bound_type(vmcb,s,a,bytes,EfiLoaderData);
}
#endif
