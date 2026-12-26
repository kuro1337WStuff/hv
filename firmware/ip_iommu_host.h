/** @file The hypervisor's own IOMMU behind the entry (HV_IP_IOMMU): switch the unit on before the guest runs, read its
 * log, and keep a page by which a fixture can see whether a device has reached the hypervisor's memory. The loader
 * has asked and built everything by then (ip_iommu_take.h).
 *
 * Included by ip_host.h only, which declares ip_out() and ip_field() in front.
 *
 * Lines:
 *   HV:IP:IOMMU:ON=1:CONTROL=      the unit translates for every device, and the tables were checked a second time
 *   HV:IP:IOMMU:OFF                the negative image unit-off: it was left as it was
 *   HV:IP:IOMMU:OPEN=              the negative image hole-open: the page of the hypervisor that devices now reach
 *   HV:IP:IOMMU:FAILED=<why>       in front of the stop of that name, with the value that it was found at. ON=0 says
 *                                  that the unit was not written to
 *   HV:IP:IOMMU:EVENT=<name>       one record of its log, see IpIommuEvent. DEVICE is bus << 8 | device << 3 | function
 *   HV:IP:IOMMU:LOG=<why>          what ip_iommu_event() has to say about the log itself
 * The log is read behind the start, when the fixture asks, and at a stop, each time with a limit.
 *
 * One processor at a time: the first one before the guest runs, the one that the fixture asks on while it runs alone,
 * and the one that stops the machine, behind ip_others_stop().
 *
 * "p." is a physical page of 48882 Rev. 3.11. Host test: lab/tests/ip_iommu_take_test.c. */
#ifndef HV_IP_IOMMU_HOST_H
#define HV_IP_IOMMU_HOST_H
#include "ip_iommu_start.h"

enum {
    /** Calls of ip_iommu_event() at a time, and not records: a log that stays off gives a name and no record at each of
     * them, after 30 ms, and a device that asks for a wrong address over and over fills it as fast as it is read. */
    IpUnitCalls = 16
};

/** In IpHv, for both checks and the start read it in host mode. Filled by unit_build() of the loader. */
typedef struct {
    IpIommuDemand demand;  /**< closed[0] is the page that only devices do not reach */
    IpIommuSeen seen;      /**< of the loader's check */
    IpIommu own;
    uint64_t at, bytes;    /**< its part of the block: device table, buffers, the page `mark`, the tables of the map */
    uint64_t mark;         /**< a page of the block that nothing but ip_unit_start() writes to */
    uint32_t faults;       /**< page faults in closed[0] that the log had; */
    uint32_t others;       /**< and all its other records */
} IpUnit;

/** IpIommuPage for both checks: the loader and the hypervisor find the block where it is. @param ctx the IpUnit. */
static inline const uint64_t *ip_unit_page(void *ctx, uint64_t at)
{
    const IpUnit *u = ctx;
    return at >= u->at && at - u->at < u->bytes ? (const uint64_t *)at : 0;
}

/** What the page `mark` holds. Not the pattern of the fixture, which writes to the same address. */
static inline uint64_t ip_unit_word(uint64_t at) { return at ^ UINT64_C(0x4b52414d554d4d4f); }
/** @return 1: the page is as ip_unit_start() has written it. */
static inline uint64_t ip_unit_kept(const IpUnit *u)
{
    for (uint64_t at = u->mark; at < u->mark + 0x1000; at += 8)
        if (*(const volatile uint64_t *)at != ip_unit_word(at)) return 0;
    return 1;
}

/** Is this address one of the unit's registers? They are closed to the guest: a read finds ones, a write is lost. */
static inline int ip_unit_register(const IpUnit *u, uint64_t where)
{
    return where >= u->demand.registers && where - u->demand.registers < ip_iommu_bytes(u->demand.features);
}

/** Say and count what the log has, at most IpUnitCalls times. Without a start it has nothing. */
static inline void ip_unit_events(IpUnit *u)
{
    for (uint32_t n = 0; n < IpUnitCalls; ++n) {
        IpIommuEvent e;
        uint32_t got;
        const char *why = ip_iommu_event(&u->own, &e, &got);
        if (why) { ip_out("HV:IP:IOMMU:LOG="); ip_out(why); ip_field(":LOST=", u->own.lost); ip_out("\r\n"); }
        if (got) {
            /* IO_PAGE_FAULT, code 2; the second quadword is the address that the device asked for (p. 154). */
            if (e.code == 2 && e.address - u->demand.closed[0].start < u->demand.closed[0].bytes) ++u->faults;
            else ++u->others;
            ip_out("HV:IP:IOMMU:EVENT="); ip_out(e.name); ip_field(":DEVICE=", e.device);
            ip_field(":FIRST=", e.first); ip_field(":AT=", e.address); ip_out("\r\n");
        }
        if (!why && !got) return;
    }
}

#if HV_IP_IOMMU == 3
/** The negative image hole-open: the entry that leads devices from the page `mark` to its spare page leads to the page
 * itself. If it is a leaf of 2 MiB, all of that is open. Behind the start, whose walk has just gone the same way, so
 * there is a leaf. @return as ip_iommu_wait(). */
static inline const char *ip_unit_open(IpUnit *u)
{
    const uint64_t place = UINT64_C(0x000ffffffffff000);
    uint64_t table = u->seen.root;
    for (uint32_t shift = 39;; shift -= 9) {
        volatile uint64_t *slot = (volatile uint64_t *)table + (u->mark >> shift & 511);
        const uint64_t entry = *slot;
        table = entry & place;
        if (entry >> 9 & 7) continue; /* the next level; 0 is a leaf (p. 80) */
        *slot = (entry & ~place) | (u->mark & ~((UINT64_C(1) << shift) - 1));
        ip_field("HV:IP:IOMMU:OPEN=", u->mark); ip_out("\r\n");
        return ip_iommu_forget(&u->own, u->demand.features);
    }
}
#endif

/** Write the page `mark` and switch the unit on. In host mode, with the registers closed to the guest and mapped here
 * uncached, and all processors taken over or not started yet.
 * @return NULL, or the name of a stop: those of ip_iommu_start(). */
static inline const char *ip_unit_start(IpUnit *u, const IpClock *clock)
{
    for (uint64_t at = u->mark; at < u->mark + 0x1000; at += 8) *(volatile uint64_t *)at = ip_unit_word(at);
#if HV_IP_IOMMU == 2
    (void)clock;
    ip_out("HV:IP:IOMMU:OFF\r\n");
    return 0;
#else
    const IpIommuAnswer a = ip_iommu_start(&u->own, &u->demand, ip_unit_page, u, &u->seen, u->demand.registers,
                                           (IpIommuBuffers *)u->demand.buffers, clock);
    if (a.why) { ip_out("HV:IP:IOMMU:FAILED="); ip_out(a.why); }
    if (a.name) { ip_out(":"); ip_out(a.name); ip_field("=", a.value); }
    ip_field(a.why ? ":ON=" : "HV:IP:IOMMU:ON=", u->own.on); ip_field(":CONTROL=", u->own.control); ip_out("\r\n");
    if (a.why) return a.why; /* the lines of the stop read the log */
#if HV_IP_IOMMU == 3
    const char *why = ip_unit_open(u);
    if (why) return why;
#endif
    ip_unit_events(u);
    return 0;
#endif
}
#endif
