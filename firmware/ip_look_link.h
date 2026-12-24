/** @file What the look program (ip_look.c) reads to say whether a network port could belong to the
 * hypervisor, beside the port itself (ip_look_net.h): the IOMMU's capability block, the base of
 * configuration space in memory, and what the FADT and the FACS say about sleep. It decides
 * nothing and writes nothing.
 *
 * Sources, all physical pages: "IOMMU p." is 48882 Rev. 3.11; "ACPI p." is ACPI 6.6; "PPR p." is
 * 57896 Rev. 3.00, for Family 1Ah Model 44h B0 only. The APM (24593 Rev. 3.46) does not list
 * C001_0058h, so on another model its meaning is assumed.
 *
 * Pure. Host test: lab/tests/ip_look_link_test.c. */
#ifndef HV_IP_LOOK_LINK_H
#define HV_IP_LOOK_LINK_H
#include <stdint.h>
#include "ip_log_pci.h"     /* IpPciRead */
#include "stock_smp_madt.h" /* byte helpers, StockSmpAcpiMap */

enum {
    IpLinkCaps = 48,           /**< entries that fit behind the header: a longer list is a circle */
    IpLinkHashMost = 0x400000  /**< bytes of a DSDT or SSDT that are hashed; a limit of ours */
};

/* ---- IOMMU ---- */
typedef struct {
    uint8_t capability; /**< where the block starts, 0 for none; then the rest is zero */
    uint8_t enabled;    /**< offset 04h bit 0: the registers answer at `base` (IOMMU p. 207) */
    uint64_t base;      /**< of the registers, bits 63:14 (IOMMU pp. 207, 208) */
} IpLinkIommu;
/** Look for an IOMMU capability block: ID 0Fh and type 011b (IOMMU p. 206). A function may hold
 * other blocks with that ID, so the whole list is walked.
 * @param at a function with the header of a device: bus << 16 | device << 11 | function << 8. */
static inline IpLinkIommu ip_link_iommu(IpPciRead read, void *ctx, uint32_t at)
{
    IpLinkIommu u = {0, 0, 0};
    if (!(read(ctx, at | 0x04) >> 20 & 1)) return u;
    uint32_t next = read(ctx, at | 0x34) & 0xfc;
    for (unsigned n = 0; n < IpLinkCaps && next >= 0x40; ++n) {
        const uint32_t head = read(ctx, at | next);
        if ((head & 0xff) == 0xff) return u;
        if ((head & 0xff) == 0x0f && (head >> 16 & 7) == 3 && next <= 0xf4) {
            const uint32_t low = read(ctx, at | (next + 4));
            u.capability = (uint8_t)next;
            u.enabled = low & 1;
            u.base = (uint64_t)read(ctx, at | (next + 8)) << 32 | (low & 0xffffc000u);
            return u;
        }
        next = head >> 8 & 0xfc;
    }
    return u;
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
