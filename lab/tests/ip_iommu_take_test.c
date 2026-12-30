/** @file Host test of firmware/ip_iommu_take.h and firmware/ip_iommu_host.h: the loader's questions about the unit, the
 * room in the block, the tables in it, the closed registers, the start, and what a device reaches behind it, against
 * the model of ip_iommu_model.h. The block has its real addresses here, below the 40 bits of the bench's unit, so all of
 * it is walked as the unit and the hypervisor would. Not shown: that ip_loader.c calls the steps in this order.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_iommu_take_test.c, run without arguments. With /DHV_INPLACE=1 and
 * /DHV_IP_IOMMU=2 or 3 the two negatives, for which the page of the hypervisor has to be open. With /DHV_IP_IOMMU=6 and
 * /DHV_UNIT_PORT=1 what an image with a network port of its own has. */
#define HV_NPT_HOST_TYPES
#ifndef HV_IP_IOMMU
#define HV_INPLACE 1
#define HV_IP_IOMMU 1
#endif
#ifndef HV_UNIT_PORT
#define HV_UNIT_PORT 0
#endif
#if HV_UNIT_PORT /* IpPciHide.shut, without the rest of such an image: hv_config.h would want all of its switches */
#include "../../firmware/hv_config.h"
#undef HV_IP_LINK
#define HV_IP_LINK 1
#endif
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
__declspec(dllimport) void *__stdcall VirtualAlloc(void *at, size_t bytes, unsigned long type, unsigned long protect);

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- what ip_loader.c has in front of the headers ---- */
static char said[65536];
static const volatile long *silent; /* a lock that nobody may have while a line goes out */
static void ip_out(const char *text)
{
    CHECK(!silent || !*silent);
    if (strlen(said) + strlen(text) >= sizeof said) { printf("FAIL: the lines have no end\n"); exit(1); }
    strcat_s(said, sizeof said, text);
}
static void ip_field(const char *name, uint64_t value)
{
    char digits[24];
    sprintf_s(digits, sizeof digits, "%llX", (unsigned long long)value);
    ip_out(name); ip_out(digits);
}
static unsigned said_times(const char *text)
{
    unsigned n = 0;
    for (const char *at = said; (at = strstr(at, text)) != 0; ++at) ++n;
    return n;
}

#define UNIT_AT UINT64_C(0xfec10000)
#define PORT 0x0300u /* a DeviceID that the recorded table lists, without an alias */
typedef struct { uint32_t where, type, low, high; } Function;
static Function placed[3];
static uint32_t function_count, config_reads;
/** Configuration space: functions with one capability block of the bench's kind, and one of another kind behind it. */
static uint32_t ip_card_read(void *ctx, uint32_t address)
{
    (void)ctx;
    ++config_reads;
    for (uint32_t i = 0; i < function_count; ++i) {
        const Function *f = &placed[i];
        if ((address & 0xffff00) != f->where) continue;
        switch (address & 0xff) {
        case 0x00: return 0x15771022;
        case 0x04: return 0x00100000;
        case 0x0c: return f->type << 16;
        case 0x34: return 0x40;
        case 0x40: return 0x080b540f;
        case 0x44: return f->low;
        case 0x48: return f->high;
        case 0x50: return 0x142800;
        case 0x54: return 0x00000005;
        default: return 0;
        }
    }
    return ~0u;
}

typedef struct { int none; } FirmwareMap;
static uint8_t rsdp_table[36], xsdt_table[44], ivrs[1024];
enum { RsdpAt = 0x1000, XsdtAt = 0x2000, IvrsAt = 0x3000 };
static const uint8_t *acpi_at(void *ctx, uint64_t pa, uint32_t len)
{
    (void)ctx; (void)len;
    return pa == RsdpAt ? rsdp_table : pa == XsdtAt ? xsdt_table : pa == IvrsAt ? ivrs : 0;
}

#if HV_UNIT_PORT
static int ip_gets_line(uint32_t n) { return n <= 32 || !(n & (n - 1)); } /* as in ip_host.h */
#endif
static uint64_t tsc(void);
static uint64_t waited(void); /* tsc(), and somebody else may give the log back meanwhile */
static uint64_t unit_read(uint32_t at);
static void unit_write(uint32_t at, uint64_t value);
static uint64_t unit_load(uint64_t at)
{
    CHECK(at >= UNIT_AT && at - UNIT_AT < 0x4000);
    return unit_read((uint32_t)(at - UNIT_AT));
}
static unsigned cache_writes;
#define __wbinvd() (++cache_writes)
#define IP_CLOCK_TSC() waited()
#define IP_IOMMU_READ(u, at) ((void)(u), unit_read(at))
#define IP_IOMMU_WRITE(u, at, value) ((void)(u), unit_write(at, value))
#define UNIT_LOAD(at) unit_load(at)
#include "../../firmware/ip_acpi.h"
#include "../../firmware/ip_map.h"
#include "../../firmware/ip_iommu_take.h"

