/** @file The hypervisor's network port in the fixtures of HV_IP_PACKETS: the guest is the cable, and the PC at
 * its other end. It has the functions of a chip's driver, and IpCallFrame (ip_call.h) hands whole frames over in
 * registers, as the hypervisor reads no memory of its guest. In fixture images only.
 *
 * While the key is exchanged there is no guest yet. So the packet with the key is answered here, as the PC does
 * it. The frame then waits for the guest as any other one does, and that is how the guest learns the key.
 *
 * What it cannot show: a chip that fetches a frame late. Here a frame is fetched when it is sent, so
 * ip_net_idle() is always 1, and the text of a stop is lost, as the guest does not run any more. Both are in
 * lab/tests/ip_link_port_test.c. Host test of this file: lab/tests/ip_net_guest_test.c. */
#ifndef HV_IP_NET_GUEST_H
#define HV_IP_NET_GUEST_H
#include <intrin.h>
#include "ip_link.h"

enum {
    IpNetPlaces = 16, /**< frames that wait, each way */
    IpNetWords = 190  /**< quadwords of a frame */
};
_Static_assert(8 * IpNetWords >= IpUdpFrame && 8 * IpNetWords >= IpUdpLeast, "a place holds every frame");

/** What the guest asks for: `a` of IpCallFrame. */
typedef enum {
    IpFrameBytes, /**< the answer: bytes of the oldest frame for the PC; 0: there is none */
    IpFrameWord,  /**< b: a quadword of that frame; the answer is its value */
    IpFrameTaken, /**< the PC has it: the next one is the oldest */
    IpFrameWrite, /**< b: where in the PC's next frame; c, d: two quadwords for that place */
    IpFrameSend   /**< b: bytes of that frame, which arrives. The answer: 1; 0: a wrong length, or no place */
} IpFrameCall;

typedef struct {
    uint64_t word[IpNetWords];
    uint32_t bytes;
} IpNetPlace;
/** In the hidden block, on a page boundary as for a chip. */
typedef struct {
    IpNetPlace in[IpNetPlaces], out[IpNetPlaces];
    IpNetPlace put;   /**< ip_net_room() */
    IpNetPlace draft; /**< IpFrameWrite */
    IpHmacWork work;
} IpNetRings;
typedef struct {
    IpNetRings *rings;   /**< 0: not started, or stopped */
    uint32_t come, read; /**< frames from the PC, and those that ip_net_taken() has given back */
    uint32_t sent, gone; /**< frames for the PC, and those that it has */
    uint8_t mac[6];
} IpNet;

/** @param rings zeroed. @return NULL: it cannot fail. */
static inline const char *ip_net_start(IpNet *n, IpNetRings *rings)
{
    static const uint8_t own[6] = {2, 0, 0, 0, 0, 1}; /* bit 1: given by nobody but us */
    n->rings = rings;
    n->come = n->read = n->sent = n->gone = 0;
    ip_udp_copy(n->mac, own, 6);
    return 0;
}
static inline int ip_net_up(IpNet *n) { return n->rings != 0; }

static inline const uint8_t *ip_net_take(IpNet *n, uint32_t *bytes)
{
    if (!n->rings || n->come == n->read) return 0;
    const IpNetPlace *place = &n->rings->in[n->read % IpNetPlaces];
    *bytes = place->bytes;
    return (const uint8_t *)place->word;
}
/** The frame is gone at once, so that whoever still reads it finds out. */
static inline void ip_net_taken(IpNet *n)
{
    __stosb((unsigned char *)&n->rings->in[n->read++ % IpNetPlaces], 0, sizeof(IpNetPlace));
}
/** A frame arrives. @return 0: there is no place. */
static inline int ip_net_arrive(IpNet *n, const IpNetPlace *frame, uint32_t bytes)
{
    if (n->come - n->read == IpNetPlaces) return 0;
    IpNetPlace *place = &n->rings->in[n->come % IpNetPlaces];
    __movsb((unsigned char *)place, (const unsigned char *)frame, sizeof *place);
    place->bytes = bytes;
    ++n->come;
    return 1;
}

