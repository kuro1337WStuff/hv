/** @file Host test of the looks of firmware/ip_serial.h with HV_IP_PACKETS: what a PC at the other end of the cable
 * gets, and what it cannot do. The PC is that of the fixtures (ip_fixture_packets.h), the port the one whose cable is
 * the guest (ip_net_guest.h), the rest of the machine ip_serial_board.h.
 *
 * From the repository root: cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_packets_test.c && ip_packets_test.exe */
#include <stdint.h>
#define HV_NPT_HOST_TYPES 1
#define HV_IP_PACKETS 2
static uint64_t waited(void); /* a processor that waits reads the clock, and it moves */
#define IP_CLOCK_TSC() waited()
#include "../../firmware/ip_fixture_packets.h"
static void frame_taken(IpNet *n); /* somebody else can fill its place at once */
#define ip_net_taken(n) frame_taken(n)
#include "ip_serial_board.h"
#undef ip_net_taken

static IpNetRings rings;
static SfpPc pc;
static SfHeard heard;
static uint64_t packet[IpNetWords], frame[IpNetWords]; /* the PC's last order; what came last */
static uint32_t packet_bytes;
static unsigned pieces, texts, wrong, texts_before;    /* packets that came; of `texts` those before the whole answer */
static int deaf;                                       /* the PC takes nothing from the cable */
static uint64_t given_at;                              /* processor 0 gives the port back then; 0: never */
static unsigned flood;                                 /* frames of somebody else that are still to come */

static uint64_t waited(void)
{
    ticks += 100;
    if (given_at && (int64_t)(ticks - given_at) >= 0) board.packets_lock = 0, given_at = 0;
    return ticks;
}
static void frame_taken(IpNet *n)
{
    static IpNetPlace strange; /* of zeros: it is not for this address */
    ip_net_taken(n);
    if (flood && ip_net_arrive(n, &strange, 60)) --flood;
}
static uint32_t port_waits(void) { return board.packets.net.come - board.packets.net.read; }
/** The packet arrives, a new one or once more. */
static void again(void)
{
    memset(&heard, 0, sizeof heard);
    sfp_asks(&pc, (const uint8_t *)packet);
    const uint32_t bytes = ip_udp_send(&pc.cable, &pc.to, (uint8_t *)packet, packet_bytes);
    for (uint32_t i = 0; 8 * i < bytes; i += 2) (void)ip_net_call(&board.packets.net, IpFrameWrite, i, packet[i], packet[i + 1]);
    (void)ip_net_call(&board.packets.net, IpFrameSend, bytes, 0, 0);
}
static void send(unsigned kind, uint64_t a, uint64_t b, uint64_t c)
{
    const uint64_t word[3] = {a, b, c};
    packet_bytes = sfp_order(&pc, (uint8_t *)packet, kind, word, (uint32_t)ip_serial_words(kind));
    again();
}
static uint32_t takes(void)
{
    const uint32_t bytes = (uint32_t)ip_net_call(&board.packets.net, IpFrameBytes, 0, 0, 0);
    for (uint32_t i = 0; 8 * i < bytes; ++i) frame[i] = ip_net_call(&board.packets.net, IpFrameWord, i, 0, 0);
    if (bytes) (void)ip_net_call(&board.packets.net, IpFrameTaken, 0, 0, 0);
    return bytes;
}
/** The PC takes what has come. */
static void hears(void)
{
    for (uint32_t bytes; !deaf && (bytes = takes()) != 0;) {
        const SfpTook took = sfp_take(&pc, (const uint8_t *)frame, bytes, &heard);
        wrong += took == SfpWrong;
        texts += took == SfpText;
        pieces += took == SfpPiece || took == SfpWhole;
        if (took == SfpWhole) texts_before = texts;
    }
}
/** The guest runs, the processor exits, and the PC takes what has come. */
static void step(void)
{
    ticks += Step;
    leaves();
    hears();
}
static int answered(void)
{
    for (unsigned n = 0; n < 100000 && !heard.whole; ++n) step();
    return sf_body(&heard) >= 0;
}
static void steps(unsigned n) { while (n--) step(); }
/** @return how many of so many exits have looked. */
static uint64_t looks_in(unsigned n)
{
    const uint64_t before = board.heard.looks;
    steps(n);
    return board.heard.looks - before;
}
static void say(uint32_t characters)
{
    while (characters--) { ip_log.ring[ip_log.written % IpLogRing] = 'x'; ++ip_log.written; }
}
/** The PC has the key, and with `hello` a session. */
static int fresh(uint64_t closing, int hello)
{
    IpLinkPort *p = &board.packets;
    board_new(closing);
    memset(&rings, 0, sizeof rings);
    memset(&pc, 0, sizeof pc);
    pieces = texts = wrong = texts_before = flood = 0;
    given_at = 0;
    deaf = 0;
    (void)ip_net_start(&p->net, &rings);
    ip_udp_copy(p->cable.mac, p->net.mac, 6);
    p->cable.ip[0] = p->cable.pc[0] = 10;
    p->cable.ip[3] = 1;
    p->cable.pc[3] = 2;
    p->cable.port = 51000;
    p->link.peer.mac[0] = 2;
    p->link.peer.port = 50000;
    p->link.piece = IpLinkPiece;
    for (unsigned i = 0; i < IpHmacKey; ++i) p->link.key[i] = (uint8_t)(0x35 + 29 * i);
    const char *left;
    CHECK(!ip_link_port_key(p, &board.clock, &left) && sfp_key(&pc, (uint8_t *)frame, takes()));
    if (hello) {
        send(IpSerialHello, 0, 0, 0);
        CHECK(answered() && board.line.session.on);
    }
    return 0;
}

