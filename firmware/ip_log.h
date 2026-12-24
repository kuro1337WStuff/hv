/** @file The hypervisor's log: one port, described by a record, and a ring in its own
 * memory that keeps the last text.
 *
 * The port is a UART of the 16450 and 16550 kind. "p." is a page of the PC16550D data
 * sheet, SNLS378C, Texas Instruments, May 2015. The record holds numbers only: it is
 * copied with the image, and no variable may hold an address inside it (ip_image.h).
 *
 * The guest does not get the port. It gets the model of ip_uart.h, which starts with what
 * the firmware left in the registers.
 *
 * A port whose LSR reads FFh does not answer: it is gone, for instance because an operating
 * system took the device away. (A port that was set up here, with parity off (p. 20), has
 * no parity error to show in bit 2.) The text stays in the ring and counts as lost, and
 * the port is asked once for each character. When it answers again it is set up as at the
 * start, and "HV:IP:LOG:BACK:LOST=" with the count since the start goes out on its own
 * line.
 *
 * A port that was reset in between, for instance switched off and on again, answers, but
 * with LCR 0 (p. 19) instead of what ip_log_setup() wrote, and without its divisor. LCR
 * is therefore read at the start of each text, and another value is treated like FFh: the
 * port is set up again and the same line goes out, with LOST=0 if no character was missed.
 * A reset in the middle of a text is noticed with the next one only; the rest of that text
 * is not counted. LCR is not read while the transmitter is stuck: a port that reads 00h
 * everywhere would be set up again, and waited for, at every text.
 *
 * The ports of a PCI card can become another device's. Who can find that out
 * (ip_pci_way.h) sets `by_way`: a port that is gone is then neither read nor written here.
 *
 * The port accesses are macros, so that a host test can be the UART:
 * lab/tests/ip_log_test.c. */
#ifndef HV_IP_LOG_H
#define HV_IP_LOG_H
#include <stdint.h>
#include <intrin.h>
#include "ip_uart.h" /* IpUart, and the register offsets */

#ifndef IP_LOG_IN
#define IP_LOG_IN(port) __inbyte(port)
#define IP_LOG_OUT(port, value) __outbyte(port, value)
#endif

/** Is there a port? */
typedef enum {
    IpLogNowhere,
    IpLogLegacy, /**< a UART answered at the ports the caller of ip_log_open() named */
    IpLogCard    /**< and they are those of a PCI card: written by the caller afterwards */
} IpLogFound;
enum {
    IpLogRing = 16384, /**< a power of two */
    /** Polls for one character. At 115200 baud a character takes 87 us; a poll is a port
     * access. A count and not a time: it ends also where no clock advances. */
    IpLogPolls = 1000000
};

typedef struct {
    uint16_t base;     /**< first port */
    uint16_t divisor;  /**< of the baud rate, for every set-up of the port */
    uint8_t ports;     /**< how many; 0: no port, the text goes to the ring only */
    uint8_t found;     /**< IpLogFound */
    uint8_t stuck;     /**< the transmitter did not take the last character */
    uint8_t gone;      /**< LSR read FFh or LCR had changed, and the port has not been set up since */
    uint8_t by_way;    /**< only ip_pci_log_way() sets a port that is gone up again */
    uint8_t bytes;     /**< ip_log_put() was the last to use the port */
    /** Characters that did not reach the port, at least: a set-up clears the transmit FIFO
     * (p. 22), and a character still in it is not counted. */
    uint32_t lost;
    uint32_t written;  /**< characters ever put into the ring; its next place, modulo its size */
    IpUart guest;      /**< what the guest finds at these ports */
    char ring[IpLogRing];
} IpLog;

/** Does a UART answer at these ports? Two values have to stay in the scratch register,
 * "to hold data temporarily" (p. 24), and IER bits 7:4, "always logic 0" (p. 23), have to
 * read so in between: a bus that floats gives ones, one that keeps its last value gives
 * that. LCR and the scratch register are put back. */
static inline int ip_log_uart(uint16_t base)
{
    if (IP_LOG_IN((uint16_t)(base + IpUartLsr)) == 0xff) return 0;
    const uint8_t lcr = IP_LOG_IN((uint16_t)(base + IpUartLcr)), old = IP_LOG_IN((uint16_t)(base + IpUartScratch));
    int answers = 1;
    IP_LOG_OUT((uint16_t)(base + IpUartLcr), (uint8_t)(lcr & 0x7f)); /* DLAB clear: offset 1 is IER (p. 20) */
    for (unsigned i = 0; i < 2; ++i) {
        const uint8_t value = i ? 0x55 : 0xaa;
        IP_LOG_OUT((uint16_t)(base + IpUartScratch), value);
        if (IP_LOG_IN((uint16_t)(base + IpUartIer)) & 0xf0) answers = 0;
        if (IP_LOG_IN((uint16_t)(base + IpUartScratch)) != value) answers = 0;
    }
    IP_LOG_OUT((uint16_t)(base + IpUartScratch), old);
    IP_LOG_OUT((uint16_t)(base + IpUartLcr), lcr);
    return answers;
}

