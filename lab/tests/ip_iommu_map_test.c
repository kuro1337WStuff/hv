/** @file Host test of firmware/ip_iommu_map.h and firmware/ip_iommu_walk.h: the tables that the builder makes
 * for recorded and for invented units, held against the walk, against a sum of all addresses, and against a
 * model of the unit (ip_iommu_unit.h) at every edge; then the walk against tables with one mistake each,
 * among them every bit of an entry; then what is refused before anything is written.
 *
 * The walk and the model were both made from the manual by the same reader. A page that was misread there is
 * not found here.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_iommu_map_test.c, run without arguments. With /DHV_UNIT_PORT=1 as an
 * image with a port has it: more ranges, and every fault of the port in the log. */
#define HV_NPT_HOST_TYPES /* ip_map.h's chain uses the firmware's integer names */
#ifndef HV_UNIT_PORT
#define HV_UNIT_PORT 0
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/ip_iommu_map.h"
#include "ip_iommu_unit.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- the memory of the hypervisor ---- */
#define GiB (UINT64_C(1) << 30)
#define MiB (UINT64_C(1) << 20)
enum { PoolMost = 4096, Rings = 0x23000 };
static uint64_t *pool_memory, *devices; /* PoolMost pages; the device table */
static StockNptPool pool;
static IpIommuDemand demand;
static const uint64_t *unit_page(uint64_t at)
{
    if (at >= demand.devices && at - demand.devices < IpIommuDeviceBytes) return devices + (at - demand.devices) / 8;
    return stock_npt_pool_at(&pool, at);
}
/** For the walk. Every other address has memory too, an empty table: that one lies where a device could write it
 * has to be said by the walk and not by this. */
static const uint64_t *page(void *ctx, uint64_t at)
{
    static const uint64_t elsewhere[512] = {0};
    const uint64_t *p = unit_page(at);
    (void)ctx;
    return p ? p : elsewhere;
}

typedef struct {
    const char *name;
    uint64_t features, features2, registers, block, low, own; /* `own`: bytes of the block beside the tables */
    uint32_t width, port, closeds;
    IpIommuRange closed[IpIommuClosedMost];
} Machine;
static uint32_t misc_of(uint32_t width) { return width << 8 | width << 15; }
/** The place of everything, as a loader would do it: the pages are asked for before the block. */
static uint32_t lay(const Machine *m)
{
    uint32_t pages = 0;
    const uint32_t alone = m->port != IP_IOMMU_NO_PORT;
    memset(&demand, 0, sizeof demand);
    demand.features = m->features;
    demand.features2 = m->features2;
    demand.registers = m->registers;
    demand.misc = misc_of(m->width);
    demand.port = m->port;
    demand.closeds = m->closeds;
    memcpy(demand.closed, m->closed, sizeof demand.closed);
    demand.hiddens = m->low ? 2 : 1;
    const char *why = ip_iommu_pages(demand.misc, m->own + (m->low ? 0x1000 : 0), demand.hiddens, m->closeds, alone ? Rings : 0, &pages);
    if (why || pages > PoolMost) { printf("FAIL: %s: %s, %u pages\n", m->name, why ? why : "pages", pages); ++failures; return 0; }
    const uint64_t bytes = m->own + IpIommuDeviceBytes + IpIommuBufferBytes + ((uint64_t)pages << 12);
    demand.hidden[0].start = m->block;
    demand.hidden[0].bytes = bytes;
    demand.hidden[0].shown = m->block + bytes;
    demand.hidden[1].start = m->low;
    demand.hidden[1].bytes = 0x1000;
    demand.hidden[1].shown = m->block + 2 * bytes;
    demand.rings.start = m->block + 0x5000;
    demand.rings.bytes = Rings;
    demand.devices = m->block + m->own;
    demand.buffers = demand.devices + IpIommuDeviceBytes;
    pool.virt = pool_memory;
    pool.phys = demand.buffers + IpIommuBufferBytes;
    pool.pages = pages;
    pool.used = 0;
    return pages;
}
static UnitGo go(uint32_t device, uint64_t at, int write)
{
    return unit_go(demand.devices | (IpIommuDeviceBytes / 0x1000 - 1), ip_iommu_levels(demand.features),
                   (int)(demand.features2 >> 11 & 1), device, at, write);
}
/** Both accesses of a device: to an address, or, with ~0, nowhere. */
static int leads(uint32_t device, uint64_t at, uint64_t to)
{
    const UnitGo r = go(device, at, 0), w = go(device, at, 1);
    if (to == ~UINT64_C(0)) return r.how == UnitFaults && w.how == UnitFaults;
    return r.how == UnitPasses && w.how == UnitPasses && r.to == to && w.to == to;
}

