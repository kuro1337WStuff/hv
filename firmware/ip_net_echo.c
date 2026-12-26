/** @file The program for the network port alone, the image `inplace net` and its negatives `net-in-use` (nobody
 * asks the firmware's driver to go) and `net-spoilt` (a wrong byte in one of EchoSpoil echoes): an EFI
 * application without a hypervisor. It takes the port from the firmware's driver, starts it with our own
 * (ip_net_82574.h), answers ARP, sends each UDP datagram back to where it came from (ip_udp.h), and gives
 * the port and the machine back after EchoTime seconds or a key. The other side is lab/net_echo.py.
 *
 * The image `inplace aq-look` is the same for a Marvell AQtion port (ip_net_aqtion.h), in two stages. Stage A
 * only reads what the port is, prints it and asks. Stage B is all of the above, and begins only when the letter
 * that the screen names is pressed: another key or EchoAsk seconds end the program there. It asks only if nothing in
 * stage A speaks against stage B; else the last line has the name. So that the screen can be read it stops wherever
 * it is full (ip_look_screen.h), but not while the port is ours. What stage A says:
 *   CARD       each network function, of any vendor, so that AQ NONE says something: its place, ID, subsystem,
 *              class, revision, and its end of the PCI Express link;
 *   RANGE      its memory ranges and their sizes, as the firmware knows them;
 *   STATE      its command register and power state as found, and whether its registers can be read. With MEMORY OFF
 *              and ASLEEP that would take a write, so the program ends there: nobody has seen this chip's firmware.
 *              UEFI has the PCI bus driver leave a device in "a disabled safe initial state" (p. 707; p. 706 has other
 *              rules for bridges and old ISA devices). So MEMORY OFF may well come where no driver of the firmware has
 *              started the port. What a given firmware does is not known from there;
 *   CHIP       registers 1Ch (the chip's revision, o:2069), F4h (of its logic), 3040h (the boot of its firmware),
 *              0F00h (bit 0: it waits for a firmware from the host);
 *   FIRMWARE   its version, its interface, the first row of the filter table that is the host's;
 *   PORT       the link as its firmware sees it, its speed, and the maker's half of its address.
 * None of these registers is one that a read changes, as far as the three drivers behind ip_net_aqtion.h show: the
 * semaphore, which is one, is not read in stage A.
 *
 * The cable: this port is 192.168.152.2, UDP port 51000, and the PC at the other end has to be
 * 192.168.152.1. Both are fixed, as on the direct cable of the link; the PC's port gets its address by hand.
 *
 * The card is the one function of class 0200h with the number of the driver's chip; in aq-look the one network
 * function of that vendor, and the driver says whether it knows the number. With two of them it stops:
 * which one has the cable cannot be told, and the other may be the machine's way to its network.
 *
 * What it changes, and what of it is as before when it returns:
 *  - the firmware's driver leaves the port, with everything on top of it, and is asked to come back;
 *  - the command register, Link Control and the enable bits of MSI and MSI-X are put back, and L0s at the port
 *    above the card (ip_net_above.h). In aq-look Device Control in place of Link Control, and L0s stays as it is
 *    all the time: the reason to switch it off is an erratum of the 82574. And there bus mastering stays off, also
 *    where it was on: card_back();
 *  - not put back: the chip has been reset, and Wake on LAN is off, in its own registers and by PME_En in its
 *    power management register (data sheet physical p. 270, 371). A driver may switch it on again, and so
 *    may a reset, which reads the card's NVM anew (physical p. 64). An AQtion's firmware was started anew; if it does
 *    not run again, HV:AQ:BACK has the name behind FIRMWARE, and the last line if nothing else went wrong. A chip that
 *    slept is awake;
 *  - not given back: the memory of the rings, if the chip does not say that it has stopped. Bus mastering then
 *    stays off too, until a driver switches it on. The name of that is in the line HV:NET:BACK, and in the last
 *    line if nothing else went wrong;
 *  - the firmware's watchdog timer is off, as it has to be behind a return (p. 289);
 *  - as in ip_look.c: the registers of the serial port, port CF8h, the serial card's I/O decode until the
 *    return, and IDTR for the time of some RDMSRs; in aq-look the text mode too. No MSR, variable, disk or file is
 *    written.
 *
 * Lines: HV:CFG, HV:NET:<what>, and HV:STOCK:STOP:NET DONE or the name of a stop. While frames come nothing
 * is printed, for a line takes longer than the ring lasts; HV:NET:SEEN follows a quiet second. In aq-look they are
 * HV:AQ:<what>, and the last one says AQ LOOK DONE behind stage A alone, AQ DONE behind both.
 * No hardware address is printed, but for the maker's half in aq-look.
 *
 * Stops, besides those of ip_net_start(), ip_net_stop(), ip_net_above(), ip_net_l0s(), ip_acpi_find(),
 * ip_pci_mcfg(), ip_clock_measure(), probe_begin():
 *   CF8 FAULTS, NET MTRR      this processor does not let us ask;
 *   NET LIST CUT, NET NO CARD (in aq-look AQ NONE), NET TWO CARDS;
 *   PCI MCFG DIFFERS          the two ways to configuration space lead to different functions;
 *   NET NOT MAPPED, NET NOT UNCACHED   registers that the firmware's page tables do not give us as we need them;
 *   NET ENABLE                the firmware refuses memory or transfers to the card; its driver was left alone;
 *   LINK IN USE               the firmware's driver has not left the port;
 *   NET MEMORY, NET DEVICE ADDRESS     no memory for the rings, or the card would see it at another address;
 *   NET NOT WRITE-BACK        the firmware gave memory of another type for them;
 *   and of stage A of aq-look, besides those of ip_net_known() and ip_net_firmware():
 *   NET RANGE                 the firmware does not know BAR 0 as memory of IpNetRegisters bytes: what is behind it
 *                             belongs to another device;
 *   MEMORY OFF, ASLEEP        see STATE; NET NO ANSWER: the registers read as ones;
 *   LINK WANTS FIRMWARE       the chip asks the host for a firmware, and there is none here.
 *
 * Host test of taking the port and giving it back: lab/tests/ip_net_echo_test.c.
 * "p." is a physical page of UEFI 2.11 where nothing else is said. */
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <Protocol/PciIo.h>
#include <intrin.h>
#include "hv_config.h"
#include "ip_clock.h"
#include "ip_firmware.h"
#include "ip_log.h"
#include "ip_log_card.h"
#include "ip_log_pci.h"
#include "ip_look.h"
#include "ip_look_net.h"
#include "ip_map.h"
#include "ip_pci_hide.h"
#include "ip_selectors.h"
#include "ip_tables.h"
#include "ip_udp.h"
#include "stock_memory_type.h"
#if HV_IP_NET == 4
#include "ip_look_page.h"
#include "ip_net_aqtion.h"
#define HEAD "HV:AQ:"
#define NONE "AQ NONE"
#define DONE "AQ DONE"
#else
#include "ip_net_82574.h"
#define HEAD "HV:NET:"
#define NONE "NET NO CARD"
#define DONE "NET DONE"
#endif
#include "ip_net_above.h"

