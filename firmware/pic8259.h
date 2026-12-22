#ifndef HV_PIC8259_H
#define HV_PIC8259_H

/** @file
 * Host-side discovery/init subset of a guest-owned legacy 8259A pair and
 * its platform ELCRs. Linux v6.18.60 arch/x86/kernel/i8259.c: probe_8259A,
 * init_8259A(0), save_ELCR/restore_ELCR; arch/x86/kernel/acpi/boot.c:
 * acpi_pic_sci_set_trigger.
 * The data ports are mask registers outside ICW programming, not an IRQ
 * delivery interface. No host port I/O, arbitration, cascade signaling, EOI
 * or injection. pit_pic.h's separate IRQ0 service fixture remains narrower.
 */
#include <stdint.h>

enum {
    PIC8259_MASTER_CMD = 0x20, PIC8259_MASTER_DATA = 0x21,
    PIC8259_SLAVE_CMD = 0xa0, PIC8259_SLAVE_DATA = 0xa1,
    PIC8259_MASTER_ELCR = 0x4d0, PIC8259_SLAVE_ELCR = 0x4d1,
    PIC8259_MASTER_BASE = 0x30, PIC8259_SLAVE_BASE = 0x38
};
enum { PIC8259_PROBE, PIC8259_ICW2, PIC8259_ICW3, PIC8259_ICW4, PIC8259_READY };
/* ELCR is separate from the chip's IMR/ICWs: 1 selects level, 0 edge.
 * IRQs 0/1/2 and 8/13 are edge-only. Selecting a trigger raises no IRQ. */
typedef struct { uint8_t phase, imr, elcr; } Pic8259Chip;
typedef struct { Pic8259Chip master, slave; } Pic8259;

/** Start both chips masked, with all triggers edge and IMRs accessible.
 * These are fixture initial conditions, not a physical power-on claim. */
static inline void pic8259_init(Pic8259 *p)
{
    const Pic8259Chip masked = { PIC8259_PROBE, 0xff, 0 };
    p->master = p->slave = masked;
}

/** Both chips have completed the pinned normal-EOI, cascaded 8086 setup.
 * Does not certify a particular IMR value, a prior probe, or a working IRQ. */
static inline int pic8259_ready(const Pic8259 *p)
{
    return p->master.phase == PIC8259_READY && p->slave.phase == PIC8259_READY;
}

/** One decoded scalar OUT to a guest port, width in bytes. Caller owns p;
 * string/REP instructions must not be lowered to scalar calls. In IMR mode
 * all eight bits are writable, including bytes which resemble ICWs. During
 * programming, only the next pinned ICW is accepted, independently per chip.
 * ICW1 clears that chip's IMR (8259A, Initialization Command Words); ICW2–4
 * are not mask writes. Return zero before effect for every unsupported access,
 * including an attempted restart mid-sequence. This is a fixture refusal,
 * not the behavior of a complete 8259A for every valid chip command.
 */
static inline int pic8259_write(Pic8259 *p, uint16_t port, unsigned width, uint8_t byte)
{
    Pic8259Chip *chip;
    if (width != 1) return 0;
    switch (port) {
    case PIC8259_MASTER_ELCR: p->master.elcr = (uint8_t)(byte & 0xf8); return 1;
    case PIC8259_SLAVE_ELCR:  p->slave.elcr = (uint8_t)(byte & 0xde); return 1;
    case PIC8259_MASTER_CMD: case PIC8259_MASTER_DATA: chip = &p->master; break;
    case PIC8259_SLAVE_CMD:  case PIC8259_SLAVE_DATA:  chip = &p->slave; break;
    default: return 0;
    }
    if (port == PIC8259_MASTER_CMD || port == PIC8259_SLAVE_CMD) {
        if (byte != 0x11 || (chip->phase != PIC8259_PROBE && chip->phase != PIC8259_READY)) return 0;
        chip->imr = 0;
        chip->phase = PIC8259_ICW2;
        return 1;
    }
    switch (chip->phase) {
    case PIC8259_PROBE: case PIC8259_READY:
        chip->imr = byte;
        return 1;
    case PIC8259_ICW2:
        if (byte != (port == PIC8259_MASTER_DATA ? PIC8259_MASTER_BASE : PIC8259_SLAVE_BASE)) return 0;
        chip->phase = PIC8259_ICW3;
        return 1;
    case PIC8259_ICW3:
        if (byte != (port == PIC8259_MASTER_DATA ? 0x04 : 0x02)) return 0;
        chip->phase = PIC8259_ICW4;
        return 1;
    case PIC8259_ICW4:
        if (byte != 0x01) return 0;
        chip->phase = PIC8259_READY;
        return 1;
    default: return 0;
    }
}

