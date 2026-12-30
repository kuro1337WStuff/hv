/** @file The hypervisor's own IOMMU behind the entry (HV_IP_IOMMU): switch the unit on before the guest runs, read its
 * log, and keep a page by which a fixture can see whether a device has reached the hypervisor's memory. The loader
 * has asked and built everything by then (ip_iommu_take.h).
 *
 * Included by ip_host.h only, which declares ip_out(), ip_field() and, with a port, ip_gets_line() in front.
 *
 * Lines:
 *   HV:IP:IOMMU:ON=1:CONTROL=      the unit translates for every device, and the tables were checked a second time
 *   HV:IP:IOMMU:OFF                the negative image unit-off: it was left as it was
 *   HV:IP:IOMMU:OPEN=              the negatives hole-open and rings-open: the page of the hypervisor that devices now reach
 *   HV:IP:IOMMU:FAILED=<why>       in front of the stop of that name, with the value that it was found at. ON=0 says
 *                                  that the unit was not written to
 *   HV:IP:IOMMU:EVENT=<name>       one record of its log, see IpIommuEvent. DEVICE is bus << 8 | device << 3 | function
 *   HV:IP:IOMMU:LOG=<why>          what ip_iommu_event() has to say about the log itself. With a port also WAS FULL OR
 *                                  OFF: it runs again, and records were lost; LOST= counts the starts and not the records.
 *                                  HELD: another processor did not give the log back within a second, and HELD HERE: a
 *                                  fault has ended the look of this one. Behind these two the log was not read
 * The log is read behind the start, when the fixture asks, and at a stop, each time with a limit. In an image with a
 * network port of its own (HV_UNIT_PORT) processor 0 looks at it while the guest runs too: ip_unit_look().
 *
 * One processor at a time: the first one before the guest runs, the one that the fixture asks on while it runs alone,
 * and the one that stops the machine, behind ip_others_stop(). With a port these can meet, for the INIT of a stop is held
 * pending while processor 0 is in its look. So there IpUnit.lock belongs to whoever reads the log.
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
#if HV_UNIT_PORT
    uint32_t port_faults;  /**< records about the hypervisor's own port, which are in neither of the two */
    uint32_t names;        /**< how often there was something to say about the log itself, and no record */
    uint64_t look;         /**< TSC: ip_unit_look() does nothing before this */
    volatile long lock;    /**< 1 + the processor that reads the log, 0 for none */
#endif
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

#if HV_UNIT_PORT
/** Times in units of 100 ns between two looks of processor 0. The access that a record is about was refused at once: only
 * the report waits. */
enum {
    IpUnitLook = 100000,   /**< 10 ms */
    IpUnitRest = 10000000  /**< 1 s, behind a look that had to start the log again or could not. That takes up to 30 ms, in
                            *   which the guest waits, and a guest can fill the log as often as it likes */
};
/** One answer of ip_iommu_event(): a record, or a name. */
typedef struct {
    IpIommuEvent event;    /**< without a name only */
    const char *why;
    uint32_t lost;         /**< IpIommu.lost at that time */
    uint32_t number;       /**< of its kind, for ip_gets_line(): the names, or the records about other devices */
    uint32_t port;         /**< 1: a record about the hypervisor's own port */
} IpUnitAnswer;

static inline void ip_unit_say(const IpUnitAnswer *a)
{
    const IpIommuEvent *e = &a->event;
    if (a->why) {
        ip_out("HV:IP:IOMMU:LOG="); ip_out(a->why); ip_field(":LOST=", a->lost); ip_out("\r\n");
        return;
    }
    ip_out("HV:IP:IOMMU:EVENT="); ip_out(e->name); ip_field(":DEVICE=", e->device);
    ip_field(":FIRST=", e->first); ip_field(":AT=", e->address); ip_out("\r\n");
}
/** Take what the log has, at most IpUnitCalls times, and count it. With the lock, and without a line: an output can take
 * milliseconds, and an INIT in it can end the exit.
 * @param a     room for IpUnitCalls answers.
 * @param names so many of them may be names; it ends behind the last one.
 * @return how many there are. */
static inline uint32_t ip_unit_read(IpUnit *u, IpUnitAnswer *a, uint32_t names)
{
    uint32_t n = 0;
    while (n < IpUnitCalls && names) {
        IpUnitAnswer *r = &a[n];
        const IpIommuEvent *e = &r->event;
        uint32_t got;
        const uint32_t lost = u->own.lost;
        r->why = ip_iommu_event(&u->own, &r->event, &got);
        if (!r->why && !got) {
            if (u->own.lost == lost) break;
            r->why = "WAS FULL OR OFF"; /* a record of the port may be among the lost ones, so this is not kept quiet */
        }
        ++n;
        r->lost = u->own.lost;
        r->port = 0;
        if (r->why) {
            r->number = ++u->names;
            --names;
            continue;
        }
        /* A record without a DeviceID has IP_IOMMU_NO_PORT there, and so has the demand of an image without a map for the port. */
        if (e->device == u->demand.port && e->device != IP_IOMMU_NO_PORT) { r->port = 1; ++u->port_faults; }
        /* IO_PAGE_FAULT, code 2; the second quadword is the address that the device asked for (p. 154). */
        else if (e->code == 2 && e->address - u->demand.closed[0].start < u->demand.closed[0].bytes) ++u->faults;
        else ++u->others;
        r->number = u->faults + u->others;
    }
    return n;
}
static inline void ip_unit_give(IpUnit *u) { _InterlockedExchange(&u->lock, 0); }

