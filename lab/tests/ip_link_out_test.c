/** @file Host test of the frames that firmware/ip_link_port.h sends: a device writes into the send ring while one is made.
 *
 * The device wants an order to the hypervisor with a good HMAC. So it puts one where the packet's fields and body stand,
 * behind access n for every n, once or again behind each later access. What goes out has to have the HMAC and the
 * headers of the packet that the hypervisor meant. Each byte of it is written into the ring once, and none is read back.
 * And the device's order has to stand in the ring when it should have been put there, and in the frame that went out if
 * the device has written it again behind the last access: without that a run shows nothing.
 * The packets are the one with the key, text of the log, an answer, and the last piece of a longer one, whose bytes the
 * guest has chosen; with a body of 8, 16, 24 and 32 bytes, for an order has one of these lengths.
 *
 * From the repository root: cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_link_out_test.c && ip_link_out_test.exe */
#include <stdio.h>
#include "ip_link_ring.h"
static uint64_t ticks_;
#define IP_CLOCK_TSC() (ticks_ += 1000)
#define IP_LINK_PORT_WINDOW() ((void)0)
#include "../../firmware/ip_clock.h"
#include "../../firmware/ip_link.h"

static int failed;
#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); failed = 1; } } while (0)

static const IpUdpCable cable = {{2, 0, 0, 0, 0, 1}, {192, 168, 77, 1}, {192, 168, 77, 2}, 51000},
                        back = {{2, 0, 0, 0, 0, 2}, {192, 168, 77, 2}, {192, 168, 77, 1}, 50000};
static const IpUdpPeer hypervisor = {{2, 0, 0, 0, 0, 1}, 51000}, pc = {{2, 0, 0, 0, 0, 2}, 50000};
static uint8_t key[IpHmacKey];

/** Sign a packet as whoever has the key. */
static void sign(uint8_t *text, uint32_t bytes)
{
    static IpHmacWork work;
    ip_hmac(&work, key, text + IpHmacBytes, bytes - IpHmacBytes);
    memcpy(text, work.mac, IpHmacBytes);
}

/* ---- the chip: it fetches a frame as soon as it gets it, and the PC says Ready to the first one ---- */
typedef struct { uint32_t waits; } IpNet;
static uint8_t got[IpUdpFrame];
static uint32_t got_bytes;
static const uint8_t *ip_net_take(IpNet *n, uint32_t *bytes)
{
    *bytes = n->waits;
    return n->waits ? ring_ : 0;
}
static void ip_net_taken(IpNet *n) { n->waits = 0; }
static uint8_t *ip_net_room(IpNet *n) { (void)n; return ring_ + RingPage; }
static void ip_net_send(IpNet *n, uint32_t bytes)
{
    ring_rest(); /* what a device does to the frame from here on is the cable's */
    memcpy(got, ring_ + RingPage, bytes);
    got_bytes = bytes;
    uint8_t *text = ring_ + IpUdpText;
    memset(ring_, 0, IpUdpText + IpLinkHead);
    text[32] = IpLinkToHv;
    text[33] = IpLinkReady;
    text[36] = 1;
    text[38] = IpLinkVersion;
    sign(text, IpLinkHead);
    n->waits = ip_udp_send(&back, &hypervisor, ring_, IpLinkHead);
}
static int ip_net_idle(IpNet *n) { (void)n; return 1; }
static const char *ip_net_stop(IpNet *n) { (void)n; return 0; }
#include "../../firmware/ip_link_port.h"

/* ---- the device ---- */
enum { Fields = IpUdpText + IpHmacBytes }; /* where they begin in a frame */
static uint8_t wish[IpLinkOrderMost - IpHmacBytes]; /* its order, without the HMAC */
static uint32_t turn, stays, body;
static uint32_t since, stood; /* the first access behind which its order stood in the ring, 0: none; behind how many it did */
static void writes(void)
{
    if (watch.accesses == turn || (stays && watch.accesses > turn))
        memcpy(ring_ + RingPage + Fields, wish, IpLinkHead - IpHmacBytes + body);
    if (memcmp(ring_ + RingPage + Fields, wish, IpLinkHead - IpHmacBytes + body)) return;
    if (!stood++) since = watch.accesses;
}

