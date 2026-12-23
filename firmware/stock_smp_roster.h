/** @file Two-pass processor roster from the machine's ACPI MADT: no processor
 * count is a constant.
 *
 * Pass 1 (stock_smp_roster_count) counts, the caller allocates storage for
 * that many ids, pass 2 (stock_smp_roster_fill) fills it. Both passes walk
 * RSDP -> XSDT -> MADT with stock_smp_roster_find(), so the table, which is
 * firmware memory, is checked again when it is read again. Pass 2 refuses a
 * count or a local APIC address other than pass 1 saw. The ids and their
 * order are those of pass 2.
 *
 * The one limit is the width of the xAPIC destination: ids 0..254 are
 * addressable and FFh is the broadcast (AMD APM vol. 2, 24593 Rev. 3.46,
 * §16.6.1, p. 1139). A larger id needs a type 9 entry (ACPI 6.6 §5.2.12.12,
 * p. 213; the APIC ID field of type 0 is one byte, Table 5.22, p. 207) and is
 * counted as unaddressable.
 *
 * The bring-up (stock_smp.h) decides with it which processors it tries to
 * start: from the tables the outer firmware published on this boot, never from
 * a configured count. Verdicts, names, mapper type and byte helpers are those
 * of stock_smp_madt.h. Pure: tables are reached through the caller's mapper.
 */
#ifndef HV_STOCK_SMP_ROSTER_H
#define HV_STOCK_SMP_ROSTER_H
#include <stdint.h>
#include "stock_smp_madt.h"

/** What pass 1 finds. count + unaddressable + disabled = processor entries. */
typedef struct {
    uint32_t count;          /* enabled, id <= 254: what pass 2 stores */
    uint32_t unaddressable;  /* enabled with an id > 254 */
    uint32_t disabled;       /* entries with Enabled = 0 */
    uint64_t lapic_address;  /* MADT Local Interrupt Controller Address, or the type-5 override */
} StockSmpCensus;

/** Walk RSDP -> XSDT to the first table with signature "APIC" and map it
 * whole.
 *
 * ACPI 6.6, physical pages: RSDP §5.2.5.3 Table 5.3 (pp. 175-176: signature,
 * checksum over bytes 0-19; Revision, "Larger revision numbers are backward
 * compatible to lower revision numbers", so every revision from 2 up is
 * taken; Length, XSDT address and extended checksum are valid from revision
 * 2); table header §5.2.6 (p. 176); XSDT §5.2.8 Table 5.8 (p. 181: Length is
 * that of the entire table, which sums to zero; 64-bit entries from offset
 * 36); MADT §5.2.12 Table 5.19 (pp. 204-205: Length is that of the entire
 * MADT, which sums to zero; interrupt controller structures from offset 44).
 * The XSDT and MADT lengths are used as the text says. A revision 0 RSDP
 * (ACPI 1.0, no XSDT) is refused; STOCK_SMP_ACPI_TABLE_MAX is a limit of
 * ours; an XSDT entry the mapper refuses is passed over.
 *
 * @param rsdp_pa  physical address of the RSDP.
 * @param madt, len  written on StockMadtOk only: the mapped table and its
 *                   length, 44..STOCK_SMP_ACPI_TABLE_MAX. Its checksum and
 *                   entries are not checked here. */
static inline StockMadtVerdict stock_smp_roster_find(uint64_t rsdp_pa, StockSmpAcpiMap map, void *ctx,
                                                     const uint8_t **madt, uint32_t *len)
{
    const uint8_t *p = map(ctx, rsdp_pa, 36);
    /* The extended checksum differs from the text: it "is a checksum of the
     * entire table" and Length is "the length of the table" (Table 5.3), but
     * 36 bytes are summed whatever Length says. For Length 36 both agree. A
     * valid longer RSDP is refused and damage beyond byte 35 is not noticed.
     * lab/tests/stock_smp_madt_test.c pins both. */
    if (!p || p[0] != 'R' || p[1] != 'S' || p[2] != 'D' || p[3] != ' ' || p[4] != 'P' || p[5] != 'T' ||
        p[6] != 'R' || p[7] != ' ' || !stock_smp_sum_ok(p, 20) || p[15] < 2 ||
        stock_smp_le32(p + 20) < 36 || !stock_smp_sum_ok(p, 36)) return StockMadtNoRsdp;
    const uint64_t xsdt_pa = stock_smp_le64(p + 24);
    const uint8_t *x = map(ctx, xsdt_pa, 36);
    if (!x || x[0] != 'X' || x[1] != 'S' || x[2] != 'D' || x[3] != 'T') return StockMadtNoXsdt;
    const uint32_t xlen = stock_smp_le32(x + 4);
    if (xlen < 36 || xlen > STOCK_SMP_ACPI_TABLE_MAX || ((xlen - 36) & 7u)) return StockMadtNoXsdt;
    x = map(ctx, xsdt_pa, xlen);
    if (!x || !stock_smp_sum_ok(x, xlen)) return StockMadtNoXsdt;
    for (uint32_t off = 36; off < xlen; off += 8) {
        const uint64_t pa = stock_smp_le64(x + off);
        const uint8_t *h = map(ctx, pa, 36);
        if (!h || h[0] != 'A' || h[1] != 'P' || h[2] != 'I' || h[3] != 'C') continue;
        const uint32_t mlen = stock_smp_le32(h + 4);
        if (mlen < 44 || mlen > STOCK_SMP_ACPI_TABLE_MAX) return StockMadtHeader;
        h = map(ctx, pa, mlen);
        if (!h) return StockMadtHeader;
        *madt = h;
        *len = mlen;
        return StockMadtOk;
    }
    return StockMadtAbsent;
}

