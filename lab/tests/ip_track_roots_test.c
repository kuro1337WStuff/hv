/* Host test of the loops over the roots of a watched process, in firmware/ip_track_map.h and ip_trap_map.h. A right that
 * is taken away in W and stays in a second root would let a page run unseen. So this gives the process a second root and
 * compares, behind each step, what both of them and O allow for each frame with the state of the frame. What a state
 * allows is written here, and so is the list of the roots: neither is taken from the headers. Offsets and bits are from
 * AMD APM vol. 2 (24593 Rev. 3.46), physical pp. 608-609, 613, 616-620 and 1014.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_track_roots_test.c */
#include <malloc.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_TRAPS 1
#define HV_CALLS 1
#include "../../firmware/ip_trap_map.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
#define OK(x) do { if (x) return 1; } while (0)

/* 1 TiB of WB memory, the block at 40000000h and what is shown for it behind */
enum { Block = 0x40000000, BlockBytes = 0x1800000, Pages = BlockBytes >> 12 };
#define TOP UINT64_C(0x123456000)
#define TOP2 (TOP ^ UINT64_C(0x81000000))
#define BESIDE (TOP + 0x7000) /* a page whose rights in O change, and that nobody tracks */
static IpTrack t;
static IpMap map;
static IpMapCpu types;
static IpView view;
static uint64_t *tables, top[2], root[2]; /* the roots of the process: W, and the one that this test makes */
static unsigned beside;                   /* the rights of BESIDE in O */

/* beside the watched frame, in the next 2 MiB, the next GiB and the next 512 GiB, two in each table */
static const uint64_t at[] = {
    TOP + 0x1000, TOP + 0x2000, TOP ^ 0x200000, TOP ^ 0x201000, TOP ^ 0x40000000, TOP ^ 0x40001000,
    TOP ^ 0x8000000000, TOP ^ 0x8000001000, TOP2 + 0x1000, TOP2 ^ 0x200000
};
enum { Frames = sizeof at / sizeof at[0] };
static uint8_t sited[Frames], asks[Frames], placed[Frames];
static uint8_t sides[Frames]; /* 0: it runs in both roots, 1: in W only, 2: in the second one only */

typedef struct { uint64_t frame; unsigned rights, shift; } Walk;
static Walk walk(uint64_t from, uint64_t gpa)
{
    Walk w = {.rights = 7};
    for (unsigned shift = 39;; shift -= 9) {
        if (from < Block || from - Block >= BlockBytes || (from & 0xfff)) return (Walk){.shift = 99};
        const uint64_t e = tables[(from - Block) / 8 + (gpa >> shift & 511)], address = e & 0x000ffffffffff000ull;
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
        from = address;
    }
}

static int build(int page1g, int two)
{
    IpMapHidden hidden = {Block, BlockBytes, Block + BlockBytes};
    BOOLEAN flush = FALSE;
    uint32_t msr;
    memset(&t, 0, sizeof t);
    memset(&types, 0, sizeof types);
    memset(&view, 0, sizeof view);
    ip_map_cpu_init(&types, 0x2bd3fbff | (page1g ? 1u << 26 : 0), 0x3028, 0, 0x0007040600070406ull);
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&types, i)) != 0; ++i)
        ip_map_cpu_set(&types, msr, msr == 0xfe ? 0x508 : msr == 0x2ff ? 0xc06 : msr >= 0x250 && msr <= 0x26f ? 0x0606060606060606ull : 0);
    if (!tables) tables = _aligned_malloc(BlockBytes, 4096);
    CHECK(tables);
    memset(tables, 0xcc, BlockBytes);
    StockNptPool pool = {.virt = tables, .phys = Block, .pages = Pages};
    top[0] = TOP;
    top[1] = two ? TOP2 : 0;
    CHECK(!ip_map_build(&map, &types, &hidden, 1, pool) && !ip_view_begin(&map, &types, &view, top, &flush));
    ip_view_sync(&map, &view);
    beside = 7;
    return 0;
}
/* The tracking begins, with W alone: until there is a second root the comparison looks at W twice. */
static int begin_one(void)
{
    BOOLEAN flush = FALSE;
    memset(sited, 0, sizeof sited);
    memset(asks, 0, sizeof asks);
    memset(placed, 0, sizeof placed);
    memset(sides, 0, sizeof sides);
    memset(&t.traps, 0, sizeof t.traps);
    ip_track_begin(&t, IpTrackKeepFirst, 1000000, 0);
    root[0] = root[1] = view.table[0];
    const uint32_t takes = t.takes;
    ip_track_deny(&map, &view, &t, &flush);
    CHECK(flush && t.takes == takes + 1);
    return 0;
}
static int begin(void)
{
    BOOLEAN flush = FALSE;
    OK(begin_one());
    CHECK(!ip_track_second(&map, &view, &t, &flush) && t.second && t.second != view.table[0]);
    root[1] = t.second;
    return 0;
}

