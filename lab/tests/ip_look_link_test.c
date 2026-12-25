/** @file Host test of firmware/ip_look_link.h: the IOMMU's capability block, C001_0058h, what the
 * FADT and the FACS say about sleep, and the list of ACPI tables, with damaged lists and tables.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_look_link_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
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
static IpLinkIommu found[4];
static uint32_t blocks(uint32_t room)
{
    memset(found, 0, sizeof found);
    reads = 0;
    return ip_link_iommus(config, 0, At, found, room);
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
    CHECK(blocks(4) == 1 && found[0].capability == 0x50 && found[0].enabled && found[0].base == UINT64_C(0x12fd200000));
    reg[0x54 / 4] &= ~1u;
    CHECK(blocks(4) == 1 && found[0].capability == 0x50 && !found[0].enabled && found[0].base == UINT64_C(0x12fd200000));
    /* A second IOMMU in the same function, behind an entry of another kind. */
    reg[0x64 / 4] = 0x00007005u;
    reg[0x70 / 4] = 0x1903000fu;
    reg[0x74 / 4] = 0xfd300001u;
    CHECK(blocks(4) == 2 && found[0].capability == 0x50 && !found[0].enabled && found[1].capability == 0x70 && found[1].enabled &&
          found[1].base == 0xfd300000u);
    CHECK(blocks(1) == 2 && found[0].capability == 0x50 && !found[1].capability); /* no room, and counted */
    CHECK(blocks(0) == 2 && !found[0].capability);
    reg[0x70 / 4] = 0x1903500fu; /* back to the first of them: each counts once */
    CHECK(blocks(4) == 2 && reads == 2 + 4 + 2 * 2);
    reg[1] = 0; /* no list */
    CHECK(!blocks(4) && !found[0].capability);
    reg[1] = 0x00100000u;
    reg[0x50 / 4] = 0x00004005u; /* a circle without an IOMMU */
    CHECK(!blocks(4) && reads == 2 + 2);
    reg[0x40 / 4] = 0xffffffffu;
    CHECK(!blocks(4));
    reg[0x40 / 4] = 0x0003f80fu & ~0xff00u; /* a block at the very end has no room for its base */
    reg[0x34 / 4] = 0xf8;
    reg[0xf8 / 4] = 0x0003000fu;
    CHECK(!blocks(4));
    reg[0x34 / 4] = 0xf4;
    reg[0xf4 / 4] = 0x0003000fu;
    CHECK(blocks(4) == 1 && found[0].capability == 0xf4);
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

