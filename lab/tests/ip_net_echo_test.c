/** @file Host test of firmware/ip_net_echo.c on a firmware and a card made here: taking the port and giving it back.
 * It asks in which order that goes, what each refusal of the firmware leads to, and what is given back then. The
 * frames are not looked at; the chip only answers what the driver asks at its start and stop
 * (ip_net_82574_test.c and ip_net_aqtion_test.c have the strict ones).
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1 /DHV_IP_NET=1
 *    /Ibuild\tools\edk2\MdePkg\Include /Ibuild\tools\edk2\MdePkg\Include\X64 lab\tests\ip_net_echo_test.c
 * The same with /DHV_IP_NET=2, where nobody asks the firmware's driver to go, and with /DHV_IP_NET=4, aq-look, which
 * runs here as a whole: what its stage A prints, that it writes nothing to the port, and which key leads to stage B. */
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
#define __sidt(at) idt_store(at)
#define __lidt(at) ((void)(at))
#define __cpuidex(regs, leaf, sub) cpu_says(regs, (unsigned)(leaf))
static void idt_store(void *at);
static void cpu_says(int regs[4], unsigned leaf);
#define __indword(number) port_in(number)
#define __outdword(number, value) port_out(number, value, 4)
#define __outword(number, value) port_out(number, value, 2)
static uint64_t *table_root(void);
/* Ticks from one look at the clock to the next: aq-look measures it, and has waits of 20 s. */
enum { Step = HV_IP_NET == 4 ? 5000 : 50 };
#define IP_CLOCK_TSC() (test_time += Step)
#define IP_CLOCK_PM(timer) ((void)(timer), (uint32_t)(test_time * 3579545 / 1000000000) & 0xffffff)
#define IP_CLOCK_CPUID(regs, leaf) cpu_says(regs, leaf)
#define IP_LOG_IN(port) uart_in(port)
#define IP_LOG_OUT(port, value) uart_out(port, value)
static uint8_t uart_in(unsigned number);
static void uart_out(unsigned number, uint8_t value);
uint32_t ip_mmcfg_read(uint64_t at);
void ip_mmcfg_write16(uint64_t at, uint32_t value);
static uint32_t chip_read(uint32_t at);
static void chip_write(uint32_t at, uint32_t value);
#define IP_NET_READ(n, at) ((void)(n), chip_read(at))
#define IP_NET_WRITE(n, at, value) ((void)(n), chip_write(at, value))
#define IP_NET_PCI_READ(page, at) ip_mmcfg_read((page) + (at))
#define IP_NET_PCI_WRITE16(page, at, value) ip_mmcfg_write16((page) + (at), value)
#include "../../firmware/ip_net_echo.c"

/* 48 address bits, and memory from 2 to 4 GiB is UC by an MTRR: there are the BAR and configuration space. */
#define PAT UINT64_C(0x0007040600070406)
static uint64_t pat_value;
static void idt_store(void *at)
{
    static uint8_t idt[256 * 16];
    const uint16_t limit = sizeof idt - 1;
    const uint64_t base = (uint64_t)(uintptr_t)idt;
    memcpy(at, &limit, 2);
    memcpy((uint8_t *)at + 2, &base, 8);
}
static void cpu_says(int regs[4], unsigned leaf)
{
    memset(regs, 0, 4 * sizeof *regs);
    if (leaf == 0x80000000u) regs[0] = (int)0x80000021u;
    if (leaf == 0x80000001u) regs[3] = 1 << 12; /* MTRRs */
    if (leaf == 0x80000007u) regs[3] = 1 << 8;  /* a TSC of one rate */
    if (leaf == 0x80000008u) regs[0] = 0x3030;
}
int ip_msr_read(uint32_t msr, uint64_t *value)
{
    switch (msr) {
    case 0xfe: *value = 1; break;
    case 0x2ff: *value = 0x800 | StockMtrrWb; break;
    case 0x200: *value = 0x80000000; break;
    case 0x201: *value = UINT64_C(0xffff80000000) | 0x800; break;
    case 0x277: *value = pat_value; break;
    default: *value = 0;
    }
    return 0;
}
static volatile int here; /* volatile: the compiler shall not conclude that these two never return */
int ip_msr_write(uint32_t msr, uint64_t value) { (void)msr; (void)value; CHECK(here); return 1; }
void ip_msr_gp_gate(void) { CHECK(here); }
void ip_selectors(uint16_t out[8]) { memset(out, 0, 16); }

/* ---- the machine: 00:15.0 leads to bus 3, and there is the card. Other is not there, but in check_cards() ---- */
enum { Bridge, Nic, Other, Machine, NicPlace = 3 << 8, BridgeLink = 0x50 };
#define NOWHERE 0xff000000u
#define PAGE UINT64_C(0xe0300000)
static struct { uint32_t at, reg[64]; } machine[Machine];
static uint32_t as_found[64]; /* the card's configuration space before the program */
static uint32_t port_address;
static int l0s_sticky;
static int chip_busy; /* the chip's transfers do not end */

/* What differs with the chip. An AQtion that is not silent is not started anew, so it has no S. L0s stays: happened()
 * passes over the two letters of it. */
