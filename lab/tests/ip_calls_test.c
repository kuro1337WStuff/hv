/* Host test of firmware/ip_calls.h: the ranges and what refuses them, the side of a frame, the ways between the two
 * roots, the counts by place up to a full table, the pause, and the list for the PC.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_calls_test.c */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../../firmware/ip_calls.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

#define LIBRARY UINT64_C(0x7ff800000000)
#define PROGRAM UINT64_C(0x7ff600001000)
enum { Bytes = 0x5000 };
static IpCalls calls, before;
static IpCallCpu cpu;

static const char *anew(void)
{
    memset(&calls, 0, sizeof calls);
    memset(&cpu, 0, sizeof cpu);
    return ip_calls_name(&calls, LIBRARY, LIBRARY + Bytes, 1000);
}
static const IpCallPlace *place(uint64_t function, uint64_t back)
{
    for (unsigned i = 0; i < IpCallPlaces; ++i)
        if (calls.place[i].count && calls.place[i].function == function && calls.place[i].back == back) return &calls.place[i];
    return 0;
}
/* Every call is in a place or in `unplaced`. */
static int adds_up(void)
{
    uint64_t sum = calls.seen.unplaced, places = 0;
    for (unsigned i = 0; i < IpCallPlaces; ++i) {
        sum += calls.place[i].count;
        places += calls.place[i].count != 0;
    }
    return sum == calls.seen.calls && places == calls.seen.places;
}

static int check_ranges(void)
{
    static const uint64_t bad[][2] = {
        {LIBRARY, LIBRARY}, {LIBRARY + 0x1000, LIBRARY}, {LIBRARY + 1, LIBRARY + 0x1000}, {LIBRARY, LIBRARY + 0xfff},
        {0, 0x1000}, {0x7ffffffff000, 0x800000001000}, {0xffff800000000000, 0xffff800000001000}};
    memset(&calls, 0, sizeof calls);
    memset(&before, 0, sizeof before);
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) CHECK(is(ip_calls_name(&calls, bad[i][0], bad[i][1], 5), "CALLS RANGE"));
    CHECK(!memcmp(&calls, &before, sizeof calls) && ip_calls_side(&calls, LIBRARY, 0) == IpCallBoth);

    CHECK(!ip_calls_name(&calls, 0x1000, 0x2000, 7) && !ip_calls_name(&calls, 0x7ffffffff000, 0x800000000000, 8));
    CHECK(calls.seen.number == 1 && calls.seen.state == IpCallsOn && calls.seen.ranges == 2 && calls.seen.began == 7);

    /* All of a range that is there changes nothing; one that reaches beyond it does. */
    CHECK(!anew());
    CHECK(is(ip_calls_name(&calls, LIBRARY, LIBRARY + Bytes, 9), "CALLS TWICE"));
    CHECK(is(ip_calls_name(&calls, LIBRARY + 0x1000, LIBRARY + 0x2000, 9), "CALLS TWICE") && calls.seen.ranges == 1);
    CHECK(!ip_calls_name(&calls, LIBRARY + 0x4000, LIBRARY + Bytes + 0x1000, 9) && calls.seen.ranges == 2);
    CHECK(!ip_calls_name(&calls, LIBRARY - 0x1000, LIBRARY + 0x1000, 9) && calls.seen.ranges == 3);

    CHECK(!anew());
    for (uint64_t i = 1; i < IpCallRanges; ++i) CHECK(!ip_calls_name(&calls, 0x100000 * i, 0x100000 * i + 0x1000, 9));
    memcpy(&before, &calls, sizeof calls);
    CHECK(is(ip_calls_name(&calls, 0x100000 * IpCallRanges, 0x100000 * IpCallRanges + 0x1000, 9), "CALLS RANGES"));
    CHECK(!memcmp(&calls, &before, sizeof calls) && calls.seen.began == 1000);
    CHECK(ip_calls_side(&calls, 0x100000 * (IpCallRanges - 1), 0) == IpCallLibrary);
    return 0;
}

