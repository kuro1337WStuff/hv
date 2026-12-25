/** @file The way to a log card that ip_pci_hide.h hides, put back where the guest has closed it.
 *
 * The bridges of the board are the guest's: it may give a port another I/O window, close it, or
 * reset what is behind it, and it does not know of the card. Its writes pass. When the card's
 * port reads FFh at the next line, is stuck or has another LCR than the log gave it, the
 * hypervisor compares the registers on the way with those of the start and writes back what cuts
 * the log off, and no more:
 *  - in a bridge of the board I/O decode, ISA and VGA enable, and the I/O window if that is
 *    closed: it then gets the 4 KiB with the card's ports. A window that is open and holds them
 *    stays as it is, and one that is open elsewhere serves another device by now;
 *  - in the hidden bridge and the card, which only a reset can have changed, also the bus
 *    numbers and the BAR of the ports, if they answer with their ID. Of the command register
 *    only I/O decode comes back, which is what lets I/O through (TI p. 45): the BARs and windows
 *    for memory are not restored, and with memory decode the card would answer at an address
 *    that may be another device's.
 * Nothing is written if a port of the board is in another power state than D0, in reset, without
 * a link, has other bus numbers or another window, or if another bridge now passes these I/O
 * ports on. The text stays in the ring then, and the ports are not touched before the way is
 * found open: another device may answer there. Until then the log is silent and cannot say why;
 * the reason is the first line that goes out afterwards. Not noticed: a device that takes the
 * ports without a bridge of the record, and one that reads like the log's own UART, LCR 03h and
 * a transmitter that is ready, from the first line on.
 *
 * Registers by the XIO2001 data sheet, SCPS212J ("TI p."): command p. 45, bus numbers p. 49, I/O
 * window pp. 50 and 54-55, bridge control pp. 56-57, power state p. 61, link p. 69. That a port
 * of the board has them at the same places, and data link layer active in bit 13 of its link
 * status, is from memory: the PCI specifications are not at hand. Not tried on a real machine.
 *
 * All accesses go by memory: a processor may write a line while another one holds CF8h.
 * Pure but for those accesses and the port's. Host test: lab/tests/ip_pci_way_test.c. */
#ifndef HV_IP_PCI_WAY_H
#define HV_IP_PCI_WAY_H
#include "ip_log.h"
#include "ip_pci_hide.h"

/* ip_pci_access.asm; the contract is beside the labels. */
void ip_mmcfg_write8(uint64_t at, uint32_t value);
void ip_mmcfg_write16(uint64_t at, uint32_t value);
void ip_mmcfg_write32(uint64_t at, uint32_t value);
#ifndef IP_WAY_READ
#define IP_WAY_READ(at) ip_mmcfg_read(at)
#define IP_WAY_WRITE(at, bytes, value) \
    ((bytes) == 4 ? ip_mmcfg_write32(at, value) : (bytes) == 2 ? ip_mmcfg_write16(at, value) : ip_mmcfg_write8(at, value))
#endif

enum {
    IpWayOthers = 48, /**< bridges beside the way that the record can hold */
    IpWayTries = 16,  /**< times in a run that something is written */
    IpWayLines = 32   /**< HV:IP:LOG:WAY lines in a run */
};
typedef enum {
    IpWayOpen, IpWayNothing, IpWayNoBridge, IpWayBuses, IpWayPower, IpWayReset, IpWayLink, IpWayTaken, IpWayWindow, IpWayNoCard,
    IpWayLimit
} IpWayEnd;