static int check_session(void)
{
    if (fresh(0, 0)) return 1;
    send(IpSerialProcessors, 0, 0, 0);
    CHECK(answered() && sf_refused(&heard, IpSerialProcessors, "ORDER ALONE") && !board.line.session.open);
    send(IpSerialState, 0, 0, 0);
    CHECK(answered() && sf_body(&heard) == SfStateBytes && !sf_word(&heard, 0) && !board.line.session.open);
    send(IpSerialHello, 0, 0, 0);
    CHECK(answered() && sf_word(&heard, 0) == IpSerialVersion && board.line.session.on && board.knocks == 1);
    CHECK(!sf_word(&heard, 1)); /* no window: by that the PC knows whose counts State has */
    /* An order for each look. */
    send(IpSerialState, 0, 0, 0);
    send(IpSerialProcessors, 0, 0, 0);
    step();
    CHECK(port_waits() == 1 && !heard.whole && wrong == 1); /* the PC does not wait for the first answer any more */
    step();
    CHECK(!port_waits() && heard.whole && wrong == 1);
    /* The exits that the PC's own calls make are none that listening has made. */
    one.vmcb[0x070] = 0x81;
    send(IpSerialState, 0, 0, 0);
    steps(100);
    CHECK(port_waits() == 1 && !heard.whole);
    one.vmcb[0x070] = 0x60;
    CHECK(answered());
    packet_bytes = sfp_order(&pc, (uint8_t *)packet, 99, 0, 0);
    again();
    CHECK(answered() && sf_refused(&heard, 99, "ORDER UNKNOWN") && board.line.session.damaged == 1);
    return 0;
}
/** The longest stretches of each processor are told once, also if the PC has to ask twice for the answer. */
static int check_stretches(void)
{
    if (fresh(0, 1)) return 1;
    one.exits = 40;
    other.exits = 9;
    ip_outside_note(&one.outside.out, 5000, 0x60);
    ip_outside_note(&one.outside.held, 300, 0x64);
    ip_outside_note(&other.outside.out, UINT64_C(1400000000), 0x400);
    send(IpSerialProcessors, 0, 0, 0);
    CHECK(answered() && sf_body(&heard) == 2 * 7 * 8);
    CHECK(sf_word(&heard, 1) == IpSmpGuest && sf_word(&heard, 2) > 40 && sf_word(&heard, 9) == 9);
    CHECK(sf_word(&heard, 3) == 5000 && sf_word(&heard, 4) == 0x60 && sf_word(&heard, 5) == 300 && sf_word(&heard, 6) == 0x64);
    CHECK(sf_word(&heard, 10) == 1400000000 && sf_word(&heard, 11) == 0x400 && !sf_word(&heard, 12) && !sf_word(&heard, 13));
    /* The answer was lost. What has come since then waits for the next question. */
    ip_outside_note(&other.outside.out, 7, 0x61);
    again();
    CHECK(answered() && sf_word(&heard, 3) == 5000 && sf_word(&heard, 10) == 1400000000);
    send(IpSerialProcessors, 0, 0, 0);
    CHECK(answered() && !sf_word(&heard, 3) && !sf_word(&heard, 5) && sf_word(&heard, 10) == 7 && sf_word(&heard, 11) == 0x61);
    return 0;
}
/** New orders keep a session alive. The same one again gets its answer again and does not: anybody on the cable can
 * send it. */
