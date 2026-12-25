/** @file Starting the hypervisor's own IOMMU, and reading its event log.
 *
 * The order for a loader:
 *  1. ip_iommu_registers() of ip_look_iommu.h, with a reader that refuses a range that is not mapped or not
 *     uncached; then ip_iommu_ask(), as yet without hidden ranges;
 *  2. ip_iommu_pages(), the block, ip_iommu_ask() again with the ranges as they came to lie, ip_iommu_build();
 *  3. ip_iommu_check(). Up to here nothing was written to the unit: every refusal leaves the machine as it was;
 *  4. the processors are taken over;
 *  5. ip_iommu_start(), which checks the tables once more when the unit is on. From its first write on, `on`
 *     says so, a name is a stop and not a refusal;
 *  6. ip_iommu_event() until nothing is left, now and later. At a stop too: it often says why.
 *
 * There is no way to switch the unit off, on purpose. At a stop and up to a power-off or a reset it stays on
 * with the same map, or transfers still under way would find the hypervisor's memory open. A reset puts it
 * into its default state (p. 289). A suspend loses the registers (p. 50), so sleep has to stay refused.
 *
 * "p." is a physical page of 48882 Rev. 3.11. Accesses are aligned and have 64 bits (p. 214), 1FF8h is never
 * touched (p. 121). One processor at a time may use an IpIommu. The two macros are the unit, so that a host
 * test can be it: lab/tests/ip_iommu_start_test.c. */
#ifndef HV_IP_IOMMU_START_H
#define HV_IP_IOMMU_START_H
#include <intrin.h>
#include "ip_clock.h"
#include "ip_iommu_map.h" /* IpIommuDemand, IpIommuSeen, ip_iommu_shape, the DomainIDs */

#ifndef IP_IOMMU_READ
#define IP_IOMMU_READ(u, at) (*(const volatile uint64_t *)(uintptr_t)((u)->registers + (at)))
#define IP_IOMMU_WRITE(u, at, value) (*(volatile uint64_t *)(uintptr_t)((u)->registers + (at)) = (value))
#endif

/* Registers beside those of ip_look_iommu.h. */
enum {
    IpIommuCommands = 0x0008,    /**< base 51:12, length 59:56 (p. 215) */
    IpIommuEvents = 0x0010,      /**< the same (p. 216) */
    IpIommuCommandHead = 0x2000, IpIommuCommandTail = 0x2008, /**< offsets, bits 18:4 (pp. 252, 253) */
    IpIommuEventHead = 0x2010, IpIommuEventTail = 0x2018      /**< (pp. 253, 254) */
};
/* 0018h (pp. 217-222). */
#define IP_IOMMU_ON UINT64_C(1)
#define IP_IOMMU_TUNNEL (UINT64_C(1) << 1)    /**< HtTunEn: 0 leaves what comes through a tunnel untranslated */
#define IP_IOMMU_LOG (UINT64_C(1) << 2)       /**< EventLogEn */
#define IP_IOMMU_COHERENT (UINT64_C(1) << 10) /**< the device table is read through our caches; reset value 1 */
#define IP_IOMMU_TAKE (UINT64_C(1) << 12)     /**< CmdBufEn */
/** What a unit that is off may have set: HtTunEn, PassPW 8, ResPassPW 9, Coherent, Isoc 11; CRW 21:18, whose
 * value is to be ignored (p. 220); BlkStopMrkEn 41, 1 behind a reset (p. 218). Not MarcEn 40: MARC leads
 * devices past the tables, and with a 0 there all of them go through these (pp. 192, 218). */
#define IP_IOMMU_KNOWN (UINT64_C(0xf02) | UINT64_C(0xf) << 18 | UINT64_C(1) << 41)
/* 2020h (pp. 254-256). */
enum { IpIommuOverflow = 1, IpIommuWritten = 2, IpIommuWaited = 4, /**< a 1 clears these three */
       IpIommuLogRuns = 8, IpIommuTakes = 0x10 };
/* Times in units of 100 ns. The manual has none; these are starting values. */
enum { IpIommuMost = 10000000 /**< 1 s, for commands */, IpIommuLogMost = 100000 /**< 10 ms, for the log */ };
enum {
    IpIommuSlots = 256, /**< of 16 bytes in the command buffer and in the log: the least (pp. 215, 216) */
    IpIommuBatch = 128  /**< commands between two waits; all of a batch has to fit beside an empty slot */
};