static IpUnit mine;
static uint64_t block_at, block_bytes;
static const uint64_t *unit_page(uint64_t at)
{
    return at >= block_at && at - block_at < block_bytes ? (const uint64_t *)at : 0;
}
#define UNIT_BUFFERS ((IpIommuBuffers *)mine.demand.buffers)
#define UNIT_BUFFERS_AT mine.demand.buffers
#include "ip_iommu_model.h"
static uint64_t given_at; /* the other processor gives the log back then; 0: never */
static uint64_t waited(void)
{
    const uint64_t now = tsc();
#if HV_UNIT_PORT
    if (given_at && now >= given_at) mine.lock = 0, given_at = 0;
#endif
    return now;
}
/** Say and count what the log has, as processor 0. */
static void events(void)
{
#if HV_UNIT_PORT
    ip_unit_events(&mine, &clock, 1);
#else
    ip_unit_events(&mine);
#endif
}

/* ---- the machine ---- */
static StockMtrr types;
static int hole; /* a page of the unit's registers that the firmware's tables do not have, -1 for none */
static uint64_t table_entry(void *ctx, uint64_t table_pa, unsigned index)
{
    (void)ctx;
    switch (table_pa) {
    case 0x1000: return index ? 0 : 0x2003;
    case 0x2000: return index == 3 ? 0x3003 : (uint64_t)index << 30 | 0x83;
    case 0x3000: return index == 0x1f6 ? 0x4003 : UINT64_C(0xc0000000) | (uint64_t)index << 21 | 0x83;
    case 0x4000: return hole >= 0 && index == 0x10u + hole ? 0 : UINT64_C(0xfec00000) | (uint64_t)index << 12 | 3;
    default: return 0;
    }
}
static StockMemoryView view_of(void)
{
    const StockMemoryView v = {table_entry, 0, &types, UINT64_C(0x0007040600070406), 0x1000, 0x20, UINT64_C(1) << 40};
    return v;
}
static void sums(uint8_t *p, uint32_t bytes, uint32_t place)
{
    uint8_t sum = 0;
    p[place] = 0;
    for (uint32_t i = 0; i < bytes; ++i) sum = (uint8_t)(sum + p[i]);
    p[place] = (uint8_t)(0 - sum);
}
static uint32_t asked_port; /* where the port was found */
static void bench(void)
{
    reset();
    said[0] = 0;
    config_reads = cache_writes = 0;
    asked_port = PORT;
    hole = -1;
    memset(&unit_found, 0, sizeof unit_found);
    memset(placed, 0, sizeof placed);
    function_count = 1;
    placed[0].where = 0x001000; /* 00:02.0 */
    placed[0].low = (uint32_t)UNIT_AT | 1;
    memset(&types, 0, sizeof types);
    types.enabled = 1;
    types.phys_bits = 40;
    types.default_type = StockMtrrUc;
    for (uint32_t i = 0; i + 1 < sizeof recorded; i += 2) ivrs[i / 2] = (uint8_t)(digit(recorded[i]) << 4 | digit(recorded[i + 1]));
    memset(rsdp_table, 0, sizeof rsdp_table);
    memcpy(rsdp_table, "RSD PTR ", 8);
    rsdp_table[15] = 2;
    rsdp_table[20] = 36;
    put64(rsdp_table + 24, XsdtAt);
    sums(rsdp_table, 20, 8);
    sums(rsdp_table, 36, 32);
    memset(xsdt_table, 0, sizeof xsdt_table);
    memcpy(xsdt_table, "XSDT", 4);
    xsdt_table[4] = 44;
    put64(xsdt_table + 36, IvrsAt);
    sums(xsdt_table, 44, 9);
}
static IpIommuDemand wants;
static const char *ask_all(uint64_t hwcr, uint32_t svm_edx, uint64_t pat)
{
    StockMemoryView v = view_of();
    v.pat = pat;
    memset(&wants, 0, sizeof wants);
#if HV_UNIT_PORT
    return unit_ask(hwcr, svm_edx, &v, RsdpAt, 0, asked_port, &wants);
#else
    return unit_ask(hwcr, svm_edx, &v, RsdpAt, 0, &wants);
#endif
}
static const char *ask(void) { return ask_all(0, 0x80, UINT64_C(0x0007040600070406)); }

