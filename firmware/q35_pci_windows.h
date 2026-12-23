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
    uint8_t rtc_conf; /* RC, RCRB +3400h: Q35RtcUpperOn and the two locks */
    uint16_t pm_base;
    uint8_t acpi_enable;
    uint16_t host_cmd;
    uint16_t lpc_cmd;
    uint32_t ahci_bar;
    uint16_t ahci_cmd;
    uint8_t ahci_irq_line;
} Q35PciConfig;

/** RC, the RTC configuration register (ICH9 data sheet 316972-004, physical
 * p. 383). A lock covers bytes 38h to 3Fh of its bank and, once set, stays
 * until reset. */
enum { Q35RtcUpperOn = 0x04, Q35RtcLowerLock = 0x08, Q35RtcUpperLock = 0x10 };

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
/** Byte-level read of one config-space register for the modelled Q35
 * functions (00:00.0 host bridge, 00:1f.0 LPC). Absent BDFs return 0xff so
 * firmware enumeration sees no device. */
static inline int q35_pci_cfg_byte(const Q35PciConfig *pci, uint32_t bdf, unsigned reg, uint8_t *out)
{
    if (!pci || !out || reg >= 0x1000) return 0;
    if (bdf==0x000) {
        switch (reg) {
        case 0x00: *out=0x86; return 1; case 0x01: *out=0x80; return 1;
        case 0x02: *out=0xc0; return 1; case 0x03: *out=0x29; return 1;
        case 0x04: *out=(uint8_t)pci->host_cmd; return 1;
        case 0x05: *out=(uint8_t)(pci->host_cmd>>8); return 1;
        case 0x06: *out=0x10; return 1; case 0x07: *out=0; return 1;
        case 0x08: *out=0x02; return 1; /* revision */
        case 0x09: case 0x0a: *out=0; return 1;
        case 0x0b: *out=0x06; return 1; /* host bridge class */
        case 0x0c: case 0x0d: case 0x0e: case 0x0f: *out=0; return 1;
        case 0x2c: *out=0x86; return 1; case 0x2d: *out=0x80; return 1;
        case 0x2e: case 0x2f: *out=0; return 1;
        case 0x34: *out=0; return 1;
        case 0x3c: case 0x3d: case 0x3e: case 0x3f: *out=0; return 1;
        default: *out=0; return 1;
        }
    }
    if (bdf==0x0fa) { /* 00:1f.2 AHCI; expose VMware SATA AHCI ID for existing Enum node */
        switch (reg) {
        case 0x00: *out=0xad; return 1; case 0x01: *out=0x15; return 1;
        case 0x02: *out=0xe0; return 1; case 0x03: *out=0x07; return 1;
        case 0x04: *out=(uint8_t)pci->ahci_cmd; return 1;
        case 0x05: *out=(uint8_t)(pci->ahci_cmd>>8); return 1;
        case 0x06: case 0x07: *out=0; return 1;
        case 0x08: *out=0x00; return 1;
        case 0x09: *out=0x01; return 1; /* AHCI prog IF */
        case 0x0a: *out=0x06; return 1; /* SATA subclass */
        case 0x0b: *out=0x01; return 1; /* mass storage class */
        case 0x0c: case 0x0d: case 0x0e: case 0x0f: *out=0; return 1;
        case 0x24: *out=(uint8_t)pci->ahci_bar; return 1;
        case 0x25: *out=(uint8_t)(pci->ahci_bar>>8); return 1;
        case 0x26: *out=(uint8_t)(pci->ahci_bar>>16); return 1;
        case 0x27: *out=(uint8_t)(pci->ahci_bar>>24); return 1;
        case 0x2c: *out=0xad; return 1; case 0x2d: *out=0x15; return 1;
        case 0x2e: *out=0xe0; return 1; case 0x2f: *out=0x07; return 1;
        case 0x34: *out=0; return 1;
        case 0x3c: *out=pci->ahci_irq_line; return 1; case 0x3d: *out=0x01; return 1;
        case 0x3e: case 0x3f: *out=0; return 1;
        default: *out=0; return 1;
        }
    }
    if (bdf==0x0f8) { /* 00:1f.0 LPC */
        switch (reg) {
        case 0x00: *out=0x86; return 1; case 0x01: *out=0x80; return 1;
        case 0x02: *out=0x18; return 1; case 0x03: *out=0x29; return 1;
        case 0x04: *out=(uint8_t)pci->lpc_cmd; return 1;
        case 0x05: *out=(uint8_t)(pci->lpc_cmd>>8); return 1;
        case 0x06: *out=0x10; return 1; case 0x07: *out=0; return 1;
        case 0x08: *out=0x02; return 1;
        case 0x09: *out=0; return 1;
        case 0x0a: *out=0x01; return 1; /* ISA bridge subclass */
        case 0x0b: *out=0x06; return 1;
        case 0x0c: case 0x0d: *out=0; return 1;
        case 0x0e: *out=0x80; return 1; /* multifunction */
        case 0x0f: *out=0; return 1;
        case 0x2c: *out=0x86; return 1; case 0x2d: *out=0x80; return 1;
        case 0x2e: case 0x2f: *out=0; return 1;
        case 0x34: *out=0; return 1;
        case 0x3c: case 0x3d: case 0x3e: case 0x3f: *out=0; return 1;
        default: *out=0; return 1;
        }
    }
    *out=0xff; return 1;
}
static inline int q35_pci_register(Q35PciConfig *pci, uint32_t offset, unsigned bytes,
                                   int input, uint32_t *value, int clock_bound)
{
    if (!pci || !value || (bytes!=1 && bytes!=2 && bytes!=4)) return 0;
    uint32_t bdf=offset>>12, reg=offset&0xfff;
    if (reg & (bytes-1) || reg+bytes>0x1000) return 0;
    if ((bdf==0x000 || bdf==0x0f8 || bdf==0x0fa) && reg<4) {
        if (!input) return 0; /* vendor/device ID registers are read-only */
        uint32_t v=0;
        for (unsigned i=0;i<bytes;++i) { uint8_t b=0; q35_pci_cfg_byte(pci,bdf,reg+i,&b); v|=(uint32_t)b<<(8*i); }
        *value=v; return 1;
    }
    if (bdf==0x000) {
        if (reg==0x004) { /* command/status */
            if (!input) {
                if (bytes==4) { pci->host_cmd=(uint16_t)(*value&0xffff); return 1; }
                if (bytes==2) { pci->host_cmd=(uint16_t)*value; return 1; }
                return 0;
            }
            uint32_t v=(uint32_t)pci->host_cmd | ((uint32_t)0x0010u<<16);
            *value=bytes==4?v:(v&((1u<<(bytes*8))-1u));
            return 1;
        }
        if (reg==0x060) return bytes==4 && q35_fixed_bar(&pci->pciexbar_low,Q35_ECAM_BASE,input,value);
        if (reg==0x064) {
            if (bytes!=4) return 0;
            if (input) *value=0;
            else if ((pci->pciexbar_low&1u)||*value) return 0;
            return 1;
        }
    } else if (bdf==0x0fa) { /* 00:1f.2 AHCI */
        if (reg==0x03c && !input && bytes==1) { pci->ahci_irq_line=(uint8_t)*value; return 1; }
        if (reg==0x004) {
            if (!input) {
                if (bytes==4 || bytes==2) { pci->ahci_cmd=(uint16_t)*value; return 1; }
                return 0;
            }
            uint32_t v=(uint32_t)pci->ahci_cmd;
            *value=bytes==4?v:(v&((1u<<(bytes*8))-1u));
            return 1;
        }
        if (reg>=0x024 && reg<0x028) {
            if (input) {
                uint32_t v=0;
                for (unsigned i=0;i<bytes;++i) { uint8_t b=0; q35_pci_cfg_byte(pci,bdf,reg+i,&b); v|=(uint32_t)b<<(8*i); }
                *value=v; return 1;
            }
            if (bytes==4 && reg==0x024 && *value==0xffffffffu) { pci->ahci_bar=0xfffff000u; return 1; }
            uint32_t cur=pci->ahci_bar, mask=(bytes==4)?0xffffffffu:((1u<<(bytes*8))-1u);
            unsigned sh=(reg-0x024)*8;
            cur=(cur & ~(mask<<sh)) | ((*value & mask)<<sh);
            pci->ahci_bar=cur & 0xfffff000u;
            return 1;
        }
    } else if (bdf==0x0f8) { /* 00:1f.0 LPC */
        if (reg==0x004) {
            if (!input) {
                if (bytes==4 || bytes==2) { pci->lpc_cmd=(uint16_t)*value; return 1; }
                return 0;
            }
            uint32_t v=(uint32_t)pci->lpc_cmd | ((uint32_t)0x0010u<<16);
            *value=bytes==4?v:(v&((1u<<(bytes*8))-1u));
            return 1;
        }
        if (reg==0x040) {
            if (bytes!=4) return 0;
            if (input) *value=pci->pm_base|1u;
            else {
                uint16_t base=(uint16_t)(*value&0xff80u);
                if ((base && base!=0x600) || (!base && pci->acpi_enable)) return 0;
                pci->pm_base=base;
            }
            return 1;
        }
        if (reg==0x044) {
            if (bytes!=1) return 0;
            if (input) *value=pci->acpi_enable;
            else {
                uint8_t data=(uint8_t)*value;
                if ((data&0x7f) || (data && (!pci->pm_base || !clock_bound))) return 0;
                pci->acpi_enable=data;
            }
            return 1;
        }
        if (reg==0x0f0) return bytes==4 && q35_fixed_bar(&pci->rcba,Q35_RCRB_BASE,input,value);
    }
    /* Generic config space: reads are assembled byte-wise from defaults,
     * writes to command/status are accepted above; other writes are ignored
     * for the modelled devices and absent devices. */
    if (input) {
        uint32_t v=0;
        for (unsigned i=0;i<bytes;++i) { uint8_t b=0xff; q35_pci_cfg_byte(pci,bdf,reg+i,&b); v|=(uint32_t)b<<(8*i); }
        *value=v; return 1;
    }
    return 1;
}

/** Decode one data transaction in an enabled guest-only window. The full
 * GPA is checked before narrowing to an ECAM offset. RCRB has two DWORDs, RC
 * (+3400) and the reset value of GCS (+3410, NO_REBOOT set, read only), at
 * the one width it allows (data sheet, physical p. 343). No watchdog/strap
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
    if ((pci->rcba & 1u) && gpa == Q35_RCRB_BASE+UINT64_C(0x3400) && bytes == 4) {
        const uint8_t locks = pci->rtc_conf & (Q35RtcLowerLock | Q35RtcUpperLock);
        if (input) *value = pci->rtc_conf;
        else pci->rtc_conf = (uint8_t)(locks | (*value & (Q35RtcUpperOn | Q35RtcLowerLock | Q35RtcUpperLock)));
        return 1;
    }
    return 0;
}
#endif
