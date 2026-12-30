/** @file Host test of firmware/ip_iommu_start.h against the model of the unit in ip_iommu_model.h, which also says
 * what it does not show. Trial 529 is the machine without a unit.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_iommu_start_test.c, run without arguments. With /DHV_UNIT_PORT=1 also
 * what the table may demand for the port. */
#define HV_NPT_HOST_TYPES /* ip_map.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
static uint64_t tsc(void);
static uint64_t unit_read(uint32_t at);
static void unit_write(uint32_t at, uint64_t value);
#define IP_CLOCK_TSC() tsc()
#define IP_IOMMU_READ(u, at) ((void)(u), unit_read(at))
#define IP_IOMMU_WRITE(u, at, value) ((void)(u), unit_write(at, value))
#include "../../firmware/ip_iommu_start.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- memory ---- */
enum { PoolMost = 512, Own = 0x261e000 };
#define Block UINT64_C(0xbb3c3000) /* trial 525 */
static uint64_t *pool_memory, *devices;
static StockNptPool pool;
static __declspec(align(4096)) IpIommuBuffers buffers;
static IpIommuDemand demand;
static const uint64_t *unit_page(uint64_t at)
{
    if (at >= demand.devices && at - demand.devices < IpIommuDeviceBytes) return devices + (at - demand.devices) / 8;
    return stock_npt_pool_at(&pool, at);
}
static const uint64_t *page(void *ctx, uint64_t at) { (void)ctx; return unit_page(at); }
#define UNIT_BUFFERS (&buffers)
#define UNIT_BUFFERS_AT demand.buffers
#include "ip_iommu_model.h"

static uint8_t table[1024];
static IpIommuRegisters registers;
static IpIommuBlock block;
static IpIommuAsked asked;

static const char *reader(void *ctx, uint32_t at, uint64_t *value) { (void)ctx; *value = unit_read(at); return 0; }
/** What a loader reads, and where its block came to lie. */
static void bench(void)
{
    reset();
    memset(table, 0, sizeof table);
    for (uint32_t i = 0; i + 1 < sizeof recorded; i += 2) table[i / 2] = (uint8_t)(digit(recorded[i]) << 4 | digit(recorded[i + 1]));
    static const IpIommuBlock b = {0x080b540f, 0, 0x142800};
    block = b;
    memset(&asked, 0, sizeof asked);
    asked.units = 1;
    asked.id = 0x0010;
    asked.block.capability = 0x40;
    asked.block.enabled = 1;
    asked.block.base = 0xfec10000;
    asked.head = block.head;
    asked.registers = &registers;
    asked.port = 0x0300;
    asked.table = table;
    asked.len = 0x180;
    memset(&demand, 0, sizeof demand);
    demand.hiddens = 2;
    demand.hidden[0].start = Block;
    demand.hidden[0].bytes = Own + IpIommuDeviceBytes + IpIommuBufferBytes + (PoolMost << 12);
    demand.hidden[0].shown = Block + demand.hidden[0].bytes;
    demand.hidden[1].start = 0x9f000;
    demand.hidden[1].bytes = 0x1000;
    demand.hidden[1].shown = Block + 2 * demand.hidden[0].bytes;
    demand.rings.start = Block + 0x5000;
    demand.rings.bytes = 0x23000;
    demand.devices = Block + Own;
    demand.buffers = demand.devices + IpIommuDeviceBytes;
    pool.virt = pool_memory;
    pool.phys = demand.buffers + IpIommuBufferBytes;
    pool.pages = PoolMost;
    pool.used = 0;
}
static IpIommuAnswer ask(void)
{
    ip_iommu_registers(reader, 0, block.head, &registers);
    return ip_iommu_ask(&asked, &block, &demand);
}
static IpIommuSeen seen;
static IpIommu mine;
/** All steps up to the start. */
static void ready(void)
{
    const IpIommuAnswer a = ask();
    const char *why = a.why ? a.why : ip_iommu_build(&demand, &pool, devices);
    if (!why) why = ip_iommu_check(&demand, page, 0, &seen).why;
    if (why) { printf("FAIL: not ready: %s\n", why); ++failures; }
}
static IpIommuAnswer start(void)
{
    memset(&buffers, 0x5a, sizeof buffers); /* nobody promises zeros */
    return ip_iommu_start(&mine, &demand, page, 0, &seen, 0x1000, &buffers, &clock);
}
/** On, with nothing left that the unit has read before, and each device where it belongs. */
static int protects(void)
{
    const UnitGo other = go(0x0010, Block), low = go(0xffff, 0x9f123), rings = go(asked.port, demand.rings.start);
    return !unit.broken && unit.control & 1 && !unit.stale_devices && !unit.stale_domains && !unit.exclusion && !unit.limit &&
           other.how == UnitPasses && other.to == demand.hidden[0].shown &&
           low.how == UnitPasses && low.to == demand.hidden[1].shown + 0x123 &&
           (asked.port == IP_IOMMU_NO_PORT ||
            (rings.how == UnitPasses && rings.to == demand.rings.start && go(asked.port, demand.devices).how == UnitFaults));
}

