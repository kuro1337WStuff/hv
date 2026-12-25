/** @file Driver of the hypervisor's own network port for one chip, the Intel 82574L: polled, one ring to
 * receive and one to send. Another chip gets another header with the same eight functions; the build
 * chooses one of them.
 *
 * "p." is a physical page of Intel's data sheet 317694 Rev. 3.4 (June 2014), "SU p." one of the
 * specification update 320709 Rev. 4.1 (February 2020).
 *
 * What the caller gives to ip_net_start(), and for how long:
 *  - the function's page in configuration space, 4 KiB, and the first IpNetRegisters bytes behind BAR 0
 *    (ip_net_registers()), both mapped uncached: ip_host_map() with IpMapWrite | IpMapUncached. All
 *    accesses are of 32 bits (p. 290), except those to configuration space;
 *  - IpNetRings, zeroed or not: contiguous, on a page boundary, mapped one to one, and write-back. The order
 *    of a descriptor and its frame, and of a descriptor and the tail, rests on that type: no load passes an
 *    earlier load, and no store an earlier one, the uncached ones included (AMD APM vol. 2, 24593 Rev. 3.46,
 *    physical p. 665, rules a and g). From write-combining memory a frame could be read before its DD (rule b).
 *    The chip is told to snoop (p. 317). No other address is ever given to it;
 *  - an open way to memory: every bridge above lets through what the card starts, before the start. The chip
 *    fetches descriptors as soon as there are any (p. 145). If a request comes back as unsupported or aborted, it
 *    also reports a completion time-out, which "can bring down the operating system" (SU p. 18, erratum 16). That
 *    a closed bridge answers so is from memory. See ip_net_above.h;
 *  - a measured clock (ip_clock.h).
 * All of it from ip_net_start() until ip_net_stop() has returned NULL, also if the start failed.
 * Nobody else may use the port: the firmware's driver has left it, and the guest does not reach it.
 * One processor at a time; there is no lock here.
 *
 * What is switched off:
 *  - interrupts three times: every cause masked (p. 329), the legacy message by bit 10 of the command
 *    register (p. 264), which speaks of legacy messages only, so MSI and MSI-X by their own bits (p. 272,
 *    273). P. 273 forbids a device driver to write the MSI-X bit to mask a request, and leaves it to the
 *    system's configuration software. Here nobody else configures the function, and the bit is cleared once,
 *    for good. ICR is never read (SU p. 16);
 *  - offloads, VLAN stripping, flow control, frames above 1522 bytes, more than one queue;
 *  - Wake on LAN (p. 270, 371, 372). A reset loads WUC.APME from the NVM again, so ip_net_stop() does it too;
 *  - ASPM at the chip's end of the link: SU p. 22, errata 24 and 25. Erratum 20 (SU p. 20) asks for L0s
 *    off at the port above. It was reported for ports of Intel's 5 Series chipset; the failures "do not occur
 *    on all PCIe switch ports". That port is not the driver's: the caller sees to it with ip_net_l0s()
 *    (ip_net_above.h).
 * What stays as it was found: the PCIe completion time-out of 21 to 42 ms (GCR bit 31, p. 316), which is on
 * unless somebody has switched it off. Where a completion may take longer than 21 ms the chip sends its request
 * again, and SU p. 12 asks for the time-out to be off. Whether a PC is such a system has not been measured.
 * What gets in: the card's own address and broadcast (for ARP). Entry 15 of the filter is only the
 * manageability firmware's to write (p. 206, 345) and outlives a reset; if it holds an address, frames for that
 * one may come too, and the caller drops them by their destination (ip_udp.h).
 *
 * What an earlier driver may have left, because the chip's reset does not reach it (p. 65, 66, 299):
 *  - put right here: configuration space, the sizes of the packet buffers, and in the PHY its two bias
 *    settings and the bits that keep a link down or pretend one;
 *  - left alone: the lamps, and what the PHY offers to its partner, its crossover and its energy detection
 *    (p. 392 to 406). They can make a link slower, or impossible with a partner that does not fit.
 *
 * The manageability firmware is not configured from here, as MANC "should not be written by the host"
 * (p. 374). A card where it receives is refused: the port would not be ours alone.
 *
 * Reception ends by a reset only: clearing RCTL.EN while a frame comes in can hang the receiver (SU p. 19).
 *
 * Bounded: each wait has an end by the clock and a name. A cable without a partner is no failure of the
 * start; see ip_net_up(). Host test with a model of the chip: lab/tests/ip_net_82574_test.c. What that model
 * and a virtual card cannot show: the PHY and its negotiation, ASPM and the errata, an NVM's contents. */
