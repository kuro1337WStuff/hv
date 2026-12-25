/** @file Host test of firmware/ip_shut_start.h on a firmware made here: volumes, disks, variables, a PCI
 * device with a driver, a keyboard. It asks what the loader does with every answer that firmware can give, in
 * which order it lets the device go, and that nothing but the end of the test leaves link_stays().
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 lab\tests\ip_shut_start_test.c
 * Add /DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0403 /DHV_IP_LINK=1 /DHV_IP_LINK_START=2 for the
 * negative that does not ask the driver to go. */
#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/PciIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef HV_IP_LINK_START
#define HV_IP_LINK_START 0
#endif
static unsigned touched; /* the log is a text here, and nothing may use a port or an MSR */
static uint8_t touch(uint32_t what) { (void)what; ++touched; return 0xff; }
#define IP_LOG_IN(port) touch(port)
#define IP_LOG_OUT(port, value) ((void)(value), (void)touch(port))
#define IP_MSR_READ(msr, value) ((void)(value), touch(msr) != 0)
#define IP_MSR_WRITE(msr, value) ((void)(value), touch(msr) != 0)
#include "../../firmware/ip_image.h"
#include "../../firmware/ip_look.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

/* ---- what ip_loader.c has in front of the header ---- */
static EFI_BOOT_SERVICES boot_services, *bs = &boot_services;
static IpLog ip_log; /* no ports: ip_log_drain() does nothing */
static char said[65536], shown[8192];
static void ip_out(const char *text) { strcat_s(said, sizeof said, text); }
static void ip_field(const char *name, uint64_t value)
{
    char digits[17];
    ip_log_digits(value, digits);
    ip_out(name); ip_out(digits);
}
static void screen(const char *text) { strcat_s(shown, sizeof shown, text); }
static int same_guid(const EFI_GUID *a, const EFI_GUID *b) { return !memcmp(a, b, sizeof *a); }
static uint32_t ip_card_read(void *ctx, uint32_t address);
#include "../../firmware/ip_shut_start.h"

static unsigned lines(const char *text)
{
    unsigned n = 0;
    for (const char *at = said; (at = strstr(at, text)) != 0; ++at) ++n;
    return n;
}

/* ---- the firmware ---- */
typedef struct {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL fs;
    EFI_FILE_PROTOCOL root;
    EFI_STATUS opens, windows, standard; /* what the volume and the two files answer */
    uint8_t path[64]; /* of the second and third one; ours has own_volume. Begins with 0: it has none */
} Volume;
static Volume volume[3];
static UINTN volumes;
static EFI_STATUS volumes_told, disks_told; /* the answers to the question for all of them */
typedef struct {
    EFI_BLOCK_IO_PROTOCOL io;
    EFI_BLOCK_IO_MEDIA media;
    uint8_t path[64], at[40 * 512];
    EFI_LBA bad;     /* this block answers with `answers`, if that is not EFI_SUCCESS */
    EFI_STATUS answers;
    unsigned reads;
} Disk;
static Disk disk[3]; /* our medium, the PC's own disk, and one that is there in some cases only */
static UINTN disks;
static int files; /* open now */
typedef struct { CHAR16 name[24]; EFI_GUID guid; EFI_STATUS status; UINTN size; uint8_t data[512]; } Variable;
static Variable variable[40];
static unsigned variables, asked;
static int endless;
static EFI_STATUS last_name;
typedef struct {
    EFI_PCI_IO_PROTOCOL io;
    UINTN segment, bus, device, function;
    uint32_t command;
    int drivers, stays, sticky, fixed; /* fixed: the firmware switches nothing on */
    EFI_STATUS gone, told;
    UINT32 as; /* how the driver holds it */
} Device;
static Device device[2];
static UINTN devices;
static char events[32]; /* D driver sent away, I asked who holds it, M and N bus mastering off and on, E and F memory on and off, W watchdog, R reset */
static void event(char c) { const size_t n = strlen(events); if (n + 1 < sizeof events) events[n] = c; }
static uint8_t own_volume[64], own_file[128];
static EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, pci_guid = EFI_PCI_IO_PROTOCOL_GUID;
static EFI_GUID path_guid = EFI_DEVICE_PATH_PROTOCOL_GUID, global = EFI_GLOBAL_VARIABLE, vendor = {1, 2, 3, {4}};
static EFI_GUID block_guid = EFI_BLOCK_IO_PROTOCOL_GUID;