static int check_quiet(void)
{
    if (fresh(0, 1)) return 1;
    for (unsigned n = 0; n < 8; ++n) {
        ticks += IP_SERIAL_QUIET / 4;
        send(IpSerialState, 0, 0, 0);
        CHECK(answered() && board.line.session.open);
    }
    const uint64_t orders = board.line.session.orders;
    for (unsigned n = 0; n < 3; ++n) {
        ticks += IP_SERIAL_QUIET / 4 - 100 * Step;
        again();
        CHECK(answered() && board.line.session.open && board.line.session.orders == orders);
    }
    ticks += IP_SERIAL_QUIET / 4 + 400 * Step;
    again();
    step();
    CHECK(!board.line.session.open && !wrong);
    return 0;
}
static int check_text(void)
{
    if (fresh(0, 1)) return 1;
    /* Another processor writes its line: the answer goes out, and the text waits. */
    say(20);
    board.log_lock = 2;
    const uint64_t busy = board.heard.busy;
    send(IpSerialState, 0, 0, 0);
    CHECK(answered() && !texts && board.heard.busy > busy && board.log_lock == 2);
    board.log_lock = 0;
    step();
    CHECK(texts == 1 && pc.text == 20 && !board.log_lock);
    /* An answer goes before the text, and of that so much for each look. */
    say(IpLogRing);
    send(IpSerialPhysical, 0x1000, 0x1000, 0);
    pieces = texts = 0;
    step();
    CHECK(heard.whole && sf_body(&heard) == 0x1000 && pieces == 3 && !texts_before && texts == IpPacketsLook);
    steps(20);
    CHECK(pc.text == ip_log.written && !pc.gaps && !wrong);
    /* What was overwritten before a look came is a gap, and the rest comes. */
    say(IpLogRing + 5);
    steps(20);
    CHECK(pc.text == ip_log.written && pc.gaps == 1);
    return 0;
}
/** In a session in which nothing moves one exit in 1 ms looks. An order is taken at the first that may, text goes out
 * at the next exit, and behind any frame every exit looks for a while. */
static int check_silent(void)
{
    enum { Many = 100 };
    static IpNetPlace strange; /* of zeros: it is not for this address */
    if (fresh(0, 1)) return 1;
    steps(Silent / Step);
    const uint64_t looks = looks_in(Many * Look / Step);
    CHECK(looks >= Many - 1 && looks <= Many + 1);
    for (unsigned late = 0; late <= Look / Step; ++late) {
        steps(Silent / Step + late);
        send(IpSerialState, 0, 0, 0);
        for (int due = 0; !due;) {
            due = ticks + Step - looked >= Look;
            step();
            CHECK(!port_waits() == due && heard.whole == due);
        }
        /* The next order comes a while behind the answer, and finds a look at the next exit. */
        CHECK(looks_in(Reply / Step) == Reply / Step);
        send(IpSerialState, 0, 0, 0);
        step();
        CHECK(heard.whole);
        steps(Silent / Step + late);
        texts = 0;
        say(20);
        step();
        CHECK(texts == 1);
        steps(Silent / Step + late);
        CHECK(ip_net_arrive(&board.packets.net, &strange, 60));
        while (port_waits()) step();
        CHECK(looks_in(Reply / Step) == Reply / Step);
    }
    /* Somebody else writes the log: the text goes out at the first exit behind that. */
    steps(Silent / Step);
    texts = 0;
    board.log_lock = 2;
    say(20);
    CHECK(looks_in(Silent / Step) == Silent / Step && !texts);
    board.log_lock = 0;
    step();
    CHECK(texts == 1 && !wrong);
    /* The chip has no place for an answer, and no text waits: it goes out at the first exit behind that. */
    deaf = 1;
    for (unsigned n = 0; n < IpNetPlaces; ++n) { say(100); step(); }
    send(IpSerialState, 0, 0, 0);
    CHECK(looks_in(Silent / Step) == Silent / Step && !port_waits() && !heard.whole);
    deaf = 0;
    hears();
    step();
    CHECK(heard.whole && !wrong);
    return 0;
}
/** What a look without the port does to the next one, and where the 20 ms begin. */
static int check_begins(void)
{
    /* Without a session a look that finds the port taken puts the next one off as any other does. */
    if (fresh(0, 0)) return 1;
    board.packets_lock = 2;
    CHECK(looks_in(100 * Look / Step) <= 101);
    /* The 20 ms begin behind the work of a look: this order lasts 15 ms, the machine runs for 15 ms, and the exits behind
     * that still look. */
    if (fresh(Reply, 1)) return 1;
    send(IpSerialRegisters, 1, 0, 0);
    CHECK(answered());
    while (ip_serial_rests(&board.line, ticks + Step)) step();
    CHECK(looks_in(4 * Look / Step) == 4 * Look / Step);
    return 0;
}
/** The end of a session waits for the answer to Bye, however long the chip has no place for it. */
static int check_bye(void)
{
    if (fresh(0, 1)) return 1;
    deaf = 1;
    for (unsigned n = 0; n < IpNetPlaces; ++n) { say(100); step(); }
    send(IpSerialBye, 0, 0, 0);
    steps(100);
    CHECK(!port_waits() && board.line.session.open);
    deaf = 0;
    CHECK(answered() && !board.line.session.open && lines == 2);
    return 0;
}
/** Behind Bye with IpSerialSilence nobody looks. The PC says one Hello again and again until the chip has no place left,
 * and the first exit that comes anyway, however late, takes it and begins the session. */