#ifndef HV_IP_NET_82574_H
#define HV_IP_NET_82574_H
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

enum {
    IpNetPlaces = 16,       /**< descriptors of a ring: a multiple of 8 (p. 147). One stays empty (p. 146) */
    IpNetBuffer = 2048,     /**< RCTL.BSIZE 00b (p. 332); a frame has 1522 bytes at most (p. 333) */
    IpNetFrame = 1514,      /**< a frame without its check sequence */
    IpNetLeast = 17,        /**< least length of a descriptor when the chip fills up to 64 (p. 348) */
    IpNetRegisters = 0x6000 /**< bytes behind BAR 0 that are used here; the BAR has 128 KiB (p. 266) */
};

/** A legacy descriptor (receive p. 134, send p. 166). `rest` when receiving: length 15:0, status 39:32,
 * errors 47:40; when sending: length 15:0, command 31:24, status 35:32. */
typedef struct { volatile uint64_t at, rest; } IpNetPlace;
#define IP_NET_DONE (UINT64_C(1) << 32) /**< DD in both */
#define IP_NET_LAST (UINT64_C(1) << 33) /**< EOP of a received one */
/** CE, SE, SEQ, CXE and RXE (p. 135, 136). The two for checksums of IP and TCP belong to an offload. */
#define IP_NET_BAD (UINT64_C(0x97) << 40)

/** What the chip reads and writes, and nothing else: on a page boundary. */
typedef struct {
    IpNetPlace in[IpNetPlaces], out[IpNetPlaces]; /**< each on a multiple of 16 and 128 bytes long, or more */
    uint8_t page[4096 - 2 * IpNetPlaces * sizeof(IpNetPlace)];
    uint8_t get[IpNetPlaces][IpNetBuffer], put[IpNetPlaces][IpNetBuffer];
} IpNetRings;
_Static_assert(sizeof(IpNetPlace) == 16 && !(IpNetPlaces * sizeof(IpNetPlace) % 128), "p. 147 and p. 161");

typedef struct {
    uint64_t registers; /**< 0: nothing was touched, and ip_net_stop() does nothing */
    uint64_t config;
    IpNetRings *rings;
    const IpClock *clock;
    uint32_t in;       /**< the next place to look at */
    uint32_t out;      /**< the next place to fill */
    uint32_t sent;     /**< the oldest place that the chip may still read; `out`: none */
    uint32_t inside;   /**< 1: the rest of a frame that spans places is still to be dropped */
    uint32_t errors;   /**< frames dropped with a bit of IP_NET_BAD */
    uint32_t spans;    /**< dropped, as they did not fit into one place */
    uint32_t lengths;  /**< dropped: empty, or longer than IpNetFrame */
    const char *left;  /**< what the last ip_net_stop() has said */
    uint8_t mac[6];    /**< the card's own address, from its NVM; valid behind a start that succeeded */
} IpNet;

