/** @file The guest that looks for a device which ip_shut.h has closed, and tries what
 * ip_shut_moves.h watches. Included by ip_fixture.c only, with HV_IP_LINK from 2 on.
 *
 * Only the place of the device is the hypervisor's answer. Its ranges, the bridges above it and the
 * list of the machine's functions are the firmware's, taken before ExitBootServices. So a rule that has
 * closed too little or too much shows.
 *
 * Each processor makes these checks, and each has a stop of its name:
 *   FIXTURE LINK RANGE   a range of the device or of the closed bridge does not read as ones
 *   FIXTURE LINK PORT    an I/O port of the device does not read as ones. It is only read: one that answers is
 *                        found without touching the chip
 *   FIXTURE LINK BRIDGE  the closed bridge answers, or a function that is not closed does not. That of the hypervisor's
 *                        own IOMMU counts as closed
 *   FIXTURE LINK BUSES   a write to a visible bridge had no exit, or a register is not what was written
 *   FIXTURE LINK BASE    a write of C001_0058h had no exit, or it faulted
 *   FIXTURE LINK SLEEP   an access to the upper byte of PM1 control had no exit, or changed something
 *   FIXTURE LINK COUNT   something has an exit each time that has to have none
 * A check that has nothing to look at is no success:
 *   FIXTURE LINK NO BRIDGE   no visible bridge is above the device, so no write to one was watched. It
 *                            comes in the place of FIXTURE DONE, behind everything else, and at once in
 *                            the images that are about such a write
 *   FIXTURE LINK NO SCRATCH  no visible bridge keeps a cache line size, so nothing shows that a write by
 *                            memory is carried out
 *   FIXTURE LINK PM1B        the FADT names a second PM1 control register that is no port
 *   FIXTURE LINK NO PORTS    in the image that is about them the device has no I/O ports. PORTS=0 in the others
 * A machine without a second one is no stop, for the FADT says so with a zero in both fields (ACPI 6.6
 * pp. 185, 189): PM1B=0.
 * All values written are the old ones, but for the cache line size of a bridge, which is put back. It is
 * used for a write only if it is a power of two (XIO2001 data sheet SCPS212J, physical p. 47), and what
 * is written here for a moment is none.
 *
 * Lines, once for each processor:
 *   IP:FIXTURE:LINK:RANGES=:BRIDGES=:FUNCTIONS=:SCRATCH=:WATCHED=:PM1B=:PORTS=
 *       BRIDGES are the visible ones on the way, SCRATCH those whose cache line size can be written,
 *       WATCHED the exits of the writes, PORTS the device's I/O ports that were read
 *   IP:FIXTURE:LINK:READS=:EXITS=:LOWER=
 *       what normal running costs: reads of each kind, and their exits. LOWER are those of as many writes
 *       to the lower byte of PM1 control. Both are 0 unless a kick or an NMI came between
 *
 * From HV_IP_LINK 8 on the guest then does what is forbidden, on the last processor while the others
 * run. A single one does it itself, and there by the other way where there are two: by memory and not
 * by port, with the 32-bit waking vector and not the 64-bit one. */
#ifndef HV_IP_FIXTURE_LINK_H
#define HV_IP_FIXTURE_LINK_H
#include <Protocol/DevicePath.h>
#include <Protocol/PciIo.h>
#include "ip_fixture_aml.h"
#include "ip_pci_way.h" /* ip_mmcfg_write8() and its like */

extern void fx_link_base(void), fx_link_base_move(void); /* ip_fixture_link.asm */

enum { LinkFunctions = 256, LinkPages = 64, LinkReads = 1000, LinkSlpEn = 0x2000, LinkGblRls = 4, LinkScratch = 0x0c };
static struct {
    uint32_t functions, ways, ranges, ports;
    uint16_t function[LinkFunctions]; /* places */
    uint16_t way[IpNetWay];           /* the bridges above the device, the nearest first */
    IpNetRange range[IpShutRanges];
    IpNetRange port[6];               /* the device's I/O ports, one range for each BAR at most */
    IpLinkSleep sleep;
    uint8_t type[2];                  /* SLP_TYP for S5 */
} seen;
static uint64_t link_mark, link_watched;