static int check_silence(void)
{
    static const uint8_t comes[] = {0x7b, 0x7c, 0x81}; /* a port, an MSR, VMMCALL */
    for (unsigned i = 0; i < sizeof comes; ++i) {
        if (fresh(0, 1)) return 1;
        send(IpSerialBye, IpSerialSilence, 0, 0);
        CHECK(answered() && !board.line.session.open && !board.hears);
        const uint64_t knocks = board.knocks;
        send(IpSerialHello, 0, 0, 0);
        for (unsigned n = 0; n < 4 * IpNetPlaces; ++n) again();
        CHECK(port_waits() > 1 && port_waits() <= IpNetPlaces && !board.line.session.open);
        ticks += UINT64_C(300) * Hz;
        one.vmcb[0x070] = comes[i];
        step();
        one.vmcb[0x070] = 0x60;
        CHECK(heard.whole && sf_word(&heard, 0) == IpSerialVersion);
        CHECK(board.line.session.on && board.hears && board.knocks == knocks + 1);
    }
    return 0;
}
/** Another processor stops the machine and keeps the port. */
static int check_stop(void)
{
    if (fresh(0, 1)) return 1;
    board.packets_lock = 2;
    say(20);
    send(IpSerialState, 0, 0, 0);
    steps(100);
    CHECK(port_waits() == 1 && !heard.whole && !texts && board.packets_lock == 2);
    board.packets_lock = 0;
    CHECK(answered() && !board.packets_lock);
    return 0;
}
/** The last text at a stop: who has the port then, and how long that is waited for. */
static int check_last(void)
{
    static IpCpu two;
    two.index = 1;
    /* Nobody has it, and it stays with the processor that stops the machine. Each further line goes the same way. */
    if (fresh(0, 1)) return 1;
    for (unsigned n = 1; n <= 2; ++n) {
        say(20);
        ip_packets_last(&two);
        hears();
        CHECK(pc.text == 20 * n && !pc.gaps && board.packets_lock == 2 && !board.log_lock);
    }
    /* Processor 0 is in the middle of a look, and comes to its end. */
    if (fresh(0, 1)) return 1;
    say(20);
    board.packets_lock = 1;
    given_at = ticks + IP_CLOCK_UNITS_PER_SECOND / 2;
    ip_packets_last(&two);
    hears();
    CHECK(!given_at && pc.text == 20 && board.packets_lock == 2);
    /* A fault has ended its own look: nobody else would give the port back. */
    if (fresh(0, 1)) return 1;
    say(20);
    board.packets_lock = 1;
    uint64_t from = ticks;
    ip_packets_last(&one);
    hears();
    CHECK(pc.text == 20 && ticks - from < IP_CLOCK_UNITS_PER_SECOND / 100);
    /* It is never given back: the machine still stops, and two processors do not write one ring. */
    if (fresh(0, 1)) return 1;
    say(20);
    board.packets_lock = 1;
    from = ticks;
    const uint32_t sent = board.packets.net.sent;
    ip_packets_last(&two);
    CHECK(ticks - from >= IP_CLOCK_UNITS_PER_SECOND && ticks - from < 2 * IP_CLOCK_UNITS_PER_SECOND);
    CHECK(board.packets.net.sent == sent && board.packets_lock == 1);
    /* Somebody else keeps the log: a text that may mix says more than none. */
    if (fresh(0, 1)) return 1;
    say(20);
    board.log_lock = 1;
    ip_packets_last(&two);
    hears();
    CHECK(pc.text == 20 && board.log_lock == 1);
    return 0;
}
/** What is not carried out does not use the look up: the order behind it is answered in the same one. */
static int check_crowd(void)
{
    if (fresh(0, 1)) return 1;
    for (unsigned forged = 0; forged < 2; ++forged) {
        send(IpSerialState, 0, 0, 0);
        CHECK(answered());
        ((uint8_t *)packet)[IpUdpText] ^= (uint8_t)forged; /* else the last order once more: its answer is kept */
        for (unsigned i = 0; i < IpNetPlaces - 1; ++i) again();
        send(IpSerialState, 0, 0, 0);
        step();
        CHECK(!port_waits() && heard.whole && sf_body(&heard) == SfStateBytes);
        CHECK(board.packets.link.forged == forged * (IpNetPlaces - 1) && !board.packets.link.old);
    }
    /* Somebody sends faster than a look takes: it ends all the same. */
    flood = 1000;
    static IpNetPlace first;
    CHECK(ip_net_arrive(&board.packets.net, &first, 60));
    step();
    CHECK(flood == 1000 - IpPacketsIn && port_waits() == 1);
    return 0;
}
/** An INIT for processor 0 comes while an order waits for the map: nobody gets an answer, also none from before. */
static int check_given_up(void)
{
    if (fresh(0, 1)) return 1;
    map_fails = 1;
    send(IpSerialRegisters, 1, 0, 0);
    steps(100);
    CHECK(!port_waits() && !heard.whole);
    again();
    steps(100);
    CHECK(!port_waits() && !heard.whole);
    return 0;
}
static int check_counts(void)
{
    if (fresh(0, 1)) return 1;
    const uint64_t word[4] = {0};
    packet_bytes = sfp_order(&pc, (uint8_t *)packet, IpSerialArm, word, 4); /* longer than any order */
    again();
    steps(5);
    for (unsigned n = 0; n < 2; ++n) {
        packet_bytes = sfp_order(&pc, (uint8_t *)packet, IpSerialArm, word, 3);
        ((uint8_t *)packet)[IpUdpText + IpLinkHead + 8 + n] ^= 1;
        again();
        steps(5);
    }
    send(IpSerialState, 0, 0, 0);
    CHECK(answered());
    static uint64_t before[IpNetWords];
    const uint32_t bytes = packet_bytes;
    memcpy(before, packet, sizeof before);
    send(IpSerialState, 0, 0, 0);
    CHECK(answered());
    memcpy(packet, before, sizeof before);
    packet_bytes = bytes;
    for (unsigned n = 0; n < 3; ++n) { again(); steps(5); CHECK(!heard.whole); }
    const uint64_t orders = board.line.session.orders;
    send(IpSerialState, 0, 0, 0);
    CHECK(answered() && sf_word(&heard, 6) == 1 && sf_word(&heard, 7) == 2 && sf_word(&heard, 8) == 3);
    CHECK(orders == 3 && !board.line.session.damaged && !stood);
    return 0;
}
/** Orders without a break, each kind that closes the gate alone and then all in turn: the machine runs for half of
 * the time, and an order that comes in the pause waits in the port. */
