/** @file Dynamic registry and PE parser for bounded DXE image admission.
 * No image addresses or hashes are hard-coded. A loaded image is recognized
 * by a page-aligned MZ/PE32+ header inside its owning 2 MiB NPT window, with
 * a valid image-size field, executable sections and an entry inside them.
 * Structurally valid images are registered and their `.text` ranges are used
 * for execute-only NPT leaves; data and relocation pages stay NX. */
#ifndef HV_STOCK_DXE_REGISTRY_H
#define HV_STOCK_DXE_REGISTRY_H
#include "q35_low_ram.h"

#define STOCK_DXE_MAX_IMAGES 256
#define STOCK_DXE_MAX_EXEC 8
typedef struct { UINT64 start, end; } StockDxeExecRange;
typedef struct {
    UINT64 base, size, entry;
    unsigned exec_count;
    StockDxeExecRange exec[STOCK_DXE_MAX_EXEC];
} StockDxeImageInfo;
static StockDxeImageInfo stock_dxe_registry[STOCK_DXE_MAX_IMAGES];
static unsigned stock_dxe_registry_count;

#define STOCK_DXE_MAX_WINDOWS 1024
typedef struct { UINT64 window; UINT64 pt; } StockDxeWindowMap;
static StockDxeWindowMap stock_dxe_windows[STOCK_DXE_MAX_WINDOWS];
static unsigned stock_dxe_window_count;
static inline BOOLEAN stock_dxe_window_ok(UINT64 window)
{
    /* Any 2 MiB-aligned low-DRAM window can hold a loaded PE image; PEI-owned
     * windows are handled by their own admission before this route. */
    return (window&0x1fffffull)==0 && window>=0x200000ull && window<Q35_LOW_DRAM_BYTES;
}
static inline UINT64 stock_dxe_window_find(UINT64 window)
{
    for (unsigned i=0;i<stock_dxe_window_count;++i) if (stock_dxe_windows[i].window==window) return stock_dxe_windows[i].pt;
    return 0;
}
static inline BOOLEAN stock_dxe_window_add(UINT64 window, UINT64 pt_index)
{
    if (stock_dxe_window_count>=STOCK_DXE_MAX_WINDOWS) return FALSE;
    stock_dxe_windows[stock_dxe_window_count].window=window;
    stock_dxe_windows[stock_dxe_window_count].pt=pt_index;
    ++stock_dxe_window_count;
    return TRUE;
}
static inline BOOLEAN stock_dxe_range_exec(const StockDxeImageInfo *im, UINT64 gpa)
{
    for (unsigned i=0;i<im->exec_count;++i) if (gpa>=im->exec[i].start && gpa<im->exec[i].end) return TRUE;
    return FALSE;
}
static inline BOOLEAN stock_dxe_reg_find(UINT64 base, StockDxeImageInfo *out)
{
    for (unsigned i=0;i<stock_dxe_registry_count;++i) {
        if (stock_dxe_registry[i].base==base) { if (out) *out=stock_dxe_registry[i]; return TRUE; }
    }
    return FALSE;
}
/** Forget every image that shares a byte with the `size` bytes at `base`, or
 * begins there. No leaf changes. */
static inline void stock_dxe_reg_drop(UINT64 base, UINT64 size)
{
    for (unsigned i=0;i<stock_dxe_registry_count;) {
        const StockDxeImageInfo *r=&stock_dxe_registry[i];
        if (r->base==base || (r->base < base+size && base < r->base+r->size)) {
            for (unsigned j=i+1;j<stock_dxe_registry_count;++j) stock_dxe_registry[j-1]=stock_dxe_registry[j];
            --stock_dxe_registry_count;
        } else ++i;
    }
}
static inline BOOLEAN stock_dxe_reg_add(const StockDxeImageInfo *in)
{
    /* The DXE loader may reuse a freed image range for a later image, leaving
     * the old header stale. */
    stock_dxe_reg_drop(in->base,in->size);
    if (stock_dxe_registry_count>=STOCK_DXE_MAX_IMAGES) return FALSE;
    stock_dxe_registry[stock_dxe_registry_count++]=*in;
    return TRUE;
}
/** Parse one page-aligned PE32+ image header from guest RAM. Never reads a
 * guest-supplied virtual address: base is a GPA and all reads are bounded
 * by the private low DRAM span. Refusal leaves the output unchanged. */
