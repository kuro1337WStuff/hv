#ifndef HV_W04_STAGE_CONTEXT_H
#define HV_W04_STAGE_CONTEXT_H
#include "w04_post_edge.h"

/* The pinned MemMap + EndEntire entry is 0x2c + (0x18+0x58) + (0x18+0x1a).
 * The packed blocks need not be naturally aligned. Offsets are relative to EfiInitScratch. */
enum { W04CtxApp=W04AppData-W04Scratch, W04CtxDev=W04CtxApp+0x2c, W04CtxFile=W04CtxDev+0x70,
       W04CtxCopy=W04CtxFile+0x32, W04CtxEfi=W04CtxCopy+0x48, W04CtxArch=W04CtxEfi+0x24,
       W04CtxTail=W04CtxEfi+0x46, W04CtxSize=W04CtxTail+0x1c };
typedef struct {
    unsigned long long cr3, gdt, idt;
    unsigned short gdlim, idlim, ldt, selectors[6]; /* CS, DS, ES, FS, GS, SS */
    unsigned receipts, parameters;
} W04StageContext;

static inline unsigned w04_ctx_site(unsigned rva)
{
    return rva==0x3141d?1:rva==0x14b010?2:rva==0x14b013?3:rva==0x14b017?4:0;
}
static inline unsigned w04_ctx_decode(unsigned site,const unsigned char *p,unsigned avail)
{
    if (avail<3 || p[0]!=0x0f) return 0;
    switch (site) {
    case 1: return p[1]==0x20 && p[2]==0xd9?3:0;
    case 2: return p[1]==1 && p[2]==1?3:0;
    case 3: return avail>=4 && p[1]==1 && p[2]==0x49 && p[3]==10?4:0;
    case 4: return avail>=4 && !p[1] && p[2]==0x41 && p[3]==20?4:0;
    default: return 0;
    }
}
static inline unsigned w04_ctx_u16(const unsigned char *p) { return p[0]|(unsigned)p[1]<<8; }
static inline unsigned long long w04_ctx_u64(const unsigned char *p)
{
    return w04_post_u32(p)|((unsigned long long)w04_post_u32(p+4)<<32);
}
static inline int w04_ctx_desc(const unsigned char *p,unsigned limit,unsigned long long base)
{
    return w04_ctx_u16(p)==limit && w04_ctx_u64(p+2)==base;
}
static inline int w04_ctx_receipt(unsigned long long code,unsigned long long rip,unsigned pc,unsigned mask)
{
    return code==3 && rip==pc && mask==0xffffffffu;
}
static inline int w04_ctx_range(unsigned long long scratch,unsigned long long a,unsigned n)
{
    return w04_post_span(a,n,scratch,W04ScratchEnd-W04Scratch);
}
/* Validate fixed offsets before reading subordinate objects, never following a guest pointer. */
static inline int w04_ctx_block(const unsigned char *p,unsigned avail,const W04StageContext *c,
    unsigned image,unsigned image_size,unsigned handle,unsigned table,unsigned source,unsigned source_size)
{
    if (avail<W04CtxSize || c->receipts!=4 || w04_ctx_u64(p)!=0x50504120544f4f42ull ||
        w04_post_u32(p+8)!=2 || w04_post_u32(p+12)!=W04CtxSize || w04_post_u32(p+16)!=0x8664 ||
        w04_post_u32(p+20) || w04_ctx_u64(p+24)!=image || w04_post_u32(p+32)!=image_size ||
        w04_post_u32(p+0x24)!=0x3c || w04_post_u32(p+0x28)!=W04CtxApp ||
        w04_post_u32(p+0x2c)!=W04CtxCopy || w04_post_u32(p+0x30)!=W04CtxEfi ||
        w04_post_u32(p+0x34)!=W04CtxTail || w04_post_u32(p+W04CtxTail)!=1) return 0;
    if (w04_post_u32(p+0x3c)!=1 || w04_post_u32(p+0x40)!=0x14 || w04_post_u32(p+0x44)!=1 ||
        w04_post_u32(p+0x48)!=0x30 || w04_post_u32(p+0x4c)!=0x10 ||
        w04_ctx_u64(p+0x60)!=(image>>12) || w04_ctx_u64(p+0x70)!=((image_size+4095ull)>>12) ||
        w04_post_u32(p+0x78)!=8 || w04_post_u32(p+0x7c)!=0xd0000002u ||
        w04_ctx_u64(p+W04CtxApp)!=0x544e4550415442ull || w04_post_u32(p+W04CtxApp+8)!=0x8001 ||
        w04_post_u32(p+W04CtxDev+0x10)!=0x70 || !w04_post_empty_option(p+W04CtxFile) ||
        !w04_post_device_option(p+W04CtxDev,w04_ctx_u64(p+W04CtxDev+0x3c),
          w04_ctx_u64(p+W04CtxDev+0x44),source,source_size)) return 0;
    for (unsigned i=0;i<0x48;++i) if (p[W04CtxCopy+i]!=p[W04CtxDev+0x28+i]) return 0;
    const unsigned char *f=p+W04CtxEfi,*a=p+W04CtxArch;
    if (w04_post_u32(f)!=2 || w04_ctx_u64(f+8)!=handle || w04_ctx_u64(f+16)!=table ||
        w04_ctx_u64(f+0x1c)!=c->cr3 || !w04_ctx_desc(a,c->gdlim,c->gdt) ||
        !w04_ctx_desc(a+10,c->idlim,c->idt) || w04_ctx_u16(a+20)!=c->ldt) return 0;
    for (unsigned i=0;i<6;++i) if (w04_ctx_u16(a+22+2*i)!=c->selectors[i]) return 0;
    return 1;
}
#endif
