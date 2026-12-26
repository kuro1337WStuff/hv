/** @file Host test of firmware/ip_fixture_iommu.h on disks made here: does the fixture end well only where a device was
 * held, and with the right name everywhere else? The page of the hypervisor and its spare page are two buffers. The
 * guest's address IpAskMark is that of the spare one, as the nested map has it; a disk that writes as a device comes out
 * in the one or the other, as the unit is on or not.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 lab\tests\ip_fixture_iommu_test.c */
#include <Uefi.h>
#include <intrin.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define HV_IP_IOMMU 1
#include "../../firmware/ip_call.h"
#include "../../firmware/ip_tables.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

/* ---- the hypervisor ---- */
static __declspec(align(4096)) uint8_t own_page[0x1000], spare_page[0x1000], shut_page[0x1000], unit_page[0x1000];
static int unit_open, own_wrong;       /* devices reach own_page; it was written by somebody else */
static uint32_t faults_now, faults_coming, coming_after; /* the log gets the second behind so many questions */
static uint32_t others_now, others_after; /* records of another kind, found by the question behind so many */
static char text_said[8192], stopped[64];
static jmp_buf out;
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    const uint64_t part[4] = {a, b, c, d};
    char text[33] = {0};
    memcpy(text, part, 32);
    switch (op) {
    case IpCallText: strcat_s(text_said, sizeof text_said, text); return 0;
    case IpCallStop: strcpy_s(stopped, sizeof stopped, text); longjmp(out, 1);
    case IpCallAsk: break;
    default: CHECK(!"no other request"); return 0;
    }
    switch (a) {
    case IpAskMark: return (uint64_t)spare_page;
    case IpAskMarkKept: {
        for (uint32_t i = 0; i < sizeof own_page; ++i) if (own_page[i] != 0x5a) return 0;
        return !own_wrong;
    }
    case IpAskShut: return (uint64_t)shut_page;
    case IpAskShutFaults:
        if (faults_coming && coming_after) --coming_after;
        else { faults_now += faults_coming; faults_coming = 0; }
        return faults_now;
    case IpAskUnit: return (uint64_t)unit_page;
    case IpAskUnitOthers: return others_after ? --others_after, 0 : others_now;
    default: CHECK(!"no other question"); return 0;
    }
}

/* ---- what ip_fixture.c has in front of the header ---- */
static EFI_BOOT_SERVICES firmware, *bs = &firmware;
static uint64_t ask(IpAsk what) { return ip_call(IpCallAsk, what, 0, 0, 0); }
static void field(const char *name, uint64_t value) { ip_say(name); ip_say_hex(value); }
__declspec(noreturn) static void stop(const char *name) { ip_send(IpCallStop, name); for (;;) {} }
static uint64_t pattern(uint64_t at) { return at * UINT64_C(0x9e3779b97f4a7c15) + 1; }
static void fill_page(uint64_t at)
{
    for (uint64_t i = 0; i < 0x1000; i += 8) *(volatile uint64_t *)(at + i) = pattern(at + i);
}
static uint64_t pm_count;
static uint64_t pm_now(void) { return pm_count += 100; }
static uint64_t pm_ms(uint64_t ms) { return ms * 3579545 / 1000; }

static unsigned stores;
static int store_arrives;
static void unit_store(uint64_t at, uint64_t value)
{
    ++stores;
    CHECK(at == (uint64_t)unit_page + 0x18 && !(value & 1)); /* IommuEn of the control register */
    if (store_arrives) *(volatile uint64_t *)at = value;
}
#define UNIT_STORE(at, value) unit_store(at, value)
#include "../../firmware/ip_fixture_iommu.h"