/** A bridge on the way, as it was at the start. */
typedef struct {
    uint32_t id, buses, upper;        /**< 00h, 18h, 30h */
    uint16_t at, window, control;     /**< its place; 1Ch, 3Eh */
    uint8_t power, express;           /**< capabilities 01h and 10h, 0 for none */
    uint8_t own;                      /**< hidden: it is on the card */
} IpWayBridge;
/** Numbers only (ip_image.h). */
typedef struct {
    uint32_t on;                      /**< 0: there is no such log, and nothing below counts */
    uint32_t bridges, others;
    uint64_t memory;                  /**< as in IpPciHide */
    IpWayBridge bridge[IpLogPciPath]; /**< the card's own first */
    uint16_t other[IpWayOthers];      /**< places of the bridges beside those */
    uint32_t id, bar;                 /**< the card's */
    uint16_t at, bar_at;
    uint16_t base, ports;
    uint32_t tries, lines, said;      /**< said: the last IpWayEnd that has a line */
    uint32_t silent, silent_at;       /**< why the log went silent: an IpWayEnd and 1, and its
                                       *   place; 0 while it is not */
} IpPciWay;

/** Record the way at the start, while it is open.
 * @param card as ip_log_pci_find() has filled it, with `decode` and `window`.
 * @param h    with its devices and its memory range.
 * @param w    zeroed.
 * @return NULL; "LOG WAY BRIDGES": more bridges beside the way than the record holds. */
static inline const char *ip_way_record(IpPciRead read, void *ctx, const IpLogPci *card, const IpPciHide *h, IpPciWay *w)
{
    for (uint32_t i = 0; i < card->bridges; ++i) {
        IpWayBridge *b = &w->bridge[i];
        b->at = card->path[i];
        b->id = ip_pci_register(read, ctx, b->at, 0x00);
        b->buses = ip_pci_register(read, ctx, b->at, 0x18);
        b->window = (uint16_t)ip_pci_register(read, ctx, b->at, 0x1c);
        b->upper = ip_pci_register(read, ctx, b->at, 0x30);
        b->control = (uint16_t)(ip_pci_register(read, ctx, b->at, 0x3c) >> 16);
        b->power = ip_pci_capability(read, ctx, b->at, 0x01);
        b->express = ip_pci_capability(read, ctx, b->at, 0x10);
        b->own = (uint8_t)ip_pci_hidden(h, b->at);
        /* What could get the ports instead is a bridge on the same bus. */
        for (uint32_t at = b->at & 0xff00; at < (b->at & 0xff00u) + 0x100; ++at) {
            if (at == b->at || !(ip_pci_functions(read, ctx, at & 0xfff8) >> (at & 7) & 1)) continue;
            if ((ip_pci_register(read, ctx, at, 0x0c) >> 16 & 0x7f) != 1) continue;
            if (w->others == IpWayOthers) return "LOG WAY BRIDGES";
            w->other[w->others++] = (uint16_t)at;
        }
    }
    w->bridges = card->bridges;
    w->at = (uint16_t)((uint32_t)card->bus << 8 | (uint32_t)card->device << 3 | card->function);
    w->bar_at = (uint16_t)(0x10 + 4 * card->bar);
    w->id = card->id;
    w->bar = ip_pci_register(read, ctx, w->at, w->bar_at);
    w->base = card->base;
    w->ports = card->ports;
    w->memory = h->memory;
    w->on = 1;
    return 0;
}

/** Place number n whose page the hypervisor needs in its own map, uncached; ~0 behind the last. */
static inline uint32_t ip_way_place(const IpPciWay *w, uint32_t n)
{
    if (!w->on) return ~0u;
    if (n < w->bridges) return w->bridge[n].at;
    n -= w->bridges;
    return n < w->others ? w->other[n] : n == w->others ? w->at : ~0u;
}

/** An IpPciRead by memory; ctx is the IpPciWay. */
static inline uint32_t ip_way_read(void *ctx, uint32_t address)
{
    return IP_WAY_READ(((const IpPciWay *)ctx)->memory + ((uint64_t)(address >> 8) << 12) + (address & 0xff));
}
/** If the register holds something else than `value` in the bits of `mask`, count it and, while
 * there are tries left, write `value` there; the other bits stay. */
static inline void ip_way_put(IpPciWay *w, uint32_t at, unsigned offset, unsigned bytes, uint32_t mask, uint32_t value,
                              uint32_t *writes)
{
    const uint32_t now = ip_pci_register(ip_way_read, w, at, offset & ~3u) >> 8 * (offset & 3);
    if (!((now ^ value) & mask)) return;
    if (w->tries < IpWayTries)
        IP_WAY_WRITE(w->memory + ((uint64_t)at << 12) + offset, bytes, (now & ~mask) | (value & mask));
    ++*writes;
}