/* ---- the machines ---- */
/** The bench as trial 528 has recorded it: 40 bits, 16 KiB of registers, the port 03:00.0. Its block is the one
 * that the loader would have asked for in trial 525. */
static const Machine bench = {"bench", UINT64_C(0x00004000000000c4), 0, 0xfec10000, 0xbb3c3000, 0x9f000, 0x261e000, 40, 0x0300, 0, {{0, 0}}};
/** The development PC's unit: 48 bits, PCSup, so 512 KiB of registers. */
static const Machine pc = {"pc", UINT64_C(0x246577efa2254afa), 0, 0xf7600000, 0x9a400000, 0x8b000, 0x3000000, 48, 0x0500,
                           1, {{0xf6e00000, 0x20000}}};

static void check_machine(const Machine *m)
{
    IpIommuSeen seen;
    const uint32_t pages = lay(m), alone = m->port != IP_IOMMU_NO_PORT;
    if (!pages) return;
    memset(pool_memory, 0xa5, (size_t)pages << 12); /* the caller owes nothing about their contents */
    memset(devices, 0xa5, IpIommuDeviceBytes);
    const char *why = ip_iommu_build(&demand, &pool, devices);
    if (why) { printf("FAIL: %s: %s\n", m->name, why); ++failures; return; }
    const IpIommuAnswer a = ip_iommu_check(&demand, page, 0, &seen);
    if (a.why) { printf("FAIL: %s: %s at %llx\n", m->name, a.why, (unsigned long long)a.value); ++failures; return; }
    CHECK(pool.used <= pages && seen.tables == pool.used);
    CHECK(seen.devices == demand.devices && seen.buffers == demand.buffers && seen.features == demand.features);
    CHECK((seen.port_root != 0) == (alone != 0) && seen.root != seen.port_root);

    /* Every address but those of the holes is in one leaf: the sum of the leaves is the sum of what is left. */
    const uint64_t reach = UINT64_C(1) << m->width, special = m->features2 >> 11 & 1 ? 0 : 12 * GiB;
    uint64_t left = reach - special - ip_iommu_bytes(m->features) + (alone ? Rings : 0);
    for (uint32_t i = 0; i < m->closeds; ++i) left -= m->closed[i].bytes;
    CHECK(seen.leaves[0] * 0x1000 + seen.leaves[1] * 2 * MiB + seen.leaves[2] * GiB == left);
    CHECK(seen.leaves[2] > (reach / GiB) * 9 / 10); /* large pages, or the unit would walk for each access */

    /* The unit at each edge, inside and outside, for two devices beside the port. */
    const uint32_t other[2] = {0x0010, 0xffff};
    for (uint32_t n = 0; n < 2; ++n) {
        const uint32_t id = other[n] == m->port ? 0x1234 : other[n];
        for (uint32_t i = 0; i < demand.hiddens; ++i) {
            const IpMapHidden *h = &demand.hidden[i];
            CHECK(leads(id, h->start, h->shown) && leads(id, h->start + 0x123, h->shown + 0x123));
            CHECK(leads(id, h->start + h->bytes - 1, h->shown + h->bytes - 1));
            CHECK(leads(id, h->start + h->bytes / 2, h->shown + h->bytes / 2));
            if (h->start) CHECK(leads(id, h->start - 1, h->start - 1));
            CHECK(leads(id, h->shown, h->shown)); /* the spare pages themselves are nobody's secret */
        }
        for (uint32_t i = 0; i <= m->closeds; ++i) {
            const uint64_t at = i < m->closeds ? m->closed[i].start : m->registers;
            const uint64_t bytes = i < m->closeds ? m->closed[i].bytes : ip_iommu_bytes(m->features);
            CHECK(leads(id, at, ~UINT64_C(0)) && leads(id, at + bytes - 1, ~UINT64_C(0)) && leads(id, at + bytes / 2, ~UINT64_C(0)));
            if (at) CHECK(leads(id, at - 1, at - 1));
            if (at + bytes < reach) CHECK(leads(id, at + bytes, at + bytes));
        }
        CHECK(leads(id, UINT64_C(0xfcffffffff), UINT64_C(0xfcffffffff)));
        /* Behind the first one the tables alone decide (p. 51 Table 3), so the model sees a hole that is missing. */
        static const uint64_t by_table[] = {UINT64_C(0xfd00000000), UINT64_C(0xfdf9000000), UINT64_C(0xfdfb000000), UINT64_C(0xfdfe000000),
                                            UINT64_C(0xfe00000000), UINT64_C(0xfe20000000), UINT64_C(0xffffffffff)};
        for (uint32_t i = 0; i < sizeof by_table / sizeof *by_table; ++i)
            CHECK(leads(id, by_table[i], special ? ~UINT64_C(0) : by_table[i]));
        CHECK(leads(id, reach, ~UINT64_C(0)) && leads(id, UINT64_C(1) << 52, ~UINT64_C(0)));
        CHECK(leads(id, 0xfee00000, 0xfee00000)); /* inside a large leaf; the unit takes writes there as interrupts */
        if (reach > UINT64_C(1) << 40) CHECK(leads(id, reach - 1, reach - 1) && leads(id, UINT64_C(1) << 40, UINT64_C(1) << 40));
    }
    if (alone) {
        const IpIommuRange *r = &demand.rings;
        CHECK(leads(m->port, r->start, r->start) && leads(m->port, r->start + r->bytes - 1, r->start + r->bytes - 1));
        CHECK(leads(m->port, r->start - 1, ~UINT64_C(0)) && leads(m->port, r->start + r->bytes, ~UINT64_C(0)));
        CHECK(leads(m->port, demand.devices, ~UINT64_C(0)) && leads(m->port, demand.buffers, ~UINT64_C(0)));
        CHECK(leads(m->port, 0x100000, ~UINT64_C(0)) && leads(m->port, 0, ~UINT64_C(0)));
    }
    /* No device of the 65536 gets at the table that says what it may do. */
    uint32_t wrong = 0;
    for (uint32_t id = 0; id < IpIommuDevices; ++id)
        wrong += !leads(id, demand.devices, id == m->port ? ~UINT64_C(0) : demand.hidden[0].shown + m->own);
    CHECK(!wrong);
    /* SE, bit 97 (p. 69). The walk does not ask for it: without it nothing gets through, but the log fills. In an image
     * with a port that one has 0, for each of its faults has to be recorded. */
    uint32_t loud = 0;
    for (uint32_t id = 0; id < IpIommuDevices; ++id) loud += (devices[4 * id + 1] >> 33 & 1) != !(HV_UNIT_PORT && id == m->port);
    CHECK(!loud);
}

