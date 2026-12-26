/** @file What the look program (ip_look.c) says about the IOMMU beside the place of its capability block
 * (ip_look_link.h): the block, the registers, what the ACPI table IVRS says, whether the hypervisor could
 * take the unit as it is, and ACS and ATS of a PCI Express function. It writes nothing.
 *
 * "p." is a physical page of 48882 Rev. 3.11. Reading changes nothing there: the attributes are RO, RW,
 * RW1C and RW1S (p. 29, Table 1), so a bit changes by a write only, the status bits too (pp. 254-256).
 * Accesses are aligned and have at most 64 bits (p. 214). 1FF8h is never read (p. 121).
 *
 * A machine may have no unit, a unit that does not answer, or a damaged table: each is an answer with a
 * name. IVRS is walked here and not with amd_vi_ivrs.h, because that parser refuses the whole table where a
 * plain range and an alias range share a DeviceID, and there are boards with such a table. It is asked as
 * well, and its answer is printed.
 *
 * ACS and ATS: the PCI Express specification is not at hand. The list of extended capabilities is that of
 * the Intel 82574 (317694 Rev. 3.4, physical pp. 280, 281): the first at 100h; ID 15:0, version 19:16, next
 * 31:20. ACS, ID 000Dh with capability and control at +4 and +6, is as EDK II has it in PciExpress21.h. ATS,
 * ID 000Fh with the same two places, and an empty list being 0 at 100h, are from memory.
 *
 * Pure. Host test: lab/tests/ip_look_iommu_test.c. */
#ifndef HV_IP_LOOK_IOMMU_H
#define HV_IP_LOOK_IOMMU_H
#include "ip_look_link.h" /* IpLinkIommu, IpPciRead, byte helpers */

/* ---- the capability block ---- */
typedef struct {
    uint32_t head;  /**< 00h: IotlbSup 24, EFRSup 27 (p. 206) */
    uint32_t range; /**< 0Ch: RngValid 7, bus 15:8, first and last device 23:16 and 31:24 (pp. 208, 209) */
    uint32_t misc;  /**< 10h: PAsize 14:8, VAsize 21:15, HtAtsResv 22 (pp. 209, 210) */
} IpIommuBlock;
/** @param at as for ip_link_iommus(). @param capability from there. A register that would lie behind the
 *         256 bytes of the function is 0. */
static inline IpIommuBlock ip_iommu_block(IpPciRead read, void *ctx, uint32_t at, uint32_t capability)
{
    IpIommuBlock b = {0, 0, 0};
    b.head = read(ctx, at | capability);
    if (capability <= 0xf0) b.range = read(ctx, at | (capability + 0x0c));
    if (capability <= 0xec) b.misc = read(ctx, at | (capability + 0x10));
    return b;
}

/* ---- the registers ---- */
enum {
    IpIommuTable = 0x0000,     /**< device table: base 51:12, size 8:0 (p. 214) */
    IpIommuControl = 0x0018,   /**< IommuEn 0, EventLogEn 2 (pp. 217-222) */
    IpIommuExclusion = 0x0020, /**< base 51:12, Allow 1, ExEn 0 (p. 223) */
    IpIommuLimit = 0x0028,     /**< (p. 224) */
    IpIommuFeatures = 0x0030,  /**< reserved without EFRSup (pp. 206, 225-228) */
    IpIommuFeatures2 = 0x01a0, /**< the same (p. 250) */
    IpIommuStatus = 0x2020     /**< EventLogRun 3, CmdBufRun 4, PPRLogRun 7, GALogRun 8 (pp. 254-256) */
};
/** Read 64 bits at an offset of the range. @return NULL, or why it was not read. */
typedef const char *(*IpIommuRead)(void *ctx, uint32_t offset, uint64_t *value);
typedef struct {
    const char *stop;        /**< NULL, or why nothing but `control` counts; "READS AS ONES" */
    const char *status_stop; /**< the same for `status`, which lies in another page */
    uint64_t control, table, exclusion, limit, features, features2, status;
} IpIommuRegisters;
/** The control register first: where that is all ones, or is not read, no other one is read.
 * @param head 00h of the block: without EFRSup the feature registers are not read and are 0.
 * @param r    always written whole. */
