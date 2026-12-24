/** @file Host test of firmware/ip_look_link.h: the IOMMU's capability block, C001_0058h, and
 * what the FADT and the FACS say about sleep, with damaged lists and tables.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_look_link_test.c, run without arguments. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_look_link.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- IOMMU ---- */
enum { At = 0x000200 };
static uint32_t reg[64], reads, stray;
static uint32_t config(void *ctx, uint32_t address)
{
    (void)ctx;
    ++reads;
    if ((address & ~0xffu) != At || address & 3) { ++stray; return 0xffffffffu; }
    return reg[(address & 0xff) / 4];
}
static void check_iommu(void)
{
    memset(reg, 0, sizeof reg);
    reg[1] = 0x00100000u;
    reg[0x34 / 4] = 0x40;
    reg[0x40 / 4] = 0x0002500fu; /* the same ID, another type */
    reg[0x50 / 4] = 0x1903640fu; /* type 011b */
    reg[0x54 / 4] = 0xfd203fffu; /* bits 13:1 are no address */
    reg[0x58 / 4] = 0x00000012u;
    IpLinkIommu u = ip_link_iommu(config, 0, At);
    CHECK(u.capability == 0x50 && u.enabled && u.base == UINT64_C(0x12fd200000));
    reg[0x54 / 4] &= ~1u;
    u = ip_link_iommu(config, 0, At);
    CHECK(u.capability == 0x50 && !u.enabled && u.base == UINT64_C(0x12fd200000));
    reg[1] = 0; /* no list */
    CHECK(!ip_link_iommu(config, 0, At).capability);
    reg[1] = 0x00100000u;
    reg[0x50 / 4] = 0x00004005u; /* back to the first: a circle */
    reads = 0;
    CHECK(!ip_link_iommu(config, 0, At).capability && reads <= 2 + IpLinkCaps);
    reg[0x40 / 4] = 0xffffffffu;
    CHECK(!ip_link_iommu(config, 0, At).capability);
    reg[0x40 / 4] = 0x0003f80fu & ~0xff00u; /* a block at the very end has no room for its base */
    reg[0x34 / 4] = 0xf8;
    reg[0xf8 / 4] = 0x0003000fu;
    CHECK(!ip_link_iommu(config, 0, At).capability);
    reg[0x34 / 4] = 0xf4;
    reg[0xf4 / 4] = 0x0003000fu;
    CHECK(ip_link_iommu(config, 0, At).capability == 0xf4);
    CHECK(!stray);
}

/* ---- C001_0058h ---- */
static void check_base(void)
{
    IpLinkBase b = ip_link_base(UINT64_C(0xe0000021));
    CHECK(b.base == 0xe0000000u && b.buses == 256 && b.segments == 1 && b.enabled);
    b = ip_link_base(0);
    CHECK(!b.base && b.buses == 1 && b.segments == 1 && !b.enabled);
    b = ip_link_base(UINT64_C(0xffff8000000fffdd)); /* reserved bits set, range 7 */
    CHECK(b.base == UINT64_C(0x800000000000) && b.buses == 128 && b.segments == 1 && b.enabled);
    b = ip_link_base(9 << 2);
    CHECK(b.buses == 256 && b.segments == 2);
    b = ip_link_base(15 << 2);
    CHECK(b.buses == 256 && b.segments == 128);
}

/* ---- sleep ---- */
static uint8_t fadt[244], facs[64];
static uint64_t facs_at;
static const uint8_t *map(void *ctx, uint64_t pa, uint32_t length)
{
    (void)ctx;
    return pa == facs_at && length <= sizeof facs ? facs : 0;
}
static void put32(uint8_t *p, uint32_t v) { for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static void good(void)
{
    memset(fadt, 0, sizeof fadt);
    memset(facs, 0, sizeof facs);
    facs_at = 0x7000;
    memcpy(facs, "FACS", 4);
    put32(facs + 4, 64);
    put32(fadt + 36, 0x7000);
    put32(fadt + 64, 0x804);
    fadt[89] = 2;
}
static void check_sleep(void)
{
    IpLinkSleep s;
    good();
    CHECK(!ip_link_sleep(fadt, sizeof fadt, map, 0, &s));
    CHECK(s.control[0].space == 1 && s.control[0].address == 0x804 && s.control[1].space == 0xff && !s.control[1].address);
    CHECK(s.bytes == 2 && !s.reduced && !s.idle && s.facs == 0x7000 && !s.facs_stop && !s.s4bios);
    put32(fadt + 112, 1u << 20);
    CHECK(!ip_link_sleep(fadt, sizeof fadt, map, 0, &s) && s.reduced && !s.idle && s.flags == 1u << 20);
    put32(fadt + 112, 1u << 21);
    CHECK(!ip_link_sleep(fadt, sizeof fadt, map, 0, &s) && !s.reduced && s.idle);
    /* The 64-bit fields win where they hold an address, and only if the table reaches so far. */
    fadt[172] = 0;
    put32(fadt + 176, 0xfed80804u);
    fadt[184] = 1;
    put32(fadt + 188, 0x904);
    CHECK(!ip_link_sleep(fadt, sizeof fadt, map, 0, &s));
    CHECK(s.control[0].space == 0 && s.control[0].address == 0xfed80804u && s.control[1].space == 1 && s.control[1].address == 0x904);
    CHECK(!ip_link_sleep(fadt, 183, map, 0, &s) && s.control[0].space == 1 && s.control[0].address == 0x804 && s.control[1].space == 0xff);
    /* FACS */
    facs[20] = 1;
    CHECK(!ip_link_sleep(fadt, sizeof fadt, map, 0, &s) && s.s4bios);
    facs[20] = 2; /* 64BIT_WAKE_SUPPORTED_F is another flag */
    CHECK(!ip_link_sleep(fadt, sizeof fadt, map, 0, &s) && !s.s4bios);
    put32(facs + 4, 63);
    CHECK(!ip_link_sleep(fadt, sizeof fadt, map, 0, &s) && is(s.facs_stop, "FACS HEAD"));
    good();
    facs[0] = 'X';
    facs[20] = 1;
    CHECK(!ip_link_sleep(fadt, sizeof fadt, map, 0, &s) && is(s.facs_stop, "FACS HEAD") && !s.s4bios);
    good();
    put32(fadt + 132, 0x9000); /* leads nowhere, and the 32-bit field does not stand in for it */
    CHECK(!ip_link_sleep(fadt, sizeof fadt, map, 0, &s) && is(s.facs_stop, "FACS NOT READ") && s.facs == 0x9000);
    CHECK(!ip_link_sleep(fadt, 139, map, 0, &s) && !s.facs_stop && s.facs == 0x7000);
    good();
    put32(fadt + 36, 0);
    CHECK(!ip_link_sleep(fadt, sizeof fadt, map, 0, &s) && is(s.facs_stop, "NO FACS"));
    CHECK(is(ip_link_sleep(fadt, 115, map, 0, &s), "FADT TOO SHORT") && !s.bytes && !s.control[0].address);
    CHECK(!ip_link_sleep(fadt, 116, map, 0, &s));
}

int main(void)
{
    check_iommu();
    check_base();
    check_sleep();
    if (failures) { printf("ip_look_link_test: %d FAILED\n", failures); return 1; }
    printf("ip_look_link_test: ok\n");
    return 0;
}
