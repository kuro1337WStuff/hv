/** @file Host-only v9 copy and ownership checks. No PA denotes a host buffer. */
#include "../../firmware/hv_handoff.h"
#include <stdio.h>

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)

/** Written directly from Figure 1 inset a, not emitted from a C record. */
static const UINT8 wire[] = {
    0x00, 0x60, 0x45, 0x23, 0x01, 0x00, 0x00, 0x00,
    0x09, 0x00, 0x00, 0x00,
    0x00, 0x70, 0x56, 0x34, 0x02, 0x00, 0x00, 0x00,
    0x00, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x56, 0x23, 0x00, 0x00,
    0x34, 0x12, 0x00, 0x00,
    0x00, 0x80, 0x67, 0x45, 0x03, 0x00, 0x00, 0x00
};
_Static_assert(sizeof(wire) == 44, "fixture length");

typedef struct {
    HvHandoffOwner owner;
    HvHandoffEvidence evidence;
    EFI_MEMORY_DESCRIPTOR rows[4];
    HvHandoffRange excluded[2];
    hv_runtime_handoff_t input;
} Fixture;

/** Each case starts with separate receipts, map rows and untrusted bytes.
 * The image row has spare pages before and after the actual receipt. */
static void prepare(Fixture *f)
{
    *f = (Fixture){
        .owner = { { 0x123456000, 0x1000 }, FALSE },
        .evidence = {
            .retained = &f->owner, .image = { 0x234567000, 0x3000 }, .oob = { 0x345678000, 0x1000 },
            .size_of_image = 0x2356, .entry_rva = 0x1234,
            .map = (const UINT8 *)f->rows, .map_bytes = sizeof(f->rows),
            .stride = sizeof(f->rows[0]), .map_version = EFI_MEMORY_DESCRIPTOR_VERSION,
            .excluded = f->excluded, .excluded_count = 2
        },
        .rows = {
            { .Type = EfiLoaderData, .PhysicalStart = 0x345678000, .NumberOfPages = 1 },
            { .Type = EfiLoaderData, .PhysicalStart = 0x234566000, .NumberOfPages = 5 },
            { .Type = EfiLoaderData, .PhysicalStart = 0x123456000, .NumberOfPages = 1 },
            { .Type = EfiConventionalMemory, .PhysicalStart = 0x123457000, .NumberOfPages = 1 }
        },
        .excluded = { { 0x234566fff, 1 }, { 0x23456a000, 1 } }
    };
    memcpy(&f->input, wire, sizeof(wire));
}

/** Every refusal must leave the destination and original owner's bytes intact. */
static BOOLEAN refused(const Fixture *f, const HvHandoffOwner *claimant, const UINT8 *src, UINTN bytes)
{
    hv_runtime_handoff_t out;
    UINT8 before[sizeof(out)], owner[sizeof(f->owner)];
    memset(&out, 0xa5, sizeof(out));
    memcpy(before, &out, sizeof(before));
    memcpy(owner, &f->owner, sizeof(owner));
    return !hv_handoff_transfer(&f->evidence, claimant, src, bytes, &out) &&
           !memcmp(&out, before, sizeof(out)) && !memcmp(&f->owner, owner, sizeof(owner));
}

static BOOLEAN rejected(const Fixture *f)
{
    return refused(f, &f->owner, (const UINT8 *)&f->input, sizeof(f->input));
}

