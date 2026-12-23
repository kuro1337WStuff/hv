/** @file Discovery ports and MMIO for the private, one-BSP Q35 lab board.
 * QEMU fw_cfg, Guest-side Hardware Interface (x86 I/O port variant), and
 * edk2 556dcfb4 OvmfPkg/Library/PlatformInitLib/Platform.c,
 * PlatformMaxCpuCountInitialization. No DMA, hotplug, E820 file or host I/O.
 */
#ifndef HV_STOCK_PEI_PORTS_H
#define HV_STOCK_PEI_PORTS_H

#include "hv_config.h"
#include "q35_low_ram.h"
#include "q35_rtc.h"
#include "q35_pci_windows.h"
#include "stock_ahci.h"
#include "pic8259.h"
#include "stock_xapic.h"
#include "stock_ioapic.h"
#include "stock_hpet.h"
#include "stock_acpi.h"
#ifdef HV_STOCK_UEFI
static void stock_uart(const char *s);
static void stock_uart_hex(UINT64 v);
static unsigned stock_probe_trace, stock_trace_pio, stock_trace_exit;
#endif
#include "uart16450.h"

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
    /** The board's vCPU count n, 1..254, and its only copy: fw_cfg item 5
     * reads it here, and the ACPI tables, CPUID and the run loop take it from
     * this member. It is not a device register; it lives with the devices
     * because the fw_cfg read is handed nothing else. Set before the ACPI
     * tables are built and fixed after the first entry. Cold: 1. */
    uint16_t vcpus;
    uint32_t offset;
    /** etc/ramfb is a one-way, board-private PIO latch for the pinned
     * QemuRamfbDxe fallback: address, format 0x34325258 (BGRX), flags,
     * width, height, and stride in pixels. */
    Q35LowRam *ramfb_ram;
    uint64_t ramfb_addr;
    uint32_t ramfb_width, ramfb_height, ramfb_stride, ramfb_format;
    BOOLEAN ramfb_ready;
    /** Cold Q35 IMRs are zero (QEMU i8259_common_reset), not the Linux
     * probe fixture's pre-masked initial state. No IRQ sources yet. */
    Pic8259 pic;
    StockIoapic ioapic;
    StockHpet hpet;
    Uart16450 uart;
    uint16_t pm1_en, pm1_cnt;
    uint64_t rtc_edge_ns; /* board time of the real-time clock's next update (q35_rtc.h) */
    void (*serial_tx)(uint8_t);
#if HV_STOCK_SMP >= 2
    /** Sends the message a guest has just written to ICR-low of `from`, whose
     * two ICR halves hold it. Called inside the board lock, on the processor
     * of that vCPU, with `clock_context`. NULL on a board with one vCPU: its
     * local APIC then delivers to itself (stock_apic_mmio). */
    void (*message)(void *context, StockXapic *from);
    /** Delivers the interrupt of one I/O APIC pin to the vCPUs its redirection
     * entry names (ioapic.redir[2*pin] and the word behind it). Called inside
     * the board lock with `clock_context`, on the processor of the vCPU that
     * `apic` belongs to and after its last exit was booked; an interrupt for
     * that vCPU is in `apic` on return. NULL on a board with one vCPU: the
     * device path then sets the request in `apic` itself, from the vector and
     * the mask alone. */
    void (*interrupt)(void *context, StockXapic *apic, unsigned pin);
#endif
    StockDiskRw disk_rw;
    AhciState ahci;
    uint8_t reset_control; /* port CF9h, bits 3:1 as last written */
    uint8_t power;         /* StockPowerRequest: set by the port write that asked, never cleared */
} StockPeiPorts;