/* ---- what the firmware knows ---- */
/** Bytes of a device path before its end node (UEFI pp. 344, 345); 0 for one that has no end. */
static uint32_t link_path(const uint8_t *path)
{
    for (uint32_t at = 0; path && at < 0x1000;) {
        const uint32_t bytes = path[at + 2] | (uint32_t)path[at + 3] << 8;
        if (path[at] == 0x7f) return at;
        if (bytes < 4) return 0;
        at += bytes;
    }
    return 0;
}
/** The firmware's interface to a function of segment 0.
 * @param place receives where it is. @return NULL for another segment. */
static EFI_PCI_IO_PROTOCOL *link_io(EFI_HANDLE handle, uint32_t *place)
{
    static EFI_GUID guid = EFI_PCI_IO_PROTOCOL_GUID;
    EFI_PCI_IO_PROTOCOL *io = 0;
    UINTN segment = 0, bus = 0, device = 0, function = 0;
    if (bs->HandleProtocol(handle, &guid, (void **)&io) != EFI_SUCCESS || !io ||
        io->GetLocation(io, &segment, &bus, &device, &function) != EFI_SUCCESS || segment) return 0;
    *place = (uint32_t)(bus << 8 | device << 3 | function);
    return io;
}
static void link_take_ranges(EFI_PCI_IO_PROTOCOL *io, uint64_t top)
{
    static IpNetRange range[IpNetRanges];
    for (UINT8 bar = 0; bar < 6; ++bar) {
        void *list = 0;
        uint32_t count = 0;
        const EFI_STATUS said = io->GetBarAttributes(io, bar, 0, &list);
        if (said == EFI_UNSUPPORTED) continue; /* there is no such BAR (UEFI p. 734) */
        if (said != EFI_SUCCESS || ip_net_ranges(list, range, &count)) stop("FIXTURE LINK BAR");
        for (uint32_t i = 0; i < count; ++i) {
            if (range[i].kind == 1 && range[i].bytes) {
                if (seen.ports == 6 || range[i].base > 0xffff || range[i].bytes > 0x10000 - range[i].base ||
                    (range[i].base | range[i].bytes) & 3) stop("FIXTURE LINK BAR");
                seen.port[seen.ports++] = range[i];
                continue;
            }
            if (range[i].kind || !range[i].bytes) continue;
            if (seen.ranges == IpShutRanges) stop("FIXTURE LINK BAR");
            if (range[i].base >= top || range[i].bytes > top - range[i].base) stop("FIXTURE PCI MEMORY TOP");
            seen.range[seen.ranges++] = range[i];
        }
        if (list) bs->FreePool(list);
    }
}
/** While the firmware lives, behind find_pci().
 * @param top all below it will be mapped. */
