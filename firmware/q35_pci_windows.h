/** @file Guest-private Q35 MCH / ICH9 LPC registers for the stock lab board.
 * Intel datasheets 316966 (D0:F0 PCIEXBAR) and 316972 (D31:F0 RCBA,
 * PMBASE, ACPI_CNTL and RCRB GCS); edk2 556dcfb4 Q35MchIch9.h and
 * PlatformInitLib/Platform.c select the apertures. Cold values follow
 * QEMU v9.2.0 mch_reset and ich9_cc_reset, not physical host registers.
 */
#ifndef HV_Q35_PCI_WINDOWS_H
#define HV_Q35_PCI_WINDOWS_H
#include <stdint.h>

#define Q35_ECAM_BASE UINT32_C(0xe0000000)
#define Q35_ECAM_BYTES UINT32_C(0x10000000)
#define Q35_RCRB_BASE UINT32_C(0xfed1c000)
#define Q35_RCRB_BYTES UINT32_C(0x4000)

/** One stopped BSP's config file; no shadow copy is kept by either bus view. */
typedef struct {
    uint32_t pciexbar_low;
    uint32_t rcba;
    uint16_t pm_base;
    uint8_t acpi_enable;
} Q35PciConfig;

/** QEMU v9.2.0 MCH_HOST_BRIDGE_PCIEXBAR_DEFAULT: base set, decode off. */
#define Q35_PCI_COLD { .pciexbar_low=UINT32_C(0xb0000000) }

/** Read/program one low BAR dword. Admit only the selected base with or
 * without enable, or an all-zero disable. Do not silently mask a remap,
 * alternate size or reserved bit into a supported window. */
static inline int q35_fixed_bar(uint32_t *bar, uint32_t base, int input, uint32_t *value)
{
    if (input) *value = *bar;
    else {
        if (*value && *value != base && *value != (base | 1u)) return 0;
        *bar = *value;
    }
    return 1;
}

/** Execute one config transaction; only exact BDF/register/width matches.
 * @param pci Guest register file, owned by the caller's stopped BSP.
 * @param offset Segment-zero ECAM byte offset (BDF in [27:12]).
 * @param bytes Operand width, in octets.
 * @param input Nonzero reads; zero writes the low operand bits of @p value.
 * @param value Bus operand; replaced with a zero-extended result on read.
 * @param clock_bound Whether this board has a time source for PM decode.
 * @return One on success; zero preserves the register file and operand.
 */
static inline int q35_pci_register(Q35PciConfig *pci, uint32_t offset, unsigned bytes,
                                   int input, uint32_t *value, int clock_bound)
{
    switch (offset) {
    case 0x000002: /* 00:00.0 DID */
        if (!input || bytes != 2) return 0;
        *value = 0x29c0;
        return 1;
    case 0x000060: /* 00:00.0 PCIEXBAR: length 00 = 256 MiB */
        return bytes == 4 && q35_fixed_bar(&pci->pciexbar_low,Q35_ECAM_BASE,input,value);
    case 0x000064: /* HIGH: only the below-4-GiB window is implemented. */
        if (bytes != 4) return 0;
        if (input) *value = 0;
        else if ((pci->pciexbar_low & 1u) || *value) return 0;
        return 1;
    case 0x0f8040: /* 00:1f.0 PMBASE: [15:7], bit 0 reads one */
        if (bytes != 4) return 0;
        if (input) *value = pci->pm_base | 1u;
        else {
            uint16_t base = (uint16_t)(*value & 0xff80u);
            if ((base && base != 0x600) || (!base && pci->acpi_enable)) return 0;
            pci->pm_base = base;
        }
        return 1;
    case 0x0f8044: /* 00:1f.0 ACPI_CNTL: fixed SCI selection */
        if (bytes != 1) return 0;
        if (input) *value = pci->acpi_enable;
        else {
            uint8_t data = (uint8_t)*value;
            if ((data & 0x7f) || (data && (!pci->pm_base || !clock_bound))) return 0;
            pci->acpi_enable = data;
        }
        return 1;
    case 0x0f80f0: /* 00:1f.0 RCBA: base [31:14], enable [0] */
        return bytes == 4 && q35_fixed_bar(&pci->rcba,Q35_RCRB_BASE,input,value);
    default:
        return 0;
    }
}

/** Decode one data transaction in an enabled guest-only window. The full
 * GPA is checked before narrowing to an ECAM offset. Only the GCS reset
 * DWORD (+3410, NO_REBOOT set) is exposed in RCRB. No watchdog/strap
 * changes or routing writes are implemented. No GPA is a host pointer.
 * @return One on completion; zero leaves both board and operand unchanged.
 */
static inline int q35_pci_window_mmio(Q35PciConfig *pci, uint64_t gpa, unsigned bytes,
                                      int input, uint32_t *value, int clock_bound)
{
    if ((pci->pciexbar_low & 1u) && gpa >= Q35_ECAM_BASE && gpa-Q35_ECAM_BASE < Q35_ECAM_BYTES)
        return q35_pci_register(pci,(uint32_t)(gpa-Q35_ECAM_BASE),bytes,input,value,clock_bound);
    if ((pci->rcba & 1u) && gpa == Q35_RCRB_BASE+UINT64_C(0x3410) && bytes == 4 && input) {
        *value = 0x20;
        return 1;
    }
    return 0;
}
#endif
