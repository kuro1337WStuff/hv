/** @file The guest for all processors without a hypervisor: an EFI application that takes the
 * machine from the firmware and runs ip_fixture_smp.c on it. What fails here is a fault of
 * the guest or of the machine, so an image with the hypervisor counts only when this one has
 * passed on the same machine. It ends with GUEST ALONE DONE or with the name of a failure.
 *
 * It has the machine for itself, so its log goes to the serial port directly (ip_log.h). */
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <intrin.h>
#include "hv_config.h"
#include "ip_acpi.h"
#include "ip_clock.h"
#include "ip_fixture_smp.h"
#include "ip_log.h"
#include "ip_start_page.h"
#include "ip_tables.h"
#pragma intrinsic(_disable, _enable)

__declspec(noreturn) extern void sg_switch(uint64_t cr3, uint64_t stack, void (*then)(void)); /* ip_fixture_smp.asm */
extern void sg_load(const uint8_t *gdtr, const uint8_t *idtr, uint64_t tss);

enum { GaStack = 0x8000 };
static EFI_BOOT_SERVICES *bs;
static IpLog ga_log;
static IpFixtureSmp with;
static uint32_t ids[255];
static uint64_t gdt[IpGdtBytes / 8], idt[512];
__declspec(align(16)) static uint8_t stack[GaStack];
__declspec(align(16)) static uint8_t map[0x10000];
static UINTN map_bytes, map_stride;

static void out(const char *text) { ip_log_text(&ga_log, text); }
static void field(const char *name, uint64_t value) { out(name); ip_log_hex(&ga_log, value); }
static void stop(const char *name)
{
    out("HV:STOCK:STOP:"); out(name); out("\r\n");
    ip_log_drain(&ga_log);
    for (;;) { _disable(); __halt(); }
}

/** Map [0, top) to itself: 4 KiB pages below 2 MiB, where the fixed MTRRs give more than one
 * memory type, else 2 MiB pages. */
static void map_all(uint64_t *pool, uint64_t top)
{
    uint64_t used = 1;
    for (uint64_t at = 0; at < top; at += at < 0x200000 ? 0x1000 : 0x200000) {
        const unsigned leaf = at < 0x200000 ? 12 : 21;
        uint64_t *table = pool;
        for (unsigned shift = 39; shift > leaf; shift -= 9) {
            uint64_t *slot = &table[at >> shift & 511];
            if (!*slot) *slot = (uint64_t)(pool + 512 * used++) | 3;
            table = (uint64_t *)(*slot & ~UINT64_C(0xfff));
        }
        table[at >> leaf & 511] = at | 3 | (leaf == 21 ? 0x80 : 0);
    }
}

static int read_map(UINTN *key)
{
    UINT32 version = 0;
    map_bytes = sizeof map;
    return bs->GetMemoryMap(&map_bytes, (EFI_MEMORY_DESCRIPTOR *)map, key, &map_stride, &version) == EFI_SUCCESS && map_stride;
}

static const uint8_t *acpi_at(void *ctx, uint64_t pa, uint32_t len)
{
    (void)ctx; (void)len;
    return !pa || pa >> 47 ? 0 : (const uint8_t *)pa;
}
/** The PM timer and the processors. */
static void find_machine(EFI_SYSTEM_TABLE *st)
{
    static const EFI_GUID want = EFI_ACPI_20_TABLE_GUID;
    const uint8_t *fadt = 0, *madt = 0;
    StockSmpCensus census;
    uint32_t len = 0;
    uint64_t rsdp = 0;
    for (UINTN i = 0; i < st->NumberOfTableEntries; ++i) {
        const uint64_t *a = (const uint64_t *)&st->ConfigurationTable[i].VendorGuid, *b = (const uint64_t *)&want;
        if (a[0] == b[0] && a[1] == b[1]) rsdp = (uint64_t)st->ConfigurationTable[i].VendorTable;
    }
    const char *why = ip_acpi_find(rsdp, acpi_at, 0, "FACP", &fadt, &len);
    if (!why) why = ip_pm_timer_from_fadt(fadt, len, &with.timer);
    if (!why) why = ip_acpi_find(rsdp, acpi_at, 0, "APIC", &madt, &len);
    if (!why) why = ip_acpi_processors(madt, len, ids, sizeof ids / sizeof ids[0], &census);
    if (why) stop(why);
    with.ids = ids;
    with.cpus = census.count;
}

