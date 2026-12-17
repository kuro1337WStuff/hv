/* Host-only x64 MSVC control. Link stock_xstate_roundtrip.asm, not StockSwitch.
 * Exit 77 means actual hardware admission was refused, not a round-trip pass. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
#include "../../firmware/stock_xstate.h"

typedef struct {
    uint32_t lane[5], pad;
    uint64_t guest_st, outer_st;
    uint32_t wide[3][3]; /* guest, outer, cold; opmask, high ZMM7, ZMM16 */
    uint16_t cold_cw, cold_tw;
} Observation;
_Static_assert(offsetof(Observation,guest_st)==24 && offsetof(Observation,outer_st)==32 &&
               offsetof(Observation,wide)==40,"observation ABI");
extern void StockVectorRoundtrip(StockXstatePair *, Observation *, unsigned, StockXstatePage *);
static StockXstatePair banks;
static StockXstatePage outer;
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

int main(void)
{
    CHECK(stock_xstate_shape(0xe7,3,576) && stock_xstate_shape(0xe7,7,832) &&
          stock_xstate_shape(0xe7,0xe7,2688));
    CHECK(!stock_xstate_shape(0xe7,1,576) && !stock_xstate_shape(3,7,832) &&
          !stock_xstate_shape(0x207,0x207,2688) && !stock_xstate_shape(7,7,4097) &&
          !stock_xstate_shape(3,3,512));
    memset(&banks,0xa5,sizeof banks);
    stock_xstate_cold(&banks);
    const uint8_t *g=(const uint8_t *)&banks.guest, *h=(const uint8_t *)&banks.host;
    for (unsigned i=0;i<4096;++i) {
        uint8_t expected=i==0?0x40:i==4?0xff:i==24?0x80:i==25?0x1f:i==512?3:0;
        CHECK(h[i]==0 && g[i]==expected);
    }
    unsigned size=stock_xstate_cpu_bytes();
    if (!size) {
        int r[4]; unsigned osx,erptr=0,area=0; uint64_t active=0;
        __cpuid(r,1); osx=((unsigned)r[2]>>26)&3;
        if (osx==3) { active=_xgetbv(0); __cpuidex(r,0xd,0); area=(unsigned)r[1]; }
        __cpuid(r,(int)0x80000000u);
        if ((unsigned)r[0]>=0x80000008u) { __cpuid(r,(int)0x80000008u); erptr=((unsigned)r[1]>>2)&1; }
        printf("Admission refused; no state switch: XSAVE/OSXSAVE=%u XSAVEERPTR=%u XCR0=%llx bytes=%u\n",
               osx,erptr,(unsigned long long)active,area);
        return 77;
    }
    int r[4]; __cpuid(r,1);
    uint64_t active=_xgetbv(0);
    unsigned tier=(active&4) && ((unsigned)r[2]&(1u<<28));
    __cpuidex(r,7,0);
    if (tier && active==0xe7 && ((unsigned)r[1]&(1u<<16))) tier=2;
    Observation o; memset(&o,0xff,sizeof o);
    StockVectorRoundtrip(&banks,&o,tier,&outer);
    CHECK(o.lane[0]==0 && o.lane[1]==0x12345678 && o.lane[3]==0x76543210);
    CHECK(o.cold_cw==0x40 && o.cold_tw==0xff);
    CHECK(!tier || (o.lane[2]==0x12345678 && o.lane[4]==0x76543210));
    if (tier==2) {
        CHECK(o.wide[0][0]==0x5678 && o.wide[0][1]==0x12345678 && o.wide[0][2]==0x12345678);
        CHECK(o.wide[1][0]==0x3210 && o.wide[1][1]==0x76543210 && o.wide[1][2]==0x76543210);
        CHECK(!o.wide[2][0] && !o.wide[2][1] && !o.wide[2][2]);
    }
    CHECK(o.guest_st==0 && o.outer_st==UINT64_C(0x3ff0000000000000));
    printf("Native user state: %u-byte XSAVE; x87/XMM6 restored; YMM6 upper %s; "
           "K3/ZMM7-high/ZMM16 %s. No VM entry.\n",size,tier?"restored":"not tested",
           tier==2?"cold zero and restored":"not tested");
    return 0;
}
