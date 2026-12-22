/** @file Processor roster from the machine's ACPI MADT, and the local-APIC
 * entries of the guest's MADT.
 *
 * ACPI 6.6 §5.2.5.3 (RSDP), §5.2.8 (XSDT), §5.2.12 (MADT), §5.2.12.2
 * (Processor Local APIC, type 0), §5.2.12.8 (Local APIC Address Override,
 * type 5), §5.2.12.12 (Processor Local x2APIC, type 9). The roster decides
 * which logical processors the hypervisor (L1
 * in the code's naming) tries to start; it is parsed from the tables the
 * outer firmware published on this boot, never from a configured count.
 * Pure: tables are reached through a caller-supplied mapper, so a host
 * test can feed synthetic tables.
 */
#ifndef HV_STOCK_SMP_MADT_H
#define HV_STOCK_SMP_MADT_H
#include <stdint.h>

#define STOCK_SMP_MAX_CPUS 8u
#define STOCK_SMP_ACPI_TABLE_MAX UINT32_C(0x10000) /* refuse larger tables by name */

/** Enabled logical processors in MADT order. `ids` are xAPIC ids usable in
 * the 8-bit ICR destination field (0..254). */
typedef struct {
    uint32_t count;
    uint32_t ids[STOCK_SMP_MAX_CPUS];
    uint32_t overflow;       /* enabled, addressable, but beyond STOCK_SMP_MAX_CPUS */
    uint32_t unaddressable;  /* enabled with an id > 254 (needs x2APIC destinations) */
    uint32_t disabled;       /* entries with Enabled = 0 */
    uint64_t lapic_address;  /* MADT Local Interrupt Controller Address, or the type-5 override when present */
} StockSmpRoster;

typedef enum {
    StockMadtOk = 0,
    StockMadtNoRsdp,     /* mapper refused, bad signature, checksum or revision < 2 */
    StockMadtNoXsdt,     /* XSDT unreachable, malformed or bad checksum */
    StockMadtAbsent,     /* no table with signature "APIC" in the XSDT */
    StockMadtHeader,     /* MADT shorter than 44 bytes, too large or unmappable */
    StockMadtChecksum,
    StockMadtEntry,      /* entry length 0/1, or running past the table */
    StockMadtDuplicate,  /* the same APIC id enabled twice */
    StockMadtEmpty,      /* no enabled processor */
    StockMadtVerdictCount
} StockMadtVerdict;

static inline const char *stock_smp_madt_name(StockMadtVerdict v)
{
    static const char *const names[StockMadtVerdictCount] = {
        "OK", "NO RSDP", "NO XSDT", "NO MADT", "MADT HEADER", "MADT CHECKSUM",
        "MADT ENTRY", "MADT DUPLICATE ID", "MADT EMPTY"
    };
    return (unsigned)v < StockMadtVerdictCount ? names[v] : "UNKNOWN";
}

/** Map `len` bytes of ACPI memory at physical address `pa` for reading.
 * Return NULL to refuse (the walk then stops with a named verdict). */
typedef const uint8_t *(*StockSmpAcpiMap)(void *ctx, uint64_t pa, uint32_t len);

