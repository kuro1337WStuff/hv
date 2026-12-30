/** @file The loader's part of the hypervisor's own IOMMU (HV_IP_IOMMU): find the unit, ask what a refusal may still
 * answer, make room, fill the tables and check them, and close the registers and the unit's PCI function to the guest.
 * Included by ip_loader.c only. Nothing here writes to the unit: that is ip_unit_start() of ip_iommu_host.h, behind the
 * entry. The table IVRS, by which a system would look for the unit, is ip_ivrs.h's.
 *
 * In its order: unit_ask() and unit_room() before memory is taken, unit_build() with the places that it got, and
 * unit_close() on the finished nested map.
 *
 * The part of the block that is the unit's:
 *   [device table, IpIommuDeviceBytes][buffers, IpIommuBufferBytes][the page IpUnit.mark][tables of the map]
 * The look program does not count it (ip_look_block()): the room that it has for the stores of HV_TRACKS is more. An image
 * with a network port of its own (HV_UNIT_PORT) has both, and for that one the look program judges too little: ip_loader.c
 * says how much.
 *
 * Lines:
 *   HV:IP:IOMMU:UNITS=     capability blocks on PCI; AT, BASE and what was read of the first; IVRS=, the answer about
 *                          that table
 *   HV:IP:IOMMU:TABLES=    pages of the map, its ROOT and its leaves; SHUT is the page that no device reaches
 *   HV:IP:IOMMU:MEMORY:TYPE=  with a port: a memory block of that table, the first UnitMemory of them, and CUT= says how
 *                          many more there are. PORT=1: it covers the port, which does not get that memory
 *                          (ip_iommu_port_needs() in ip_iommu_ask.h). BYTES can be 1: a system may round it up (p. 309)
 *   HV:IP:IOMMU:PORT=      with a port: its DeviceID, its RINGS and their BYTES, which are all that it reaches, the ROOT of
 *                          its map, and CLOSED, how many ranges no device reaches beside the unit's registers. In the
 *                          negative port-common no port has a map: FFFFFFFF here, and PORT=0 with every memory block
 *   HV:IP:IOMMU:REFUSED=   in front of a refusal of this name, with the value that it was found at
 *   HV:IP:IOMMU:HIDDEN=    the place of the unit's function, bus << 8 | device << 3 | function; PAGE, its configuration
 *                          space in memory
 *
 * "p." is a physical page of 48882 Rev. 3.11, "APM p." one of 24593 Rev. 3.46.
 * Host test: lab/tests/ip_iommu_take_test.c, which gives what ip_loader.c has in front of this header. */
#ifndef HV_IP_IOMMU_TAKE_H
#define HV_IP_IOMMU_TAKE_H
#include "ip_iommu_host.h"
#include "ip_look.h"           /* ip_look_pci */
#include "ip_pci_hide.h"       /* IpPciHide */
#include "stock_memory_type.h" /* StockMemoryView */

#ifndef UNIT_LOAD
#define UNIT_LOAD(at) (*(const volatile uint64_t *)(uintptr_t)(at))
#endif
/** Bytes of the unit's part of the block, with so many tables. */
#define UNIT_PART(tables) (IpIommuDeviceBytes + IpIommuBufferBytes + 0x1000 + ((uint64_t)(tables) << 12))

/** What was read of the first unit. unit_build() asks once more by it, with the ranges. */
static struct {
    uint32_t units, at; /**< at: bus << 16 | device << 11 | function << 8 */
    IpLinkIommu block;
    IpIommuBlock more;
    IpIommuRegisters registers;
    IpIommuAsked asked;
} unit_found;

static void unit_see(void *ctx, const IpLookFunction *f)
{
    IpLinkIommu block;
    (void)ctx;
    if (f->reg[3] >> 16 & 0x7f) return; /* not the header of a device: its list starts elsewhere */
    const uint32_t blocks = ip_link_iommus(ip_card_read, 0, f->at, &block, 1);
    if (blocks && !unit_found.units) {
        unit_found.at = f->at;
        unit_found.block = block;
    }
    unit_found.units += blocks;
}
/** IpIommuRead, with the questions of ip_look.c. Each page is asked for by itself: the status register lies two behind
 * the others, and the hypervisor uses no third one. It maps them with PAT type UC, which gives UC only where the MTRR
 * type is UC too (APM p. 694, Table 7-11). @param ctx the StockMemoryView. */