/* Registers, with their pages. */
enum {
    IpNetCtrl = 0x0000,     /**< p. 297 */
    IpNetStatus = 0x0008,   /**< p. 300 */
    IpNetEec = 0x0010,      /**< p. 301, 302 */
    IpNetCtrlExt = 0x0018,  /**< p. 303 */
    IpNetMdic = 0x0020,     /**< p. 306 */
    IpNetFcal = 0x0028, IpNetFcah = 0x002c, IpNetFct = 0x0030, /**< p. 308, 309 */
    IpNetIms = 0x00d0,      /**< p. 328 */
    IpNetImc = 0x00d8,      /**< p. 329 */
    IpNetRctl = 0x0100,     /**< p. 331 */
    IpNetTctl = 0x0400,     /**< p. 348 */
    IpNetTipg = 0x0410,     /**< p. 349, 350 */
    IpNetExtcnf = 0x0f00,   /**< p. 312 */
    IpNetPba = 0x1000,      /**< p. 313 */
    IpNetPbs = 0x1008,      /**< p. 420 */
    IpNetRdbal = 0x2800, IpNetRdbah = 0x2804, IpNetRdlen = 0x2808, /**< p. 336 */
    IpNetRdh = 0x2810, IpNetRdt = 0x2818, IpNetRdtr = 0x2820,      /**< p. 337 */
    IpNetRxdctl = 0x2828,   /**< p. 338 */
    IpNetRadv = 0x282c,     /**< p. 339 */
    IpNetTdbal = 0x3800, IpNetTdbah = 0x3804, IpNetTdlen = 0x3808, /**< p. 350, 351 */
    IpNetTdh = 0x3810, IpNetTdt = 0x3818, /**< p. 351, 352 */
    IpNetTidv = 0x3820,     /**< p. 353 */
    IpNetTxdctl = 0x3828,   /**< p. 354 */
    IpNetTadv = 0x382c,     /**< p. 355 */
    IpNetTarc = 0x3840,     /**< p. 352 */
    IpNetRxcsum = 0x5000,   /**< p. 340 */
    IpNetRfctl = 0x5008,    /**< p. 342 */
    IpNetMta = 0x5200,      /**< 128 registers, p. 343 */
    IpNetRal = 0x5400, IpNetRah = 0x5404, /**< 16 pairs, p. 344, 345 */
    IpNetWuc = 0x5800,      /**< p. 371 */
    IpNetWufc = 0x5808,     /**< p. 372 */
    IpNetMrqc = 0x5818,     /**< p. 346 */
    IpNetManc = 0x5820,     /**< p. 374 */
    IpNetGcr = 0x5b00,      /**< p. 316 */
    IpNetGcr2 = 0x5b64      /**< p. 320 */
};
/* Bits of them. */
enum {
    IpNetNoMaster = 1 << 2, IpNetLinkUp = 1 << 6, IpNetReset = 1 << 26,      /* CTRL */
    IpNetUp = 1 << 1, IpNetMasters = 1 << 19,                                /* STATUS */
    IpNetNvmRead = 1 << 9,                                                   /* EEC: Auto_RD, also set without an NVM */
    IpNetPhyMine = 1 << 5,                                                   /* EXTCNF_CTRL */
    IpNetCauses = 0x01f782d7, /* IMS and IMC: every cause that p. 329 names */
    IpNetManaged = 1 << 17 | 1 << 19 | 1 << 21 /* MANC: RCV_TCO_EN (p. 374), RCV_ALL, EN_MNG2HOST (p. 375) */
};
/* Times in units of 100 ns. The data sheet has a number for two of them; the others are starting values. */
enum {
    IpNetSettle = 100,        /**< 10 us behind a reset before the next access: "approximately 1 us" (p. 299) */
    IpNetWake = 100000,       /**< 10 ms from D3 to D0 (p. 78) */
    IpNetPhyMost = 10000,     /**< 1 ms for an access to the PHY, which takes up to 64 us (p. 307) */
    IpNetMost = 1000000       /**< 100 ms: end of the reset, of the NVM's reading, of the last transfer */
};

/** Where BAR 0 is, for the caller's map.
 * @param config the function's page in configuration space.
 * @return 0: none, or not the 32-bit memory BAR of p. 266. */
static inline uint64_t ip_net_registers(uint64_t config)
{
    const uint32_t bar = IP_NET_PCI_READ(config, 0x10);
    return bar & 0xf ? 0 : bar;
}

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