/* ---- the questions ---- */
/** The machine as it was changed since bench() is refused with this name, in a line too, and nothing was written. */
static void no(int line, const char *name)
{
    char text[80];
    const char *why = ask();
    sprintf_s(text, sizeof text, "HV:IP:IOMMU:REFUSED=%s", name);
    if (!is(why, name) || !strstr(said, text) || unit.writes || unit.broken) {
        printf("FAIL: line %d: %s expected, got %s\n", line, name, why ? why : "nothing");
        ++failures;
    }
    bench();
}
#define NO(name) no(__LINE__, name)
#if HV_UNIT_PORT
/** Append a memory block to the table IVRS (pp. 308, 309). */
static void memory_block(uint8_t type, uint8_t flags, uint32_t first, uint32_t last, uint64_t at, uint64_t bytes)
{
    const uint32_t len = stock_smp_le32(ivrs + 4);
    uint8_t *b = ivrs + len;
    memset(b, 0, 32);
    b[0] = type;
    b[1] = flags;
    put16(b + 2, 32); put16(b + 4, first); put16(b + 6, last);
    put64(b + 16, at); put64(b + 24, bytes);
    put16(ivrs + 4, len + 32);
    sums(ivrs, len + 32, 9);
}
#endif
static void questions(void)
{
    bench();
    CHECK(!ask() && !unit.writes && !unit.broken);
    CHECK(strstr(said, "HV:IP:IOMMU:UNITS=1:AT=1000:BASE=FEC10000:CONTROL=400:EFR=4000000000C4:MISC=142800:IVRS=OK\r\n"));
    CHECK(wants.registers == UNIT_AT && wants.port == (HV_UNIT_PORT ? PORT : IP_IOMMU_NO_PORT) && wants.misc == 0x142800 &&
          wants.features == 0x4000000000c4);

    bench(); CHECK(is(ask_all(1u << 20, 0x80, 6), "CF8 FAULTS") && !config_reads);
    bench(); CHECK(is(ask_all(0, ~0x80u, 6), "ADMIT NO DECODE ASSISTS"));
    bench(); CHECK(is(ask_all(0, 0x80, UINT64_C(0x0007040604070406)), "HOST PAT"));

    bench(); function_count = 0; NO("NO IOMMU");
    placed[0].type = 1; NO("NO IOMMU");              /* a bridge has something else at 34h */
    placed[0].type = 0x80; CHECK(!ask()); bench();   /* one of several functions is still a device */
    function_count = 2; placed[1] = placed[0]; placed[1].where = 0x011800; NO("MORE THAN ONE IOMMU");
    placed[0].low &= ~1u; NO("NOT ENABLED");
    placed[0].low = 1; NO("NOT MAPPED");             /* a base of 0, though that page is mapped */
    hole = 0; NO("NOT MAPPED");
    hole = 2; NO("NOT MAPPED");                         /* the status alone */
    hole = 1; CHECK(!ask()); bench();
    static const uint8_t cached[] = {StockMtrrWc, StockMtrrWt, StockMtrrWp, StockMtrrWb};
    for (uint32_t t = 0; t < sizeof cached; ++t)
        for (uint32_t n = 0; n < 4; n += 2) {
            types.count = 1;
            types.base[0] = (UNIT_AT + n * 0x1000) | cached[t];
            types.mask[0] = ((UINT64_C(1) << 40) - 0x1000) | 0x800;
            NO("NOT UNCACHED");
        }
    xsdt_table[4] = 36; sums(xsdt_table, 36, 9); CHECK(!ask() && strstr(said, ":IVRS=NO ACPI TABLE\r\n")); bench(); /* it demands nothing */
#if HV_UNIT_PORT
    /* A line for each memory block of the table, up to a limit, and then how many there are more. */
    CHECK(!ask() && !strstr(said, ":MEMORY:")); bench();
    for (uint32_t n = 0; n < 10; ++n)
        memory_block(n ? 0x22 : 0x20, n ? 8 : 7, n == 6 ? PORT + 1 : n, 0xfff, 0x7f000000 + n * 0x1000, 1);
    CHECK(!ask() && said_times("HV:IP:IOMMU:MEMORY:TYPE=") == 8 && strstr(said, "HV:IP:IOMMU:MEMORY:CUT=2\r\n"));
    CHECK(strstr(said, "HV:IP:IOMMU:MEMORY:TYPE=20:PA=7F000000:BYTES=1:FLAGS=7:FIRST=0:LAST=FFFF:PORT=1\r\n"));
    CHECK(strstr(said, "HV:IP:IOMMU:MEMORY:TYPE=22:PA=7F006000:BYTES=1:FLAGS=8:FIRST=301:LAST=FFF:PORT=0\r\n"));
    CHECK(strstr(said, "HV:IP:IOMMU:MEMORY:TYPE=22:PA=7F007000:BYTES=1:FLAGS=8:FIRST=7:LAST=FFF:PORT=1\r\n")); bench();
    /* The table is asked about the port where it was found, not about one that was written down. */
    memory_block(0x21, 7, PORT, 0, 0x7f000000, 0x1000); NO("IVRS MEMORY OF PORT");
    memory_block(0x21, 7, PORT, 0, 0x7f000000, 0x1000); asked_port = 0x0400; CHECK(!ask() && wants.port == 0x0400); bench();
    asked_port = 0x0100; NO("IVRS ALIAS OF PORT");
    asked_port = 0x0088; NO("IVRS PORT IS ALIAS");
    asked_port = 0x2300; NO("IVRS PORT NOT LISTED");
#endif
    ++ivrs[60]; NO("ACPI TABLE");
    unit.control = 0x401; NO("IOMMU IS ON");
}

/* ---- the block ---- */
#define REGION UINT64_C(0x103e000000) /* 64 MiB with a border of 1 GiB in the middle */
enum { RegionBytes = 0x4000000, Low = 0x9f000, Fixed = 0x2a5000 };
static IpMapCpu memory;
static IpMap map;
static uint8_t *ones;
static uint64_t closed_at;
#define UNIT_PAGE UINT64_C(0xe0010000) /* the configuration space of 00:02.0 */
static IpPciHide hide;
static uint32_t tables, nested;
#if HV_UNIT_PORT
enum { RingsBytes = 0x11000, Tracking = 0x123, Cuts = 40, Bridge = 0x00a8 };
static uint8_t bridge_functions;
/** What is closed around the port: all that a demand has room for. */
static const struct { uint64_t base, bytes; } port_range[IpShutRanges] = {
    {0xfd5c0000, 0x20000}, {0xfd4c0000, 0x40000}, {0xfd5fc000, 0x4000}, {0x2000000000, 0x200000}, {0x2040001000, 0x1000},
    {0xfd200000, 0x1000}, {0xfd3ff000, 0x1000}, {0xfd300000, 0x2000}};