static void find_link(uint64_t rsdp, uint64_t top)
{
    static EFI_GUID io_guid = EFI_PCI_IO_PROTOCOL_GUID, path_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    static uint32_t length[IpNetWay];
    const uint8_t *own = 0, *fadt = 0;
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    uint32_t own_bytes = 0, place, len = 0;
    if (bs->LocateHandleBuffer(ByProtocol, &io_guid, 0, &count, &handles) != EFI_SUCCESS) stop("FIXTURE LINK NO PCI IO");
    for (UINTN i = 0; i < count; ++i) {
        EFI_PCI_IO_PROTOCOL *io = link_io(handles[i], &place);
        if (!io) continue;
        if (seen.functions == LinkFunctions) stop("FIXTURE LINK FUNCTIONS");
        seen.function[seen.functions++] = (uint16_t)place;
        if (place != pci.device[0]) continue;
        link_take_ranges(io, top);
        if (bs->HandleProtocol(handles[i], &path_guid, (void **)&own) == EFI_SUCCESS) own_bytes = link_path(own);
    }
    if (!own_bytes || !seen.ranges) stop("FIXTURE LINK DEVICE");
    /* A bridge above it: its path is the beginning of the device's (UEFI p. 346). */
    for (UINTN i = 0; i < count; ++i) {
        const uint8_t *path = 0;
        uint32_t same = 0, n = seen.ways;
        if (!link_io(handles[i], &place) || bs->HandleProtocol(handles[i], &path_guid, (void **)&path) != EFI_SUCCESS) continue;
        const uint32_t bytes = link_path(path);
        while (same < bytes && same < own_bytes && path[same] == own[same]) ++same;
        if (!bytes || same != bytes || bytes >= own_bytes) continue;
        if (seen.ways == IpNetWay) stop("FIXTURE LINK DEVICE");
        for (; n && length[n - 1] < bytes; --n) {
            length[n] = length[n - 1];
            seen.way[n] = seen.way[n - 1];
        }
        length[n] = bytes;
        seen.way[n] = (uint16_t)place;
        ++seen.ways;
    }
    for (UINTN i = 0; i < count && !HV_IP_LINK_SHARED && seen.ways; ++i) {
        EFI_PCI_IO_PROTOCOL *io = link_io(handles[i], &place);
        if (io && place == seen.way[0]) link_take_ranges(io, top);
    }
    bs->FreePool(handles);
    if (ip_acpi_find(rsdp, acpi_at, 0, "FACP", &fadt, &len) || ip_link_sleep(fadt, len, acpi_at, 0, &seen.sleep) ||
        seen.sleep.control[0].space != 1 || seen.sleep.facs + 64 > top) stop("FIXTURE LINK FADT");
#if HV_IP_LINK == 11
    /* The 64-bit field where it is not zero (ACPI 6.6 pp. 183, 188). */
    const uint64_t wide = len >= 148 ? stock_smp_le64(fadt + 140) : 0;
    const uint8_t *dsdt = (const uint8_t *)(wide ? wide : stock_smp_le32(fadt + 40));
    const uint32_t bytes = dsdt ? stock_smp_le32(dsdt + 4) : 0;
    if (bytes <= 36 || !ip_fixture_s5(dsdt + 36, bytes - 36, seen.type)) stop("FIXTURE LINK S5");
#endif
}

/* ---- the checks ---- */
/** Exits of this processor between the two calls. The second question is one itself. */
static void link_begin(void) { link_mark = ask(IpAskExits); }
static uint64_t link_exits(void) { return ask(IpAskExits) - link_mark - 1; }
/** At least `least` exits, or a stop. */
static void link_need(const char *name, uint64_t least, uint64_t at)
{
    const uint64_t exits = link_exits();
    link_watched += exits;
    if (exits >= least) return;
    field("IP:FIXTURE:LINK:AT=", at); field(":EXITS=", exits); ip_say("\r\n");
    stop(name);
}
static uint32_t link_control(unsigned n) { return (uint32_t)seen.sleep.control[n].address; }
static uint32_t link_first(void) { return HV_IP_LINK_SHARED ? 0 : 1; } /* the first visible one in `way` */

static void link_ones(uint64_t at)
{
    const uint32_t got = ip_mmcfg_read(at);
    if (got == 0xffffffffu && *(volatile uint16_t *)(at + 2) == 0xffff && *(volatile uint8_t *)(at + 1) == 0xff) return;
    field("IP:FIXTURE:LINK:AT=", at); field(":GOT=", got); ip_say("\r\n");
    stop("FIXTURE LINK RANGE");
}
/** Reads before the first write: a device that answers is found without touching it. */
static void link_ranges(void)
{
    for (unsigned round = 0; round < 2; ++round)
        for (uint32_t i = 0; i < seen.ranges; ++i) {
            const uint64_t base = seen.range[i].base, last = base + seen.range[i].bytes - 8;
            for (uint64_t n = 0; n <= LinkPages; ++n) {
                const uint64_t at = n < LinkPages && base + n * 0x1000 < last ? base + n * 0x1000 : last;
                link_ones(at);
                if (round) {
                    ip_mmcfg_write32(at, (uint32_t)n);
                    ip_mmcfg_write16(at + 2, (uint32_t)n);
                    ip_mmcfg_write8(at + 1, (uint32_t)n);
                    *(volatile uint64_t *)at = n;
                    link_ones(at);
                }
                if (at == last) break;
            }
        }
}
/** @return how many were read. */
static uint32_t link_ports(void)
{
    uint32_t ports = 0;
    for (uint32_t i = 0; i < seen.ports; ++i)
        for (uint32_t n = 0; n < seen.port[i].bytes; n += 4, ports += 4) {
            const uint16_t at = (uint16_t)(seen.port[i].base + n);
            const uint32_t got = __indword(at);
            if (got == 0xffffffffu) continue;
            field("IP:FIXTURE:LINK:AT=", at); field(":GOT=", got); ip_say("\r\n");
            stop("FIXTURE LINK PORT");
        }
    return ports;
}
static void link_functions(void)
{
    for (uint32_t i = 0; i < seen.functions; ++i) {
        const uint32_t place = seen.function[i], id = ip_mmcfg_read(ip_pci_page(&pci, place)), by_port = pci_port(place, 0);
        const int closed = (place & 0xfff8) == pci.device[0] || (seen.ways && !HV_IP_LINK_SHARED && place == seen.way[0]) ||
                           PCI_UNIT(place);
        if ((id == 0xffffffffu) != closed || by_port != id) pci_wrong("FIXTURE LINK BRIDGE", place, 0, id);
    }
}
/** @return visible bridges whose cache line size can be written. By port first: if it does not hold
 * there, this machine cannot show that a write by memory is carried out. */
