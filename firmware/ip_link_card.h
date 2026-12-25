/** @file The loader takes the hypervisor's network port from the firmware's driver, and gives it back if it refuses
 * afterwards. Included by ip_loader.c only, and only with HV_IP_PACKETS = 1. The chip itself is not touched here:
 * that is ip_net_start(), behind the entry.
 *
 * Lines, once each:
 *   HV:IP:PACKETS:CARD=:ENABLED=:GONE=:BEFORE=:DRIVERS=:COMMAND=:REGISTERS=
 *       bus << 8 | device << 3 | function; the status of Attributes(); that of DisconnectController(); drivers
 *       that held the port before and behind it; the command register then; BAR 0
 *   HV:IP:PACKETS:BRIDGE=:COMMAND=
 *       for each bridge above the card, the nearest first, IpNetWay at most: its place as above, and its command
 *       register
 *   HV:IP:PACKETS:STILL=
 *       drivers that hold it behind connect_all()
 *
 * What this does not do: the guest finds no such card, as its configuration space is hidden (ip_pci_hide.h), but the
 * range of BAR 0 is closed to it only with HV_IP_LINK (ip_shut.h). Behind BAR 0 is the chip's packet buffer too, and
 * it can be read there, from 10000h to 19FFFh (DS p. 297, 420). No page says how long a frame that was sent stays in
 * it: without HV_IP_LINK a guest that knows the place may find the one with the key. And erratum 20 of the chip
 * (ip_net_82574.h) asks for L0s off at some ports above it; nobody looks at that here.
 *
 * "p." is a physical page of UEFI 2.11, "DS p." one of Intel's data sheet 317694 Rev. 3.4. */
#ifndef HV_IP_LINK_CARD_H
#define HV_IP_LINK_CARD_H
#include "ip_look_net.h"
#include "ip_net_82574.h"

static EFI_GUID link_pci_io = EFI_PCI_IO_PROTOCOL_GUID;
static IpNetList link_card_list; /* every function there is, for the way up */
/** left: the card's driver was told to go. Even one that stays may have lost what was on top of it (p. 272). */
static struct { EFI_HANDLE handle; int left; } link_card;

/** How many drivers hold the port (BY_DRIVER, p. 261); ~0: the firmware does not say. */
static uint32_t link_card_drivers(EFI_BOOT_SERVICES *services, EFI_HANDLE handle)
{
    EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *entry = 0;
    UINTN count = 0;
    uint32_t drivers = 0;
    if (services->OpenProtocolInformation(handle, &link_pci_io, &entry, &count) != EFI_SUCCESS) return ~0u;
    for (UINTN i = 0; i < count; ++i) drivers += entry[i].Attributes & EFI_OPEN_PROTOCOL_BY_DRIVER ? 1 : 0;
    if (entry) services->FreePool(entry);
    return drivers;
}

static void link_card_note(void *ctx, const IpLookFunction *f) { ip_net_note(ctx, f); }
/** Do all bridges above the card let through what is meant for it, and what it starts? Of a bridge the firmware should
 * have switched memory on; bus mastering "may be enabled by default" or as the devices behind it need it (p. 706). It
 * has been asked for both, but the page that says how (p. 732) does not say that this reaches the bridges. So they are
 * read. That the two are bits 1 and 2 of a bridge's command register too is from memory: DS p. 264 has them for the
 * card, and there is no document of a bridge here.
 * @return NULL, or "NET BRIDGE": one does not, or the way up is not clear. */
static const char *link_card_way(uint32_t place)
{
    static IpLookFunction room;
    uint32_t way[IpNetWay], bridges = 0, open = 6;
    (void)ip_look_pci(ip_card_read, 0, link_card_note, &link_card_list, &room);
    const char *cut = ip_net_way(&link_card_list, place << 8, way, &bridges);
    for (uint32_t i = 0; i < bridges; ++i) {
        const uint32_t at = link_card_list.f[way[i]].at, command = ip_card_read(0, at | 4) & 0xffff;
        ip_field("HV:IP:PACKETS:BRIDGE=", at >> 8); ip_field(":COMMAND=", command); ip_out("\r\n");
        open &= command;
    }
    return cut || open != 6 ? "NET BRIDGE" : 0;
}

