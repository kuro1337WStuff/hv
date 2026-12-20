/* Host contract test for the outer-display rate limit
 * (firmware/stock_scanout.h). The header is pure: no VM, device or UEFI.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_scanout_test.c */
#include <stdint.h>
#include <stdio.h>
#include "../../firmware/stock_scanout.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

/* Copies made when the exit path samples the clock every `step_ns` for
 * `span_ns`, using the predicate exactly as stock_scanout does. */
static unsigned copies(uint64_t start_ns, uint64_t step_ns, uint64_t span_ns)
{
    uint64_t last=0;
    unsigned n=0;
    for (uint64_t now=start_ns; now<start_ns+span_ns; now+=step_ns)
        if (stock_scanout_due(last,now)) { last=now; ++n; }
    return n;
}

int main(void)
{
    const uint64_t p=STOCK_SCANOUT_PERIOD_NS, second=UINT64_C(1000000000);
    /* A display period, not an exit-path period: 24 to 120 pictures a second. */
    CHECK(p>=second/120 && p<=second/24);
    /* The first copy is immediate; then none until a whole period has passed. */
    CHECK(stock_scanout_due(0,0) && stock_scanout_due(0,12345));
    CHECK(!stock_scanout_due(1000,1000) && !stock_scanout_due(1000,1000+p-1));
    CHECK(stock_scanout_due(1000,1000+p) && stock_scanout_due(1000,1000+p+1));
    /* A clock that reads earlier than the last copy does not freeze the
     * picture, also where the unsigned difference alone would be small. */
    CHECK(stock_scanout_due(second,second-1) && stock_scanout_due(~UINT64_C(0),5));
    CHECK(!stock_scanout_due(~UINT64_C(0)-10,~UINT64_C(0)));
    /* Dense samples (one every 4,600 ns for a second) give one copy per
     * period, not one per sample; sparse samples (every 50 ms) each copy. */
    { unsigned n=copies(1,4600,second); CHECK(n>=second/p && n<=second/p+1); }
    CHECK(copies(1,50000000,second)==20);
    puts("stock scanout: PASS (first copy at once; one per display period under dense samples; earlier clock still copies)");
    return 0;
}