/* ---- the list of tables ---- */
static uint8_t memory[0x3000];
static const uint8_t *map_all(void *ctx, uint64_t pa, uint32_t length)
{
    (void)ctx;
    return pa < 0x1000 || pa >= 0x1000 + sizeof memory || length > 0x1000 + sizeof memory - pa ? 0 : memory + pa - 0x1000;
}
static void sum(uint8_t *p, uint32_t length, unsigned where)
{
    uint8_t s = 0;
    p[where] = 0;
    for (uint32_t i = 0; i < length; ++i) s = (uint8_t)(s + p[i]);
    p[where] = (uint8_t)(0 - s);
}
static uint8_t *table_at(uint64_t pa, const char *name, uint32_t length)
{
    uint8_t *t = memory + pa - 0x1000;
    memcpy(t, name, 4);
    put32(t + 4, length);
    return t;
}
static IpLinkTableList list;
static int has(uint32_t i, uint64_t pa, const char *from) { return i < list.count && list.t[i].pa == pa && is(list.t[i].from, from); }
static void walk(void) { memset(&list, 0, sizeof list); ip_link_tables(0x1000, map_all, 0, &list); }
/** XSDT: HEST, FADT, a table nobody can read, HEST again. RSDT: HEST, another FADT with the same DSDT, BOOT, 0. */
static void tables(void)
{
    memset(memory, 0, sizeof memory);
    uint8_t *x = table_at(0x1100, "XSDT", 36 + 32), *r = table_at(0x1200, "RSDT", 36 + 16), *f = table_at(0x1400, "FACP", 148);
    put32(x + 36, 0x1300); put32(x + 44, 0x1400); put32(x + 52, 0x9000000); put32(x + 60, 0x1300);
    put32(r + 36, 0x1300); put32(r + 40, 0x1600); put32(r + 44, 0x1700);
    table_at(0x1300, "HEST", 40);
    put32(f + 36, 0x1900); put32(f + 40, 0x1901); put32(f + 132, 0x1a00); put32(f + 140, 0x1b00);
    f = table_at(0x1600, "FACP", 116);
    put32(f + 36, 0x1a00); put32(f + 40, 0x1b00);
    table_at(0x1700, "BOOT", 40);
    sum(x, 36 + 32, 9);
    sum(r, 36 + 16, 9);
    memcpy(memory, "RSD PTR ", 8);
    memory[15] = 2;
    put32(memory + 16, 0x1200); put32(memory + 20, 36); put32(memory + 24, 0x1100);
    sum(memory, 20, 8);
    sum(memory, 36, 32);
}
static void check_tables(void)
{
    tables(); walk();
    CHECK(list.count == 7 && !list.lost && !list.xsdt_stop && !list.rsdt_stop);
    CHECK(has(0, 0x1300, "XSDT") && has(1, 0x1400, "XSDT") && has(2, 0x1b00, "FADT") && has(3, 0x1a00, "FADT"));
    CHECK(has(4, 0x9000000, "XSDT") && has(5, 0x1600, "RSDT") && has(6, 0x1700, "RSDT"));
    put32(memory + 0x404, 0x20000); walk(); /* a FADT that is too long leads nowhere */
    CHECK(has(1, 0x1400, "XSDT") && has(2, 0x9000000, "XSDT") && has(4, 0x1b00, "FADT"));
    tables(); memory[0x209] ^= 1; walk(); /* the sum of the RSDT */
    CHECK(list.count == 5 && !list.xsdt_stop && is(list.rsdt_stop, "NO RSDT"));
    tables(); memory[0x109] ^= 1; walk(); /* the sum of the XSDT: the RSDT still has its names */
    CHECK(is(list.xsdt_stop, "NO XSDT") && !list.rsdt_stop && list.count == 5 && has(0, 0x1300, "RSDT") && has(1, 0x1600, "RSDT"));
    tables(); put32(memory + 0x204, 36 + 15); sum(memory + 0x200, 36 + 15, 9); walk(); /* no whole entries, the sum is good */
    CHECK(is(list.rsdt_stop, "NO RSDT"));
    tables(); memory[0] = 'X'; walk();
    CHECK(!list.count && is(list.xsdt_stop, "NO RSDP") && is(list.rsdt_stop, "NO RSDP"));
    /* More names than there is room for are counted. */
    tables();
    uint8_t *r = table_at(0x2000, "RSDT", 36 + 4 * (IpLinkTables + 3));
    for (uint32_t i = 0; i < IpLinkTables + 3; ++i) put32(r + 36 + 4 * i, 0x100000 + i);
    sum(r, 36 + 4 * (IpLinkTables + 3), 9);
    put32(memory + 16, 0x2000); sum(memory, 20, 8); sum(memory, 36, 32);
    walk();
    CHECK(list.count == IpLinkTables && list.lost == 5 + 3);

    CHECK(is(ip_link_written((const uint8_t *)"FACS"), "RUN TIME") && is(ip_link_written((const uint8_t *)"FPDT"), "EACH START"));
    CHECK(is(ip_link_written((const uint8_t *)"PHAT"), "EACH START") && is(ip_link_written((const uint8_t *)"BGRT"), "EACH START"));
    CHECK(is(ip_link_written((const uint8_t *)"HEST"), "NOT SAID") && is(ip_link_written((const uint8_t *)"FACP"), "NOT SAID"));
    uint8_t head[36] = {'F', 'A', 'C', 'S'};
    head[8] = 7; head[32] = 2;
    CHECK(ip_link_revision(head) == 2);
    CHECK(ip_link_facs(head));
    head[3] = 'P';
    CHECK(ip_link_revision(head) == 7 && !ip_link_facs(head));
    /* The line for the screen: one row of the narrowest console, also in its longest form. */
    static IpLookLine l;
    uint8_t hash[32];
    for (unsigned i = 0; i < 32; ++i) hash[i] = (uint8_t)(0xa0 + i);
    memcpy(head, "FPDT\x44\x33\x22\x11", 8);
    ip_link_hash_brief(&l, UINT64_C(0xfedcba9876543210), head, hash);
    CHECK(l.used == 79);
    CHECK(is(ip_look_end(&l), "HV:LOOK:ACPI:HASH:FPDT:FEDCBA9876543210:11223344:07:A0A1A2A3A4A5A6A7:EACH START\r\n"));
    memcpy(head, "SSDT", 4);
    ip_link_hash_brief(&l, 0x1000, head, 0);
    CHECK(is(ip_look_end(&l), "HV:LOOK:ACPI:HASH:SSDT:0000000000001000:11223344:07:NOT READ\r\n"));
}

int main(void)
{
    check_tables();
    check_iommu();
    check_base();
    check_sleep();
    if (failures) { printf("ip_look_link_test: %d FAILED\n", failures); return 1; }
    printf("ip_look_link_test: ok\n");
    return 0;
}
