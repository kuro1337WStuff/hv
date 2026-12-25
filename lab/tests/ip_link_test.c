/** @file Host test of firmware/ip_link.h: packets made by another program, the counter of orders, damage in
 * every bit, pieces, the log's position, the key. Each packet ends where a page ends that nobody may read.
 *
 * From the repository root: cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_link_test.c && ip_link_test.exe
 *
 * With the argument "serve" it is the hypervisor's end for lab/tests/hvlink_test.py, over its standard input
 * and output. Both ways go records: a letter, the length in four bytes with the lowest first, the bytes.
 *
 *   in   K  key (32), bytes of a piece (4): the hypervisor starts
 *        F  a frame from the cable
 *        L  text for the log
 *        T  time has passed: what waits goes out
 *        A  the answer to D: 0 and the body, or 1 and the reason of a refusal
 *   out  D  an order is carried out: its kind and its words, eight bytes each. A has to follow
 *        F  a frame for the cable
 *        E  the end of what a record has caused: shape, forged, old (4 each), last (8), ready (1) */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <io.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../../firmware/ip_link.h"

static int failed;
#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); failed = 1; } } while (0)

static const IpUdpPeer pc = {{2, 0, 0, 0, 0, 2}, 50000}, other = {{2, 0, 0, 0, 0, 3}, 50001};
static uint8_t *page_end;
static IpLink link_, before;
static IpHmacWork pc_work;
static uint8_t out[IpUdpMost], answer[IpLinkAnswerMost];
static IpSerialOrder order;
static const char *why;

static uint32_t bytes_of(const char *hex, uint8_t *to)
{
    uint32_t count = 0;
    for (unsigned value; sscanf_s(hex + 2 * count, "%2x", &value) == 1; ++count) to[count] = (uint8_t)value;
    return count;
}
static void start(uint32_t piece)
{
    memset(&link_, 0, sizeof link_);
    for (unsigned i = 0; i < IpHmacKey; ++i) link_.key[i] = (uint8_t)(0x40 + i);
    link_.piece = piece;
}
static IpLinkTook take_from(const uint8_t *text, uint32_t bytes, const IpUdpPeer *from)
{
    return ip_link_take(&link_, memcpy(page_end - bytes, text, bytes), bytes, from, &order, &why);
}
static IpLinkTook take(const uint8_t *text, uint32_t bytes) { return take_from(text, bytes, &pc); }

/** A packet as the PC makes it. */
static uint32_t pc_packet(uint8_t *text, unsigned kind, uint64_t number, const uint64_t *word, uint32_t words)
{
    memset(text, 0, IpLinkHead);
    text[32] = IpLinkToHv;
    text[33] = (uint8_t)kind;
    text[36] = 1;
    text[38] = IpLinkVersion;
    memcpy(text + 40, &number, 8);
    if (words) memcpy(text + IpLinkHead, word, 8 * words);
    ip_hmac(&pc_work, link_.key, text + 32, IpLinkHead - 32 + 8 * words);
    memcpy(text, pc_work.mac, 32);
    return IpLinkHead + 8 * words;
}
/** Make the HMAC right again behind a change. */
static void sign(uint8_t *text, uint32_t bytes)
{
    ip_hmac(&pc_work, link_.key, text + 32, bytes - 32);
    memcpy(text, pc_work.mac, 32);
}
static void begin(uint32_t piece)
{
    uint8_t text[IpLinkOrderMost];
    start(piece);
    CHECK(take(text, pc_packet(text, IpLinkReady, 0, 0, 0)) == IpLinkHasKey);
}
static IpLinkTook state_order(uint64_t number)
{
    uint8_t text[IpLinkOrderMost];
    const uint64_t word = IpSerialState;
    return take(text, pc_packet(text, IpLinkOrder, number, &word, 1));
}
/** Nothing has changed but the counts and the working memory, which holds no secret behind a call. */
static int unchanged(void)
{
    IpLink now = link_;
    now.work = before.work;
    now.shape = before.shape;
    now.forged = before.forged;
    now.old = before.old;
    return !memcmp(&now, &before, sizeof now);
}