/** Memory that the unit reads and writes, at IpIommuDemand.buffers. Command buffer and event log lie in system
 * memory (pp. 122, 140), and the unit's own accesses are not translated (p. 49). */
typedef struct {
    volatile uint64_t command[IpIommuSlots][2];
    volatile uint64_t event[IpIommuSlots][2];
    volatile uint64_t done; /**< COMPLETION_WAIT stores here */
    uint64_t rest[511];
} IpIommuBuffers;
_Static_assert(sizeof(IpIommuBuffers) == IpIommuBufferBytes, "what the walk has checked");

/** A unit that ip_iommu_start() was given. Written by the functions here only. */
typedef struct {
    uint64_t registers;      /**< where the processor finds them, uncached */
    IpIommuBuffers *buffers; /**< the same for these */
    uint64_t buffers_at;     /**< and where the unit does */
    const IpClock *clock;
    uint64_t control;        /**< 0018h as it is written; without CmdBufEn from a refused command on */
    uint64_t number;         /**< of the last COMPLETION_WAIT */
    uint32_t tail;           /**< slot for the next command */
    uint32_t next;           /**< slot of the next event */
    uint32_t lost;           /**< how often the log was full or off, so that events were lost */
    uint32_t on;             /**< 1 from the first write on */
    uint32_t logs;           /**< 1 from the write on that switches the unit on. Before it there is no log, and
                              *   starting one would switch on a unit whose registers are not right */
} IpIommu;

/* ---- what is asked before ---- */
/** Is a unit off that nobody uses? Clear enable bits do not say so by themselves: commands and records that
 * are under way are still finished, and the registers written below may only change when the Run bits are 0
 * (pp. 123, 141, 216, 252, 254, 256). @return no `why`; "IOMMU IS ON"; "IOMMU CONTROL": the firmware has
 * switched on what is not known here; "IOMMU STILL RUNS". */
static inline IpIommuAnswer ip_iommu_idle(uint64_t control, uint64_t status)
{
    if (control & IP_IOMMU_ON) return ip_iommu_no("IOMMU IS ON", "CONTROL", control);
    if (control & ~IP_IOMMU_KNOWN) return ip_iommu_no("IOMMU CONTROL", "CONTROL", control);
    if (status & 0x198) return ip_iommu_no("IOMMU STILL RUNS", "STATUS", status); /* and PPRLogRun, GALogRun */
    return ip_iommu_no(0, 0, 0);
}