static void the_port(void)
{
    IpShut *s = &hide.shut;
    s->places = 2;
    s->place[0].at = PORT;
    s->place[0].functions = 0xff;
    s->place[1].at = Bridge;
    s->place[1].functions = bridge_functions;
    s->ranges = IpShutRanges;
    for (uint32_t i = 0; i < IpShutRanges; ++i) { s->range[i].base = port_range[i].base; s->range[i].bytes = port_range[i].bytes; }
}
#endif
static const char *room(uint64_t fixed, uint32_t *t, uint32_t *n)
{
#if HV_UNIT_PORT
    return unit_room(&memory, fixed, &wants, &hide.shut, Cuts, RingsBytes, Tracking, t, n);
#else
    return unit_room(&memory, fixed, &wants, t, n);
#endif
}
static uint64_t rings_at;
static const char *build(const IpMapHidden hidden[2], uint32_t t, uint64_t shut)
{
#if HV_UNIT_PORT
    return unit_build(&mine, &wants, hidden, block_at + Fixed, t, shut, &hide, rings_at, RingsBytes);
#else
    return unit_build(&mine, &wants, hidden, block_at + Fixed, t, shut);
#endif
}
/** All of the loader's steps, with the block at this place of the region. @return as they. */
static const char *built(uint64_t offset)
{
    bench();
    memset(&mine, 0, sizeof mine);
    memset(&map, 0, sizeof map);
    const char *why = ask();
    memset(&hide, 0, sizeof hide);
    hide.unit = 0x10000u | unit_found.at >> 8;
    hide.memory = 0xe0000000;
#if HV_UNIT_PORT
    the_port();
#endif
    if (!why) why = room(Fixed, &tables, &nested);
    if (why) return why;
    block_at = REGION + offset;
    rings_at = block_at + 0x100000;
    block_bytes = Fixed + UNIT_PART(tables) + ((uint64_t)nested << 12);
    if (offset + 2 * block_bytes + 0x1000 > RegionBytes) return "THE TEST HAS NO ROOM";
    memset((void *)block_at, 0, (size_t)(2 * block_bytes + 0x1000));
    ones = (uint8_t *)block_at + 0x3000;
    closed_at = 0x7e123000;
    const uint64_t part = block_at + Fixed, nested_at = part + UNIT_PART(tables);
    const IpMapHidden hidden[2] = {{block_at, block_bytes, block_at + block_bytes}, {Low, 0x1000, block_at + 2 * block_bytes}};
    const StockNptPool pool = {(UINT64 *)nested_at, nested_at, nested, 0};
    why = ip_map_build(&map, &memory, hidden, 2, pool);
    if (!why) why = build(hidden, tables, closed_at);
    if (!why) why = unit_close(&map, ones, &mine.demand, &hide);
    return why;
}
static uint64_t nested_entry(uint64_t gpa)
{
    UINT64 *slot = 0;
    BOOLEAN flush = FALSE;
    return ip_map_leaf(&map, gpa, &slot, &flush) ? 0 : *slot;
}
static void the_block(void)
{
    static const uint64_t offsets[] = {0, 0x1000, 0x1ff000, 0x2000000 - Fixed - 0x1000, 0x2000000 - Fixed - 0x201000, 0x1f00000};
    for (uint32_t i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
        const char *why = built(offsets[i]);
        if (why) { printf("FAIL: at %llX: %s\n", (unsigned long long)offsets[i], why); ++failures; continue; }
        CHECK(!unit.writes && !unit.broken); /* nothing was written to the unit so far */
        CHECK(mine.at == block_at + Fixed && mine.demand.devices == mine.at && mine.mark == mine.demand.buffers + IpIommuBufferBytes);
        CHECK(mine.at + mine.bytes == block_at + block_bytes - ((uint64_t)nested << 12) && mine.seen.tables <= tables);
        CHECK(!ip_unit_page(&mine, mine.at - 0x1000) && !ip_unit_page(&mine, mine.at + mine.bytes) && ip_unit_page(&mine, mine.at));
        /* The registers are closed and their neighbours are not. */
        CHECK(cache_writes == 1);
        for (uint32_t n = 0; n < 0x1000; ++n) if (ones[n] != 0xff) { CHECK(!"the page of ones"); break; }
        for (uint64_t at = UNIT_AT; at < UNIT_AT + 0x4000; at += 0x1000)
            CHECK(nested_entry(at) == ((uint64_t)ones | 0x25 | STOCK_NPT_NX));
        CHECK(nested_entry(UNIT_PAGE) == ((uint64_t)ones | 0x25 | STOCK_NPT_NX) && strstr(said, "HV:IP:IOMMU:HIDDEN=10:PAGE=E0010000\r\n"));
        CHECK((nested_entry(UNIT_PAGE - 0x1000) & STOCK_NPT_FRAME) == UNIT_PAGE - 0x1000 && nested_entry(UNIT_PAGE - 0x1000) & 2);
        CHECK((nested_entry(UNIT_PAGE + 0x1000) & STOCK_NPT_FRAME) == UNIT_PAGE + 0x1000 && nested_entry(UNIT_PAGE + 0x1000) & 2);
        CHECK((nested_entry(UNIT_AT - 0x1000) & STOCK_NPT_FRAME) == UNIT_AT - 0x1000 && nested_entry(UNIT_AT - 0x1000) & 2);
        CHECK((nested_entry(UNIT_AT + 0x4000) & STOCK_NPT_FRAME) == UNIT_AT + 0x4000 && nested_entry(UNIT_AT + 0x4000) & 2);
        CHECK(ip_unit_register(&mine, UNIT_AT) && ip_unit_register(&mine, UNIT_AT + 0x3fff) &&
              !ip_unit_register(&mine, UNIT_AT - 1) && !ip_unit_register(&mine, UNIT_AT + 0x4000));
    }
    /* Room: a page less in the block, or a range that the table wants open in the hypervisor's memory. */
    CHECK(!built(0));
    memset(&mine, 0, sizeof mine);
    const IpMapHidden hidden[2] = {{block_at, block_bytes, block_at + block_bytes}, {Low, 0x1000, block_at + 2 * block_bytes}};
    CHECK(is(build(hidden, 3, closed_at), "IOMMU PAGES OUT") && strstr(said, "HV:IP:IOMMU:REFUSED=IOMMU PAGES OUT:TABLES=3\r\n"));
    memset(&mine, 0, sizeof mine);
    CHECK(is(build(hidden, tables, block_at + 0x1000), "IOMMU RANGE")); /* not ordinary memory */
#if HV_UNIT_PORT
    memset(&mine, 0, sizeof mine);
    rings_at = block_at - RingsBytes; /* memory of the guest's */
    CHECK(is(build(hidden, tables, closed_at), "IOMMU RINGS OUTSIDE"));
#endif
}

