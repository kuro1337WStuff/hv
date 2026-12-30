/** @file What the tables of the hypervisor's own IOMMU have to do, and the walk that holds the finished
 * tables against it before the unit gets them.
 *
 * The demand. No device reaches the hypervisor's memory: at those addresses it finds the spare pages that a
 * processor of the guest finds there too (ip_map.h). Every other address leads to itself, for reading and
 * writing, because the firmware's drivers and Windows give their devices such addresses and nobody tells
 * them of the unit. Nothing at all is behind the registers of the unit, behind those that the caller names,
 * and behind the special addresses, unless the unit treats these as memory. The hypervisor's own network
 * port reaches its rings and nothing else.
 *
 * The walk is made from the manual and not from the builder (ip_iommu_map.h). The two have in common the
 * demand, the width and the size of the unit's range. It is strict: what the manual allows and the builder
 * never makes is refused as well, such as tables that skip a level and pages of a size of their own. It can
 * find a mistake in the tables, not one in the reading of the manual that both files share.
 *
 * Why all 65536 device table entries matter: an entry with V = 0 gives its device all of memory (p. 74 Table
 * 8, p. 114), and so does an exclusion range or an address that a device calls translated (pp. 32, 68, 70).
 *
 * "p." is a physical page of 48882 Rev. 3.11. Pure: it reads the tables through the caller and writes
 * nothing but its answer. Host test: lab/tests/ip_iommu_map_test.c. */
#ifndef HV_IP_IOMMU_WALK_H
#define HV_IP_IOMMU_WALK_H
#include "ip_look_iommu.h" /* IpIommuAnswer, ip_iommu_levels, ip_iommu_bytes */
#include "ip_map.h"        /* IpMapHidden, stock_npt_overlap */

enum {
    IpIommuDevices = 0x10000,          /**< entries of the device table: one for each DeviceID (p. 61) */
    IpIommuEntryBytes = 32,            /**< (p. 61) */
    IpIommuDeviceBytes = IpIommuDevices * IpIommuEntryBytes,
    IpIommuBufferBytes = 3 * 0x1000,   /**< IpIommuBuffers in ip_iommu_start.h */
#if HV_UNIT_PORT
    /** The page for the test, the memory ranges of the port and of the bridge above it (IpShutRanges in ip_shut.h, 8), and
     * the configuration space of the port, of that bridge and of the unit. */
    IpIommuClosedMost = 1 + 8 + 3
#else
    IpIommuClosedMost = 4
#endif
};

typedef struct { uint64_t start, bytes; } IpIommuRange;
/** Addresses are system-physical, ranges are multiples of 4 KiB. ip_iommu_ask() fills in the first part. */
typedef struct {
    uint64_t features, features2; /**< 0030h and 01A0h (pp. 225-228, 250) */
    uint64_t registers;           /**< base of the unit's own; ip_iommu_bytes(features) of them */
    uint64_t links;               /**< bits of 0018h that the unit gets beside those that switch it on */
    uint64_t musts;               /**< those of `links` that have to read back as they were written */
    uint32_t misc;                /**< IpIommuBlock.misc: PAsize 14:8 and VAsize 21:15 (p. 210) */
    uint32_t port;                /**< DeviceID of the hypervisor's own port, or IP_IOMMU_NO_PORT */

    IpIommuRange rings;           /**< all that the port may reach, inside a hidden range; not read without a port */
    uint32_t hiddens, closeds;
    IpMapHidden hidden[IpMapHiddenMost];     /**< those of the nested map, the same ones */
    IpIommuRange closed[IpIommuClosedMost];  /**< registers of the port, and what else no device may reach */
    uint64_t devices;             /**< the device table, IpIommuDeviceBytes in one piece, on a page */
    uint64_t buffers;             /**< IpIommuBufferBytes, on a page */
} IpIommuDemand;

