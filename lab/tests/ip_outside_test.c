/* Host test of firmware/ip_outside.h: the longest stretches of one processor, as ip_host.h notes them.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_outside_test.c */
#include <stdio.h>
#include "../../firmware/ip_outside.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
static int is(uint64_t stretch, uint64_t ticks, uint64_t code)
{
    return ip_outside_ticks(stretch) == ticks && ip_outside_code(stretch) == code;
}

/** An exit at `at`. It has a window from each tick of `window` to the one behind it, and ends at `end`. */
static void out(IpOutside *o, uint64_t at, const uint64_t *window, unsigned windows, uint64_t end, uint64_t code)
{
    uint64_t dark = o->exited = at;
    for (unsigned i = 0; i < windows; ++i) {
        ip_outside_held(o, window[2 * i] - dark, code);
        dark = window[2 * i + 1];
    }
    ip_outside_held(o, end - dark, code);
    ip_outside_end(o, end, code);
}

int main(void)
{
    static const uint64_t wait[] = {1100, 1150, 1400, 1500, 1600, 1601};
    IpOutside o = {0};
    /* A processor that starts has no exit yet, so its first windows and its first entry count for nothing. */
    ip_outside_held(&o, 900, 0);
    ip_outside_end(&o, 900, 0);
    CHECK(!ip_outside_take(&o.out) && !ip_outside_take(&o.held));

    /* A wait with windows is long outside, and holds only its longest part. */
    out(&o, 1000, wait, 3, 1700, 0x61);
    CHECK(is((uint64_t)o.out, 700, 0x61) && is((uint64_t)o.held, 250, 0x61));
    /* A shorter one behind it changes nothing, whatever its code. The longest of the two may be of two exits. */
    out(&o, 3000, 0, 0, 3249, 0x403);
    CHECK(is((uint64_t)o.out, 700, 0x61) && is((uint64_t)o.held, 250, 0x61));
    out(&o, 4000, 0, 0, 4251, 0x400);
    CHECK(is((uint64_t)o.out, 700, 0x61) && is((uint64_t)o.held, 251, 0x400));

    /* Each question begins anew, and the two do not depend on each other. */
    CHECK(is(ip_outside_take(&o.out), 700, 0x61) && !o.out && is((uint64_t)o.held, 251, 0x400));
    CHECK(is(ip_outside_take(&o.held), 251, 0x400) && !ip_outside_take(&o.held));
    out(&o, 5000, 0, 0, 5003, 0x72);
    CHECK(is(ip_outside_take(&o.out), 3, 0x72) && is(ip_outside_take(&o.held), 3, 0x72));

    /* Ten seconds at 6 GHz, longer than any bound of a wait, and a TSC that wraps. */
    out(&o, 0ull - 5, 0, 0, UINT64_C(60000000000) - 5, 0x7c);
    CHECK(is((uint64_t)o.out, UINT64_C(60000000000), 0x7c) && is((uint64_t)o.held, UINT64_C(60000000000), 0x7c));

    /* It starts anew: what it does until its next exit is none of the last one. */
    o.exited = 0;
    ip_outside_held(&o, UINT64_C(70000000000), 0x5e);
    ip_outside_end(&o, UINT64_C(70000000000), 0x5e);
    CHECK(is((uint64_t)o.out, UINT64_C(60000000000), 0x7c) && is((uint64_t)o.held, UINT64_C(60000000000), 0x7c));
    puts("ip_outside: the longest stretch of each kind is told once, with the code of its own exit");
    return 0;
}
