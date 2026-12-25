/** @file What the loader asks about the chip of the hypervisor's network port before ip_port_take.h takes it from the
 * firmware's driver. Included by ip_loader.c only, and only with HV_IP_PACKETS = 1. Nothing is changed here, and the
 * chip's own registers are not touched: that is ip_net_start(), behind the entry.
 *
 * Lines:
 *   HV:IP:PACKETS:CARD=:REGISTERS=   once: its device and vendor ID, and BAR 0
 *   HV:IP:PACKETS:PAGE=:MTRR=        in front of NET NOT UNCACHED: the first such page, and its type
 *
 * What the closed port is needed for: without HV_IP_LINK the guest finds no such card, as its configuration space is
 * hidden (ip_pci_hide.h), but the range of BAR 0 is open to it. Behind BAR 0 is the chip's packet buffer too, and it can
 * be read there, from 10000h to 19FFFh (DS p. 297, 420). No page says how long a frame that was sent stays in it: a
 * guest that knows the place may find the one with the key.
 *
 * "DS p." is a physical page of Intel's data sheet 317694 Rev. 3.4.
 * Pure but for the reads of configuration space. Host test: lab/tests/ip_link_card_test.c. */
#ifndef HV_IP_LINK_CARD_H
#define HV_IP_LINK_CARD_H
#include "ip_net_82574.h"
#include "stock_npt_plan.h" /* StockMtrr */

/** Is it the chip whose driver this image has, and can that driver use it?
 *
 * The hypervisor maps the chip's pages with PAT type UC (ip_host_map()). That gives UC only where the MTRR type is UC
 * too; with another one the type is CD (AMD64 APM vol. 2, 24593 Rev. 3.46, physical p. 694, Table 7-11), of which the
 * table of the order of accesses, on which the driver rests, says nothing (p. 665, Table 7-4).
 * @param mtrr      of this processor. That the others have the same is asked by ask_processors().
 * @param config    the function's page in configuration space, which the firmware has mapped.
 * @param registers receives the address of BAR 0.
 * @return NULL; "NET CARD": another chip than the one of ip_net_82574.h; "NET BAR"; "NET NOT UNCACHED". */
static const char *link_card_ask(const StockMtrr *mtrr, uint64_t config, uint64_t *registers)
{
    const uint32_t id = ip_mmcfg_read(config);
    *registers = id == 0x10d38086u ? ip_net_registers(config) : 0; /* DS p. 264 */
    ip_field("HV:IP:PACKETS:CARD=", id); ip_field(":REGISTERS=", *registers); ip_out("\r\n");
    if (id != 0x10d38086u) return "NET CARD";
    if (!*registers) return "NET BAR";
    for (uint64_t at = 0; at <= IpNetRegisters; at += 0x1000) { /* the last round is for configuration space */
        const uint64_t page = at < IpNetRegisters ? *registers + at : config;
        const uint8_t type = stock_mtrr_type(mtrr, page);
        if (!(type & 7)) continue; /* bits 4:3 of a fixed range are no part of the type (APM p. 682) */
        ip_field("HV:IP:PACKETS:PAGE=", page); ip_field(":MTRR=", type); ip_out("\r\n");
        return "NET NOT UNCACHED";
    }
    return 0;
}
#endif
