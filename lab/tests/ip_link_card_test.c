/** @file Host test of firmware/ip_link_card.h on a firmware made here: the card behind two bridges, a driver that holds
 * it, another card, and one at the same place of another segment. It asks in which order the card is taken, what each
 * answer of that firmware leads to, and that a refusal gives back what was taken.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include /Ibuild\tools\edk2\MdePkg\Include\X64
 *    lab\tests\ip_link_card_test.c */
#include <Uefi.h>
#include <Protocol/PciIo.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); return 1; } } while (0)
/** The same inside the firmware's functions, which cannot say it to their caller. */
#define MUST(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); exit(1); } } while (0)

/* ---- what ip_loader.c has in front of the header ---- */
static char said[4096];
static void ip_out(const char *text) { strcat_s(said, sizeof said, text); }
static void ip_field(const char *name, uint64_t value)
{
    char digits[24];
    sprintf_s(digits, sizeof digits, "%llX", (unsigned long long)value);
    ip_out(name); ip_out(digits);
}
static uint32_t ip_card_read(void *ctx, uint32_t address);
#include "../../firmware/ip_link_card.h"

/* ---- the machine ---- */
enum { Far, Near, Card, Other, Functions, CardPlace = 3 << 8 };
#define CONFIG UINT64_C(0xe0300000)
#define BAR 0xfea20000u
typedef struct { uint32_t at, reg[64]; } Function;
static Function function[Functions];

static uint32_t ip_card_read(void *ctx, uint32_t address)
{
    (void)ctx;
    for (unsigned i = 0; i < Functions; ++i)
        if (function[i].at == (address & 0xffff00)) return function[i].reg[address >> 2 & 63];
    return ~0u;
}
uint32_t ip_mmcfg_read(uint64_t at) { return at - CONFIG < 256 ? function[Card].reg[(at - CONFIG) / 4] : ~0u; }
void ip_mmcfg_write16(uint64_t at, uint32_t value) { (void)at; (void)value; MUST(!"the chip is not touched here"); }

/* ---- the firmware ---- */
typedef struct { EFI_PCI_IO_PROTOCOL io; UINTN segment, bus, device, function; } Port;
static Port port[3]; /* another segment, another card, ours */
static struct {
    EFI_STATUS locate, enable, gone, told;
    int drivers, stays; /* on the card; those that DisconnectController() leaves */
    int sticky, cleans; /* bus mastering cannot go off; a driver that is told to go switches the card off itself */
} firmware;
static char events[16]; /* E enabled, D driver sent away, M bus mastering off, C drivers may come back */
static int pool;        /* allocations that nobody has freed */
static void event(char c) { const size_t n = strlen(events); if (n + 1 < sizeof events) events[n] = c; }

