/** @file Host test of the order in firmware/ip_loader.c with HV_IP_LINK: take_over() and connect_before() run
 * here as they are, up to the first allocation, which fails. The headers that ask the machine are replaced by
 * steps that know what has to be true when they are called:
 *   the drivers are connected once, in front of every question, and never behind the take of the device, which
 *   would give it back to its driver;
 *   the take is the first change, behind every question about the device;
 *   behind the drivers the log port is ours again, and the guest finds what they have left there;
 *   boot() asks once more who holds the device, before it looks for the boot manager.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0403
 *    /DHV_IP_LINK=1 /DHV_IP_LINK_SHARED=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1 /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 lab\tests\ip_loader_test.c
 * With /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_PACKETS=1 in the place of the class and of SHARED it is the image that takes
 * orders as packets: two questions more, and a machine without a serial port is good enough. With /DHV_IP_IOMMU=4 behind
 * that also the questions about the machine's IOMMU: they get the place of the device that was chosen, and the block gets
 * the pages that unit_room() has counted. */
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <Pi/PiMultiPhase.h>
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/MpService.h>
#include <Protocol/PciIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma warning(disable : 4100 4189 4505 4702) /* what the steps below leave unused of the loader */

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

/* ---- the log port: a UART at 3F8h ---- */
typedef struct { uint8_t dll, dlm, ier, fcr, lcr, mcr, scr; } Uart;
static Uart com1;
static unsigned busy; /* a character is still on its way: so many reads of LSR */
static int uart_gone;
static unsigned touched; /* accesses to any port */
static char said[65536];
static size_t said_bytes;
static uint8_t port_in(uint16_t port)
{
    ++touched;
    if (uart_gone) return 0xff;
    switch (port - 0x3f8) {
    case 0: return com1.lcr & 0x80 ? com1.dll : 0;
    case 1: return com1.lcr & 0x80 ? com1.dlm : com1.ier;
    case 2: return com1.fcr & 1 ? 0xc1 : 0x01;
    case 3: return com1.lcr;
    case 4: return com1.mcr;
    case 5: if (busy) { --busy; return 0; } return 0x60;
    case 7: return com1.scr;
    default: return 0;
    }
}
static void port_out(uint16_t port, uint8_t value)
{
    ++touched;
    if (uart_gone) return;
    switch (port - 0x3f8) {
    case 0:
        if (com1.lcr & 0x80) { com1.dll = value; break; }
        if (said_bytes + 1 < sizeof said) said[said_bytes++] = (char)value;
        busy = 3;
        break;
    case 1: if (com1.lcr & 0x80) com1.dlm = value; else com1.ier = value & 0x0f; break;
    case 2: com1.fcr = value; break;
    case 3: CHECK(!busy); com1.lcr = value; break; /* it would garble the character */
    case 4: com1.mcr = value; break;
    case 7: com1.scr = value; break;
    default: break;
    }
}
#define IP_LOG_IN(port) port_in(port)
#define IP_LOG_OUT(port, value) port_out(port, value)
#define IP_MSR_READ(msr, value) (*(value) = 0, 0)
#define IP_MSR_WRITE(msr, value) ((void)(value), 0)

#include "../../firmware/hv_config.h"
#include "../../firmware/ip_host.h"
#include "../../firmware/ip_alike.h"
#include "../../firmware/ip_image.h"
#include "../../firmware/ip_log_card.h"
#include "../../firmware/ip_look.h"
#include "../../firmware/ip_shut.h"
#include "../../firmware/ip_start_page.h"
#include "../../firmware/ip_volume.h"
#include "../../firmware/stock_memory_type.h"

/* ---- the steps ---- */
#if HV_UNIT_PORT
typedef enum { Map, Processors, Volumes1, Addresses, Look1, Choose, Hide, Shut, Alone, UnitAsk, UnitHide, Lists, Modes, Room,
               Card, Take, State, Steady, Steps } Step;
