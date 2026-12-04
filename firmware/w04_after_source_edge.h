/** @file w04_after_source_edge.h Windows caller after the second HandleProtocol RET. */
#ifndef HV_W04_AFTER_SOURCE_EDGE_H
#define HV_W04_AFTER_SOURCE_EDGE_H

enum { W04AfterStart=0x3128a, W04PagesCall=0x312bd, W04PagesReturn=0x312bf,
       W04PagesDxe=0x8130, W04PagesWord=0xa8, W04PagesAddress=0x102000,
       W04AfterSetupSteps=10 };
/* RVAs relative to the second return. The authenticated image has no DIR64
 * fixup in this range. This is a list of boundaries, not executable bytes. */
static const unsigned char w04_after_bound[]={0,3,6,12,16,24,29,41,43,47,51,53};
static inline int w04_after_step(unsigned step, unsigned rva, unsigned length)
{
    return step<=W04AfterSetupSteps && rva==W04AfterStart+(unsigned)w04_after_bound[step] &&
           length==(unsigned)(w04_after_bound[step+1]-w04_after_bound[step]);
}
static inline int w04_after_edge(unsigned step, unsigned before, unsigned after,
                                 unsigned long long pre_rsp, unsigned long long rsp,
                                 unsigned long long rax, unsigned long long flags)
{
    /* Only the verified zero-status return can arm this path. TEST sets ZF;
     * JNZ must actually fall through. NOP does not establish any flags. */
    return step<W04AfterSetupSteps && after>=before && w04_after_step(step,before,after-before) &&
           rsp==pre_rsp && (step>2 || (!rax && (!step || (flags&0x40))));
}
static inline int w04_pages_word(unsigned long long rsp, unsigned long long entry_rsp, unsigned long long ea)
{
    /* The qword cannot overlap the original Windows entry return address. */
    return !(rsp&15) && rsp<entry_rsp && entry_rsp-rsp>=W04PagesWord+8 &&
           ea>=rsp && ea-rsp==W04PagesWord && (ea>>12)==(entry_rsp>>12) && (rsp>>12)==(entry_rsp>>12);
}
static inline int w04_pages_args(unsigned long long rsp, unsigned long long entry_rsp,
                                 unsigned long long rcx, unsigned long long rdx, unsigned long long r8,
                                 unsigned long long r9, unsigned long long initial_address)
{
    return rcx==2 && rdx==2 && r8==1 && w04_pages_word(rsp,entry_rsp,r9) && initial_address==W04PagesAddress;
}
static inline int w04_pages_frame(unsigned long long entry, unsigned long long next,
                                  unsigned long long pre_rsp, unsigned long long rsp,
                                  unsigned long long return_pc, unsigned long long pushed)
{
    return entry && next==entry && pre_rsp>=8 && !(pre_rsp&15) && rsp==pre_rsp-8 && return_pc==pushed;
}
#endif