/** Made by Python's hmac and struct. */
static void test_known(void)
{
    static const char key[] = "d060b940f5582adaaf64deb574090383cec74c768ecdac8ad9ea682aa6129c60" "02010000010001000000000000000000"
                              "404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f";
    static const char ready[] = "b5f904fa6bcd15feb358832e996ba56443ce5e10f1eb551e51029023b6536399" "01020000010001000000000000000000";
    static const char memory[] = "1ae78a64ad21d1059b4b881248f4f79fd89c50383522f292aeb42e7f17fb56a8" "01030000010001008877665544332211"
                                 "070000000000000000b01a000000000080103412f67f00004000000000000000";
    static const char bye[] = "6e329ae2a2fb031bcea52a919d6c7a4466da6840549f5ef85beb4a41eae2784b" "02040000010001008877665544332211"
                              "82000000";
    static const char log[] = "d9d61bd880d584c2875b41232db228f0215d1422d1cdce059ad079b0a7cbe00b" "02050000010001000500000001000000"
                              "48563a49503a580d0a";
    static char ring[16384];
    uint8_t known[256];
    start(IpLinkPiece);
    CHECK(bytes_of(key, known) == 80 && ip_link_key(&link_, out) == 80 && !memcmp(out, known, 80));
    CHECK(take(known, bytes_of(ready, known)) == IpLinkHasKey);
    CHECK(take(known, bytes_of(memory, known)) == IpLinkDo && link_.last == 0x1122334455667788);
    CHECK(order.kind == IpSerialMemory && !order.number && order.word[0] == 0x1ab000 && order.word[1] == 0x7ff612341080 && order.word[2] == 64);
    memcpy(answer, "\x82\0\0\0", 4);
    ip_link_answer(&link_, 4);
    CHECK(bytes_of(bye, known) == 52 && ip_link_piece(&link_, answer, out) == 52 && !memcmp(out, known, 52));
    CHECK(!ip_link_piece(&link_, answer, out));
    link_.written = link_.log = 0x100000005;
    memcpy(ring + 5, "HV:IP:X\r\n", 9);
    CHECK(bytes_of(log, known) == 57 && ip_link_log(&link_, ring, sizeof ring, 14, out) == 57 && !memcmp(out, known, 57));
}

static void test_counter(void)
{
    uint8_t first[IpLinkOrderMost], second[IpLinkOrderMost];
    const uint64_t state = IpSerialState, processors = IpSerialProcessors;
    begin(IpLinkPiece);
    CHECK(state_order(0) == IpLinkDrop && link_.old == 1); /* 0 is no counter */
    const uint32_t bytes = pc_packet(first, IpLinkOrder, 10, &state, 1);
    CHECK(take(first, bytes) == IpLinkDo && link_.last == 10);
    CHECK(take(first, bytes) == IpLinkDrop && !link_.bytes); /* it is being carried out */
    ip_link_answer(&link_, 4);
    CHECK(ip_link_piece(&link_, answer, out) && !ip_link_piece(&link_, answer, out));
    for (unsigned i = 0; i < 3; ++i) { /* the same: only the answer again */
        CHECK(take(first, bytes) == IpLinkAgain);
        CHECK(ip_link_piece(&link_, answer, out) && !ip_link_piece(&link_, answer, out));
    }
    before = link_;
    pc_packet(second, IpLinkOrder, 10, &processors, 1); /* the same counter for another order */
    CHECK(take(second, bytes) == IpLinkDrop && link_.old == before.old + 1 && unchanged());
    CHECK(state_order(9) == IpLinkDrop && link_.old == before.old + 2 && unchanged());
    CHECK(state_order(1) == IpLinkDrop && unchanged());
    CHECK(state_order(11) == IpLinkDo && !link_.bytes && !ip_link_piece(&link_, answer, out)); /* the old answer is gone */
    CHECK(take(first, bytes) == IpLinkDrop && link_.last == 11);
    CHECK(state_order(0x100000000) == IpLinkDo && state_order(12) == IpLinkDrop); /* all 64 bits count */
    CHECK(state_order(UINT64_MAX) == IpLinkDo && state_order(0) == IpLinkDrop && state_order(UINT64_MAX - 1) == IpLinkDrop);
}

