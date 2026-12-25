/** @file Host test of firmware/ip_shut_moves.h: writes that would change a bus number, the base of
 * configuration space, and sleep, with one and two PM1 control blocks. The FADT's numbers of the
 * first machine are the bench's (trial 447): port 444h, two bytes, no PM1b.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_shut_moves_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_shut_moves.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- bus numbers ---- */
/** Every write of 1, 2 and 4 bytes near the register, against a bridge kept as bytes. */
static void check_buses(void)
{
    enum { Buses = 0x40020200 }; /* 1Bh is the latency timer and no bus number */
    for (uint32_t bytes = 1; bytes <= 4; bytes *= 2)
        for (uint32_t offset = 0x10; offset + bytes <= 0x20; ++offset)
            for (uint32_t changed = 0; changed < bytes; ++changed) {
                uint8_t reg[0x20] = {0};
                uint32_t value = 0;
                for (unsigned i = 0; i < 4; ++i) reg[0x18 + i] = (uint8_t)((uint32_t)Buses >> 8 * i);
                for (uint32_t i = 0; i < bytes; ++i) value |= (uint32_t)reg[offset + i] << 8 * i;
                CHECK(!ip_shut_bus_write(offset, bytes, value, Buses, Buses)); /* what it holds */
                const uint32_t at = offset + changed;
                CHECK(!ip_shut_bus_write(offset, bytes, value ^ 0x80u << 8 * changed, Buses, Buses) == !(at >= 0x18 && at <= 0x1a));
            }
    CHECK(is(ip_shut_bus_write(0x18, 4, 0x40030300, Buses, Buses), "LINK BUSES MOVED"));
    CHECK(!ip_shut_bus_write(0x118, 4, 0, Buses, Buses)); /* extended space, not the header */
    CHECK(!ip_shut_bus_write(0x18, 1, 0xffffff00, Buses, Buses)); /* what is above the width is not written */

    CHECK(!ip_shut_store_fits(0x18, 4) && !ip_shut_store_fits(0x1a, 2) && !ip_shut_store_fits(0x1b, 1));
    CHECK(is(ip_shut_store_fits(0x18, 8), "PCI STORE FORM") && is(ip_shut_store_fits(0x1a, 4), "PCI STORE FORM"));
    CHECK(is(ip_shut_store_fits(0x1b, 2), "PCI STORE FORM"));
}

/** A bridge that was reset, at every point of the way back: each byte that is written is the one of the
 * start, the one that the register holds, or another. */
static void check_bus_reset(void)
{
    enum { First = 0x40050201, Other = 0x91 };
    static const uint32_t now[] = {0, 0x01, 0x0200, 0x050000, 0x050200, First};
    for (unsigned k = 0; k < sizeof now / sizeof now[0]; ++k)
        for (uint32_t bytes = 1; bytes <= 4; bytes *= 2)
            for (uint32_t offset = 0x15; offset + bytes <= 0x1e; ++offset)
                for (unsigned pick = 0; pick < 81; ++pick) {
                    uint32_t value = 0, moved = 0;
                    for (uint32_t i = 0, p = pick; i < bytes; ++i, p /= 3) {
                        const uint32_t n = offset + i - 0x18, from = p % 3 ? now[k] : First;
                        value |= (p % 3 == 2 || n > 3 ? Other : from >> 8 * n & 0xff) << 8 * i;
                        if (p % 3 == 2 && n < 3) moved = 1;
                    }
                    const char *why = ip_shut_bus_write(offset, bytes, value, now[k], First);
                    CHECK(moved ? is(why, "LINK BUSES MOVED") : !why);
                }
    CHECK(is(ip_shut_bus_write(0x18, 4, 0, First, First), "LINK BUSES MOVED")); /* 0 only behind a reset */
    /* The bridge does not answer: ones are not what it holds, unless they are what it held. */
    CHECK(!ip_shut_bus_write(0x18, 4, First, 0xffffffffu, First));
    CHECK(is(ip_shut_bus_write(0x18, 4, 0xffffffffu, 0xffffffffu, First), "LINK BUSES MOVED"));
    CHECK(is(ip_shut_bus_write(0x19, 1, 0xff, 0xffffffffu, First), "LINK BUSES MOVED"));
    CHECK(!ip_shut_bus_write(0x1a, 1, 0xff, 0xffffffffu, 0x40ff0201) && !ip_shut_bus_write(0x1a, 1, 0xff, 0, 0x40ff0201));
}