/** Address bits that the map covers: PAsize, the width of what the unit can put out (p. 210). A table of four
 * levels ends at 48 bits (p. 73), so 52 is refused and not cut off, as in ip_map.h. So is a unit that takes
 * in fewer bits than it puts out (VAsize, p. 210): it could not translate every address.
 * @return 40 or 48; 0: refused, or a reserved value. */
static inline uint32_t ip_iommu_width(uint32_t misc)
{
    const uint32_t out = misc >> 8 & 0x7f, in = misc >> 15 & 0x7f;
    return (out == 40 || out == 48) && in >= out ? out : 0;
}

/** One page of the tables, at a system-physical address on a page. NULL: not the hypervisor's memory. */
typedef const uint64_t *(*IpIommuPage)(void *ctx, uint64_t at);

/** What a walk without a finding has seen. ip_iommu_start() takes the addresses from here and not from the
 * demand, so tables that were not checked cannot be started. */
typedef struct {
    uint64_t devices, buffers; /**< of the demand; 0: the walk has found something */
    uint64_t features, links, musts; /**< of the demand */
    uint64_t root, port_root;  /**< port_root 0: no port */
    uint32_t tables;           /**< pages of both maps */
    uint32_t leaves[3];        /**< of 4 KiB, 2 MiB and 1 GiB, both maps */
} IpIommuSeen;

typedef struct {
    const IpIommuDemand *d;
    IpIommuPage page;
    void *ctx;
    uint64_t reach;            /**< the first address that the map does not cover */
    uint32_t port;             /**< 1: this is the map of the port */
    IpIommuSeen *seen;
    IpIommuAnswer answer;
} IpIommuWalk;

/** Is the address in the range? *until becomes the end of the range or, where that is nearer, its start. */
static inline int ip_iommu_inside(uint64_t at, uint64_t start, uint64_t bytes, uint64_t *until)
{
    if (at >= start && at - start < bytes) { *until = start + bytes; return 1; }
    if (start > at && start < *until) *until = start;
    return 0;
}
/** What the demand wants at an address, and the same for all addresses up to *until.
 * @return 0: nothing may be there; 1: it has to lead to *to. */
static inline int ip_iommu_wanted(const IpIommuWalk *w, uint64_t at, uint64_t *to, uint64_t *until)
{
    const IpIommuDemand *d = w->d;
    *to = at;
    *until = UINT64_C(1) << 48;
    if (w->port) return ip_iommu_inside(at, d->rings.start, d->rings.bytes, until);
    if (at >= w->reach) return 0;
    *until = w->reach;
    for (uint32_t i = 0; i < d->hiddens; ++i) {
        const IpMapHidden *h = &d->hidden[i];
        if (!ip_iommu_inside(at, h->start, h->bytes, until)) continue;
        *to = h->shown + (at - h->start);
        return 1;
    }
    for (uint32_t i = 0; i < d->closeds; ++i)
        if (ip_iommu_inside(at, d->closed[i].start, d->closed[i].bytes, until)) return 0;
    if (ip_iommu_inside(at, d->registers, ip_iommu_bytes(d->features), until)) return 0;
    /* FD_0000_0000h to FF_FFFF_FFFFh: interrupts, port I/O, configuration and system messages, unless
     * HTRangeIgnore makes ordinary addresses of them (p. 51 with Table 3, p. 250). */
    return (d->features2 >> 11 & 1) ||
           !ip_iommu_inside(at, UINT64_C(0xfd00000000), UINT64_C(0x300000000), until);
}

/** Memory for the unit's tables: in one hidden range, on a page, and out of reach of the port. */
static inline int ip_iommu_own(const IpIommuDemand *d, uint64_t at, uint64_t bytes)
{
    if (at & 0xfff || (d->port != IP_IOMMU_NO_PORT && stock_npt_overlap(at, bytes, d->rings.start, d->rings.bytes)))
        return 0;
    for (uint32_t i = 0; i < d->hiddens; ++i) {
        const IpMapHidden *h = &d->hidden[i];
        if (at >= h->start && bytes <= h->bytes && at - h->start <= h->bytes - bytes) return 1;
    }
    return 0;
}