static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE type, EFI_GUID *guid, VOID *key, UINTN *count, EFI_HANDLE **handles)
{
    MUST(type == ByProtocol && guid == &link_pci_io && !key);
    if (firmware.locate != EFI_SUCCESS) return firmware.locate;
    *handles = malloc(sizeof port / sizeof *port * sizeof **handles);
    MUST(*handles);
    ++pool;
    *count = sizeof port / sizeof *port;
    for (UINTN i = 0; i < *count; ++i) (*handles)[i] = &port[i];
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI protocol(EFI_HANDLE handle, EFI_GUID *guid, VOID **interface)
{
    MUST(guid == &link_pci_io);
    *interface = handle; /* the protocol is the first member */
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI free_pool(VOID *at) { free(at); --pool; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI information(EFI_HANDLE handle, EFI_GUID *guid, EFI_OPEN_PROTOCOL_INFORMATION_ENTRY **entry, UINTN *count)
{
    MUST(handle == &port[2] && guid == &link_pci_io);
    if (firmware.told != EFI_SUCCESS) return firmware.told;
    *count = (UINTN)firmware.drivers + 1; /* the last one only looks */
    *entry = calloc(*count, sizeof **entry);
    MUST(*entry);
    ++pool;
    for (UINTN i = 0; i < *count; ++i)
        (*entry)[i].Attributes = i + 1 < *count ? EFI_OPEN_PROTOCOL_BY_DRIVER : EFI_OPEN_PROTOCOL_GET_PROTOCOL;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI disconnect(EFI_HANDLE handle, EFI_HANDLE driver, EFI_HANDLE child)
{
    MUST(handle == &port[2] && !driver && !child); /* all drivers, and what is on top of them */
    event('D');
    if (firmware.cleans) function[Card].reg[1] = 0;
    firmware.drivers = firmware.stays;
    return firmware.gone;
}
static EFI_STATUS EFIAPI connect(EFI_HANDLE handle, EFI_HANDLE *driver, EFI_DEVICE_PATH_PROTOCOL *rest, BOOLEAN recursive)
{
    MUST(handle == &port[2] && !driver && !rest && recursive);
    event('C');
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI location(EFI_PCI_IO_PROTOCOL *io, UINTN *segment, UINTN *bus, UINTN *device, UINTN *number)
{
    const Port *p = (const Port *)io;
    *segment = p->segment; *bus = p->bus; *device = p->device; *number = p->function;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI attributes(EFI_PCI_IO_PROTOCOL *io, EFI_PCI_IO_PROTOCOL_ATTRIBUTE_OPERATION what, UINT64 bits, UINT64 *result)
{
    uint32_t *command = &function[Card].reg[1];
    MUST(io == &port[2].io && !result);
    if (what == EfiPciIoAttributeOperationEnable && bits == (EFI_PCI_IO_ATTRIBUTE_MEMORY | EFI_PCI_IO_ATTRIBUTE_BUS_MASTER)) {
        event('E');
        if (firmware.enable == EFI_SUCCESS) *command |= 6;
        return firmware.enable;
    }
    MUST(what == EfiPciIoAttributeOperationDisable && bits == EFI_PCI_IO_ATTRIBUTE_BUS_MASTER);
    event('M');
    if (!firmware.sticky) *command &= ~4u;
    return EFI_SUCCESS;
}
static EFI_BOOT_SERVICES services = {
    .LocateHandleBuffer = locate, .HandleProtocol = protocol, .FreePool = free_pool, .OpenProtocolInformation = information,
    .DisconnectController = disconnect, .ConnectController = connect};

/** Everything as it should be: 00:01.0 leads to bus 1, 01:00.0 to bus 3, and there is the card. */
static void anew(void)
{
    memset(function, 0, sizeof function);
    memset(port, 0, sizeof port);
    memset(&firmware, 0, sizeof firmware);
    memset(&link_card, 0, sizeof link_card);
    memset(&link_card_list, 0, sizeof link_card_list);
    said[0] = 0;
    memset(events, 0, sizeof events);
    function[Far] = (Function){1 << 11, {[0] = 0x14b81022, [1] = 7, [2] = 0x06040000, [3] = 1 << 16, [6] = 0x030100}};
    function[Near] = (Function){1 << 16, {[0] = 0x14b91022, [1] = 7, [2] = 0x06040000, [3] = 1 << 16, [6] = 0x030301}};
    function[Card] = (Function){3 << 16, {[0] = 0x10d38086, [1] = 3, [2] = 0x02000000, [4] = BAR}};
    function[Other] = (Function){2 << 11, {[0] = 0x100f8086, [1] = 7, [2] = 0x02000000, [4] = 0xfea00000}};
    for (unsigned i = 0; i < 3; ++i) port[i].io = (EFI_PCI_IO_PROTOCOL){.GetLocation = location, .Attributes = attributes};
    port[0].segment = 1;
    port[0].bus = port[2].bus = 3;
    port[1].device = 2;
    firmware.drivers = 1;
}
static uint64_t registers;
static const char *take(void) { registers = 0; return link_card_take(&services, CardPlace, CONFIG, &registers); }
static int is(const char *stop, const char *want) { return stop && !strcmp(stop, want); }

static int check_taken(void)
{
    anew();
    CHECK(!take() && registers == BAR && !strcmp(events, "EDM") && !pool);
    CHECK(function[Card].reg[1] == 3); /* it may not write to what was the driver's */
    CHECK(!strcmp(said, "HV:IP:PACKETS:CARD=300:ENABLED=0:GONE=0:BEFORE=1:DRIVERS=0:COMMAND=3:REGISTERS=FEA20000\r\n"
                        "HV:IP:PACKETS:BRIDGE=100:COMMAND=7\r\nHV:IP:PACKETS:BRIDGE=8:COMMAND=7\r\n"));
    /* Nobody held it: nothing has to come back. */
    anew();
    firmware.drivers = 0;
    CHECK(!take() && registers == BAR);
    link_card_back(&services);
    CHECK(!strchr(events, 'C'));
    /* On a root bus, which no bridge names. */
    anew();
    function[Near].reg[6] = 0x040401;
    CHECK(!take() && !strstr(said, "BRIDGE="));
    return 0;
}
/** The driver was not touched, and a refusal does not touch it either. */
static int check_alone(void)
{
    anew();
    function[Card].reg[0] = 0x100f8086;
    CHECK(is(take(), "NET CARD") && !events[0]);
    anew();
    firmware.locate = EFI_NOT_FOUND;
    CHECK(is(take(), "LINK IN USE") && !events[0]);
    anew();
    port[2].bus = 4; /* the one at our place is in another segment */
    CHECK(is(take(), "LINK IN USE") && !events[0] && !pool);
    anew();
    firmware.enable = EFI_UNSUPPORTED;
    CHECK(is(take(), "NET BRIDGE") && !strcmp(events, "E"));
    link_card_back(&services);
    CHECK(!strcmp(events, "E") && firmware.drivers == 1 && !pool);
    return 0;
}
/** The driver was sent away, or it was tried: then a refusal lets the firmware's drivers have the port, once. */
static int gives_back(const char *want)
{
    CHECK(is(take(), want) && !pool && !strchr(events, 'C'));
    link_card_back(&services);
    link_card_back(&services);
    const char *first = strchr(events, 'C');
    CHECK(first && !first[1]);
    return 0;
}
static int check_refused(void)
{
    for (int cleans = 0; cleans < 2; ++cleans) {
        anew(); firmware.stays = 1; firmware.cleans = cleans;
        CHECK(!gives_back("LINK IN USE") && !strchr(events, 'M')); /* it is still the driver's */
        anew(); firmware.told = EFI_OUT_OF_RESOURCES; firmware.cleans = cleans;
        CHECK(!gives_back("LINK IN USE"));
    }
    anew(); firmware.gone = EFI_DEVICE_ERROR; firmware.stays = 1;
    CHECK(!gives_back("LINK IN USE"));
    anew(); firmware.gone = EFI_DEVICE_ERROR;
    CHECK(!gives_back("LINK IN USE"));
    anew(); firmware.sticky = 1;
    CHECK(!gives_back("LINK IN USE"));
    anew(); function[Card].reg[4] = BAR | 4; /* a BAR of 64 bits is another chip's */
    CHECK(!gives_back("NET BAR"));
    for (unsigned bridge = Far; bridge <= Near; ++bridge) for (uint32_t command = 0; command < 8; ++command) {
        anew();
        function[bridge].reg[1] = command;
        if ((command & 6) == 6) CHECK(!take());
        else CHECK(!gives_back("NET BRIDGE"));
        CHECK(strstr(said, "BRIDGE=100:") && strstr(said, "BRIDGE=8:"));
    }
    anew(); function[Other].reg[3] = 1 << 16; function[Other].reg[6] = 0x030300; /* two bridges name bus 3 */
    CHECK(!gives_back("NET BRIDGE"));
    return 0;
}
static int check_still(void)
{
    anew();
    CHECK(!take());
    said[0] = 0;
    CHECK(!link_card_still(&services) && !strcmp(said, "HV:IP:PACKETS:STILL=0\r\n"));
    firmware.drivers = 1;
    CHECK(is(link_card_still(&services), "LINK IN USE"));
    firmware.told = EFI_NOT_FOUND;
    CHECK(is(link_card_still(&services), "LINK IN USE") && !pool);
    return 0;
}

int main(void)
{
    if (check_taken() || check_alone() || check_refused() || check_still()) return 1;
    puts("ip_link_card: good");
    return 0;
}
