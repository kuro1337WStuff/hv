/** @file The packets of ip_link.h on the hypervisor's own network port: one frame in, answers and text out, the
 * key at the start, and the last text at a stop.
 *
 * The driver of the chip comes first: a header with IpNet and the ip_net_*() functions, which are the same for
 * every chip. "p." is a physical page of the AMD64 manual.
 *
 * One processor at a time. IpLinkPort holds the key, so it lies in the hidden block.
 *
 * To the ring. A packet is made, signed and given its headers in IpLinkPort.goes, and the finished frame is copied into
 * a free place. So HMAC and checksums are those of what this processor has written, and nothing of a frame is read back
 * from the ring. If a packet were made there, a device could change it in front of its HMAC, the direction and the kind
 * too, and the hypervisor would sign an order to itself. What a device can still do there: spoil a frame, and read it,
 * so it finds the key at the start, as does whoever is on the cable. The answer to ARP is written into the ring at once,
 * for nothing of it is signed or read back. `goes` lies in the hypervisor's block: no chip is given its address, but
 * only the maps of an IOMMU forbid a device to go there. An image with HV_UNIT_PORT has them. In every other image with a
 * port nothing forbids it.
 * Host test with a device that writes between any two accesses: lab/tests/ip_link_out_test.c.
 *
 * The exchange runs before the guest does, on a stack of the hypervisor's own and with GIF = 0. That holds an
 * external SMI, an NMI and an INIT back for as long as it is 0 (p. 1015), and the PC may take a minute. So there
 * is a window in each round, IP_LINK_PORT_WINDOW(), and never inside a call of ip_link.h. Whoever defines it
 * knows whether NMI and #SX have gates that return; without them it is empty, and an SMI waits.
 *
 * From the ring. A received frame lies in memory that devices write, and one that can write there can change it at
 * any moment, also between a check and a use. So ip_link_port_take() reads each byte once, into IpLinkPort.come, and
 * gives the place back. ip_udp.h and ip_link.h see that copy only: the order that is carried out is the one whose
 * HMAC was right. Who sees to what:
 *  - the driver: it takes the length of a frame from the descriptor in one read, and judges that. Its host test changes
 *    the descriptor behind that read;
 *  - ip_link_port_take(): one read of each byte, none behind ip_net_taken(), and never more than IpUdpFrame bytes. The
 *    longest packet of the PC makes a frame of IpUdpText + IpLinkOrderMost bytes, 122. A longer one is copied as well,
 *    for its checksum covers all of it, and is dropped without an HMAC;
 *  - the nested tables: no processor of the guest reaches the copy, the key or the rings;
 *  - the maps of the IOMMU, in an image with HV_UNIT_PORT only: that no device writes to the copy. The port's map has
 *    nothing but the rings, and that of all other devices has nothing of the block (ip_iommu_map.h). In every other image
 *    with a port nobody sees to it: the copy lies in the hypervisor's block as the rings do, at an address that no chip
 *    is given, and that is all.
 * Host test with a device that changes the frame between any two reads: lab/tests/ip_link_in_test.c.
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
    uint8_t come[IpUdpFrame]; /**< the received frame, read once out of the ring: only this copy is judged and used */
    IpUdpCable cable;
    uint8_t goes[IpUdpFrame]; /**< the frame that goes out next, until it is finished. Nobody wipes it, so the key stays
                               *   here behind its packet: a later body of less than IpHmacKey bytes covers a part of it,
                               *   and if no packet follows, all of it stays. `link` holds the key in any case, and only
                               *   the bytes of a finished frame get into the ring */
    IpNet net;
    uint8_t repeats; /**< the answer that goes out was asked for again. Anybody on the cable can send an old order
                      *   once more, so its pieces keep no session alive */
} IpLinkPort;

/** Take the next frame, if one has come. A question for our address (ARP) is answered here; without a free
 * place it is dropped, and whoever asked asks again.
 *
 * All of it is judged and used in a copy: "From the ring" above. That costs one more pass over the bytes of a frame,
 * at most IpUdpFrame of them.
 * @param order,why as for ip_link_take().
 * @return IpLinkNone: there was none. IpLinkDrop also for a frame that is no packet of ip_link.h. */