/* ---- what is asked before ---- */
static void no(int line, const char *name)
{
    unit.writes = 0;
    const IpIommuAnswer a = ask();
    if (!is(a.why, name) || unit.writes || unit.broken) {
        printf("FAIL: line %d: %s expected, got %s, %u writes, %s\n", line, name, a.why ? a.why : "nothing", unit.writes,
               unit.broken ? unit.broken : "");
        ++failures;
    }
    bench();
}
#define NO(name) no(__LINE__, name)
/** Append an IVMD (pp. 308, 309). */
static void ivmd_for(uint8_t type, uint32_t first, uint32_t last, uint32_t segment, uint8_t flags, uint64_t base, uint64_t bytes)
{
    uint8_t *b = table + asked.len;
    b[0] = type;
    b[1] = flags;
    put16(b + 2, 32);
    put16(b + 4, first);
    put16(b + 6, last);
    put16(b + 8, segment);
    put64(b + 16, base);
    put64(b + 24, bytes);
    asked.len += 32;
}
/** One of type 20h, all devices. */
static void ivmd(uint8_t flags, uint64_t base, uint64_t bytes) { ivmd_for(0x20, 0, 0, 0, flags, base, bytes); }
#if HV_UNIT_PORT
/** Memory that the firmware wants for the port, 0300h. What refuses is a block for the port alone that is no exclusion
 * range. Behind every other one the start goes on, and the port still reaches its rings and nothing else. */