#if !HV_IP_NET
#error ip_net_echo.c is built with HV_IP_NET
#endif

enum {
    EchoChip = 0x10d38086, /**< of the driver above: Intel's data sheet 317694 Rev. 3.4, physical p. 264 */
    EchoClass = 0x0200,    /**< Ethernet: the same, physical p. 265 */
    EchoMaker = 0x1d6a,    /**< aq-look: the vendor, and the driver judges the rest of the number */
    EchoAsk = 60,          /**< aq-look: seconds for the answer to its question */
    EchoL0s = HV_IP_NET != 4,               /**< is L0s switched off at the port above? */
    EchoExpress = HV_IP_NET == 4 ? 8 : 16,  /**< the word of the PCI Express capability that the driver changes */
    EchoTime = 120,        /**< seconds until the port goes back */
    EchoPages = sizeof(IpNetRings) / 4096,
    EchoSecond = 10000000, /**< units of ip_clock.h */
    EchoLook = EchoSecond / 10, /**< between two looks at the keys and the cable */
    EchoSpoil = 100,       /**< net-spoilt only: one of so many echoes goes back with a changed byte */
    EchoCommand = 4, EchoMemory = 2, EchoMaster = 4 /**< the command register and two of its bits, as in the driver */
};
_Static_assert(!(sizeof(IpNetRings) % 4096) && EchoSecond == IP_CLOCK_UNITS_PER_SECOND, "whole pages; 100 ns");

static EFI_SYSTEM_TABLE *system_table;
static EFI_BOOT_SERVICES *bs;

/* ---- output ---- */
static IpLog port;
static IpLookLine line;
#if HV_IP_NET == 4
static IpLookLine brief;
static IpLookPage page;
#define SCREEN_HEAD HEAD
#include "ip_look_screen.h"
/** A line for the screen only, without CR and LF. */
static void shown(const char *t)
{
    uint32_t length = 0;
    while (t[length]) ++length;
    show(t, length);
}
_Static_assert(IpNetStartMost <= 45 * EchoSecond && IpNetStopMost <= 25 * EchoSecond, "what shown() says of the time");
#else
static void screen(const char *text)
{
    static CHAR16 wide[IpLookLineMost + 3];
    unsigned n = 0;
    if (!system_table->ConOut) return;
    for (; text[n]; ++n) wide[n] = (CHAR16)(uint8_t)text[n];
    wide[n] = 0;
    system_table->ConOut->OutputString(system_table->ConOut, wide);
}
static void text(const char *s) { ip_look_text(&line, s); }
static void field(const char *name, uint64_t value) { ip_look_field(&line, name, value); }
static void end(void)
{
    const char *t = ip_look_end(&line);
    screen(t);
    ip_log_text(&port, t);
}
static void said(const char *head, const char *name)
{
    text(head);
    text(name ? name : "OK");
    end();
}
#endif
/** @param seconds 0: off. The codes up to FFFFh are the firmware's own (p. 289). */
static void watched(UINTN seconds) { (void)bs->SetWatchdogTimer(seconds, 0x10000, 0, 0); }

