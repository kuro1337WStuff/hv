/** @file Host test of firmware/ip_net_echo.c on a firmware and a card made here: taking the port and giving it back.
 * It asks in which order that goes, what each refusal of the firmware leads to, and what is given back then. The
 * frames are not looked at; the chip only answers what the driver asks at its start and stop
 * (ip_net_82574_test.c has the strict one).
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1 /DHV_IP_NET=1
 *    /Ibuild\tools\edk2\MdePkg\Include /Ibuild\tools\edk2\MdePkg\Include\X64 lab\tests\ip_net_echo_test.c
 * The same with /DHV_IP_NET=2, where nobody asks the firmware's driver to go. */
#include <Uefi.h>
#include <Protocol/PciIo.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); exit(1); } } while (0)

/* ---- the processor: what a program without rights may not do ---- */
static uint64_t test_time;
static uint32_t port_in(unsigned number);
static void port_out(unsigned number, uint32_t value, unsigned bytes);
#define __readcr3() ((uint64_t)(uintptr_t)table_root())
#define __readcr4() UINT64_C(0)
#define __readeflags() UINT64_C(0)
#define __writeeflags(value) ((void)(value))
#define _disable() ((void)0)
#define __indword(number) port_in(number)
#define __outdword(number, value) port_out(number, value, 4)
#define __outword(number, value) port_out(number, value, 2)
static uint64_t *table_root(void);
#define IP_CLOCK_TSC() (test_time += 50)
uint32_t ip_mmcfg_read(uint64_t at);
void ip_mmcfg_write16(uint64_t at, uint32_t value);
static uint32_t chip_read(uint32_t at);
static void chip_write(uint32_t at, uint32_t value);
#define IP_NET_READ(n, at) ((void)(n), chip_read(at))
#define IP_NET_WRITE(n, at, value) ((void)(n), chip_write(at, value))
#define IP_NET_PCI_READ(page, at) ip_mmcfg_read((page) + (at))
#define IP_NET_PCI_WRITE16(page, at, value) ip_mmcfg_write16((page) + (at), value)
#include "../../firmware/ip_net_echo.c"

/* What the program does before and behind the part that is tested. Volatile: the compiler shall not conclude that
 * these never return, and warn of what stands behind their calls. */
static volatile int here;
int ip_msr_read(uint32_t msr, uint64_t *value) { (void)msr; (void)value; CHECK(here); return 1; }
int ip_msr_write(uint32_t msr, uint64_t value) { (void)msr; (void)value; CHECK(here); return 1; }
void ip_msr_gp_gate(void) { CHECK(here); }
void ip_selectors(uint16_t out[8]) { (void)out; CHECK(here); }

/* ---- the machine: 00:15.0 leads to bus 3, and there is the card ---- */
enum { Bridge, Nic, Machine, NicPlace = 3 << 8, BridgeLink = 0x50 };
#define PAGE UINT64_C(0xe0300000)
#define BAR 0xfea20000u
static struct { uint32_t at, reg[64]; } machine[Machine];
static uint32_t port_address;
static int l0s_sticky;
static int chip_busy; /* the chip's transfers do not end */

/* ---- what happens, in its order ----
 * E memory and transfers asked for, D driver sent away, M transfers off, l L0s off at the port above, A memory for the
 * rings, R the receiver runs, S the chip was reset with its rings in use, U unmapped, F freed, L L0s on again, C drivers
 * may come back */
static char events[32];
static void event(char c) { const size_t n = strlen(events); CHECK(n + 1 < sizeof events); events[n] = c; }
static uint32_t port_in(unsigned number)
{
    CHECK(number == 0xcfc && port_address >> 31);
    for (unsigned i = 0; i < Machine; ++i)
        if (machine[i].at == (port_address & 0xffff00)) return machine[i].reg[port_address >> 2 & 63];
    return ~0u;
}
static void port_out(unsigned number, uint32_t value, unsigned bytes)
{
    if (number == 0xcf8) {
        CHECK(bytes == 4);
        port_address = value;
        return;
    }
    CHECK(number == 0xcfc && bytes == 2 && port_address == (0x80000000u | machine[Bridge].at | BridgeLink));
    uint32_t *link = &machine[Bridge].reg[BridgeLink / 4];
    event(value & 1 ? 'L' : 'l');
    if (!l0s_sticky) *link = (*link & 0xffff0000) | value;
}
uint32_t ip_mmcfg_read(uint64_t at)
{
    CHECK(at - PAGE < 256 && !(at & 3));
    return machine[Nic].reg[(at - PAGE) / 4];
}
void ip_mmcfg_write16(uint64_t at, uint32_t value)
{
    CHECK(at - PAGE < 256);
    uint32_t *to = &machine[Nic].reg[(at - PAGE) / 4];
    const uint32_t old = *to;
    *to = at & 2 ? (old & 0xffff) | value << 16 : (old & 0xffff0000) | (value & 0xffff);
    CHECK(!chip_busy || to != &machine[Nic].reg[1] || !(*to & ~old & 4)); /* no transfers for a chip that has not stopped */
}

