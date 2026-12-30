/** @file Host test of firmware/ip_order.h. The PC's side is written here once more, from the text at the
 * top of the header: what goes in is made, and what comes out is read, without its functions.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_order_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_order.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

static uint32_t crc(const uint8_t *p, size_t n)
{
    static uint32_t table[256];
    if (!table[1]) for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1;
        table[i] = c;
    }
    uint32_t c = ~0u;
    while (n--) c = table[(c ^ *p++) & 0xff] ^ c >> 8;
    return ~c;
}
/** Bytes to the line, bit by bit. @return bytes of the line. */
static unsigned to_line(const uint8_t *frame, unsigned bytes, uint8_t *line)
{
    unsigned n = 0;
    line[n++] = 0xc0;
    for (unsigned bit = 0; bit < 8 * bytes; bit += 6) {
        uint8_t six = 0;
        for (unsigned i = 0; i < 6 && bit + i < 8 * bytes; ++i) six |= (frame[(bit + i) / 8] >> (bit + i) % 8 & 1) << i;
        line[n++] = 0x80 | six;
    }
    line[n++] = 0xc1;
    return n;
}
static unsigned make(uint8_t *line, unsigned kind, unsigned number, const uint64_t *word, unsigned words)
{
    uint8_t frame[256] = {(uint8_t)kind, (uint8_t)number, (uint8_t)(8 * words), (uint8_t)(8 * words >> 8)};
    memcpy(frame + 4, word, 8 * words);
    const uint32_t sum = crc(frame, 4 + 8 * words);
    memcpy(frame + 4 + 8 * words, &sum, 4);
    return to_line(frame, 8 + 8 * words, line);
}

/** Orders that came through whole, and refusals. */
static unsigned good, refused;
static const char *last;
static IpSerialOrder order;
static void feed(IpSerialReceiver *r, const uint8_t *line, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) {
        if (ip_serial_take(r, line[i]) != IpSerialWhole) continue;
        last = ip_serial_open(r, &order);
        if (last) ++refused; else ++good;
    }
}

static const uint64_t word[3] = {0x1234567000, 0x00007ff6b5a43210, 0xfedcba9876543210};

static int check_orders(void)
{
    static const struct { uint8_t kind, words; } row[] = {{1, 0}, {2, 1}, {3, 0}, {4, 0}, {5, 1}, {6, 2}, {7, 3}, {8, 0}, {9, 0},
                                                          {16, 3}, {17, 1}, {18, 1}, {19, 1}, {20, 0}, {21, 2}, {22, 0}, {23, 0},
                                                          {24, 1}, {25, 0}, {26, 0}, {27, 1}, {28, 1}, {29, 1},
                                                          {30, 3}, {31, 2}, {32, 0}, {33, 2}, {34, 2},
                                                          {35, 3}, {36, 1}, {37, 1}, {38, 1},
                                                          {39, 2}, {40, 0}, {41, 0}, {42, 1}};
    IpSerialReceiver r = {0};
    uint8_t line[256];
    CHECK(crc((const uint8_t *)"123456789", 9) == 0xcbf43926 && ip_serial_sum((const uint8_t *)"123456789", 9) == 0xcbf43926);
    /* Hello with number 1, as hvorder_test.py has it from the PC's program */
    static const uint8_t hello[13] = {0xc0, 0x81, 0x84, 0x80, 0x80, 0x80, 0xb8, 0xa4, 0xb4, 0xba, 0xa0, 0x89, 0xc1};
    uint8_t made[13];
    CHECK(make(made, IpSerialHello, 1, word, 0) == 13 && !memcmp(made, hello, 13));
    good = refused = 0;
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        const unsigned n = make(line, row[i].kind, 200 + i, word, row[i].words);
        memset(&order, 0xff, sizeof order);
        for (unsigned at = 0; at < n; ++at) {
            const IpSerialTook took = ip_serial_take(&r, line[at]);
            CHECK(took == (at == n - 1 ? IpSerialWhole : IpSerialByte));
            CHECK(ip_serial_taken(&r) == (0xe0 | ((at + 1) & 15)));
        }
        CHECK(!ip_serial_open(&r, &order) && order.kind == row[i].kind && order.number == 200 + i);
        CHECK(!memcmp(order.word, word, 8 * row[i].words));
        for (unsigned words = 0; words < 4; ++words) if (words != row[i].words) {
            feed(&r, line, make(line, row[i].kind, 9, word, words));
            CHECK(is(last, "ORDER LENGTH") && order.kind == row[i].kind && order.number == 9);
        }
    }
    unsigned known = 0;
    for (unsigned kind = 0; kind < 256; ++kind) {
        feed(&r, line, make(line, kind, 7, word, 0));
        if (is(last, "ORDER UNKNOWN")) CHECK(order.kind == kind && order.number == 7); else ++known;
    }
    CHECK(known == sizeof row / sizeof row[0]);
    return 0;
}

