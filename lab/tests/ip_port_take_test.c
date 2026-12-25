/** @file Host test of firmware/ip_port_take.h on a firmware made here: the card behind two bridges, a driver that holds
 * it, another card, and one at the same place of another segment. It asks in which order the card is taken, what each
 * answer of that firmware leads to, and that a refusal gives back what was taken.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include /Ibuild\tools\edk2\MdePkg\Include\X64
 *    lab\tests\ip_port_take_test.c
 * Add /DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0403 /DHV_IP_LINK=1 /DHV_IP_LINK_START=2 for the
 * negative that does not ask the driver to go, and with /DHV_IP_LINK=2 /DHV_IP_LINK_START=3 in the place of the
 * last two for the one that leaves the I/O ports on. */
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
static void port_write(void *ctx, uint32_t address, uint32_t value);
#define PORT_L0S_WRITE port_write
#include "../../firmware/ip_port_take.h"

/* ---- the machine ---- */
enum { Far, Near, Card, Other, Functions, CardPlace = 3 << 8, Express = 0x40, LinkControl = 0x50 };
typedef struct { uint32_t at, reg[64]; } Function;
static Function function[Functions];
static int l0s_sticks;
static char events[32]; /* E enabled, D driver sent away, M bus mastering off, P I/O ports off, A memory on, L l L0s off and on, C drivers may come back */
static void event(char c) { const size_t n = strlen(events); if (n + 1 < sizeof events) events[n] = c; }

static uint32_t ip_card_read(void *ctx, uint32_t address)
{
    (void)ctx;
    for (unsigned i = 0; i < Functions; ++i)
        if (function[i].at == (address & 0xffff00)) return function[i].reg[address >> 2 & 63];
    return ~0u;
}
static void port_write(void *ctx, uint32_t address, uint32_t value)
{
    (void)ctx;
    MUST(address == (function[Near].at | LinkControl)); /* Link Control of the nearest bridge, and nothing else */
    event(value & 1 ? 'l' : 'L');
    if (!l0s_sticks) function[Near].reg[LinkControl / 4] = (function[Near].reg[LinkControl / 4] & 0xffff0000) | value;
}

/* ---- the firmware ---- */
typedef struct { EFI_PCI_IO_PROTOCOL io; UINTN segment, bus, device, function; } Port;
static Port port[3]; /* another segment, another card, ours */
static struct {
    EFI_STATUS locate, enable, gone, told;
    int drivers, stays; /* on the card; those that DisconnectController() leaves */
    UINT32 as;          /* how they hold it */
    int sticky, cleans; /* bits of the command register that nobody can switch off; a driver that is told to go
                         * switches the card off itself, 2: all but its memory ranges */
    int fixed;          /* bits that nobody can switch on behind the driver */
    int portless;       /* it refuses each request that names I/O ports */
} firmware;
static int pool; /* allocations that nobody has freed */