/* ---- the comparison ---- */
static int leads_apart(uint64_t gpa, unsigned first, unsigned second, unsigned o)
{
    const Walk all = walk(map.root, gpa);
    for (unsigned n = 0; n < 2; ++n) {
        const Walk w = walk(root[n], gpa);
        const unsigned process = n ? second : first;
        if (w.shift == all.shift && w.shift < 40 && w.frame == all.frame && w.rights == process && all.rights == o) continue;
        printf("%llx in root %u: rights %u and size %u, wanted %u; in O %u and %u, wanted %u\n", (unsigned long long)gpa, n, w.rights,
               w.shift, process, all.rights, all.shift, o);
        return 0;
    }
    return 1;
}
static int leads(uint64_t gpa, unsigned process, unsigned o) { return leads_apart(gpa, process, process, o); }
/* Reading is 1, writing 2, running 4. */
static int agree(void)
{
    for (unsigned i = 0; i < Frames; ++i) {
        const IpTrackFrame *p = ip_track_find(&t, at[i], 0);
        CHECK(!p == !placed[i]);
        if (!p) {
            CHECK(leads(at[i], 3, 7));
            continue;
        }
        unsigned process = 0, o = 7;
        switch (p->state) {
        case IpTrackNot: case IpTrackWritten: process = 3; break;
        case IpTrackRun: process = o = 5; break;
        case IpTrackOpen: case IpTrackBlind: process = 7; break;
        }
        if (sited[i] || asks[i]) process &= 3;
        /* A side counts only while there are two roots. */
        const unsigned two = root[0] != root[1];
        CHECK(leads_apart(at[i], two && sides[i] == 2 ? process & 3 : process, two && sides[i] == 1 ? process & 3 : process, o));
        CHECK(walk(root[1], at[i]).shift == 12);
    }
    for (unsigned n = 0; n < 2 && top[n]; ++n) CHECK(leads(top[n], 3, 5));
    CHECK(leads(BESIDE, beside & 3, beside));
    return 0;
}
/* All other memory: every root leads where O does, and nothing runs there. */
static int others(void)
{
    for (unsigned n = 0; n < 512 + 1024 + 1024; ++n) {
        const uint64_t gpa = n < 512 ? (TOP & ~0x1fffffull) + 0x1000ull * n
                           : n < 1536 ? (TOP & ~0x3fffffffull) + 0x100000ull * (n - 512) : 0x40000000ull * (n - 1536);
        unsigned skip = gpa == top[0] || gpa == top[1] || gpa == BESIDE;
        for (unsigned i = 0; i < Frames; ++i) skip |= gpa == at[i];
        if (!skip) CHECK(leads(gpa, 3, 7));
    }
    return 0;
}

