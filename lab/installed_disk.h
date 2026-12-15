/** @file
 * Host control for one read-only, indexed VHDX and a disposable RAM overlay.
 * No device, firmware service, filesystem, host write or persistent flush.
 * All addresses below are pointers in the caller's private address space.
 */
#ifndef HV_INSTALLED_DISK_H
#define HV_INSTALLED_DISK_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    DiskSector = 512, DiskPage = 4096, DiskBlock = 32 * 1024 * 1024,
    DiskPrefix = 4 * 1024 * 1024, DiskBlocks = 1536,
    DiskPagesPerBlock = DiskBlock / DiskPage,
    DiskSectors = DiskBlocks * (DiskBlock / DiskSector),
    DiskOverlayLimit = 1024 * 1024 * 1024
};

/** Exact little-endian stage_installed_disk.py output. Zero denotes a hole;
 * other entries number 32 MiB blocks from one, excluding VHDX metadata. */
typedef struct {
    uint8_t image_sha256[32];
    uint32_t block[DiskBlocks];
} InstalledDiskMap;

_Static_assert(sizeof(InstalledDiskMap) == 6176, "disk map wire size");
_Static_assert(sizeof(size_t) >= 8, "requires a 64-bit host");

/** One exclusive, non-concurrent view. Allocate outside the stack: its slot
 * array occupies 48 MiB. No slot is reachable until its page is initialized. */
typedef struct {
    const uint8_t *payload;
    const InstalledDiskMap *map;
    uint8_t *overlay;
    uint32_t capacity, used;
    uint32_t slot[DiskBlocks * DiskPagesPerBlock];
} InstalledDisk;

typedef enum { DiskOk, DiskInvalid, DiskFull } DiskResult;

/** Start a fresh view or discard all writes. Does not scrub the arena;
 * the owner must clear private storage before passing it to another owner. */
static inline void disk_reset(InstalledDisk *disk)
{
    memset(disk->slot, 0, sizeof disk->slot);
    disk->used = 0;
}

/** Compare two nonempty, valid host buffers without adding lengths to addresses. */
static inline int disk_overlap(const void *a, size_t an, const void *b, size_t bn)
{
    const uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return x < y ? y - x < an : x - y < bn;
}

/** Bind independently verified immutable inputs to a new private arena.
 * The caller checks the map's digest and passes the actual whole-image digest.
 * All buffers must be disjoint and live until the view is retired. Sizes are
 * bytes. No prior view or storage is changed on refusal. Little-endian x64.
 */
static inline DiskResult disk_open(InstalledDisk *disk, const InstalledDiskMap *map,
    const uint8_t *image, size_t image_bytes, const uint8_t image_sha256[32],
    uint8_t *overlay, size_t overlay_bytes)
{
    if (!disk || !map || !image || !image_sha256 || !overlay || !overlay_bytes ||
        overlay_bytes > DiskOverlayLimit || overlay_bytes % DiskPage ||
        image_bytes <= DiskPrefix || (image_bytes - DiskPrefix) % DiskBlock ||
        memcmp(map->image_sha256, image_sha256, 32))
        return DiskInvalid;
    const size_t present = (image_bytes - DiskPrefix) / DiskBlock;
    if (present > DiskBlocks ||
        disk_overlap(disk, sizeof *disk, overlay, overlay_bytes) ||
        disk_overlap(disk, sizeof *disk, image, image_bytes) ||
        disk_overlap(disk, sizeof *disk, map, sizeof *map) ||
        disk_overlap(overlay, overlay_bytes, image, image_bytes) ||
        disk_overlap(overlay, overlay_bytes, map, sizeof *map))
        return DiskInvalid;
    uint8_t seen[DiskBlocks] = {0};
    size_t count = 0;
    for (size_t i = 0; i < DiskBlocks; ++i) {
        const uint32_t block = map->block[i];
        if (!block)
            continue;
        if (block > present || seen[block - 1])
            return DiskInvalid;
        seen[block - 1] = 1;
        ++count;
    }
    if (count != present)
        return DiskInvalid;
    disk->payload = image + DiskPrefix;
    disk->map = map;
    disk->overlay = overlay;
    disk->capacity = (uint32_t)(overlay_bytes / DiskPage);
    disk_reset(disk);
    return DiskOk;
}

/** Access the original logical page only. An absent block reads as zeros. */
static inline void disk_base_read(const InstalledDisk *disk, size_t page,
    size_t within, uint8_t *out, size_t bytes)
{
    const uint32_t block = disk->map->block[page / DiskPagesPerBlock];
    if (block) {
        const size_t offset = (size_t)(block - 1) * DiskBlock + (page % DiskPagesPerBlock) * DiskPage;
        memcpy(out, disk->payload + offset + within, bytes);
    } else {
        memset(out, 0, bytes);
    }
}

/** Check an entire nonempty transfer before any pointer arithmetic. LBA and
 * byte-count units follow UEFI 2.11 §13.9. Nonempty is a host control policy. */
static inline int disk_range(uint64_t lba, size_t bytes)
{
    return bytes && !(bytes % DiskSector) && lba < DiskSectors && bytes / DiskSector <= DiskSectors - lba;
}

/** Read whole logical sectors into disjoint caller storage. Invalid requests
 * leave the destination untouched. No alignment beyond byte access is needed. */
static inline DiskResult disk_read(const InstalledDisk *disk, uint64_t lba, uint8_t *out, size_t bytes)
{
    if (!out || !disk_range(lba, bytes))
        return DiskInvalid;
    size_t pos = lba * DiskSector;
    while (bytes) {
        const size_t page = pos / DiskPage, within = pos % DiskPage;
        const size_t n = bytes < DiskPage - within ? bytes : DiskPage - within;
        const uint32_t slot = disk->slot[page];
        if (slot)
            memcpy(out, disk->overlay + (size_t)(slot - 1) * DiskPage + within, n);
        else
            disk_base_read(disk, page, within, out, n);
        out += n;
        pos += n;
        bytes -= n;
    }
    return DiskOk;
}

/** Write whole logical sectors from disjoint caller storage. Reserve enough
 * pages for the entire request before touching even an already dirty page.
 * Invalid or full means no change. Success is visible only within this view. */
static inline DiskResult disk_write(InstalledDisk *disk, uint64_t lba, const uint8_t *in, size_t bytes)
{
    if (!in || !disk_range(lba, bytes))
        return DiskInvalid;
    size_t pos = lba * DiskSector;
    const size_t first = pos / DiskPage, last = (pos + bytes - 1) / DiskPage;
    size_t left = disk->capacity - disk->used;
    if (last - first + 1 > left) {
        for (size_t p = first; p <= last; ++p) {
            if (!disk->slot[p]) {
                if (!left)
                    return DiskFull;
                --left;
            }
        }
    }
    while (bytes) {
        const size_t page = pos / DiskPage, within = pos % DiskPage;
        const size_t n = bytes < DiskPage - within ? bytes : DiskPage - within;
        const uint32_t slot = disk->slot[page];
        uint8_t *dst = disk->overlay + (size_t)(slot ? slot - 1 : disk->used) * DiskPage;
        if (!slot && n != DiskPage)
            disk_base_read(disk, page, 0, dst, DiskPage);
        memcpy(dst + within, in, n);
        if (!slot)
            disk->slot[page] = ++disk->used;
        in += n;
        pos += n;
        bytes -= n;
    }
    return DiskOk;
}

#endif