/* ---- what this processor says ---- */
/** A #GP that is none of ip_msr_read(): nothing can go on. */
__declspec(noreturn) void ip_msr_gp_other(void) { for (;;) __halt(); }
static IpMapCpu memory; /* MTRRs and PAT, which MSR 277h holds (AMD APM vol. 2, 24593 Rev. 3.46, physical p. 1230) */
/** @return NULL, or why configuration space or the memory types cannot be asked. */
static const char *processor_read(void)
{
    uint32_t r1[4], r8[4], msr;
    uint64_t value = 0, pat = 0, hwcr = 0;
    Probe probe;
    __cpuidex((int *)r1, (int)0x80000001u, 0);
    __cpuidex((int *)r8, (int)0x80000008u, 0);
    const char *why = probe_begin(&probe);
    if (why) return why;
    if (ip_msr_read(0xc0010015u, &hwcr)) hwcr = 0;
    if (ip_msr_read(0x277, &pat)) why = "NET MTRR";
    ip_map_cpu_init(&memory, r1[3], r8[0], 0, pat);
    for (unsigned i = 0; !why && (msr = ip_map_cpu_msr(&memory, i)) != 0; ++i) {
        if (ip_msr_read(msr, &value)) why = "NET MTRR";
        else ip_map_cpu_set(&memory, msr, value);
    }
    probe_end(&probe);
    return why ? why : hwcr >> 20 & 1 ? "CF8 FAULTS" : 0; /* what the bit means here is assumed: ip_log_card.h */
}
static uint64_t table_entry(void *ctx, uint64_t table_pa, unsigned index)
{
    (void)ctx;
    return ((const volatile uint64_t *)table_pa)[index];
}
/** The firmware's page tables, with this processor's memory types. */
static StockMemoryView memory_view(void)
{
    const StockMemoryView view = {table_entry, 0, &memory.mtrr, memory.pat, __readcr3(), __readcr4(),
                                  stock_smp_host_table_limit(memory.mtrr.phys_bits, UINT64_C(1) << 47)};
    return view;
}
/** May these registers be used at their physical address? What the memory map does not describe need not be
 * mapped to itself (p. 112), so the firmware's page tables are asked. With an MTRR of type UC the access is
 * UC, unless the PAT says WC (APM vol. 2, Table 7-11, physical pp. 694, 695).
 * @return NULL, "NET NOT MAPPED" or "NET NOT UNCACHED". */
static const char *registers_open(uint64_t at, uint32_t bytes)
{
    const StockMemoryView view = memory_view();
    for (uint64_t each = at & ~UINT64_C(0xfff); each < at + bytes; each += 4096) {
        const int index = stock_memory_pat_index(&view, each);
        const char *why = 0;
        if (index < 0) why = "NET NOT MAPPED";
        else if ((stock_mtrr_type(&memory.mtrr, each) & 7) || (memory.pat >> 8 * index & 7) == 1) why = "NET NOT UNCACHED";
        if (!why) continue;
        field(HEAD "PAGE:AT=", each); field(":INDEX=", (uint64_t)(int64_t)index); field(":PAT=", memory.pat);
        field(":MTRR=", stock_mtrr_type(&memory.mtrr, each)); end();
        return why;
    }
    return 0;
}

/* ---- the serial port ---- */
static EFI_PCI_IO_PROTOCOL *card_switched;
/** As the look program does it: a card, else a UART at 3F8h, else the screen only.
 * @param why not NULL: configuration space cannot be read, and no card is looked for. */
static void log_open(const char *why)
{
    static IpLogPci card;
    if (!why) why = ip_log_pci_find(ip_card_read, 0, &card);
    if (!why && !card.decode) {
        (void)ip_card_enable(bs, &card, &card_switched);
        why = ip_log_pci_find(ip_card_read, 0, &card);
    }
    const IpLookPort choice = ip_look_choose(why, &card);
    (void)ip_log_open(&port, choice.base, choice.divisor, choice.ports);
}

/* ---- the clock and the card ---- */
static FirmwareMap memory_map;
static uint64_t rsdp;
static IpClock clock;
static IpNetList list;
static uint32_t place;  /* of the card: bus << 8 | device << 3 | function */
static uint64_t config; /* its page in configuration space */

