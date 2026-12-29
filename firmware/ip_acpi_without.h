/** @file Take a table out of what an operating system finds of ACPI: IVRS, when the hypervisor has the IOMMU for itself
 * (HV_IP_IOMMU).
 *
 * A system starts from the RSDP, which names two lists of the tables, XSDT and RSDT (p. 175). One that knows ACPI has to
 * use the XSDT if there is one (p. 181), and the RSDT is there for older ones (p. 180). A list has its length at 4, a
 * checksum at 9 over all of it, and its entries from 36 on, of 8 bytes in the XSDT and 4 in the RSDT (pp. 180, 181).
 *
 * The system gets copies of all three, in which neither list has the table. The firmware's own ones stay as they are,
 * for it goes on with them: EDK II puts a table that a driver installs later behind the entries that it has counted
 * itself (AddTableToList() in AcpiTableProtocol.c of edk2-stable202311), so in a list that was made shorter the new one
 * would lie behind the end. Such an installation publishes the firmware's own lists again (UEFI 2.11 p. 899). For that
 * case, and for a search through memory, nothing of the table itself stays either: it becomes a valid one of zeros with
 * the head of the XSDT and the signature OEM0. Those that begin with OEM are the manufacturer's own (p. 177).
 *
 * Not looked at: an RSDP that only the GUID of ACPI 1.0 names (p. 175), whose RSDT may lead to another copy of the
 * table, and what the firmware keeps for itself elsewhere.
 *
 * "p." is a physical page of ACPI 6.6. Pure: tables are reached through the caller's mappers.
 * Host test: lab/tests/ip_acpi_without_test.c. */
#ifndef HV_IP_ACPI_WITHOUT_H
#define HV_IP_ACPI_WITHOUT_H
#include <intrin.h>
#include "ip_acpi.h"
#include "ip_look.h" /* ip_look_same */

/** What the RSDP leads to. */
typedef struct {
    const uint8_t *rsdp, *xsdt, *rsdt;             /**< as the mapper gave them; rsdt NULL: there is none */
    uint32_t rsdp_bytes, xsdt_bytes, rsdt_bytes;
    uint32_t named;                                /**< entries of both lists that lead to a table with the signature */
    uint32_t bytes;                                /**< that ip_acpi_without() needs for the copies */
} IpAcpiLists;
/** Who reads and who changes a table: `at` as for ip_acpi_find(), `change` the same for bytes that will be written, or
 * NULL if they cannot be. */
typedef struct {
    StockSmpAcpiMap at, change;
    void *ctx;
} IpAcpiMemory;

static inline int ip_acpi_is(const uint8_t *t, const char *signature)
{
    return t && t[0] == (uint8_t)signature[0] && t[1] == (uint8_t)signature[1] && t[2] == (uint8_t)signature[2] &&
           t[3] == (uint8_t)signature[3];
}
/** The table of one entry. @param entry bytes of an entry, 8 or 4. */
static inline uint64_t ip_acpi_entry(const uint8_t *list, uint32_t at, uint32_t entry)
{
    return entry == 8 ? stock_smp_le64(list + at) : stock_smp_le32(list + at);
}
static inline void ip_acpi_put(uint8_t *to, uint64_t value, uint32_t bytes)
{
    for (uint32_t i = 0; i < bytes; ++i) to[i] = (uint8_t)(value >> 8 * i);
}
/** Set the checksum at `check` so that these bytes sum to zero. */
static inline void ip_acpi_seal(uint8_t *t, uint32_t bytes, uint32_t check)
{
    uint8_t sum = 0;
    t[check] = 0;
    for (uint32_t i = 0; i < bytes; ++i) sum = (uint8_t)(sum + t[i]);
    t[check] = (uint8_t)(0 - sum);
}
/** Copies begin at multiples of 64. */
static inline uint32_t ip_acpi_round(uint32_t bytes) { return (bytes + 63) & ~63u; }

/** Count the entries of one list that lead to such a table, and ask whether each can be overwritten. One that cannot be
 * read could be such a table, and would stay in the copy. An entry of 0 leads to none. */
static inline const char *ip_acpi_list_ask(const uint8_t *list, uint32_t bytes, uint32_t entry, const IpAcpiMemory *m,
                                           const char *signature, uint32_t *named)
{
    for (uint32_t i = 36; i < bytes; i += entry) {
        const uint64_t pa = ip_acpi_entry(list, i, entry);
        if (!pa) continue;
        const uint8_t *t = m->at(m->ctx, pa, 36);
        if (!t) return "ACPI TABLE NOT READ";
        if (!ip_acpi_is(t, signature)) continue;
        ++*named;
        const uint32_t len = stock_smp_le32(t + 4);
        if (len < 36 || len > STOCK_SMP_ACPI_TABLE_MAX || !m->at(m->ctx, pa, len)) return "ACPI TABLE";
        if (!m->change(m->ctx, pa, len)) return "ACPI TABLE NOT WRITABLE";
    }
    return 0;
}
/** Find the lists and the tables with this signature. Nothing is written but *l.
 * @param rsdp_pa   physical address of the RSDP, of revision 2 or later.
 * @param signature 4 characters.
 * @param l         `named` counts also with a name of the last three kinds: those up to the refusal.
 * @return NULL, also if there is no such table; "NO RSDP" and "NO XSDT" of ip_acpi_find(); "ACPI RSDT": the RSDP names
 *         one, and it cannot be read or is damaged, so nobody could say what an older system finds there; "ACPI TABLE
 *         NOT READ": a list names a table that the mapper refuses, so nobody could say what it is; "ACPI TABLE": a table
 *         with the signature has a length that is none, or cannot be read whole; "ACPI TABLE NOT WRITABLE". Its checksum
 *         is not judged. */