/** The same by CF8h and CFCh, with every width at every port from which it reaches CFCh to CFFh. */
static void check_bus_ports(void)
{
    enum { Buses = 0x40020200 };
    const uint32_t bridge = 0x80008800u;
    for (uint32_t bytes = 1; bytes <= 4; bytes *= 2)
        for (uint32_t port = 0xcfd - bytes; port < 0xd00; ++port)
            for (uint32_t changed = 0; changed < bytes; ++changed) {
                uint32_t value = 0;
                for (uint32_t i = 0; i < bytes; ++i)
                    if (port + i - 0xcfc < 4) value |= ((uint32_t)Buses >> 8 * (port + i - 0xcfc) & 0xff) << 8 * i;
                const uint32_t other = value ^ 0x80u << 8 * changed;
                CHECK(!ip_shut_port_write(bridge | 0x18, port, bytes, value, Buses, Buses));
                CHECK(!ip_shut_port_write(bridge | 0x18, port, bytes, value, 0, Buses)); /* behind a reset */
                CHECK(!ip_shut_port_write(bridge | 0x18, port, bytes, other, Buses, Buses) == !(port + changed - 0xcfc < 3));
                CHECK(!ip_shut_port_write(bridge | 0x18, port, bytes, other, 0, Buses) == !(port + changed - 0xcfc < 3));
                CHECK(!ip_shut_port_write(bridge | 0x1c, port, bytes, other, Buses, Buses));
            }
    /* Bits 27:24 may be ignored, and bits 1:0 are reserved (PPR p. 42). */
    CHECK(is(ip_shut_port_write(bridge | 0x01000018, 0xcfc, 4, 0x40030300, Buses, Buses), "LINK BUSES MOVED"));
    CHECK(is(ip_shut_port_write(bridge | 0x1b, 0xcfc, 1, 1, Buses, Buses), "LINK BUSES MOVED"));
}

/* ---- C001_0058h ---- */
static void entry(uint8_t *at, uint64_t base, unsigned segment, unsigned first, unsigned last)
{
    memset(at, 0, 16);
    for (unsigned i = 0; i < 8; ++i) at[i] = (uint8_t)(base >> 8 * i);
    at[8] = (uint8_t)segment;
    at[9] = (uint8_t)(segment >> 8);
    at[10] = (uint8_t)first;
    at[11] = (uint8_t)last;
}
static void check_base(void)
{
    uint8_t mcfg[44 + 3 * 16] = {0};
    entry(mcfg + 44, 0xe0000000u, 0x100, 0, 0xff);
    entry(mcfg + 60, 0xd0000000u, 0, 0, 0x3f);
    entry(mcfg + 76, 0xe0000000u, 0, 0, 0x7f);
    CHECK(ip_shut_mcfg_buses(mcfg, sizeof mcfg, 0xe0000000u) == 128);
    CHECK(ip_shut_mcfg_buses(mcfg, sizeof mcfg, 0xd0000000u) == 64);
    CHECK(!ip_shut_mcfg_buses(mcfg, sizeof mcfg - 1, 0xe0000000u) && !ip_shut_mcfg_buses(mcfg, 43, 0xe0000000u));
    CHECK(!ip_shut_mcfg_buses(mcfg, sizeof mcfg, 0xc0000000u));
    mcfg[76 + 10] = 1;
    CHECK(!ip_shut_mcfg_buses(mcfg, sizeof mcfg, 0xe0000000u));

    const uint64_t on = 0xe0000000u | 7 << 2 | 1; /* 128 buses */
    CHECK(!ip_shut_base(0, on, on, 0xe0000000u, 128));
    CHECK(is(ip_shut_base(0, on, on, 0xe0000000u, 256), "LINK BASE"));
    CHECK(is(ip_shut_base(0, on, on, 0xd0000000u, 128), "LINK BASE"));
    CHECK(!ip_shut_base(0, 0, 0, 0xe0000000u, 128)); /* the bench: not enabled, and no refusal */
    CHECK(!ip_shut_base(0, on & ~UINT64_C(1), on & ~UINT64_C(1), 0xd0000000u, 1));
    CHECK(is(ip_shut_base(0, on, 0, 0xe0000000u, 128), "LINK BASE")); /* two processors differ */
    CHECK(is(ip_shut_base(0, 0, 2, 0xe0000000u, 128), "LINK BASE"));
    CHECK(is(ip_shut_base(1, 0, 0, 0xe0000000u, 128), "LINK BASE"));
    const uint64_t segments = 0xe0000000u | 9 << 2 | 1; /* two segments of 256 buses, not 512 */
    CHECK(!ip_shut_base(0, segments, segments, 0xe0000000u, 256));

    CHECK(!ip_shut_base_write(on, on) && is(ip_shut_base_write(on, on ^ 1), "LINK BASE MOVED"));
    CHECK(is(ip_shut_base_write(0, UINT64_C(1) << 47), "LINK BASE MOVED"));
}

