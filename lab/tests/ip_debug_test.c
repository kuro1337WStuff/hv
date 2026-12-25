/** @file Host test of firmware/ip_debug.h: the list, the registers for every set of breakpoints
 * that a guest can have, whose a #DB is, and hits on a small processor that is written here.
 * Offsets, bits and rules come from AMD APM vol. 2 (24593 Rev. 3.46), physical pp. 517, 713, 728-729,
 * 857-861, 869, 871, 990, 994, 1004, 1017, 1019 and 1241, and not from the header.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_debug_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_debug.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)
enum { Rf = 1 << 16, If = 1 << 9 };
static const uint64_t Process = 0x1ad000, Other = 0x2be000, Site = 0x7ff612345678;
static __declspec(align(4096)) uint8_t vmcb[4096], kept[4096];

static void put(unsigned at, uint64_t v) { memcpy(vmcb + at, &v, 8); }
static uint64_t get(unsigned at) { uint64_t v; memcpy(&v, vmcb + at, 8); return v; }
static uint32_t get32(unsigned at) { uint32_t v; memcpy(&v, vmcb + at, 4); return v; }
static int is(const char *got, const char *want) { return got && want ? !strcmp(got, want) : got == want; }

/** A processor in the guest, 64-bit code at CPL 3, that has nothing armed. */
static void fresh(void)
{
    memset(vmcb, 0, sizeof vmcb);
    put(0x008, 1ull << 30 | (1ull << 1 | 1ull << 28 | 1ull << 31) << 32); /* #SX; NMI, MSR, shutdown */
    vmcb[0x4cb] = 3;
    put(0x410, 0x02fbull << 16 | 0x33); /* CS: L */
    put(0x4d0, 1 << 12 | 1 << 10 | 1 << 8);
    put(0x550, Process);
    put(0x560, 0x400);
    put(0x568, 0xffff0ff0);
    put(0x570, 2);
}

static int check_list(void)
{
    IpDebugList list = {0};
    unsigned at = 9;
    CHECK(is(ip_debug_arm(&list, Process, 3, 0x0000800000000000, &at), "SITE ADDRESS"));
    CHECK(is(ip_debug_arm(&list, Process, 3, 0xffff7fffffffffff, &at), "SITE ADDRESS"));
    CHECK(is(ip_debug_arm(&list, 0, 3, Site, &at), "SITE PROCESS"));
    CHECK(is(ip_debug_arm(&list, Process | 2, 3, Site, &at), "SITE PROCESS")); /* a PCID */
    CHECK(is(ip_debug_arm(&list, 1ull << 63 | Process, 3, Site, &at), "SITE PROCESS"));
    CHECK(is(ip_debug_arm(&list, Process, 4, Site, &at), "SITE PRIVILEGE"));
    CHECK(at == 9 && !list.number);
    CHECK(!ip_debug_disarm(&list, 0, IpDebugDownOrder) && !ip_debug_disarm(&list, 4, IpDebugDownOrder) && !list.number);
    CHECK(list.site[0].down == IpDebugUp);
    CHECK(!ip_debug_arm(&list, Process, 3, Site, &at) && at == 0 && list.number == 1);
    CHECK(list.site[0].process == Process && list.site[0].address == Site && list.site[0].cpl == 3 && list.site[0].armed == 1);
    CHECK(is(ip_debug_arm(&list, Process, 3, Site, &at), "SITE TWICE") && list.number == 1);
    CHECK(!ip_debug_arm(&list, Process, 0, Site, &at) && at == 1);
    CHECK(!ip_debug_arm(&list, Other, 3, Site, &at) && at == 2);
    CHECK(!ip_debug_arm(&list, Process, 0, 0xffff800000000000, &at) && at == 3 && list.number == 4);
    CHECK(is(ip_debug_arm(&list, Process, 3, 0x00007fffffffffff, &at), "SITE LIST FULL"));
    CHECK(ip_debug_disarm(&list, 1, IpDebugDownForeign) && !list.site[1].armed && list.number == 5);
    CHECK(!ip_debug_disarm(&list, 1, IpDebugDownOrder) && list.site[1].down == IpDebugDownForeign); /* the first reason stays */
    CHECK(!ip_debug_arm(&list, Process, 3, 0x00007fffffffffff, &at) && at == 1 && list.number == 6);
    CHECK(list.site[1].down == IpDebugUp && list.site[0].down == IpDebugUp);
    CHECK(is(ip_debug_down_name(IpDebugUp), "UP") && is(ip_debug_down_name(IpDebugDownOrder), "ORDER"));
    CHECK(is(ip_debug_down_name(IpDebugDownRepeated), "BREAKPOINT REPEATED") && is(ip_debug_down_name(IpDebugDownForeign), "FOREIGN HITS"));
    CHECK(is(ip_debug_down_name(IpDebugDownSession), "SESSION") && is(ip_debug_down_name(IpDebugDownView), "WATCH ENDED"));
    /* Only a paused site can be set again, and not where another one stands by now. */
    CHECK(is(ip_debug_rearm(&list, 0), "SITE NOT PAUSED") && is(ip_debug_rearm(&list, 4), "SITE NOT PAUSED") && list.number == 6);
    CHECK(ip_debug_disarm(&list, 2, IpDebugDownForeign) && is(ip_debug_rearm(&list, 2), "SITE NOT PAUSED"));
    CHECK(ip_debug_disarm(&list, 1, IpDebugDownRepeated) && list.number == 8 && !ip_debug_rearm(&list, 1));
    CHECK(list.site[1].armed && list.site[1].down == IpDebugUp && list.number == 9 && list.site[1].id == 9);
    CHECK(list.site[1].address == 0x00007fffffffffff && list.site[1].process == Process && list.site[1].cpl == 3);
    CHECK(ip_debug_disarm(&list, 1, IpDebugDownRepeated));
    /* It loses its place only when there is no other. */
    CHECK(!ip_debug_arm(&list, Other, 3, 0x2000, &at) && at == 2 && list.site[1].down == IpDebugDownRepeated);
    CHECK(!ip_debug_arm(&list, Other, 3, 0x1000, &at) && at == 1 && is(ip_debug_rearm(&list, 1), "SITE NOT PAUSED"));
    CHECK(ip_debug_disarm(&list, 0, IpDebugDownRepeated));
    list.site[1].process = Process; list.site[1].address = Site; /* as if another had taken the place in the program */
    CHECK(is(ip_debug_rearm(&list, 0), "SITE TWICE") && !list.site[0].armed && list.site[0].down == IpDebugDownRepeated);
    list.site[1].address = 0x1000;
    CHECK(!ip_debug_rearm(&list, 0));
    CHECK(ip_debug_disarm(&list, 0, IpDebugDownRepeated) && ip_debug_disarm(&list, 1, IpDebugDownRepeated));
    CHECK(!ip_debug_arm(&list, Other, 3, 0x3000, &at) && at == 0 && !ip_debug_rearm(&list, 1));
    list.number = 0x7fffffff;
    CHECK(ip_debug_disarm(&list, 0, IpDebugDownOrder) && list.number == 1); /* never 0: nothing was ever armed */
    return 0;
}