static inline const char *ip_acpi_lists(uint64_t rsdp_pa, const IpAcpiMemory *m, const char *signature, IpAcpiLists *l)
{
    const uint8_t *found = 0;
    uint32_t len = 0;
    l->named = l->bytes = l->rsdt_bytes = 0;
    l->rsdt = 0;
    /* For its checks of the RSDP and the XSDT. Every other answer comes behind both of them. */
    const char *why = ip_acpi_find(rsdp_pa, m->at, m->ctx, signature, &found, &len);
    if (why && (ip_look_same(why, "NO RSDP") || ip_look_same(why, "NO XSDT"))) return why;
    l->rsdp = m->at(m->ctx, rsdp_pa, 36);
    l->rsdp_bytes = stock_smp_le32(l->rsdp + 20);
    const uint64_t xsdt_pa = stock_smp_le64(l->rsdp + 24), rsdt_pa = stock_smp_le32(l->rsdp + 16); /* p. 175 */
    l->xsdt = m->at(m->ctx, xsdt_pa, 36);
    l->xsdt_bytes = stock_smp_le32(l->xsdt + 4);
    if (rsdt_pa) {
        l->rsdt = m->at(m->ctx, rsdt_pa, 36);
        if (!ip_acpi_is(l->rsdt, "RSDT")) return "ACPI RSDT";
        l->rsdt_bytes = stock_smp_le32(l->rsdt + 4);
        if (l->rsdt_bytes < 36 || l->rsdt_bytes > STOCK_SMP_ACPI_TABLE_MAX || ((l->rsdt_bytes - 36) & 3)) return "ACPI RSDT";
        if (!m->at(m->ctx, rsdt_pa, l->rsdt_bytes) || !stock_smp_sum_ok(l->rsdt, l->rsdt_bytes)) return "ACPI RSDT";
    }
    l->bytes = ip_acpi_round(l->rsdp_bytes) + ip_acpi_round(l->xsdt_bytes) + ip_acpi_round(l->rsdt_bytes);
    why = ip_acpi_list_ask(l->xsdt, l->xsdt_bytes, 8, m, signature, &l->named);
    return why ? why : ip_acpi_list_ask(l->rsdt, l->rsdt_bytes, 4, m, signature, &l->named);
}

/** Copy one list, all entries but those that lead to such a table. */
static inline void ip_acpi_list_without(uint8_t *to, const uint8_t *list, uint32_t bytes, uint32_t entry,
                                        const IpAcpiMemory *m, const char *signature)
{
    uint32_t end = 36;
    __movsb(to, list, 36); /* no memcpy in the images */
    for (uint32_t i = 36; i < bytes; i += entry) {
        if (ip_acpi_is(m->at(m->ctx, ip_acpi_entry(list, i, entry), 36), signature)) continue;
        __movsb(to + end, list + i, entry);
        end += entry;
    }
    ip_acpi_put(to + 4, end, 4);
    ip_acpi_seal(to, end, 9);
}
/** Overwrite the tables of one list. @param head the 36 bytes of the XSDT, whose names the table gets (p. 176). */
static inline void ip_acpi_list_wipe(const uint8_t *list, uint32_t bytes, uint32_t entry, const IpAcpiMemory *m,
                                     const char *signature, const uint8_t *head)
{
    for (uint32_t i = 36; i < bytes; i += entry) {
        const uint64_t pa = ip_acpi_entry(list, i, entry);
        const uint8_t *t = m->at(m->ctx, pa, 36);
        if (!ip_acpi_is(t, signature)) continue;
        const uint32_t len = stock_smp_le32(t + 4);
        uint8_t *own = (uint8_t *)m->change(m->ctx, pa, len);
        __stosb(own, 0, len);
        __movsb(own + 10, head + 10, 26);
        own[0] = 'O'; own[1] = 'E'; own[2] = 'M'; own[3] = '0';
        ip_acpi_put(own + 4, len, 4);
        own[8] = 1;
        ip_acpi_seal(own, len, 9);
    }
}
/** Write the copies without the table, then overwrite the table. Behind ip_acpi_lists() without a name, and with
 * nothing changed since.
 * @param to    l->bytes bytes of memory. It has to lie below 4 GiB, for the RSDP has 32 bits for the RSDT (p. 175).
 * @param to_pa its physical address, a multiple of 64. The RSDP of the copies is there. */
static inline void ip_acpi_without(const IpAcpiLists *l, const IpAcpiMemory *m, const char *signature, uint8_t *to,
                                   uint64_t to_pa)
{
    const uint32_t xsdt = ip_acpi_round(l->rsdp_bytes), rsdt = xsdt + ip_acpi_round(l->xsdt_bytes);
    __stosb(to, 0, l->bytes);
    ip_acpi_list_without(to + xsdt, l->xsdt, l->xsdt_bytes, 8, m, signature);
    if (l->rsdt) ip_acpi_list_without(to + rsdt, l->rsdt, l->rsdt_bytes, 4, m, signature);
    __movsb(to, l->rsdp, l->rsdp_bytes);
    ip_acpi_put(to + 16, l->rsdt ? to_pa + rsdt : 0, 4);
    ip_acpi_put(to + 24, to_pa + xsdt, 8);
    ip_acpi_seal(to, 20, 8);              /* of the first 20 bytes, */
    ip_acpi_seal(to, l->rsdp_bytes, 32);  /* and of all of it (p. 175) */
    ip_acpi_list_wipe(l->xsdt, l->xsdt_bytes, 8, m, signature, l->xsdt);
    ip_acpi_list_wipe(l->rsdt, l->rsdt_bytes, 4, m, signature, l->xsdt); /* what is left: a table of its own there */
}
#endif
