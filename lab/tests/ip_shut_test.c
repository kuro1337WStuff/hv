/** @file Host test of firmware/ip_shut.h: which device, bridges and memory ranges are closed on
 * machines made here as lists of PCI functions. The first machine has the places, classes and bus
 * numbers of the bench (trial 447).
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_shut_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_shut.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }
#define PLACE(bus, device, function) ((uint32_t)(bus) << 8 | (uint32_t)(device) << 3 | (uint32_t)(function))

/* ---- machines ---- */
static IpNetList l;
static IpNetFunction *add(uint32_t place, uint32_t class_code)
{
    IpNetFunction *f = &l.f[l.count++];
    memset(f, 0, sizeof *f);
    f->at = place << 8;
    f->id = 0x12345678;
    f->class_code = class_code << 16;
    return f;
}
static IpNetFunction *bridge(uint32_t place, uint32_t below, uint32_t last)
{
    IpNetFunction *f = add(place, 0x0604);
    f->header = 1;
    f->buses = last << 16 | below << 8 | place >> 8;
    return f;
}
/** @param ports functions of the device 0:16, of which `own` leads to the USB controller. */
static void bench(uint32_t ports, uint32_t own)
{
    memset(&l, 0, sizeof l);
    add(PLACE(0, 0, 0), 0x0600);
    bridge(PLACE(0, 0x11, 0), 2, 2);
    for (uint32_t n = 0; n < ports; ++n) bridge(PLACE(0, 0x16, n), n == own ? 0x0b : 0x10 + n, n == own ? 0x0b : 0x10 + n);
    add(PLACE(2, 0, 0), 0x0c03);
    add(PLACE(2, 1, 0), 0x0403);
    add(PLACE(2, 2, 0), 0x0c03);
    add(PLACE(0x0b, 0, 0), 0x0c03);
}

static void check_choice(void)
{
    IpShut s;
    bench(1, 0); /* the port is the only function of its device */
    CHECK(!ip_shut_class(&l, 0x0c03, 0, &s));
    CHECK(s.places == 2 && s.place[0].at == PLACE(0x0b, 0, 0) && s.place[1].at == PLACE(0, 0x16, 0));
    CHECK(!s.bridges && !s.ranges);
    for (uint32_t n = 0; n < 8; ++n) CHECK(ip_shut_place(&s, PLACE(0x0b, 0, n)) && ip_shut_place(&s, PLACE(0, 0x16, n)));
    CHECK(!ip_shut_place(&s, PLACE(2, 0, 0)) && !ip_shut_place(&s, PLACE(0, 0x11, 0)));
    CHECK(!ip_shut_place(&s, PLACE(0x0b, 1, 0)) && !ip_shut_place(&s, PLACE(0, 0x15, 0)));

    bench(8, 1); /* one function of several goes alone */
    CHECK(!ip_shut_class(&l, 0x0c03, 0, &s) && s.places == 2 && s.place[1].at == PLACE(0, 0x16, 0));
    for (uint32_t n = 0; n < 8; ++n) CHECK(ip_shut_place(&s, PLACE(0, 0x16, n)) == (n == 1));

    memset(&s, 0x5a, sizeof s);
    const IpShut before = s;
    bench(8, 0); /* function 0 of several */
    CHECK(is(ip_shut_class(&l, 0x0c03, 0, &s), "LINK NOT ALONE") && !memcmp(&s, &before, sizeof s));
    CHECK(is(ip_shut_class(&l, 0x0403, 0, &s), "LINK NOT ALONE") && !memcmp(&s, &before, sizeof s));
    CHECK(is(ip_shut_class(&l, 0x0200, 0, &s), "LINK NO DEVICE") && !memcmp(&s, &before, sizeof s));
    CHECK(is(ip_shut_class(&l, 0x0604, 0, &s), "LINK NO DEVICE")); /* a bridge is no device to choose */

    CHECK(!ip_shut_class(&l, 0x0403, 1, &s)); /* the test's word: the bridge stays, and is on the way */
    CHECK(s.places == 1 && s.place[0].at == PLACE(2, 1, 0) && s.bridges == 1 && s.bridge[0] == PLACE(0, 0x11, 0));
    CHECK(!ip_shut_place(&s, PLACE(0, 0x11, 0)));

    bench(1, 0); /* another function in the device itself, also where the bridge may stay visible */
    add(PLACE(0x0b, 0, 1), 0x0200);
    CHECK(is(ip_shut_way(&l, PLACE(0x0b, 0, 0) << 8, 0, &s), "LINK NOT ALONE"));
    CHECK(is(ip_shut_way(&l, PLACE(0x0b, 0, 0) << 8, 1, &s), "LINK NOT ALONE"));

    bench(1, 0); /* on the root bus there is no bridge to close */
    add(PLACE(0, 3, 0), 0x0200);
    CHECK(!ip_shut_class(&l, 0x0200, 0, &s) && s.places == 1 && !s.bridges && s.place[0].at == PLACE(0, 3, 0));
}

