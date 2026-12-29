/* The parts of firmware/ip_fixture_trap.h without a machine. The programs run here in a small interpreter of the few
 * instructions that they have, over the page tables of the fixture, and what it counts at the sites and at the
 * changes of the page has to be what pt_want() asks of the hypervisor.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_trap_test.c */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_TRAPS 1
#include "../../firmware/ip_fixture_trap.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
#define OK(x) do { if (x) return 1; } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

enum { Region = 0x40000000 };
static uint64_t region[PtRegion * 512], from[512];
static uint8_t block[0x1000];
static const PtPlaces at = {0x1f8, 0x2b0, 0x2b8}; /* the last places of `passes` have another second byte than the first */
enum { SiteFaulty = PtSites - 3, SiteOlder, SiteKernel };
static uint64_t hits[PtSites], visits[PtEach], code[2];

static uint64_t top(unsigned process) { return Region + 0x1000ull * PtTables * process; }
static uint64_t *word(uint64_t offset) { return (uint64_t *)(block + offset); }
static uint64_t passes(unsigned page) { return *word(at.passes + 8 * page); }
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
static int comes(uint64_t page) { return page != code[0] && page != code[1]; }
/** The rules of ip_trap_go() for the pages of one instruction. */
static void meet(uint64_t rip, unsigned bytes)
{
    const uint64_t first = rip >> 12, last = (rip + bytes - 1) >> 12;
    for (unsigned n = 0; n < PtSites; ++n) hits[n] += rip == pt_linear(pt_site(n).page) + pt_site(n).at;
    for (unsigned p = 0; p < PtEach; ++p) {
        const uint64_t page = pt_linear(p) >> 12;
        visits[p] += (page == first || page == last) && comes(page);
    }
    if (comes(last)) { code[0] = last; code[1] = first; }
}
/** @return the RIP of INT DlEnd, or of an instruction that is not known, or whose memory is not there. */
static uint64_t run(uint64_t table, uint64_t rip)
{
    uint64_t rax = 0, back = 0, user = 0;
    int zero = 0;
    for (unsigned n = 0; n < 1000000; ++n) {
        uint8_t i[16];
        for (unsigned b = 0; b < sizeof i; ++b) {
            const uint8_t *p = mem(table, rip + b);
            i[b] = p ? *p : 0xf4;
        }
        int32_t near4, far4;
        memcpy(&near4, i + 1, 4);
        memcpy(&far4, i + 3, 4);
        const int calls = i[0] == 0x0f && i[1] == 5, returns = i[0] == 0x48 && i[1] == 0x0f && i[2] == 7; /* SYSCALL, SYSRET */
        const unsigned size = calls ? 2 : returns ? 3
                              : i[0] == 0x90 || i[0] == 0xc3 ? 1 : i[0] == 0xcd ? 2 : i[0] == 0xe8 || i[0] == 0xe9 ? 5 : i[0] == 0x0f ? 6
                              : i[0] == 0x48 && i[1] == 0xff && !i[2] ? 3 : 7;
        if (i[0] == 0xcd) return rip;
        if (size == 3 && !returns && !mem(table, rax)) return rip;
        meet(rip, size);
        rip += size;
        if (i[0] == 0x90) continue;
        if (calls) { user = rip; rip = pt_linear(PtKernel); }
        else if (returns) rip = user;
        else if (i[0] == 0xc3) rip = back;
        else if (i[0] == 0xe8) { back = rip; rip += near4; }
        else if (i[0] == 0xe9) rip += near4;
        else if (i[0] == 0x0f && (i[1] == 0x84 || i[1] == 0x85)) { memcpy(&near4, i + 2, 4); if (zero == (i[1] == 0x84)) rip += near4; }
        else if (size == 3) ++*(uint64_t *)mem(table, rax);
        else if (!memcmp(i, "\x48\xff\x83", 3)) ++*word(far4);
        else if (!memcmp(i, "\x48\xff\x8b", 3)) zero = !--*word(far4);
        else if (!memcmp(i, "\x48\x8b\x83", 3)) rax = *word(far4);
        else return rip - size;
    }
    return 0;
}
static void build(void)
{
    memset(region, 0, sizeof region);
    for (unsigned i = 0; i < 512; ++i) from[i] = i < 4 ? 0x1000000ull * i + 0x5000027 : 0;
    for (unsigned process = 0; process < PtProcesses; ++process) {
        pt_tables(region, Region, from, process);
        for (unsigned p = 0; p < PtEach; ++p) pt_program((uint8_t *)region + 0x1000 * pt_frame(process, p), p, &at);
    }
}
static int go(unsigned process, unsigned page, uint64_t left)
{
    memset(hits, 0, sizeof hits);
    memset(visits, 0, sizeof visits);
    memset(block, 0, sizeof block);
    code[0] = code[1] = 0;
    *word(at.left) = left;
    const uint64_t end = run(top(process), pt_linear(page));
    const uint8_t *p = mem(top(process), end);
    return p && p[0] == 0xcd && p[1] == DlEnd && !*word(at.left);
}
/** What the interpreter has counted is what the part asks for on one processor. */
static int as_wanted(PtGo part)
{
    for (unsigned p = 0; p < PtEach; ++p) if (passes(p) != pt_want(part, p, 1).passes) return 0;
    for (unsigned n = 0; n < PtSites; ++n) {
        const unsigned page = pt_site(n).page;
        const PtWant want = pt_want(part, page, 1);
        const PtSeen seen = {passes(page), hits[n], 0, visits[page], 0, 0};
        if (pt_verdict(&want, &seen)) return 0;
    }
    return 1;
}

