/** @file Host test of firmware/ip_look_shut.h: that the place of a refusal is the one ip_shut_way()
 * refused for, which registers are read, and HEST tables that name a port, all ports, or lie.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_look_shut_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/ip_look_shut.h"
#include "../../firmware/ip_shut.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

static IpNetList list;
static uint32_t place(uint32_t bus, uint32_t device, uint32_t function) { return bus << 16 | device << 11 | function << 8; }
static uint32_t add(uint32_t at, uint32_t header, uint32_t buses)
{
    IpLookFunction f;
    memset(&f, 0, sizeof f);
    f.at = at;
    f.reg[2] = header ? 0x06040000 : 0x02000000;
    f.reg[3] = header << 16;
    f.reg[6] = buses;
    ip_net_note(&list, &f);
    return list.count - 1;
}
/** Bridge 0:2.1, bridge 1:0.0, the port at 2:0.0. */
static void tree(void)
{
    memset(&list, 0, sizeof list);
    add(place(0, 2, 1), 1, 0x00020100);
    add(place(1, 0, 0), 1, 0x00020201);
    add(place(2, 0, 0), 0, 0);
}
/** Ask the rule, which has to refuse with `name`, and then for the place. */
static IpLookShut refused(uint32_t at, const char *name)
{
    static IpShut s;
    CHECK(is(ip_shut_way(&list, at, 0, &s), name));
    return ip_look_shut_way(&list, at);
}
static void check_way(void)
{
    static IpShut s;
    const uint32_t at = place(2, 0, 0);
    tree();
    CHECK(!ip_shut_way(&list, at, 0, &s));

    list.f[1].buses = 0x00010201; /* ends in front of its own bus */
    IpLookShut f = refused(at, "LINK WAY");
    CHECK(is(f.name, "BUS NUMBERS") && f.at == at && f.value == 0);
    tree(); list.f[0].buses = 0x00000100; /* the second one, so the first is where it ends */
    f = refused(at, "LINK WAY");
    CHECK(is(f.name, "BUS NUMBERS") && f.at == place(1, 0, 0) && f.value == 1);
    tree(); list.f[0].buses = 0x00050500; /* nothing leads to bus 1 */
    f = refused(at, "LINK WAY");
    CHECK(is(f.name, "ROOT BUS") && f.at == place(1, 0, 0) && f.value == 1);

    tree(); add(place(2, 0, 3), 0, 0);
    f = refused(at, "LINK NOT ALONE");
    CHECK(is(f.name, "FUNCTIONS") && f.at == at && f.value == 9);
    tree(); add(place(2, 5, 0), 0, 0); add(place(2, 6, 0), 0, 0);
    f = refused(at, "LINK NOT ALONE");
    CHECK(is(f.name, "BESIDE") && f.at == place(1, 0, 0) && f.value == 2);
    tree(); add(place(1, 0, 1), 0, 0); /* the bridge is function 0 of two */
    f = refused(at, "LINK NOT ALONE");
    CHECK(is(f.name, "FUNCTIONS") && f.at == place(1, 0, 0) && f.value == 3);
    memset(&list, 0, sizeof list);
    add(place(0, 5, 0), 0, 0); add(place(0, 5, 1), 0, 0); /* on the root bus, without a bridge */
    f = refused(place(0, 5, 0), "LINK NOT ALONE");
    CHECK(is(f.name, "FUNCTIONS") && f.at == place(0, 5, 0) && f.value == 3);
}

static uint32_t reg[64], outside;
static uint32_t config(void *ctx, uint32_t address)
{
    (void)ctx;
    if (address >> 8 != 0x000211 || address & 3) { ++outside; return 0xffffffffu; }
    return reg[(address & 0xff) / 4];
}
static void check_state(void)
{
    const uint32_t at = place(2, 2, 1);
    for (unsigned i = 0; i < 64; ++i) reg[i] = 0xa5000000u | i << 2;
    reg[0x04 / 4] = 0x00100406u;
    reg[0x30 / 4] = 0xfc000001u;
    reg[0x38 / 4] = 0xfb000000u;
    reg[0x54 / 4] = 0x0000010bu;
    reg[0x78 / 4] = 0x0009281fu;
    reg[0x88 / 4] = 0x00480031u;
    reg[0x8c / 4] = 0x00010007u;
    IpLookState s = ip_look_state(config, 0, at, 0, 0x50, 0x70);
    CHECK(s.rom == 0xfc000001u && s.command == 0x0406 && s.power == 3 && s.control == 0x281f && !s.slot && !s.root);
    s = ip_look_state(config, 0, at, 1, 0x50, 0x70);
    CHECK(s.rom == 0xfb000000u && s.control == 0x281f && s.slot == 0x31 && s.root == 7);
    s = ip_look_state(config, 0, at, 1, 0, 0);
    CHECK(s.power == IpLookNoPower && !s.control && !s.slot && !s.root);
    s = ip_look_state(config, 0, at, 1, 0xfc, 0xe4); /* a register would be behind the end */
    CHECK(s.power == IpLookNoPower && !s.control);
    s = ip_look_state(config, 0, at, 1, 0xf8, 0xe0);
    CHECK(s.power == (0xfcu & 3) && s.control == 0x00e8 && s.root == 0x00fc && !outside);
}