static const char *unit_value(void *ctx, uint32_t offset, uint64_t *value)
{
    const StockMemoryView *view = ctx;
    const uint64_t at = unit_found.block.base + offset;
    if (!unit_found.block.enabled) return "NOT ENABLED";
    if (!unit_found.block.base || stock_memory_pat_index(view, at) < 0) return "NOT MAPPED";
    if (stock_mtrr_type(view->mtrr, at) & 7) return "NOT UNCACHED"; /* 4:3 are no part of the type (APM p. 682) */
    *value = UNIT_LOAD(at);
    return 0;
}
/** The line of a refusal. @return its name, NULL for none. */
static const char *unit_said(IpIommuAnswer a)
{
    if (!a.why) return 0;
    ip_out("HV:IP:IOMMU:REFUSED="); ip_out(a.why);
    if (a.name) { ip_out(":"); ip_out(a.name); ip_field("=", a.value); }
    ip_out("\r\n");
    return a.why;
}

#if HV_UNIT_PORT
enum { UnitMemory = 8 /**< lines about memory blocks */ };
/** IpIvrsSee of unit_ask(): a line for each of the first UnitMemory blocks. @param ctx counts all of them. */
static void unit_memory(void *ctx, const IpIvrsItem *i)
{
    uint32_t *blocks = ctx;
    if (i->kind != IpIvrsMemory || ++*blocks > UnitMemory) return;
    ip_field("HV:IP:IOMMU:MEMORY:TYPE=", i->type); ip_field(":PA=", i->base); ip_field(":BYTES=", i->bytes);
    ip_field(":FLAGS=", i->flags); ip_field(":FIRST=", i->first); ip_field(":LAST=", i->last);
    ip_field(":PORT=", (uint64_t)ip_iommu_covers(i, unit_found.asked.port)); ip_out("\r\n");
}

/** Ranges that no device reaches: the page for the test, the memory ranges of the closed port and of the bridge above it,
 * and the configuration space in memory of each of these two and of the unit. A device that could write to the port's
 * registers could give the chip other rings. Its own map would still hold it, so this is a second fence. Whether a request
 * to configuration space in memory is routed at all is not known; to close it costs little. */
static uint32_t unit_closeds(const IpShut *s) { return 1 + s->ranges + s->places + 1; }
_Static_assert(1 + IpShutRanges + IpShutPlaces + 1 == IpIommuClosedMost, "each of them has its place in the demand");
#endif

/** May the hypervisor take the unit? All that can be asked without memory.
 * @param hwcr    of this processor; bit 20 is IoCfgGpFault, with which the ports of configuration space fault.
 * @param svm_edx CPUID Fn8000_000A_EDX; bit 7 is DecodeAssists.
 * @param view    of this processor. That the others have the same MTRRs is asked by ask_processors().
 * @param port    with HV_UNIT_PORT: the place of the port that was found, which is the DeviceID of its requests if the table
 *                has no alias for it.
 * @param d       zeroed. Its first part is written.
 * @return NULL; "CF8 FAULTS"; "ADMIT NO DECODE ASSISTS": a lost write could not be told from another (ip_mov_store.h);
 *         "HOST PAT": the pages would not be UC; those of ip_iommu_ask(), the machine without a unit first, NO IOMMU. */
static const char *unit_ask(uint64_t hwcr, uint32_t svm_edx, const StockMemoryView *view, uint64_t rsdp,
#if HV_UNIT_PORT
                            FirmwareMap *map, uint32_t port, IpIommuDemand *d)
#else
                            FirmwareMap *map, IpIommuDemand *d)
