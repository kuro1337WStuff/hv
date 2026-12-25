/** @file Host test of firmware/ip_link_port.h: the exchange of the key with a chip that fetches frames late or
 * never, and a PC that is late, silent or somebody else; answers, text and the last text with a send ring that
 * is full. The chip reads a frame when it fetches it, so a key that is wiped too early does not arrive.
 *
 * From the repository root: cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_link_port_test.c && ip_link_port_test.exe */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static uint64_t tick(void);
static void window(void);
#define IP_CLOCK_TSC() tick()
#define IP_LINK_PORT_WINDOW() window()
#include "../../firmware/ip_clock.h" /* before the names of this file, which it has too */
#include "../../firmware/ip_link.h"

static int failed;
#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); failed = 1; } } while (0)

/* ---- the chip ---- */
enum { Places = 4, Queue = 8, Ms = 10000 }; /* a tick is a unit of ip_clock.h */
#define NEVER (UINT64_C(1) << 40)
typedef struct {
    uint8_t put[Places][IpUdpFrame], in[Queue][IpUdpFrame];
    uint32_t length[Places], got[Queue];
    uint64_t given[Places];
    uint32_t out, fetched, done; /* count up: the next to fill, to fetch, to be reported as fetched */
    uint32_t come, taken;
    int stopped;
} IpNet;
static uint64_t now, fetch_after, done_after, last_window, gap;
static const char *goes_on; /* what a chip says that does not stop */
static unsigned key_frames, most_keys, held_at_stop;
static unsigned holding(void);

static const uint8_t *ip_net_take(IpNet *n, uint32_t *bytes)
{
    if (n->stopped || n->taken == n->come) return 0;
    *bytes = n->got[n->taken % Queue];
    return n->in[n->taken % Queue];
}
static void ip_net_taken(IpNet *n) { memset(n->in[n->taken++ % Queue], 0xee, IpUdpFrame); }
static int ip_net_idle(IpNet *n) { return n->done == n->out; }
static uint8_t *ip_net_room(IpNet *n) { return n->out - n->done == Places - 1 ? 0 : n->put[n->out % Places]; }
static void ip_net_send(IpNet *n, uint32_t bytes)
{
    const unsigned keys = holding();
    if (keys > most_keys) most_keys = keys;
    n->length[n->out % Places] = bytes;
    n->given[n->out++ % Places] = now;
}
static const char *ip_net_stop(IpNet *n)
{
    held_at_stop = holding();
    n->stopped = 1;
    return goes_on;
}
#include "../../firmware/ip_link_port.h"

static IpLinkPort port;
/** Places of the send ring in which a part of the key stands. */
static unsigned holding(void)
{
    unsigned count = 0;
    for (unsigned i = 0; i < Places; ++i)
        for (unsigned at = 0; at + 8 <= IpUdpFrame; ++at)
            if (!memcmp(port.net.put[i] + at, port.link.key + 8, 8)) { ++count; break; }
    return count;
}

/* ---- the PC ---- */
typedef enum { Answers, Silent, Forges, OrdersToo } Pc;
static const IpUdpCable cable = {{2, 0, 0, 0, 0, 1}, {192, 168, 77, 1}, {192, 168, 77, 2}, 51000},
                        back = {{2, 0, 0, 0, 0, 2}, {192, 168, 77, 2}, {192, 168, 77, 1}, 50000};
static const IpUdpPeer hypervisor = {{2, 0, 0, 0, 0, 1}, 51000}, pc_at = {{2, 0, 0, 0, 0, 2}, 50000};
static Pc pc;
static unsigned late, arps, broken; /* `late`: frames with a key that go by before the PC listens */

