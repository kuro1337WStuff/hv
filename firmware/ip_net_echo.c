/** @file The program for the network port alone, the image `inplace net` and its negatives `net-in-use` (nobody
 * asks the firmware's driver to go) and `net-spoilt` (a wrong byte in one of EchoSpoil echoes): an EFI
 * application without a hypervisor. It takes the port from the firmware's driver, starts it with our own
 * (ip_net_82574.h), answers ARP, sends each UDP datagram back to where it came from (ip_udp.h), and gives
 * the port and the machine back after EchoTime seconds or a key. The other side is lab/net_echo.py.
 *
 * The cable: this port is 192.168.152.2, UDP port 51000, and the PC at the other end has to be
 * 192.168.152.1. Both are fixed, as on the direct cable of the link; the PC's port gets its address by hand.
 *
 * The card is the one function of class 0200h with the number of the driver's chip. With two of them it stops:
 * which one has the cable cannot be told, and the other may be the machine's way to its network.
 *
 * What it changes, and what of it is as before when it returns:
 *  - the firmware's driver leaves the port, with everything on top of it, and is asked to come back;
 *  - the command register, Link Control and the enable bits of MSI and MSI-X are put back;
 *  - not put back: the chip has been reset, and Wake on LAN is off, in its own registers and by PME_En in its
 *    power management register (data sheet physical p. 270, 371). A driver may switch it on again, and so
 *    may a reset, which reads the card's NVM anew (physical p. 64);
 *  - the firmware's watchdog timer is off, as it has to be behind a return (p. 289);
 *  - as in ip_look.c: the registers of the serial port, port CF8h, the serial card's I/O decode until the
 *    return, and IDTR for the time of some RDMSRs. No MSR, variable, disk or file is written.
 *
 * Lines: HV:CFG, HV:NET:<what>, and HV:STOCK:STOP:NET DONE or the name of a stop. While frames come nothing
 * is printed, for a line takes longer than the ring lasts; HV:NET:SEEN follows a quiet second.
 * No hardware address is printed.
 *
 * Stops, besides those of ip_net_start(), ip_acpi_find(), ip_pci_mcfg(), ip_clock_measure(), probe_begin():
 *   CF8 FAULTS, NET MTRR      this processor does not let us ask;
 *   NET LIST CUT, NET NO CARD, NET TWO CARDS;
 *   PCI MCFG DIFFERS          the two ways to configuration space lead to different functions;
 *   NET NOT MAPPED, NET NOT UNCACHED   registers that the firmware's page tables do not give us as we need them;
 *   LINK IN USE               the firmware's driver has not left the port;
 *   NET MEMORY, NET DEVICE ADDRESS     no memory for the rings, or the card would see it at another address;
 *   NET ENABLE                the firmware does not let the card's transfers through.
 *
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
#include "ip_net_82574.h"

#if !HV_IP_NET
#error ip_net_echo.c is built with HV_IP_NET
#endif

enum {
    EchoChip = 0x10d38086, /**< of the driver above: Intel's data sheet 317694 Rev. 3.4, physical p. 264 */
    EchoClass = 0x0200,    /**< Ethernet: the same, physical p. 265 */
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
/** @param seconds 0: off. The codes up to FFFFh are the firmware's own (p. 289). */
static void watchdog(UINTN seconds) { (void)bs->SetWatchdogTimer(seconds, 0x10000, 0, 0); }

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
/** May these registers be used at their physical address? What the memory map does not describe need not be
 * mapped to itself (p. 112), so the firmware's page tables are asked. With an MTRR of type UC the access is
 * UC, unless the PAT says WC (APM vol. 2, Table 7-11, physical pp. 694, 695).
 * @return NULL, "NET NOT MAPPED" or "NET NOT UNCACHED". */