/** Where the I/O window of a bridge is: 1 it holds the card's ports, 0 it is closed, -1 it is open
 * somewhere else. */
static inline int ip_way_window(IpPciWay *w, uint32_t at)
{
    uint32_t first, last;
    ip_log_pci_window(ip_way_read, w, at << 8, &first, &last);
    if (first > last) return 0;
    return w->base >= first && (uint32_t)w->base + w->ports - 1 <= last ? 1 : -1;
}

/** Open the way again. Without tries left it only looks, and IpWayLimit says that it is closed.
 * @param at     the function that the answer is about: the last one written to, or the reason.
 * @param writes registers that were not as at the start, also where a later function did not
 *               answer: written, if there are tries left. */
static inline IpWayEnd ip_way_back(IpPciWay *w, uint32_t *at, uint32_t *writes)
{
    *writes = 0;
    *at = w->at;
    /* The board's ports, from the root down: each has to let the next one be seen. */
    for (uint32_t i = w->bridges; i--;) {
        const IpWayBridge *b = &w->bridge[i];
        if (b->own) continue;
        *at = b->at;
        if (ip_pci_register(ip_way_read, w, b->at, 0) != b->id) return IpWayNoBridge;
        if (b->power && (ip_pci_register(ip_way_read, w, b->at, b->power + 4u) & 3)) return IpWayPower;
        if ((ip_pci_register(ip_way_read, w, b->at, 0x18) ^ b->buses) & 0xffffff) return IpWayBuses;
        if (ip_pci_register(ip_way_read, w, b->at, 0x3c) >> 16 & 0x40) return IpWayReset;
        if (b->express && (ip_pci_register(ip_way_read, w, b->at, b->express + 0x0cu) >> 20 & 1) &&
            !(ip_pci_register(ip_way_read, w, b->at, b->express + 0x10u) >> 29 & 1)) return IpWayLink;
    }
    for (uint32_t i = 0; i < w->others; ++i)
        if (ip_log_pci_passes(ip_way_read, w, (uint32_t)w->other[i] << 8, w->base, (uint8_t)w->ports)) {
            *at = w->other[i];
            return IpWayTaken;
        }
    for (uint32_t i = w->bridges; i--;)
        if (!w->bridge[i].own && ip_way_window(w, w->bridge[i].at) < 0) {
            *at = w->bridge[i].at;
            return IpWayWindow;
        }
    for (uint32_t i = w->bridges; i--;) {
        const IpWayBridge *b = &w->bridge[i];
        const uint32_t before = *writes;
        uint32_t window = b->window, upper = b->upper;
        if (b->own) {
            if (ip_pci_register(ip_way_read, w, b->at, 0) != b->id) { *at = b->at; return IpWayNoCard; }
            ip_way_put(w, b->at, 0x18, 4, 0xffffffff, b->buses, writes);
        }
        else { /* no more than the card needs: beside it another bridge may have ports by now */
            window = (w->base & 0xf000u) | w->base >> 8 & 0xf0;
            upper = 0;
        }
        if (b->own || !ip_way_window(w, b->at)) {
            ip_way_put(w, b->at, 0x1c, 2, 0xf0f0, window, writes);
            if ((b->window & 0xf) == 1) ip_way_put(w, b->at, 0x30, 4, 0xffffffff, upper, writes);
        }
        ip_way_put(w, b->at, 0x3e, 2, 0x000c, b->control, writes);
        ip_way_put(w, b->at, 0x04, 1, 0x01, 0x01, writes); /* last: the window is right by now */
        if (*writes != before) *at = b->at;
    }
    if (ip_pci_register(ip_way_read, w, w->at, 0) != w->id) { *at = w->at; return IpWayNoCard; }
    const uint32_t before = *writes;
    ip_way_put(w, w->at, w->bar_at, 4, 0xffffffff, w->bar, writes);
    ip_way_put(w, w->at, 0x04, 1, 0x01, 0x01, writes);
    if (*writes != before) *at = w->at;
    return !*writes ? IpWayNothing : w->tries < IpWayTries ? IpWayOpen : IpWayLimit;
}

