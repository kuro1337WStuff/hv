/** @file The date in the clock chip of the machine the board runs on.
 *
 * The chip holds local time or UTC, as the machine's owner set it up, and does
 * not say which. The numbers go to the guest as they are, so the guest sees
 * what it would see on this machine without the hypervisor.
 *
 * The chip and not UEFI GetTime(): both give the same numbers, but the chip can
 * be read directly before board time zero, after ExitBootServices, and needs no
 * other clock to carry the date across the start of the board. A machine
 * without the chip at ports 70h/71h (ACPI 6.6 Table 5.11, "CMOS RTC Not
 * Present", physical p. 196) has no date here; there GetTime() would have one.
 *
 * Register rules: Motorola MC146818A data sheet, physical pp. 12 (formats), 14
 * (update cycle) and 15 to 16 (registers A, B, D). */
#ifndef HV_STOCK_MACHINE_DATE_H
#define HV_STOCK_MACHINE_DATE_H
#include "q35_rtc.h"

/** The machine's ports; a host test supplies a chip of its own. */
typedef struct {
    void *context;
    uint8_t (*in8)(void *context, uint16_t port);
    void (*out8)(void *context, uint16_t port, uint8_t value);
} StockMachinePorts;

/** What was read last, for the line of a refused date. */
typedef struct {
    uint8_t reg[10];  /* indexes 00h to 09h; the alarm bytes 1, 3, 5 are not read and 0 */
    uint8_t a, b, d;
} StockMachineClock;

enum {
    /** Reads of register A, over all readings, before an update that does not
     * end is given up. One read is three port accesses and UIP is set for less
     * than 3 ms, so this outlasts an update when an access takes 20 ns or more.
     * A count and not a time: it ends also when no clock advances. */
    StockMachineUipReads = 50000,
    /** Whole readings that an update may spoil, one after the other. */
    StockMachineReadings = 4
};

/** Select an index and read it. Bit 7 of port 70h masks the machine's NMI: it
 * is kept as it reads back, as the firmware's driver does (edk2 556dcfb4,
 * PcRtc.c: IoRtcRead). */
static inline uint8_t stock_machine_reg(const StockMachinePorts *io, uint8_t index)
{
    io->out8(io->context, 0x70, (uint8_t)(index | (io->in8(io->context, 0x70) & 0x80)));
    return io->in8(io->context, 0x71);
}

/** Read the machine's date once, outside an update cycle: UIP is clear before
 * and after the bytes, and the seconds have not changed. Any update in between
 * would have changed them. Port 71h is never written, and register C is not
 * read because that would clear its flags.
 * Call on the only processor that uses these ports, after ExitBootServices.
 * @param seen receives the bytes as they were read.
 * @param date receives the date, in the years 2000 to 2099: the chip has two
 *        digits, and where a machine keeps its century only its FADT says. The
 *        date is that of the start of the running second, so up to one second
 *        behind.
 * @return NULL, or why there is no date: "UPDATE" (UIP does not clear, or every
 *         reading met an update), "BATTERY" (VRT is clear) or "VALUE" (the
 *         bytes are no date); *date is then undefined. */
static inline const char *stock_machine_date(const StockMachinePorts *io, StockMachineClock *seen, Q35RtcDate *date)
{
    static const uint8_t bytes[] = {0, 2, 4, 6, 7, 8, 9};
    unsigned polls = 0;
    for (unsigned i = 0; i < 10; ++i) ((volatile uint8_t *)seen->reg)[i] = 0;
    seen->b = stock_machine_reg(io, Q35RtcB);
    seen->d = stock_machine_reg(io, Q35RtcD);
    for (unsigned reading = 0; reading < StockMachineReadings; ++reading) {
        while ((seen->a = stock_machine_reg(io, Q35RtcA)) & 0x80)
            if (++polls >= StockMachineUipReads) return "UPDATE";
        for (unsigned i = 0; i < sizeof bytes; ++i) seen->reg[bytes[i]] = stock_machine_reg(io, bytes[i]);
        seen->a = stock_machine_reg(io, Q35RtcA);
        if ((seen->a & 0x80) || stock_machine_reg(io, 0) != seen->reg[0]) continue;
        if (!(seen->d & 0x80)) return "BATTERY";
        return q35_rtc_decode(seen->reg, 0x20, seen->b, date) ? 0 : "VALUE";
    }
    return "UPDATE";
}
#endif