static inline int ip_iommu_found(IpIommuWalk *w, const char *why, const char *name, uint64_t value)
{
    w->answer = ip_iommu_no(why, name, value);
    return 0;
}
/** Hold what one entry does against the demand. @param there 0: no entry is present, and `to` and `rights` mean
 * nothing. @param rights bits 62 and 61, of all entries on the way. @return 0 behind a finding. */
static inline int ip_iommu_piece(IpIommuWalk *w, uint64_t at, uint64_t bytes, uint32_t there, uint64_t to, uint64_t rights)
{
    const IpIommuDemand *d = w->d;
    const uint64_t end = at + bytes;
    /* First and by itself what all of this is for, whatever the demand says about the address. */
    for (uint32_t i = 0; there && !w->port && i < d->hiddens; ++i)
        if (stock_npt_overlap(to, bytes, d->hidden[i].start, d->hidden[i].bytes))
            return ip_iommu_found(w, "IOMMU WAY TO OWN MEMORY", "AT", at);
    for (uint64_t from = at, until, want; from < end; from = until) {
        const int way = ip_iommu_wanted(w, from, &want, &until);
        if (way && !there) return ip_iommu_found(w, "IOMMU NO WAY", "AT", from);
        if (!way && there) return ip_iommu_found(w, "IOMMU HOLE MISSING", "AT", from);
        if (way && to + (from - at) != want) return ip_iommu_found(w, "IOMMU OTHER PAGE", "AT", from);
    }
    /* Both, or the entry gives a device less than it had (pp. 81, 83). */
    return !there || rights == UINT64_C(3) << 61 ? 1 : ip_iommu_found(w, "IOMMU RIGHTS", "AT", at);
}
/** One table and all below it. An entry of level 1 covers 4 KiB, one of the next level 512 times as much
 * (p. 82 Table 15). @param at the first address that the table is for. @return 0 behind a finding. */
static inline int ip_iommu_level(IpIommuWalk *w, uint64_t table, uint32_t level, uint64_t at, uint64_t rights)
{
    const IpIommuDemand *d = w->d;
    const uint64_t bytes = UINT64_C(0x1000) << 9 * (level - 1);
    const uint64_t *t = ip_iommu_own(d, table, 0x1000) &&
                                !stock_npt_overlap(table, 0x1000, d->devices, IpIommuDeviceBytes) &&
                                !stock_npt_overlap(table, 0x1000, d->buffers, IpIommuBufferBytes)
                            ? w->page(w->ctx, table) : 0;
    if (!t) return ip_iommu_found(w, "IOMMU TABLE OUTSIDE", "TABLE", table);
    ++w->seen->tables;
    for (uint32_t i = 0; i < 512; ++i, at += bytes) {
        const uint64_t e = t[i], to = e & UINT64_C(0x000ffffffffff000);
        const uint32_t next = e >> 9 & 7;
        if (!(e & 1)) { /* PR: the rest is ignored (p. 82 Table 16) */
            if (!ip_iommu_piece(w, at, bytes, 0, 0, 0)) return 0;
            continue;
        }
        /* Reserved are 60:52 of a directory (p. 85), of a leaf 58:52, two of them unless TMPMSup (p. 83): a
         * fault for every access (p. 81). FC and U, 60 and 59 of a leaf, change what a device gets. */
        if (e >> 52 & 0x1ff) return ip_iommu_found(w, "IOMMU TABLE BITS", "AT", at);
        if (next) {
            /* 7 is a leaf with a size of its own (p. 80); the level of this table or a higher one is a fault. */
            if (next != level - 1) return ip_iommu_found(w, "IOMMU TABLE LEVEL", "AT", at);
            if (!ip_iommu_level(w, to, next, at, rights & e)) return 0;
            continue;
        }
        if (level > 3) return ip_iommu_found(w, "IOMMU LEAF SIZE", "AT", at); /* see ip_iommu_target() */
        if (to & (bytes - 1)) return ip_iommu_found(w, "IOMMU LEAF ADDRESS", "AT", at); /* a fault (p. 81) */
        ++w->seen->leaves[level - 1];
        if (!ip_iommu_piece(w, at, bytes, 1, to, rights & e)) return 0;
    }
    return 1;
}

