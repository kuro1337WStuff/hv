/* Host test of the looks of firmware/ip_serial.h: a PC on a line without any delay sends one order behind the other,
 * those that close the gate of the nested map, and the machine still runs for half of the time. Meanwhile nothing
 * that the PC sends is lost, and answers and the end of a session do not wait for that pause.
 *
 * The line, the orders and the session are the real ones of ip_order.h. The port is that of the images whose guest is
 * the PC (IpCallPort), with 16 bytes each way. The clock is made here, and so is whatever closes the gate.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_serial_test.c */
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_IP_ORDERS 2
#include "../../firmware/ip_copy.h"
#include "../../firmware/ip_debug.h"
#include "../../firmware/ip_mov_store.h"
#include "../../firmware/ip_order.h"
#include "../../firmware/ip_smp.h"
#include "../../firmware/ip_track.h"
#include "../../firmware/ip_view.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)

/* ---- what ip_host.h and the files before ip_serial.h give it ---- */
typedef struct {
    uint8_t vmcb[0x1000];
    IpBank bank;
    uint64_t exits;
    uint32_t used;
    volatile uint8_t sx;
    IpDebugCpu debug;
    IpViewCpu view;
} IpCpu;
typedef struct {
    IpSmpCpu *smp;
    uint32_t cpus;
    volatile long log_lock;
    struct { uint64_t hz; } clock;
    int way;
    IpDebugList sites;
    IpDebugRing hits;
    IpView view;
    IpTrack *track;
    IpSerialLine line;
    IpSerialList met;
    uint8_t hears;
    uint32_t window, knocks;
    uint64_t look;
    struct { uint64_t listened, looks, busy, gone, bytes, begun; } heard;
    struct { uint8_t in[16], out[16]; uint32_t in_count, out_count, out_next; } port;
} IpHv;
static IpHv board, *ip_hv = &board;
static IpCpu one;
static IpSmpCpu smp[2];
static IpCopy store;
static IpTrack track;
static struct { uint32_t gone; } ip_log;

enum { Hz = 10000000, Step = 200 };  /* a tick is a unit of ip_clock.h; of the guest between two exits */
static uint64_t ticks, slow, stood;  /* now; of what closes the gate; together */
#define __rdtsc() (ticks)
#define ip_clock_ticks(clock, units) (units)

static void shut(void) { ticks += slow; stood += slow; }
static IpCpu *ip_cpu_at(const IpHv *hv, uint32_t index) { (void)hv; (void)index; return &one; }
static int ip_map_take(IpCpu *c, int quit) { (void)c; (void)quit; return 1; }
static void ip_map_close(IpCpu *c) { (void)c; shut(); }
static void ip_map_give(int changed) { (void)changed; }
static void ip_map_done(int changed) { (void)changed; }
static int ip_sites_end(IpCpu *c) { (void)c; shut(); return 1; }
static const char *ip_site_change(IpCpu *c, const IpDebugSite *want, int again, uint64_t answer[2])
{
    (void)c; (void)want; (void)again; (void)answer;
    shut();
    return 0;
}
static const char *ip_watch(IpCpu *c, const uint64_t *top, IpViewOver over)
{
    (void)c; (void)over;
    ip_hv->view.top[0] = top ? top[0] : 0;
    shut();
    return 0;
}
static const char *ip_track_order(IpCpu *c, uint64_t keep) { (void)c; (void)keep; shut(); return 0; }
static const char *ip_copy_process(IpCpu *c, uint64_t process, uint64_t from, uint64_t to)
{
    (void)c; (void)process; (void)from; (void)to;
    shut();
    return 0;
}
static const char *ip_copy_frames(IpCpu *c, uint64_t at, uint64_t pages) { return ip_copy_process(c, at, pages, 0); }
static const IpCopy *ip_copy_store(const IpHv *hv) { (void)hv; return &store; }
static int ip_guest_word(IpCpu *c, uint64_t at, uint64_t *value) { (void)c; *value = at; return 1; }
static void ip_guest_done(IpCpu *c) { (void)c; }
static IpWalkStep ip_guest_walk(IpCpu *c, IpWalkStep step, IpWalk *w) { (void)c; (void)step; (void)w; return IpWalkDone; }
static int ip_gets_line(uint32_t n) { return n <= 32; }
static unsigned lines;
static void ip_out(const char *text) { lines += *text == '\r'; }
static void ip_field(const char *name, uint64_t value) { (void)name; (void)value; }
static void ip_pci_log_way(int *way, const void *log) { (void)way; (void)log; }
static void ip_log_give(int taken) { (void)taken; board.log_lock = 0; }
#pragma warning(disable : 4701) /* `order` is set whenever `carry` is, which this build of the look does not see */
#include "../../firmware/ip_serial.h"

