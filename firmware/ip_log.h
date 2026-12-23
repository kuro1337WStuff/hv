/** @file The hypervisor's log: one port, described by a record, and a ring in its own
 * memory that keeps the last text.
 *
 * The port is a UART of the 16450 and 16550 kind. "p." is a page of the PC16550D data
 * sheet, SNLS378C, Texas Instruments, May 2015. The record holds numbers only: it is
 * copied with the image, and no variable may hold an address inside it (ip_image.h).
 *
 * The port accesses are macros, so that a host test can be the UART:
 * lab/tests/ip_log_test.c. */
#ifndef HV_IP_LOG_H
#define HV_IP_LOG_H
#include <stdint.h>
#include <intrin.h>

#ifndef IP_LOG_IN
#define IP_LOG_IN(port) __inbyte(port)
#define IP_LOG_OUT(port, value) __outbyte(port, value)
#endif

/** Registers, as offsets from the base (Table 2, p. 18). */
enum { IpUartData = 0, IpUartIer = 1, IpUartFcr = 2, IpUartLcr = 3, IpUartMcr = 4, IpUartLsr = 5, IpUartScratch = 7,
       IpUartPorts = 8 };
/** Where the port was found. */
typedef enum { IpLogNowhere, IpLogLegacy /**< 3F8h, and a UART answered */ } IpLogFound;
enum {
    IpLogRing = 16384, /**< a power of two */
    /** Polls for one character. At 115200 baud a character takes 87 us; a poll is a port
     * access. A count and not a time: it ends also where no clock advances. */
    IpLogPolls = 1000000
};

typedef struct {
    uint16_t base;     /**< first port */
    uint8_t ports;     /**< how many; 0: no port, the text goes to the ring only */
    uint8_t found;     /**< IpLogFound */
    uint8_t stuck;     /**< the transmitter did not take the last character */
    uint32_t lost;     /**< characters that did not reach the port */
    uint32_t written;  /**< characters ever put into the ring; its next place, modulo its size */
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

/** Find the port and set it up: 115200 baud, divisor 1 of 16 x the rate at 1.8432 MHz
 * (p. 17), eight bits, no parity, one stop bit (p. 20), no interrupts, FIFOs on and empty
 * (p. 22), DTR and RTS on (p. 23).
 * @param log zeroed.
 * @return NULL, or "NO LOG PORT": the text goes to the ring only. */
static inline const char *ip_log_open(IpLog *log)
{
    const uint16_t base = 0x3f8;
    if (!ip_log_uart(base)) return "NO LOG PORT";
    IP_LOG_OUT(base + IpUartLcr, 0x03);
    IP_LOG_OUT(base + IpUartIer, 0x00);
    IP_LOG_OUT(base + IpUartLcr, 0x83);
    IP_LOG_OUT(base + IpUartData, 0x01);
    IP_LOG_OUT(base + IpUartIer, 0x00);
    IP_LOG_OUT(base + IpUartLcr, 0x03);
    IP_LOG_OUT(base + IpUartFcr, 0x07);
    IP_LOG_OUT(base + IpUartMcr, 0x03);
    log->base = base;
    log->ports = IpUartPorts;
    log->found = IpLogLegacy;
    return 0;
}

/** Wait until a bit of LSR is set: 20h THRE, "ready to accept a new character", or 40h
 * TEMT, the last one has left (p. 22). A transmitter that did not answer once is asked
 * only once from then on, so that it cannot hold every exit up.
 * @return 0 if it did not come. */
static inline int ip_log_ready(IpLog *log, uint8_t bit)
{
    for (unsigned n = log->stuck ? 1 : IpLogPolls; n; --n) {
        if (IP_LOG_IN((uint16_t)(log->base + IpUartLsr)) & bit) { log->stuck = 0; return 1; }
        _mm_pause();
    }
    log->stuck = 1;
    return 0;
}

/** Write text. Carriage return and line feed are the caller's. */
static inline void ip_log_text(IpLog *log, const char *text)
{
    for (; *text; ++text) {
        log->ring[log->written++ & (IpLogRing - 1)] = *text;
        if (!log->ports) continue;
        if (ip_log_ready(log, 0x20)) IP_LOG_OUT(log->base, (uint8_t)*text);
        else ++log->lost;
    }
}

/** Write a value as 16 hexadecimal digits. */
static inline void ip_log_hex(IpLog *log, uint64_t value)
{
    char text[17];
    for (unsigned i = 0; i < 16; ++i) text[i] = "0123456789ABCDEF"[value >> (60 - 4 * i) & 15];
    text[16] = 0;
    ip_log_text(log, text);
}

/** Before a reset: it would cut the end of the last line. */
static inline void ip_log_drain(IpLog *log)
{
    if (log->ports) (void)ip_log_ready(log, 0x40);
}
#endif