static void rsdp_find(void)
{
    static const EFI_GUID guid = EFI_ACPI_20_TABLE_GUID;
    const uint8_t *b = (const uint8_t *)&guid;
    for (UINTN i = 0; i < system_table->NumberOfTableEntries && !rsdp; ++i) {
        const uint8_t *a = (const uint8_t *)&system_table->ConfigurationTable[i].VendorGuid;
        if (ip_udp_same(a, b, sizeof guid)) rsdp = (uint64_t)system_table->ConfigurationTable[i].VendorTable;
    }
}
static const char *clock_start(void)
{
    static IpPmTimer timer;
    const uint8_t *table = 0;
    uint32_t bytes = 0;
    const char *why = ip_acpi_find(rsdp, acpi_at, &memory_map, "FACP", &table, &bytes);
    if (!why) why = ip_pm_timer_from_fadt(table, bytes, &timer);
    if (!why && timer.memory) why = registers_open(timer.address, 4);
    if (!why) why = ip_clock_measure(&timer, &clock);
    if (!why) { field(HEAD "CLOCK:HZ=", clock.hz); end(); }
    return why;
}
static void note(void *ctx, const IpLookFunction *f) { ip_net_note(ctx, f); }
static const char *card_find(void)
{
    static IpLookFunction room;
    static IpPciHide ways;
    uint32_t cards = 0, bytes = 0;
    const uint8_t *table = 0;
    (void)ip_look_pci(ip_card_read, 0, note, &list, &room);
    for (uint32_t i = 0; i < list.count; ++i) {
        const IpNetFunction *f = &list.f[i];
#if HV_IP_NET == 4
        if (!ip_net_is(f)) continue;
        const IpNetExpress e = ip_net_express(ip_card_read, 0, f->at, ip_pci_capability(ip_card_read, 0, f->at >> 8, 0x10));
        /* 2Ch, subsystem ID << 16 | subsystem vendor ID, is from memory, as in ip_look.c. */
        field(HEAD "CARD:AT=", f->at); field(":ID=", f->id); field(":SUBSYSTEM=", ip_card_read(0, f->at | 0x2c));
        field(":CLASS=", f->class_code >> 8); small(":REVISION=", f->class_code & 0xff);
        small(":SPEED=", e.speed); small(":WIDTH=", e.width); end();
        if ((f->id & 0xffff) != EchoMaker) continue;
#else
        if (!ip_net_is(f) || f->class_code >> 16 != EchoClass || f->id != EchoChip) continue;
        field(HEAD "CARD:AT=", f->at); field(":CLASS=", f->class_code); end();
#endif
        place = f->at >> 8;
        ++cards;
    }
    if (list.lost) return "NET LIST CUT";
    if (cards != 1) return cards ? "NET TWO CARDS" : NONE;
    const char *why = ip_acpi_find(rsdp, acpi_at, &memory_map, "MCFG", &table, &bytes);
    ways.devices = 1;
    ways.device[0] = (uint16_t)place;
    if (!why) why = ip_pci_mcfg(table, bytes, &ways);
    if (why) return why;
    config = ip_pci_page(&ways, place);
    why = registers_open(config, 4096);
    if (why) return why;
    return ip_mmcfg_read(config) != ip_card_read(0, place << 8) ? "PCI MCFG DIFFERS" : 0;
}

/* ---- the firmware's part ---- */
static EFI_GUID pci_io_guid = EFI_PCI_IO_PROTOCOL_GUID;
static EFI_HANDLE handle;
static EFI_PCI_IO_PROTOCOL *io;
static const UINT64 memory_and_master = EFI_PCI_IO_ATTRIBUTE_MEMORY | EFI_PCI_IO_ATTRIBUTE_BUS_MASTER;
static uint32_t drivers_before; /* that held the port when we came */
static int asked;               /* they were told to go: whatever came of it, they have to be asked back */
static int released;            /* none holds it any more: from here on its registers have to be put back */
static struct { uint32_t at, value; } kept[4]; /* words of configuration space that our driver changes */
static uint32_t keeps;

static uint32_t config_word(uint32_t at) { return ip_mmcfg_read(config + (at & ~3u)) >> 8 * (at & 3) & 0xffff; }
static void keep(uint32_t at)
{
    kept[keeps].at = at;
    kept[keeps++].value = config_word(at);
}
/** The firmware's interface to the card: there is one for each PCI controller (p. 715). */
static void interface_find(void)
{
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    if (bs->LocateHandleBuffer(ByProtocol, &pci_io_guid, 0, &count, &handles) != EFI_SUCCESS) return;
    for (UINTN i = 0; i < count && !handle; ++i) {
        UINTN segment = 0, bus = 0, device = 0, function = 0;
        if (bs->HandleProtocol(handles[i], &pci_io_guid, (void **)&io) == EFI_SUCCESS && io &&
            io->GetLocation(io, &segment, &bus, &device, &function) == EFI_SUCCESS && !segment &&
            (bus << 8 | device << 3 | function) == place) handle = handles[i]; /* p. 730 */
    }
    bs->FreePool(handles);
}
/** How many drivers hold the port (BY_DRIVER, p. 261); ~0: the firmware does not say. */
static uint32_t drivers_now(void)
{
    EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *entry = 0;
    UINTN count = 0;
    uint32_t drivers = 0;
    if (bs->OpenProtocolInformation(handle, &pci_io_guid, &entry, &count) != EFI_SUCCESS) return ~0u;
    for (UINTN i = 0; i < count; ++i) drivers += entry[i].Attributes & EFI_OPEN_PROTOCOL_BY_DRIVER ? 1 : 0;
    if (entry) bs->FreePool(entry);
    return drivers;
}
/** Take the port from the firmware's driver. The firmware is asked for memory and bus mastering while the driver
 * is still there: it refuses if a bridge above cannot (p. 732). What is on top of the driver goes before the
 * driver does, so it may be gone although the driver has stayed (p. 272): card_back() has both connected again.
 * Behind the driver the card may start no transfer any more: what it was given to write to is free memory now.
 * @return NULL; "NET ENABLE": the firmware refuses, and the driver was left alone; "LINK IN USE". */
