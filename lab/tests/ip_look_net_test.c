/** @file Host test of firmware/ip_look_net.h: the way from a network controller to its root bus,
 * what is beside it, its link and its ranges, with bridges and lists that lie.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_look_net_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_look_net.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

static IpNetList list;
static uint32_t place(uint32_t bus, uint32_t device, uint32_t function) { return bus << 16 | device << 11 | function << 8; }
static uint32_t add(uint32_t at, uint32_t class_code, uint32_t header, uint32_t buses)
{
    IpLookFunction f;
    memset(&f, 0, sizeof f);
    f.at = at;
    f.reg[0] = 0x00011d6au;
    f.reg[2] = class_code;
    f.reg[3] = header << 16;
    f.reg[6] = buses;
    ip_net_note(&list, &f);
    return list.count - 1;
}
/** Root port 0:2.1 to bus 1, a switch to bus 3, the controller at 3:0.0; a disk at 0:3.0. */
static void tree(void)
{
    memset(&list, 0, sizeof list);
    add(place(0, 0, 0), 0x06000000, 0, 0);
    add(place(0, 2, 1), 0x06040000, 1, 0x00030100);
    add(place(1, 0, 0), 0x06040000, 0x81, 0x00030201);
    add(place(2, 4, 0), 0x06040000, 1, 0x00030302);
    add(place(3, 0, 0), 0x02000003, 0, 0);
    add(place(0, 3, 0), 0x01060100, 0, 0);
}

static void check_way(void)
{
    uint32_t way[IpNetWay], names[IpNetNames], bridges, count = 9;
    const uint32_t at = place(3, 0, 0);
    tree();
    CHECK(ip_net_is(&list.f[4]) && !ip_net_is(&list.f[1]) && !ip_net_is(&list.f[5]));
    CHECK(!ip_net_way(&list, at, way, &bridges) && bridges == 3 && way[0] == 3 && way[1] == 2 && way[2] == 1);
    for (uint32_t i = 0; i < bridges; ++i) CHECK(!ip_net_beside(&list, way[i], at, way, bridges, names));
    CHECK(ip_net_shared(&list, at, way, bridges, names, &count) == 3 && !count); /* alone up to the root bus */
    const uint32_t higher = add(place(2, 5, 0), 0x0c033000, 0, 0); /* alone behind the nearest bridge only */
    CHECK(ip_net_shared(&list, at, way, bridges, names, &count) == 1 && count == 1 && names[0] == higher);
    tree();
    CHECK(!ip_net_way(&list, place(0, 5, 0), way, &bridges) && !bridges); /* on the root bus */
    CHECK(!ip_net_way(&list, place(0x40, 5, 0), way, &bridges) && !bridges); /* on another root bus */

    /* Another function of the same device, and a device behind the switch only. */
    const uint32_t second = add(place(3, 0, 1), 0x02000003, 0, 0), other = add(place(2, 5, 0), 0x0c033000, 0, 0);
    CHECK(!ip_net_way(&list, at, way, &bridges) && bridges == 3);
    CHECK(ip_net_beside(&list, way[0], at, way, bridges, names) == 1 && names[0] == second);
    CHECK(ip_net_beside(&list, way[2], at, way, bridges, names) == 2 && names[1] == other);
    CHECK(ip_net_shared(&list, at, way, bridges, names, &count) == 0 && count == 1 && names[0] == second);
    CHECK(ip_net_siblings(&list, at) == 3 && ip_net_siblings(&list, place(0, 2, 1)) == 2);
    for (uint32_t i = 0; i < IpNetNames; ++i) add(place(3, 1 + i, 0), 0x01000000, 0, 0);
    names[IpNetNames - 1] = 0;
    CHECK(ip_net_beside(&list, way[0], at, way, bridges, names) == IpNetNames + 1 && names[IpNetNames - 1]);

    tree(); add(place(0, 7, 0), 0x06040000, 1, 0x00030300);
    CHECK(is(ip_net_way(&list, at, way, &bridges), "TWO BRIDGES"));
    tree(); list.f[3].buses = 0x00020302; /* ends in front of its own bus */
    CHECK(is(ip_net_way(&list, at, way, &bridges), "BUS NUMBERS"));
    tree(); list.f[3].at = at; /* names the bus it is on */
    CHECK(is(ip_net_way(&list, at, way, &bridges), "BUS NUMBERS"));
    memset(&list, 0, sizeof list);
    for (uint32_t bus = 0; bus < IpNetWay + 1; ++bus) add(place(bus, 0, 0), 0x06040000, 1, 0x00ff0000 | (bus + 1) << 8 | bus);
    CHECK(is(ip_net_way(&list, place(IpNetWay + 1, 0, 0), way, &bridges), "WAY TOO LONG") && bridges == IpNetWay);
    CHECK(!ip_net_way(&list, place(IpNetWay, 0, 0), way, &bridges) && bridges == IpNetWay);
    memset(&list, 0, sizeof list);
    for (uint32_t i = 0; i < IpNetFunctions + 2; ++i) add(place(i >> 5, i & 31, 0), 0, 0, 0);
    CHECK(list.count == IpNetFunctions && list.lost == 2 && is(ip_net_way(&list, at, way, &bridges), "LIST CUT"));
}