static int check_memory(void)
{
    static uint8_t used[PtRegion];
    build();
    CHECK(pt_fits(1) && pt_fits(8) && pt_fits(256) && !pt_fits(0) && !pt_fits(257));
    for (unsigned process = 0; process < PtProcesses; ++process) {
        CHECK(region[512 * PtTables * process] == from[0] && region[512 * PtTables * process + 3] == from[3]);
        for (unsigned p = 0; p < PtEach; ++p) {
            const unsigned frame = pt_frame(process, p);
            CHECK(frame >= PtFrames && frame < PtMoved && !used[frame]++);
            CHECK(mem(top(process), pt_linear(p)) == (uint8_t *)region + 0x1000 * frame);
        }
        CHECK(!mem(top(process), pt_hole(0)));
    }
    CHECK(pt_linear(PtEdgeEnd) == pt_linear(PtEdge) + 0x1000 && pt_linear(PtOlderEnd) == pt_linear(PtOlder) + 0x1000);
    for (unsigned a = 0; a < PtEach; ++a) for (unsigned b = 0; b < a; ++b) CHECK(pt_place(a) != pt_place(b));
    return 0;
}
static int check_sites(void)
{
    unsigned each[PtEach] = {0};
    for (unsigned n = 0; n < PtSites; ++n) {
        const PtSite s = pt_site(n);
        CHECK(s.page < PtEach && s.at < 0x1000 && ++each[s.page] <= IpTrapEach);
        for (unsigned k = 0; k < n; ++k) CHECK(pt_site(k).page != s.page || pt_site(k).at != s.at);
    }
    for (unsigned p = 0; p < PtTraps; ++p) CHECK(each[p] == pt_sites_of(p) && each[p]);
    CHECK(pt_site(PtRingSites - 1).page == PtRing - 1 && pt_site(PtRingSites).page == PtLoop);
    CHECK(pt_site(SiteFaulty).page == PtFaulty && pt_site(SiteOlder).page == PtOlderEnd && pt_site(SiteKernel).page == PtKernel);
    return 0;
}
static int check_programs(void)
{
    build();
    for (unsigned first = 0; first < PtRing; ++first)
        for (unsigned process = 0; process < PtProcesses; ++process) CHECK(go(process, first, PtRing * PtRounds) && as_wanted(PtGoRing));
    CHECK(go(0, PtLoop, PtLoops) && as_wanted(PtGoLoop));
    CHECK(go(0, PtCall, PtCalls) && as_wanted(PtGoCall));
    CHECK(go(0, PtEdge, PtEdges) && as_wanted(PtGoEdge));
    CHECK(go(0, PtUser, PtSyscalls) && as_wanted(PtGoSyscall));
    /* The hole: the instruction of the site raises the fault, and nothing has been counted by then. */
    memset(block, 0, sizeof block);
    memset(hits, 0, sizeof hits);
    *word(at.left) = 1;
    *word(at.hole) = pt_hole(3);
    const uint64_t rip = run(top(0), pt_linear(PtFaulty));
    CHECK(rip == pt_linear(PtFaulty) + pt_site(SiteFaulty).at && !passes(PtFaulty) && *word(at.left) == 1);
    region[512 * 3 + PtHoleAt + 3] = (Region + 0x1000 * (PtHoles + 3)) | 7;
    CHECK(mem(top(0), run(top(0), pt_linear(PtFaulty)))[0] == 0xcd && passes(PtFaulty) == 1 && hits[SiteFaulty] == 1);
    CHECK(region[512 * (PtHoles + 3)] == 1);
    /* OLDER, with the hole there: the page is reached by the instruction before the site, and that is the one visit. */
    memset(visits, 0, sizeof visits);
    code[0] = code[1] = 0;
    *word(at.left) = 1;
    CHECK(mem(top(0), run(top(0), pt_linear(PtOlder)))[0] == 0xcd && !*word(at.left) && region[512 * (PtHoles + 3)] == 2);
    CHECK(passes(PtOlderEnd) == 1 && hits[SiteOlder] == 1 && visits[PtOlderEnd] == 1);
    return 0;
}
static int check_verdicts(void)
{
    const PtWant want = pt_want(PtGoRing, 0, 4), timer = pt_want(PtGoTimer, 0, 4), fault = pt_want(PtGoFault, PtFaulty, 2);
    const PtWant other = pt_want(PtGoOther, 3, 4), none = pt_want(PtGoLoop, 0, 4);
    const uint64_t n = 4 * PtRounds, f = 2 * PtFaults;
    CHECK(want.passes == n && want.hits == n && want.visits == n && !want.more && timer.more && !none.passes && !none.visits);
    CHECK(!pt_verdict(&want, &(PtSeen){n, n, 0, n, 0, 0}) && !pt_verdict(&want, &(PtSeen){n, n + 3, 3, n, 0, 0}));
    CHECK(is(pt_verdict(&want, &(PtSeen){n - 1, n, 0, n, 0, 0}), "TRAP PASSES"));
    CHECK(is(pt_verdict(&want, &(PtSeen){n, 0, 0, n - 1, 0, 0}), "TRAP NOT LEFT"));
    CHECK(is(pt_verdict(&want, &(PtSeen){n, n, 0, n + 1, 0, 0}), "TRAP VISITS"));
    CHECK(is(pt_verdict(&want, &(PtSeen){n, n - 1, 0, n, 0, 1}), "TRAP WAITS"));
    CHECK(is(pt_verdict(&want, &(PtSeen){n, n - 1, 0, n, 0, 0}), "TRAP MISSED"));
    CHECK(is(pt_verdict(&want, &(PtSeen){n, n, 1, n, 0, 0}), "TRAP MISSED"));
    CHECK(is(pt_verdict(&want, &(PtSeen){n, 1, 2, n, 0, 0}), "TRAP MISSED"));
    CHECK(is(pt_verdict(&want, &(PtSeen){n, n + 1, 0, n, 0, 0}), "TRAP TWICE"));
    CHECK(is(pt_verdict(&want, &(PtSeen){n, n, 0, n, 1, 0}), "TRAP RESUMED"));
    CHECK(!pt_verdict(&timer, &(PtSeen){n, n + 2, 2, n + 5, 2, 0}) && is(pt_verdict(&timer, &(PtSeen){n, n, 0, n - 1, 0, 0}), "TRAP NOT LEFT"));
    CHECK(!pt_verdict(&fault, &(PtSeen){f, f, 0, 2 * f, f, 0}) && is(pt_verdict(&fault, &(PtSeen){f, f, 0, 2 * f, f - 1, 0}), "TRAP RESUMED"));
    CHECK(!pt_verdict(&other, &(PtSeen){n, 0, 0, 0, 0, 0}) && is(pt_verdict(&other, &(PtSeen){n, 0, 0, 1, 0, 0}), "TRAP VISITS"));
    CHECK(is(pt_verdict(&other, &(PtSeen){n, 1, 0, 0, 0, 0}), "TRAP TWICE"));
    CHECK(is(pt_verdict(&fault, &(PtSeen){f, f, 0, 2 * f, f, 0, 1}), "TRAP SILENT"));
    const PtWant between = pt_want(PtGoBetween, PtLoop, 1);
    const uint64_t m = PtLoops;
    CHECK(between.passes == m && !pt_verdict(&between, &(PtSeen){m, m + 2, 2, 4, 0, 0}));
    CHECK(is(pt_verdict(&between, &(PtSeen){m, m, 0, 201, 0, 0}), "TRAP NOT INTERRUPTED")); /* trial 574 */
    const PtWant older = pt_want(PtGoOlder, PtOlderEnd, 4);
    const uint64_t o = PtOlders + 1;
    CHECK(older.passes == o && !pt_verdict(&older, &(PtSeen){o, o, 0, o, 0, 0}));
    CHECK(!pt_verdict(&older, &(PtSeen){o, o, 0, o + PtOlders, 0, 0}));
    CHECK(is(pt_verdict(&older, &(PtSeen){o, o, 0, o + PtOlders + 1, 0, 0}), "TRAP VISITS"));
    CHECK(is(pt_verdict(&older, &(PtSeen){o, o, 0, o - 1, 0, 0}), "TRAP NOT LEFT"));

    int first = 7;
    CHECK(!pt_order(8, 8, &(PtSeen){8, 8, 0, 8, 0, 0}, &first) && !first);
    CHECK(!pt_order(8, 8, &(PtSeen){8, 0, 0, 8, 8, 0, 8}, &first) && first);
    CHECK(is(pt_order(8, 8, &(PtSeen){8, 0, 0, 8, 8, 0, 7}, &first), "TRAP ORDER")); /* one that nobody was told of */
    CHECK(is(pt_order(8, 8, &(PtSeen){8, 8, 0, 16, 8, 0, 1}, &first), "TRAP ORDER"));
    CHECK(is(pt_order(8, 8, &(PtSeen){8, 5, 0, 8, 3, 0}, &first), "TRAP ORDER"));
    CHECK(is(pt_order(8, 8, &(PtSeen){8, 0, 0, 8, 0, 0}, &first), "TRAP ORDER")); /* missed, and not for RF */
    CHECK(is(pt_order(8, 7, &(PtSeen){8, 8, 0, 8, 0, 0}, &first), "TRAP PASSES"));
    CHECK(is(pt_order(8, 8, &(PtSeen){8, 0, 0, 8, 8, 1}, &first), "TRAP WAITS"));

    const uint64_t t = PtTurn;
    CHECK(!pt_hot(5 * t, 4 * t, 5) && !pt_hot(5 * t, 5 * t, 5) && !pt_hot(t, 1, 1));
    CHECK(is(pt_hot(5 * t, 4 * t - 1, 5), "TRAP MISSED") && is(pt_hot(5 * t, 5 * t + 1, 5), "TRAP TWICE"));
    CHECK(is(pt_hot(5 * t - 1, 5 * t - 1, 5), "TRAP PASSES") && is(pt_hot(0, 0, 0), "TRAP PASSES"));
    return 0;
}

int main(void)
{
    OK(check_memory());
    OK(check_sites());
    OK(check_programs());
    OK(check_verdicts());
    puts("ip_fixture_trap: the programs, their sites and visits, and the verdicts");
    return 0;
}
