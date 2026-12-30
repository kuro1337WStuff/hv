/* Host test of firmware/ip_trap.h and ip_trap_map.h: the sites and what refuses them, the frames behind their
 * addresses, visits and hits of a processor, and the rights in its root A over a map of ip_map.h. Offsets and bits
 * are written here from AMD APM vol. 2 (24593 Rev. 3.46), physical pp. 613, 616-620, 1014 and 1245, not taken from
 * the headers.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_trap_test.c */
#include <malloc.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_TRAPS 1
#include <intrin.h>
static int64_t rival; /* not 0: another processor writes this just before the next exchange */
static int64_t exchange(volatile int64_t *at, int64_t to, int64_t from)
{
    if (rival) *at = rival;
    rival = 0;
    return _InterlockedCompareExchange64(at, to, from);
}
#define _InterlockedCompareExchange64(at, to, from) exchange(at, to, from)
#include "../../firmware/ip_trap_map.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
#define OK(x) do { if (x) return 1; } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

#define CODE UINT64_C(0x7ff600001000)
enum { A = 0x7000, B = 0x8000, C = 0x9000, Process = 0x1000, Rf = 0x10000 };
static IpTraps traps;
static IpDebugList list;
static IpTrapCpu cpu;
static unsigned which;

static void anew(void)
{
    memset(&traps, 0, sizeof traps);
    memset(&list, 0, sizeof list);
    memset(&cpu, 0, sizeof cpu);
}
static const char *arm(uint64_t address, unsigned cpl, uint64_t most) { return ip_trap_arm(&traps, &list, address, cpl, most, &which); }

/* ---- sites ---- */
static int check_arm(void)
{
    uint64_t frame = 1;
    anew();
    CHECK(is(arm(0xfff, 3, 1), "SITE ADDRESS") && is(arm(0x800000000000, 3, 1), "SITE ADDRESS"));
    CHECK(is(arm(CODE, 4, 1), "SITE PRIVILEGE") && is(arm(CODE, 3, 65), "TRAP RECORDS") && !list.number);
    for (unsigned p = 0; p < 16; ++p) for (unsigned s = 0; s < 4; ++s) {
        CHECK(!arm(CODE + 0x1000 * (uint64_t)p + s, 3, 64) && which == 4 * p + s);
        CHECK(list.number == (long)(4 * p + s + 1) && traps.page[p].site[s].id == list.number && traps.page[p].id == (long)(4 * p + 1));
    }
    CHECK(is(arm(CODE + 1, 3, 1), "SITE TWICE") && is(arm(CODE + 8, 3, 1), "TRAP NO REGISTER"));
    CHECK(is(arm(CODE + 0x10000, 3, 1), "TRAP PAGES") && list.number == 64 && traps.over == IpTrapOn);

    /* The last site of a page gives its frame back, and its place is another page afterwards. */
    traps.page[1].frame = A;
    for (unsigned s = 4; s < 7; ++s) CHECK(ip_trap_disarm(&traps, &list, s, &frame) && !frame);
    CHECK(ip_trap_disarm(&traps, &list, 7, &frame) && frame == A && traps.over == IpTrapOn);
    CHECK(!ip_trap_disarm(&traps, &list, 7, &frame) && !ip_trap_disarm(&traps, &list, 64, &frame) && list.number == 68);
    traps.page[1].took = traps.page[1].sum = traps.page[1].cost = 1; /* what the old page has cost is not the new one's */
    CHECK(!arm(CODE + 0x10000, 0, 0) && which == 4 && traps.page[1].id == 69 && !traps.page[1].frame);
    CHECK(!traps.page[1].took && !traps.page[1].sum && !traps.page[1].cost);

    /* Nor is its pause: the place of a page that was paused when its last site went takes a page that works. */
    anew();
    CHECK(!arm(CODE, 3, 1));
    traps.page[0].frame = A;
    CHECK(ip_trap_pause(&traps, &list, A) && traps.page[0].hot && !ip_trap_has(&traps, A));
    CHECK(ip_trap_disarm(&traps, &list, 0, &frame) && !frame);
    CHECK(!arm(CODE + 0x1000, 3, 1) && which == 0 && !traps.page[0].hot);
    CHECK(ip_trap_wants(&traps, CODE + 0x1000, B) == &traps.page[0]);

    /* An ordinary site takes a register in each page, and an address belongs to one of the two only. */
    anew();
    CHECK(!ip_trap_beside(&traps, &list, CODE));
    list.site[1].armed = 1;
    list.site[1].address = CODE;
    CHECK(is(arm(CODE, 3, 1), "SITE TWICE"));
    for (unsigned s = 1; s < 4; ++s) CHECK(!arm(CODE + s, 3, 1));
    CHECK(is(arm(CODE + 4, 3, 1), "TRAP NO REGISTER"));
    CHECK(is(ip_trap_beside(&traps, &list, CODE + 1), "SITE TWICE"));
    CHECK(is(ip_trap_beside(&traps, &list, CODE + 0x5000), "TRAP NO REGISTER"));

    const long number = list.number;
    CHECK(ip_trap_end(&traps, &list, IpTrapOverTrack) == 3 && traps.gone == 3 && traps.over == IpTrapOverTrack && list.number != number);
    CHECK(!ip_trap_beside(&traps, &list, CODE + 1) && is(ip_trap_over_name(traps.over), "TRACK"));
    CHECK(!ip_trap_end(&traps, &list, IpTrapOverTrack) && !traps.gone);
    return 0;
}

