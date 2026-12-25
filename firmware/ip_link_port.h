/** @file The packets of ip_link.h on the hypervisor's own network port: one frame in, answers and text out, the
 * key at the start, and the last text at a stop.
 *
 * The driver of the chip comes first: a header with IpNet and the ip_net_*() functions, which are the same for
 * every chip. "p." is a physical page of the AMD64 manual.
 *
 * One processor at a time. IpLinkPort holds the key, so it lies in the hidden block.
 *
 * The exchange runs before the guest does, on a stack of the hypervisor's own and with GIF = 0. That holds an
 * external SMI, an NMI and an INIT back for as long as it is 0 (p. 1015), and the PC may take a minute. So there
 * is a window in each round, IP_LINK_PORT_WINDOW(), and never inside a call of ip_link.h. Whoever defines it
 * knows whether NMI and #SX have gates that return; without them it is empty, and an SMI waits.
 *
 * Host test with a chip and a PC of its own: lab/tests/ip_link_port_test.c. */
#ifndef HV_IP_LINK_PORT_H
#define HV_IP_LINK_PORT_H
#include "ip_clock.h"
#include "ip_link.h"

enum { IpLinkKeyTries = 60 };                      /**< the PC's end may be started this many times IP_LINK_KEY_EACH late */
#define IP_LINK_KEY_EACH IP_CLOCK_UNITS_PER_SECOND /**< from one packet with the key to the next */

/** Zeroed; then `cable`, and `key`, `piece` and `peer` of `link`, and `net` by ip_net_start(). */
typedef struct {
    IpLink link;
    IpUdpCable cable;
    IpNet net;
    uint8_t repeats; /**< the answer that goes out was asked for again. Anybody on the cable can send an old order
                      *   once more, so its pieces keep no session alive */
} IpLinkPort;

/** Take the next frame, if one has come. A question for our address (ARP) is answered here; without a free
 * place it is dropped, and whoever asked asks again.
 * @param order,why as for ip_link_take().
 * @return IpLinkNone: there was none. IpLinkDrop also for a frame that is no packet of ip_link.h. */
static inline IpLinkTook ip_link_port_take(IpLinkPort *p, IpSerialOrder *order, const char **why)
{
    IpLinkTook took = IpLinkDrop;
    uint32_t bytes, count;
    const uint8_t *text, *frame = ip_net_take(&p->net, &bytes);
    IpUdpPeer from;
    if (!frame) return IpLinkNone;
    uint8_t *out = ip_net_room(&p->net);
    const uint32_t answer = out ? ip_udp_arp(&p->cable, frame, bytes, out) : 0;
    if (answer) ip_net_send(&p->net, answer);
    else if (!ip_udp_take(&p->cable, frame, bytes, &text, &count, &from)) took = ip_link_take(&p->link, text, count, &from, order, why);
    ip_net_taken(&p->net); /* only now: `text` points into the frame */
    if (took == IpLinkAgain) p->repeats = 1;
    else if (took == IpLinkDo || took == IpLinkRefuse) p->repeats = 0;
    return took;
}

/** Send pieces of the kept answer, as long as there are free places.
 * @param answer the bytes that ip_link_answer() was told about.
 * @param most   packets at most.
 * @return the packets that went out; ip_link_waits() says whether there are more. */
static inline uint32_t ip_link_port_answer(IpLinkPort *p, const uint8_t *answer, uint32_t most)
{
    uint32_t sent = 0;
    for (uint8_t *out; sent < most && ip_link_waits(&p->link) && (out = ip_net_room(&p->net)) != 0; ++sent)
        ip_net_send(&p->net, ip_udp_send(&p->cable, &p->link.peer, out, ip_link_piece(&p->link, answer, out + IpUdpText)));
    return sent;
}
/** Send text of the log, as long as there are free places. The parameters, and the lock that the caller holds,
 * are those of ip_link_log().
 * @return the packets that went out. */
static inline uint32_t ip_link_port_log(IpLinkPort *p, const char *ring, uint32_t size, uint32_t written, uint32_t most)
{
    uint32_t sent = 0, count;
    for (uint8_t *out; sent < most && (out = ip_net_room(&p->net)) != 0; ++sent) {
        if ((count = ip_link_log(&p->link, ring, size, written, out + IpUdpText)) == 0) break;
        ip_net_send(&p->net, ip_udp_send(&p->cable, &p->link.peer, out, count));
    }
    return sent;
}
/** The end of the machine, when nobody looks any more: send all text that the ring still has, and wait until the
 * chip has fetched it. Without a PC that has the key, or behind a failed ip_link_port_key(), it does nothing.
 * @param units it ends then, whatever is left. */
static inline void ip_link_port_drain(IpLinkPort *p, const char *ring, uint32_t size, uint32_t written, const IpClock *clock,
                                      uint64_t units)
{
    if (!p->link.ready) return;
    const uint64_t last = ip_clock_deadline(clock, units);
    do {
        if (!ip_link_port_log(p, ring, size, written, ~0u) && ip_net_idle(&p->net)) return; /* a full ring is not idle */
        _mm_pause();
    } while (!ip_clock_due(last));
}

/** Give the PC the key and wait until it says that it has it. The key goes out in the clear, once for each
 * IP_LINK_KEY_EACH. One frame at most holds it, and it is wiped as soon as the chip has fetched it; until then
 * no other is made.
 * @param left receives what ip_net_stop() has said, NULL if it was not called. Another name than NULL: the chip may
 *             still read the frame, before it is wiped or behind it, and use its rings. The key is worth nothing
 *             then, as no order counts any more, but the memory stays the chip's until the machine is reset.
 * @return NULL: the PC has the key, and no frame holds it any more. Otherwise the name of the stop; the port was
 *         told to stop then, the frame is wiped, and nothing is sent any more:
 *         "LINK NO PC"    no good Ready has come;
 *         "LINK KEY HELD" one has, but the chip does not say that it has fetched the frame. */
static inline const char *ip_link_port_key(IpLinkPort *p, const IpClock *clock, const char **left)
{
    *left = 0;
    uint8_t *held = 0; /* the frame with the key */
    for (uint32_t i = 0; i < IpLinkKeyTries; ++i) {
        const uint64_t end = ip_clock_deadline(clock, IP_LINK_KEY_EACH);
        if (!held && !p->link.ready && (held = ip_net_room(&p->net)) != 0)
            ip_net_send(&p->net, ip_udp_send(&p->cable, &p->link.peer, held, ip_link_key(&p->link, held + IpUdpText)));
        do {
            IpSerialOrder order;
            const char *why;
            if (held && ip_net_idle(&p->net)) {
                for (uint32_t k = 0; k < IpUdpFrame; ++k) ((volatile uint8_t *)held)[k] = 0;
                held = 0;
            }
            /* No order counts before Ready. One right behind it stays in the ring: taken here it would get no
             * answer, and its repeats would be dropped as those of an order that is still being carried out. */
            if (!p->link.ready) (void)ip_link_port_take(p, &order, &why);
            if (p->link.ready && !held) return 0;
            IP_LINK_PORT_WINDOW();
            _mm_pause();
        } while (!ip_clock_due(end));
    }
    const char *name = p->link.ready ? "LINK KEY HELD" : "LINK NO PC";
    p->link.ready = 0;
    *left = ip_net_stop(&p->net);
    if (held) for (uint32_t k = 0; k < IpUdpFrame; ++k) ((volatile uint8_t *)held)[k] = 0;
    return name;
}
#endif