#elif HV_IP_PACKETS
typedef enum { Map, Processors, Volumes1, Addresses, Look1, Choose, Hide, Shut, Alone, Card, Take, State, Steady, Steps } Step;
#else
typedef enum { Map, Processors, Volumes1, Look1, Choose, Hide, Shut, Alone, Take, State, Steady, Steps } Step;
#endif
static unsigned asked[Steps], connects;
static int refuses; /* this step, or Steps: none */
static int driver;  /* the firmware's driver holds the device */
static int away; /* it was sent away */
static const char refusal[] = "REFUSED HERE";
static const char *step(Step n)
{
    ++asked[n];
    CHECK(connects == 1); /* no question in front of the drivers, and none of them started again */
    for (int i = 0; i < Steps; ++i) if (refuses == i && i != (int)n) CHECK(!asked[i]); /* nothing behind a refusal */
    return refuses == (int)n ? refusal : 0;
}

/* in place of ip_firmware.h */
#define HV_IP_FIRMWARE_H
typedef struct { uint8_t firmware[16]; uint64_t flags; } Probe;
typedef struct { uint8_t *at; UINTN bytes, stride; } FirmwareMap;
static const char *probe_begin(Probe *p) { p->flags = 0; return 0; }
static void probe_end(const Probe *p) { (void)p; }
static void map_drop(EFI_BOOT_SERVICES *services, FirmwareMap *m) { (void)services; m->at = 0; m->bytes = 0; }
static const char *map_read(EFI_BOOT_SERVICES *services, FirmwareMap *m) { (void)services; (void)m; return step(Map); }
static const uint8_t *acpi_at(void *ctx, uint64_t pa, uint32_t len) { (void)ctx; (void)pa; (void)len; return 0; }
static void wait_for_key(EFI_SYSTEM_TABLE *st) { (void)st; }

/* in place of ip_ask.h */
#define HV_IP_ASK_H
enum { AskCpus = 255 };
typedef struct { EFI_HANDLE pick; UINTN count, with; unsigned index; uint8_t own; } Volumes;
static CHAR16 boot_path[] = L"\\none.efi";
static IpAlike ask_first;
static const char *ask_processors(EFI_BOOT_SERVICES *services, const IpMapCpu *m, const uint32_t *ids, uint32_t count, int hides)
{
    CHECK(count == 1 && hides);
    return step(Processors);
}
static const char *volumes_ask(EFI_BOOT_SERVICES *services, EFI_HANDLE own, int before, int say, Volumes *v) { return step(Volumes1); }
static const char *ask_hide(const IpLogPci *on, uint32_t svm_edx, uint64_t pat, uint64_t hwcr, const StockMemoryView *view,
                            uint64_t rsdp, FirmwareMap *map, IpPciHide *h, IpPciWay *w)
{
    CHECK(h->shut.places == 1); /* the device has been chosen */
    h->memory = 0xe0000000u;
    return step(Hide);
}
static const char *ask_state(IpLive *live) { CHECK(away); return step(State); }

/* in place of ip_same.h */
#define HV_IP_SAME_H
enum { LookCpuid, LookMsr, LookFault, LookRegister, LookKinds };
typedef struct { uint32_t of[LookKinds]; } Look;
static Look look_before, look_after;
static const char *look_at(Look *l, int before) { return step(Look1); }
static const char *look_compare(const char *name) { return 0; }
static const char *look_steady(void) { CHECK(away); return step(Steady); } /* what the driver did when it went is over */

/* in place of ip_shut_ask.h */
#define HV_IP_SHUT_ASK_H
static const char *shut_choose(EFI_BOOT_SERVICES *services, uint64_t hwcr, uint64_t reach, int card, IpPciHide *h)
{
    h->shut.place[0].at = 0x208;
    h->shut.places = 1;
    return step(Choose);
}
static uint32_t shut_cuts(const IpShut *s) { CHECK(s->places == 1); return 1; }
static const char *shut_ask(EFI_BOOT_SERVICES *services, const StockMemoryView *view, uint64_t rsdp, FirmwareMap *map,
                            const uint8_t *fadt, uint32_t length, uint32_t cpus, const IpPciHide *h, uint64_t *base, IpShutSleep *sleep)
{
    CHECK(h->memory); /* its contract: behind ask_hide() */
    return step(Shut);
}