/** Behind ask_hide(). The firmware is asked for memory and bus mastering while the driver is still there: it knows the
 * bridges above, and refuses if one of them cannot (p. 732). What is on top of the driver goes before the driver does
 * (p. 272). Behind that the card itself may start no transfer any more, as what the driver gave it to write to is free
 * memory now; the bridges stay as they are.
 * @param place            bus << 8 | device << 3 | function.
 * @param config           its page in configuration space, which the firmware has mapped.
 * @param registers        receives the address of BAR 0.
 * @return NULL; "NET CARD": another chip than the one of ip_net_82574.h, and its driver was left alone; "LINK IN
 *         USE": the firmware has no interface for the card, or its driver does not go; "NET BAR"; "NET BRIDGE", with
 *         the driver left alone if the firmware has said so. */
static const char *link_card_take(EFI_BOOT_SERVICES *services, uint32_t place, uint64_t config, uint64_t *registers)
{
    EFI_HANDLE *handles = 0, handle = 0;
    EFI_PCI_IO_PROTOCOL *io = 0;
    UINTN count = 0;
    if (ip_mmcfg_read(config) != 0x10d38086u) return "NET CARD"; /* DS p. 264 */
    if (services->LocateHandleBuffer(ByProtocol, &link_pci_io, 0, &count, &handles) != EFI_SUCCESS) return "LINK IN USE";
    for (UINTN i = 0; i < count && !handle; ++i) {
        UINTN segment = 0, bus = 0, device = 0, function = 0;
        if (services->HandleProtocol(handles[i], &link_pci_io, (void **)&io) == EFI_SUCCESS && io &&
            io->GetLocation(io, &segment, &bus, &device, &function) == EFI_SUCCESS && !segment &&
            (bus << 8 | device << 3 | function) == place) handle = handles[i]; /* p. 730 */
    }
    services->FreePool(handles);
    if (!handle) return "LINK IN USE";
    const uint32_t before = link_card_drivers(services, handle);
    const EFI_STATUS on = io->Attributes(io, EfiPciIoAttributeOperationEnable,
                                         EFI_PCI_IO_ATTRIBUTE_MEMORY | EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, 0);
    if (on != EFI_SUCCESS) return "NET BRIDGE";
    const EFI_STATUS gone = services->DisconnectController(handle, 0, 0);
    const uint32_t drivers = link_card_drivers(services, handle);
    link_card.handle = handle;
    link_card.left = before != 0;
    if (!drivers) (void)io->Attributes(io, EfiPciIoAttributeOperationDisable, EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, 0); /* p. 732 */
    const uint32_t command = ip_mmcfg_read(config + 4) & 0xffff;
    *registers = ip_net_registers(config);
    ip_field("HV:IP:PACKETS:CARD=", place); ip_field(":ENABLED=", on); ip_field(":GONE=", gone); ip_field(":BEFORE=", before);
    ip_field(":DRIVERS=", drivers); ip_field(":COMMAND=", command); ip_field(":REGISTERS=", *registers); ip_out("\r\n");
    if (gone != EFI_SUCCESS || drivers || command & 4) return "LINK IN USE"; /* bit 2: transfers of its own (DS p. 264) */
    return *registers ? link_card_way(place) : "NET BAR";
}

/** Behind connect_all(), which offers the port to every driver of the firmware again. Its configuration space is
 * hidden by then, so a driver should not know it as its own; whether one does is that driver's affair.
 * @return NULL, or "LINK IN USE": one holds it, or the firmware does not say. */
static const char *link_card_still(EFI_BOOT_SERVICES *services)
{
    const uint32_t drivers = link_card_drivers(services, link_card.handle);
    ip_field("HV:IP:PACKETS:STILL=", drivers); ip_out("\r\n");
    return drivers ? "LINK IN USE" : 0;
}

/** After a refusal: the firmware's drivers may have the port again, with all that was on top of them (p. 268). */
static void link_card_back(EFI_BOOT_SERVICES *services)
{
    if (link_card.left) (void)services->ConnectController(link_card.handle, 0, 0, TRUE);
    link_card.left = 0;
}
#endif