/** Counts belong to one arming: they outlive the site, and the next one in its place starts at 0. */
static int check_counts(void)
{
    IpDebugList list = {0};
    IpDebugCpu d = {0};
    IpDebugReal real = {0};
    unsigned at;
    CHECK(!ip_debug_arm(&list, Process, 3, Site, &at) && !ip_debug_arm(&list, Process, 3, Site + 1, &at));
    CHECK(list.site[0].id == 1 && list.site[1].id == 2);
    ip_debug_load(&d, &list, 0x400, &real);
    for (unsigned s = 0; s < 2; ++s) { d.counts[s].hits = 70 + s; d.counts[s].interrupted = 60 + s; d.counts[s].foreign = 50 + s; }
    d.hit = 3;
    CHECK(ip_debug_disarm(&list, 0, IpDebugDownOrder));
    ip_debug_load(&d, &list, 0x400, &real);
    CHECK(d.hit == 3);
    CHECK(d.counts[0].id == 1 && d.counts[0].hits == 70 && d.counts[0].interrupted == 60 && d.counts[0].foreign == 50);
    CHECK(!ip_debug_arm(&list, Process, 3, Site, &at) && at == 0); /* the same address again */
    ip_debug_load(&d, &list, 0x400, &real);
    CHECK(d.counts[0].id == 4 && !d.counts[0].hits && !d.counts[0].interrupted && !d.counts[0].foreign);
    CHECK(d.counts[1].id == 2 && d.counts[1].hits == 71 && d.counts[1].interrupted == 61 && d.counts[1].foreign == 51);
    /* The hit was one of the site before it, so its interrupt is none of the new one. */
    ip_debug_again(&d);
    CHECK(!d.counts[0].interrupted && d.counts[1].interrupted == 62);
    ip_debug_again(&d);
    CHECK(d.counts[1].interrupted == 62); /* once */
    d.hit = 2;
    ip_debug_init(&d, &real); /* an INIT changes no count, and nothing is resumed behind it */
    ip_debug_load(&d, &list, 0x400, &real);
    ip_debug_again(&d);
    CHECK(d.counts[1].hits == 71 && d.counts[1].interrupted == 62);
    return 0;
}

/** How often a site has had to wait. It is one time until it has a register again, however often the
 * list is loaded meanwhile, and a new site in its place begins at 0. */
static int check_waits(void)
{
    enum { All = 0x455, None = 0x400, Three = 0x415 }; /* L0-L3; nothing; L0-L2 */
    IpDebugList list = {0};
    IpDebugCpu d = {0};
    IpDebugReal real = {{0}, {0}};
    unsigned at;
    CHECK(!ip_debug_arm(&list, Process, 3, Site, &at));
    CHECK(!ip_debug_load(&d, &list, None, &real) && !d.waiting && !d.counts[0].waits);
    CHECK(ip_debug_load(&d, &list, All, &real) == 1 && d.waiting == 1 && d.counts[0].waits == 1);
    CHECK(!ip_debug_arm(&list, Process, 3, Site + 1, &at) && at == 1);
    CHECK(ip_debug_load(&d, &list, All, &real) == 3 && d.counts[0].waits == 1 && d.counts[1].waits == 1);
    CHECK(ip_debug_load(&d, &list, Three, &real) == 2 && d.slot[0] == 4 && d.counts[0].waits == 1 && d.counts[1].waits == 1);
    CHECK(!ip_debug_load(&d, &list, None, &real) && !d.waiting && d.counts[0].waits == 1 && d.counts[1].waits == 1);
    CHECK(ip_debug_load(&d, &list, All, &real) == 3 && d.counts[0].waits == 2 && d.counts[1].waits == 2);
    CHECK(ip_debug_disarm(&list, 0, IpDebugDownOrder));
    CHECK(ip_debug_load(&d, &list, All, &real) == 2 && d.counts[0].waits == 2); /* it can still be read */
    CHECK(!ip_debug_arm(&list, Process, 3, Site, &at) && at == 0);
    CHECK(ip_debug_load(&d, &list, None, &real) == 0 && !d.counts[0].waits && d.counts[1].waits == 2);
    /* Down and armed again between two entries: the new site waits for the first time. */
    CHECK(ip_debug_load(&d, &list, All, &real) == 3 && d.counts[0].waits == 1);
    CHECK(ip_debug_disarm(&list, 0, IpDebugDownOrder) && !ip_debug_arm(&list, Process, 3, Site, &at) && at == 0);
    CHECK(ip_debug_load(&d, &list, All, &real) == 3 && d.counts[0].waits == 1 && d.counts[1].waits == 3);
    return 0;
}

/** A site for the root of a watched process only (ip_view.h). Outside of it the site has no register,
 * waits for none, and keeps its counts. A site beside it does not notice the change. */
static int check_view(void)
{
    enum { All = 0x455, None = 0x400 }; /* L0-L3; nothing */
    IpDebugList list = {0};
    IpDebugCpu d = {0};
    IpDebugReal real = {{11, 12, 13, 14}, {21, 22, 23, 24}};
    unsigned at;
    CHECK(!ip_debug_arm(&list, Process, 3, Site, &at) && at == 0);
    list.site[0].view = 1;
    CHECK(ip_debug_stale(&d, list.number, None));
    CHECK(!ip_debug_load(&d, &list, None, &real) && !d.held && !d.watch && !d.slot[0] && real.dr[3] == 14);
    CHECK(!ip_debug_load(&d, &list, All, &real) && !d.waiting && !d.counts[0].waits);
    CHECK(!ip_debug_stale(&d, list.number, None));
    d.in = 1;
    CHECK(ip_debug_stale(&d, list.number, None) && !ip_debug_load(&d, &list, None, &real));
    CHECK(d.held == 8 && d.slot[0] == 4 && d.watch && real.dr[3] == Site && !real.mask[3]);
    CHECK(!ip_debug_stale(&d, list.number, None));
    d.counts[0].hits = 5;
    d.in = 0;
    CHECK(ip_debug_stale(&d, list.number, None) && !ip_debug_load(&d, &list, None, &real));
    CHECK(!d.held && !d.watch && real.dr[3] == 14 && real.mask[3] == 24);
    CHECK(d.counts[0].id == list.site[0].id && d.counts[0].hits == 5);
    CHECK(!ip_debug_arm(&list, Process, 3, Site + 1, &at) && at == 1);
    CHECK(!ip_debug_load(&d, &list, None, &real) && d.held == 8 && !d.slot[0] && d.slot[1] == 4 && real.dr[3] == Site + 1);
    d.in = 1;
    CHECK(ip_debug_stale(&d, list.number, None) && !ip_debug_load(&d, &list, None, &real));
    CHECK(d.held == 0xc && d.slot[0] == 3 && d.slot[1] == 4 && real.dr[2] == Site && real.dr[3] == Site + 1);
    /* Without such a site a change of the root is none of this file's affairs. */
    CHECK(ip_debug_disarm(&list, 0, IpDebugDownView) && !ip_debug_load(&d, &list, None, &real) && real.dr[2] == 13);
    d.in = 0;
    CHECK(!ip_debug_stale(&d, list.number, None));
    CHECK(!ip_debug_arm(&list, Process, 3, Site, &at) && at == 0 && !list.site[0].view);
    return 0;
}