/** One device table entry by its fields (pp. 63-75). @param port 1: it is the entry of the port.
 * @return NULL, or the first field that is not as it has to be. */
static inline const char *ip_iommu_entry(const uint64_t *e, uint32_t port)
{
    if (!(e[0] & 1)) return "IOMMU ENTRY V";                   /* everything passes (pp. 74, 114) */
    if (!(e[0] & 2)) return "IOMMU ENTRY TV";                  /* nothing does (p. 74) */
    if ((e[0] >> 9 & 7) != 4) return "IOMMU ENTRY MODE";       /* four levels; 0 is no table at all (p. 73) */
    if ((e[0] >> 61 & 3) != 3) return "IOMMU ENTRY RIGHTS";    /* IW, IR (pp. 70, 71) */
    if (e[1] >> 32 & 1) return "IOMMU ENTRY ATS";              /* I: translated addresses pass (pp. 32, 70) */
    if (e[1] >> 39 & 1) return "IOMMU ENTRY EXCLUSION";        /* EX: a range that passes (p. 68) */
    if (e[1] >> 38 & 1) return "IOMMU ENTRY SNOOP";            /* SD: tables read past our caches (p. 68) */
    if ((e[1] >> 35 & 3) != !port) return "IOMMU ENTRY PORT IO";     /* IoCtl: 01b passes, 00b does not (p. 69) */
    if ((e[1] >> 40 & 3) != !port) return "IOMMU ENTRY MESSAGES";    /* SysMgt: the same (p. 68) */
    /* IV = 0: interrupts pass. IV = 1, IntCtl = 00b, no pass bit: none does but SMI (pp. 74, 75). */
    if (e[2] != port) return "IOMMU ENTRY INTERRUPTS";
    /* What is left: reserved bits, an event for each access (p. 144); CXLMemAttr, HAD, PPR, GPRP, GIoV, GV,
     * GLX and GCR3, 0 for a unit without them and off here (pp. 70-73); SA, which hides all faults (p. 69);
     * Cache (p. 68); SATS (p. 67); and the last quadword, 0 without guest translation (pp. 64, 65). */
    if (e[0] & UINT64_C(0x9ff00000000001fc) || e[1] & UINT64_C(0xfffffc24ffff0000) || e[3]) return "IOMMU ENTRY BITS";
    return 0;
}

/** Check the finished tables: the device table entry by entry, then the map of all devices and that of the
 * port, each over the 48 bits that four levels have.
 * @param seen written whole; its `devices` is 0 behind a finding.
 * @return no `why`, or the first finding:
 *  - "IOMMU WIDTH"; "IOMMU LEVELS": the unit has no four levels;
 *  - "IOMMU TABLE OUTSIDE": the device table, the buffers or a table of a map lies outside the hidden ranges,
 *    not on a page, within reach of the port, or one in the other;
 *  - "IOMMU RINGS OUTSIDE": those of the port are not in a hidden range, where only it could reach them;
 *  - those of ip_iommu_entry(), with DEVICE; "IOMMU ENTRIES DIFFER": all but that of the port have to be the
 *    same, for a device can come under the number of another (phantom functions p. 61, aliases p. 304);
 *    "IOMMU DOMAIN": the port shares its DomainID or its map, and one ID with two maps is undefined (p. 70);
 *  - of a map, with AT, the address a device would ask for: "IOMMU WAY TO OWN MEMORY"; "IOMMU HOLE MISSING";
 *    "IOMMU NO WAY"; "IOMMU OTHER PAGE"; "IOMMU RIGHTS"; "IOMMU TABLE BITS"; "IOMMU TABLE LEVEL"; "IOMMU LEAF
 *    SIZE"; "IOMMU LEAF ADDRESS". */