/** End every transfer, then reset the chip (p. 299). Configuration space stays (p. 64), the PHY too (p. 65).
 * The chip is asked for open transfers also where the command register forbids new ones: p. 299 wants that before
 * each reset, and what ip_net_stop() says rests on the answer. It is STATUS bit 19 at 0 (p. 37, 300; p. 297 says
 * that the bit "is set" then, against both).
 * @return NULL; "NET MASTER": transfers are still open, and the reset was done; "NET RESET": it does not end;
 *         "NET NVM": the card does not finish reading its NVM. */
static inline const char *ip_net_reset(const IpNet *n)
{
    const char *why = 0;
    IP_NET_WRITE(n, IpNetImc, IpNetCauses);
    /* Without RST: behind a reset that has not ended it still reads as 1, and a written 1 begins another (p. 298). */
    IP_NET_WRITE(n, IpNetCtrl, (IP_NET_READ(n, IpNetCtrl) & ~(uint32_t)IpNetReset) | IpNetNoMaster);
    if (!ip_net_wait(n, IpNetStatus, IpNetMasters, 0, IpNetMost)) why = "NET MASTER";
    (void)ip_net_command(n, 0);
    /* The packet buffers as at power-on: 20 of 40 KB to receive. The two registers outlive the reset and take
     * effect with it, and they have to fit together (p. 313, 420). */
    IP_NET_WRITE(n, IpNetPba, 20);
    IP_NET_WRITE(n, IpNetPbs, 40);
    IP_NET_WRITE(n, IpNetCtrl, IP_NET_READ(n, IpNetCtrl) | IpNetReset);
    ip_net_rest(n, IpNetSettle);
    if (!ip_net_wait(n, IpNetCtrl, IpNetReset, 0, IpNetMost)) return "NET RESET";
    if (!ip_net_wait(n, IpNetEec, IpNetNvmRead, IpNetNvmRead, IpNetMost)) return "NET NVM";
    IP_NET_WRITE(n, IpNetImc, IpNetCauses); /* again: p. 80 */
    IP_NET_WRITE(n, IpNetWuc, 1 << 2);      /* APME and PME_En off; a 1 clears PME_Status (p. 371) */
    IP_NET_WRITE(n, IpNetWufc, 0);
    return why;
}

/** One access to a register of the PHY, whose address is 1 (p. 306).
 * @param command MDIC without the address: operation, register and data.
 * @return NULL, or "NET PHY". */
static inline const char *ip_net_mdic(const IpNet *n, uint32_t command, uint32_t *value)
{
    IP_NET_WRITE(n, IpNetMdic, command | 1 << 21);
    if (!ip_net_wait(n, IpNetMdic, 1 << 28, 1 << 28, IpNetPhyMost)) return "NET PHY";
    *value = IP_NET_READ(n, IpNetMdic);
    return *value & 1 << 30 ? "NET PHY" : 0;
}
/** Let the PHY negotiate, if somebody has switched it off, silenced it, looped it back, fixed its speed or told
 * it to pretend a link: the reset does not reach it. One that negotiates already is not made to begin anew.
 * @return NULL; "NET PHY OWNER": the right to use it was not granted (p. 78); "NET PHY". */