/* ---- frames ---- */
static int check_frames(void)
{
    uint64_t frame;
    anew();
    CHECK(!arm(CODE + 0x10, 3, 1) && !arm(CODE + 0x1010, 3, 1) && which == 4);
    CHECK(ip_trap_wants(&traps, CODE + 0x123, A) == &traps.page[0] && !ip_trap_wants(&traps, 0, A) && !ip_trap_wants(&traps, CODE + 0x2000, A));
    traps.page[0].frame = A;
    CHECK(!ip_trap_wants(&traps, CODE, A) && ip_trap_wants(&traps, CODE, B) == &traps.page[0]);
    CHECK(ip_trap_has(&traps, A) && !ip_trap_has(&traps, B) && !ip_trap_has(&traps, 0));

    /* Paused, it runs in W, until somebody sets it again. Then its frame has to be found anew. */
    CHECK(!ip_trap_pause(&traps, &list, B) && ip_trap_pause(&traps, &list, A) && !ip_trap_has(&traps, A) && !ip_trap_wants(&traps, CODE, A));
    CHECK(is(arm(CODE + 0x20, 3, 1), "TRAP PAUSED") && is(arm(CODE + 0x10, 3, 1), "SITE TWICE") && traps.page[0].sites == 1);
    CHECK(is(ip_trap_again(&traps, &list, 4), "TRAP NOT PAUSED") && is(ip_trap_again(&traps, &list, 1), "TRAP NOT PAUSED"));
    const long id = traps.page[0].id;
    CHECK(!ip_trap_again(&traps, &list, 0) && traps.page[0].id == id && ip_trap_wants(&traps, CODE, A) == &traps.page[0]);

    /* Two addresses lead to one frame: it may run in W again when neither has a site. */
    traps.page[0].frame = traps.page[1].frame = A;
    CHECK(ip_trap_disarm(&traps, &list, 0, &frame) && !frame && ip_trap_has(&traps, A));
    CHECK(ip_trap_disarm(&traps, &list, 4, &frame) && frame == A && traps.over == IpTrapOverOrder);
    return 0;
}

