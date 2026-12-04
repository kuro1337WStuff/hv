/** @file w04_segment_limit.h Byte-limit interpretation for admitted guest CS/data descriptors only.
 * The VMCB limit is already expanded. Never derive its value from VMCB.G or rewrite the VMCB. */
#ifndef HV_W04_SEGMENT_LIMIT_H
#define HV_W04_SEGMENT_LIMIT_H
/** APM vol. 2 §§4.7.1, 4.12, Table B-2: bits 51:48 and 15:0 form the unsigned limit;
 * scale ONLY the descriptor. The result is an inclusive last byte, not a segment size. */
static inline unsigned w04_limit_bytes(unsigned long long entry)
{
    unsigned limit=(unsigned)(entry&0xffffu)|(unsigned)((entry>>32)&0xf0000u);
    return entry&(1ull<<55)?(limit<<12)|0xfffu:limit;
}
/** Fixed screen word: selector in [63:48], *raw* attributes [47:32], full byte limit [31:0]. */
static inline unsigned long long w04_limit_word(unsigned selector,unsigned attr,unsigned limit)
{
    return ((unsigned long long)selector<<48)|((unsigned long long)attr<<32)|limit;
}
typedef struct { unsigned long long source, before, after; } W04SegLimitRecord;
#endif