/** Text of the log, a port that is gone, and acknowledgements between any two bytes: nothing of it is
 * taken for a byte of the frame. */
static int check_between(void)
{
    IpSerialReceiver r = {0};
    uint8_t line[256];
    const unsigned n = make(line, 7, 3, word, 3);
    good = refused = 0;
    for (unsigned at = 0; at < n; ++at) {
        CHECK(ip_serial_take(&r, line[at]) != IpSerialNone);
        for (unsigned byte = 0; byte < 256; ++byte)
            if ((byte < 0x80 || byte > 0xc1) && at < n - 1) CHECK(ip_serial_take(&r, (uint8_t)byte) == IpSerialNone);
    }
    CHECK(!ip_serial_open(&r, &order) && !memcmp(order.word, word, 24) && ip_serial_taken(&r) == (0xe0 | (n & 15)));
    for (unsigned byte = 0; byte < 256; ++byte) if (byte != 0xc0) CHECK(ip_serial_take(&r, (uint8_t)byte) == IpSerialNone);
    return 0;
}

/** Every byte lost, doubled, and every bit of it wrong, alone: no order comes out of it but the right
 * one, and the next frame is whole again. */
static int check_damage(void)
{
    IpSerialReceiver r = {0};
    uint8_t line[256], next[256], hurt[512];
    const unsigned n = make(line, 16, 3, word, 3), m = make(next, 6, 4, word, 2);
    for (unsigned at = 0; at < n; ++at) for (unsigned what = 0; what < 10; ++what) {
        unsigned bytes = at;
        memcpy(hurt, line, at);
        if (what < 8) hurt[bytes++] = line[at] ^ (uint8_t)(1u << what);
        if (what == 9) { hurt[bytes++] = line[at]; hurt[bytes++] = line[at]; }
        memcpy(hurt + bytes, line + at + 1, n - at - 1);
        bytes += n - at - 1;
        good = refused = 0;
        feed(&r, hurt, bytes);
        const int harmless = what == 9 && (!at || at == n - 1);   /* C0h or C1h twice */
        const char *why = what == 9 ? "ORDER TOO LONG" : "ORDER DAMAGED"; /* it is the longest order */
        if (good != (unsigned)harmless || (refused && !is(last, why)) || (refused && (order.kind || order.number))) {
            printf("line %d: failed: byte %u, damage %u: %u orders, %s\n", __LINE__, at, what, good, last ? last : "-");
            return 1;
        }
        feed(&r, next, m);
        CHECK(good == 1u + harmless && !last && order.kind == 6 && order.number == 4 && order.word[1] == word[1]);
    }
    return 0;
}

/** Too long, by one byte and without an end: refused, and nothing is written behind the buffer. */
static int check_long(void)
{
    static struct { IpSerialReceiver r; uint8_t behind[64]; } at;
    static uint8_t frame[4000], line[6000];
    memset(&at, 0, sizeof at);
    memset(at.behind, 0x5a, sizeof at.behind);
    for (unsigned bytes = 33; bytes < 4000; bytes += bytes < 40 ? 1 : 977) {
        frame[0] = 7; frame[1] = 1;
        frame[2] = (uint8_t)(bytes - 8); frame[3] = (uint8_t)((bytes - 8) >> 8);
        const uint32_t sum = crc(frame, bytes - 4);
        memcpy(frame + bytes - 4, &sum, 4);
        feed(&at.r, line, to_line(frame, bytes, line));
        CHECK(is(last, "ORDER TOO LONG") && !order.kind && !order.number);
        memset(frame, 0, sizeof frame);
    }
    for (unsigned i = 0; i < sizeof at.behind; ++i) CHECK(at.behind[i] == 0x5a);
    feed(&at.r, line, make(line, 7, 1, word, 3));
    CHECK(!last);
    feed(&at.r, (const uint8_t *)"\xc0\xc1", 2);
    CHECK(is(last, "ORDER DAMAGED"));
    return 0;
}