/* ---- the chip ---- */
static uint32_t chip[0x6000 / 4];
static unsigned chip_writes;
static uint32_t chip_read(uint32_t at)
{
    switch (at) {
    case IpNetCtrl: return chip[0] & ~(uint32_t)IpNetReset;
    case IpNetStatus: return !chip_busy && chip[0] & IpNetNoMaster ? 0 : IpNetMasters;
    case IpNetEec: return IpNetNvmRead;
    case IpNetIms: return 0;
    case IpNetMdic: return chip[at / 4] | 1 << 28;
    case IpNetRal: return 0x33221102;
    case IpNetRah: return 0x80005544;
    }
    return chip[at / 4];
}
static void chip_write(uint32_t at, uint32_t value)
{
    ++chip_writes;
    if (at == IpNetCtrl && value & IpNetReset) {
        if (chip[IpNetRctl / 4] & 2) event('S');
        memset(chip, 0, sizeof chip);
        return;
    }
    if (at == IpNetRctl && value & 2) event('R');
    chip[at / 4] = value;
}

/* ---- the firmware ---- */
static __declspec(align(4096)) IpNetRings ring_memory;
static struct {
    EFI_STATUS enable, gone, map;
    int drivers, stays;    /* on the card; those that DisconnectController() leaves */
    int silent;            /* behind that it does not say who holds the card */
    int sticky, elsewhere; /* bus mastering cannot go off; the card sees the memory at another address */
} firmware;
static int pool, connected;
static EFI_PCI_IO_PROTOCOL nic_io;

