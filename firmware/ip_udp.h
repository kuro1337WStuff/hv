/** @file Ethernet, IPv4, UDP and the answer to ARP for the link (ip_link.h): what lies between a frame of
 * the cable and the text of a packet. Nothing here knows a key; whatever comes out is still untrusted.
 *
 * Two machines on one cable, with addresses that both know: IpUdpCable. The hardware address and the port
 * of the PC are not fixed: they come with each datagram as IpUdpPeer. This file keeps neither, so a frame
 * that nobody has proved changes nothing. ip_link.h keeps them once the HMAC is right.
 *
 *   at   bytes
 *    0   6, 6, 2   Ethernet: to, from, type 0800h (RFC 894, "Frame Format") or 0806h for ARP
 *   14   20        IPv4 without options (RFC 791 section 3.1)
 *   34   8         UDP (RFC 768)
 *   42             the text, IpUdpMost bytes at most
 *
 * All numbers have the highest byte first. The frame is without its check sequence of four bytes, which
 * the network chip makes and takes.
 *
 * What is dropped, always without an answer:
 *  - a frame shorter than its headers, or longer than 1514 bytes (RFC 894: 1500 for the datagram);
 *  - IPv4: another version (RFC 1122 section 3.2.1.1), options, a wrong header checksum (3.2.1.2), a total
 *    length that the frame does not have, any fragment (offset or MF not 0), other addresses than the two.
 *    Options are allowed on the Internet; the PC's program asks for none, so none are read here;
 *  - UDP: a length that is not the rest of the datagram, another port, no checksum (4.1.3.4 leaves that to
 *    the application) or a wrong one;
 *  - a frame to another hardware address, or to all: RFC 1122 section 3.3.6.
 * The time to live is not looked at (3.2.1.7), nor is the identification: datagrams here are atomic
 * (RFC 6864 section 4.1).
 *
 * Bounded: each function reads the frame at most three times and waits for nothing. So what it has judged it
 * reads again, and nobody may change the frame during a call, nor its text before that is used. A receive ring
 * does not promise this, as a device writes it: ip_link_port.h hands over a copy. ip_net_echo.c hands over the ring
 * itself; it has no key and no orders, and sends back whatever came. Pure. Host test: lab/tests/ip_udp_test.c. */
#ifndef HV_IP_UDP_H
#define HV_IP_UDP_H
#include <stdint.h>

enum {
    IpUdpEther = 14,         /**< bytes of the Ethernet header */
    IpUdpIp4 = 20,           /**< of the IPv4 header */
    IpUdpHead = 8,           /**< of the UDP header */
    IpUdpText = IpUdpEther + IpUdpIp4 + IpUdpHead, /**< where the text begins in a frame */
    IpUdpLeast = 60,         /**< of a frame: 46 bytes of data (RFC 894), filled up with zeros */
    IpUdpFrame = IpUdpEther + 1500, /**< of a frame at most */
    IpUdpMost = IpUdpFrame - IpUdpText, /**< of the text at most: 1472 */
    IpUdpArp = 28            /**< of an ARP packet for Ethernet and IPv4 (RFC 826) */
};

/** What both sides know. */
typedef struct {
    uint8_t mac[6];   /**< the hypervisor's hardware address */
    uint8_t ip[4];    /**< its IPv4 address */
    uint8_t pc[4];    /**< that of the PC */
    uint16_t port;    /**< the hypervisor's UDP port */
} IpUdpCable;
/** Where a datagram came from, and where the answer goes. */
typedef struct {
    uint8_t mac[6];
    uint16_t port;
} IpUdpPeer;