static const char *port_release(void)
{
    interface_find();
    if (!handle) return "LINK IN USE";
    drivers_before = drivers_now();
    keep(EchoCommand); /* first, so that it is put back first: card_back() reads it again */
    const EFI_STATUS on = io->Attributes(io, EfiPciIoAttributeOperationEnable, memory_and_master, 0);
    if (on != EFI_SUCCESS) {
        field(HEAD "ENABLED=", on); end();
        return "NET ENABLE";
    }
#if HV_IP_NET == 2
    const EFI_STATUS gone = EFI_SUCCESS; /* the negative: nobody asks the driver to go */
#else
    asked = 1;
    const EFI_STATUS gone = bs->DisconnectController(handle, 0, 0);
#endif
    const uint32_t drivers = drivers_now();
    released = !drivers;
    if (released) (void)io->Attributes(io, EfiPciIoAttributeOperationDisable, EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, 0); /* p. 732 */
    const uint32_t now = config_word(EchoCommand);
    field(HEAD "RELEASED=", place); field(":ENABLED=", on); field(":GONE=", gone); field(":BEFORE=", drivers_before);
    field(":DRIVERS=", drivers); field(":COMMANDBEFORE=", kept[0].value); field(":COMMAND=", now); end();
    return gone != EFI_SUCCESS || !released || now & EchoMaster ? "LINK IN USE" : 0;
}

static IpNetAbove above;
/** The bridges above the card, and L0s off at the nearest one. */
static const char *way_open(void)
{
    const char *why = ip_net_above(&list, place << 8, ip_card_read, 0, &above);
    for (uint32_t i = 0; i < above.bridges; ++i) {
        field(HEAD "BRIDGE:AT=", above.at[i]); field(":COMMAND=", above.command[i]); end();
    }
    if (!why && EchoL0s) why = ip_net_l0s(ip_card_read, ip_net_port_write, 0, &above, 0);
    text(HEAD "WAY="); text(why ? why : "OK"); field(":LINK=", above.link); field(":L0S=", above.l0s); end();
    return why;
}

static IpNetRings *rings;
static void *mapping;
/** The rings, in the only memory that may be mapped for both sides at once (p. 725). The driver gives the
 * card the address that the processor uses, so the card has to find the same memory there. The type of the
 * memory is the firmware's choice, "including write combining" (p. 727), so it is looked at: the driver needs
 * write-back. It is asked for as runtime memory, one of the two kinds that this call knows (p. 727), for the
 * sake of card_back(). */
static const char *rings_make(void)
{
    UINTN bytes = sizeof(IpNetRings);
    EFI_PHYSICAL_ADDRESS seen = 0;
    if (io->AllocateBuffer(io, AllocateAnyPages, EfiRuntimeServicesData, EchoPages, (void **)&rings, 0) != EFI_SUCCESS) {
        rings = 0;
        return "NET MEMORY";
    }
    if (io->Map(io, EfiPciIoOperationBusMasterCommonBuffer, rings, &bytes, &seen, &mapping) != EFI_SUCCESS) {
        mapping = 0;
        return "NET MEMORY";
    }
    field(HEAD "RINGS=", (uint64_t)rings); field(":SEEN=", seen); field(":BYTES=", bytes); end();
    if (seen != (uint64_t)rings || bytes < sizeof(IpNetRings)) return "NET DEVICE ADDRESS";
    const StockMemoryView view = memory_view();
    const StockMemorySpan span = {"RINGS", (uint64_t)rings, EchoPages, 0};
    StockMemoryRefusal bad;
    if (stock_memory_wb(&view, &span, 1, &bad)) return 0;
    field(HEAD "RINGS:PAGE=", bad.pa); field(":PATTYPE=", bad.pat); field(":MTRRTYPE=", bad.mtrr); end();
    return "NET NOT WRITE-BACK";
}

/* ---- the port ---- */
static IpNet net;
static IpUdpCable cable = {{0, 0, 0, 0, 0, 0}, {192, 168, 152, 2}, {192, 168, 152, 1}, 51000};

