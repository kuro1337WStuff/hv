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
    /* offsets 1A8h, 1B0h and 1B8h; the jump goes from 30 back to 0 */
    static const uint8_t want[32] = {0x0f, 0x01, 0xd9, 0x48, 0xff, 0x83, 0xa8, 0x01, 0, 0,
                                     0x48, 0xc7, 0x83, 0xb0, 0x01, 0, 0, 2, 0, 0, 0,
                                     0x48, 0xff, 0x8b, 0xb8, 0x01, 0, 0, 0x75, 0xe2, 0xcd, 0x61};
    uint8_t got[40];
    memset(got, 0xee, sizeof got);
    vw_program(got, 0x1a8, 0x1b0, 0x1b8, 2);
    CHECK(!memcmp(got, want, 32) && got[32] == 0xee);
    vw_idle(got);
    CHECK(!memcmp(got, "\x90\x90\xcd\x61", 4) && got[4] == want[4]); /* four bytes and no more */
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
    const uint64_t *a = region + 512 * VwTop, *b = a + 512;
    for (unsigned i = 0; i < 512; ++i) {
        if (i != VwOwnEntry) CHECK(a[i] == from[i] && b[i] == from[i]);
        if (i != VwBothEntry) CHECK(from[i] == (i < 4 ? 0x1000000ull * i + 0x5000027 : 0));
    }
    CHECK(!from[VwOwnEntry] && !from[VwFree] && !a[VwFree] && !b[VwFree]);
    for (unsigned p = 0; p < 2; ++p) {
        const uint64_t *top = p ? b : a;
        const Where own = walk(top, VW_CODE), both = walk(top, VW_SHARED), big = walk(top, VW_LARGE);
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
          vw_start(named("SHARED")) == 0x7f0000001000);
    CHECK(vw_mark(named("SET"), 0) == 1 && vw_mark(named("SET"), 1) == 2 && vw_mark(named("SHARED"), 0) == 3 &&
          vw_mark(named("SHARED"), 1) == 3);
    CHECK(vw_cr3(named("SET"), top, 1, 1) == top && vw_cr3(named("PCID"), top, 2, 0) == (top | 2) &&
          vw_cr3(named("PCID"), top, 2, 1) == (1ull << 63 | top | 2) && vw_cr3(named("PCID"), top, 0, 2) == top);
    return 0;
}
static int check_verdict(void)
{
    enum { Whole = 600 }; /* 200 switches, three passes each */
    static const struct { const char *phase; uint64_t passes, ticks; IpViewSeen seen; const char *want; } row[] = {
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
        {"SHARED", 1200, 0,   SEEN(Whole, Whole, 600, 0, 0, 0, 0, 0), 0},
        {"SHARED", 1200, 0,   SEEN(Whole, Whole, 0, 0, 201, 0, 201, 0), "VIEW COUNT"},
        {"SHARED", 1200, 0,   SEEN(Whole, Whole, 0, 0, 7, 0, 6, 0), "VIEW COUNT"},
        {"SHARED", 1200, 0,   SEEN(Whole, Whole, 0, 1, 200, 0, 200, 0), "VIEW NOT LEFT"},
    };
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        const VwPhase *p = named(row[i].phase);
        CHECK(p);
        const char *got = vw_verdict(p, &row[i].seen, row[i].passes, row[i].ticks);
        if (got != row[i].want && (!got || !row[i].want || strcmp(got, row[i].want))) {
            printf("line %d: failed: row %u: %s\n", __LINE__, i, got ? got : "no stop");
            return 1;
        }
    }
    return 0;
}

int main(void)
{
    if (check_program() || check_tables() || check_phases() || check_verdict()) return 1;
    puts("ip_fixture_view: all checks passed");
    return 0;
}
