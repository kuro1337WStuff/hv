/** @file What the hypervisor's guest finds at the hidden log port: a 16550A with nothing
 * attached to it.
 *
 * A port that reads as empty is not enough: Windows' serial driver then reports the device
 * as not being a serial port and takes it away, the physical port with it.
 *
 * "p." is a page of the PC16550D data sheet, SNLS378C, Texas Instruments, May 2015. A
 * zeroed IpUart is the state after a reset (p. 19), with the divisor at 0.
 *
 * The limits of the model:
 * - It raises no interrupt. A guest program that opens the port and waits for the transmit
 *   interrupt waits for ever.
 * - IIR indicates two of the four causes of Table 5 (p. 21): received data and THR empty,
 *   not the line status (06h) and not the MODEM status (00h). The receive trigger level
 *   and the timeout are not modelled: one waiting byte is enough.
 * - A looped byte keeps its 8 bits, whatever word length LCR selects.
 * - Leaving loopback sets no delta bit: outside of it MSR reads 0.
 * - No time passes: a byte is gone at once at any divisor. A guest that uses the
 *   transmitter as a character timer (p. 20) sees that.
 * - INS and OUTS at the port are not carried out: ip_port_exit() stops the machine with
 *   "PORT STRING".
 *
 * Pure: no port access and no loop. Host test: lab/tests/ip_uart_test.c. */
#ifndef HV_IP_UART_H
#define HV_IP_UART_H
#include <stdint.h>

/** Registers, as offsets from the base (Table 2, p. 18). Offset 2 reads IIR and writes
 * FCR. */
enum { IpUartData = 0, IpUartIer = 1, IpUartFcr = 2, IpUartLcr = 3, IpUartMcr = 4, IpUartLsr = 5, IpUartMsr = 6,
       IpUartScratch = 7, IpUartPorts = 8 };

/** The guest's port. Numbers only. */
typedef struct {
    uint8_t dll, dlm, ier, lcr, mcr, scr;
    uint8_t msr;          /**< as it reads */
    uint8_t fifo;         /**< FCR bit 0: the FIFOs are on */
    uint8_t thre;         /**< the THR empty cause has not been read or has come again */
    uint8_t overrun;      /**< LSR bit 1 */
    uint8_t first, count; /**< the received bytes, the oldest at rx[first] */
    uint8_t rx[16];
} IpUart;

/** One access of one byte. Every register and every value has an answer.
 * @param u    the guest's port.
 * @param reg  offset from the base; bits 2:0 count.
 * @param in   1: a read, *byte receives the value; 0: a write of *byte.
 * @param byte not changed by a write. */
static inline void ip_uart_access(IpUart *u, unsigned reg, int in, uint8_t *byte)
{
    const uint8_t value = in ? 0 : *byte;
    const int dlab = u->lcr & 0x80; /* offsets 0 and 1 are the divisor latches (pp. 18, 20) */
    switch (reg & 7) {
    case IpUartData:
        if (dlab) {
            if (in) *byte = u->dll; else u->dll = value;
        } else if (in) { /* RBR */
            *byte = 0;
            if (u->count) {
                *byte = u->rx[u->first];
                u->first = (uint8_t)((u->first + 1) & 15);
                --u->count;
            }
        } else { /* THR. The byte has left at once, so THR is empty again (pp. 21, 22) */
            u->thre = 1;
            if (!(u->mcr & 0x10)) return; /* out of the pin, to nobody */
            /* Loopback: "data that is transmitted is immediately received" (p. 23). */
            /* The FIFO holds 16 bytes (p. 1). */
            if (u->count < (u->fifo ? 16 : 1)) u->rx[(u->first + u->count++) & 15] = value;
            else { /* overrun: a full FIFO keeps what it has, a single register is overwritten (p. 21) */
                u->overrun = 1;
                if (!u->fifo) u->rx[u->first] = value;
            }
        }
        return;
    case IpUartIer:
        if (dlab) {
            if (in) *byte = u->dlm; else u->dlm = value;
        } else if (in) *byte = u->ier;
        else {
            if (value & 2 & ~u->ier) u->thre = 1; /* enabled while THR is empty (p. 22, bit 5) */
            u->ier = value & 0x0f;                /* bits 7:4 "are always logic 0" (p. 23) */
        }
        return;
    case IpUartFcr:
        if (in) { /* IIR (pp. 21, 23): received data before THR empty, only what IER enables */
            uint8_t id = 0x01;
            if ((u->ier & 1) && u->count) id = 0x04;
            else if ((u->ier & 2) && u->thre) {
                id = 0x02;
                u->thre = 0; /* reading it takes this cause back (p. 21) */
            }
            *byte = (uint8_t)(id | (u->fifo ? 0xc0 : 0));
        } else { /* FCR (p. 22). The other bits are programmed only together with bit 0. */
            const uint8_t fifo = value & 1;
            if (fifo != u->fifo) {
                u->fifo = fifo;
                u->count = 0; /* a change of mode clears the FIFOs */
                u->thre = 1;  /* "immediate, if it is enabled" (p. 16) */
            }
            if (fifo && (value & 2)) u->count = 0;
        }
        return;
    case IpUartLcr:
        if (in) *byte = u->lcr; else u->lcr = value;
        return;
    case IpUartMcr:
        if (in) *byte = u->mcr;
        else {
            /* In loopback CTS is RTS, DSR is DTR, RI is OUT 1 and DCD is OUT 2 (p. 24). */
            const uint8_t was = u->msr & 0xf0;
            const uint8_t now = value & 0x10
                ? (uint8_t)((value & 0x02) << 3 | (value & 0x01) << 5 | (value & 0x0c) << 4) : 0;
            /* A delta bit for each line that changed; for RI only when it ends (p. 24). */
            const uint8_t delta = (uint8_t)((((was ^ now) >> 4) & 0x0b) | (((was & ~now) >> 4) & 0x04));
            u->msr = value & 0x10 ? (uint8_t)(now | (u->msr & 0x0f) | delta) : 0;
            u->mcr = value & 0x1f; /* bits 7:5 are 0 (p. 24) */
        }
        return;
    case IpUartLsr:
        if (!in) return; /* for factory testing only (p. 22) */
        /* THRE and TEMT: nothing ever waits to leave (p. 22). Data ready (p. 20). */
        *byte = (uint8_t)(0x60 | (u->overrun ? 0x02 : 0) | (u->count ? 0x01 : 0));
        u->overrun = 0; /* reading LSR takes it back (p. 21) */
        return;
    case IpUartMsr:
        if (!in) return;
        *byte = u->msr;
        u->msr &= 0xf0; /* reading MSR takes the delta bits back (p. 24) */
        return;
    default: /* scratch: holds data, controls nothing (p. 24) */
        if (in) *byte = u->scr; else u->scr = value;
        return;
    }
}
#endif
