/* Host-only synthetic UEFI map. The allocation receipt is independent of the rows. */
#include "../../firmware/loader_reservation.h"
#include <stdio.h>
#include <string.h>

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)

typedef struct {
    EFI_MEMORY_DESCRIPTOR descriptor;
    UINT64 extension;
} MapRow;

static int check_map(const EFI_MEMORY_DESCRIPTOR *first, const EFI_MEMORY_DESCRIPTOR *second,
                     UINTN stride, UINT32 version, BOOLEAN expected)
{
    _Alignas(8) MapRow map[] = { { *first, 0xa5a5a5a5a5a5a5a5ULL }, { *second, 0x5a5a5a5a5a5a5a5aULL } };
    UINT8 before[sizeof(map)];
    memcpy(before, map, sizeof(map));
    /* Three pages at 0x400000, including 0x402000 but not 0x403000. */
    BOOLEAN covered = loader_reservation_covered((const UINT8 *)map, sizeof(map), stride, version, 0x400000, 3);
    return memcmp(before, map, sizeof(map)) == 0 && covered == expected;
}

int main(void)
{
    const UINTN stride = sizeof(MapRow);
    const UINT32 version = EFI_MEMORY_DESCRIPTOR_VERSION;
    EFI_MEMORY_DESCRIPTOR loader = { .Type = EfiLoaderData, .PhysicalStart = 0x400000, .NumberOfPages = 3 };
    const EFI_MEMORY_DESCRIPTOR adjacent = { .Type = EfiConventionalMemory, .PhysicalStart = 0x403000, .NumberOfPages = 1 };
    EFI_MEMORY_DESCRIPTOR last = { .Type = EfiConventionalMemory, .PhysicalStart = 0x402000, .NumberOfPages = 1 };

    CHECK(check_map(&loader, &adjacent, stride, version, TRUE));
    CHECK(check_map(&adjacent, &loader, stride, version, TRUE));
    CHECK(check_map(&loader, &last, stride, version, FALSE));
    CHECK(check_map(&last, &loader, stride, version, FALSE));
    CHECK(check_map(&loader, &adjacent, stride - 1, version, FALSE));
    CHECK(check_map(&loader, &adjacent, stride, version + 1, FALSE));

    loader.Attribute = EFI_MEMORY_RUNTIME;
    CHECK(check_map(&loader, &adjacent, stride, version, FALSE));
    loader.Attribute = 0;
    loader.NumberOfPages = 2;
    CHECK(check_map(&loader, &adjacent, stride, version, FALSE)); /* final page outside both rows */
    last.Type = EfiLoaderData;
    CHECK(check_map(&loader, &last, stride, version, FALSE)); /* contiguous but split */

    puts("loader reservation: 2 accepted, 7 refused; all map bytes unchanged");
    return 0;
}
