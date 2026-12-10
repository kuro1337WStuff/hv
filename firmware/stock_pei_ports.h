/** @file Discovery ports and MMIO for the private, one-BSP Q35 lab board.
 * QEMU fw_cfg, Guest-side Hardware Interface (x86 I/O port variant), and
 * edk2 556dcfb4 OvmfPkg/Library/PlatformInitLib/Platform.c,
 * PlatformMaxCpuCountInitialization. No DMA, hotplug, E820 file or host I/O.
 */
#ifndef HV_STOCK_PEI_PORTS_H
#define HV_STOCK_PEI_PORTS_H

#include "q35_low_ram.h"
#include "q35_pci_windows.h"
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
    Q35PciConfig pci;
    uint16_t item;
    uint8_t offset;
    /** Cold Q35 IMRs are zero (QEMU i8259_common_reset), not the Linux
     * probe fixture's pre-masked initial state. No IRQ sources yet. */
    Pic8259 pic;
    StockXapic apic;
} StockPeiPorts;

/** Cold initializer; no board clock or host interrupt controller is inherited. */
#define STOCK_PEI_COLD(owner) { .ram=(owner), .pci=Q35_PCI_COLD, .apic=STOCK_XAPIC_COLD }

/** Dispatch a decoded data transaction to the stopped board. xAPIC, ECAM
 * and RCRB must remain absent from NPT; no path maps the faulting GPA.
 * The xAPIC requires the PM timer's elapsed-time epoch. Config accesses
 * do not sample time.
 * @return One on completion, zero without changing the operand or device.
 */
static inline int stock_pei_mmio(StockPeiPorts *board, uint64_t gpa, unsigned bytes,
                                 int input, uint32_t *value)
{
    if (!board->ram || !board->ram->backing_pa || !value) return 0;
    if (gpa >= STOCK_APIC_BASE && gpa < STOCK_APIC_BASE+4096)
        return board->elapsed_ns && stock_apic_mmio(&board->apic,board->elapsed_ns(board->clock_context),
                                                     gpa,bytes,input,value);
    return q35_pci_window_mmio(&board->pci,gpa,bytes,input,value,board->elapsed_ns != 0);
}

/** PCI configuration mechanism 1. A dword latch transaction may select an
 * unimplemented device (firmware saves/restores CF8). CFC..CFF require the
 * enable bit and address the same register file as ECAM, with only eight
 * register-offset bits and four data lanes. No host configuration I/O.
 * @return One on completion, zero without changing the operand or device.
 */
static inline int stock_pei_pci(StockPeiPorts *b, uint16_t port, unsigned bytes,
                                int input, uint32_t *value)
{
    if (port == 0xcf8 && bytes == 4) {
        if (input) *value = b->pci_address;
        else b->pci_address = *value & UINT32_C(0x80fffffc);
        return 1;
    }
    if (port < 0xcfc || port > 0xcff || !(b->pci_address & UINT32_C(0x80000000))) return 0;
    uint32_t offset = ((b->pci_address & UINT32_C(0x00ffff00)) << 4)
                    | (b->pci_address & 0xfcu) | (uint32_t)(port-0xcfc);
    return q35_pci_register(&b->pci,offset,bytes,input,value,b->elapsed_ns != 0);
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
    if (port == 0x608 && board->pci.acpi_enable) {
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