typedef struct {
    const IpIommuDemand *d;
    const IpIommuShape *shape;
    const uint8_t *table;
    uint32_t where;       /**< that of ip_ivrs_walk(): the offset of the block that it shows */
    uint32_t type, flags; /**< of the newest block for the unit: 11h and 40h supersede 10h (p. 290) */
    IpIommuAnswer old;    /**< about a block of type 10h: it counts only where no newer one comes */
    IpIommuAnswer answer;
} IpIommuReading;
/** IpIvrsSee of ip_iommu_ask(): what ip_ivrs_judge() does not know, for that needs the map. */
static inline void ip_iommu_read(void *ctx, const IpIvrsItem *i)
{
    IpIommuReading *r = ctx;
    const IpIommuDemand *d = r->d;
    if (r->answer.why) return;
    if (i->kind == IpIvrsUnit && i->type >= r->type) {
        r->type = i->type;
        r->flags = i->flags;
        /* The bits that are used here: IASup 6, PCSup 9, HATS 11:10, HTRangeIgnore 11. The table has copies
         * and counts more than the register (pp. 288, 298, 299), so a difference has no safe answer. */
        r->old = ip_iommu_no(0, 0, 0);
        if (i->type == 0x10) {
            /* It has a field with an order of its own at 20: IASup 5, HATS 31:30, and PCSup is said by the
             * numbers of counters 16:13 and of their banks 22:17, which are both 0 without it (pp. 295-297).
             * Of HTRangeIgnore it says nothing. */
            const uint32_t f = stock_smp_le32(r->table + r->where + 20);
            const uint32_t has = (f >> 5 & 1) << 6 | (uint32_t)((f >> 13 & 0x3ff) != 0) << 9 | (f >> 30) << 10;
            if ((has ^ d->features) & 0xe40) r->old = ip_iommu_no("IVRS OTHER FEATURES", "FEATURES", f);
        } else if ((i->features ^ d->features) & 0xe40 || (i->features2 ^ d->features2) & 0x800) {
            r->answer = ip_iommu_no("IVRS OTHER FEATURES", "EFR", i->features);
        }
    } else if (i->kind == IpIvrsMemory && i->bytes) {
        /* IR 1 and IW 2: the map gives both, so a range with one of them would get more than the table allows
         * (pp. 288, 309). Neither is refused before; with ExclusionRange 3 both are ignored (p. 309). */
        if (!(i->flags & 8) && (i->flags & 6) != 6) {
            r->answer = ip_iommu_no("IVRS MEMORY ONE RIGHT", "PA", i->base);
            return;
        }
        /* Devices have to reach it at its own address, also where it is named as an exclusion range (p. 309). */
        const IpIommuShape *s = r->shape;
        uint32_t closed = i->base >= s->reach || i->bytes > s->reach - i->base;
        for (uint32_t n = 0; !closed && n < s->ranges; ++n)
            closed = s->range[n].shown == IP_IOMMU_NOWHERE &&
                     stock_npt_overlap(i->base, i->bytes, s->range[n].start, s->range[n].bytes);
        if (closed) r->answer = ip_iommu_no("IVRS MEMORY IN HOLE", "PA", i->base);
    }
}
/** May the hypervisor take this unit, and what does it demand? Only what was read before is looked at.
 * @param asked   as for ip_iommu_would(); `own` and `own_bytes` are not used.
 * @param block   of the unit.
 * @param d       `hidden` and `closed` with their counts are read, 0 of them before there is memory. Its first
 *                part, up to `port`, is written; it is good for the builder only without a `why`.
 * @return no `why`; those of ip_iommu_would(), asked for each hidden range; "IOMMU NOT ENABLED": the firmware
 *         gave the registers no place, and choosing one is not done here (p. 120); "IOMMU BASE": it is 0, or not
 *         aligned to the size (p. 207); those of ip_iommu_idle(); "IOMMU WIDTH", "IOMMU RANGE": see
 *         ip_iommu_shape(); "IVRS OTHER WIDTH", "IVRS OTHER FEATURES": the table and the unit do not agree, or
 *         the table says that the unit has no such features at all; "IVRS MEMORY ONE RIGHT": devices may only
 *         read a range of it, or only write; "IVRS MEMORY IN HOLE": one has no way in the map. */
static inline IpIommuAnswer ip_iommu_ask(const IpIommuAsked *asked, const IpIommuBlock *block, IpIommuDemand *d)
{
    const IpIommuRegisters *r = asked->registers;
    IpIommuAsked q = *asked;
    IpIommuAnswer a;
    IpIommuShape shape;
    uint32_t i = 0;
    if (d->hiddens > IpMapHiddenMost) return ip_iommu_no("IOMMU RANGE", "RANGES", d->hiddens);
    do {
        q.own = i < d->hiddens ? d->hidden[i].start : 0;
        q.own_bytes = i < d->hiddens ? d->hidden[i].bytes : 0;
        a = ip_iommu_would(&q);
        if (a.why) return a;
    } while (++i < d->hiddens);
    if (!q.block.enabled) return ip_iommu_no("IOMMU NOT ENABLED", "BASE", q.block.base);
    if (!q.block.base || q.block.base & (ip_iommu_bytes(r->features) - 1)) return ip_iommu_no("IOMMU BASE", "BASE", q.block.base);
    a = ip_iommu_idle(r->control, r->status);
    if (a.why) return a;
    d->features = r->features;
    d->features2 = r->features2;
    d->registers = q.block.base;
    d->port = q.port;
    d->misc = block->misc;
    if (!q.ivrs) {
        /* IVinfo has both widths at the same bits (p. 292), and it overrides the unit's own (p. 288). A map of
         * 48 bits for a unit that puts out 40 would have a second way to each address, and the manual does not
         * say what becomes of the upper bits. With EFRSup 0 the feature fields of its blocks are reserved (pp.
         * 295, 298), so there is nothing to hold the unit's against. */
        const uint32_t info = stock_smp_le32(q.table + 36);
        if ((info ^ d->misc) & 0x3fff00) return ip_iommu_no("IVRS OTHER WIDTH", "IVINFO", info);
        if (!(info & 1)) return ip_iommu_no("IVRS OTHER FEATURES", "IVINFO", info);
    }
    d->links = r->control & IP_IOMMU_KNOWN & ~(UINT64_C(0xf) << 18);
    const char *why = ip_iommu_shape(d, &shape);
    if (why) return ip_iommu_no(why, "MISC", d->misc);
    if (!q.ivrs) {
        IpIommuReading reading;
        reading.d = d;
        reading.shape = &shape;
        reading.table = q.table;
        reading.type = reading.flags = 0;
        reading.old = reading.answer = a;
        ip_ivrs_walk(q.table, q.len, ip_iommu_read, &reading, &reading.where); /* would() has walked it to its end */
        if (reading.answer.why) return reading.answer;
        if (reading.old.why) return reading.old;
        /* The settings that it recommends: HtTunEn 0, PassPW 1, ResPassPW 2, Isoc 3 (p. 296 Table 92, p. 299
         * Table 97). */
        const uint64_t f = reading.flags;
        d->links = (d->links & ~UINT64_C(0xf02)) | (f & 1) << 1 | (f & 6) << 7 | (f & 8) << 8; /* to 1, 9:8, 11 */
    }
    /* Coherent whatever the table says: 1 is the value of the reset and the one that is recommended (pp. 221,
     * 299), and the device table is not written back from our caches. HtTunEn wherever there is a tunnel (p.
     * 206), or what comes through it is not translated (p. 222). */
    d->musts = IP_IOMMU_COHERENT | (q.head >> 25 & 1 ? IP_IOMMU_TUNNEL : 0);
    d->links |= d->musts; /* a table may recommend HtTunEn without a tunnel: such a unit need not keep it */
    if (!(d->features >> 44 & 1)) d->links &= ~(UINT64_C(1) << 41); /* reserved without BlkStopMrkSup (p. 218) */
    return a;
}