static void check_port_memory(void)
{
    static const struct { uint8_t type; uint16_t first, last, segment; uint8_t flags; int refuses; } block_of[] = {
        {0x21, 0x0300, 0, 0, 7, 1}, {0x21, 0x0300, 0xffff, 0, 6, 1}, /* bytes 6 and 7 are reserved in type 21h */
        {0x22, 0x0300, 0x0300, 0, 7, 1},
        {0x21, 0x0300, 0, 0, 8, 0}, {0x21, 0x0300, 0, 0, 0xf, 0}, {0x22, 0x0300, 0x0300, 0, 8, 0},
        {0x22, 0x0000, 0x0300, 0, 7, 0}, {0x22, 0x0300, 0x0301, 0, 7, 0}, {0x22, 0x0000, 0xffff, 0, 7, 0},
        {0x22, 0x0000, 0x0fff, 0, 8, 0}, /* the board of the comment at ip_iommu_port_needs() */
        {0x20, 0, 0, 0, 7, 0}, {0x20, 0x0300, 0x0300, 0, 7, 0}, {0x20, 0, 0, 0, 8, 0},
        {0x21, 0x0301, 0, 0, 7, 0}, {0x22, 0x0308, 0x0308, 0, 7, 0}, /* other devices, */
        {0x21, 0x0300, 0, 1, 7, 0}, {0x22, 0x0300, 0x0300, 1, 7, 0}  /* and those of another segment */
    };
    const uint64_t at = 0x7f000000;
    for (uint32_t i = 0; i < sizeof block_of / sizeof *block_of; ++i) {
        for (uint32_t n = 0; n < 3; ++n) { /* of one byte too: a system may round it up (p. 309). Of none it demands nothing */
            static const uint64_t bytes[] = {0x2000, 1, 0};
            bench();
            ivmd_for(block_of[i].type, block_of[i].first, block_of[i].last, block_of[i].segment, block_of[i].flags, at, bytes[n]);
            const IpIommuAnswer a = ask();
            if (block_of[i].refuses && bytes[n] ? !is(a.why, "IVRS MEMORY OF PORT") || a.value != at : a.why != 0) {
                printf("FAIL: block %u: %s\n", i, a.why ? a.why : "not refused");
                ++failures;
            }
            if (a.why) continue;
            ready();
            CHECK(!start().why && protects() && go(asked.port, at).how == UnitFaults && go(asked.port, at + 0xfff).how == UnitFaults);
            CHECK(go(0x0010, at).how == UnitPasses && go(0x0010, at).to == at);
        }
        if (!block_of[i].refuses) continue;
        bench(); /* without a port nobody asks */
        asked.port = IP_IOMMU_NO_PORT;
        ivmd_for(block_of[i].type, block_of[i].first, block_of[i].last, 0, block_of[i].flags, at, 0x2000);
        CHECK(!ask().why);
    }
    bench();
    ivmd_for(0x21, 0x0300, 0, 0, 0, at, 0x1000); NO("IVRS MEMORY NOT TO MAP"); /* what was refused before still is */
    ivmd_for(0x22, 0x0000, 0x0fff, 0, 8, 0xfec10000, 1); NO("IVRS MEMORY IN HOLE");
}
#endif
/** The bench's table with a block of type 10h in place of that of type 11h (pp. 295, 298): 16 bytes shorter. */
static void old_block(uint32_t features)
{
    table[48] = 0x10;
    put16(table + 48 + 2, 0x150 - 16);
    for (uint32_t i = 0; i < 4; ++i) table[48 + 20 + i] = (uint8_t)(features >> 8 * i);
    memmove(table + 48 + 24, table + 48 + 40, 0x150 - 40);
    asked.len -= 16;
}
static void check_ask(void)
{
    uint32_t sum = 0;
    bench();
    for (uint32_t i = 0; i < 0x180; ++i) sum += table[i];
    CHECK(!(sum & 0xff) && !memcmp(table, "IVRS", 4)); /* copied as it was */
    CHECK(!ask().why && !unit.writes && !unit.broken);
    CHECK(demand.registers == 0xfec10000 && demand.port == 0x300 && demand.misc == 0x142800 && demand.links == 0x400);
    CHECK(demand.features == unit.features && !demand.features2);

    bench(); asked.units = 0; NO("NO IOMMU"); /* trial 529 */
    asked.units = 2; NO("MORE THAN ONE IOMMU");
    unit.control = ~UINT64_C(0); NO("READS AS ONES");
    unit.control |= 1; NO("IOMMU IS ON");
    unit.control |= 1u << 22; NO("IOMMU CONTROL"); /* the SMI filter */
    unit.control |= 4; NO("IOMMU CONTROL");
    unit.control |= 1u << 12; NO("IOMMU CONTROL");
    unit.status |= 8; NO("IOMMU STILL RUNS");
    unit.status |= 0x10; NO("IOMMU STILL RUNS");
    unit.exclusion |= 1; NO("IOMMU EXCLUSION RANGE");
    unit.features |= 0xc00; NO("IOMMU LEVELS");
    asked.block.enabled = 0; NO("IOMMU NOT ENABLED");
    asked.block.base = 0; put64(table + 56, 0); NO("IOMMU BASE");
    unit.features |= 0x200; NO("IOMMU BASE"); /* 512 KiB have to lie on 512 KiB */
    put16(table + 37, 48 | 48 << 7); NO("IVRS OTHER WIDTH"); /* 48 bits for a unit that has 40, and the other way */
    block.misc = 48u << 8 | 48u << 15; NO("IVRS OTHER WIDTH");
    put16(table + 37, 40 | 48 << 7); NO("IVRS OTHER WIDTH"); /* what goes in alone */
    put16(table + 37, 48 | 48 << 7); block.misc = 48u << 8 | 48u << 15; CHECK(!ask().why && ip_iommu_width(demand.misc) == 48); bench();
    put16(table + 37, 52 | 64 << 7); block.misc = 52u << 8 | 64u << 15; NO("IOMMU WIDTH");
    table[36] &= ~1; NO("IVRS OTHER FEATURES"); /* the table says that the unit has none */
    asked.ivrs = "NO ACPI TABLE"; block.misc = 52u << 8 | 64u << 15; NO("IOMMU WIDTH");
    asked.ivrs = "NO ACPI TABLE"; CHECK(!ask().why && demand.misc == 0x142800); bench();
    demand.hiddens = 0; CHECK(!ask().why); bench(); /* before there is a block */
    demand.hiddens = IpMapHiddenMost + 1; NO("IOMMU RANGE");
    demand.hidden[0].start = 0xfec00000; NO("IOMMU RANGE"); /* over the registers */
    asked.port = 0x0100; NO("IVRS ALIAS OF PORT");

    static const uint32_t used[] = {6, 10, 11}; /* what is made or done differently by them */
    for (uint32_t i = 0; i < sizeof used / sizeof *used; ++i) { unit.features ^= UINT64_C(1) << used[i]; NO("IVRS OTHER FEATURES"); }
    put64(table + 72, unit.features | 0x200); NO("IVRS OTHER FEATURES"); /* the table names 512 KiB, the register 16 */
    unit.features2 = 0x800; NO("IVRS OTHER FEATURES");
    unit.features ^= 4; CHECK(!ask().why); bench();

    /* A table that knows type 10h only. IASup 5, counters 16:13 and 22:17, HATS 31:30. */
    old_block(0x20); CHECK(!ask().why && demand.links == 0x400); bench();
    old_block(0xff | 0x1f00 | 0x1fu << 23 | 3u << 28); CHECK(!ask().why); bench(); /* and all that is not used here */
    old_block(0); NO("IVRS OTHER FEATURES");
    static const uint32_t wrong_bit[] = {13, 16, 17, 22, 30, 31};
    for (uint32_t i = 0; i < sizeof wrong_bit / sizeof *wrong_bit; ++i) { old_block(0x20 | 1u << wrong_bit[i]); NO("IVRS OTHER FEATURES"); }
    unit.features |= 0x400; old_block(0x20 | 1u << 30); CHECK(!ask().why); bench(); /* five levels in both */
    asked.block.base = 0xfec00000; put64(table + 56, 0xfec00000); /* 512 KiB of registers in both, or in one */
    unit.features |= 0x200; old_block(0x20 | 1u << 13); CHECK(!ask().why); bench();
    asked.block.base = 0xfec00000; put64(table + 56, 0xfec00000);
    unit.features |= 0x200; old_block(0x20); NO("IVRS OTHER FEATURES");
    uint8_t newer[40]; /* behind it one of type 11h: what the old one says is of no matter then */
    memcpy(newer, table + 48, sizeof newer);
    put16(newer + 2, sizeof newer);
    old_block(0);
    memcpy(table + asked.len, newer, sizeof newer);
    asked.len += sizeof newer;
    CHECK(!ask().why); bench();

    /* Memory of the firmware: where a device needs it, and where it finds its way or not. */
    ivmd(1 | 2 | 4, 0x7f000000, 0x100000); CHECK(!ask().why); bench();
    ivmd(8, 0x7f000000, 0x100000); CHECK(!ask().why); bench(); /* as an exclusion range */
    ivmd(8 | 2, 0x7f000000, 0x100000); CHECK(!ask().why); bench(); /* there the rights are ignored */
    ivmd(0, 0x7f000000, 0x1000); NO("IVRS MEMORY NOT TO MAP");
    ivmd(1 | 2, 0x7f000000, 0x100000); NO("IVRS MEMORY ONE RIGHT"); /* to read only: the map would let them write */
    ivmd(1 | 4, 0x7f000000, 0x100000); NO("IVRS MEMORY ONE RIGHT");
    ivmd(2, 0x7f000000, 0x100000); NO("IVRS MEMORY ONE RIGHT");
    ivmd(7, Block + 0x1000, 0x1000); NO("IVRS MEMORY IN BLOCK");
    ivmd(7, 0x9e800, 0x1000); NO("IVRS MEMORY IN BLOCK"); /* the page below 1 MiB, the second range */
    ivmd(7, 0xfec13000, 0x1000); NO("IVRS MEMORY IN HOLE");
    ivmd(7, UINT64_C(0xfcfffff000), 0x2000); NO("IVRS MEMORY IN HOLE");
    ivmd(7, UINT64_C(0xffffffffff), 0x2); NO("IVRS MEMORY IN HOLE");
    ivmd(7, UINT64_C(1) << 41, 0x1000); NO("IVRS MEMORY IN HOLE"); /* above the width */
    ivmd(7, 0x7f000000, ~UINT64_C(0)); NO("IVRS MEMORY IN BLOCK");
    demand.closeds = 1; demand.closed[0].start = 0xfe000000; demand.closed[0].bytes = 0x1000;
    ivmd(7, 0xfe000000, 0x10); NO("IVRS MEMORY IN HOLE");

    /* The link settings: the newest block for the unit counts, wherever it stands. Two of them in one table. */
    static const struct { uint8_t type, flags; uint32_t links; } link[] = {{0x11, 0x2f, 0xf02}, {0x10, 0x2f, 0x400}, {0x40, 0x01, 0x402}, {0x11, 0x02, 0x500}, {0x11, 0x04, 0x600}, {0x11, 0x08, 0xc00}};
    for (uint32_t i = 0; i < sizeof link / sizeof *link; ++i) {
        memcpy(table + asked.len, table + 48, 40); /* without its devices */
        put16(table + asked.len + 2, 40);
        table[asked.len] = link[i].type;
        table[asked.len + 1] = link[i].flags;
        if (link[i].type == 0x10) { put16(table + asked.len + 2, 24); memset(table + asked.len + 24, 0, 16); }
        asked.len += link[i].type == 0x10 ? 24 : 40;
        CHECK(!ask().why && demand.links == link[i].links);
        bench();
    }
    unit.control = 0xb00; CHECK(!ask().why && demand.links == 0x400); bench(); /* the table says 0 for these three */
    asked.ivrs = "NO ACPI TABLE"; unit.control = 0x900; CHECK(!ask().why && demand.links == 0xd00); bench();
    unit.control = 0; CHECK(!ask().why && demand.links == 0x400); bench();
    asked.head |= 1u << 25; CHECK(!ask().why && demand.links == 0x402); bench(); /* a tunnel is not left open */
    unit.control |= 0xf << 18; CHECK(!ask().why && demand.links == 0x400); bench(); /* CRW means nothing */
    unit.control |= UINT64_C(1) << 41; CHECK(!ask().why && demand.links == 0x400); bench();
    unit.control |= UINT64_C(1) << 41; unit.features |= UINT64_C(1) << 44;
    CHECK(!ask().why && demand.links == (0x400 | UINT64_C(1) << 41)); bench();
}