static int copy_once(void)
{
    Fixture f;
    hv_runtime_handoff_t out;
    _Alignas(8) UINT8 unaligned[sizeof(wire) + 2] = { 0 };
    memcpy(unaligned + 1, wire, sizeof(wire));
    prepare(&f);
    HvHandoffOwner impostor = f.owner;
    CHECK(refused(&f, &impostor, wire, sizeof(wire)) && !impostor.transferred);
    CHECK(refused(&f, NULL, wire, sizeof(wire)));
    CHECK(refused(&f, &f.owner, NULL, sizeof(wire)));
    CHECK(refused(&f, &f.owner, wire, sizeof(wire) - 1));
    CHECK(refused(&f, &f.owner, unaligned + 1, sizeof(wire) + 1));
    CHECK(!hv_handoff_transfer(&f.evidence, &f.owner, wire, sizeof(wire), NULL) && !f.owner.transferred);
    CHECK(hv_handoff_transfer(&f.evidence, &f.owner, unaligned + 1, sizeof(wire), &out));
    memset(unaligned, 0, sizeof(unaligned));
    CHECK(f.owner.transferred && !memcmp(&out, wire, sizeof(wire)));
    CHECK(out.ram_registry_page_pa == 0x123456000 && out.handoff_version == 9 &&
          out.runtime_image_base == 0x234567000 && out.runtime_image_allocated_bytes == 0x3000 &&
          out.runtime_image_size_of_image == 0x2356 && out.runtime_image_entry_rva == 0x1234 &&
          out.oob_page_pa == 0x345678000);
    CHECK(refused(&f, &f.owner, wire, sizeof(wire)));
    return 0;
}

/** Relocate all three allocations into adjacent spans of one larger row. */
static void relocate(Fixture *f)
{
    prepare(f);
    f->input.ram_registry_page_pa = f->owner.registry.base = 0x87000;
    f->input.runtime_image_base = f->evidence.image.base = 0x88000;
    f->input.oob_page_pa = f->evidence.oob.base = 0x8b000;
    f->rows[0].PhysicalStart = 0x86000;
    f->rows[0].NumberOfPages = 7;
    f->evidence.map_bytes = sizeof(f->rows[0]);
}

static int geometry(void)
{
    Fixture f;
    hv_runtime_handoff_t out;
    relocate(&f);
    f.input.runtime_image_entry_rva = f.evidence.entry_rva = 0x2355;
    CHECK(hv_handoff_transfer(&f.evidence, &f.owner, (const UINT8 *)&f.input, sizeof(f.input), &out));
    CHECK(out.runtime_image_base == 0x88000 && out.oob_page_pa == 0x8b000 && out.runtime_image_entry_rva == 0x2355);
    relocate(&f);
    f.input.oob_page_pa = 0;
    CHECK(rejected(&f));
    f.evidence.oob.base = 0;
    CHECK(rejected(&f));
    f.evidence.oob.bytes = 0;
    f.evidence.excluded = NULL;
    f.evidence.excluded_count = 0;
    CHECK(hv_handoff_transfer(&f.evidence, &f.owner, (const UINT8 *)&f.input, sizeof(f.input), &out));
    CHECK(!out.oob_page_pa && out.ram_registry_page_pa == 0x87000);

    relocate(&f);
    f.input.ram_registry_page_pa = f.owner.registry.base = 0x8a000;
    CHECK(rejected(&f)); /* registry in last image page */
    relocate(&f);
    f.input.oob_page_pa = f.evidence.oob.base = 0x88000;
    CHECK(rejected(&f));
    f.input.oob_page_pa = f.evidence.oob.base = 0x87000;
    CHECK(rejected(&f));
    relocate(&f);
    f.input.oob_page_pa = f.evidence.oob.base = 0x8c000;
    f.input.runtime_image_base = f.evidence.image.base = 0x88001;
    CHECK(rejected(&f));
    relocate(&f);
    f.input.ram_registry_page_pa = f.owner.registry.base = 0x86001;
    CHECK(rejected(&f));
    relocate(&f);
    f.input.oob_page_pa = f.evidence.oob.base = 0x8b001;
    CHECK(rejected(&f));
    relocate(&f);
    f.input.runtime_image_allocated_bytes = f.evidence.image.bytes = 0x2fff;
    CHECK(rejected(&f));
    prepare(&f);
    f.input.runtime_image_base = f.evidence.image.base = f.rows[1].PhysicalStart = MAX_UINT64 - 0x2fff;
    f.rows[1].NumberOfPages = 3; /* map's page end fits, exclusive byte end does not */
    CHECK(rejected(&f));
    prepare(&f);
    f.input.runtime_image_allocated_bytes = f.evidence.image.bytes = MAX_UINT64 - 0xfff;
    CHECK(rejected(&f));
    return 0;
}