static inline uint32_t ip_udp_get(const uint8_t *at) { return (uint32_t)at[0] << 8 | at[1]; }
static inline void ip_udp_put(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value >> 8);
    at[1] = (uint8_t)value;
}
static inline void ip_udp_copy(uint8_t *to, const uint8_t *from, uint32_t bytes)
{
    volatile uint8_t *at = to; /* volatile: no memcpy call without a C runtime */
    for (uint32_t i = 0; i < bytes; ++i) at[i] = from[i];
}
static inline int ip_udp_same(const uint8_t *a, const uint8_t *b, uint32_t bytes)
{
    for (uint32_t i = 0; i < bytes; ++i) if (a[i] != b[i]) return 0;
    return 1;
}
/** The one's complement sum of RFC 1071 section 1, not yet inverted. An odd last byte counts as if a zero
 * followed it.
 * @param sum what came before it, of an even number of bytes; 0: nothing.
 * @param bytes at most 65535, so that 32 bits are enough. */
static inline uint32_t ip_udp_sum(uint32_t sum, const uint8_t *at, uint32_t bytes)
{
    for (uint32_t i = 0; i + 1 < bytes; i += 2) sum += ip_udp_get(at + i);
    if (bytes & 1) sum += (uint32_t)at[bytes - 1] << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return sum;
}
/** The sum of a UDP datagram with the pseudo header of RFC 768: both addresses, the protocol, the length.
 * @param ip the IPv4 header, with the UDP header behind it. */
static inline uint32_t ip_udp_whole(const uint8_t *ip, uint32_t udp)
{
    return ip_udp_sum(ip_udp_sum(17 + udp, ip + 12, 8), ip + IpUdpIp4, udp);
}

/** Take the datagram out of a frame.
 * @param frame readable for `bytes`, which is what the chip says has come.
 * @param text  the text, inside `frame` and not a copy of it; written on success only, as are the next two.
 * @return NULL; else why it is dropped, for the one who counts: "UDP FRAME": its length; "UDP TYPE": no
 *         IPv4; "UDP OTHER": for or from somebody else; "UDP HEADER": version, options, lengths or header
 *         checksum; "UDP FRAGMENT"; "UDP PROTOCOL": no UDP; "UDP LENGTH"; "UDP SUM": none or a wrong one. */
static inline const char *ip_udp_take(const IpUdpCable *c, const uint8_t *frame, uint32_t bytes, const uint8_t **text,
                                      uint32_t *count, IpUdpPeer *from)
{
    if (bytes < IpUdpText || bytes > IpUdpFrame) return "UDP FRAME";
    if (ip_udp_get(frame + 12) != 0x0800) return "UDP TYPE";
    if (!ip_udp_same(frame, c->mac, 6) || (frame[6] & 1)) return "UDP OTHER"; /* bit 0: a group, never a sender */
    const uint8_t *ip = frame + IpUdpEther, *udp = ip + IpUdpIp4;
    const uint32_t total = ip_udp_get(ip + 2);
    if (ip[0] != 0x45 || total < IpUdpIp4 + IpUdpHead || total > bytes - IpUdpEther) return "UDP HEADER";
    if (ip_udp_sum(0, ip, IpUdpIp4) != 0xffff) return "UDP HEADER";
    if (ip_udp_get(ip + 6) & 0x3fff) return "UDP FRAGMENT"; /* MF and the offset */
    if (ip[9] != 17) return "UDP PROTOCOL";
    if (!ip_udp_same(ip + 12, c->pc, 4) || !ip_udp_same(ip + 16, c->ip, 4)) return "UDP OTHER";
    if (ip_udp_get(udp + 4) != total - IpUdpIp4) return "UDP LENGTH";
    if (!ip_udp_get(udp + 6) || ip_udp_whole(ip, total - IpUdpIp4) != 0xffff) return "UDP SUM";
    if (ip_udp_get(udp + 2) != c->port || !ip_udp_get(udp)) return "UDP OTHER";
    ip_udp_copy(from->mac, frame + 6, 6);
    from->port = (uint16_t)ip_udp_get(udp);
    *text = frame + IpUdpText;
    *count = total - IpUdpIp4 - IpUdpHead;
    return 0;
}

/** Put the headers before a text that already stands at frame + IpUdpText.
 * @param frame room for IpUdpText + count, and for IpUdpLeast. It is read back for the checksums.
 * @param count at most IpUdpMost.
 * @return the bytes to send; 0: the text is too long, and the frame is as before. */
