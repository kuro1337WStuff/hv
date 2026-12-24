/** @file The serial card for the hypervisor's log: found through PCI configuration
 * reads, described by a record.
 *
 * "p." is a page of the MCS9922 data sheet, ASIX, Rev. 2.00, August 2011. "TI p." is a
 * page of a bridge's data sheet, XIO2001, SCPS212J, Texas Instruments, January 2021: the
 * registers of a bridge header are the same in every bridge.
 *
 * Reach: PCI segment 0, whose 256 buses the caller's reads can name. All of them are
 * looked at, so a second root bus needs no table. A card in another segment is "none".
 *
 * Pure: it only reads, through the caller, and only the first 64 bytes of a function.
 * What has to be switched on is in the record and is the caller's decision. The record
 * holds numbers only (ip_image.h). Host test: lab/tests/ip_log_pci_test.c. */
#ifndef HV_IP_LOG_PCI_H
#define HV_IP_LOG_PCI_H
#include <stdint.h>

/** Read a configuration dword.
 * @param address bus << 16 | device << 11 | function << 8 | offset, offset a multiple of
 *                4: what port CF8h takes, without its bit 31.
 * @return the value; all ones where nothing answers. */
typedef uint32_t (*IpPciRead)(void *ctx, uint32_t address);

enum { IpLogPciPath = 8 /**< bridges between a card and its root bus that the record can name */ };

/** The card. To hide it, configuration reads of every function of this bus and device
 * have to give all ones; `functions` says which of them exist, so that the caller sees
 * whether the device holds more than serial ports. The registers of the bridges in
 * `path` stay the guest's, but for one that is on the card itself (ip_pci_hide.h): a write
 * that closes an I/O window there cuts the log off. */
typedef struct {
    uint32_t id;          /**< device ID << 16 | vendor ID */
    uint32_t class_code;  /**< class << 16 | subclass << 8 | programming interface */
    uint8_t bus, device, function;
    uint8_t bar;          /**< number of the BAR that holds the UART */
    uint16_t base;        /**< first port */
    uint8_t ports;        /**< how many; 0: no port was chosen */
    uint8_t decode;       /**< the function answers I/O accesses (command register, bit 0) */
    uint8_t window;       /**< every bridge in `path` passes all of the ports on */
    uint8_t functions;    /**< bit n: function n of this device exists */
    uint8_t choices;      /**< ports that could have been chosen, this one included; at most 255 */
    uint8_t bridges;      /**< entries of `path` */
    uint16_t divisor;     /**< for 115200 baud */
    uint16_t path[IpLogPciPath]; /**< bus << 8 | device << 3 | function, the card's own bridge first */
} IpLogPci;

/** A chip whose layout is known. */
typedef struct {
    uint32_t id, subsystem, class_code; /**< subsystem: device ID << 16 | vendor ID */
    uint8_t functions;                  /**< bit n: function n is a serial port */
    uint8_t bar, ports;
    uint16_t divisor;
} IpLogChip;

static const IpLogChip ip_log_chips[] = {
    /* MCS9922, alone on its card: identity p. 19, BAR0 of functions 0 and 1 is the I/O
     * range of serial port 1 and 2 p. 27, registers of a 16C450 p. 23. The data sheet has
     * no divisor. Linux 6.12 gives this chip a base rate of 115200, which is divisor 1
     * (drivers/tty/serial/8250/8250_pci.c, lines 3144 and 5938). */
    { 0x99229710, 0x1000a000, 0x070002, 0x03, 0, 8, 1 }
};

/** The I/O window of a bridge, whether or not it decodes I/O. It is closed if *first is above
 * *last. */
static inline void ip_log_pci_window(IpPciRead read, void *ctx, uint32_t bridge, uint32_t *first, uint32_t *last)
{
    /* Base and limit: bits 7:4 are address bits 15:12, and the limit's low twelve bits are
     * ones. Type 1 in bits 3:0: the upper halves are at 30h and 32h (TI pp. 50, 54-55). */
    const uint32_t window = read(ctx, bridge | 0x1c);
    *first = (window & 0xf0) << 8;
    *last = (window & 0xf000) | 0xfff;
    if ((window & 0xf) == 1) {
        const uint32_t upper = read(ctx, bridge | 0x30);
        *first |= upper << 16;
        *last |= upper & 0xffff0000;
    }
}

/** Does this bridge pass `ports` I/O ports from `base` on to its secondary bus? `base` is
 * a multiple of `ports`, and `ports` at most 256. */
static inline int ip_log_pci_passes(IpPciRead read, void *ctx, uint32_t bridge, uint16_t base, uint8_t ports)
{
    if (!(read(ctx, bridge | 0x04) & 1)) return 0; /* IO_ENB, TI p. 45 */
    uint32_t first, last;
    ip_log_pci_window(read, ctx, bridge, &first, &last);
    if (base < first || (uint32_t)base + ports - 1 > last) return 0;
    /* ISA enable: the last 768 bytes of every 1 KiB stay above the bridge (TI p. 57). */
    return !(read(ctx, bridge | 0x3c) >> 16 & 4) || !(base & 0x300);
}

