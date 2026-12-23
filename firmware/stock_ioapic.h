/** @file Minimal Q35 IOAPIC register model of the stock board.
 * Indirect IOREGSEL/IOWIN MMIO only (82093AA §3.1, p. 9); redirection entries
 * are stored but no interrupt delivery is inferred from them.
 *
 * Limits against the 82093AA: the ID register keeps and returns every bit
 * written, its reserved ones too (p. 9), and the arbitration register reads 0,
 * where the part loads it with the ID when the ID is written (p. 10). */
#ifndef HV_STOCK_IOAPIC_H
#define HV_STOCK_IOAPIC_H
#include <stdint.h>
/** Register state; all zero is the cold state. `id` is the ID register's
 * content once the guest has written it, which `id_written` records: every
 * value of `id`, 0 included, can have been written. */
typedef struct {
    uint32_t id, regsel;
    uint32_t id_written;
    uint32_t redir[48];
} StockIoapic;

/** APIC ID of the I/O APIC of a board with `n` vCPUs, 1..254: n, the lowest
 * number that the local APIC IDs 0..n-1 leave free. "The assignment of APIC
 * IDs for I/O units must always begin from the lowest number that is possible
 * after the assignment of local APIC IDs" (Intel MultiProcessor Specification
 * 1.4 §3.6.6, p. 33), and "All APIC devices using the APIC bus should have a
 * unique APIC ID" (82093AA §3.2.1, p. 9). The MADT record and the ID register
 * both take it.
 *
 * From n = 16 on the model differs from the part it reports. Its version
 * register says 11h, an 82093AA, whose ID field has the four bits 27:24 and
 * whose bits 31:28 are reserved (p. 9). None of the sixteen numbers is free
 * then, so the ID is eight bits wide, in bits 31:24: the width of the APIC
 * architecture, of which four bits is the reduction for small systems
 * (MultiProcessor Specification §3.6.1, p. 26). Software that reads bits
 * 27:24 only sees n modulo 16, an ID that a local APIC also has.
 *
 * A board has at most 254 vCPUs. With 255 the number would be FFh, the
 * broadcast destination (APM vol. 2 §16.6.1, p. 1139) and "all I/O APICs" in
 * an MP table (p. 50): an 8-bit ID addresses at most 255 devices (p. 26),
 * and 255 local APICs and one I/O APIC are 256. stock_acpi_tables() refuses
 * that count.
 *
 * The value is not the part's reset value, which is 00h (82093AA p. 9; MPS
 * p. 33): 00h is the boot processor's local APIC ID, so the register starts
 * with the free number. */
static inline uint8_t stock_ioapic_id(unsigned n) { return (uint8_t)n; }

/** One decoded 32-bit access to IOREGSEL (offset 0) or IOWIN (offset 10h).
 * @param vcpus the board's vCPU count (StockPeiPorts.vcpus): the ID register
 *              reads stock_ioapic_id(vcpus) until the guest writes it, and
 *              afterwards exactly the last value written. A written 0 reads 0,
 *              on a one-vCPU board too: the register is read/write (82093AA
 *              p. 9) and the operating system may assign the ID itself (MPS
 *              p. 33).
 * @return One on completion, zero without changing the operand or the model
 *         (another offset, width or register). */
static inline int stock_ioapic_mmio(StockIoapic *io, unsigned vcpus, uint64_t gpa, unsigned width,
                                    int input, uint32_t *value)
{
    if (!io || !value || width!=4 || gpa<0xFEC00000ull || gpa>=0xFEC01000ull) return 0;
    uint64_t off=gpa-0xFEC00000ull;
    if (off==0) {
        if (input) *value=io->regsel; else io->regsel=*value;
        return 1;
    }
    if (off!=0x10) return 0;
    uint32_t reg=io->regsel;
    if (input) {
        uint32_t v=0;
        if (reg==0) v=io->id_written ? io->id : (uint32_t)stock_ioapic_id(vcpus)<<24;
        else if (reg==1) v=0x00170011u; /* version 0x11, 24 redirection entries */
        else if (reg==2) v=0;
        else if (reg>=0x10 && reg<0x10+48) v=io->redir[reg-0x10];
        else return 0;
        *value=v;
    } else {
        uint32_t v=*value;
        if (reg==0) { io->id=v; io->id_written=1; }
        else if (reg==1 || reg==2) { /* read-only: ignore writes */ }
        else if (reg>=0x10 && reg<0x10+48) io->redir[reg-0x10]=v;
        else return 0;
    }
    return 1;
}
#endif