static const char *registers_open(uint64_t at, uint32_t bytes)
{
    const StockMemoryView view = {table_entry, 0, &memory.mtrr, memory.pat, __readcr3(), __readcr4(),
                                  stock_smp_host_table_limit(memory.mtrr.phys_bits, UINT64_C(1) << 47)};
    for (uint64_t page = at & ~UINT64_C(0xfff); page < at + bytes; page += 4096) {
        const int index = stock_memory_pat_index(&view, page);
        const char *why = 0;
        if (index < 0) why = "NET NOT MAPPED";
        else if ((stock_mtrr_type(&memory.mtrr, page) & 7) || (memory.pat >> 8 * index & 7) == 1) why = "NET NOT UNCACHED";
        if (!why) continue;
        field("HV:NET:PAGE:AT=", page); field(":INDEX=", (uint64_t)(int64_t)index); field(":PAT=", memory.pat);
        field(":MTRR=", stock_mtrr_type(&memory.mtrr, page)); end();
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
    if (!why) { field("HV:NET:CLOCK:HZ=", clock.hz); end(); }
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
        if (!ip_net_is(f) || f->class_code >> 16 != EchoClass || f->id != EchoChip) continue;
        field("HV:NET:CARD:AT=", f->at); field(":CLASS=", f->class_code); end();
        place = f->at >> 8;
        ++cards;
    }
    if (list.lost) return "NET LIST CUT";
    if (cards != 1) return cards ? "NET TWO CARDS" : "NET NO CARD";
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
static uint32_t drivers_before; /* that held the port when we came */
static int released;            /* the port is ours: from here on something has to be put back */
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
/** Take the port from the firmware's driver. What is on top of it goes first (p. 272). Behind that the card
 * may start no transfer any more: what the driver gave it to write to is free memory now.
 * @return NULL, or "LINK IN USE", and then the port is as it was, if the driver has not left it. */
static const char *port_release(void)
{
    interface_find();
    if (!handle) return "LINK IN USE";
    drivers_before = drivers_now();
    const uint32_t before = config_word(EchoCommand);
#if HV_IP_NET == 2
    const EFI_STATUS gone = EFI_SUCCESS; /* the negative: nobody asks the driver to go */
#else
    const EFI_STATUS gone = bs->DisconnectController(handle, 0, 0);
#endif
    const uint32_t drivers = drivers_now();
    released = gone == EFI_SUCCESS && !drivers;
    if (released) {
        keep(EchoCommand); /* first, so that it is put back first: card_back() reads it again */
        (void)io->Attributes(io, EfiPciIoAttributeOperationDisable, EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, 0); /* p. 732 */
    }
    const uint32_t now = config_word(EchoCommand);
    field("HV:NET:RELEASED=", place); field(":GONE=", gone); field(":BEFORE=", drivers_before); field(":DRIVERS=", drivers);
    field(":COMMANDBEFORE=", before); field(":COMMAND=", now); end();
    return !released || now & EchoMaster ? "LINK IN USE" : 0;
}

static IpNetRings *rings;
static void *mapping;
/** The rings, in the only memory that may be mapped for both sides at once (p. 725). The driver gives the
 * card the address that the processor uses, so the card has to find the same memory there. */
static const char *rings_make(void)
{
    UINTN bytes = sizeof(IpNetRings);
    EFI_PHYSICAL_ADDRESS seen = 0;
    if (io->AllocateBuffer(io, AllocateAnyPages, EfiBootServicesData, EchoPages, (void **)&rings, 0) != EFI_SUCCESS) {
        rings = 0;
        return "NET MEMORY";
    }
    if (io->Map(io, EfiPciIoOperationBusMasterCommonBuffer, rings, &bytes, &seen, &mapping) != EFI_SUCCESS) {
        mapping = 0;
        return "NET MEMORY";
    }
    field("HV:NET:RINGS=", (uint64_t)rings); field(":SEEN=", seen); field(":BYTES=", bytes); end();
    return seen != (uint64_t)rings || bytes < sizeof(IpNetRings) ? "NET DEVICE ADDRESS" : 0;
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
    if (express) keep(express + 16);
    const char *why = registers ? registers_open(registers, IpNetRegisters) : "NET BAR";
    if (!why) why = ip_net_start(&net, config, registers, rings, &clock);
    field("HV:NET:START:BAR=", registers); text(":STOP="); text(why ? why : "OK"); end();
    if (why) return why;
    ip_udp_copy(cable.mac, net.mac, 6);
    /* Our rings are in place, so the firmware may switch the card's transfers on as well: it knows the bridges
     * above, and refuses if one of them cannot (p. 732). That it switches them on is not said there, so the log
     * gets their command registers. From memory: bit 1 memory, bit 2 transfers from below. */
    const EFI_STATUS on = io->Attributes(io, EfiPciIoAttributeOperationEnable,
                                         EFI_PCI_IO_ATTRIBUTE_MEMORY | EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, 0);
    uint32_t way[IpNetWay], bridges = 0;
    const char *cut = ip_net_way(&list, place << 8, way, &bridges);
    field("HV:NET:ENABLED=", on); field(":COMMAND=", config_word(EchoCommand)); text(":WAY="); text(cut ? cut : "OK"); end();
    for (uint32_t i = 0; i < bridges; ++i) {
        const uint32_t at = list.f[way[i]].at;
        field("HV:NET:BRIDGE:AT=", at); field(":COMMAND=", ip_card_read(0, at | EchoCommand) & 0xffff); end();
    }
    return on == EFI_SUCCESS ? 0 : "NET ENABLE";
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
    said("HV:NET:SERVES", "");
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
                field("HV:NET:UP=", (uint64_t)up); end();
            }
            if (in && in->ReadKeyStroke(in, &key) == EFI_SUCCESS) why = "KEY"; /* else EFI_NOT_READY (p. 495) */
        }
        if (seen.frames != said_frames && ip_clock_due(quiet)) {
            said_frames = seen.frames;
            seen_say("HV:NET:SEEN=");
        }
        if (ip_clock_due(last)) why = "TIME";
        _mm_pause();
    }
    const uint64_t most = ip_clock_deadline(&clock, EchoLook);
    while (!ip_net_idle(&net) && !ip_clock_due(most)) _mm_pause();
    text("HV:NET:END="); text(why); field(":IDLE=", (uint64_t)ip_net_idle(&net)); field(":UP=", (uint64_t)up); end();
    seen_say("HV:NET:TOTAL=");
