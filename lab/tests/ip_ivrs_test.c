/** @file Host test of firmware/ip_ivrs.h with a firmware made here: a system finds lists without IVRS, whatever the
 * firmware does in between is noticed, and at the end of boot services nothing of the firmware is called. The tables lie
 * at their real addresses, below 4 GiB. What becomes of each list is ip_acpi_without_test.c's.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 lab\tests\ip_ivrs_test.c */
#include <Uefi.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define HV_INPLACE 1
#define HV_WIRE 0
#define HV_IP_IOMMU 4
__declspec(dllimport) void *__stdcall VirtualAlloc(void *at, size_t bytes, unsigned long type, unsigned long protect);

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

static char said[4096];
static void ip_out(const char *text) { strcat_s(said, sizeof said, text); }
static void ip_field(const char *name, uint64_t value)
{
    char digits[24];
    sprintf_s(digits, sizeof digits, "%llX", (unsigned long long)value);
    ip_out(name); ip_out(digits);
}
static uint64_t cr3_now;
#define __readcr3() cr3_now
#define __readcr4() 0x20
void ip_msr_gp_gate(void) {} /* of ip_msr_access.asm; nothing here takes a fault */
void ip_selectors(uint16_t s[8]) { (void)s; }
#include "../../firmware/ip_ivrs.h"

/* ---- memory: 64 KiB of tables, then pages that are free ---- */
#define BASE UINT64_C(0x7e000000)
enum { Rsdp = 0x1000, Xsdt = 0x2000, Rsdt = 0x3000, Ivrs = 0x4000, Facp = 0x5000, Later = 0x6000, Free = 0x10000, Bytes = 0x20000 };
static uint8_t *const ram = (uint8_t *)BASE;
static uint64_t gone, locked; /* this page is not mapped; that one cannot be written. 0: none */
/** The firmware's tables, at the page that CR3 has now: 1 GiB leaves but for the 2 MiB with the tables. */
static uint64_t table_entry(void *ctx, uint64_t table_pa, unsigned index)
{
    (void)ctx;
    CHECK(table_pa >= cr3_now && table_pa < cr3_now + 0x4000);
    const uint64_t at = BASE + ((uint64_t)index << 12);
    switch ((table_pa - cr3_now) >> 12) {
    case 0: return index ? 0 : (cr3_now + 0x1000) | 3;
    case 1: return index == 1 ? (cr3_now + 0x2000) | 3 : (uint64_t)index << 30 | 0x83;
    case 2: return index == 0x1f0 ? (cr3_now + 0x3000) | 3 : UINT64_C(0x40000000) | (uint64_t)index << 21 | 0x83;
    default: return at == gone ? 0 : at | (at == locked ? 1 : 3);
    }
}
static void put(uint8_t *to, uint64_t value, unsigned bytes) { for (unsigned i = 0; i < bytes; ++i) to[i] = (uint8_t)(value >> 8 * i); }
static void seal(uint8_t *t, uint32_t bytes, uint32_t check)
{
    uint8_t sum = 0;
    t[check] = 0;
    for (uint32_t i = 0; i < bytes; ++i) sum = (uint8_t)(sum + t[i]);
    t[check] = (uint8_t)(0 - sum);
}
static void table(uint32_t at, const char *name, uint32_t bytes)
{
    memset(ram + at, 0x33, bytes);
    memcpy(ram + at, name, 4);
    put(ram + at + 4, bytes, 4);
    seal(ram + at, bytes, 9);
}
/** Both lists of the firmware, with these tables. */
static void lists_of(const uint32_t *tables, uint32_t count)
{
    for (uint32_t older = 0; older < 2; ++older) {
        uint8_t *list = ram + (older ? Rsdt : Xsdt);
        const uint32_t entry = older ? 4 : 8, bytes = 36 + count * entry;
        memset(list, 0, 0x1000);
        memcpy(list, older ? "RSDT" : "XSDT", 4);
        put(list + 4, bytes, 4);
        for (uint32_t i = 0; i < count; ++i) put(list + 36 + i * entry, BASE + tables[i], entry);
        seal(list, bytes, 9);
    }
}

