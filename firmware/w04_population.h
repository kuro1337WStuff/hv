/** @file w04_population.h Native serializer byte provenance; all offsets refer to one authenticated GetMemoryMap buffer. */
#ifndef HV_W04_POPULATION_H
#define HV_W04_POPULATION_H
#include "w04_boot_map.h"
enum { W04PopStride=48, W04PopMaxDesc=W04MapMax/W04PopStride, W04PopHead=0x2ffa, W04PopMmap=0x17450 };
static inline int w04_pop_text(unsigned r,unsigned n)
{ unsigned end=w04_pop_end(r); return n && n<=15 && end>r && n<=end-r; }
/** Each endpoint requires its own text, exact RX NPT leaf and private guest-walk receipts.
 * 0/1/3/7 record the completed checks. Never call the second probe after a denied first page. */
typedef unsigned (*W04PopPage)(void *,unsigned);
static inline int w04_pop_split(unsigned pc,unsigned n,W04PopPage inspect,void *ctx,unsigned *mask)
{
    *mask=0;
    if (!n || n>15 || pc>0xffffffffu-(n-1) || (pc>>12)==((pc+n-1)>>12)) return 0;
    *mask=inspect(ctx,pc); if (*mask!=7) return 0;
    unsigned second=inspect(ctx,pc+n-1); *mask|=second<<3; return second==7;
}
/** GPR destinations of the native head and forward-link loads in count and emit order. */
static inline int w04_pop_cursor_reg(unsigned r)
{
    switch (r) {
    case 0x2edf: case 0x2f24: return 0;
    case 0x2f4f: case 0x2f6f: return 1;
    case 0x2ffa: case 0x3072: return 10;
    case 0x339c: case 0x357d: return 12;
    default: return -1;
    }
}
/** The original serializer's scalar destinations, in ABI byte offsets of its padded 48-byte record. */
static inline int w04_pop_field(unsigned r)
{
    switch (r) {
    case 0x1327: case 0x3462: case 0x3482: case 0x34da: case 0x3537: return 0;
    case 0x1302: case 0x3024: case 0x320e: case 0x3296: case 0x332b: case 0x3422: case 0x34b6: case 0x350d: return 8;
    case 0x130a: case 0x3020: case 0x341e: case 0x34b2: case 0x3513: return 16;
    case 0x1312: case 0x2e86: case 0x3042: case 0x31b7: case 0x322f: case 0x3259: case 0x32ad: case 0x32ef:
    case 0x3342: case 0x3435: case 0x34c9: case 0x3526: return 24;
    case 0x1352: case 0x304a: case 0x3454: case 0x34e4: case 0x353e: case 0x359b: return 32;
    default: return -1;
    }
}
static inline int w04_pop_slot(unsigned r,unsigned off,unsigned n,unsigned capacity)
{
    int field=w04_pop_field(r);
    return field>=0 && capacity<=W04MapMax && off<capacity && n<=capacity-off && off%W04PopStride==(unsigned)field && n==(field?8u:4u);
}
typedef struct {
    unsigned char bits[W04MapMax/8]; /**< Set only by retired, read-back scalar field writes or copies of such bytes. */
    unsigned short order[W04PopMaxDesc]; /**< Monitor-only index scratch for an unsorted serialized map. */
} W04PopBytes;
static inline unsigned w04_pop_bit(const W04PopBytes *b,unsigned i) { return (b->bits[i>>3]>>(i&7))&1; }
static inline void w04_pop_set(W04PopBytes *b,unsigned i,unsigned val)
{ unsigned mask=1u<<(i&7); b->bits[i>>3]=(unsigned char)((b->bits[i>>3]&~mask)|(val?mask:0)); }
/** Apply only the actual retired transfer, in hardware direction (possibly overlapping). A zero-fill never establishes field provenance. */
static inline int w04_pop_transfer(W04PopBytes *b,unsigned cap,unsigned dst,unsigned src,unsigned n,int move,int back)
{
    if (!n || cap>W04MapMax || dst>=cap || n>cap-dst || (move && (src>=cap || n>cap-src))) return 0;
    for (unsigned i=0;i<n;++i) { unsigned j=back?n-1-i:i; w04_pop_set(b,dst+j,move?w04_pop_bit(b,src+j):0); }
    return 1;
}
static inline int w04_pop_formed(const W04PopBytes *b,unsigned off,unsigned *missing)
{
    if (off%W04PopStride || off>W04MapMax-40) return 0;
    for (unsigned k=0;k<40;++k) if ((k<4 || k>=8) && !w04_pop_bit(b,off+k)) { *missing=off+k; return 0; }
    return 1;
}
static inline unsigned long long w04_pop_qword(const unsigned char *p)
{ unsigned long long x=0; for (unsigned j=0;j<8;++j) x|=(unsigned long long)p[j]<<(8*j); return x; }
static inline unsigned long long w04_pop_start(const unsigned char *p,unsigned i)
{ return w04_pop_qword(p+i*W04PopStride+8); }
static inline void w04_pop_sift(const unsigned char *p,unsigned short *idx,unsigned n,unsigned i)
{
    unsigned short item=idx[i]; unsigned long long key=w04_pop_start(p,item);
    for (unsigned child=i*2+1;child<n;child=i*2+1) {
        if (child+1<n && w04_pop_start(p,idx[child])<w04_pop_start(p,idx[child+1])) ++child;
        if (key>=w04_pop_start(p,idx[child])) break;
        idx[i]=idx[child]; i=child;
    }
    idx[i]=item;
}
/** Check every physical interval, including those outside the initial allocation. No guest address is followed and no guest bytes are sorted. */
static inline int w04_pop_ranges(const unsigned char *p,unsigned count,unsigned short *idx,unsigned *bad,unsigned *other)
{
    if (!count || count>W04PopMaxDesc) return 0;
    int ordered=1; unsigned long long prior=0;
    for (unsigned i=0;i<count;++i) {
        unsigned long long start=w04_pop_start(p,i),virt=w04_pop_qword(p+i*W04PopStride+16),pages=w04_pop_qword(p+i*W04PopStride+24);
        if (!w04_map_descriptor(start,pages) || (virt && !w04_map_descriptor(virt,pages))) { *bad=i; *other=i; return 0; }
        if (i && start<prior) ordered=0;
        prior=start;
    }
    if (!ordered) {
        for (unsigned i=0;i<count;++i) idx[i]=(unsigned short)i;
        for (unsigned i=count/2;i;--i) w04_pop_sift(p,idx,count,i-1);
        for (unsigned i=count-1;i;--i) { unsigned short v=idx[i]; idx[i]=idx[0]; idx[0]=v; w04_pop_sift(p,idx,i,0); }
    }
    for (unsigned j=1;j<count;++j) {
        unsigned a=ordered?j-1:idx[j-1],z=ordered?j:idx[j];
        if (((w04_pop_start(p,z)-w04_pop_start(p,a))>>12)<w04_pop_qword(p+a*W04PopStride+24)) {
            *bad=z; *other=a; return 0;
        }
    }
    return 1;
}
#endif