/* ---- commands ---- */
/** Wait until bits of the status have a value. All ones is a unit that does not answer. @return 0: too late. */
static inline int ip_iommu_state(const IpIommu *u, uint32_t bits, uint32_t value, uint32_t units)
{
    const uint64_t end = ip_clock_deadline(u->clock, units);
    for (;;) {
        const int late = ip_clock_due(end); /* before the reading: one that came after a hold still counts */
        const uint64_t now = IP_IOMMU_READ(u, IpIommuStatus);
        if (now != ~UINT64_C(0) && (now & bits) == value) return 1;
        if (late) return 0;
        _mm_pause();
    }
}
/** Write a command into the next slot. The unit does not know of it before ip_iommu_wait(). */
static inline void ip_iommu_put(IpIommu *u, uint64_t first, uint64_t second)
{
    volatile uint64_t *slot = u->buffers->command[u->tail];
    slot[0] = first;
    slot[1] = second;
    u->tail = (u->tail + 1) % IpIommuSlots;
}
/** Hand over what was put, at most IpIommuBatch commands, and wait until all of it is done: the last command
 * is COMPLETION_WAIT, opcode 1, which stores a number (s, bit 0) when all older ones are complete and nothing
 * is under way that used what they invalidated (pp. 123-125, 139). The buffer is empty then, so the tail
 * never comes onto the head (p. 253).
 * @return NULL; "IOMMU COMMAND REFUSED": the unit has stopped to take commands, which it does for one that it
 *         does not know and for an error at the buffer (pp. 123, 256): the log says which. A later write of
 *         CmdBufEn = 1 would have it read the same command again, so that bit stays 0 from here on; "IOMMU NO
 *         ANSWER". */
static inline const char *ip_iommu_wait(IpIommu *u)
{
    const uint64_t cell = u->buffers_at + offsetof(IpIommuBuffers, done);
    ip_iommu_put(u, UINT64_C(1) << 60 | cell | 1, ++u->number);
    _ReadWriteBarrier(); /* the commands before the tail; the processor keeps that order for an uncached write */
    IP_IOMMU_WRITE(u, IpIommuCommandTail, (uint64_t)u->tail * 16);
    const uint64_t end = ip_clock_deadline(u->clock, IpIommuMost);
    for (;;) {
        const int late = ip_clock_due(end);
        const uint64_t status = IP_IOMMU_READ(u, IpIommuStatus); /* before the cell: a stop behind it is no matter */
        if (u->buffers->done == u->number) return 0;
        if (!(status & IpIommuTakes)) {
            u->control &= ~IP_IOMMU_TAKE;
            return "IOMMU COMMAND REFUSED";
        }
        if (late) return "IOMMU NO ANSWER";
        _mm_pause();
    }
}
/** Make the unit forget all that it has read before. With IASup, bit 6 (p. 227), one command does (opcode 8, p.
 * 136); without it that one is refused. Then opcode 2 for each DeviceID (p. 125), and behind these, as the
 * order demands (p. 138), opcode 3 for all addresses of each DomainID (S, PDE and 7_FFFF_FFFF_FFFFh, p. 126).
 * @return as ip_iommu_wait(). */