static uint64_t seed = 1;
static uint64_t any(uint64_t below) /* xorshift; the tests need spread, not chance */
{
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    return seed % below;
}
static void check_machines(void)
{
    check_machine(&bench);
    check_machine(&pc);
    Machine m = bench;
    m.name = "special addresses are memory"; m.features2 = 0x800;
    check_machine(&m);
    m = bench; m.name = "no port"; m.port = IP_IOMMU_NO_PORT;
    check_machine(&m);
    m = bench; m.name = "first DeviceID"; m.port = 0;
    check_machine(&m);
    m = pc; m.name = "last DeviceID"; m.port = 0xffff;
    check_machine(&m);
    m = pc; m.name = "one range, over 512 GiB"; m.low = 0; m.block = 511 * GiB + 0x7000; m.own = 2 * GiB + 0x3000;
    check_machine(&m);
    m = pc; m.name = "ranges side by side, the first and the last page";
    m.closeds = 4;
    m.closed[0].start = 0; m.closed[0].bytes = 0x3000;
    m.closed[1].start = 0xf7600000 + 0x80000; m.closed[1].bytes = 0x1000;
    m.closed[2].start = 0xf7600000 - 0x1000; m.closed[2].bytes = 0x1000;
    m.closed[3].start = (UINT64_C(1) << 48) - 0x4000; m.closed[3].bytes = 0x4000;
    /* check_machine() asks for the byte before and behind each hole, which are holes here: the walk has to do */
    const uint32_t pages = lay(&m);
    IpIommuSeen seen;
    CHECK(!ip_iommu_build(&demand, &pool, devices) && pool.used <= pages && !ip_iommu_check(&demand, page, 0, &seen).why);
    CHECK(leads(1, 0x2fff, ~UINT64_C(0)) && leads(1, 0x3000, 0x3000) && leads(1, 0xf7681000, 0xf7681000));
    CHECK(leads(1, 0xf75fefff, 0xf75fefff) && leads(1, 0xf75ff000, ~UINT64_C(0)) && leads(1, 0xf7680fff, ~UINT64_C(0)));

#if HV_UNIT_PORT
    /* All that an image with a port closes: the page for the test, six ranges of the port and two of the bridge, and the
     * configuration space of port, bridge and unit. Far apart, so that each one cuts leaves of its own. */
    m = pc; m.name = "a port with all of its ranges";
    m.closeds = IpIommuClosedMost;
    CHECK(m.closeds == 12);
    m.closed[0].start = 0x7e123000; m.closed[0].bytes = 0x1000;
    for (uint32_t i = 1; i < 9; ++i) { m.closed[i].start = i * 5 * GiB + 0x3ff000; m.closed[i].bytes = (UINT64_C(0x1000) << i) + 0x1000; }
    m.closed[9].start = 0xe0500000; m.closed[9].bytes = 0x8000;
    m.closed[10].start = 0xe0010000; m.closed[10].bytes = 0x8000;
    m.closed[11].start = 0xe0002000; m.closed[11].bytes = 0x1000;
    check_machine(&m);
#endif

    /* Sizes and places that nobody has chosen: the pages asked for are enough, and the walk agrees. */
    for (uint32_t n = 0; n < 60; ++n) {
        m = n & 1 ? pc : bench;
        m.name = "any";
        m.closeds = 0;
        m.own = 0x40000 + (any(n % 5 ? 0x8000 : 0x80000) << 12);
        m.block = 0x1000000 + (any(0x30000) << 12) * (n % 7 ? 1 : 0x40);
        if (m.block + 3 * (m.own + 32 * MiB) > 0xf0000000 && m.block < 4 * GiB) m.block += 4 * GiB;
        m.low = (1 + any(0x9e)) << 12;
        m.port = (uint32_t)any(IpIommuDevices);
        check_machine(&m);
    }
}

