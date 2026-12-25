/* The parts of firmware/ip_fixture_view.h without a machine: the bytes of the program, where the page
 * tables lead in each process, and the verdict on what a processor has seen.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_view_test.c */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_fixture_view.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)

static int check_program(void)
{
    /* offsets 1A8h, 1B0h and 1B8h; the jump goes from 30 back to 0, and with INT 60h from 32 */
    static const uint8_t want[32] = {0x0f, 0x01, 0xd9, 0x48, 0xff, 0x83, 0xa8, 0x01, 0, 0,
                                     0x48, 0xc7, 0x83, 0xb0, 0x01, 0, 0, 2, 0, 0, 0,
                                     0x48, 0xff, 0x8b, 0xb8, 0x01, 0, 0, 0x75, 0xe2, 0xcd, 0x61};
    uint8_t got[40];
    memset(got, 0xee, sizeof got);
    vw_program(got, 0, 0x1a8, 0x1b0, 0x1b8, 2);
    CHECK(!memcmp(got, want, 32) && got[32] == 0xee);
    CHECK(got[VwInc] == 0x48 && got[VwInc + 1] == 0xff); /* the site is where the pass is counted */
    memset(got, 0xee, sizeof got);
    vw_program(got, 1, 0x1a8, 0x1b0, 0x1b8, 2);
    CHECK(got[0] == 0xcd && got[1] == 0x60 && !memcmp(got + 2, want, 29) && got[31] == 0xe0);
    CHECK(got[32] == 0xcd && got[33] == 0x61 && got[34] == 0xee);
    memset(got, 0xee, sizeof got);
    vw_idle(got);
    CHECK(!memcmp(got, "\x90\x90\xcd\x61", 4) && got[4] == 0xee); /* four bytes and no more */
    return 0;
}

/* ---- the tables ---- */
enum { Region = 0x40000000, LargeA = 0x40200000, LargeB = 0x40400000, Idt = 0x3ff81000, Step = 0x8000 };
static uint64_t region[VwPages * 512], from[512];
typedef struct { uint64_t phys; unsigned size, user, global; } Where;
/* Figures 5-20 to 5-29: four levels, a leaf of 2 MiB at the third; U/S holds only if every level has it. */
static Where walk(const uint64_t *top, uint64_t linear)
{
    Where w = {~0ull, 0, 1, 0};
    const uint64_t *table = top;
    for (unsigned shift = 39;; shift -= 9) {
        const uint64_t e = table[linear >> shift & 511], phys = e & 0x000ffffffffff000ull;
        if (!(e & 1) || !(e & 2) || (e >> 63)) return (Where){~0ull, 0, 0, 0};
        w.user &= (unsigned)(e >> 2 & 1);
        if (shift == 12 || (shift == 21 && (e >> 7 & 1))) {
            const uint64_t span = (1ull << shift) - 1;
            if (phys & span) return (Where){~0ull, 0, 0, 0};
            w.phys = phys | (linear & span); w.size = shift; w.global = (unsigned)(e >> 8 & 1);
            return w;
        }
        if ((phys - Region) >> 12 >= VwPages) return (Where){~0ull, 0, 0, 0};
        table = region + (phys - Region) / 8;
    }
}
static int check_tables(void)
{
    static const uint64_t large[2] = {LargeA, LargeB};
    memset(region, 0, sizeof region);
    for (unsigned i = 0; i < 512; ++i) from[i] = i < 4 ? 0x1000000ull * i + 0x5000027 : 0;
    vw_tables(region, Region, from, large, Idt, Step, 3);
    const uint64_t *a = region + 512 * VwTop, *b = a + 512, *second = region + 512 * VwSecond;
    CHECK(!memcmp(second, VwWatched ? b : a, 4096)); /* the same process by another CR3 */
    for (unsigned i = 0; i < 512; ++i) {
        if (i != VwOwnEntry) CHECK(a[i] == from[i] && b[i] == from[i]);
        if (i != VwBothEntry) CHECK(from[i] == (i < 4 ? 0x1000000ull * i + 0x5000027 : 0));
    }
    CHECK(!from[VwOwnEntry] && !from[VwFree] && !a[VwFree] && !b[VwFree]);
    for (unsigned p = 0; p < 2; ++p) {
        const uint64_t *top = p ? b : a;
        const Where own = walk(top, VW_CODE), both = walk(top, VW_SHARED), big = walk(top, VW_LARGE), soft = walk(top, VW_INT);
        CHECK(soft.phys == Region + 0x1000ull * VwInt && soft.size == 12 && soft.user && soft.global);
        CHECK(own.phys == Region + 0x1000ull * (VwCode + p) && own.size == 12 && own.user && !own.global);
        CHECK(both.phys == Region + 0x1000ull * VwShared && both.size == 12 && both.user && both.global);
        CHECK(big.phys == large[p] + 0x123000 && big.size == 21 && big.user && !big.global);
    }
    const uint64_t *all[3] = {a, b, from};
    for (unsigned t = 0; t < 3; ++t) {
        for (unsigned i = 0; i < 3; ++i) {
            const Where idt = walk(all[t], VW_IDT + 0x1000 * i + 8);
            CHECK(idt.phys == Idt + (uint64_t)Step * i + 8 && !idt.user && !idt.global);
        }
        CHECK(walk(all[t], VW_IDT + 0x3000).phys == ~0ull);
    }
    return 0;
}