/** Two processes with a site at the same address: a hit in one is no foreign one of the other. In a
 * third process both are foreign. */
static int check_shared(void)
{
    IpDebugList list = {0};
    IpDebugCpu d = {0};
    IpDebugReal real = {{0}, {0}};
    unsigned at, many, n;
    CHECK(!ip_debug_arm(&list, Process, 3, Site, &at) && !ip_debug_arm(&list, Other, 3, Site, &at) && at == 1);
    CHECK(!ip_debug_load(&d, &list, 0x400, &real));
    d.seen = 0xffff0ff0 | 1u << (d.slot[0] - 1) | 1u << (d.slot[1] - 1);
    for (n = 0; n < 0x10010; ++n) CHECK(!ip_debug_count(&d, ip_debug_judge(&d, Process, 3)));
    CHECK(d.counts[0].hits == n && !d.counts[0].foreign && !d.counts[1].hits && !d.counts[1].foreign && d.hit == 1);
    CHECK(!ip_debug_count(&d, ip_debug_judge(&d, Other, 3)) && d.counts[1].hits == 1 && d.hit == 2);
    d.seen |= 1; /* and one of the guest's own: it gets the #DB, and nothing is resumed */
    CHECK(!ip_debug_count(&d, ip_debug_judge(&d, Process, 3)) && d.counts[0].hits == n + 1 && !d.hit);
    for (n = 1; !(many = ip_debug_count(&d, ip_debug_judge(&d, Other + 0x1000, 3))); ++n) CHECK(n < 0x10000);
    CHECK(n == 0x10000 && many == 3 && d.counts[0].foreign == n && d.counts[1].foreign == n);
    return 0;
}

/** Records come out once each, in their order, whole, and across the wrap of the numbers. */
static int check_ring(void)
{
    static IpDebugRing ring;
    IpDebugRecord out, *record[IpDebugRecords], *late;
    long number[IpDebugRecords], state[IpDebugRecords], n;
    CHECK(!ip_debug_take(&ring, &out));
    ring.next = ring.read = 0x7fffffff - 5;
    for (unsigned round = 0; round < 3; ++round) {
        for (unsigned i = 0; i < IpDebugRecords; ++i) {
            record[i] = ip_debug_claim(&ring, &number[i]);
            CHECK(record[i] && !record[i]->state);
            for (unsigned k = 0; k < i; ++k) CHECK(record[k] != record[i]);
            record[i]->rip = 1000 * round + i;
        }
        CHECK(!ip_debug_claim(&ring, &n) && ring.lost == (long)round + 1);
        CHECK(!ip_debug_take(&ring, &out)); /* claimed, and not whole */
        for (unsigned i = 1; i < IpDebugRecords; ++i) state[i] = ip_debug_whole(record[i], number[i], i == 2 ? IpDebugGuestFirst : 0);
        CHECK(!ip_debug_take(&ring, &out)); /* the oldest is still being written */
        state[0] = ip_debug_whole(record[0], number[0], 0);
        ip_debug_mark(record[3], state[3]);
        for (unsigned i = 0; i < IpDebugRecords; ++i) {
            CHECK(ip_debug_take(&ring, &out) && out.rip == 1000 * round + i && !record[i]->state);
            CHECK((out.state & 7) == (i == 2 ? 6 : i == 3 ? 5 : 4));
        }
        CHECK(!ip_debug_take(&ring, &out));
        /* A mark that comes too late: for a free place, and for one that has another hit. */
        ip_debug_mark(record[0], state[0]);
        CHECK(!record[0]->state);
        late = ip_debug_claim(&ring, &n);
        CHECK(late);
        const long now = ip_debug_whole(late, n, 0);
        for (unsigned i = 0; i < IpDebugRecords; ++i) ip_debug_mark(record[i], state[i]);
        CHECK(late->state == now && ip_debug_take(&ring, &out) && (out.state & 7) == 4);
    }
    return 0;
}

static IpDebugList armed(unsigned sites)
{
    IpDebugList list = {0};
    unsigned at;
    for (unsigned s = 0; s < sites; ++s) (void)ip_debug_arm(&list, Process, 3, Site + 0x100 * s, &at);
    return list;
}

/** Every set of enable bits of the guest, before the arming and changed while armed, and one to
 * four sites. All fields of all four registers have a value of the guest. */
