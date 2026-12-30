/** @file The tables of the hypervisor's own IOMMU: how many pages they take, the map for all devices, the
 * map for its own network port, and the device table that gives each device one of the two. What they have
 * to do stands at IpIommuDemand in ip_iommu_walk.h, whose walk checks the finished tables.
 *
 * Format: 48882 Rev. 3.11, "p." is a physical page of it. Four levels, 48 bits (p. 73), which every unit has
 * (HATS, p. 227). Leaves of 1 GiB, and of 2 MiB and 4 KiB only where a range begins or ends or its spare
 * pages are not aligned; next level 0 is a leaf of the size of its level (pp. 80, 82). Leaves of 512 GiB are
 * in the manual too (p. 82), but Linux leaves them out because of a defect of the hardware, so they are not
 * made here. Accessed and dirty bits stay 0: with HAD = 00b the unit never writes to a table (p. 73).
 *
 * Unity and exclusion ranges of the ACPI table IVRS (pp. 308, 309) need nothing of their own in the map for all
 * devices: every address outside the ranges below leads to itself there, for reading and writing. A table that
 * asks for anything else, such as a range that devices may only read, is refused before, by ip_iommu_ask() in
 * ip_iommu_ask.h. The map of the port never has such a range: what a table can demand for the port, and why it
 * does not get it, stands at ip_iommu_port_needs() there.
 *
 * The interrupt addresses FEEx_xxxxh lie in a leaf like others: a write there is an interrupt before any
 * table is looked at (pp. 53, 120), and a leaf may span such a range (p. 54).
 *
 * Pure: the caller gives the memory, and its contents are of no matter. NULL is success, and a refused call
 * has written nothing. Host test: lab/tests/ip_iommu_map_test.c. */
#ifndef HV_IP_IOMMU_MAP_H
#define HV_IP_IOMMU_MAP_H
#include "ip_iommu_walk.h" /* IpIommuDemand, ip_iommu_width */

enum {
    IpIommuRangesMost = IpMapHiddenMost + IpIommuClosedMost + 2, /**< and the unit's registers and the special ones */
    IpIommuDomainAll = 1, /**< DomainID of all devices; one ID has one map (p. 70) */
    IpIommuDomainPort = 2 /**< that of the port */
};
#define IP_IOMMU_NOWHERE (~UINT64_C(0)) /**< IpMapHidden.shown: no entry is present */
#define IP_IOMMU_WAY (UINT64_C(3) << 61 | 1) /**< IW, IR and PR, the same in a leaf and in a directory (pp. 83, 85) */

/** One map: where the addresses of the ranges lead, and all the others. */
typedef struct {
    uint64_t reach;  /**< from here on nothing is present */
    uint32_t others; /**< 1: any other address leads to itself; 0: nowhere */
    uint32_t ranges;
    IpMapHidden range[IpIommuRangesMost];
} IpIommuShape;

static inline void ip_iommu_range(IpIommuShape *s, uint64_t start, uint64_t bytes, uint64_t shown)
{
    IpMapHidden *r = &s->range[s->ranges++];
    r->start = start;
    r->bytes = bytes;
    r->shown = shown;
}
/** The map of all devices.
 * @return NULL; "IOMMU WIDTH": see ip_iommu_width(); "IOMMU RANGE": too many of them, or one that is empty, is
 *         not made of whole pages, does not lie below the width with its spare pages, or meets another one. */
