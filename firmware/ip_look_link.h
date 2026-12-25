/** @file What the look program (ip_look.c) reads to say whether a network port could belong to the
 * hypervisor, beside the port itself (ip_look_net.h): the IOMMU's capability block, the base of
 * configuration space in memory, what the FADT and the FACS say about sleep, and the list of the
 * ACPI tables that are hashed. It decides nothing and writes nothing.
 *
 * Sources, all physical pages: "IOMMU p." is 48882 Rev. 3.11; "ACPI p." is ACPI 6.6; "PPR p." is
 * 57896 Rev. 3.00, for Family 1Ah Model 44h B0 only. The APM (24593 Rev. 3.46) does not list
 * C001_0058h, so on another model its meaning is assumed.
 *
 * Pure. Host test: lab/tests/ip_look_link_test.c. */
#ifndef HV_IP_LOOK_LINK_H
#define HV_IP_LOOK_LINK_H
#include <stdint.h>
#include "ip_acpi.h"        /* ip_acpi_find */
#include "ip_log_pci.h"     /* IpPciRead */
#include "ip_look.h"        /* IpLookLine */
#include "stock_smp_madt.h" /* byte helpers, StockSmpAcpiMap */

enum {
    IpLinkTables = 96,         /**< ACPI tables that the list holds */
    IpLinkHashMost = 0x400000  /**< bytes of an ACPI table that are hashed; a limit of ours */
};

/* ---- IOMMU ---- */
typedef struct {
    uint8_t capability; /**< where the block starts */
    uint8_t enabled;    /**< offset 04h bit 0: the registers answer at `base` (IOMMU p. 207) */
    uint64_t base;      /**< of the registers, bits 63:14 (IOMMU pp. 207, 208) */
} IpLinkIommu;
/** The IOMMU capability blocks of a function: ID 0Fh and type 011b (IOMMU p. 206). A function may hold
 * several, each one an IOMMU (IOMMU p. 205), and other blocks with that ID, so the whole list is walked,
 * each place once: a list that leads back ends there.
 * @param at a function with the header of a device: bus << 16 | device << 11 | function << 8.
 * @param u  receives the first `room` of them.
 * @return how many there are, also those that found no room. */
static inline uint32_t ip_link_iommus(IpPciRead read, void *ctx, uint32_t at, IpLinkIommu *u, uint32_t room)
{
    uint64_t seen = 0; /* a bit for each dword of the 256 bytes */
    uint32_t count = 0;
    if (!(read(ctx, at | 0x04) >> 20 & 1)) return 0;
    uint32_t next = read(ctx, at | 0x34) & 0xfc;
    while (next >= 0x40 && !(seen >> (next / 4) & 1)) {
        const uint32_t head = read(ctx, at | next);
        seen |= UINT64_C(1) << (next / 4);
        if ((head & 0xff) == 0xff) return count;
        if ((head & 0xff) == 0x0f && (head >> 16 & 7) == 3 && next <= 0xf4) {
            if (count < room) {
                const uint32_t low = read(ctx, at | (next + 4));
                u[count].capability = (uint8_t)next;
                u[count].enabled = low & 1;
                u[count].base = (uint64_t)read(ctx, at | (next + 8)) << 32 | (low & 0xffffc000u);
            }
            ++count;
        }
        next = head >> 8 & 0xfc;
    }
    return count;
}

/* ---- configuration space in memory ---- */
typedef struct {
    uint64_t base;     /**< bits 47:20 */
    uint32_t buses;    /**< in each segment; 0: a value that the PPR does not name */
    uint32_t segments;
    uint8_t enabled;   /**< bit 0. 0 is an answer like another: nobody has to use the register */
} IpLinkBase;
/** C001_0058h, MMIO Configuration Base Address (PPR p. 210). Bits 5:2: 0 to 8 are 1 to 256 buses
 * in one segment, 9 to 15 are 2 to 128 segments of 256. */
static inline IpLinkBase ip_link_base(uint64_t msr)
{
    const uint32_t range = msr >> 2 & 15;
    IpLinkBase b;
    b.base = msr & UINT64_C(0x0000fffffff00000);
    b.buses = range <= 8 ? 1u << range : 256;
    b.segments = range <= 8 ? 1 : 1u << (range - 8);
    b.enabled = msr & 1;
    return b;
}

/* ---- the ACPI tables, to compare two starts ---- */
/** Zeroed before ip_link_tables(). */
typedef struct {
    struct { uint64_t pa; const char *from; /**< "XSDT", "RSDT" or "FADT" */ } t[IpLinkTables];
    uint32_t count;
    uint32_t lost;                       /**< names that found no room */
    const char *xsdt_stop, *rsdt_stop;   /**< NULL, or why the names of that one are missing */
} IpLinkTableList;