static inline uint32_t stock_smp_le32(const uint8_t *p)
{ return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint64_t stock_smp_le64(const uint8_t *p)
{ return (uint64_t)stock_smp_le32(p) | (uint64_t)stock_smp_le32(p + 4) << 32; }
static inline int stock_smp_sum_ok(const uint8_t *p, uint32_t len)
{ uint8_t s = 0; for (uint32_t i = 0; i < len; ++i) s = (uint8_t)(s + p[i]); return s == 0; }

/** Parse one complete MADT image (`len` readable bytes at `madt`).
 * A Local APIC Address Override (type 5, 12 bytes, 64-bit address at +4)
 * replaces the header's 32-bit address wherever it stands in the table:
 * "If defined, OSPM must use the address specified in this structure ...
 * Only one Local APIC Address Override Structure may be defined" (ACPI 6.6
 * §5.2.12.8). A second one, or one of another length, is StockMadtEntry.
 * @return StockMadtOk with *out filled; any other verdict leaves *out
 *         zeroed. Unknown entry types are skipped by their length.
 * Used by the +smp bring-up (stock_smp.h) only; it is removed, with the walk
 * below and STOCK_SMP_MAX_CPUS, when that caller moves to the two-pass form
 * that replaces them (stock_smp_roster.h). It looks for a duplicate among the
 * ids it has stored only. */
static inline StockMadtVerdict stock_smp_madt_parse(const uint8_t *madt, uint32_t len, StockSmpRoster *out)
{
    static const StockSmpRoster zero = {0};
    StockSmpRoster r = zero;
    *out = zero;
    if (!madt || len < 44 || madt[0] != 'A' || madt[1] != 'P' || madt[2] != 'I' || madt[3] != 'C' ||
        stock_smp_le32(madt + 4) != len) return StockMadtHeader;
    if (!stock_smp_sum_ok(madt, len)) return StockMadtChecksum;
    r.lapic_address = stock_smp_le32(madt + 36);
    int overridden = 0;
    for (uint32_t off = 44; off < len;) {
        uint32_t type = madt[off], n = off + 1 < len ? madt[off + 1] : 0;
        if (n < 2 || n > len - off) return StockMadtEntry;
        uint32_t id = 0, flags = 0; int is_processor = 0;
        if (type == 0) {
            if (n != 8) return StockMadtEntry;
            id = madt[off + 3]; flags = stock_smp_le32(madt + off + 4); is_processor = 1;
        } else if (type == 5) {
            if (n != 12 || overridden) return StockMadtEntry;
            r.lapic_address = stock_smp_le64(madt + off + 4); overridden = 1;
        } else if (type == 9) {
            if (n != 16) return StockMadtEntry;
            id = stock_smp_le32(madt + off + 4); flags = stock_smp_le32(madt + off + 8); is_processor = 1;
        }
        off += n;
        if (!is_processor) continue;
        if (!(flags & 1u)) { ++r.disabled; continue; }
        if (id > 254) { ++r.unaddressable; continue; }
        for (uint32_t i = 0; i < r.count; ++i) if (r.ids[i] == id) return StockMadtDuplicate;
        if (r.count == STOCK_SMP_MAX_CPUS) { ++r.overflow; continue; }
        r.ids[r.count++] = id;
    }
    if (!r.count) return StockMadtEmpty;
    *out = r;
    return StockMadtOk;
}

/** Walk RSDP -> XSDT -> MADT and parse it.
 * @param rsdp_pa  physical address of the ACPI 2.0+ RSDP (from the UEFI
 *                 configuration table).
 * @param map      reader for ACPI memory; every pointer comes from it.
 */
static inline StockMadtVerdict stock_smp_roster(uint64_t rsdp_pa, StockSmpAcpiMap map, void *ctx,
                                                StockSmpRoster *out)
{
    static const StockSmpRoster zero = {0};
    *out = zero;
    const uint8_t *p = map(ctx, rsdp_pa, 36);
    if (!p || p[0] != 'R' || p[1] != 'S' || p[2] != 'D' || p[3] != ' ' || p[4] != 'P' || p[5] != 'T' ||
        p[6] != 'R' || p[7] != ' ' || !stock_smp_sum_ok(p, 20) || p[15] < 2 ||
        stock_smp_le32(p + 20) < 36 || !stock_smp_sum_ok(p, 36)) return StockMadtNoRsdp;
    uint64_t xsdt_pa = stock_smp_le64(p + 24);
    const uint8_t *x = map(ctx, xsdt_pa, 36);
    if (!x || x[0] != 'X' || x[1] != 'S' || x[2] != 'D' || x[3] != 'T') return StockMadtNoXsdt;
    uint32_t xlen = stock_smp_le32(x + 4);
    if (xlen < 36 || xlen > STOCK_SMP_ACPI_TABLE_MAX || ((xlen - 36) & 7u)) return StockMadtNoXsdt;
    x = map(ctx, xsdt_pa, xlen);
    if (!x || !stock_smp_sum_ok(x, xlen)) return StockMadtNoXsdt;
    for (uint32_t off = 36; off < xlen; off += 8) {
        uint64_t pa = stock_smp_le64(x + off);
        const uint8_t *h = map(ctx, pa, 36);
        if (!h || h[0] != 'A' || h[1] != 'P' || h[2] != 'I' || h[3] != 'C') continue;
        uint32_t mlen = stock_smp_le32(h + 4);
        if (mlen < 44 || mlen > STOCK_SMP_ACPI_TABLE_MAX) return StockMadtHeader;
        h = map(ctx, pa, mlen);
        return h ? stock_smp_madt_parse(h, mlen, out) : StockMadtHeader;
    }
    return StockMadtAbsent;
}

/** Bytes of `count` guest Processor Local APIC entries (type 0, 8 each). */
static inline uint32_t stock_smp_madt_lapic_bytes(unsigned count) { return 8u * count; }

/** Emit the guest MADT's processor entries: vCPU n has ACPI processor UID n
 * and xAPIC id n, Enabled. The caller owns table header, length and
 * checksum. @return bytes written, or 0 (nothing written) when count is 0,
 * above 255, or does not fit in `room` bytes. */
static inline uint32_t stock_smp_madt_emit_lapics(uint8_t *p, uint32_t room, unsigned count)
{
    if (!p || !count || count > 255 || stock_smp_madt_lapic_bytes(count) > room) return 0;
    for (unsigned n = 0; n < count; ++n, p += 8) {
        p[0] = 0; p[1] = 8; p[2] = (uint8_t)n; p[3] = (uint8_t)n;
        p[4] = 1; p[5] = p[6] = p[7] = 0;
    }
    return stock_smp_madt_lapic_bytes(count);
}
#endif