static const char *card_start(void)
{
    const uint64_t registers = ip_net_registers(config);
    net.config = config; /* for ip_net_capability() */
    const uint32_t message = ip_net_capability(&net, 0x05), vectors = ip_net_capability(&net, 0x11);
    const uint32_t express = ip_net_capability(&net, 0x10);
    if (message) keep(message + 2);
    if (vectors) keep(vectors + 2);
    if (express) keep(express + EchoExpress);
    const char *why = registers ? registers_open(registers, IpNetRegisters) : "NET BAR";
#if HV_IP_NET == 4
    if (!why) shown("The chip is being started. This can take up to 45 seconds. Please wait, and do not switch off.");
#endif
    if (!why) why = ip_net_start(&net, config, registers, rings, &clock);
    field(HEAD "START:BAR=", registers); field(":COMMAND=", config_word(EchoCommand));
    text(":STOP="); text(why ? why : "OK"); end();
    if (!why) ip_udp_copy(cable.mac, net.mac, 6);
    return why;
}
#if HV_IP_NET == 4
static const char *speed_text(uint32_t megabits)
{
    switch (megabits) {
    case 10: return "10M";
    case 100: return "100M";
    case 1000: return "1G";
    case 2500: return "2.5G";
    case 5000: return "5G";
    case 10000: return "10G";
    default: return "NONE";
    }
}
/** The ranges with their sizes: the device itself says a size only when its BAR is written to, so the firmware is
 * asked, which has none for a BAR that is not there (p. 734).
 * @param registers where BAR 0 says that they are.
 * @return 1: the firmware knows that place as memory of BAR 0, and it holds all that our driver uses. 0 also where the
 *         processor finds the range at another address than the BAR has (the translation offset, p. 734): our driver
 *         takes the BAR's. */
static int ranges_say(uint64_t registers)
{
    static IpNetRange range[IpNetRanges];
    int enough = 0;
    for (UINT8 bar = 0; bar < 6; ++bar) {
        void *descriptors = 0;
        uint32_t count = 0;
        if (io->GetBarAttributes(io, bar, 0, &descriptors) != EFI_SUCCESS) continue;
        const char *why = ip_net_ranges(descriptors, range, &count);
        for (uint32_t i = 0; i < count; ++i) {
            small(HEAD "RANGE:BAR=", bar); text(range[i].kind == 0 ? ":MEMORY=" : range[i].kind == 1 ? ":IO=" : ":BUS=");
            field("", range[i].base); field(":BYTES=", range[i].bytes); end();
            if (!bar && !range[i].kind && range[i].base == registers && range[i].bytes >= IpNetRegisters) enough = 1;
        }
        if (why) { small(HEAD "RANGE:BAR=", bar); text(":STOP="); text(why); end(); }
        if (descriptors) bs->FreePool(descriptors);
    }
    return enough;
}
/** Stage A behind card_find(): what the port is, without a write to it. The firmware's driver may be using it.
 * @return NULL: stage B may be offered. Else the name with which our driver would refuse this chip, or why its
 *         registers cannot be read: then nobody knows whether it would. */
static const char *chip_look(void)
{
    static IpNet look; /* not `net`: card_back() stops that one */
    IpNetFirmware firmware;
    uint32_t rates;
    uint8_t mac[6];
    int enough = 0;
    const char *why = ip_net_known(ip_mmcfg_read(config), &rates);
    look.registers = ip_net_registers(config);
    interface_find();
    if (handle) enough = ranges_say(look.registers);
    else said(HEAD "RANGE:STOP=", "NO PCI IO");
    if (why) return why; /* the places of its registers are not known */

    look.config = config;
    look.clock = &clock;
    const uint32_t command = config_word(EchoCommand), power = ip_net_capability(&look, 0x01);
    const uint32_t state = power ? config_word(power + 4) & 3 : 0;
    why = !look.registers ? "NET BAR" : !enough ? "NET RANGE" : registers_open(look.registers, IpNetRegisters);
    if (!why) why = !(command & EchoMemory) ? "MEMORY OFF" : state ? "ASLEEP" : 0;
    if (!why && IP_NET_READ(&look, IpNetBoot) == ~0u) why = "NET NO ANSWER";
    field(HEAD "STATE:COMMAND=", command); small(":POWER=", state); field(":BAR=", look.registers);
    text(":REGISTERS="); text(why ? why : "OK"); end();
    if (why) return why;

    const uint32_t asks = IP_NET_READ(&look, IpNetAsk);
    field(HEAD "CHIP:REVISION=", IP_NET_READ(&look, IpNetRevision)); field(":LOGIC=", IP_NET_READ(&look, IpNetFpga));
    field(":BOOT=", IP_NET_READ(&look, IpNetBoot)); field(":ASKS=", asks); end();
    why = ip_net_firmware(&look, &firmware);
    field(HEAD "FIRMWARE:VERSION=", firmware.version); field(":INTERFACE=", firmware.speaks); field(":ROWS=", firmware.base);
    text(":STOP="); text(why ? why : "OK"); end();
    const char *nobody = ip_net_own(&look, mac);
    field(HEAD "PORT:LINK=", IP_NET_READ(&look, IpNetLink)); text(":SPEED="); text(speed_text(ip_net_speed(&look)));
    text(":MAKER="); ip_look_bytes(&line, mac, 3); text(":ADDRESS="); text(nobody ? nobody : "OK"); end();
    return why ? why : asks & 1 ? "LINK WANTS FIRMWARE" : 0;
}
/** Is stage B wanted? Only the letter says so. A key that was pressed before does not count. A letter comes with the
 * scan code 0 (p. 486), and without a key there is EFI_NOT_READY (p. 495). */