/** A port behind a switch: 0:2.1 to bus 3, 3:0.0 to 4, 4:5.0 to 6, the device 6:0.0. */
static void deep(void)
{
    memset(&l, 0, sizeof l);
    bridge(PLACE(0, 2, 1), 3, 9);
    bridge(PLACE(3, 0, 0), 4, 9);
    bridge(PLACE(4, 4, 0), 5, 5);
    bridge(PLACE(4, 5, 0), 6, 6);
    add(PLACE(5, 0, 0), 0x0108);
    add(PLACE(6, 0, 0), 0x0200);
}
static void check_way(void)
{
    IpShut s;
    deep();
    CHECK(!ip_shut_class(&l, 0x0200, 0, &s) && s.places == 2 && s.place[1].at == PLACE(4, 5, 0));
    CHECK(ip_shut_bridge(&s, PLACE(3, 0, 0)) && ip_shut_bridge(&s, PLACE(0, 2, 1)));
    CHECK(!ip_shut_bridge(&s, PLACE(0, 2, 0)) && !ip_shut_bridge(&s, PLACE(4, 5, 0)) && !ip_shut_bridge(&s, PLACE(4, 4, 0)));
    CHECK(s.bridges == 2 && s.bridge[0] == PLACE(3, 0, 0) && s.bridge[1] == PLACE(0, 2, 1));
    CHECK(*ip_shut_bridge(&s, PLACE(3, 0, 0)) == 0x090403 && *ip_shut_bridge(&s, PLACE(0, 2, 1)) == 0x090300);
    CHECK(!ip_shut_place(&s, PLACE(3, 0, 0)) && !ip_shut_place(&s, PLACE(0, 2, 1)) && !ip_shut_place(&s, PLACE(4, 4, 0)));
    deep(); l.f[1].buses = 9u << 16 | 7 << 8 | 3; /* nobody names bus 4 */
    CHECK(is(ip_shut_class(&l, 0x0200, 0, &s), "LINK WAY"));
    deep(); l.f[3].buses = 5u << 16 | 6 << 8 | 4; /* the last bus below the first */
    CHECK(is(ip_shut_class(&l, 0x0200, 0, &s), "LINK WAY"));
    deep(); l.f[2].buses = l.f[3].buses; /* two bridges to one bus */
    CHECK(is(ip_shut_class(&l, 0x0200, 0, &s), "LINK WAY"));
    deep(); l.lost = 1; /* a function that nobody has looked at */
    CHECK(is(ip_shut_class(&l, 0x0200, 0, &s), "LINK WAY"));
}

/** By vendor and device ID, as on a real machine. */
static void check_device(void)
{
    const uint32_t id = 0x10d38086;
    IpShut s;
    memset(&s, 0x5a, sizeof s);
    const IpShut before = s;
    deep(); /* a network port is there, but not this one */
    CHECK(is(ip_shut_device(&l, id, &s), "LINK NO DEVICE") && !memcmp(&s, &before, sizeof s));
    l.f[4].id = id; /* the ID of something that is no network port */
    CHECK(is(ip_shut_device(&l, id, &s), "LINK NO DEVICE") && !memcmp(&s, &before, sizeof s));
    deep(); l.f[5].id = id;
    CHECK(!ip_shut_device(&l, id, &s) && s.places == 2 && s.place[0].at == PLACE(6, 0, 0) && s.place[1].at == PLACE(4, 5, 0));
    CHECK(is(ip_shut_device(&l, 0x808610d3, &s), "LINK NO DEVICE")); /* the two halves the other way round */
    /* a port with another ID in front of it is not taken, though its class fits */
    memset(&l, 0, sizeof l);
    add(PLACE(0, 3, 0), 0x0200);
    add(PLACE(0, 4, 0), 0x0200)->id = id;
    CHECK(!ip_shut_device(&l, id, &s) && s.places == 1 && s.place[0].at == PLACE(0, 4, 0));
    s = before;
    add(PLACE(0, 5, 0), 0x0200)->id = id; /* and a second one of the same kind */
    CHECK(is(ip_shut_device(&l, id, &s), "LINK TWO DEVICES") && !memcmp(&s, &before, sizeof s));
    deep(); l.f[5].id = id; add(PLACE(6, 1, 0), 0x0108); /* it shares the bridge above it */
    CHECK(is(ip_shut_device(&l, id, &s), "LINK NOT ALONE") && !memcmp(&s, &before, sizeof s));
}