static inline const char *ip_iommu_forget(IpIommu *u, uint64_t features)
{
    if (features >> 6 & 1) {
        ip_iommu_put(u, UINT64_C(8) << 60, 0);
        return ip_iommu_wait(u);
    }
    for (uint32_t id = 0; id < IpIommuDevices; ++id) {
        ip_iommu_put(u, UINT64_C(2) << 60 | id, 0);
        const char *why = (id + 1) % IpIommuBatch ? 0 : ip_iommu_wait(u);
        if (why) return why;
    }
    ip_iommu_put(u, UINT64_C(3) << 60 | (uint64_t)IpIommuDomainAll << 32, UINT64_C(0x7ffffffffffff003));
    ip_iommu_put(u, UINT64_C(3) << 60 | (uint64_t)IpIommuDomainPort << 32, UINT64_C(0x7ffffffffffff003));
    return ip_iommu_wait(u);
}

/* ---- the start ---- */
/** Write a register and read it back. @param fields the bits that have a meaning: others need not read as
 * written (p. 29). @param bad the first register that did not take its value, ~0 for none. Behind one
 * nothing more is written. */
static inline void ip_iommu_set(const IpIommu *u, uint32_t at, uint64_t value, uint64_t fields, uint32_t *bad)
{
    if (*bad != ~0u) return;
    IP_IOMMU_WRITE(u, at, value);
    if ((IP_IOMMU_READ(u, at) ^ value) & fields) *bad = at;
}
/** Switch the unit on: device table, command buffer, no exclusion range, event log, and then all of control
 * with one write (pp. 120, 121). When it returns without a name, the unit takes every device through the
 * tables, and these were as they have to be behind that too.
 * They are checked again because a unit that is off passes everything (p. 49): a write to the tables could
 * come behind the first check. Such a write may even be under way when the start is over, for the commands
 * promise an end only of those transfers that used what they invalidate (p. 139). One that comes later than
 * the second check is not seen here.
 * The caller holds the firmware off the unit: its registers are closed to the guest, and the processors are
 * taken over.
 * @param u         written whole.
 * @param d, page, ctx as for ip_iommu_check(), from where this runs.
 * @param seen      what ip_iommu_check() has said about this demand before.
 * @param registers where the processor finds the unit's registers, uncached.
 * @param buffers   the same for the memory at seen->buffers.
 * @param clock     measured. It takes 1 s at most for each wait, one of them with IASup, 513 without.
 * @return no `why`. With `on` = 0 the unit is as it was: "IOMMU NOT CHECKED": the walk has not agreed, or to
 *         other tables; "IOMMU OTHER UNIT": its features are not those that the tables were made for; those of
 *         ip_iommu_idle(). With `on` = 1: "IOMMU REGISTER": the one at AT did not take its value, and unless
 *         that is control, the unit is still off; "IOMMU NOT RUNNING"; those of ip_iommu_wait(), behind which
 *         devices may still use what the unit has read before; those of ip_iommu_check(): the tables are not
 *         any more what they were, and a device may already have got through. */