/* ---- one mistake each ---- */
static uint64_t *entry_of(uint32_t device) { return devices + 4 * device; }
/** The place in the tables that is used for an address: the entry of this level. */
static uint64_t *slot_of(uint32_t device, uint64_t at, uint32_t level)
{
    uint64_t table = entry_of(device)[0];
    for (uint32_t l = 4;; --l) {
        uint64_t *t = stock_npt_pool_at(&pool, table & UINT64_C(0x000ffffffffff000));
        uint64_t *e = t + (at >> (12 + 9 * (l - 1)) & 511);
        if (l == level) return e;
        table = *e;
    }
}
static IpIommuAnswer look(void)
{
    IpIommuSeen seen;
    const IpIommuAnswer a = ip_iommu_check(&demand, page, 0, &seen);
    if ((a.why == 0) != (seen.devices != 0)) { printf("FAIL: the seen of %s\n", a.why ? a.why : "no finding"); ++failures; }
    return a;
}
/** Write a wrong value, ask the walk, and put the right one back. */
static void wrong(int line, uint64_t *place, uint64_t value, const char *name, uint64_t at)
{
    const uint64_t was = *place;
    *place = value;
    const IpIommuAnswer a = look();
    *place = was;
    if (!is(a.why, name) || (at != ~UINT64_C(0) && a.value != at)) {
        printf("FAIL: line %d: %s expected, got %s at %llx\n", line, name, a.why ? a.why : "nothing", (unsigned long long)a.value);
        ++failures;
    }
}
#define WRONG(place, value, name, at) wrong(__LINE__, place, value, name, at)
#define ANY (~UINT64_C(0))