/* ---- the steps ---- */
static int put(unsigned i, unsigned state)
{
    BOOLEAN flush = FALSE;
    IpTrackFrame *p = ip_track_find(&t, at[i], 1);
    const uint64_t all[] = {root[0], root[1], map.root}, listed = t.free;
    const uint32_t takes = t.takes, pages = t.pages;
    unsigned was[3], lost = 0;
    CHECK(p);
    for (unsigned n = 0; n < 3; ++n) was[n] = walk(all[n], at[i]).rights;
    p->state = (uint8_t)state;
    CHECK(!ip_track_put(&map, &view, &t, at[i], (IpTrackState)state, &flush));
    for (unsigned n = 0; n < 3; ++n) lost |= was[n] & ~walk(all[n], at[i]).rights;
    /* only if a right is gone in one of them, or a table is another one */
    CHECK(flush == (lost || t.pages != pages || t.free != listed) && (t.takes != takes) == flush);
    placed[i] = 1;
    return 0;
}
/* The frame changes its side and keeps its state. */
static int turn(unsigned i, unsigned side)
{
    IpTrackFrame *p = ip_track_find(&t, at[i], 0);
    CHECK(p);
    sides[i] = (uint8_t)side;
    p->flags = (uint8_t)((p->flags & 0x1f) | (side == 1 ? 0x20 : side == 2 ? 0x40 : 0));
    return put(i, p->state);
}
static int site(unsigned i, unsigned on)
{
    BOOLEAN flush = FALSE;
    const IpTrackFrame *p = ip_track_find(&t, at[i], 0);
    const unsigned ran = (walk(root[0], at[i]).rights | walk(root[1], at[i]).rights) & 4;
    const uint32_t takes = t.takes;
    CHECK(p);
    sited[i] = (uint8_t)on;
    t.traps.page[i].sites = (uint8_t)on;
    t.traps.page[i].frame = on ? at[i] : 0;
    ip_trap_right(&map, &view, &t, p, !on && !asks[i], &flush);
    /* only if a right is gone */
    CHECK(flush == (ran && on) && (t.takes != takes) == (ran && on));
    return 0;
}
static int ask(unsigned i, unsigned on)
{
    BOOLEAN flush = FALSE;
    IpTrackFrame *p = ip_track_find(&t, at[i], 0);
    CHECK(p);
    asks[i] = (uint8_t)on;
    if (on) ip_trap_ask(&map, &view, &t, at[i], &flush);
    else {
        p->flags &= (uint8_t)~IpTrackAsk;
        ip_trap_right(&map, &view, &t, p, !sited[i], &flush);
    }
    return 0;
}
/* O changes, as with a write of an MTRR or for the page of the APIC, and every root has to follow. */
static int change(unsigned now)
{
    BOOLEAN flush = FALSE;
    CHECK(!ip_map_rights(&map, BESIDE, now, &flush));
    beside = now;
    ip_track_roots(&map, &view, &t);
    return 0;
}

static uint32_t seed;
static unsigned draw(unsigned of)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed % of;
}
static int check_steps(int page1g, int two)
{
    uint32_t pages = 0, used = 0;
    OK(build(page1g, two));
    seed = 0x2a6d2beeu;
    for (unsigned round = 0; round < 3; ++round) {
        BOOLEAN flush = FALSE;
        OK(begin());
        OK(agree());
        OK(others());
        for (unsigned n = 0; n < 3000; ++n) {
            /* first each frame once, so that each round needs the same tables */
            const unsigned i = n < Frames ? n : draw(Frames), what = n < Frames ? 0 : draw(9), on = draw(2);
            if (what == 8) OK(turn(i, draw(3)));
            else if (what == 7) OK(change(on ? 7 : 1));
            else if (what == 6) OK(ask(i, on));
            else if (what == 5) OK(site(i, on));
            else {
                const unsigned state = draw(5);
                /* a page that cannot be copied keeps in O what it has, and is met at its first fetch */
                if (state != IpTrackBlind || !placed[i] || ip_track_find(&t, at[i], 0)->state != IpTrackRun) OK(put(i, state));
                else OK(put(i, IpTrackWritten));
            }
            OK(agree());
            if (!(n & 255)) OK(others());
        }
        OK(change(7));
        OK(others());

        /* The end: W is as O again, the second root is gone, and the next tracking finds all tables that it needs. */
        ip_track_end(&map, &view, &t, IpTrackOverOrder, &flush);
        CHECK(flush && !t.on && !t.second);
        for (unsigned i = 0; i < Frames; ++i) CHECK(walk(root[0], at[i]).rights == 7 && walk(map.root, at[i]).rights == 7);
        ip_track_roots(&map, &view, &t);
        if (!round) {
            pages = t.pages;
            used = map.pool.used;
        }
        CHECK(t.pages == pages && map.pool.used == used);
    }
    return 0;
}

