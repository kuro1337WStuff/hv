/** @file May the hypervisor take the machine's IOMMU for itself, and what do the unit and the ACPI table IVRS
 * demand of its map? ip_iommu_would() of ip_look_iommu.h asks what can be asked without a map; here is the
 * rest. The loader asks this, and the look program asks the same, so that its answer is that of the loader.
 *
 * "p." is a physical page of 48882 Rev. 3.11. Pure: it judges what was read before, reads and writes no
 * register, and fills in the first part of the demand (ip_iommu_walk.h). Host test:
 * lab/tests/ip_iommu_start_test.c. */
#ifndef HV_IP_IOMMU_ASK_H
#define HV_IP_IOMMU_ASK_H
#include "ip_iommu_map.h" /* IpIommuDemand, ip_iommu_shape */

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

#if HV_UNIT_PORT
/** Does a memory block of the table IVRS (IVMD) apply to this device? Types 21h and 22h name a PCI segment, and the
 * hypervisor's port is in segment 0 (p. 309, Table 112). @param i an item of the kind IpIvrsMemory. */
static inline int ip_iommu_covers(const IpIvrsItem *i, uint32_t port)
{
    return port != IP_IOMMU_NO_PORT && !i->segment && port >= i->first && port <= i->last;
}
/** Does the firmware want memory for the port itself? That is a block for this one device, type 21h, or type 22h whose
 * first and last DeviceID are the port's (pp. 308, 309), with ExclusionRange = 0. The port's map holds its rings and
 * nothing else, so the start is refused.
 *
 * Every other block that covers the port does not refuse: type 20h, a range of several devices, or ExclusionRange = 1.
 * THE PORT DOES NOT GET THAT MEMORY. The loader prints the first eight blocks of the table, whatever they cover, and how
 * many more there are, so a block that covers the port can be one of those that are only counted. This departs from the
 * manual: "System software is required to honor the ACPI settings" (p. 288), and it "is expected to use the information in
 * the IVMD blocks" (p. 308). Why:
 *  - going on opens nothing. To give the block to the port would open memory, which is what its map is there to prevent;
 *  - the loader has taken the port from the firmware by then, so nobody should need the block for it any more;
 *  - "IR, IW, and Unity are ignored when ExclusionRange = 1b" (p. 309): that flag alone does not say that a device has to
 *    reach the range;
 *  - if the port does use such memory, the unit refuses the access, and its log has it;
 *  - to refuse whatever covers the port would refuse boards that exist. The owner of one, an ASUS GA403UI, has published
 *    its table: two blocks of type 22h with flags 08h for the DeviceIDs 0000h to 0FFFh. That is every port on the buses
 *    00h to 0Fh. */
static inline int ip_iommu_port_needs(const IpIvrsItem *i, uint32_t port)
{
    return ip_iommu_covers(i, port) && i->type != 0x20 && i->first == i->last && !(i->flags & 8);
}
#endif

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
#if HV_UNIT_PORT
        if (ip_iommu_port_needs(i, d->port)) {
            r->answer = ip_iommu_no("IVRS MEMORY OF PORT", "PA", i->base);
            return;
        }
#endif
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
 *         read a range of it, or only write; "IVRS MEMORY IN HOLE": one has no way in the map; with a port also
 *         "IVRS MEMORY OF PORT": see ip_iommu_port_needs(). */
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
    if (!(d->features >> 44 & 1)) d->links &= ~(UINT64_C(1) << 41); /* reserved without BlkStopMrkSup (pp. 218, 226) */
    return a;
}
#endif
