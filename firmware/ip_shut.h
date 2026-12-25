/** @file What the in-place hypervisor closes around a device that is its own, beyond the pages of
 * configuration space that ip_pci_hide.h knows: the memory ranges of the device and the bridge
 * directly above it.
 *
 * The device is one function, alone in its device. Closed are
 *  - its pages of configuration space, all eight functions, for some devices answer at each of them;
 *  - its memory ranges. A guest's read finds ones and has no exit, a write is lost;
 *  - its I/O ports, by its own command register: port_take() (ip_port_take.h) refuses unless bit 0 is off
 *    there, I/O Access Enable (82574 data sheet 317694 Rev. 3.4, physical p. 264). The guest does not reach
 *    that register, so no access to a port needs an exit. That chip has 32 ports, and all of its registers
 *    can be reached by them (p. 266, 267);
 *  - the bridge directly above, if nothing else is behind it: its registers show a link that is up.
 *    As one function of several it goes alone, and never as function 0, without which the others
 *    would not be found (ip_pci_functions()).
 * The bridges further up belong to the board and stay visible; `bridge` names them.
 *
 * Not closed, and no check can tell whether somebody uses it:
 *  - a system that starts without the hypervisor sees the device;
 *  - the way to the device's I/O ports: the device does not answer there, but a guest's IN or OUT has no exit,
 *    so it leaves the processor, unlike an access to the pages above. That it goes as far as the closed bridge
 *    rests on the PCI specifications. What such an IN reads, and whether the board notes an error, is in none
 *    of the manuals at hand;
 *  - the processor's internal register network, by registers 60h and 64h of the root device;
 *  - DMA: the nested map binds processors only (APM p. 1026). A disk controller can be told to read
 *    the device's registers;
 *  - time: the page of ones is memory and may answer faster than an address where nothing is;
 *  - the board's model is known to have the device, and its lamps show a link;
 *  - the bus and the ranges look free, so the guest may give them to another device, which then
 *    reads as ones.
 * Whether Windows can be started by itself is asked by the loader: LINK WINDOWS ALONE, ip_shut_alone.h.
 * Not closed yet: the gap above the device, a bus number and a window that nothing seems to use, and ACPI
 * tables that name it. The refusals LINK GAP and LINK TABLES belong to that. Until the loader has them, an
 * image with this is not ready for a machine that has to keep the device unseen.
 *
 * "APM p." is a physical page of the AMD APM volumes 1-5 PDF (24593 Rev. 3.46). The PCI
 * specifications are not at hand: what rests on them says so.
 *
 * Pure. NULL is success, everything else the name of a refusal, given before anything is changed.
 * Host test: lab/tests/ip_shut_test.c. */
#ifndef HV_IP_SHUT_H
#define HV_IP_SHUT_H
#include "ip_look_net.h" /* IpNetList, ip_net_way(), ip_net_beside(), IpNetRange */

enum {
    IpShutRanges = 8, /**< six BARs of the device and two of the bridge above it */
    IpShutPlaces = 2  /**< the device and the bridge above it */
};

/** Numbers only (ip_image.h). A place is bus << 8 | device << 3 | function, as in IpPciHide. */
typedef struct {
    uint32_t places;                                          /**< 0: nothing is closed */
    struct { uint16_t at; uint8_t functions; } place[IpShutPlaces]; /**< function 0 of a device, and
                                                               *   bit n for its function n; the
                                                               *   chosen device first */
    uint32_t bridges;
    uint16_t bridge[IpNetWay];                                /**< visible ones on the way, nearest first */
    uint32_t buses[IpNetWay];                                 /**< the register at 18h of each, at the start */
    uint32_t ranges;
    struct { uint64_t base, bytes; } range[IpShutRanges];     /**< whole pages, none twice */
} IpShut;

/* ---- the device and the bridges above it ---- */
/** Take one function and the way up to it.
 * @param l       every function of the machine.
 * @param at      its place in the list's form, bus << 16 | device << 11 | function << 8.
 * @param visible 1 for a test only: the bridge above has other devices and stays visible.
 * @param s       written on success only; without ranges then.
 * @return NULL; "LINK WAY": a bridge is missing or its bus numbers do not fit, or the way does not
 *         end on bus 0. A second root bus cannot be told from a missing bridge, so it refuses too;
 *         "LINK NOT ALONE": something else is in the same device or behind the bridge above, or that
 *         bridge is function 0 of several. */