/** One pass over a complete MADT image (`len` readable bytes at `madt`).
 * Unknown entry types are skipped by their length. Every enabled addressable
 * id is checked for a duplicate (a set of 256 bits, the width of the id),
 * stored or not. The first `room` ids are written to `ids`, in table order;
 * `ids` may be NULL when `room` is 0. On any verdict but StockMadtOk *out is
 * zeroed.
 * A Local APIC Address Override (type 5, 12 bytes, 64-bit address at +4)
 * replaces the header's 32-bit address wherever it stands in the table: "If
 * defined, OSPM must use the address specified in this structure ... Only one
 * Local APIC Address Override Structure may be defined" (ACPI 6.6 §5.2.12.8).
 * A second one, or one of another length, is StockMadtEntry. */
static inline StockMadtVerdict stock_smp_roster_scan(const uint8_t *madt, uint32_t len, uint32_t *ids,
                                                     uint32_t room, StockSmpCensus *out)
{
    static const StockSmpCensus zero = {0};
    StockSmpCensus c = zero;
    uint32_t seen[8] = {0};
    *out = zero;
    if (!madt || len < 44 || madt[0] != 'A' || madt[1] != 'P' || madt[2] != 'I' || madt[3] != 'C' ||
        stock_smp_le32(madt + 4) != len) return StockMadtHeader;
    if (!stock_smp_sum_ok(madt, len)) return StockMadtChecksum;
    c.lapic_address = stock_smp_le32(madt + 36);
    int overridden = 0;
    for (uint32_t off = 44; off < len;) {
        const uint32_t type = madt[off], n = off + 1 < len ? madt[off + 1] : 0;
        if (n < 2 || n > len - off) return StockMadtEntry;
        uint32_t id = 0, flags = 0;
        int cpu = 0;
        if (type == 0) {
            if (n != 8) return StockMadtEntry;
            id = madt[off + 3]; flags = stock_smp_le32(madt + off + 4); cpu = 1;
        } else if (type == 5) { /* one override at most (ACPI 6.6 §5.2.12.8, p. 210) */
            if (n != 12 || overridden) return StockMadtEntry;
            c.lapic_address = stock_smp_le64(madt + off + 4); overridden = 1;
        } else if (type == 9) {
            if (n != 16) return StockMadtEntry;
            id = stock_smp_le32(madt + off + 4); flags = stock_smp_le32(madt + off + 8); cpu = 1;
        }
        off += n;
        if (!cpu) continue;
        if (!(flags & 1u)) { ++c.disabled; continue; }
        if (id > 254) { ++c.unaddressable; continue; }
        if (seen[id >> 5] >> (id & 31) & 1u) return StockMadtDuplicate;
        seen[id >> 5] |= UINT32_C(1) << (id & 31);
        if (c.count < room) ids[c.count] = id;
        ++c.count;
    }
    if (!c.count) return StockMadtEmpty;
    *out = c;
    return StockMadtOk;
}

/** Pass 1: walk to the MADT and count. No storage is needed.
 * @return StockMadtOk with *out filled; any other verdict leaves it zeroed. */
static inline StockMadtVerdict stock_smp_roster_count(uint64_t rsdp_pa, StockSmpAcpiMap map, void *ctx,
                                                      StockSmpCensus *out)
{
    static const StockSmpCensus zero = {0};
    const uint8_t *madt = 0;
    uint32_t len = 0;
    *out = zero;
    const StockMadtVerdict v = stock_smp_roster_find(rsdp_pa, map, ctx, &madt, &len);
    return v == StockMadtOk ? stock_smp_roster_scan(madt, len, 0, 0, out) : v;
}

/** Pass 2: walk again and fill the storage the caller sized from pass 1.
 * @param counted  what pass 1 returned.
 * @param ids      room for `room` ids.
 * @return NULL on success, `counted->count` ids written in table order.
 *         Otherwise the name of the refusal and all `room` words of `ids` are
 *         zero: the verdict name of tables that no longer parse,
 *         "MADT CHANGED" for another count or local APIC address, "MADT ROOM"
 *         for storage smaller than the count. */
static inline const char *stock_smp_roster_fill(uint64_t rsdp_pa, StockSmpAcpiMap map, void *ctx,
                                                const StockSmpCensus *counted, uint32_t *ids, uint32_t room)
{
    StockSmpCensus c = {0};
    const uint8_t *madt = 0;
    uint32_t len = 0;
    StockMadtVerdict v = stock_smp_roster_find(rsdp_pa, map, ctx, &madt, &len);
    if (v == StockMadtOk) v = stock_smp_roster_scan(madt, len, ids, room, &c);
    const char *refusal = v != StockMadtOk ? stock_smp_madt_name(v) :
                          c.count != counted->count || c.lapic_address != counted->lapic_address ? "MADT CHANGED" :
                          c.count > room ? "MADT ROOM" : 0;
    /* freestanding image: no memset call */
    if (refusal) for (uint32_t i = 0; i < room; ++i) ((volatile uint32_t *)ids)[i] = 0;
    return refusal;
}
#endif