/* ---- one processor ---- */
static int go(uint64_t frame, uint64_t other, uint64_t process, uint64_t flags) { return ip_trap_go(&traps, &cpu, frame, other, process, flags); }
static int check_visits(void)
{
    anew();
    CHECK(!arm(CODE, 3, 1) && !arm(CODE + 0x1000, 3, 1));
    traps.page[0].frame = A;
    traps.page[1].frame = B;
    CHECK(!go(C, 0, Process, 0) && !cpu.moves);
    CHECK(go(A, 0, Process, 0) && cpu.code[0] == A && !cpu.code[1] && cpu.moves == 1 && cpu.visits[0] == 1 && !cpu.resumed[0]);
    CHECK(!go(A, A, Process, 0) && cpu.moves == 1 && cpu.visits[0] == 1); /* no fault of a trap */
    /* An instruction from A into B: both run, and A is no new visit. */
    CHECK(go(B, A, Process, 0) && cpu.code[0] == B && cpu.code[1] == A && cpu.visits[0] == 1 && cpu.visits[1] == 1);
    CHECK(go(A, 0, Process, 0) && !cpu.code[1] && cpu.visits[0] == 1);
    /* out of it, also by code without a site, and back behind a hit or an exception */
    CHECK(go(C, 0, Process, 0) && !cpu.code[0] && cpu.moves == 4);
    CHECK(go(A, 0, Process, Rf) && cpu.visits[0] == 2 && cpu.resumed[0] == 1);
    /* another process in the same frame is no visit */
    CHECK(go(A, 0, 0, 0) && !cpu.process && cpu.visits[0] == 2);
    ip_trap_leave(&cpu);
    CHECK(go(A, 0, 0, 0) && cpu.visits[0] == 2);
    /* other sites in the same place: the visits begin at 0 */
    CHECK(ip_trap_end(&traps, &list, IpTrapOverTrack) == 2 && !arm(CODE, 3, 1));
    traps.page[0].frame = A;
    ip_trap_leave(&cpu);
    CHECK(go(A, 0, Process, 0) && cpu.visits[0] == 1 && !cpu.resumed[0]);
    cpu.moves = ~0u;
    ip_trap_leave(&cpu);
    CHECK(cpu.moves == 1); /* 0 is for W */
    return 0;
}
static int check_hits(void)
{
    IpDebugList to;
    IpTrapTold told;
    uint64_t at = 0;
    anew();
    for (unsigned p = 0; p < 2; ++p) for (unsigned s = 0; s < 3; ++s) CHECK(!arm(CODE + 0x1000 * p + 0x10 * s, 3, 2));
    traps.page[0].frame = A;
    traps.page[1].frame = B;
    list.site[2].armed = 1; /* as it is, whatever page the processor is in */
    list.site[2].address = 0x5555;
    ip_trap_list(&traps, &cpu, &list, &to);
    CHECK(to.number == list.number && to.site[2].address == 0x5555 && !to.site[4].armed && !cpu.place[0]);
    CHECK(go(B, 0, Process, 0));
    ip_trap_list(&traps, &cpu, &list, &to);
    for (unsigned s = 0; s < 3; ++s) {
        CHECK(to.site[4 + s].armed == 1 && to.site[4 + s].address == CODE + 0x1000 + 0x10 * s && to.site[4 + s].process == Process);
        CHECK(to.site[4 + s].id == traps.page[1].site[s].id && to.site[4 + s].cpl == 3 && cpu.place[s] == 1 + 4 + s);
    }
    CHECK(!to.site[7].armed && !cpu.place[3]);

    /* A hit, an interrupt before its instruction, and the hit again. */
    CHECK(ip_trap_hit(&cpu, 5, to.site[5].id, 0x9000, 0) == 5 && cpu.hit == 1u << 5 && cpu.at == 6);
    ip_trap_interrupted(&cpu);
    ip_trap_interrupted(&cpu);
    CHECK(!cpu.hit && !cpu.at); /* it is not in a handler with RF = 1 in its frame: the site hits again */
    CHECK(ip_trap_hit(&cpu, 5, to.site[5].id, 0x9000, 0) == 5 && cpu.count[5].hits == 2 && cpu.count[5].interrupted == 1);
    cpu.count[5].silent = 3;
    ip_trap_waits(&cpu, &to, 1 << 6 | 1 << 2);
    CHECK(cpu.count[6].waits == 1 && !cpu.count[5].waits && !cpu.count[4].waits);

    /* Both pages: the one that was fetched last comes first, and two sites of the other one have no place. */
    CHECK(go(A, B, Process, 0));
    ip_trap_list(&traps, &cpu, &list, &to);
    CHECK(cpu.place[0] == 1 && cpu.place[1] == 2 && cpu.place[2] == 3 && cpu.place[3] == 5);
    CHECK(cpu.count[5].waits == 1 && cpu.count[6].waits == 2);
    /* not the watched process: no site at all */
    CHECK(go(A, B, 0, 0));
    ip_trap_list(&traps, &cpu, &list, &to);
    CHECK(!to.site[4].armed && !cpu.place[0] && cpu.count[5].waits == 1);

    IpTrapSite *site = &traps.page[1].site[1];
    CHECK(ip_trap_record(site) && ip_trap_record(site) && !ip_trap_record(site) && site->made == 2);

    /* what the PC gets: the sum of two processors, and nothing of an earlier site */
    CHECK(ip_trap_next(&traps, &at, &told) && !at && told.number == 64 && told.frame == A);
    at = 5;
    CHECK(ip_trap_next(&traps, &at, &told) && at == 5 && told.number == 69 && told.address == CODE + 0x1010 && told.made == 2 && told.most == 2);
    ip_trap_add(&traps, &cpu, &told);
    ip_trap_add(&traps, &cpu, &told);
    CHECK(told.hits == 4 && told.interrupted == 2 && told.waits == 2 && told.visits == 2 && !told.resumed && told.silent == 6);
    ++cpu.count[5].id;
    ++cpu.visited[1];
    ip_trap_add(&traps, &cpu, &told);
    CHECK(told.hits == 4 && told.visits == 2);
    at = 7;
    CHECK(!ip_trap_next(&traps, &at, &told));
    return 0;
}
/* ---- the instruction of a site with RF = 1 ---- */
enum { Stack = 0x9000, Handler = 0x7ff000, Ss0 = 0x5000 };
/** Out of the page and back to an instruction with these flags. @return as ip_trap_silent(). */
static unsigned back(IpTrapCpu *c, uint64_t linear, uint64_t stack, uint64_t flags)
{
    ip_trap_leave(c);
    if (!ip_trap_go(&traps, c, A, 0, Process, flags)) return 99;
    return ip_trap_silent(&traps, c, linear, 3, stack, flags);
}
/** The first fetch of a handler, whose frame has this address and these flags. */
static void handler(IpTrapCpu *c, int error, uint64_t rip, uint64_t flags)
{
    const uint64_t frame[5] = {6, rip, 0x33, flags, c->stack};
    ip_trap_left(&traps, c, Handler, 0, Ss0, frame + !error, IpDebugWords);
}
static int check_silent(void)
{
    static IpTrapCpu other;
    anew();
    memset(&other, 0, sizeof other);
    CHECK(!arm(CODE, 3, 1));
    IpTrapSite *site = &traps.page[0].site[0];
    traps.page[0].frame = A;
    cpu.place[0] = 1;
    /* Behind a breakpoint of its own, or a #PF of the fetch: nobody has seen it, and it runs now. */
    CHECK(!back(&cpu, CODE, Stack, 0) && !back(&cpu, CODE + 4, Stack, Rf) && !cpu.at);
    CHECK(back(&cpu, CODE, Stack, Rf) == 1 && cpu.at == 1 && cpu.count[0].silent == 1);
    CHECK(!ip_trap_go(&traps, &cpu, A, 0, Process, Rf) && !ip_trap_silent(&traps, &cpu, CODE, 3, Stack, Rf)); /* no visit */
    CHECK(back(&cpu, CODE, Stack, Rf) == 1 && !ip_trap_silent(&traps, &cpu, CODE, 0, Stack, Rf)); /* another CPL */
    /* The instruction of a hit has raised an exception: the way back is the same run. Once, and also elsewhere. */
    for (int error = 0; error < 2; ++error) {
        IpTrapCpu *c = error ? &cpu : &other;
        (void)ip_trap_hit(&cpu, 4, site->id, Stack, 0);
        handler(&cpu, error, CODE, Rf | 0x202);
        CHECK(!cpu.at && !back(c, CODE, Stack, Rf) && back(c, CODE, Stack, Rf) == 1);
    }
    /* so does the way back of a silent one */
    handler(&cpu, 1, CODE, Rf);
    CHECK(!back(&cpu, CODE, Stack, Rf));
    /* The guest gets a #DB at the same address: RF = 0 in its frame, and its handler sets it. */
    (void)ip_trap_hit(&cpu, 4, site->id, Stack, 1);
    handler(&cpu, 0, CODE, 0x202);
    CHECK(!back(&cpu, CODE, Stack, Rf));
    /* No exception of this instruction: it has run; or a SYSCALL, with words of the program; or a page at CPL 3.
     * Each is looked at before the next one, which would clear the place of this thread. */
    static const uint64_t forged[IpDebugWords] = {CODE, 0x33, Rf, Stack};
    (void)ip_trap_hit(&cpu, 4, site->id, Stack, 0);
    handler(&cpu, 0, CODE + 7, Rf);
    CHECK(!cpu.at && !site->open[0] && !site->open[1] && !site->open[2] && !site->open[3]);
    (void)ip_trap_hit(&cpu, 4, site->id, Stack, 0);
    handler(&cpu, 0, CODE, 0x202); /* an interrupt before the next hit of a loop */
    CHECK(!cpu.at && !site->open[0]);
    (void)ip_trap_hit(&cpu, 4, site->id, Stack, 0);
    ip_trap_left(&traps, &cpu, Handler, 0, Stack, forged, IpDebugWords);
    CHECK(!cpu.at && !site->open[0]);
    (void)ip_trap_hit(&cpu, 4, site->id, Stack, 0);
    ip_trap_left(&traps, &cpu, Handler, 3, Ss0, forged, IpDebugWords);
    CHECK(!cpu.at && !site->open[0]);
    (void)ip_trap_hit(&cpu, 4, site->id, Stack, 0);
    ip_trap_left(&traps, &cpu, Handler, 0, Ss0, forged, 2); /* a stack that cannot be read */
    CHECK(!cpu.at && !site->open[0] && back(&cpu, CODE, Stack, Rf) == 1);
    /* its second page: the instruction is still to run */
    ip_trap_left(&traps, &cpu, CODE, 3, Stack, forged, 0);
    CHECK(cpu.at == 1);
    /* A handler that returns with RF = 0: the site hits again, so this thread is in no handler any more. */
    (void)ip_trap_hit(&cpu, 4, site->id, Stack, 0);
    handler(&cpu, 1, CODE, Rf);
    CHECK(site->open[0] == Stack && !back(&cpu, CODE, Stack, 0));
    (void)ip_trap_hit(&cpu, 4, site->id, Stack, 0);
    handler(&cpu, 0, CODE + 7, Rf);
    CHECK(!site->open[0] && back(&cpu, CODE, Stack, Rf) == 1);
    /* a place that is free again is taken before that of a thread that is still away */
    for (unsigned n = 0; n < IpTrapOpen; ++n) {
        (void)ip_trap_hit(&cpu, 4, site->id, Stack + 0x100 * n, 0);
        handler(&cpu, 1, CODE, Rf);
    }
    for (unsigned n = 0; n < IpTrapOpen; ++n) {
        CHECK(!back(&cpu, CODE, Stack + 0x100, Rf));
        (void)ip_trap_hit(&cpu, 4, site->id, Stack + 0x100, 0);
        handler(&cpu, 1, CODE, Rf);
    }
    for (unsigned n = 0; n < IpTrapOpen; ++n) CHECK(!back(&cpu, CODE, Stack + 0x100 * n, Rf));
    /* more threads than places: the first is forgotten */
    for (unsigned n = 0; n <= IpTrapOpen; ++n) {
        (void)ip_trap_hit(&cpu, 4, site->id, Stack + 0x100 * n, 0);
        handler(&cpu, 1, CODE, Rf);
    }
    CHECK(!back(&cpu, CODE, Stack + 0x100 * IpTrapOpen, Rf) && back(&cpu, CODE, Stack, Rf) == 1);
    /* another site in the place of this one knows nothing of it */
    (void)ip_trap_hit(&cpu, 4, site->id, Stack, 0);
    CHECK(ip_trap_end(&traps, &list, IpTrapOverTrack) == 1 && !arm(CODE, 3, 1));
    traps.page[0].frame = A;
    handler(&cpu, 1, CODE, Rf);
    CHECK(!cpu.at && back(&cpu, CODE, Stack, Rf) == 1 && cpu.count[0].silent == 1);
    return 0;
}
/* ---- what the traps cost: a TSC of 1 GHz, so that a tick is 1 ns ---- */
enum { Hz = 1000000000, Us = 1000, Movers = 4 };
#define SECONDS(n) ((uint64_t)(n) * Hz)
static IpTrapCpu mover[Movers];
static uint64_t now;
/** Calls of a function with a site, by a thread that is on another processor after each. */
typedef struct {
    unsigned page;       /* of the function */
    uint64_t change, hit; /* what a way in or out costs, and a hit */
    uint64_t own;        /* the program's time behind each call, */
    unsigned burst;      /* or only behind so many */
    unsigned movers;     /* processors */
    uint64_t before;     /* instructions of the function before its site: their time */
    int64_t ahead;       /* the TSC of each processor against the one before it */
    uint64_t after;      /* the rest of the function, behind the site */
} Calls;
static long many(const Calls *k, uint32_t cpu_index, int hit, uint64_t rip)
{
    return ip_trap_many(&traps, &mover[cpu_index], hit, rip, now + (uint64_t)(k->ahead * (int64_t)cpu_index), Hz);
}
/** @param id written: the page that has to be paused. @return ticks until then, 0: not in that time. */
static uint64_t calls(const Calls *k, uint64_t time, long *id)
{
    const uint64_t begin = now;
    for (unsigned n = 0; now - begin < time; ++n) {
        const uint32_t on = n % k->movers;
        IpTrapCpu *c = &mover[on];
        c->page = (uint8_t)(1 + k->page);
        c->came = 1;
        if ((*id = many(k, on, 0, CODE)) != 0) return now - begin;
        now += k->change + k->before;
        if ((*id = many(k, on, 1, CODE + (k->before != 0))) != 0) return now - begin;
        now += k->hit + k->after;
        c->came = 0;
        if ((*id = many(k, on, 0, 0x5000)) != 0) return now - begin;
        now += k->change;
        if (!k->burst || n % k->burst == k->burst - 1) now += k->own;
    }
    return 0;
}
/** The same, but each of `n` runs on a processor of its own, all at the same time. */
static uint64_t at_once(const Calls *k, unsigned n, uint64_t time, long *id)
{
    uint64_t next[Movers] = {0};
    unsigned step[Movers] = {0};
    const uint64_t begin = now;
    for (*id = 0;;) {
        unsigned on = 0;
        for (unsigned i = 1; i < n; ++i) if (next[i] < next[on]) on = i;
        now = begin + next[on];
        if (next[on] >= time) return 0;
        IpTrapCpu *c = &mover[on];
        const Calls *of = &k[on];
        const unsigned at = step[on]++ % 3;
        if (!at) c->page = (uint8_t)(1 + of->page);
        c->came = !at;
        const uint64_t rip = at == 2 ? 0x5000 : CODE + (at == 1 && of->before);
        if ((*id = ip_trap_many(&traps, c, at == 1, rip, now + (uint64_t)of->ahead, Hz)) != 0) return now - begin;
        next[on] += !at ? of->change + of->before : at == 1 ? of->hit + of->after : of->change + of->own;
    }
}
static void quiet(void)
{
    anew();
    memset(mover, 0, sizeof mover);
    now = SECONDS(100);
    for (unsigned p = 0; p < IpTrapPages; ++p) traps.page[p].id = 11 + (long)p;
}
static int check_many(void)
{
    enum { Slow = 400 * Us, Fast = 4 * Us, Late = Hz / IpTrapBeats + 10 * Slow };
    /* Loops: on a slow machine and on a fast one, where a hit costs as much as a change of the root and where it costs
     * a thirtieth, on one processor and on four, with TSCs that differ, and with the site behind the first instruction. */
    static const Calls loop[] = {
        {3, Slow, Slow, 0, 0, 1, 0, 0}, {3, Fast, Fast, 0, 0, 1, 0, 0}, {3, Slow, Slow / 30, 0, 0, 1, 0, 0}, {3, Fast, Fast / 4, 0, 0, 1, 0, 0},
        {3, Slow, Slow, 0, 0, Movers, 0, 0}, {3, Fast, Fast, 0, 0, Movers, 0, 0}, {3, Slow, Slow / 30, 0, 0, Movers, 0, 50 * Us},
        {3, Fast, Fast, 0, 0, Movers, 0, -50 * Us}, {3, Slow, Slow / 30, 0, 0, 1, 10 * Us, 0}, {3, Fast, Fast, 0, 0, Movers, 1 * Us, 0}};
    /* What goes on for ever: an even rate that costs little, also with exits that are slow; 1000 calls in a second whose
     * page has its site behind the first instruction; a function that runs for 1 ms behind its site, called at once
     * again; the rounds of trial 597, with 31 ms of traps and 33 ms of sleep; and fewer than 300 exits in a second,
     * with no short time that would say what one costs. */
    static const Calls even[] = {
        {3, Fast, Fast, 88 * Us, 0, 1, 0, 0}, {3, Fast, Fast, 88 * Us, 0, Movers, 0, 50 * Us}, {3, Slow, Slow, 9000 * Us, 0, 1, 0, 0},
        {3, Fast, Fast, 990 * Us, 0, 1, 1 * Us, 0}, {3, Fast, Fast, 0, 0, 1, 0, 0, 1000 * Us}, {3, Slow + 20 * Us, Slow + 20 * Us, 33000 * Us, 24, 1, 0, 0},
        {3, 3400 * Us, 3400 * Us, 0, 0, 1, 0, 0}};
    long id = 0;
    for (unsigned i = 0; i < sizeof loop / sizeof loop[0]; ++i) {
        quiet();
        const uint64_t first = calls(&loop[i], SECONDS(10), &id);
        CHECK(first >= SECONDS(9) / 4 && first < SECONDS(3) + SECONDS(9) / 4 + Late && id == 14);
        /* The count is new then, and so it is at the end of a rest. */
        const uint64_t second = calls(&loop[i], SECONDS(10), &id);
        CHECK(second >= SECONDS(3) - Late && second < SECONDS(3) + Late && id == 14);
        now += SECONDS(60);
        const uint64_t third = calls(&loop[i], SECONDS(10), &id);
        CHECK(third >= SECONDS(3) && third < SECONDS(3) + Late);
    }
    for (unsigned i = 0; i < sizeof even / sizeof even[0]; ++i) {
        quiet();
        CHECK(!calls(&even[i], SECONDS(60), &id) && !id);
    }
    /* A loop of 2.2 s, whenever the window has begun. */
    for (unsigned rest = 0; rest < 12; ++rest) {
        quiet();
        for (unsigned n = 0; n < 4; ++n) {
            CHECK(!calls(&loop[0], SECONDS(22) / 10, &id) && !id); /* a pause at the first exit is at 0 ticks */
            now += SECONDS(3) + SECONDS(rest) / 4;
        }
    }
    /* Two pages: the one with the loop is paused, whichever is run at that moment, and what it took is forgotten. */
    const Calls other = {5, Fast, Fast, 0, 0, 1, 0, 0};
    quiet();
    id = 0;
    for (unsigned n = 0; n < 40000 && !id; ++n) {
        (void)calls(&loop[1], 100 * Us, &id);
        if (!id) (void)calls(&other, 10 * Us, &id);
    }
    CHECK(id == 14 && !traps.page[3].took && !traps.page[5].took && !traps.page[3].sum && !traps.page[5].sum &&
          !traps.page[3].cost && !traps.page[5].cost);
    /* One pass that was a hundred times faster does not hide what a way in or out costs from then on, and one that was
     * held up does not make it more than twice as much. */
    quiet();
    CHECK(!calls(&loop[1], 3 * Fast, &id) && traps.way == Fast);
    CHECK(calls(&loop[2], SECONDS(10), &id) && id == 14 && traps.way == Slow);
    quiet();
    CHECK(!calls(&loop[1], 3 * Fast, &id) && !calls(&loop[0], 3 * Slow, &id) && traps.way == 2 * Fast);
    /* Two processors at the end of the same beat: the one that comes second judges nothing, and leaves the beat and the
     * counts of the first one as they are. */
    quiet();
    traps.beat = (int64_t)now - Hz / IpTrapBeats;
    traps.page[3].took = 5;
    rival = (int64_t)now - 1;
    CHECK(!ip_trap_many(&traps, &mover[0], 0, 0, now, Hz) && traps.beat == (int64_t)now - 1 && traps.page[3].took == 5);
    rival = 0;
    /* The TSC jumps back, one second into a loop. By 5 s: the window begins anew. By 2 s: it goes on once the TSC is
     * where it was, and has 2 s left then. */
    static const struct { unsigned back, wanted; } jump[] = {{5, 3}, {2, 4}};
    for (unsigned i = 0; i < sizeof jump / sizeof jump[0]; ++i) {
        quiet();
        CHECK(!calls(&loop[1], SECONDS(1), &id));
        now -= SECONDS(jump[i].back);
        const uint64_t later = calls(&loop[1], SECONDS(20), &id), wanted = SECONDS(jump[i].wanted);
        CHECK(later + Slow >= wanted && later < wanted + Late && id == 14);
    }
    /* A loop on one processor. Another one has an exit every few milliseconds and is held up each time behind its
     * reading of the TSC, for longer than a beat. The window goes on. */
    static const int64_t held[] = {3000 * Us, 20000 * Us, 1000000 * Us};
    for (unsigned i = 0; i < sizeof held / sizeof held[0]; ++i) {
        const Calls two[] = {{3, Fast, Fast, 0, 0, 1, 0, 0}, {5, Fast, Fast, 10000 * Us, 0, 1, 0, -held[i]}};
        quiet();
        const uint64_t both = at_once(two, 2, SECONDS(10), &id);
        CHECK(both >= SECONDS(3) && both < SECONDS(3) + Late && id == 14);
    }
    /* A loop on one processor, and on another one a page that is called rarely, with its site 3 ms, 100 us and 20 us deep
     * in the function. It is the loop that is paused. A window that begins on one processor and ends on the other is as
     * much shorter or longer as their TSCs differ. */
    static const uint64_t deep[][2] = {{3000 * Us, 7940 * Us}, {100 * Us, 1000 * Us}, {20 * Us, 300 * Us}, {0, 250 * Us}};
    static const int64_t apart[] = {0, 100 * Us, -100 * Us, 1000 * Us, -1000 * Us};
    for (unsigned i = 0; i < 4 * sizeof apart / sizeof apart[0]; ++i) {
        const Calls two[] = {{3, Fast, Fast, 0, 0, 1, 0, 0}, {5, Fast, Fast, deep[i / 5][1], 0, 1, deep[i / 5][0], apart[i % 5], 86 * Us}};
        quiet();
        const uint64_t both = at_once(two, 2, SECONDS(10), &id);
        CHECK(both + 1000 * Us >= SECONDS(3) && both < SECONDS(3) + Late && id == 14);
    }
    /* The rare one alone, 200 times a second and 1 ms deep, once the cost is known from any processor. */
    const Calls rare = {5, Fast, Fast, 4000 * Us, 0, 1, 1000 * Us, 0};
    quiet();
    CHECK(!calls(&loop[5], 9 * Fast, &id) && !calls(&rare, SECONDS(60), &id) && !id);
    /* Four loops at once count as one: 2.1 s of them pause nothing, and longer ones are paused as one would be. */
    const Calls four[] = {loop[1], loop[1], loop[1], loop[1]};
    quiet();
    for (unsigned n = 0; n < 4; ++n) {
        CHECK(!at_once(four, 4, SECONDS(21) / 10, &id) && !id);
        now += SECONDS(3);
    }
    const uint64_t together = at_once(four, 4, SECONDS(10), &id);
    CHECK(together >= SECONDS(9) / 4 && together < SECONDS(3) + SECONDS(9) / 4 + Late && id == 14);
    /* A loop on one processor, and on three others a page whose calls cost 17 % of the time together, 20 us deep. They
     * count for more than the loop does, and it is the loop that is paused all the same. */
    const Calls busy = {5, Fast, Fast, 162 * Us, 0, 1, 20 * Us, 0, 20 * Us};
    const Calls beside[] = {loop[1], busy, busy, busy};
    quiet();
    const uint64_t loops = at_once(beside, 4, SECONDS(10), &id);
    CHECK(loops >= SECONDS(3) && loops < SECONDS(3) + Late && id == 14);
    /* Four processors that loop at the same time and rest for as long: half of the time, however short the turns. */
    static const unsigned turns[] = {8, 12, 25, 40, 60, 400};
    for (unsigned i = 0; i < 2 * sizeof turns / sizeof turns[0]; ++i) {
        const uint64_t turn = turns[i / 2] * 1000 * Us;
        const Calls *k = &loop[i & 1];
        const Calls same[] = {*k, *k, *k, *k};
        id = 0;
        quiet();
        for (const uint64_t begin = now; now - begin < SECONDS(12) && !id; now += turn) (void)at_once(same, 4, turn, &id);
        CHECK(!id);
    }
    /* The time behind an exit is that of its own page, not of the one that comes next. */
    quiet();
    id = 0;
    for (unsigned n = 0; n < 200000 && !id; ++n) {
        mover[0].came = 0;
        mover[0].page = (uint8_t)(n & 1 ? 6 : 4);
        id = ip_trap_many(&traps, &mover[0], 0, 0, now, Hz);
        now += n & 1 ? Fast : 7 * Fast;
    }
    CHECK(id == 14);
    /* 23000 exits in a second that cost 4 us each, evenly: as many as are never too much. */
    const Calls most = {3, Fast, Fast, 3 * (Hz / 23000 - Fast), 0, 1, 0, 0};
    quiet();
    CHECK(!calls(&most, SECONDS(60), &id));
    return 0;
}

