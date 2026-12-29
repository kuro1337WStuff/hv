/** @file The ACPI table IVRS away from the operating system, when the hypervisor has the IOMMU for itself (HV_IP_IOMMU).
 * What is changed in the tables is in ip_acpi_without.h; here is when, and how the firmware takes part.
 *
 * Three times: ivrs_ask() before anything is taken, so that a refusal leaves the machine as it was; ivrs_out() directly
 * in front of the boot manager, behind all drivers that the loader has the firmware start, for each of them can install
 * a table; ivrs_back() when boot services end, for the firmware can publish its own lists again until then
 * (UEFI p. 899). The look program (ip_look.c) asks ivrs_ask() alone, which reads.
 *
 * Line:
 *   HV:IP:IOMMU:LISTS=   where the system's lists are, 0 if no list has named the table; NAMED, how many entries of the
 *                        firmware's two lists did
 *
 * "UEFI p." is a physical page of UEFI 2.11. Host test: lab/tests/ip_ivrs_test.c. */
#ifndef HV_IP_IVRS_H
#define HV_IP_IVRS_H
/** The table goes in every image with an IOMMU of its own but the negative ivrs-left. */
#define IVRS_GOES (HV_IP_IOMMU && HV_IP_IOMMU != 5)
#include <Uefi.h>
#include <Guid/Acpi.h>
#include "ip_acpi_without.h"
#include "ip_firmware.h"       /* FirmwareMap, acpi_at */
#include "stock_memory_type.h" /* StockMemoryView */

/** How the tables are reached. */
typedef struct {
    FirmwareMap *map;     /**< NULL when boot services end: the map is an old one then, and no new one may be asked for
                               (UEFI p. 227). What the firmware's own page tables map can be read all the same. */
    StockMemoryView view; /**< of the processor that asks */
} IvrsMemory;

static const uint8_t *ivrs_at(void *ctx, uint64_t pa, uint32_t len)
{
    const IvrsMemory *m = ctx;
    if (m->map) return acpi_at(m->map, pa, len);
    if (!pa || pa >> 47 || !len) return 0;
    for (uint64_t at = pa & ~UINT64_C(0xfff); at < pa + len; at += 0x1000)
        if (stock_memory_pat_index(&m->view, at) < 0) return 0;
    return (const uint8_t *)pa;
}
/** The firmware may have mapped its tables without the right to write (UEFI p. 112). */
static const uint8_t *ivrs_change(void *ctx, uint64_t pa, uint32_t len)
{
    const IvrsMemory *m = ctx;
    for (uint64_t at = pa & ~UINT64_C(0xfff); at < pa + len; at += 0x1000)
        if (!stock_memory_writable(&m->view, at)) return 0;
    return ivrs_at(ctx, pa, len);
}
/** Which lists name the table? @return as ip_acpi_lists(). "ACPI TABLE NOT READ" counts here most: a table that is passed
 * over in front of the start, where the memory map decides, could still be read when boot services end. */
static const char *ivrs_ask(IvrsMemory *m, uint64_t rsdp, IpAcpiLists *l)
{
    const IpAcpiMemory own = {ivrs_at, ivrs_change, m};
    return ip_acpi_lists(rsdp, &own, "IVRS", l);
}

#if IVRS_GOES
static EFI_GUID ivrs_acpi20 = EFI_ACPI_20_TABLE_GUID;
/** The RSDP as a system would find it now. */
static uint64_t ivrs_rsdp(const EFI_SYSTEM_TABLE *st)
{
    const uint64_t *want = (const uint64_t *)&ivrs_acpi20;
    for (UINTN i = 0; i < st->NumberOfTableEntries; ++i) {
        const uint64_t *guid = (const uint64_t *)&st->ConfigurationTable[i].VendorGuid;
        if (guid[0] == want[0] && guid[1] == want[1]) return (uint64_t)st->ConfigurationTable[i].VendorTable;
    }
    return 0;
}
/** What does the system find now? @return NULL: no such table. "IVRS IS BACK"; a name of ip_acpi_lists(): nobody can
 * tell, for the lists are not those that ivrs_ask() has seen. */
static const char *ivrs_there(IvrsMemory *m, const EFI_SYSTEM_TABLE *st)
{
    IpAcpiLists l;
    m->view.cr3 = __readcr3();
    m->view.cr4 = __readcr4();
    const char *why = ivrs_ask(m, ivrs_rsdp(st), &l);
    return l.named ? "IVRS IS BACK" : why;
}
/** When boot services end. Calls nothing of the firmware. @return as ivrs_there(). */
static const char *ivrs_back(IvrsMemory *m, const EFI_SYSTEM_TABLE *st)
{
    m->map = 0;
    return ivrs_there(m, st);
}
/** Publish lists without the table and overwrite it. The copies are in memory of the type that holds such tables, so
 * the system keeps them until it has read them (UEFI p. 237). This departs from a rule: for this type a program that is
 * made for no single machine must leave the place to the firmware, with AllocateAnyPages (UEFI p. 239). But the RSDP has
 * 32 bits for the RSDT (ACPI 6.6 p. 175), so it has to be below 4 GiB.
 * @param m `map` is read anew.
 * @return NULL, also if there was nothing to do; "MEMORY MAP"; a name of ip_acpi_lists(); "ACPI NO MEMORY"; "ACPI NOT
 *         PUBLISHED"; "IVRS IS BACK": the firmware has answered with lists of its own that name another one. */
static const char *ivrs_out(IvrsMemory *m, EFI_BOOT_SERVICES *bs, EFI_SYSTEM_TABLE *st)
{
    const IpAcpiMemory own = {ivrs_at, ivrs_change, m};
    EFI_PHYSICAL_ADDRESS at = 0xffffffffu;
    IpAcpiLists l;
    m->view.cr3 = __readcr3();
    m->view.cr4 = __readcr4();
    const char *why = map_read(bs, m->map);
    if (!why) why = ivrs_ask(m, ivrs_rsdp(st), &l);
    if (why) return why;
    if (l.named) {
        if (bs->AllocatePages(AllocateMaxAddress, EfiACPIReclaimMemory, (l.bytes + 0xfff) >> 12, &at) != EFI_SUCCESS)
            return "ACPI NO MEMORY";
        ip_acpi_without(&l, &own, "IVRS", (uint8_t *)at, at);
        if (bs->InstallConfigurationTable(&ivrs_acpi20, (void *)at) != EFI_SUCCESS) return "ACPI NOT PUBLISHED";
        why = map_read(bs, m->map); /* the copies are in no older one */
        if (why) return why;
    }
    ip_field("HV:IP:IOMMU:LISTS=", l.named ? at : 0); ip_field(":NAMED=", l.named); ip_out("\r\n");
    return ivrs_there(m, st);
}
#endif
#endif
