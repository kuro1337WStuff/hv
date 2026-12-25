/* The orders of slot 37 (firmware/ip_orders.h): which requests are one, and what the session lets
 * through. Bits and constants are written out here, for the helper in the guest is another program.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_orders_test.c */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
#include "../../firmware/ip_orders.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)

static const uint64_t Sentinel = 0x4856523353454e54, Tag = 0x1234;

/* RCX as the wire has it: slot 63:58, the upper half of the sequence 57:47, the lower 46:36. */
static uint64_t request(unsigned slot, uint32_t seq, uint64_t data)
{
    return (uint64_t)slot << 58 | (uint64_t)(seq >> 11) << 47 | (uint64_t)(seq & 0x7ff) << 36 | data;
}
static StockHvSession session(uint32_t next)
{
    StockHvSession s;
    memset(&s, 0, sizeof s);
    s.valid = 1; s.tag = Tag; s.cpl = 3; s.cls = 0x10; s.next_seq = next;
    return s;
}

static int check_is(void)
{
    const uint64_t rcx = request(37, 2, 0);
    CHECK(ip_order_is(1, rcx, Sentinel, Tag));
    CHECK(!ip_order_is(0, rcx, Sentinel, Tag) && !ip_order_is(1, rcx, Sentinel + 1, Tag) && !ip_order_is(1, rcx, Sentinel, 0));
    for (unsigned slot = 0; slot < 64; ++slot) CHECK(ip_order_is(1, request(slot, 2, 0), Sentinel, Tag) == (slot == 37));
    return 0;
}

static int check_next(void)
{
    IpOrder o;
    StockHvSession s = session(2);
    /* order 4 (Count), site 2, level 1, processor 0x0123 */
    const uint64_t data = 4 | 2 << 4 | 1 << 6 | 0x0123 << 8;
    CHECK(ip_order_pack(IpOrderCount, 2, 1, 0x123) == data);
    CHECK(ip_order_next(&s, request(37, 2, data), Tag, 3, &o));
    CHECK(o.kind == IpOrderCount && o.site == 2 && o.cpl == 1 && o.index == 0x123 && s.next_seq == 3);
    CHECK(!ip_order_next(&s, request(37, 2, data), Tag, 3, &o) && s.next_seq == 3); /* the same again */
    CHECK(!ip_order_next(&s, request(37, 4, data), Tag, 3, &o) && s.next_seq == 3);
    CHECK(!ip_order_next(&s, request(37, 3, data), Tag + 1, 3, &o));
    CHECK(!ip_order_next(&s, request(37, 3, data), Tag, 0, &o));
    CHECK(!ip_order_next(&s, request(37, 3, 8), Tag, 3, &o)); /* the first number that is no order */
    CHECK(!ip_order_next(&s, request(37, 3, 15), Tag, 3, &o));
    for (unsigned bit = 24; bit < 36; ++bit) CHECK(!ip_order_next(&s, request(37, 3, UINT64_C(1) << bit), Tag, 3, &o));
    s.cls = 1;
    CHECK(!ip_order_next(&s, request(37, 3, 0), Tag, 3, &o));
    s.cls = 0x10; s.valid = 0;
    CHECK(!ip_order_next(&s, request(37, 3, 0), Tag, 3, &o) && s.next_seq == 3);
    s.valid = 1;
    CHECK(ip_order_next(&s, request(37, 3, 6 | 0xffff << 8), Tag, 3, &o) && o.kind == IpOrderWords && o.index == 0xffff);
    CHECK(ip_order_next(&s, request(37, 4, 7 | 3 << 4 | 2 << 8), Tag, 3, &o));
    CHECK(o.kind == IpOrderWaits && o.site == 3 && o.index == 2);
    /* Arm for a watched process, 1 in the place of the processor: not in an image that cannot watch one */
    CHECK(ip_order_next(&s, request(37, 5, 1 | 3 << 6 | 1 << 8), Tag, 3, &o) && o.kind == IpOrderArm);
    CHECK(!ip_order_views(&o, 1) && ip_order_views(&o, 0) && !strcmp(ip_order_views(&o, 0), "SITE NO VIEWS"));
    CHECK(ip_order_next(&s, request(37, 6, 1 | 3 << 6), Tag, 3, &o) && !ip_order_views(&o, 0) && !ip_order_views(&o, 1));
    s = session(0x3fffff); /* the last number of 22 bits, and none behind it */
    CHECK(ip_order_next(&s, request(37, 0x3fffff, 0), Tag, 3, &o) && s.next_seq == 0x400000);
    CHECK(!ip_order_next(&s, request(37, 0, 0), Tag, 3, &o));
    return 0;
}