static void check_ranges(void)
{
    const uint64_t reach = UINT64_C(1) << 40;
    IpNetRange r = {0xfe200000u, 0x20000, 0};
    IpShut s;
    bench(1, 0);
    CHECK(!ip_shut_class(&l, 0x0c03, 0, &s) && !ip_shut_by_memory(&s, 0xfe200000u));
    CHECK(!ip_shut_range(&s, &r, reach) && s.ranges == 1);
    CHECK(ip_shut_by_memory(&s, 0xfe200000u) && ip_shut_by_memory(&s, 0xfe21ffffu));
    CHECK(!ip_shut_by_memory(&s, 0xfe1fffffu) && !ip_shut_by_memory(&s, 0xfe220000u));
    CHECK(is(ip_shut_range(&s, &r, reach), "LINK RANGE") && s.ranges == 1); /* twice */

    static const IpNetRange bad[] = {
        {0x400000, 0x1000, 2},                     /* buses */
        {0x400000, 0x800, 0}, {0x400800, 0x1000, 0}, /* a part of a page */
        {0, 0x1000, 0}, {0x400000, 0, 0},          /* no address, no size */
        {UINT64_C(1) << 40, 0x1000, 0},            /* behind the map */
        {(UINT64_C(1) << 40) - 0x1000, 0x2000, 0}, /* over its end */
        {UINT64_C(0xfffffffffffff000), 0x2000, 0}, /* over the end of all addresses */
        {0xfe21f000u, 0x1000, 0}, {0xfe1ff000u, 0x2000, 0}};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) CHECK(is(ip_shut_range(&s, &bad[i], reach), "LINK RANGE") && s.ranges == 1);
    const IpNetRange ports = {0x4000, 0x20, 1};    /* closed by the command register: nothing to record */
    CHECK(!ip_shut_range(&s, &ports, reach) && s.ranges == 1 && !ip_shut_by_memory(&s, 0x4000));
    r.base = reach - 0x1000; r.bytes = 0x1000;     /* the last page of the map */
    CHECK(!ip_shut_range(&s, &r, reach) && s.ranges == 2);

    IpNetRange other = {0xfe21f800u, 0x100, 0};    /* a neighbour, also one smaller than a page */
    CHECK(is(ip_shut_other(&s, &other), "LINK RANGE"));
    other.kind = 1; CHECK(!ip_shut_other(&s, &other));
    other.kind = 0; other.base = 0xfe220000u; CHECK(!ip_shut_other(&s, &other));
    other.base = 0xfe1fff00u; CHECK(!ip_shut_other(&s, &other));
    other.bytes = 0x101; CHECK(is(ip_shut_other(&s, &other), "LINK RANGE"));

    while (s.ranges < IpShutRanges) { r.base -= 0x10000; CHECK(!ip_shut_range(&s, &r, reach)); }
    r.base -= 0x10000;
    CHECK(is(ip_shut_range(&s, &r, reach), "LINK RANGE") && s.ranges == IpShutRanges);

    CHECK(!ip_shut_rom(0) && !ip_shut_rom(0xfe300000u) && !ip_shut_rom(0xffffffffu));
    CHECK(is(ip_shut_rom(0xfe300001u), "LINK RANGE"));
}

/** The registers of a function whose ranges are fc010000h and, above 4 GiB, 4_fe200000h. */
static void check_bars(void)
{
    const uint64_t reach = UINT64_C(1) << 40;
    const IpNetRange low = {0xfc010000u, 0x4000, 0}, high = {UINT64_C(0x4fe200000), 0x20000, 0};
    IpShut s;
    bench(1, 0);
    CHECK(!ip_shut_class(&l, 0x0c03, 0, &s) && !ip_shut_range(&s, &low, reach) && !ip_shut_range(&s, &high, reach));
    uint32_t bar[6] = {0xfc010000u, 0xfe20000cu, 4, 0, 0, 0};
    CHECK(!ip_shut_bars(&s, bar, 6) && !ip_shut_bars(&s, bar, 3));
    CHECK(is(ip_shut_bars(&s, bar, 2), "LINK RANGE")); /* the upper half would be behind the last one */
    bar[2] = 5; CHECK(is(ip_shut_bars(&s, bar, 6), "LINK RANGE")); bar[2] = 4;
    bar[1] = 0xfe200008u; CHECK(is(ip_shut_bars(&s, bar, 6), "LINK RANGE")); bar[1] = 0xfe20000cu; /* 32 bits */
    static const uint32_t bad[] = {0xfc020000u,             /* the firmware did not name it */
                                   0xfc011000u,             /* inside a closed range, but not its base */
                                   0x2003, 0xffffffffu,     /* neither kind; a function that is gone */
                                   8, 4};                   /* a register that is there and has no address */
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i)
        for (unsigned at = 0; at < 6; ++at) {
            uint32_t one[6] = {0};
            one[at] = bad[i];
            CHECK(is(ip_shut_bars(&s, one, 6), "LINK RANGE"));
        }
    for (unsigned at = 0; at < 6; ++at) { /* I/O ports, with an address and without: of the device only */
        uint32_t one[6] = {0};
        one[at] = 0x4001; CHECK(!ip_shut_bars(&s, one, 6));
        one[at] = 1; CHECK(!ip_shut_bars(&s, one, 6));
        if (at < 2) CHECK(is(ip_shut_bars(&s, one, 2), "LINK RANGE"));
    }
    bar[3] = 0x4001; CHECK(!ip_shut_bars(&s, bar, 6)); /* beside its memory ranges */
    const uint32_t none[6] = {0};
    CHECK(!ip_shut_bars(&s, none, 6));
}

int main(void)
{
    check_choice();
    check_way();
    check_device();
    check_ranges();
    check_bars();
    if (failures) return 1;
    puts("ip_shut: all checks passed");
    return 0;
}