static inline IpIommuAnswer ip_iommu_start(IpIommu *u, const IpIommuDemand *d, IpIommuPage page, void *ctx, const IpIommuSeen *seen,
                                           uint64_t registers, IpIommuBuffers *buffers, const IpClock *clock)
{
    const uint64_t place = UINT64_C(0x000ffffffffff000), length = UINT64_C(0xf) << 56, pointer = 0x7fff0;
    const uint64_t entries = UINT64_C(8) << 56; /* 1000b: 256 of them (pp. 215, 216) */
    const uint64_t enable = IP_IOMMU_LOG | IP_IOMMU_TAKE | IP_IOMMU_ON;
    uint32_t bad = ~0u;
    IpIommuSeen now;
    u->registers = registers;
    u->buffers = buffers;
    u->buffers_at = seen->buffers;
    u->clock = clock;
    u->control = seen->links | enable;
    u->number = 0;
    u->tail = u->next = u->lost = u->on = u->logs = 0;
    if (!seen->devices || seen->devices != d->devices || seen->buffers != d->buffers) return ip_iommu_no("IOMMU NOT CHECKED", 0, 0);
    const uint64_t features = IP_IOMMU_READ(u, IpIommuFeatures);
    if (features != seen->features) return ip_iommu_no("IOMMU OTHER UNIT", "EFR", features);
    const uint64_t control = IP_IOMMU_READ(u, IpIommuControl);
    const IpIommuAnswer idle = ip_iommu_idle(control, IP_IOMMU_READ(u, IpIommuStatus));
    if (idle.why) return idle;

    /* A record of zeros is one that the unit has not written yet: see ip_iommu_event(). */
    __stosq((unsigned long long *)buffers, 0, sizeof *buffers / 8);
    _ReadWriteBarrier();
    u->on = 1;
    ip_iommu_set(u, IpIommuTable, seen->devices | (IpIommuDeviceBytes / 0x1000 - 1), place | 0x1ff, &bad); /* p. 214 */
    ip_iommu_set(u, IpIommuCommands, (seen->buffers + offsetof(IpIommuBuffers, command)) | entries, place | length, &bad);
    ip_iommu_set(u, IpIommuCommandHead, 0, pointer, &bad);
    ip_iommu_set(u, IpIommuCommandTail, 0, pointer, &bad);
    ip_iommu_set(u, IpIommuExclusion, 0, place | 3, &bad); /* ExEn, Allow: a range that passes all checks (p. 223) */
    ip_iommu_set(u, IpIommuLimit, 0, place, &bad);
    ip_iommu_set(u, IpIommuEvents, (seen->buffers + offsetof(IpIommuBuffers, event)) | entries, place | length, &bad);
    ip_iommu_set(u, IpIommuEventHead, 0, pointer, &bad);
    ip_iommu_set(u, IpIommuEventTail, 0, pointer, &bad);
    /* The firmware may have used the unit for its own protection. With an old overflow nothing is logged (p. 256). */
    ip_iommu_set(u, IpIommuStatus, IpIommuOverflow | IpIommuWritten | IpIommuWaited, 0, &bad);
    u->logs = bad == ~0u;
    ip_iommu_set(u, IpIommuControl, u->control, enable | seen->musts, &bad);
    if (bad != ~0u) return ip_iommu_no("IOMMU REGISTER", "AT", bad);
    /* A log that is full already does not run either (p. 142 Figure 53): ip_iommu_event() starts it again. */
    if (!ip_iommu_state(u, IpIommuTakes, IpIommuTakes, IpIommuMost) ||
        (!ip_iommu_state(u, IpIommuLogRuns, IpIommuLogRuns, IpIommuLogMost) &&
         !(IP_IOMMU_READ(u, IpIommuStatus) & IpIommuOverflow)))
        return ip_iommu_no("IOMMU NOT RUNNING", "STATUS", IP_IOMMU_READ(u, IpIommuStatus));
    const char *why = ip_iommu_forget(u, features);
    if (why) return ip_iommu_no(why, "STATUS", IP_IOMMU_READ(u, IpIommuStatus));
    _ReadWriteBarrier(); /* what a device has written is not known to the compiler */
    return ip_iommu_check(d, page, ctx, &now);
}

/* ---- the event log ---- */
/** One record (pp. 142-164). */
typedef struct {
    const char *name;
    uint32_t code;    /**< bits 63:60 of the first quadword (p. 143 Table 42) */
    uint32_t device;  /**< DeviceID, or IP_IOMMU_NO_PORT where the record has none */
    uint64_t first;   /**< as written. Of 1, 2 and 3: I, an interrupt, 51; TR, asked for a translation, 56; RW, a
                       *   write, 53, which means something only with I = TR = 0 (pp. 151, 153, 156). Of 2 also
                       *   DomainID 47:32 and PR, a present page, 52; without PR neither RW nor RZ, a reserved
                       *   bit, 55, means anything, so the record of a closed page does not say whether it was
                       *   to be read or written (pp. 153, 154) */
    uint64_t address; /**< the second one. Of 1, 2 and 8 what the device asked for; else that of the entry or of
                       *   the command that the record is about (pp. 154, 158-160) */
} IpIommuEvent;
static const char *const ip_iommu_event_name[10] = {
    "RESERVED", "DEVICE TABLE ENTRY", "PAGE FAULT", "DEVICE TABLE READ", "PAGE TABLE READ", "COMMAND UNKNOWN", "COMMAND READ",
    "DEVICE CACHE LATE", "DEVICE REQUEST", "PAGE REQUEST OR COUNTER"};

