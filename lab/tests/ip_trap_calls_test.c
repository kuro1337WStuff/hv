/* Host test of the judge in firmware/ip_trap.h with the call view beside the page traps: one budget for both, and
 * the one that costs the most is paused. What it does with traps alone is in ip_trap_test.c.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_trap_calls_test.c */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_TRAPS 1
#define HV_CALLS 1
#include "../../firmware/ip_trap.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)

/* A TSC of 1 GHz, so that a tick is 1 ns. */
enum { Hz = 1000000000, Us = 1000, Slow = 400 * Us, Fast = 4 * Us, Late = Hz / IpTrapBeats + 10 * Slow, Trap = 14, Cpus = 4 };
#define SECONDS(n) ((uint64_t)(n) * Hz)
#define CODE UINT64_C(0x7ff600001000)
static IpTraps traps;
static IpTrapCpu cpu[Cpus];
static uint64_t now;

/* A loop on a processor of its own. */
typedef struct {
    int trap;        /* 1: a function with a site at its first instruction; 2: with one behind it; 0: calls of a library */
    uint64_t change; /* what an exit costs */
    uint64_t own;    /* the program's time behind each round */
} Loop;

static void quiet(void)
{
    memset(&traps, 0, sizeof traps);
    memset(cpu, 0, sizeof cpu);
    now = SECONDS(100);
    for (unsigned p = 0; p < IpTrapPages; ++p) traps.page[p].id = 11 + (long)p;
    ip_trap_calls_begin(&traps);
}
/* All of them at the same time. @return ticks until something has to be paused, 0: not in that time. */
static uint64_t run(const Loop *loop, unsigned n, uint64_t time, long *id)
{
    uint64_t next[Cpus] = {0};
    unsigned step[Cpus] = {0};
    const uint64_t begin = now;
    for (*id = 0;;) {
        unsigned on = 0;
        for (unsigned i = 1; i < n; ++i) if (next[i] < next[on]) on = i;
        now = begin + next[on];
        if (next[on] >= time) return 0;
        IpTrapCpu *c = &cpu[on];
        const unsigned steps = loop[on].trap ? 3 : 2, at = step[on]++ % steps;
        if (loop[on].trap) {
            if (!at) c->page = 1 + 3;
            c->came = !at;
            *id = ip_trap_many(&traps, c, at == 1, at == 2 ? 0x5000 : at && loop[on].trap == 2 ? CODE + 0x20 : CODE, now, Hz);
        } else *id = ip_trap_many_calls(&traps, c, now, Hz);
        if (*id) return now - begin;
        next[on] += loop[on].change + (at == steps - 1 ? loop[on].own : 0);
    }
}