/* ---- the PC ---- */
static struct {
    uint8_t line[64];                 /* the order */
    unsigned bytes, sent, taken;      /* `taken`: as acknowledged */
    unsigned number, kind, answers, lost;
    uint8_t frame[2];                 /* of the answer: its kind and its number */
    unsigned bits;
    int in;
} pc;
static void send(unsigned kind, uint64_t a, uint64_t b, uint64_t c)
{
    const uint64_t word[3] = {a, b, c};
    const unsigned words = (unsigned)ip_serial_words(kind), all = 8 + 8 * words;
    uint8_t frame[64] = {(uint8_t)kind, (uint8_t)++pc.number, (uint8_t)(8 * words)};
    memcpy(frame + 4, word, 8 * words);
    const uint32_t sum = ip_serial_sum(frame, all - 4);
    memcpy(frame + all - 4, &sum, 4);
    pc.kind = kind;
    pc.sent = pc.taken = pc.bytes = 0;
    pc.line[pc.bytes++] = 0xc0;
    for (unsigned bit = 0; bit < 8 * all; bit += 6) {
        unsigned six = 0;
        for (unsigned i = 0; i < 6 && bit + i < 8 * all; ++i) six |= (frame[(bit + i) / 8] >> (bit + i) % 8 & 1u) << i;
        pc.line[pc.bytes++] = (uint8_t)(0x80 | six);
    }
    pc.line[pc.bytes++] = 0xc1;
}
/** What it does between two exits: read all, and send as far ahead of the acknowledgement as the window lets it. */
static void talk(void)
{
    for (; board.port.out_next < board.port.out_count; ++board.port.out_next) {
        const uint8_t byte = board.port.out[board.port.out_next];
        if (byte >> 4 == 0xe) pc.taken += (byte - pc.taken) & 15;
        else if (byte == 0xc0) { pc.in = 1; pc.bits = 0; memset(pc.frame, 0, sizeof pc.frame); }
        else if (byte == 0xc1) pc.answers += pc.in && pc.frame[0] == (pc.kind | 0x80) && pc.frame[1] == (uint8_t)pc.number;
        else for (unsigned i = 0; i < 6; ++i, ++pc.bits) if (pc.bits < 16) pc.frame[pc.bits / 8] |= (byte >> i & 1) << pc.bits % 8;
    }
    board.port.out_next = board.port.out_count = 0;
    for (; pc.sent < pc.bytes && pc.sent - pc.taken < IpSerialWindow; ++pc.sent)
        if (board.port.in_count < sizeof board.port.in) board.port.in[board.port.in_count++] = pc.line[pc.sent];
        else ++pc.lost;
}
/** The guest runs, and the processor exits. */
static void step(void)
{
    ticks += Step;
    talk();
    ++one.exits;
    ip_serial_look(&one);
}
static int answered(void)
{
    const unsigned before = pc.answers;
    for (unsigned n = 0; n < 100000 && pc.answers == before; ++n) step();
    return pc.answers == before + 1;
}
static void fresh(uint64_t closing)
{
    memset(&board, 0, sizeof board);
    memset(&one, 0, sizeof one);
    memset(&pc, 0, sizeof pc);
    board.cpus = 2;
    board.smp = smp;
    board.track = &track;
    board.clock.hz = Hz;
    smp[0].state = smp[1].state = IpSmpGuest;
    one.vmcb[0x070] = 0x60; /* INTR */
    slow = closing;
    ticks = 0ull - 50000;   /* it wraps */
    stood = lines = 0;
}