/** Scalar OUT for a board that never delivers an interrupt through the
 * 8259 pair (the stock UEFI board routes through its IOAPIC/xAPIC), so the
 * guest's vector bases and cascade wiring have no effect to model. Same
 * ownership, width and ELCR rules as pic8259_write, with these differences:
 * - ICW2, ICW3 and ICW4 accept any byte and only advance the sequence.
 * - Outside a sequence a command-port byte other than 0x11 is taken as an
 *   OCW2/OCW3 and ignored: there is no IRR/ISR, priority or EOI state.
 * ICW1 is recognized only as 0x11 (edge, cascade, ICW4 needed) and clears
 * that chip's IMR; other ICW1 encodings are not distinguished from an OCW.
 * A command-port write during ICW2-4, including a restart, is refused
 * before any effect. */
static inline int pic8259_write_unrouted(Pic8259 *p, uint16_t port, unsigned width, uint8_t byte)
{
    Pic8259Chip *chip;
    if (width != 1) return 0;
    switch (port) {
    case PIC8259_MASTER_ELCR: case PIC8259_SLAVE_ELCR:
        return pic8259_write(p, port, width, byte);
    case PIC8259_MASTER_CMD: case PIC8259_MASTER_DATA: chip = &p->master; break;
    case PIC8259_SLAVE_CMD:  case PIC8259_SLAVE_DATA:  chip = &p->slave; break;
    default: return 0;
    }
    if (port == PIC8259_MASTER_CMD || port == PIC8259_SLAVE_CMD) {
        if (chip->phase != PIC8259_PROBE && chip->phase != PIC8259_READY) return 0;
        if (byte == 0x11) {
            chip->imr = 0;
            chip->phase = PIC8259_ICW2;
        }
        return 1;
    }
    switch (chip->phase) {
    case PIC8259_PROBE: case PIC8259_READY:
        chip->imr = byte;
        return 1;
    case PIC8259_ICW2: chip->phase = PIC8259_ICW3; return 1;
    case PIC8259_ICW3: chip->phase = PIC8259_ICW4; return 1;
    case PIC8259_ICW4: chip->phase = PIC8259_READY; return 1;
    default: return 0;
    }
}

/** One decoded scalar IN, width in bytes. ELCR is accessible in every
 * ICW phase; IMR only outside programming. Command-port reads and other
 * unsupported accesses leave device and output unchanged. */
static inline int pic8259_read(const Pic8259 *p, uint16_t port, unsigned width, uint8_t *byte)
{
    const Pic8259Chip *chip;
    if (width != 1 || !byte) return 0;
    if (port == PIC8259_MASTER_ELCR) { *byte = p->master.elcr; return 1; }
    if (port == PIC8259_SLAVE_ELCR)  { *byte = p->slave.elcr; return 1; }
    if (port == PIC8259_MASTER_DATA) chip = &p->master;
    else if (port == PIC8259_SLAVE_DATA) chip = &p->slave;
    else return 0;
    if (chip->phase != PIC8259_PROBE && chip->phase != PIC8259_READY) return 0;
    *byte = chip->imr;
    return 1;
}
#endif