static int check_alone(void)
{
    static const Loop busy[] = {{0, Slow, 0}, {0, Fast, 0}}, even[] = {{0, Fast, 60 * Us}, {0, Fast, 44 * Us}, {0, Slow, 9000 * Us}};
    long id;
    for (unsigned i = 0; i < 2; ++i) {
        quiet();
        const uint64_t first = run(&busy[i], 1, SECONDS(10), &id);
        CHECK(first >= SECONDS(9) / 4 && first < SECONDS(3) + SECONDS(9) / 4 + Late && id == IpTrapOfCalls);
        CHECK(traps.share >= 750 && traps.share <= 1000);
        CHECK(!traps.page[IpTrapPages].took && !traps.page[IpTrapPages].sum && !traps.page[IpTrapPages].cost);
        /* Behind `again` it has a whole window, whatever it has cost before. */
        traps.page[IpTrapPages].took = traps.page[IpTrapPages].sum = traps.page[IpTrapPages].cost = SECONDS(3);
        ip_trap_calls_begin(&traps);
        CHECK(!traps.page[IpTrapPages].took && !traps.page[IpTrapPages].sum && !traps.page[IpTrapPages].cost && !traps.share);
        const uint64_t second = run(&busy[i], 1, SECONDS(10), &id);
        CHECK(second >= SECONDS(3) - Late && second < SECONDS(3) + Late && id == IpTrapOfCalls && traps.share >= 990);
    }
    for (unsigned i = 0; i < sizeof even / sizeof even[0]; ++i) {
        quiet();
        CHECK(!run(&even[i], 1, SECONDS(60), &id) && !id);
        /* Of the first one 4 us and 8 times 4 us count in each 68. */
        CHECK(i ? traps.share && traps.share <= 750 : traps.share >= 525 && traps.share <= 535);
    }
    /* The TSC jumps back in the middle of a window. That one is not judged, so it has no share. */
    quiet();
    CHECK(!run(&busy[1], 1, SECONDS(2), &id));
    CHECK(!ip_trap_many_calls(&traps, &cpu[0], now -= SECONDS(4), Hz) && !traps.share);
    /* A second of calls and a rest of twelve: the share is that of the whole window, however long it was. */
    quiet();
    CHECK(!run(&busy[1], 1, SECONDS(1), &id));
    CHECK(!ip_trap_many_calls(&traps, &cpu[0], now += SECONDS(12), Hz) && traps.share >= 70 && traps.share <= 80);
    /* A rest behind the very first exit is not what an exit costs: it is cut to what one can count for. */
    quiet();
    CHECK(!ip_trap_many_calls(&traps, &cpu[0], now, Hz) && !ip_trap_many_calls(&traps, &cpu[0], now += SECONDS(1), Hz));
    CHECK(traps.least[0] == Hz / IpTrapRate);
    return 0;
}

/* Each of the two is bearable alone, and both together are not. */
static int check_together(void)
{
    static const Loop traps_most[] = {{0, Fast, 60 * Us}, {1, Fast, 60 * Us}}, calls_most[] = {{0, Fast, 44 * Us}, {1, Fast, 88 * Us}};
    static const struct { const Loop *loop; long id; } pair[] = {{traps_most, Trap}, {calls_most, IpTrapOfCalls}};
    long id;
    for (unsigned i = 0; i < 2; ++i) {
        for (unsigned k = 0; k < 2; ++k) {
            quiet();
            CHECK(!run(&pair[i].loop[k], 1, SECONDS(30), &id) && !id);
        }
        quiet();
        const uint64_t both = run(pair[i].loop, 2, SECONDS(10), &id);
        CHECK(both >= SECONDS(3) && both < SECONDS(3) + Late && id == pair[i].id && traps.share >= 750); /* the share of both */
    }
    /* Libraries on three processors count as one view against a loop with a trap on the fourth. */
    static const Loop four[] = {{0, Fast, 44 * Us}, {0, Fast, 44 * Us}, {0, Fast, 44 * Us}, {1, Fast, 20 * Us}};
    quiet();
    CHECK(run(four, 4, SECONDS(10), &id) && id == IpTrapOfCalls);
    return 0;
}

/* A call behind a visit: the next hit is not the one of that visit, and the time is the view's. */
static int check_way(void)
{
    quiet();
    cpu[0].page = 1 + 3;
    cpu[0].came = 1;
    CHECK(!ip_trap_many(&traps, &cpu[0], 0, CODE, now, Hz) && cpu[0].entered == CODE);
    CHECK(!ip_trap_many_calls(&traps, &cpu[0], now += 100, Hz) && !cpu[0].entered && !cpu[0].came && traps.page[3].cost == 100);
    CHECK(!ip_trap_many(&traps, &cpu[0], 1, CODE, now += 50, Hz) && !traps.way && traps.page[IpTrapPages].cost == 50 && traps.page[3].cost == 100);
    CHECK(traps.least[0] == 50 && !traps.least[1]); /* a call loads another root, as a way does and a hit does not */
    CHECK(!ip_trap_many(&traps, &cpu[0], 0, CODE, now += 1000, Hz) && traps.least[0] == 50 && traps.least[1] == 1000);
    return 0;
}

/* A short time by chance in a loop without a rest: before it, or one in each second. The loop is paused all the same, and
 * a slow one behind a very short time a window later. Behind 1/60 the first window is still enough, which it is not if
 * `least` grows half as fast. An even program with such times is not paused. */