static inline const char *ip_shut_way(const IpNetList *l, uint32_t at, int visible, IpShut *s)
{
    static const IpShut none = {0};
    uint32_t way[IpNetWay], names[IpNetNames], bridges;
    if (ip_net_way(l, at, way, &bridges)) return "LINK WAY";
    if ((bridges ? l->f[way[bridges - 1]].at : at) >> 16) return "LINK WAY";
    if (ip_net_siblings(l, at) != 1) return "LINK NOT ALONE"; /* and `at` is function 0 then */
    uint32_t above = 0;
    if (bridges && !visible) {
        const uint32_t port = l->f[way[0]].at, functions = ip_net_siblings(l, port), own = 1u << (port >> 8 & 7);
        if (ip_net_beside(l, way[0], at, way, bridges, names)) return "LINK NOT ALONE";
        if (functions != 1 && own == 1) return "LINK NOT ALONE";
        above = functions == 1 ? 0xff : own;
    }
    *s = none;
    s->place[s->places].at = (uint16_t)(at >> 8);
    s->place[s->places++].functions = 0xff;
    if (above) {
        s->place[s->places].at = (uint16_t)(l->f[way[0]].at >> 8 & 0xfff8);
        s->place[s->places++].functions = (uint8_t)above;
    }
    for (uint32_t i = above != 0; i < bridges; ++i) {
        s->buses[s->bridges] = l->f[way[i]].buses;
        s->bridge[s->bridges++] = (uint16_t)(l->f[way[i]].at >> 8);
    }
    return 0;
}

/** Choose a device for a test: the first of this class that ip_shut_way() takes.
 * @param class_code class << 8 | subclass.
 * @return NULL; "LINK NO DEVICE": there is none; else why the first of them does not fit. */
static inline const char *ip_shut_class(const IpNetList *l, uint32_t class_code, int visible, IpShut *s)
{
    const char *first = 0;
    for (uint32_t i = 0; i < l->count; ++i) {
        if (l->f[i].header || l->f[i].class_code >> 16 != class_code) continue;
        const char *why = ip_shut_way(l, l->f[i].at, visible, s);
        if (!why) return 0;
        if (!first) first = why;
    }
    return first ? first : "LINK NO DEVICE";
}

#if !HV_IP_LOOK /* unused there, but its names change the order in which cl lays out that image's constants */
/** Choose the port of a real machine: the one network controller with this vendor and device ID. A class
 * alone fits every port, and the wrong one closed leaves the right one open.
 * @param id as in register 0, device ID << 16 | vendor ID.
 * @return NULL; "LINK NO DEVICE"; "LINK TWO DEVICES": more than one has it, and nothing here tells which is
 *         meant; or a name of ip_shut_way(), which never leaves the bridge above visible here. */
static inline const char *ip_shut_device(const IpNetList *l, uint32_t id, IpShut *s)
{
    uint32_t at = 0, found = 0;
    for (uint32_t i = 0; i < l->count; ++i) {
        if (!ip_net_is(&l->f[i]) || l->f[i].id != id) continue;
        at = l->f[i].at;
        ++found;
    }
    return !found ? "LINK NO DEVICE" : found > 1 ? "LINK TWO DEVICES" : ip_shut_way(l, at, 0, s);
}
#endif

/** Is the function at this place closed? */
static inline int ip_shut_place(const IpShut *s, uint32_t at)
{
    for (uint32_t i = 0; i < s->places; ++i)
        if ((at & 0xfff8) == s->place[i].at && (s->place[i].functions >> (at & 7) & 1)) return 1;
    return 0;
}

/** The visible bridge on the way at this place.
 * @return its register at 18h as it was at the start, or NULL: there is none. */