/** Say and count what the log has, at most IpUnitCalls times. Without a start it has nothing. It waits a second for the
 * lock, which is longer than anyone has it: IpUnitCalls times 30 ms.
 * @param me 1 + this processor. */
static inline void ip_unit_events(IpUnit *u, const IpClock *clock, long me)
{
    IpUnitAnswer a[IpUnitCalls];
    const uint64_t end = ip_clock_deadline(clock, IP_CLOCK_UNITS_PER_SECOND);
    for (long owner; (owner = _InterlockedCompareExchange(&u->lock, me, 0)) != 0;) {
        if (owner == me || ip_clock_due(end)) {
            ip_out(owner == me ? "HV:IP:IOMMU:LOG=HELD HERE\r\n" : "HV:IP:IOMMU:LOG=HELD\r\n");
            return;
        }
        _mm_pause();
    }
    const uint32_t n = ip_unit_read(u, a, IpUnitCalls);
    ip_unit_give(u);
    for (uint32_t i = 0; i < n; ++i) ip_unit_say(&a[i]);
}
/** Processor 0, behind the work of an exit: look at the log, at most every 10 ms. A record about another device is a count
 * and a line, for the first 32 and then each power of two: a guest can cause as many as it likes, so they must not stop the
 * machine. One about the port does, for the port has no business outside its rings.
 *
 * It never waits for the lock: who has it stops the machine or answers the fixture, and the next exit tries again.
 * @param me as for ip_unit_events().
 * @return NULL, or the name of a stop: "LINK PORT DMA", also when another reading has found that record. */
static inline const char *ip_unit_look(IpUnit *u, const IpClock *clock, long me)
{
    if ((int64_t)(IP_CLOCK_TSC() - u->look) < 0 || _InterlockedCompareExchange(&u->lock, me, 0)) return 0;
    IpUnitAnswer a[IpUnitCalls];
    const uint32_t names = u->names, n = ip_unit_read(u, a, 1);
    const int troubled = u->names != names;
    const uint32_t port_faults = u->port_faults;
    u->look = IP_CLOCK_TSC() + ip_clock_ticks(clock, troubled ? IpUnitRest : IpUnitLook);
    ip_unit_give(u);
    for (uint32_t i = 0; i < n; ++i)
        if (a[i].port || ip_gets_line(a[i].number)) ip_unit_say(&a[i]);
    return port_faults ? "LINK PORT DMA" : 0;
}
#else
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
#endif

#if HV_IP_IOMMU == 3 || HV_IP_IOMMU == 10
#if HV_IP_IOMMU == 3
#define IP_UNIT_OPENS(u) (u)->mark
#else
#define IP_UNIT_OPENS(u) ((u)->demand.rings.start + (u)->demand.rings.bytes - 0x1000)
#endif
/** The negative images hole-open, for the page `mark`, and rings-open, for the last page of the port's rings: in the map of
 * all devices but the port the entry that leads from this page to its spare page leads to the page itself. If it is a leaf
 * of 2 MiB, all of that is open. Behind the start, whose walk has just gone the same way, so there is a leaf.
 * @return as ip_iommu_wait(). */
static inline const char *ip_unit_open(IpUnit *u)
{
    const uint64_t place = UINT64_C(0x000ffffffffff000);
    uint64_t table = u->seen.root;
    for (uint32_t shift = 39;; shift -= 9) {
        volatile uint64_t *slot = (volatile uint64_t *)table + (IP_UNIT_OPENS(u) >> shift & 511);
        const uint64_t entry = *slot;
        table = entry & place;
        if (entry >> 9 & 7) continue; /* the next level; 0 is a leaf (p. 80) */
        *slot = (entry & ~place) | (IP_UNIT_OPENS(u) & ~((UINT64_C(1) << shift) - 1));
        ip_field("HV:IP:IOMMU:OPEN=", IP_UNIT_OPENS(u)); ip_out("\r\n");
        return ip_iommu_forget(&u->own, u->demand.features);
    }
}
#endif

/** Write the page `mark` and switch the unit on. In host mode, with the registers closed to the guest and mapped here
 * uncached, and all processors taken over or not started yet.
 * @return NULL, or the name of a stop: those of ip_iommu_start(), and "LINK PORT DMA": the port, which the loader has
 *         switched off, has asked for memory. */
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
#if HV_IP_IOMMU == 3 || HV_IP_IOMMU == 10
    const char *why = ip_unit_open(u);
    if (why) return why;
#endif
#if HV_UNIT_PORT
    ip_unit_events(u, clock, 1);
    return u->port_faults ? "LINK PORT DMA" : 0;
#else
    ip_unit_events(u);
    return 0;
#endif
#endif
}
#endif