/* ---- A: 1 TiB of WB memory, the block at 40000000h and what is shown for it behind ---- */
enum { Block = 0x40000000, BlockBytes = 0x1800000, Pages = BlockBytes >> 12 };
#define TOP UINT64_C(0x123456000)
static IpTrack t;
static IpMap map;
static IpMapCpu types;
static IpView view;
static uint64_t *tables;

static int build(void)
{
    IpMapHidden hidden = {Block, BlockBytes, Block + BlockBytes};
    const uint64_t top[2] = {TOP, 0};
    BOOLEAN flush = FALSE;
    uint32_t msr;
    memset(&t, 0, sizeof t);
    memset(&types, 0, sizeof types);
    memset(&view, 0, sizeof view);
    memset(&cpu, 0, sizeof cpu);
    ip_map_cpu_init(&types, 0x2fd3fbff, 0x3028, 0, 0x0007040600070406ull);
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&types, i)) != 0; ++i)
        ip_map_cpu_set(&types, msr, msr == 0xfe ? 0x508 : msr == 0x2ff ? 0xc06 : msr >= 0x250 && msr <= 0x26f ? 0x0606060606060606ull : 0);
    if (!tables) tables = _aligned_malloc(BlockBytes, 4096);
    CHECK(tables);
    memset(tables, 0xcc, BlockBytes);
    StockNptPool pool = {.virt = tables, .phys = Block, .pages = Pages};
    CHECK(!ip_map_build(&map, &types, &hidden, 1, pool) && !ip_view_begin(&map, &types, &view, top, &flush));
    ip_view_sync(&map, &view);
    ip_track_begin(&t, IpTrackKeepFirst, 1000000, 0);
    ip_track_deny(&map, &view, &t, &flush);
    return 0;
}
typedef struct { uint64_t frame; unsigned rights, shift; } Walk;
static Walk walk(uint64_t root, uint64_t gpa)
{
    Walk w = {.rights = 7};
    for (unsigned shift = 39;; shift -= 9) {
        if (root < Block || root - Block >= BlockBytes || (root & 0xfff)) return (Walk){.shift = 99};
        const uint64_t e = tables[(root - Block) / 8 + (gpa >> shift & 511)], address = e & 0x000ffffffffff000ull;
        if (!(e & 1)) return (Walk){.shift = 98};
        if (!(e >> 1 & 1)) w.rights &= ~2u;
        if (!(e >> 2 & 1)) return (Walk){.shift = 97};
        if (e >> 63) w.rights &= ~4u;
        if (shift == 12 || (shift != 39 && (e >> 7 & 1))) {
            const uint64_t span = (1ull << shift) - 1;
            w.frame = (address & ~span) + (gpa & span & ~0xfffull);
            w.shift = shift;
            return w;
        }
        root = address;
    }
}
static const char *put(uint64_t frame, IpTrackState state)
{
    BOOLEAN flush = FALSE;
    ip_track_find(&t, frame, 1)->state = (uint8_t)state;
    return ip_track_put(&map, &view, &t, frame, state, &flush);
}
/* A leads everywhere to the place that W leads to, with the rights to read and write that W has there. Only the pages
 * in `code` run. */