static int stage_wanted(void)
{
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in = system_table->ConIn;
    EFI_INPUT_KEY key;
    shown("Stage B takes this network port from the firmware, for 2 minutes or until a key, and gives it back.");
    shown("The PC at the other end of the cable needs the address 192.168.152.1, set by hand, and lab/net_echo.py running.");
    shown("Then the letter T here. Any other key, or 60 seconds, ends the program without stage B.");
    shown("So far nothing was written to the port.");
    for (unsigned i = 0; in && i < 64 && in->ReadKeyStroke(in, &key) == EFI_SUCCESS; ++i) {}
    for (unsigned i = 0; in && i < EchoAsk * 10; ++i) {
        if (in->ReadKeyStroke(in, &key) == EFI_SUCCESS)
            return !key.ScanCode && (key.UnicodeChar == 'T' || key.UnicodeChar == 't');
        bs->Stall(100000);
    }
    return 0;
}
#endif
/** From the firmware's driver to ours. The way above is open before the chip can start anything. */
static const char *port_take(void)
{
    const char *why = port_release();
    if (!why) why = way_open();
    if (!why) why = rings_make();
    return why ? why : card_start();
}

static struct { uint32_t frames, arp, echoed, dropped; const char *last; } seen;
#if HV_IP_NET == 3
static uint32_t spoilt;
#endif
static void seen_say(const char *head)
{
    field(head, seen.frames); field(":ARP=", seen.arp); field(":ECHOED=", seen.echoed); field(":DROPPED=", seen.dropped);
    text(":LAST="); text(seen.last ? seen.last : "NONE"); field(":ERRORS=", net.errors); field(":SPANS=", net.spans);
    field(":LENGTHS=", net.lengths); end();
}
/** One frame that has come. @param room for the answer, IpUdpFrame bytes. */
static void frame_answer(const uint8_t *frame, uint32_t bytes, uint8_t *room)
{
    uint32_t count = 0, reply = ip_udp_arp(&cable, frame, bytes, room);
    ++seen.frames;
    if (reply) ++seen.arp;
    else {
        const uint8_t *from_text = 0;
        IpUdpPeer peer;
        const char *why = ip_udp_take(&cable, frame, bytes, &from_text, &count, &peer);
        if (why) {
            ++seen.dropped;
            seen.last = why;
            return;
        }
        ip_udp_copy(room + IpUdpText, from_text, count);
#if HV_IP_NET == 3
        /* Before the checksum is made: the PC's system has to drop a datagram with a wrong one (RFC 1122
         * section 4.1.3.4), and lab/net_echo.py would see a loss instead of a wrong byte. */
        if (count && seen.echoed % EchoSpoil == EchoSpoil - 1) {
            room[IpUdpText + count / 2] ^= 1;
            ++spoilt;
        }
#endif
        reply = ip_udp_send(&cable, &peer, room, count);
        ++seen.echoed;
    }
    ip_net_send(&net, reply);
}
/** Until the time is over or a key comes; one that was pressed before does not count. A frame is taken only
 * when there is room for its answer: until then it waits in the ring. */
static void serve(void)
{
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in = system_table->ConIn;
    EFI_INPUT_KEY key;
    const char *why = 0;
    uint32_t said_frames = 0;
    int up = 0;
    for (unsigned i = 0; in && i < 64 && in->ReadKeyStroke(in, &key) == EFI_SUCCESS; ++i) {}
    said(HEAD "SERVES", "");
    const uint64_t last = ip_clock_deadline(&clock, (uint64_t)EchoTime * EchoSecond);
    uint64_t look = ip_clock_deadline(&clock, 0), quiet = look;
    while (!why) {
        uint32_t bytes = 0;
        uint8_t *room = ip_net_room(&net);
        const uint8_t *frame = room ? ip_net_take(&net, &bytes) : 0;
        if (frame) {
            frame_answer(frame, bytes, room);
            ip_net_taken(&net);
            quiet = ip_clock_deadline(&clock, EchoSecond);
        }
        if (ip_clock_due(look)) {
            look = ip_clock_deadline(&clock, EchoLook);
            if (ip_net_up(&net) != up) {
                up = !up;
                field(HEAD "UP=", (uint64_t)up);
#if HV_IP_NET == 4
                text(":SPEED="); text(speed_text(ip_net_speed(&net)));
#endif
                end();
            }
            if (in && in->ReadKeyStroke(in, &key) == EFI_SUCCESS) why = "KEY"; /* else EFI_NOT_READY (p. 495) */
        }
        if (seen.frames != said_frames && ip_clock_due(quiet)) {
            said_frames = seen.frames;
            seen_say(HEAD "SEEN=");
        }
        if (ip_clock_due(last)) why = "TIME";
        _mm_pause();
    }
    const uint64_t most = ip_clock_deadline(&clock, EchoLook);
    while (!ip_net_idle(&net) && !ip_clock_due(most)) _mm_pause();
    text(HEAD "END="); text(why); field(":IDLE=", (uint64_t)ip_net_idle(&net)); field(":UP=", (uint64_t)up); end();
    seen_say(HEAD "TOTAL=");
#if HV_IP_NET == 3
    field(HEAD "SPOILT=", spoilt); end();
#endif
}