#if HV_IP_NET == 4
#define BAR 0xa0000000u /* in another GiB than configuration space */
enum { Express = 0x70, Power = 0x40 };
#define BUSY "NET PENDING"
#define BUSY_EVENTS "EDMlARLC"
#define WAY_LINES "HV:AQ:BRIDGE:AT=A800:COMMAND=7\r\nHV:AQ:WAY=OK:"
#define CONNECTED ":CONNECT=0:" /* the screen has no leading zeros */
#define FIRMWARE(name) ":FIRMWARE=" name
#else
#define FIRMWARE(name) ""
#define BAR 0xfea20000u
enum { Express = 0xe0 };
#define BUSY "NET MASTER"
#define BUSY_EVENTS "EDMlARSLC"
#define WAY_LINES "HV:NET:BRIDGE:AT=000000000000A800:COMMAND=0000000000000007\r\nHV:NET:WAY=OK:"
#define CONNECTED ":CONNECT=0000000000000000:"
#endif

/* ---- what happens, in its order ----
 * E memory and transfers asked for, D driver sent away, M transfers off, l L0s off at the port above, A memory for the
 * rings, R the receiver runs, S the chip was reset with its rings in use, U unmapped, F freed, L L0s on again, C drivers
 * may come back */
static char events[32];
static void event(char c) { const size_t n = strlen(events); CHECK(n + 1 < sizeof events); events[n] = c; }
static int happened(const char *want)
{
    const char *got = events;
    for (;; ++want) {
        if (HV_IP_NET == 4 && (*want == 'l' || *want == 'L')) continue;
        if (*got != *want) return 0;
        if (!*got++) return 1;
    }
}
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
    const uint32_t pending = HV_IP_NET == 4 && chip_busy && at - PAGE == Express + 8 ? 1u << 21 : 0;
    return machine[Nic].reg[(at - PAGE) / 4] | pending;
}
void ip_mmcfg_write16(uint64_t at, uint32_t value)
{
    CHECK(at - PAGE < 256 && strchr(events, 'D')); /* nothing is written before the driver was sent away */
    uint32_t *to = &machine[Nic].reg[(at - PAGE) / 4];
    const uint32_t old = *to;
#if HV_IP_NET == 4
    if (at == PAGE + Power + 4) { /* a written 1 clears PME_Status */
        *to = (old & 0xffff0000) | (value & 0x7fff);
        return;
    }
#endif
    *to = at & 2 ? (old & 0xffff) | value << 16 : (old & 0xffff0000) | (value & 0xffff);
    CHECK(!chip_busy || to != &machine[Nic].reg[1] || !(*to & ~old & 4)); /* no transfers for a chip that has not stopped */
}

/* ---- the chip ---- */
static unsigned chip_writes;
#if HV_IP_NET == 4
static uint32_t chip[IpNetRegisters / 4];
static unsigned chip_reads;
static int chip_wants;                 /* it waits for a firmware from the host */
static int chip_leaves, chip_fails;    /* a boot that switches ring 0 on; one behind which its firmware does not run */
static const uint32_t partner = 0x31; /* what the firmware says of the link once that is up: 1 Gb/s */
/** Behind a boot of its firmware. */
static void chip_booted(void)
{
    memset(chip, 0, sizeof chip);
    chip[IpNetRevision / 4] = 0x12;
    chip[IpNetFpga / 4] = 0x01008502;
    chip[IpNetBoot / 4] = chip_wants ? IpNetBegun : IP_NET_ON | IpNetBegun;
    chip[IpNetAsk / 4] = (uint32_t)chip_wants;
    chip[IpNetVersion / 4] = 0x001a0301;
    chip[IpNetInterface / 4] = 1;
    chip[IpNetLimits / 4] = 8 << 16;
    chip[IpNetMac / 4] = 0x33221102;
    chip[IpNetMac / 4 + 1] = 0x5544;
}
static uint32_t chip_read(uint32_t at)
{
    /* What stage A may read: none of these is changed by it, as far as the three drivers show. */
    static const uint32_t quiet[] = {0x1c, 0xf4, 0xf00, 0x3040, 0x12008, 0x1200c, 0x13000, 0x13004, 0x13010, 0x13014, 0x1377c};
    /* Without memory decoding, and below D0, nobody answers there. */
    CHECK(at < IpNetRegisters && machine[Nic].reg[1] & 2 && !(machine[Nic].reg[(Power + 4) / 4] & 3));
    ++chip_reads;
    if (!strchr(events, 'D')) {
        unsigned i = 0;
        while (i < sizeof quiet / sizeof *quiet && quiet[i] != at) ++i;
        CHECK(i < sizeof quiet / sizeof *quiet);
    }
    if (at == IpNetForgot) return 1;
    if (at == IpNetTableOwner) return 1;
    return chip[at / 4];
}
static void chip_write(uint32_t at, uint32_t value)
{
    CHECK(at < IpNetRegisters && strchr(events, 'D'));
    ++chip_writes;
    if (at == IpNetBoot && value & 1) { /* the addresses of ring 0 outlive it */
        const uint32_t in[2] = {chip[IpNetIn / 4], chip[IpNetIn / 4 + 1]}, out[2] = {chip[IpNetOut / 4], chip[IpNetOut / 4 + 1]};
        if (in[0]) event('S'); /* it had the address of our ring */
        chip_booted();
        memcpy(&chip[IpNetIn / 4], in, sizeof in);
        memcpy(&chip[IpNetOut / 4], out, sizeof out);
        if (chip_leaves) {
            chip[(IpNetIn + IpNetRing) / 4] = chip[(IpNetOut + IpNetRing) / 4] = IP_NET_ON;
            chip[IpNetStoreIn / 4] = chip[IpNetStoreOut / 4] = 1;
        }
        if (chip_fails && in[0]) chip[IpNetBoot / 4] = 1 << 28 | IpNetBegun;
        return;
    }
    if (at == IpNetIn + IpNetRing && value & IP_NET_ON) event('R');
    if (at == IpNetCommit) { /* taken at once */
        chip[IpNetLink / 4] = chip[IpNetOptions / 4] & IpNetLinkUp ? partner : 0;
        return;
    }
    chip[at / 4] = at == IpNetIrq ? value & ~IP_NET_ON : value;
}
#else
static uint32_t chip[0x6000 / 4];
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
    CHECK(strchr(events, 'D'));
    ++chip_writes;
    if (at == IpNetCtrl && value & IpNetReset) {
        if (chip[IpNetRctl / 4] & 2) event('S');
        memset(chip, 0, sizeof chip);
        return;
    }
    if (at == IpNetRctl && value & 2) event('R');
    chip[at / 4] = value;
}
#endif