/** What a port write asked the machine for. */
typedef enum { StockPowerNone=0, StockPowerCf9, StockPowerKbc, StockPowerPort92, StockPowerOff, StockPowerSleep } StockPowerRequest;
/** The board's stop for a request; NULL for none. */
static inline const char *stock_power_stop(uint8_t power)
{
    switch (power) {
    case StockPowerNone: return 0;
    case StockPowerCf9: return "GUEST RESET CF9";
    case StockPowerKbc: return "GUEST RESET KBC";
    case StockPowerPort92: return "GUEST RESET PORT92";
    case StockPowerOff: return "GUEST POWEROFF";
    default: return "GUEST SLEEP STATE";
    }
}

/** Cold initializer of a one-vCPU board; no board clock or host interrupt
 * controller is inherited. */
#define STOCK_PEI_COLD(owner) { .ram=(owner), .vcpus=1, .pci=Q35_PCI_COLD, .hpet=STOCK_HPET_COLD, \
                                .rtc_edge_ns=Q35_RTC_FIRST_EDGE_NS }

/** Dispatch a decoded data transaction to the stopped board. xAPIC, ECAM
 * and RCRB must remain absent from NPT; no path maps the faulting GPA.
 * The xAPIC requires the PM timer's elapsed-time epoch. Config accesses
 * do not sample time.
 * @param apic local APIC of the vCPU whose access this is (StockVcpu.apic):
 *        the target of an xAPIC access, and where the AHCI interrupt of
 *        that access is latched, unless StockPeiPorts.interrupt routes it.
 *        The board holds no local APIC.
 * @return One on completion, zero without changing the operand or device.
 */
