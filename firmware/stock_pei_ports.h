/** @file Discovery ports for the cold, one-BSP stock OvmfPkgX64 board.
 * QEMU fw_cfg, Guest-side Hardware Interface (x86 I/O port variant), and
 * edk2 556dcfb4 OvmfPkg/Library/PlatformInitLib/Platform.c,
 * PlatformMaxCpuCountInitialization. No DMA, hotplug, E820 file or host I/O.
 */
#ifndef HV_STOCK_PEI_PORTS_H
#define HV_STOCK_PEI_PORTS_H

#include "q35_low_ram.h"
#include "pic8259.h"
#include "stock_xapic.h"

/** Per-instance board state. Use STOCK_PEI_COLD with the live NPT owner's
 * descriptor, never a copy. The owner outlives this board; stop
 * the vCPU and reconstruct the board on a new binding. Bind an elapsed-time
 * source (monotonic ns since this board's cold epoch, including guest halt).
 * Neither polling a register nor changing its decode advances time. */
typedef struct {
    Q35LowRam *ram;
    uint64_t (*elapsed_ns)(void *context);
    void *clock_context;
    uint32_t pci_address;
    uint16_t pm_base;
    uint8_t acpi_enable;
    uint16_t item;
    uint8_t offset;
    /** Cold Q35 IMRs are zero (QEMU i8259_common_reset), not the Linux
     * probe fixture's pre-masked initial state. No IRQ sources yet. */
    Pic8259 pic;
    StockXapic apic;
} StockPeiPorts;

/** Cold initializer; no board clock or host interrupt controller is inherited. */
#define STOCK_PEI_COLD(owner) { .ram=(owner), .apic=STOCK_XAPIC_COLD }

/** Decoded MMIO data access only. Bind the same elapsed-time epoch as PM
 * timer reads; the xAPIC aperture must remain unmapped for direct access. */
static inline int stock_pei_mmio(StockPeiPorts *board, uint64_t gpa, unsigned bytes,
                                 int input, uint32_t *value)
{
    if (!board->ram || !board->ram->backing_pa || !board->elapsed_ns) return 0;
    return stock_apic_mmio(&board->apic,board->elapsed_ns(board->clock_context),
                           gpa,bytes,input,value);
}

/** PCI configuration mechanism 1, limited to the transactions made by the
 * pinned BaseRomAcpiTimerLib. See edk2 Q35MchIch9.h and ICH9 datasheet
 * 316972, D31:F0 PMBASE / ACPI_CNTL. Fixed PM aperture 0x600..0x67f;
 * unsupported devices, register lanes and remaps refuse, never reach host I/O.
 * A 32-bit latch transaction may select an unimplemented device; the data
 * transaction, not latch save/restore, is where board ownership is checked. */
static inline int stock_pei_pci(StockPeiPorts *b, uint16_t port, unsigned bytes,
                                int input, uint32_t *value)
{
    if (port == 0xcf8 && bytes == 4) {
        if (input) *value = b->pci_address;
        else b->pci_address = *value & UINT32_C(0x80fffffc);
        return 1;
    }
    switch (b->pci_address) {
    case UINT32_C(0x80000000): /* 00:00.0, host bridge device ID */
        if (!input || port != 0xcfe || bytes != 2) return 0;
        *value = 0x29c0;
        return 1;
    case UINT32_C(0x8000f840): /* 00:1f.0 PMBASE: [15:7], bit 0 reads 1 */
        if (port != 0xcfc || bytes != 4) return 0;
        if (input) *value = b->pm_base | 1u;
        else {
            uint16_t base = (uint16_t)(*value & 0xff80u);
            if ((base && base != 0x600) || (!base && b->acpi_enable)) return 0;
            b->pm_base = base;
        }
        return 1;
    case UINT32_C(0x8000f844): /* 00:1f.0 ACPI_CNTL: fixed SCI selection */
        if (port != 0xcfc || bytes != 1) return 0;
        if (input) *value = b->acpi_enable;
        else {
            uint8_t data = (uint8_t)*value;
            if ((data & 0x7f) || (data && (!b->pm_base || !b->elapsed_ns))) return 0;
            b->acpi_enable = data;
        }
        return 1;
    default:
        return 0;
    }
}

/** Deliver one byte of the selected PIO stream, committing the cursor only
 * after delivery succeeds. The stopped-vCPU caller owns the board and sink;
 * the sink must not reenter the board. For INS it must either write exactly
 * one byte to an independently validated guest destination or refuse without
 * mutation. This device never receives or translates a guest address.
 * On refusal the next read sees the same byte. Completed earlier elements
 * stay committed. Instruction retirement and count/index updates are separate.
 */