static inline void ip_link_name(IpLinkTableList *l, uint64_t pa, const char *from)
{
    if (!pa) return;
    for (uint32_t i = 0; i < l->count; ++i) if (l->t[i].pa == pa) return;
    if (l->count == IpLinkTables) { ++l->lost; return; }
    l->t[l->count].pa = pa;
    l->t[l->count++].from = from;
}
/** A table, and behind a FADT its DSDT and its FACS: the 64-bit field where it is not zero, else
 * the 32-bit one (ACPI p. 183: 36 and 40; p. 188: 132 and 140). */
static inline void ip_link_follow(IpLinkTableList *l, uint64_t pa, const char *from, StockSmpAcpiMap map, void *ctx)
{
    ip_link_name(l, pa, from);
    const uint8_t *t = map(ctx, pa, 36);
    if (!t || t[0] != 'F' || t[1] != 'A' || t[2] != 'C' || t[3] != 'P') return;
    const uint32_t bytes = stock_smp_le32(t + 4);
    if (bytes < 44 || bytes > STOCK_SMP_ACPI_TABLE_MAX || !(t = map(ctx, pa, bytes))) return;
    const uint64_t facs = bytes >= 140 ? stock_smp_le64(t + 132) : 0, dsdt = bytes >= 148 ? stock_smp_le64(t + 140) : 0;
    ip_link_name(l, dsdt ? dsdt : stock_smp_le32(t + 40), "FADT");
    ip_link_name(l, facs ? facs : stock_smp_le32(t + 36), "FADT");
}
/** Every table that the XSDT names, then those that only the RSDT names (ACPI pp. 180, 181), with
 * DSDT and FACS; each address once. A table that cannot be read is in the list all the same. */
static inline void ip_link_tables(uint64_t rsdp_pa, StockSmpAcpiMap map, void *ctx, IpLinkTableList *l)
{
    /* ip_acpi_find() checks the RSDP and the XSDT. Every other answer comes behind both checks. */
    const uint8_t *found = 0;
    uint32_t bytes = 0;
    const char *why = ip_acpi_find(rsdp_pa, map, ctx, "\0\0\0\0", &found, &bytes);
    const int no_rsdp = why && why[0] == 'N' && why[3] == 'R', no_xsdt = why && why[0] == 'N' && why[3] == 'X';
    l->xsdt_stop = no_rsdp || no_xsdt ? why : 0;
    l->rsdt_stop = no_rsdp ? why : "NO RSDT";
    if (no_rsdp) return;
    const uint8_t *rsdp = map(ctx, rsdp_pa, 36);
    const uint64_t rsdt_pa = stock_smp_le32(rsdp + 16), xsdt_pa = stock_smp_le64(rsdp + 24); /* p. 175 */
    if (!no_xsdt) {
        const uint32_t length = stock_smp_le32(map(ctx, xsdt_pa, 36) + 4);
        const uint8_t *x = map(ctx, xsdt_pa, length);
        for (uint32_t at = 36; at + 8 <= length; at += 8) ip_link_follow(l, stock_smp_le64(x + at), "XSDT", map, ctx);
    }
    const uint8_t *r = map(ctx, rsdt_pa, 36);
    if (!r || r[0] != 'R' || r[1] != 'S' || r[2] != 'D' || r[3] != 'T') return;
    const uint32_t length = stock_smp_le32(r + 4);
    if (length < 36 || length > STOCK_SMP_ACPI_TABLE_MAX || ((length - 36) & 3)) return;
    r = map(ctx, rsdt_pa, length);
    if (!r || !stock_smp_sum_ok(r, length)) return;
    l->rsdt_stop = 0;
    for (uint32_t at = 36; at + 4 <= length; at += 4) ip_link_follow(l, stock_smp_le32(r + at), "RSDT", map, ctx);
}
/** Is another content at the next start no other machine? By the signature, as ACPI says it.
 * FACS: the OS and the firmware write it while the machine runs, waking vector and Global Lock
 * (pp. 197-200). Made of what one start was like: FPDT, time deltas (pp. 283, 287); PHAT, the
 * cause of the last reset (p. 347); BGRT, "dynamic", whether and where the picture is shown (p. 281).
 * HEST is not marked, though OSPM may be allowed to change parameters in it (p. 933): this program
 * runs before an OS does. "NOT SAID" is no promise: two starts of the same machine tell. */
static inline const char *ip_link_written(const uint8_t *signature)
{
    static const char name[4][5] = {"FACS", "FPDT", "PHAT", "BGRT"};
    for (unsigned n = 0; n < 4; ++n)
        if (signature[0] == (uint8_t)name[n][0] && signature[1] == (uint8_t)name[n][1] &&
            signature[2] == (uint8_t)name[n][2] && signature[3] == (uint8_t)name[n][3]) return n ? "EACH START" : "RUN TIME";
    return "NOT SAID";
}
/** The FACS has signature and length, but not the header of the other tables (ACPI pp. 176, 199). */
static inline int ip_link_facs(const uint8_t *header)
{
    return header[0] == 'F' && header[1] == 'A' && header[2] == 'C' && header[3] == 'S';
}
/** Revision at 8 (ACPI p. 176); the version of the FACS is at 32 (p. 199). */
static inline uint8_t ip_link_revision(const uint8_t *header) { return header[ip_link_facs(header) ? 32 : 8]; }
/** One table in less than 80 characters, for the screen: signature, address, length, revision, the
 * first 16 digits of the hash, and ip_link_written() where it says something.
 * @param hash 32 bytes, NULL if the table was not read. */