static int check_registers(void)
{
    static const uint64_t mine[4] = {0x1111, 0x2222, 0x3333, 0x4444};
    for (unsigned sites = 0; sites <= 4; ++sites)
        for (unsigned first = 0; first < 256; ++first)
            for (unsigned then = 0; then < 256; then += first % 16 == 3 ? 1 : 85) {
                const IpDebugList list = armed(sites), none = {0};
                IpDebugCpu d = {0};
                IpDebugReal real = {{0x1111, 0x2222, 0x3333, 0x4444}, {1, 2, 3, 4}};
                fresh();
                for (unsigned step = 0; step < 2; ++step) {
                    const uint64_t dr7 = 0x9d5b2700 | (step ? then : first); /* GD, LE, GE and every R/W and LEN */
                    const IpDebugCpu before = d;
                    unsigned used = 0, held = 0;
                    put(0x560, dr7);
                    if (ip_debug_stale(&d, list.number, dr7)) {
                        const unsigned waiting = ip_debug_load(&d, &list, dr7, &real);
                        CHECK(waiting == d.waiting);
                    }
                    CHECK(!ip_debug_stale(&d, list.number, dr7));
                    for (unsigned n = 0; n < 4; ++n) if ((step ? then : first) >> 2 * n & 3) used |= 1u << n;
                    /* Each site in one register that the guest does not use, as many as there are. */
                    uint64_t want = dr7;
                    for (unsigned s = 0; s < 4; ++s) {
                        if (!d.slot[s]) continue;
                        const unsigned n = d.slot[s] - 1u, was = before.slot[s];
                        CHECK(s < sites && n < 4 && !((used | held) >> n & 1));
                        if (was && !(used >> (was - 1) & 1)) CHECK(n == was - 1); /* no move without need */
                        if (!step) for (unsigned up = n + 1; up < 4; ++up) CHECK((used | held) >> up & 1);
                        held |= 1u << n;
                        CHECK(real.dr[n] == Site + 0x100 * s && real.mask[n] == 0);
                        want = (want & ~(0xfull << (16 + 4 * n)) & ~(3ull << 2 * n)) | 2ull << 2 * n;
                    }
                    unsigned free = 0, taken = 0;
                    for (unsigned n = 0; n < 4; ++n) { free += !(used >> n & 1); taken += held >> n & 1; }
                    CHECK(taken == (sites < free ? sites : free) && d.held == held);
                    for (unsigned s = 0; s < 4; ++s) CHECK((d.waiting >> s & 1) == (s < sites && !d.slot[s]));
                    for (unsigned n = 0; n < 4; ++n) {
                        CHECK(ip_debug_read(vmcb, &d, n) == mine[n] || !(held >> n & 1));
                        if (!(held >> n & 1)) CHECK(real.dr[n] == mine[n] && real.mask[n] == n + 1);
                        else CHECK(d.own.mask[n] == n + 1);
                    }
                    put(0x568, 0xffff4ff1); /* a step and B0 from before */
                    CHECK(!ip_debug_entry(vmcb, &d));
                    CHECK(get(0x560) == want && get(0x568) == (held ? 0xffff0ff0 : 0xffff4ff1));
                    CHECK(get32(0x004) == (held ? held * 0x10001u | 0x00f000f0u : sites ? 0x00a00000u : 0));
                    CHECK(get32(0x008) == (1u << 30 | (held ? 2u : 0)) && get32(0x00c) == 0x90000002u);
                    CHECK(!ip_debug_gate(vmcb, &d, &real));
                    CHECK(!ip_debug_exit(vmcb, &d, 0x7c, 0) && get(0x560) == dr7 && get(0x568) == 0xffff4ff1);
                    memcpy(kept, vmcb, sizeof vmcb);
                    CHECK(!ip_debug_exit(vmcb, &d, 0x7c, 0) && !memcmp(kept, vmcb, sizeof vmcb)); /* once */
                }
                /* Taken down: everything is as it was. */
                IpDebugList gone = none;
                gone.number = 77;
                CHECK(ip_debug_stale(&d, gone.number, get(0x560)) && !ip_debug_load(&d, &gone, get(0x560), &real));
                CHECK(!memcmp(real.dr, mine, sizeof mine) && real.mask[0] == 1 && real.mask[3] == 4);
                memcpy(kept, vmcb, sizeof vmcb);
                CHECK(!ip_debug_entry(vmcb, &d) && !get32(0x004) && get32(0x008) == 1u << 30);
                memset(kept + 4, 0, 4); kept[8] &= ~2;
                CHECK(!memcmp(kept, vmcb, sizeof vmcb));
            }
    return 0;
}

/** Without a site the VMCB is entered as it is, whatever is in it. */
static int check_nothing_armed(void)
{
    IpDebugCpu d = {0};
    IpDebugReal real = {{1, 2, 3, 4}, {0}};
    CHECK(!ip_debug_stale(&d, 0, 0xffff27ff));
    fresh();
    put(0x560, 0xffff27ff); put(0x568, 0xffffefff); put(0x570, Rf | If | 0x102); put(0x0a8, 0x80000020);
    memcpy(kept, vmcb, sizeof vmcb);
    CHECK(!ip_debug_entry(vmcb, &d) && !ip_debug_gate(vmcb, &d, &real) && !ip_debug_exit(vmcb, &d, 0x61, 5));
    CHECK(!memcmp(kept, vmcb, sizeof vmcb));
    return 0;
}

/** The gate names every way in which a held register would not hit. */
static int check_gate(void)
{
    const IpDebugList list = armed(2);
    for (unsigned broken = 0; broken < 8; ++broken) {
        IpDebugCpu d = {0};
        IpDebugReal real = {{0}, {0}};
        fresh();
        (void)ip_debug_load(&d, &list, get(0x560), &real);
        const unsigned n = d.slot[1] - 1u;
        (void)ip_debug_entry(vmcb, &d);
        switch (broken) {
        case 1: real.dr[n] = 0; break;                              /* an INIT */
        case 2: real.mask[n] = 0xfff; break;
        case 3: put(0x560, get(0x560) & ~(2ull << 2 * n)); break;
        case 4: put(0x560, get(0x560) | 1ull << (16 + 4 * n)); break; /* data writes */
        case 5: put(0x560, get(0x560) | 1ull << (18 + 4 * n)); break; /* two bytes */
        case 6: vmcb[0x008] &= ~2; break;
        case 7: d.held ^= 1u << n; break;
        }
        CHECK(is(ip_debug_gate(vmcb, &d, &real), broken ? "BREAKPOINT LOST" : 0));
    }
    return 0;
}

/** An INIT: DR0-DR3 are 0 and the masks are not (p. 966). */
static int check_init(void)
{
    const IpDebugList list = armed(1);
    IpDebugCpu d = {0};
    IpDebugReal real = {{1, 2, 3, 4}, {5, 6, 7, 8}};
    fresh();
    (void)ip_debug_load(&d, &list, get(0x560), &real);
    CHECK(d.held == 8 && real.dr[3] == Site && !real.mask[3]);
    put(0x568, 0xffff4ff0); put(0x578, Site);
    ip_debug_go_on(vmcb, &d, 7);
    (void)ip_debug_entry(vmcb, &d);
    memset(real.dr, 0, sizeof real.dr);
    ip_debug_init(&d, &real);
    /* The VMCB of the new start belongs to the guest alone, and no hit goes on in it. */
    fresh();
    put(0x560, 0x401); put(0x568, 0xffff0ff1); put(0x570, Rf | 2); put(0x578, Site);
    CHECK(!ip_debug_exit(vmcb, &d, 0x60, 7));
    CHECK(get(0x560) == 0x401 && get(0x568) == 0xffff0ff1 && get(0x570) == (Rf | 2));
    CHECK(real.mask[0] == 5 && real.mask[3] == 8 && !d.held && !d.watch && ip_debug_stale(&d, list.number, 0x400));
    (void)ip_debug_load(&d, &list, 0x400, &real);
    CHECK(real.dr[3] == Site && d.own.dr[3] == 0 && d.own.mask[3] == 8);
    (void)ip_debug_entry(vmcb, &d);
    CHECK(!ip_debug_gate(vmcb, &d, &real));
    return 0;
}