static inline const char *ip_net_phy(const IpNet *n)
{
    const uint64_t end = ip_clock_deadline(n->clock, IpNetMost);
    uint32_t value = 0;
    for (;;) {
        const int late = ip_clock_due(end);
        IP_NET_WRITE(n, IpNetExtcnf, IP_NET_READ(n, IpNetExtcnf) | IpNetPhyMine);
        if (IP_NET_READ(n, IpNetExtcnf) & IpNetPhyMine) break;
        if (late) return "NET PHY OWNER";
        _mm_pause();
    }
    /* Register 22 (p. 405) chooses the page, and 16 is the one meant here on page 0 only. */
    const char *why = ip_net_mdic(n, 2u << 26 | 22 << 16, &value);
    if (!why && (value & 0xff)) why = ip_net_mdic(n, 1u << 26 | 22 << 16, &value);
    /* Registers 29 and 30 (p. 407): 3 and 0 "when initializing the 82574", for fewer bit errors at 1000 Mb/s. */
    if (!why) why = ip_net_mdic(n, 1u << 26 | 29 << 16 | 3, &value);
    if (!why) why = ip_net_mdic(n, 1u << 26 | 30 << 16, &value);
    /* Register 16 (p. 399, 400): bit 15 no link pulses, 10 link pretended, 3 transmitter off, 2 power down; 4 is
     * to be written as 0. Power down has this bit and bit 11 of register 0: the PHY wakes when both are 0. */
    if (!why) why = ip_net_mdic(n, 2u << 26 | 16 << 16, &value);
    const uint32_t wrong = why ? 0 : value & 0x840c;
    if (wrong) why = ip_net_mdic(n, 1u << 26 | 16 << 16 | (value & 0x7be3), &value);
    /* Register 0 (p. 389, 390): bit 14 loopback, 12 negotiation, 11 power down. */
    if (!why) why = ip_net_mdic(n, 2u << 26, &value);
    if (!why && (wrong || (value & 0x5800) != 0x1000))
        why = ip_net_mdic(n, 1u << 26 | 0x1340, &value); /* negotiate, and begin now; full duplex, 1000 Mb/s */
    IP_NET_WRITE(n, IpNetExtcnf, IP_NET_READ(n, IpNetExtcnf) & ~(uint32_t)IpNetPhyMine);
    return why;
}

/** Give a place to the chip again: its address anew, as the chip has written into the descriptor. */
static inline void ip_net_give(IpNet *n, uint32_t i)
{
    n->rings->in[i].at = (uint64_t)(uintptr_t)n->rings->get[i];
    n->rings->in[i].rest = 0;
}

/** Take the card over and start it, in the order of p. 79 to 84.
 * @param n         written whole. After a failure only ip_net_stop() may get it.
 * @param config    the function's page in configuration space.
 * @param registers BAR 0, mapped for IpNetRegisters bytes; see ip_net_registers().
 * @return NULL, or the name of the stop, and then the chip has none of our addresses in use once
 *         ip_net_stop() has returned NULL:
 *         "NET CARD"       another chip than 8086h:10D3h;
 *         "NET BAR"        `registers` is not where BAR 0 is, or the card lost it on its way to D0;
 *         "NET RINGS"      the memory is not on a page boundary;
 *         "NET POWER"      it does not come to D0;
 *         "NET COMMAND"    its command register does not keep what was written;
 *         "NET NO ANSWER"  its registers read as ones;
 *         "NET INTERRUPTS" a cause is still enabled;
 *         "NET MANAGED"    the manageability firmware receives on this port;
 *         "NET ADDRESS"    the NVM gave it no address of its own;
 *         and those of ip_net_reset() and ip_net_phy(). */
