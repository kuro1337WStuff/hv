/** @file Outer allocation receipts for the cold stock DRAM profile (x64). */
#ifndef HV_STOCK_DRAM_H
#define HV_STOCK_DRAM_H

#include "loader_reservation.h"
#include "q35_low_ram.h"

#define STOCK_DRAM_PAGES ((UINTN)(Q35_LOW_DRAM_BYTES / EFI_PAGE_SIZE))
_Static_assert(STOCK_DRAM_PAGES * EFI_PAGE_SIZE == Q35_LOW_DRAM_BYTES, "whole DRAM pages");

/** The x64 firmware dereferences each outer PA as an identity-mapped pointer.
 * Admit only the low canonical half for four-level paging (AMD APM Vol. 2,
 * §5.3), which also excludes reserved high bits of an NPT frame address.
 * An EFI allocation and final loader descriptor are still required. */
#define STOCK_IDENTITY_LIMIT (UINT64_C(1) << 47)
static inline BOOLEAN stock_span_valid(EFI_PHYSICAL_ADDRESS base, UINTN pages)
{
    return base && base < STOCK_IDENTITY_LIMIT && !(base & (EFI_PAGE_SIZE - 1)) &&
           pages && pages <= (STOCK_IDENTITY_LIMIT - base) / EFI_PAGE_SIZE;
}

static inline BOOLEAN stock_spans_disjoint(EFI_PHYSICAL_ADDRESS control, UINTN control_pages,
                                           EFI_PHYSICAL_ADDRESS dram)
{
    return stock_span_valid(control, control_pages) && stock_span_valid(dram, STOCK_DRAM_PAGES) &&
           (control + control_pages * EFI_PAGE_SIZE <= dram || dram + Q35_LOW_DRAM_BYTES <= control);
}

/* The caller halts on failure. Never publish partial or failed receipts. */
static inline BOOLEAN stock_reserve(EFI_ALLOCATE_PAGES allocate, UINTN control_pages,
                                    EFI_PHYSICAL_ADDRESS *control, EFI_PHYSICAL_ADDRESS *dram)
{
    EFI_PHYSICAL_ADDRESS c = 0, d = 0;
    if (!control_pages || control_pages > MAX_UINTN / EFI_PAGE_SIZE ||
        allocate(AllocateAnyPages, EfiLoaderData, control_pages, &c) != EFI_SUCCESS ||
        !stock_span_valid(c, control_pages) ||
        allocate(AllocateAnyPages, EfiLoaderData, STOCK_DRAM_PAGES, &d) != EFI_SUCCESS ||
        !stock_spans_disjoint(c, control_pages, d)) return FALSE;
    *control = c;
    *dram = d;
    return TRUE;
}

static inline BOOLEAN stock_reservations_covered(const UINT8 *map, UINTN bytes, UINTN stride,
                                                 UINT32 version, EFI_PHYSICAL_ADDRESS control,
                                                 UINTN control_pages, EFI_PHYSICAL_ADDRESS dram)
{
    return stock_spans_disjoint(control, control_pages, dram) &&
           loader_reservation_covered(map, bytes, stride, version, control, control_pages) &&
           loader_reservation_covered(map, bytes, stride, version, dram, STOCK_DRAM_PAGES);
}
#endif
