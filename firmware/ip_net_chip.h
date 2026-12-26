/** @file What the drivers of the hypervisor's own network port do in the same way, whichever chip it is:
 * the accesses, the record of a port, a bounded wait, and its registers in configuration space. A driver
 * includes this and defines `struct IpNetRings` (ip_net_82574.h, ip_net_aqtion.h).
 *
 * "p." is a physical page of Intel's data sheet 317694 Rev. 3.4 (June 2014). That the command register and
 * the list of capabilities are the same in the function of another maker is from memory: the PCI
 * specifications are not at hand. */
#ifndef HV_IP_NET_CHIP_H
#define HV_IP_NET_CHIP_H
#include <stdint.h>
#include <intrin.h>
#include "ip_clock.h"

/* The accesses are macros, so that a host test can be the chip. */
#ifndef IP_NET_READ
uint32_t ip_mmcfg_read(uint64_t at); /* ip_pci_access.asm */
void ip_mmcfg_write16(uint64_t at, uint32_t value);
#define IP_NET_READ(n, at) (*(const volatile uint32_t *)(uintptr_t)((n)->registers + (at)))
#define IP_NET_WRITE(n, at, value) (*(volatile uint32_t *)(uintptr_t)((n)->registers + (at)) = (value))
#define IP_NET_PCI_READ(config, at) ip_mmcfg_read((config) + (at))
#define IP_NET_PCI_WRITE16(config, at, value) ip_mmcfg_write16((config) + (at), value)
#endif

/** A descriptor: the address of a buffer, and what the driver of the chip says about `rest`. */
typedef struct { volatile uint64_t at, rest; } IpNetPlace;
typedef struct IpNetRings IpNetRings;

typedef struct {
    uint64_t registers; /**< 0: nothing was touched, and ip_net_stop() does nothing */
    uint64_t config;
    IpNetRings *rings;
    const IpClock *clock;
    uint32_t in;       /**< the next place to look at */
    uint32_t out;      /**< the next place to fill */
    uint32_t sent;     /**< the oldest place that the chip may still read; `out`: none */
    uint32_t inside;   /**< 1: the rest of a frame that spans places is still to be dropped */
    uint32_t errors;   /**< frames dropped because the chip marked them as bad */
    uint32_t spans;    /**< dropped, as they did not fit into one place */
    uint32_t lengths;  /**< dropped: empty, or longer than IpNetFrame */
    const char *left;  /**< what the last ip_net_stop() has said */
    uint8_t mac[6];    /**< the card's own address, from its NVM; valid behind a start that succeeded */
#ifdef IP_NET_BOOTS    /* the driver's chip runs a firmware of its own, which ip_net_stop() starts anew */
    const char *boot;  /**< NULL: that firmware runs as behind a boot, or nobody here has touched it. Else why it does
                        *   not; "NOT STARTED": the stop did not come to it. Nothing about the memory: that is `left` */
#endif
} IpNet;

static inline void ip_net_rest(const IpNet *n, uint32_t units)
{
    const uint64_t end = ip_clock_deadline(n->clock, units);
    while (!ip_clock_due(end)) _mm_pause();
}
/** Wait until the bits of a register have a value. All ones is a card that does not answer.
 * @return 0: they did not get it in `units`. */
static inline int ip_net_wait(const IpNet *n, uint32_t at, uint32_t bits, uint32_t value, uint32_t units)
{
    const uint64_t end = ip_clock_deadline(n->clock, units);
    for (;;) {
        const int late = ip_clock_due(end); /* before the reading: one that came after a hold still counts */
        const uint32_t now = IP_NET_READ(n, at);
        if (now != ~0u && (now & bits) == value) return 1;
        if (late) return 0;
        _mm_pause();
    }
}
/** The place of a capability in configuration space, 0 for none. */
static inline uint32_t ip_net_capability(const IpNet *n, uint32_t id)
{
    uint32_t at = IP_NET_PCI_READ(n->config, 0x34) & 0xfc;
    for (unsigned left = 48; left && at >= 0x40; --left) {
        const uint32_t head = IP_NET_PCI_READ(n->config, at);
        if ((head & 0xff) == id) return at;
        at = head >> 8 & 0xfc;
    }
    return 0;
}
/** Set the function's command register: memory on, I/O off, the legacy interrupt off (p. 264), and
 * transfers of its own on or off. The two bits for reporting errors stay.
 * @return 0: it does not read back so. */
static inline int ip_net_command(const IpNet *n, uint32_t master)
{
    const uint32_t old = IP_NET_PCI_READ(n->config, 4), set = 0x402 | (master ? 4 : 0);
    IP_NET_PCI_WRITE16(n->config, 4, (old & 0x140) | set);
    return (IP_NET_PCI_READ(n->config, 4) & 0x407) == set;
}
#endif