/** Find the log's serial port on a PCI card.
 *
 * Looks at every function of class 07h, subclass 00h. Of the ports of known chips that
 * have an address, the one with the lowest bus, then device, then function is taken: on
 * an MCS9922 serial port 1. Another serial function does not matter then. Without a
 * usable port the lowest serial function gives the stop.
 *
 * @param log written unless the answer is "NO LOG CARD". On any other stop `ports` is 0,
 *            and `id`, `class_code` and the place name the function.
 * @return NULL; "NO LOG CARD": no serial function, the caller takes 3F8h; "LOG CARD
 *         LAYOUT": a chip that is not in ip_log_chips; "LOG CARD BAR": the chip is known,
 *         but the BAR is no I/O range as its data sheet has it; "LOG CARD NO ADDRESS": the
 *         firmware gave the range no address; "LOG CARD BRIDGES": it is below more
 *         bridges than the record can name. */
static inline const char *ip_log_pci_find(IpPciRead read, void *ctx, IpLogPci *log)
{
    /* The bridge above each bus. Firmware numbers a bus below a bridge higher than the
     * bridge's own, so an ascending walk meets the bridge first; one that breaks this
     * is not followed, and no path can be a circle. */
    enum { None = 0xffff };
    uint16_t above[256];
    volatile uint16_t *fill = above; /* volatile: no memset call without a C runtime */
    for (unsigned i = 0; i < 256; ++i) fill[i] = None;
    const char *stop = "NO LOG CARD";
    unsigned choices = 0, refused = 0;
    for (uint32_t bus = 0; bus < 256; ++bus) for (uint32_t device = 0; device < 32; ++device) {
        uint8_t functions = 0;
        int here = 0;
        for (uint32_t function = 0, count = 1; function < count; ++function) {
            const uint32_t at = bus << 16 | device << 11 | function << 8, id = read(ctx, at);
            if ((id & 0xffff) == 0xffff) continue;
            functions |= (uint8_t)(1u << function);
            const uint32_t header = read(ctx, at | 0x0c) >> 16;
            if (!function && (header & 0x80)) count = 8;
            if ((header & 0x7f) == 1) {
                const uint32_t below = read(ctx, at | 0x18) >> 8 & 0xff;
                if (below > bus && above[below] == None) above[below] = (uint16_t)(at >> 8);
                continue;
            }
            const uint32_t class_code = read(ctx, at | 0x08) >> 8;
            if (class_code >> 8 != 0x0700) continue;

            const char *why = "LOG CARD LAYOUT";
            const IpLogChip *chip = 0;
            uint32_t base = 0;
            for (unsigned i = 0; i < sizeof ip_log_chips / sizeof ip_log_chips[0]; ++i) {
                const IpLogChip *c = &ip_log_chips[i];
                if (id == c->id && class_code == c->class_code && (c->functions >> function & 1) &&
                    read(ctx, at | 0x2c) == c->subsystem) chip = c;
            }
            if (chip) {
                const uint32_t bar = read(ctx, at | (0x10 + 4u * chip->bar));
                base = bar & ~3u;
                why = !(bar & 1) || (base & (chip->ports - 1u)) || base > 0xffff ? "LOG CARD BAR" :
                      !base ? "LOG CARD NO ADDRESS" : 0;
            }
            uint16_t path[IpLogPciPath];
            unsigned bridges = 0;
            for (uint32_t up = bus; !why && above[up] != None; up = above[up] >> 8) {
                if (bridges == IpLogPciPath) why = "LOG CARD BRIDGES";
                else path[bridges++] = above[up];
            }
            /* The record is the lowest port's, or else the lowest refused function's. */
            if (why ? refused++ || choices : choices++) continue;
            stop = why;
            log->id = id;
            log->class_code = class_code;
            log->bus = (uint8_t)bus;
            log->device = (uint8_t)device;
            log->function = (uint8_t)function;
            here = 1;
            log->ports = 0;
            if (why) continue;
            log->bar = chip->bar;
            log->base = (uint16_t)base;
            log->ports = chip->ports;
            log->decode = read(ctx, at | 0x04) & 1;
            log->window = 1;
            for (unsigned i = 0; i < bridges; ++i) {
                log->path[i] = path[i];
                if (!ip_log_pci_passes(read, ctx, (uint32_t)path[i] << 8, log->base, log->ports)) log->window = 0;
            }
            log->bridges = (uint8_t)bridges;
            log->divisor = chip->divisor;
        }
        if (here) log->functions = functions;
    }
    if (!stop) log->choices = (uint8_t)(choices > 255 ? 255 : choices);
    return stop;
}
#endif
