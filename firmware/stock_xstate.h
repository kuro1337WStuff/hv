/** @file Standard-format XSAVE storage for a single stopped stock BSP.
 * AMD APM vol. 2 §11.5; vol. 4 XSAVE/XRSTOR. These are L1-private state
 * banks, never the guest's XSAVE area or an address obtained from the VMCB.
 */
#ifndef HV_STOCK_XSTATE_H
#define HV_STOCK_XSTATE_H
#include <stdint.h>
#include "vcpu_fp_image.h"

typedef struct {
    _Alignas(64) FpImage legacy;
    uint64_t present, compact, reserved[6];
    uint8_t extended[4096-576];
} StockXstatePage;
typedef struct { StockXstatePage host, guest; } StockXstatePair;
_Static_assert(sizeof(StockXstatePage)==4096 && _Alignof(StockXstatePage)==64 &&
               offsetof(StockXstatePage,present)==512 && offsetof(StockXstatePage,extended)==576 &&
               offsetof(StockXstatePair,guest)==4096, "standard XSAVE page ABI");

/** Check CPUID.D.0 and actual XCR0 after confirming AMD, XSAVE, OSXSAVE,
 * and Fn8000_0008.EBX[2] (defined error-pointer save and restore). Keep
 * every enabled user component, not just the advertised guest subset. No
 * supervisor state or non-vector XCR0 components in this first profile. */
static inline int stock_xstate_shape(uint64_t supported, uint64_t active, unsigned bytes)
{
    /* Legacy+header, plus at least 256 YMM-high bytes, then 64 opmask,
     * 512 ZMM-high and 1024 high-register bytes for the AVX-512 cohort. */
    unsigned minimum=active==3?576u:active==7?832u:2432u;
    if (active==0xe7 && bytes==576u) return !(active&~supported);
    return (active==3 || active==7 || active==0xe7) && !(active&~supported) &&
           bytes>=minimum && bytes<=sizeof(StockXstatePage);
}

#ifdef _MSC_VER
/** Local read-only capability probe. Return the active standard-area byte
 * count, or zero without executing XGETBV when its prerequisites are absent.
 * Run on the actual L1 BSP. A development process cannot admit an L1. */
static inline unsigned stock_xstate_cpu_bytes(void)
{
    int r[4];
    __cpuid(r,0);
    if ((unsigned)r[0]<0xd || r[1]!=0x68747541 || r[3]!=0x69746e65 || r[2]!=0x444d4163) return 0;
    __cpuid(r,1);
    if (((unsigned)r[2]&(3u<<26))!=(3u<<26) || ((unsigned)r[3]&0x07000001u)!=0x07000001u) return 0;
    __cpuid(r,(int)0x80000000u);
    if ((unsigned)r[0]<0x80000008u) return 0;
    __cpuid(r,(int)0x80000008u);
    if (!(r[1]&4)) {
        int v[4]; __cpuid(v,0x40000000);
        if (v[1]!=0x61774d56 || v[2]!=0x4d566572 || v[3]!=0x65726177) return 0;
    }
    __cpuidex(r,0xd,0);
    uint64_t supported=((uint64_t)(uint32_t)r[3]<<32)|(uint32_t)r[0];
    return stock_xstate_shape(supported,_xgetbv(0),(unsigned)r[1])?(unsigned)r[1]:0;
}
#endif

/** Initialize both private pages once, before any entry. Standard XRSTOR
 * reads MXCSR even when the SSE state bit is absent. Explicitly restore a
 * RESET x87 bank (not FINIT) and initialize all enabled upper lanes. AMD
 * APM vol. 2 Table 14-3: all eight FPRs hold zero, not empty values; the
 * abridged FTW therefore has all bits set for the full tag word 5555h.
 * Never use on resume (that would discard the guest's live state). */
static inline void stock_xstate_cold(StockXstatePair *pair)
{
#ifdef _MSC_VER
    __stosb((unsigned char *)pair,0,sizeof(*pair));
#else
    memset(pair,0,sizeof(*pair));
#endif
    pair->guest.legacy.cw=0x0040;
    pair->guest.legacy.tw=0xff;
    pair->guest.legacy.mx=0x1f80;
    pair->guest.present=3;
}
#endif