static EFI_STATUS EFIAPI file_close(EFI_FILE_PROTOCOL *file) { (void)file; --files; return EFI_SUCCESS; }
static EFI_FILE_PROTOCOL some_file = {.Close = file_close};
static EFI_STATUS EFIAPI file_open(EFI_FILE_PROTOCOL *root, EFI_FILE_PROTOCOL **file, CHAR16 *name, UINT64 mode, UINT64 attributes)
{
    const Volume *v = (const Volume *)((const uint8_t *)root - offsetof(Volume, root));
    const int windows = !wcscmp(name, L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
    if (!windows && wcscmp(name, L"\\EFI\\BOOT\\BOOTX64.EFI")) return EFI_NOT_FOUND;
    if (mode != EFI_FILE_MODE_READ || attributes) { CHECK(!"opened for reading only"); return EFI_ACCESS_DENIED; }
    const EFI_STATUS status = windows ? v->windows : v->standard;
    if (status == EFI_SUCCESS) { *file = &some_file; ++files; }
    return status;
}
static EFI_STATUS EFIAPI volume_open(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs, EFI_FILE_PROTOCOL **root)
{
    Volume *v = (Volume *)fs;
    if (v->opens == EFI_SUCCESS) { *root = &v->root; ++files; }
    return v->opens;
}
static EFI_STATUS EFIAPI read_blocks(EFI_BLOCK_IO_PROTOCOL *io, UINT32 media, EFI_LBA lba, UINTN bytes, VOID *to)
{
    Disk *d = (Disk *)io;
    ++d->reads;
    CHECK(media == d->media.MediaId && bytes == d->media.BlockSize && !((uintptr_t)to % 4096));
    if (d->answers != EFI_SUCCESS && lba == d->bad) return d->answers;
    if (lba > d->media.LastBlock) return EFI_INVALID_PARAMETER;
    memcpy(to, d->at + lba * bytes, bytes);
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE type, EFI_GUID *guid, VOID *key, UINTN *count, EFI_HANDLE **handles)
{
    const int fs = same_guid(guid, &fs_guid), block = same_guid(guid, &block_guid);
    (void)key;
    CHECK(type == ByProtocol && (fs || block || same_guid(guid, &pci_guid)));
    *count = fs ? volumes : block ? disks : devices;
    const EFI_STATUS told = fs ? volumes_told : block ? disks_told : EFI_SUCCESS;
    if (told != EFI_SUCCESS) return told;
    if (!*count) return EFI_NOT_FOUND;
    *handles = malloc(*count * sizeof **handles);
    for (UINTN i = 0; *handles && i < *count; ++i)
        (*handles)[i] = fs ? (EFI_HANDLE)&volume[i] : block ? (EFI_HANDLE)&disk[i] : (EFI_HANDLE)&device[i];
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI handle(EFI_HANDLE of, EFI_GUID *guid, VOID **interface)
{
    if (same_guid(guid, &path_guid)) {
        for (unsigned i = 0; i < 3; ++i) {
            if (of == &disk[i]) *interface = disk[i].path;
            else if (of == &volume[i] && (!i || volume[i].path[0])) *interface = i ? volume[i].path : own_volume;
            else continue;
            return EFI_SUCCESS;
        }
        return EFI_UNSUPPORTED;
    }
    if (same_guid(guid, &block_guid) && of == &volume[0]) of = disks ? &disk[0] : 0; /* our partition's own */
    *interface = of; /* the protocol is the first member of all */
    return of ? EFI_SUCCESS : EFI_UNSUPPORTED;
}
static EFI_STATUS EFIAPI free_pool(VOID *at) { free(at); return EFI_SUCCESS; }

static EFI_STATUS EFIAPI next_name(UINTN *size, CHAR16 *name, EFI_GUID *guid)
{
    unsigned i = 0;
    ++asked;
    if (name[0]) while (i < variables && (wcscmp(variable[i].name, name) || !same_guid(&variable[i].guid, guid))) ++i;
    if (name[0]) ++i;
    if (i >= variables && endless) i = 0;
    if (i >= variables) return last_name;
    CHECK(*size >= sizeof variable[i].name);
    memcpy(name, variable[i].name, sizeof variable[i].name);
    *guid = variable[i].guid;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI get_variable(CHAR16 *name, EFI_GUID *guid, UINT32 *attributes, UINTN *size, VOID *data)
{
    (void)attributes;
    for (unsigned i = 0; i < variables; ++i) {
        const Variable *v = &variable[i];
        if (wcscmp(v->name, name) || !same_guid(&v->guid, guid)) continue;
        if (v->status != EFI_SUCCESS) return v->status;
        if (*size < v->size) return EFI_BUFFER_TOO_SMALL;
        memcpy(data, v->data, v->size);
        *size = v->size;
        return EFI_SUCCESS;
    }
    return EFI_NOT_FOUND;
}

static uint32_t ip_card_read(void *ctx, uint32_t address)
{
    (void)ctx;
    for (UINTN i = 0; i < devices; ++i)
        if (address == ((uint32_t)(device[i].bus << 8 | device[i].device << 3 | device[i].function) << 8 | 4))
            return device[i].command | 0x100000; /* the status register is above it */
    return 0xffffffff;
}
static EFI_STATUS EFIAPI location(EFI_PCI_IO_PROTOCOL *io, UINTN *segment, UINTN *bus, UINTN *dev, UINTN *function)
{
    const Device *d = (const Device *)io;
    *segment = d->segment; *bus = d->bus; *dev = d->device; *function = d->function;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI attributes_of(EFI_PCI_IO_PROTOCOL *io, EFI_PCI_IO_PROTOCOL_ATTRIBUTE_OPERATION operation, UINT64 bits, UINT64 *result)
{
    Device *d = (Device *)io;
    (void)result;
    const int on = operation == EfiPciIoAttributeOperationEnable, memory = bits == EFI_PCI_IO_ATTRIBUTE_MEMORY;
    CHECK((memory || bits == EFI_PCI_IO_ATTRIBUTE_BUS_MASTER) && (on || operation == EfiPciIoAttributeOperationDisable) && !d->drivers);
    event(memory ? on ? 'E' : 'F' : on ? 'N' : 'M');
    if (on && d->fixed) return EFI_UNSUPPORTED;
    if (on) d->command |= memory ? 2 : 4;
    else if (memory) d->command &= ~2u;
    else if (!d->sticky) d->command &= ~4u;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI disconnect(EFI_HANDLE of, EFI_HANDLE driver, EFI_HANDLE child)
{
    Device *d = of;
    CHECK(!driver && !child);
    event('D');
    if (!d->stays) d->drivers = 0;
    return d->gone;
}
static EFI_STATUS EFIAPI information(EFI_HANDLE of, EFI_GUID *guid, EFI_OPEN_PROTOCOL_INFORMATION_ENTRY **entry, UINTN *count)
{
    const Device *d = of;
    event('I');
    CHECK(same_guid(guid, &pci_guid));
    if (d->told != EFI_SUCCESS) return d->told;
    *count = 1 + (UINTN)d->drivers;
    *entry = calloc(*count, sizeof **entry);
    for (UINTN i = 0; *entry && i < *count; ++i) /* the first only looks at it, as this test does */
        (*entry)[i].Attributes = i ? d->as : EFI_OPEN_PROTOCOL_GET_PROTOCOL;
    return EFI_SUCCESS;
}

/* ---- the time behind a refusal ---- */
static jmp_buf out_of_time;
static unsigned stalls, limit, key_at, before, resets;
static CHAR16 key_is;
static UINTN watchdog_seconds;
static UINT64 watchdog_code;
static EFI_RESET_TYPE reset_type;
static EFI_STATUS EFIAPI stall(UINTN microseconds)
{
    CHECK(microseconds == 100000);
    if (++stalls >= limit) longjmp(out_of_time, 1);
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI watchdog(UINTN seconds, UINT64 code, UINTN size, CHAR16 *data)
{
    CHECK(!size && !data);
    event('W');
    watchdog_seconds = seconds;
    watchdog_code = code;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI read_key(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in, EFI_INPUT_KEY *key)
{
    (void)in;
    key->ScanCode = 0;
    key->UnicodeChar = 'p';
    if (before) { --before; return EFI_SUCCESS; }
    if (!key_at || stalls != key_at) return EFI_NOT_READY;
    key_at = 0;
    key->UnicodeChar = key_is;
    return EFI_SUCCESS;
}
static VOID EFIAPI reset(EFI_RESET_TYPE type, EFI_STATUS status, UINTN size, VOID *data)
{
    CHECK(status == EFI_SUCCESS && !size && !data);
    event('R');
    ++resets;
    reset_type = type; /* and it comes back: this firmware cannot switch the machine off */
}

/* ---- the machine that passes, before each case ---- */
static EFI_SIMPLE_TEXT_INPUT_PROTOCOL keyboard = {.ReadKeyStroke = read_key};
static EFI_RUNTIME_SERVICES runtime = {.GetVariable = get_variable, .GetNextVariableName = next_name, .ResetSystem = reset};
static EFI_SYSTEM_TABLE table = {.BootServices = &boot_services, .RuntimeServices = &runtime};
static EFI_LOADED_IMAGE_PROTOCOL loaded;

static uint32_t put(uint8_t *to, uint8_t type, uint8_t sub, const void *body, uint32_t bytes)
{
    to[0] = type; to[1] = sub; to[2] = (uint8_t)(bytes + 4); to[3] = 0;
    if (bytes) memcpy(to + 4, body, bytes);
    return bytes + 4;
}
static const uint8_t ports[3][6] = {{1}, {2}, {3}};
/** A disk's path, then the file if there is a name, then the end. */
static uint32_t path_to(uint8_t *to, unsigned where, const wchar_t *file)
{
    uint32_t at = put(to, 3, 18, ports[where], 6);
    if (file) at += put(to + at, 4, 4, file, (uint32_t)(2 * wcslen(file) + 2));
    return at + put(to + at, 0x7f, 0xff, 0, 0);
}
/** The volume is a partition of this disk. */
static void volume_on(unsigned n, unsigned where)
{
    static const uint8_t partition[38] = {1};
    uint8_t *to = volume[n].path;
    uint32_t at = put(to, 3, 18, ports[where], 6);
    at += put(to + at, 4, 1, partition, sizeof partition);
    put(to + at, 0x7f, 0xff, 0, 0);
}
static Variable *add(const wchar_t *name, const EFI_GUID *guid, const void *data, UINTN size)
{
    Variable *v = &variable[variables++];
    memset(v, 0, sizeof *v);
    wcscpy_s((wchar_t *)v->name, sizeof v->name / 2, name);
    v->guid = *guid;
    v->size = size;
    if (size) memcpy(v->data, data, size);
    return v;
}
static Variable *option(const wchar_t *name, const EFI_GUID *guid, unsigned where, const wchar_t *file)
{
    uint8_t v[256] = {0, 0, 0, 0, 0, 0, 'x', 0, 0, 0}; /* not active */
    const uint32_t bytes = path_to(v + 10, where, file);
    v[4] = (uint8_t)bytes;
    return add(name, guid, v, 10 + bytes);
}
static void own_name(const wchar_t *file)
{
    own_file[put(own_file, 4, 4, file, (uint32_t)(2 * wcslen(file) + 2))] = 0x7f;
    put(own_file + 4 + 2 * wcslen(file) + 2, 0x7f, 0xff, 0, 0);
}
/** A GPT header in block `lba`, and its entries from block `from` on. */
static void gpt(Disk *d, EFI_LBA lba, EFI_LBA from, uint32_t entries, uint32_t size)
{
    uint8_t *h = d->at + lba * d->media.BlockSize;
    memcpy(h, "EFI PART", 8);
    memcpy(h + 72, &from, 8);
    memcpy(h + 80, &entries, 4);
    memcpy(h + 84, &size, 4);
}
/** Entry `n`, counted from 1, gets a type: 1 an EFI system partition, 0 a basic data partition. */
static void part(Disk *d, EFI_LBA from, uint32_t n, uint32_t size, int system)
{
    static const EFI_GUID types[2] = {{0xebd0a0a2, 0xb9e5, 0x4433, {0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7}},
                                      {0xc12a7328, 0xf81f, 0x11d2, {0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b}}};
    memcpy(d->at + from * d->media.BlockSize + (size_t)(n - 1) * size, &types[system], sizeof types[0]);
}
/** An MBR with one record. */
static void mbr(Disk *d, unsigned n, uint8_t type, uint8_t blocks)
{
    d->at[446 + 16 * (n - 1) + 4] = type;
    d->at[446 + 16 * (n - 1) + 12] = blocks;
    d->at[510] = 0x55;
    d->at[511] = 0xaa;
}
#define WINDOWS L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi"
#define STANDARD L"\\EFI\\BOOT\\BOOTX64.EFI"
static void start(void)
{
    static const uint8_t order[] = {0, 0, 1, 0};
    memset(volume, 0, sizeof volume);
    for (unsigned i = 0; i < 3; ++i) {
        volume[i].fs.OpenVolume = volume_open;
        volume[i].root.Open = file_open;
        volume[i].root.Close = file_close;
        volume[i].windows = volume[i].standard = EFI_NOT_FOUND;
    }
    volume[0].standard = EFI_SUCCESS; /* our loader */
    volumes = 2;
    memset(disk, 0, sizeof disk);
    for (unsigned i = 0; i < 3; ++i) {
        disk[i].io.Media = &disk[i].media;
        disk[i].io.ReadBlocks = read_blocks;
        disk[i].media.MediaId = 7 + i;
        disk[i].media.MediaPresent = TRUE;
        disk[i].media.BlockSize = 512;
        disk[i].media.LastBlock = 39;
        path_to(disk[i].path, i, 0);
    }
    /* a Windows disk whose system partition is gone */
    mbr(&disk[1], 1, 0xee, 39);
    gpt(&disk[1], 1, 2, 128, 128); part(&disk[1], 2, 2, 128, 0);
    gpt(&disk[1], 39, 35, 16, 128); part(&disk[1], 35, 2, 128, 0);
    disks = 2;
    variables = asked = 0;
    endless = files = 0;
    last_name = EFI_NOT_FOUND;
    add(L"BootOrder", &global, order, sizeof order);
    option(L"Boot0000", &global, 1, 0);
    option(L"Boot0001", &global, 0, STANDARD);
    path_to(own_volume, 0, 0);
    own_name(STANDARD);
    loaded.DeviceHandle = &volume[0];
    loaded.FilePath = (EFI_DEVICE_PATH_PROTOCOL *)own_file;
    alone_others = 0;
    volume_on(1, 0); /* a second one on our own medium */
    volumes_told = disks_told = EFI_SUCCESS;

    memset(device, 0, sizeof device);
    for (unsigned i = 0; i < 2; ++i) {
        device[i].io.GetLocation = location;
        device[i].io.Attributes = attributes_of;
        device[i].bus = 3 + i;
        device[i].command = 7;
        device[i].drivers = 1;
        device[i].as = EFI_OPEN_PROTOCOL_BY_DRIVER;
    }
    devices = 2;
    memset(events, 0, sizeof events);
    said[0] = shown[0] = 0;
    stalls = key_at = before = resets = 0;
    limit = 400;
    watchdog_seconds = 99;
    watchdog_code = 0;
    table.ConIn = &keyboard;
}
/** 1: refused by its name. Every file that was opened has to be closed again. */
static int refused(void)
{
    const char *why = alone_ask(&table, &loaded);
    CHECK(!files && lines("HV:IP:ALONE:VOLUMES=") == 1);
    CHECK(!why || !strcmp(why, "LINK WINDOWS ALONE"));
    return why != 0;
}

static void check_volumes(void)
{
    start(); CHECK(!refused() && !lines("OTHER=") && lines(":OWN=0000000000000001:END=0000000000000001") == 1);
    start(); volume[0].windows = EFI_SUCCESS; CHECK(refused() && lines("OTHER=FILE:NAME=BOOTMGFW:VOLUME=0000000000000000:") == 1);
    start(); volume[1].windows = EFI_SUCCESS; CHECK(refused() && lines("OTHER=FILE:NAME=BOOTMGFW:VOLUME=0000000000000001:") == 1);
    start(); volume[1].standard = EFI_SUCCESS; CHECK(refused() && lines("OTHER=FILE:NAME=BOOTX64:VOLUME=0000000000000001:") == 1);
    /* behind a program that is the default file of our volume */
    start(); own_name(L"\\EFI\\BOOT\\HVLOADER.EFI"); variables = 2; CHECK(refused() && lines("OTHER=") == 1);
    start(); own_name(L"\\EFI\\BOOT\\LOADX64.EFI"); variables = 2; CHECK(refused() && lines("OTHER=") == 1); /* as long as it */
    /* nobody has looked */
    start(); volume[1].windows = EFI_DEVICE_ERROR; CHECK(refused());
    start(); volume[1].opens = EFI_VOLUME_CORRUPTED; CHECK(refused() && lines("OTHER=VOLUME:") == 1);
    /* an empty drive */
    start(); volume[1].opens = EFI_NO_MEDIA; CHECK(!refused());
    start(); volume[1].windows = volume[1].standard = EFI_NO_MEDIA; CHECK(!refused());
    start(); volume_on(1, 1); volume[1].opens = EFI_NO_MEDIA; CHECK(!refused());
    /* one on another disk, without any file, and one of which nobody knows where it is */
    start(); volume_on(1, 1);
    CHECK(refused() && lines("OTHER=VOLUME:VOLUME=0000000000000001:STATUS=0000000000000000\r\n") == 1 && lines("OTHER=") == 1);
    start(); volume[1].path[0] = 0; CHECK(refused() && lines("OTHER=VOLUME:") == 1);
    /* no list: a refusal has a line that says why */
    start(); volumes = 0; CHECK(refused() && lines("OTHER=VOLUMES:STATUS=800000000000000E\r\n") == 1);
    start(); volumes_told = EFI_OUT_OF_RESOURCES; CHECK(refused() && lines("OTHER=VOLUMES:STATUS=8000000000000009\r\n") == 1);
}

#define PARTITION(entry) "OTHER=PARTITION:DISK=0000000000000001:ENTRY=00000000000000" entry ":STATUS="
static void check_disks(void)
{
    Disk *d = &disk[1];
    start(); CHECK(!refused() && lines(":DISKS=0000000000000002:READONLY=0000000000000000\r\n") == 1 && d->reads);
    start(); disk[0].media.ReadOnly = TRUE; CHECK(!refused() && lines(":READONLY=0000000000000001\r\n") == 1);
    /* an empty system partition: the first entry, the last one, in the backup only, in blocks of 4 KiB */
    start(); part(d, 2, 1, 128, 1); CHECK(refused() && lines(PARTITION("01") "0000000000000000\r\n") == 1 && lines("OTHER=") == 1);
    start(); part(d, 2, 128, 128, 1); CHECK(refused() && lines(PARTITION("80")) == 1);
    start(); d->at[512] = 0; CHECK(!refused()); /* a damaged primary header */
    start(); d->at[512] = 0; part(d, 35, 16, 128, 1); CHECK(refused() && lines(PARTITION("10")) == 1);
    start(); memset(d->at, 0, sizeof d->at); d->media.BlockSize = 4096; d->media.LastBlock = 4;
    gpt(d, 1, 2, 40, 128); CHECK(!refused());
    part(d, 2, 40, 128, 1); said[0] = 0; CHECK(refused() && lines(PARTITION("28")) == 1);
    /* entries as long as two blocks */
    start(); memset(d->at, 0, sizeof d->at); gpt(d, 1, 2, 8, 1024); part(d, 2, 7, 1024, 1); CHECK(refused() && lines(PARTITION("07")) == 1);
    /* the four records of an MBR */
    for (unsigned n = 1; n < 5; ++n) {
        start(); memset(d->at, 0, sizeof d->at); mbr(d, n, 0xef, 1); CHECK(refused() && lines("OTHER=PARTITION:") == 1);
        start(); memset(d->at, 0, sizeof d->at); mbr(d, n, 0x0c, 1); CHECK(!refused());
        start(); memset(d->at, 0, sizeof d->at); mbr(d, n, 0x07, 1); d->at[446 + 16 * (n - 1)] = 0x80; /* bootable */
        CHECK(refused() && lines("OTHER=PARTITION:") == 1);
        start(); memset(d->at, 0, sizeof d->at); mbr(d, n, 0xef, 0); CHECK(!refused()); /* no blocks: not a partition */
        start(); memset(d->at, 0, sizeof d->at); mbr(d, n, 0xef, 1); d->at[510] = 0; CHECK(!refused()); /* not an MBR */
    }
    /* our medium may have one; another disk whose path only begins like ours may not */
    start(); gpt(&disk[0], 1, 2, 128, 128); part(&disk[0], 2, 1, 128, 1); CHECK(!refused() && !disk[0].reads);
    start(); path_to(disk[0].path, 1, 0); gpt(&disk[0], 1, 2, 128, 128); part(&disk[0], 2, 1, 128, 1); CHECK(refused());
    start(); disk[0].path[0] = 0x7f; gpt(&disk[0], 1, 2, 128, 128); part(&disk[0], 2, 1, 128, 1); CHECK(refused()); /* no path */
    /* nobody has looked */
    static const EFI_LBA places[] = {0, 1, 2, 33, 39, 35};
    for (unsigned i = 0; i < sizeof places / sizeof places[0]; ++i) {
        start(); d->bad = places[i]; d->answers = EFI_DEVICE_ERROR;
        CHECK(refused() && lines(PARTITION("00") "8000000000000007\r\n") == 1);
    }
    start(); gpt(d, 1, 2, IpAloneEntries + 1, 128); CHECK(refused() && lines(PARTITION("00") "8000000000000003\r\n") == 1);
    start(); gpt(d, 1, 2, 128, 96); CHECK(refused());
    start(); gpt(d, 1, 2, 128, 192); CHECK(refused());
    start(); d->media.BlockSize = 8192; CHECK(refused() && !d->reads);
    /* the PC's own disk is not ready: it cannot be taken out, so this is no empty drive */
    start(); d->media.MediaPresent = FALSE; CHECK(refused() && lines(PARTITION("00") "800000000000000C\r\n") == 1 && !d->reads);
    start(); d->answers = EFI_NO_MEDIA; CHECK(refused() && lines(PARTITION("00") "800000000000000C\r\n") == 1);
    /* no disk but ours was seen */
    start(); disks = 1; CHECK(refused() && lines("OTHER=DISKS:STATUS=0000000000000000\r\n") == 1);
    start(); d->media.LogicalPartition = TRUE; CHECK(refused() && lines("OTHER=DISKS:") == 1 && !d->reads);
    start(); d->media.RemovableMedia = TRUE; d->media.MediaPresent = FALSE; CHECK(refused() && lines("OTHER=DISKS:") == 1);
    start(); disks_told = EFI_OUT_OF_RESOURCES; CHECK(refused() && lines("OTHER=DISKS:STATUS=8000000000000009\r\n") == 1);
    start(); disks = 0; CHECK(refused() && lines("OTHER=DISKS:STATUS=800000000000000E\r\n") == 1);
    CHECK(lines(":DISKS=0000000000000000:READONLY=0000000000000002\r\n") == 1);
    /* beside the PC's disk: an empty drive that says so, one that says so when it is read, and a partition,
     * which has its disk. The same one with a medium counts */
    Disk *third = &disk[2];
    for (unsigned i = 0; i < 4; ++i) {
        start(); disks = 3; mbr(third, 1, 0xef, 1);
        third->media.RemovableMedia = i != 2;
        third->media.MediaPresent = i != 0;
        third->answers = i == 1 ? EFI_NO_MEDIA : EFI_SUCCESS;
        third->media.LogicalPartition = i == 2;
        CHECK(refused() == (i == 3) && !third->reads == (i == 0 || i == 2));
    }
}

static void check_options(void)
{
    start(); option(L"Boot0004", &global, 1, WINDOWS); /* BootOrder does not name it */
    CHECK(refused() && lines("OTHER=OPTION:KIND=Boot:N=0000000000000004:") == 1);
    start(); variable[2].status = EFI_DEVICE_ERROR; CHECK(refused()); /* one that cannot be read */
    start(); option(L"Driver0000", &global, 1, WINDOWS); CHECK(refused());
    start(); option(L"OsRecovery0000", &vendor, 1, WINDOWS); CHECK(refused());
    start(); option(L"Driver0000", &vendor, 1, WINDOWS); CHECK(!refused()); /* a name of somebody else's */
    start(); last_name = EFI_DEVICE_ERROR;
    CHECK(refused() && lines("OTHER=OPTIONS:AFTER=0000000000000003:STATUS=8000000000000007\r\n") == 1);
    start(); endless = 1;
    CHECK(refused() && asked == AloneNames && lines("OTHER=OPTIONS:AFTER=0000000000001000:STATUS=0000000000000000\r\n") == 1);
    /* all are counted, the first ones have a line */
    start();
    for (wchar_t i = 0; i < 20; ++i) {
        wchar_t name[] = L"Driver0000";
        name[8] = (wchar_t)(L'0' + i / 10); name[9] = (wchar_t)(L'0' + i % 10);
        option(name, &global, 1, WINDOWS);
    }
    CHECK(refused() && lines("OTHER=") == AloneLines && lines(":OTHERS=0000000000000014:") == 1);
}

/** A person has to find the entry in the firmware's setup: the screen has its name, the log its number only. */
static void check_shown(void)
{
    static const uint8_t address[33] = {0};
    uint8_t v[256] = {1};
    memcpy(v + 6, L"EFI N\x00e9t", 16);
    uint32_t bytes = put(v + 22, 3, 11, address, sizeof address); /* a network card */
    bytes += put(v + 22 + bytes, 0x7f, 0xff, 0, 0);
    v[4] = (uint8_t)bytes;
    start(); add(L"Boot00AF", &global, v, 22 + bytes);
    CHECK(refused() && strstr(shown, "Entry of the firmware: Boot00AF EFI N?t\r\n") && !strstr(said, "EFI N"));
    /* a name without an end is cut off, and one that cannot be read is left out */
    start(); memset(v + 6, 'n', sizeof v - 6);
    for (uint32_t i = 7; i < sizeof v; i += 2) v[i] = 0;
    add(L"Boot00AF", &global, v, sizeof v);
    CHECK(refused() && strstr(shown, "Boot00AF nnnnnnnnnn") && strstr(shown, "nnn\r\n") && strlen(shown) < 100);
    start(); add(L"Boot00AF", &global, v, sizeof v)->status = EFI_DEVICE_ERROR;
    CHECK(refused() && strstr(shown, "Boot00AF \r\n"));
    start(); CHECK(!refused() && !shown[0]);
}

static int in_use(uint32_t at)
{
    const char *why = port_release(at);
    CHECK(!why || !strcmp(why, "LINK IN USE"));
    return why != 0;
}
static void check_release(void)
{
#if HV_IP_LINK_START == 2
    start(); CHECK(in_use(0x400) && !strcmp(events, "I") && device[1].drivers == 1 && device[1].command == 7);
#else
    start(); CHECK(!in_use(0x400) && !strcmp(events, "DIME") && device[1].command == 3 && !device[1].drivers);
    CHECK(device[0].command == 7 && device[0].drivers == 1); /* the other one keeps its driver */
    /* the driver has switched everything off: the device answers behind the release */
    start(); device[1].command = 0; CHECK(!in_use(0x400) && device[1].command == 2);
    /* a firmware that does not switch memory decoding on: only a device that has it already is released */
    start(); device[1].command = 0; device[1].fixed = 1; CHECK(in_use(0x400) && !device[1].command);
    start(); device[1].fixed = 1; CHECK(!in_use(0x400) && device[1].command == 3);
    start(); device[1].stays = 1; CHECK(in_use(0x400) && !strcmp(events, "DI"));
    start(); device[1].stays = 1; device[1].as = EFI_OPEN_PROTOCOL_EXCLUSIVE; CHECK(in_use(0x400) && !strcmp(events, "DI")); /* a program */
    start(); device[1].gone = EFI_DEVICE_ERROR; CHECK(in_use(0x400) && !strcmp(events, "DI"));
    start(); device[1].told = EFI_OUT_OF_RESOURCES; CHECK(in_use(0x400) && !strcmp(events, "DI"));
    start(); device[1].sticky = 1; CHECK(in_use(0x400));
    start(); device[1].segment = 1; CHECK(in_use(0x400) && !events[0]); /* the same place on another segment */
    start(); CHECK(in_use(0x500) && !events[0]);
    start(); devices = 0; CHECK(in_use(0x400) && !events[0]);
#endif
}

/** Refuse and wait until the test's time is over. */
static void stay(const char *name)
{
    if (!setjmp(out_of_time)) {
#pragma warning(suppress : 4702) /* it does not come back, and that is asked here */
        link_stays(&table, name);
    }
}
static void check_stays(void)
{
    start(); stay("LINK WINDOWS ALONE");
    CHECK(stalls == limit && !resets && !strcmp(events, "W") && !watchdog_seconds && watchdog_code > 0xffff);
    CHECK(lines("HV:IP:LINK:WAITS\r\n") == 1 && lines("HV:IP:LINK:WATCHDOG=0000000000000000\r\n") == 1);
    start(); limit = 250; stay("LINK IN USE"); CHECK(!lines("WAITS")); /* not before 25 seconds */
    start(); table.ConIn = 0; stay("LINK IN USE"); CHECK(stalls == limit && !resets);
    start(); before = 3; stay("LINK IN USE"); CHECK(!resets && !before); /* P, but before the text was there */
    start(); key_at = 5; key_is = 'x'; stay("LINK IN USE"); CHECK(!resets && !key_at);
    for (unsigned i = 0; i < 2; ++i) {
        start(); key_at = 5; key_is = i ? 'P' : 'p'; stay("LINK IN USE");
        CHECK(resets == 1 && reset_type == EfiResetShutdown && lines("HV:IP:LINK:OFF KEY\r\n") == 1);
        CHECK(stalls == limit && lines("WAITS") == 1); /* the machine is still on, and still nothing starts */
    }
#if HV_IP_LINK_START != 2
    start(); CHECK(!in_use(0x400)); stay("NO MEMORY BELOW 4 GIB"); /* a refusal behind the release */
    CHECK(!strcmp(events, "DIMEW") && device[1].command == 3); /* it still starts no transfer */
#endif
}

int main(void)
{
    boot_services.LocateHandleBuffer = locate;
    boot_services.HandleProtocol = handle;
    boot_services.FreePool = free_pool;
    boot_services.DisconnectController = disconnect;
    boot_services.OpenProtocolInformation = information;
    boot_services.SetWatchdogTimer = watchdog;
    boot_services.Stall = stall;
    check_volumes();
    check_disks();
    check_options();
    check_shown();
    check_release();
    check_stays();
    CHECK(!touched);
    if (failures) return 1;
    puts("ip_shut_start: all checks passed");
    return 0;
}