static inline void ip_iommu_registers(IpIommuRead read, void *ctx, uint32_t head, IpIommuRegisters *r)
{
    static const IpIommuRegisters none = {0};
    *r = none;
    r->stop = read(ctx, IpIommuControl, &r->control);
    if (!r->stop && r->control == ~UINT64_C(0)) r->stop = "READS AS ONES";
    if (!r->stop) r->stop = read(ctx, IpIommuTable, &r->table);
    if (!r->stop) r->stop = read(ctx, IpIommuExclusion, &r->exclusion);
    if (!r->stop) r->stop = read(ctx, IpIommuLimit, &r->limit);
    if (!r->stop && (head >> 27 & 1)) {
        r->stop = read(ctx, IpIommuFeatures, &r->features);
        if (!r->stop) r->stop = read(ctx, IpIommuFeatures2, &r->features2);
    }
    r->status_stop = r->stop ? r->stop : read(ctx, IpIommuStatus, &r->status);
}
/** Levels of a host page table: HATS, bits 11:10 (p. 227). 0: the value is reserved. */
static inline uint32_t ip_iommu_levels(uint64_t features)
{
    const uint32_t hats = features >> 10 & 3;
    return hats == 3 ? 0 : 4 + hats;
}
/** Size of the range: 512 KiB with PCSup, bit 9, else 16 KiB (pp. 207, 227). */
static inline uint32_t ip_iommu_bytes(uint64_t features) { return features >> 9 & 1 ? 0x80000 : 0x4000; }

/* ---- where else the range is named ---- */
/** Type of the memory descriptor that holds this address (UEFI 2.11 p. 241: type at 0, start at 8, pages at
 * 24). @return ~0: the firmware's memory map does not name it. */
static inline uint32_t ip_iommu_map_type(const uint8_t *map, uint64_t bytes, uint64_t stride, uint64_t pa)
{
    if (!map || stride < 40) return ~0u;
    for (uint64_t i = 0; i + stride <= bytes; i += stride) {
        const uint64_t start = stock_smp_le64(map + i + 8), pages = stock_smp_le64(map + i + 24);
        if (pa >= start && (pa - start) >> 12 < pages) return stock_smp_le32(map + i);
    }
    return ~0u;
}
/** How often the bytes of a table hold this address, low byte first: 4 bytes below 4 GiB, else 8. AML is not
 * interpreted. So 0 does not mean that no resource covers the range, and a hit can be chance. */
static inline uint32_t ip_iommu_named(const uint8_t *table, uint32_t length, uint64_t base)
{
    const uint32_t width = base >> 32 ? 8 : 4;
    uint32_t count = 0;
    for (uint32_t i = 0; i < length && length - i >= width; ++i) {
        uint32_t n = 0;
        while (n < width && table[i + n] == (uint8_t)(base >> (8 * n))) ++n;
        count += n == width;
    }
    return count;
}

/* ---- the table IVRS ---- */
enum { IpIvrsUnit, IpIvrsMemory, IpIvrsAlias, IpIvrsListed };
/** One thing that the table says. DeviceIDs are bus << 8 | device << 3 | function. */
typedef struct {
    uint32_t kind;         /**< IpIvrsUnit: an IVHD; IpIvrsMemory: an IVMD; IpIvrsAlias: an entry 42h or 43h;
                            *   IpIvrsListed: 1, 2, 3, 46h or 47h, devices that use their own DeviceID */
    uint32_t type;         /**< of the block; 10h, 11h and 40h can describe one unit (p. 290) */
    uint32_t flags;        /**< of the block; of memory: Unity 0, IR 1, IW 2, ExclusionRange 3 (p. 309) */
    uint32_t segment;
    uint32_t first, last;  /**< DeviceIDs that it is about; of a unit its own, twice */
    uint32_t source;       /**< of an alias: the DeviceID that these use (p. 304) */
    uint32_t capability;   /**< of a unit: offset of its block */
    uint32_t attributes;   /**< of a unit of type 11h or 40h: HATDis 0 (pp. 300, 302); else 0 */
    uint64_t base, bytes;  /**< of a unit: the registers, and 0; of memory: the range */
    uint64_t features, features2; /**< of a unit of type 11h or 40h: copies of 0030h and 01A0h (pp. 298, 299) */
} IpIvrsItem;
typedef void (*IpIvrsSee)(void *ctx, const IpIvrsItem *item);