#endif
{
    static IpLookFunction function;
    IpIommuAsked *q = &unit_found.asked;
    if (hwcr >> 20 & 1) return "CF8 FAULTS";
    if (!(svm_edx >> 7 & 1)) return "ADMIT NO DECODE ASSISTS";
    if (view->pat >> 24 & 7) return "HOST PAT";
    (void)ip_look_pci(ip_card_read, 0, unit_see, 0, &function);
    if (unit_found.units) {
        unit_found.more = ip_iommu_block(ip_card_read, 0, unit_found.at, unit_found.block.capability);
        ip_iommu_registers(unit_value, (void *)view, unit_found.more.head, &unit_found.registers);
    }
    q->units = unit_found.units;
    q->id = unit_found.at >> 8;
    q->block = unit_found.block;
    q->head = unit_found.more.head;
    q->registers = &unit_found.registers;
#if HV_UNIT_PORT
    q->port = port;
#else
    q->port = IP_IOMMU_NO_PORT;
#endif
    q->ivrs = ip_acpi_find(rsdp, acpi_at, map, "IVRS", &q->table, &q->len);
    ip_field("HV:IP:IOMMU:UNITS=", unit_found.units); ip_field(":AT=", unit_found.at);
    ip_field(":BASE=", unit_found.block.base);
    ip_field(":CONTROL=", unit_found.registers.control); ip_field(":EFR=", unit_found.registers.features);
    ip_field(":MISC=", unit_found.more.misc); ip_out(":IVRS="); ip_out(q->ivrs ? q->ivrs : "OK"); ip_out("\r\n");
#if HV_UNIT_PORT
    if (!q->ivrs) {
        uint32_t blocks = 0, where;
        (void)ip_ivrs_walk(q->table, q->len, unit_memory, &blocks, &where); /* a damaged table is refused below */
        if (blocks > UnitMemory) { ip_field("HV:IP:IOMMU:MEMORY:CUT=", blocks - UnitMemory); ip_out("\r\n"); }
    }
#endif
    return unit_said(ip_iommu_ask(q, &unit_found.more, d));
}

/** How many tables does the unit need, and how many the nested map? Both lie in the block and make it longer, and a
 * longer block needs more of either, so both are asked until nothing changes. They only grow, by a table for 2 MiB.
 * The registers are closed page by page, but lie on their size (IOMMU BASE), so within one leaf of 2 MiB: that is one
 * place more for ip_map_leaf() to cut. The page of the unit's function is the second.
 * @param fixed  bytes of the block without the unit's part and the nested tables.
 * @param shut, cuts with HV_UNIT_PORT: what is closed around the port, and the places at which that cuts the nested map
 *               (shut_cuts()).
 * @param rings  likewise: bytes of its rings.
 * @param tracking likewise: pages of nested tables that the tracking has for itself. They are hidden with the block, so
 *               both questions count them, and they come on top of the answer.
 * @param tables, nested receive the pages.
 * @return NULL; a name of ip_map_pages() or ip_iommu_pages(). */
static const char *unit_room(const IpMapCpu *memory, uint64_t fixed, const IpIommuDemand *d,
#if HV_UNIT_PORT
                             const IpShut *shut, uint32_t cuts, uint64_t rings, uint32_t tracking,
#endif
                             uint32_t *tables, uint32_t *nested)
{
#if HV_UNIT_PORT
    const uint64_t low = 0x1000 + ((uint64_t)tracking << 12);
    const uint32_t places = IpMapLaterPlaces + 2 + cuts, closeds = unit_closeds(shut);
#else
    const uint64_t low = 0x1000; /* the hidden page below 1 MiB */
    enum { places = IpMapLaterPlaces + 2, closeds = 1, rings = 0 };
#endif
    uint32_t before;
    const char *why;
    *tables = 0;
    do {
        before = *tables;
        why = ip_map_pages(memory, fixed + low + UNIT_PART(before), 2, places, nested);
        if (!why) why = ip_iommu_pages(d->misc, fixed + low + 0x1000 + ((uint64_t)*nested << 12), 2, closeds, rings, tables);
    } while (!why && *tables != before);
#if HV_UNIT_PORT
    *nested += tracking;
#endif
    return why;
}

/** Fill the unit's part of the block and hold it against the demand.
 * @param u      zeroed.
 * @param d      of unit_ask().
 * @param hidden the two ranges of the nested map.
 * @param at     the unit's part, UNIT_PART(tables) bytes of the first range.
 * @param shut   a page of ordinary memory that no device gets to.
 * @param h      with HV_UNIT_PORT: what is closed around the port, the unit's place, and `memory`.
 * @param rings, rings_bytes likewise: whole pages of the first hidden range, all that the port gets to, for reading and
 *               writing: the chip writes into both rings that it has done something.
 * @return NULL; those of ip_iommu_ask() about the ranges, ip_iommu_build() and ip_iommu_check(). */
static const char *unit_build(IpUnit *u, const IpIommuDemand *d, const IpMapHidden hidden[2], uint64_t at,
#if HV_UNIT_PORT
                              uint32_t tables, uint64_t shut, const IpPciHide *h, uint64_t rings, uint64_t rings_bytes)
#else
                              uint32_t tables, uint64_t shut)
