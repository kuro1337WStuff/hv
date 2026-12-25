/** @file The one place where the loader takes the hypervisor's device from the firmware's driver, and where it gives it
 * back if it refuses afterwards. For the network port that takes orders (HV_IP_PACKETS = 1) and for the device that is
 * closed to the guest (HV_IP_LINK) alike. Included by ip_loader.c only, because it changes the machine: behind every
 * question that can refuse, and what is asked of the chip itself is asked before (ip_link_card.h).
 *
 * Behind port_take()
 *  - no driver and no program holds the device, and it starts no transfer: what its driver gave it to write to is free
 *    memory now, and soon the guest's;
 *  - it answers in its memory ranges, also if the driver has switched that off (observed on VMware nested SVM: the
 *    command register was 0). The hypervisor's own driver needs its registers, and only a device that answers shows
 *    whether its ranges are closed: another one reads as ones for everybody;
 *  - it does not answer at I/O ports;
 *  - the bridges above let through what is meant for it, and what it starts;
 *  - for the chip of ip_net_82574.h L0s is off at the port directly above (ip_net_above.h says why).
 * The device's command register is judged and not the firmware's answers to the requests for it, for EFI_UNSUPPORTED is
 * an allowed one (p. 732).
 *
 * Lines, once each:
 *   HV:IP:PORT:TAKEN=:ENABLED=:GONE=:TOLD=:BEFORE=:HELD=:WAS=:COMMAND=
 *       bus << 8 | device << 3 | function; the firmware's answers to the request for memory and bus mastering, to the
 *       disconnection, and to the question who holds it; how many did before and behind it, ~0: the firmware does not
 *       say; the command register before and behind it
 *   HV:IP:PORT:BRIDGE=:COMMAND=
 *       for each bridge above, the nearest first, IpNetWay at most: its place as above, and its command register
 *   HV:IP:PORT:WAY=:LINK=:L0S=
 *       OK or the name of the refusal; where Link Control of the port directly above is, 0: there is none; 1: L0s was
 *       on there
 *   HV:IP:PORT:STILL=
 *       how many hold it in front of the boot manager
 *
 * "p." is a physical page of UEFI 2.11. Host test on a firmware made there: lab/tests/ip_port_take_test.c. */
#ifndef HV_IP_PORT_TAKE_H
#define HV_IP_PORT_TAKE_H
#include "ip_look_net.h"
#include "ip_net_above.h"
#ifndef PORT_L0S_WRITE /* a host test has no ports */
#define PORT_L0S_WRITE ip_net_port_write
#endif

enum { /* the command register: 82574 data sheet 317694 Rev. 3.4, physical p. 264 */
    PortIo = 1,     /**< bit 0: the function answers at its I/O ports */
    PortMemory = 2, /**< bit 1: it answers in its memory ranges */
    PortMaster = 4  /**< bit 2: it may start transfers */
};
static EFI_GUID port_pci_io = EFI_PCI_IO_PROTOCOL_GUID;
/** left: its driver was told to go. Even one that stays may have lost what was on top of it (p. 272). */
static struct { EFI_HANDLE handle; int left; IpNetAbove above; } port_taken;
static uint32_t port_command(uint32_t at) { return ip_card_read(0, at << 8 | 4) & 0xffff; }

/** How many hold the device: a driver, or a program that wants it for itself (BY_DRIVER, EXCLUSIVE; p. 261).
 * @param told receives the firmware's answer.
 * @return ~0: the firmware does not say. */
static uint32_t port_holders(EFI_BOOT_SERVICES *services, EFI_HANDLE handle, EFI_STATUS *told)
{
    EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *entry = 0;
    UINTN count = 0;
    uint32_t held = 0;
    *told = services->OpenProtocolInformation(handle, &port_pci_io, &entry, &count);
    if (*told != EFI_SUCCESS) return ~0u;
    for (UINTN i = 0; i < count; ++i)
        held += entry[i].Attributes & (EFI_OPEN_PROTOCOL_BY_DRIVER | EFI_OPEN_PROTOCOL_EXCLUSIVE) ? 1 : 0;
    if (entry) services->FreePool(entry);
    return held;
}

/** The firmware's interface to one function of segment 0 (p. 730).
 * @param handle receives its handle. @return NULL: it has none. */
static EFI_PCI_IO_PROTOCOL *port_find(EFI_BOOT_SERVICES *services, uint32_t at, EFI_HANDLE *handle)
{
    EFI_PCI_IO_PROTOCOL *io = 0, *found = 0;
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    if (services->LocateHandleBuffer(ByProtocol, &port_pci_io, 0, &count, &handles) != EFI_SUCCESS) return 0;
    for (UINTN i = 0; i < count && !found; ++i) {
        UINTN segment = 0, bus = 0, device = 0, function = 0;
        if (services->HandleProtocol(handles[i], &port_pci_io, (void **)&io) != EFI_SUCCESS || !io ||
            io->GetLocation(io, &segment, &bus, &device, &function) != EFI_SUCCESS || segment ||
            (bus << 8 | device << 3 | function) != at) continue;
        found = io;
        *handle = handles[i];
    }
    services->FreePool(handles);
    return found;
}