static int as_built(void)
{
    for (unsigned n = 0; n < 2 + 512 + 1024 + 1024; ++n) {
        const uint64_t gpa = n < 2 ? cpu.code[n] : n < 514 ? (TOP & ~0x1fffffull) + 0x1000ull * (n - 2)
                           : n < 1538 ? (TOP & ~0x3fffffffull) + 0x100000ull * (n - 514) : 0x40000000ull * (n - 1538);
        const Walk w = walk(view.table[0], gpa), a = walk(cpu.table[0], gpa);
        const unsigned runs = gpa && (gpa == cpu.code[0] || gpa == cpu.code[1]) ? 4 : 0;
        CHECK(a.shift == w.shift && a.frame == w.frame && a.rights == ((w.rights & 3) | runs));
    }
    return 0;
}
/* Every entry of A's tables on the way to code[0], all 64 bits: W's with NX, but for the way itself. */
static int exact(void)
{
    uint64_t from = view.table[0];
    for (unsigned level = 0; level < 4; ++level) {
        const unsigned shift = 39 - 9 * level, way = cpu.code[0] >> shift & 511;
        const uint64_t *w = &tables[(from - Block) / 8], *a = &tables[(cpu.table[level] - Block) / 8];
        for (unsigned i = 0; i < 512; ++i) {
            if (i != way) CHECK(a[i] == (w[i] ? w[i] | 1ull << 63 : 0));
            else if (level < 3) CHECK(a[i] == (cpu.table[level + 1] | 0x27)); /* P, R/W, U/S, A */
            else CHECK(a[i] == (w[i] & ~(1ull << 63)));
        }
        from = w[way] & 0x000ffffffffff000ull;
    }
    return 0;
}
/* windows.h is not included: its BOOLEAN is not the firmware's. */
__declspec(dllimport) int __stdcall VirtualProtect(void *address, size_t bytes, unsigned long protect, unsigned long *was);
enum { ReadOnly = 2, ReadWrite = 4, AllTables = 0x7f };
/* Build A while some of its tables cannot be written: bit n for table[n].
 * @return 1: there was a store into one of them, be it of the value that was there. */
