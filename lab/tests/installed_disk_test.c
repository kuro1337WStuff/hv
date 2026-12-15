/** @file Exercise the offline sector view without a VM, driver or private image. */
#include <stdio.h>
#include "../installed_disk.h"

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)

static InstalledDisk disk;
static InstalledDiskMap map;
static uint8_t image[DiskPrefix + 2 * DiskBlock];
static uint8_t arena[2 * DiskPage];

int main(void)
{
    uint8_t digest[32] = {11}, buf[3 * DiskPage], before[sizeof buf];
    const uint64_t edge = DiskBlock / DiskSector - 1;
    const uint64_t end = DiskSectors - 1;
    uint8_t *low = image + DiskPrefix + DiskBlock;
    uint8_t *high = image + DiskPrefix;
    memset(image, 0xf3, DiskSector);
    memset(low, 0x53, DiskPage);
    memset(low + DiskBlock - DiskPage, 0x81, DiskPage);
    memset(high + DiskBlock - DiskPage, 0x2e, DiskPage);
    memcpy(map.image_sha256, digest, 32);
    map.block[0] = 2;
    map.block[DiskBlocks - 1] = 1;
    memset(arena, 0x6a, sizeof arena);
    CHECK(disk_open(&disk, &map, image, sizeof image, digest, arena, sizeof arena) == DiskOk);
    CHECK(disk_read(&disk, 0, buf, DiskPage) == DiskOk && !memcmp(buf, low, DiskPage));
    CHECK(disk_read(&disk, end, buf, DiskSector) == DiskOk);
    CHECK(!memcmp(buf, high + DiskBlock - DiskSector, DiskSector));
    memset(before, 0, sizeof before);
    memset(before, 0x81, DiskSector);
    CHECK(disk_read(&disk, edge, buf, 2 * DiskSector) == DiskOk);
    CHECK(!memcmp(buf, before, 2 * DiskSector));

    /* A single sector on each side of a block boundary consumes two pages.
       Retain the other seven sectors in each page, including the hole. */
    memset(buf, 0x19, sizeof buf);
    CHECK(disk_write(&disk, edge, buf, 2 * DiskSector) == DiskOk && disk.used == 2);
    memset(before, 0x81, DiskPage);
    memset(before + DiskPage - DiskSector, 0x19, DiskSector * 2);
    CHECK(disk_read(&disk, edge - 7, buf, 2 * DiskPage) == DiskOk);
    CHECK(!memcmp(buf, before, 2 * DiskPage));
    CHECK(low[DiskBlock - DiskSector] == 0x81);

    /* Refuse a clean last page before touching the two dirty pages. A full
       overlay still permits overwriting any already-private sector. */
    memset(buf, 0x72, sizeof buf);
    CHECK(disk_write(&disk, edge - 7, buf, sizeof buf) == DiskFull);
    CHECK(disk_read(&disk, edge - 7, buf, sizeof buf) == DiskOk);
    CHECK(!memcmp(buf, before, sizeof buf));
    memset(buf, 0xb7, 2 * DiskSector);
    CHECK(disk_write(&disk, edge, buf, 2 * DiskSector) == DiskOk && disk.used == 2);
    CHECK(disk_read(&disk, edge, before, 2 * DiskSector) == DiskOk);
    CHECK(!memcmp(buf, before, 2 * DiskSector));

    disk_reset(&disk);
    memset(before, 0, sizeof before);
    memset(before, 0x81, DiskSector);
    CHECK(disk_read(&disk, edge, buf, 2 * DiskSector) == DiskOk);
    CHECK(!memcmp(buf, before, 2 * DiskSector));
    memset(buf, 0xd6, sizeof buf);
    CHECK(disk_write(&disk, end, buf, DiskSector) == DiskOk);
    CHECK(disk_write(&disk, 7, buf, 2 * DiskSector) == DiskFull && disk.used == 1);
    CHECK(disk_read(&disk, 0, before, DiskPage) == DiskOk && !memcmp(before, low, DiskPage));
    CHECK(disk_write(&disk, 0, buf, DiskPage) == DiskOk && disk.used == 2);
    CHECK(disk_read(&disk, 0, before, DiskPage) == DiskOk && !memcmp(before, buf, DiskPage));
    CHECK(disk_read(&disk, end - 7, before, DiskPage) == DiskOk);
    CHECK(!memcmp(before, high + DiskBlock - DiskPage, DiskPage - DiskSector));
    CHECK(!memcmp(before + DiskPage - DiskSector, buf, DiskSector));
    CHECK(low[0] == 0x53 && high[DiskBlock - 1] == 0x2e);

    memset(buf, 0x46, sizeof buf);
    memcpy(before, buf, sizeof buf);
    CHECK(disk_read(&disk, end, buf, 2 * DiskSector) == DiskInvalid);
    CHECK(disk_read(&disk, UINT64_MAX, buf, DiskSector) == DiskInvalid);
    CHECK(disk_read(&disk, 0, buf, 511) == DiskInvalid && !memcmp(buf, before, sizeof buf));
    CHECK(disk_write(&disk, end, buf, 2 * DiskSector) == DiskInvalid);
    CHECK(disk_write(&disk, 0, buf, SIZE_MAX - 511) == DiskInvalid);
    CHECK(disk_write(&disk, 0, buf, 513) == DiskInvalid);
    CHECK(disk_write(&disk, 0, buf, 0) == DiskInvalid);
    CHECK(disk_read(&disk, end, buf, DiskSector) == DiskOk && buf[0] == 0xd6);

    InstalledDiskMap bad = map;
    bad.block[0] = 1;
    CHECK(disk_open(&disk, &bad, image, sizeof image, digest, arena, sizeof arena) == DiskInvalid);
    bad.block[0] = 3;
    CHECK(disk_open(&disk, &bad, image, sizeof image, digest, arena, sizeof arena) == DiskInvalid);
    bad.block[0] = 0;
    CHECK(disk_open(&disk, &bad, image, sizeof image, digest, arena, sizeof arena) == DiskInvalid);
    digest[0] ^= 1;
    CHECK(disk_open(&disk, &map, image, sizeof image, digest, arena, sizeof arena) == DiskInvalid);
    digest[0] ^= 1;
    CHECK(disk_open(&disk, &map, image, sizeof image - 1, digest, arena, sizeof arena) == DiskInvalid);
    CHECK(disk_open(&disk, &map, image, sizeof image, digest, arena, sizeof arena - 1) == DiskInvalid);
    CHECK(disk_open(&disk, &map, image, sizeof image, digest, high, DiskPage) == DiskInvalid);
    CHECK(disk_open(&disk, &map, image, sizeof image, digest, (uint8_t *)disk.slot, DiskPage) == DiskInvalid);
    CHECK(disk_open(&disk, &map, image, sizeof image, digest, (uint8_t *)&map, DiskPage) == DiskInvalid);
    CHECK(disk_read(&disk, 0, buf, DiskSector) == DiskOk && buf[0] == 0xd6);
    puts("PASS: original data, holes, high LBA, atomic capacity, reset and invalid input controls");
    return 0;
}