static int check_answers(void)
{
    uint64_t part[2];
    char text[17] = {0};
    IpDebugRecord r;
    static const char *const names[] = {"SITE ADDRESS", "SITE PROCESS", "SITE PRIVILEGE", "SITE TWICE", "SITE LIST FULL",
                                        "SITE NO DECODE", "SITE NOT ARMED", "SITE PROCESSOR", "0123456789ABCDEF"};
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i) {
        ip_order_name(names[i], part);
        memcpy(text, part, 16);
        CHECK(!strcmp(text, names[i]));
    }
    ip_order_name("0123456789ABCDEFG", part);
    memcpy(text, part, 16);
    CHECK(!strcmp(text, "0123456789ABCDEF"));
    /* What the helper reads by the number of a word. */
    CHECK(offsetof(IpDebugRecord, tsc) == 0 && offsetof(IpDebugRecord, rip) == 8 && offsetof(IpDebugRecord, rflags) == 16);
    CHECK(offsetof(IpDebugRecord, cr3) == 24 && offsetof(IpDebugRecord, reg) == 32 && offsetof(IpDebugRecord, stack) == 160);
    CHECK(offsetof(IpDebugRecord, cpu) == 192 && offsetof(IpDebugRecord, state) == 196);
    CHECK(offsetof(IpDebugRecord, site) == 200 && offsetof(IpDebugRecord, cpl) == 201 && offsetof(IpDebugRecord, words) == 202);
    CHECK(offsetof(IpDebugRecord, id) == 204 && sizeof r == 208);
    for (unsigned i = 0; i < 26; ++i) ((uint64_t *)&r)[i] = 100 + i;
    for (unsigned i = 0; i < 26; ++i) CHECK(ip_order_word(&r, i) == 100 + i);
    CHECK(!ip_order_word(&r, 26) && !ip_order_word(&r, 0xffff));
    return 0;
}

/* The two sides against each other, as ip_exit_wire() asks them: the order first, then the wire. */
static StockHvSession there;
static StockHvStats stats;
static IpOrder last;
static const char *refuse;
static int mute;
static void answer(IpOrderCall *c)
{
    if (mute) return;
    if (!ip_order_is(c->rax, c->rcx, c->r10, c->r11)) {
        UINT64 rax = c->rax, rcx = c->rcx, rdx = c->rdx, r8 = c->r8, r10 = c->r10, r11 = c->r11;
        (void)stock_wire_dispatch(&rax, &rcx, &rdx, &r8, &r10, &r11, 3, &there, &stats, 0);
        c->rax = rax; c->r10 = r10;
        return;
    }
    if (!ip_order_next(&there, c->rcx, c->r11, 3, &last)) { c->r10 = 0x4856523352454a54; return; }
    c->r10 = 0x4856523341435054;
    c->rax = refuse != 0;
    if (refuse) { uint64_t part[2]; ip_order_name(refuse, part); c->rdx = part[0]; c->r8 = part[1]; }
    else { c->rdx += 5; c->r8 += 6; c->r9 = 7; }
}
static int check_client(void)
{
    IpOrderClient me = {answer, 0x77, 0};
    IpOrderCall c;
    char text[17];
    stats.exits = 99;
    CHECK(ip_order_send(&me, &c, IpOrderAsk, 0, 0, 0, 0, 0) == IpOrderRejected); /* no session yet */
    CHECK(ip_order_open(&me, &c) == IpOrderDone && c.rax == 99);
    CHECK(ip_order_send(&me, &c, IpOrderArm, 1, 3, 9, 100, 200) == IpOrderDone);
    CHECK(last.kind == IpOrderArm && last.site == 1 && last.cpl == 3 && last.index == 9);
    CHECK(c.rdx == 105 && c.r8 == 206 && c.r9 == 7);
    refuse = "SITE LIST FULL";
    CHECK(ip_order_send(&me, &c, IpOrderDisarm, 0, 0, 0, 0, 0) == IpOrderRefused);
    ip_order_text(&c, text);
    CHECK(!strcmp(text, "SITE LIST FULL"));
    refuse = 0;
    CHECK(ip_order_send(&me, &c, IpOrderTake, 0, 0, 0, 0, 0) == IpOrderDone); /* a refused order had its turn */
    mute = 1;
    CHECK(ip_order_send(&me, &c, IpOrderTake, 0, 0, 0, 0, 0) == IpOrderNobody);
    mute = 0;
    CHECK(ip_order_send(&me, &c, IpOrderTake, 0, 0, 0, 0, 0) == IpOrderDone); /* and one without an answer has not */
    CHECK(ip_order_close(&me, &c) == IpOrderDone && !there.valid);
    CHECK(ip_order_send(&me, &c, IpOrderTake, 0, 0, 0, 0, 0) == IpOrderRejected);
    return 0;
}

int main(void)
{
    if (check_is() || check_next() || check_answers() || check_client()) return 1;
    puts("ip_orders: slot, session, sequence, names and the words of a record are as the header says");
    return 0;
}