static inline uint32_t ip_ivrs_16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }

/** The device entries of an IVHD: 4 bytes below type 40h, 8 below 80h, of F0h 22 and the length of its name;
 * no other type has a length (pp. 302, 306, 307). 1 is every device, 2, 42h and 46h are one, and 3, 43h and
 * 47h start a range that the next entry 04h ends (pp. 303-305). 48h and F0h name no function of PCI and are
 * passed over. @param item the block; `kind` and the IDs are overwritten. */
static inline const char *ip_ivrs_entries(const uint8_t *t, uint32_t at, uint32_t end, IpIvrsItem *item, IpIvrsSee see,
                                          void *ctx, uint32_t *where)
{
    int open = 0;
    while (at < end) {
        const uint8_t *e = t + at;
        const uint32_t left = end - at, type = e[0];
        uint32_t bytes = type < 0x40 ? 4 : type < 0x80 ? 8 : 0;
        *where = at;
        if (type == 0xf0 && left >= 22) bytes = 22u + e[21];
        if (!bytes || bytes > left) return "IVRS ENTRY";
        if (open && type && type != 4) return "IVRS RANGE";
        const int alias = type == 0x42 || type == 0x43;
        if (alias || (type >= 1 && type <= 3) || type == 0x46 || type == 0x47) {
            item->kind = alias ? IpIvrsAlias : IpIvrsListed;
            item->first = type == 1 ? 0 : ip_ivrs_16(e + 1);
            item->last = type == 1 ? 0xffff : item->first;
            item->source = alias ? ip_ivrs_16(e + 5) : 0;
            open = type == 3 || type == 0x43 || type == 0x47;
            if (!open) see(ctx, item);
        } else if (type == 4 && open) {
            item->last = ip_ivrs_16(e + 1);
            if (item->last < item->first) return "IVRS RANGE";
            open = 0;
            see(ctx, item);
        }
        at += bytes;
    }
    return open ? "IVRS RANGE" : 0;
}
/** Walk the table (Table 85, p. 290: blocks from 48 on, packed; IVHD pp. 293, 298, 299; IVMD pp. 308, 309).
 * A block of another type is passed over by its length.
 * @param t     `len` bytes whose sum was checked.
 * @param see   gets each thing in the order of the table, those before a refusal too.
 * @param where offset of the block or entry at hand, while `see` runs too; behind a refusal it was found there.
 * @return NULL; "IVRS BLOCK": one that does not fit; "IVRS ENTRY": a device entry without a known length, or
 *         that does not fit; "IVRS RANGE": a range without its end, or that runs backwards. */
static inline const char *ip_ivrs_walk(const uint8_t *t, uint32_t len, IpIvrsSee see, void *ctx, uint32_t *where)
{
    static const IpIvrsItem none = {0};
    *where = 0;
    if (len < 48) return "IVRS BLOCK";
    for (uint32_t at = 48; at < len;) {
        const uint8_t *b = t + at;
        const uint32_t left = len - at, bytes = left < 4 ? 0 : ip_ivrs_16(b + 2), type = b[0];
        const uint32_t head = type == 0x10 ? 24 : type == 0x11 || type == 0x40 ? 40 : type >= 0x20 && type <= 0x22 ? 32 : 4;
        *where = at;
        if (bytes < head || bytes > left) return "IVRS BLOCK";
        IpIvrsItem item = none;
        item.type = type;
        item.flags = b[1];
        if (head == 32) {
            item.kind = IpIvrsMemory;
            item.first = type == 0x20 ? 0 : ip_ivrs_16(b + 4);
            item.last = type == 0x20 ? 0xffff : type == 0x21 ? item.first : ip_ivrs_16(b + 6);
            item.segment = type == 0x20 ? 0 : ip_ivrs_16(b + 8);
            item.base = stock_smp_le64(b + 16);
            item.bytes = stock_smp_le64(b + 24);
            see(ctx, &item);
        } else if (head > 4) {
            item.kind = IpIvrsUnit;
            item.first = item.last = ip_ivrs_16(b + 4);
            item.capability = ip_ivrs_16(b + 6);
            item.base = stock_smp_le64(b + 8);
            item.segment = ip_ivrs_16(b + 16);
            if (head == 40) {
                item.attributes = stock_smp_le32(b + 20);
                item.features = stock_smp_le64(b + 24);
                item.features2 = stock_smp_le64(b + 32);
            }
            see(ctx, &item);
            const char *why = ip_ivrs_entries(t, at + head, at + bytes, &item, see, ctx, where);
            if (why) return why;
        }
        at += bytes;
    }
    return 0;
}