/** Behind ExitBootServices, on the program's own stack and tables. */
static void alone(void)
{
    uint8_t gdtr[16], idtr[16];
    ip_gdt_build(gdt, 0);
    gdtr[0] = sizeof gdt - 1; gdtr[1] = 0; ip_put64(gdtr + 2, (uint64_t)gdt);
    idtr[0] = 0xff; idtr[1] = 0x0f; ip_put64(idtr + 2, (uint64_t)idt); /* all gates absent: nothing may come here */
    sg_load(gdtr, idtr, 0);
    /* The firmware's global translations, which MOV CR3 has kept. */
    const uint64_t cr4 = __readcr4();
    if (cr4 & 0x80) { __writecr4(cr4 & ~UINT64_C(0x80)); __writecr4(cr4); }
    __outbyte(0x21, 0xff); /* the 8259s are quiet */
    __outbyte(0xa1, 0xff);
    ip_fixture_smp(&with);
    stop("GUEST ALONE DONE");
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE handle, EFI_SYSTEM_TABLE *st)
{
    EFI_PHYSICAL_ADDRESS pool = 0xffffffffu, low = 0xfffff; /* 32-bit code loads CR3 */
    EFI_STATUS status;
    UINTN key = 0;
    uint64_t top = UINT64_C(1) << 32;
    bs = st->BootServices;
    if (ip_log_open(&ga_log, 0x3f8, 1, IpUartPorts)) return EFI_DEVICE_ERROR;
    field("HV:CFG:V=", HV_CFG_LINE_VERSION); field(":DEBUG=", HV_BUILD_DEBUG); field(":MASK=", HV_CFG_MASK);
    field(":DEF=", HV_CFG_DEFAULT_MASK); field(":OPT=", HV_CFG_OPT); field(":FIX=", HV_CFG_FIXTURE);
    field(":SMP=", 0); out("\r\n");
    find_machine(st);
    if (__readcr4() >> 12 & 1) stop("GUEST PAGING"); /* LA57: map_all() has four levels */
    if (!read_map(&key)) stop("GUEST MEMORY MAP");
    for (UINTN i = 0; i + map_stride <= map_bytes; i += map_stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(map + i);
        const uint64_t end = d->PhysicalStart + (d->NumberOfPages << 12);
        if (d->Type >= EfiLoaderCode && d->Type <= EfiConventionalMemory && end > top) top = end;
    }
    if (with.timer.memory && with.timer.address >= top) stop("GUEST PM TIMER");
    const UINTN own = (UINTN)(5 + (top >> 39) + (top >> 30)), pages = own + (UINTN)((sg_memory_bytes(with.cpus) + 0xfff) >> 12);
    if (bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, pages, &pool) != EFI_SUCCESS) stop("GUEST MEMORY");
    if (bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, 1, &low) != EFI_SUCCESS || !ip_start_vector(low))
        stop("GUEST LOW PAGE");
    __stosq((unsigned long long *)pool, 0, own * 512);
    map_all((uint64_t *)pool, top);
    with.start_page = low;
    with.memory = pool + (own << 12);
    with.memory_bytes = sg_memory_bytes(with.cpus);
    with.say = out;
    with.stop = stop;
    /* A notification may change the map, so a refused call is made again with a new key. */
    unsigned tries = 0;
    do {
        if (!read_map(&key)) stop("GUEST MEMORY MAP");
        status = bs->ExitBootServices(handle, key);
    } while (status != EFI_SUCCESS && ++tries < 4);
    if (status != EFI_SUCCESS) stop("GUEST EXIT");
    _disable();
    sg_switch(pool, (uint64_t)stack + GaStack, alone);
}
