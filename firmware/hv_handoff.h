/** @file Host-only validation of Figure 1 inset a (boot-chain.svg).
 * Physical addresses are numbers, never pointers. The figure specifies the
 * registry page's address and ownership, not the format of its contents.
 */
#ifndef HV_HANDOFF_H
#define HV_HANDOFF_H

#include "loader_reservation.h"
#include <stddef.h>
#include <string.h>

#if !defined(_M_X64) && !defined(__x86_64__)
#error The packed integer copy requires a little-endian x64 host.
#endif

#define HV_HANDOFF_VERSION 9U

/** Version 9 wire record. PAs, allocation extent, SizeOfImage and the
 * image-relative entry offset are in bytes. Only the OOB PA is optional. */
#pragma pack(push, 1)
typedef struct {
    UINT64 ram_registry_page_pa;
    UINT32 handoff_version;
    UINT64 runtime_image_base;
    UINT64 runtime_image_allocated_bytes;
    UINT32 runtime_image_size_of_image;
    UINT32 runtime_image_entry_rva;
    UINT64 oob_page_pa;
} hv_runtime_handoff_t;
#pragma pack(pop)

_Static_assert(sizeof(hv_runtime_handoff_t) == 44 && _Alignof(hv_runtime_handoff_t) == 1 &&
               offsetof(hv_runtime_handoff_t, ram_registry_page_pa) == 0 &&
               offsetof(hv_runtime_handoff_t, handoff_version) == 8 &&
               offsetof(hv_runtime_handoff_t, runtime_image_base) == 12 &&
               offsetof(hv_runtime_handoff_t, runtime_image_allocated_bytes) == 20 &&
               offsetof(hv_runtime_handoff_t, runtime_image_size_of_image) == 28 &&
               offsetof(hv_runtime_handoff_t, runtime_image_entry_rva) == 32 &&
               offsetof(hv_runtime_handoff_t, oob_page_pa) == 36, "handoff v9 wire layout");

/** Half-open synthetic physical byte interval, with representable end. */
typedef struct {
    EFI_PHYSICAL_ADDRESS base;
    UINT64 bytes;
} HvHandoffRange;

/** Loader-private registry receipt; initialize transferred to FALSE once.
 * Keep this original object alive at a fixed address across serialized calls. */
typedef struct {
    HvHandoffRange registry;
    BOOLEAN transferred;
} HvHandoffOwner;

/** Trusted evidence independent of the wire bytes. Retain the original owner
 * pointer, actual allocations (absent OOB = {0,0}) and mapped image metadata.
 * The aligned map buffer and descriptor stride are in bytes; excluded_count
 * counts private byte intervals, which need not be page aligned. */
typedef struct {
    HvHandoffOwner *retained;
    HvHandoffRange image, oob;
    UINT32 size_of_image, entry_rva;
    const UINT8 *map;
    UINTN map_bytes, stride;
    UINT32 map_version;
    const HvHandoffRange *excluded;
    UINTN excluded_count;
} HvHandoffEvidence;

/** Both ranges must already have checked exclusive ends. Adjacency is safe. */
static inline BOOLEAN hv_handoff_disjoint(const HvHandoffRange *a, const HvHandoffRange *b)
{
    return a->base + a->bytes <= b->base || b->base + b->bytes <= a->base;
}

/** Validate and publish a private copy exactly once. The claimant is compared
 * by identity, never used as evidence. The caller supplies stable readable
 * buffers of the stated lengths and a separate writable destination. No
 * image or page contents are accessed. FALSE leaves owner and out unchanged.
 *
 * This synthetic profile requires one non-runtime EfiLoaderData descriptor
 * per reservation (a larger row can cover multiple independent receipts).
 * Only whole allocations are admitted, including padding beyond SizeOfImage.
 */
static inline BOOLEAN hv_handoff_transfer(const HvHandoffEvidence *e, const HvHandoffOwner *claimant,
                                           const UINT8 *wire, UINTN bytes, hv_runtime_handoff_t *out)
{
    hv_runtime_handoff_t h;
    if (!e || !e->retained || claimant != e->retained || e->retained->transferred ||
        !out || !wire || bytes != sizeof(h) || (e->excluded_count && !e->excluded) ||
        e->excluded_count > MAX_UINTN / sizeof(*e->excluded)) return FALSE;

    memcpy(&h, wire, sizeof(h));
    if (h.handoff_version != HV_HANDOFF_VERSION ||
        h.ram_registry_page_pa != e->retained->registry.base || e->retained->registry.bytes != EFI_PAGE_SIZE ||
        h.runtime_image_base != e->image.base || h.runtime_image_allocated_bytes != e->image.bytes ||
        h.runtime_image_size_of_image != e->size_of_image || h.runtime_image_entry_rva != e->entry_rva ||
        e->size_of_image > e->image.bytes || e->entry_rva >= e->size_of_image ||
        h.oob_page_pa != e->oob.base || e->oob.bytes != (h.oob_page_pa ? EFI_PAGE_SIZE : 0)) return FALSE;

    const HvHandoffRange *claims[] = { &e->retained->registry, &e->image, &e->oob };
    const UINTN count = h.oob_page_pa ? 3 : 2;
    for (UINTN i = 0; i < count; ++i) {
        const HvHandoffRange *r = claims[i];
        if (r->bytes > MAX_UINT64 - r->base || (r->bytes & (EFI_PAGE_SIZE - 1)) ||
            !loader_reservation_covered(e->map, e->map_bytes, e->stride, e->map_version,
                                        r->base, r->bytes / EFI_PAGE_SIZE)) return FALSE;
        for (UINTN j = 0; j < i; ++j)
            if (!hv_handoff_disjoint(r, claims[j])) return FALSE;
    }
    for (UINTN i = 0; i < e->excluded_count; ++i) {
        const HvHandoffRange *r = &e->excluded[i];
        if (!r->bytes || r->bytes > MAX_UINT64 - r->base) return FALSE;
        for (UINTN j = 0; j < count; ++j)
            if (!hv_handoff_disjoint(r, claims[j])) return FALSE;
    }
    *out = h;
    e->retained->transferred = TRUE;
    return TRUE;
}
#endif