/* ---- the start ---- */
static void check_start(void)
{
    static const uint32_t order[] = {0x0000, 0x0008, 0x2000, 0x2008, 0x0020, 0x0028, 0x0010, 0x2010, 0x2018, 0x2020, 0x0018, 0x2008};
    bench();
    ready();
    CHECK(go(0x0010, Block).to == Block); /* as long as it is off */
    CHECK(!start().why && mine.on == 1 && protects());
    CHECK(unit.writes == 12 && unit.ons == 1 && !memcmp(unit.order, order, sizeof order));
    CHECK(unit.table == (demand.devices | 0x1ff) && unit.control == 0x1405 && !(unit.status & 1));

    /* The same without INVALIDATE_IOMMU_ALL, for all devices and both domains, and without a port. */
    for (uint32_t n = 0; n < 2; ++n) {
        bench();
        unit.features &= ~UINT64_C(0x40);
        put64(table + 72, unit.features);
        if (n) asked.port = IP_IOMMU_NO_PORT;
        ready();
        CHECK(!start().why && protects() && mine.number == IpIommuDevices / IpIommuBatch + 1);
    }
    bench(); /* a tunnel */
    asked.head |= 1u << 25;
    ready();
    CHECK(!start().why && protects() && unit.control == 0x1407);
    bench(); /* the table recommends HtTunEn, and the unit has no tunnel: it need not keep the bit (p. 206) */
    table[49] |= 1;
    ready();
    CHECK(demand.links == 0x402);
    unit.drops = 2;
    CHECK(!start().why && protects() && unit.control == 0x1405);

    bench(); /* the answer comes while the processor is held up for longer than it would wait */
    ready();
    unit.hold = 3 * (uint64_t)Second;
    CHECK(!start().why && protects());
    bench(); /* the same while it waits for the Run bits */
    ready();
    unit.wakes = 2000000;
    unit.hold = 3 * (uint64_t)Second;
    CHECK(!start().why && protects());
    bench(); /* nearly a second */
    ready();
    unit.delay = Second / 100 * 99;
    CHECK(!start().why && protects());
}