/* A page can have other rights in one root than in the other, as one of a library will. What only one of them loses is
 * gone all the same: put() asks for the flush. */
static int check_apart(int page1g)
{
    OK(build(page1g, 0));
    OK(begin());
    for (unsigned n = 0; n < 2; ++n) {
        OK(put(0, IpTrackRun));
        uint64_t from = root[n];
        for (unsigned shift = 39; shift > 12; shift -= 9)
            from = tables[(from - Block) / 8 + (at[0] >> shift & 511)] & 0x000ffffffffff000ull;
        tables[(from - Block) / 8 + (at[0] >> 12 & 511)] |= 1ull << 63;
        CHECK(walk(root[n], at[0]).rights == 1 && walk(root[!n], at[0]).rights == 5);
        OK(put(0, IpTrackWritten));
        OK(agree());
    }
    return 0;
}

/* The second root comes while frames are tracked, in all states and some of them with a site or without an address. With
 * too few tables there is none, W and O are as before, and what it had is there for the next try. */
static int check_late(int page1g, int two)
{
    BOOLEAN flush = FALSE;
    const char *why;
    unsigned few = 0;
    OK(build(page1g, two));
    OK(begin_one());
    for (unsigned i = 0; i < Frames; ++i) OK(put(i, i % 5));
    for (unsigned i = 0; i < Frames; ++i) OK(turn(i, i % 3));
    OK(site(2, 1));
    OK(ask(7, 1));
    OK(agree());
    CHECK(!t.free);
    const UINT32 used = map.pool.used, pages = t.pages;
    for (map.pool.pages = used; (why = ip_track_second(&map, &view, &t, &flush)) != 0; ++map.pool.pages, ++few) {
        CHECK(!strcmp(why, "TRACK TABLES OUT") && !t.second && few < 100);
        OK(agree());
    }
    /* No table is lost in all these tries: the last one has used each of them. */
    CHECK(few && !t.free && map.pool.used == used + few && t.pages == pages + few);
    map.pool.pages = Pages;
    root[1] = t.second;
    CHECK(root[1] && root[1] != root[0]);
    OK(agree());
    OK(others());
    /* It goes on like one that was there from the beginning. */
    for (unsigned i = 0; i < Frames; ++i) OK(put(i, IpTrackRun));
    OK(site(2, 0));
    OK(ask(7, 0));
    OK(agree());
    /* Each of the three may be entered with, and behind the end the second one no more. */
    static uint8_t vmcb[0x1000];
    const uint64_t all[] = {map.root, root[0], root[1]};
    for (unsigned ended = 0; ended < 2; ++ended) {
        for (unsigned n = 0; n < 3; ++n) {
            ip_vmcb_put64(vmcb, 0x0b0, all[n]);
            CHECK(!ip_track_known(vmcb, &map, &view, &t) == (n < 2 || !ended));
        }
        /* A processor that had the second root gets the one of its side, and may enter with it. */
        for (int side = 0; side < 4; ++side) {
            const uint64_t want = !(side & 1) ? all[0] : side == 3 && !ended ? all[2] : all[1];
            ip_vmcb_put64(vmcb, 0x0b0, all[2]);
            CHECK(ip_track_load(vmcb, &map, &view, &t, side & 1, side >> 1) == (want != all[2]));
            CHECK(ip_vmcb64(vmcb, 0x0b0) == want && !ip_track_known(vmcb, &map, &view, &t));
        }
        if (!ended) ip_track_end(&map, &view, &t, IpTrackOverOrder, &flush);
    }
    return 0;
}

/* A, the root of a page trap, beside a second root. Its tables stay from one build to the next, so behind each step in W,
 * in O or of a side it has to be what W and the state of its page say, and nothing from before. */