static void check_entries(void)
{
    lay(&bench);
    CHECK(!ip_iommu_build(&demand, &pool, devices) && !look().why);
    /* One of 65536 that lets everything pass, wherever it is. */
    static const uint32_t some[] = {0, 1, 127, 128, 0x0010, 0x02ff, 0x0301, 0x8000, 0xfffe, 0xffff};
    for (uint32_t i = 0; i < sizeof some / sizeof *some; ++i) {
        uint64_t *e = entry_of(some[i]);
        WRONG(e, e[0] & ~UINT64_C(1), "IOMMU ENTRY V", some[i]);
        WRONG(e, 0, "IOMMU ENTRY V", some[i]);
    }
    CHECK(leads(7, demand.devices, demand.hidden[0].shown + bench.own));
    entry_of(7)[0] &= ~UINT64_C(1); /* and what it would mean */
    CHECK(leads(7, demand.devices, demand.devices));
    entry_of(7)[0] |= 1;

    uint64_t *e = entry_of(0x0010), *p = entry_of(0x0300);
    const uint64_t mode = UINT64_C(7) << 9;
    WRONG(e, e[0] & ~UINT64_C(2), "IOMMU ENTRY TV", 0x10);
    WRONG(e, e[0] & ~mode, "IOMMU ENTRY MODE", 0x10); /* no table at all: every address as it is */
    WRONG(e, (e[0] & ~mode) | UINT64_C(3) << 9, "IOMMU ENTRY MODE", 0x10);
    WRONG(e, (e[0] & ~mode) | UINT64_C(5) << 9, "IOMMU ENTRY MODE", 0x10);
    WRONG(e, e[0] & ~(UINT64_C(1) << 61), "IOMMU ENTRY RIGHTS", 0x10);
    WRONG(e, e[0] & ~(UINT64_C(1) << 62), "IOMMU ENTRY RIGHTS", 0x10);
    WRONG(e + 1, e[1] | UINT64_C(1) << 32, "IOMMU ENTRY ATS", 0x10);
    WRONG(e + 1, e[1] | UINT64_C(1) << 39, "IOMMU ENTRY EXCLUSION", 0x10);
    WRONG(e + 1, e[1] | UINT64_C(1) << 38, "IOMMU ENTRY SNOOP", 0x10);
    WRONG(e + 1, e[1] & ~(UINT64_C(1) << 35), "IOMMU ENTRY PORT IO", 0x10);
    WRONG(e + 1, e[1] | UINT64_C(1) << 36, "IOMMU ENTRY PORT IO", 0x10); /* 11b, reserved */
    WRONG(e + 1, e[1] & ~(UINT64_C(1) << 40), "IOMMU ENTRY MESSAGES", 0x10);
    WRONG(e + 2, 1, "IOMMU ENTRY INTERRUPTS", 0x10);
    WRONG(e, e[0] | 4, "IOMMU ENTRY BITS", 0x10);
    WRONG(e, e[0] + 0x1000, "IOMMU ENTRIES DIFFER", 0x10); /* another root */
    WRONG(e + 1, e[1] + 1, "IOMMU ENTRIES DIFFER", 0x10);  /* another domain */
    WRONG(e, p[0], "IOMMU ENTRIES DIFFER", 0x10);          /* that of the port */
    WRONG(p, e[0], "IOMMU DOMAIN", 0x300);
    WRONG(p + 1, (p[1] & ~UINT64_C(0xffff)) | (e[1] & 0xffff), "IOMMU DOMAIN", 0x300); /* two roots with one ID */
    WRONG(p + 1, p[1] | UINT64_C(1) << 35, "IOMMU ENTRY PORT IO", 0x300);
    WRONG(p + 1, p[1] | UINT64_C(1) << 40, "IOMMU ENTRY MESSAGES", 0x300);
    WRONG(p + 2, 0, "IOMMU ENTRY INTERRUPTS", 0x300);
    WRONG(p + 2, p[2] | UINT64_C(1) << 60, "IOMMU ENTRY INTERRUPTS", 0x300); /* IntCtl: passed on */
    /* All are wrong in the same way, so none differs from its neighbour. */
    for (uint32_t id = 0; id < IpIommuDevices; ++id) entry_of(id)[1] |= UINT64_C(1) << 32;
    CHECK(is(look().why, "IOMMU ENTRY ATS"));
    for (uint32_t id = 0; id < IpIommuDevices; ++id) entry_of(id)[1] &= ~(UINT64_C(1) << 32);

    /* Each bit of an entry, once flipped. Of the port SE and another ID of its own are no fault. */
    for (uint32_t bit = 0; bit < 256; ++bit) {
        for (uint32_t n = 0; n < 2; ++n) {
            uint64_t *q = (n ? p : e) + bit / 64;
            *q ^= UINT64_C(1) << bit % 64;
            const IpIommuAnswer a = look();
            *q ^= UINT64_C(1) << bit % 64;
            const int fine = n && (bit == 97 || (bit >= 64 && bit < 80));
            if ((a.why == 0) != fine) { printf("FAIL: bit %u of entry %u: %s\n", bit, n, a.why ? a.why : "no finding"); ++failures; }
        }
    }
    CHECK(!look().why);
}