#endif
{
    IpIommuDemand *own = &u->demand;
    __movsb((unsigned char *)own, (const unsigned char *)d, sizeof *own); /* no memcpy in the images */
    own->hiddens = 2;
    own->hidden[0] = hidden[0];
    own->hidden[1] = hidden[1];
    own->closeds = 1;
    own->closed[0].start = shut;
    own->closed[0].bytes = 0x1000;
#if HV_UNIT_PORT
    const IpShut *s = &h->shut;
    IpIommuRange *closed = &own->closed[1];
    for (uint32_t i = 0; i < s->ranges; ++i, ++closed) {
        closed->start = s->range[i].base;
        closed->bytes = s->range[i].bytes;
    }
    for (uint32_t i = 0; i < s->places; ++i, ++closed) { /* all eight functions, or the only one: ip_shut_way() */
        uint32_t function = 0;
        while (!(s->place[i].functions >> function & 1)) ++function;
        closed->start = ip_pci_page(h, s->place[i].at | function);
        closed->bytes = s->place[i].functions == 0xff ? 0x8000 : 0x1000;
    }
    closed->start = ip_pci_page(h, h->unit & 0xffff);
    closed->bytes = 0x1000;
    own->closeds = unit_closeds(s);
    own->rings.start = rings;
    own->rings.bytes = rings_bytes;
#endif
    own->devices = at;
    own->buffers = at + IpIommuDeviceBytes;
    u->at = at;
    u->bytes = UNIT_PART(tables);
    u->mark = own->buffers + IpIommuBufferBytes;
    StockNptPool pool = {(UINT64 *)(u->mark + 0x1000), u->mark + 0x1000, tables, 0};
    IpIommuAnswer a = ip_iommu_ask(&unit_found.asked, &unit_found.more, own);
    if (!a.why) a = ip_iommu_no(ip_iommu_build(own, &pool, (uint64_t *)own->devices), "TABLES", tables);
    if (!a.why) a = ip_iommu_check(own, ip_unit_page, u, &u->seen);
    if (a.why) return unit_said(a);
    ip_field("HV:IP:IOMMU:TABLES=", u->seen.tables); ip_field(":ROOT=", u->seen.root);
    ip_field(":4K=", u->seen.leaves[0]); ip_field(":2M=", u->seen.leaves[1]); ip_field(":1G=", u->seen.leaves[2]);
    ip_field(":MARK=", u->mark); ip_field(":SHUT=", shut); ip_out("\r\n");
#if HV_UNIT_PORT
    ip_field("HV:IP:IOMMU:PORT=", own->port); ip_field(":RINGS=", own->rings.start); ip_field(":BYTES=", own->rings.bytes);
    ip_field(":ROOT=", u->seen.port_root); ip_field(":CLOSED=", own->closeds); ip_out("\r\n");
#endif
    return 0;
}

/** One page of the guest leads to the page of ones. @return NULL; a name of ip_map_leaf(). */
static const char *unit_ones(IpMap *map, const uint8_t *ones, uint64_t at)
{
    UINT64 *slot;
    BOOLEAN flush = FALSE; /* nobody has used the map yet */
    const char *why = ip_map_leaf(map, at, &slot, &flush);
    if (!why) *slot = (uint64_t)ones | 0x25 | STOCK_NPT_NX; /* P, U/S, A: read-only, no code */
    return why;
}
/** The unit's registers lead to the page of ones, as the pages of hidden devices do (hide_build()), for a guest that
 * could write there would switch the unit off. So does the configuration space of its function, by which a system would
 * find it; the way over the ports is ip_pci_port()'s. Behind ip_map_check(), which knows nothing of this.
 * @param ones a page of the hypervisor.
 * @param h    with `unit` and `memory`.
 * @return NULL; a name of ip_map_leaf(). */
static const char *unit_close(IpMap *map, uint8_t *ones, const IpIommuDemand *d, const IpPciHide *h)
{
    const uint64_t page = ip_pci_page(h, h->unit & 0xffff);
    __stosb(ones, 0xff, 0x1000);
    __wbinvd(); /* the guest reads the page as UC: nothing of it may wait in a cache (APM p. 695) */
    const char *why = unit_ones(map, ones, page);
    for (uint64_t at = 0; at < ip_iommu_bytes(d->features) && !why; at += 0x1000) why = unit_ones(map, ones, d->registers + at);
    if (!why) { ip_field("HV:IP:IOMMU:HIDDEN=", h->unit & 0xffff); ip_field(":PAGE=", page); ip_out("\r\n"); }
    return why;
}
#endif