static inline int stock_fw_cfg_input(StockPeiPorts *board,
                                     int (*deliver)(void *, uint8_t), void *context)
{
    static const uint8_t signature[] = {'Q','E','M','U'};
    if (!board->ram || !board->ram->backing_pa || !deliver) return 0;
    unsigned off = board->offset;
    uint8_t byte = 0;
    switch (board->item) {
    case 0: if (off < sizeof(signature)) byte = signature[off]; break;
    case 1: /* Revision 1 (LE32): traditional interface only. */
    case 5: /* Boot CPU count (LE16): one BSP. */
        byte = off == 0; break;
    default: break; /* Empty BE32 file directory and absent items read zero. */
    }
    if (!deliver(context,byte)) return 0;
    if (off < sizeof(signature)) ++board->offset; /* EOF never wraps. */
    return 1;
}

static inline int stock_fw_cfg_register_byte(void *context, uint8_t byte)
{
    *(uint32_t *)context = byte;
    return 1;
}

/** Service one bus transaction on the admitted board. `bytes` is the operand
 * width in octets; input replaces *value with the zero-extended bus value,
 * not the architectural RAX. For a guest FIFO/string input, the CPU adapter
 * is responsible for completing each destination write before consuming the
 * next byte. This function does not translate guest pointers or advance RIP.
 * Unsupported ports, directions or widths return zero without changing state.
 */
static inline int stock_pei_port(StockPeiPorts *board, uint16_t port, unsigned bytes,
                                 int input, uint32_t *value)
{
    if (!board->ram || !board->ram->backing_pa) return 0;
    /* PlatformMiscInitialization (edk2 556dcfb4) does IoOr8(0x92,BIT1).
     * This board's guest-physical decode already distinguishes bit 20. Report
     * that state; only its idempotent byte write is supported. Never mask
     * addresses, pulse reset (bit 0), or forward a write to the host. */
    if (port == 0x92) {
        if (bytes != 1) return 0;
        if (!input) return (uint8_t)*value == 2;
        *value = 2;
        return 1;
    }
    /* SEC masks both PICs before programming the xAPIC. Only scalar IMR
     * transactions are admitted; do not expose the Linux fixture's fixed
     * vector setup, or pretend to acknowledge or deliver interrupts. */
    if (port == PIC8259_MASTER_DATA || port == PIC8259_SLAVE_DATA) {
        uint8_t byte;
        if (!input) return pic8259_write(&board->pic,port,bytes,(uint8_t)*value);
        if (!pic8259_read(&board->pic,port,bytes,&byte)) return 0;
        *value=byte;
        return 1;
    }
    if (port >= 0xcf8 && port <= 0xcff)
        return stock_pei_pci(board,port,bytes,input,value);
    if (port == 0x608 && board->acpi_enable) {
        /* ACPI 6.6 §4.8.3.3: read-only 24-bit counter at 3,579,545 Hz.
         * Split whole seconds before multiplying, including at UINT64_MAX ns. */
        if (!input || bytes != 4 || !board->elapsed_ns) return 0;
        uint64_t ns = board->elapsed_ns(board->clock_context);
        const uint64_t billion = UINT64_C(1000000000), hz = 3579545;
        *value = (uint32_t)((ns/billion)*hz + ((ns%billion)*hz)/billion) & 0xffffffu;
        return 1;
    }
    if (port == 0x70 || port == 0x71) {
        uint8_t data;
        if (bytes != 1) return 0;
        if (!input) return q35_cmos_out8(board->ram, port, (uint8_t)*value);
        if (!q35_cmos_in8(board->ram, port, &data)) return 0;
        *value = data;
        return 1;
    }
    if (!input && port == 0x510 && bytes == 2) {
        board->item = (uint16_t)*value;
        board->offset = 0;
        return 1;
    }
    if (input && port == 0x511 && bytes == 1)
        return stock_fw_cfg_input(board,stock_fw_cfg_register_byte,value);
    /* No Q35 CPU hotplug block: ignore probe writes and return the floating
     * bus value on CMD_DATA2. The pinned consumer then sets Max = BootCount.
     * Scope this to its documented selector/command probes; other unsupported
     * I/O must still stop rather than looking like an absent device. */
    if (port == 0xcd8 && bytes == 4) {
        if (input) *value = UINT32_MAX;
        return 1;
    }
    return !input && port == 0xcdd && bytes == 1;
}
#endif