static inline int stock_pei_mmio(StockPeiPorts *board, StockXapic *apic, uint64_t gpa, unsigned bytes,
                                 int input, uint32_t *value)
{
    if (!board->ram || !board->ram->backing_pa || !value) return 0;
    if (gpa >= 0xFEC00000ull && gpa < 0xFEC01000ull)
        return stock_ioapic_mmio(&board->ioapic,board->vcpus,gpa,bytes,input,value);
    if (gpa >= 0xFED00000ull && gpa < 0xFED00400ull) {
        if (board->elapsed_ns) (void)stock_hpet_advance(&board->hpet,board->elapsed_ns(board->clock_context));
        return stock_hpet_mmio(&board->hpet,gpa,bytes,input,value);
    }
#if HV_STOCK_SMP >= 2
    /* ICR-low of a board with several vCPUs: the write as stock_apic_mmio()
     * takes it, with the router in place of the delivery to the sender alone. */
    if (board->message && !input && bytes == 4 && gpa == STOCK_APIC_BASE+0x300) {
        if (!board->elapsed_ns || !stock_apic_advance(apic,board->elapsed_ns(board->clock_context))) return 0;
        apic->icr_low=*value;
        board->message(board->clock_context,apic);
        return 1;
    }
#endif
    if (gpa >= STOCK_APIC_BASE && gpa < STOCK_APIC_BASE+4096)
        return board->elapsed_ns && stock_apic_mmio(apic,board->elapsed_ns(board->clock_context),
                                                     gpa,bytes,input,value);
    if (board->pci.ahci_bar && (board->pci.ahci_cmd & 2u)) {
        uint64_t base=board->pci.ahci_bar & ~0xFFFull;
        if (gpa>=base && gpa<base+0x1000ull) {
            uint32_t off=(uint32_t)(gpa-base);
            int r=stock_ahci_mmio(&board->ahci,&board->pci,board->disk_rw,board->ram,off,bytes,input,value);
            /* Any enabled status bit interrupts, the task file error of a
             * failed command (bit 30) as well (AHCI 1.3.1, physical pp. 32,
             * 91 and 118). */
            if (r && (board->ahci.ghc & 2u) && (board->ahci.is & 1u) && (board->ahci.pxie & board->ahci.pxis)) {
#if HV_STOCK_SMP >= 2
                if (board->interrupt) { board->interrupt(board->clock_context,apic,16); return r; }
#endif
                uint32_t lo=board->ioapic.redir[16*2];
                if (!(lo&0x10000u)) {
                    unsigned vec=lo&0xffu;
                    if (vec>=16u && vec<256u) apic->irr[vec>>5]|=UINT32_C(1)<<(vec&31);
                }
            }
            return r;
        }
    }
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
 *
 * Item 5 is `vcpus`, 16 bits little-endian. The file items serve what
 * stock_acpi_build() published and no read builds anything: before that
 * call, and after a refused one, the file directory (19h), the table blob
 * (20h) and the loader script (21h) have length 0, so every byte read is 00h
 * (a directory of zero files) and the cursor stays.
 */
#if defined(HV_STOCK_UEFI) && HV_DBG_FWCFG
static unsigned stock_ramfb_trace;
static unsigned stock_ramfb_dir_log;
static void stock_ramfb_log(const char *label, uint64_t a, uint64_t b, uint64_t c);
#endif
static inline int stock_fw_cfg_input(StockPeiPorts *board,
                                     int (*deliver)(void *, uint8_t), void *context)
{
    if (!board->ram || !board->ram->backing_pa || !deliver) return 0;
    unsigned off = board->offset;
    const uint8_t *data = 0;
    uint32_t size = 0;
    static const uint8_t signature[4] = {'Q','E','M','U'};
    static const uint8_t revision[4] = {1,0,0,0};
    uint8_t boot_cpus[2]; /* item 5, little-endian */
    boot_cpus[0] = (uint8_t)board->vcpus; boot_cpus[1] = (uint8_t)(board->vcpus >> 8);
    switch (board->item) {
    case 0: data = signature; size = 4; break;
    case 1: data = revision; size = 4; break;
    case 5: data = boot_cpus; size = 2; break;
    default: (void)stock_fw_cfg_file(board->item, &data, &size); break;
    }
    uint8_t byte = (data && off < size) ? data[off] : 0u;
#ifdef HV_STOCK_UEFI
    HV_LOG_FWCFG(
    if (board->item == STOCK_ACPI_DIR_ITEM && stock_ramfb_dir_log < 24u &&
        (off == 0u || off == 4u || off == 8u || off == 136u || off == 137u ||
         (off >= 140u && off <= 148u) || off == 132u)) {
        stock_ramfb_dir_log++;
        stock_uart("HV:RAMFBDIR:O="); stock_uart_hex(off);
        stock_uart(":B="); stock_uart_hex(byte);
        stock_uart(":N="); stock_uart_hex(size); stock_uart("\r\n");
    }
    );
#endif
    if (!deliver(context, byte)) return 0;
    if (data && off < size) board->offset = off + 1u; /* EOF stays at EOF */
    return 1;
}

static inline int stock_fw_cfg_register_byte(void *context, uint8_t byte)
{
    *(uint32_t *)context = byte;
    return 1;
}

 #if defined(HV_STOCK_UEFI) && HV_DBG_FWCFG
 static void stock_ramfb_log(const char *label, uint64_t a, uint64_t b, uint64_t c)
{
    if (stock_ramfb_trace >= 8) return;
    ++stock_ramfb_trace;
    stock_uart("HV:RAMFB:"); stock_uart(label);
    stock_uart("="); stock_uart_hex(a); stock_uart(":"); stock_uart_hex(b);
    stock_uart(":"); stock_uart_hex(c); stock_uart("\r\n");
}
#endif

/** Accept one byte of QemuRamfbDxe's pinned 28-byte SetMode write.
 * QEMU's PIO fw_cfg is read-only, but the pinned OVMF driver falls back to
 * `rep outsb` on port 0x511 because this board advertises revision 1 (no
 * DMA). The latch is board-private: no host port I/O, no guest write to the
 * framebuffer, and only a valid, 4-byte-stride BGRX low-RAM span is exposed. */
static inline int stock_fw_cfg_ramfb_write(StockPeiPorts *board, uint8_t byte)
{
    if (!board->ram || !board->ram->backing_pa || board->item != STOCK_RAMFB_ITEM ||
        board->offset >= STOCK_RAMFB_BYTES) return 0;
    stock_ramfb_config[board->offset++] = byte;
    if (board->offset != STOCK_RAMFB_BYTES) return 1;
    stock_ramfb_len = STOCK_RAMFB_BYTES;
    board->ramfb_ready = FALSE;
    board->ramfb_ram = NULL;
    board->ramfb_width = board->ramfb_height = board->ramfb_stride = 0;
    board->ramfb_format = 0;
    Q35LowRam *ram = board->ram;
    uint64_t addr = 0, span = 0, pa = 0;
    for (unsigned i = 0; i < 8u; ++i) addr = (addr << 8) | stock_ramfb_config[i];
    /* QEMU RAMFBCfg, all big-endian: addr[0..7], fourcc[8..11],
     * flags[12..15], width[16..19], height[20..23], stride[24..27]; stride
     * is in bytes per scan line (QEMU hw/display/ramfb.c). */
    board->ramfb_format = ((uint32_t)stock_ramfb_config[8] << 24) |
        ((uint32_t)stock_ramfb_config[9] << 16) |
        ((uint32_t)stock_ramfb_config[10] << 8) | stock_ramfb_config[11];
    board->ramfb_width = ((uint32_t)stock_ramfb_config[16] << 24) |
        ((uint32_t)stock_ramfb_config[17] << 16) |
        ((uint32_t)stock_ramfb_config[18] << 8) | stock_ramfb_config[19];
    board->ramfb_height = ((uint32_t)stock_ramfb_config[20] << 24) |
        ((uint32_t)stock_ramfb_config[21] << 16) |
        ((uint32_t)stock_ramfb_config[22] << 8) | stock_ramfb_config[23];
    board->ramfb_stride = ((uint32_t)stock_ramfb_config[24] << 24) |
        ((uint32_t)stock_ramfb_config[25] << 16) |
        ((uint32_t)stock_ramfb_config[26] << 8) | stock_ramfb_config[27];
#ifdef HV_STOCK_UEFI
    HV_LOG_FWCFG(   /* Own cap: the shared trace budget is spent on directory selects. */
        static unsigned mode_log;
        if (mode_log < 4u) {
            ++mode_log;
            stock_uart("HV:RAMFB:MODE:A="); stock_uart_hex(addr);
            stock_uart(":F="); stock_uart_hex(board->ramfb_format);
            stock_uart(":W="); stock_uart_hex(board->ramfb_width);
            stock_uart(":H="); stock_uart_hex(board->ramfb_height);
            stock_uart(":S="); stock_uart_hex(board->ramfb_stride);
            stock_uart("\r\n");
        }
    );
#endif
    if (board->ramfb_format != 0x34325258u || board->ramfb_stride != board->ramfb_width * 4u ||
        board->ramfb_width < 320u || board->ramfb_height < 200u ||
        board->ramfb_width > 4096u || board->ramfb_height > 4096u) return 1;
    span = (uint64_t)board->ramfb_width * board->ramfb_height * 4u;
    if (!span || addr > ~0ull - span || !q35_low_ram_span(ram, addr, span, &pa)) return 1;
    board->ramfb_addr = addr;
    board->ramfb_ram = ram;
    board->ramfb_ready = TRUE;
    return 1;
}

/** Service one bus transaction on the admitted board. `bytes` is the operand
 * width in octets; input replaces *value with the zero-extended bus value,
 * not the architectural RAX. For a guest FIFO/string input, the CPU adapter
 * is responsible for completing each destination write before consuming the
 * next byte. This function does not translate guest pointers or advance RIP.
 * Unsupported ports, directions or widths return zero without changing state.
 */
#if defined(HV_STOCK_UEFI) && HV_DBG_FWCFG
static inline void stock_trace_port(uint32_t port, int input, uint32_t value)
{
    if (stock_probe_trace && !(port>=0x3f8u && port<=0x3ffu) && stock_trace_pio<600) {
        stock_trace_pio++;
        stock_uart("HV:PIO:"); stock_uart_hex(port); stock_uart(input?":R:":":W:");
        if (!input) stock_uart_hex(value); stock_uart("\r\n");
    }
}
#endif
/** One byte at ports 70h to 77h.
 * 74h and 75h are 70h and 71h. 72h and 76h, 73h and 77h are the index and the
 * data of the upper bank when it is on, else 70h and 71h too (ICH9 data sheet
 * 316972-004, table 13-6, physical p. 479). It is off from reset (RC, RCRB
 * +3400h, physical p. 383). At every alias the index reads back without bit 7.
 * A read of a locked byte gives 0: the sheet promises no value.
 * @return One on completion; zero without a clock source or a DRAM owner. */
static inline int stock_rtc_port(StockPeiPorts *board, uint16_t port, int input, uint8_t *value)
{
    Q35LowRam *const ram = board->ram;
    const uint8_t index = ram->cmos_address & 0x7f, conf = board->pci.rtc_conf;
    if ((port & 2) && (conf & Q35RtcUpperOn)) {
        uint8_t *const at = port & 1 ? &ram->upper[ram->upper_address] : &ram->upper_address;
        const int locked = (port & 1) && (conf & Q35RtcUpperLock) && ram->upper_address >> 3 == 7;
        if (input) *value = locked ? 0 : *at;
        else if (!locked) *at = (uint8_t)(port & 1 ? *value : *value & 0x7f);
        return 1;
    }
    if (input && port > 0x71 && !(port & 1)) { *value = index; return 1; }
    port = (uint16_t)(0x70 | (port & 1));
    if (port == 0x71 && (conf & Q35RtcLowerLock) && index >> 3 == 7) { if (input) *value = 0; return 1; }
    if (port == 0x71 && q35_rtc_owns(index)) {
        if (!board->elapsed_ns) return 0;
        const uint64_t now = board->elapsed_ns(board->clock_context);
        if (input) *value = q35_rtc_read(ram, &board->rtc_edge_ns, index, now);
        else q35_rtc_write(ram, &board->rtc_edge_ns, index, *value, now);
        return 1;
    }
    return input ? q35_cmos_in8(ram, port, value) : q35_cmos_out8(ram, port, *value);
}
static inline int stock_pei_port(StockPeiPorts *board, uint16_t port, unsigned bytes,
                                 int input, uint32_t *value)
{
#ifdef HV_STOCK_UEFI
    HV_LOG_FWCFG( if (value) stock_trace_port(port,input,input?0u:(uint32_t)*value); );
#endif
    if (!board->ram || !board->ram->backing_pa) return 0;
    /* PlatformMiscInitialization (edk2 556dcfb4) does IoOr8(0x92,BIT1).
     * This board's guest-physical decode already distinguishes bit 20. Report
     * that state; a byte write that keeps it is supported. Never mask addresses
     * or forward a write to the host. Bit 0 reads 0, so writing it as 1 is the
     * edge that resets the processor (Intel ICH9, 316972-004, physical pp. 156
     * and 485). */
    if (port == 0x92) {
        if (bytes != 1) return 0;
        if (!input) {
            if (*value & 1u) { board->power = StockPowerPort92; return 1; }
            return (uint8_t)*value == 2;
        }
        *value = 2;
        return 1;
    }
    /* Reset control: bit 2 going from 0 to 1 resets, bits 1 and 3 choose how
     * (ICH9, physical p. 486). Byte access only: the wider ports here are the
     * PCI address register. */
    if (port == 0xcf9 && bytes == 1) {
        if (input) { *value = board->reset_control; return 1; }
        if ((*value & 4u) && !(board->reset_control & 4u)) board->power = StockPowerCf9;
        board->reset_control = (uint8_t)(*value & 0x0eu);
        return 1;
    }
    /* SEC masks both PICs before programming the xAPIC; later firmware and
     * the OS run the full ICW sequence and send OCWs. This board delivers
     * nothing through the 8259 pair, so it uses the unrouted write
     * (pic8259.h) rather than the Linux fixture's pinned vector setup. A
     * one-byte read the model refuses (command port, or a data port during
     * ICW programming) returns zero: no IRR/ISR is modelled. */
    if (port == PIC8259_MASTER_CMD || port == PIC8259_MASTER_DATA ||
        port == PIC8259_SLAVE_CMD || port == PIC8259_SLAVE_DATA) {
        uint8_t byte;
        if (!input) return pic8259_write_unrouted(&board->pic,port,bytes,(uint8_t)*value);
        if (!pic8259_read(&board->pic,port,bytes,&byte)) {
            if (bytes==1) { *value=0; return 1; }
            return 0;
        }
        *value=byte;
        return 1;
    }
    if (port >= 0xcf8 && port <= 0xcff)
        return stock_pei_pci(board,port,bytes,input,value);
    if (board->pci.acpi_enable && board->pci.pm_base) {
        uint16_t pm=board->pci.pm_base, off=(uint16_t)(port-pm);
        if (port>=pm && port<pm+0x40) {
            if ((off&(bytes-1)) || off+bytes>0x40 || (bytes!=1&&bytes!=2&&bytes!=4)) return 0;
            if (off==0x08) { /* ACPI PM_TMR */
                if (!input || bytes!=4 || !board->elapsed_ns) return 0;
                uint64_t ns=board->elapsed_ns(board->clock_context);
                const uint64_t billion=UINT64_C(1000000000), hz=3579545;
                *value=(uint32_t)((ns/billion)*hz+((ns%billion)*hz)/billion)&0xffffffu;
                return 1;
            }
            if (off==0x00) { if (input) *value=0; return 1; } /* PM1_STS read-only/w1c */
            if (off==0x02 && bytes==2) { if (input) *value=board->pm1_en; else board->pm1_en=(uint16_t)*value; return 1; }
            if (off>=0x04 && off<0x08) {
                /* PM1_CNT, 32 bits. SLP_EN (bit 13) is write-only and enters the
                 * state of SLP_TYP (bits 12:10): 111b is soft off, 000b the
                 * working state (ICH9, physical p. 507). The pinned firmware
                 * (edk2 556dcfb4) turns the machine off with 000b. Read as 0:
                 * SLP_EN, GBL_RLS (bit 2, the same page) and the reserved bits
                 * 15:14 (ACPI 6.6, physical p. 153). */
                const unsigned shift=(off-4u)*8u;
                const uint32_t mask=(bytes==4?UINT32_MAX:(UINT32_C(1)<<(bytes*8u))-1u);
                if (input) { *value=((uint32_t)board->pm1_cnt>>shift)&mask; return 1; }
                const uint32_t written=(*value&mask)<<shift;
                const uint32_t now=((uint32_t)board->pm1_cnt&~(mask<<shift))|written;
                board->pm1_cnt=(uint16_t)(now&~0xe004u);
                if (written&0x2000u) {
                    const uint32_t type=(now>>10)&7u;
                    board->power=type==0u || type==7u ? StockPowerOff : StockPowerSleep;
                }
                return 1;
            }
            if (off==0x20 || off==0x22) { if (input) *value=0; return 1; } /* GPE0_STS/EN */
            if (input) *value=0;
            return 1;
        }
    }
    /* The clock's ports. A 16- or 32-bit access is one byte transfer after
     * another to consecutive ports (ICH9 data sheet 316972-004, physical
     * p. 127). One that leaves the range, or that has no clock source, is
     * refused before its first byte. */
    if (port >= 0x70 && port <= 0x77) {
        uint32_t all = 0;
        if (port+bytes > 0x78 || (bytes != 1 && !board->elapsed_ns)) return 0;
        for (unsigned i=0; i<bytes; ++i) {
            uint8_t byte = input ? 0 : (uint8_t)(*value >> (8*i));
            if (!stock_rtc_port(board, (uint16_t)(port+i), input, &byte)) return 0;
            all |= (uint32_t)byte << (8*i);
        }
        if (input) *value = all;
        return 1;
    }
    /* Minimal 8042 controller: report a passed POST status with empty input
     * and output buffers; data reads return zero. No host keyboard/mouse. */
    if (port==0x60 || port==0x64) {
        if (bytes!=1) return 0;
        if (input) *value = (port==0x64) ? 0x1c : 0x00;
        /* Command FEh pulses the processor's reset line (the pinned firmware's
         * warm reset; the chipset's side is ICH9, physical p. 75). */
        else if (port==0x64 && (uint8_t)*value==0xfeu) board->power = StockPowerKbc;
        return 1;
    }
    /* Legacy COM2/COM3/COM4 probes: these UARTs are absent on the board;
     * scalar reads return the floating-bus value and writes have no effect. */
    if ((port>=0x2f8 && port<=0x2ff) || (port>=0x2e8 && port<=0x2ef) || (port>=0x3e8 && port<=0x3ef)) {
        if (bytes!=1) return 0;
        if (input) *value=0xff;
        return 1;
    }
    if (port >= Uart8250Base && port <= Uart8250Base+7) {
        uint8_t byte = input ? 0 : (uint8_t)*value;
        Uart16450 *u=&board->uart;
        /* The stopped guest has made forward progress between port exits;
         * model the transmitter draining the previous byte before this one. */
        if (u->base.busy) {
            u->base.busy=FALSE; u->base.count=0;
            if (u->base.ier & 2) u->thre_pending=TRUE;
        }
        if (bytes != 1 || !uart16450_access(u,port,input!=0,&byte)) return 0;
        if (input) *value = byte;
        else if (port == Uart8250Base && !(u->base.lcr & 0x80) && board->serial_tx)
            board->serial_tx(byte);
        return 1;
    }
    if (!input && port == 0x510 && bytes == 2) {
        board->item = (uint16_t)*value;
        board->offset = 0;
#ifdef HV_STOCK_UEFI
        HV_LOG_FWCFG(
        if (board->item == STOCK_ACPI_DIR_ITEM || board->item == STOCK_RAMFB_ITEM)
            stock_ramfb_log("SEL", board->item, stock_acpi_dir_len, stock_ramfb_len);
        {   /* Every fw_cfg item selected, once per distinct run of selects. */
            static uint16_t last_item = 0xffffu; static unsigned item_log;
            if (board->item != last_item && item_log < 48u) {
                ++item_log;
                last_item = board->item;
                stock_uart("HV:FWCFG:ITEM="); stock_uart_hex(board->item); stock_uart("\r\n");
            }
        }
        );
#endif
        return 1;
    }
    if (port == 0x511 && bytes == 1) {
        if (input) return stock_fw_cfg_input(board,stock_fw_cfg_register_byte,value);
        if (board->item != STOCK_RAMFB_ITEM) return 0;
        int r = stock_fw_cfg_ramfb_write(board,(uint8_t)*value);
#ifdef HV_STOCK_UEFI
        HV_LOG_FWCFG(
        if (board->offset == 1 || board->offset == STOCK_RAMFB_BYTES || !r)
            stock_ramfb_log("WR", board->offset, (uint8_t)*value, (uint64_t)r);
        );
#endif
        return r;
    }
    /* No Q35 CPU hotplug block: ignore probe writes and return the floating
     * bus value on CMD_DATA2. The pinned consumer then sets Max = BootCount.
     * Scope this to its documented selector/command probes; other unsupported
     * I/O must still stop rather than looking like an absent device. */
    if (port == 0xcd8 && bytes == 4) {
        if (input) *value = UINT32_MAX;
        return 1;
    }
    /* VMware backdoor probe port (vmci/vmmouse/vm3d drivers on this image):
     * absent device reads as floating bus; non-VMware guests disable drivers. */
    if (port == 0x5658) {
        if (bytes != 1 && bytes != 2 && bytes != 4) return 0;
        if (input) *value = (bytes == 4) ? UINT32_MAX : (bytes == 2) ? 0xffffu : 0xffu;
        return 1;
    }
    return !input && port == 0xcdd && bytes == 1;
}
#endif