static int stores(unsigned shut)
{
    volatile int stored = 0;
    unsigned long was;
    for (unsigned i = 0; i < 7; ++i)
        if ((shut >> i & 1) && !VirtualProtect(&tables[(cpu.table[i] - Block) / 8], 0x1000, ReadOnly, &was)) return 2;
    __try {
        ip_trap_build(&map, &view, &t, &cpu);
    } __except (1) {
        stored = 1;
    }
    for (unsigned i = 0; i < 7; ++i)
        if ((shut >> i & 1) && !VirtualProtect(&tables[(cpu.table[i] - Block) / 8], 0x1000, ReadWrite, &was)) return 2;
    return stored;
}
/* Only what is another entry is stored, and all of that. Behind check_roots(): the pages have their tables. */
static int check_stores(void)
{
    static const uint64_t at[] = {TOP + 0x1000, TOP + 0x2000, TOP ^ 0x8000000000};
    for (unsigned i = 0; i < 3; ++i) CHECK(!put(at[i], IpTrackRun));
    cpu.code[0] = at[0];
    cpu.code[1] = 0;
    ++cpu.moves;
    ip_trap_build(&map, &view, &t, &cpu);
    OK(exact());

    /* The program was in other pages and comes again: A is old by its count, and nothing is stored. */
    ip_trap_leave(&cpu);
    cpu.code[0] = at[0];
    CHECK(ip_trap_old(&t.traps, &cpu) && !stores(AllTables) && !ip_trap_old(&t.traps, &cpu));
    OK(exact());
    /* A page of the same 2 MiB: the three tables above stay as they are, and the last one does not. */
    cpu.code[0] = at[1];
    ++cpu.moves;
    CHECK(!stores(AllTables & ~(1u << 3)));
    OK(exact());
    OK(as_built());
    cpu.code[0] = at[0];
    ++cpu.moves;
    CHECK(stores(1u << 3) == 1);
    ip_trap_build(&map, &view, &t, &cpu);
    OK(exact());

    /* Whatever a table has, also if one bit alone is another one: a right, a place, a memory type, A or D. In the entry on
     * the way, in one beside it, and in one that is not there. */
    for (unsigned level = 0; level < 4; ++level) for (unsigned bit = 0; bit < 64; ++bit) for (unsigned beside = 0; beside < 3; ++beside) {
        uint64_t *a = &tables[(cpu.table[level] - Block) / 8];
        a[((at[0] >> (39 - 9 * level) & 511) + beside * 255) & 511] ^= 1ull << bit;
        ++cpu.moves;
        ip_trap_build(&map, &view, &t, &cpu);
        OK(exact());
    }
    /* Tables that others have had, as ip_track_take() gives them. */
    for (unsigned i = 0; i < 7; ++i) memset(&tables[(cpu.table[i] - Block) / 8], 0xcc, 0x1000);
    cpu.code[1] = at[2];
    ++cpu.moves;
    ip_trap_build(&map, &view, &t, &cpu);
    OK(as_built());

    /* One right changes in W: the state of the page itself, which A had let run. */
    cpu.code[1] = 0;
    ++cpu.moves;
    ip_trap_build(&map, &view, &t, &cpu);
    CHECK(walk(cpu.table[0], at[0]).rights == 5 && !put(at[0], IpTrackWritten) && ip_trap_old(&t.traps, &cpu));
    ip_trap_build(&map, &view, &t, &cpu);
    CHECK(walk(cpu.table[0], at[0]).rights == 3);
    return 0;
}
static int check_roots(void)
{
    /* in the 2 MiB of the watched frame, in the next ones, in another GiB and in other 512 GiB */
    static const uint64_t at[] = {TOP + 0x1000, TOP + 0x2000, TOP ^ 0x200000, TOP ^ 0x40000000, TOP ^ 0x8000000000};
    enum { Frames = sizeof at / sizeof at[0] };
    BOOLEAN flush = FALSE;
    OK(build());
    for (unsigned i = 0; i < Frames; ++i) CHECK(!put(at[i], IpTrackRun) && walk(view.table[0], at[i]).rights == 5);
    /* A page with sites loses the right to run in W, and keeps losing it at each change of its state. */
    t.traps.page[0].sites = 1;
    t.traps.page[0].frame = at[2];
    uint32_t epoch = t.traps.epoch;
    ip_trap_right(&map, &view, &t, ip_track_find(&t, at[2], 0), 0, &flush);
    CHECK(flush && t.traps.epoch != epoch && walk(view.table[0], at[2]).rights == 1 && walk(map.root, at[2]).rights == 5);
    CHECK(!put(at[2], IpTrackWritten) && walk(view.table[0], at[2]).rights == 3);
    CHECK(!put(at[2], IpTrackRun) && walk(view.table[0], at[2]).rights == 1);

    const UINT32 pages = t.pages, used = map.pool.used;
    t.pages = IpTrackTables - 13;
    CHECK(!ip_trap_room(&map, &t, 2) && ip_trap_room(&map, &t, 1) && ip_trap_room(&map, &t, 0));
    t.pages = pages;
    map.pool.used = map.pool.pages - 6;
    CHECK(!ip_trap_room(&map, &t, 1));
    map.pool.used = used;
    CHECK(ip_trap_room(&map, &t, 1));
    ip_trap_take(&map, &t, &cpu);
    CHECK(t.pages == pages + 7 && map.pool.used == used + 7);
    ip_trap_take(&map, &t, &cpu); /* it has them */
    CHECK(t.pages == pages + 7);
    for (unsigned i = 0; i < 7; ++i) for (unsigned k = 0; k < i; ++k) CHECK(cpu.table[i] && cpu.table[i] != cpu.table[k]);

    /* each page alone, and each pair in both orders */
    for (unsigned i = 0; i < Frames; ++i) for (unsigned k = 0; k < Frames; ++k) {
        cpu.code[0] = at[i];
        cpu.code[1] = i == k ? 0 : at[k];
        ++cpu.moves;
        CHECK(ip_trap_old(&t.traps, &cpu));
        ip_trap_build(&map, &view, &t, &cpu);
        CHECK(!ip_trap_old(&t.traps, &cpu));
        OK(as_built());
    }
    /* What changes in W makes A old. A page that was written does not run in A either. */
    cpu.code[0] = at[2];
    cpu.code[1] = 0;
    CHECK(!put(at[2], IpTrackWritten) && ip_trap_old(&t.traps, &cpu));
    ip_trap_build(&map, &view, &t, &cpu);
    CHECK(walk(cpu.table[0], at[2]).rights == 3);
    CHECK(!put(at[2], IpTrackRun));
    ip_trap_build(&map, &view, &t, &cpu);
    OK(as_built());

    /* Without its sites it runs in W again: no right is taken, so nobody has to flush for that. */
    t.traps.page[0].sites = 0;
    flush = FALSE;
    ip_trap_right(&map, &view, &t, ip_track_find(&t, at[2], 0), 1, &flush);
    CHECK(!flush && walk(view.table[0], at[2]).rights == 5 && ip_trap_old(&t.traps, &cpu));
    return 0;
}
static int check_gate(void)
{
    static uint8_t vmcb[0x1000];
    const uint64_t root = 0x5000, other = 0x6000;
    anew();
    CHECK(!ip_trap_gate(vmcb, &cpu));
    cpu.code[0] = A;
    cpu.table[0] = root;
    cpu.moves = cpu.built = 1;
    memcpy(vmcb + 0x0b0, &other, 8);
    CHECK(is(ip_trap_gate(vmcb, &cpu), "TRAP OLD"));
    memcpy(vmcb + 0x0b0, &root, 8);
    CHECK(is(ip_trap_gate(vmcb, &cpu), "TRAP STALE"));
    vmcb[0x05c] = 3;
    CHECK(!ip_trap_gate(vmcb, &cpu));
    vmcb[0x05c] = 0;
    CHECK(!ip_trap_gate(vmcb, &cpu)); /* the same A as at the last entry */
    ++cpu.epoch;
    CHECK(is(ip_trap_gate(vmcb, &cpu), "TRAP STALE"));
    ++cpu.moves;
    CHECK(is(ip_trap_gate(vmcb, &cpu), "TRAP OLD"));
    return 0;
}

int main(void)
{
    if (check_arm() || check_frames() || check_visits() || check_hits() || check_silent() || check_many() || check_roots() || check_stores() ||
        check_gate())
        return 1;
    puts("ip_trap: all checks passed");
    return 0;
}