/** The answer of unit_room() has to be enough for a block that is as long as the answer makes it. Over 2 MiB of lengths,
 * so that the unit's part, the nested tables and both together each push the end over a border somewhere. */
static void the_room(void)
{
    uint32_t again = 0;
    bench();
    CHECK(!ask());
    for (uint64_t bytes = Fixed; bytes < Fixed + 0x200000; bytes += 0x1000) {
        uint32_t t = 0, n = 0, need_t = 0, need_n = 0, first = 0;
        const char *why = room(bytes, &t, &n);
#if HV_UNIT_PORT
        /* Hidden with the block are the pages of the tracking too, and none of them is one of the map's. */
        const uint64_t all = bytes + 0x1000 + ((uint64_t)Tracking << 12);
        CHECK(!why && !ip_map_pages(&memory, all + UNIT_PART(t), 2, IpMapLaterPlaces + 2 + Cuts, &need_n) &&
              !ip_map_pages(&memory, all + UNIT_PART(0), 2, IpMapLaterPlaces + 2 + Cuts, &first) &&
              !ip_iommu_pages(wants.misc, bytes + 0x2000 + ((uint64_t)n << 12), 2, 12, RingsBytes, &need_t));
        need_n += Tracking;
        first += Tracking;
#else
        CHECK(!why && !ip_map_pages(&memory, bytes + 0x1000 + UNIT_PART(t), 2, IpMapLaterPlaces + 2, &need_n) &&
              !ip_map_pages(&memory, bytes + 0x1000 + UNIT_PART(0), 2, IpMapLaterPlaces + 2, &first) &&
              !ip_iommu_pages(wants.misc, bytes + 0x2000 + ((uint64_t)n << 12), 2, 1, 0, &need_t));
#endif
        if (n < need_n || t < need_t) {
            printf("FAIL: room for %llX: %u and %u tables, needed %u and %u\n", (unsigned long long)bytes, t, n, need_t, need_n);
            ++failures;
            return;
        }
        again += first != need_n;
    }
    CHECK(again); /* or no length here has shown that it has to be asked twice */
}

/* ---- behind the entry ---- */
static const uint32_t devices_asked[] = {0x0010, 0x0039, 0x0218, 0x1300, 0xffff};
static char built_said[sizeof said]; /* what the steps in front of the start have said */
/** Where a write of every device to this address comes out; 1 for a fault, 2 where they differ. */
static uint64_t reaches(uint64_t at)
{
    uint64_t to = 0;
    for (uint32_t i = 0; i < sizeof devices_asked / sizeof *devices_asked; ++i) {
        const UnitGo g = go(devices_asked[i], at);
        const uint64_t its = g.how == UnitPasses ? g.to : 1;
        if (i && its != to) return 2;
        to = its;
    }
    return to;
}
#if HV_UNIT_PORT
/** Behind the start: the port reaches its rings where they are and nothing else, and no other device reaches the rings or
 * what is closed around the port. */
