/** @file The hypervisor's log port, hidden from its guest: the I/O permission map, and
 * the answer to an access. Every other port is the guest's, without an exit.
 *
 * The guest finds what a machine without the device shows: a read gives ones, a write
 * does nothing.
 *
 * Page numbers are physical pages of the APM volumes 1-5 PDF (24593 r3.46). Pure. NULL
 * is success, everything else the name of a stop. Host test: lab/tests/ip_port_test.c. */
#ifndef HV_IP_PORT_H
#define HV_IP_PORT_H
#include <stdint.h>
#include "stock_exit_ioio.h" /* StockIoio, stock_ioio_decode */

/** The map: 64K + 3 bits, "two 4-Kbyte pages, and the first three bits of a third"
 * (p. 1000). The last three are for an access that runs over port FFFFh. */
enum { IpIopmBytes = 0x3000 };

/** Build the map: a set bit exits (p. 1001).
 * @param map   IpIopmBytes bytes of the hypervisor's own block, 4 KiB aligned.
 * @param first first hidden port.
 * @param ports how many; 0 hides none. */
static inline void ip_iopm_build(uint8_t *map, uint16_t first, uint32_t ports)
{
    volatile uint8_t *fill = map; /* volatile: no memset call without a C runtime */
    for (unsigned i = 0; i < IpIopmBytes; ++i) fill[i] = 0;
    for (uint32_t port = first; port < (uint32_t)first + ports; ++port) map[port >> 3] |= (uint8_t)(1u << (port & 7));
}

/** Answer an IOIO exit (EXITCODE 7Bh). The processor has made the checks of IOPL and
 * of the TSS before the exit (p. 1001).
 * @param info1 EXITINFO1.
 * @param rax   the guest's RAX; changed by a read only, and as IN changes it: 8 and 16
 *              bits leave the rest, 32 bits clear the upper half (vol. 1, p. 69).
 * @return NULL: go on at EXITINFO2. A name of stock_ioio_decode(); "PORT NOT HIDDEN":
 *         the map let this access pass, or should have; "PORT ACROSS THE EDGE": some of
 *         its bytes are the guest's; "PORT STRING": INS or OUTS, which reads or writes
 *         the guest's memory. RAX is unchanged then. */
static inline const char *ip_port_exit(uint64_t info1, uint16_t first, uint32_t ports, uint64_t *rax)
{
    StockIoio io;
    const char *stop = stock_ioio_decode(info1, &io);
    if (stop) return stop;
    const uint32_t end = (uint32_t)first + ports, last = (uint32_t)io.port + io.bytes;
    if (last <= first || io.port >= end) return "PORT NOT HIDDEN";
    if (io.port < first || last > end) return "PORT ACROSS THE EDGE";
    if (io.string) return "PORT STRING";
    if (!io.in) return 0;
    *rax = io.bytes == 4 ? 0xffffffffu : *rax | (io.bytes == 2 ? 0xffffu : 0xffu);
    return 0;
}
#endif
