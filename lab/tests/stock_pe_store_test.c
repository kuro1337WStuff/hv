/** Host-only tests for pinned PEI store-site matching and refusal edges. */
#include <stdio.h>
#define HV_DXE_STATE_HOST_TYPES 1
#include "../../firmware/stock_pe_store_state.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
static int one(void)
{
    const StockPeStoreSite *s=&stock_pe_store_sites[0];
    UINT64 rip=s->base+s->rip_rva, fault=s->base+s->dest_rva;
    CHECK(stock_pe_store_match(s,rip,fault,s->bytes,s->len,0));
    CHECK(!stock_pe_store_match(s,rip+1,fault,s->bytes,s->len,0));
    CHECK(!stock_pe_store_match(s,rip,fault+0x1000,s->bytes,s->len,0));
    CHECK(!stock_pe_store_match(s,rip,fault,s->bytes,s->len,1));
    { UINT8 bad[16]; for (unsigned i=0;i<sizeof(bad);++i) bad[i]=s->bytes[i]; bad[3]^=1;
      CHECK(!stock_pe_store_match(s,rip,fault,bad,s->len,0)); }
    CHECK(!stock_pe_store_match(s,rip,fault,s->bytes,5,0));
    CHECK(stock_pe_store_value(s,0x1234)==0x80600c);
    CHECK(stock_pe_store_value(&stock_pe_store_sites[2],0x1122334455667788ull)==0x1122334455667788ull);
    return 0;
}
int main(void) { return one(); }