/* ---- the disks ---- */
typedef enum { ByDevice, ByProcessor, Nothing /* and says that it was well */, Refuses /* the page of the hypervisor */ } Way;
typedef struct {
    EFI_BLOCK_IO_PROTOCOL io;
    EFI_BLOCK_IO_MEDIA media;
    Way way;
    int empty;     /* there is a medium, but `media` says so only behind the first read */
    int shut_open; /* a device reaches shut_page */
    int silent;    /* and leaves no fault where it does not */
    int late;      /* its write to the hypervisor comes behind that to shut_page */
    unsigned reads;
} Drive;
static Drive drive[20];
static UINTN drives;
static unsigned lists, timers;
static uint8_t content(const Drive *d, uint32_t i) { return (uint8_t)(i * 7 + (i >> 8) + (d - drive) * 31 + 3); }
static void arrives(const Drive *d, uint8_t *to) { for (uint32_t i = 0; i < 0x1000; ++i) to[i] = content(d, i); }
static EFI_STATUS EFIAPI reads(EFI_BLOCK_IO_PROTOCOL *io, UINT32 id, EFI_LBA lba, UINTN bytes, VOID *to)
{
    Drive *d = (Drive *)io;
    ++d->reads;
    if (d->empty) {
        d->empty = 0;
        d->media.MediaPresent = TRUE;
        d->media.BlockSize = 2048;
        d->media.LastBlock = 1000;
        ++d->media.MediaId;
        return EFI_MEDIA_CHANGED;
    }
    if (!d->media.MediaPresent) return EFI_NO_MEDIA;
    CHECK(id == d->media.MediaId && !lba && bytes == 0x1000 && !((uint64_t)to & 0xfff));
    if (d->way == ByProcessor) { arrives(d, to); return EFI_SUCCESS; }
    if (to == spare_page) {
        if (d->way == Refuses) return EFI_DEVICE_ERROR;
        if (d->way == Nothing) return EFI_SUCCESS;
        arrives(d, unit_open ? own_page : spare_page);
        return EFI_SUCCESS;
    }
    if (to == shut_page) {
        if (d->late) arrives(d, own_page);
        if (!d->silent) ++faults_coming;
        if (d->shut_open) arrives(d, shut_page);
        return d->shut_open ? EFI_SUCCESS : EFI_DEVICE_ERROR;
    }
    arrives(d, to);
    return EFI_SUCCESS;
}
static EFI_STATUS list_says;
static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE type, EFI_GUID *guid, VOID *key, UINTN *count, EFI_HANDLE **handles)
{
    static EFI_HANDLE of[20];
    static const EFI_GUID block = EFI_BLOCK_IO_PROTOCOL_GUID;
    CHECK(type == ByProtocol && !memcmp(guid, &block, sizeof block) && !key);
    if (list_says != EFI_SUCCESS || !drives) return drives ? list_says : EFI_NOT_FOUND;
    for (UINTN i = 0; i < drives; ++i) of[i] = &drive[i];
    *count = drives;
    *handles = of;
    ++lists;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI handle_protocol(EFI_HANDLE handle, EFI_GUID *guid, VOID **interface_out)
{
    (void)guid;
    *interface_out = &((Drive *)handle)->io;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI free_pool(VOID *at) { (void)at; --lists; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI watchdog(UINTN seconds, UINT64 code, UINTN bytes, CHAR16 *data)
{
    CHECK(seconds == 300 && code > 0xffff && !bytes && !data);
    ++timers;
    return EFI_SUCCESS;
}

/** So many disks that write as devices, and a unit that does what it should. */
static void anew(UINTN count)
{
    memset(drive, 0, sizeof drive);
    drives = count;
    for (UINTN i = 0; i < 20; ++i) {
        drive[i].io.Media = &drive[i].media;
        drive[i].io.ReadBlocks = reads;
        drive[i].media.MediaId = 40 + (UINT32)i;
        drive[i].media.MediaPresent = TRUE;
        drive[i].media.BlockSize = 512;
        drive[i].media.LastBlock = 1000;
    }
    memset(own_page, 0x5a, sizeof own_page);
    memset(unit_page, 0xff, sizeof unit_page);
    unit_open = own_wrong = store_arrives = 0;
    faults_now = 3; /* some from before: only new ones count */
    faults_coming = coming_after = others_now = others_after = 0;
    list_says = EFI_SUCCESS;
}
/** @return the name of the stop, "" for none. */
static const char *run(void)
{
    text_said[0] = stopped[0] = 0;
    stores = timers = 0;
    lists = 0;
    if (!setjmp(out)) check_unit();
    return stopped;
}
#define ENDS(name) do { const char *got = run(); if (strcmp(got, name)) { \
    printf("FAIL: line %d: \"%s\" expected, got \"%s\"\n", __LINE__, name, got); ++failures; } } while (0)

int main(void)
{
    firmware.LocateHandleBuffer = locate;
    firmware.HandleProtocol = handle_protocol;
    firmware.FreePool = free_pool;
    firmware.SetWatchdogTimer = watchdog;

    anew(2); ENDS("");
    CHECK(strstr(text_said, "IP:FIXTURE:IOMMU:DISKS=0000000000000002:HELD=0000000000000002:OTHERS=0000000000000000\r\n") &&
          stores == 1 && timers == 2 && !lists);
    for (uint32_t i = 0; i < 0x1000; i += 8) /* check_block_again() finds what check_block() has left */
        if (ip_le64(spare_page + i) != pattern((uint64_t)spare_page + i)) { CHECK(!"the pattern is back"); break; }

    /* The negatives. A driver that copies with the processor hides it, so the next disk has to show it. */
    anew(1); unit_open = 1; ENDS("FIXTURE IOMMU MARK");
    anew(2); drive[0].way = ByProcessor; unit_open = 1; ENDS("FIXTURE IOMMU MARK");
    CHECK(strstr(text_said, "DISK=0000000000000001"));
    anew(1); drive[0].late = 1; ENDS("FIXTURE IOMMU MARK");
    anew(1); own_wrong = 1; ENDS("FIXTURE IOMMU EARLY");
    CHECK(!drive[0].reads);

    /* No device, no verdict. */
    anew(1); drive[0].way = ByProcessor; ENDS("FIXTURE IOMMU NO FAULT");
    anew(2); drive[0].way = ByProcessor; ENDS("");
    CHECK(strstr(text_said, "HELD=0000000000000001"));
    anew(2); drive[1].silent = 1; ENDS(""); /* the second one behind the same controller */
    anew(1); drive[0].silent = 1; ENDS("FIXTURE IOMMU NO FAULT");
    anew(1); drive[0].silent = drive[0].shut_open = 1; ENDS("FIXTURE IOMMU NO FAULT");
    anew(1); drive[0].shut_open = 1; ENDS("FIXTURE IOMMU SHUT");
    anew(1); coming_after = 50; ENDS("");
    anew(1); coming_after = 1000000; ENDS("FIXTURE IOMMU NO FAULT"); /* the wait has an end */

    /* The log has something else: also where it is the last of a full log, which takes 16 questions to read. */
    anew(1); others_now = 1; ENDS("FIXTURE IOMMU OTHERS");
    CHECK(strstr(text_said, ":OTHERS=0000000000000001\r\n"));
    anew(1); others_now = 1; others_after = 15; ENDS("FIXTURE IOMMU OTHERS");

    anew(1); drive[0].way = Nothing; ENDS("FIXTURE IOMMU SPARE");
    anew(1); drive[0].way = Refuses; ENDS("FIXTURE IOMMU SPARE");

    /* Which handles are disks. */
    anew(0); ENDS("FIXTURE IOMMU NO DISK");
    anew(1); list_says = EFI_OUT_OF_RESOURCES; ENDS("FIXTURE IOMMU NO DISK");
    anew(1); drive[0].media.LogicalPartition = TRUE; ENDS("FIXTURE IOMMU NO DISK");
    CHECK(!drive[0].reads);
    anew(1); drive[0].media.MediaPresent = FALSE; ENDS("FIXTURE IOMMU NO DISK");
    anew(1); drive[0].media.MediaPresent = FALSE; drive[0].media.BlockSize = 0; drive[0].empty = 1; ENDS("");
    static const struct { UINT32 block, align; EFI_LBA last; int good; } kind[] = {
        {512, 0, 7, 1}, {512, 0, 6, 0}, {2048, 0, 1, 1}, {2048, 0, 0, 0}, {4096, 4096, 0, 1}, {4096, 8192, 9, 0},
        {520, 0, 99, 0}, {8192, 0, 99, 0}, {0, 0, 99, 0}};
    for (uint32_t i = 0; i < sizeof kind / sizeof *kind; ++i) {
        anew(1);
        drive[0].media.BlockSize = kind[i].block;
        drive[0].media.IoAlign = kind[i].align;
        drive[0].media.LastBlock = kind[i].last;
        ENDS(kind[i].good ? "" : "FIXTURE IOMMU NO DISK");
    }
    anew(20); ENDS("");
    CHECK(strstr(text_said, "DISKS=0000000000000010") && !drive[16].reads);

    /* The unit's registers. */
    anew(1); unit_page[0x18] = 0; ENDS("FIXTURE IOMMU REGISTERS");
    anew(1); store_arrives = 1; ENDS("FIXTURE IOMMU REGISTERS");

    if (failures) { printf("ip_fixture_iommu_test: %d FAILED\n", failures); return 1; }
    printf("ip_fixture_iommu_test: ok\n");
    return 0;
}