static uint8_t table[1024];
static uint32_t size;
static void entry(uint32_t type, uint32_t bytes)
{
    memset(table + size, 0, bytes);
    table[size] = (uint8_t)type;
    size += bytes;
    ++table[36];
}
static void pci(uint32_t type, uint32_t bytes, uint32_t flags, uint32_t at)
{
    entry(type, bytes);
    uint8_t *e = table + size - bytes;
    e[6] = (uint8_t)flags;
    e[16] = (uint8_t)(at >> 16);
    e[20] = (uint8_t)(at >> 11 & 31);
    e[22] = (uint8_t)(at >> 8 & 7);
}
static void start(void) { memset(table, 0, sizeof table); size = 40; }
/** Walk a copy that ends with the table. */
static const char *walk(IpLookHest *h)
{
    static const uint32_t places[2] = {2u << 16 | 0 << 11 | 0 << 8, 0u << 16 | 2 << 11 | 1 << 8};
    uint8_t *copy = malloc(size);
    if (!copy) exit(1);
    memcpy(copy, table, size);
    const char *why = ip_look_hest(copy, size, places, 2, h);
    free(copy);
    return why;
}
static void check_hest(void)
{
    IpLookHest h;
    start();
    CHECK(!walk(&h) && !h.entries);
    entry(0, 40 + 28 * 2); table[size - 28 * 2 - 40 + 32] = 2;
    entry(1, 48 + 28);     table[size - 28 - 48 + 44] = 1;
    entry(2, 20);
    pci(6, 48, 1, place(0, 2, 1));  /* a bridge of ours, the firmware first */
    pci(7, 44, 0, place(2, 0, 0));  /* the port */
    pci(7, 44, 1, place(2, 0, 1));  /* another function */
    pci(7, 44, 1, place(2, 1, 0));  /* another device */
    pci(8, 56, 1, place(3, 0, 0));  /* another bus */
    pci(8, 56, 3, 0);               /* all bridges */
    entry(9, 64);
    entry(10, 92);
    entry(11, 48);
    entry(12, 30); table[size - 30 + 2] = 30;
    CHECK(!walk(&h) && h.entries == 13 && h.named == 2 && h.global == 1 && h.first == 2);

    start(); pci(7, 44, 0, place(2, 0, 0)); table[size - 44 + 17] = 1; /* another segment */
    CHECK(!walk(&h) && h.entries == 1 && !h.named);
    start(); pci(7, 44, 3, place(2, 0, 0)); /* global: its place does not count */
    CHECK(!walk(&h) && !h.named && h.global == 1 && h.first == 1);

    start(); entry(2, 20); entry(4, 20); /* a reserved type */
    CHECK(is(walk(&h), "HEST ENTRY") && h.entries == 1);
    start(); entry(12, 30); /* its length is 0 */
    CHECK(is(walk(&h), "HEST ENTRY") && !h.entries);
    start(); entry(12, 30); table[42] = 31;
    CHECK(is(walk(&h), "HEST ENTRY"));
    start(); entry(0, 40); table[size - 40 + 32] = 1; /* a bank that is not there */
    CHECK(is(walk(&h), "HEST ENTRY"));
    start(); entry(2, 20); table[36] = 2; /* the count lies */
    CHECK(is(walk(&h), "HEST ENTRY") && h.entries == 1);
    static const uint8_t type[] = {0, 1, 6, 7, 8, 11};
    for (unsigned i = 0; i < sizeof type; ++i)
        for (uint32_t bytes = 1; bytes < 40; ++bytes) { start(); entry(type[i], bytes); CHECK(is(walk(&h), "HEST ENTRY")); }
    start(); size = 39;
    CHECK(is(walk(&h), "HEST ENTRY") && !h.entries);
}

int main(void)
{
    check_way();
    check_state();
    check_hest();
    if (failures) { printf("ip_look_shut_test: %d FAILED\n", failures); return 1; }
    printf("ip_look_shut_test: ok\n");
    return 0;
}