static int check_sides(void)
{
    CHECK(!anew());
    CHECK(ip_calls_side(&calls, LIBRARY - 1, 0) == IpCallProgram && ip_calls_side(&calls, LIBRARY, 0) == IpCallLibrary);
    CHECK(ip_calls_side(&calls, LIBRARY + Bytes - 1, 0) == IpCallLibrary && ip_calls_side(&calls, LIBRARY + Bytes, 0) == IpCallProgram);
    CHECK(ip_calls_side(&calls, LIBRARY, 1) == IpCallBoth && ip_calls_side(&calls, PROGRAM, 1) == IpCallBoth);
    CHECK(!ip_calls_named(&calls, LIBRARY - 1) && ip_calls_named(&calls, LIBRARY) && ip_calls_named(&calls, LIBRARY + Bytes - 1));
    CHECK(!ip_calls_named(&calls, LIBRARY + Bytes) && !ip_calls_named(&calls, 0));
    CHECK(!ip_calls_name(&calls, PROGRAM & ~UINT64_C(0xfff), PROGRAM + 0x1000, 9) && ip_calls_side(&calls, PROGRAM, 0) == IpCallLibrary);

    /* A call and its return; what stays on its side, and what may run on both, is no way at all. */
    CHECK(!anew());
    CHECK(ip_calls_go(&calls, &cpu, IpCallProgram, 3) == IpCallStays && ip_calls_go(&calls, &cpu, IpCallBoth, 3) == IpCallStays);
    CHECK(ip_calls_go(&calls, &cpu, IpCallLibrary, 3) == IpCallComes && cpu.library);
    CHECK(ip_calls_go(&calls, &cpu, IpCallLibrary, 3) == IpCallStays && ip_calls_go(&calls, &cpu, IpCallBoth, 0) == IpCallStays && cpu.library);
    CHECK(!calls.seen.returns && ip_calls_go(&calls, &cpu, IpCallProgram, 3) == IpCallMoves && !cpu.library && calls.seen.returns == 1);
    /* Below CPL 3 it changes the root all the same, and nobody has called. */
    CHECK(ip_calls_go(&calls, &cpu, IpCallLibrary, 0) == IpCallMoves && cpu.library);
    CHECK(ip_calls_go(&calls, &cpu, IpCallProgram, 0) == IpCallMoves && !cpu.library && calls.seen.returns == 1);
    /* The count is the caller's, who has to read the stack for it. */
    CHECK(!calls.seen.calls && !calls.seen.places);
    return 0;
}

