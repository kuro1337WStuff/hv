/** @file The guest's real-time clock: index registers 00h to 0Dh and the
 * century byte 32h behind ports 70h/71h. The guest's writes move this clock
 * only; the machine's own chip is never written (stock_machine_date.h reads it
 * once, before the first guest entry).
 *
 * The bytes are storage, as on the chip: a write stores a byte, a read returns
 * it, and once per second of board time the update adds one second to them in
 * the data mode and hour format register B states then. A change of the mode
 * alone converts nothing. The update is made up for at the next access, so no
 * exit pays for a clock nobody reads.
 *
 * Source of the register rules: Motorola MC146818A data sheet, physical pp. 11
 * (address map), 12 (Table 3, formats), 13 (divider), 14 (update cycle) and 15
 * to 16 (registers A to D). The century byte is no register of that chip: the
 * board's FADT names it (ACPI 6.6 Table 4.10, physical p. 148), and it is BCD
 * in every data mode because the firmware writes it so (edk2 556dcfb4,
 * PcRtc.c: PcRtcSetTime, PcRtcAcpiTableChangeCallback).
 *
 * Differs from the chip on purpose:
 *  - the century advances with the year, and decides whether a year 00 is a
 *    leap year;
 *  - bytes that are no date are kept and stand still until the guest writes a
 *    date; for the chip the data sheet does not say;
 *  - while UIP is set the bytes read as before the update, not undefined.
 *
 * Not modelled: the alarm (its bytes are storage, AF stays 0), the interrupts
 * for AIE and UIE, the interrupt at once when PIE is set while PF stands, the
 * daylight saving updates of DSE, the square wave, and time bases other than
 * 32.768 kHz: with a divider setting other than 010b the clock stands, but the
 * periodic beat (stock_rtc_tick, stock_uefi.h) goes on.
 *
 * Every function here runs inside the board lock, like the port access or the
 * device sample it belongs to. `now_ns` is the board time of that sample: it
 * never goes back. `edge_ns` is the board time of the clock's next update, cold
 * Q35_RTC_FIRST_EDGE_NS; it belongs to the board (StockPeiPorts.rtc_edge_ns),
 * while the bytes are part of the CMOS memory (Q35LowRam). */
#ifndef HV_Q35_RTC_H
#define HV_Q35_RTC_H
#include "q35_low_ram.h"

enum {
    Q35RtcA = 0x0a, Q35RtcB = 0x0b, Q35RtcC = 0x0c, Q35RtcD = 0x0d, Q35RtcCentury = 0x32,
    Q35RtcSet = 0x80, Q35RtcUie = 0x10, Q35RtcBinary = 0x04, Q35Rtc24Hour = 0x02, /* register B */
    Q35RtcPf = 0x40, Q35RtcUf = 0x10                                               /* register C */
};
/** Time UIP is set before the bytes change: 244 us until the update cycle
 * begins and 1984 us for the cycle (data sheet Table 6, physical p. 15). */
#define Q35_RTC_UIP_NS UINT64_C(2228000)
/** The first update: a date set at board time zero is that of its start. */
#define Q35_RTC_FIRST_EDGE_NS UINT64_C(1000000000)

typedef struct { uint32_t year; uint8_t month, day, hour, minute, second; } Q35RtcDate;

/** Days from 1 March of year -10000 to a date of years 0 to 9999, Gregorian. */
static inline uint32_t q35_rtc_days(uint32_t year, uint32_t month, uint32_t day)
{
    const uint32_t y = year + 10000u - (month <= 2u), of_era = y % 400u;
    return y / 400u * 146097u + of_era * 365u + of_era / 4u - of_era / 100u +
           (153u * (month <= 2u ? month + 9u : month - 3u) + 2u) / 5u + day - 1u;
}

/** The date of a day count; the year is taken modulo 10000. */
static inline void q35_rtc_from_days(uint32_t days, Q35RtcDate *date)
{
    const uint32_t in_era = days % 146097u;
    const uint32_t of_era = (in_era - in_era / 1460u + in_era / 36524u - in_era / 146096u) / 365u;
    const uint32_t of_year = in_era - (of_era * 365u + of_era / 4u - of_era / 100u);
    const uint32_t m = (5u * of_year + 2u) / 153u;
    date->day = (uint8_t)(of_year - (153u * m + 2u) / 5u + 1u);
    date->month = (uint8_t)(m < 10u ? m + 3u : m - 9u);
    date->year = (days / 146097u * 400u + of_era + (date->month <= 2u)) % 10000u;
}

