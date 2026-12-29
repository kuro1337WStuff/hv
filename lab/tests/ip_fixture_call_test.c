/* The parts of firmware/ip_fixture_call.h without a machine. The programs run here in a small interpreter of the few
 * instructions that they have, over the page tables of the fixture. Which fetch is a call is decided by the real
 * ip_calls.h, and what it counts has to be what cf_verdict() asks of the hypervisor.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_call_test.c */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_TRAPS 1
#include "../../firmware/ip_fixture_call.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
#define OK(x) do { if (x) return 1; } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

enum { Region = 0x40000000, Stack = 8 };
static uint64_t region[CfRegion * 512], from[512], stack[Stack + 1];
static uint8_t block[0x1000];
static const CfPlaces at = {0x1f8, 0x2b0, 0x2b8, 0x2c0, 0x2c8}; /* the place of CfEdge has another second byte than the first */
static IpCalls calls;
static IpCallCpu own;
static uint8_t both[64]; /* IpTrackBoth, by the place of a page */
static uint64_t tsc;
static unsigned sp, cpl;
static int one_way;      /* as call-one-way: the program runs on the side of the libraries too */

static uint64_t top(unsigned process) { return Region + 0x1000ull * CfTables * process; }
static uint64_t *word(uint64_t offset) { return (uint64_t *)(block + offset); }
static uint64_t passes(unsigned page) { return *word(at.passes + 8 * page); }
static unsigned place_of(uint64_t linear) { return (unsigned)((linear - CF_AT) >> 12) & 63; }
/** Where a user's linear address is, through four levels with P, R/W and U/S set in each. */
static uint8_t *mem(uint64_t table, uint64_t linear)
{
    for (unsigned shift = 39;; shift -= 9) {
        if (table - Region >= sizeof region) return 0;
        const uint64_t e = region[(table - Region) / 8 + (linear >> shift & 511)], phys = e & 0x000ffffffffff000ull;
        if ((e & 7) != 7 || phys - Region >= sizeof region) return 0;
        if (shift == 12) return (uint8_t *)region + (phys - Region) + (linear & 0xfff);
        table = phys;
    }
}
/** The rules of ip_calls_fault() for the pages of one instruction. */
static void fetch(uint64_t rip, unsigned bytes)
{
    const unsigned first = place_of(rip), last = place_of(rip + bytes - 1);
    if (cpl != 3) both[first] = 1;
    const IpCallSide side = ip_calls_side(&calls, rip, both[first]);
    if (!(one_way && own.library && side == IpCallProgram) && ip_calls_go(&calls, &own, side, 3) == IpCallComes)
        ip_calls_count(&calls, rip, stack[sp], ++tsc);
    if (last == first) return;
    const IpCallSide other = ip_calls_side(&calls, (rip | 0xfff) + 1, both[last]);
    if (side != IpCallBoth && other != IpCallBoth && other != side) both[last] = 1;
}
/** @return the RIP of INT, or of an instruction that is not known, or whose memory or stack is not there. */
static uint64_t run(unsigned process, uint64_t rip)
{
    int zero = 0;
    uint64_t rax = 0, rcx = 0;
    for (unsigned n = 0; n < 1000000; ++n) {
        uint8_t i[8];
        int32_t near4, mid4, far4;
        for (unsigned b = 0; b < sizeof i; ++b) {
            const uint8_t *p = mem(top(process), rip + b);
            i[b] = p ? *p : 0xf4;
        }
        memcpy(&near4, i + 1, 4);
        memcpy(&mid4, i + 2, 4);
        memcpy(&far4, i + 3, 4);
        const int enters = i[0] == 0x0f && i[1] == 5, returns = !memcmp(i, "\x48\x0f\x07", 3), loads = !memcmp(i, "\x0f\x22\xd8", 3);
        const unsigned size = i[0] == 0xc3 || i[0] == 0x58 ? 1 : enters ? 2 : returns || loads ? 3 :
                              i[0] == 0xe8 || i[0] == 0xe9 ? 5 : i[0] == 0x0f || i[0] == 0xff ? 6 : 7;
        if (i[0] == 0xcd) return rip;
        if (process == CfWatched) fetch(rip, size);
        rip += size;
        if (i[0] == 0xe8 && sp) { stack[--sp] = rip; rip += near4; }
        else if (i[0] == 0xe9) rip += near4;
        else if (i[0] == 0xc3 && sp < Stack) rip = stack[sp++];
        else if (i[0] == 0x58 && sp < Stack) ++sp;
        else if (i[0] == 0xff && i[1] == 0xb3 && sp) stack[--sp] = *word(mid4);
        else if (i[0] == 0x0f && i[1] == 0x85) { if (!zero) rip += mid4; }
        else if (enters && cpl == 3) { rcx = rip; rip = cf_linear(CfKernel); cpl = 0; }
        else if (returns && !cpl) { rip = rcx; cpl = 3; }
        else if (loads && !cpl && (rax == top(CfWatched) || rax == top(CfUnwatched))) {
            process = rax == top(CfWatched) ? CfWatched : CfUnwatched;
            if (process != CfWatched) own.library = 0; /* ip_enter() in O */
        } else if (!memcmp(i, "\x48\x8b\x83", 3)) rax = *word(far4);
        else if (!memcmp(i, "\x48\xff\x83", 3)) ++*word(far4);
        else if (!memcmp(i, "\x48\xff\x8b", 3)) zero = !--*word(far4);
        else return rip - size;
    }
    return 0;
}
static void build(void)
{
    memset(region, 0, sizeof region);
    for (unsigned i = 0; i < 512; ++i) from[i] = i < 4 ? 0x1000000ull * i + 0x5000027 : 0;
    for (unsigned process = 0; process < CfProcesses; ++process) {
        cf_tables(region, Region, from, process);
        for (unsigned p = 0; p < CfEach; ++p) cf_program((uint8_t *)region + 0x1000 * cf_frame(process, p), p, &at);
    }
}
static const char *name(unsigned page) { return ip_calls_name(&calls, cf_linear(page), cf_linear(page) + 0x1000, ++tsc); }
/** A new view, with the libraries that the fixture names first. */
static int begin(void)
{
    memset(&calls, 0, sizeof calls);
    memset(both, 0, sizeof both);
    return !name(CfLibrary) && !name(CfEdgeEnd);
}
/** One part on one processor, up to its end. It comes to the process on the program's side. */
static int go(unsigned process, unsigned page, uint64_t left)
{
    memset(block, 0, sizeof block);
    own.library = 0;
    sp = Stack;
    cpl = 3;
    *word(at.home) = top(process);
    *word(at.away) = top(process == CfWatched ? CfUnwatched : CfWatched);
    *word(at.left) = left;
    *word(at.word) = UINT64_C(1) << 32;
    const uint8_t *p = mem(top(process), run(process, cf_linear(page)));
    return p && p[0] == 0xcd && p[1] == DlEnd && !*word(at.left) && sp == Stack;
}
static const char *judge(CfGo part, unsigned page, int named)
{
    CfSeen s = {.passes = passes(page), .calls = calls.seen.calls, .returns = calls.seen.returns, .unplaced = calls.seen.unplaced};
    const IpCallPlace *p;
    for (uint64_t which = 0; (p = ip_calls_next(&calls, &which)) != 0; ++which) {
        const unsigned way = cf_way_of(p->function, p->back);
        *(way < CfWays ? &s.way[way] : &s.strange) += p->count;
    }
    return cf_verdict(part, CfRounds, named, &s);
}

