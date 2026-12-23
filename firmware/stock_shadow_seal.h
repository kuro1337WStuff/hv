/** @file One-way permission transition for the pinned stock PEI Core shadow.
 * PE32+ ImageBase/DIR64 semantics: edk2 556dcfb4 BasePeCoffLib;
 * AMD APM vol. 2 §§15.16, 15.25. No guest patching or writable alias. */
#ifndef HV_STOCK_SHADOW_SEAL_H
#define HV_STOCK_SHADOW_SEAL_H
#include "stock_shadow_capture.h"

static BOOLEAN stock_shadow_equal(const UINT8 *a, const UINT8 *b, unsigned n)
{
    for (unsigned i=0;i<n;++i) if (a[i]!=b[i]) return FALSE;
    return TRUE;
}

/* Both views are stopped, independently owned low DRAM. The XIP bytes are
 * authenticated before reading their relocation table; never parse fixups
 * supplied by the candidate. All 87 fixup slots are aligned in this pin.
 * Compare contiguous spans rather than constructing a second loaded image. */
static BOOLEAN stock_shadow_content(const StockShadowView *v)
{
    static const UINT8 pin[32]={
        0x92,0x28,0xc4,0x7b,0xfd,0x19,0x6c,0x59,0x9a,0x15,0xbf,0xbb,0x16,0x4e,0x5e,0x1b,0x12,
        0x8d,0x54,0x81,0xcc,0x80,0x2c,0x7b,0x92,0xf3,0xeb,0x0a,0xab,0xf8,0x85,0xb0};
    const UINT64 preferred=0x830140;
    UINT64 pa;
    if (!q35_low_ram_span(&stock_ram,preferred,0x7800,&pa)) return FALSE;
    const UINT8 *src=(const UINT8 *)(UINTN)pa, *image=v->image;
    UINT8 digest[32]; hv_sha256(src,0x7800,digest);
    if (!stock_shadow_equal(digest,pin,32) || !stock_shadow_equal(src,image,0xb0) ||
        *(const UINT64 *)(image+0xb0)!=v->base) return FALSE;
    unsigned pos=0xb8;
    for (unsigned i=0x7748;i<0x7800;i+=2) {
        UINT16 fix=*(const UINT16 *)(src+i);
        if (!fix) continue;
        unsigned at=0x7000+(fix&0xfff);
        if ((fix>>12)!=10 || (at&7) || at<pos || at>0x7738 ||
            !stock_shadow_equal(src+pos,image+pos,at-pos)) return FALSE;
        UINT64 ptr=*(const UINT64 *)(src+at);
        if (ptr<preferred || ptr-preferred>=0x7800 ||
            *(const UINT64 *)(image+at)!=v->base+(ptr-preferred)) return FALSE;
        pos=at+8;
    }
    if (!stock_shadow_equal(src+pos,image+pos,0x7800-pos)) return FALSE;
    for (unsigned i=0x7800;i<0x8000;++i) if (image[i]) return FALSE;
    return TRUE;
}

/** Seal eight 4 KiB pages only at the authenticated post-relocation restart.
 * Caller owns the verified disjoint allocations and sole stopped BSP; no DMA
 * or other writers. The active tables, guest IDTR-derived allocation record,
 * fault and content must agree. Use only L1-reserved PTs, up to two when this
 * allocation crosses a 2 MiB boundary. The restart offset is an extra check,
 * never authority for an unverified image. On success preserve RIP and request
 * a full flush at next VMRUN; do not resume here. A later store must remain a
 * write fault, even on the mixed last page. On refusal change no state. */
static BOOLEAN stock_seal_shadow(UINT8 *vmcb, StockArena *arena)
{
    StockShadowView v;
    if (!stock_shadow_view(vmcb,arena,&v) || FIELD(UINT64,Rip)!=v.base+0x5457 ||
        !stock_shadow_content(&v)) return FALSE;
    UINT64 window=v.base&~0x1fffffull, end=v.base+0x8000;
    unsigned count=end-window>0x200000?2:1;
    for (unsigned n=0;n<count;++n,window+=0x200000) {
        UINT64 *pt=w01_table(arena,StockShadowPt+n);
        for (unsigned i=0;i<512;++i) {
            UINT64 gpa=window+(UINT64)i*W01Page;
            pt[i]=(stock_ram.backing_pa+gpa)|(v.base<=gpa && gpa<end ? 5ull : W01_NX|7ull);
        }
        w01_link(arena,W01PdRam+(UINTN)(window>>30),(UINTN)((window>>21)&511),StockShadowPt+n);
    }
    w01_table(arena,StockShadowInfo)[0]=v.base;
    /* Snapshot guest-produced evidence while the stopped PHIT view is valid.
     * Slot zero is a permission input; slot one, the record list, can only
     * refuse one (stock_firmware_image_page). Never follow these as L1 VAs. */
    UINT64 *receipt=w01_table(arena,StockShadowInfo);
    const UINT64 *phit=(const UINT64 *)v.hobs;
    receipt[1]=v.hob; receipt[2]=v.hob_bytes; receipt[3]=phit[2]; receipt[4]=phit[4];
    FIELD(UINT8,TlbControl)=1;
    HV_LOG_NPT( stock_uart("HV:SHADOW:SEALED\r\n"); );
    return TRUE;
}

/** Classify, but never service, a final nested write-protection fault on a
 * sealed shadow frame (AMD APM vol. 2 §15.25). Caller has the stopped BSP.
 * No permission change, RIP advance, emulated store or TLB flush.
 * FALSE from the admission of the DXE core on: the PEI core does not run any
 * more and its memory is ordinary RAM, whose stores the lazy owner serves. */
static BOOLEAN stock_shadow_write_stop(UINT8 *vmcb, StockArena *arena)
{
    if (!vmcb || !arena || stock_pe_record(arena)->core || FIELD(UINT64,ExitCode)!=0x400 || (FIELD(UINT32,0x88)&(1u<<31)) ||
        (FIELD(UINT64,Info1)&~4ull)!=((1ull<<32)|3) || !stock_npt_owned(vmcb,arena,FALSE)) return FALSE;
    UINT64 base=w01_table(arena,StockShadowInfo)[0], fault=FIELD(UINT64,Info2);
    return base && fault>=base && fault-base<0x8000;
}
#endif