static int check_counts(void)
{
    CHECK(!anew());
    ip_calls_count(&calls, LIBRARY, PROGRAM, 2000);
    ip_calls_count(&calls, LIBRARY, PROGRAM, 3000);
    ip_calls_count(&calls, LIBRARY, PROGRAM, 2990); /* on a processor whose TSC is behind */
    ip_calls_count(&calls, LIBRARY, PROGRAM + 5, 4000);
    ip_calls_count(&calls, LIBRARY + 0x10, PROGRAM, 5000);
    ip_calls_count(&calls, LIBRARY + 0x10, 0, 6000);
    const IpCallPlace *p = place(LIBRARY, PROGRAM);
    CHECK(p && p->count == 3 && p->first == 2000 && p->last == 3000);
    p = place(LIBRARY, PROGRAM + 5);
    CHECK(p && p->count == 1 && p->first == 4000 && p->last == 4000);
    CHECK(place(LIBRARY + 0x10, PROGRAM) && place(LIBRARY + 0x10, 0) && calls.seen.places == 4 && calls.seen.calls == 6 && adds_up());

    /* Two return addresses whose search begins at the same place of the table are two places all the same. */
    CHECK(!anew());
    ip_calls_count(&calls, LIBRARY, PROGRAM, 1);
    uint64_t slot = 0, twin = 0;
    CHECK(ip_calls_next(&calls, &slot));
    for (uint64_t back = PROGRAM + 1; !twin && back < PROGRAM + 1000000; ++back) {
        memset(calls.place, 0, sizeof calls.place);
        calls.seen.places = 0;
        ip_calls_count(&calls, LIBRARY, back, 1);
        if (calls.place[slot].count) twin = back;
    }
    CHECK(twin && !anew());
    ip_calls_count(&calls, LIBRARY, PROGRAM, 1);
    ip_calls_count(&calls, LIBRARY, twin, 2);
    CHECK(calls.seen.places == 2 && place(LIBRARY, PROGRAM) && place(LIBRARY, PROGRAM)->count == 1);
    CHECK(place(LIBRARY, twin) && place(LIBRARY, twin)->count == 1 && adds_up());
    /* And two functions that are called from one address. */
    twin = 0;
    for (uint64_t function = LIBRARY + 0x10; !twin && function < LIBRARY + 0x1000000; function += 0x10) {
        memset(calls.place, 0, sizeof calls.place);
        calls.seen.places = 0;
        ip_calls_count(&calls, function, PROGRAM, 1);
        if (calls.place[slot].count) twin = function;
    }
    CHECK(twin && !anew());
    ip_calls_count(&calls, LIBRARY, PROGRAM, 1);
    ip_calls_count(&calls, twin, PROGRAM, 2);
    CHECK(calls.seen.places == 2 && place(LIBRARY, PROGRAM) && place(LIBRARY, PROGRAM)->count == 1);
    CHECK(place(twin, PROGRAM) && place(twin, PROGRAM)->count == 1 && adds_up());

    /* A full table: every place that it has goes on counting, and the rest is counted as such. */
    CHECK(!anew());
    for (uint64_t round = 0; round < 2; ++round)
        for (uint64_t i = 0; i < IpCallMost + 100; ++i) ip_calls_count(&calls, LIBRARY + 0x10 * (i % 64), PROGRAM + 7 * i, 1000 + i);
    CHECK(calls.seen.places == IpCallMost && calls.seen.unplaced == 200 && calls.seen.calls == 2 * (IpCallMost + 100) && adds_up());
    for (uint64_t i = 0; i < IpCallMost; ++i) {
        p = place(LIBRARY + 0x10 * (i % 64), PROGRAM + 7 * i);
        CHECK(p && p->count == 2 && p->first == 1000 + i);
    }
    CHECK(!place(LIBRARY + 0x10 * (IpCallMost % 64), PROGRAM + 7 * IpCallMost));

    /* The search goes on at the beginning of the table. */
    CHECK(!anew());
    uint64_t end = 0;
    for (uint64_t i = 1; !end && i < 1000000; ++i) {
        ip_calls_count(&calls, i, i, 1);
        if (calls.place[IpCallPlaces - 1].count) end = i;
        memset(calls.place, 0, sizeof calls.place);
        calls.seen.places = 0;
    }
    CHECK(end);
    calls.place[IpCallPlaces - 1].count = 1; /* another one has the place that `end` would get */
    ip_calls_count(&calls, end, end, 1);
    CHECK(calls.place[0].count == 1 && calls.place[0].function == end && calls.place[IpCallPlaces - 1].count == 1);
    return 0;
}