/** Set the port up: the baud rate of `divisor`, eight bits, no parity, one stop bit
 * (p. 20), no interrupts (p. 23), FIFOs on and empty (p. 22), DTR and RTS on (p. 23).
 * Divisor 1 is 115200 baud by the formula of p. 17 at 1.8432 MHz. It is outside the
 * sheet: p. 17 names divisors from 2 and Table 4 (p. 19) has no 115200. Not tried on a
 * real UART. */
static inline void ip_log_setup(uint16_t base, uint16_t divisor)
{
    IP_LOG_OUT((uint16_t)(base + IpUartLcr), 0x03);
    IP_LOG_OUT((uint16_t)(base + IpUartIer), 0x00);
    IP_LOG_OUT((uint16_t)(base + IpUartLcr), 0x83);
    IP_LOG_OUT((uint16_t)(base + IpUartData), (uint8_t)divisor);
    IP_LOG_OUT((uint16_t)(base + IpUartIer), (uint8_t)(divisor >> 8));
    IP_LOG_OUT((uint16_t)(base + IpUartLcr), 0x03);
    IP_LOG_OUT((uint16_t)(base + IpUartFcr), 0x07);
    IP_LOG_OUT((uint16_t)(base + IpUartMcr), 0x03);
}

/** Read the registers into the guest's model, before anything is changed: LCR, IER, MCR,
 * the scratch register, the divisor behind DLAB (p. 18), and whether the FIFOs are on,
 * which IIR bits 7:6 say (p. 23). LCR is put back. A received byte is not taken over. */
static inline void ip_log_take(IpUart *u, uint16_t base)
{
    u->lcr = IP_LOG_IN((uint16_t)(base + IpUartLcr));
    u->fifo = (IP_LOG_IN((uint16_t)(base + IpUartFcr)) & 0xc0) == 0xc0;
    uint8_t modem = IP_LOG_IN((uint16_t)(base + IpUartMcr));
    ip_uart_access(u, IpUartMcr, 0, &modem); /* and MSR, if the firmware left loopback on */
    u->msr &= 0xf0;
    u->scr = IP_LOG_IN((uint16_t)(base + IpUartScratch));
    IP_LOG_OUT((uint16_t)(base + IpUartLcr), (uint8_t)(u->lcr & 0x7f));
    u->ier = IP_LOG_IN((uint16_t)(base + IpUartIer)) & 0x0f;
    IP_LOG_OUT((uint16_t)(base + IpUartLcr), (uint8_t)(u->lcr | 0x80));
    u->dll = IP_LOG_IN((uint16_t)(base + IpUartData));
    u->dlm = IP_LOG_IN((uint16_t)(base + IpUartIer));
    IP_LOG_OUT((uint16_t)(base + IpUartLcr), u->lcr);
    u->thre = 1;
}

/** Ask the port for a UART, take its registers over for the guest and set it up
 * (ip_log_setup()).
 * @param log     zeroed.
 * @param base    first port: 3F8h of a PC's first serial port, or what ip_log_pci_find()
 *                found.
 * @param divisor of the baud rate, as for ip_log_setup().
 * @param ports   how many ports belong to the UART.
 * @return NULL, or "NO LOG PORT": no UART answers, the text goes to the ring only. */
static inline const char *ip_log_open(IpLog *log, uint16_t base, uint16_t divisor, uint8_t ports)
{
    if (!ip_log_uart(base)) return "NO LOG PORT";
    ip_log_take(&log->guest, base);
    ip_log_setup(base, divisor);
    log->base = base;
    log->divisor = divisor;
    log->ports = ports;
    log->found = IpLogLegacy;
    return 0;
}

/** Wait until a bit of LSR is set: 20h THRE, "ready to accept a new character", or 40h
 * TEMT, the last one has left (p. 22). A transmitter that did not answer once is asked
 * only once from then on, so that it cannot hold every exit up. FFh ends the wait at once
 * and marks the port as gone: it has every bit set.
 * @return 0 if the bit did not come. */
static inline int ip_log_ready(IpLog *log, uint8_t bit)
{
    for (unsigned n = log->stuck ? 1 : IpLogPolls; n; --n) {
        const uint8_t lsr = IP_LOG_IN((uint16_t)(log->base + IpUartLsr));
        if (lsr == 0xff) { log->gone = 1; return 0; }
        if (lsr & bit) { log->stuck = 0; return 1; }
        _mm_pause();
    }
    log->stuck = 1;
    return 0;
}

