/** @file
 * Cold single-BSP Q35 low DRAM for the non-SMM stock OvmfPkgX64 profile.
 * Implements only the memory-size CMOS fields and ordinary DRAM aperture, not
 * an RTC, PCI decoder, fw_cfg transport, or second-level page table.
 *
 * OVMF edk2 556dcfb4, OvmfPkg/Library/PlatformInitLib/MemDetect.c:
 * PlatformGetSystemMemorySizeBelow4gb, PlatformGetSystemMemorySizeAbove4gb,
 * QemuInitializeRamBelow1gb and PlatformQemuInitializeRam. This profile uses
 * the documented CMOS fallback: no etc/e820 file and no RAM above 4 GiB.
 */
#ifndef HV_Q35_LOW_RAM_H
#define HV_Q35_LOW_RAM_H

#include <stdint.h>

#define Q35_LOW_DRAM_BYTES UINT64_C(0x80000000)
#define Q35_PC_HOLE_START  UINT64_C(0xa0000)
#define Q35_PC_HOLE_END    UINT64_C(0x100000)

/** L1-side view only. A zero-initialized descriptor is closed. */
typedef struct { uint64_t backing_pa; } Q35LowRam;

/** Bind a previously acquired, zeroed, contiguous, guest-private 2 GiB DRAM
 * extent. The L1 owner must derive its complete extent from its own allocation
 * receipt (possibly an aligned subspan), not a CMOS size, a guest address,
 * or a surrounding firmware map descriptor. It retains the full allocation
 * for the lifetime of this descriptor. No host memory is accessed here. Invalid
 * input closes the descriptor; the device cannot then publish a size or a PA.
 */
static inline int q35_low_ram_bind(Q35LowRam *ram, uint64_t first_pa, uint64_t bytes)
{
    ram->backing_pa = 0;
    if (bytes != Q35_LOW_DRAM_BYTES || !first_pa || (first_pa & 4095u) ||
        first_pa > UINT64_MAX - (bytes - 1)) return 0;
    ram->backing_pa = first_pa;
    return 1;
}

/** Read one already-selected PC CMOS memory-size register. On refusal the
 * caller's byte is unchanged: other registers belong to other devices. The
 * 16-bit value in 0x34/0x35 counts 64 KiB units above 16 MiB (little endian);
 * 0x5b..0x5d count 64 KiB units above 4 GiB. No RTC or time is synthesized.
 */
static inline int q35_low_ram_cmos(const Q35LowRam *ram, uint8_t reg, uint8_t *value)
{
    const unsigned units = (unsigned)((Q35_LOW_DRAM_BYTES - 0x1000000u) >> 16);
    if (!ram->backing_pa) return 0;
    switch (reg) {
    case 0x34: *value = (uint8_t)units; return 1;
    case 0x35: *value = (uint8_t)(units >> 8); return 1;
    case 0x5b: case 0x5c: case 0x5d: *value = 0; return 1;
    default: return 0;
    }
}

/** Resolve a nonempty GPA byte span within ordinary low DRAM into its private
 * L1-physical backing. Never return the legacy VGA/ROM aperture as DRAM even
 * though a full 2 GiB was reserved. Flash, MMIO, cross-hole and out-of-bounds
 * reads/writes require separate handling. Refusal leaves *pa unchanged. This
 * predicate grants neither execution nor a device permission to DMA.
 */
static inline int q35_low_ram_span(const Q35LowRam *ram, uint64_t gpa,
                                   uint64_t bytes, uint64_t *pa)
{
    if (!ram->backing_pa || !bytes || gpa >= Q35_LOW_DRAM_BYTES ||
        bytes > Q35_LOW_DRAM_BYTES - gpa ||
        (gpa < Q35_PC_HOLE_END && (gpa >= Q35_PC_HOLE_START ||
                                   bytes > Q35_PC_HOLE_START - gpa))) return 0;
    *pa = ram->backing_pa + gpa;
    return 1;
}
#endif