/** Everything back, whatever was reached. The card is silent first; then its memory goes. If the chip does not say
 * that it is silent, that memory stays taken, as it may still be written to: under the next system too, which
 * preserves memory of this kind (p. 237). Bus mastering then stays off as well, also where it was on before: that
 * is what still holds such a chip (data sheet physical p. 37, of the 82574 alone; that an AQtion obeys the bit too is
 * the rule of PCI, from memory), and a driver switches it on itself when it starts (p. 707). Where the firmware's
 * driver has stayed, only what port_release() has switched on goes off again.
 *
 * In aq-look it stays off whatever the chip says. UEFI wants the old state back (p. 706, 707); but the last thing that
 * the stop does with this chip is to start a firmware that nobody here knows, and there is no manual that says what
 * is on behind that. The driver that comes next has to see to it that bus mastering is on (p. 706, 707).
 * @return NULL, or the name of what did not end as it should. */
static const char *card_back(void)
{
    if (!keeps) return 0;
    const uint32_t was = kept[0].value;
#if HV_IP_NET == 4
    if (released && net.registers) shown("The port is being given back. This can take up to 25 seconds. Please wait.");
#endif
    const char *stop = released ? ip_net_stop(&net) : 0, *link = 0;
    if (stop || (HV_IP_NET == 4 && released)) kept[0].value &= ~(uint32_t)EchoMaster;
    const UINT64 on = (kept[0].value & EchoMemory ? EFI_PCI_IO_ATTRIBUTE_MEMORY : 0) |
                      (kept[0].value & EchoMaster ? EFI_PCI_IO_ATTRIBUTE_BUS_MASTER : 0);
    if (!stop && mapping) (void)io->Unmap(io, mapping);
    if (!stop && rings) (void)io->FreeBuffer(io, EchoPages, rings);
    (void)io->Attributes(io, EfiPciIoAttributeOperationDisable, memory_and_master & ~on, 0);
    if (released) {
        (void)io->Attributes(io, EfiPciIoAttributeOperationEnable, on, 0);
        for (uint32_t i = 0; i < keeps; ++i) ip_mmcfg_write16(config + kept[i].at, kept[i].value);
        if (EchoL0s) link = ip_net_l0s(ip_card_read, ip_net_port_write, 0, &above, 1);
    }
    if (!asked && !released) return 0; /* nobody was told to go */
    field(HEAD "BACK=", place); field(":COMMAND=", config_word(EchoCommand)); field(":WAS=", was);
    text(":STOP="); text(stop ? stop : "OK");
#if HV_IP_NET == 4
    text(":FIRMWARE="); text(net.boot ? net.boot : "OK"); /* the chip's own */
#endif
    text(":L0S="); text(link ? link : "OK");
    /* EFI_NOT_FOUND: no driver has taken it (p. 269). Without one before us there is nobody to ask. */
    if (asked && drivers_before) {
        field(":CONNECT=", bs->ConnectController(handle, 0, 0, TRUE)); field(":DRIVERS=", drivers_now());
    }
    end();
#if HV_IP_NET == 4
    if (!link) link = net.boot;
#endif
    return stop ? stop : link;
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    (void)image;
    system_table = st;
    bs = st->BootServices;
    screen(HEAD "START\r\n");
#if HV_IP_NET == 4
    (void)end_brief; /* no line here is too long for the screen */
    console_open();
    ip_look_page_group(&page, 1);
    shown(HEAD "START"); /* again: the new mode has cleared the screen */
#endif
    watched(300);
    const char *why = processor_read();
    log_open(why);
    field("HV:CFG:V=", HV_CFG_LINE_VERSION); field(":DEBUG=", HV_BUILD_DEBUG); field(":MASK=", HV_CFG_MASK);
    field(":DEF=", HV_CFG_DEFAULT_MASK); field(":OPT=", HV_CFG_OPT); field(":FIX=", HV_CFG_FIXTURE);
    field(":SMP=", 0); end();
    rsdp_find();
    if (!why) why = map_read(bs, &memory_map);
#if HV_IP_NET == 4
    if (!why) why = card_find(); /* first: a clock that is refused shall not hide which card there is */
    if (!why) why = clock_start();
    if (!why) why = chip_look();
    watched(300);
    if (!why && !stage_wanted()) why = "AQ LOOK DONE";
    watched(300);
    if (!why) ip_look_page_group(&page, 0); /* a stop in stage B would let frames wait */
#else
    if (!why) why = clock_start();
    if (!why) why = card_find();
#endif
    if (!why) why = port_take();
    if (!why) {
        watched(300);
        serve();
    }
    const char *left = card_back();
    if (!why) why = left;
    map_drop(bs, &memory_map);
    said("HV:STOCK:STOP:", why ? why : DONE);
    ip_log_drain(&port);
    ip_card_back(card_switched);
    watched(300);
    wait_for_key(st);
#if HV_IP_NET == 4
    console_back(); /* clears the screen, so behind the wait */
#endif
    watched(0);
    return EFI_ABORTED; /* not EFI_SUCCESS, behind which the boot manager may stop at its menu (p. 153) */
}