/* in place of ip_shut_start.h */
#define HV_IP_SHUT_START_H
static const char *alone_ask(EFI_SYSTEM_TABLE *st, EFI_LOADED_IMAGE_PROTOCOL *loaded) { return step(Alone); }
__declspec(noreturn) static void link_stays(EFI_SYSTEM_TABLE *st, const char *name) { for (;;) {} }

/* in place of ip_port_take.h */
#define HV_IP_PORT_TAKE_H
static const char *port_take(EFI_BOOT_SERVICES *services, uint32_t at, int l0s_off)
{
    CHECK(at == 0x208 && l0s_off == (HV_IP_PACKETS == 1));
    for (int i = 0; i < Take; ++i) CHECK(asked[i] == 1); /* the first change is behind every question */
    const char *why = step(Take);
    if (!why) { driver = 0; away = 1; }
    return why;
}
static int held_again; /* a driver has the device in front of the boot manager */
static const char *port_still(EFI_BOOT_SERVICES *services) { return held_again ? "LINK IN USE" : 0; }
static void port_back(EFI_BOOT_SERVICES *services) { CHECK(!"such an image does not return"); }

#if HV_IP_PACKETS
/* in place of ip_link_ask.h and ip_link_card.h */
#define HV_IP_LINK_ASK_H
#define HV_IP_LINK_CARD_H
static const char link_wait_text[] = ""; /* comes behind the allocations, which fail here */
static const char *link_addresses(EFI_BOOT_SERVICES *services, EFI_HANDLE own, IpUdpCable *cable, IpUdpPeer *peer)
{
    memset(cable, 0, sizeof *cable);
    memset(peer, 0, sizeof *peer);
    return step(Addresses);
}
static const char *link_card_ask(const StockMtrr *mtrr, uint64_t config, uint64_t *registers)
{
    CHECK(config == 0xe0000000u + (0x208u << 12)); /* of the device that was chosen */
    *registers = 0xf0000000u;
    return step(Card);
}
static int random_there = 1;
#define ip_random_there() random_there
#endif

#if HV_UNIT_PORT
/* in place of ip_iommu_take.h, ip_ivrs.h and ip_x2_leave.h; the last two of ip_ask.h too */
#define HV_IP_IOMMU_TAKE_H
#define HV_IP_IVRS_H
#define HV_IP_X2_LEAVE_H
#define IVRS_GOES 1
#define ASK_MODES 1
#define UNIT_PART(tables) (IpIommuDeviceBytes + IpIommuBufferBytes + 0x1000 + ((uint64_t)(tables) << 12))
enum { UnitTables = 7, UnitNested = 4500 };
static struct { uint32_t at; } unit_found;
static uint64_t room_fixed; /* what unit_room() was told that the block has besides */
static const char *unit_ask(uint64_t hwcr, uint32_t svm_edx, const StockMemoryView *view, uint64_t rsdp, FirmwareMap *map,
                            uint32_t port, IpIommuDemand *d)
{
    CHECK(port == 0x208); /* of the device that was chosen */
    unit_found.at = 0x1000;
    d->port = port;
    return step(UnitAsk);
}
static const char *ask_unit(const StockMemoryView *view, uint64_t rsdp, FirmwareMap *map, uint32_t at, IpPciHide *h)
{
    CHECK(at == 0x10 && h->memory);
    return step(UnitHide);
}
static const char *unit_room(const IpMapCpu *memory, uint64_t fixed, const IpIommuDemand *d, const IpShut *shut, uint32_t cuts,
                             uint64_t rings, uint32_t tracking, uint32_t *tables, uint32_t *nested)
{
    CHECK(d->port == 0x208 && shut->places == 1 && shut->place[0].at == 0x208 && cuts == 1);
    CHECK(rings == IP_NET_BYTES && tracking == IP_TRACK_TABLES);
    room_fixed = fixed;
    *tables = UnitTables;
    *nested = UnitNested;
    return step(Room);
}
static const char *unit_build(IpUnit *u, const IpIommuDemand *d, const IpMapHidden hidden[2], uint64_t at, uint32_t tables,
                              uint64_t shut, const IpPciHide *h, uint64_t rings, uint64_t rings_bytes) { return "NEVER"; }