/** Feed the line of the hypervisor. @return orders to be carried out. */
static unsigned hear(IpSerialLine *l, const uint8_t *line, unsigned bytes)
{
    unsigned carry = 0;
    for (unsigned i = 0; i < bytes; ++i)
        if (ip_serial_byte(l, line[i], 1000, 50) && ip_serial_frame(l, &order, 1000, 200)) ++carry;
    return carry;
}
/** Everything that goes out, without the acknowledgements. @return how many of those. */
static uint8_t said[8192];
static unsigned said_bytes;
static unsigned say(IpSerialLine *l)
{
    unsigned taken = 0;
    for (said_bytes = 0; ip_serial_waits(l) && said_bytes < sizeof said;) {
        const uint8_t byte = ip_serial_next(l);
        if ((byte & 0xf0) == 0xe0) ++taken; else said[said_bytes++] = byte;
    }
    return taken;
}
/** The first `n` bytes of the frame in `said`. */
static const uint8_t *frame_said(void)
{
    static uint8_t frame[8192];
    memset(frame, 0, sizeof frame);
    for (unsigned i = 1; i + 1 < said_bytes; ++i)
        for (unsigned b = 0; b < 6; ++b) frame[(6 * (i - 1) + b) / 8] |= (said[i] >> b & 1) << (6 * (i - 1) + b) % 8;
    return frame;
}
/** The order of things on the line: who is answered, with what, and what a repeated order gets. */
static int check_line(void)
{
    static IpSerialLine l;
    uint8_t line[256], hurt[256];
    unsigned n = make(line, 16, 1, word, 3);
    CHECK(!hear(&l, line + 1, n - 1) && !l.session.open && !ip_serial_waits(&l)); /* without its beginning: no knock */
    CHECK(!hear(&l, line, n) && l.session.open && !l.session.on);
    CHECK(say(&l) == 1 && frame_said()[0] == 0xff && frame_said()[1] == 1 && frame_said()[4] == 16);
    CHECK(!memcmp(frame_said() + 5, "ORDER ALONE", 11) && !ip_serial_waits(&l));
    CHECK(hear(&l, line, make(line, 1, 2, word, 0)) == 1 && l.session.on);
    ip_answer_open(&l.answer, 0x81, 2);
    ip_answer_word(&l.answer, word[0]);
    ip_answer_close(&l.answer);
    CHECK(say(&l) == 1 && frame_said()[0] == 0x81 && !memcmp(frame_said() + 4, &word[0], 8));
    n = make(line, 16, 3, word, 3);
    CHECK(hear(&l, line, n) == 1);
    CHECK(say(&l) == 1 && !said_bytes);                         /* not the answer before */
    ip_answer_open(&l.answer, 0x90, 3);
    ip_answer_word(&l.answer, word[2]);
    ip_answer_close(&l.answer);
    for (unsigned i = 0; i < 5; ++i) (void)ip_serial_next(&l);   /* the PC has lost some of it */
    memcpy(hurt, line, n);
    hurt[9] ^= 4;
    CHECK(!hear(&l, hurt, n) && l.session.damaged == 1);        /* and its next try is damaged */
    CHECK(say(&l) == 1 && frame_said()[0] == 0xff && !frame_said()[1] && !memcmp(frame_said() + 5, "ORDER DAMAGED", 13));
    CHECK(!hear(&l, line, n));                                 /* the same number: not carried out again */
    CHECK(say(&l) == 1 && frame_said()[0] == 0x90 && frame_said()[1] == 3 && !memcmp(frame_said() + 4, &word[2], 8));
    /* An acknowledgement in the middle of an answer. */
    CHECK(!hear(&l, line, n) && ip_serial_next(&l) >= 0xe0 && ip_serial_next(&l) == 0xc0);
    CHECK(!hear(&l, line, 3) && ip_serial_next(&l) == 0xe3 && ip_serial_next(&l) < 0xc0 && ip_serial_waits(&l));
    return 0;
}

