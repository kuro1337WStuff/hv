/** @file Host test of the received frame in firmware/ip_link_port.h: a device changes it in the ring while it is judged.
 *
 * Each case has two frames of one length. The place holds the one, and the device puts the other there: all of it
 * behind access n, for every n, or each byte behind its first, second or third read. Then the same the other way round.
 * What comes out has to be what a frame that stands still gives, with the bytes that were read first, and each byte has
 * to be read once. An order that is carried out has to be one that the PC has signed, and its repeat has to be known as one.
 * And the other frame has to stand in the ring when the device should have put it there: without that a run shows nothing.
 *
 * From the repository root: cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_link_in_test.c && ip_link_in_test.exe */
#include <stdio.h>
#include "ip_link_ring.h"
#define IP_LINK_PORT_WINDOW() ((void)0)
#include "../../firmware/ip_link.h"

static int failed;
#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); failed = 1; } } while (0)

/* ---- the chip ---- */
typedef struct { uint32_t bytes, waits, sent; } IpNet;
static const uint8_t *ip_net_take(IpNet *n, uint32_t *bytes)
{
    if (!n->waits) return 0;
    *bytes = n->bytes;
    return ring_;
}
/** It fills the place again at once. */
static void ip_net_taken(IpNet *n)
{
    n->waits = 0;
    ring_open();
    memset(ring_, 0xee, RingPage);
    ring_shut();
}
static uint8_t *ip_net_room(IpNet *n) { (void)n; return ring_ + RingPage; }
static void ip_net_send(IpNet *n, uint32_t bytes) { n->sent = bytes; }
static int ip_net_idle(IpNet *n) { (void)n; return 1; }
static const char *ip_net_stop(IpNet *n) { (void)n; return 0; }
#include "../../firmware/ip_link_port.h"

static const IpUdpCable cable = {{2, 0, 0, 0, 0, 1}, {192, 168, 77, 1}, {192, 168, 77, 2}, 51000},
                        back = {{2, 0, 0, 0, 0, 2}, {192, 168, 77, 2}, {192, 168, 77, 1}, 50000};
static const IpUdpPeer hypervisor = {{2, 0, 0, 0, 0, 1}, 51000};
static IpLinkPort port, ready; /* `ready`: orders 1 and 2 were carried out, and there is an answer to 2 */

/* ---- what a frame leads to ---- */
typedef struct {
    IpLink link; /* without its working memory */
    IpSerialOrder order;
    const char *why;
    uint32_t took, sent, repeats;
    uint8_t out[IpUdpLeast];
} Outcome;
/** @param device NULL: the frame stands still, and nobody watches. */
static Outcome judge(const IpLink *before, const uint8_t *frame, uint32_t bytes, void (*device)(void))
{
    Outcome o;
    memset(&o, 0, sizeof o);
    memset(ring_, 0, RingBytes);
    memcpy(ring_, frame, bytes);
    port = ready;
    port.link = *before;
    port.net.bytes = bytes;
    port.net.waits = 1;
    if (device) ring_watch(device);
    o.took = ip_link_port_take(&port, &o.order, &o.why);
    if (device) ring_rest();
    memcpy(&o.link, &port.link, sizeof o.link);
    memset(&o.link.work, 0, sizeof o.link.work);
    o.sent = port.net.sent;
    o.repeats = port.repeats;
    memcpy(o.out, ring_ + RingPage, sizeof o.out);
    return o;
}
static int same(const Outcome *a, const Outcome *b)
{
    return !memcmp(&a->link, &b->link, sizeof a->link) && a->took == b->took && a->sent == b->sent && a->repeats == b->repeats &&
           a->why == b->why && a->order.kind == b->order.kind && a->order.number == b->order.number &&
           !memcmp(a->order.word, b->order.word, sizeof a->order.word) && !memcmp(a->out, b->out, sizeof a->out);
}