static inline const char *ip_net_start(IpNet *n, uint64_t config, uint64_t registers, IpNetRings *rings,
                                       const IpClock *clock)
{
    n->registers = 0;
    n->config = config;
    n->rings = rings;
    n->clock = clock;
    n->in = n->out = n->sent = n->inside = n->errors = n->spans = n->lengths = 0;
    n->left = 0;
    if (IP_NET_PCI_READ(config, 0) != 0x10d38086u) return "NET CARD"; /* p. 264 */
    if ((uintptr_t)rings & 0xfff) return "NET RINGS";

    const uint32_t power = ip_net_capability(n, 0x01);
    if (power) { /* PMCSR (p. 270): D0, PME_En off, a 1 clears PME_Status */
        const uint32_t state = IP_NET_PCI_READ(config, power + 4) & 3;
        IP_NET_PCI_WRITE16(config, power + 4, 0x8000);
        if (state) ip_net_rest(n, IpNetWake);
        if (IP_NET_PCI_READ(config, power + 4) & 3) return "NET POWER";
    }
    /* Behind D0, on the way to which configuration space may be lost (p. 65, 270; p. 90 says it is not). */
    if (!registers || ip_net_registers(config) != registers) return "NET BAR";
    const uint32_t message = ip_net_capability(n, 0x05), vectors = ip_net_capability(n, 0x11);
    const uint32_t express = ip_net_capability(n, 0x10);
    if (message) IP_NET_PCI_WRITE16(config, message + 2, IP_NET_PCI_READ(config, message) >> 16 & ~1u);
    if (vectors) IP_NET_PCI_WRITE16(config, vectors + 2, IP_NET_PCI_READ(config, vectors) >> 16 & 0x7fff);
    if (express) IP_NET_PCI_WRITE16(config, express + 16, IP_NET_PCI_READ(config, express + 16) & 0xfffc); /* p. 279 */
    const uint32_t was = IP_NET_PCI_READ(config, 4) & 4;
    if (!ip_net_command(n, was)) return "NET COMMAND"; /* transfers as they were: ip_net_reset() ends them */
    n->registers = registers;
    if (IP_NET_READ(n, IpNetStatus) == ~0u) return "NET NO ANSWER";

    const char *why = ip_net_reset(n);
    if (why) return why;
    if (IP_NET_READ(n, IpNetIms) & IpNetCauses) return "NET INTERRUPTS";
    if (IP_NET_READ(n, IpNetManc) & IpNetManaged) return "NET MANAGED";

    /* General configuration (p. 80). No flow control. */
    IP_NET_WRITE(n, IpNetFcal, 0);
    IP_NET_WRITE(n, IpNetFcah, 0);
    IP_NET_WRITE(n, IpNetFct, 0);
    /* GCR (p. 317): bit 22 has to be 1; bits 5:0 off, so that every transfer snoops; bit 27 off (SU p. 22). */
    IP_NET_WRITE(n, IpNetGcr, (IP_NET_READ(n, IpNetGcr) & ~(1u << 27 | 0x3f)) | 1 << 22);
    IP_NET_WRITE(n, IpNetGcr2, IP_NET_READ(n, IpNetGcr2) | 1);
    /* CTRL_EXT (p. 303, 304): 14 and 16 have to be 0; 15 speed by hand, 24, 27 and 31 of interrupts off;
     * no relaxed ordering (17), and the firmware is told that a driver is there (28). */
    IP_NET_WRITE(n, IpNetCtrlExt,
                 (IP_NET_READ(n, IpNetCtrlExt) & ~(1u << 31 | 1u << 27 | 1u << 24 | 7u << 14)) | 1 << 28 | 1 << 17);
    why = ip_net_phy(n);
    if (why) return why;
    /* CTRL (p. 80, 297, 298): speed and duplex from the PHY, so 5, 11 and 12 off; flow control (27, 28) and
     * VLAN (30) off; 3 and 20 have to be 1, 7 has to be 0. */
    IP_NET_WRITE(n, IpNetCtrl,
                 (IP_NET_READ(n, IpNetCtrl) & ~(1u << 30 | 3u << 27 | 3u << 11 | 1u << 7 | 1u << 5)) |
                 1 << 20 | IpNetLinkUp | 1 << 3);

    /* The filter (p. 82). Entry 0 is the card's own, 15 belongs to the manageability firmware (p. 345). */
    const uint32_t low = IP_NET_READ(n, IpNetRal), high = IP_NET_READ(n, IpNetRah);
    if (!(high >> 31) || (low & 1) || !(low | (high & 0xffff))) return "NET ADDRESS";
    for (unsigned i = 0; i < 6; ++i) n->mac[i] = (uint8_t)(i < 4 ? low >> 8 * i : high >> 8 * (i - 4));
    IP_NET_WRITE(n, IpNetRah, 1u << 31 | (high & 0xffff)); /* compared with the destination */
    for (unsigned i = 1; i < 15; ++i) IP_NET_WRITE(n, IpNetRah + 8 * i, 0);
    for (unsigned i = 0; i < 128; ++i) IP_NET_WRITE(n, IpNetMta + 4 * i, 0);
    IP_NET_WRITE(n, IpNetMrqc, 0);
    IP_NET_WRITE(n, IpNetRxcsum, 0);
    IP_NET_WRITE(n, IpNetRfctl, 0); /* EXSTEN off: legacy descriptors */

    for (uint32_t i = 0; i < IpNetPlaces; ++i) {
        ip_net_give(n, i);
        rings->out[i].at = rings->out[i].rest = 0;
    }
    /* Receiving (p. 83). A descriptor is to be written back as soon as it is used: the threshold is one. It counts
     * only if both timers are not 0 (p. 339), and a timer that ends writes back what is left (p. 145). So both
     * have their least value, 1.024 us. RDTR 0 would report each frame at once (p. 338), but p. 148 calls the
     * timer "always disabled" then, and a single frame might wait in the chip for the next one. */
    const uint64_t in = (uint64_t)(uintptr_t)rings->in, out = (uint64_t)(uintptr_t)rings->out;
    IP_NET_WRITE(n, IpNetRdbal, (uint32_t)in);
    IP_NET_WRITE(n, IpNetRdbah, (uint32_t)(in >> 32));
    IP_NET_WRITE(n, IpNetRdlen, (uint32_t)sizeof rings->in);
    IP_NET_WRITE(n, IpNetRdh, 0);
    IP_NET_WRITE(n, IpNetRdtr, 1);
    IP_NET_WRITE(n, IpNetRadv, 1);
    IP_NET_WRITE(n, IpNetRxdctl, 1 << 24 | 1 << 16);
    /* Sending (p. 83, 84). A descriptor is written back at once: no threshold, RS set, IDE not (p. 162). */
    IP_NET_WRITE(n, IpNetTdbal, (uint32_t)out);
    IP_NET_WRITE(n, IpNetTdbah, (uint32_t)(out >> 32));
    IP_NET_WRITE(n, IpNetTdlen, (uint32_t)sizeof rings->out);
    IP_NET_WRITE(n, IpNetTdh, 0);
    IP_NET_WRITE(n, IpNetTdt, 0);
    IP_NET_WRITE(n, IpNetTidv, 1);              /* 0 is not allowed (p. 353); not used */
    IP_NET_WRITE(n, IpNetTadv, 0);
    IP_NET_WRITE(n, IpNetTxdctl, 1 << 22);      /* has to be 1 (p. 354) */
    IP_NET_WRITE(n, IpNetTarc, 1 << 26 | 1 << 10 | 3); /* bit 26: SU p. 11; the rest as after a reset (p. 352) */
    IP_NET_WRITE(n, IpNetTipg, 0x00602006);     /* p. 350, with its reason; p. 84 has other numbers without one */

    /* Our addresses are in place: from here on the chip may start transfers. */
    if (!ip_net_command(n, 1)) return "NET COMMAND";
    /* TCTL (p. 83, 348, 349): EN, PSP, CT 15, COLD 63, RRTHRESH as after a reset, one request at a time. */
    IP_NET_WRITE(n, IpNetTctl, 1 << 29 | 63 << 12 | 15 << 4 | 1 << 3 | 1 << 1);
    IP_NET_WRITE(n, IpNetRdt, IpNetPlaces - 1);
    /* RCTL (p. 331 to 333), last (p. 83): EN, broadcast, 2048 bytes, no pause frames, without the check
     * sequence. Everything else is 0: no bad or long frame, no other address, no VLAN filter. */
    IP_NET_WRITE(n, IpNetRctl, 1 << 26 | 1 << 22 | 1 << 15 | 1 << 1);
    return 0;
}