/** Behind whatever was done for the PC nothing is taken for as long as it has lasted, and no longer. */
static int check_rest(void)
{
    static IpSerialLine l;
    const uint64_t start = ~0ull - 100;                            /* the TSC wraps in the middle */
    CHECK(!ip_serial_rests(&l, 0) && !ip_serial_rests(&l, 5000));
    ip_serial_rest(&l, start, start + 150);
    CHECK(ip_serial_rests(&l, start + 150) && ip_serial_rests(&l, start + 299));
    CHECK(!ip_serial_rests(&l, start + 300) && !ip_serial_rests(&l, start + 100000));
    ip_serial_rest(&l, start + 400, start + 400);
    CHECK(!ip_serial_rests(&l, start + 400));
    const uint64_t late = ~0ull - 200;                             /* and here in the middle of the pause */
    ip_serial_rest(&l, late, late + 150);
    CHECK(ip_serial_rests(&l, late + 150) && ip_serial_rests(&l, late + 299) && !ip_serial_rests(&l, late + 300));
    return 0;
}

/** When an exit looks at the port: by the time, or in a session while something waits or has moved just now. */
static int check_due(void)
{
    static IpSerialLine l;
    const uint64_t begin = ~0ull - 100, look = begin + 1000, moved = begin + 50, near = 5000; /* the TSC wraps behind both */
    for (int open = 0; open < 2; ++open) {
        l.session.open = (uint8_t)open; /* the wait for Hello, which is no session yet */
        ip_serial_moved(&l, moved, near);
        CHECK(ip_serial_due(&l, begin + 60, look, 0) == open); /* in front of the wrap, and both times behind it */
        CHECK(ip_serial_due(&l, begin + 200, look, 0) == open && ip_serial_due(&l, begin + 200, look, 1) == open);
        CHECK(ip_serial_due(&l, look - 1, look, 0) == open && ip_serial_due(&l, look, look, 0) && ip_serial_due(&l, look + 100000, look, 0));
        /* Behind it only the time counts, and what waits. */
        const uint64_t later = moved + near;
        CHECK(ip_serial_due(&l, later - 1, later + 500, 0) == open && !ip_serial_due(&l, later, later + 500, 0));
        CHECK(ip_serial_due(&l, later, later + 500, 1) == open && ip_serial_due(&l, later + 500, later + 500, 0));
    }
    return 0;
}

static uint8_t body[8192];
/** Read an answer from the line as the PC does. @return bytes of its body; -1: it is damaged. */
static int read_answer(IpSerialAnswer *a, unsigned *kind, unsigned *number)
{
    static uint8_t frame[8192];
    unsigned bits = 0;
    if (!ip_answer_waits(a) || ip_answer_next(a) != 0xc0) return -1;
    memset(frame, 0, sizeof frame);
    for (;;) {
        if (!ip_answer_waits(a)) return -1;
        const uint8_t byte = ip_answer_next(a);
        if (byte == 0xc1) break;
        if (byte < 0x80 || byte > 0xbf || bits > 8 * 8000) return -1;
        for (unsigned i = 0; i < 6; ++i, ++bits) frame[bits / 8] |= (byte >> i & 1) << bits % 8;
    }
    if (ip_answer_waits(a) || bits < 64) return -1;
    const unsigned bytes = bits / 8, length = frame[2] | frame[3] << 8;
    uint32_t sum;
    if (length + 8 != bytes && length + 8 != bytes - (bits % 8 == 0 ? 1u : 0u)) return -1;
    memcpy(&sum, frame + 4 + length, 4);
    if (sum != crc(frame, 4 + length)) return -1;
    *kind = frame[0];
    *number = frame[1];
    memcpy(body, frame + 4, length);
    return (int)length;
}
static int check_answers(void)
{
    static IpSerialAnswer a;
    unsigned kind, number;
    CHECK(!ip_answer_waits(&a));
    for (unsigned bytes = 0; bytes <= 4096; bytes += bytes < 20 ? 1 : 1019) {
        ip_answer_open(&a, 0x87, bytes & 0xff);
        CHECK(!ip_answer_waits(&a));                               /* not before it is closed */
        uint8_t *at = ip_answer_room(&a, bytes);
        CHECK(at);
        for (unsigned i = 0; i < bytes; ++i) at[i] = (uint8_t)(i * 7 + 0xc0);
        ip_answer_close(&a);
        for (unsigned again = 0; again < 2; ++again, a.next = 0) { /* and once more */
            CHECK(read_answer(&a, &kind, &number) == (int)bytes && kind == 0x87 && number == (bytes & 0xff));
            for (unsigned i = 0; i < bytes; ++i) CHECK(body[i] == (uint8_t)(i * 7 + 0xc0));
        }
    }
    ip_answer_open(&a, 0x86, 1);
    CHECK(!ip_answer_room(&a, 4097) && ip_answer_room(&a, 4090) && !ip_answer_room(&a, 7));
    ip_answer_word(&a, word[2]);                                   /* no room: nothing */
    ip_answer_close(&a);
    CHECK(read_answer(&a, &kind, &number) == 4090);
    ip_answer_open(&a, 0x81, 2);
    ip_answer_word(&a, word[2]);
    ip_answer_close(&a);
    CHECK(read_answer(&a, &kind, &number) == 8 && !memcmp(body, &word[2], 8));
    const IpSerialOrder of = {.kind = 16, .number = 77};
    ip_answer_refuse(&a, &of, "SITE ADDRESS");
    CHECK(read_answer(&a, &kind, &number) == 13 && kind == 0xff && number == 77 && body[0] == 16 && !memcmp(body + 1, "SITE ADDRESS", 12));
    return 0;
}