static uint32_t link_buses(void)
{
    uint32_t scratch = 0;
    for (uint32_t i = link_first(); i < seen.ways; ++i) {
        const uint32_t place = seen.way[i];
        const uint64_t page = ip_pci_page(&pci, place);
        const uint32_t buses = ip_mmcfg_read(page + IpShutBuses), line = ip_mmcfg_read(page + LinkScratch) & 0xff;
        const uint32_t one = line ^ 0xff, two = line ^ 0x55; /* no power of two if `line` is one or 0 */
        for (uint32_t bytes = 1; bytes <= 4; bytes *= 2)
            for (uint32_t n = 0; n < 4; n += bytes) {
                link_begin();
                IP_WAY_WRITE(page + IpShutBuses + n, bytes, buses >> 8 * n);
                link_need("FIXTURE LINK BUSES", 1, page + IpShutBuses + n);
            }
        if (pci_port(place, IpShutBuses) != buses) pci_wrong("FIXTURE LINK BUSES", place, IpShutBuses, buses);
        __outdword(IpPciData, buses);
        if (ip_mmcfg_read(page + IpShutBuses) != buses) pci_wrong("FIXTURE LINK BUSES", place, IpShutBuses, buses);
        (void)pci_port(place, LinkScratch);
        __outbyte(IpPciData, (uint8_t)one);
        if (__inbyte(IpPciData) == one) {
            ip_mmcfg_write8(page + LinkScratch, two);
            if ((ip_mmcfg_read(page + LinkScratch) & 0xff) != two) pci_wrong("FIXTURE LINK BUSES", place, LinkScratch, line);
            ++scratch;
        }
        ip_mmcfg_write8(page + LinkScratch, line);
    }
    return scratch;
}
static void link_base(void)
{
    link_begin();
    const int vector = fx_try(fx_link_base);
    link_need("FIXTURE LINK BASE", 1, 0xc0010058u);
    if (!vector) return;
    field("IP:FIXTURE:LINK:VECTOR=", (uint64_t)vector); ip_say("\r\n");
    stop("FIXTURE LINK BASE");
}
static void link_sleep(void)
{
    for (unsigned n = 0; n < 2 && seen.sleep.control[n].space == 1; ++n) {
        const uint16_t port = (uint16_t)link_control(n);
        link_begin();
        const uint16_t value = __inword(port), same = value & ~(LinkSlpEn | LinkGblRls);
        __outword(port, same);
        __outbyte((uint16_t)(port + 1), (uint8_t)(same >> 8));
        link_need("FIXTURE LINK SLEEP", 3, port);
        if (__inword(port) != value) stop("FIXTURE LINK SLEEP");
    }
}
/** What has to have no exit. A kick or an NMI may add a few; a kind that exits adds one for each time. */
static void link_count(void)
{
    const uint16_t port = (uint16_t)link_control(0);
    const uint8_t low = __inbyte(port) & ~LinkGblRls;
    link_begin();
    for (unsigned i = 0; i < LinkReads; ++i) {
        (void)ip_mmcfg_read(seen.range[0].base);
        (void)ip_mmcfg_read(ip_pci_page(&pci, seen.way[seen.ways ? seen.ways - 1 : 0]) + IpShutBuses);
        (void)__readmsr(0xc0010058u);
        (void)__inbyte(port);
    }
    const uint64_t exits = link_exits();
    link_begin();
    for (unsigned i = 0; i < LinkReads; ++i) __outbyte(port, low);
    const uint64_t lower = link_exits();
    field("IP:FIXTURE:LINK:READS=", LinkReads); field(":EXITS=", exits); field(":LOWER=", lower); ip_say("\r\n");
    if (exits >= LinkReads || lower >= LinkReads) stop("FIXTURE LINK COUNT");
}
static uint32_t link_visible(void) { return seen.ways > link_first() ? seen.ways - link_first() : 0; }
/** How a run ends in which every check has passed. */
static const char *link_done(void) { return link_visible() ? "FIXTURE DONE" : "FIXTURE LINK NO BRIDGE"; }
static void check_link(void)
{
    const uint32_t visible = link_visible();
    if ((HV_IP_LINK == 5 || HV_IP_LINK == 8) && !visible) stop("FIXTURE LINK NO BRIDGE"); /* nothing to show it with */
    if (seen.sleep.control[1].address && seen.sleep.control[1].space != 1) stop("FIXTURE LINK PM1B");
    if (HV_IP_LINK_START == 3 && !seen.ports) stop("FIXTURE LINK NO PORTS");
    link_watched = 0;
    link_ranges();
    const uint32_t ports = link_ports();
    link_functions();
    const uint32_t scratch = link_buses();
    if (visible && !scratch) stop("FIXTURE LINK NO SCRATCH");
    link_base();
    link_sleep();
    field("IP:FIXTURE:LINK:RANGES=", seen.ranges); field(":BRIDGES=", visible); field(":FUNCTIONS=", seen.functions);
    field(":SCRATCH=", scratch); field(":WATCHED=", link_watched); field(":PM1B=", link_control(1)); field(":PORTS=", ports);
    ip_say("\r\n");
    link_count();
}