/* ---- the serial port: a UART at 3F8h ---- */
static uint8_t uart[8];
static char wire[16384];
static size_t wire_used;
static uint8_t uart_in(unsigned number)
{
    CHECK(number - 0x3f8 < 8);
    return number == 0x3fd ? 0x60 : number == 0x3fa ? 0xc1 : uart[number - 0x3f8];
}
static void uart_out(unsigned number, uint8_t value)
{
    CHECK(number - 0x3f8 < 8);
    if (number != 0x3f8 || uart[3] & 0x80) { uart[number - 0x3f8] = value; return; }
    CHECK(wire_used + 1 < sizeof wire);
    wire[wire_used++] = (char)value;
    wire[wire_used] = 0;
}

/* ---- the firmware ---- */
static __declspec(align(4096)) IpNetRings ring_memory;
static struct {
    EFI_STATUS enable, gone, map;
    int drivers, stays;    /* on the card; those that DisconnectController() leaves */
    int silent;            /* behind that it does not say who holds the card */
    int sticky, elsewhere; /* bus mastering cannot go off; the card sees the memory at another address */
    unsigned ranges;       /* that it names of each BAR; 0: one of BAR 0 */
    uint64_t bytes, moved; /* of each range, 0: 80000h; how far it lies from where the BAR says */
    uint8_t kind, bar;     /* of each range: 0 memory; the BAR that has the one range */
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
#if HV_IP_NET == 4
    /* The chip cannot write there now, and not either when somebody lets it start transfers again. */
    CHECK(!((chip[(IpNetIn + IpNetRing) / 4] | chip[(IpNetOut + IpNetRing) / 4]) & IP_NET_ON) && !(machine[Nic].reg[1] & 4));
    CHECK(!(chip[IpNetIn / 4] | chip[IpNetIn / 4 + 1] | chip[IpNetOut / 4] | chip[IpNetOut / 4 + 1]));
#endif
    event('F');
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI allocate_pool(EFI_MEMORY_TYPE kind, UINTN bytes, VOID **at)
{
    (void)kind;
    *at = malloc(bytes);
    CHECK(*at);
    ++pool;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI ranges(EFI_PCI_IO_PROTOCOL *of, UINT8 bar, UINT64 *supports, VOID **to)
{
    CHECK(of == &nic_io && !supports && to);
    const unsigned count = firmware.ranges ? firmware.ranges : bar == firmware.bar;
    if (!count) return EFI_UNSUPPORTED;
    uint8_t *d = calloc(count, 46 + 1);
    CHECK(d);
    ++pool;
    *to = d;
    for (unsigned i = 0; i < count; ++i, d += 46) {
        const uint64_t base = BAR + i * 0x80000ull + firmware.moved, bytes = firmware.bytes ? firmware.bytes : 0x80000;
        d[0] = 0x8a;
        d[1] = 0x2b;
        d[3] = firmware.kind;
        memcpy(d + 0x0e, &base, 8);
        memcpy(d + 0x26, &bytes, 8);
    }
    *d = 0x79;
    return EFI_SUCCESS;
}

/* ACPI: the tables that lead to configuration space and to the timer. One entry of the memory map holds them. */
static __declspec(align(4096)) uint8_t acpi[4096];
static EFI_STATUS EFIAPI memory_describe(UINTN *bytes, EFI_MEMORY_DESCRIPTOR *to, UINTN *key, UINTN *stride, UINT32 *version)
{
    *stride = sizeof *to;
    *key = 1;
    *version = 1;
    if (*bytes < sizeof *to) { *bytes = sizeof *to; return EFI_BUFFER_TOO_SMALL; }
    *bytes = sizeof *to;
    *to = (EFI_MEMORY_DESCRIPTOR){.Type = EfiACPIReclaimMemory, .PhysicalStart = (uint64_t)(uintptr_t)acpi, .NumberOfPages = 1};
    return EFI_SUCCESS;
}
static void table_made(uint8_t *table, const char *name, uint32_t bytes)
{
    memcpy(table, name, 4);
    memcpy(table + 4, &bytes, 4);
    table[9] = 0;
    for (uint32_t i = 0; i < bytes; ++i) if (i != 9) table[9] -= table[i];
}
static void acpi_made(void)
{
    uint8_t *rsd = acpi, *xsdt = acpi + 0x100, *mcfg = acpi + 0x200, *fadt = acpi + 0x300;
    const uint64_t root_at = (uint64_t)(uintptr_t)xsdt, entries[2] = {(uint64_t)(uintptr_t)mcfg, (uint64_t)(uintptr_t)fadt};
    memset(acpi, 0, sizeof acpi);
    memcpy(xsdt + 36, entries, sizeof entries);
    table_made(xsdt, "XSDT", 36 + sizeof entries);
    *(uint64_t *)(mcfg + 44) = PAGE & ~UINT64_C(0xfffffff);
    mcfg[44 + 11] = 0xff; /* the last bus */
    table_made(mcfg, "MCFG", 60);
    *(uint32_t *)(fadt + 76) = 0x808;
    fadt[91] = 4;
    table_made(fadt, "FACP", 244);
    memcpy(rsd, "RSD PTR ", 8);
    rsd[15] = 2;
    rsd[20] = 36;
    memcpy(rsd + 24, &root_at, 8);
    for (unsigned i = 0; i < 20; ++i) if (i != 8) rsd[8] -= rsd[i];
    for (unsigned i = 0; i < 36; ++i) if (i != 32) rsd[32] -= rsd[i];
}

/* The keys: each comes after so many looks that found none. */
typedef struct { unsigned looks; CHAR16 letter; UINT16 scan; } Key;
static Key keys[4];
static unsigned key_next, stalls;
static unsigned rows; /* lines on the screen that nobody had the time to read */
static UINTN watchdog_left;
static EFI_STATUS EFIAPI key_read(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *of, EFI_INPUT_KEY *key)
{
    (void)of;
    rows = 0;
    if (key_next == sizeof keys / sizeof *keys || !(keys[key_next].letter | keys[key_next].scan)) return EFI_NOT_READY;
    if (keys[key_next].looks) { --keys[key_next].looks; return EFI_NOT_READY; }
    *key = (EFI_INPUT_KEY){keys[key_next].scan, keys[key_next].letter};
    ++key_next;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI stall(UINTN microseconds) { stalls += (unsigned)microseconds / 100000; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI watchdog_set(UINTN seconds, UINT64 code, UINTN bytes, CHAR16 *data)
{
    CHECK(code > 0xffff && !bytes && !data);
    watchdog_left = seconds;
    return EFI_SUCCESS;
}
static EFI_BOOT_SERVICES services = {
    .LocateHandleBuffer = locate, .HandleProtocol = protocol, .FreePool = free_pool, .OpenProtocolInformation = information,
    .DisconnectController = disconnect, .ConnectController = connect, .AllocatePool = allocate_pool,
    .GetMemoryMap = memory_describe, .Stall = stall, .SetWatchdogTimer = watchdog_set};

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

/** The screen: two modes, and what was written to it. ip_look.h ends each line with CR and LF. */
static char said_text[16384];
static UINTN screen_rows; /* of mode 1; mode 0 has 80 x 25 */
static EFI_SIMPLE_TEXT_OUTPUT_MODE screen_mode;
static EFI_STATUS EFIAPI output(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *of, CHAR16 *wide)
{
    size_t n = strlen(said_text), from = n;
    (void)of;
    for (; *wide; ++wide) {
        CHECK(n + 1 < sizeof said_text);
        said_text[n++] = (char)*wide;
        if (*wide == '\n') ++rows;
    }
    said_text[n] = 0;
    if (n - from > 2) rows += (unsigned)(n - from - 2) / 80;
    /* Stage A of aq-look: a line goes from the screen only behind a stop. */
    if (HV_IP_NET == 4 && !events[0]) CHECK(rows <= (screen_mode.Mode ? screen_rows : 25));
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI mode_ask(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *of, UINTN mode, UINTN *columns, UINTN *lines)
{
    (void)of;
    if (mode > 1) return EFI_UNSUPPORTED;
    *columns = 80;
    *lines = mode ? screen_rows : 25;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI mode_set(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *of, UINTN mode)
{
    (void)of;
    CHECK(mode < 2);
    screen_mode.Mode = (INT32)mode;
    rows = 0;
    return EFI_SUCCESS;
}

static uint32_t before; /* the card's command register as the program finds it */
static void found(uint32_t command)
{
    before = command;
    machine[Nic].reg[1] = 0x00100000 | command;
}
static EFI_SYSTEM_TABLE table;
/** The machine, and the program before its first line. */
static void fresh(void)
{
    static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL console = {.OutputString = output, .QueryMode = mode_ask, .SetMode = mode_set,
                                                      .Mode = &screen_mode};
    static EFI_SIMPLE_TEXT_INPUT_PROTOCOL keyboard = {.ReadKeyStroke = key_read};
    static EFI_CONFIGURATION_TABLE tables = {EFI_ACPI_20_TABLE_GUID, acpi};
    memset(machine, 0, sizeof machine);
#if HV_IP_NET == 4
    chip_wants = chip_leaves = chip_fails = 0;
    chip_reads = 0;
    chip_booted();
    chip[IpNetLink / 4] = partner;
#else
    memset(chip, 0, sizeof chip);
#endif
    memset(uart, 0, sizeof uart);
    memset(wire, 0, sizeof wire);
    memset(keys, 0, sizeof keys);
    wire_used = 0;
    key_next = stalls = rows = 0;
    watchdog_left = 300;
    screen_rows = 100;
    screen_mode = (EFI_SIMPLE_TEXT_OUTPUT_MODE){.MaxMode = 2};
    test_time = 0;
    pat_value = PAT;
    acpi_made();
    memset(&firmware, 0, sizeof firmware);
    memset(events, 0, sizeof events);
    memset(said_text, 0, sizeof said_text);
    chip_writes = 0;
    chip_busy = l0s_sticky = connected = 0;
    firmware.drivers = 1;
    machine[Other].at = NOWHERE;
    machine[Bridge].at = 0x15 << 11;
    machine[Bridge].reg[0] = 0x07a015ad;
    machine[Bridge].reg[1] = 0x00100007;
    machine[Bridge].reg[2] = 0x06040000;
    machine[Bridge].reg[3] = 1 << 16;
    machine[Bridge].reg[6] = 0x030300;
    machine[Bridge].reg[0x34 / 4] = 0x40;
    machine[Bridge].reg[0x40 / 4] = 4 << 20 | 0x10; /* a root port */
    machine[Bridge].reg[BridgeLink / 4] = 0x10110043;
    machine[Nic].at = 3 << 16;
    found(3); /* transfers off, though a driver is there: the port has to be left so */
    machine[Nic].reg[2] = 0x02000003;
#if HV_IP_NET == 4
    machine[Nic].reg[0] = 0x04c01d6a;
    machine[Nic].reg[4] = BAR | 4; /* of 64 bits */
    machine[Nic].reg[0x2c / 4] = 0x12345678;
    machine[Nic].reg[0x34 / 4] = Power;
    machine[Nic].reg[Power / 4] = 0x00005001;
    machine[Nic].reg[0x50 / 4] = 0x00017005; /* MSI, on */
    machine[Nic].reg[Express / 4] = 0x0002b010;
    machine[Nic].reg[Express / 4 + 2] = 0x00002810; /* Device Control: relaxed order and no snoop are allowed */
    machine[Nic].reg[Express / 4 + 4] = 0x00230000;
    machine[Nic].reg[0xb0 / 4] = 0x80000011; /* MSI-X, on */
#else
    machine[Nic].reg[0] = 0x10d38086;
    machine[Nic].reg[4] = BAR;
    machine[Nic].reg[0x34 / 4] = Express;
    machine[Nic].reg[Express / 4] = 0x00010010;
    machine[Nic].reg[Express / 4 + 4] = 0x10110043;
#endif
    memcpy(as_found, machine[Nic].reg, sizeof as_found);
    nic_io = (EFI_PCI_IO_PROTOCOL){.GetLocation = location, .Attributes = attributes, .AllocateBuffer = allocate, .Map = map,
                                   .Unmap = unmap, .FreeBuffer = free_buffer, .GetBarAttributes = ranges};

    table = (EFI_SYSTEM_TABLE){.ConOut = &console, .ConIn = &keyboard, .BootServices = &services, .NumberOfTableEntries = 1,
                               .ConfigurationTable = &tables};
    system_table = 0;
    bs = 0;
    rsdp = 0;
    memset(&memory_map, 0, sizeof memory_map);
    memset(&port, 0, sizeof port);
    memset(&line, 0, sizeof line);
    memset(&seen, 0, sizeof seen);
    handle = 0;
    io = 0;
    rings = 0;
    mapping = 0;
    asked = released = 0;
    keeps = drivers_before = 0;
    memset(&net, 0, sizeof net);
    memset(&above, 0, sizeof above);
    memset(&list, 0, sizeof list);
    memset(&clock, 0, sizeof clock);
    memset(&memory, 0, sizeof memory);
#if HV_IP_NET == 4
    memset(&page, 0, sizeof page);
    mode_before = -1;
#endif
    memset(root, 0, sizeof root);
    memset(leaves, 0, sizeof leaves);
    mapped(BAR, 0x18);
    mapped(PAGE, 0x18);
    mapped((uint64_t)(uintptr_t)&ring_memory, 0);
    mapped((uint64_t)(uintptr_t)(&ring_memory + 1) - 1, 0);
}
/** The same, and the program as it is behind card_find(). */
static void anew(void)
{
    static IpLookFunction room;
    fresh();
    system_table = &table;
    bs = &services;
#if HV_IP_NET == 4
    ip_look_page_size(&page, 0, 0);
#endif
    CHECK(!processor_read());
    clock = (IpClock){1000000000u, 0, 0, 0};
    place = NicPlace;
    config = PAGE;
    CHECK(ip_look_pci(ip_card_read, 0, note, &list, &room) == 2);
}
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }
/** Registers as they were before, no memory of the firmware's lost, and its drivers asked back `connects` times. An
 * AQtion that no driver held any more may start no transfer until the next one lets it. */
static void as_before(int connects)
{
    const int ours = HV_IP_NET == 4 && strchr(events, 'D') && !firmware.drivers && !firmware.silent;
    CHECK((machine[Nic].reg[1] & 0xffff) == (ours ? before & ~4u : before));
    for (unsigned i = 2; i < 64; ++i) CHECK(machine[Nic].reg[i] == as_found[i]);
#if HV_IP_NET == 4
    CHECK(!strstr(said_text, "up to 25 seconds") == !chip_writes); /* the screen announces only a wait that comes */
#endif
    CHECK(machine[Bridge].reg[BridgeLink / 4] == 0x10110043);
    CHECK(connected == connects && !pool);
}

#if HV_IP_NET != 2
static void check_good(void)
{
    anew();
    CHECK(!port_take());
    CHECK(happened("EDMlAR") && (machine[Nic].reg[1] & 0x407) == 0x406);
    CHECK(machine[Bridge].reg[BridgeLink / 4] == (HV_IP_NET == 4 ? 0x10110043u : 0x10110042u)); /* L0s off, L1 as it was */
    CHECK(strstr(said_text, WAY_LINES));
    CHECK(!card_back());
    CHECK(happened("EDMlARSUFLC"));
    CHECK(strstr(said_text, ":STOP=OK" FIRMWARE("OK") ":L0S=OK" CONNECTED));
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
    CHECK(is(port_take(), "NET ENABLE") && !card_back() && happened("E"));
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
        CHECK(is(port_take(), "LINK IN USE") && happened("ED") && (machine[Nic].reg[1] & 7) == (command | 6));
        CHECK(!card_back() && happened(command & 4 ? "EDC" : "EDMC")); /* what it had on is not taken from under it */
        as_before(1);
    }
    anew(); /* all have gone, and still it says that something failed */
    firmware.gone = EFI_DEVICE_ERROR;
    CHECK(is(port_take(), "LINK IN USE") && happened("EDM") && !card_back());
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
        CHECK(is(port_take(), "NET BRIDGE") && happened("EDM") && !chip_writes);
        CHECK(!card_back());
        as_before(1);
    }
#if HV_IP_NET == 1
    anew();
    l0s_sticky = 1;
    CHECK(is(port_take(), "NET L0S") && happened("EDMl") && !chip_writes);
    CHECK(!card_back());
    as_before(1);
#endif
}
static void check_rings(void)
{
    static const uint8_t others[] = {0, 1, 4, 5};
    for (unsigned i = 0; i < 2 * sizeof others; ++i) {
        anew();
        if (i & 1) memory.pat = (memory.pat & ~UINT64_C(0xff)) | others[i / 2];
        else memory.mtrr.default_type = others[i / 2];
        CHECK(is(port_take(), "NET NOT WRITE-BACK") && !chip_writes);
        CHECK(!card_back() && happened("EDMlAUFLC"));
        as_before(1);
    }
    anew();
    firmware.map = EFI_UNSUPPORTED;
    CHECK(is(port_take(), "NET MEMORY") && !card_back() && happened("EDMlAFLC"));
    as_before(1);
    anew();
    firmware.elsewhere = 1;
    CHECK(is(port_take(), "NET DEVICE ADDRESS") && !card_back() && happened("EDMlAUFLC"));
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
        CHECK(is(card_back(), BUSY) && happened(BUSY_EVENTS));
        CHECK(strstr(said_text, ":STOP=" BUSY FIRMWARE("NOT STARTED") ":L0S=OK" CONNECTED));
        before = command & ~4u;
        as_before(1);
    }
#if HV_IP_NET == 1
    anew();
    CHECK(!port_take());
    l0s_sticky = 1;
    CHECK(is(card_back(), "NET L0S") && happened("EDMlARSUFLC") && strstr(said_text, ":STOP=OK:L0S=NET L0S:"));
#endif
}
#endif
#if HV_IP_NET == 4
/** The program as a whole, behind fresh(). @return the name in its last line. */
static const char *run(void)
{
    static char name[64];
    CHECK(EfiMain(0, &table) == EFI_ABORTED);
    CHECK(!pool && !watchdog_left && !screen_mode.Mode); /* the text mode is the old one again */
    const char *stop = strstr(wire, "HV:STOCK:STOP:");
    CHECK(stop);
    stop += strlen("HV:STOCK:STOP:");
    const size_t length = strcspn(stop, "\r");
    CHECK(length < sizeof name && !strcmp(stop + length, "\r\n")); /* the last line */
    memcpy(name, stop, length);
    name[length] = 0;
    return name;
}
/** The chip's firmware starts anew at the stop. Whatever that leaves on, free_buffer() asks what the chip can still
 * reach; and if it does not run again, the memory is free all the same, and the program says so. */
static void check_boot(void)
{
    for (uint32_t command = 0; command < 8; ++command) {
        anew();
        found(command);
        chip_leaves = 1;
        CHECK(!port_take() && !card_back() && happened("EDMlARSUFLC"));
        as_before(1);
        anew();
        found(command);
        chip_fails = 1;
        CHECK(!port_take() && is(card_back(), "NET FIRMWARE FAILED") && happened("EDMlARSUFLC"));
        CHECK(strstr(said_text, ":STOP=OK:FIRMWARE=NET FIRMWARE FAILED:L0S=OK" CONNECTED));
        as_before(1);
    }
}
/** Stage A alone: nothing was asked of the firmware's driver, and nothing written to the card. What would write
 * without the events fails where it is written. */
static void untouched(void)
{
    CHECK(!events[0] && !chip_writes);
    as_before(0);
}
static int asked_for(void) { return strstr(said_text, "the letter T here.") != 0; }

/** What the firmware's port and the chip say, to the last digit, on the wire. */
static void check_look(void)
{
    static const char want[] =
        "HV:AQ:CARD:AT=0000000000030000:ID=0000000004C01D6A:SUBSYSTEM=0000000012345678:CLASS=0000000000020000:"
        "REVISION=03:SPEED=03:WIDTH=02\r\n"
        "HV:AQ:CLOCK:HZ=";
    static const char chip_want[] =
        "HV:AQ:RANGE:BAR=00:MEMORY=00000000A0000000:BYTES=0000000000080000\r\n"
        "HV:AQ:STATE:COMMAND=0000000000000003:POWER=00:BAR=00000000A0000000:REGISTERS=OK\r\n"
        "HV:AQ:CHIP:REVISION=0000000000000012:LOGIC=0000000001008502:BOOT=0000000081000000:ASKS=0000000000000000\r\n"
        "HV:AQ:FIRMWARE:VERSION=00000000001A0301:INTERFACE=0000000000000001:ROWS=0000000000000040:STOP=OK\r\n"
        "HV:AQ:PORT:LINK=0000000000000031:SPEED=1G:MAKER=021122:ADDRESS=OK\r\n"
        "HV:STOCK:STOP:AQ LOOK DONE\r\n";
    fresh();
    CHECK(is(run(), "AQ LOOK DONE") && asked_for() && stalls == 600 + 200); /* nobody at the keys */
    untouched();
    CHECK(strstr(wire, "HV:CFG:V=") && strstr(wire, ":FIX=0000000000000095:") && strstr(wire, want) && strstr(wire, chip_want));
    CHECK(!strstr(wire, "Stage B") && !strstr(wire, "334455") && !strstr(said_text, "334455"));
    char pc[32]; /* the address that the other PC has to have */
    snprintf(pc, sizeof pc, " %u.%u.%u.%u,", cable.pc[0], cable.pc[1], cable.pc[2], cable.pc[3]);
    CHECK(strstr(said_text, pc) && !strstr(said_text, "The chip is being started."));
    CHECK(strstr(said_text, "HV:AQ:START\r\n") && strstr(said_text, "HV:AQ:PORT:LINK=31:SPEED=1G:"));
}
/** Which key takes the port. */
static void check_keys(void)
{
    static const Key no[] = {{2, 'x', 0}, {2, '\r', 0}, {2, 0, 0x17}, {2, 'T', 0x17}, {0, 'T', 0}}; /* the last: too early */
    for (unsigned i = 0; i < sizeof no / sizeof *no; ++i) {
        fresh();
        keys[0] = no[i];
        CHECK(is(run(), "AQ LOOK DONE") && key_next == 1);
        untouched();
    }
    for (unsigned i = 0; i < 2; ++i) {
        fresh();
        keys[0] = (Key){2, i ? 'T' : 't', 0};
        keys[1] = (Key){4, 'q', 0};
        CHECK(is(run(), "AQ DONE") && key_next == 2 && happened("EDMlARSUFLC"));
        CHECK(strstr(wire, "HV:AQ:SERVES\r\nHV:AQ:UP=0000000000000001:SPEED=1G\r\nHV:AQ:END=KEY:"));
        /* The screen says before each long silence how long it can be. */
        const char *starts = strstr(said_text, "up to 45 seconds"), *stops = strstr(said_text, "up to 25 seconds");
        CHECK(starts && starts < strstr(said_text, "HV:AQ:START:BAR=") && stops > strstr(said_text, "HV:AQ:END=KEY:"));
        CHECK(stops < strstr(said_text, "HV:AQ:BACK=") && !strstr(wire, "seconds"));
        as_before(1);
    }
    fresh(); /* a second letter does not come from the first one */
    keys[0] = (Key){2, 'x', 0};
    keys[1] = (Key){1, 'T', 0};
    CHECK(is(run(), "AQ LOOK DONE"));
    untouched();
}
/** Ports whose registers cannot be read without a write, or are not there: nobody knows what stage B would meet, so the
 * letter does nothing. */
static void check_closed(void)
{
    for (unsigned i = 1; i < 4; ++i) { /* bit 0: memory decoding is off, bit 1: it sleeps */
        const char *why = i & 1 ? "MEMORY OFF" : "ASLEEP";
        char state[40];
        fresh();
        if (i & 1) found(0);
        if (i & 2) machine[Nic].reg[(Power + 4) / 4] = as_found[(Power + 4) / 4] = 3;
        keys[0] = (Key){2, 'T', 0};
        CHECK(is(run(), why) && !asked_for() && !chip_reads);
        snprintf(state, sizeof state, ":REGISTERS=%s\r\n", why);
        CHECK(strstr(wire, state) && !strstr(wire, "HV:AQ:CHIP:"));
        untouched();
    }
    /* BAR 0 as the firmware knows it: just large enough, too small, elsewhere, no memory; and the range of another BAR. */
    static const struct { uint64_t bytes, moved; uint8_t kind, bar; const char *why; } bar[] = {
        {0x15000, 0, 0, 0, "AQ LOOK DONE"}, {0x14fff, 0, 0, 0, "NET RANGE"}, {0x80000, 0x80000, 0, 0, "NET RANGE"},
        {0x80000, 0, 1, 0, "NET RANGE"}, {0x80000, 0, 0, 2, "NET RANGE"}};
    for (unsigned i = 0; i < sizeof bar / sizeof *bar; ++i) {
        fresh();
        firmware.bytes = bar[i].bytes;
        firmware.moved = bar[i].moved;
        firmware.kind = bar[i].kind;
        firmware.bar = bar[i].bar;
        CHECK(is(run(), bar[i].why) && asked_for() == !i && !chip_reads == (i != 0));
        CHECK(strstr(wire, i ? ":REGISTERS=NET RANGE\r\n" : ":REGISTERS=OK\r\n"));
        untouched();
    }
    fresh();
    machine[Nic].reg[4] = as_found[4] = 0;
    CHECK(is(run(), "NET BAR") && !asked_for() && !chip_reads);
    untouched();
    for (unsigned i = 0; i < 2; ++i) {
        fresh();
        pat_value = PAT | UINT64_C(1) << 24; /* PA3, with which the BAR is mapped, is WC; configuration space gets PA2 */
        mapped(PAGE, 0x10);
        if (i) leaves[0][BAR >> 30] = 0;
        CHECK(is(run(), i ? "NET NOT MAPPED" : "NET NOT UNCACHED") && !asked_for() && !chip_reads);
        untouched();
    }
}
/** Which card it is, before anything else is looked at. */
static void check_cards(void)
{
    static const struct { uint32_t id; const char *why; } other[] = {
        {0x10d38086, "AQ NONE"}, {0xd1071d6a, "NET FIRST GENERATION"}, {0x00c01d6a, "NET CARD"}, {0x04c11d6a, "NET CARD"}};
    for (unsigned i = 0; i < sizeof other / sizeof *other; ++i) {
        char head[64];
        fresh();
        machine[Nic].reg[0] = other[i].id;
        CHECK(is(run(), other[i].why) && !asked_for() && !chip_reads);
        snprintf(head, sizeof head, "HV:AQ:CARD:AT=0000000000030000:ID=%016X:", other[i].id);
        CHECK(strstr(wire, head));
        untouched();
    }
    for (unsigned i = 0; i < 2; ++i) { /* a second port: of another maker, or of this one */
        fresh();
        machine[Other].at = 0x16 << 11;
        machine[Other].reg[0] = i ? 0x94c01d6a : 0x10d38086;
        machine[Other].reg[2] = 0x02000000;
        CHECK(is(run(), i ? "NET TWO CARDS" : "AQ LOOK DONE") && asked_for() == !i);
        untouched();
    }
}
/** Which card there is, is said also where the program cannot go on for want of a clock. */
static void check_clock(void)
{
    fresh();
    acpi[0x300] = 0; /* the table with the timer has another name */
    const char *why = run();
    CHECK(!is(why, "AQ LOOK DONE") && !is(why, "AQ NONE") && strstr(wire, "HV:AQ:CARD:AT=0000000000030000:ID=0000000004C01D6A:"));
    CHECK(!asked_for() && !chip_reads);
    untouched();
}
/** A chip that our driver would refuse is not offered. */
static void check_chip(void)
{
    static const struct { uint32_t at, value; const char *why; } wrong[] = {
        {IpNetVersion, 0, "NET VERSION"}, {IpNetInterface, 2, "NET INTERFACE"}, {IpNetLimits, 9 << 16, "NET FILTER BASE"},
        {IpNetTurn, 1, "NET WINDOW"}, {IpNetBoot, ~0u, "NET NO ANSWER"}};
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; ++i) {
        fresh();
        chip[wrong[i].at / 4] = wrong[i].value;
        CHECK(is(run(), wrong[i].why) && !asked_for());
        untouched();
    }
    fresh(); /* the firmware puts its address there when it boots: stage B may still find one */
    chip[IpNetMac / 4] = chip[IpNetMac / 4 + 1] = 0;
    CHECK(is(run(), "AQ LOOK DONE") && strstr(wire, ":MAKER=000000:ADDRESS=NET ADDRESS\r\n"));
    untouched();
    fresh(); /* it asks for a firmware already now: stage B would end with that name */
    chip[IpNetAsk / 4] = 0xffff0001;
    keys[0] = (Key){2, 'T', 0};
    CHECK(is(run(), "LINK WANTS FIRMWARE") && !asked_for() && strstr(wire, ":ASKS=00000000FFFF0001\r\n"));
    untouched();
    fresh(); /* the other bits have no meaning that the three know */
    chip[IpNetAsk / 4] = 0xfffffffe;
    CHECK(is(run(), "AQ LOOK DONE") && asked_for());
    untouched();
    fresh(); /* it asks only behind the boot of stage B */
    chip_wants = 1;
    keys[0] = (Key){2, 'T', 0};
    CHECK(is(run(), "LINK WANTS FIRMWARE") && happened("EDMlAUFLC") && strstr(wire, "HV:AQ:START:BAR="));
    CHECK(strstr(wire, ":STOP=OK:FIRMWARE=LINK WANTS FIRMWARE:"));
    as_before(1);
}
/** More lines than a screen holds: output() refuses one that pushes another out. */
static void check_pages(void)
{
    fresh();
    screen_rows = 26;
    firmware.ranges = 8;
    CHECK(is(run(), "AQ LOOK DONE") && strstr(said_text, "Screen full.") && strstr(said_text, "HV:AQ:PART=03"));
    CHECK(!strstr(wire, "Screen full.") && !strstr(wire, "HV:AQ:PART="));
    untouched();
    fresh(); /* none while the port is ours: frames would wait for as long as somebody reads */
    screen_rows = 26;
    keys[0] = (Key){2, 'T', 0};
    keys[1] = (Key){4, 'q', 0};
    CHECK(is(run(), "AQ DONE"));
    const char *ours = strstr(said_text, "HV:AQ:RELEASED=");
    CHECK(ours && strstr(ours, "HV:AQ:BACK=") && !strstr(ours, "Screen full."));
    as_before(1);
}
#elif HV_IP_NET == 2
/** The negative `net-in-use`. */
static void check_in_use(void)
{
    for (uint32_t command = 0; command < 8; ++command) {
        anew();
        found(command);
        CHECK(is(port_take(), "LINK IN USE") && happened("E") && !card_back() && !chip_writes);
        CHECK(!strstr(said_text, "HV:NET:BACK"));
        as_before(0);
    }
}
#endif

int main(void)
{
#if HV_IP_NET == 2
    check_in_use();
#else
    check_good();
    check_release();
    check_way();
    check_rings();
    check_stop();
#endif
#if HV_IP_NET == 4
    check_boot();
    check_look();
    check_keys();
    check_closed();
    check_cards();
    check_clock();
    check_chip();
    check_pages();
#endif
    puts("ip_net_echo_test: ok");
    return 0;
}