static int check_session(void)
{
    enum { Knock = 50, Quiet = 200 };
    const uint64_t start = ~0ull - 100;                            /* the TSC wraps in the middle */
    const IpSerialOrder hello = {.kind = 1, .number = 5}, state = {.kind = 3, .number = 5}, arm = {.kind = 16, .number = 6};
    IpSerialSession s = {0};
    CHECK(!ip_serial_over(&s, start, 0) && !ip_serial_over(&s, start + (1ull << 62), 0));
    for (unsigned byte = 0; byte < 256; ++byte)
        if (byte != 0xc0) CHECK(!ip_serial_knock(&s, (uint8_t)byte, start, Knock) && !s.open);
    /* A knock, and nobody behind it. */
    CHECK(ip_serial_knock(&s, 0xc0, start, Knock) && s.open && !s.on);
    CHECK(ip_serial_turn(&s, &arm, start + 1, Quiet) == IpSerialAlone && !s.on);
    CHECK(ip_serial_turn(&s, &state, start + 1, Quiet) == IpSerialDo && !s.on);
    ip_serial_sent(&s, start + 20, Quiet);                         /* an answer without a session changes nothing */
    CHECK(!ip_serial_over(&s, start + Knock - 1, 0) && is(ip_serial_over(&s, start + Knock, 0), "KNOCK ALONE"));
    ip_serial_close(&s);
    CHECK(!s.open && !ip_serial_over(&s, start + 1000, 0));
    /* A session. Each good order puts its end off, also one that is sent again. */
    CHECK(ip_serial_knock(&s, 0xc0, start, Knock));
    CHECK(ip_serial_turn(&s, &hello, start + 40, Quiet) == IpSerialDo && s.on && s.orders == 1);
    CHECK(!ip_serial_over(&s, start + 239, 0) && is(ip_serial_over(&s, start + 240, 1), "SESSION QUIET"));
    CHECK(ip_serial_turn(&s, &arm, start + 100, Quiet) == IpSerialDo && s.orders == 2);
    CHECK(ip_serial_turn(&s, &arm, start + 150, Quiet) == IpSerialRepeat && s.orders == 2);
    CHECK(!ip_serial_over(&s, start + 349, 0) && ip_serial_over(&s, start + 350, 0));
    ip_serial_sent(&s, start + 340, Quiet);                        /* a long answer still goes out */
    CHECK(!ip_serial_over(&s, start + 539, 1) && ip_serial_over(&s, start + 540, 1));
    /* Hello in the middle: the PC has begun anew, and its number may be the last one. */
    CHECK(ip_serial_turn(&s, &hello, start + 200, Quiet) == IpSerialDo && s.orders == 1);
    CHECK(ip_serial_turn(&s, &state, start + 200, Quiet) == IpSerialRepeat);
    /* Bye ends it behind its answer, and Hello before that begins it anew. */
    const IpSerialOrder bye = {.kind = 2, .number = 9};
    CHECK(ip_serial_turn(&s, &bye, start + 210, Quiet) == IpSerialDo);
    CHECK(!ip_serial_over(&s, start + 211, 1) && is(ip_serial_over(&s, start + 211, 0), "BYE"));
    CHECK(is(ip_serial_over(&s, start + 410, 1), "SESSION QUIET"));
    CHECK(ip_serial_turn(&s, &hello, start + 220, Quiet) == IpSerialDo && !ip_serial_over(&s, start + 221, 0));
    ip_serial_close(&s);
    CHECK(!s.on && ip_serial_knock(&s, 0xc0, start, Knock) && ip_serial_turn(&s, &arm, start, Quiet) == IpSerialAlone);
    return 0;
}