#if HV_IP_NET == 3
    field("HV:NET:SPOILT=", spoilt); end();
#endif
}

/** Everything back, whatever was reached. The card is silent first; then its memory goes. */
static void card_back(void)
{
    if (!released) return;
    ip_net_stop(&net);
    if (mapping) (void)io->Unmap(io, mapping);
    if (rings) (void)io->FreeBuffer(io, EchoPages, rings);
    const uint32_t was = kept[0].value;
    const UINT64 both = EFI_PCI_IO_ATTRIBUTE_MEMORY | EFI_PCI_IO_ATTRIBUTE_BUS_MASTER;
    const UINT64 on = (was & EchoMemory ? EFI_PCI_IO_ATTRIBUTE_MEMORY : 0) | (was & EchoMaster ? EFI_PCI_IO_ATTRIBUTE_BUS_MASTER : 0);
    (void)io->Attributes(io, EfiPciIoAttributeOperationDisable, both & ~on, 0);
    (void)io->Attributes(io, EfiPciIoAttributeOperationEnable, on, 0);
    for (uint32_t i = 0; i < keeps; ++i) ip_mmcfg_write16(config + kept[i].at, kept[i].value);
    field("HV:NET:BACK=", place); field(":COMMAND=", config_word(EchoCommand)); field(":WAS=", was);
    /* EFI_NOT_FOUND: no driver has taken it (p. 269). Without one before us there is nobody to ask. */
    if (drivers_before) { field(":CONNECT=", bs->ConnectController(handle, 0, 0, TRUE)); field(":DRIVERS=", drivers_now()); }
    end();
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    (void)image;
    system_table = st;
    bs = st->BootServices;
    screen("HV:NET:START\r\n");
    watchdog(300);
    const char *why = processor_read();
    log_open(why);
    field("HV:CFG:V=", HV_CFG_LINE_VERSION); field(":DEBUG=", HV_BUILD_DEBUG); field(":MASK=", HV_CFG_MASK);
    field(":DEF=", HV_CFG_DEFAULT_MASK); field(":OPT=", HV_CFG_OPT); field(":FIX=", HV_CFG_FIXTURE);
    field(":SMP=", 0); end();
    rsdp_find();
    if (!why) why = map_read(bs, &memory_map);
    if (!why) why = clock_start();
    if (!why) why = card_find();
    if (!why) why = port_release();
    if (!why) why = rings_make();
    if (!why) why = card_start();
    if (!why) {
        watchdog(300);
        serve();
    }
    card_back();
    map_drop(bs, &memory_map);
    said("HV:STOCK:STOP:", why ? why : "NET DONE");
    ip_log_drain(&port);
    ip_card_back(card_switched);
    watchdog(300);
    wait_for_key(st);
    watchdog(0);
    return EFI_ABORTED; /* not EFI_SUCCESS, behind which the boot manager may stop at its menu (p. 153) */
}