static const VwPhase *named(const char *name)
{
    for (unsigned i = 0; i < VwPhases; ++i) if (!strcmp(vw_phase[i].name, name)) return &vw_phase[i];
    return 0;
}
static int check_phases(void)
{
    const uint64_t top = 0x40000000;
    CHECK(vw_start(named("SET")) == 0x7f0000000000 && vw_start(named("LARGE")) == 0x7f0000323000 &&
          vw_start(named("SHARED")) == 0x7f0000001000 && vw_start(named("DELIVERY")) == 0x7f0000002000 &&
          vw_start(named("SITE")) == vw_start(named("OLD")) && vw_start(named("SITE")) == 0x7f0000000000);
    CHECK(vw_mark(named("SET"), 0) == 1 && vw_mark(named("SET"), 1) == 2 && vw_mark(named("SHARED"), 0) == 3 &&
          vw_mark(named("SHARED"), 1) == 3 && vw_mark(named("DELIVERY"), 0) == 4 && vw_mark(named("DELIVERY"), 1) == 4);
    for (unsigned round = 0; round < 3; ++round) for (unsigned process = 0; process < 2; ++process) {
        CHECK(vw_top(named("SAME"), process, round, 0) == VwTop + process && vw_top(named("SAME"), process, round, 1) == VwTop + process);
        const unsigned first = vw_top(named("TWO"), process, round, 0), then = vw_top(named("TWO"), process, round, 1);
        if (process != VwWatched) CHECK(first == VwTop + process && then == first);
        else CHECK(first == (unsigned)(round & 1 ? VwSecond : VwTop + VwWatched) && then == (unsigned)(round & 1 ? VwTop + VwWatched : VwSecond));
    }
    /* The counts of a watch stay behind its end, so the first phase is one before any watch. */
    CHECK(vw_phase[0].none && vw_phase[VwPhases - 1].none);
    CHECK(vw_cr3(named("SET"), top, 1, 1) == top && vw_cr3(named("PCID"), top, 2, 0) == (top | 2) &&
          vw_cr3(named("PCID"), top, 2, 1) == (1ull << 63 | top | 2) && vw_cr3(named("PCID"), top, 0, 2) == top);
    return 0;
}
static int check_verdict(void)
{
    enum { Whole = 600 }; /* 200 switches, three passes each */
    static const struct { const char *phase; uint64_t passes, ticks; IpViewSeen seen; const char *want;
                          uint64_t exits, hits, foreign; } row[] = {
#define SEEN(o, t, m, k, i, x, l, s) {.own = o, .other = t, .missed = m, .kept = k, .in = i, .outside = x, .out = l, .same = s}
        /*                          own    other  missed kept in outside out same */
        {"SET",    1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), 0},
        {"SET",    1199, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW PASSES"},
        {"SET",    1200, 0,   SEEN(599, 601, 0, 0, 200, 0, 200, 0), "VIEW PASSES"},
        {"SET",    1200, 0,   SEEN(Whole, 599, 0, 0, 200, 0, 200, 0), "VIEW PASSES"},
        {"SET",    1200, 0,   SEEN(Whole, Whole, 1, 0, 200, 0, 200, 0), "VIEW MISSED"},
        {"SET",    1200, 0,   SEEN(Whole, Whole, 600, 0, 0, 0, 0, 0), "VIEW MISSED"},
        {"SET",    1200, 0,   SEEN(Whole, Whole, 0, 1, 200, 0, 200, 0), "VIEW NOT LEFT"},
        {"SET",    1200, 0,   SEEN(Whole, Whole, 0, 0, 199, 0, 199, 0), "VIEW COUNT"},
        {"SET",    1200, 0,   SEEN(Whole, Whole, 0, 0, 201, 0, 201, 0), "VIEW COUNT"},
        {"SET",    1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 199, 0), "VIEW COUNT"},
        {"SET",    1200, 0,   SEEN(Whole, Whole, 0, 0, 199, 1, 200, 0), "VIEW COUNT"},
        {"SET",    1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 1), "VIEW COUNT"},
        {"SET",    1200, 1,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW TICKS"},
        {"SAME",   2400, 0,   SEEN(1200, 1200, 0, 0, 200, 0, 200, 200), 0},
        {"SAME",   2400, 0,   SEEN(1200, 1200, 0, 0, 200, 0, 200, 199), "VIEW COUNT"},
        {"SAME",   1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 200), "VIEW PASSES"},
        {"TIMER",  1200, 400, SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), 0},
        {"TIMER",  1200, 399, SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW TICKS"},
        {"TIMER",  1200, 401, SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW TICKS"},
        {"WRITE",  1200, 0,   SEEN(Whole, Whole, 0, 0, 0, 200, 200, 200), 0},
        {"WRITE",  1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW COUNT"},
        {"WRITE",  1200, 0,   SEEN(Whole, Whole, 0, 0, 1, 200, 201, 200), "VIEW COUNT"},
        {"SHARED", 1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), 0},
        {"SHARED", 1200, 0,   {.own = Whole, .other = Whole, .missed = 600, .stray = 600}, 0},
        {"SHARED", 1200, 0,   {.own = Whole, .other = Whole, .missed = 600, .stray = 599}, "VIEW COUNT"},
        {"SET",    1200, 0,   {.own = Whole, .other = Whole, .in = 200, .out = 200, .stray = 1}, "VIEW COUNT"},
        {"OLD",    1200, 0,   {.own = Whole, .other = Whole, .in = 200, .out = 200, .early = 1}, "VIEW COUNT", 2800, 600, 600},
        {"TWO",    2400, 0,   SEEN(1200, 1200, 0, 0, 200, 0, 200, 200), 0},
        {"TWO",    2400, 0,   SEEN(1200, 1200, 0, 0, 400, 0, 400, 0), "VIEW COUNT"}, /* the second is a stranger */
        {"DELIVERY", 1200, 1200, SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), 0},
        {"DELIVERY", 1200, 1199, SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW TICKS"},
        {"DELIVERY", 1200, 1201, SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW TICKS"},
        {"BEFORE", 1200, 0,   SEEN(0, 1200, 0, 0, 0, 0, 0, 0), 0, 1200},
        {"BEFORE", 1200, 0,   SEEN(0, 1200, 0, 0, 0, 0, 0, 0), "VIEW EXITS", 1201},
        {"BEFORE", 1200, 0,   SEEN(0, 1199, 0, 0, 0, 0, 0, 0), "VIEW PASSES", 1200},
        {"BEFORE", 1200, 0,   SEEN(1, 1199, 0, 0, 0, 0, 0, 0), "VIEW PASSES", 1200},
        {"AFTER",  1200, 0,   SEEN(0, 1200, 0, 0, 1, 0, 1, 0), "VIEW COUNT", 1202},
        {"AFTER",  1200, 0,   SEEN(0, 1200, 0, 0, 0, 0, 0, 1), "VIEW COUNT", 1201},
        {"SITE",   1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), 0, 2200, 600, 0},
        {"SITE",   1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW SITE", 2200, 599, 0},
        {"SITE",   1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW SITE", 2201, 600, 1},
        {"OLD",    1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), 0, 2800, 600, 600},
        {"OLD",    1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW SITE", 2200, 600, 0},
        {"SET",    1200, 0,   SEEN(Whole, Whole, 0, 0, 200, 0, 200, 0), "VIEW SITE", 1601, 1, 0},
        {"SHARED", 1200, 0,   SEEN(Whole, Whole, 0, 0, 201, 0, 201, 0), "VIEW COUNT"},
        {"SHARED", 1200, 0,   SEEN(Whole, Whole, 0, 0, 7, 0, 6, 0), "VIEW COUNT"},
        {"SHARED", 1200, 0,   SEEN(Whole, Whole, 0, 1, 200, 0, 200, 0), "VIEW NOT LEFT"},
    };
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        const VwPhase *p = named(row[i].phase);
        CHECK(p);
        const VwCount count = {row[i].passes, row[i].ticks, row[i].exits, row[i].hits, row[i].foreign};
        const char *got = vw_verdict(p, &row[i].seen, &count);
        if (got != row[i].want && (!got || !row[i].want || strcmp(got, row[i].want))) {
            printf("line %d: failed: row %u: %s\n", __LINE__, i, got ? got : "no stop");
            return 1;
        }
    }
    /* 10000h writes, each an exit, and a write of CR3 behind all but the last that is one */
    static const IpViewSeen lifted = SEEN(0, 0, 0, 0, 0, 0x10000, 0xffff, 0), later = SEEN(0, 0, 0, 0, 0, 0x10010, 0x1000f, 0);
    CHECK(!vw_lifted(&lifted, 0x1ffff) && vw_lifted(&lifted, 0x20000) && vw_lifted(&lifted, 0x1fffe));
    static const IpViewSeen more = SEEN(0, 0, 0, 0, 0, 0x10001, 0xffff, 0), left = SEEN(0, 0, 0, 0, 0, 0x10000, 0x10000, 0);
    CHECK(vw_lifted(&later, 0x2001f) && !strcmp(vw_lifted(&later, 0x2001f), "VIEW NOT LIFTED"));
    CHECK(vw_lifted(&more, 0x1ffff) && vw_lifted(&left, 0x1ffff)); /* each number counts by itself */
    /* A start in the second root shows as a way out, and one that never was there as none in. */
    static const IpViewSeen stayed = {.in = 1}, went = {.in = 1, .out = 1}, never = {0}, twice = {.in = 2},
        wrote = {.in = 1, .outside = 1}, same = {.in = 1, .same = 1}, stray = {.in = 1, .stray = 1};
    CHECK(vw_stayed(&stayed) && !vw_stayed(&went) && !vw_stayed(&never) && !vw_stayed(&twice));
    CHECK(!vw_stayed(&wrote) && !vw_stayed(&same) && !vw_stayed(&stray));
    return 0;
}

int main(void)
{
    if (check_program() || check_tables() || check_phases() || check_verdict()) return 1;
    puts("ip_fixture_view: all checks passed");
    return 0;
}