/* ---- sleep ---- */
static IpLinkSleep machine(uint64_t second)
{
    IpLinkSleep m = {0};
    m.control[0].space = 1;
    m.control[0].address = 0x444;
    m.control[1].space = second ? 1 : 0xff;
    m.control[1].address = second;
    m.bytes = 2;
    m.facs = 0xdf72000;
    return m;
}
static StockIoio out(uint32_t port, uint32_t bytes)
{
    StockIoio io = {0};
    io.port = (uint16_t)port;
    io.bytes = (uint8_t)bytes;
    return io;
}
static void check_offer(void)
{
    IpShutSleep s = {0};
    IpLinkSleep m = machine(0);
    CHECK(!ip_shut_sleep(0, &m, &s) && s.blocks == 1 && s.port[0] == 0x444 && s.tables == 1 && s.facs[0] == 0xdf72000);
    memset(&s, 0, sizeof s);
    m = machine(0x844);
    CHECK(!ip_shut_sleep(0, &m, &s) && s.blocks == 2 && s.port[1] == 0x844);
#define REFUSES(change) do { m = machine(0x844); change; memset(&s, 0, sizeof s); \
        CHECK(is(ip_shut_sleep(0, &m, &s), "LINK SLEEP") && #change[0]); } while (0)
    REFUSES(m.reduced = 1);
    REFUSES(m.s4bios = 1);
    REFUSES(m.facs_stop = "NO FACS");
    REFUSES(m.bytes = 1);
    REFUSES(m.control[0].space = 0);
    REFUSES(m.control[0].space = 0xff);
    REFUSES(m.control[1].space = 0);
    REFUSES(m.control[0].address = 0xffff); /* its upper byte is behind the last port */
    REFUSES(m.facs += 0xfc1);
    m = machine(0);
    CHECK(is(ip_shut_sleep("FADT TOO SHORT", &m, &s), "LINK SLEEP"));
}
/** The field at 36 of the FADT beside the one at 132. */
static void check_second(void)
{
    uint8_t good[64] = {'F', 'A', 'C', 'S', 64};
    IpShutSleep s = {0};
    IpLinkSleep m = machine(0);
    CHECK(!ip_shut_sleep(0, &m, &s));
    CHECK(!ip_shut_sleep_second(0, 0, &s) && !ip_shut_sleep_second(0xdf72000, good, &s) && s.tables == 1);
    CHECK(!ip_shut_sleep_second(0xdf72040, good, &s) && s.tables == 2 && s.facs[0] == 0xdf72000 && s.facs[1] == 0xdf72040);
    for (unsigned i = 0; i < 4; ++i) {
        static const struct { uint8_t at, value; } change[] = {{0, 'X'}, {3, 'P'}, {4, 63}, {20, 1}};
        uint8_t bad[64];
        memcpy(bad, good, sizeof bad);
        bad[change[i].at] = change[i].value;
        s.tables = 1;
        CHECK(is(ip_shut_sleep_second(0x1000, bad, &s), "LINK SLEEP") && s.tables == 1);
    }
    CHECK(is(ip_shut_sleep_second(0x1000, 0, &s), "LINK SLEEP")); /* it cannot be read */
    CHECK(is(ip_shut_sleep_second(0x1fc1, good, &s), "LINK SLEEP") && !ip_shut_sleep_second(0x1fc0, good, &s));
}
static void check_ports(void)
{
    static uint8_t map[0x3000];
    IpShutSleep s = {0};
    IpLinkSleep m = machine(0x847);
    unsigned set = 0;
    CHECK(!ip_shut_sleep(0, &m, &s));
    ip_shut_sleep_iopm(map, &s);
    for (uint32_t port = 0; port < 0x10000; ++port) set += map[port >> 3] >> (port & 7) & 1;
    CHECK(set == 2 && (map[0x445 >> 3] >> 5 & 1) && (map[0x848 >> 3] & 1));
    CHECK(ip_shut_sleep_block(&s, 0x444, 2) == 0 && ip_shut_sleep_block(&s, 0x445, 1) == 0);
    CHECK(ip_shut_sleep_block(&s, 0x442, 4) == 0 && ip_shut_sleep_block(&s, 0x847, 2) == 1);
    CHECK(ip_shut_sleep_block(&s, 0x444, 1) == 2 && ip_shut_sleep_block(&s, 0x446, 2) == 2 && ip_shut_sleep_block(&s, 0x441, 4) == 2);
}
static void check_writes(void)
{
    IpShutSleep s = {0};
    IpLinkSleep m = machine(0);
    CHECK(!ip_shut_sleep(0, &m, &s));
    StockIoio io = out(0x444, 2);
    CHECK(ip_shut_pm1(&s, 0, &io, 0x1c01) == IpShutCarry && !s.asked[0]); /* SLP_TYP without SLP_EN */
    CHECK(ip_shut_pm1(&s, 0, &io, 0x20001c01) == IpShutCarry);            /* bits of EAX that are not written */
    io.in = 1; CHECK(ip_shut_pm1(&s, 0, &io, 0x3c01) == IpShutCarry); io.in = 0;
    CHECK(!s.asked[0]);
    CHECK(ip_shut_pm1(&s, 0, &io, 0xabcd3c01) == IpShutSleeps);
    CHECK(s.asked[0] == (IP_SHUT_ASKED | INT64_C(2) << 48 | INT64_C(0x444) << 32 | 0x3c01));
    s.asked[0] = 0;
    io = out(0x445, 1); /* the byte that has SLP_EN */
    CHECK(ip_shut_pm1(&s, 0, &io, 0x1c) == IpShutCarry && ip_shut_pm1(&s, 0, &io, 0x3c) == IpShutSleeps);
    CHECK(s.asked[0] == (IP_SHUT_ASKED | INT64_C(1) << 48 | INT64_C(0x445) << 32 | 0x3c));
    s.asked[0] = 0;
    io = out(0x442, 4); /* the word is the upper half */
    CHECK(ip_shut_pm1(&s, 0, &io, 0x00002000) == IpShutCarry && ip_shut_pm1(&s, 0, &io, 0x20000000) == IpShutSleeps);

    memset(&s, 0, sizeof s);
    m = machine(0x844);
    CHECK(!ip_shut_sleep(0, &m, &s));
    const StockIoio a = out(0x444, 2), b = out(0x844, 2);
    CHECK(ip_shut_pm1(&s, 0, &a, 0x3401) == IpShutKept && ip_shut_pm1(&s, 0, &a, 0x3801) == IpShutKept);
    CHECK(ip_shut_pm1(&s, 1, &b, 0x1000) == IpShutCarry); /* no sleep in the second yet */
    CHECK(ip_shut_pm1(&s, 1, &b, 0x3001) == IpShutSleeps && (uint32_t)s.asked[0] == 0x3801 && (uint32_t)s.asked[1] == 0x3001);
    s.asked[0] = s.asked[1] = 0; /* in the other order */
    CHECK(ip_shut_pm1(&s, 1, &b, 0x3001) == IpShutKept && ip_shut_pm1(&s, 0, &a, 0x3801) == IpShutSleeps);
}
/** C001_0050h to 54h (PPR p. 208): address in 31:0, mask in 55:32, configuration 61, write 62. */
static void check_traps(void)
{
    const uint64_t whole = UINT64_C(0xffffff) << 32, write = UINT64_C(1) << 62;
    const IpShutSleep one = {1, {0x444}}, two = {2, {0x444, 0x544}};
    uint64_t trap[5] = {0, 0, write | whole | 0x445, 0, 1 << 15 | 1 << 5};
    for (uint32_t port = 0x440; port < 0x44a; ++port) { /* four bytes from 442h on reach 445h */
        trap[2] = write | whole | port;
        CHECK(!ip_shut_sleep_trapped(trap, &one) == !(port >= 0x442 && port <= 0x445));
    }
    trap[2] = write | whole | 0x545;
    CHECK(!ip_shut_sleep_trapped(trap, &one) && is(ip_shut_sleep_trapped(trap, &two), "LINK SLEEP"));
    trap[2] = write | (whole & ~(UINT64_C(0xff) << 32)) | 0x400; /* the low byte is masked */
    CHECK(is(ip_shut_sleep_trapped(trap, &one), "LINK SLEEP"));
    trap[2] = UINT64_C(1) << 63 | whole | 0x445;                 /* a trap for reads: they exit too */
    CHECK(is(ip_shut_sleep_trapped(trap, &one), "LINK SLEEP"));
    trap[2] = whole | 0x445;
    CHECK(!ip_shut_sleep_trapped(trap, &one));                   /* neither reads nor writes */
    trap[2] = write | UINT64_C(1) << 61 | whole | 0x445;
    CHECK(!ip_shut_sleep_trapped(trap, &one));                   /* a configuration access */
    trap[2] = write | whole | 0x445;
    trap[4] = 1 << 15 | 1 << 3;
    CHECK(!ip_shut_sleep_trapped(trap, &one));                   /* another one is on */
    trap[4] = 1 << 5;
    CHECK(!ip_shut_sleep_trapped(trap, &one));                   /* all are off */
}
static void check_running(void)
{
    static const struct { IpSmpState state; int runs; } row[] = {
        {IpSmpForeign, 0}, {IpSmpInited, 0}, {IpSmpStarting, 0}, {IpSmpGuest, 1}, {IpSmpLeaving, 1},
        {IpSmpReady, 0}, {IpSmpReset, 0}, {IpSmpStopped, 0}};
    static IpSmpCpu cpu[4];
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i)
        for (uint32_t n = 0; n < 4; ++n) {
            memset(cpu, 0, sizeof cpu);
            cpu[n].state = row[i].state;
            CHECK(ip_shut_running(cpu, 4, 1) == (row[i].runs && n != 1 ? n : 4));
            cpu[n].inside = 1; /* in whatever state */
            CHECK(ip_shut_running(cpu, 4, 1) == (n != 1 ? n : 4));
        }
}
static void check_vectors(void)
{
    uint8_t facs[64] = {'F', 'A', 'C', 'S', 64};
    CHECK(!ip_shut_wakes(facs));
    for (unsigned i = 0; i < 64; ++i) { /* any byte of either vector, and no other one */
        const uint8_t kept = facs[i];
        facs[i] = (uint8_t)(kept ^ 0x10);
        const int vector = (i >= 12 && i < 16) || (i >= 24 && i < 32);
        CHECK(vector ? is(ip_shut_wakes(facs), "LINK SLEEP ASKED") : !ip_shut_wakes(facs));
        facs[i] = kept;
    }
}

int main(void)
{
    check_buses();
    check_bus_reset();
    check_bus_ports();
    check_base();
    check_offer();
    check_second();
    check_ports();
    check_writes();
    check_traps();
    check_running();
    check_vectors();
    if (failures) return 1;
    puts("ip_shut_moves: all checks passed");
    return 0;
}