/** Whatever is wrong with a packet, it changes nothing. */
static void test_damage(void)
{
    uint8_t good[IpLinkOrderMost], bad[2048] = {0};
    const uint64_t arm[4] = {IpSerialArm, 0x1ab000, 0x1000, 3};
    begin(IpLinkPiece);
    CHECK(state_order(5) == IpLinkDo);
    ip_link_answer(&link_, 4);
    const uint32_t bytes = pc_packet(good, IpLinkOrder, 6, arm, 4);
    CHECK(bytes == IpLinkOrderMost);
    before = link_;
    for (uint32_t bit = 0; bit < 8 * bytes; ++bit) {
        memcpy(bad, good, bytes);
        bad[bit / 8] ^= 1 << (bit & 7);
        if (take_from(bad, bytes, &other) != IpLinkDrop || !unchanged()) printf("failed: bit %u is taken\n", bit), failed = 1;
    }
    CHECK(link_.forged + link_.shape == 8 * bytes && !link_.old);
    memcpy(bad, good, bytes);
    for (uint32_t cut = 0; cut < bytes; ++cut) CHECK(take_from(bad, cut, &other) == IpLinkDrop && unchanged());
    memset(link_.work.mac, 0xee, sizeof link_.work.mac);
    for (uint32_t more = bytes + 1; more < sizeof bad; ++more) CHECK(take_from(bad, more, &other) == IpLinkDrop && unchanged());
    for (unsigned i = 0; i < sizeof link_.work.mac; ++i) CHECK(link_.work.mac[i] == 0xee); /* no hash was made for it */

    /* A right HMAC and a wrong form: another key would not help, nor would a mistake of the PC. */
    static const struct { uint32_t at; uint8_t value; } wrong[] = {
        {32, IpLinkToPc}, {32, 0}, {33, IpLinkKey}, {33, IpLinkReady}, {33, IpLinkAnswer}, {33, IpLinkLog}, {33, 0},
        {34, 1}, {35, 1}, {36, 0}, {36, 2}, {37, 1}, {38, 0}, {38, 2}, {39, 1}};
    for (unsigned i = 0; i < sizeof wrong / sizeof wrong[0]; ++i) {
        memcpy(bad, good, bytes);
        bad[wrong[i].at] = wrong[i].value;
        sign(bad, bytes);
        const uint32_t shape = link_.shape;
        if (take_from(bad, bytes, &other) != IpLinkDrop || link_.shape != shape + 1 || !unchanged()) printf("failed: form %u is taken\n", i), failed = 1;
    }
    for (uint32_t body = 0; body < 8 * 4; ++body) {
        if (body && !(body & 7)) continue;
        memcpy(bad, good, bytes);
        sign(bad, IpLinkHead + body);
        CHECK(take_from(bad, IpLinkHead + body, &other) == IpLinkDrop && unchanged());
    }
    ip_link_key(&link_, out); /* what we send ourselves is not taken when it comes back */
    CHECK(ip_link_piece(&link_, answer, out) == IpLinkHead + 4);
    link_.next = before.next;
    CHECK(take_from(out, IpLinkHead + 4, &other) == IpLinkDrop && unchanged());
    CHECK(take(good, bytes) == IpLinkDo && order.kind == IpSerialArm && order.word[2] == 3); /* and the good one is */
}

/** A good packet with an order that ip_order.h does not have. It has used its counter. */
static void test_refuse(void)
{
    uint8_t text[IpLinkOrderMost];
    static const struct { uint64_t word[4]; uint32_t words; uint8_t kind; const char *why; } bad[] = {
        {{99}, 1, 99, "ORDER UNKNOWN"}, {{0}, 1, 0, "ORDER UNKNOWN"}, {{0x100 + IpSerialState}, 1, 0, "ORDER UNKNOWN"},
        {{IpSerialState, 1}, 2, IpSerialState, "ORDER LENGTH"}, {{IpSerialMemory, 1, 2}, 3, IpSerialMemory, "ORDER LENGTH"}};
    begin(IpLinkPiece);
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        const uint32_t bytes = pc_packet(text, IpLinkOrder, i + 1, bad[i].word, bad[i].words);
        why = 0;
        CHECK(take(text, bytes) == IpLinkRefuse && why && !strcmp(why, bad[i].why) && order.kind == bad[i].kind && link_.last == i + 1);
        ip_link_answer(&link_, 4);
        CHECK(take(text, bytes) == IpLinkAgain);
    }
}

