/** @file
 * Cold single-BSP Q35 low DRAM for the non-SMM stock OvmfPkgX64 profile.
 * Models the ordinary DRAM aperture, CMOS size fields and cold-boot shutdown
 * status byte. It does not provide an RTC, PCI decoder, fw_cfg or NPT.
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
#define Q35_LOW_DRAM_ALIGNMENT UINT64_C(0x200000)
#define Q35_PC_HOLE_START  UINT64_C(0xa0000)
#define Q35_PC_HOLE_END    UINT64_C(0x100000)

/** Cold single-BSP board state. The CMOS selector belongs to this guest,
 * never to the host RTC. A zero-initialized descriptor is closed. */
typedef struct {
    uint64_t backing_pa;
    uint8_t cmos_address;
    uint8_t shutdown_status;
    uint8_t cmos[128];         /* guest-private battery-backed register file */
    uint8_t cmos_written[128]; /* 1 when the guest wrote that register */
} Q35LowRam;

/** Bind a previously acquired, zeroed, contiguous, guest-private 2 GiB DRAM
 * extent aligned to the 2 MiB NPT leaf size. The L1 owner must derive its
 * complete extent from its own allocation receipt (possibly an aligned
 * subspan), not a CMOS size, a guest address, or a surrounding firmware map
 * descriptor. It retains the full allocation for the lifetime of this
 * descriptor. No host memory is accessed here. Invalid input closes the
 * descriptor; the device cannot then publish a size or a PA.
 */
static inline int q35_low_ram_bind(Q35LowRam *ram, uint64_t first_pa, uint64_t bytes)
{
    ram->backing_pa = 0;
    ram->cmos_address = 0;
    ram->shutdown_status = 0; /* cold boot; no saved CMOS or S3 state */
    { volatile uint8_t *c=ram->cmos, *w=ram->cmos_written;
      for (unsigned i=0;i<128;++i) { c[i]=0; w[i]=0; } }
    if (bytes != Q35_LOW_DRAM_BYTES || !first_pa ||
        (first_pa & (Q35_LOW_DRAM_ALIGNMENT - 1)) ||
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

/** Guest-private PC CMOS register file on ports 0x70/0x71. Reading 0x70
 * returns the selected index; writing 0x71 stores the selected register
 * except the read-only DRAM size fields 0x34/0x35. Register 0x0f is the
 * local shutdown status used by PlatformPei. No host RTC or host memory is
 * used; the default registers describe a cold 24-hour BCD RTC. */
static inline int q35_cmos_default48(uint8_t reg, uint8_t *value)
{
    /* Cold RTC/firmware defaults: 24-hour BCD, UIP clear, battery good. */
    switch (reg) {
    case 0x06: *value = 0x01; return 1; /* day of week */
    case 0x07: *value = 0x01; return 1; /* day of month */
    case 0x08: *value = 0x01; return 1; /* month */
    case 0x0a: *value = 0x26; return 1; /* status A */
    case 0x0b: *value = 0x02; return 1; /* status B */
    case 0x0c: *value = 0x00; return 1; /* status C */
    case 0x0d: *value = 0x80; return 1; /* status D */
    case 0x32: *value = 0x20; return 1; /* century */
    default:   *value = 0x00; return 1;
    }
}
static inline int q35_cmos_out8(Q35LowRam *ram, uint16_t port, uint8_t value)
{
    if (!ram->backing_pa) return 0;
    if (port == 0x70) { ram->cmos_address = value; return 1; }
    if (port != 0x71) return 0;
    uint8_t index = ram->cmos_address & 0x7f;
    if (index == 0x34 || index == 0x35) return 0; /* DRAM size fields read-only */
    if (index == 0x0f) { ram->shutdown_status = value; return 1; }
    ram->cmos[index] = value;
    ram->cmos_written[index] = 1;
    return 1;
}

/** Handle one CMOS data byte input for the currently selected register.
 * Shutdown status is initially zero and local to each cold binding. Size
 * bytes are read-only. Refusal leaves *value unchanged. */
static inline int q35_cmos_in8(const Q35LowRam *ram, uint16_t port, uint8_t *value)
{
    if (!ram->backing_pa || !value) return 0;
    if (port == 0x70) { *value = ram->cmos_address; return 1; }
    if (port != 0x71) return 0;
    uint8_t index = ram->cmos_address & 0x7f;
    if (index == 0x0d) { *value = 0x80; return 1; } /* VRT: valid RAM/time */
    if (index == 0x0f) { *value = ram->shutdown_status; return 1; }
    if (index == 0x34 || index == 0x35 || index >= 0x5b && index <= 0x5d)
        return q35_low_ram_cmos(ram, index, value);
    if (ram->cmos_written[index]) { *value = ram->cmos[index]; return 1; }
    return q35_cmos_default48(index, value);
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