/* ---- the firmware ---- */
static EFI_BOOT_SERVICES services;
static EFI_SYSTEM_TABLE system_table;
static EFI_CONFIGURATION_TABLE configuration[3];
static unsigned calls, pools, no_map, no_pages, no_publishing, answers, published;
static UINTN taken; /* pages of the free ones that hold tables */
static EFI_STATUS EFIAPI get_map(UINTN *size, EFI_MEMORY_DESCRIPTOR *map, UINTN *key, UINTN *stride, UINT32 *version)
{
    (void)key; (void)version;
    ++calls;
    *stride = 48;
    if (*size < 96 || !map) { *size = 96; return EFI_BUFFER_TOO_SMALL; }
    if (no_map) return EFI_INVALID_PARAMETER;
    memset(map, 0, 96);
    EFI_MEMORY_DESCRIPTOR *second = (EFI_MEMORY_DESCRIPTOR *)((uint8_t *)map + 48);
    map->Type = EfiACPIReclaimMemory;
    map->PhysicalStart = BASE;
    map->NumberOfPages = 16 + taken;
    second->Type = EfiConventionalMemory;
    second->PhysicalStart = BASE + Free + (taken << 12);
    second->NumberOfPages = 16 - taken;
    *size = 96;
    return EFI_SUCCESS;
}
static uint8_t pool[4096];
static EFI_STATUS EFIAPI take_pool(EFI_MEMORY_TYPE type, UINTN size, VOID **at)
{
    ++calls;
    CHECK(type == EfiLoaderData && size <= sizeof pool && !pools);
    ++pools;
    *at = pool;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI free_pool(VOID *at) { ++calls; CHECK(at == pool); --pools; memset(pool, 0xee, sizeof pool); return EFI_SUCCESS; }
static EFI_STATUS EFIAPI take_pages(EFI_ALLOCATE_TYPE how, EFI_MEMORY_TYPE type, UINTN count, EFI_PHYSICAL_ADDRESS *at)
{
    ++calls;
    CHECK(how == AllocateMaxAddress && *at == 0xffffffffu && type == EfiACPIReclaimMemory && count == 1);
    if (no_pages) return EFI_OUT_OF_RESOURCES;
    *at = BASE + Free;
    taken = count;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI publish(EFI_GUID *guid, VOID *what)
{
    static const EFI_GUID acpi20 = EFI_ACPI_20_TABLE_GUID;
    ++calls;
    CHECK(!memcmp(guid, &acpi20, sizeof acpi20) && (uint64_t)what == BASE + Free);
    if (no_publishing) return EFI_OUT_OF_RESOURCES;
    ++published;
    configuration[1].VendorTable = answers ? ram + Rsdp : what;
    if (answers) table(Ivrs, "IVRS", 0x180);
    return EFI_SUCCESS;
}

static FirmwareMap map;
static IvrsMemory memory;
static IpAcpiLists lists;
/** A machine whose lists name IVRS between two others, or not; and the question of the loader. */
static const char *bench(int listed)
{
    static const uint32_t with[] = {Facp, Ivrs, Later}, without[] = {Facp, Later};
    static const EFI_GUID other = {0xeb9d2d30, 0x2d88, 0x11d3, {0x9a, 0x16, 0, 0x90, 0x27, 0x3f, 0xc1, 0x4d}}, acpi20 = EFI_ACPI_20_TABLE_GUID;
    memset(ram, 0, Bytes);
    said[0] = 0;
    gone = locked = 0;
    cr3_now = 0x100000;
    calls = no_map = no_pages = no_publishing = answers = published = 0;
    taken = 0;
    table(Facp, "FACP", 0x114); table(Ivrs, "IVRS", 0x180); table(Later, "HPET", 56);
    if (listed) lists_of(with, 3); else lists_of(without, 2);
    memcpy(ram + Rsdp, "RSD PTR ", 8);
    ram[Rsdp + 15] = 2;
    put(ram + Rsdp + 16, BASE + Rsdt, 4); put(ram + Rsdp + 20, 36, 4); put(ram + Rsdp + 24, BASE + Xsdt, 8);
    seal(ram + Rsdp, 20, 8); seal(ram + Rsdp, 36, 32);
    memset(configuration, 0, sizeof configuration);
    configuration[0].VendorGuid = other; configuration[0].VendorTable = ram + Later; /* that of ACPI 1.0 is not the one */
    configuration[1].VendorGuid = acpi20; configuration[1].VendorTable = ram + Rsdp;
    system_table.ConfigurationTable = configuration;
    system_table.NumberOfTableEntries = 3;
    static StockMtrr types;
    const StockMemoryView view = {table_entry, 0, &types, UINT64_C(0x0007040600070406), cr3_now, 0x20, UINT64_C(1) << 40};
    memory.map = &map;
    memory.view = view;
    CHECK(!map_read(&services, &map));
    return ivrs_ask(&memory, BASE + Rsdp, &lists);
}
/** The names that a system finds, by the pointer that is published now. */
static const char *finds(void)
{
    static char text[64];
    const uint8_t *rsdp = configuration[1].VendorTable, *list = (const uint8_t *)ip_le64(rsdp + 24);
    text[0] = 0;
    for (uint32_t i = 36; i < ip_le32(list + 4); i += 8) strncat_s(text, sizeof text, (const char *)ip_le64(list + i), 4);
    return text;
}

int main(void)
{
    services.GetMemoryMap = get_map;
    services.AllocatePool = take_pool;
    services.FreePool = free_pool;
    services.AllocatePages = take_pages;
    services.InstallConfigurationTable = publish;
    if (VirtualAlloc((void *)BASE, Bytes, 0x3000, 4) != (void *)BASE) { /* reserve, commit; read and write */
        printf("ip_ivrs_test: FAILED: no memory at %llX\n", BASE);
        return 1;
    }

    /* Asked, taken out, and still gone at the end, where the firmware's tables are others and it is not called. */
    CHECK(!bench(1) && lists.named == 2 && !published && !strcmp(finds(), "FACPIVRSHPET"));
    cr3_now = 0x200000;
    CHECK(!ivrs_out(&memory, &services, &system_table) && published == 1 && !strcmp(finds(), "FACPHPET"));
    CHECK(is(said, "HV:IP:IOMMU:LISTS=7E010000:NAMED=2\r\n") && memcmp(ram + Ivrs, "IVRS", 4));
    cr3_now = 0x300000;
    calls = 0;
    CHECK(!ivrs_back(&memory, &system_table) && !calls);

    /* A driver installs a table later: the firmware's own lists are published again. */
    configuration[1].VendorTable = ram + Rsdp;
    CHECK(!strcmp(finds(), "FACPOEM0HPET") && !ivrs_back(&memory, &system_table)); /* ours was overwritten, */
    table(Later, "IVRS", 0x40);
    CHECK(is(ivrs_back(&memory, &system_table), "IVRS IS BACK"));                  /* and this is a new one */
    table(Later, "HPET", 56);
    gone = BASE + Later;                                                           /* it could be one, and nobody can tell */
    CHECK(is(ivrs_back(&memory, &system_table), "ACPI TABLE NOT READ"));
    gone = 0;
    ++ram[Xsdt + 40];
    CHECK(is(ivrs_back(&memory, &system_table), "NO XSDT"));
    configuration[1].VendorTable = (void *)(BASE + Free);
    gone = BASE + Free;                                                            /* it would be a fault to read that */
    CHECK(is(ivrs_back(&memory, &system_table), "NO RSDP") && !calls);
    system_table.NumberOfTableEntries = 1;
    CHECK(is(ivrs_back(&memory, &system_table), "NO RSDP"));

    /* The firmware answers the publishing with its own lists and another IVRS. */
    CHECK(!bench(1));
    answers = 1;
    CHECK(is(ivrs_out(&memory, &services, &system_table), "IVRS IS BACK"));

    /* Nothing to do: nothing is taken and nothing published. */
    CHECK(!bench(0) && !lists.named);
    CHECK(!ivrs_out(&memory, &services, &system_table) && !published && !taken && is(said, "HV:IP:IOMMU:LISTS=0:NAMED=0\r\n"));

    /* What the firmware refuses. The table is whole until there is memory for the copies. */
    CHECK(!bench(1)); no_pages = 1;
    CHECK(is(ivrs_out(&memory, &services, &system_table), "ACPI NO MEMORY") && !strcmp(finds(), "FACPIVRSHPET"));
    CHECK(!bench(1)); no_publishing = 1;
    CHECK(is(ivrs_out(&memory, &services, &system_table), "ACPI NOT PUBLISHED"));
    CHECK(!bench(1)); no_map = 1;
    CHECK(is(ivrs_out(&memory, &services, &system_table), "MEMORY MAP"));

    /* A table without the right to write, or not to be read at all: it is said before anything is taken. */
    CHECK(!bench(1)); locked = BASE + Ivrs;
    CHECK(is(ivrs_ask(&memory, BASE + Rsdp, &lists), "ACPI TABLE NOT WRITABLE") && !strcmp(finds(), "FACPIVRSHPET"));
    CHECK(!bench(1)); locked = BASE + Xsdt; /* the firmware's lists are not written */
    CHECK(!ivrs_ask(&memory, BASE + Rsdp, &lists) && !ivrs_out(&memory, &services, &system_table));
    CHECK(!bench(1)); gone = BASE + Ivrs;
    CHECK(is(ivrs_ask(&memory, BASE + Rsdp, &lists), "ACPI TABLE NOT WRITABLE"));

    /* A second IVRS in memory of a type that holds no tables, free memory here. By the page tables, which are all that is
     * asked when boot services end, it can be read: passed over in front of the start, it would stop the machine then. */
    CHECK(!bench(1));
    table(Free + 0x2000, "IVRS", 0x40);
    put(ram + Xsdt + 36 + 2 * 8, BASE + Free + 0x2000, 8);
    seal(ram + Xsdt, 36 + 3 * 8, 9);
    CHECK(is(ivrs_ask(&memory, BASE + Rsdp, &lists), "ACPI TABLE NOT READ"));
    CHECK(is(ivrs_out(&memory, &services, &system_table), "ACPI TABLE NOT READ") && !taken && !published);

    if (failures) { printf("ip_ivrs_test: %d FAILED\n", failures); return 1; }
    printf("ip_ivrs_test: ok\n");
    return 0;
}
