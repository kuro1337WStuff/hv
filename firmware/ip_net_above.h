/** @file What is above the hypervisor's network card, before its driver is started: do the bridges let its
 * transfers through, and is the link state L0s off at the port directly above it?
 *
 * The bridges are only judged. The firmware is asked for memory and bus mastering at the card, and refuses if a
 * bridge above cannot (UEFI p. 732), but that page does not say that the request reaches the bridges; bus mastering
 * of a bridge "may be enabled by default or enabled or disabled based on the needs of downstream devices" (UEFI
 * p. 706). Bits 1 and 2 of the command register of a bridge: "can process downstream memory transactions" and "can
 * forward memory and I/O transactions" from below (TI p. 45).
 *
 * L0s: with it on at the port above, the 82574 may hang the link or report an error that nobody can correct (SU p. 20,
 * erratum 20). Reported for ports of Intel's 5 Series chipset; the failures "do not occur on all PCIe switch ports".
 * Which ones is not said, so it is switched off at any port. L1 may stay: "there is no requirement to disable ASPM-L1".
 *
 * "SU p." is a physical page of Intel's specification update 320709 Rev. 4.1, "UEFI p." one of UEFI 2.11, "TI p." one
 * of the data sheet of a bridge, XIO2001, SCPS212J. In that bridge Link Control is 10h behind the start of the
 * capability, bits 1:0 are ASPM and bit 0 is L0s (TI p. 65, 69, 70). From memory, as the PCI Express specification is
 * not at hand: that the ports of a board have it there too, that a root port has the device type 4 and a downstream
 * port of a switch 6, and that in these two it is of the link below.
 *
 * Pure but for ip_net_port_write(). Host test: lab/tests/ip_net_above_test.c. */
#ifndef HV_IP_NET_ABOVE_H
#define HV_IP_NET_ABOVE_H
#include <intrin.h>
#include "ip_look_net.h"
#include "ip_pci_hide.h" /* ip_pci_capability */
#pragma intrinsic(_disable)

typedef struct {
    uint32_t at[IpNetWay];      /**< the bridges, the nearest first: places as in IpNetFunction */
    uint32_t command[IpNetWay]; /**< their command registers */
    uint32_t bridges;
    uint32_t link; /**< where Link Control of the port directly above is, for an IpPciRead; 0: there is none */
    uint32_t l0s;  /**< 1: L0s was on there when ip_net_above() looked */
} IpNetAbove;

/** @param l  every function there is.
 * @param at the card: bus << 16 | device << 11 | function << 8.
 * @param a  written whole, also with a refusal.
 * @return NULL, or "NET BRIDGE": one of them does not let memory accesses down or transfers up, or the way is not
 *         clear (ip_net_way()). */
static inline const char *ip_net_above(const IpNetList *l, uint32_t at, IpPciRead read, void *ctx, IpNetAbove *a)
{
    uint32_t way[IpNetWay], open = 6;
    a->bridges = a->link = a->l0s = 0;
    const char *cut = ip_net_way(l, at, way, &a->bridges);
    for (uint32_t i = 0; i < a->bridges; ++i) {
        a->at[i] = l->f[way[i]].at;
        a->command[i] = read(ctx, a->at[i] | 4) & 0xffff;
        open &= a->command[i];
    }
    if (a->bridges) {
        const uint32_t port = a->at[0], express = ip_pci_capability(read, ctx, port >> 8, 0x10);
        const uint32_t type = ip_net_express(read, ctx, port, express).type;
        if (type == 4 || type == 6) { /* a root port, or a downstream port of a switch */
            a->link = port | (express + 0x10);
            a->l0s = read(ctx, a->link) & 1;
        }
    }
    return cut || open != 6 ? "NET BRIDGE" : 0;
}

/** Writes 16 bits of configuration space. The upper half of Link Control's dword is Link Status, which is not ours to
 * write. It is read-only in the bridge at hand (TI p. 70); that other ports have bits there which a written 1 clears
 * is from memory.
 * @param address as for an IpPciRead, a multiple of 2. */
typedef void (*IpNetPortWrite)(void *ctx, uint32_t address, uint32_t value);
/** The one that goes with ip_card_read(): through CF8h and CFCh, on the same condition. */
static inline void ip_net_port_write(void *ctx, uint32_t address, uint32_t value)
{
    (void)ctx;
    const uint64_t flags = __readeflags();
    _disable();
    __outdword(0xcf8, 0x80000000u | (address & ~3u));
    __outword((uint16_t)(0xcfc + (address & 2)), (uint16_t)value);
    __writeeflags(flags);
}

/** Switch L0s off at the port directly above, or on again. It does nothing where ip_net_above() found it off.
 * @param on 0 before the driver starts; 1 once it has stopped, when the port goes back.
 * @return NULL, or "NET L0S": the port does not keep what was written. */
static inline const char *ip_net_l0s(IpPciRead read, IpNetPortWrite write, void *ctx, const IpNetAbove *a, uint32_t on)
{
    if (!a->link || !a->l0s) return 0;
    write(ctx, a->link, (read(ctx, a->link) & 0xfffe) | on);
    return (read(ctx, a->link) & 1) == on ? 0 : "NET L0S";
}
#endif
