/** @file The PC at the other end of the packets, in the guest of the fixtures of HV_IP_PACKETS: it learns the key
 * from the frame that has waited for it, makes orders, and checks answers and text of the log. ip_fixture_serial.c
 * moves the frames.
 *
 * It also has the search for the key. That goes through all memory of the guest, this program's as well, so the
 * PC's own copy is in none of the forms that are searched: it is kept XOR SFP_MASK, and in the clear only while an
 * HMAC is made. The searched forms, each as eight bytes from every place in it, so that a piece of 15 bytes is
 * found wherever it lies:
 *   the key; the key XOR 36h; the key XOR 5Ch; the same three as words of 32 bits, the way SHA-256 loads them;
 *   and state and block of SHA-256 behind each of the two XOR blocks, from which the key can be computed back.
 *
 * Without a machine. Host test: lab/tests/ip_fixture_packets_test.c. */
#ifndef HV_IP_FIXTURE_PACKETS_H
#define HV_IP_FIXTURE_PACKETS_H
#include "ip_fixture_serial.h"
#include "ip_net_guest.h"

#define SFP_MASK UINT64_C(0x9d2c5680efc60a71) /**< any number whose bytes are not all the same */
#define SFP_NONE (~UINT64_C(0))

/** Zeroed, then sfp_key(). */
typedef struct {
    IpUdpCable cable;                /**< as the PC sees it: `pc` is the hypervisor */
    IpUdpPeer to;
    uint64_t key[IpHmacKey / 8];     /**< XOR SFP_MASK */
    uint64_t clear[IpHmacKey / 8];   /**< zero but for an HMAC that is being made */
    uint8_t form[IpHmacKey];         /**< the same for sfp_search() */
    IpHmacWork work;
    uint64_t last;                   /**< counter of the newest order */
    uint64_t asked;                  /**< that of the order whose answer is waited for */
    uint64_t text, gaps;             /**< the log: the position that comes next, and how often another one came */
    uint32_t got, bytes;             /**< pieces of the answer by their bits, and its length when the last is there */
    uint8_t begins;                  /**< the log began with its first line */
} SfpPc;

typedef enum {
    SfpWrong, /**< no packet that the hypervisor may send now */
    SfpPiece, /**< of an answer that has more */
    SfpWhole, /**< the answer is in SfHeard, as one of the serial line would be */
    SfpText   /**< of the log */
} SfpTook;

static inline void sfp_wipe(void *at, uint32_t bytes)
{
    for (uint32_t i = 0; i < bytes; ++i) ((volatile uint8_t *)at)[i] = 0;
}
static inline void sfp_clear(SfpPc *p)
{
    volatile uint64_t *clear = p->clear;
    for (unsigned i = 0; i < IpHmacKey / 8; ++i) clear[i] = p->key[i] ^ SFP_MASK;
}
/** The HMAC of a text, in p->work.mac. */
static __declspec(noinline) void sfp_hmac(SfpPc *p, const uint8_t *text, uint32_t bytes)
{
    sfp_clear(p);
    ip_hmac(&p->work, (const uint8_t *)p->clear, text, bytes);
    sfp_wipe(p->clear, sizeof p->clear);
}

/** The first frame of all has the key. It is wiped here.
 * @return 0: it is another one. */
static inline int sfp_key(SfpPc *p, uint8_t *frame, uint32_t bytes)
{
    const uint8_t *text = frame + IpUdpText;
    if (bytes != IpUdpText + IpLinkHead + IpHmacKey || text[32] != IpLinkToPc || text[33] != IpLinkKey) return 0;
    ip_net_back(frame, &p->cable, &p->to);
    for (unsigned i = 0; i < IpHmacKey / 8; ++i) p->key[i] = ip_serial_get(text + IpLinkHead + 8 * i, 8) ^ SFP_MASK;
    sfp_wipe(frame, bytes);
    return 1;
}

/** Make the packet of a new order at frame + IpUdpText. ip_udp_send() has to follow.
 * @param words of `word`; whether the order has so many is not looked at.
 * @return the bytes of the packet. */
static inline uint32_t sfp_order(SfpPc *p, uint8_t *frame, uint64_t kind, const uint64_t *word, uint32_t words)
{
    uint8_t *text = frame + IpUdpText;
    const uint32_t bytes = IpLinkHead + 8 + 8 * words;
    text[32] = IpLinkToHv;
    text[33] = IpLinkOrder;
    ip_serial_put(text + 34, 0, 2);
    ip_serial_put(text + 36, 1, 2);
    ip_serial_put(text + 38, IpLinkVersion, 2);
    ip_serial_put(text + 40, ++p->last, 8);
    ip_serial_put(text + IpLinkHead, kind, 8);
    for (uint32_t i = 0; i < words; ++i) ip_serial_put(text + IpLinkHead + 8 + 8 * i, word[i], 8);
    sfp_hmac(p, text + IpHmacBytes, bytes - IpHmacBytes);
    ip_udp_copy(text, p->work.mac, IpHmacBytes);
    return bytes;
}
/** From here on the answer to the packet in this frame is waited for, whether it is new or not. */
static inline void sfp_asks(SfpPc *p, const uint8_t *frame)
{
    p->asked = ip_serial_get(frame + IpUdpText + 40, 8);
    p->got = p->bytes = 0;
}

/** Take a frame of the hypervisor.
 * @param h zeroed before sfp_asks(). With SfpWhole it has the answer, and the length and the sum that sf_body()
 *          looks at; the length in the answer's own head is the hypervisor's. */