static inline const uint32_t *ip_shut_bridge(const IpShut *s, uint32_t at)
{
    for (uint32_t i = 0; i < s->bridges; ++i) if (s->bridge[i] == at) return &s->buses[i];
    return 0;
}

/* ---- the memory ranges ---- */
/** Does [base, base + bytes) touch a closed range? */
static inline int ip_shut_touches(const IpShut *s, uint64_t base, uint64_t bytes)
{
    for (uint32_t i = 0; i < s->ranges; ++i)
        if (base < s->range[i].base + s->range[i].bytes && s->range[i].base < base + bytes) return 1;
    return 0;
}
/** Close one range of a closed function, as ip_net_ranges() gives it.
 * @param reach first physical address behind the nested map.
 * @return NULL, for I/O ports with `s` unchanged: they are closed by the command register; "LINK RANGE":
 *         buses; not whole pages, so that a neighbour could share one; no address; not inside the map;
 *         twice; or more than the record holds. `s` is unchanged then. */
static inline const char *ip_shut_range(IpShut *s, const IpNetRange *r, uint64_t reach)
{
    if (r->kind == 1) return 0;
    if (r->kind || !r->base || !r->bytes || ((r->base | r->bytes) & 0xfff)) return "LINK RANGE";
    if (r->base >= reach || r->bytes > reach - r->base) return "LINK RANGE";
    if (s->ranges == IpShutRanges || ip_shut_touches(s, r->base, r->bytes)) return "LINK RANGE";
    s->range[s->ranges].base = r->base;
    s->range[s->ranges++].bytes = r->bytes;
    return 0;
}
/** The same question for a range of a function that stays visible: closing ours would take a part of
 * it away. Its I/O ports and buses do not matter.
 * @return NULL, or "LINK RANGE". */
static inline const char *ip_shut_other(const IpShut *s, const IpNetRange *r)
{
    return !r->kind && r->bytes && ip_shut_touches(s, r->base, r->bytes) ? "LINK RANGE" : 0;
}
/** The expansion ROM of a closed function. Its size can be had only by writing to the register, so
 * one that is switched on refuses. One that is off answers nowhere, and stays off: the guest does not
 * reach the register. From memory of the PCI specification: bit 0 switches it on, and the register
 * is at 30h of a device and at 38h of a bridge.
 * @return NULL, or "LINK RANGE". */
static inline const char *ip_shut_rom(uint32_t rom) { return rom != 0xffffffffu && rom & 1 ? "LINK RANGE" : 0; }
/** Do the registers of a closed function name the closed ranges and nothing else? The ranges are the
 * firmware's, and what it leaves out, or gives with an Address Translation Offset (UEFI 2.11 p. 734),
 * would stay open.
 *
 * Bit 0 is 0 for memory, bits 2:1 are 0 for an address of 32 bits, bit 3 says prefetchable (XIO2001
 * data sheet SCPS212J p. 49, for the one register that this bridge has). From memory of the PCI
 * specification: 2 in bits 2:1 is an address of 64 bits, whose upper half is the next register.
 * A register that is 0 is taken for one that the function does not have.
 *
 * Bit 0 is 1 for I/O ports (82574 data sheet, physical p. 266). Those of the device are closed by its command
 * register. Nobody asks the bridge's, so ports of its own refuse.
 * @param bar   the registers from 10h on. @param count 6 of a device, 2 of a bridge.
 * @return NULL, or "LINK RANGE". */
static inline const char *ip_shut_bars(const IpShut *s, const uint32_t *bar, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t low = bar[i], wide = (low >> 1 & 3) == 2;
        uint32_t n = 0;
        if (!low) continue;
        if ((low & 3) == 1 && count == 6) continue;
        if (low & 1 || (wide && i + 1 == count)) return "LINK RANGE";
        const uint64_t base = (low & ~15u) | (wide ? (uint64_t)bar[++i] << 32 : 0);
        while (n < s->ranges && s->range[n].base != base) ++n;
        if (n == s->ranges) return "LINK RANGE";
    }
    return 0;
}

/** Is this physical address in a closed range? */
static inline int ip_shut_by_memory(const IpShut *s, uint64_t where) { return ip_shut_touches(s, where, 1); }
#endif