static inline IpLinkTook ip_link_port_take(IpLinkPort *p, IpSerialOrder *order, const char **why)
{
    IpLinkTook took = IpLinkDrop;
    uint32_t bytes, count;
    const uint8_t *text;
    const volatile uint8_t *frame = ip_net_take(&p->net, &bytes); /* volatile: the compiler reads no byte twice either */
    IpUdpPeer from;
    if (!frame) return IpLinkNone;
    for (uint32_t i = 0; i < bytes && i < IpUdpFrame; ++i) p->come[i] = frame[i]; /* ip_udp.h drops a longer one */
    ip_net_taken(&p->net); /* the chip may write there from here on */
    uint8_t *out = ip_net_room(&p->net);
    const uint32_t answer = out ? ip_udp_arp(&p->cable, p->come, bytes, out) : 0;
    if (answer) ip_net_send(&p->net, answer);
    else if (!ip_udp_take(&p->cable, p->come, bytes, &text, &count, &from)) took = ip_link_take(&p->link, text, count, &from, order, why);
    if (took == IpLinkAgain) p->repeats = 1;
    else if (took == IpLinkDo || took == IpLinkRefuse) p->repeats = 0;
    return took;
}

/** Put the headers before the packet that stands in `goes`, and the finished frame into the ring.
 * @param place the last ip_net_room(), not NULL. Each byte of the frame is written there once, and none is read.
 * @param count bytes of the packet. */
static inline void ip_link_port_send(IpLinkPort *p, uint8_t *place, uint32_t count)
{
    const uint32_t bytes = ip_udp_send(&p->cable, &p->link.peer, p->goes, count);
    ip_udp_copy(place, p->goes, bytes);
    ip_net_send(&p->net, bytes);
}

/** Send pieces of the kept answer, as long as there are free places.
 * @param answer the bytes that ip_link_answer() was told about.
 * @param most   packets at most.
 * @return the packets that went out; ip_link_waits() says whether there are more. */
static inline uint32_t ip_link_port_answer(IpLinkPort *p, const uint8_t *answer, uint32_t most)
{
    uint32_t sent = 0;
    for (uint8_t *out; sent < most && ip_link_waits(&p->link) && (out = ip_net_room(&p->net)) != 0; ++sent)
        ip_link_port_send(p, out, ip_link_piece(&p->link, answer, p->goes + IpUdpText));
    return sent;
}
/** Send text of the log, as long as there are free places. The parameters, and the lock that the caller holds,
 * are those of ip_link_log().
 * @return the packets that went out. */
static inline uint32_t ip_link_port_log(IpLinkPort *p, const char *ring, uint32_t size, uint32_t written, uint32_t most)
{
    uint32_t sent = 0, count;
    for (uint8_t *out; sent < most && (out = ip_net_room(&p->net)) != 0; ++sent) {
        if ((count = ip_link_log(&p->link, ring, size, written, p->goes + IpUdpText)) == 0) break;
        ip_link_port_send(p, out, count);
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
 * IP_LINK_KEY_EACH. One place of the ring at most holds it, and it is wiped as soon as the chip has fetched it; until
 * then no other is filled.
 * @param left receives what ip_net_stop() has said, NULL if it was not called. Another name than NULL: the chip may
 *             still read the frame, before it is wiped or behind it, and use its rings. The key is worth nothing
 *             then, as no order counts any more, but the memory stays the chip's until the machine is reset.
 * @return NULL: the PC has the key, and no frame in the ring holds it any more. Otherwise the name of the stop; the port
 *         was told to stop then, the frame is wiped, and nothing is sent any more:
 *         "LINK NO PC"    no good Ready has come;
 *         "LINK KEY HELD" one has, but the chip does not say that it has fetched the frame. */
static inline const char *ip_link_port_key(IpLinkPort *p, const IpClock *clock, const char **left)
{
    *left = 0;
    uint8_t *held = 0; /* the frame with the key */
    for (uint32_t i = 0; i < IpLinkKeyTries; ++i) {
        const uint64_t end = ip_clock_deadline(clock, IP_LINK_KEY_EACH);
        if (!held && !p->link.ready && (held = ip_net_room(&p->net)) != 0)
            ip_link_port_send(p, held, ip_link_key(&p->link, p->goes + IpUdpText));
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