/** Whose is it, and what does the guest find in DR6? One site, in DR3; the guest has DR0. */
static int check_judge(void)
{
    static const struct {
        int line; uint64_t cr3; unsigned cpl; uint32_t seen, old; unsigned mine, foreign, guest; uint32_t after;
    } row[] = {
        {__LINE__, 0x1ad000, 3, 0xffff0ff8, 0xffff0ff0, 1, 0, 0, 0xffff0ff0},
        {__LINE__, 0x1ad000, 3, 0xffff0ff8, 0xffffeff7, 1, 0, 0, 0xffffeff7}, /* nothing of the guest's moves */
        {__LINE__, 0x1adfff, 3, 0xffff0ff8, 0xffff0ff0, 1, 0, 0, 0xffff0ff0}, /* a PCID */
        {__LINE__, 0x80000000001ad002, 3, 0xffff0ff8, 0xffff0ff0, 1, 0, 0, 0xffff0ff0}, /* 63 is no address */
        {__LINE__, 0x2be000, 3, 0xffff0ff8, 0xffff0ff0, 0, 1, 0, 0xffff0ff0},
        {__LINE__, 0x1ad000, 0, 0xffff0ff8, 0xffff0ff0, 0, 1, 0, 0xffff0ff0},
        {__LINE__, 0x1ad000, 3, 0xffff0ff1, 0xffff0ff0, 0, 0, 1, 0xffff0ff1},
        {__LINE__, 0x1ad000, 3, 0xffff0ff1, 0xffff4ff6, 0, 0, 1, 0xffff4ff1}, /* B3-B0 new, BS stays */
        {__LINE__, 0x1ad000, 3, 0xffff0ff9, 0xffff0ff0, 1, 0, 1, 0xffff0ff1}, /* both */
        {__LINE__, 0x2be000, 3, 0xffff0ff9, 0xffff0ff0, 0, 1, 1, 0xffff0ff1},
        {__LINE__, 0x1ad000, 3, 0xffff4ff0, 0xffff2ff1, 0, 0, 1, 0xffff6ff0}, /* a step */
        {__LINE__, 0x1ad000, 3, 0xffff4ff8, 0xffff0ff0, 1, 0, 1, 0xffff4ff0},
        {__LINE__, 0x1ad000, 0, 0xffff2ff0, 0xffff0ff0, 0, 0, 1, 0xffff2ff0}, /* general detect */
        {__LINE__, 0x1ad000, 3, 0xffff8ff0, 0xffff0ff0, 0, 0, 1, 0xffff8ff0}, /* a task switch */
        {__LINE__, 0x1ad000, 3, 0xffff07f0, 0xffff0ff0, 0, 0, 1, 0xffff07f0}, /* a bus lock */
        {__LINE__, 0x1ad000, 3, 0xffff4ff0, 0xffff07f0, 0, 0, 1, 0xffff47f0}, /* and an old one */
        {__LINE__, 0x1ad000, 3, 0xffff07f8, 0xffff0ff0, 1, 0, 1, 0xffff07f0}, /* beside a hit */
        {__LINE__, 0x2be000, 3, 0xffff07f8, 0xffff0ff0, 0, 1, 1, 0xffff07f0},
        {__LINE__, 0x1ad000, 3, 0xffff0ff0, 0xffff0ff0, 0, 0, 1, 0xffff0ff0}, /* no cause */
    };
    const IpDebugList list = armed(1);
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        IpDebugCpu d = {0};
        IpDebugReal real = {{0}, {0}};
        fresh();
        put(0x560, 0x2403);
        put(0x568, row[i].old);
        (void)ip_debug_load(&d, &list, 0x2403, &real);
        (void)ip_debug_entry(vmcb, &d);
        put(0x568, row[i].seen);
        put(0x560, get(0x560) & ~0x2000ull); /* as a handler would see it (p. 1004) */
        put(0x570, If | 2);
        (void)ip_debug_exit(vmcb, &d, 0x41, 7);
        const IpDebugVerdict v = ip_debug_judge(&d, row[i].cr3, row[i].cpl);
        if (v.mine != row[i].mine || v.foreign != row[i].foreign || v.guest != row[i].guest || get(0x568) != row[i].after) {
            printf("line %d: failed: mine %u, foreign %u, guest %u, DR6 %llX\n", row[i].line, v.mine, v.foreign, v.guest, get(0x568));
            return 1;
        }
        if (v.guest) ip_debug_give(vmcb, &d); else ip_debug_go_on(vmcb, &d, 7);
        CHECK(get(0x0a8) == (v.guest ? 0x80000301ull : 0) && get(0x570) == (If | 2u | (v.guest ? 0u : Rf)));
        CHECK(get(0x560) == (v.guest ? 0x403ull : 0x2403ull)); /* GD is cleared by the guest's own #DB only */
    }
    return 0;
}