/** Refused with the unit as it was. */
static void untouched(int line, const char *name)
{
    static Unit was;
    unit.writes = unit.reads = 0;
    was = unit;
    const IpIommuAnswer a = start();
    was.reads = unit.reads;
    if (!is(a.why, name) || mine.on || memcmp(&was, &unit, sizeof unit)) {
        printf("FAIL: line %d: %s expected, got %s, on %u, %u writes\n", line, name, a.why ? a.why : "nothing", mine.on, unit.writes);
        ++failures;
    }
    uint32_t got = 7;
    IpIommuEvent e;
    unit.reads = 0;
    CHECK(!ip_iommu_event(&mine, &e, &got) && !got && !unit.reads); /* there is no log */
    bench();
    ready();
}
#define UNTOUCHED(name) untouched(__LINE__, name)
/** Stopped behind the first write. */
static void stopped(int line, const char *name, uint64_t value)
{
    const uint64_t from = unit.now;
    const IpIommuAnswer a = start();
    if (!is(a.why, name) || (value != ~UINT64_C(0) && a.value != value) || !mine.on || unit.broken || unit.now - from > (uint64_t)Second / 10 * 11) {
        printf("FAIL: line %d: %s expected, got %s with %llx, on %u, %s, %llu ms\n", line, name, a.why ? a.why : "nothing",
               (unsigned long long)a.value, mine.on, unit.broken ? unit.broken : "no rule broken", (unsigned long long)(unit.now - from) / 1000000);
        ++failures;
    }
}
#define STOPPED(name, value) stopped(__LINE__, name, value)
#define ANY_STATUS (~UINT64_C(0))
static void check_stops(void)
{
    IpIommuEvent e;
    uint32_t got;
    bench();
    ready();
    devices[4 * 0x1234] &= ~UINT64_C(1); /* one of 65536 lets everything pass: the walk says no, and so does the start */
    CHECK(is(ip_iommu_check(&demand, page, 0, &seen).why, "IOMMU ENTRY V"));
    UNTOUCHED("IOMMU NOT CHECKED");
    demand.devices += 0x1000; UNTOUCHED("IOMMU NOT CHECKED"); /* the walk has agreed to another place */
    demand.buffers += 0x1000; UNTOUCHED("IOMMU NOT CHECKED");
    demand.devices = demand.buffers = seen.devices = seen.buffers = 0; UNTOUCHED("IOMMU NOT CHECKED"); /* they agree on nothing */
    unit.features ^= UINT64_C(1) << 50; UNTOUCHED("IOMMU OTHER UNIT");
    unit.features = ~UINT64_C(0); UNTOUCHED("IOMMU OTHER UNIT"); /* it does not answer any more */
    unit.control |= 1; UNTOUCHED("IOMMU IS ON"); /* since it was asked */
    unit.control |= 1u << 13; UNTOUCHED("IOMMU CONTROL");
    unit.status |= 0x10; UNTOUCHED("IOMMU STILL RUNS");
    unit.status |= 8; UNTOUCHED("IOMMU STILL RUNS");

    static const uint32_t all[] = {0x0000, 0x0008, 0x2000, 0x2008, 0x0020, 0x0028, 0x0010, 0x2010, 0x2018};
    for (uint32_t i = 0; i < sizeof all / sizeof *all; ++i) {
        unit.stuck = all[i];
        STOPPED("IOMMU REGISTER", all[i]);
        /* Never on with a register that is wrong, and not by asking for its log either: that one has an old
         * overflow and does not run, but it is not ours. */
        for (uint32_t k = 0; k < 40; ++k) CHECK(!ip_iommu_event(&mine, &e, &got) && !got);
        CHECK(!unit.ons && unit.writes == i + 1);
        bench();
        ready();
    }
    unit.stuck = 0x18; STOPPED("IOMMU REGISTER", 0x18); bench(); ready();
    unit.drops = 0x400; STOPPED("IOMMU REGISTER", 0x18); bench(); /* Coherent */
    asked.head |= 1u << 25; ready();
    unit.drops = 2; STOPPED("IOMMU REGISTER", 0x18); bench(); ready(); /* a tunnel that stays open */
    unit.still = 0x10; STOPPED("IOMMU NOT RUNNING", ANY_STATUS); bench(); ready();
    unit.still = 8; STOPPED("IOMMU NOT RUNNING", ANY_STATUS); bench(); ready();
    unit.gone = 1; STOPPED("IOMMU NOT RUNNING", ANY_STATUS); bench(); ready(); /* ones are no Run bits */
    unit.delay = Never; STOPPED("IOMMU NO ANSWER", ANY_STATUS); CHECK(unit.stale_devices == IpIommuDevices); bench(); ready();
    unit.delay = 2 * (uint32_t)Second; STOPPED("IOMMU NO ANSWER", ANY_STATUS); bench(); ready();

    /* Somebody writes to the tables behind the check: before the start, and while it is under way. */
    devices[4 * 0x1234] = 0;
    STOPPED("IOMMU ENTRY V", 0x1234); bench(); ready();
    unit.stray = devices + 4 * 0xffff;
    unit.strays = 0;
    STOPPED("IOMMU ENTRY V", 0xffff); CHECK(go(0xffff, Block).to == Block); bench(); ready(); /* and what it means */
    unit.stray = stock_npt_pool_at(&pool, seen.root) + 1; /* 512 GiB that lead nowhere */
    unit.strays = 0;
    STOPPED("IOMMU NO WAY", UINT64_C(1) << 39); bench(); ready();

    /* A command that it does not know: it stops, and its log says where. */
    unit.refuses = 1;
    STOPPED("IOMMU COMMAND REFUSED", ANY_STATUS);
    CHECK(!ip_iommu_event(&mine, &e, &got) && got && e.code == 5 && is(e.name, "COMMAND UNKNOWN") &&
          e.address == demand.buffers && e.device == IP_IOMMU_NO_PORT);
    CHECK(!ip_iommu_event(&mine, &e, &got) && !got);
    /* The log is full and starts again. The unit does not read the command once more: no second record of it. */
    for (uint32_t k = 0; k < 256; ++k) unit_event(UINT64_C(2) << 60 | 1, k);
    for (uint32_t k = 0; k < 255; ++k) CHECK(!ip_iommu_event(&mine, &e, &got) && got && e.code == 2);
    for (uint32_t k = 0; k < 3; ++k) CHECK(!ip_iommu_event(&mine, &e, &got) && !got);
    CHECK(mine.lost == 1 && (unit.status & 0x19) == 8 && unit.control == 0x405 && !unit.broken);
}