static void test_pieces(void)
{
    static const uint32_t piece[] = {IpHmacKey, 1000, IpLinkPiece};
    static uint8_t whole[IpLinkAnswerMost];
    for (unsigned i = 0; i < sizeof answer; ++i) answer[i] = (uint8_t)(i * 31 + i / 256);
    for (unsigned p = 0; p < 3; ++p)
        for (uint32_t bytes = 4; bytes <= IpLinkAnswerMost; bytes += bytes < 3 * IpLinkPiece ? 1 : 97) {
            begin(piece[p]);
            CHECK(state_order(7) == IpLinkDo);
            ip_link_answer(&link_, bytes);
            uint32_t got = 0, count = 0, pieces = 0;
            for (uint32_t n; (n = ip_link_piece(&link_, answer, page_end - IpLinkHead - piece[p])) != 0; ++count) {
                const uint8_t *text = page_end - IpLinkHead - piece[p];
                pieces = (uint32_t)ip_serial_get(text + 36, 2);
                CHECK(ip_serial_get(text + 34, 2) == count && count < pieces && ip_serial_get(text + 40, 8) == 7);
                CHECK(n - IpLinkHead == piece[p] || count == pieces - 1);
                if (got + n - IpLinkHead > sizeof whole) break;
                memcpy(whole + got, text + IpLinkHead, n - IpLinkHead);
                got += n - IpLinkHead;
            }
            if (count != pieces || got != bytes || memcmp(whole, answer, bytes)) {
                printf("failed: answer of %u in pieces of %u\n", bytes, piece[p]);
                failed = 1;
                return;
            }
        }
    start(IpLinkPiece);
    link_.bytes = IpLinkAnswerMost;
    CHECK((IpLinkAnswerMost + IpLinkPiece - 1) / IpLinkPiece == 3);
}

static void test_log(void)
{
    static char ring[1024];
    const uint32_t size = sizeof ring;
    uint64_t at = 0;
    for (uint32_t i = 0; i < size; ++i) ring[i] = (char)('A' + i % 23);
    start(100);
    CHECK(!ip_link_log(&link_, ring, size, 30, out) && link_.written == 30 && !link_.log); /* nobody has the key */
    begin(100);
    CHECK(!ip_link_log(&link_, ring, size, 0, out));
    CHECK(ip_link_log(&link_, ring, size, 250, out) == IpLinkHead + 100 && ip_serial_get(out + 40, 8) == 0);
    CHECK(ip_link_log(&link_, ring, size, 250, out) == IpLinkHead + 100 && ip_serial_get(out + 40, 8) == 100);
    CHECK(ip_link_log(&link_, ring, size, 250, out) == IpLinkHead + 50 && ip_serial_get(out + 40, 8) == 200);
    CHECK(!memcmp(out + IpLinkHead, ring + 200, 50) && !ip_link_log(&link_, ring, size, 250, out));
    /* More than the ring keeps has come: the position jumps over what is overwritten. */
    CHECK(ip_link_log(&link_, ring, size, 5000, out) == IpLinkHead + 100 && ip_serial_get(out + 40, 8) == 5000 - size);
    for (unsigned i = 0; i < 100; ++i) CHECK(out[IpLinkHead + i] == (uint8_t)ring[(5000 - size + i) % size]);
    while (ip_link_log(&link_, ring, size, 5000, out)) at = ip_serial_get(out + 40, 8);
    CHECK(at < 5000 && link_.log == 5000);
    /* `written` begins again at 0 behind 2^32: the position goes on, and never comes twice. */
    link_.written = link_.log = 0xfffffff0;
    CHECK(ip_link_log(&link_, ring, size, 0x20, out) == IpLinkHead + 0x30 && ip_serial_get(out + 40, 8) == 0xfffffff0);
    CHECK(ip_link_log(&link_, ring, size, 0x21, out) == IpLinkHead + 1 && ip_serial_get(out + 40, 8) == 0x100000020);
}