/** MOV DR: names, widths and the bits that the processor decides. */
static int check_moves(void)
{
    static const struct { int line; uint32_t code; unsigned n; } row[] = {
        {__LINE__, 0x20, 8}, {__LINE__, 0x22, 8}, {__LINE__, 0x23, 3}, {__LINE__, 0x33, 3}, {__LINE__, 0x32, 8},
        {__LINE__, 0x24, 6}, {__LINE__, 0x26, 6}, {__LINE__, 0x34, 6}, {__LINE__, 0x36, 6},
        {__LINE__, 0x25, 7}, {__LINE__, 0x27, 7}, {__LINE__, 0x35, 7}, {__LINE__, 0x37, 7},
        {__LINE__, 0x28, 8}, {__LINE__, 0x3f, 8}, {__LINE__, 0x1f, 8}, {__LINE__, 0x43, 8}, {__LINE__, 0x47, 8},
    };
    const IpDebugList list = armed(1);
    IpDebugCpu d = {0};
    IpDebugReal real = {{0}, {0}};
    fresh();
    (void)ip_debug_load(&d, &list, 0x400, &real);
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i)
        if (ip_debug_register(&d, row[i].code) != row[i].n) { printf("line %d: failed\n", row[i].line); return 1; }
    ip_debug_write(vmcb, &d, 3, 0x123456789abcdef0, 0);
    CHECK(ip_debug_read(vmcb, &d, 3) == 0x123456789abcdef0 && real.dr[3] == Site);
    ip_debug_write(vmcb, &d, 6, 0, 0xffff0ff0);
    CHECK(get(0x568) == 0xffff0ff0 && ip_debug_read(vmcb, &d, 6) == 0xffff0ff0);
    CHECK(ip_debug_ask(7, 0xffffffff) == 0xffffdf00 && ip_debug_ask(6, 0xffffffff) == 0xffffffff);
    ip_debug_write(vmcb, &d, 7, 0xffffffff, 0xffff0700); /* 15:14 and 12:11 read as 0, bit 10 as 1 */
    CHECK(get(0x560) == 0xffff27ff && ip_debug_read(vmcb, &d, 7) == 0xffff27ff);
    ip_debug_write(vmcb, &d, 7, 0, 0x400);
    CHECK(get(0x560) == 0x400);
    put(0x410, 0x04fbull << 16 | 0x23); /* compatibility mode */
    CHECK(ip_debug_read(vmcb, &d, 3) == 0x9abcdef0 && ip_debug_width(vmcb, ~0ull) == 0xffffffff);
    /* An exit with GD: the #DB of general detect. */
    put(0x560, 0x2403); put(0x568, 0xffff4ff5); put(0x570, Rf | 2);
    CHECK(ip_debug_detect(vmcb, &d) && get(0x560) == 0x403 && get(0x568) == 0xffff6ff0);
    CHECK(get(0x0a8) == 0x80000301 && get(0x570) == 2 && !ip_debug_detect(vmcb, &d));
    return 0;
}

/* ---- a processor ----
 * One instruction at Site, which runs `rounds` times as a REP does, and one behind it. Before each
 * round come, in this order, an NMI, an interrupt and the breakpoint (Table 8-9, pp. 728-729). */
typedef struct {
    unsigned rounds, rcx;    /**< left */
    unsigned interrupt, nmi; /**< due when this many rounds have run; 9: never */
    unsigned runs, frame_rf[4], frames;
    int handler_rf;          /**< the guest's #DB handler returns with RF = 1 */
    IpDebugReal real;
} Model;
enum { Never = 9 };

/** An event is delivered, its handler runs, and IRET brings back the flags of the frame. */
static void frame(Model *m, uint64_t flags)
{
    if (m->frames < 4) m->frame_rf[m->frames] = (flags & Rf) != 0;
    ++m->frames;
}
/** VMRUN until the next exit. @return EXITCODE; 0x72 stands for the end of the program. */
static uint64_t run(Model *m)
{
    uint64_t flags = get(0x570), rip = get(0x578), dr6 = get(0x568), code = 0;
    int shadow = get32(0x068) & 1;
    const uint64_t event = get(0x0a8), dr7 = get(0x560);
    if (event >> 31 & 1) {
        frame(m, flags);
        if ((event & 0x7ff) == 0x301 && m->handler_rf) flags |= Rf;
    }
    while (!code) {
        const unsigned done = m->rounds - m->rcx;
        if (rip == Site && m->nmi <= done && !shadow) { m->nmi = Never; code = 0x61; break; }
        if (m->interrupt <= done && (flags & If) && !shadow) {
            if (get32(0x00c) & 1) { code = 0x60; break; }
            m->interrupt = Never;
            if (done && rip == Site) flags |= Rf; /* a REP that is interrupted (p. 713) */
            frame(m, flags);
            continue;
        }
        if (rip != Site) { code = 0x72; break; }
        if (!(flags & Rf) && !done) {
            unsigned hit = 0;
            for (unsigned n = 0; n < 4; ++n)
                if ((dr7 >> 2 * n & 3) && !(dr7 >> (16 + 4 * n) & 15) && m->real.dr[n] == Site) hit |= 1u << n;
            if (hit) {
                dr6 = (dr6 & ~0xfull) | hit;
                if (!(get32(0x008) & 2)) return 0; /* the guest would see it */
                code = 0x41;
                break;
            }
        }
        shadow = 0;
        if (--m->rcx) continue;
        ++m->runs;
        rip = Site + 1;
        flags &= ~(uint64_t)Rf;
    }
    put(0x570, flags); put(0x578, rip); put(0x568, dr6); put(0x070, code);
    put(0x068, (uint64_t)shadow); put(0x0a8, 0);
    return code;
}

typedef struct { unsigned hits, interrupted, exits; } Seen;
/** The host as ip_host.h does it. @param kick the NMI is the hypervisor's own, not the guest's.
 * @param down take the site down behind the first hit. */
static int drive(Model *m, uint64_t flags, int shadow, int guest_has_it, int kick, int down, Seen *seen)
{
    IpDebugList list = armed(1);
    IpDebugCpu d = {0};
    memset(seen, 0, sizeof *seen);
    fresh();
    put(0x570, flags | 2); put(0x578, Site); put(0x068, (uint64_t)shadow);
    if (guest_has_it) { put(0x560, 0x401); m->real.dr[0] = Site; }
    for (;;) {
        if (ip_debug_stale(&d, list.number, get(0x560))) (void)ip_debug_load(&d, &list, get(0x560), &m->real);
        seen->interrupted += ip_debug_entry(vmcb, &d);
        CHECK(!ip_debug_gate(vmcb, &d, &m->real));
        const uint64_t code = run(m);
        CHECK(code && ++seen->exits < 20);
        seen->interrupted += ip_debug_exit(vmcb, &d, code, m->rcx);
        CHECK(!(get32(0x00c) & 1));
        if (code == 0x72) return 0;
        if (code == 0x61 && !kick) put(0x0a8, 0x80000200);
        if (code != 0x41) continue;
        const IpDebugVerdict v = ip_debug_judge(&d, get(0x550), vmcb[0x4cb]);
        CHECK(v.mine == 1 && !v.foreign && v.guest == guest_has_it);
        ++seen->hits;
        if (v.guest) ip_debug_give(vmcb, &d); else ip_debug_go_on(vmcb, &d, m->rcx);
        if (down) (void)ip_debug_disarm(&list, 0, IpDebugDownOrder);
    }
}