static void port_note(void *ctx, const IpLookFunction *f) { ip_net_note(ctx, f); }
/** The bridges above, and L0s. @return NULL, "NET BRIDGE" or "NET L0S". */
static const char *port_way(uint32_t at, int l0s_off)
{
    static IpNetList list; /* every function there is */
    static IpLookFunction room;
    IpNetAbove *above = &port_taken.above;
    list.count = list.lost = 0;
    (void)ip_look_pci(ip_card_read, 0, port_note, &list, &room);
    const char *why = ip_net_above(&list, at << 8, ip_card_read, 0, above);
    for (uint32_t i = 0; i < above->bridges; ++i) {
        ip_field("HV:IP:PORT:BRIDGE=", above->at[i] >> 8); ip_field(":COMMAND=", above->command[i]); ip_out("\r\n");
    }
    if (!l0s_off) above->link = 0; /* and so it is not switched on again either */
    if (!why) why = ip_net_l0s(ip_card_read, PORT_L0S_WRITE, 0, above, 0);
    ip_out("HV:IP:PORT:WAY="); ip_out(why ? why : "OK"); ip_field(":LINK=", above->link); ip_field(":L0S=", above->l0s);
    ip_out("\r\n");
    return why;
}

/** Take the device. The firmware is asked for memory and bus mastering while the driver is still there: it knows the
 * bridges above, and refuses if one of them cannot (p. 732). What is on top of the driver goes before the driver does
 * (p. 272). Behind that the device's own bus mastering goes off; the bridges stay as they are.
 * @param at      bus << 8 | device << 3 | function.
 * @param l0s_off 1 for the chip of ip_net_82574.h.
 * @return NULL; "NET BRIDGE": the firmware refuses, and then the driver was left alone, or a bridge is closed; "LINK
 *         IN USE": the firmware has no interface for the device or does not say who holds it, somebody still does, or
 *         the command register does not end with bit 1 on and bits 0 and 2 off; "NET L0S". */
static const char *port_take(EFI_BOOT_SERVICES *services, uint32_t at, int l0s_off)
{
    EFI_HANDLE handle = 0;
    EFI_STATUS told;
    EFI_PCI_IO_PROTOCOL *io = port_find(services, at, &handle);
    if (!io) return "LINK IN USE";
    const uint32_t was = port_command(at), before = port_holders(services, handle, &told);
    const EFI_STATUS on = io->Attributes(io, EfiPciIoAttributeOperationEnable,
                                         EFI_PCI_IO_ATTRIBUTE_MEMORY | EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, 0);
    if (on != EFI_SUCCESS) {
        ip_field("HV:IP:PORT:TAKEN=", at); ip_field(":ENABLED=", on); ip_field(":WAS=", was); ip_out("\r\n");
        return "NET BRIDGE";
    }
    port_taken.handle = handle;
#if HV_IP_LINK_START == 2
    const EFI_STATUS gone = EFI_SUCCESS; /* the negative: nobody asks the driver to go */
#else
    port_taken.left = before != 0;
    const EFI_STATUS gone = services->DisconnectController(handle, 0, 0);
#endif
    const uint32_t held = port_holders(services, handle, &told);
    if (gone == EFI_SUCCESS && !held) {
        /* One request for each: a device without I/O ports may refuse the second, and has to carry out the first. */
        (void)io->Attributes(io, EfiPciIoAttributeOperationDisable, EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, 0);
#if HV_IP_LINK_START == 3 /* the negative: its I/O ports answer, and nobody says so */
        (void)io->Attributes(io, EfiPciIoAttributeOperationEnable, EFI_PCI_IO_ATTRIBUTE_IO, 0);
#else
        (void)io->Attributes(io, EfiPciIoAttributeOperationDisable, EFI_PCI_IO_ATTRIBUTE_IO, 0);
#endif
        (void)io->Attributes(io, EfiPciIoAttributeOperationEnable, EFI_PCI_IO_ATTRIBUTE_MEMORY, 0); /* p. 714 */
    }
    const uint32_t now = port_command(at), judged = (HV_IP_LINK_START == 3 ? 0 : PortIo) | PortMemory | PortMaster;
    ip_field("HV:IP:PORT:TAKEN=", at); ip_field(":ENABLED=", on); ip_field(":GONE=", gone); ip_field(":TOLD=", told);
    ip_field(":BEFORE=", before); ip_field(":HELD=", held); ip_field(":WAS=", was); ip_field(":COMMAND=", now); ip_out("\r\n");
    if (gone != EFI_SUCCESS || held || (now & judged) != PortMemory) return "LINK IN USE";
    return port_way(at, l0s_off);
}

/** In front of the boot manager. Without HV_IP_LINK connect_all() has just offered the device to every driver of the
 * firmware again. Its configuration space is hidden by then, so a driver should not know it as its own; whether one
 * does is that driver's affair.
 * @return NULL, or "LINK IN USE": one holds it, or the firmware does not say. */
static const char *port_still(EFI_BOOT_SERVICES *services)
{
    EFI_STATUS told;
    const uint32_t held = port_holders(services, port_taken.handle, &told);
    ip_field("HV:IP:PORT:STILL=", held); ip_out("\r\n");
    return held ? "LINK IN USE" : 0;
}

/** After a refusal in an image that returns from one: L0s as it was, and the firmware's drivers may have the device
 * again, with all that was on top of them (p. 268). Not in one that stays (link_stays()): there the memory that the
 * driver gave the device is free, and the machine waits with a silent device until it is switched off.
 * The command register is not put back: a driver switches on what it needs when it starts (p. 707). */
static void port_back(EFI_BOOT_SERVICES *services)
{
    (void)ip_net_l0s(ip_card_read, PORT_L0S_WRITE, 0, &port_taken.above, 1);
    port_taken.above.link = 0;
    if (port_taken.left) (void)services->ConnectController(port_taken.handle, 0, 0, TRUE);
    port_taken.left = 0;
}
#endif
