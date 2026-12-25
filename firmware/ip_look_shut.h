/** @file What the look program (ip_look.c) says beside the loader's answer about a network port: where a
 * refusal of ip_shut_way() was found, the registers that a later step has to change at the port and at
 * the bridges above it, and whether the firmware's table of error sources names one of them. It decides
 * nothing and writes nothing.
 *
 * "ACPI p." is a physical page of ACPI 6.6. "TI p." is a page of a bridge's data sheet, XIO2001,
 * SCPS212J: that a port of a board has the registers at the same places is from memory, for the PCI
 * specifications are not at hand.
 *
 * Pure. Host test: lab/tests/ip_look_shut_test.c. */
#ifndef HV_IP_LOOK_SHUT_H
#define HV_IP_LOOK_SHUT_H
#include "ip_look_net.h"    /* IpNetList, IpPciRead */
#include "stock_smp_madt.h" /* byte helpers */

/** What a refusal is about. */
typedef struct {
    uint32_t at;      /**< bus << 16 | device << 11 | function << 8 */
    const char *name; /**< of the value; NULL: there is none */
    uint64_t value;
} IpLookShut;

/** Where ip_shut_way() has found its refusal. It gives a name only, so the same questions are asked
 * again, in its order.
 * @param at the function it was asked about. Call it only behind a refusal. */
static inline IpLookShut ip_look_shut_way(const IpNetList *l, uint32_t at)
{
    uint32_t way[IpNetWay], names[IpNetNames], bridges, beside;
    IpLookShut f = {at, 0, 0};
    const char *why = ip_net_way(l, at, way, &bridges);
    const uint32_t top = bridges ? l->f[way[bridges - 1]].at : at;
    if (why) { f.at = top; f.name = why; f.value = bridges; return f; }
    if (top >> 16) { f.at = top; f.name = "ROOT BUS"; f.value = top >> 16; return f; }
    f.name = "FUNCTIONS";
    f.value = ip_net_siblings(l, at);
    if (f.value != 1 || !bridges) return f;
    f.at = l->f[way[0]].at;
    beside = ip_net_beside(l, way[0], at, way, bridges, names);
    if (beside) { f.name = "BESIDE"; f.value = beside; }
    else f.value = ip_net_siblings(l, f.at);
    return f;
}

enum { IpLookNoPower = 0xff };
/** Registers that decide or change what a function does. Only read. */
typedef struct {
    uint32_t rom;     /**< expansion ROM: 38h of a bridge (TI p. 42); from memory: 30h of a device, and
                       *   bit 0 switches it on. The size cannot be had without a write */
    uint32_t command; /**< 04h, 16 bits. From memory: bit 1 memory, bit 2 bus master */
    uint32_t power;   /**< bits 1:0 at +4 of capability 01h, 0 is D0 (TI pp. 42, 61); or IpLookNoPower */
    uint32_t control; /**< device control, +8 of capability 10h; bits 3:0 report errors (TI pp. 67, 68) */
    uint32_t slot;    /**< of a bridge: slot control, +18h (TI p. 42) */
    uint32_t root;    /**< of a bridge: root control, +1Ch (TI p. 42) */
} IpLookState;
/** @param pm, express where capabilities 01h and 10h start, 0 for none (ip_pci_capability()). One so near
 *                     the end that a register would be outside the 256 bytes counts as none. */
static inline IpLookState ip_look_state(IpPciRead read, void *ctx, uint32_t at, int bridge, uint32_t pm, uint32_t express)
{
    IpLookState s = {0, 0, IpLookNoPower, 0, 0, 0};
    s.rom = read(ctx, at | (bridge ? 0x38 : 0x30));
    s.command = read(ctx, at | 0x04) & 0xffff;
    if (pm >= 0x40 && pm <= 0xf8) s.power = read(ctx, at | (pm + 4)) & 3;
    if (express < 0x40 || express > 0xe0) return s;
    s.control = read(ctx, at | (express + 0x08)) & 0xffff;
    if (!bridge) return s;
    s.slot = read(ctx, at | (express + 0x18)) & 0xffff;
    s.root = read(ctx, at | (express + 0x1c)) & 0xffff;
    return s;
}

/** What HEST, the table of error sources, says about some places. */
typedef struct {
    uint32_t entries; /**< that were walked */
    uint32_t named;   /**< entries for PCI Express that name one of the places */
    uint32_t global;  /**< entries for all PCI Express ports, devices or bridges */
    uint32_t first;   /**< of these two: the firmware handles the error before the system does */
} IpLookHest;
/** Bytes of one entry, 0 for a type whose length is not known. `left` bytes are there. Types 0, 1 and
 * 11 end with banks of 28 bytes, counted at 32 or 44 (ACPI pp. 918-921, 934, 935); 2, 6 to 10 are fixed
 * (pp. 921-928, 931, 932); from 12 on the length is at 2 (p. 935). 3 to 5 are reserved (p. 918). */
static inline uint32_t ip_look_hest_bytes(const uint8_t *e, uint32_t left)
{
    static const uint8_t fixed[12] = {40, 48, 20, 0, 0, 0, 48, 44, 56, 64, 92, 48};
    const uint32_t type = e[0] | (uint32_t)e[1] << 8;
    if (type >= 12) return e[2] | (uint32_t)e[3] << 8;
    if (left < fixed[type]) return 0;
    return fixed[type] + (type == 0 ? 28u * e[32] : type == 1 || type == 11 ? 28u * e[44] : 0);
}
/** Walk HEST (ACPI p. 917: the count at 36, the entries from 40 on). Types 6, 7 and 8 are a root port, a
 * device and a bridge, with flags at 6, bus and segment at 16, device at 20, function at 22 (ACPI
 * pp. 922-926).
 * @param t     `len` bytes whose sum was checked.
 * @param place bus << 16 | device << 11 | function << 8, in segment 0. @param places how many.
 * @param h     always written; behind a refusal it holds what was read before.
 * @return NULL, or "HEST ENTRY": an entry of an unknown length, or one that does not fit. */
static inline const char *ip_look_hest(const uint8_t *t, uint32_t len, const uint32_t *place, uint32_t places, IpLookHest *h)
{
    static const IpLookHest none = {0, 0, 0, 0};
    *h = none;
    if (len < 40) return "HEST ENTRY";
    const uint32_t count = stock_smp_le32(t + 36);
    for (uint32_t at = 40; h->entries < count; ++h->entries) {
        const uint8_t *e = t + at;
        const uint32_t left = len - at, bytes = left < 4 ? 0 : ip_look_hest_bytes(e, left);
        if (bytes < 4 || bytes > left) return "HEST ENTRY";
        at += bytes;
        if (e[1] || e[0] < 6 || e[0] > 8) continue;
        int about = e[6] >> 1 & 1;
        h->global += (uint32_t)about;
        if (!about) {
            const uint32_t device = e[20] | (uint32_t)e[21] << 8, function = e[22] | (uint32_t)e[23] << 8;
            for (uint32_t i = 0; i < places && !about; ++i)
                about = stock_smp_le32(e + 16) == place[i] >> 16 && device == (place[i] >> 11 & 31) && function == (place[i] >> 8 & 7);
            h->named += (uint32_t)about;
        }
        h->first += about && (e[6] & 1);
    }
    return 0;
}
#endif