/** Is there a partner at the other end of the cable? Also 0 for a card that does not answer. The
 * negotiation takes its time behind a start (p. 300), and a cable may come and go. */
static inline int ip_net_up(IpNet *n)
{
    const uint32_t status = IP_NET_READ(n, IpNetStatus);
    return status != ~0u && status & IpNetUp;
}

/** Give the frame's place back to the chip. The tail is the place that was just given back: the chip owns
 * everything before it (p. 146, 147). */
static inline void ip_net_taken(IpNet *n)
{
    ip_net_give(n, n->in);
    _ReadWriteBarrier(); /* the descriptor before the tail; the processor keeps that order for an uncached write */
    IP_NET_WRITE(n, IpNetRdt, n->in);
    n->in = (n->in + 1) % IpNetPlaces;
}
/** The next frame that has come. Frames with an error, of more than one place or of a wrong length are
 * dropped and counted here. It looks at each place once at most.
 * @param bytes its length without the check sequence, 1 to IpNetFrame; written on success only.
 * @return NULL: none. Else valid and unchanged until ip_net_taken(), which has to come before the next call. */
static inline const uint8_t *ip_net_take(IpNet *n, uint32_t *bytes)
{
    for (uint32_t left = IpNetPlaces; left; --left) {
        const uint64_t rest = n->rings->in[n->in].rest;
        if (!(rest & IP_NET_DONE)) return 0;
        _ReadWriteBarrier(); /* the frame behind its descriptor */
        const uint32_t length = rest & 0xffff, spans = n->inside || !(rest & IP_NET_LAST);
        n->inside = !(rest & IP_NET_LAST); /* only the last place has valid errors (p. 135) */
        if (!spans && !(rest & IP_NET_BAD) && length && length <= IpNetFrame) {
            *bytes = length;
            return n->rings->get[n->in];
        }
        if (!n->inside) {
            if (spans) ++n->spans;
            else if (rest & IP_NET_BAD) ++n->errors;
            else ++n->lengths;
        }
        ip_net_taken(n);
    }
    return 0;
}