static const struct { uint8_t kind; uint64_t word[3]; } closes[] = {
    {IpSerialRegisters, {1}}, {IpSerialProcesses, {0}}, {IpSerialArm, {0x1000, 0x2000, 3}}, {IpSerialAgain, {0}}, {IpSerialDisarm, {0}},
    {IpSerialWatch, {0x1000, 0}}, {IpSerialTrack, {1}}, {IpSerialUntrack, {0}}, {IpSerialUnwatch, {0}}, {IpSerialPart, {0x1000, 0, 0x1000}},
    {IpSerialFrames, {0x1000, 1}}, {IpSerialHello, {0}}};
enum { Closes = sizeof closes / sizeof closes[0] };

/** Orders without a break, each kind alone and then all in turn. */
static int check_half(void)
{
    for (unsigned kind = 0; kind <= Closes; ++kind) {
        fresh(20000);
        send(IpSerialHello, 0, 0, 0);
        CHECK(answered() && board.line.session.on);
        const uint64_t begin = ticks, before = stood;
        for (unsigned n = 0; n < 60; ++n) {
            const unsigned k = kind < Closes ? kind : n % Closes;
            send(closes[k].kind, closes[k].word[0], closes[k].word[1], closes[k].word[2]);
            CHECK(answered());
        }
        CHECK(stood - before >= 60 * slow && 2 * (stood - before) <= ticks - begin + 2 * slow);
        CHECK(4 * (stood - before) > ticks - begin); /* and the pause is no longer than that */
        CHECK(!pc.lost && !board.line.session.damaged);
    }
    return 0;
}
/** The pause takes nothing from anybody but the time of the next order. */
static int check_rests(void)
{
    fresh(20000);
    send(IpSerialHello, 0, 0, 0);
    CHECK(answered());
    /* The answer goes out in the pause, and what comes in it is taken behind it, as a whole. */
    CHECK(ip_serial_rests(&board.line, ticks));
    const uint64_t rests = board.line.rests, bytes = board.heard.bytes;
    send(IpSerialProcessors, 0, 0, 0);
    while (ip_serial_rests(&board.line, ticks + Step)) {
        step();
        CHECK(board.heard.bytes == bytes);
    }
    CHECK(ticks < rests && answered() && ticks >= rests && ticks - rests < 100 * Step);
    /* An order that closes nothing has next to none. */
    CHECK(!ip_serial_rests(&board.line, ticks) && stood == slow);
    /* So has the end of a session, and the line waits for the next knock behind it. A look that is left out for the
     * pause is none that another processor's line has cost. */
    const uint64_t looks = board.heard.looks;
    send(IpSerialRegisters, 1, 0, 0);
    CHECK(answered());
    send(IpSerialBye, 0, 0, 0);
    CHECK(answered()); /* it ends in the look that sends the last byte */
    CHECK(lines == 2 && !board.line.session.open && stood == 3 * slow && ip_serial_rests(&board.line, ticks));
    CHECK(board.line.rests - ticks <= slow + Step && board.heard.looks == looks);
    ticks += IP_SERIAL_LOOK;
    step();
    CHECK(!board.heard.busy && board.heard.looks == looks);
    ticks += 2 * slow;
    step();
    CHECK(board.heard.looks == looks + 1);
    send(IpSerialHello, 0, 0, 0);
    for (unsigned n = 0; n < 200 && !board.line.session.on; ++n) { ticks += IP_SERIAL_LOOK; step(); }
    CHECK(board.line.session.on && board.knocks == 2 && !pc.lost && !board.line.session.damaged);
    /* A session that ends by itself takes its sites down as well, in a look without any order. */
    while (ip_serial_waits(&board.line)) step();
    const uint64_t before = stood;
    ticks += IP_SERIAL_QUIET;
    step();
    CHECK(!board.line.session.open && stood == before + slow && ip_serial_rests(&board.line, ticks));
    return 0;
}

int main(void)
{
    if (check_half() || check_rests()) return 1;
    puts("ip_serial: whatever the PC orders, the machine runs for half of the time");
    return 0;
}