static IpTrapCpu own;
static int agrees_a(unsigned runs)
{
    if (ip_trap_old(&t.traps, &own)) ip_trap_build(&map, &view, &t, &own);
    for (unsigned i = 0; i < Frames + 3; ++i) {
        const uint64_t gpa = i < Frames ? at[i] : i == Frames ? top[0] : i == Frames + 1 ? BESIDE : top[1];
        if (!gpa) continue;
        const Walk w = walk(root[0], gpa), a = walk(own.table[0], gpa);
        unsigned want = w.rights & 3;
        if (i == runs) {
            const unsigned state = ip_track_find(&t, gpa, 0)->state;
            /* It runs here whatever its side is, and also if it has a site: that is what A is for. */
            if (!asks[i] && (state == IpTrackRun || state == IpTrackOpen || state == IpTrackBlind)) want |= 4;
        }
        CHECK(a.shift == w.shift && a.frame == w.frame && a.rights == want);
    }
    return 0;
}
static int check_a(int page1g, int two)
{
    unsigned runs = 0;
    OK(build(page1g, two));
    OK(begin());
    memset(&own, 0, sizeof own);
    ip_trap_take(&map, &t, &own);
    for (unsigned i = 0; i < Frames; ++i) OK(put(i, IpTrackRun));
    own.code[0] = at[0];
    ++own.moves;
    OK(agrees_a(0));
    seed = 0x51f15e5du;
    for (unsigned n = 0; n < 3000; ++n) {
        const unsigned i = draw(2) ? runs : draw(Frames), what = draw(6), on = draw(2);
        if (what == 0) OK(turn(i, draw(3)));
        else if (what == 1) {
            OK(change(on ? 7 : 1));
            ++t.traps.epoch; /* as ip_map_give() does behind any work on O */
        } else if (what == 2) OK(ask(i, on));
        else if (what == 3) OK(site(i, on));
        else if (what == 4) OK(put(i, draw(4)));
        else {
            own.code[0] = at[runs = i];
            ++own.moves;
        }
        OK(agrees_a(runs));
    }
    OK(change(7));
    OK(agree());
    return 0;
}

/* The tables of all roots are counted before one is taken: with one too few nothing changes.
 * @param have tables that an earlier tracking has left. Each of them is for one root only. */
static int check_room(int page1g, unsigned have)
{
    const uint64_t more = TOP ^ 0x3000000000;
    /* O's splits down to 4 KiB, and in each root of the process the last two tables on the way */
    const UINT32 need = (page1g ? 2 : 1) + 2 * 2 - have;
    BOOLEAN flush = FALSE;
    UINT64 left[4];
    OK(build(page1g, 0));
    OK(begin());
    CHECK(!t.free);
    for (unsigned i = 0; i < have; ++i) left[i] = ip_track_take(&map, &t);
    for (unsigned i = 0; i < have; ++i) {
        *stock_npt_pool_at(&map.pool, left[i]) = t.free;
        t.free = left[i];
    }
    const UINT32 used = map.pool.used, pages = t.pages;
    ip_track_find(&t, more, 1)->state = IpTrackRun;
    map.pool.pages = used + need - 1;
    CHECK(!ip_track_room(&map, &view, &t, more));
    CHECK(ip_track_put(&map, &view, &t, more, IpTrackRun, &flush) && !flush && map.pool.used == used && t.pages == pages);
    map.pool.pages = used + need;
    t.pages = IpTrackTables - need + 1;
    CHECK(!ip_track_room(&map, &view, &t, more));
    t.pages = pages;
    CHECK(ip_track_room(&map, &view, &t, more) && !ip_track_put(&map, &view, &t, more, IpTrackRun, &flush));
    CHECK(flush && map.pool.used == used + need && t.pages == pages + need && !t.free && leads(more, 5, 5));
    CHECK(ip_track_room(&map, &view, &t, more)); /* it has them now */
    return 0;
}

int main(void)
{
    for (int page1g = 0; page1g < 2; ++page1g) {
        if (check_steps(page1g, 0) || check_steps(page1g, 1) || check_apart(page1g) || check_a(page1g, 0) || check_a(page1g, 1)) return 1;
        for (unsigned have = 0; have <= 4; ++have) if (check_room(page1g, have)) return 1;
        if (check_late(page1g, 0) || check_late(page1g, 1)) return 1;
    }
    puts("ip_track_roots: all checks passed");
    return 0;
}