/* ---- what is forbidden ---- */
#if HV_IP_LINK >= 8
static const char *const link_kept = HV_IP_LINK == 8 ? "FIXTURE LINK BUSES" : HV_IP_LINK == 9 ? "FIXTURE LINK BASE" : "FIXTURE LINK SLEEP";
static volatile uint32_t link_go; /* the number of the processor that does it */
static void link_forbidden(void)
{
#if HV_IP_LINK == 8
    const uint32_t place = seen.way[seen.ways - 1];
    const uint32_t buses = pci_port(place, IpShutBuses) ^ 0x010000; /* the last bus behind the bridge */
    if (cpus > 1) __outdword(IpPciData, buses);
    else ip_mmcfg_write8(ip_pci_page(&pci, place) + IpShutBuses + 2, buses >> 16);
#elif HV_IP_LINK == 9
    (void)fx_try(fx_link_base_move);
#else
#if HV_IP_LINK == 10 /* 12 and 24: the waking vectors (ACPI 6.6 pp. 198, 199) */
    if (cpus > 1) *(volatile uint64_t *)(seen.sleep.facs + 24) = start_page;
    else *(volatile uint32_t *)(seen.sleep.facs + 12) = 0x1000;
#endif
    for (unsigned n = 0; n < 2 && seen.sleep.control[n].space == 1; ++n) { /* PM1a first (ACPI 6.6 p. 579) */
        const uint16_t port = (uint16_t)link_control(n);
        __outword(port, (uint16_t)((__inword(port) & ~(0x1c00 | LinkGblRls)) | seen.type[n] << 10 | LinkSlpEn));
    }
#endif
}
/** By the first processor, behind all checks. @return after ten seconds in which nothing stopped it. */
static void link_forbid(void)
{
    field("IP:FIXTURE:LINK:FORBIDDEN=", HV_IP_LINK); field(":BY=", cpus - 1); ip_say("\r\n");
    if (cpus > 1) link_go = cpus - 1;
    else link_forbidden();
    for (const uint64_t begin = ask(IpAskClock); ask(IpAskClock) - begin < units(10000);) _mm_pause();
}
#endif
#endif