/** Has the chip fetched every frame that was given to it? Its DD says so once it has the whole frame
 * (p. 168): from then on the buffers may be wiped. It does not say that the frame is on the cable.
 * Without a partner frames may stay, so the caller bounds its wait. */
static inline int ip_net_idle(IpNet *n)
{
    while (n->sent != n->out && n->rings->out[n->sent].rest & IP_NET_DONE) n->sent = (n->sent + 1) % IpNetPlaces;
    return n->sent == n->out;
}
/** A place for a frame of up to IpNetFrame bytes, the same one until ip_net_send().
 * @return NULL: the ring is full. One place stays empty, as equal ends mean an empty ring (p. 162). */
static inline uint8_t *ip_net_room(IpNet *n)
{
    (void)ip_net_idle(n);
    return (n->out + 1) % IpNetPlaces == n->sent ? 0 : n->rings->put[n->out];
}
/** Send what was written into the last ip_net_room(), which was not NULL.
 * @param bytes IpNetLeast to IpNetFrame, without the check sequence; another length is not sent. */
static inline void ip_net_send(IpNet *n, uint32_t bytes)
{
    if (bytes < IpNetLeast || bytes > IpNetFrame) return;
    IpNetPlace *place = &n->rings->out[n->out];
    place->at = (uint64_t)(uintptr_t)n->rings->put[n->out];
    place->rest = 0x0b000000u | bytes; /* RS, IFCS, EOP (p. 168) */
    n->out = (n->out + 1) % IpNetPlaces;
    _ReadWriteBarrier();
    IP_NET_WRITE(n, IpNetTdt, n->out);
}

/** Stop the chip: no transfer, no ring, no wake-up. Its interrupts stay off in the command register too.
 * Frames that it has not sent yet are lost. Two or three IpNetMost at the longest.
 * @return NULL: the memory of the rings is the caller's again. The chip has said that no request of its own is
 *         pending (p. 37), or it never got an address. Otherwise the name of what failed, one of ip_net_reset(),
 *         "NET NO ANSWER" or "NET COMMAND", and the chip may still read and write the rings: nobody else may use
 *         that memory until the machine is reset. A second call says the same and touches nothing. */
static inline const char *ip_net_stop(IpNet *n)
{
    if (!n->registers) return n->left;
    n->left = IP_NET_READ(n, IpNetStatus) == ~0u ? "NET NO ANSWER" : ip_net_reset(n);
    if (!ip_net_command(n, 0) && !n->left) n->left = "NET COMMAND";
    n->registers = 0;
    return n->left;
}
#endif