static void the_fence(void)
{
    char line[160];
    uint32_t wrong = 0;
    for (uint64_t at = REGION; at < REGION + RegionBytes; at += 0x1000) {
        const UnitGo g = go(PORT, at + 0xabc);
        wrong += at >= rings_at && at < rings_at + RingsBytes ? g.how != UnitPasses || g.to != at + 0xabc : g.how != UnitFaults;
    }
    CHECK(!wrong);
    static const uint64_t others[] = {0, 0x5000, Low, 0x7e123000, UNIT_AT, 0xfee00000, 0xe0300000, 0xfd5c0000, UINT64_C(0xfffffff000)};
    for (uint32_t i = 0; i < sizeof others / sizeof *others; ++i) CHECK(go(PORT, others[i]).how == UnitFaults);
    CHECK(reaches(rings_at) == rings_at + block_bytes && reaches(rings_at + RingsBytes - 1) == rings_at + block_bytes + RingsBytes - 1);
    for (uint32_t i = 0; i < IpShutRanges; ++i) {
        const uint64_t at = port_range[i].base, end = at + port_range[i].bytes;
        CHECK(reaches(at) == 1 && reaches(end - 1) == 1 && reaches(at - 1) == at - 1 && reaches(end) == end);
    }
    const uint64_t port = 0xe0000000 + ((uint64_t)PORT << 12), bridge = 0xe0000000 + ((uint64_t)Bridge << 12);
    for (uint32_t f = 0; f < 8; ++f) { /* all functions of the port; of the bridge those that the guest does not find */
        CHECK(reaches(port + (f << 12)) == 1);
        CHECK(reaches(bridge + (f << 12)) == (bridge_functions >> f & 1 ? 1 : bridge + (f << 12)));
    }
    CHECK(reaches(port - 1) == port - 1 && reaches(port + 0x8000) == port + 0x8000);
    CHECK(reaches(UNIT_PAGE) == 1 && reaches(UNIT_PAGE - 1) == UNIT_PAGE - 1 && reaches(UNIT_PAGE + 0x1000) == UNIT_PAGE + 0x1000);
    sprintf_s(line, sizeof line, "HV:IP:IOMMU:PORT=300:RINGS=%llX:BYTES=11000:ROOT=%llX:CLOSED=C\r\n",
              (unsigned long long)rings_at, (unsigned long long)mine.seen.port_root);
    CHECK(strstr(built_said, line) && mine.seen.port_root && mine.seen.port_root != mine.seen.root);
}
#endif
static void the_start(void)
{
    static const uint64_t offsets[] = {0, 0x2000000 - Fixed - 0x201000, 0x1f00000};
    for (uint32_t i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
#if HV_UNIT_PORT
        bridge_functions = i ? 0xff : 0x02; /* a device of its own, or one function of several */
#endif
        CHECK(!built(offsets[i]));
        CHECK(reaches(mine.mark) == mine.mark && !ip_unit_kept(&mine)); /* the unit is off, and the page is not written */
        strcpy_s(built_said, sizeof built_said, said);
        said[0] = 0;
        CHECK(!ip_unit_start(&mine, &clock) && !unit.broken && ip_unit_kept(&mine));
        for (uint32_t n = 0; n < 0x1000; n += 0xff8) {
            uint64_t *word = (uint64_t *)(mine.mark + n);
            *word ^= UINT64_C(1) << 63;
            CHECK(!ip_unit_kept(&mine));
            *word ^= UINT64_C(1) << 63;
        }
        CHECK(ip_unit_kept(&mine));
#if HV_IP_IOMMU == 2
        CHECK(!unit.writes && !mine.own.on && is(said, "HV:IP:IOMMU:OFF\r\n"));
        CHECK(reaches(mine.mark) == mine.mark && reaches(closed_at) == closed_at);
        said[0] = 0;
        events(); /* and its log is not touched */
        CHECK(!said[0] && !unit.broken && !unit.writes);
#else
        CHECK(strstr(said, "HV:IP:IOMMU:ON=1:CONTROL=1405\r\n") && !strstr(said, "FAILED"));
        CHECK(!unit.stale_devices && !unit.stale_domains && unit.control & 1);
        CHECK(reaches(closed_at) == 1 && reaches(closed_at + 0xfff) == 1);
        CHECK(reaches(closed_at - 1) == closed_at - 1 && reaches(closed_at + 0x1000) == closed_at + 0x1000);
        CHECK(reaches(UNIT_AT + 0x18) == 1 && reaches(Low + 8) == block_at + 2 * block_bytes + 8);
        CHECK(reaches(block_at) == block_at + block_bytes && reaches(mine.demand.devices) == mine.demand.devices + block_bytes);
#if HV_UNIT_PORT
        the_fence();
#endif
#if HV_IP_IOMMU == 3
        CHECK(strstr(said, "HV:IP:IOMMU:OPEN=") && mine.own.number == 2); /* the unit has forgotten the old entry */
        CHECK(reaches(mine.mark) == mine.mark && reaches(mine.mark + 0xfff) == mine.mark + 0xfff);
#else
        CHECK(!strstr(said, "OPEN") && mine.own.number == 1);
        for (uint64_t at = 0; at < block_bytes; at += 0x1000)
            if (reaches(block_at + at + 0x123) != block_at + block_bytes + at + 0x123) { CHECK(!"the block is closed"); break; }
#endif
#endif
    }
#if HV_IP_IOMMU != 2
    CHECK(!built(0));
    unit.control |= 1; said[0] = 0; /* somebody else was first: nothing is written */
    CHECK(is(ip_unit_start(&mine, &clock), "IOMMU IS ON") && !unit.writes && strstr(said, "FAILED=IOMMU IS ON:CONTROL=401:ON=0"));
    CHECK(!built(0));
    unit.stuck = 0; said[0] = 0;
    CHECK(is(ip_unit_start(&mine, &clock), "IOMMU REGISTER") && strstr(said, "FAILED=IOMMU REGISTER:AT=0:ON=1"));
#if HV_UNIT_PORT
    /* A device asks for memory in the moment the unit goes on. The port must not, for the loader has switched it off. */
    CHECK(!built(0));
    unit.storm = 1; said[0] = 0;
    CHECK(!ip_unit_start(&mine, &clock) && !mine.port_faults && mine.others == 1 && said_times("HV:IP:IOMMU:EVENT=") == 1);
    CHECK(!built(0));
    unit.storm = 1; unit.storm_of = UINT64_C(2) << 60 | (uint64_t)IpIommuDomainPort << 32 | PORT; said[0] = 0;
    CHECK(is(ip_unit_start(&mine, &clock), "LINK PORT DMA") && mine.port_faults == 1 && !mine.others && said_times("DEVICE=300") == 1);
#endif
#endif
}