/* ---- the hypervisor ---- */
typedef enum { Key, Log, Answer, Piece, Froms } From;
static const char *const names[Froms] = {"the key", "the log", "an answer", "the last piece of an answer"};
static IpLinkPort port;
static uint8_t kept[IpLinkAnswerMost];
static char line[64];
/** One packet with `body` bytes behind its head. @param device NULL: nobody writes, and nobody watches. */
static void sends(From from, void (*device)(void))
{
    static const IpClock clock = {.hz = IP_CLOCK_UNITS_PER_SECOND};
    const char *left;
    memset(&port, 0, sizeof port);
    memset(ring_, 0, RingBytes);
    port.cable = cable;
    memcpy(port.link.key, key, sizeof key);
    port.link.peer = pc;
    port.link.piece = from == Piece ? 64 : IpLinkPiece;
    port.link.last = 2;
    port.link.ready = from != Key;
    ip_link_answer(&port.link, from == Piece ? 64 + body : body);
    port.link.next = from == Piece;
    got_bytes = since = stood = 0;
    if (device) ring_watch(device);
    if (from == Key) CHECK(!ip_link_port_key(&port, &clock, &left));
    else if (from == Log) CHECK(ip_link_port_log(&port, line, sizeof line, body, 1) == 1);
    else CHECK(ip_link_port_answer(&port, kept, 1) == 1);
}

/** What the hypervisor makes of a packet, when 2 was the counter of its last order. */
static IpLinkTook taken(const uint8_t *text, uint32_t bytes, IpLink *l)
{
    IpSerialOrder order;
    const char *why;
    memset(l, 0, sizeof *l);
    memcpy(l->key, key, sizeof key);
    l->ready = 1;
    l->last = 2;
    return ip_link_take(l, text, bytes, &pc, &order, &why);
}

static uint8_t still[IpUdpFrame];
static uint32_t still_bytes;
/** @return what is wrong with the frame that went out, NULL: nothing. */
static const char *wrong(void)
{
    static IpLink l;
    uint8_t packet[IpLinkOrderMost];
    if (got_bytes != still_bytes) return "another length";
    memcpy(packet, got + IpUdpText, IpHmacBytes);
    memcpy(packet + IpHmacBytes, wish, sizeof wish);
    if (taken(packet, IpLinkHead + body, &l) != IpLinkDrop || l.forged != 1) return "the hypervisor has signed an order to itself";
    if (memcmp(got, still, Fields)) return "the HMAC or a header is not that of the packet that was meant";
    for (uint32_t i = RingPage; i < RingBytes; ++i) if (watch.read[i]) return "the send ring was read";
    for (uint32_t i = RingPage; i < RingBytes; ++i)
        if (watch.wrote[i] != (i < RingPage + got_bytes ? 1u : 0u)) return "the frame was not written into the ring exactly once";
    if (since != turn || (stays && stood != watch.accesses - turn + 1)) return "the device did not write its order there";
    /* `packet` does not know where the device writes. That an order has this form was shown with the HMAC of the PC. */
    if (stays && memcmp(got + IpUdpText, packet, IpLinkHead + body)) return "the device's order is not in the frame that went out";
    return 0;
}