static inline void ip_link_hash_brief(IpLookLine *l, uint64_t pa, const uint8_t *header, const uint8_t *hash)
{
    const uint8_t length[4] = {header[7], header[6], header[5], header[4]}, revision = ip_link_revision(header);
    const char *written = ip_link_written(header);
    ip_look_text(l, "HV:LOOK:ACPI:HASH:"); ip_look_ascii(l, header, 4); ip_look_field(l, ":", pa);
    ip_look_text(l, ":"); ip_look_bytes(l, length, 4); ip_look_text(l, ":"); ip_look_bytes(l, &revision, 1);
    ip_look_text(l, ":");
    if (hash) ip_look_bytes(l, hash, 8);
    else ip_look_text(l, "NOT READ");
    if (written[0] != 'N') { ip_look_text(l, ":"); ip_look_text(l, written); }
}

/* ---- sleep ---- */
typedef struct {
    uint8_t space;    /**< 0 memory, 1 I/O ports (ACPI p. 172); 0xff: there is no such block */
    uint64_t address;
} IpLinkBlock;
typedef struct {
    IpLinkBlock control[2]; /**< PM1a and PM1b control */
    uint32_t flags;         /**< the whole field at 112 */
    uint8_t reduced, idle;  /**< bit 20, hardware-reduced ACPI; bit 21, low power S0 idle (ACPI p. 194) */
    uint8_t bytes;          /**< PM1_CNT_LEN */
    uint64_t facs;          /**< 0: the FADT names none */
    const char *facs_stop;  /**< NULL, or why nothing is known of S4BIOS */
    uint8_t s4bios;         /**< bit 0 of the FACS flags (ACPI pp. 198, 199) */
} IpLinkSleep;

/** One control block: the 64-bit field where the table reaches so far and the address in it is
 * not zero (ACPI p. 182), else the 32-bit one, which is an I/O port (ACPI p. 185). */
static inline IpLinkBlock ip_link_block(const uint8_t *fadt, uint32_t length, uint32_t extended, uint32_t legacy)
{
    IpLinkBlock b = {0xff, 0};
    if (length >= extended + 12 && stock_smp_le64(fadt + extended + 4)) {
        b.space = fadt[extended];
        b.address = stock_smp_le64(fadt + extended + 4);
    } else if (stock_smp_le32(fadt + legacy)) {
        b.space = 1;
        b.address = stock_smp_le32(fadt + legacy);
    }
    return b;
}
/** What the FADT and the FACS say. Whether S3 is offered is in neither: that is the object _S3 in
 * the DSDT or an SSDT (ACPI p. 419), and AML is not interpreted here.
 * Offsets: ACPI p. 183 (36), p. 185 (64, 68, 89), p. 187 (112), p. 188 (132, 172), p. 189 (184).
 * @param fadt `length` bytes whose sum was checked.
 * @return NULL, or "FADT TOO SHORT": it ends before its flags, and `s` is zero. */
static inline const char *ip_link_sleep(const uint8_t *fadt, uint32_t length, StockSmpAcpiMap map, void *ctx, IpLinkSleep *s)
{
    static const IpLinkSleep none = {0};
    *s = none;
    if (length < 116) return "FADT TOO SHORT";
    s->control[0] = ip_link_block(fadt, length, 172, 64);
    s->control[1] = ip_link_block(fadt, length, 184, 68);
    s->bytes = fadt[89];
    s->flags = stock_smp_le32(fadt + 112);
    s->reduced = s->flags >> 20 & 1;
    s->idle = s->flags >> 21 & 1;
    if (length >= 140) s->facs = stock_smp_le64(fadt + 132);
    if (!s->facs) s->facs = stock_smp_le32(fadt + 36);
    /* Signature at 0, length at 4, flags at 20 (ACPI pp. 197, 198). The FACS has no checksum. */
    const uint8_t *facs = s->facs ? map(ctx, s->facs, 64) : 0;
    if (!s->facs) s->facs_stop = "NO FACS";
    else if (!facs) s->facs_stop = "FACS NOT READ";
    else if (facs[0] != 'F' || facs[1] != 'A' || facs[2] != 'C' || facs[3] != 'S' || stock_smp_le32(facs + 4) < 64)
        s->facs_stop = "FACS HEAD";
    else s->s4bios = facs[20] & 1;
    return 0;
}
#endif