static inline int ip_net_idle(IpNet *n) { (void)n; return 1; }
static inline uint8_t *ip_net_room(IpNet *n)
{
    return !n->rings || n->sent - n->gone == IpNetPlaces ? 0 : (uint8_t *)n->rings->put.word;
}
/** The cable as its other end sees it, from a frame that has come from here. */
static inline void ip_net_back(const uint8_t *frame, IpUdpCable *cable, IpUdpPeer *to)
{
    const uint8_t *ip = frame + IpUdpEther, *udp = ip + IpUdpIp4;
    ip_udp_copy(cable->mac, frame, 6);
    ip_udp_copy(cable->ip, ip + 16, 4);
    ip_udp_copy(cable->pc, ip + 12, 4);
    cable->port = (uint16_t)ip_udp_get(udp + 2);
    ip_udp_copy(to->mac, frame + 6, 6);
    to->port = (uint16_t)ip_udp_get(udp);
}
/** The PC's answer to the packet with the key. */
static inline void ip_net_ready(IpNet *n, const uint8_t *frame, uint32_t bytes)
{
    const uint8_t *key = frame + IpUdpText + IpLinkHead;
    if (bytes != IpUdpText + IpLinkHead + IpHmacKey || frame[IpUdpText + 32] != IpLinkToPc || frame[IpUdpText + 33] != IpLinkKey) return;
    IpUdpCable cable;
    IpUdpPeer to;
    ip_net_back(frame, &cable, &to);
    IpNetPlace *draft = &n->rings->draft;
    uint8_t *out = (uint8_t *)draft->word, *text = out + IpUdpText;
    text[32] = IpLinkToHv;
    text[33] = IpLinkReady;
    ip_serial_put(text + 34, 0, 2);
    ip_serial_put(text + 36, 1, 2);
    ip_serial_put(text + 38, IpLinkVersion, 2);
    ip_serial_put(text + 40, 0, 8);
    ip_hmac(&n->rings->work, key, text + IpHmacBytes, IpLinkHead - IpHmacBytes);
    ip_udp_copy(text, n->rings->work.mac, IpHmacBytes);
    (void)ip_net_arrive(n, draft, ip_udp_send(&cable, &to, out, IpLinkHead));
}
static inline void ip_net_send(IpNet *n, uint32_t bytes)
{
    IpNetPlace *place = &n->rings->out[n->sent++ % IpNetPlaces];
    __movsb((unsigned char *)place, (const unsigned char *)&n->rings->put, sizeof *place);
    place->bytes = bytes;
    ip_net_ready(n, (const uint8_t *)place->word, bytes);
}
/** @return NULL: it cannot fail either. */
static inline const char *ip_net_stop(IpNet *n) { n->rings = 0; return 0; }

/** IpCallFrame. @param what an IpFrameCall. @return the answer; 0 for a request that does not exist. */
static inline uint64_t ip_net_call(IpNet *n, uint64_t what, uint64_t at, uint64_t one, uint64_t two)
{
    IpNetRings *r = n->rings;
    if (!r) return 0;
    IpNetPlace *oldest = &r->out[n->gone % IpNetPlaces];
    const int waits = n->sent != n->gone;
    switch (what) {
    case IpFrameBytes: return waits ? oldest->bytes : 0;
    case IpFrameWord: return waits && at < IpNetWords ? oldest->word[at] : 0;
    case IpFrameTaken:
        if (!waits) return 0;
        __stosb((unsigned char *)oldest, 0, sizeof *oldest); /* one of them has the key */
        ++n->gone;
        return 1;
    case IpFrameWrite:
        if (at >= IpNetWords - 1) return 0;
        r->draft.word[at] = one;
        r->draft.word[at + 1] = two;
        return 1;
    case IpFrameSend: return at && at <= IpUdpFrame && ip_net_arrive(n, &r->draft, (uint32_t)at);
    default: return 0;
    }
}
#endif