/** One byte in the data mode `binary` or BCD. 0 when it is no number of
 * low..high (high at most 99). */
static inline int q35_rtc_number(uint8_t byte, int binary, unsigned low, unsigned high, uint8_t *number)
{
    const unsigned value = binary ? byte : (byte >> 4) * 10u + (byte & 15u);
    if ((!binary && (byte & 15u) > 9u) || value < low || value > high) return 0;
    *number = (uint8_t)value;
    return 1;
}
static inline uint8_t q35_rtc_byte(unsigned number, int binary)
{
    return (uint8_t)(binary ? number : number / 10u * 16u + number % 10u);
}

/** The date in the clock bytes `reg` (indexes 00h to 09h) under register B
 * `b`. `century` is BCD; 20 stands in for one that is no number.
 * @return 1, or 0 when the bytes are no date; *date is then undefined. */
static inline int q35_rtc_decode(const uint8_t *reg, uint8_t century, uint8_t b, Q35RtcDate *date)
{
    const int binary = (b & Q35RtcBinary) != 0;
    uint8_t year, hundreds;
    if (!q35_rtc_number(reg[0], binary, 0, 59, &date->second) || !q35_rtc_number(reg[2], binary, 0, 59, &date->minute) ||
        !q35_rtc_number(reg[7], binary, 1, 31, &date->day) || !q35_rtc_number(reg[8], binary, 1, 12, &date->month) ||
        !q35_rtc_number(reg[9], binary, 0, 99, &year)) return 0;
    if (b & Q35Rtc24Hour) {
        if (!q35_rtc_number(reg[4], binary, 0, 23, &date->hour)) return 0;
    } else {
        if (!q35_rtc_number(reg[4] & 0x7f, binary, 1, 12, &date->hour)) return 0;
        date->hour = (uint8_t)(date->hour % 12u + (reg[4] & 0x80 ? 12u : 0u));
    }
    if (!q35_rtc_number(century, 0, 0, 99, &hundreds)) hundreds = 20;
    date->year = hundreds * 100u + year;
    const uint32_t m = date->month, y = date->year;
    const uint32_t length = m == 2u ? 28u + (y % 4u == 0 && (y % 100u != 0 || y % 400u == 0)) : 30u + ((m + (m >> 3)) & 1u);
    return date->day <= length;
}

/** Store a date in the clock's bytes and the century byte, in the format of
 * register B `b`. The weekday is not touched. */
static inline void q35_rtc_encode(Q35LowRam *ram, uint8_t b, const Q35RtcDate *date)
{
    const int binary = (b & Q35RtcBinary) != 0;
    ram->cmos[0] = q35_rtc_byte(date->second, binary);
    ram->cmos[2] = q35_rtc_byte(date->minute, binary);
    ram->cmos[4] = b & Q35Rtc24Hour ? q35_rtc_byte(date->hour, binary) :
        (uint8_t)(q35_rtc_byte((date->hour + 11u) % 12u + 1u, binary) | (date->hour >= 12u ? 0x80u : 0u));
    ram->cmos[7] = q35_rtc_byte(date->day, binary);
    ram->cmos[8] = q35_rtc_byte(date->month, binary);
    ram->cmos[9] = q35_rtc_byte(date->year % 100u, binary);
    ram->cmos[Q35RtcCentury] = q35_rtc_byte(date->year / 100u, 0);
}

/** Registers A (without UIP) and B: the cold values until the guest writes. */
static inline uint8_t q35_rtc_a(const Q35LowRam *ram) { return ram->cmos_written[Q35RtcA] ? ram->cmos[Q35RtcA] : 0x26u; }
static inline uint8_t q35_rtc_b(const Q35LowRam *ram) { return ram->cmos_written[Q35RtcB] ? ram->cmos[Q35RtcB] : 0x02u; }
/** Whether the divider chain runs: DV2 to DV0 = 010b, the 32.768 kHz base. */
static inline int q35_rtc_divides(const Q35LowRam *ram) { return (q35_rtc_a(ram) & 0x70) == 0x20; }

/** Set the clock to a valid date at board time zero, weekday included. Before
 * the first guest entry, on a freshly bound descriptor. */