/* ---- could the hypervisor take the unit as it is? ---- */
/** NULL and nothing else, or the first refusal with the value it was found at. */
typedef struct {
    const char *why;
    const char *name; /**< of the value; NULL: there is none */
    uint64_t value;
} IpIommuAnswer;
static inline IpIommuAnswer ip_iommu_no(const char *why, const char *name, uint64_t value)
{
    IpIommuAnswer a;
    a.why = why;
    a.name = name;
    a.value = value;
    return a;
}
#define IP_IOMMU_NO_PORT 0xffffffffu /* an enumerator of this value would be -1 */
typedef struct {
    uint32_t units;                    /**< capability blocks on PCI */
    uint32_t id;                       /**< DeviceID of the first; from here on only with one unit */
    IpLinkIommu block;
    uint32_t head;                     /**< 00h of the block */
    const IpIommuRegisters *registers;
    uint32_t port;                     /**< DeviceID of the hypervisor's own port, or IP_IOMMU_NO_PORT */
    const char *ivrs;                  /**< the answer of ip_acpi_find() */
    const uint8_t *table;              /**< where that is NULL, IVRS and its length */
    uint32_t len;
    uint64_t own, own_bytes;           /**< memory that the hypervisor would take; 0 bytes: not known, not asked */
} IpIommuAsked;

typedef struct { const IpIommuAsked *asked; uint32_t units, listed; IpIommuAnswer answer; } IpIvrsJudge;
/** What the table may not say: IpIvrsSee of ip_iommu_would(). */
static inline void ip_ivrs_judge(void *ctx, const IpIvrsItem *i)
{
    IpIvrsJudge *j = ctx;
    const IpIommuAsked *q = j->asked;
    j->units += i->kind == IpIvrsUnit;
    j->listed |= i->kind == IpIvrsListed && q->port >= i->first && q->port <= i->last;
    if (j->answer.why) return;
    if (i->kind == IpIvrsUnit) {
        if (i->segment || i->first != q->id || i->base != q->block.base)
            j->answer = ip_iommu_no("IVRS OTHER UNIT", "BASE", i->base);
        else if (i->attributes & 1) j->answer = ip_iommu_no("IOMMU NO HOST TABLES", "ATTRIBUTES", i->attributes);
    } else if (i->kind == IpIvrsMemory) {
        /* IR = IW = 0: not to be mapped (p. 308); with ExclusionRange both are ignored (p. 309). */
        if (!(i->flags & 0xe)) j->answer = ip_iommu_no("IVRS MEMORY NOT TO MAP", "PA", i->base);
        /* Any other range is one that devices must reach, and the hypervisor's own memory is none of these. */
        else if (i->base < q->own + q->own_bytes && (i->base >= q->own || q->own - i->base < i->bytes))
            j->answer = ip_iommu_no("IVRS MEMORY IN BLOCK", "PA", i->base);
    } else if (i->kind == IpIvrsAlias && !i->segment && q->port != IP_IOMMU_NO_PORT) {
        if (q->port >= i->first && q->port <= i->last) j->answer = ip_iommu_no("IVRS ALIAS OF PORT", "SOURCE", i->source);
        else if (q->port == i->source) j->answer = ip_iommu_no("IVRS PORT IS ALIAS", "FIRST", i->first);
    }
}
/** Could the hypervisor switch this unit on for itself, before Windows, and change nothing else first? It
 * needs one unit whose registers answer at a base that is set (Enable: base and block are then locked until
 * a reset, pp. 206, 207), whose translation, logs and exclusion range are off, and that says how many levels
 * a table may have. IVRS may be missing: then it demands nothing. Where it is there it has to describe this
 * unit only, name no memory that must stay unmapped or that lies in the hypervisor's own, and list the port,
 * for all devices that the unit serves have to be in it (p. 293), under a DeviceID that no other one uses
 * (p. 304).
 * The hypervisor's memory is the block where it would lie now. A loader has to ask again with what it was
 * given, and about its page below 1 MiB, which is not asked about here.
 * @return the first refusal in this order: "NO IOMMU"; "MORE THAN ONE IOMMU"; the `stop` of the registers;
 *         "IOMMU IS ON"; "IOMMU STILL RUNS": a log or the command buffer; "IOMMU EXCLUSION RANGE"; "IOMMU NO
 *         FEATURES": no EFRSup; "IOMMU LEVELS"; what ip_acpi_find() says but "NO ACPI TABLE"; those of
 *         ip_ivrs_judge() in the order of the table; those of ip_ivrs_walk(); "IVRS NO UNIT"; "IVRS PORT NOT
 *         LISTED". */