static void test_key(void)
{
    uint8_t ready[IpLinkOrderMost], text[IpLinkOrderMost], wrong[IpLinkOrderMost];
    const uint64_t state = IpSerialState;
    start(IpLinkPiece);
    CHECK(ip_link_key(&link_, out) == IpLinkHead + IpHmacKey && ip_link_key(&link_, out) == IpLinkHead + IpHmacKey); /* lost: again */
    CHECK(take(text, pc_packet(text, IpLinkOrder, 5, &state, 1)) == IpLinkDrop && !link_.last); /* no order before Ready */
    pc_packet(ready, IpLinkReady, 0, 0, 0);
    link_.key[0] ^= 1; /* a Ready for the key of another start */
    pc_packet(wrong, IpLinkReady, 0, 0, 0);
    link_.key[0] ^= 1;
    CHECK(take(wrong, IpLinkHead) == IpLinkDrop && link_.forged == 1 && !link_.ready);
    CHECK(take(wrong, pc_packet(wrong, IpLinkReady, 1, 0, 0)) == IpLinkDrop && !link_.ready);
    CHECK(take(ready, IpLinkHead) == IpLinkHasKey && link_.ready && !memcmp(&link_.peer, &pc, sizeof pc));
    CHECK(!ip_link_key(&link_, out)); /* never again */
    CHECK(take(text, pc_packet(text, IpLinkOrder, 5, &state, 1)) == IpLinkDo);
    ip_link_answer(&link_, 4);
    before = link_;
    CHECK(take_from(ready, IpLinkHead, &other) == IpLinkDrop && unchanged()); /* a second Ready */
    CHECK(take_from(text, IpLinkHead + 8, &other) == IpLinkAgain && !memcmp(&link_.peer, &pc, sizeof pc)); /* the answer stays with the PC */
    CHECK(take_from(text, pc_packet(text, IpLinkOrder, 6, &state, 1), &other) == IpLinkDo && link_.peer.port == other.port);
    /* An order for the key of the last start is worth nothing in this one. */
    start(IpLinkPiece);
    link_.key[31] ^= 0x80;
    link_.ready = 1;
    CHECK(take(text, IpLinkHead + 8) == IpLinkDrop && link_.forged == 1 && !link_.last);
}

static int is(const char *got, const char *want) { return got && !strcmp(got, want); }
/** A session on a line without a knock: Hello and Resume open it, State is answered without one, and orders
 * whose number is the same, which is 0 here always, are orders of their own. */
static void test_session(void)
{
    enum { Quiet = 200 };
    const IpSerialOrder hello = {.kind = IpSerialHello}, resume = {.kind = IpSerialResume}, state = {.kind = IpSerialState},
                        arm = {.kind = IpSerialArm}, bye = {.kind = IpSerialBye};
    const IpSerialOrder *const first[2] = {&hello, &resume};
    for (unsigned i = 0; i < 2; ++i) {
        IpSerialSession s = {0};
        for (unsigned kind = 0; kind < 0x100; ++kind) {
            const IpSerialOrder any = {.kind = (uint8_t)kind};
            if (ip_serial_words(kind) < 0 || ip_serial_begins(kind) || kind == IpSerialState) continue;
            CHECK(ip_link_turn(&s, &any, 0, Quiet) == IpSerialAlone && !s.open && !s.on);
        }
        CHECK(ip_link_turn(&s, &state, 0, Quiet) == IpSerialDo && !s.open && !s.on && !ip_serial_over(&s, 10 * Quiet, 0));
        CHECK(ip_link_turn(&s, first[i], 100, Quiet) == IpSerialDo && s.open && s.on && s.orders == 1);
        CHECK(ip_link_turn(&s, &arm, 150, Quiet) == IpSerialDo && ip_link_turn(&s, &arm, 160, Quiet) == IpSerialDo && s.orders == 3);
        CHECK(!ip_serial_over(&s, 359, 0) && is(ip_serial_over(&s, 360, 0), "SESSION QUIET"));
        CHECK(ip_link_turn(&s, &bye, 200, Quiet) == IpSerialDo && !ip_serial_over(&s, 201, 1) && is(ip_serial_over(&s, 201, 0), "BYE"));
        ip_serial_close(&s);
        CHECK(ip_link_turn(&s, &arm, 300, Quiet) == IpSerialAlone && !s.open);
    }
}

/* ---- the hypervisor's end for hvlink_test.py ---- */
static const IpUdpCable cable = {{2, 0, 0, 0, 0, 1}, {192, 168, 77, 1}, {192, 168, 77, 2}, 51000};
static uint8_t in[65536], frame[IpUdpFrame];
static char ring_[1024];
static uint32_t written;