/* ---- the PC ---- */
enum { Bytes = IpUdpText + IpLinkOrderMost, Text = IpUdpText, Body = IpUdpText + IpLinkHead };
/** An order of the PC in a frame of Bytes, with zeros behind it. */
static void signs(uint8_t frame[Bytes], uint64_t kind, uint32_t words, uint64_t number, uint64_t word)
{
    static IpHmacWork work;
    const uint64_t body[4] = {kind, word, words > 1 ? 64 : 0, words > 2 ? 4096 : 0};
    const uint32_t bytes = IpLinkHead + 8 + 8 * words;
    uint8_t *text = frame + Text;
    memset(frame, 0, Bytes);
    text[32] = IpLinkToHv;
    text[33] = IpLinkOrder;
    text[36] = 1;
    text[38] = IpLinkVersion;
    memcpy(text + 40, &number, 8);
    memcpy(text + IpLinkHead, body, 8 + 8 * words);
    ip_hmac(&work, ready.link.key, text + IpHmacBytes, bytes - IpHmacBytes);
    memcpy(text, work.mac, IpHmacBytes);
    ip_udp_send(&back, &hypervisor, frame, bytes);
}
static uint8_t good[Bytes], less[Bytes]; /* both are order 3, with three words and with two */

/* ---- the device ---- */
static const uint8_t *later;
static uint32_t turn, since; /* `since`: the first access behind which all of `later` stood in the ring, 0: none */
static void looks(void) { if (!since && !memcmp(ring_, later, Bytes)) since = watch.accesses; }
static void swaps(void) { if (watch.accesses == turn) memcpy(ring_, later, Bytes); looks(); }
static void follows(void) { if (watch.at < Bytes && watch.read[watch.at] == turn) ring_[watch.at] = later[watch.at]; looks(); }

static uint32_t accesses, carried;
/** One run. @return what is wrong, NULL: nothing. */
static const char *run(const uint8_t *here, void (*device)(void))
{
    uint8_t seen[Bytes];
    since = 0;
    const Outcome o = judge(&ready.link, here, Bytes, device);
    accesses = watch.accesses;
    for (uint32_t i = 0; i < Bytes; ++i) if (watch.read[i] != 1) return "a byte of the frame was not read exactly once";
    for (uint32_t i = 0; i < Bytes; ++i) seen[i] = watch.read[i] ? watch.first[i] : here[i];
    if (o.took == IpLinkDo) {
        const uint64_t order[4] = {o.order.kind, o.order.word[0], o.order.word[1], o.order.word[2]};
        const uint8_t *is = !memcmp(order, good + Body, sizeof order) ? good : !memcmp(order, less + Body, sizeof order) ? less : 0;
        if (!is || o.link.last != 3) return "an order was carried out that the PC has not signed";
        IpLink answered = o.link;
        ip_link_answer(&answered, 4);
        if (judge(&answered, is, Bytes, 0).took != IpLinkAgain) return "the repeat of an order that was carried out is not known";
        ++carried;
    }
    const Outcome still = judge(&ready.link, seen, Bytes, 0);
    return same(&o, &still) ? 0 : "a byte counted that was not the one read first";
}
static void pair(const char *name, const uint8_t *here, const uint8_t *then)
{
    const char *wrong = 0;
    later = then;
    accesses = 1;
    for (turn = 1; turn <= accesses && !wrong; ++turn)
        if ((wrong = run(here, swaps)) == 0 && since != turn) wrong = "the device did not change the frame there";
    if (!wrong && turn <= watch.accesses) wrong = "the device did not have its turn behind each access";
    if (wrong) printf("%s, all of it changed behind access %u: %s\n", name, turn - 1, wrong);
    for (turn = 1; turn <= 3 && !wrong; ++turn) {
        wrong = run(here, follows);
        /* Never all of them behind the first read: no two frames here differ only in the byte that is read first. */
        if (!wrong && (turn > 1 ? since > 0 : since < 2)) wrong = "the device did not change each byte behind its only read";
        if (wrong) printf("%s, each byte changed behind read %u: %s\n", name, turn, wrong);
    }
    CHECK(!wrong);
}