static inline void q35_rtc_start(Q35LowRam *ram, const Q35RtcDate *date)
{
    q35_rtc_encode(ram, q35_rtc_b(ram), date);
    ram->cmos[6] = (uint8_t)((q35_rtc_days(date->year, date->month, date->day) + 3u) % 7u + 1u); /* Sunday = 1 */
}

/** Make up for the updates that were due up to `now_ns`. With SET the divider
 * goes on and the updates are left out; with the divider held nothing moves. */
static inline void q35_rtc_advance(Q35LowRam *ram, uint64_t *edge_ns, uint64_t now_ns)
{
    const uint64_t second = UINT64_C(1000000000);
    const uint8_t b = q35_rtc_b(ram);
    Q35RtcDate date;
    uint8_t weekday;
    if (!q35_rtc_divides(ram) || now_ns < *edge_ns) return;
    const uint64_t updates = (now_ns - *edge_ns) / second + 1u;
    *edge_ns += updates * second;
    if (b & Q35RtcSet) return;
    ram->cmos[Q35RtcC] |= Q35RtcUf;
    if (!q35_rtc_decode(ram->cmos, ram->cmos[Q35RtcCentury], b, &date)) return;
    const uint64_t seconds = date.hour * 3600u + date.minute * 60u + date.second + updates;
    const uint32_t days = (uint32_t)(seconds / 86400u), of_day = (uint32_t)(seconds % 86400u);
    if (days) {
        q35_rtc_from_days(q35_rtc_days(date.year, date.month, date.day) + days, &date);
        /* A counter of its own: it follows the days, not the date. */
        if (q35_rtc_number(ram->cmos[6], b & Q35RtcBinary, 1, 7, &weekday))
            ram->cmos[6] = (uint8_t)((weekday - 1u + days) % 7u + 1u);
    }
    date.hour = (uint8_t)(of_day / 3600u);
    date.minute = (uint8_t)(of_day / 60u % 60u);
    date.second = (uint8_t)(of_day % 60u);
    q35_rtc_encode(ram, b, &date);
}

/** Whether index `reg` belongs to this clock and not to the CMOS memory. */
static inline int q35_rtc_owns(uint8_t reg) { return reg <= Q35RtcD || reg == Q35RtcCentury; }

/** Read register `reg` of the clock (q35_rtc_owns) at board time `now_ns`. A
 * read of register C clears its flags. */
static inline uint8_t q35_rtc_read(Q35LowRam *ram, uint64_t *edge_ns, uint8_t reg, uint64_t now_ns)
{
    q35_rtc_advance(ram, edge_ns, now_ns);
    const uint8_t b = q35_rtc_b(ram);
    switch (reg) {
    case Q35RtcA:
        return (uint8_t)(q35_rtc_a(ram) | (q35_rtc_divides(ram) && !(b & Q35RtcSet) &&
                                           *edge_ns - now_ns <= Q35_RTC_UIP_NS ? 0x80u : 0u));
    case Q35RtcB: return b;
    case Q35RtcC: {
        /* IRQF: a flag whose enable bit, at the same place in B, is set. */
        const uint8_t flags = ram->cmos[Q35RtcC];
        ram->cmos[Q35RtcC] = 0;
        return (uint8_t)(flags | (flags & b ? 0x80u : 0u));
    }
    case Q35RtcD: return 0x80; /* VRT: the memory and the time are valid */
    default: return ram->cmos[reg];
    }
}

/** Write register `reg` of the clock (q35_rtc_owns) at board time `now_ns`.
 * UIP, bit 7 of the seconds and registers C and D are read-only. SET clears
 * UIE. The first update after the divider was held comes half a second after
 * its release. */
static inline void q35_rtc_write(Q35LowRam *ram, uint64_t *edge_ns, uint8_t reg, uint8_t value, uint64_t now_ns)
{
    q35_rtc_advance(ram, edge_ns, now_ns);
    if (reg == Q35RtcC || reg == Q35RtcD) return;
    const int held = !q35_rtc_divides(ram);
    if (reg == 0 || reg == Q35RtcA) value &= 0x7f;
    if (reg == Q35RtcB && (value & Q35RtcSet)) value &= (uint8_t)~Q35RtcUie;
    ram->cmos[reg] = value;
    ram->cmos_written[reg] = 1;
    if (held && q35_rtc_divides(ram)) *edge_ns = now_ns + UINT64_C(500000000);
}
#endif
