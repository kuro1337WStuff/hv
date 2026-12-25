/** @file What the look program (ip_look.c) says about a Boot#### variable: whether it is active,
 * what kind of thing it starts, and the types of its device path nodes. The name of the entry,
 * MAC addresses, file names and signatures are never handed out, so they cannot be printed.
 *
 * The variable is an EFI_LOAD_OPTION: attributes, length of the path list, a name of CHAR16 that
 * ends with a zero, the path list, data for the program (p. 155). Anybody with the right can write
 * one, so each length is held against the size of the variable.
 *
 * "p." is a physical page of UEFI 2.11. Pure. Host test: lab/tests/ip_look_boot_test.c. */
#ifndef HV_IP_LOOK_BOOT_H
#define HV_IP_LOOK_BOOT_H
#include <stdint.h>
#include "ip_look.h"        /* IpLookLine */
#include "stock_smp_madt.h" /* stock_smp_le32 */

enum {
    IpBootNodes = 24, /**< nodes that are kept */
    IpBootSteps = 8   /**< PCI nodes that are kept: the bridges of a way and the device */
};
typedef struct {
    uint32_t attributes;        /**< bit 0: active; bits 12:8: category, 1 is an application (p. 156) */
    const char *kind;           /**< "NETWORK", "CD", "DISK", "FIRMWARE APP", "USB" or "OTHER" */
    uint8_t node[IpBootNodes][2]; /**< type and sub-type */
    uint32_t nodes;             /**< in the first path, its end not counted; more than fit are counted */
    uint8_t step[IpBootSteps];  /**< device << 3 | function of each PCI node, from the root on */
    uint32_t steps;             /**< more than fit are counted */
    uint8_t mac;                /**< 1: there is a node with a MAC address */
} IpBootOption;

/** Read the first device path of the option, which says where the program is (p. 155).
 * @param o always written; after a refusal it holds what was read before.
 * @return NULL; "TOO SHORT"; "NAME WITHOUT END"; "PATH LENGTH": longer than the variable;
 *         "NODE LENGTH": below 4, or behind the end of the list; "PATH WITHOUT END". */
static inline const char *ip_boot_option(const uint8_t *v, uint32_t size, IpBootOption *o)
{
    unsigned network = 0, cd = 0, disk = 0, firmware = 0, usb = 0;
    o->attributes = o->nodes = o->steps = 0;
    o->mac = 0;
    o->kind = "OTHER";
    if (size < 6) return "TOO SHORT";
    o->attributes = stock_smp_le32(v);
    const uint32_t length = v[4] | (uint32_t)v[5] << 8;
    uint32_t at = 6;
    for (;; at += 2) {
        if (at + 2 > size) return "NAME WITHOUT END";
        if (!v[at] && !v[at + 1]) break;
    }
    at += 2;
    if (length > size - at) return "PATH LENGTH";
    const char *why = "PATH WITHOUT END";
    for (const uint32_t end = at + length; end - at >= 4;) {
        const uint8_t type = v[at], sub = v[at + 1];
        const uint32_t bytes = v[at + 2] | (uint32_t)v[at + 3] << 8;
        if (bytes < 4 || bytes > end - at) { why = "NODE LENGTH"; break; }
        if (type == 0x7f) { why = 0; break; } /* p. 345; the end of an instance ends it as well */
        if (o->nodes < IpBootNodes) {
            o->node[o->nodes][0] = type;
            o->node[o->nodes][1] = sub;
        }
        ++o->nodes;
        if (type == 1 && sub == 1 && bytes >= 6) { /* PCI: function at 4, device at 5 (p. 346) */
            if (o->steps < IpBootSteps) o->step[o->steps] = (uint8_t)(v[at + 5] << 3 | (v[at + 4] & 7));
            ++o->steps;
        }
        if (type == 3) {
            o->mac |= sub == 11;                                    /* p. 357 */
            network |= sub == 11 || sub == 12 || sub == 13 || sub == 24; /* MAC, IPv4, IPv6, URI: pp. 357, 358, 373 */
            disk |= sub == 1 || sub == 2 || sub == 18 || sub == 23; /* ATAPI, SCSI, SATA, NVMe: pp. 351, 355, 372 */
            usb |= sub == 5 || sub == 15 || sub == 16;              /* pp. 354, 356, 357 */
        }
        if (type == 4) {
            disk |= sub == 1;                 /* p. 379 */
            cd |= sub == 2;                   /* p. 380 */
            firmware |= sub == 6 || sub == 7; /* pp. 381, 382 */
        }
        if (type == 5 && bytes >= 6) { /* an entry of the old kind says itself what it is (pp. 383, 384) */
            const uint32_t device = v[at + 4] | (uint32_t)v[at + 5] << 8;
            disk |= device == 2;
            cd |= device == 3;
            usb |= device == 5;
            network |= device == 6 || device == 0x80;
        }
        at += bytes;
    }
    o->kind = network ? "NETWORK" : cd ? "CD" : firmware ? "FIRMWARE APP" : disk ? "DISK" : usb ? "USB" : "OTHER";
    return why;
}

/** Write the types of the nodes: four digits each, of a node with a MAC address only that name. */
static inline void ip_boot_nodes(IpLookLine *l, const IpBootOption *o)
{
    for (uint32_t i = 0; i < o->nodes && i < IpBootNodes; ++i) {
        if (i) ip_look_text(l, ",");
        if (o->node[i][0] == 3 && o->node[i][1] == 11) ip_look_text(l, "MAC");
        else ip_look_bytes(l, o->node[i], 2);
    }
    if (o->nodes > IpBootNodes) ip_look_field(l, ":CUT=", o->nodes - IpBootNodes);
}
/** Does BootOrder name this option? It holds UINT16 numbers (p. 165).
 * @param known 0: BootOrder is there and could not be read.
 * @return "1", "0" or, where that is not known, "?". */
static inline const char *ip_boot_listed(const uint8_t *order, uint64_t bytes, int known, uint32_t number)
{
    if (!known) return "?";
    for (uint64_t i = 0; i + 1 < bytes; i += 2) if ((order[i] | (uint32_t)order[i + 1] << 8) == number) return "1";
    return "0";
}

/** Do the PCI nodes lead to this function? They hold device and function only (p. 346), so the
 * way of the machine is needed.
 * @param step   device << 3 | function of each bridge from the root bus on, then of the function.
 * @return 1 if all of them stand at the start of the option's path. */
static inline int ip_boot_leads_to(const IpBootOption *o, const uint8_t *step, uint32_t steps)
{
    if (!steps || steps > IpBootSteps || o->steps < steps) return 0;
    for (uint32_t i = 0; i < steps; ++i) if (o->step[i] != step[i]) return 0;
    return 1;
}
#endif
