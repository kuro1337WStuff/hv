/** @file Host control of the actual L1 map gate; no firmware or guest execution. */
#include "../../firmware/loader_reservation.h"
#include <stdio.h>

typedef struct { EFI_MEMORY_DESCRIPTOR d; UINT64 extension; } Row;
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static BOOLEAN covered(const Row *rows, UINTN count, EFI_PHYSICAL_ADDRESS base, UINTN pages)
{
    return loader_reservation_covered((const UINT8 *)rows, count * sizeof(*rows), sizeof(*rows),
                                      EFI_MEMORY_DESCRIPTOR_VERSION, base, pages);
}

int main(void)
{
    const UINT64 base = 0x200000000ULL;
    const UINTN pages = 0x80000; /* a 2 GiB reservation, not a 2 GiB test allocation */
    Row alloc = {0}, left = {0}, right = {0};
    alloc.d.Type = EfiLoaderData;
    alloc.d.PhysicalStart = base - EFI_PAGE_SIZE;
    alloc.d.NumberOfPages = pages + 2;
    alloc.extension = MAX_UINT64;
    left.d.Type = EfiReservedMemoryType;
    left.d.PhysicalStart = base - 2 * EFI_PAGE_SIZE;
    left.d.NumberOfPages = 1;
    right.d.Type = EfiRuntimeServicesData;
    right.d.PhysicalStart = base + (pages + 1) * EFI_PAGE_SIZE;
    right.d.NumberOfPages = 1;
    right.d.Attribute = EFI_MEMORY_RUNTIME;
    Row map[] = {right, alloc, left};
    CHECK(covered(map, 3, base, pages));
    for (unsigned i = 0; i < 2; ++i) {
        Row conflict = right;
        conflict.d.PhysicalStart = base + (pages - 1) * EFI_PAGE_SIZE;
        map[i] = conflict; map[1-i] = alloc;
        CHECK(!covered(map, 2, base, pages));
        map[i].d = alloc.d; /* A duplicate loader description is ambiguous too. */
        CHECK(!covered(map, 2, base, pages));
    }
    map[0] = alloc; map[0].d.NumberOfPages = pages; /* ends one page short */
    CHECK(!covered(map, 1, base, pages));
    map[0] = alloc; map[0].d.Attribute = EFI_MEMORY_RUNTIME;
    CHECK(!covered(map, 1, base, pages));
    map[0] = alloc; map[0].d.NumberOfPages = MAX_UINT64;
    CHECK(!covered(map, 1, base, pages));
    map[0] = alloc; map[0].d.PhysicalStart = MAX_UINT64 - (EFI_PAGE_SIZE - 1); map[0].d.NumberOfPages = 1;
    CHECK(covered(map, 1, map[0].d.PhysicalStart, 1));
    CHECK(!covered(map, 1, map[0].d.PhysicalStart, 2));
    CHECK(!loader_reservation_covered((const UINT8 *)&alloc, sizeof(alloc)-1, sizeof(alloc),
                                      EFI_MEMORY_DESCRIPTOR_VERSION, base, pages));
    puts("PASS: L1 admits only uniquely described allocated pages at the outer UEFI handoff.");
    return 0;
}