static inline IpIommuAnswer ip_iommu_would(const IpIommuAsked *q)
{
    const IpIommuRegisters *r = q->registers;
    if (!q->units) return ip_iommu_no("NO IOMMU", 0, 0);
    if (q->units > 1) return ip_iommu_no("MORE THAN ONE IOMMU", "UNITS", q->units);
    if (r->stop) return ip_iommu_no(r->stop, "BASE", q->block.base);
    if (r->control & 1) return ip_iommu_no("IOMMU IS ON", "CONTROL", r->control);
    if (r->status_stop) return ip_iommu_no(r->status_stop, "BASE", q->block.base + IpIommuStatus);
    if (r->status & 0x198) return ip_iommu_no("IOMMU STILL RUNS", "STATUS", r->status);
    if (r->exclusion & 1) return ip_iommu_no("IOMMU EXCLUSION RANGE", "EXCLUSION", r->exclusion);
    if (!(q->head >> 27 & 1)) return ip_iommu_no("IOMMU NO FEATURES", "HEAD", q->head);
    if (!ip_iommu_levels(r->features)) return ip_iommu_no("IOMMU LEVELS", "EFR", r->features);
    if (q->ivrs) return ip_iommu_no(ip_look_same(q->ivrs, "NO ACPI TABLE") ? 0 : q->ivrs, 0, 0);
    IpIvrsJudge j;
    uint32_t where;
    j.asked = q;
    j.units = j.listed = 0;
    j.answer = ip_iommu_no(0, 0, 0);
    const char *why = ip_ivrs_walk(q->table, q->len, ip_ivrs_judge, &j, &where);
    if (j.answer.why) return j.answer;
    if (why) return ip_iommu_no(why, "OFFSET", where);
    if (!j.units) return ip_iommu_no("IVRS NO UNIT", 0, 0);
    if (!j.listed && q->port != IP_IOMMU_NO_PORT) return ip_iommu_no("IVRS PORT NOT LISTED", 0, 0);
    return j.answer;
}

/* ---- ACS and ATS ---- */
enum { IpIommuExtendedMost = 64 /**< entries of one list that are followed: a longer one is a circle */ };
typedef struct {
    uint32_t count;    /**< entries of the list */
    uint32_t acs_at, ats_at; /**< where they start, 0 for none */
    uint32_t acs, ats; /**< the dword at +4: capability 15:0, control 31:16 */
    uint32_t cut;      /**< 1: the list does not end */
} IpIommuExtended;
/** @param read gives the dword at an offset of 100h to FFCh of one PCI Express function. */
static inline void ip_iommu_extended(IpPciRead read, void *ctx, IpIommuExtended *x)
{
    static const IpIommuExtended none = {0};
    uint32_t at = 0x100;
    *x = none;
    while (x->count < IpIommuExtendedMost) {
        const uint32_t head = read(ctx, at), id = head & 0xffff;
        if (!head || head == 0xffffffffu) return;
        ++x->count;
        if (at <= 0xff8) {
            if (id == 0x000d && !x->acs_at) { x->acs_at = at; x->acs = read(ctx, at + 4); }
            if (id == 0x000f && !x->ats_at) { x->ats_at = at; x->ats = read(ctx, at + 4); }
        }
        at = head >> 20 & 0xffc;
        if (at < 0x100) return;
    }
    x->cut = 1;
}
#endif
