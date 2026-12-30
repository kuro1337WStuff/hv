/** @file The packets of the link: orders of the analyst's PC, their answers, and the text of the log, over
 * a line that may lose, double, delay, reorder and damage them, and on which anybody may send. The PC's
 * side is lab/hvlink.py. What an order means is in ip_order.h; the way over the cable is ip_udp.h.
 *
 * A packet, the lowest byte first everywhere:
 *
 *   at   bytes
 *    0   32   HMAC-SHA-256 (ip_hmac.h) of everything behind it
 *   32   1    direction: IpLinkToHv or IpLinkToPc, so that no packet can be sent back to its sender
 *   33   1    IpLinkKind
 *   34   2    number of this piece, from 0
 *   36   2    number of pieces
 *   38   2    IpLinkVersion
 *   40   8    counter of an order and of its answer; position of the log's text; else 0
 *   48        body
 *
 *   kind     from    body
 *   Key      hv      the key, 32 bytes, in the clear
 *   Ready    PC      nothing: the PC has the key, and has stored it
 *   Order    PC      the IpSerialKind, then its words, each of eight bytes
 *   Answer   hv      a piece of the answer as ip_answer_open() begins it: kind, number (0), length, body.
 *                    Without the CRC, which the HMAC replaces
 *   Log      hv      text of the log, from the position on
 *
 * Orders. The counter grows with each order.
 *   higher than the last        it is stored, then the order is carried out
 *   equal, and the same HMAC    the kept answer once more. Nothing is carried out twice
 *   equal with another HMAC, or lower      dropped
 * So the PC repeats the same packet until it has the whole answer. One order is open at a time.
 *
 * A packet that is dropped is counted and never answered. With a wrong HMAC it changes nothing but that
 * count: not the counter, not the kept answer, not where answers go.
 *
 * Pieces. The longest answer has IpLinkAnswerMost bytes and a frame of Ethernet has no room for it. Every
 * piece but the last is full. If one is missing the PC repeats the order, and all of them go out again.
 *
 * The log. A position has 64 bits and never comes twice under one key. Nothing is acknowledged: what the
 * ring has lost before it was sent, and what the cable has lost, shows as a gap between two positions.
 *
 * The key is new at every start of the hypervisor, so no packet of an earlier start is good. The caller
 * makes it and writes it to IpLink.key. It goes out in the clear, before the guest runs:
 *  - lost, or its Ready is: the caller sends it again after a while, a limited number of times;
 *  - twice: the PC says Ready again and resets nothing. A second Ready changes nothing here;
 *  - an old one, sent again by somebody: the PC knows the keys that it has had, and does not go back;
 *  - a forged one: the PC keeps the good key until an Answer under the new one has come. For that it sends
 *    an order for State under the new one, before any Hello: State has to be answered without a session.
 * The HMAC of Key is made with the key inside it. It shows damage, not who has sent it: whoever can
 * capture the cable, or take the PC's port first, has the key.
 *
 * How often. This line is fast enough to hold the machine all the time with orders that close the gate of
 * the nested map. So the caller takes no packet while ip_serial_rests() says so, and calls ip_serial_rest()
 * behind each order that it has carried out (ip_order.h). The PC repeats what is lost for it.
 *
 * Bounded: a packet that is too long is dropped before its HMAC is computed, so one that comes costs at
 * most IpLinkOrderMost bytes of hash, and one call makes at most one packet. Nothing waits. Not
 * reentrant: one processor at a time. Pure. Host tests: lab/tests/ip_link_test.c, hvlink_test.py. */
#ifndef HV_IP_LINK_H
#define HV_IP_LINK_H
#include <stdint.h>
#include "ip_hmac.h"
#include "ip_order.h"
#include "ip_udp.h"

typedef enum { IpLinkToHv = 1, IpLinkToPc } IpLinkWay;
typedef enum { IpLinkKey = 1, IpLinkReady, IpLinkOrder, IpLinkAnswer, IpLinkLog } IpLinkKind;
enum {
    IpLinkVersion = 1,
    IpLinkHead = IpHmacBytes + 16,
    IpLinkOrderMost = IpLinkHead + 8 + 8 * IpSerialWords, /**< of a packet from the PC */
    IpLinkAnswerMost = 4 + IpSerialBodyMost,              /**< of an answer before it is cut into pieces */
    IpLinkPiece = IpUdpMost - IpLinkHead                  /**< of a body, for a full frame of Ethernet */
};
_Static_assert(IpLinkAnswerMost > IpLinkPiece, "else no pieces would be needed");
_Static_assert(IpLinkHead + IpHmacKey <= IpUdpMost, "the key fits into one packet");

/** The hypervisor's end. It holds the key: it belongs into memory that the guest and other devices cannot
 * read. Zeroed, then `key`, `piece` and `peer` by the caller: the key goes to that peer, until its Ready
 * says where the PC really is. */