static const char *unit_close(IpMap *nested, uint8_t *ones, const IpIommuDemand *d, const IpPciHide *h) { return "NEVER"; }
typedef struct { FirmwareMap *map; StockMemoryView view; } IvrsMemory;
typedef struct { uint32_t named; } IpAcpiLists;
static const char *ivrs_ask(IvrsMemory *m, uint64_t rsdp, IpAcpiLists *l) { CHECK(m->map); return step(Lists); }
static const char *ivrs_back(IvrsMemory *m, const EFI_SYSTEM_TABLE *st) { return "NEVER"; }
static const char *ivrs_out(IvrsMemory *m, EFI_BOOT_SERVICES *services, EFI_SYSTEM_TABLE *st) { return "NEVER"; }
static const char ask_try[] = "NEVER";
static const char *ask_leave(const StockMemoryView *view, uint64_t rsdp, FirmwareMap *map) { return step(Modes); }
static const void *x2_cpu;
static const char *x2_leave(EFI_BOOT_SERVICES *services, const IpMapCpu *m, const uint32_t *ids, uint32_t count) { return "NEVER"; }
static const char *x2_back(EFI_BOOT_SERVICES *services) { return 0; }
#endif

/* the tables and the processor of this machine, which are not asked */
static const char *one_processor(StockSmpCensus *c) { memset(c, 0, sizeof *c); c->count = 1; return 0; }
static const char *some_timer(IpPmTimer *t) { memset(t, 0, sizeof *t); return 0; }
enum { SomePages = 16 };
static uint64_t map_hidden[2]; /* what the nested map was asked for: at first, and with the closed device known */
static uint32_t map_places[2];
static unsigned map_asked;
static const char *some_pages(uint64_t hidden, uint32_t places, uint32_t *pages)
{
    if (map_asked < 2) {
        map_hidden[map_asked] = hidden;
        map_places[map_asked] = places;
    }
    ++map_asked;
    *pages = SomePages;
    return 0;
}
#define ip_image_parse(image, loaded, out) (memset(out, 0, sizeof *(out)), (const char *)0)
#define ip_admit(ops, out) ((void)(ops), (const char *)0)
#define ip_acpi_find(rsdp, map, ctx, name, table, len) ((void)(rsdp), (const char *)0)
#define ip_acpi_processors(table, len, ids, room, census) one_processor(census)
#define ip_acpi_reset_port(table, len, value) ((uint16_t)0)
#define ip_alike_first(ids, count, own) ((const char *)0)
#define ip_map_read(c, a, b, d) ((void)(c))
#define ip_map_pages(c, hidden, ranges, places, pages) some_pages(hidden, places, pages)
#define ip_pm_timer_from_fadt(table, len, timer) some_timer(timer)
#define ip_clock_measure(timer, clock) ((void)(clock), (const char *)0)
#define __readmsr(msr) UINT64_C(0)
#define __readcr3() UINT64_C(0)
#define __readcr4() UINT64_C(0)
#include "../../firmware/ip_loader.c"