int main(void)
{
    enum { Changes = 8 };
    static uint8_t change[Changes][Bytes], ask[Bytes], group[Bytes];
    static const char *const name[Changes] = {"another body", "another counter", "another HMAC", "the order before",
                                              "an old order", "a shorter order", "a sender that is a group", "a sender without a port"};
    static const uint8_t question[] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 2, 8, 6, 0, 1, 8, 0, 6, 4, 0, 1,
                                       2, 0, 0, 0, 0, 2, 192, 168, 77, 2, 0, 0, 0, 0, 0, 0, 192, 168, 77, 1};
    ring_new(0);
    ready.cable = cable;
    ready.link.piece = IpLinkPiece;
    ready.link.ready = 1;
    ready.link.last = 2;
    ready.link.bytes = ready.link.next = 4;
    for (unsigned i = 0; i < IpHmacKey; ++i) ready.link.key[i] = (uint8_t)(0x91 + 7 * i);
    signs(good, IpSerialMemory, 3, 3, 0x1000);
    signs(less, IpSerialWatch, 2, 3, 0x5000);
    signs(change[3], IpSerialMemory, 3, 2, 0x7000);
    memcpy(ready.link.mac, change[3] + Text, IpHmacBytes);
    signs(change[4], IpSerialMemory, 3, 1, 0x9000);
    for (unsigned i = 0; i < 3; ++i) memcpy(change[i], good, Bytes);
    change[0][Body + 9] ^= 0xf0;
    change[1][Text + 40] = 9;
    change[2][Text] ^= 1;
    for (unsigned i = 0; i < 3; ++i) ip_udp_send(&back, &hypervisor, change[i], IpLinkOrderMost); /* the checksum is right */
    memcpy(change[5], less, Bytes);
    memcpy(change[6], good, Bytes);
    change[6][6] |= 1;
    IpUdpCable portless = back;
    portless.port = 0;
    memcpy(change[7], good, Bytes);
    ip_udp_send(&portless, &hypervisor, change[7], IpLinkOrderMost);
    memcpy(ask, question, sizeof question);
    memcpy(group, ask, Bytes);
    group[6] |= 1;
    group[IpUdpEther + 8] |= 1;

    /* Frames that stand still: each does what its name says. */
    static const IpLinkTook took[Changes] = {IpLinkDrop, IpLinkDrop, IpLinkDrop, IpLinkAgain, IpLinkDrop, IpLinkDo, IpLinkDrop, IpLinkDrop};
    CHECK(judge(&ready.link, good, Bytes, 0).took == IpLinkDo);
    for (unsigned i = 0; i < Changes; ++i) CHECK(judge(&ready.link, change[i], Bytes, 0).took == (uint32_t)took[i]);
    CHECK(judge(&ready.link, ask, Bytes, 0).sent == IpUdpLeast && !judge(&ready.link, group, Bytes, 0).sent);

    /* And frames that change. */
    for (unsigned i = 0; i < Changes; ++i) {
        carried = 0;
        pair(name[i], good, change[i]);
        CHECK(carried); /* else the good order never counted, and the case would show nothing */
        pair(name[i], change[i], good);
    }
    pair("a question for the address", good, ask);
    pair("a question for the address", ask, good);
    pair("a question from a group", ask, group);
    pair("a question from a group", group, ask);

    /* Longer than an order: dropped and counted, up to the longest frame. Longer than that: nothing is written behind the copy. */
    static uint8_t longer[RingPage];
    for (uint32_t bytes = Bytes + 8; bytes <= IpUdpFrame; bytes += IpUdpFrame - Bytes - 8) {
        memset(longer, 0x55, sizeof longer); /* no zeros, which an unused part of the copy has */
        memcpy(longer, good, Bytes);
        CHECK(ip_udp_send(&back, &hypervisor, longer, bytes - Text) == bytes);
        const Outcome o = judge(&ready.link, longer, bytes, 0);
        CHECK(o.took == IpLinkDrop && o.link.shape == 1 && !o.link.forged && o.link.last == 2);
    }
    memset(longer, 0x55, sizeof longer);
    const Outcome most = judge(&ready.link, longer, sizeof longer, 0);
    CHECK(most.took == IpLinkDrop && !most.link.shape && !memcmp(&port.cable, &cable, sizeof cable));
    CHECK(!port.net.waits && !memcmp(port.link.key, ready.link.key, IpHmacKey));

    if (failed) return 1;
    puts("ip_link_in: ok");
    return 0;
}
