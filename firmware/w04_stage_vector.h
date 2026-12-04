/** Legacy vector subset for the measured Windows stage. No EDK or host ABI types. */
#ifndef HV_W04_STAGE_VECTOR_H
#define HV_W04_STAGE_VECTOR_H
#include "w04_post_edge.h"

typedef struct W04StageVectors {
    unsigned char lane[5][16];
    unsigned ready; /* Provenance bits, initially clear regardless of bank contents. */
} W04StageVectors;

enum W04VecOp { W04VecOther, W04VecReject, W04VecRegister, W04VecLoad, W04VecStore };
enum { W04VecRip=16, W04VecNoGpr=17 };
typedef struct {
    unsigned n, reads, defines; /* Masks of XMM inputs and outputs, not GPRs. */
    unsigned base, index, shift, aligned;
    unsigned long long disp; /* Sign-extended, for architectural modulo-64-bit EA arithmetic. */
} W04VecInsn;

/* Only canonical prefix order: one mandatory prefix if required, then optional
 * REX. Recognize and reject conflicting/repeated/segment/address-size prefixes
 * on this family; never interpret a prefixed scalar or MMX form as a 16B move. */
static inline enum W04VecOp w04_vec_decode(const unsigned char *p, unsigned avail, W04VecInsn *d)
{
    unsigned i=0, mandatory=0, rex=0, bad=0;
    if (avail>15) avail=15;
    while (i<avail) {
        unsigned b=p[i];
        if ((b&0xf0)==0x40) { if (rex) bad=1; rex=b; }
        else if (b==0xf3 || b==0x66) { if (mandatory || rex) bad=1; mandatory=b; }
        else if (b==0xf2 || b==0xf0 || b==0x67 || b==0x26 || b==0x2e || b==0x36 ||
                 b==0x3e || b==0x64 || b==0x65) bad=1;
        else break;
        ++i;
    }
    if (avail-i<2 || p[i++]!=0x0f) return W04VecOther;
    unsigned op=p[i++];
    if (op!=0x10 && op!=0x11 && op!=0x28 && op!=0x29 && op!=0x57 && op!=0x6f && op!=0x7f)
        return W04VecOther;
    unsigned integer=op==0x6f || op==0x7f, store=op==0x11 || op==0x29 || op==0x7f;
    if (bad || (integer ? mandatory!=0x66 && mandatory!=0xf3 : mandatory!=0) || i==avail)
        return W04VecReject;
    unsigned m=p[i++], mod=m>>6, reg=((m>>3)&7)|((rex&4)<<1), rm=m&7;
    if (reg>=5) return W04VecReject;
    if (mod==3) {
        rm|=(rex&1)<<3;
        if (rm>=5 || (op==0x57 && rm!=reg)) return W04VecReject;
        d->reads=op==0x57 ? 0 : 1u<<(store?reg:rm);
        d->defines=1u<<(store?rm:reg);
        d->n=i;
        return W04VecRegister;
    }
    if (op==0x57) return W04VecReject;
    d->reads=store?1u<<reg:0;
    d->defines=store?0:1u<<reg;
    d->aligned=op==0x28 || op==0x29 || mandatory==0x66;
    d->index=W04VecNoGpr;
    d->shift=0;
    unsigned sib=rm==4;
    if (sib) {
        if (i==avail) return W04VecReject;
        unsigned s=p[i++], idx=((s>>3)&7)|((rex&2)<<2);
        if (idx!=4) { d->index=idx; d->shift=s>>6; }
        rm=s&7;
    }
    unsigned special=!mod && rm==5; /* applies irrespective of REX.B */
    d->base=special?(sib?W04VecNoGpr:W04VecRip):(rm|((rex&1)<<3));
    unsigned width=mod==1?1:mod==2 || special?4:0;
    if (width>avail-i) return W04VecReject;
    d->disp=0;
    if (width) {
        unsigned long long v=p[i];
        if (width==4) v|=(unsigned long long)p[i+1]<<8 | (unsigned long long)p[i+2]<<16 |
                         (unsigned long long)p[i+3]<<24;
        d->disp=(p[i+width-1]&0x80)?v-(1ull<<(8*width)):v;
    }
    d->n=i+width;
    return store?W04VecStore:W04VecLoad;
}

static inline int w04_vec_ready(const W04StageVectors *v, const W04VecInsn *d)
{
    return !(d->reads & ~v->ready);
}

/* A 16-byte operand belongs wholly to ONE object. A load/store crossing a
 * page within the image still requires the runtime to authenticate both leaves. */
static inline int w04_vec_extent(unsigned long long a, unsigned aligned, unsigned floor,
                                 unsigned image, unsigned size, unsigned stack_rsp)
{
    return a>=floor && (!aligned || !(a&15)) &&
           (w04_post_span(a,16,image,size) || w04_post_span(a,16,stack_rsp&~4095u,4096));
}
#endif