static uint32_t get(char *tag)
{
    uint8_t head[5];
    uint32_t bytes;
    if (fread(head, 1, 5, stdin) != 5) ExitProcess(0); /* the other end has gone */
    *tag = (char)head[0];
    memcpy(&bytes, head + 1, 4);
    if (bytes > sizeof in || fread(in, 1, bytes, stdin) != bytes) ExitProcess(3);
    return bytes;
}
static void put(char tag, const void *data, uint32_t bytes)
{
    fputc(tag, stdout);
    fwrite(&bytes, 4, 1, stdout);
    fwrite(data, 1, bytes, stdout);
}
static void send_text(uint32_t bytes)
{
    if (bytes) put('F', frame, ip_udp_send(&cable, &link_.peer, frame, bytes));
}
static void carry_out(int refused)
{
    static IpSerialAnswer a;
    if (refused) ip_answer_refuse(&a, &order, why);
    else {
        uint64_t done[1 + IpSerialWords] = {order.kind, order.word[0], order.word[1], order.word[2]};
        put('D', done, 8 * (1 + ip_serial_words(order.kind)));
        fflush(stdout);
        char tag;
        const uint32_t bytes = get(&tag);
        if (tag != 'A' || !bytes || bytes >= sizeof in) ExitProcess(4);
        in[bytes] = 0;
        if (in[0]) ip_answer_refuse(&a, &order, (const char *)in + 1);
        else {
            ip_answer_open(&a, order.kind | 0x80, order.number);
            uint8_t *to = ip_answer_room(&a, bytes - 1);
            if (!to) ExitProcess(5);
            memcpy(to, in + 1, bytes - 1);
            ip_answer_close(&a);
        }
    }
    memcpy(answer, a.byte, a.bytes - 4); /* without the CRC */
    ip_link_answer(&link_, a.bytes - 4);
}
static int serve(void)
{
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    for (;;) {
        char tag;
        const uint32_t bytes = get(&tag);
        if (tag == 'K') {
            memset(&link_, 0, sizeof link_);
            memcpy(link_.key, in, IpHmacKey);
            memcpy(&link_.piece, in + IpHmacKey, 4);
            link_.peer = pc;
            written = 0;
        } else if (tag == 'L') {
            for (uint32_t i = 0; i < bytes; ++i) ring_[written++ % sizeof ring_] = (char)in[i];
        } else if (tag == 'T') {
            send_text(ip_link_key(&link_, frame + IpUdpText));
            for (uint32_t n; (n = ip_link_log(&link_, ring_, sizeof ring_, written, frame + IpUdpText)) != 0;) send_text(n);
        } else if (tag == 'F') {
            const uint8_t *text;
            uint32_t count;
            IpUdpPeer from;
            const uint32_t arp = ip_udp_arp(&cable, in, bytes, frame);
            if (arp) put('F', frame, arp);
            else if (!ip_udp_take(&cable, in, bytes, &text, &count, &from)) {
                const IpLinkTook took = ip_link_take(&link_, text, count, &from, &order, &why);
                if (took == IpLinkDo || took == IpLinkRefuse) carry_out(took == IpLinkRefuse);
                for (uint32_t n; (n = ip_link_piece(&link_, answer, frame + IpUdpText)) != 0;) send_text(n);
            }
        } else return 2;
        uint8_t end[21];
        memcpy(end, &link_.shape, 4);
        memcpy(end + 4, &link_.forged, 4);
        memcpy(end + 8, &link_.old, 4);
        memcpy(end + 12, &link_.last, 8);
        end[20] = link_.ready;
        put('E', end, sizeof end);
        fflush(stdout);
    }
}

int main(int count, char **argument)
{
    if (count == 2 && !strcmp(argument[1], "serve")) return serve();
    uint8_t *pages = VirtualAlloc(0, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD old;
    if (!pages || !VirtualProtect(pages + 0x1000, 0x1000, PAGE_NOACCESS, &old)) return puts("no memory"), 1;
    page_end = pages + 0x1000;
    test_known();
    test_counter();
    test_damage();
    test_refuse();
    test_pieces();
    test_log();
    test_key();
    test_session();
    if (!failed) puts("ip_link_test: ok");
    return failed;
}