static inline uint32_t ip_udp_send(const IpUdpCable *c, const IpUdpPeer *to, uint8_t *frame, uint32_t count)
{
    if (count > IpUdpMost) return 0;
    uint8_t *ip = frame + IpUdpEther, *udp = ip + IpUdpIp4;
    ip_udp_copy(frame, to->mac, 6);
    ip_udp_copy(frame + 6, c->mac, 6);
    ip_udp_put(frame + 12, 0x0800);
    ip_udp_put(ip, 0x4500);
    ip_udp_put(ip + 2, IpUdpIp4 + IpUdpHead + count);
    ip_udp_put(ip + 4, 0);      /* any value: RFC 6864 section 4.1 */
    ip_udp_put(ip + 6, 0x4000); /* DF */
    ip_udp_put(ip + 8, 64 << 8 | 17);
    ip_udp_put(ip + 10, 0);
    ip_udp_copy(ip + 12, c->ip, 4);
    ip_udp_copy(ip + 16, c->pc, 4);
    ip_udp_put(ip + 10, ~ip_udp_sum(0, ip, IpUdpIp4));
    ip_udp_put(udp, c->port);
    ip_udp_put(udp + 2, to->port);
    ip_udp_put(udp + 4, IpUdpHead + count);
    ip_udp_put(udp + 6, 0);
    const uint32_t sum = ~ip_udp_whole(ip, IpUdpHead + count) & 0xffff;
    ip_udp_put(udp + 6, sum ? sum : 0xffff); /* 0 would say that there is none: RFC 768 */
    uint32_t bytes = IpUdpText + count;
    for (volatile uint8_t *at = frame; bytes < IpUdpLeast; ++bytes) at[bytes] = 0;
    return bytes;
}

/** Answer an ARP request for the hypervisor's address (RFC 826, "Packet Reception"). Nothing is learned
 * from it. Asked by the PC, or by somebody without an address yet, whose request has zeros there (an ARP
 * Probe, RFC 5227 section 2.1.1): so a PC that was given our address by mistake finds out.
 * @param out room for IpUdpLeast bytes; not the frame itself.
 * @return the bytes to send; 0: no such request, and nothing is written. */
static inline uint32_t ip_udp_arp(const IpUdpCable *c, const uint8_t *frame, uint32_t bytes, uint8_t *out)
{
    static const uint8_t request[8] = {0, 1, 8, 0, 6, 4, 0, 1}; /* Ethernet, IPv4, their lengths, request */
    static const uint8_t all[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, none[4] = {0};
    if (bytes < IpUdpEther + IpUdpArp || bytes > IpUdpFrame || ip_udp_get(frame + 12) != 0x0806) return 0;
    if (!ip_udp_same(frame, all, 6) && !ip_udp_same(frame, c->mac, 6)) return 0;
    const uint8_t *arp = frame + IpUdpEther;
    if (!ip_udp_same(arp, request, 8) || !ip_udp_same(arp + 24, c->ip, 4)) return 0;
    if ((arp[8] & 1) || !ip_udp_same(arp + 8, frame + 6, 6)) return 0; /* it asks for itself, and is no group */
    if (!ip_udp_same(arp + 14, c->pc, 4) && !ip_udp_same(arp + 14, none, 4)) return 0;
    ip_udp_copy(out, arp + 8, 6);
    ip_udp_copy(out + 6, c->mac, 6);
    ip_udp_put(out + 12, 0x0806);
    uint8_t *to = out + IpUdpEther;
    ip_udp_copy(to, request, 6);
    ip_udp_put(to + 6, 2);
    ip_udp_copy(to + 8, c->mac, 6);
    ip_udp_copy(to + 14, c->ip, 4);
    ip_udp_copy(to + 18, arp + 8, 10); /* the asker's two addresses */
    uint32_t at = IpUdpEther + IpUdpArp;
    for (volatile uint8_t *rest = out; at < IpUdpLeast; ++at) rest[at] = 0;
    return at;
}
#endif