static void check_tables(void)
{
    lay(&bench);
    CHECK(!ip_iommu_build(&demand, &pool, devices) && !look().why);
    const uint64_t block = demand.hidden[0].start, spare = demand.hidden[0].shown, mask = UINT64_C(0x000ffffffffff000);
    const uint64_t huge = 0x140000000; /* a leaf of 1 GiB */
    const uint64_t large = 0xbb000000;  /* one of 2 MiB in the GiB of the block */
    uint64_t *g = slot_of(1, huge, 3), *l = slot_of(1, large, 2), *s = slot_of(1, block, 1);
    uint64_t *d4 = slot_of(1, block, 4), *d3 = slot_of(1, block, 3), *d2 = slot_of(1, block, 2);
    CHECK((*g & 0xe01) == 1 && (*l & 0xe01) == 1 && (*s & 0xe01) == 1 && (*s & mask) == spare);
    CHECK((*d4 & 0xe01) == 0x601 && (*d3 & 0xe01) == 0x401 && (*d2 & 0xe01) == 0x201);

    /* Ways to the hypervisor's memory: at its own address, and from an address that is somebody else's. */
    WRONG(s, (*s & ~mask) | block, "IOMMU WAY TO OWN MEMORY", block);
    WRONG(g, (*g & ~mask) | (block & ~(GiB - 1)), "IOMMU WAY TO OWN MEMORY", huge);
    WRONG(l, (*l & ~mask) | (block & ~(2 * MiB - 1)), "IOMMU WAY TO OWN MEMORY", large); /* its end lies in the block */
    WRONG(slot_of(1, 0x9f000, 1), 0x9f000 | IP_IOMMU_WAY, "IOMMU WAY TO OWN MEMORY", 0x9f000);
    WRONG(slot_of(0x300, demand.rings.start + Rings, 1), (demand.rings.start + Rings) | IP_IOMMU_WAY, "IOMMU HOLE MISSING", demand.rings.start + Rings);
    /* Holes that are open. */
    WRONG(slot_of(1, 0xfec12000, 1), 0xfec12000 | IP_IOMMU_WAY, "IOMMU HOLE MISSING", 0xfec12000);
    WRONG(slot_of(1, UINT64_C(0xfd00000000), 3), UINT64_C(0xfd00000000) | IP_IOMMU_WAY, "IOMMU HOLE MISSING", UINT64_C(0xfd00000000));
    WRONG(slot_of(1, UINT64_C(0xffc0000000), 3), UINT64_C(0xffc0000000) | IP_IOMMU_WAY, "IOMMU HOLE MISSING", UINT64_C(0xffc0000000));
    WRONG(slot_of(1, UINT64_C(1) << 40, 4), *d4, "IOMMU HOLE MISSING", UINT64_C(1) << 40); /* above the width */
    /* And what such a leaf means: a device gets through where the tables alone decide. */
    static const struct { uint64_t at; int memory; } part[] = {
        {UINT64_C(0xfdf8000000), 0}, {UINT64_C(0xfdf9000000), 1}, {UINT64_C(0xfdf9100000), 0}, {UINT64_C(0xfdf9200000), 1},
        {UINT64_C(0xfdfb000000), 1}, {UINT64_C(0xfdfc000000), 0}, {UINT64_C(0xfdfdffffff), 0}, {UINT64_C(0xfdfe000000), 1}};
    uint64_t *open = slot_of(1, UINT64_C(0xfdc0000000), 3);
    CHECK(!*open);
    *open = UINT64_C(0xfdc0000000) | IP_IOMMU_WAY;
    for (uint32_t i = 0; i < sizeof part / sizeof *part; ++i) CHECK(leads(1, part[i].at, part[i].memory ? part[i].at : ~UINT64_C(0)));
    *open = 0;
    /* Ways that are closed, or lead elsewhere. */
    WRONG(g, 0, "IOMMU NO WAY", huge);
    WRONG(slot_of(1, 0xfec0f000, 1), 0, "IOMMU NO WAY", 0xfec0f000);
    WRONG(slot_of(1, 0xfec14000, 1), 0, "IOMMU NO WAY", 0xfec14000);
    WRONG(s, *s + 0x1000, "IOMMU OTHER PAGE", block);
    WRONG(g, *g + GiB, "IOMMU OTHER PAGE", huge);
    WRONG(g, *g & ~(UINT64_C(1) << 62), "IOMMU RIGHTS", huge);
    WRONG(g, *g & ~(UINT64_C(1) << 61), "IOMMU RIGHTS", huge);
    WRONG(g, *g & ~(UINT64_C(3) << 61), "IOMMU RIGHTS", huge);
    WRONG(d3, *d3 & ~(UINT64_C(1) << 62), "IOMMU RIGHTS", 0x80000000); /* on the way counts too */
    /* Forms that the unit answers with a fault. */
    WRONG(g, *g | UINT64_C(1) << 52, "IOMMU TABLE BITS", huge);
    WRONG(d2, *d2 | UINT64_C(1) << 52, "IOMMU TABLE BITS", block & ~(2 * MiB - 1));
    WRONG(l, *l | UINT64_C(1) << 12, "IOMMU LEAF ADDRESS", large);
    WRONG(g, *g | 7 << 9, "IOMMU TABLE LEVEL", huge);
    WRONG(d3, (*d3 & ~UINT64_C(0xe00)) | 1 << 9, "IOMMU TABLE LEVEL", 0x80000000); /* skips one */
    WRONG(d3, (*d3 & ~UINT64_C(0xe00)) | 3 << 9, "IOMMU TABLE LEVEL", 0x80000000); /* its own */
    WRONG(d4, *d4 & ~UINT64_C(0xe00), "IOMMU LEAF SIZE", 0);
    /* Tables where a device could write them, or that are something else. */
    WRONG(d2, (*d2 & ~mask) | spare, "IOMMU TABLE OUTSIDE", spare);
    WRONG(d2, (*d2 & ~mask) | demand.devices, "IOMMU TABLE OUTSIDE", demand.devices);
    WRONG(d2, (*d2 & ~mask) | demand.buffers, "IOMMU TABLE OUTSIDE", demand.buffers);
    WRONG(d2, (*d2 & ~mask) | demand.rings.start, "IOMMU TABLE OUTSIDE", demand.rings.start);

    /* Each bit of an entry of each kind. The unit passes over 63, over 8:7 and 4:1, and over the marks for used
     * and changed, 6 and 5 (pp. 83, 85). PR, 0, is found as a way that is missing. */
    uint64_t *const all[6] = {g, l, s, d4, d3, d2};
    for (uint32_t n = 0; n < 6; ++n) {
        for (uint32_t bit = 0; bit < 64; ++bit) {
            const int fine = bit == 63 || (bit >= 1 && bit <= 8);
            *all[n] ^= UINT64_C(1) << bit;
            const IpIommuAnswer a = look();
            *all[n] ^= UINT64_C(1) << bit;
            if ((a.why == 0) != fine) { printf("FAIL: bit %u of table entry %u: %s\n", bit, n, a.why ? a.why : "no finding"); ++failures; }
        }
    }
    CHECK(!look().why);
}

