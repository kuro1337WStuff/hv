/* Host-only metadata checks: scripted AllocatePages receipts and synthetic
 * descriptors. No 2 GiB backing, firmware calls, zeroing or guest execution. */
#include "../../firmware/stock_dram.h"

#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
enum { ControlPages = 8 };
#define CONTROL UINT64_C(0x400000)
#define DRAM (CONTROL + ControlPages * EFI_PAGE_SIZE)
static unsigned calls, fail_call;
static EFI_PHYSICAL_ADDRESS receipts[2];

static EFI_STATUS EFIAPI scripted_allocate(EFI_ALLOCATE_TYPE how, EFI_MEMORY_TYPE type,
                                           UINTN pages, EFI_PHYSICAL_ADDRESS *out)
{
    unsigned n = calls++;
    if (n >= 2 || how != AllocateAnyPages || type != EfiLoaderData ||
        pages != (n ? 524799u : ControlPages)) return EFI_INVALID_PARAMETER;
    *out = receipts[n]; /* Even a plausible address cannot redeem a failed call. */
    return calls == fail_call ? EFI_OUT_OF_RESOURCES : EFI_SUCCESS;
}

static int reserve_case(UINTN pages, EFI_PHYSICAL_ADDRESS c, EFI_PHYSICAL_ADDRESS d,
                        unsigned failure, unsigned expected_calls, BOOLEAN success)
{
    EFI_PHYSICAL_ADDRESS control = 1, dram = 2;
    receipts[0] = c;
    receipts[1] = d;
    calls = 0;
    fail_call = failure;
    return stock_reserve(scripted_allocate, pages, &control, &dram) == success &&
           calls == expected_calls && control == (success ? c : 1) && dram == (success ? d : 2);
}

int main(void)
{
    CHECK(reserve_case(ControlPages, CONTROL, DRAM, 0, 2, TRUE)); /* touching, not overlapping */
    CHECK(reserve_case(ControlPages, DRAM + STOCK_DRAM_RECEIPT_BYTES, DRAM, 0, 2, TRUE));
    CHECK(reserve_case(ControlPages, DRAM + Q35_LOW_DRAM_BYTES, DRAM, 0, 2, FALSE)); /* padding still owned */
    CHECK(stock_guest_base(0x400000) == 0x400000);
    CHECK(stock_guest_base(0x401000) == 0x600000); /* consumes all 511 leading padding pages */
    CHECK(stock_guest_base(0x5ff000) == 0x600000);
    CHECK(stock_guest_base(0) == 0 && stock_guest_base(DRAM+1) == 0);
    CHECK(reserve_case(ControlPages, CONTROL, DRAM, 1, 1, FALSE));
    CHECK(reserve_case(ControlPages, CONTROL, DRAM, 2, 2, FALSE));
    CHECK(reserve_case(0, CONTROL, DRAM, 0, 0, FALSE));
    CHECK(reserve_case(MAX_UINTN, CONTROL, DRAM, 0, 0, FALSE));
    CHECK(reserve_case(ControlPages, 0, DRAM, 0, 1, FALSE));
    CHECK(reserve_case(ControlPages, CONTROL + 1, DRAM, 0, 1, FALSE));
    CHECK(reserve_case(ControlPages, CONTROL, 0, 0, 2, FALSE));
    CHECK(reserve_case(ControlPages, CONTROL, DRAM + 1, 0, 2, FALSE));
    CHECK(reserve_case(ControlPages, CONTROL, MAX_UINT64 - EFI_PAGE_SIZE + 1, 0, 2, FALSE));
    CHECK(reserve_case(ControlPages, CONTROL, STOCK_IDENTITY_LIMIT - STOCK_DRAM_RECEIPT_BYTES, 0, 2, TRUE));
    CHECK(reserve_case(ControlPages, CONTROL, STOCK_IDENTITY_LIMIT - STOCK_DRAM_RECEIPT_BYTES + EFI_PAGE_SIZE, 0, 2, FALSE));
    CHECK(stock_guest_base(STOCK_IDENTITY_LIMIT - STOCK_DRAM_RECEIPT_BYTES) + Q35_LOW_DRAM_BYTES == STOCK_IDENTITY_LIMIT);
    CHECK(reserve_case(ControlPages, STOCK_IDENTITY_LIMIT, DRAM, 0, 1, FALSE));
    CHECK(reserve_case(ControlPages, CONTROL, DRAM - EFI_PAGE_SIZE, 0, 2, FALSE));

    EFI_MEMORY_DESCRIPTOR map[2] = {0};
    const UINTN stride = sizeof(map[0]);
#define COVER(rows, c, d) stock_reservations_covered((const UINT8 *)map, (rows) * stride, stride, \
                                                     EFI_MEMORY_DESCRIPTOR_VERSION, c, ControlPages, d)
    map[0].PhysicalStart = DRAM;
    map[0].NumberOfPages = STOCK_DRAM_PAGES;
    map[0].Type = EfiLoaderData;
    map[1].PhysicalStart = CONTROL;
    map[1].NumberOfPages = ControlPages;
    map[1].Type = EfiLoaderData;
    CHECK(COVER(2, CONTROL, DRAM));
    CHECK(!COVER(1, CONTROL, DRAM)); /* no control descriptor */
    --map[0].NumberOfPages;
    CHECK(!COVER(2, CONTROL, DRAM)); /* final DRAM page missing */
    ++map[0].NumberOfPages;
    map[0].Attribute = EFI_MEMORY_RUNTIME;
    CHECK(!COVER(2, CONTROL, DRAM));
    map[0].Attribute = 0;
    map[1].Type = EfiConventionalMemory;
    CHECK(!COVER(2, CONTROL, DRAM));

    map[0].PhysicalStart = CONTROL - EFI_PAGE_SIZE;
    map[0].NumberOfPages = 1 + ControlPages + STOCK_DRAM_PAGES + 1;
    CHECK(COVER(1, CONTROL, DRAM)); /* one larger coalesced loader descriptor */
    CHECK(!COVER(1, CONTROL, DRAM - EFI_PAGE_SIZE)); /* both covered, receipts overlap */
    CHECK(!COVER(2, CONTROL, DRAM)); /* conflicting second description */
    ++map[0].PhysicalStart;
    CHECK(!COVER(1, CONTROL, DRAM)); /* malformed descriptor */
    return 0;
}