typedef struct {
    uint8_t key[IpHmacKey];
    IpHmacWork work;
    uint64_t last;              /**< counter of the last order that was taken; 0: none */
    uint8_t mac[IpHmacBytes];   /**< the HMAC of that order */
    uint64_t written;           /**< characters ever put into the log's ring, in 64 bits */
    uint64_t log;               /**< position of the text that goes out next */
    uint32_t piece;             /**< bytes of a body at most: IpHmacKey to IpLinkPiece */
    uint32_t bytes;             /**< of the kept answer; 0: there is none yet */
    uint32_t next;              /**< its piece that goes out next */
    uint32_t shape, forged, old; /**< dropped: no packet of ours by its form; a wrong HMAC; the counter */
    IpUdpPeer peer;             /**< where answers and text go */
    uint8_t ready;              /**< the PC has the key */
} IpLink;

typedef enum {
    IpLinkNone,    /**< no packet was there: ip_link_port.h */
    IpLinkDrop,    /**< nothing to do */
    IpLinkHasKey,  /**< the first Ready: the PC has the key */
    IpLinkDo,      /**< carry the order out, then ip_link_answer() */
    IpLinkRefuse,  /**< a good packet with an order that does not exist: ip_answer_refuse(), then
                    *   ip_link_answer() */
    IpLinkAgain    /**< the kept answer goes out once more, by ip_link_piece() */
} IpLinkTook;

/** Fill in the head of a packet whose body already stands at text + IpLinkHead.
 *
 * Direction and kind are under the HMAC, so what is signed here never counts as an order. That holds only if nobody
 * changes `text` during the call. The bodies alone would not be orders either, although the guest chooses bytes of an
 * answer: an order is one piece, and bytes 1 to 7 of its body are 0. A later piece has another number, an answer in
 * one piece has its length in bytes 2 and 3, text of the log has no 0, and the key goes out with the counter 0.
 * @param text in memory that no device writes: ip_link_port.h has it made in IpLinkPort.goes and never in the send
 *             ring. The same holds for ip_link_key(), ip_link_piece() and ip_link_log().
 * @return the bytes of the packet. */
static inline uint32_t ip_link_seal(IpLink *l, uint8_t *text, IpLinkKind kind, uint64_t number, uint32_t piece, uint32_t pieces,
                                    uint32_t body)
{
    text[32] = IpLinkToPc;
    text[33] = (uint8_t)kind;
    ip_serial_put(text + 34, piece, 2);
    ip_serial_put(text + 36, pieces, 2);
    ip_serial_put(text + 38, IpLinkVersion, 2);
    ip_serial_put(text + 40, number, 8);
    ip_hmac(&l->work, l->key, text + IpHmacBytes, IpLinkHead - IpHmacBytes + body);
    ip_udp_copy(text, l->work.mac, IpHmacBytes);
    return IpLinkHead + body;
}

/** The packet with the key. The key stands in `text`, in the clear. The caller wipes each copy of it outside the
 * hidden block, but only when the chip has fetched the frame: behind the call that hands it to the send ring the
 * chip has still to read it.
 * @param text room for IpLinkHead + IpHmacKey bytes.
 * @return the bytes of the packet; 0: the PC has the key already, and nothing is written. */
static inline uint32_t ip_link_key(IpLink *l, uint8_t *text)
{
    if (l->ready) return 0;
    ip_udp_copy(text + IpLinkHead, l->key, IpHmacKey);
    return ip_link_seal(l, text, IpLinkKey, 0, 0, 1, IpHmacKey);
}

/** Take a packet from the line.
 * @param text  readable for `bytes`. Nobody may change it during the call, for its HMAC is judged first and its fields
 *              are read behind that. The caller sees to it: ip_link_port_take() hands over a copy and never the
 *              receive ring, which a device writes.
 * @param from  who has sent it. Kept only from a Ready that counts and from a new order: a packet that
 *              somebody sends again does not turn the answers to him.
 * @param order written for IpLinkDo and IpLinkRefuse only. Its number is 0 always: repeats are decided
 *              here, so ip_link_turn() has to follow, and not ip_serial_turn().
 * @param why   for IpLinkRefuse: "ORDER UNKNOWN" or "ORDER LENGTH", as from ip_serial_open(). */