/** Hits, what the guest finds in its frames, and exits. The instruction runs once in every row. */
static int check_hits(void)
{
    static const struct {
        int line; unsigned flags, shadow, rounds, interrupt, nmi, guest, kick, down;
        unsigned hits, interrupted, exits, frames, rf0, rf1;
    } row[] = {
        /*         flags shadow rounds intr nmi  guest kick down   hits intd exits frames RF RF */
        {__LINE__, 0,    0,     1,     0,     Never, 0, 0, 0,      1, 0, 2, 0, 0, 0}, /* held back by IF = 0 */
        {__LINE__, If,   0,     1,     Never, Never, 0, 0, 0,      1, 0, 2, 0, 0, 0},
        {__LINE__, If,   1,     1,     0,     Never, 0, 0, 0,      1, 0, 2, 1, 0, 0}, /* held back by the shadow */
        {__LINE__, If,   0,     3,     1,     Never, 0, 0, 0,      1, 0, 3, 1, 1, 0}, /* in a REP */
        {__LINE__, 0,    0,     1,     Never, Never, 1, 0, 0,      1, 0, 2, 1, 0, 0}, /* both: the guest's */
        {__LINE__, 0,    0,     3,     Never, 1,     0, 1, 0,      1, 0, 3, 0, 0, 0}, /* a kick in a REP */
    };
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        Model m = {0};
        Seen s;
        m.rounds = m.rcx = row[i].rounds;
        m.interrupt = row[i].interrupt; m.nmi = row[i].nmi; m.handler_rf = 1;
        if (drive(&m, row[i].flags, (int)row[i].shadow, (int)row[i].guest, (int)row[i].kick, (int)row[i].down, &s)) return 1;
        if (m.runs != 1 || s.hits != row[i].hits || s.interrupted != row[i].interrupted || s.exits != row[i].exits ||
            m.frames != row[i].frames || m.frame_rf[0] != row[i].rf0 || m.frame_rf[1] != row[i].rf1) {
            printf("line %d: failed: runs %u, hits %u, interrupted %u, exits %u, frames %u with RF %u %u\n", row[i].line,
                   m.runs, s.hits, s.interrupted, s.exits, m.frames, m.frame_rf[0], m.frame_rf[1]);
            return 1;
        }
    }
    return 0;
}

/** An interrupt or an NMI that becomes due while the hit is being handled, a kick there, and the
 * site taken down there. */
static int check_between(void)
{
    static const struct {
        int line; unsigned flags, code, kick, down; unsigned hits, interrupted, exits, frames;
    } row[] = {
        {__LINE__, If, 0x60, 0, 0, 2, 1, 4, 1}, /* hit, 60h, the interrupt, hit, end */
        {__LINE__, 0,  0x60, 0, 0, 1, 0, 2, 0}, /* IF = 0: it waits */
        {__LINE__, 0,  0x61, 0, 0, 2, 1, 4, 1}, /* the guest's NMI */
        {__LINE__, If, 0x61, 1, 0, 1, 0, 3, 0}, /* a kick: the same hit goes on */
        {__LINE__, If, 0x60, 0, 1, 1, 0, 2, 1}, /* taken down: no intercept, and RF = 0 in the frame */
    };
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        IpDebugList list = armed(1);
        IpDebugCpu d = {0};
        Model m = {0};
        unsigned hits = 0, interrupted = 0, exits = 0;
        m.rounds = m.rcx = 1; m.interrupt = m.nmi = Never;
        fresh();
        put(0x570, row[i].flags | 2); put(0x578, Site);
        for (;;) {
            if (ip_debug_stale(&d, list.number, get(0x560))) (void)ip_debug_load(&d, &list, get(0x560), &m.real);
            interrupted += ip_debug_entry(vmcb, &d);
            const uint64_t code = run(&m);
            CHECK(code && ++exits < 20);
            interrupted += ip_debug_exit(vmcb, &d, code, m.rcx);
            if (code == 0x72) break;
            if (code == 0x61 && !row[i].kick) put(0x0a8, 0x80000200);
            if (code != 0x41) continue;
            if (!hits++) {
                if (row[i].code == 0x60) m.interrupt = 0; else m.nmi = 0;
                if (row[i].down) (void)ip_debug_disarm(&list, 0, IpDebugDownOrder);
            }
            ip_debug_go_on(vmcb, &d, m.rcx);
        }
        if (m.runs != 1 || hits != row[i].hits || interrupted != row[i].interrupted || exits != row[i].exits ||
            m.frames != row[i].frames || m.frame_rf[0]) {
            printf("line %d: failed: runs %u, hits %u, interrupted %u, exits %u, frames %u with RF %u\n", row[i].line,
                   m.runs, hits, interrupted, exits, m.frames, m.frame_rf[0]);
            return 1;
        }
    }
    return 0;
}

/** An exception that the instruction raises goes in with RF = 1 (p. 713), and with the shadow no
 * interrupt has to be held back (p. 1019). */
static int check_entry(void)
{
    static const struct {
        int line; uint64_t event; unsigned flags, shadow, past, clear; int interrupted; unsigned rf, intr;
    } row[] = {
        {__LINE__, 0,          If, 0, 0, 0,  0, Rf, 1}, {__LINE__, 0,          If, 1, 0, 0,  0, Rf, 0},
        {__LINE__, 0,          0,  0, 0, 0,  0, Rf, 0}, {__LINE__, 0x80000b0d, If, 0, 0, 0,  0, Rf, 0},
        {__LINE__, 0x80000202, If, 0, 0, 0,  1, 0,  0}, {__LINE__, 0x80000030, If, 0, 0, 0,  1, 0,  0},
        /* The answer to an exit at the site has carried the instruction out: RIP is behind it, or
         * RF is gone. Nothing is left to be resumed or interrupted. */
        {__LINE__, 0,          If, 0, 5, 0,  0, Rf, 0}, {__LINE__, 0x80000202, If, 0, 5, 0,  0, Rf, 0},
        {__LINE__, 0,          If, 0, 0, Rf, 0, 0,  0}, {__LINE__, 0x80000202, If, 0, 0, Rf, 0, 0,  0},
    };
    const IpDebugList list = armed(1);
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        IpDebugCpu d = {0};
        IpDebugReal real = {{0}, {0}};
        fresh();
        put(0x578, Site); put(0x570, row[i].flags | 2); put(0x068, row[i].shadow);
        (void)ip_debug_load(&d, &list, 0x400, &real);
        ip_debug_go_on(vmcb, &d, 1);
        put(0x578, Site + row[i].past); put(0x570, get(0x570) & ~(uint64_t)row[i].clear);
        put(0x0a8, row[i].event);
        const int interrupted = ip_debug_entry(vmcb, &d);
        if (interrupted != row[i].interrupted || (get(0x570) & Rf) != row[i].rf || (get32(0x00c) & 1) != row[i].intr) {
            printf("line %d: failed: interrupted %d, RFLAGS %llX, 00Ch %X\n", row[i].line, interrupted, get(0x570), get32(0x00c));
            return 1;
        }
    }
    return 0;
}