/** A builder that was asked for less: the walk has the whole demand. */
static void check_missing(void)
{
    lay(&pc);
    const IpIommuDemand whole = demand;
    static const char *const want[5] = {"IOMMU WAY TO OWN MEMORY", "IOMMU WAY TO OWN MEMORY", "IOMMU HOLE MISSING", "IOMMU HOLE MISSING", "IOMMU HOLE MISSING"};
    const uint64_t at[5] = {whole.hidden[0].start, whole.hidden[1].start, whole.closed[0].start, whole.registers + 0x4000, UINT64_C(0xfd00000000)};
    for (uint32_t n = 0; n < 5; ++n) {
        demand = whole;
        if (n == 0) { demand.hidden[0] = demand.hidden[1]; demand.hiddens = 1; }
        if (n == 1) demand.hiddens = 1;
        if (n == 2) demand.closeds = 0;
        if (n == 3) demand.features &= ~UINT64_C(0x200); /* 16 KiB of registers and not 512 */
        if (n == 4) demand.features2 = 0x800;
        CHECK(!ip_iommu_build(&demand, &pool, devices));
        demand = whole;
        const IpIommuAnswer a = look();
        /* The first finding is the lowest address, and a leaf can begin below the hole. */
        CHECK(is(a.why, want[n]) && a.value <= at[n] && at[n] - a.value < GiB);
    }
    /* Memory of the unit that is in no hidden range. */
    CHECK(!ip_iommu_build(&demand, &pool, devices) && !look().why);
    demand.buffers = whole.hidden[0].start + whole.hidden[0].bytes - 0x2000; /* its last page is a spare one */
    CHECK(is(look().why, "IOMMU TABLE OUTSIDE"));
    demand.buffers = whole.devices + IpIommuDeviceBytes - 0x1000;
    CHECK(is(look().why, "IOMMU TABLE OUTSIDE"));
    demand.buffers = whole.buffers + 8;
    CHECK(is(look().why, "IOMMU TABLE OUTSIDE"));
    demand = whole;
    demand.rings.start = whole.devices - 0x1000; /* the port could write the device table */
    CHECK(is(look().why, "IOMMU TABLE OUTSIDE"));
    demand = whole;
    demand.rings.start = whole.hidden[0].shown;
    CHECK(is(look().why, "IOMMU RINGS OUTSIDE"));
    demand = whole;
    demand.rings.bytes = 0;
    CHECK(is(look().why, "IOMMU RINGS OUTSIDE"));
    demand = whole;
    demand.features |= 0xc00;
    CHECK(is(look().why, "IOMMU LEVELS"));
    demand = whole;
    demand.misc = misc_of(52);
    CHECK(is(look().why, "IOMMU WIDTH"));
    demand = whole;
}