static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE type, EFI_GUID *guid, VOID *key, UINTN *count, EFI_HANDLE **handles)
{
    CHECK(type == ByProtocol && guid == &pci_io_guid && !key);
    *handles = malloc(sizeof **handles);
    CHECK(*handles);
    ++pool;
    *count = 1;
    **handles = &nic_io;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI protocol(EFI_HANDLE of, EFI_GUID *guid, VOID **interface)
{
    CHECK(guid == &pci_io_guid);
    *interface = of;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI free_pool(VOID *at) { free(at); --pool; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI information(EFI_HANDLE of, EFI_GUID *guid, EFI_OPEN_PROTOCOL_INFORMATION_ENTRY **entry, UINTN *count)
{
    CHECK(of == &nic_io && guid == &pci_io_guid);
    if (firmware.silent && strchr(events, 'D')) return EFI_OUT_OF_RESOURCES;
    *count = (UINTN)firmware.drivers;
    *entry = calloc(*count + 1, sizeof **entry);
    CHECK(*entry);
    ++pool;
    for (UINTN i = 0; i < *count; ++i) (*entry)[i].Attributes = EFI_OPEN_PROTOCOL_BY_DRIVER;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI disconnect(EFI_HANDLE of, EFI_HANDLE driver, EFI_HANDLE child)
{
    CHECK(of == &nic_io && !driver && !child);
    event('D');
    firmware.drivers = firmware.stays;
    return firmware.gone;
}
static EFI_STATUS EFIAPI connect(EFI_HANDLE of, EFI_HANDLE *driver, EFI_DEVICE_PATH_PROTOCOL *rest, BOOLEAN recursive)
{
    CHECK(of == &nic_io && !driver && !rest && recursive);
    event('C');
    ++connected;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI location(EFI_PCI_IO_PROTOCOL *of, UINTN *segment, UINTN *bus, UINTN *device, UINTN *number)
{
    CHECK(of == &nic_io);
    *segment = *device = *number = 0;
    *bus = 3;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI attributes(EFI_PCI_IO_PROTOCOL *of, EFI_PCI_IO_PROTOCOL_ATTRIBUTE_OPERATION what, UINT64 bits, UINT64 *result)
{
    uint32_t *command = &machine[Nic].reg[1];
    const uint32_t set = (bits & EFI_PCI_IO_ATTRIBUTE_MEMORY ? 2 : 0) | (bits & EFI_PCI_IO_ATTRIBUTE_BUS_MASTER ? 4 : 0);
    CHECK(of == &nic_io && !result && !(bits & ~(EFI_PCI_IO_ATTRIBUTE_MEMORY | EFI_PCI_IO_ATTRIBUTE_BUS_MASTER)));
    if (what == EfiPciIoAttributeOperationEnable) {
        if (!events[0]) event('E');
        CHECK(!chip_busy || !(set & ~*command & 4)); /* as in ip_mmcfg_write16() */
        if (firmware.enable == EFI_SUCCESS) *command |= set;
        return firmware.enable;
    }
    CHECK(what == EfiPciIoAttributeOperationDisable);
    if (set & *command & 4 && !strchr(events, 'M')) event('M');
    if (!firmware.sticky) *command &= ~set;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI allocate(EFI_PCI_IO_PROTOCOL *of, EFI_ALLOCATE_TYPE type, EFI_MEMORY_TYPE kind, UINTN pages, VOID **at, UINT64 bits)
{
    (void)type;
    /* The kind that the next system leaves alone, if the chip does not stop. */
    CHECK(of == &nic_io && kind == EfiRuntimeServicesData && pages == sizeof ring_memory / 4096 && !bits);
    event('A');
    *at = &ring_memory;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI map(EFI_PCI_IO_PROTOCOL *of, EFI_PCI_IO_PROTOCOL_OPERATION what, VOID *at, UINTN *bytes, EFI_PHYSICAL_ADDRESS *device, VOID **token)
{
    CHECK(of == &nic_io && what == EfiPciIoOperationBusMasterCommonBuffer && at == &ring_memory && *bytes == sizeof ring_memory);
    if (firmware.map != EFI_SUCCESS) return firmware.map;
    *device = (uint64_t)(uintptr_t)at + (firmware.elsewhere ? 4096 : 0);
    *token = &firmware;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI unmap(EFI_PCI_IO_PROTOCOL *of, VOID *token)
{
    CHECK(of == &nic_io && token == &firmware);
    event('U');
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI free_buffer(EFI_PCI_IO_PROTOCOL *of, UINTN pages, VOID *at)
{
    CHECK(of == &nic_io && pages == sizeof ring_memory / 4096 && at == &ring_memory);
    event('F');
    return EFI_SUCCESS;
}
static EFI_BOOT_SERVICES services = {
    .LocateHandleBuffer = locate, .HandleProtocol = protocol, .FreePool = free_pool, .OpenProtocolInformation = information,
    .DisconnectController = disconnect, .ConnectController = connect};

/* ---- its page tables: what the program asks for is mapped to itself, by 1 GiB ---- */
static __declspec(align(4096)) uint64_t root[512];
static __declspec(align(4096)) uint64_t leaves[2][512]; /* for the lowest 512 GiB, and for those with this program */
static uint64_t *table_root(void) { return root; }
/** @param bits 0: PA0, 18h: PA3 (PCD and PWT). */
static void mapped(uint64_t at, uint64_t bits)
{
    uint64_t *table = leaves[at >> 39 != 0];
    root[at >> 39 & 511] = (uint64_t)(uintptr_t)table | 3;
    table[at >> 30 & 511] = (at & ~UINT64_C(0x3fffffff)) | 0x83 | bits;
}

/** What the log got. ip_look.h ends each line with CR and LF. */
static char said_text[4096];
static EFI_STATUS EFIAPI output(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *of, CHAR16 *wide)
{
    size_t n = strlen(said_text);
    (void)of;
    for (; *wide && n + 1 < sizeof said_text; ++wide) said_text[n++] = (char)*wide;
    said_text[n] = 0;
    return EFI_SUCCESS;
}

static uint32_t before; /* the card's command register as the program finds it */
static void found(uint32_t command)
{
    before = command;
    machine[Nic].reg[1] = 0x00100000 | command;
}
static void anew(void)
{
    static EFI_SYSTEM_TABLE table;
    static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL console = {.OutputString = output};
    memset(machine, 0, sizeof machine);
    memset(chip, 0, sizeof chip);
    memset(&firmware, 0, sizeof firmware);
    memset(events, 0, sizeof events);
    memset(said_text, 0, sizeof said_text);
    chip_writes = 0;
    chip_busy = l0s_sticky = connected = 0;
    firmware.drivers = 1;
    machine[Bridge].at = 0x15 << 11;
    machine[Bridge].reg[1] = 0x00100007;
    machine[Bridge].reg[0x34 / 4] = 0x40;
    machine[Bridge].reg[0x40 / 4] = 4 << 20 | 0x10; /* a root port */
    machine[Bridge].reg[BridgeLink / 4] = 0x10110043;
    machine[Nic].at = 3 << 16;
    machine[Nic].reg[0] = 0x10d38086;
    found(3); /* transfers off, though a driver is there: the port has to be left so */
    machine[Nic].reg[4] = BAR;
    machine[Nic].reg[0x34 / 4] = 0xe0;
    machine[Nic].reg[0xe0 / 4] = 0x00010010;
    machine[Nic].reg[0xf0 / 4] = 0x10110043;
    nic_io = (EFI_PCI_IO_PROTOCOL){.GetLocation = location, .Attributes = attributes, .AllocateBuffer = allocate, .Map = map,
                                   .Unmap = unmap, .FreeBuffer = free_buffer};

    /* the program, as it is behind card_find() */
    table.ConOut = &console;
    system_table = &table;
    bs = &services;
    handle = 0;
    io = 0;
    rings = 0;
    mapping = 0;
    asked = released = 0;
    keeps = drivers_before = 0;
    memset(&net, 0, sizeof net);
    memset(&above, 0, sizeof above);
    memset(&list, 0, sizeof list);
    clock = (IpClock){1000000000u, 0, 0, 0};
    place = NicPlace;
    config = PAGE;
    for (unsigned i = 0; i < Machine; ++i) {
        IpLookFunction f;
        memset(&f, 0, sizeof f);
        f.at = machine[i].at;
        f.reg[2] = i == Nic ? 0x02000000 : 0x06040000;
        f.reg[3] = i == Nic ? 0 : 1 << 16;
        f.reg[6] = i == Nic ? 0 : 0x030300;
        note(&list, &f);
    }
    memset(&memory, 0, sizeof memory);
    memory.pat = UINT64_C(0x0007040600070406);
    memory.mtrr.enabled = 1;
    memory.mtrr.phys_bits = 48;
    memory.mtrr.default_type = StockMtrrWb;
    memory.mtrr.count = 1;
    memory.mtrr.base[0] = 0xfe000000;
    memory.mtrr.mask[0] = UINT64_C(0xffffff000000) | 0x800; /* 16 MiB of UC, with the BAR */
    memset(root, 0, sizeof root);
    memset(leaves, 0, sizeof leaves);
    mapped(BAR, 0x18);
    mapped((uint64_t)(uintptr_t)&ring_memory, 0);
    mapped((uint64_t)(uintptr_t)(&ring_memory + 1) - 1, 0);
}
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }
/** Registers as they were before, no memory of the firmware's lost, and its drivers asked back `connects` times. */
static void as_before(int connects)
{
    CHECK((machine[Nic].reg[1] & 0xffff) == before && machine[Nic].reg[0xf0 / 4] == 0x10110043);
    CHECK(machine[Bridge].reg[BridgeLink / 4] == 0x10110043);
    CHECK(connected == connects && !pool);
}

#if HV_IP_NET == 1
static void check_good(void)
{
    anew();
    CHECK(!port_take());
    CHECK(is(events, "EDMlAR") && (machine[Nic].reg[1] & 0x407) == 0x406);
    CHECK(machine[Bridge].reg[BridgeLink / 4] == 0x10110042); /* L0s off, L1 as it was */
    CHECK(strstr(said_text, "HV:NET:BRIDGE:AT=000000000000A800:COMMAND=0000000000000007\r\nHV:NET:WAY=OK:"));
    CHECK(!card_back());
    CHECK(is(events, "EDMlARSUFLC"));
    CHECK(strstr(said_text, ":STOP=OK:L0S=OK:CONNECT=0000000000000000:"));
    as_before(1);
    for (uint32_t command = 0; command < 8; ++command) {
        anew();
        found(command);
        CHECK(!port_take() && !card_back());
        as_before(1);
    }
    /* Nobody held it, so nobody is asked back. */
    anew();
    firmware.drivers = 0;
    CHECK(!port_take() && !card_back());
    as_before(0);
}
/** The driver is still there, or half of it: the port is its own, and what was on top of it comes back. */
static void check_release(void)
{
    anew();
    firmware.enable = EFI_UNSUPPORTED;
    CHECK(is(port_take(), "NET ENABLE") && !card_back() && is(events, "E"));
    as_before(0);
    for (uint32_t i = 0; i < 16; ++i) { /* it stays, or nobody says whether it does */
        const uint32_t command = i & 7;
        anew();
        found(command);
        if (i & 8) firmware.silent = 1;
        else {
            firmware.gone = EFI_DEVICE_ERROR;
            firmware.stays = 1;
        }
        CHECK(is(port_take(), "LINK IN USE") && is(events, "ED") && (machine[Nic].reg[1] & 7) == (command | 6));
        CHECK(!card_back() && is(events, command & 4 ? "EDC" : "EDMC")); /* what it had on is not taken from under it */
        as_before(1);
    }
    anew(); /* all have gone, and still it says that something failed */
    firmware.gone = EFI_DEVICE_ERROR;
    CHECK(is(port_take(), "LINK IN USE") && is(events, "EDM") && !card_back());
    as_before(1);
    anew();
    firmware.sticky = 1;
    CHECK(is(port_take(), "LINK IN USE") && !card_back() && connected == 1 && !chip_writes);
}
/** A closed way: the chip is not touched, and gets no memory. */
static void check_way(void)
{
    for (uint32_t command = 0; command < 8; ++command) {
        if ((command & 6) == 6) continue;
        anew();
        machine[Bridge].reg[1] = 0x00100000 | command;
        CHECK(is(port_take(), "NET BRIDGE") && is(events, "EDM") && !chip_writes);
        CHECK(!card_back());
        as_before(1);
    }
    anew();
    l0s_sticky = 1;
    CHECK(is(port_take(), "NET L0S") && is(events, "EDMl") && !chip_writes);
    CHECK(!card_back());
    as_before(1);
}
static void check_rings(void)
{
    static const uint8_t others[] = {0, 1, 4, 5};
    for (unsigned i = 0; i < 2 * sizeof others; ++i) {
        anew();
        if (i & 1) memory.pat = (memory.pat & ~UINT64_C(0xff)) | others[i / 2];
        else memory.mtrr.default_type = others[i / 2];
        CHECK(is(port_take(), "NET NOT WRITE-BACK") && !chip_writes);
        CHECK(!card_back() && is(events, "EDMlAUFLC"));
        as_before(1);
    }
    anew();
    firmware.map = EFI_UNSUPPORTED;
    CHECK(is(port_take(), "NET MEMORY") && !card_back() && is(events, "EDMlAFLC"));
    as_before(1);
    anew();
    firmware.elsewhere = 1;
    CHECK(is(port_take(), "NET DEVICE ADDRESS") && !card_back() && is(events, "EDMlAUFLC"));
    as_before(1);
}
/** A chip that does not say that it is silent keeps its memory and may start no transfer; everything else goes back. */
static void check_stop(void)
{
    for (uint32_t command = 0; command < 8; ++command) {
        anew();
        found(command);
        CHECK(!port_take());
        chip_busy = 1;
        CHECK(is(card_back(), "NET MASTER") && is(events, "EDMlARSLC"));
        CHECK(strstr(said_text, ":STOP=NET MASTER:L0S=OK:CONNECT=0000000000000000:"));
        before = command & ~4u;
        as_before(1);
    }
    anew();
    CHECK(!port_take());
    l0s_sticky = 1;
    CHECK(is(card_back(), "NET L0S") && is(events, "EDMlARSUFLC") && strstr(said_text, ":STOP=OK:L0S=NET L0S:"));
}
#else
/** The negative `net-in-use`. */
static void check_in_use(void)
{
    for (uint32_t command = 0; command < 8; ++command) {
        anew();
        found(command);
        CHECK(is(port_take(), "LINK IN USE") && is(events, "E") && !card_back() && !chip_writes);
        CHECK(!strstr(said_text, "HV:NET:BACK"));
        as_before(0);
    }
}
#endif

int main(void)
{
#if HV_IP_NET == 1
    check_good();
    check_release();
    check_way();
    check_rings();
    check_stop();
#else
    check_in_use();
#endif
    puts("ip_net_echo_test: ok");
    return 0;
}