static BOOLEAN stock_dxe_parse_pe(UINT64 base, StockDxeImageInfo *out)
{
    if (!out || (base&0xfffull) || base > Q35_LOW_DRAM_BYTES-0x1000) return FALSE;
    UINT64 pa;
    if (!q35_low_ram_span(&stock_ram,base,0x1000,&pa)) return FALSE;
    const UINT8 *h=(const UINT8 *)(UINTN)pa;
    if (h[0]!='M' || h[1]!='Z') return FALSE;
    UINT32 peoff=*(const UINT32 *)(h+0x3c);
    if (peoff<0x40 || peoff>0x1000-24 || h[peoff]!='P' || h[peoff+1]!='E' || h[peoff+2] || h[peoff+3]) return FALSE;
    UINT16 machine=*(const UINT16 *)(h+peoff+4), nsec=*(const UINT16 *)(h+peoff+6), optsz=*(const UINT16 *)(h+peoff+20);
    if (machine!=0x8664 || nsec==0 || nsec>24 || optsz<0xf0 || peoff+24+optsz>0x1000) return FALSE;
    UINT16 magic=*(const UINT16 *)(h+peoff+24);
    if (magic!=0x20b) return FALSE;
    UINT32 entry_rva=*(const UINT32 *)(h+peoff+24+16), image_size=*(const UINT32 *)(h+peoff+24+56);
    if (!entry_rva || image_size<0x1000 || image_size>0x400000) return FALSE;
    UINT64 window=base&~0x1fffffull, size=(image_size+0xfffull)&~0xfffull;
    if (!stock_dxe_window_ok(window) || base>Q35_LOW_DRAM_BYTES-size) return FALSE;
    StockDxeImageInfo im;
    im.base=base; im.size=size; im.entry=base+entry_rva; im.exec_count=0;
    UINT64 shoff=peoff+24+optsz;
    for (unsigned i=0;i<nsec;++i) {
        UINT64 spa;
        if (!q35_low_ram_span(&stock_ram,base+shoff+(UINT64)i*40,40,&spa)) return FALSE;
        const UINT8 *s=(const UINT8 *)(UINTN)spa;
        UINT32 vs=*(const UINT32 *)(s+8), va=*(const UINT32 *)(s+12), raw=*(const UINT32 *)(s+16), ch=*(const UINT32 *)(s+36);
        if ((ch&0x20000000u) && (vs||raw)) {
            UINT32 sz=vs?vs:raw; if (sz>image_size) return FALSE;
            UINT64 start=base+va, end=start+((UINT64)sz+0xfffull & ~0xfffull);
            if (end>base+size) end=base+size;
            if (end>start && im.exec_count<STOCK_DXE_MAX_EXEC) {
                if (im.exec_count && im.exec[im.exec_count-1].end==start) im.exec[im.exec_count-1].end=end;
                else { im.exec[im.exec_count].start=start; im.exec[im.exec_count].end=end; ++im.exec_count; }
            }
        }
    }
    if (!im.exec_count || !stock_dxe_range_exec(&im,im.entry)) return FALSE;
    *out=im; return TRUE;
}
/** Find the valid image (registered or discovered by scanning the same window)
 * whose allocation covers gpa. Returns FALSE for any non-PE or mismatched base. */
static BOOLEAN stock_dxe_find_covering(UINT64 gpa, UINT64 rip, BOOLEAN need_exec, StockDxeImageInfo *out)
{
    /* Prefer the highest (most recently loaded) registered image covering
     * the page; a later image may reuse a freed allocation. */
    int best=-1;
    for (unsigned i=0;i<stock_dxe_registry_count;++i) {
        const StockDxeImageInfo *r=&stock_dxe_registry[i];
        if (gpa>=r->base && gpa<r->base+r->size && (!need_exec || stock_dxe_range_exec(r,rip))) {
            if (best<0 || r->base>stock_dxe_registry[best].base) best=(int)i;
        }
    }
    if (best>=0) { if (out) *out=stock_dxe_registry[best]; return TRUE; }
    UINT64 page=gpa&~0xfffull, window=page&~0x1fffffull;
    if (!stock_dxe_window_ok(window)) return FALSE;
    for (UINT64 cand=page+0x1000; cand>window; ) {
        cand-=0x1000;
        StockDxeImageInfo im;
        if (!stock_dxe_parse_pe(cand,&im)) continue;
        if (gpa>=im.base && gpa<im.base+im.size && (!need_exec || stock_dxe_range_exec(&im,rip))) {
            if (!stock_dxe_reg_add(&im)) return FALSE;
            if (out) *out=im; return TRUE;
        }
    }
    return FALSE;
}
static inline BOOLEAN stock_dxe_is_exec_any(UINT64 gpa)
{
    const StockDxeImageInfo *best=NULL;
    for (unsigned i=0;i<stock_dxe_registry_count;++i) {
        const StockDxeImageInfo *r=&stock_dxe_registry[i];
        if (gpa>=r->base && gpa<r->base+r->size && (!best || r->base>best->base)) best=r;
    }
    return best ? stock_dxe_range_exec(best,gpa) : FALSE;
}
#endif