static int check_chance(void)
{
    static const Loop busy[] = {{0, Slow, 0}, {0, Fast, 0}};
    static const unsigned parts[] = {11, 12, 20, 60, 1000};
    long id;
    for (unsigned i = 0; i < 2 * sizeof parts / sizeof parts[0]; ++i) {
        const Loop *loop = &busy[i & 1];
        const unsigned part = parts[i / 2], windows = part == 1000 && loop->change == Slow ? 2 : 1;
        quiet();
        CHECK(!ip_trap_many_calls(&traps, &cpu[0], now, Hz) && !ip_trap_many_calls(&traps, &cpu[0], now += loop->change / part, Hz));
        CHECK(traps.least[0] == loop->change / part);
        now += loop->change;
        const uint64_t after = run(loop, 1, SECONDS(10), &id);
        CHECK(after >= SECONDS(3 * windows) - Late && after < SECONDS(3 * windows) + Late && id == IpTrapOfCalls);
    }
    for (unsigned i = 0; i < 2; ++i) {
        unsigned n = 0;
        quiet();
        for (id = 0; n < 10 && !id; ++n) {
            (void)run(&busy[i], 1, SECONDS(1), &id);
            now = cpu[0].last + busy[i].change / 20;
        }
        CHECK(id == IpTrapOfCalls && n <= 4);
    }
    /* 1000 exits in a second that cost 4 us each, and behind one of them the next comes at once. */
    quiet();
    for (unsigned n = 0; n < 60000; ++n) CHECK(!ip_trap_many_calls(&traps, &cpu[0], now += n % 1000 ? 1000 * Us : Fast, Hz));
    return 0;
}

/* What a way costs is known. However long the times behind the exits are, none is taken for more. */
static int check_known(void)
{
    for (int hit = 0; hit < 2; ++hit) {
        quiet();
        traps.way = Fast;
        cpu[0].page = 1 + 3;
        for (unsigned n = 0; n < 2000; ++n) CHECK(!ip_trap_many(&traps, &cpu[0], hit, CODE, now += 1000 * Us, Hz));
        CHECK(traps.way == Fast && traps.least[hit] > 100 * Fast && traps.page[3].cost == 1999 * Fast);
    }
    return 0;
}

/* One exit that took a twelfth of the others hides for a while what they cost. It must not outlive its view, nor reach the
 * first trap. */
static int check_anew(void)
{
    static const Loop busy[] = {{0, Slow, 0}, {2, Slow, 0}};
    static IpDebugList list;
    unsigned which;
    long id;
    for (unsigned trap = 0; trap < 2; ++trap) {
        quiet();
        CHECK(!ip_trap_many_calls(&traps, &cpu[0], now, Hz) && !ip_trap_many_calls(&traps, &cpu[0], now += Slow / 12, Hz));
        CHECK(traps.least[0] == Slow / 12);
        now += SECONDS(1000);
        memset(&list, 0, sizeof list);
        if (trap) CHECK(!ip_trap_arm(&traps, &list, CODE + 0x20, 3, 1, &which));
        else ip_trap_calls_begin(&traps);
        CHECK(!traps.way && !traps.least[0] && !traps.least[1]);
        const uint64_t after = run(&busy[trap], 1, SECONDS(60), &id);
        CHECK(after >= SECONDS(3) - Late && after < SECONDS(3) + Late && id == (trap ? Trap : IpTrapOfCalls));
    }
    /* Beside a trap it holds: for a view that begins, and for one more site. */
    traps.way = traps.least[0] = traps.least[1] = 5;
    ip_trap_calls_begin(&traps);
    CHECK(traps.way == 5 && traps.least[0] == 5 && traps.least[1] == 5);
    CHECK(!ip_trap_arm(&traps, &list, CODE + 0x1000, 3, 1, &which) && traps.way == 5 && traps.least[0] == 5 && traps.least[1] == 5);
    return 0;
}

int main(void)
{
    if (check_alone() || check_together() || check_way() || check_chance() || check_known() || check_anew()) return 1;
    puts("ip_trap_calls: all checks passed");
    return 0;
}
