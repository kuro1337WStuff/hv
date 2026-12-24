/** @file What the in-place hypervisor reads from the machine's ACPI tables before it
 * enters: a table by its signature, the processors of the machine, and how it is reset.
 *
 * Page numbers are physical pages of ACPI 6.6: RSDP pp. 175-176, table header p. 176,
 * XSDT p. 181, MADT pp. 204-207, Multiprocessor Wakeup Structure pp. 221-222.
 *
 * Pure: tables are reached through the caller's mapper. NULL is success, everything
 * else the name of the refusal. Host test: lab/tests/ip_acpi_test.c. */
#ifndef HV_IP_ACPI_H
#define HV_IP_ACPI_H
#include <stdint.h>
#include "stock_smp_roster.h" /* StockSmpAcpiMap, stock_smp_roster_scan, byte helpers */

/** May these bytes be read as a table? All of them have to lie in ranges that the firmware's
 * memory map describes, for only those are sure to be mapped (UEFI 2.11 p. 112), and of a type
 * that can hold a table: 0 reserved, 3 to 6 boot and runtime services, 9 and 10 ACPI (p. 239).
 * Not free memory, what a loader has put there, unusable memory or a device's registers.
 * @param map    descriptors `stride` bytes apart: type at 0, start at 8, pages at 24 (p. 241).
 * @return 1 or 0. */
static inline int ip_acpi_readable(const uint8_t *map, uint64_t bytes, uint64_t stride, uint64_t pa, uint64_t len)
{
    if (!map || stride < 40 || !pa || !len || pa >> 47 || len > (UINT64_C(1) << 47) - pa) return 0;
    for (const uint64_t end = pa + len; pa < end;) {
        uint64_t next = 0;
        for (uint64_t i = 0; i + stride <= bytes; i += stride) {
            const uint32_t type = stock_smp_le32(map + i);
            const uint64_t start = stock_smp_le64(map + i + 8), pages = stock_smp_le64(map + i + 24);
            if (pa < start || (pa - start) >> 12 >= pages) continue;
            if (type > 10 || !(0x679u >> type & 1)) return 0;
            next = start + (pages << 12);
            break;
        }
        if (next <= pa) return 0;
        pa = next;
    }
    return 1;
}

/** Find the first table with this signature and check all of it.
 * The RSDP's extended checksum covers "the entire table", so it is taken over its
 * Length field (p. 175). An XSDT entry that the mapper refuses is passed over.
 * @param rsdp_pa   physical address of the RSDP, of revision 2 or later.
 * @param signature 4 characters.
 * @param table,len written on success only.
 * @return NULL; "NO RSDP"; "NO XSDT"; "NO ACPI TABLE"; "ACPI TABLE": its length is not
 *         36 to STOCK_SMP_ACPI_TABLE_MAX, it cannot be mapped, or it does not sum to
 *         zero. */
static inline const char *ip_acpi_find(uint64_t rsdp_pa, StockSmpAcpiMap map, void *ctx, const char *signature,
                                       const uint8_t **table, uint32_t *len)
{
    static const char rsdp[8] = {'R', 'S', 'D', ' ', 'P', 'T', 'R', ' '};
    const uint8_t *p = map(ctx, rsdp_pa, 36);
    if (!p) return "NO RSDP";
    for (unsigned i = 0; i < 8; ++i) if (p[i] != (uint8_t)rsdp[i]) return "NO RSDP";
    const uint32_t bytes = stock_smp_le32(p + 20);
    if (!stock_smp_sum_ok(p, 20) || p[15] < 2 || bytes < 36 || bytes > STOCK_SMP_ACPI_TABLE_MAX) return "NO RSDP";
    p = map(ctx, rsdp_pa, bytes);
    if (!p || !stock_smp_sum_ok(p, bytes)) return "NO RSDP";
    const uint64_t xsdt_pa = stock_smp_le64(p + 24);
    const uint8_t *x = map(ctx, xsdt_pa, 36);
    if (!x || x[0] != 'X' || x[1] != 'S' || x[2] != 'D' || x[3] != 'T') return "NO XSDT";
    const uint32_t xlen = stock_smp_le32(x + 4);
    if (xlen < 36 || xlen > STOCK_SMP_ACPI_TABLE_MAX || ((xlen - 36) & 7u)) return "NO XSDT";
    x = map(ctx, xsdt_pa, xlen);
    if (!x || !stock_smp_sum_ok(x, xlen)) return "NO XSDT";
    for (uint32_t off = 36; off < xlen; off += 8) {
        const uint64_t pa = stock_smp_le64(x + off);
        const uint8_t *t = map(ctx, pa, 36);
        if (!t || t[0] != (uint8_t)signature[0] || t[1] != (uint8_t)signature[1] ||
            t[2] != (uint8_t)signature[2] || t[3] != (uint8_t)signature[3]) continue;
        const uint32_t tlen = stock_smp_le32(t + 4);
        if (tlen < 36 || tlen > STOCK_SMP_ACPI_TABLE_MAX) return "ACPI TABLE";
        t = map(ctx, pa, tlen);
        if (!t || !stock_smp_sum_ok(t, tlen)) return "ACPI TABLE";
        *table = t;
        *len = tlen;
        return 0;
    }
    return "NO ACPI TABLE";
}