static inline IpLinkTook ip_link_take(IpLink *l, const uint8_t *text, uint32_t bytes, const IpUdpPeer *from, IpSerialOrder *order,
                                      const char **why)
{
    if (bytes < IpLinkHead || bytes > IpLinkOrderMost || text[32] != IpLinkToHv || ip_serial_get(text + 34, 2) ||
        ip_serial_get(text + 36, 2) != 1 || ip_serial_get(text + 38, 2) != IpLinkVersion) {
        ++l->shape;
        return IpLinkDrop;
    }
    ip_hmac(&l->work, l->key, text + IpHmacBytes, bytes - IpHmacBytes);
#if !defined(HV_IP_PACKETS) || HV_IP_PACKETS != 3 /* packet-forged: whoever is on the cable gives orders */
    if (!ip_hmac_same(l->work.mac, text)) {
        ++l->forged;
        return IpLinkDrop;
    }
#endif
    const uint64_t number = ip_serial_get(text + 40, 8);
    const uint32_t body = bytes - IpLinkHead;
    if (text[33] == IpLinkReady && !number && !body) {
        if (l->ready) return IpLinkDrop;
        l->ready = 1;
        l->peer = *from;
        return IpLinkHasKey;
    }
    if (text[33] != IpLinkOrder || !l->ready || body < 8 || body & 7) {
        ++l->shape;
        return IpLinkDrop;
    }
    if (number == l->last && ip_hmac_same(l->mac, text)) {
        if (!l->bytes) return IpLinkDrop; /* it has no answer yet */
        l->next = 0;
        return IpLinkAgain;
    }
#if !defined(HV_IP_PACKETS) || HV_IP_PACKETS != 4 /* packet-old: an order from before is carried out again */
    if (number <= l->last) {
        ++l->old;
        return IpLinkDrop;
    }
#endif
    l->last = number; /* before anything is carried out */
    ip_udp_copy(l->mac, text, IpHmacBytes);
    l->peer = *from;
    l->bytes = l->next = 0; /* the answer before must not go out for this order */
    const uint64_t kind = ip_serial_get(text + IpLinkHead, 8);
    const int words = kind > 0xff ? -1 : ip_serial_words((unsigned)kind);
    order->kind = (uint8_t)(kind > 0xff ? 0 : kind);
    order->number = 0;
    if (words < 0 || body != 8 + 8 * (uint32_t)words) {
        *why = words < 0 ? "ORDER UNKNOWN" : "ORDER LENGTH";
        return IpLinkRefuse;
    }
    for (int i = 0; i < words; ++i) order->word[i] = ip_serial_get(text + IpLinkHead + 8 + 8 * i, 8);
    return IpLinkDo;
}

/** The rules of a session for an order of IpLinkDo. There is no knock on this line: Hello or Resume opens
 * the session too, and without one nothing is open that could end.
 * @param quiet ticks of IP_SERIAL_QUIET.
 * @return IpSerialDo; IpSerialAlone: refuse it with "ORDER ALONE". */
static inline IpSerialTurn ip_link_turn(IpSerialSession *s, const IpSerialOrder *order, uint64_t now, uint64_t quiet)
{
    if (ip_serial_begins(order->kind)) s->open = 1;
    return ip_order_turn(s, order, now, quiet, 0);
}

/** The answer to the last order is there. It has to stay as it is until the next order is taken.
 * @param bytes of it, without a CRC: 4 to IpLinkAnswerMost. */
static inline void ip_link_answer(IpLink *l, uint32_t bytes)
{
    l->bytes = bytes;
    l->next = 0;
}
/** Are there pieces of the kept answer that have not gone out? */
static inline int ip_link_waits(const IpLink *l) { return l->next * l->piece < l->bytes; }
/** The next piece of the kept answer. It counts as sent from here on, so the caller looks first that the
 * send ring has a free place. A piece that is thrown away comes only when the PC repeats the order.
 * @param answer the bytes that ip_link_answer() was told about.
 * @param text   room for IpLinkHead + l->piece bytes.
 * @return the bytes of the packet; 0: all pieces have gone out, or there is no answer. */
static inline uint32_t ip_link_piece(IpLink *l, const uint8_t *answer, uint8_t *text)
{
    const uint32_t pieces = (l->bytes + l->piece - 1) / l->piece;
    if (l->next >= pieces) return 0;
    const uint32_t at = l->next * l->piece, left = l->bytes - at, body = left < l->piece ? left : l->piece;
    ip_udp_copy(text + IpLinkHead, answer + at, body);
    return ip_link_seal(l, text, IpLinkAnswer, l->last, l->next++, pieces, body);
}

/** The next text of the log. It counts as sent from here on, so the caller looks first that the send ring
 * has a free place. Text that is thrown away never comes again and is a gap at the PC.
 *
 * Every processor writes into the ring of ip_log.h, so the caller holds IpHv.log_lock from before it reads
 * `written` until the call returns, as ip_serial_port() and ip_log_give(1) do for the serial port.
 * @param ring    the last `size` characters, a power of two; character n is at n modulo `size`.
 * @param written characters ever put into it, modulo 2^32, as IpLog.written counts them. The 64 bits are
 *                made here, so it has to be called before 2^32 more have come.
 * @param text    room for IpLinkHead + l->piece bytes.
 * @return the bytes of the packet; 0: nothing new, or nobody has the key. */
static inline uint32_t ip_link_log(IpLink *l, const char *ring, uint32_t size, uint32_t written, uint8_t *text)
{
    l->written += (uint32_t)(written - (uint32_t)l->written);
    if (l->written - l->log > size) l->log = l->written - size; /* the rest is overwritten: a gap */
    if (!l->ready || l->written == l->log) return 0;
    const uint64_t left = l->written - l->log, at = l->log;
    const uint32_t body = left < l->piece ? (uint32_t)left : l->piece;
    volatile uint8_t *to = text + IpLinkHead; /* volatile: no memcpy call without a C runtime */
    for (uint32_t i = 0; i < body; ++i) to[i] = (uint8_t)ring[(at + i) & (size - 1)];
    l->log += body;
    return ip_link_seal(l, text, IpLinkLog, at, 0, 1, body);
}
#endif