static inline SfpTook sfp_take(SfpPc *p, const uint8_t *frame, uint32_t bytes, SfHeard *h)
{
    static const char first[] = "HV:CFG:V=";
    const uint8_t *text;
    uint32_t count;
    IpUdpPeer from;
    if (ip_udp_take(&p->cable, frame, bytes, &text, &count, &from) || count < IpLinkHead || text[32] != IpLinkToPc ||
        ip_serial_get(text + 38, 2) != IpLinkVersion) return SfpWrong;
    sfp_hmac(p, text + IpHmacBytes, count - IpHmacBytes);
    if (!ip_hmac_same(p->work.mac, text)) return SfpWrong;
    const uint32_t piece = (uint32_t)ip_serial_get(text + 34, 2), pieces = (uint32_t)ip_serial_get(text + 36, 2);
    const uint32_t body = count - IpLinkHead, at = piece * IpLinkPiece;
    const uint64_t number = ip_serial_get(text + 40, 8);
    text += IpLinkHead;
    if (text[33 - IpLinkHead] == IpLinkLog) {
        if (number < p->text) return SfpWrong; /* that text has come already */
        p->gaps += number != p->text;
        if (!number) p->begins = body >= sizeof first - 1 && ip_udp_same(text, (const uint8_t *)first, sizeof first - 1);
        p->text = number + body;
        return SfpText;
    }
    if (text[33 - IpLinkHead] != IpLinkAnswer || number != p->asked || !body || piece >= pieces || pieces > 32 ||
        at + body > SfAnswerMost - 4 || (piece + 1 < pieces && body != IpLinkPiece)) return SfpWrong;
    ip_udp_copy(h->byte + at, text, body);
    p->got |= 1u << piece;
    if (piece + 1 == pieces) p->bytes = at + body;
    if (p->got != (uint32_t)((UINT64_C(1) << pieces) - 1)) return SfpPiece;
    ip_serial_put(h->byte + p->bytes, ip_serial_sum(h->byte, p->bytes), 4);
    h->have = p->bytes + 4;
    h->whole = 1;
    return SfpWhole;
}

/* ---- the search ---- */
enum { SfpPlaces = 20, SfpValues = 6 * 25 + 2 * (25 + 57) };
/** Zeroed, then sfp_search(). */
typedef struct {
    uint64_t want[SfpValues];             /**< XOR SFP_MASK */
    uint32_t count;
    uint8_t maybe[1u << (SfpPlaces - 3)]; /**< a bit for each value that may be one of them */
} SfpSearch;

/** @param value XOR SFP_MASK. */
static inline uint32_t sfp_place(uint64_t value) { return (uint32_t)(value * UINT64_C(0x9e3779b97f4a7c15) >> (64 - SfpPlaces)); }
static inline void sfp_add(SfpSearch *s, const uint8_t *form, uint32_t bytes)
{
    for (uint32_t i = 0; i + 8 <= bytes; ++i) {
        const uint64_t value = ip_serial_get(form + i, 8) ^ SFP_MASK;
        const uint32_t place = sfp_place(value);
        s->want[s->count++] = value;
        s->maybe[place >> 3] |= (uint8_t)(1u << (place & 7));
    }
}
/** @param at,bytes readable, multiples of 8.
 * @return the address of the first eight bytes that belong to one of the forms; SFP_NONE. */
static inline uint64_t sfp_find(const SfpSearch *s, uint64_t at, uint64_t bytes)
{
    const volatile uint64_t *from = (const volatile uint64_t *)at;
    for (uint64_t i = 0; i < bytes / 8; ++i) {
        const uint64_t read = from[i], value = read ^ SFP_MASK;
        if (!read) continue; /* most of the memory */
        const uint32_t place = sfp_place(value);
        if (!(s->maybe[place >> 3] >> (place & 7) & 1)) continue;
        for (uint32_t k = 0; k < s->count; ++k) if (s->want[k] == value) return at + 8 * i;
    }
    return SFP_NONE;
}
static __declspec(noinline) int sfp_search_run(SfpSearch *s, SfpPc *p)
{
    static const uint8_t pad[3] = {0, 0x36, 0x5c};
    const uint8_t *key = (const uint8_t *)p->clear;
    volatile uint8_t *form = p->form;
    sfp_clear(p);
    for (unsigned k = 0; k < 3; ++k) {
        for (unsigned i = 0; i < IpHmacKey; ++i) form[i] = key[i] ^ pad[k];
        sfp_add(s, p->form, IpHmacKey);
        for (unsigned i = 0; i < IpHmacKey; ++i) form[i] = key[i ^ 3] ^ pad[k];
        sfp_add(s, p->form, IpHmacKey);
    }
    for (unsigned k = 1; k < 3; ++k) {
        ip_hmac_pad(&p->work, key, 0x01010101u * pad[k]);
        sfp_add(s, (const uint8_t *)p->work.state, sizeof p->work.state);
        sfp_add(s, (const uint8_t *)p->work.block, sizeof p->work.block);
    }
    const int finds = sfp_find(s, (uint64_t)p->clear, sizeof p->clear) == (uint64_t)p->clear;
    sfp_wipe(p->form, sizeof p->form);
    sfp_wipe(&p->work, sizeof p->work);
    sfp_wipe(p->clear, sizeof p->clear);
    return finds;
}
/** Prepare the search for the key of `p`.
 * @return 1: it finds the key where it is known to be. */
static inline int sfp_search(SfpSearch *s, SfpPc *p)
{
    const int finds = sfp_search_run(s, p);
    ip_hmac_sweep(0, 0, 0, 0);
    return finds;
}
#endif