int main(void)
{
    static const uint8_t kind[4] = {IpSerialState, IpSerialRegisters, IpSerialWatch, IpSerialMemory}; /* with 0 to 3 words */
    static IpLink l;
    ring_new(0);
    for (unsigned i = 0; i < sizeof key; ++i) key[i] = (uint8_t)(0x91 + 7 * i);
    for (unsigned i = 0; i < sizeof line; ++i) line[i] = (char)(1 + i % 3); /* the log has every character but 0 */

    for (unsigned from = 0; from < Froms; ++from)
        for (uint32_t words = from == Key ? 3 : 0; words < 4; ++words) {
            uint8_t packet[IpLinkOrderMost];
            body = 8 + 8 * words;
            memset(wish, 0, sizeof wish);
            wish[0] = IpLinkToHv;
            wish[1] = IpLinkOrder;
            wish[4] = 1;
            wish[6] = IpLinkVersion;
            wish[8] = 100; /* the counter */
            wish[16] = kind[words];
            if (words) wish[25] = 0x10;
            memcpy(packet + IpHmacBytes, wish, sizeof wish);
            sign(packet, IpLinkHead + body);
            CHECK(taken(packet, IpLinkHead + body, &l) == IpLinkDo); /* with the key it would be an order */
            memcpy(kept + 64, wish + 16, body);                      /* and the guest has written its body */
            memset(kept, 0, 64);                                     /* an answer as ip_answer_open() begins it, then zeros */
            kept[0] = kind[words];
            ip_serial_put(kept + 2, (from == Piece ? 64 + body : body) - 4, 2);

            sends((From)from, 0);
            CHECK(got_bytes);
            if (!got_bytes) return 1; /* no frame to compare with, and a watched wait for the PC would take minutes */
            memcpy(still, got, sizeof still);
            still_bytes = got_bytes;
            const uint8_t *text;
            uint32_t count;
            IpUdpPeer who;
            CHECK(!ip_udp_take(&back, still, still_bytes, &text, &count, &who) && count == IpLinkHead + body);

            /* What the hypervisor sends is nothing that it takes. Its direction alone is enough for that, also with the
             * kind of an order, a new counter and a good HMAC. */
            memcpy(packet, still + IpUdpText, IpLinkHead + body);
            CHECK(taken(packet, IpLinkHead + body, &l) == IpLinkDrop && l.shape == 1);
            packet[33] = IpLinkOrder;
            packet[40] = 100;
            sign(packet, IpLinkHead + body);
            CHECK(taken(packet, IpLinkHead + body, &l) == IpLinkDrop && l.shape == 1);
            /* Direction and kind are under the HMAC. Signed with both of an order it would still not be carried out. */
            memcpy(packet, still + IpUdpText, IpLinkHead + body);
            packet[32] = IpLinkToHv;
            packet[33] = IpLinkOrder;
            CHECK(taken(packet, IpLinkHead + body, &l) == IpLinkDrop && l.shape + l.forged == 1);
            packet[40] = 100;
            sign(packet, IpLinkHead + body);
            CHECK(taken(packet, IpLinkHead + body, &l) == (from == Piece ? IpLinkDrop : IpLinkRefuse));

            const char *why = 0;
            for (stays = 0; stays < 2 && !why; ++stays) {
                uint32_t accesses = 1;
                for (turn = 1; turn <= accesses && !why; ++turn) {
                    sends((From)from, writes);
                    accesses = watch.accesses;
                    why = wrong();
                }
                if (!why && turn <= watch.accesses) why = "the device did not have its turn behind each access";
            }
            if (why) printf("%s, %u bytes, changed behind access %u: %s\n", names[from], body, turn - 1, why);
            CHECK(!why);
        }

    /* The longest frame arrives whole. */
    const uint8_t *text;
    uint32_t count;
    IpUdpPeer who;
    body = IpLinkPiece;
    for (unsigned i = 0; i < sizeof kept; ++i) kept[i] = (uint8_t)(7 * i + i / 256);
    sends(Answer, 0);
    CHECK(got_bytes == IpUdpFrame && !ip_udp_take(&back, got, got_bytes, &text, &count, &who));
    CHECK(!memcmp(got + IpUdpText + IpLinkHead, kept, IpLinkPiece) && !port.repeats);

    if (failed) return 1;
    puts("ip_link_out: ok");
    return 0;
}
