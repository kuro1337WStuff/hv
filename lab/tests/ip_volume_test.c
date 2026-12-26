/* Host test of firmware/ip_volume.h. Every set of up to five volumes, with our own
 * at each place or absent, against the rule counted out here another way.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_volume_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_volume.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: failed: %s (n=%u has=%x own=%u)\n",__LINE__,#e,n,has,own); return 1; } } while (0)
enum { Most=5, Untouched=77 };

static int check(unsigned n, unsigned has, unsigned own) /* own == n: not among them */
{
    IpVolume v[Most];
    unsigned holders=0, only=0, pick=Untouched;
    memset(v,0,sizeof v);
    for (unsigned i=0;i<n;++i) {
        v[i].own=(uint8_t)(i==own);
        v[i].has=(uint8_t)(has>>i&1);
        if (v[i].has) { ++holders; only=i; }
    }
    /* Before the drivers are started only two files that nobody chooses between are a refusal. */
    const char *before=ip_volume_before(v,n);
    const int chosen=own<n && (has>>own&1);
    CHECK(!before == (chosen || holders<2));
    CHECK(!before || !strcmp(before,"BOOT MANAGER ON TWO VOLUMES"));
    /* A test guest comes from our own volume, whatever the others have. */
    const char *guest=ip_volume_guest(v,n,&pick);
    CHECK(!guest == chosen && pick==(chosen ? own : Untouched));
    CHECK(!guest || !strcmp(guest,"NO TEST GUEST ON OUR VOLUME"));
    pick=Untouched;
    const char *stop=ip_volume_pick(v,n,&pick);
    if (own<n && (has>>own&1)) { CHECK(!stop && pick==own); return 0; }
    if (holders==1) { CHECK(!stop && pick==only); return 0; }
    CHECK(stop && pick==Untouched);
    CHECK(!strcmp(stop,holders ? "BOOT MANAGER ON TWO VOLUMES" : "NO BOOT MANAGER"));
    return 0;
}

int main(void)
{
    unsigned cases=0;
    for (unsigned n=0;n<=Most;++n)
        for (unsigned has=0;has<1u<<n;++has)
            for (unsigned own=0;own<=n;++own,++cases)
                if (check(n,has,own)) return 1;
    printf("ip_volume: %u sets of volumes passed\n",cases);
    return 0;
}