static inline const char *ip_way_name(IpWayEnd end)
{
    switch (end) {
    case IpWayOpen: return "OPEN";
    case IpWayNothing: return "NOTHING CLOSED";
    case IpWayNoBridge: return "BRIDGE NO ANSWER";
    case IpWayBuses: return "BUSES MOVED";
    case IpWayPower: return "PORT NOT IN D0";
    case IpWayReset: return "PORT IN RESET";
    case IpWayLink: return "LINK DOWN";
    case IpWayTaken: return "PORTS TAKEN";
    case IpWayWindow: return "WINDOW MOVED";
    case IpWayNoCard: return "CARD NO ANSWER";
    default: return "LIMIT";
    }
}

/** Would a line now have to open the way first? For a line about a write that the guest has just made to
 * a bridge: one that closes the way must not be undone by the line that reports it. */
static inline int ip_way_shut(const IpPciWay *w, const IpLog *log)
{
    return w->on && (log->gone || IP_LOG_IN((uint16_t)(w->base + IpUartLsr)) == 0xff);
}

/** Before a text goes to the log, under the log's lock: if the port does not read like the log's
 * own, look once and open the way. A port that is gone is not even read before the way is open.
 * Says what came of it, if that is something else than the last time:
 * HV:IP:LOG:WAY=<name>:AT=<place>:WRITES=:TRIES=. With a way that is open the line reaches the
 * port, else it stays in the ring, and HV:IP:LOG:SILENT=<name>:AT=<place>, with what was found
 * first, goes out before everything else when the port can be used again. In the middle of a
 * line each begins with a line end, and the rest of the line stands behind it. */
static inline void ip_pci_log_way(IpPciWay *w, IpLog *log)
{
    if (!w->on) return;
    log->by_way = 1;
    /* 03h is the LCR of ip_log_setup(). */
    if (!log->gone && !log->stuck && IP_LOG_IN((uint16_t)(w->base + IpUartLsr)) != 0xff &&
        IP_LOG_IN((uint16_t)(w->base + IpUartLcr)) == 0x03) return;
    uint32_t at, writes;
    const IpWayEnd end = ip_way_back(w, &at, &writes);
    if (w->tries == IpWayTries) writes = 0;
    else if (writes) ++w->tries;
    if ((end != IpWayOpen && end != IpWayNothing) || IP_LOG_IN((uint16_t)(w->base + IpUartLsr)) == 0xff) {
        log->gone = 1;
        if (!w->silent) { w->silent = (uint32_t)end + 1; w->silent_at = at; }
    }
    /* A stuck port is not set up again for its LCR (ip_log.h). */
    else if (log->gone || (!log->stuck && IP_LOG_IN((uint16_t)(w->base + IpUartLcr)) != 0x03)) {
        ip_log_again(log);
        if (w->silent) { /* the first line end is for a line that was cut off */
            ip_log_text(log, "\r\nHV:IP:LOG:SILENT="); ip_log_text(log, ip_way_name((IpWayEnd)(w->silent - 1)));
            ip_log_text(log, ":AT="); ip_log_hex(log, w->silent_at);
        }
        w->silent = 0;
        ip_log_missed(log); /* begins with a line end */
    }
    if (((uint32_t)end == w->said && end != IpWayOpen) || w->lines == IpWayLines) return;
    w->said = end;
    ++w->lines;
    if (log->written && log->ring[(log->written - 1) & (IpLogRing - 1)] != '\n') ip_log_text(log, "\r\n");
    ip_log_text(log, "HV:IP:LOG:WAY="); ip_log_text(log, ip_way_name(end));
    ip_log_text(log, ":AT="); ip_log_hex(log, at);
    ip_log_text(log, ":WRITES="); ip_log_hex(log, writes);
    ip_log_text(log, ":TRIES="); ip_log_hex(log, w->tries);
    ip_log_text(log, "\r\n");
}
#endif