/* ---- the event log ---- */
static void on(void)
{
    bench();
    ready();
    CHECK(!start().why);
}
static uint64_t fault(uint32_t device) { return UINT64_C(2) << 60 | UINT64_C(1) << 53 | UINT64_C(1) << 32 | device; }
/** Take what there is. @return how many, and *next counts on with their addresses. */
static uint32_t take(uint64_t *next)
{
    IpIommuEvent e;
    uint32_t n = 0, got;
    for (;;) {
        const char *why = ip_iommu_event(&mine, &e, &got);
        if (why) { printf("FAIL: %s\n", why); ++failures; return n; }
        if (!got) return n;
        if (e.address != *next || e.code != 2) { printf("FAIL: record %llx instead of %llx\n", (unsigned long long)e.address, (unsigned long long)*next); ++failures; return n; }
        ++*next;
        ++n;
    }
}
static void check_events(void)
{
    IpIommuEvent e;
    uint32_t got = 7;
    on();
    CHECK(!ip_iommu_event(&mine, &e, &got) && !got);
    unit_event(fault(0x0308), UINT64_C(0xbb3c3040));
    CHECK(!ip_iommu_event(&mine, &e, &got) && got == 1 && e.code == 2 && e.device == 0x0308 && e.address == 0xbb3c3040 &&
          e.first == fault(0x0308) && is(e.name, "PAGE FAULT"));
    CHECK(!ip_iommu_event(&mine, &e, &got) && !got && unit.event_head == unit.event_tail);
    for (uint32_t code = 1; code < 16; ++code) {
        const int device = code <= 4 || code == 7 || code == 8;
        unit_event((uint64_t)code << 60 | 0xabcd, code);
        CHECK(!ip_iommu_event(&mine, &e, &got) && got && e.code == code && e.address == code);
        CHECK(e.device == (device ? 0xabcd : IP_IOMMU_NO_PORT) && is(e.name, "RESERVED") == (code > 9));
    }
    /* Many, in portions, over the end of the log. */
    uint64_t put = 0, next = 0;
    for (uint32_t i = 0; i < 40; ++i) {
        const uint32_t n = 1 + i * 37 % 255;
        for (uint32_t k = 0; k < n; ++k) unit_event(fault(1), put++);
        CHECK(take(&next) == n);
    }
    CHECK(next == put && !mine.lost && !unit.broken);

    /* Full: 255 of 300 are in it. Then it runs again, and it goes on where it was. */
    for (uint32_t round = 1; round < 4; ++round) {
        for (uint32_t k = 0; k < 300; ++k) unit_event(fault(1), put++);
        CHECK(unit.status & 1 && !(unit.status & 8));
        CHECK(take(&next) == 255 && mine.lost == round && (unit.status & 9) == 8 && unit.control == mine.control);
        next = put;
        unit_event(fault(1), put++);
        CHECK(take(&next) == 1 && next == put && !unit.broken);
    }
    /* One full log only while the hypervisor has not read: nothing restarts before the last record. */
    for (uint32_t k = 0; k < 256; ++k) unit_event(fault(1), put++);
    CHECK(!ip_iommu_event(&mine, &e, &got) && got && unit.status & 1 && mine.lost == 3);
    ++next;
    CHECK(take(&next) == 254 && mine.lost == 4 && protects());
    next = put;

    /* The record comes behind its tail. In that place there was another one, a round before. */
    unit.late = 3000000;
    unit_event(fault(9), put++);
    CHECK(take(&next) == 1);
    unit.late = Never;
    unit_event(fault(9), put++);
    CHECK(is(ip_iommu_event(&mine, &e, &got), "IOMMU RECORD EMPTY") && !got);
    ++next;
    unit.late = 0;
    unit_event(fault(9), put++);
    CHECK(take(&next) == 1 && !unit.broken);

    unit.event_tail = 4096;
    unit.writes = 0;
    CHECK(is(ip_iommu_event(&mine, &e, &got), "IOMMU LOG POINTER") && !got && !unit.writes);

    on(); /* the first record of all comes late: what the memory held before the start is none */
    unit.late = 3000000;
    unit_event(fault(9), next = 5);
    CHECK(take(&next) == 1);

    for (uint32_t keeps = 1; keeps <= 2; ++keeps) { /* it was full, and its Run bit stays 1 (p. 256) */
        on();
        unit.keeps = keeps;
        for (uint32_t k = 0; k < 256; ++k) unit_event(fault(1), k);
        for (uint32_t k = 0; k < 255; ++k) CHECK(!ip_iommu_event(&mine, &e, &got) && got);
        CHECK((unit.status & 9) == 9);
        for (uint32_t k = 0; keeps == 2 && k < 3; ++k) { /* with EventLogEn = 0 too: it is said each time, and it stays off */
            const uint64_t from = unit.now;
            CHECK(is(ip_iommu_event(&mine, &e, &got), "IOMMU LOG STILL RUNS") && !got && !mine.lost && protects());
            CHECK(!(unit.control & 4) && unit.now - from < (uint64_t)Second / 40);
        }
        unit.keeps = 1;
        CHECK(!ip_iommu_event(&mine, &e, &got) && !got && mine.lost == 1 && (unit.status & 9) == 8 && protects());
        unit_event(fault(1), next = 700);
        CHECK(take(&next) == 1);
    }
    on();
    for (uint32_t k = 0; k < 256; ++k) unit_event(fault(1), k);
    for (uint32_t k = 0; k < 255; ++k) CHECK(!ip_iommu_event(&mine, &e, &got) && got);
    unit.still = 8;
    for (uint32_t k = 0; k < 3; ++k) { /* each time, or it would look like a log with nothing in it */
        CHECK(is(ip_iommu_event(&mine, &e, &got), "IOMMU LOG STILL OFF") && !got && protects()); /* the map does not depend on it */
        CHECK(!(unit.status & 9)); /* the overflow is gone: only the Run bit still says it */
    }
    unit.still = 0;
    CHECK(!ip_iommu_event(&mine, &e, &got) && !got && unit.status & 8 && !unit.broken);
    unit_event(fault(1), next = 900);
    CHECK(take(&next) == 1);
    on(); /* the last records are still under way when it is full */
    unit.falls = Second / 200;
    for (uint32_t k = 0; k < 256; ++k) unit_event(fault(1), k);
    for (uint32_t k = 0; k < 255; ++k) CHECK(!ip_iommu_event(&mine, &e, &got) && got);
    CHECK(!ip_iommu_event(&mine, &e, &got) && !got && mine.lost == 1 && (unit.status & 9) == 8 && !unit.broken);
    on(); /* off by itself, and nothing was discarded yet */
    unit.status &= ~UINT64_C(8);
    CHECK(!ip_iommu_event(&mine, &e, &got) && !got && mine.lost == 1 && unit.status & 8 && !unit.broken);

    bench(); /* full before the start is over */
    ready();
    unit.storm = 400;
    CHECK(!start().why && protects() && unit.status & 1);
    for (uint32_t k = 0; k < 255; ++k) CHECK(!ip_iommu_event(&mine, &e, &got) && got && e.address == k);
    CHECK(!ip_iommu_event(&mine, &e, &got) && !got && mine.lost == 1 && (unit.status & 9) == 8 && !unit.broken);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0); /* a wrong table can end the test itself: what was found before is to be seen */
    pool_memory = malloc((size_t)PoolMost << 12);
    devices = malloc(IpIommuDeviceBytes);
    if (!pool_memory || !devices) { printf("FAIL: no memory\n"); return 1; }
    check_ask();
#if HV_UNIT_PORT
    check_port_memory();
#endif
    check_start();
    check_stops();
    check_events();
    if (failures) { printf("ip_iommu_start_test: %d failures\n", failures); return 1; }
    printf("ip_iommu_start_test: ok\n");
    return 0;
}
