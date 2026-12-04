/** @file w04_boot_map.h Receipts for one Windows x64 GetMemoryMap invocation at a time (UEFI 2.11 §7.2.3). */
#ifndef HV_W04_BOOT_MAP_H
#define HV_W04_BOOT_MAP_H
enum { W04MapEntry=0x2ea6, W04MapRet=0x365c, W04MapMax=65536, W04MapSteps=65536, W04MapDepth=16, W04MapCalls=4 };
/** Exclusive end of the reviewed continuous extent, not independently matching start/end addresses. */
static inline unsigned w04_pop_end(unsigned r)
{
    if (r>=0x2e04 && r<=W04MapRet) return W04MapRet+1;
    if (r>=0x12ba && r<=0x1356) return 0x1357;
    if (r>=0x1b2b && r<0x1b8a) return 0x1b8a;
    if (r>=0x2376 && r<0x238e) return 0x238e;
    if (r>=0xa7ba && r<=0xa844) return 0xa845;
    if (r>=0xebf9 && r<0xec79) return 0xec79;
    if (r>=0xed29 && r<=0xed39) return 0xed3a;
    if (r>=0xebc2 && r<=0xebcf) return 0xebd0;
    if (r>=0x14520 && r<=0x1453c) return 0x1453d;
    if (r>=0xc032 && r<=0xc044) return 0xc045;
    if (r>=0x14580 && r<=0x145bb) return 0x145bc;
    if (r>=0xff84 && r<=0xff86) return 0xff87;
    return 0;
}
#define W04_MAP_SHORT 0x8000000000000005ull
#define W04_MAP_INVALID 0x8000000000000002ull
typedef struct {
    unsigned calls,returns,steps,active,call,caller,frame,entry,depth,sp[W04MapDepth],ret[W04MapDepth];
    unsigned fifth,capacity_seen,stores,valid,key_load,returned,resumed,decode,data_seen,first_return,first_step;
    unsigned status_read,read_mask,first_size_read,decision,decision_next;
    unsigned desc_count,first_type,first_stores,descriptor_read; unsigned long long first_phys,first_pages;
    unsigned long long arg[5],capacity,saved[8],flags,value[5],key,status,first_status,first_size,ea;
    unsigned long long heap_size,heap_base; unsigned heap_frame,heap_ret,heap_parent;
} W04BootMap;
/** A checked RET must pop its original CALL word, not merely arrive at the expected RIP. */
static inline int w04_map_pop(unsigned long long frame,unsigned long long rsp,unsigned long long word,
                              unsigned long long caller,unsigned long long next,unsigned long long after)
{ return !(frame&7) && frame<=0xfffffff7u && rsp==frame && word==caller && next==caller && after==frame+8; }
/** Check arithmetic only. Descriptor PhysicalStart is guest data, never an address to map or dereference. */
static inline int w04_map_descriptor(unsigned long long physical,unsigned long long pages)
{ return !(physical&4095) && pages && pages-1<=(~physical>>12); }
/** Half-open native byte interval. Reject zero length, overflow and non-32-bit guest ranges. */
static inline int w04_map_span(unsigned long long a,unsigned long long n,unsigned long long b,unsigned long long len)
{ return a<=0xffffffffu && n && n<=0x100000000ull-a && a>=b && n<=len && a-b<=len-n; }
static inline int w04_map_overlap(unsigned long long a,unsigned long long n,unsigned long long b,unsigned long long m)
{ return n && m && (a<=b ? b-a<n : a-b<m); }
static inline unsigned long long w04_map_len(unsigned i,unsigned long long cap)
{ return i==1 ? (cap?cap:1) : i==4?4:8; }
/** The x64 fifth parameter is a pointer at entry RSP+0x28, not at caller RSP+0x28. NULLs
 * never name storage. A non-NULL zero-capacity buffer names a location but grants no write. */
static inline int w04_map_shape(const unsigned long long *a,unsigned long long cap,unsigned frame)
{
    if (cap>W04MapMax || (frame&15)!=8 || frame>0xffffffcfu) return 0;
    for (unsigned i=0;i<5;++i) if (a[i]) {
        unsigned long long n=w04_map_len(i,cap);
        if ((a[i]&(i==4?3u:7u)) || !w04_map_span(a[i],n,0,0x100000000ull) || w04_map_overlap(a[i],n,frame,48)) return 0;
        for (unsigned j=0;j<i;++j) if (a[j] && w04_map_overlap(a[i],n,a[j],w04_map_len(j,cap))) return 0;
    }
    return 1;
}
/** Status-defined output mask only. DXE may have actually written extra fields on an error;
 * these are raw stores, not ABI-valid results. A nonzero status is never coerced to success. */
static inline int w04_map_result(const W04BootMap *m,unsigned *valid)
{
    *valid=0;
    if (m->status==W04_MAP_INVALID) return !m->arg[0] || !m->arg[1];
    if (m->status==W04_MAP_SHORT) {
        if (!m->arg[0] || !(m->stores&1) || m->value[0]<=m->capacity) return 0;
        *valid=1; return 1;
    }
    for (unsigned i=0;i<5;++i) if (!m->arg[i]) return 0;
    if (m->status || m->stores!=31 || !m->value[0] || m->value[0]>m->capacity || m->value[3]<40 ||
        m->value[0]%m->value[3] || m->value[4]!=1 || !m->key_load || m->key!=m->value[2]) return 0;
    *valid=31; return 1;
}
/** Exact active byte range for the pinned REP MOVS/STOS helpers, including a decreasing pointer.
 * Zero iterations access nothing and are handled by the caller before consulting a pointer. */
static inline int w04_map_rep(unsigned long long p,unsigned long long count,unsigned w,int back,unsigned long long *lo)
{
    if ((w!=1 && w!=8) || !count || count>W04MapMax/w || (back && p<(count-1)*w)) return 0;
    *lo=back?p-(count-1)*w:p; return w04_map_span(*lo,count*w,0,0x100000000ull);
}
#endif