static void arrive(const uint8_t *frame, uint32_t bytes)
{
    IpNet *n = &port.net;
    if (n->come - n->taken == Queue) return;
    memcpy(n->in[n->come % Queue], frame, bytes);
    n->got[n->come++ % Queue] = bytes;
}
static void pc_sends(unsigned kind, uint64_t number, uint64_t word, uint32_t words)
{
    static IpHmacWork work;
    uint8_t frame[IpUdpFrame] = {0}, *text = frame + IpUdpText, key[IpHmacKey];
    const uint32_t bytes = IpLinkHead + 8 * words;
    memcpy(key, port.link.key, sizeof key);
    if (pc == Forges) key[31] ^= 1;
    text[32] = IpLinkToHv;
    text[33] = (uint8_t)kind;
    text[36] = 1;
    text[38] = IpLinkVersion;
    memcpy(text + 40, &number, 8);
    if (words) memcpy(text + IpLinkHead, &word, 8);
    ip_hmac(&work, key, text + IpHmacBytes, bytes - IpHmacBytes);
    memcpy(text, work.mac, IpHmacBytes);
    arrive(frame, ip_udp_send(&back, &hypervisor, frame, bytes));
}
static uint8_t got[8192];   /* the answer, put together from its pieces */
static char said[4096];     /* the log */
static uint64_t heard;      /* its end */
static unsigned pieces;
static void pc_reads(const uint8_t *text, uint32_t count)
{
    static IpHmacWork work;
    uint64_t number;
    const uint32_t body = count - IpLinkHead, at = text[34] * port.link.piece;
    memcpy(&number, text + 40, 8);
    ip_hmac(&work, port.link.key, text + IpHmacBytes, count - IpHmacBytes);
    if (!ip_hmac_same(work.mac, text)) ++broken;
    else if (text[33] == IpLinkAnswer && at + body <= sizeof got) {
        memcpy(got + at, text + IpLinkHead, body);
        ++pieces;
    } else if (text[33] == IpLinkLog && number == heard && number + body <= sizeof said) { /* else a gap */
        memcpy(said + number, text + IpLinkHead, body);
        heard += body;
    } else ++broken;
}
static void pc_gets(const uint8_t *frame, uint32_t bytes)
{
    static IpHmacWork work;
    const uint8_t *text;
    uint32_t count;
    IpUdpPeer from;
    if (bytes >= IpUdpEther && ip_udp_get(frame + 12) == 0x0806) { ++arps; return; }
    if (ip_udp_take(&back, frame, bytes, &text, &count, &from) || count < IpLinkHead) { ++broken; return; }
    if (text[33] != IpLinkKey) { pc_reads(text, count); return; }
    if (count != IpLinkHead + IpHmacKey) { ++broken; return; }
    ip_hmac(&work, text + IpLinkHead, text + IpHmacBytes, count - IpHmacBytes);
    if (!ip_hmac_same(work.mac, text) || memcmp(text + IpLinkHead, port.link.key, IpHmacKey)) ++broken;
    if (++key_frames <= late || pc == Silent) return;
    pc_sends(IpLinkReady, 0, 0, 0);
    if (pc == OrdersToo) pc_sends(IpLinkOrder, 1, IpSerialState, 1);
}

/* ---- time ---- */
static uint64_t tick(void)
{
    IpNet *n = &port.net;
    now += Ms;
    if (n->stopped) return now;
    for (; n->fetched != n->out && now - n->given[n->fetched % Places] >= fetch_after; ++n->fetched)
        pc_gets(n->put[n->fetched % Places], n->length[n->fetched % Places]);
    while (n->done != n->fetched && now - n->given[n->done % Places] >= done_after) ++n->done;
    return now;
}
static void pass(unsigned ticks) { while (ticks--) (void)tick(); }
static void window(void)
{
    if (now - last_window > gap) gap = now - last_window;
    last_window = now;
}

static void fresh(Pc who, unsigned misses, uint64_t fetch, uint64_t done)
{
    memset(&port, 0, sizeof port);
    port.cable = cable;
    port.link.piece = IpLinkPiece;
    port.link.peer = pc_at;
    port.link.peer.port = 50000;
    for (unsigned i = 0; i < IpHmacKey; ++i) port.link.key[i] = (uint8_t)(0x91 + 7 * i);
    pc = who;
    late = misses;
    fetch_after = fetch;
    done_after = done;
    key_frames = most_keys = held_at_stop = arps = broken = pieces = 0;
    heard = 0;
    now = last_window = 0ull - 50 * Ms; /* it wraps */
    gap = 0;
}
static int is(const char *a, const char *b) { return a && !strcmp(a, b); }
static const char *run(void)
{
    static const IpClock clock = {.hz = IP_CLOCK_UNITS_PER_SECOND};
    const char *left = "nobody has written it", *why = ip_link_port_key(&port, &clock, &left);
    window(); /* the time behind the last one counts too, or a wait without any would pass */
    CHECK(!holding() && most_keys <= 1 && !broken); /* whatever has happened */
    CHECK(gap <= 3 * Ms);                           /* a window in each round */
    CHECK(!why == !port.net.stopped);
    CHECK(left == (why ? goes_on : 0)); /* the caller learns whether its memory is its own again */
    return why;
}