/* ---- the log ---- */
#if HV_IP_IOMMU != 2
static void fault(uint64_t at) { unit_event(UINT64_C(2) << 60 | UINT64_C(1) << 32 | 0x0218, at); }
static void the_log(void)
{
    CHECK(!built(0) && !ip_unit_start(&mine, &clock) && !mine.faults && !mine.others);
    said[0] = 0;
    fault(closed_at); fault(closed_at + 0xff8); fault(closed_at - 8); fault(closed_at + 0x1000);
    unit_event(UINT64_C(1) << 60 | 0x0218, closed_at); /* of the same address, but no page fault */
    events();
    CHECK(mine.faults == 2 && mine.others == 3 && said_times("HV:IP:IOMMU:EVENT=") == 5 && !unit.broken);
    CHECK(strstr(said, ":DEVICE=218:FIRST=2000000100000218:AT=7E123000\r\n") && !strstr(said, "LOG="));

    said[0] = 0; /* a device that does not stop: the calls have an end */
    for (uint32_t i = 0; i < 40; ++i) fault(closed_at);
    events();
    CHECK(said_times("HV:IP:IOMMU:EVENT=") == IpUnitCalls && mine.faults == 2 + IpUnitCalls);
    events(); events();
    CHECK(mine.faults == 42);

    said[0] = 0; /* a log that is off and stays so: no record, and still an end */
    for (uint32_t i = 0; i < 256; ++i) fault(closed_at);
    CHECK(unit.status & 1);
    for (uint32_t i = 0; i < 16; ++i) events();
    CHECK(mine.faults == 42 + 255 && unit.status & 8); /* emptied, then started again */
#if HV_UNIT_PORT
    CHECK(said_times("LOG=") == 1 && strstr(said, "HV:IP:IOMMU:LOG=WAS FULL OR OFF:LOST=1\r\n"));
#else
    CHECK(!strstr(said, "LOG="));
#endif
    said[0] = 0;
    unit.keeps = 2;
    unit.status |= 1;
    events();
    CHECK(said_times("HV:IP:IOMMU:LOG=IOMMU LOG STILL RUNS") == IpUnitCalls && mine.faults == 42 + 255);
}
#if HV_UNIT_PORT
enum { Ms = Second / 1000, Others = 0x0218 };
static void fault_of(uint32_t device, uint64_t at) { unit_event(UINT64_C(2) << 60 | UINT64_C(2) << 32 | device, at); }
static const char *look(void) { return ip_unit_look(&mine, &clock, 1); }
/** The unit is on, nothing was said yet, and the time of the first look has come. */
static void looks(void)
{
    silent = 0;
    CHECK(!built(0) && !ip_unit_start(&mine, &clock) && mine.demand.port == PORT);
    silent = &mine.lock;
    said[0] = 0;
}
/** Processor 0 looks while the guest runs. */
static void the_look(void)
{
    looks();
    uint32_t reads = unit.reads;
    CHECK(!look() && unit.reads > reads && !mine.lock && !said[0]);
    reads = unit.reads;
    const uint64_t first = unit.now;
    while (unit.now < first + 9 * Ms) CHECK(!look() && unit.reads == reads); /* at most every 10 ms */
    unit.now = first + 11 * Ms;
    CHECK(!look() && unit.reads > reads);

    /* Another device is no reason to stop. The first 32 of its records get a line, then each power of two. */
    looks();
    for (uint32_t i = 0; i < 100; ++i) fault_of(Others, i % 2 ? closed_at : 0x5000);
    for (uint32_t i = 0; i < 8; ++i) { CHECK(!look() && !mine.lock); unit.now += 11 * Ms; }
    CHECK(mine.faults == 50 && mine.others == 50 && !mine.port_faults && said_times("HV:IP:IOMMU:EVENT=") == 33);
    /* The port is one, whatever it wanted, and its record always gets a line. */
    fault_of(PORT, 0x6000);
    CHECK(is(look(), "LINK PORT DMA") && !mine.lock && mine.port_faults == 1 && mine.faults == 50 && mine.others == 50);
    CHECK(strstr(said, "HV:IP:IOMMU:EVENT=PAGE FAULT:DEVICE=300:FIRST=2000000200000300:AT=6000\r\n"));
    looks();
    fault_of(PORT, closed_at);
    CHECK(is(look(), "LINK PORT DMA") && mine.port_faults == 1 && !mine.faults);
    looks(); /* the record may have been taken by someone else, a question of the fixture */
    fault_of(PORT, 0x6000);
    events();
    CHECK(mine.port_faults == 1 && !mine.others && said_times("DEVICE=300") == 1 && is(look(), "LINK PORT DMA") &&
          said_times("DEVICE=300") == 1);
    looks(); /* a record without a device is not the port's, also where the port has no map */
    mine.demand.port = IP_IOMMU_NO_PORT;
    unit_event(UINT64_C(5) << 60, 0x7000);
    CHECK(!look() && !mine.port_faults && mine.others == 1);

    /* A log that stays off is asked once, says it once, and then rests for a second. */
    looks();
    unit.keeps = 2;
    unit.status |= 1;
    uint64_t before = unit.now;
    CHECK(!look() && said_times("LOG=IOMMU LOG STILL RUNS") == 1 && unit.now - before < 40 * Ms && !mine.lock);
    reads = unit.reads;
    before = unit.now;
    unit.now = before + 990 * Ms;
    CHECK(!look() && unit.reads == reads);
    unit.now = before + 1010 * Ms;
    CHECK(!look() && unit.reads > reads && said_times("LOG=IOMMU LOG STILL RUNS") == 2);
    for (uint32_t i = 0; i < 98; ++i) { unit.now += 1100 * Ms; CHECK(!look()); }
    CHECK(mine.names == 100 && said_times("LOG=IOMMU LOG STILL RUNS") == 33);
    /* So does one that was full and runs again. */
    looks();
    for (uint32_t i = 0; i < 256; ++i) fault_of(Others, 0x5000);
    for (uint32_t i = 0; i < 100 && !mine.own.lost; ++i) { CHECK(!look()); if (!mine.own.lost) unit.now += 11 * Ms; }
    CHECK(mine.own.lost == 1 && mine.others == 255 && mine.names == 1 && unit.status & 8);
    CHECK(said_times("LOG=") == 1 && strstr(said, "HV:IP:IOMMU:LOG=WAS FULL OR OFF:LOST=1\r\n"));
    fault_of(PORT, 0x6000);
    before = unit.now;
    unit.now = before + 990 * Ms; CHECK(!look() && !mine.port_faults);
    unit.now = before + 1010 * Ms; CHECK(is(look(), "LINK PORT DMA"));

    /* The log has one reader. A look does not wait, and the next exit looks again. */
    looks();
    silent = 0;
    fault_of(PORT, 0x6000);
    mine.lock = 3;
    reads = unit.reads;
    before = unit.now;
    CHECK(!look() && unit.reads == reads && mine.lock == 3 && !mine.look && unit.now - before < Ms);
    /* A stop waits, but not for ever. */
    events();
    CHECK(unit.reads == reads && mine.lock == 3 && unit.now - before > 990 * Ms && unit.now - before < 1100 * Ms &&
          is(said, "HV:IP:IOMMU:LOG=HELD\r\n"));
    given_at = unit.now + 300 * Ms;
    said[0] = 0;
    events();
    CHECK(!mine.lock && !given_at && mine.port_faults == 1 && said_times("DEVICE=300") == 1 && !strstr(said, "HELD"));
    /* Its own look was ended by a fault. */
    mine.lock = 1;
    fault_of(PORT, 0x6000);
    said[0] = 0;
    reads = unit.reads;
    before = unit.now;
    events();
    CHECK(unit.reads == reads && mine.lock == 1 && unit.now - before < Ms && is(said, "HV:IP:IOMMU:LOG=HELD HERE\r\n"));
    mine.lock = 0;
    CHECK(!unit.broken);
}
#endif
#endif

int main(void)
{
    if (VirtualAlloc((void *)REGION, RegionBytes, 0x3000, 4) != (void *)REGION) { /* reserve, commit; read and write */
        printf("ip_iommu_take_test: FAILED: no memory at %llX\n", REGION);
        return 1;
    }
    ip_map_cpu_init(&memory, 1u << 12 | 1u << 26, 40 | 48 << 8, 0, UINT64_C(0x0007040600070406));
    ip_map_cpu_set(&memory, 0xfe, 8);
    ip_map_cpu_set(&memory, 0x2ff, 0x806);
    ip_map_cpu_set(&memory, 0x200, 0xc0000000); /* 3 to 4 GiB is UC */
    ip_map_cpu_set(&memory, 0x201, 0xffc0000800);
#if HV_UNIT_PORT
    bridge_functions = 0xff;
#endif
    questions();
    the_block();
    the_room();
    the_start();
#if HV_IP_IOMMU != 2
    the_log();
#if HV_UNIT_PORT
    the_look();
#endif
#endif
    if (failures) { printf("ip_iommu_take_test: %d FAILED\n", failures); return 1; }
    printf("ip_iommu_take_test: ok\n");
    return 0;
}