/** An NMI between a hit and its instruction is counted for the sites of that hit, with RF saved or
 * not; one behind the instruction is not, nor another exit there. */
static int check_kicked(void)
{
    static const struct { int line; unsigned code, past, rcx, rf, hit; unsigned kicked; } row[] = {
        {__LINE__, 0x61, 0, 2, Rf, 1, 1}, {__LINE__, 0x61, 0, 2, 0, 1, 1}, {__LINE__, 0x61, 0, 2, Rf, 0, 0},
        {__LINE__, 0x61, 5, 2, Rf, 1, 0}, {__LINE__, 0x61, 0, 1, Rf, 1, 0}, {__LINE__, 0x60, 0, 2, Rf, 1, 0},
        {__LINE__, 0x400, 0, 2, Rf, 1, 0},
    };
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        const IpDebugList list = armed(1);
        IpDebugCpu d = {0};
        IpDebugReal real = {{0}, {0}};
        fresh();
        (void)ip_debug_load(&d, &list, 0x400, &real);
        put(0x578, Site);
        d.hit = (uint8_t)row[i].hit;
        ip_debug_go_on(vmcb, &d, 2);
        put(0x578, Site + row[i].past); put(0x570, row[i].rf | 2u);
        (void)ip_debug_exit(vmcb, &d, row[i].code, row[i].rcx);
        if (d.counts[0].kicked != row[i].kicked || d.counts[1].kicked) {
            printf("line %d: failed: kicked %llu\n", row[i].line, d.counts[0].kicked);
            return 1;
        }
    }
    return 0;
}

/** Hits without progress. An interrupt and a kick are none; any register or another exit is. */
static int check_same(void)
{
    uint64_t reg[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    IpDebugCpu d = {0};
    fresh();
    for (unsigned change = 0; change < 18; ++change) {
        unsigned n = 0;
        CHECK(!ip_debug_same(&d, Site + change, reg));
        while (n < 5000) { CHECK(!ip_debug_same(&d, Site + change, reg)); ++n; }
        if (change < 16) reg[change] ^= 1ull << 63;
        else if (change == 16) (void)ip_debug_exit(vmcb, &d, 0x7c, 0);
        CHECK(!ip_debug_same(&d, Site + change + (change == 17), reg));
        for (n = 1; !ip_debug_same(&d, Site + change + (change == 17), reg); ++n) {
            static const uint8_t none[] = {0x41, 0x60, 0x61, 0x64};
            (void)ip_debug_exit(vmcb, &d, none[n & 3], 0);
            CHECK(n < 0x10000);
        }
        CHECK(n == 0x10000);
    }
    return 0;
}

/** @return the number of the hit at which a site goes down, from now on; 0: far too late. */
static unsigned down_at(IpDebugCpu *d, const uint64_t reg[16])
{
    for (unsigned n = 1; n < 0x20000; ++n) if (ip_debug_same(d, Site, reg)) return n;
    return 0;
}
/** An exit for an interrupt or a kick, behind a hit: does it interrupt that one, and does it end a
 * row of equal hits? One in a handler, with nothing to resume, does not, and a jump to itself does
 * nothing but pass the site. A site armed anew ends a row too. */
static int check_row(void)
{
    static const struct { int line; unsigned code, resume, past, rcx, rf; int interrupted; unsigned ends; } row[] = {
        {__LINE__, 0x60, 1, 5, 2, 0, 0, 1}, {__LINE__, 0x61, 1, 5, 2, 0, 0, 1},
        {__LINE__, 0x61, 1, 0, 1, Rf, 0, 1},   /* in a REP */
        {__LINE__, 0x60, 1, 0, 2, Rf, 1, 0}, {__LINE__, 0x61, 1, 0, 2, Rf, 0, 0},
        {__LINE__, 0x60, 1, 0, 2, 0, 0, 0},    /* behind a jump to itself */
        {__LINE__, 0x60, 1, 0x40, 2, Rf, 0, 1}, /* behind an IRET that has loaded RF = 1 */
        {__LINE__, 0x60, 0, 5, 2, 0, 0, 0}, {__LINE__, 0x61, 0, 5, 2, 0, 0, 0},
    };
    static const uint64_t reg[16] = {1, 2, 3};
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        IpDebugCpu d = {0};
        fresh();
        put(0x578, Site); put(0x570, 2);
        for (unsigned n = 0; n <= 5000; ++n) CHECK(!ip_debug_same(&d, Site, reg));
        if (row[i].resume) ip_debug_go_on(vmcb, &d, 2);
        put(0x578, Site + row[i].past); put(0x570, row[i].rf | 2u);
        const int interrupted = ip_debug_exit(vmcb, &d, row[i].code, row[i].rcx);
        const uint64_t flags = get(0x570);
        const unsigned at = down_at(&d, reg);
        if (interrupted != row[i].interrupted || flags != ((interrupted ? 0 : row[i].rf) | 2u) ||
            at != (row[i].ends ? 0x10001u : 0x10000u - 5000)) {
            printf("line %d: failed: interrupted %d, RFLAGS %llX, down at hit %u\n", row[i].line, interrupted, flags, at);
            return 1;
        }
    }
    IpDebugList list = armed(1);
    IpDebugCpu d = {0};
    IpDebugReal real = {{0}, {0}};
    fresh();
    (void)ip_debug_load(&d, &list, 0x400, &real);
    CHECK(down_at(&d, reg) == 0x10001);
    CHECK(ip_debug_disarm(&list, 0, IpDebugDownRepeated));
    (void)ip_debug_exit(vmcb, &d, 0x61, 2);
    (void)ip_debug_load(&d, &list, 0x400, &real);
    CHECK(!ip_debug_rearm(&list, 0));
    (void)ip_debug_exit(vmcb, &d, 0x61, 2);
    (void)ip_debug_load(&d, &list, 0x400, &real);
    CHECK(down_at(&d, reg) == 0x10001);
    return 0;
}

int main(void)
{
    if (check_list() || check_counts() || check_waits() || check_view() || check_shared() || check_ring() || check_registers() ||
        check_nothing_armed() || check_gate() ||
        check_init() || check_judge() ||
        check_moves() || check_hits() || check_between() || check_entry() || check_kicked() || check_same() || check_row()) return 1;
    puts("ip_debug: list, registers, verdicts, moves, hits and bounds are as the manual says");
    return 0;
}