static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE type, EFI_GUID *guid, VOID *key, UINTN *count, EFI_HANDLE **handles)
{
    MUST(type == ByProtocol && guid == &port_pci_io && !key);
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
    MUST(guid == &port_pci_io);
    *interface = handle; /* the protocol is the first member */
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI free_pool(VOID *at) { free(at); --pool; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI information(EFI_HANDLE handle, EFI_GUID *guid, EFI_OPEN_PROTOCOL_INFORMATION_ENTRY **entry, UINTN *count)
{
    MUST(handle == &port[2] && guid == &port_pci_io);
    if (firmware.told != EFI_SUCCESS) return firmware.told;
    *count = (UINTN)firmware.drivers + 1; /* the last one only looks */
    *entry = calloc(*count, sizeof **entry);
    MUST(*entry);
    ++pool;
    for (UINTN i = 0; i < *count; ++i)
        (*entry)[i].Attributes = i + 1 < *count ? firmware.as : EFI_OPEN_PROTOCOL_GET_PROTOCOL;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI disconnect(EFI_HANDLE handle, EFI_HANDLE driver, EFI_HANDLE child)
{
    MUST(handle == &port[2] && !driver && !child); /* all drivers, and what is on top of them */
    event('D');
    if (firmware.cleans) function[Card].reg[1] = firmware.cleans == 2 ? 2 : 0;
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
    MUST(!firmware.drivers); /* the rest is only for a card that nobody uses */
#if HV_IP_LINK_START == 3
    if (what == EfiPciIoAttributeOperationEnable && bits == EFI_PCI_IO_ATTRIBUTE_IO) {
        *command |= 1;
        return EFI_SUCCESS;
    }
#endif
    if (what == EfiPciIoAttributeOperationEnable) {
        MUST(bits == EFI_PCI_IO_ATTRIBUTE_MEMORY);
        event('A');
        *command |= 2 & ~firmware.fixed;
        return firmware.fixed ? EFI_UNSUPPORTED : EFI_SUCCESS;
    }
    MUST(what == EfiPciIoAttributeOperationDisable && (bits == EFI_PCI_IO_ATTRIBUTE_BUS_MASTER || bits == EFI_PCI_IO_ATTRIBUTE_IO));
    const int ports = bits == EFI_PCI_IO_ATTRIBUTE_IO;
    event(ports ? 'P' : 'M');
    if (ports && firmware.portless) return EFI_UNSUPPORTED;
    *command &= ~((ports ? 1u : 4u) & ~(uint32_t)firmware.sticky);
    return EFI_SUCCESS;
}
static EFI_BOOT_SERVICES services = {
    .LocateHandleBuffer = locate, .HandleProtocol = protocol, .FreePool = free_pool, .OpenProtocolInformation = information,
    .DisconnectController = disconnect, .ConnectController = connect};

/** Everything as it should be: 00:01.0 leads to bus 1, 01:00.0 to bus 3, and there is the card. The port above it is a
 * root port with L0s and L1 on. */
static void anew(void)
{
    memset(function, 0, sizeof function);
    memset(port, 0, sizeof port);
    memset(&firmware, 0, sizeof firmware);
    memset(&port_taken, 0, sizeof port_taken);
    memset(events, 0, sizeof events);
    said[0] = 0;
    l0s_sticks = 0;
    function[Far] = (Function){1 << 11, {[0] = 0x14b81022, [1] = 7, [2] = 0x06040000, [3] = 1 << 16, [6] = 0x030100}};
    function[Near] = (Function){1 << 16, {[0] = 0x14b91022, [1] = 0x100007, [2] = 0x06040000, [3] = 1 << 16, [6] = 0x030301,
                                          [0x34 / 4] = Express, [Express / 4] = 4 << 20 | 2 << 16 | 0x10,
                                          [LinkControl / 4] = 0xb0110043}};
    function[Card] = (Function){3 << 16, {[0] = 0x10d38086, [1] = 0x100003, [2] = 0x02000000, [4] = 0xfea20000}};
    function[Other] = (Function){2 << 11, {[0] = 0x100f8086, [1] = 7, [2] = 0x02000000, [4] = 0xfea00000}};
    for (unsigned i = 0; i < 3; ++i) port[i].io = (EFI_PCI_IO_PROTOCOL){.GetLocation = location, .Attributes = attributes};
    port[0].segment = 1;
    port[0].bus = port[2].bus = 3;
    port[1].device = 2;
    firmware.drivers = 1;
    firmware.as = EFI_OPEN_PROTOCOL_BY_DRIVER;
}
static int is(const char *stop, const char *want) { return stop && !strcmp(stop, want); }
static uint32_t command(void) { return function[Card].reg[1] & 7; }
static uint32_t aspm(void) { return function[Near].reg[LinkControl / 4]; }

#if HV_IP_LINK_START == 2
static int check_kept(void)
{
    anew();
    CHECK(is(port_take(&services, CardPlace, 1), "LINK IN USE") && !strcmp(events, "E") && firmware.drivers == 1 && !pool);
    port_back(&services);
    CHECK(!strcmp(events, "E")); /* it was never told to go */
    return 0;
}
#elif HV_IP_LINK_START == 3
static int check_kept(void)
{
    anew(); firmware.cleans = 1; /* the ports are on also where the driver had them off */
    CHECK(!port_take(&services, CardPlace, 0) && !strcmp(events, "EDMA") && command() == 3 && strstr(said, ":COMMAND=3\r\n"));
    anew(); firmware.sticky = 4; /* the other rules stay */
    CHECK(is(port_take(&services, CardPlace, 0), "LINK IN USE"));
    return 0;
}
#else
static const char *take(void) { return port_take(&services, CardPlace, 1); }
static int check_taken(void)
{
    anew();
    CHECK(!take() && !strcmp(events, "EDMPAL") && !pool);
    CHECK(command() == 2); /* it answers in memory only, and may not write to what was the driver's */
    CHECK(aspm() == 0xb0110042); /* L1 and the status above it stay */
    CHECK(!strcmp(said, "HV:IP:PORT:TAKEN=300:ENABLED=0:GONE=0:TOLD=0:BEFORE=1:HELD=0:WAS=3:COMMAND=2\r\n"
                        "HV:IP:PORT:BRIDGE=100:COMMAND=7\r\nHV:IP:PORT:BRIDGE=8:COMMAND=7\r\n"
                        "HV:IP:PORT:WAY=OK:LINK=10050:L0S=1\r\n"));
    CHECK(function[Other].reg[1] == 7);
    port_back(&services); /* a refusal behind it */
    port_back(&services);
    CHECK(!strcmp(events, "EDMPALlC") && aspm() == 0xb0110043); /* L0s first: the driver may use the link at once */
    /* The driver has switched everything off when it went: it answers behind the take. */
    anew(); firmware.cleans = 1;
    CHECK(!take() && command() == 2);
    /* A device without I/O ports, whose firmware refuses that request alone. */
    anew(); firmware.portless = 1; function[Card].reg[1] = 0x100002;
    CHECK(!take() && command() == 2);
    /* Nobody held it: nothing has to come back but L0s. */
    anew(); firmware.drivers = 0;
    CHECK(!take());
    port_back(&services);
    CHECK(!strchr(events, 'C') && strchr(events, 'l'));
    /* On a root bus, which no bridge names. */
    anew(); function[Near].reg[6] = 0x040401;
    CHECK(!take() && !strstr(said, "BRIDGE=") && strstr(said, "WAY=OK:LINK=0:L0S=0"));
    /* Another device than the chip of ip_net_82574.h: the port above it stays as it is, also on the way back. */
    anew();
    CHECK(!port_take(&services, CardPlace, 0) && !strcmp(events, "EDMPA") && aspm() == 0xb0110043);
    port_back(&services);
    CHECK(!strcmp(events, "EDMPAC") && aspm() == 0xb0110043);
    return 0;
}
/** The driver was not touched, and a refusal does not touch it either. */
static int check_alone(void)
{
    anew(); firmware.locate = EFI_NOT_FOUND;
    CHECK(is(take(), "LINK IN USE") && !events[0]);
    anew(); port[2].bus = 4; /* the one at our place is in another segment */
    CHECK(is(take(), "LINK IN USE") && !events[0] && !pool);
    anew(); firmware.enable = EFI_UNSUPPORTED;
    CHECK(is(take(), "NET BRIDGE") && !strcmp(events, "E") && strstr(said, "TAKEN=300:ENABLED="));
    port_back(&services);
    CHECK(!strcmp(events, "E") && firmware.drivers == 1 && !pool);
    return 0;
}
/** The driver was sent away, or it was tried: then a refusal lets the firmware's drivers have the port, once. */
static int gives_back(const char *want)
{
    const uint32_t link = aspm();
    CHECK(is(take(), want) && !pool && !strchr(events, 'C'));
    port_back(&services);
    port_back(&services);
    const char *first = strchr(events, 'C');
    CHECK(first && !first[1] && aspm() == link);
    return 0;
}
static int check_refused(void)
{
    static const UINT32 holds[] = {EFI_OPEN_PROTOCOL_BY_DRIVER, EFI_OPEN_PROTOCOL_EXCLUSIVE,
                                   EFI_OPEN_PROTOCOL_BY_DRIVER | EFI_OPEN_PROTOCOL_EXCLUSIVE};
    for (int cleans = 0; cleans < 3; ++cleans) { /* 2: the command register is as it should be, and still it is no good */
        for (unsigned i = 0; i < sizeof holds / sizeof *holds; ++i) { /* a driver, or a program */
            anew(); firmware.stays = 1; firmware.cleans = cleans; firmware.as = holds[i];
            CHECK(!gives_back("LINK IN USE") && !strchr(events, 'M')); /* it is still theirs */
        }
        anew(); firmware.told = EFI_OUT_OF_RESOURCES; firmware.cleans = cleans;
        CHECK(!gives_back("LINK IN USE") && !strchr(events, 'M'));
        for (int stays = 0; stays < 2; ++stays) {
            anew(); firmware.gone = EFI_DEVICE_ERROR; firmware.stays = stays; firmware.cleans = cleans;
            CHECK(!gives_back("LINK IN USE") && !strchr(events, 'M'));
        }
    }
    /* The command register decides, not what the firmware said. */
    anew(); firmware.sticky = 4;
    CHECK(!gives_back("LINK IN USE") && command() == 6);
    anew(); firmware.sticky = 1;
    CHECK(!gives_back("LINK IN USE") && command() == 3);
    anew(); firmware.portless = 1;
    CHECK(!gives_back("LINK IN USE") && command() == 3);
    anew(); firmware.fixed = 2; firmware.cleans = 1;
    CHECK(!gives_back("LINK IN USE") && !command());
    anew(); firmware.fixed = 2; /* it has it already */
    CHECK(!take() && command() == 2);
    for (unsigned bridge = Far; bridge <= Near; ++bridge) for (uint32_t bits = 0; bits < 8; ++bits) {
        anew();
        function[bridge].reg[1] = (function[bridge].reg[1] & ~7u) | bits;
        if ((bits & 6) == 6) CHECK(!take());
        else CHECK(!gives_back("NET BRIDGE") && !strchr(events, 'L') && strstr(said, "WAY=NET BRIDGE"));
        CHECK(strstr(said, "BRIDGE=100:") && strstr(said, "BRIDGE=8:"));
    }
    anew(); function[Other].reg[3] = 1 << 16; function[Other].reg[6] = 0x030300; /* two bridges name bus 3 */
    CHECK(!gives_back("NET BRIDGE"));
    anew(); l0s_sticks = 1;
    CHECK(!gives_back("NET L0S"));
    return 0;
}
static int check_still(void)
{
    anew();
    CHECK(!take());
    said[0] = 0;
    CHECK(!port_still(&services) && !strcmp(said, "HV:IP:PORT:STILL=0\r\n"));
    firmware.drivers = 1;
    CHECK(is(port_still(&services), "LINK IN USE"));
    firmware.told = EFI_NOT_FOUND;
    CHECK(is(port_still(&services), "LINK IN USE") && !pool);
    return 0;
}
#endif

int main(void)
{
#if HV_IP_LINK_START
    if (check_kept()) return 1;
#else
    if (check_taken() || check_alone() || check_refused() || check_still()) return 1;
#endif
    puts("ip_port_take: good");
    return 0;
}
