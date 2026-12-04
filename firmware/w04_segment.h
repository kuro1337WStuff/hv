/** @file w04_segment.h Same-CPL native return and segment reload checks for the sealed Windows leaf. */
#ifndef HV_W04_SEGMENT_H
#define HV_W04_SEGMENT_H
#include "w04_guest_dt.h"
enum { W04SegLanding=W04DtFar+2, W04SegDataCount=5 };
/** Only an exact previously captured, ring-zero GDT selector. The entire descriptor must fit. */
static inline int w04_seg_slot(unsigned long long sel,unsigned captured,unsigned limit)
{
    return sel && sel==captured && sel<=0xffff && !(sel&7) && limit<=0xffff && sel<=limit && limit-sel>=7;
}
static inline unsigned w04_seg_attr(unsigned long long desc)
{
    return (unsigned)((desc>>40)&255)|(unsigned)((desc>>44)&0xf00);
}
/** Present, accessed, flat, ring-zero entries only. Do not attempt to set A in the immutable GDT.
 * CS: readable nonconforming 64-bit code; data: ordinary writable expand-up, never a gate or LDT. */
static inline int w04_seg_desc(unsigned long long desc,int code)
{
    unsigned attr=w04_seg_attr(desc);
    return !(desc&0xff0000ffffff0000ull) && (attr&255)==(code?0x9bu:0x93u) &&
           (code?(attr&0x600)==0x200:!(attr&0x200));
}
/** The Windows leaf pushed exactly two 64-bit words below the original near-CALL return slot.
 * Neither another sealed location nor another equally privileged CS is an alternative target. */
static inline int w04_seg_far_frame(unsigned long long frame,unsigned long long rsp,unsigned long long ip,
    unsigned long long landing,unsigned long long selector,unsigned saved,unsigned live)
{
    return frame>=16 && !(frame&7) && rsp==frame-16 && ip==landing && selector==saved && selector==live && selector && !(selector&7);
}
/** Return the context index (CS=0, DS=1, ES=2, FS=3, GS=4, SS=5) of the next *exact* MOV from
 * the captured context. MOV SS is a two-instruction admission: its only legal successor here is RET. */
static inline unsigned w04_seg_mov(unsigned phase,const unsigned char *p,unsigned avail)
{
    static const unsigned char order[]={1,2,4,3,5}, modrm[]={0,0x59,0x41,0x61,0x69,0x51};
    if (phase>=W04SegDataCount || avail<3 || p[0]!=0x8e) return 0;
    unsigned i=order[phase];
    return p[1]==modrm[i] && (unsigned)p[2]==0x16+2*i && (i!=5 || (avail>=4 && p[3]==0xc3))?i:0;
}
/** A receipt for the final pair validates the same two stack states as the ordinary near-RET verifier. */
static inline int w04_seg_pair(unsigned long long frame,unsigned long long rsp,unsigned long long pushed,
    unsigned long long caller,unsigned long long rip,unsigned long long after,unsigned shadow)
{
    return frame<=0xffffffffu && rsp==frame && pushed==caller && rip==caller && after==frame+8 && !(shadow&1);
}
#endif