static int check_half(void)
{
    for (unsigned kind = 0; kind <= Closes; ++kind) {
        if (fresh(20000, 1)) return 1;
        const uint64_t begin = ticks, before = stood;
        for (unsigned n = 0; n < 60; ++n) {
            const unsigned k = kind < Closes ? kind : n % Closes;
            send(closes[k].kind, closes[k].word[0], closes[k].word[1], closes[k].word[2]);
            CHECK(answered());
        }
        CHECK(stood - before >= 60 * slow && 2 * (stood - before) <= ticks - begin + 2 * slow);
        CHECK(4 * (stood - before) > ticks - begin); /* and the pause is no longer than that */
        CHECK(!wrong && !board.packets.link.old && !board.line.session.damaged);
    }
    send(IpSerialProcessors, 0, 0, 0);
    say(20);
    CHECK(ip_serial_rests(&board.line, ticks + Step) && !texts);
    step();
    CHECK(texts == 1); /* text needs no pause: it closes nothing */
    while (ip_serial_rests(&board.line, ticks + Step)) {
        step();
        CHECK(port_waits() == 1);
    }
    step();
    CHECK(heard.whole);
    return 0;
}

int main(void)
{
    if (check_session() || check_stretches() || check_quiet() || check_text() || check_silent() || check_begins() || check_bye() ||
        check_silence() || check_stop() || check_last() || check_crowd() || check_given_up() || check_counts() || check_half())
        return 1;
    puts("ip_packets: one order for each look, and no packet from before or from somebody else does anything");
    return 0;
}