/** Start the log again after it was full or has stopped (pp. 141, 142). The records in it were read before.
 * Translation goes on.
 * The procedure of p. 141 begins with a wait for EventLogRun = 0, but behind an overflow that bit may stay 1
 * though nothing is written any more (p. 256). So the wait has an end, and EventLogEn = 0, the next step, has
 * to bring it. Pointers and base, which the wait is there for, are not changed here.
 * @return NULL; "IOMMU LOG STILL RUNS": with EventLogEn = 0 too, which it keeps; "IOMMU LOG STILL OFF": it did
 *         not start. Behind both the next call tries again. */
static inline const char *ip_iommu_log(IpIommu *u)
{
    (void)ip_iommu_state(u, IpIommuLogRuns, 0, IpIommuLogMost);
    IP_IOMMU_WRITE(u, IpIommuControl, u->control & ~IP_IOMMU_LOG);
    if (!ip_iommu_state(u, IpIommuLogRuns, 0, IpIommuLogMost)) return "IOMMU LOG STILL RUNS";
    ++u->lost;
    IP_IOMMU_WRITE(u, IpIommuStatus, IpIommuOverflow | IpIommuWritten);
    IP_IOMMU_WRITE(u, IpIommuControl, u->control);
    return ip_iommu_state(u, IpIommuLogRuns, IpIommuLogRuns, IpIommuLogMost) ? 0 : "IOMMU LOG STILL OFF";
}
/** Take the oldest record out of the log. A full log, 255 records, loses all that come later (p. 140), and so
 * does one that is off (EventLogRun, p. 256); where the last record was taken and it is one of these, the log
 * is started again and `lost` counts it. So nothing to read and no name means that the log runs, or that the
 * unit was never switched on. A caller limits its calls: a device that asks for a wrong address over and over
 * fills the log as fast as it is read.
 * @param got 1: *e was written.
 * @return NULL; "IOMMU LOG POINTER": the tail does not lie in the log; "IOMMU RECORD EMPTY": the tail is behind
 *         a record that did not come, and that place is passed over; those of ip_iommu_log(). None of them says
 *         that a device got past the tables. */
static inline const char *ip_iommu_event(IpIommu *u, IpIommuEvent *e, uint32_t *got)
{
    *got = 0;
    if (!u->logs) return 0;
    const uint64_t tail = IP_IOMMU_READ(u, IpIommuEventTail) >> 4 & 0x7fff;
    if (tail >= IpIommuSlots) return "IOMMU LOG POINTER";
    if (tail == u->next) {
        const uint64_t state = IP_IOMMU_READ(u, IpIommuStatus) & (IpIommuOverflow | IpIommuLogRuns);
        return state == IpIommuLogRuns ? 0 : ip_iommu_log(u);
    }
    volatile uint64_t *slot = u->buffers->event[u->next];
    const uint64_t end = ip_clock_deadline(u->clock, IpIommuLogMost);
    uint64_t first;
    /* The tail moves behind the record (p. 254), but Linux 6.12 (iommu_print_event) waits here for hardware
     * where the record comes later. Code 0 is reserved, and taken places are zeroed. */
    for (;;) {
        const int late = ip_clock_due(end);
        first = slot[0];
        if (first >> 60 || late) break;
        _mm_pause();
    }
    e->first = first;
    e->address = slot[1];
    e->code = (uint32_t)(first >> 60);
    e->name = ip_iommu_event_name[e->code < 10 ? e->code : 0];
    e->device = (e->code >= 1 && e->code <= 4) || e->code == 7 || e->code == 8 ? first & 0xffff : IP_IOMMU_NO_PORT;
    slot[0] = slot[1] = 0;
    u->next = (u->next + 1) % IpIommuSlots;
    _ReadWriteBarrier(); /* the place is empty before the unit gets it back */
    IP_IOMMU_WRITE(u, IpIommuEventHead, (uint64_t)u->next * 16);
    if (!e->code) return "IOMMU RECORD EMPTY";
    *got = 1;
    return 0;
}
#endif