/** The processors that the hypervisor has to take along, by their APIC IDs. The operating
 * system would start one that is missing here outside the hypervisor, so none is left out
 * without a name. Called twice: for the count, then with room for all of them.
 * @param madt   from ip_acpi_find(..., "APIC", ...).
 * @param ids    receives the first `room` IDs in the order of the table; NULL when `room`
 *               is 0. That the boot processor comes first is a guideline (p. 206), and
 *               nothing here relies on it.
 * @param census always written; zero when the table is refused. `disabled` entries do not
 *               refuse and are not among the IDs. The system may enable one later (Online
 *               Capable, p. 207): whoever sees a message to an unknown ID judges it.
 * @return NULL; the name of stock_smp_madt_name() for a damaged table; "PROCESSOR
 *         MAILBOX": a wakeup structure (type 10h), through which a processor is started
 *         without a message that could be trapped; "PROCESSOR ID": an enabled one with an
 *         ID above 254, which no message in xAPIC mode can name. */
static inline const char *ip_acpi_processors(const uint8_t *madt, uint32_t len, uint32_t *ids, uint32_t room,
                                             StockSmpCensus *census)
{
    const StockMadtVerdict v = stock_smp_roster_scan(madt, len, ids, room, census);
    if (v != StockMadtOk) return stock_smp_madt_name(v);
    /* The scan has checked that every entry has a length and lies in the table. */
    for (uint32_t off = 44; off < len; off += madt[off + 1])
        if (madt[off] == 0x10) return "PROCESSOR MAILBOX";
    return census->unaddressable ? "PROCESSOR ID" : 0;
}

/** Can the guest start a processor later that ip_acpi_processors() has not named? Asked
 * before the guest may write the xAPIC page itself, where nobody sees its STARTUP.
 *
 * An entry with Enabled = 0 is one that can be enabled later if Online Capable, bit 1 of its
 * flags, is set (p. 207). Before ACPI 6.3 that bit is reserved, so a 0 says nothing (6.2
 * Errata B, p. 201; 6.3, p. 207). The revision of the MADT alone does not tell: it is 5 in
 * both (6.2 Errata B, p. 198; 6.3, p. 204). The FADT has the version of the specification,
 * major at 8 (p. 182) and minor in bits 3:0 at 131 (p. 188).
 *
 * Not covered: a kernel that starts such an ID against its tables, and a firmware that counts
 * more processors than the MADT lists: without an entry with Enabled = 0 the answer is no.
 * @param madt    one that ip_acpi_processors() has accepted.
 * @param fadt    from ip_acpi_find(..., "FACP", ...).
 * @param known   processors that the hypervisor takes along.
 * @param present processors that the firmware counts, enabled or not; 0 if it does not say.
 * @return NULL: no. Else the reason: "ONLINE CAPABLE"; "TABLES BEFORE ACPI 6.3"; "PROCESSOR
 *         COUNT": the firmware counts more than `known`, or does not say. */
static inline const char *ip_acpi_later(const uint8_t *madt, uint32_t len, const uint8_t *fadt, uint32_t fadt_len,
                                        uint32_t known, uint32_t present)
{
    uint32_t disabled = 0, capable = 0;
    for (uint32_t off = 44; off < len; off += madt[off + 1]) {
        if (madt[off] != 0 && madt[off] != 9) continue;
        const uint32_t flags = stock_smp_le32(madt + off + (madt[off] ? 8 : 4));
        if (flags & 1) continue;
        disabled = 1;
        capable |= flags >> 1 & 1;
    }
    if (!disabled) return 0;
    if (capable) return "ONLINE CAPABLE";
    if (madt[8] < 5 || fadt_len < 132 || (fadt[8] << 8 | (fadt[131] & 15)) < 0x603) return "TABLES BEFORE ACPI 6.3";
    return !present || present > known ? "PROCESSOR COUNT" : 0;
}

/** The port whose write resets the machine: RESET_REG, a Generic Address Structure at
 * 116, and RESET_VALUE at 128 (p. 187), valid with bit 10 of the flags at 112 (p. 192).
 * It is one byte wide (p. 157). A register in memory or in PCI configuration space is
 * not used: the hypervisor maps its own memory only.
 * @param fadt  from ip_acpi_find(..., "FACP", ...).
 * @param value the byte to write; written with a port only.
 * @return the port, or 0 for none. */
static inline uint16_t ip_acpi_reset_port(const uint8_t *fadt, uint32_t len, uint8_t *value)
{
    if (len < 129 || !(stock_smp_le32(fadt + 112) >> 10 & 1) || fadt[116] != 1 || fadt[117] != 8 || fadt[118]) return 0;
    const uint64_t port = stock_smp_le64(fadt + 120);
    if (port > 0xffff) return 0;
    *value = fadt[128];
    return (uint16_t)port;
}
#endif