static int metadata(void)
{
    Fixture f;
    prepare(&f);
    f.input.handoff_version = 8;
    CHECK(rejected(&f));
    f.input.handoff_version = 10;
    CHECK(rejected(&f));
    relocate(&f);
    f.input.ram_registry_page_pa = 0x86000;
    CHECK(rejected(&f));
    relocate(&f);
    f.input.oob_page_pa = 0x8c000;
    CHECK(rejected(&f));
    relocate(&f);
    f.evidence.oob.bytes = 0x2000;
    CHECK(rejected(&f));
    relocate(&f);
    f.input.ram_registry_page_pa = f.owner.registry.base = 0x86000;
    f.owner.registry.bytes = 0x2000;
    CHECK(rejected(&f));
    prepare(&f);
    f.evidence.excluded_count = 0; /* adjacent pages are mapped, not owned */
    f.input.runtime_image_base += EFI_PAGE_SIZE;
    CHECK(rejected(&f));
    f.input.runtime_image_base = f.evidence.image.base;
    f.input.runtime_image_allocated_bytes += EFI_PAGE_SIZE;
    CHECK(rejected(&f));
    prepare(&f);
    ++f.input.runtime_image_size_of_image;
    CHECK(rejected(&f));
    prepare(&f);
    ++f.input.runtime_image_entry_rva;
    CHECK(rejected(&f));
    f.input.runtime_image_entry_rva = f.evidence.entry_rva = 0x2356;
    CHECK(rejected(&f)); /* first padding byte, still inside the allocation */
    f.input.runtime_image_entry_rva = f.evidence.entry_rva = 0;
    f.input.runtime_image_size_of_image = f.evidence.size_of_image = 0;
    CHECK(rejected(&f));
    f.input.runtime_image_size_of_image = f.evidence.size_of_image = 0x3001;
    CHECK(rejected(&f));
    return 0;
}

static int coverage(void)
{
    Fixture f;
    const UINT64 last_bytes[] = { 0x345678fff, 0x234569fff, 0x123456fff };
    for (UINTN i = 0; i < 3; ++i) {
        prepare(&f);
        f.rows[i].Type = EfiBootServicesData;
        CHECK(rejected(&f));
        prepare(&f);
        f.rows[i].Attribute = EFI_MEMORY_RUNTIME;
        CHECK(rejected(&f));
        prepare(&f);
        f.rows[i].PhysicalStart += 0x100000;
        CHECK(rejected(&f));
        prepare(&f);
        f.rows[3].PhysicalStart = last_bytes[i] - 0xfff;
        CHECK(rejected(&f));
        f.rows[3].Type = EfiLoaderData;
        CHECK(rejected(&f));
        prepare(&f);
        f.excluded[1].base = last_bytes[i]; /* one byte, including image padding */
        CHECK(rejected(&f));
    }
    prepare(&f);
    f.rows[1].NumberOfPages = 3; /* no coverage for the last image page */
    CHECK(rejected(&f));
    prepare(&f);
    ++f.evidence.map_version;
    CHECK(rejected(&f));
    prepare(&f);
    --f.evidence.map_bytes;
    CHECK(rejected(&f));
    prepare(&f);
    f.excluded[0] = (HvHandoffRange){ MAX_UINT64, 2 };
    CHECK(rejected(&f));
    f.excluded[0] = (HvHandoffRange){ 0, 0 };
    CHECK(rejected(&f));
    f.evidence.excluded = NULL;
    CHECK(rejected(&f));
    return 0;
}

int main(void)
{
    if (copy_once() || geometry() || metadata() || coverage()) return 1;
    puts("handoff v9: 44-byte fixture, relocation, optional OOB, one-shot ownership and refusal checks passed");
    return 0;
}