static inline IpIommuAnswer ip_iommu_check(const IpIommuDemand *d, IpIommuPage page, void *ctx, IpIommuSeen *seen)
{
    static const IpIommuSeen none = {0};
    const uint32_t width = ip_iommu_width(d->misc), alone = d->port != IP_IOMMU_NO_PORT;
    const uint32_t first = d->port == 0;
    uint64_t all[4] = {0, 0, 0, 0}, its[4] = {0, 0, 0, 0};
    IpIommuWalk w;
    const char *why;
    *seen = none;
    if (!width) return ip_iommu_no("IOMMU WIDTH", "MISC", d->misc);
    if (!ip_iommu_levels(d->features)) return ip_iommu_no("IOMMU LEVELS", "EFR", d->features);
    if (!ip_iommu_own(d, d->devices, IpIommuDeviceBytes)) return ip_iommu_no("IOMMU TABLE OUTSIDE", "TABLE", d->devices);
    if (!ip_iommu_own(d, d->buffers, IpIommuBufferBytes) ||
        stock_npt_overlap(d->buffers, IpIommuBufferBytes, d->devices, IpIommuDeviceBytes))
        return ip_iommu_no("IOMMU TABLE OUTSIDE", "TABLE", d->buffers);
    if (alone) {
        IpIommuDemand rings = *d; /* asked without the port, for these are its own */
        rings.port = IP_IOMMU_NO_PORT;
        if (d->port >= IpIommuDevices || !d->rings.bytes || !ip_iommu_own(&rings, d->rings.start, d->rings.bytes))
            return ip_iommu_no("IOMMU RINGS OUTSIDE", "RINGS", d->rings.start);
    }
    const uint64_t *t = 0;
    for (uint32_t id = 0; id < IpIommuDevices; ++id) {
        const uint32_t in = id % (0x1000 / IpIommuEntryBytes);
        if (!in && !(t = page(ctx, d->devices + (uint64_t)id * IpIommuEntryBytes)))
            return ip_iommu_no("IOMMU TABLE OUTSIDE", "TABLE", d->devices + (uint64_t)id * IpIommuEntryBytes);
        const uint64_t *e = t + 4 * in;
        if ((why = ip_iommu_entry(e, id == d->port)) != 0) return ip_iommu_no(why, "DEVICE", id);
        uint64_t *keep = id == d->port ? its : all;
        if (id == first || id == d->port) for (uint32_t i = 0; i < 4; ++i) keep[i] = e[i];
        if (e[0] != keep[0] || e[1] != keep[1]) return ip_iommu_no("IOMMU ENTRIES DIFFER", "DEVICE", id);
    }
    const uint64_t root = all[0] & UINT64_C(0x000ffffffffff000), own = its[0] & UINT64_C(0x000ffffffffff000);
    if (alone && ((all[1] & 0xffff) == (its[1] & 0xffff) || root == own)) return ip_iommu_no("IOMMU DOMAIN", "DEVICE", d->port);
    w.d = d; w.page = page; w.ctx = ctx; w.seen = seen;
    w.reach = UINT64_C(1) << width;
    w.answer = ip_iommu_no(0, 0, 0);
    w.port = 0;
    if (!ip_iommu_level(&w, root, 4, 0, UINT64_C(3) << 61)) return w.answer;
    w.port = 1;
    if (alone && !ip_iommu_level(&w, own, 4, 0, UINT64_C(3) << 61)) return w.answer;
    seen->root = root;
    seen->port_root = own;
    seen->features = d->features;
    seen->links = d->links;
    seen->musts = d->musts;
    seen->buffers = d->buffers;
    seen->devices = d->devices;
    return w.answer;
}
#endif