int main(void)
{
    IpSerialOrder order;
    const char *why = 0;

    fresh(Answers, 0, Ms, 2 * Ms);
    CHECK(!run() && key_frames == 1 && port.link.ready);
    /* A PC that is started late, up to the last try and not behind it. */
    fresh(Answers, 5, Ms, 2 * Ms);
    CHECK(!run() && key_frames == 6);
    fresh(Answers, IpLinkKeyTries - 1, Ms, 2 * Ms);
    CHECK(!run() && key_frames == IpLinkKeyTries);
    fresh(Answers, IpLinkKeyTries, Ms, 2 * Ms);
    CHECK(is(run(), "LINK NO PC") && key_frames == IpLinkKeyTries && !port.link.ready);

    /* The chip takes its time: the key has to stand there until it has fetched it, and no longer. */
    fresh(Answers, 0, 300 * Ms, 300 * Ms);
    CHECK(!run() && key_frames == 1);
    fresh(Answers, 0, 2500 * Ms, 2500 * Ms);
    CHECK(!run() && key_frames == 1);

    /* Ready is there before the chip says that it has fetched the frame, and an order right behind it. */
    fresh(OrdersToo, 0, Ms, 500 * Ms);
    CHECK(!run());
    CHECK(ip_link_port_take(&port, &order, &why) == IpLinkDo && order.kind == IpSerialState && port.link.last == 1);
    CHECK(ip_link_port_take(&port, &order, &why) == IpLinkNone && port.net.taken == port.net.come);

    /* Nobody, a wrong key, no cable, a chip that never says so. */
    fresh(Silent, 0, Ms, 2 * Ms);
    CHECK(is(run(), "LINK NO PC") && key_frames == IpLinkKeyTries && !held_at_stop);
    fresh(Forges, 0, Ms, 2 * Ms);
    CHECK(is(run(), "LINK NO PC") && port.link.forged == IpLinkKeyTries && !port.link.ready);
    fresh(Answers, 0, NEVER, NEVER);
    CHECK(is(run(), "LINK NO PC") && !key_frames && port.net.out == 1 && held_at_stop == 1);
    fresh(Answers, 0, Ms, NEVER);
    CHECK(is(run(), "LINK KEY HELD") && key_frames == 1 && held_at_stop == 1);
    /* And one that goes on although it was told to stop. */
    goes_on = "NET MASTER";
    fresh(Silent, 0, Ms, 2 * Ms);
    CHECK(is(run(), "LINK NO PC"));
    fresh(Answers, 0, Ms, NEVER);
    CHECK(is(run(), "LINK KEY HELD"));
    fresh(Answers, 0, Ms, 2 * Ms);
    CHECK(!run());
    goes_on = 0;

    /* The PC asks for our address first. */
    static const uint8_t ask[IpUdpLeast] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 2, 8, 6, 0, 1, 8, 0, 6, 4, 0, 1,
                                            2, 0, 0, 0, 0, 2, 192, 168, 77, 2, 0, 0, 0, 0, 0, 0, 192, 168, 77, 1};
    fresh(Answers, 1, Ms, 2 * Ms);
    arrive(ask, sizeof ask);
    CHECK(!run() && arps == 1 && key_frames == 2);
    /* No free place at first. */
    fresh(Answers, 0, 1500 * Ms, 1500 * Ms);
    for (unsigned i = 0; i < Places - 1; ++i) {
        uint8_t *place = ip_net_room(&port.net);
        CHECK(place != 0);
        if (place) memcpy(place, ask, sizeof ask);
        ip_net_send(&port.net, sizeof ask);
    }
    CHECK(!ip_net_room(&port.net) && !run() && arps == Places - 1 && key_frames == 1);

    /* An answer of more pieces than there are places: none is lost. Then once more, for a repeat. */
    static uint8_t kept[4100];
    for (unsigned i = 0; i < sizeof kept; ++i) kept[i] = (uint8_t)(7 * i + i / 256);
    fresh(Answers, 0, Ms, 2 * Ms);
    port.link.piece = 1000;
    CHECK(!run());
    pc_sends(IpLinkOrder, 1, IpSerialState, 1);
    CHECK(ip_link_port_take(&port, &order, &why) == IpLinkDo && !port.repeats && !ip_link_waits(&port.link));
    ip_link_answer(&port.link, sizeof kept);
    CHECK(ip_link_port_answer(&port, kept, 8) == Places - 1 && ip_link_waits(&port.link));
    CHECK(!ip_link_port_answer(&port, kept, 8) && port.link.next == Places - 1);
    pass(5);
    CHECK(ip_link_port_answer(&port, kept, 8) == 2 && !ip_link_waits(&port.link));
    pass(5);
    CHECK(pieces == 5 && !memcmp(got, kept, sizeof kept) && !broken);
    pc_sends(IpLinkOrder, 1, IpSerialState, 1);
    CHECK(ip_link_port_take(&port, &order, &why) == IpLinkAgain && port.repeats && ip_link_port_answer(&port, kept, 1) == 1);
    pc_sends(IpLinkOrder, 2, IpSerialState, 1);
    CHECK(ip_link_port_take(&port, &order, &why) == IpLinkDo && !port.repeats);

    /* The log. Without a free place it waits in its ring. */
    static char ring[4096];
    for (unsigned i = 0; i < sizeof ring; ++i) ring[i] = (char)('a' + i % 23);
    fresh(Answers, 0, Ms, 2 * Ms);
    port.link.piece = 1000;
    CHECK(!run());
    CHECK(ip_link_port_log(&port, ring, sizeof ring, 2500, 2) == 2 && ip_link_port_log(&port, ring, sizeof ring, 2500, 2) == 1);
    CHECK(!ip_link_port_log(&port, ring, sizeof ring, 2600, 2));
    pass(5);
    CHECK(ip_link_port_log(&port, ring, sizeof ring, 2600, 2) == 1);
    pass(5);
    CHECK(heard == 2600 && !memcmp(said, ring, 2600) && !broken);

    /* A stop: all of the ring has gone out when it returns. A chip that fetches nothing does not hold it up, and
     * without a PC that has the key nothing is sent. */
    static const IpClock hz = {.hz = IP_CLOCK_UNITS_PER_SECOND};
    fresh(Answers, 0, 20 * Ms, 30 * Ms);
    port.link.piece = 300;
    CHECK(!run());
    ip_link_port_drain(&port, ring, sizeof ring, sizeof ring, &hz, 5 * IP_CLOCK_UNITS_PER_SECOND);
    CHECK(heard == sizeof ring && !memcmp(said, ring, sizeof ring) && ip_net_idle(&port.net) && !broken);
    fresh(Answers, 0, Ms, 2 * Ms);
    CHECK(!run());
    fetch_after = done_after = NEVER;
    const uint64_t begin = now;
    ip_link_port_drain(&port, ring, sizeof ring, sizeof ring, &hz, IP_CLOCK_UNITS_PER_SECOND);
    CHECK(now - begin >= IP_CLOCK_UNITS_PER_SECOND && now - begin <= IP_CLOCK_UNITS_PER_SECOND + 10 * Ms);
    for (unsigned held = 0; held < 2; ++held) {
        fresh(held ? Answers : Silent, 0, Ms, held ? NEVER : 2 * Ms);
        CHECK(is(run(), held ? "LINK KEY HELD" : "LINK NO PC"));
        const uint32_t before = port.net.out;
        ip_link_port_drain(&port, ring, sizeof ring, sizeof ring, &hz, IP_CLOCK_UNITS_PER_SECOND);
        CHECK(port.net.out == before);
    }

    if (!failed) puts("ip_link_port: the key goes out once at a time, and stays in no frame; no piece and no text is lost");
    return failed;
}