static inline const char *ip_iommu_shape(const IpIommuDemand *d, IpIommuShape *s)
{
    const uint32_t width = ip_iommu_width(d->misc);
    if (!width) return "IOMMU WIDTH";
    if (d->hiddens > IpMapHiddenMost || d->closeds > IpIommuClosedMost) return "IOMMU RANGE";
    s->reach = UINT64_C(1) << width;
    s->others = 1;
    s->ranges = 0;
    for (uint32_t i = 0; i < d->hiddens; ++i) ip_iommu_range(s, d->hidden[i].start, d->hidden[i].bytes, d->hidden[i].shown);
    for (uint32_t i = 0; i < d->closeds; ++i) ip_iommu_range(s, d->closed[i].start, d->closed[i].bytes, IP_IOMMU_NOWHERE);
    ip_iommu_range(s, d->registers, ip_iommu_bytes(d->features), IP_IOMMU_NOWHERE);
    if (!(d->features2 >> 11 & 1)) /* HTRangeIgnore (p. 250): without it 12 GiB of special addresses (p. 51) */
        ip_iommu_range(s, UINT64_C(0xfd00000000), UINT64_C(0x300000000), IP_IOMMU_NOWHERE);
    for (uint32_t i = 0; i < s->ranges; ++i) {
        const IpMapHidden *r = &s->range[i];
        const uint32_t shown = r->shown != IP_IOMMU_NOWHERE;
        if (!r->bytes || (r->start | r->bytes) & 0xfff || r->bytes > s->reach || r->start > s->reach - r->bytes)
            return "IOMMU RANGE";
        if (shown && (r->shown & 0xfff || r->shown > s->reach - r->bytes)) return "IOMMU RANGE";
        for (uint32_t j = 0; j < s->ranges; ++j) {
            const IpMapHidden *o = &s->range[j];
            if (j < i && stock_npt_overlap(r->start, r->bytes, o->start, o->bytes)) return "IOMMU RANGE";
            if (shown && stock_npt_overlap(r->shown, r->bytes, o->start, o->bytes)) return "IOMMU RANGE";
        }
    }
    return 0;
}
/** The map of the port: its rings, where they are. @return NULL; "IOMMU RANGE". */
static inline const char *ip_iommu_shape_port(const IpIommuDemand *d, IpIommuShape *s)
{
    const IpIommuRange *r = &d->rings;
    s->reach = UINT64_C(1) << ip_iommu_width(d->misc);
    s->others = 0;
    s->ranges = 0;
    ip_iommu_range(s, r->start, r->bytes, r->start);
    return d->port < IpIommuDevices && r->bytes && !((r->start | r->bytes) & 0xfff) && r->bytes <= s->reach &&
                   r->start <= s->reach - r->bytes ? 0 : "IOMMU RANGE";
}

/** Can one entry do what the map wants of `bytes` at `at`? @param entry receives it, 0 for nowhere.
 * @return 0: no, a table has to stand there. */
static inline int ip_iommu_target(const IpIommuShape *s, uint64_t at, uint64_t bytes, uint64_t *entry)
{
    uint64_t to = s->others && at < s->reach ? at : IP_IOMMU_NOWHERE;
    for (uint32_t i = 0; i < s->ranges; ++i) {
        const IpMapHidden *r = &s->range[i];
        if (!stock_npt_overlap(at, bytes, r->start, r->bytes)) continue;
        if (at < r->start || at + bytes > r->start + r->bytes) return 0;
        to = r->shown == IP_IOMMU_NOWHERE ? r->shown : r->shown + (at - r->start);
        break;
    }
    *entry = 0;
    if (to == IP_IOMMU_NOWHERE) return 1;
    if (bytes > UINT64_C(1) << 30 || to & (bytes - 1)) return 0; /* a leaf lies on its size (p. 81) */
    *entry = to | IP_IOMMU_WAY;
    return 1;
}
/** Fill a table of this level for the addresses from `at` on, and all below it.
 * @param table NULL: write nothing, only count.
 * @return the pages below this one. The pool has to hold them. */
static inline uint32_t ip_iommu_make(const IpIommuShape *s, StockNptPool *pool, uint64_t *table, uint32_t level, uint64_t at)
{
    const uint64_t bytes = UINT64_C(1) << (3 + 9 * level); /* 4 KiB in level 1 (p. 82) */
    uint32_t pages = 0;
    for (uint32_t i = 0; i < 512; ++i, at += bytes) {
        uint64_t entry = 0;
        if (!ip_iommu_target(s, at, bytes, &entry)) {
            uint64_t *lower = table ? stock_npt_pool_take(pool, &entry) : 0;
            pages += 1 + ip_iommu_make(s, pool, lower, level - 1, at);
            entry |= (uint64_t)(level - 1) << 9 | IP_IOMMU_WAY;
        }
        if (table) table[i] = entry;
    }
    return pages;
}

/** Pages to ask for before there is any memory: enough wherever the ranges come to lie. They, the device
 * table and the buffers are the hypervisor's memory themselves, so they make their own range longer.
 * @param misc   IpIommuBlock.misc.
 * @param hidden bytes of all hidden ranges WITHOUT the pages, the device table and the buffers asked for here.
 * @param hiddens, closeds how many ranges of each kind.
 * @param rings  bytes of the port's rings, 0 without a port.
 * @return NULL; "IOMMU WIDTH"; "IOMMU RANGE": too many, or more bytes than there are addresses. */