static int check_pause(void)
{
    CHECK(!anew());
    CHECK(is(ip_calls_again(&calls, 5), "CALLS NOT PAUSED"));
    ip_calls_count(&calls, LIBRARY, PROGRAM, 2000);
    CHECK(ip_calls_pause(&calls, 3000) && !ip_calls_pause(&calls, 3500));
    CHECK(calls.seen.state == IpCallsHot && calls.seen.stopped == 3000 && calls.seen.pauses == 1 && !calls.seen.missed);
    /* What was counted stays, and nobody is on a side. A range that is named now counts from `again` on. */
    CHECK(calls.seen.calls == 1 && place(LIBRARY, PROGRAM) && ip_calls_side(&calls, LIBRARY, 0) == IpCallBoth);
    CHECK(ip_calls_named(&calls, LIBRARY)); /* for the list, which the PC reads in a pause too */
    CHECK(!ip_calls_name(&calls, LIBRARY + 0x100000, LIBRARY + 0x101000, 4000) && calls.seen.state == IpCallsHot && calls.seen.number == 1);
    CHECK(calls.seen.calls == 1 && calls.seen.began == 1000 && ip_calls_side(&calls, LIBRARY + 0x100000, 0) == IpCallBoth);
    CHECK(!ip_calls_again(&calls, 10000) && calls.seen.state == IpCallsOn && calls.seen.missed == 7000 && calls.seen.stopped == 3000);
    CHECK(ip_calls_side(&calls, LIBRARY + 0x100000, 0) == IpCallLibrary && ip_calls_side(&calls, LIBRARY, 0) == IpCallLibrary);
    ip_calls_count(&calls, LIBRARY, PROGRAM, 11000);
    CHECK(place(LIBRARY, PROGRAM)->count == 2);
    /* The times of all pauses add up, and one that is over before it began counts nothing. */
    CHECK(ip_calls_pause(&calls, 20000) && !ip_calls_again(&calls, 20500) && calls.seen.missed == 7500);
    CHECK(ip_calls_pause(&calls, 30000) && !ip_calls_again(&calls, 29000) && calls.seen.missed == 7500 && calls.seen.pauses == 3);

    /* The end: the count stops with it, or has stopped with the pause before. */
    CHECK(ip_calls_end(&calls, IpCallsOverTrack, 40000) && calls.seen.stopped == 40000 && calls.seen.state == IpCallsOverTrack);
    CHECK(!ip_calls_end(&calls, IpCallsOverOrder, 41000) && calls.seen.state == IpCallsOverTrack && calls.seen.stopped == 40000);
    CHECK(!ip_calls_pause(&calls, 42000) && is(ip_calls_again(&calls, 42000), "CALLS NOT PAUSED"));
    CHECK(place(LIBRARY, PROGRAM)->count == 2 && ip_calls_side(&calls, LIBRARY, 0) == IpCallBoth);
    CHECK(!ip_calls_name(&calls, PROGRAM, PROGRAM + 0x1000, 50000) && calls.seen.number == 2 && calls.seen.state == IpCallsOn);
    CHECK(calls.seen.began == 50000 && calls.seen.ranges == 1 && !calls.seen.calls && !calls.seen.places && !calls.seen.pauses &&
          !calls.seen.missed && !calls.seen.stopped && !place(LIBRARY, PROGRAM));
    CHECK(ip_calls_side(&calls, LIBRARY, 0) == IpCallProgram && ip_calls_pause(&calls, 51000));
    CHECK(ip_calls_end(&calls, IpCallsOverOrder, 60000) && calls.seen.stopped == 51000);

    CHECK(is(ip_calls_state_name(IpCallsNever), "NEVER") && is(ip_calls_state_name(IpCallsOn), "ON"));
    CHECK(is(ip_calls_state_name(IpCallsHot), "HOT") && is(ip_calls_state_name(IpCallsOverOrder), "ORDER"));
    CHECK(is(ip_calls_state_name(IpCallsOverTrack), "TRACK"));
    return 0;
}

static int check_list(void)
{
    uint64_t which = 0, sum = 0, n = 0;
    CHECK(!anew() && !ip_calls_next(&calls, &which) && which == IpCallPlaces);
    for (uint64_t i = 0; i < 300; ++i) for (uint64_t k = 0; k <= i % 3; ++k) ip_calls_count(&calls, LIBRARY + i, PROGRAM, i);
    which = 0;
    for (const IpCallPlace *p; (p = ip_calls_next(&calls, &which)) != 0; ++which, ++n) {
        CHECK(p == &calls.place[which]);
        /* Calls go on between two steps of the list. They move no place. */
        ip_calls_count(&calls, LIBRARY, PROGRAM, 1000);
        if (p->function == LIBRARY) continue;
        CHECK(p->count == 1 + (p->function - LIBRARY) % 3);
        sum += p->count;
    }
    CHECK(n == 300 && sum == 599 && calls.seen.places == 300);
    which = UINT64_MAX;
    CHECK(!ip_calls_next(&calls, &which) && which == UINT64_MAX);
    return 0;
}

int main(void)
{
    if (check_ranges() || check_sides() || check_counts() || check_pause() || check_list()) return 1;
    puts("ip_calls: all checks passed");
    return 0;
}
