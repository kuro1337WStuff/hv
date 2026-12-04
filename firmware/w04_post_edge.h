/** @file w04_post_edge.h Evidence boundaries for the pinned Windows application-entry builder. */
#ifndef HV_W04_POST_EDGE_H
#define HV_W04_POST_EDGE_H
enum { W04PostAppCall=0x313b0, W04PostAppRet=0x313b5, W04PostApp=0x317bc,
       W04PostDevCall=0x31917, W04PostDevRet=0x3191c, W04PostDev=0x31ad4,
       W04PostFileCall=0x3199c, W04PostFileRet=0x319a1, W04PostFile=0x31b44,
       W04Scratch=0x19ffa0, W04AppData=0x1a0020, W04ScratchEnd=W04Scratch+0x800, W04PostDepth=8 };
/** Bound an entire operand without wrap or narrowing. */
static inline int w04_post_span(unsigned long long a, unsigned long long n, unsigned long long base, unsigned size)
{
    return n && n<=size && n-1<=~0ull-a && a>=base && a-base<=size-n;
}
/** Admit only the actual trial-159 outcome after its validated native JB. */
static inline int w04_post_arm(unsigned long long status, int stored, unsigned long long word, unsigned long long next_rva)
{
    return status==0x800000000000000eull && !stored && word==0x102000 && next_rva==0x31333;
}
static inline unsigned w04_post_u32(const unsigned char *p)
{
    return (unsigned)p[0]|(unsigned)p[1]<<8|(unsigned)p[2]<<16|(unsigned)p[3]<<24;
}
/** UEFI MemMap / EndEntire, not a file or a volume. The caller verifies private backing first. */
static inline int w04_post_source(unsigned hdr, unsigned type, unsigned long long start, unsigned long long end,
                                  unsigned tail, unsigned source, unsigned size)
{
    return hdr==0x00180301 && !type && size && start==source && end==start+size-1 && tail==0x0004ff7f;
}
/** Only these legacy forms can use the isolated XMM0 bank; no memory loads, FP arithmetic or MXCSR access. */
static inline unsigned w04_post_xmm(unsigned rva, const unsigned char *p, unsigned avail)
{
    if ((rva==0x31af4 || rva==0x31b7d) && avail>=3 && p[0]==0x0f && p[1]==0x57 && p[2]==0xc0) return 3;
    if ((rva==0x31af7 || rva==0x31b83) && avail>=4 && p[0]==0x41 && p[1]==0x0f && p[2]==0x11 && p[3]==0) return 4;
    return 0;
}
/** Validate a Windows boot option returned by the memory-map branch. These are private Windows fields,
 * not EFI protocol outputs. len is the observed end minus start, not a count of allocated pages. */
static inline int w04_post_device_option(const unsigned char *p, unsigned long long start, unsigned long long len,
                                         unsigned expected, unsigned bytes)
{
    return bytes && w04_post_u32(p)==0x11000001 && w04_post_u32(p+4)==0x18 && w04_post_u32(p+8)==0x58 &&
           !w04_post_u32(p+0x28) && w04_post_u32(p+0x30)==0x48 && w04_post_u32(p+0x38)==3 &&
           start==expected && len==bytes-1;
}
static inline int w04_post_empty_option(const unsigned char *p)
{
    return w04_post_u32(p)==0x12000002 && w04_post_u32(p+4)==0x18 && w04_post_u32(p+8)==0x1a &&
           p[0x14]==1 && !p[0x18] && !p[0x19];
}
#endif