static inline const char *ip_iommu_pages(uint32_t misc, uint64_t hidden, uint32_t hiddens, uint32_t closeds, uint64_t rings,
                                         uint32_t *pages)
{
    const uint32_t width = ip_iommu_width(misc);
    if (!width) return "IOMMU WIDTH";
    if (!hiddens || hiddens > IpMapHiddenMost || closeds > IpIommuClosedMost || hidden >> width || rings > hidden)
        return "IOMMU RANGE";
    /* The root and level 3. A range that leads nowhere cuts at each end at most a leaf of 1 GiB and one of 2
     * MiB. One of b bytes that leads to spare pages touches at most b / 1 GiB + 2 and b / 2 MiB + 2 of them. */
    uint64_t least = 1 + (UINT64_C(1) << (width - 39)) + 4 * (closeds + 2) + 4 * hiddens;
    if (rings) least += 1 + (rings >> 39) + 2 + (rings >> 30) + 2 + (rings >> 21) + 2; /* the port's own map */
    uint64_t all = least, before;
    do {
        before = all;
        const uint64_t bytes = hidden + IpIommuDeviceBytes + IpIommuBufferBytes + (before << 12);
        all = least + (bytes >> 30) + (bytes >> 21);
    } while (all != before);
    if (all >> 32) return "IOMMU RANGE";
    *pages = (uint32_t)all;
    return 0;
}

/** Write both maps and all entries of the device table. The unit has to be off, or not to know this memory:
 * entries are not written in the order that a running unit would need (pp. 77, 78).
 * @param pool    pages for the maps, all of them free; `used` says afterwards how many it took.
 * @param devices where the processor finds d->devices: IpIommuDeviceBytes.
 * @return NULL; "IOMMU WIDTH"; "IOMMU RANGE"; "IOMMU PAGES OUT": the pool is too small. */
static inline const char *ip_iommu_build(const IpIommuDemand *d, StockNptPool *pool, uint64_t *devices)
{
    const uint32_t alone = d->port != IP_IOMMU_NO_PORT;
    IpIommuShape all, port;
    uint64_t root, own = 0;
    const char *why = ip_iommu_shape(d, &all);
    if (!why && alone) why = ip_iommu_shape_port(d, &port);
    if (why) return why;
    uint32_t need = 1 + ip_iommu_make(&all, pool, 0, 4, 0);
    if (alone) need += 1 + ip_iommu_make(&port, pool, 0, 4, 0);
    if (need > pool->pages) return "IOMMU PAGES OUT";
    pool->used = 0;
    uint64_t *table = stock_npt_pool_take(pool, &root);
    ip_iommu_make(&all, pool, table, 4, 0);
    if (alone) {
        table = stock_npt_pool_take(pool, &own);
        ip_iommu_make(&port, pool, table, 4, 0);
    }
    for (uint32_t id = 0; id < IpIommuDevices; ++id) {
        uint64_t *e = devices + 4 * id;
        const uint32_t its = id == d->port;
        /* V, TV, Mode 11:9 = 4, the root, IR and IW (pp. 70-74). */
        e[0] = UINT64_C(3) << 61 | (its ? own : root) | 4 << 9 | 3;
        /* DomainID 79:64 and SE 97: of a device that asks for what it may not have the log gets fewer lines,
         * but the manual does not promise that it is only one (p. 69). For all devices also IoCtl 100:99 =
         * 01b and SysMgt 105:104 = 01b: port I/O and system messages pass, as they did without the unit (pp.
         * 68, 69). The port has no use for either. I, bit 96, stays 0: with it a device may call an address
         * translated, and that is not checked (p. 32). */
#if HV_UNIT_PORT
        /* SE = 0 for the port: with 1 only its first fault is logged as long as its DeviceID stays in the unit's
         * cache (p. 69), so if that record is lost in a full log, no later one need come. */
        e[1] = its ? IpIommuDomainPort
                   : UINT64_C(1) << 40 | UINT64_C(1) << 35 | UINT64_C(1) << 33 | IpIommuDomainAll;
#else
        e[1] = its ? UINT64_C(1) << 33 | IpIommuDomainPort
                   : UINT64_C(1) << 40 | UINT64_C(1) << 35 | UINT64_C(1) << 33 | IpIommuDomainAll;
#endif
        /* IV, bit 128: 0 lets all interrupts pass. The port is asked and never sends one, so with IV = 1, IntCtl
         * 189:188 = 00b and no pass bit all of its are blocked, but for SMI (pp. 74, 75). */
        e[2] = its;
        e[3] = 0;
    }
    return 0;
}
#endif
