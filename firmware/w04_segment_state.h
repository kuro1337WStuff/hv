/** @file w04_segment_state.h Full-width comparisons for a single original guest segment-load receipt.
 * No callback, memory operand, or pointer is taken from guest state. Bit numbers are stable runbook IDs. */
#ifndef HV_W04_SEGMENT_STATE_H
#define HV_W04_SEGMENT_STATE_H
#ifdef HV_W04_SEGMENT_LIMIT
#include "w04_segment_limit.h"
#endif
enum W04SegField {
    W04SFlash,W04SLoaded,W04SSurvived,W04SLocal,W04SLdtr,W04SFrame,W04SCaller,W04SRcx,W04SDepth,
    W04SGdtBase,W04SGdtLimit,W04SIdtBase,W04SIdtLimit,W04SCpl,W04SCsRpl,W04SCr0,W04SCr4Mode,
    W04SCsMode,W04SEfer,W04SCr4Floor,W04SCrMask,W04SNpt,W04SNestedRoot,W04SAsid,W04STlb,W04SClean,
    W04SCr3,W04SCsBase,W04SCs,W04SSel,W04SBase,W04SAttr,W04SStackRange,W04SStackIdentity,W04SStackNpt,
    W04STextRange,W04STextIdentity,W04STextNpt,W04SRip,W04SRsp,W04SReturnWord,W04SShadow,W04SEnvironment,
    W04SStackWord,W04SPushed,W04SFrameWidth,W04SPreRsp,
#ifdef HV_W04_SEGMENT_LIMIT
    W04SByteLimit,W04SDescriptor,
#endif
    W04SCount
};
_Static_assert(W04SCount<=64,"segment audit mask width");
typedef struct {
    unsigned long long failed, unavailable, expected, observed, want_ip, want_sp, got_ip, got_sp, pre_base, post_base;
    unsigned site, index, first, pre_sel, post_sel, want_sel, pre_attr, post_attr, want_attr, pre_cpl, post_cpl;
    unsigned far_pre_attr, far_post_attr, far_post_sel, far_post_cpl; /**< Preserve the first CS receipt across later data loads. */
#ifdef HV_W04_SEGMENT_LIMIT
    unsigned attempted, sampled, valid, exited; /**< Actual pre-entry, GDT-read, validation and #DB bitmaps by index. */
    W04SegLimitRecord limits[6];
#endif
} W04SegState;
/** Store all distinct mismatches and the full expected/observed pair for the first one in check order. */
static inline void w04_seg_compare(W04SegState *r,enum W04SegField field,unsigned long long want,unsigned long long got)
{
    if (want==got) return;
    if (!r->failed) { r->first=(unsigned)field; r->expected=want; r->observed=got; }
    r->failed|=1ull<<field;
}
/** APM vol. 2 §15.5.1: on #VMEXIT CS cannot be NULL, hence its P bit is ignored; CPL is a separate
 * VMCB field. Section 4.8.1 says even fields ignored during memory references are loaded: preserve
 * every other comparison for a non-null selector. This never relaxes the live GDT's P or DPL check. */
static inline unsigned w04_seg_exit_mask(unsigned index) { return index?0xfffu:0xf7fu; }
/** Compare full-width landing values and only the guest segment that actually loaded; there is
 * no expected descriptor attribute for a null data selector. A matching RIP is not an admission. */
static inline void w04_seg_exit_fields(W04SegState *r)
{
    w04_seg_compare(r,W04SCpl,0,r->post_cpl);
    w04_seg_compare(r,W04SSel,r->want_sel,r->post_sel);
    w04_seg_compare(r,W04SBase,0,r->post_base);
#ifdef HV_W04_SEGMENT_LIMIT
    if (r->index>=6) {
        w04_seg_compare(r,W04SDescriptor,1,0);
    } else {
        unsigned bit=1u<<r->index;
        const W04SegLimitRecord *rec=&r->limits[r->index];
        if (r->want_sel) {
            /* Do not interpret a missing descriptor, a hole, a null entry, or a receipt for another selector. */
            int source=(r->sampled&r->valid&bit)!=0 && (rec->source>>48)==r->want_sel &&
                       ((rec->source>>32)&0xffffu)==r->want_attr;
            w04_seg_compare(r,W04SDescriptor,1,source);
            if (source) {
                unsigned mask=w04_seg_exit_mask(r->index)&~0x800u;
                w04_seg_compare(r,W04SAttr,r->want_attr&mask,r->post_attr&mask);
                w04_seg_compare(r,W04SByteLimit,(unsigned)rec->source,(unsigned)rec->after);
            }
        } else {
            w04_seg_compare(r,W04SDescriptor,1,r->index!=0 && !((r->sampled|r->valid)&bit));
            /* No GDT row exists for null. AMD vol. 2 §4.5.3 specifies hidden FS/GS is unchanged. */
            if (r->index==3 || r->index==4) {
                w04_seg_compare(r,W04SByteLimit,(unsigned)rec->before,(unsigned)rec->after);
                w04_seg_compare(r,W04SAttr,r->pre_attr&0xfffu,r->post_attr&0xfffu);
            }
        }
    }
#else
    if (r->want_sel) {
        unsigned mask=w04_seg_exit_mask(r->index);
        w04_seg_compare(r,W04SAttr,r->want_attr&mask,r->post_attr&mask);
    }
#endif
    w04_seg_compare(r,W04SRip,r->want_ip,r->got_ip);
    w04_seg_compare(r,W04SRsp,r->want_sp,r->got_sp);
}
#endif
