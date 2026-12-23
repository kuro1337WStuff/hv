/** @file What the processor roster (stock_smp_roster.h) and its callers share:
 * the verdicts and their names, the mapper type and the byte helpers; and the
 * local-APIC entries of the guest's MADT.
 *
 * ACPI 6.6 §5.2.12 (MADT), §5.2.12.2 (Processor Local APIC, type 0). Pure:
 * tables are reached through a caller-supplied mapper, so a host test can feed
 * synthetic tables.
 */
#ifndef HV_STOCK_SMP_MADT_H
#define HV_STOCK_SMP_MADT_H
#include <stdint.h>

#define STOCK_SMP_ACPI_TABLE_MAX UINT32_C(0x10000) /* refuse larger tables by name */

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
