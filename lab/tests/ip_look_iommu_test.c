/** @file Host test of firmware/ip_look_iommu.h: which registers of the IOMMU are read and which never, the
 * walk over IVRS with whole and damaged tables, every refusal of the unit, and the list with ACS and ATS.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_look_iommu_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_look_iommu.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- the capability block ---- */
enum { At = 0x000200 };
static uint32_t reg[64], stray;
static uint32_t config(void *ctx, uint32_t address)
{
    (void)ctx;
    if ((address & ~0xffu) != At || address & 3) { ++stray; return 0xffffffffu; }
    return reg[(address & 0xff) / 4];
}
static void check_block(void)
{
    for (unsigned i = 0; i < 64; ++i) reg[i] = 0x1000 + 4 * i;
    IpIommuBlock b = ip_iommu_block(config, 0, At, 0x40);
    CHECK(b.head == 0x1040 && b.range == 0x104c && b.misc == 0x1050);
    b = ip_iommu_block(config, 0, At, 0xec);
    CHECK(b.head == 0x10ec && b.range == 0x10f8 && b.misc == 0x10fc);
    b = ip_iommu_block(config, 0, At, 0xf0); /* the rest would be another function's */
    CHECK(b.head == 0x10f0 && b.range == 0x10fc && !b.misc);
    b = ip_iommu_block(config, 0, At, 0xf4);
    CHECK(b.head == 0x10f4 && !b.range && !b.misc);
    CHECK(!stray);
}

/* ---- the registers ---- */
static uint32_t asked[16], asks, refused_from;
static uint64_t control;
static const char *mmio(void *ctx, uint32_t offset, uint64_t *value)
{
    (void)ctx;
    if (asks < 16) asked[asks] = offset;
    ++asks;
    if (offset >= refused_from) return "NOT MAPPED";
    *value = offset == 0x18 ? control : 0xa000000u + offset;
    return 0;
}
static int was_asked(uint32_t offset)
{
    for (uint32_t i = 0; i < asks && i < 16; ++i) if (asked[i] == offset) return 1;
    return 0;
}
static void check_registers(void)
{
    static IpIommuRegisters r;
    const uint32_t with = 1u << 27;
    refused_from = ~0u;
    control = 4;
    asks = 0;
    ip_iommu_registers(mmio, 0, with, &r);
    CHECK(!r.stop && !r.status_stop && asks == 7 && asked[0] == 0x18);
    CHECK(r.control == 4 && r.table == 0xa000000 && r.exclusion == 0xa000020 && r.limit == 0xa000028 &&
          r.features == 0xa000030 && r.features2 == 0xa0001a0 && r.status == 0xa002020);
    for (uint32_t i = 0; i < asks; ++i) CHECK(!(asked[i] & 7) && asked[i] != 0x1ff8 && asked[i] < 0x4000);
    asks = 0; /* without EFRSup both feature registers are reserved */
    ip_iommu_registers(mmio, 0, ~with, &r);
    CHECK(!r.stop && asks == 5 && !was_asked(0x30) && !was_asked(0x1a0) && !r.features && !r.features2 && was_asked(0x2020));
    asks = 0; /* nothing answers */
    control = ~UINT64_C(0);
    ip_iommu_registers(mmio, 0, with, &r);
    CHECK(is(r.stop, "READS AS ONES") && is(r.status_stop, "READS AS ONES") && asks == 1 && r.control == control);
    asks = 0;
    control = 0;
    refused_from = 0;
    ip_iommu_registers(mmio, 0, with, &r);
    CHECK(is(r.stop, "NOT MAPPED") && is(r.status_stop, "NOT MAPPED") && asks == 1 && !r.table);
    asks = 0; /* only the page of the status register is missing */
    refused_from = 0x1000;
    ip_iommu_registers(mmio, 0, with, &r);
    CHECK(!r.stop && is(r.status_stop, "NOT MAPPED") && r.features == 0xa000030 && !r.status);

    CHECK(ip_iommu_levels(0) == 4 && ip_iommu_levels(0x400) == 5 && ip_iommu_levels(0x800) == 6 && !ip_iommu_levels(0xc00));
    CHECK(ip_iommu_levels(UINT64_C(0x246577efa2254afa)) == 6 && ip_iommu_levels(UINT64_C(0x00004000000000c4)) == 4);
    CHECK(ip_iommu_bytes(UINT64_C(0x246577efa2254afa)) == 0x80000 && ip_iommu_bytes(UINT64_C(0x00004000000000c4)) == 0x4000);
}

