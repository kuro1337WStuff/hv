/** @file Check the outer UEFI memory map against the loader's own allocation. */
#ifndef HV_LOADER_RESERVATION_H
#define HV_LOADER_RESERVATION_H

#include <Uefi.h>

/** Admit the L1 arena and stack before ExitBootServices (UEFI 2.11 §§7.2.1,
 * 7.2.3 and 7.4.6). `base` and `pages` must come from the successful
 * AllocatePages call, not from a descriptor reported by GetMemoryMap.
 * Addresses are outer physical bytes; counts are 4 KiB pages. `map` points
 * to `bytes` readable bytes in the caller's aligned map buffer. Descriptor
 * extensions are skipped by the returned stride; order is immaterial.
 *
 * The existing single-descriptor rule permits a larger EfiLoaderData extent
 * but does not grant its neighboring pages. Reject malformed ranges or a
 * second description of any claimed page, irrespective of row order. A false
 * result prevents handoff; no page contents, map entries or outputs change.
 */
static inline BOOLEAN loader_reservation_covered(const UINT8 *map, UINTN bytes, UINTN stride,
                                                 UINT32 version, EFI_PHYSICAL_ADDRESS base, UINTN pages)
{
    /* Endpoints in page units: even the page past MAX_UINT64 fits in UINT64. */
    const UINT64 ceiling = (MAX_UINT64 >> EFI_PAGE_SHIFT) + 1;
    const UINT64 first = base >> EFI_PAGE_SHIFT;
    if (!map || ((UINTN)map & 7) || version != EFI_MEMORY_DESCRIPTOR_VERSION ||
        stride < sizeof(EFI_MEMORY_DESCRIPTOR) || (stride & 7) || bytes % stride ||
        !base || (base & (EFI_PAGE_SIZE - 1)) || !pages || pages > ceiling - first) return FALSE;

    const UINT64 end = first + pages;
    BOOLEAN found = FALSE;
    for (UINTN off = 0; off < bytes; off += stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(map + off);
        const UINT64 start = d->PhysicalStart >> EFI_PAGE_SHIFT;
        if ((d->PhysicalStart & (EFI_PAGE_SIZE - 1)) || !d->NumberOfPages ||
            d->NumberOfPages > ceiling - start) return FALSE;
        const UINT64 limit = start + d->NumberOfPages;
        if (limit <= first || start >= end) continue;
        if (found || d->Type != EfiLoaderData || (d->Attribute & EFI_MEMORY_RUNTIME) ||
            start > first || limit < end) return FALSE;
        found = TRUE;
    }
    return found;
}
#endif