/** One character: into the ring, and to the port if that takes it. */
static inline void ip_log_char(IpLog *log, char c)
{
    log->ring[log->written++ & (IpLogRing - 1)] = c;
    if (!log->ports) return;
    if (!log->gone && ip_log_ready(log, 0x20)) IP_LOG_OUT(log->base, (uint8_t)c);
    else ++log->lost;
}

/** @param text receives 16 hexadecimal digits and a zero. */
static inline void ip_log_digits(uint64_t value, char text[17])
{
    for (unsigned i = 0; i < 16; ++i) text[i] = "0123456789ABCDEF"[value >> (60 - 4 * i) & 15];
    text[16] = 0;
}

/** The port answers again: set it up. ip_log_missed() has to follow. */
static inline void ip_log_again(IpLog *log)
{
    ip_log_setup(log->base, log->divisor);
    log->gone = 0;
    log->stuck = 0;
}
/** Say how much the port missed. One that goes again in the middle of the line gets the whole
 * line the next time. */
static inline void ip_log_missed(IpLog *log)
{
    char digits[17];
    ip_log_digits(log->lost, digits);
    for (const char *t = "\r\nHV:IP:LOG:BACK:LOST="; *t; ++t) ip_log_char(log, *t);
    for (const char *t = digits; *t; ++t) ip_log_char(log, *t);
    ip_log_char(log, '\r');
    ip_log_char(log, '\n');
}

/** Write text. Carriage return and line feed are the caller's. Behind bytes that are no text it
 * begins with a line end of its own: whoever reads the log finds a line by its beginning. */
static inline void ip_log_text(IpLog *log, const char *text)
{
    if (log->bytes) {
        log->bytes = 0;
        ip_log_text(log, "\r\n");
    }
    /* 03h is the LCR of ip_log_setup(). */
    if (log->ports && !log->gone && !log->stuck && IP_LOG_IN((uint16_t)(log->base + IpUartLcr)) != 0x03)
        log->gone = 1;
    for (; *text; ++text) {
        if (log->gone && !log->by_way && IP_LOG_IN((uint16_t)(log->base + IpUartLsr)) != 0xff) {
            ip_log_again(log);
            ip_log_missed(log);
        }
        ip_log_char(log, *text);
    }
}

/** Write a value as 16 hexadecimal digits. */
static inline void ip_log_hex(IpLog *log, uint64_t value)
{
    char text[17];
    ip_log_digits(value, text);
    ip_log_text(log, text);
}

/* ---- bytes that are no text (ip_order.h): never in the ring, and never with a wait ---- */
/** Take what has come in. A port that has come back is set up again, as for a text.
 * @return how many bytes, at most `most`. */
static inline unsigned ip_log_in(IpLog *log, uint8_t *to, unsigned most)
{
    unsigned n = 0;
    if (!log->ports) return 0;
    if (!log->gone && !log->stuck && IP_LOG_IN((uint16_t)(log->base + IpUartLcr)) != 0x03) log->gone = 1;
    if (log->gone && log->by_way) return 0;
    while (n < most) {
        const uint8_t lsr = IP_LOG_IN((uint16_t)(log->base + IpUartLsr));
        if (lsr == 0xff) { log->gone = 1; break; }
        if (log->gone) {
            ip_log_again(log);
            ip_log_missed(log);
            break;
        }
        if (!(lsr & 1)) break; /* data ready: also as long as the FIFO has more (p. 20) */
        to[n++] = IP_LOG_IN(log->base);
    }
    return n;
}
/** How many bytes the port can keep: a FIFO has 16 places (p. 1), and IIR bits 7:6 say that there is
 * one (p. 23). */
static inline unsigned ip_log_places(const IpLog *log)
{
    return (IP_LOG_IN((uint16_t)(log->base + IpUartFcr)) & 0xc0) == 0xc0 ? 16 : 1;
}
/** How many bytes the port takes now. THRE says that the FIFO is empty (p. 22). */
static inline unsigned ip_log_room(IpLog *log)
{
    if (!log->ports || log->gone) return 0;
    const uint8_t lsr = IP_LOG_IN((uint16_t)(log->base + IpUartLsr));
    if (lsr == 0xff) log->gone = 1;
    if (log->gone || !(lsr & 0x20)) return 0;
    return ip_log_places(log);
}
/** One byte, for which ip_log_room() has found the place. */
static inline void ip_log_put(IpLog *log, uint8_t byte)
{
    IP_LOG_OUT(log->base, byte);
    log->bytes = 1;
}

/** Before a reset: it would cut the end of the last line. */
static inline void ip_log_drain(IpLog *log)
{
    if (log->ports && !log->gone) (void)ip_log_ready(log, 0x40);
}
#endif
