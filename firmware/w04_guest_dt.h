/** @file w04_guest_dt.h Bounded Windows descriptor-context restore. No host descriptor operands. */
#ifndef HV_W04_GUEST_DT_H
#define HV_W04_GUEST_DT_H
#include "w04_stage_context.h"
#ifdef HV_W04_SEGMENT_STATE
#include "w04_segment_state.h"
#endif
enum { W04DtEntry=0x14b040,W04DtLocal=0x14b047,W04DtFar=0x14b05c,W04DtCaller=0x10dc5a,
       W04DtWrites=(1u<<10)|(1u<<11), W04DtLocalWrite=1u<<12 };
typedef struct {
    unsigned long long base[2], context, far_ip, far_cs;
    unsigned limit[2], frame, trapped, sampled, loaded, survived, nrip[2], local_seen, selector, local_after, far_seen;
#ifdef HV_W04_FIRMWARE_GDT
    unsigned firmware_gdt; /**< Full flash span, original guest table and current two-stage read permissions verified. */
    unsigned firmware_walk_error; /**< W04Root or W02Walk denial, never a guest physical address. */
#ifdef HV_W04_SEGMENT_RESTORE
    unsigned seg_landing, seg_count, seg_return, seg_index, seg_operand;
    unsigned far_attr, far_attr_seen; /**< Live guest descriptor attributes, not an offline firmware observation. */
#ifdef HV_W04_SEGMENT_STATE
    W04SegState state; /**< One bounded receipt from the most recent segment #DB, never an admission by itself. */
#endif
#endif
#endif
} W04GuestDt;
/** Match the two unprefixed memory instructions in this measured leaf, and only their validated
 * context slots. DEPTH and a checked guest return word establish the call frame on the runtime side. */
static inline int w04_dt_form(unsigned which,const unsigned char *p,unsigned avail)
{
    if (which>1 || avail<3+which || p[0]!=0x0f || p[1]!=1) return 0;
    return which?(p[2]==0x59 && p[3]==10):p[2]==0x11;
}
static inline int w04_dt_context(unsigned long long slot,unsigned long long rcx,unsigned long long ea,unsigned which)
{
    return which<2 && slot<=0xffffffffull-31 && rcx==slot+12 && ea==rcx+10*which;
}
/** Table 15-7: this exit happens before operand memory access. Only the independently bounded
 * subsequent read establishes the ten-byte operand. EXITINFO1 is not a descriptor address. */
static inline int w04_dt_receipt(unsigned which,unsigned cpl,unsigned mask,unsigned long long pc,
    unsigned long long rip,unsigned long long nrip,unsigned long long code)
{
    return which<2 && !cpl && (mask&W04DtWrites)==W04DtWrites && pc<=0xfffffffbu &&
           rip==pc && nrip==pc+3+which && code==(which?0x6aull:0x6bull);
}
/** Table limits are inclusive. The caller separately checks every page's identity and exact owned NPT backing. */
static inline int w04_dt_extent(unsigned long long base,unsigned limit,unsigned long long ram_end)
{
    return limit<=0xffff && base<ram_end && limit<ram_end-base;
}
static inline int w04_dt_local(const unsigned char *p,unsigned avail,unsigned selector,unsigned captured,unsigned live)
{
    return avail>=4 && p[0]==0x0f && !p[1] && p[2]==0x51 && p[3]==20 && !selector && !captured && !live;
}
#endif