/* ---- refused before anything is written ---- */
static void refused(int line, const char *name)
{
    memset(pool_memory, 0x5a, (size_t)pool.pages << 12);
    memset(devices, 0x5a, IpIommuDeviceBytes);
    const uint32_t used = pool.used = 3;
    const char *why = ip_iommu_build(&demand, &pool, devices);
    uint64_t changed = pool.used != used;
    for (uint64_t i = 0; i < (uint64_t)pool.pages * 512; ++i) changed += pool_memory[i] != UINT64_C(0x5a5a5a5a5a5a5a5a);
    for (uint64_t i = 0; i < IpIommuDeviceBytes / 8; ++i) changed += devices[i] != UINT64_C(0x5a5a5a5a5a5a5a5a);
    if (!is(why, name) || changed) {
        printf("FAIL: line %d: %s expected, got %s, %llu changed\n", line, name, why ? why : "nothing", (unsigned long long)changed);
        ++failures;
    }
    lay(&pc);
}
#define REFUSED(name) refused(__LINE__, name)
static void check_refusals(void)
{
    static const struct { uint32_t out, in, width; } widths[] = {
        {40, 40, 40}, {48, 48, 48}, {48, 64, 48}, {40, 64, 40}, {48, 40, 0}, {40, 32, 0}, {52, 64, 0}, {52, 48, 0}, {0, 0, 0}, {39, 48, 0}, {41, 48, 0}, {0x7f, 0x7f, 0}};
    for (uint32_t i = 0; i < sizeof widths / sizeof *widths; ++i)
        CHECK(ip_iommu_width(widths[i].out << 8 | widths[i].in << 15 | 0xffc000ff) == widths[i].width);
    CHECK(ip_iommu_width(0x142800) == 40 && ip_iommu_width(0x203041) == 48); /* the bench's block; the PC's IVinfo */

    lay(&pc);
    demand.misc = misc_of(52); REFUSED("IOMMU WIDTH");
    demand.hiddens = IpMapHiddenMost + 1; REFUSED("IOMMU RANGE");
    demand.closeds = IpIommuClosedMost + 1; REFUSED("IOMMU RANGE");
    demand.hidden[1].bytes = 0; REFUSED("IOMMU RANGE");
    demand.hidden[1].start += 0x800; REFUSED("IOMMU RANGE");
    demand.hidden[1].bytes += 0x800; REFUSED("IOMMU RANGE");
    demand.hidden[1].shown += 0x800; REFUSED("IOMMU RANGE");
    demand.hidden[1].start = demand.hidden[0].start + 0x1000; REFUSED("IOMMU RANGE"); /* two meet */
    demand.hidden[1].shown = demand.hidden[0].start; REFUSED("IOMMU RANGE");          /* spare pages in the block */
    demand.hidden[1].shown = demand.hidden[1].start; REFUSED("IOMMU RANGE");
    demand.hidden[1].shown = demand.registers; REFUSED("IOMMU RANGE");
    demand.hidden[1].shown = UINT64_C(0xfd00000000); REFUSED("IOMMU RANGE");
    demand.hidden[1].shown = UINT64_C(1) << 48; REFUSED("IOMMU RANGE");
    demand.hidden[1].start = UINT64_C(1) << 48; REFUSED("IOMMU RANGE");
    demand.closed[0].start = ~UINT64_C(0xfff); REFUSED("IOMMU RANGE");
    demand.closed[0].bytes = ~UINT64_C(0xfff); REFUSED("IOMMU RANGE");
    demand.closed[0].start = demand.registers - 0x1000; REFUSED("IOMMU RANGE");
    demand.registers = demand.hidden[0].start - 0x7f000; REFUSED("IOMMU RANGE"); /* one page of 512 KiB */
    demand.rings.bytes = 0; REFUSED("IOMMU RANGE");
    demand.rings.start += 8; REFUSED("IOMMU RANGE");
    demand.port = IpIommuDevices; REFUSED("IOMMU RANGE");
    CHECK(!ip_iommu_build(&demand, &pool, devices));
    const uint32_t need = pool.used;
    pool.pages = need - 1; REFUSED("IOMMU PAGES OUT");
    pool.pages = need;
    CHECK(!ip_iommu_build(&demand, &pool, devices) && pool.used == need);

    uint32_t pages = 7;
    CHECK(is(ip_iommu_pages(misc_of(52), 0x100000, 1, 0, 0, &pages), "IOMMU WIDTH"));
    CHECK(is(ip_iommu_pages(misc_of(40), 0x100000, 0, 0, 0, &pages), "IOMMU RANGE"));
    CHECK(is(ip_iommu_pages(misc_of(40), 0x100000, IpMapHiddenMost + 1, 0, 0, &pages), "IOMMU RANGE"));
    CHECK(is(ip_iommu_pages(misc_of(40), 0x100000, 1, IpIommuClosedMost + 1, 0, &pages), "IOMMU RANGE"));
    CHECK(is(ip_iommu_pages(misc_of(40), UINT64_C(1) << 40, 1, 0, 0, &pages), "IOMMU RANGE"));
    CHECK(is(ip_iommu_pages(misc_of(40), 0x100000, 1, 0, 0x101000, &pages), "IOMMU RANGE"));
    CHECK(pages == 7);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0); /* a wrong table can end the test itself: what was found before is to be seen */
    pool_memory = malloc((size_t)PoolMost << 12);
    devices = malloc(IpIommuDeviceBytes);
    if (!pool_memory || !devices) { printf("FAIL: no memory\n"); return 1; }
    check_machines();
    check_entries();
    check_tables();
    check_missing();
    check_refusals();
    if (failures) { printf("ip_iommu_map_test: %d failures\n", failures); return 1; }
    printf("ip_iommu_map_test: ok\n");
    return 0;
}
