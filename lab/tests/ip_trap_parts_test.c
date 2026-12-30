/* Host test of firmware/ip_trap_parts.h: which exits count, that their parts add up, and between which exits the time
 * outside is one of a trap. ip_outside_run_test.c with /DHV_TRAP_PARTS=1 has the places that read the clock.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_trap_parts_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_trap_parts.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
enum { Other = IpPartsKinds, Paused };

/** An exit at `at` whose judging takes `judge` ticks, and the way to the entry behind it 5. @return the TSC then. */
static uint64_t out(IpPartsCpu *c, uint64_t at, int kind, uint64_t judge)
{
    ip_parts_exit(c, at);
    ip_parts_end(c, IpPartExit, at + 3);
    if (kind == Paused) ip_parts_is(c, IpPartsOut);
    else if (kind != Other) ip_parts_is(c, (IpPartsKind)kind);
    ip_parts_end(c, IpPartJudge, at + 3 + judge);
    if (kind == Paused) ip_parts_none(c);
    ip_parts_enter(c, at + 8 + judge);
    return at + 8 + judge;
}

int main(void)
{
    static IpPartsCpu c;
    const IpPartsRow *in = &c.row[IpPartsIn], *hit = &c.row[IpPartsHit], *back = &c.row[IpPartsOut];

    /* The start of a processor is no exit. */
    ip_parts_start(&c);
    ip_parts_enter(&c, 500);
    CHECK(!in->exits && !hit->exits && !back->exits);

    /* A whole trap. The time in front of the way in is the program's. */
    uint64_t at = out(&c, 1000, IpPartsIn, 40);
    at = out(&c, at + 200, IpPartsHit, 10);
    at = out(&c, at + 300, IpPartsOut, 20);
    CHECK(in->exits == 1 && !in->gaps && !in->sum[IpPartOutside] && !in->most[IpPartOutside]);
    CHECK(in->sum[IpPartExit] == 3 && in->sum[IpPartJudge] == 40 && in->sum[IpPartLast] == 5 && in->sum[IpPartWhole] == 48);
    CHECK(hit->exits == 1 && hit->gaps == 1 && hit->sum[IpPartOutside] == 200 && hit->sum[IpPartWhole] == 18);
    CHECK(back->exits == 1 && back->gaps == 1 && back->sum[IpPartOutside] == 300 && back->sum[IpPartWhole] == 28);
    CHECK(!in->sum[IpPartStore] && !in->least[IpPartStore]);
    CHECK(in->sum[IpPartWhole] + hit->sum[IpPartOutside] + hit->sum[IpPartWhole] + back->sum[IpPartOutside] +
          back->sum[IpPartWhole] == at - 1000);

    /* Another exit between a way in and its hit: both of these count, and the time between them does not. */
    at = out(&c, at + 7000, IpPartsIn, 30);
    at = out(&c, at + 100, Other, 1000000);
    at = out(&c, at + 100, IpPartsHit, 60);
    CHECK(in->exits == 2 && hit->exits == 2 && hit->gaps == 1 && hit->sum[IpPartOutside] == 200);
    CHECK(in->sum[IpPartJudge] == 70 && in->least[IpPartJudge] == 30 && in->most[IpPartJudge] == 40);
    CHECK(hit->least[IpPartJudge] == 10 && hit->most[IpPartJudge] == 60);
    /* Nor does the time between two hits, or from a way out to the next. */
    at = out(&c, at + 100, IpPartsHit, 60);
    CHECK(hit->exits == 3 && hit->gaps == 1);
    at = out(&c, at + 90, IpPartsOut, 20);
    at = out(&c, at + 90, IpPartsOut, 20);
    CHECK(back->exits == 3 && back->gaps == 2 && back->least[IpPartOutside] == 90 && back->most[IpPartOutside] == 300);

    /* One that pauses a page is in no row, and the way in behind it has nothing of it. */
    at = out(&c, at + 90, Paused, 5000000);
    CHECK(back->exits == 3 && back->most[IpPartJudge] == 20);
    /* An INIT cuts an exit off: neither it nor the time since is counted. */
    at = out(&c, at + 90, IpPartsIn, 20);
    ip_parts_exit(&c, at + 90);
    ip_parts_is(&c, IpPartsHit);
    ip_parts_start(&c);
    ip_parts_enter(&c, at + 900000);
    at = out(&c, at + 900090, IpPartsHit, 5);
    CHECK(hit->exits == 4 && hit->gaps == 1 && hit->most[IpPartWhole] == 68 && in->exits == 3);

    /* A part that an exit does twice is added up. */
    ip_parts_exit(&c, at + 90);
    ip_parts_is(&c, IpPartsIn);
    ip_parts_end(&c, IpPartRead, at + 100);
    ip_parts_end(&c, IpPartWrite, at + 101);
    ip_parts_end(&c, IpPartRead, at + 130);
    ip_parts_enter(&c, at + 130);
    CHECK(in->sum[IpPartRead] == 39 && in->sum[IpPartWrite] == 1 && !in->least[IpPartRead]);

    /* The sum has every tick of an exit that is longer than the least and the most can say. */
    static IpPartsCpu slow;
    at = out(&slow, 100, IpPartsHit, UINT64_C(0x100000007));
    CHECK(slow.row[IpPartsHit].sum[IpPartJudge] == UINT64_C(0x100000007) && slow.row[IpPartsHit].most[IpPartJudge] == UINT32_MAX);
    CHECK(slow.row[IpPartsHit].least[IpPartJudge] == UINT32_MAX && slow.row[IpPartsHit].sum[IpPartWhole] == at - 100);
    (void)out(&slow, at + 100, IpPartsHit, 9);
    CHECK(slow.row[IpPartsHit].least[IpPartJudge] == 9 && slow.row[IpPartsHit].most[IpPartJudge] == UINT32_MAX);

    /* Two processors. One without an exit changes nothing, also not what is the least. */
    static IpPartsCpu other, idle;
    static IpPartsRow both;
    (void)out(&other, 100, IpPartsHit, 2);
    ip_parts_add(&both, &idle.row[IpPartsHit]);
    ip_parts_add(&both, hit);
    ip_parts_add(&both, &idle.row[IpPartsHit]);
    ip_parts_add(&both, &other.row[IpPartsHit]);
    CHECK(both.exits == 5 && both.gaps == 1 && both.sum[IpPartJudge] == hit->sum[IpPartJudge] + 2);
    CHECK(both.least[IpPartJudge] == 2 && both.most[IpPartJudge] == 60);
    CHECK(both.sum[IpPartOutside] == 200 && both.least[IpPartOutside] == 200 && both.most[IpPartOutside] == 200);

    /* Each part has a name of its own. */
    for (unsigned i = 0; i < IpParts; ++i) {
        const char *name = ip_parts_field((IpPart)i);
        CHECK(name && name[0] == ':' && name[strlen(name) - 1] == '=');
        for (unsigned k = 0; k < i; ++k) CHECK(strcmp(name, ip_parts_field((IpPart)k)));
    }
    puts("ip_trap_parts: the parts of an exit add up, and each is in the row of its kind");
    return 0;
}