/** What Bye can order: silence, which a knock breaks for its time only and a session for good, and sites
 * that stay, until the next session. */
static int check_bye(void)
{
    enum { Knock = 50, Quiet = 200 };
    static const IpSerialOrder hello = {.kind = 1, .number = 1}, resume = {.kind = 9, .number = 1}, state = {.kind = 3, .number = 2},
                               silence = {.kind = 2, .number = 3, .word = {2}}, keep = {.kind = 2, .number = 3, .word = {1}},
                               bye = {.kind = 2, .number = 3};
    const IpSerialOrder *const begin[2] = {&hello, &resume};
    IpSerialSession s = {0};
    CHECK(ip_serial_listens(&s));
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(ip_serial_knock(&s, 0xc0, 0, Knock) && ip_serial_turn(&s, begin[i], 0, Quiet) == IpSerialDo && s.on);
        CHECK(ip_serial_turn(&s, &silence, 0, Quiet) == IpSerialDo && ip_serial_listens(&s) && is(ip_serial_over(&s, 1, 0), "BYE"));
        ip_serial_close(&s);
        CHECK(!ip_serial_listens(&s) && !s.keeps);
        CHECK(ip_serial_knock(&s, 0xc0, 0, Knock) && ip_serial_listens(&s) && ip_serial_turn(&s, &state, 0, Quiet) == IpSerialDo);
        CHECK(is(ip_serial_over(&s, Knock, 0), "KNOCK ALONE"));
        ip_serial_close(&s);
        CHECK(!ip_serial_listens(&s));
        CHECK(ip_serial_knock(&s, 0xc0, 0, Knock) && ip_serial_turn(&s, begin[i], 0, Quiet) == IpSerialDo);
        CHECK(is(ip_serial_over(&s, Quiet, 0), "SESSION QUIET"));
        ip_serial_close(&s);
        CHECK(ip_serial_listens(&s) && !s.keeps);

        CHECK(ip_serial_knock(&s, 0xc0, 0, Knock) && ip_serial_turn(&s, begin[i], 0, Quiet) == IpSerialDo);
        CHECK(ip_serial_turn(&s, &keep, 0, Quiet) == IpSerialDo && s.keeps);
        ip_serial_close(&s);
        CHECK(ip_serial_listens(&s) && s.keeps);
        CHECK(ip_serial_knock(&s, 0xc0, 0, Knock) && ip_serial_turn(&s, &bye, 0, Quiet) == IpSerialAlone && s.keeps);
        ip_serial_close(&s);
        CHECK(s.keeps && ip_serial_knock(&s, 0xc0, 0, Knock) && ip_serial_turn(&s, begin[i], 0, Quiet) == IpSerialDo && !s.keeps);
        CHECK(ip_serial_turn(&s, &bye, 0, Quiet) == IpSerialDo && !s.keeps);
        ip_serial_close(&s);
        CHECK(ip_serial_listens(&s));
    }
    return 0;
}

static int check_processes(void)
{
    static IpSerialList list;
    for (unsigned i = 1; i <= 64; ++i) ip_process_met(&list, i << 12, 0x1000 + i);
    ip_process_met(&list, 1 << 12, 0x9999);
    CHECK(!list.replaced && list.seen[0].times == 2 && list.seen[0].first == 0x1001 && list.seen[0].last == 0x9999);
    ip_process_met(&list, 65 << 12, 0x7777);                       /* full: the one met longest ago goes */
    CHECK(list.replaced == 1 && list.seen[1].process == 65 << 12 && list.seen[1].first == 0x7777 && list.seen[1].times == 1);
    CHECK(list.seen[0].process == 1 << 12 && list.seen[2].process == 3 << 12);
    list.seen[5].times = ~0u;
    ip_process_met(&list, 6 << 12, 1);
    CHECK(list.seen[5].times == ~0u && list.seen[5].last == 1);
    return 0;
}

int main(void)
{
    if (check_orders() || check_between() || check_damage() || check_long() || check_line() || check_answers() ||
        check_rest() || check_due() || check_session() || check_bye() || check_processes()) return 1;
    puts("ip_order: whole orders come through, damaged ones do not, and a session has its end");
    return 0;
}