static uint32_t reg[64], outside;
static uint32_t config(void *ctx, uint32_t address)
{
    (void)ctx;
    if (address >> 8 != 0x000211 || address & 3) { ++outside; return 0xffffffffu; }
    return reg[(address & 0xff) / 4];
}
static void check_express(void)
{
    reg[0x70 / 4] = 0x01420010u;
    reg[0x80 / 4] = 0x20230000u;
    IpNetExpress e = ip_net_express(config, 0, place(2, 2, 1), 0x70);
    CHECK(e.there && e.type == 4 && e.speed == 3 && e.width == 2 && e.active);
    reg[0x80 / 4] = 0x0011ffffu; /* the control half does not count */
    e = ip_net_express(config, 0, place(2, 2, 1), 0x70);
    CHECK(e.speed == 1 && e.width == 1 && !e.active);
    CHECK(!ip_net_express(config, 0, place(2, 2, 1), 0).there && !ip_net_express(config, 0, place(2, 2, 1), 0xf0).there);
    CHECK(ip_net_express(config, 0, place(2, 2, 1), 0xec).there && !outside);
}

static uint8_t bars[46 * (IpNetRanges + 1) + 2];
static void bar(unsigned n, uint8_t kind, uint64_t base, uint64_t bytes)
{
    uint8_t *d = bars + 46 * n;
    memset(d, 0, 46);
    d[0] = 0x8a;
    d[1] = 0x2b;
    d[3] = kind;
    for (unsigned i = 0; i < 8; ++i) {
        d[0x0e + i] = (uint8_t)(base >> (8 * i));
        d[0x26 + i] = (uint8_t)(bytes >> (8 * i));
    }
    d[46] = 0x79;
}
static void check_ranges(void)
{
    IpNetRange r[IpNetRanges];
    uint32_t count = 9;
    CHECK(is(ip_net_ranges(0, r, &count), "NO LIST") && !count);
    bar(0, 0, UINT64_C(0x12f0000000), 0x400000);
    bar(1, 1, 0xe000, 0x20);
    CHECK(!ip_net_ranges(bars, r, &count) && count == 2);
    CHECK(r[0].kind == 0 && r[0].base == UINT64_C(0x12f0000000) && r[0].bytes == 0x400000 && r[1].kind == 1 && r[1].bytes == 0x20);
    bars[46] = 0x8b;
    CHECK(is(ip_net_ranges(bars, r, &count), "BAR DESCRIPTOR") && count == 1);
    bars[46] = 0x8a; bars[47] = 0x2a; /* another length: the next one would be read at a wrong place */
    CHECK(is(ip_net_ranges(bars, r, &count), "BAR DESCRIPTOR") && count == 1);
    bar(1, 3, 0, 0);
    CHECK(is(ip_net_ranges(bars, r, &count), "BAR DESCRIPTOR"));
    for (unsigned i = 0; i < IpNetRanges; ++i) bar(i, 0, i, 1);
    CHECK(!ip_net_ranges(bars, r, &count) && count == IpNetRanges);
    bar(IpNetRanges, 0, 0, 1);
    CHECK(is(ip_net_ranges(bars, r, &count), "BAR LIST CUT") && count == IpNetRanges);
    bars[0] = 0x79;
    CHECK(!ip_net_ranges(bars, r, &count) && !count);
}

int main(void)
{
    check_way();
    check_express();
    check_ranges();
    if (failures) { printf("ip_look_net_test: %d FAILED\n", failures); return 1; }
    printf("ip_look_net_test: ok\n");
    return 0;
}