/* ---- what the assembler files have; nothing here comes so far ---- */
static void never(void) { CHECK(!"the hypervisor's own code runs"); }
const char *IpTakeOver(IpStart *start) { never(); return "NEVER"; }
void IpArrive(void) { never(); }
void IpJoin(void) { never(); }
void IpGates(void) { never(); }
void IpVmrunAt(void) { never(); }
void ip_window(void) { never(); }
void ip_nmi_gate(void) { never(); }
void ip_sx_gate(void) { never(); }
void ip_end_gate(void) { never(); }
void ip_end_sx_gate(void) { never(); }
void ip_msr_gp_gate(void) { never(); }
int ip_msr_read(uint32_t msr, uint64_t *value) { never(); return 1; }
int ip_msr_write(uint32_t msr, uint64_t value) { never(); return 1; }
void ip_selectors(uint16_t out[8]) { never(); }
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d) { never(); return 0; }
uint32_t ip_mmcfg_read(uint64_t at) { never(); return 0; }
void ip_mmcfg_write8(uint64_t at, uint32_t value) { never(); }
void ip_mmcfg_write16(uint64_t at, uint32_t value) { never(); }
void ip_mmcfg_write32(uint64_t at, uint32_t value) { never(); }

/* ---- the firmware ---- */
static const Uart left = {.dll = 12, .ier = 1, .fcr = 0, .lcr = 0x03, .mcr = 0x03, .scr = 0x5a}; /* in front of us */
/* A driver's own setting. LCR is as ours: another one would be noticed by ip_log_text(), which sets the port up again. */
static const Uart theirs = {.dll = 6, .ier = 0, .fcr = 1, .lcr = 0x03, .mcr = 0x01, .scr = 0x11};
static int serial_driver, takes_port, unlisted;
static EFI_STATUS connect_says;
static unsigned allocations;
static uint64_t block_pages; /* of the first one: the block, what is shown for it, and the page shown for the low one */
static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE type, EFI_GUID *guid, VOID *key, UINTN *count, EFI_HANDLE **handles)
{
    static EFI_HANDLE one[1] = {&com1};
    CHECK(type == AllHandles);
    if (unlisted) return EFI_OUT_OF_RESOURCES;
    *count = 1;
    *handles = one;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI connect(EFI_HANDLE of, EFI_HANDLE *image, EFI_DEVICE_PATH_PROTOCOL *path, BOOLEAN recursive)
{
    CHECK(recursive);
    ++connects;
    driver = 1;
    if (serial_driver) { com1 = theirs; busy = 0; }
    if (takes_port) uart_gone = 1;
    return connect_says;
}
static EFI_STATUS EFIAPI free_pool(VOID *at) { return EFI_SUCCESS; }
static EFI_STATUS EFIAPI no_pages(EFI_ALLOCATE_TYPE type, EFI_MEMORY_TYPE memory, UINTN pages, EFI_PHYSICAL_ADDRESS *at)
{
    if (!allocations++) block_pages = pages;
    return EFI_OUT_OF_RESOURCES;
}

static int no_port; /* log_open() has found none, and EfiMain() went on */
static const char *run(int refuse_at)
{
    static EFI_BOOT_SERVICES services = {.LocateHandleBuffer = locate, .ConnectController = connect, .FreePool = free_pool, .AllocatePages = no_pages};
    static EFI_SYSTEM_TABLE table = {.BootServices = &services};
    static EFI_LOADED_IMAGE_PROTOCOL loaded;
    static const uint8_t image[64] = {'M', 'Z'};
    loaded.ImageBase = (void *)image;
    bs = &services;
    system_table = &table;
    memset(asked, 0, sizeof asked);
    memset(&ip_log, 0, sizeof ip_log);
    connects = allocations = busy = map_asked = 0;
    away = uart_gone = 0;
    driver = 1;
    said_bytes = 0;
    memset(said, 0, sizeof said);
    refuses = refuse_at;
    com1 = left;
    if (!no_port) CHECK(!ip_log_open(&ip_log, 0x3f8, 1, 8));
    touched = 0;
    ip_out("HV:CFG:\r\n"); /* EfiMain() has written lines by then, and the last character is still on its way */
    return take_over(&loaded);
}
static int is(const char *why, const char *name) { return why && !strcmp(why, name); }
static int ours(void) { return com1.lcr == 0x03 && com1.dll == 1 && !com1.dlm && !com1.ier && com1.mcr == 0x03 && com1.fcr & 1; }
static int guest_has(const Uart *u)
{
    const IpUart *g = &ip_log.guest;
    return g->dll == u->dll && g->dlm == u->dlm && g->ier == u->ier && g->lcr == u->lcr && g->mcr == u->mcr && g->scr == u->scr && g->fifo == (u->fcr & 1);
}

/** The hypervisor's own tables for one processor: all of its record is there but the page below its stack, so that a stack
 * that is too deep ends in a fault (P = 0, AMD APM vol. 2, 24593 Rev. 3.46, physical p. 618) and not in the page below. */
static void check_guard(void)
{
    enum { Tables = 16 };
    IpHv *hv = _aligned_malloc(IP_HV_BYTES, 0x1000);
    uint8_t *own = _aligned_malloc(IP_CPU_BYTES, 0x1000), *smp = _aligned_malloc(IP_SMP_BYTES(1), 0x1000);
    uint8_t *table = _aligned_malloc(Tables * 0x1000, 0x1000);
    uint64_t root = 0;
    if (!hv || !own || !smp || !table) { puts("FAIL: no memory"); exit(1); }
    memset(hv, 0, IP_HV_BYTES);
    memset(own, 0, IP_CPU_BYTES);
    memset(smp, 0, IP_SMP_BYTES(1));
    memset(table, 0, Tables * 0x1000);
    hv->first = (uint64_t)own;
    hv->smp = (IpSmpCpu *)smp;
    hv->cpus = 1;
    hv->pool = (StockNptPool){.virt = (UINT64 *)table, .phys = (uint64_t)table, .pages = Tables};
    CHECK(stock_npt_pool_take(&hv->pool, &root));
    CHECK(!cpu_build(hv, 0, 0, root, 0));
    const uint64_t below = ((IpCpu *)own)->start.stack - IpHostStack - 0x1000;
    for (uint64_t at = (uint64_t)own; at < (uint64_t)own + IP_CPU_BYTES; at += 0x1000) {
        const volatile UINT64 *leaf = ip_host_leaf(&hv->pool, root, at);
        CHECK((leaf && *leaf & 1) == (at != below));
    }
    _aligned_free(table);
    _aligned_free(smp);
    _aligned_free(own);
    _aligned_free(hv);
}

int main(void)
{
    /* every question passes: the device is free, and stays so up to the first allocation */
    CHECK(is(run(Steps), "NO MEMORY BELOW 4 GIB") && allocations == 1);
    CHECK(connects == 1 && away && !driver);
    for (int i = 0; i < Steps; ++i) CHECK(asked[i] == 1);
    CHECK(ours() && guest_has(&left) && !ip_log.lost); /* no driver has touched the port */

    /* the nested map has room for the cuts of the closed device and for the tables of the tracking: they are hidden
     * with the block, and the block is so much longer. The first question is the only one of an image without a
     * closed port */
#if HV_TRACKS
    const uint64_t tracking = IpTrackTables * UINT64_C(0x1000);
#else
    const uint64_t tracking = 0;
#endif
    const uint64_t rest = IP_HV_BYTES + IP_CPU_BYTES + IP_SMP_BYTES(1) + IP_TRACK_BYTES + IpHostPool * UINT64_C(0x1000);
    CHECK(map_asked == 2);
    CHECK(map_places[0] == IpMapLaterPlaces && map_places[1] == IpMapLaterPlaces + 1);
    CHECK(map_hidden[0] == rest + tracking + 0x1000);
    CHECK(map_hidden[1] == rest + tracking + 0x1000);
#if HV_UNIT_PORT /* the last answer is unit_room()'s: it has the tables of the tracking in it, and nobody adds them again */
    CHECK(room_fixed == rest);
    CHECK(block_pages == (2 * (rest + UNIT_PART(UnitTables) + UnitNested * UINT64_C(0x1000)) + 0x1000) >> 12);
#else
    CHECK(block_pages == (2 * (rest + tracking + SomePages * UINT64_C(0x1000)) + 0x1000) >> 12);
#endif

    /* in front of the boot manager: no driver is started again, and one that has the device is the end */
    for (held_again = 1; held_again >= 0; --held_again) {
        static EFI_LOADED_IMAGE_PROTOCOL loaded;
        CHECK(is(run(Steps), "NO MEMORY BELOW 4 GIB"));
        asked[Volumes1] = 0;
        refuses = Volumes1;
        CHECK(is(boot(0, &loaded), held_again ? "LINK IN USE" : refusal));
        CHECK(asked[Volumes1] == (held_again ? 0u : 1u) && connects == 1);
    }
    held_again = 0;

    /* one of them refuses: nothing was changed, and nothing is asked behind it */
    for (int i = 0; i < Steps; ++i) {
        CHECK(is(run(i), refusal) && !allocations && connects == 1);
        CHECK(i > Take ? away && !driver : !away && driver);
        for (int n = 0; n < Steps; ++n) CHECK(asked[n] == (n <= i ? 1u : 0u));
    }

    /* a driver for serial ports has set the port up for itself */
    serial_driver = 1;
    CHECK(is(run(Steps), "NO MEMORY BELOW 4 GIB") && ours() && guest_has(&theirs));
    CHECK(strstr(said, "HV:IP:CONNECT:HANDLES=0000000000000001\r\n") && strstr(said, "HV:IP:CLOCK:HZ=") && !ip_log.lost);
    serial_driver = 0;

    /* and one that takes it away: no question, and the device stays where it is */
    takes_port = 1;
    CHECK(is(run(Steps), "NO LOG PORT") && connects == 1 && !away && driver && !allocations);
    for (int i = 0; i < Steps; ++i) CHECK(!asked[i]);
    takes_port = 0;

    /* the firmware does not list its handles: no disk has a driver then, and no question would find that out */
    unlisted = 1;
    CHECK(is(run(Steps), "LINK NO HANDLES") && !connects && !away && driver && !allocations);
    for (int i = 0; i < Steps; ++i) CHECK(!asked[i]);
    unlisted = 0;

    /* a driver that did not start has its line, and a handle without one is nothing odd */
    connect_says = EFI_DEVICE_ERROR;
    CHECK(is(run(Steps), "NO MEMORY BELOW 4 GIB") && strstr(said, "HV:IP:CONNECT:ODD=0000000000000001:STATUS=8000000000000007\r\n"));
    connect_says = EFI_NOT_FOUND;
    CHECK(is(run(Steps), "NO MEMORY BELOW 4 GIB") && strstr(said, "HV:IP:CONNECT:ODD=0000000000000000:STATUS=0000000000000000\r\n"));

#if HV_IP_PACKETS
    /* no serial port: the same questions in the same order, and no port is touched */
    no_port = 1;
    CHECK(is(run(Steps), "NO MEMORY BELOW 4 GIB") && allocations == 1 && connects == 1 && away && !driver && !touched);
    for (int i = 0; i < Steps; ++i) CHECK(asked[i] == 1);
    for (int i = 0; i < Steps; ++i) CHECK(is(run(i), refusal) && !allocations && !touched && (i > Take) == away);
    unlisted = 1;
    CHECK(is(run(Steps), "LINK NO HANDLES") && !connects && !away && !touched);
    unlisted = no_port = 0;

    /* no key without random numbers: nothing has been taken by then */
    random_there = 0;
    CHECK(is(run(Steps), "LINK NO RANDOM") && !away && driver && !allocations && !asked[Look1]);
    random_there = 1;
#endif

    check_guard();
    if (failures) return 1;
    puts("ip_loader: all checks passed");
    return 0;
}