/* ---- where else the range is named ---- */
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put64(uint8_t *p, uint64_t v) { for (unsigned i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static void check_named(void)
{
    static uint8_t map[3 * 48];
    static const uint64_t part[3][3] = {{7, 0x100000, 16}, {11, 0xfd200000, 128}, {0, 0xff000000, 1}};
    for (unsigned i = 0; i < 3; ++i) {
        map[48 * i] = (uint8_t)part[i][0];
        put64(map + 48 * i + 8, part[i][1]);
        put64(map + 48 * i + 24, part[i][2]);
    }
    CHECK(ip_iommu_map_type(map, sizeof map, 48, 0xfd200000) == 11 && ip_iommu_map_type(map, sizeof map, 48, 0xfd27ffff) == 11);
    CHECK(ip_iommu_map_type(map, sizeof map, 48, 0xfd280000) == ~0u && ip_iommu_map_type(map, sizeof map, 48, 0xfd1fffff) == ~0u);
    CHECK(ip_iommu_map_type(map, sizeof map, 48, 0xff000fff) == 0);
    CHECK(ip_iommu_map_type(map, sizeof map - 1, 48, 0xff000000) == ~0u); /* a descriptor that is cut off */
    CHECK(ip_iommu_map_type(map, sizeof map, 32, 0xfd200000) == ~0u && ip_iommu_map_type(0, 0, 0, 0xfd200000) == ~0u);

    static const uint8_t aml[] = {0x0c, 0x00, 0x00, 0x20, 0xfd, 0x86, 0x00, 0x00, 0x20, 0xfd, 0, 0, 0, 0, 0x00, 0x00, 0x20};
    CHECK(ip_iommu_named(aml, sizeof aml, 0xfd200000) == 2);
    CHECK(ip_iommu_named(aml, 9, 0xfd200000) == 1 && ip_iommu_named(aml, 3, 0xfd200000) == 0 && ip_iommu_named(aml, 0, 0xfd200000) == 0);
    CHECK(ip_iommu_named(aml, sizeof aml, UINT64_C(0x1fd200000)) == 0); /* above 4 GiB all 8 bytes count */
}

/* ---- the table ---- */
static uint8_t table[1024];
static uint32_t used;
static void begin(void)
{
    memset(table, 0, sizeof table);
    memcpy(table, "IVRS", 4);
    used = 48;
}
/** An IVHD with its device entries. @return where it starts. */
static uint32_t ivhd(uint8_t type, uint32_t id, uint64_t base, const uint8_t *entries, uint32_t count)
{
    const uint32_t at = used, head = type == 0x10 ? 24 : 40;
    uint8_t *b = table + at;
    b[0] = type;
    b[1] = 0x30;
    put16(b + 2, head + count);
    put16(b + 4, id);
    put16(b + 6, 0x40);
    put64(b + 8, base);
    if (head == 40) {
        put64(b + 24, UINT64_C(0x246577efa2254afa));
        put64(b + 32, 0x800);
    }
    memcpy(b + head, entries, count);
    used += head + count;
    return at;
}
static uint32_t ivmd(uint8_t type, uint8_t flags, uint32_t first, uint32_t last, uint64_t base, uint64_t bytes)
{
    const uint32_t at = used;
    uint8_t *b = table + at;
    b[0] = type;
    b[1] = flags;
    put16(b + 2, 32);
    put16(b + 4, first);
    put16(b + 6, last);
    put64(b + 16, base);
    put64(b + 24, bytes);
    used += 32;
    return at;
}
static IpIvrsItem seen[16];
static uint32_t seen_count;
static void see(void *ctx, const IpIvrsItem *item)
{
    (void)ctx;
    if (seen_count < 16) seen[seen_count] = *item;
    ++seen_count;
}
static uint32_t where;
static const char *walk(uint32_t len)
{
    seen_count = 0;
    return ip_ivrs_walk(table, len, see, 0, &where);
}
#define BASE UINT64_C(0xfd200000)
/* As on an X870E board: a plain range, and an alias range inside it. */
static const uint8_t board[] = {0x03, 0x03, 0x00, 0x00, 0x04, 0xfe, 0xff, 0x00,
                                0x43, 0x00, 0xff, 0x00, 0x00, 0xa5, 0x00, 0x00, 0x04, 0xff, 0xff, 0x00,
                                0x48, 0x00, 0x00, 0xd7, 0x20, 0xa0, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00};
static const uint8_t plain[] = {0x03, 0x03, 0x00, 0x00, 0x04, 0xfe, 0xff, 0x00};
static void check_walk(void)
{
    begin();
    ivhd(0x10, 2, BASE, board, sizeof board);
    const uint32_t second = ivhd(0x11, 2, BASE, board, sizeof board);
    put16(table + second + 20, 0x8000);
    put16(table + second + 22, 4);
    ivmd(0x20, 9, 0x1234, 0x5678, 0x1000, 0x2000);
    ivmd(0x21, 7, 0x0100, 0x5678, 0x3000, 0x4000);
    put16(table + ivmd(0x22, 3, 0x0200, 0x0207, UINT64_C(0x123456789000), 0x5000) + 8, 1);
    CHECK(!walk(used) && seen_count == 9);
    CHECK(seen[0].kind == IpIvrsUnit && seen[0].type == 0x10 && seen[0].first == 2 && seen[0].base == BASE && seen[0].capability == 0x40 &&
          !seen[0].features && !seen[0].attributes && seen[0].flags == 0x30);
    CHECK(seen[1].kind == IpIvrsListed && seen[1].type == 0x10 && seen[1].first == 3 && seen[1].last == 0xfffe && !seen[1].source);
    CHECK(seen[2].kind == IpIvrsAlias && seen[2].type == 0x10 && seen[2].first == 0xff00 && seen[2].last == 0xffff && seen[2].source == 0xa5);
    CHECK(seen[3].kind == IpIvrsUnit && seen[3].type == 0x11 && seen[3].attributes == 0x00048000 && seen[3].features2 == 0x800 &&
          seen[3].features == UINT64_C(0x246577efa2254afa));
    CHECK(seen[4].kind == IpIvrsListed && seen[5].kind == IpIvrsAlias && seen[5].type == 0x11);
    CHECK(seen[6].kind == IpIvrsMemory && !seen[6].first && seen[6].last == 0xffff && seen[6].flags == 9 && seen[6].base == 0x1000 &&
          seen[6].bytes == 0x2000);
    CHECK(seen[7].first == 0x100 && seen[7].last == 0x100 && seen[7].type == 0x21);
    CHECK(seen[8].first == 0x200 && seen[8].last == 0x207 && seen[8].segment == 1 && seen[8].base == UINT64_C(0x123456789000));

    /* One device behind a bridge, an ACPI device with a name of three characters, and a block of a new type. */
    static const uint8_t mixed[] = {0x42, 0x08, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
                                    0xf0, 0xa5, 0x00, 0x40, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 3, 'A', 'B', 'C',
                                    0x42, 0x10, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00};
    begin();
    table[used] = 0x77;
    put16(table + used + 2, 12);
    used += 12;
    ivhd(0x40, 2, BASE, mixed, sizeof mixed);
    CHECK(!walk(used) && seen_count == 3 && seen[1].first == 0x108 && seen[1].last == 0x108 && seen[1].source == 0x100 && seen[2].first == 0x110);

    /* Damage: what was read before is handed out, and the place is named. */
    begin();
    CHECK(!walk(used) && !seen_count);
    CHECK(is(walk(47), "IVRS BLOCK"));
    const uint32_t first = ivhd(0x11, 2, BASE, board, sizeof board), next = used;
    ivmd(0x20, 7, 0, 0, 0x1000, 0x1000);
    CHECK(is(walk(used - 1), "IVRS BLOCK") && where == next && seen_count == 3);
    CHECK(is(walk(next + 3), "IVRS BLOCK") && where == next);
    put16(table + next + 2, 0); /* would never end */
    CHECK(is(walk(used), "IVRS BLOCK") && where == next);
    put16(table + next + 2, 31);
    CHECK(is(walk(used), "IVRS BLOCK"));
    put16(table + next + 2, 32);
    put16(table + first + 2, 39);
    CHECK(is(walk(used), "IVRS BLOCK") && where == first && !seen_count);
    static const struct { uint8_t entry[24]; uint32_t bytes; const char *why; } bad[] = {
        {{0x80, 0, 0, 0}, 4, "IVRS ENTRY"},                                         /* no length is defined, */
        {{0x80, 0, 0, 0, 0, 0, 0, 0}, 8, "IVRS ENTRY"},                             /* not that of 40h to 7Fh either */
        {{0x42, 0, 0, 0}, 4, "IVRS ENTRY"},                                         /* half of an entry */
        {{0x02, 0}, 2, "IVRS ENTRY"},
        {{0xf0, 0, 0, 0, 0, 0, 0, 0}, 8, "IVRS ENTRY"},                             /* its length lies behind the block */
        {{0xf0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 9}, 22, "IVRS ENTRY"},
        {{0x43, 0, 1, 0, 0, 0, 1, 0}, 8, "IVRS RANGE"},                             /* no end */
        {{0x43, 0, 1, 0, 0, 0, 1, 0, 0x02, 0, 0, 0, 0x04, 9, 1, 0}, 16, "IVRS RANGE"},
        {{0x43, 0, 1, 0, 0, 0, 1, 0, 0x04, 0xff, 0, 0}, 12, "IVRS RANGE"},          /* backwards */
        {{0x03, 0, 1, 0}, 4, "IVRS RANGE"},                                         /* the same of plain ranges */
        {{0x03, 0, 1, 0, 0x04, 0xff, 0, 0}, 8, "IVRS RANGE"},
        {{0x47, 0, 1, 0, 0, 0, 0, 0}, 8, "IVRS RANGE"},
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        begin();
        ivhd(0x11, 2, BASE, bad[i].entry, bad[i].bytes);
        const char *why = walk(used);
        if (is(why, bad[i].why) && seen_count == 1 && where >= 88) continue;
        printf("FAIL: damaged entry %u: %s at %u, %s expected\n", i, why ? why : "OK", where, bad[i].why);
        ++failures;
    }
}

/* ---- the answer ---- */
static IpIommuRegisters registers;
static IpIommuAsked question;
static void good(void)
{
    static const IpIommuRegisters off = {0};
    registers = off;
    registers.features = UINT64_C(0x246577efa2254afa);
    begin();
    ivhd(0x10, 2, BASE, board, sizeof board);
    ivhd(0x11, 2, BASE, board, sizeof board);
    ivmd(0x22, 7, 0x0200, 0x0207, 0x3000, 0x1000);
    question.units = 1;
    question.id = 2;
    question.block.capability = 0x40;
    question.block.enabled = 1;
    question.block.base = BASE;
    question.head = 0x190b640f;
    question.registers = &registers;
    question.port = 0x0a00;
    question.ivrs = 0;
    question.table = table;
    question.own = question.own_bytes = 0;
}
static int no(const char *why, const char *name, uint64_t value)
{
    question.len = used;
    const IpIommuAnswer a = ip_iommu_would(&question);
    if (!why) return !a.why;
    return is(a.why, why) && (name ? is(a.name, name) && a.value == value : !a.name);
}
static void check_would(void)
{
    good();
    CHECK(no(0, 0, 0));
    question.port = IP_IOMMU_NO_PORT;
    CHECK(no(0, 0, 0));
    good(); question.units = 0;
    CHECK(no("NO IOMMU", 0, 0));
    good(); question.units = 2;
    CHECK(no("MORE THAN ONE IOMMU", "UNITS", 2));
    good(); registers.stop = "NOT ENABLED";
    CHECK(no("NOT ENABLED", "BASE", BASE));
    good(); registers.control = 5;
    CHECK(no("IOMMU IS ON", "CONTROL", 5));
    registers.control = 4; /* the event log's bit alone does nothing while IommuEn is 0 */
    CHECK(no(0, 0, 0));
    registers.status_stop = "NOT MAPPED";
    CHECK(no("NOT MAPPED", "BASE", BASE + 0x2020));
    for (uint32_t bit = 0; bit < 9; ++bit) {
        good();
        registers.status = UINT64_C(1) << bit;
        const int runs = bit == 3 || bit == 4 || bit == 7 || bit == 8;
        CHECK(no(runs ? "IOMMU STILL RUNS" : 0, "STATUS", registers.status));
    }
    good(); registers.exclusion = 0x1001;
    CHECK(no("IOMMU EXCLUSION RANGE", "EXCLUSION", 0x1001));
    registers.exclusion = 0x1000;
    CHECK(no(0, 0, 0));
    good(); question.head &= ~(1u << 27);
    CHECK(no("IOMMU NO FEATURES", "HEAD", 0x110b640f));
    good(); registers.features |= 0xc00;
    CHECK(no("IOMMU LEVELS", "EFR", registers.features));

    /* A machine whose setup takes the table away and leaves the unit can be used; a damaged table cannot. */
    good(); question.ivrs = "NO ACPI TABLE"; question.table = 0;
    CHECK(no(0, 0, 0));
    question.ivrs = "ACPI TABLE";
    CHECK(no("ACPI TABLE", 0, 0));
    good(); begin();
    CHECK(no("IVRS NO UNIT", 0, 0));
    good(); ivhd(0x11, 0x4002, BASE, plain, sizeof plain);
    CHECK(no("IVRS OTHER UNIT", "BASE", BASE));
    good(); put16(table + ivhd(0x11, 2, BASE, plain, sizeof plain) + 16, 1); /* in another segment */
    CHECK(no("IVRS OTHER UNIT", "BASE", BASE));
    good(); ivhd(0x40, 2, BASE + 0x80000, plain, sizeof plain);
    CHECK(no("IVRS OTHER UNIT", "BASE", BASE + 0x80000));
    good(); question.block.base = BASE + (UINT64_C(1) << 32); /* the upper half counts too */
    CHECK(no("IVRS OTHER UNIT", "BASE", BASE));
    begin(); ivhd(0x11, 2, BASE + (UINT64_C(1) << 32), plain, sizeof plain);
    CHECK(no(0, 0, 0));
    good(); table[ivhd(0x40, 2, BASE, plain, sizeof plain) + 20] = 1;
    CHECK(no("IOMMU NO HOST TABLES", "ATTRIBUTES", 1));
    good(); table[ivhd(0x10, 2, BASE, plain, sizeof plain) + 20] = 1; /* there these bytes are something else */
    CHECK(no(0, 0, 0));
    good(); ivmd(0x20, 0, 0, 0, 0x7000, 0x1000);
    CHECK(no("IVRS MEMORY NOT TO MAP", "PA", 0x7000));
    good(); ivmd(0x20, 1, 0, 0, 0x7000, 0x1000); /* Unity alone is no right */
    CHECK(no("IVRS MEMORY NOT TO MAP", "PA", 0x7000));
    good(); ivmd(0x20, 2, 0, 0, 0x7000, 0x1000); ivmd(0x20, 4, 0, 0, 0x7000, 0x1000); ivmd(0x20, 8, 0, 0, 0x7000, 0x1000);
    CHECK(no(0, 0, 0));

    /* Memory that devices must reach, around and in what the hypervisor would take. */
    static const struct { uint64_t base, bytes; int in; } range[] = {
        {0x10000000 - 0x1000, 0x1000, 0}, {0x10000000 - 0x1000, 0x1001, 1}, {0x10000000, 0x1000, 1}, {0x10001000, 0x1000, 1},
        {0x10001fff, 1, 1}, {0x10002000, 0x1000, 0}, {0x1000, 0x20000000, 1}, {0x1000, ~UINT64_C(0), 1}};
    for (unsigned i = 0; i < sizeof range / sizeof range[0]; ++i) {
        for (uint8_t flags = 2; flags <= 8; flags *= 2) {
            good();
            question.own = 0x10000000;
            question.own_bytes = 0x2000;
            ivmd(0x20, flags, 0, 0, range[i].base, range[i].bytes);
            CHECK(no(range[i].in ? "IVRS MEMORY IN BLOCK" : 0, "PA", range[i].base));
            question.own = question.own_bytes = 0; /* not known */
            CHECK(no(0, 0, 0));
        }
    }

    /* Each entry that lists a device, with the first and the last one of it and their neighbours. */
    static const struct { uint8_t entry[12]; uint32_t bytes, first, last; } lists[] = {
        {{0x01, 0x34, 0x12, 0}, 4, 0, 0xffff},
        {{0x02, 0x00, 0x0a, 0}, 4, 0xa00, 0xa00},
        {{0x03, 0x01, 0x0a, 0, 0x04, 0x07, 0x0a, 0}, 8, 0xa01, 0xa07},
        {{0x46, 0x00, 0x0a, 0, 0, 0, 0, 0}, 8, 0xa00, 0xa00},
        {{0x47, 0x01, 0x0a, 0, 0, 0, 0, 0, 0x04, 0x07, 0x0a, 0}, 12, 0xa01, 0xa07}};
    for (unsigned i = 0; i < sizeof lists / sizeof lists[0]; ++i) {
        good(); begin();
        ivhd(0x11, 2, BASE, lists[i].entry, lists[i].bytes);
        question.port = lists[i].first;
        CHECK(no(0, 0, 0));
        question.port = lists[i].last;
        CHECK(no(0, 0, 0));
        question.port = lists[i].first - 1; /* of 0 it is IP_IOMMU_NO_PORT, which is not asked about */
        CHECK(no(lists[i].first ? "IVRS PORT NOT LISTED" : 0, 0, 0));
        question.port = lists[i].last + 1;
        CHECK(no("IVRS PORT NOT LISTED", 0, 0));
        question.port = IP_IOMMU_NO_PORT;
        CHECK(no(0, 0, 0));
    }
    /* A pad, and a timer and an ACPI device that use the port's ID, list no port. One of two blocks is enough. */
    static const uint8_t others[] = {0, 0, 0, 0, 0x48, 0, 0, 0, 0, 0x00, 0x0a, 2,
                                     0xf0, 0x00, 0x0a, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    good(); begin(); ivhd(0x11, 2, BASE, others, sizeof others);
    CHECK(no("IVRS PORT NOT LISTED", 0, 0));
    ivmd(0x20, 2, 0, 0, 0x7000, 0x1000); /* memory for all devices lists none either */
    CHECK(no("IVRS PORT NOT LISTED", 0, 0));
    ivhd(0x40, 2, BASE, plain, sizeof plain);
    CHECK(no(0, 0, 0));

    /* The port uses another ID, or another device uses the port's. */
    for (uint32_t port = 0xfeff; port <= 0xffff; port += 0x80) {
        good();
        question.port = port;
        CHECK(no(port >= 0xff00 ? "IVRS ALIAS OF PORT" : 0, "SOURCE", 0xa5));
    }
    good(); question.port = 0xff00;
    CHECK(no("IVRS ALIAS OF PORT", "SOURCE", 0xa5));
    question.port = 0xffff;
    CHECK(no("IVRS ALIAS OF PORT", "SOURCE", 0xa5));
    question.port = 0xa5;
    CHECK(no("IVRS PORT IS ALIAS", "FIRST", 0xff00));

    /* A table that breaks off behind a refusal keeps the refusal; without one its damage is the answer. */
    good();
    const uint32_t end = used;
    table[used] = 0x20;
    used += 4;
    CHECK(no("IVRS BLOCK", "OFFSET", end));
    question.port = 0xff00;
    CHECK(no("IVRS ALIAS OF PORT", "SOURCE", 0xa5));
}

/* ---- ACS and ATS ---- */
static uint32_t space[1024], reads;
static uint32_t extended(void *ctx, uint32_t offset)
{
    (void)ctx;
    ++reads;
    if (offset < 0x100 || offset > 0xffc || offset & 3) { ++stray; return 0; }
    return space[offset / 4];
}
static void check_extended(void)
{
    static IpIommuExtended x;
    ip_iommu_extended(extended, 0, &x); /* an empty list */
    CHECK(!x.count && !x.acs_at && !x.ats_at && !x.cut);
    space[0x100 / 4] = 0xffffffffu; /* nothing answers */
    ip_iommu_extended(extended, 0, &x);
    CHECK(!x.count);
    space[0x100 / 4] = 0x14010001u;
    space[0x140 / 4] = 0x2a01000du;
    space[0x144 / 4] = 0x001d005fu;
    space[0x2a0 / 4] = 0xff81000fu;
    space[0x2a4 / 4] = 0x80000020u;
    space[0xff8 / 4] = 0x0001000du; /* a second one does not count */
    space[0xffc / 4] = 0x12345678u;
    ip_iommu_extended(extended, 0, &x);
    CHECK(x.count == 4 && x.acs_at == 0x140 && x.acs == 0x001d005fu && x.ats_at == 0x2a0 && x.ats == 0x80000020u && !x.cut);
    space[0x100 / 4] = 0xffc10001u; /* one at the very end has no room for its registers */
    space[0xffc / 4] = 0x0001000du;
    ip_iommu_extended(extended, 0, &x);
    CHECK(x.count == 2 && !x.acs_at);
    space[0x100 / 4] = 0x10010001u; /* a circle */
    reads = 0;
    ip_iommu_extended(extended, 0, &x);
    CHECK(x.cut && x.count == IpIommuExtendedMost && reads == IpIommuExtendedMost);
    space[0x100 / 4] = 0x0401000bu; /* the next one would lie in the first 256 bytes */
    ip_iommu_extended(extended, 0, &x);
    CHECK(x.count == 1 && !x.cut && !stray);
}

int main(void)
{
    check_block();
    check_registers();
    check_named();
    check_walk();
    check_would();
    check_extended();
    if (failures) { printf("ip_look_iommu_test: %d FAILED\n", failures); return 1; }
    printf("ip_look_iommu_test: ok\n");
    return 0;
}