static int check_memory(void)
{
    static uint8_t used[CfRegion];
    build();
    for (unsigned process = 0; process < CfProcesses; ++process) {
        CHECK(region[512 * CfTables * process] == from[0] && region[512 * CfTables * process + 3] == from[3]);
        for (unsigned p = 0; p < CfEach; ++p) {
            const unsigned frame = cf_frame(process, p);
            CHECK(frame >= CfFrames && frame < CfRegion && !used[frame]++);
            CHECK(mem(top(process), cf_linear(p)) == (uint8_t *)region + 0x1000 * frame);
        }
    }
    CHECK(cf_linear(CfEdgeEnd) == cf_linear(CfEdge) + 0x1000);
    for (unsigned a = 0; a < CfEach; ++a) for (unsigned b = 0; b < a; ++b) CHECK(cf_place(a) != cf_place(b));
    for (unsigned n = 0; n < CfWays; ++n) CHECK(cf_way_of(cf_function(n), cf_back(n)) == n);
    CHECK(cf_way_of(cf_function(0), cf_back(0) + 1) == CfWays && cf_way_of(cf_function(0) + 1, cf_back(0)) == CfWays);
    return 0;
}
static int check_programs(void)
{
    static const struct { CfGo go; CfPage page; } part[] = {{CfGoMain, CfMain}, {CfGoBack, CfBack}, {CfGoJump, CfJump}, {CfGoEdge, CfEdge},
                                                            {CfGoWait, CfWaits}};
    build();
    for (unsigned n = 0; n < sizeof part / sizeof part[0]; ++n) {
        CHECK(begin() && go(CfWatched, part[n].page, CfRounds) && !judge(part[n].go, part[n].page, 1));
        CHECK(both[cf_place(CfEdgeEnd)] == (part[n].page == CfEdge)); /* else the edge has not been met */
        CHECK(begin() && go(CfUnwatched, part[n].page, CfRounds) && !judge(part[n].go, part[n].page, 0));
    }
    CHECK(begin() && go(CfWatched, CfCallsLate, CfRounds) && !judge(CfGoLate, CfCallsLate, 0));
    CHECK(!name(CfLate) && go(CfWatched, CfCallsLate, CfRounds) && !judge(CfGoLate, CfCallsLate, 1));
    one_way = 1;
    CHECK(begin() && go(CfWatched, CfMain, CfRounds) && is(judge(CfGoMain, CfMain, 1), "CALL MISSED") && calls.seen.calls == 1);
    one_way = 0;
    /* FULL, with the places that another part has taken before it. */
    CHECK(begin() && go(CfWatched, CfMain, CfRounds) && calls.seen.places == 3);
    const uint64_t before = calls.seen.calls, more = IpCallMost - 3 + CfBeyond;
    CHECK(go(CfWatched, CfMany, more) && passes(CfMany) == more);
    CHECK(!cf_full(3, more, calls.seen.calls - before, calls.seen.places, calls.seen.unplaced) && calls.seen.unplaced == CfBeyond);
    return 0;
}
static int check_verdicts(void)
{
    const uint64_t n = 4 * CfRounds;
    const CfSeen good = {.passes = n, .calls = 3 * n, .returns = 3 * n, .way = {n, n, n}};
    CfSeen s = good;
    CHECK(!cf_verdict(CfGoMain, n, 1, &s) && is(cf_verdict(CfGoMain, n + 1, 1, &s), "CALL PASSES"));
    CHECK(is(cf_verdict(CfGoMain, n, 0, &s), "CALL TWICE") && is(cf_verdict(CfGoBack, n, 1, &s), "CALL MISSED"));
    s.way[2] = n - 1; s.way[0] = n + 1;
    CHECK(is(cf_verdict(CfGoMain, n, 1, &s), "CALL MISSED")); /* the sum is right */
    s = good; s.way[3] = 1;
    CHECK(is(cf_verdict(CfGoMain, n, 1, &s), "CALL TWICE"));
    s = good; s.strange = 1;
    CHECK(is(cf_verdict(CfGoMain, n, 1, &s), "CALL PLACE"));
    s = good; s.unplaced = 1;
    CHECK(is(cf_verdict(CfGoMain, n, 1, &s), "CALL UNPLACED"));
    s = good; --s.calls;
    CHECK(is(cf_verdict(CfGoMain, n, 1, &s), "CALL MISSED"));
    s = good; ++s.calls;
    CHECK(is(cf_verdict(CfGoMain, n, 1, &s), "CALL TWICE"));
    s = good; --s.returns;
    CHECK(is(cf_verdict(CfGoMain, n, 1, &s), "CALL RETURNS"));
    s = (CfSeen){.passes = n, .calls = 2 * n, .returns = n, .way = {[7] = n, [8] = n}};
    CHECK(!cf_verdict(CfGoWait, n, 1, &s));
    s.returns = 2 * n;
    CHECK(is(cf_verdict(CfGoWait, n, 1, &s), "CALL RETURNS"));
    s.returns = n; ++s.way[7]; ++s.calls; /* the wait has added to the place of the program */
    CHECK(is(cf_verdict(CfGoWait, n, 1, &s), "CALL TWICE"));

    const uint64_t t = CfTurn;
    CHECK(!cf_hot(5 * t, 12 * t, 5) && !cf_hot(5 * t, 15 * t, 5) && !cf_hot(t, 1, 1));
    CHECK(is(cf_hot(5 * t, 12 * t - 1, 5), "CALL MISSED") && is(cf_hot(5 * t, 15 * t + 1, 5), "CALL TWICE"));
    CHECK(is(cf_hot(5 * t - 1, 15 * t, 5), "CALL PASSES") && is(cf_hot(0, 0, 0), "CALL PASSES"));

    CHECK(!cf_returns(9, 9, 0) && !cf_returns(9, 9, 1) && !cf_returns(9, 8, 1) && !cf_returns(0, 0, 0));
    CHECK(is(cf_returns(9, 8, 0), "CALL RETURNS") && is(cf_returns(9, 7, 1), "CALL RETURNS"));
    CHECK(is(cf_returns(9, 10, 1), "CALL RETURNS") && is(cf_returns(0, 1, 0), "CALL RETURNS"));

    const uint64_t most = IpCallMost, c = most - 7 + 100;
    CHECK(!cf_full(7, c, c, most, 100) && is(cf_full(7, c, c - 1, most, 100), "CALL MISSED"));
    CHECK(is(cf_full(7, c, c + 1, most, 100), "CALL TWICE") && is(cf_full(7, c, c, most - 1, 100), "CALL PLACE"));
    CHECK(is(cf_full(7, c, c, most, 99), "CALL UNPLACED") && is(cf_full(7, c, c, most, 101), "CALL UNPLACED"));
    return 0;
}

int main(void)
{
    OK(check_memory());
    OK(check_programs());
    OK(check_verdicts());
    puts("ip_fixture_call: the programs, their calls and places, and the verdicts");
    return 0;
}
