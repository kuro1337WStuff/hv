/* Host test of firmware/ip_view.h: the two roots over a map of ip_map.h, and the decisions at the
 * exits of one processor. Offsets and bits are written here from AMD APM vol. 2 (24593 Rev. 3.46),
 * physical pp. 613, 616-620, 994, 1038, 1241 and 1248-1249, not taken from the header.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_view_test.c */
#include <malloc.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_view.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
#define OK(x) do { if (x) return 1; } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

/* ---- a map: 1 TiB of WB memory, with the block at 40000000h and what is shown for it behind ---- */
enum { Block = 0x40000000, BlockBytes = 0x800000, Pages = BlockBytes >> 12 }; /* 1024 tables without 1 GiB leaves */
#define TOP UINT64_C(0x123456000) /* the frame that is watched, in memory that one large leaf maps */
static IpMap map;
static IpMapCpu types;
static IpView view;
static uint64_t *tables;

static int build(int page1g)
{
    static const uint64_t wb = 0x0606060606060606ull;
    IpMapHidden hidden = {Block, BlockBytes, Block + BlockBytes};
    uint32_t msr;
    memset(&types, 0, sizeof types);
    ip_map_cpu_init(&types, 0x2bd3fbff | (page1g ? 1u << 26 : 0), 0x3028, 0, 0x0007040600070406ull);
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&types, i)) != 0; ++i)
        ip_map_cpu_set(&types, msr, msr == 0xfe ? 0x508 : msr == 0x2ff ? 0xc06 : msr >= 0x250 && msr <= 0x26f ? wb : 0);
    if (!tables) tables = _aligned_malloc(BlockBytes, 4096);
    CHECK(tables);
    memset(tables, 0xcc, BlockBytes);
    memset(&view, 0, sizeof view);
    StockNptPool pool = {.virt = tables, .phys = Block, .pages = Pages};
    const char *why = ip_map_build(&map, &types, &hidden, 1, pool);
    if (why) { printf("build: %s\n", why); return 1; }
    return 0;
}

static const char *begin(uint64_t top, BOOLEAN *flush)
{
    const uint64_t both[2] = {top, 0};
    return ip_view_begin(&map, &types, &view, both, flush);
}
static const char *end(BOOLEAN *flush) { return ip_view_end(&map, &view, IpViewOverOrder, flush); }

/* One root as the processor reads it (Figures 5-29, 5-33, 5-34 and pp. 618-620). */
typedef struct { uint64_t frame, table[4]; unsigned rights, shift, tables; uint64_t rest; } Walk;
static Walk walk(uint64_t root, uint64_t gpa)
{
    Walk w = {.rights = 7};
    for (unsigned shift = 39;; shift -= 9) {
        if (root < Block || root - Block >= BlockBytes || (root & 0xfff)) return (Walk){.shift = 99};
        w.table[w.tables++] = root;
        const uint64_t e = tables[(root - Block) / 8 + (gpa >> shift & 511)], address = e & 0x000ffffffffff000ull;
        if (!(e & 1)) return (Walk){.shift = 98};
        if (!(e >> 1 & 1)) w.rights &= ~2u;
        if (!(e >> 2 & 1)) return (Walk){.shift = 97};
        if (e >> 63) w.rights &= ~4u;
        if (shift == 12 || (shift != 39 && (e >> 7 & 1))) {
            const uint64_t span = (1ull << shift) - 1;
            w.frame = (address & ~span) + (gpa & span & ~0xfffull);
            w.shift = shift;
            w.rest = e & (0xfffull & ~2ull & ~(shift > 12 ? 0ull : 0x40ull)); /* all but R/W and D of a small leaf */
            return w;
        }
        root = address;
    }
}
/* Both roots lead to the same frame with the same rights and type at every page but `top`.
 * same = 0: they need not agree yet; count how many do not. */
static int differ(uint64_t top, unsigned *count)
{
    static const uint64_t at[] = {0, 0x1000, 0x200000, Block + 0x1000, 0x7f000000, 0x100000000, 0x140000000, 0x200000000,
                                  0x7fffffffffull & ~0xfffull, 0x8000000000ull, 0xfffffff000ull};
    *count = 0;
    for (unsigned n = 0; n < sizeof at / sizeof at[0] + 512 + 1024 + 512; ++n) {
        const unsigned few = sizeof at / sizeof at[0];
        const uint64_t base = TOP & ~0x1fffffull;
        const uint64_t gpa = n < few ? at[n] : n - few < 512 ? base + 0x1000ull * (n - few)
                           : n - few < 1536 ? (TOP & ~0x3fffffffull) + 0x100000ull * (n - few - 512)
                                            : 0x40000000ull * (n - few - 1536);
        const Walk o = walk(map.root, gpa), v = walk(view.table[0], gpa);
        CHECK(o.shift < 97);
        if (gpa == top) {
            CHECK(v.shift == 12 && v.frame == top && v.rights == 7 && v.rest == o.rest);
            CHECK(o.shift == 12 && o.frame == top && o.rights == 5);
        } else if (o.shift != v.shift || o.frame != v.frame || o.rights != v.rights || o.rest != v.rest) ++*count;
    }
    return 0;
}
static int same(uint64_t top)
{
    unsigned count;
    OK(differ(top, &count));
    CHECK(!count);
    return 0;
}

static int check_roots(void)
{
    BOOLEAN flush = FALSE;
    unsigned count;
    for (int page1g = 0; page1g < 2; ++page1g) {
        OK(build(page1g));
        const uint32_t before = map.pool.used, split = page1g ? 2 : 1;
        const unsigned whole = walk(map.root, TOP).shift;
        CHECK(whole == (page1g ? 30u : 21u));
        ip_view_sync(&map, &view); /* without a watch it touches nothing */
        CHECK(map.pool.used == before && !view.table[0]);
        flush = FALSE;
        CHECK(!begin(TOP, &flush) && flush && view.top[0] == TOP && view.number == 1);
        CHECK(map.pool.used == before + split + 4);
        ip_view_sync(&map, &view);
        OK(same(TOP));
        /* four tables of its own, all others shared */
        const Walk o = walk(map.root, TOP), w = walk(view.table[0], TOP);
        for (unsigned i = 0; i < 4; ++i) CHECK(o.table[i] != w.table[i]);
        CHECK(w.table[0] == view.table[0]);
        const Walk far_o = walk(map.root, TOP ^ 0x200000), far_w = walk(view.table[0], TOP ^ 0x200000);
        CHECK(far_o.tables == far_w.tables && far_o.table[1] != far_w.table[1]);
        if (!page1g) {
            const Walk next_o = walk(map.root, TOP ^ 0x40000000), next_w = walk(view.table[0], TOP ^ 0x40000000);
            CHECK(next_o.table[1] != next_w.table[1] && next_o.table[2] == next_w.table[2]);
        }

        /* A second one, and what is no place for a top table: nothing changes. */
        const uint32_t used = map.pool.used;
        CHECK(is(begin(TOP + 0x1000, &flush), "VIEW TWICE") && view.number == 1 && view.top[0] == TOP);

        /* Changes of the first root: in the table of the frame, in a leaf beside it, in the next GiB,
         * whose leaf is an entry of W's own table only if it has 1 GiB, and far away. */
        static const uint64_t at[] = {TOP + 0x1000, TOP ^ 0x400000, TOP ^ 0x40000000, 0x9000000000ull};
        for (unsigned i = 0; i < 4; ++i) {
            CHECK(!ip_map_rights(&map, at[i], IpMapR, &flush));
            OK(differ(TOP, &count));
            CHECK(!(i < (page1g ? 3u : 2u)) == !count);
            ip_view_sync(&map, &view);
            OK(same(TOP));
            CHECK(walk(view.table[0], at[i]).rights == 1 && walk(view.table[0], at[i]).shift == 12);
        }
        CHECK(map.pool.used > used);

        flush = FALSE;
        CHECK(!end(&flush) && flush && !view.top[0] && view.number == 2 && view.id == 1 && view.over == IpViewOverOrder);
        CHECK(walk(map.root, TOP).rights == 7 && walk(map.root, TOP).shift == 12);
        CHECK(is(end(&flush), "VIEW NONE") && view.number == 2);

        /* The next one takes no pages but those of its split, and W lets go of the first frame. */
        const uint32_t kept = map.pool.used;
        const uint64_t other = 0x654321000;
        CHECK(!begin(other, &flush) && view.number == 3 && view.id == 3 && view.over == IpViewOn);
        CHECK(map.pool.used == kept + split);
        ip_view_sync(&map, &view);
        CHECK(walk(map.root, other).rights == 5 && walk(view.table[0], other).rights == 7);
        CHECK(walk(map.root, TOP).rights == 7 && walk(view.table[0], TOP).rights == 7);
    }
    return 0;
}

/* Two top tables of one process, whose ways part at each level or only in the page table. */
static int check_two(void)
{
    static const uint64_t apart[] = {0x1000, 0x200000, 0x40000000, 0x8000000000};
    static const unsigned own[] = {4, 5, 6, 7};
    for (int page1g = 0; page1g < 2; ++page1g) for (unsigned i = 0; i < 4; ++i) {
        const uint64_t top[2] = {TOP, TOP ^ apart[i]};
        BOOLEAN flush = FALSE;
        OK(build(page1g));
        CHECK(!ip_view_begin(&map, &types, &view, top, &flush) && flush);
        for (int again = 0; again < 2; ++again) {
            ip_view_sync(&map, &view);
            unsigned tables_own = 0;
            uint64_t seen[8];
            for (unsigned n = 0; n < 2; ++n) {
                const Walk o = walk(map.root, top[n]), w = walk(view.table[0], top[n]);
                CHECK(o.shift == 12 && o.frame == top[n] && o.rights == 5);
                CHECK(w.shift == 12 && w.frame == top[n] && w.rights == 7 && w.rest == o.rest);
                for (unsigned level = 0; level < 4; ++level) {
                    unsigned k = 0;
                    CHECK(w.table[level] != o.table[level]);
                    while (k < tables_own && seen[k] != w.table[level]) ++k;
                    if (k == tables_own) seen[tables_own++] = w.table[level];
                }
                for (unsigned page = 0; page < 512; ++page) {
                    const uint64_t gpa = (top[n] & ~0x1fffffull) + 0x1000ull * page;
                    const Walk a = walk(map.root, gpa), b = walk(view.table[0], gpa);
                    if (gpa != top[0] && gpa != top[1]) CHECK(a.frame == b.frame && a.rights == b.rights && a.shift == b.shift && a.rest == b.rest);
                }
            }
            CHECK(tables_own == own[i]);
            /* a change of O in the page table of the second one */
            if (!again) CHECK(!ip_map_rights(&map, top[1] ^ 0x8000, IpMapR, &flush) && walk(view.table[0], top[1] ^ 0x8000).rights == 7);
            else CHECK(walk(view.table[0], top[1] ^ 0x8000).rights == 1);
        }
        CHECK(!end(&flush) && !view.top[1]);
        CHECK(walk(map.root, top[0]).rights == 7 && walk(map.root, top[1]).rights == 7);
    }
    /* A second one that cannot be: the first keeps its rights too. */
    static const struct { uint64_t second; const char *want; } row[] = {
        {TOP, "VIEW ADDRESS"}, {TOP + 0x1008, "VIEW ADDRESS"}, {1ull << 40, "VIEW ADDRESS"}, {Block, "VIEW PAGE"}};
    OK(build(1));
    const uint32_t used = map.pool.used;
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        const uint64_t top[2] = {TOP, row[i].second};
        BOOLEAN flush = FALSE;
        CHECK(is(ip_view_begin(&map, &types, &view, top, &flush), row[i].want));
        CHECK(!flush && !view.top[0] && !view.top[1] && !view.number && map.pool.used == used && walk(map.root, TOP).rights == 7);
    }
    /* Nor is there a second one without a first: [0] says whether there is a watch. */
    static const uint64_t second[2] = {0, TOP};
    BOOLEAN flush = FALSE;
    CHECK(is(ip_view_begin(&map, &types, &view, second, &flush), "VIEW ADDRESS") && !flush && !view.number && map.pool.used == used);
    return 0;
}

/* Splits are for ever, so all watches together have a bound, and the rest of the pool is not theirs. */
static int check_pages(void)
{
    BOOLEAN flush = FALSE;
    OK(build(1));
    const uint32_t before = map.pool.used;
    unsigned n = 0;
    const char *why = 0;
    for (; n < 200 && (why = begin(0x4000000000ull + 0x40000000ull * n, &flush)) == 0; ++n) {
        CHECK(map.pool.used - before == view.pages && view.pages <= IpViewPages);
        CHECK(!end(&flush));
    }
    CHECK(is(why, "VIEW PAGES OUT") && n > 1 && view.pages + 2 > IpViewPages && !view.top[0]);
    CHECK(map.pool.used - before == view.pages && ip_map_room(&map) > 100);
    CHECK(!begin(0x4000000000ull, &flush)); /* one that has its split already */
    return 0;
}

static int check_refusals(void)
{
    BOOLEAN flush = FALSE;
    static const struct { uint64_t top; const char *want; } row[] = {
        {0, "VIEW ADDRESS"}, {TOP + 8, "VIEW ADDRESS"}, {1ull << 40, "VIEW ADDRESS"}, {~0xfffull, "VIEW ADDRESS"},
        {Block, "VIEW PAGE"}, {Block + BlockBytes - 0x1000, "VIEW PAGE"}};
    OK(build(1));
    const uint32_t used = map.pool.used;
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        CHECK(is(begin(row[i].top, &flush), row[i].want));
        CHECK(!flush && !view.top[0] && !view.number && !view.table[0] && map.pool.used == used);
    }
    /* A page that somebody else has taken rights from is not ours. */
    CHECK(!ip_map_rights(&map, TOP, IpMapR | IpMapX, &flush));
    CHECK(is(begin(TOP, &flush), "VIEW PAGE"));
    CHECK(!ip_map_rights(&map, TOP, IpMapR | IpMapW, &flush));
    CHECK(is(begin(TOP, &flush), "VIEW PAGE"));
    CHECK(!ip_map_rights(&map, TOP, 0, &flush));
    CHECK(is(begin(TOP, &flush), "VIEW PAGE"));
    /* Nor is one of a device, which has every right in the map: 1 GiB of UC by the MTRRs (pp. 685-687). */
    static const uint64_t device[2] = {TOP, TOP ^ 0x40000000};
    OK(build(1));
    ip_map_cpu_set(&types, 0x200, TOP & ~0x3fffffffull);
    ip_map_cpu_set(&types, 0x201, 0xffc0000800);
    flush = FALSE;
    CHECK(is(begin(TOP, &flush), "VIEW PAGE") && !flush && !view.number && map.pool.used == used);
    CHECK(is(ip_view_begin(&map, &types, &view, (const uint64_t[2]){device[1], device[0]}, &flush), "VIEW PAGE") && !view.number);
    CHECK(walk(map.root, device[1]).rights == 7 && !begin(device[1], &flush));
    /* The pool: two for the split of 1 GiB and four for W. */
    OK(build(1));
    const uint32_t pages = map.pool.pages, now = map.pool.used;
    flush = FALSE;
    map.pool.pages = now + 5;
    CHECK(is(begin(TOP, &flush), "VIEW PAGES OUT") && !flush && map.pool.used == now && !view.table[0]);
    map.pool.pages = now + 6;
    CHECK(!begin(TOP, &flush) && map.pool.used == now + 6);
    CHECK(!end(&flush) && !begin(TOP, &flush)); /* no page is needed */
    map.pool.pages = pages;
    return 0;
}

/* ---- sites for W only ---- */
static int check_sites(void)
{
    const uint64_t top[2] = {TOP, TOP + 0x1000};
    IpDebugList list;
    BOOLEAN flush;
    unsigned at = 9;
    memset(&list, 0, sizeof list);
    OK(build(1));
    CHECK(is(ip_view_arm(&view, &list, TOP, 3, 0x1000, &at), "SITE NOT WATCHED"));
    CHECK(is(ip_view_arm(&view, &list, 0, 3, 0x1000, &at), "SITE NOT WATCHED") && !list.number);
    CHECK(!ip_view_begin(&map, &types, &view, top, &flush));
    CHECK(is(ip_view_arm(&view, &list, TOP + 0x2000, 3, 0x1000, &at), "SITE NOT WATCHED") && !list.number && at == 9);
    CHECK(is(ip_view_arm(&view, &list, 0, 3, 0x1000, &at), "SITE NOT WATCHED"));
    CHECK(!ip_view_arm(&view, &list, TOP, 3, 0x1000, &at) && at == 0 && list.site[0].view == 1 && list.site[0].armed);
    CHECK(is(ip_view_arm(&view, &list, TOP, 3, 0x1000, &at), "SITE TWICE"));
    CHECK(!ip_debug_arm(&list, TOP, 3, 0x2000, &at) && at == 1 && !list.site[1].view);
    CHECK(!ip_view_arm(&view, &list, TOP + 0x1000, 0, 0x3000, &at) && at == 2 && list.site[2].view == 1);
    CHECK(ip_debug_disarm(&list, 2, IpDebugDownRepeated));
    /* The end takes down what is armed, and a pause is one no longer. The other site stays. */
    CHECK(ip_view_disarm(&list) == 1);
    CHECK(!list.site[0].armed && list.site[0].down == IpDebugDownView && list.site[1].armed && list.site[1].down == IpDebugUp);
    CHECK(list.site[2].down == IpDebugDownView && is(ip_debug_rearm(&list, 2), "SITE NOT PAUSED"));
    CHECK(!ip_view_disarm(&list));
    /* The place of such a site is one for any other. */
    CHECK(!ip_debug_arm(&list, TOP, 3, 0x1000, &at) && at == 0 && !list.site[0].view);
    CHECK(is(ip_view_over_name(IpViewOn), "ON") && is(ip_view_over_name(IpViewOverOrder), "ORDER"));
    CHECK(is(ip_view_over_name(IpViewOverOutside), "OUTSIDE") && is(ip_view_over_name(IpViewOverSession), "SESSION"));
    return 0;
}

/* ---- one processor ---- */
static uint8_t vmcb[0x1000];
static uint64_t get(unsigned at) { uint64_t v; memcpy(&v, vmcb + at, 8); return v; }
static void put(unsigned at, uint64_t v) { memcpy(vmcb + at, &v, 8); }
static int in_w(const IpViewCpu *c, int in)
{
    CHECK(c->in == in && get(0x0b0) == (in ? view.table[0] : map.root));
    CHECK((get(0) & 0xffffffff) == (in ? 0x00090011u : 0x00010011u)); /* the writes of CR0-15 are bits 31:16 */
    return 0;
}
static void fault(uint64_t cr3, uint64_t at, uint64_t info, unsigned cpl, uint64_t event)
{
    put(0x550, cr3); put(0x070, 0x400); put(0x078, info); put(0x080, at); put(0x088, event); vmcb[0x4cb] = (uint8_t)cpl;
}
/* TLB_CONTROL is the byte at 05Ch: 1 and 3 flush all of the guest, 7 leaves global ones, 0 all (p. 1014). */
static int check_gate(void)
{
    static const struct { uint8_t control; int stale; } row[] = {{0, 1}, {7, 1}, {1, 0}, {3, 0}};
    for (unsigned i = 0; i < 4; ++i) {
        IpViewCpu c;
        memset(&c, 0, sizeof c);
        memset(vmcb, 0, sizeof vmcb);
        put(0x0b0, 0x5000);
        CHECK(!ip_view_gate(vmcb, &c) && !ip_view_gate(vmcb, &c)); /* the first entry, and the same root */
        put(0x0b0, 0x6000);
        vmcb[0x05c] = row[i].control;
        const char *why = ip_view_gate(vmcb, &c);
        CHECK(row[i].stale ? is(why, "VIEW STALE") : !why);
        if (row[i].stale) continue;
        vmcb[0x05c] = 0;
        CHECK(!ip_view_gate(vmcb, &c));
        put(0x0b0, 0x5000);
        CHECK(is(ip_view_gate(vmcb, &c), "VIEW STALE")); /* the way back too */
    }
    return 0;
}
/* An exit that shows the watched process in O at CPL 3. Codes: Appendix C. */
static int check_stray(void)
{
    static const struct { uint64_t code, cr3, at; uint8_t cpl, in; uint64_t want, early; } row[] = {
        {0x81, TOP, 0, 3, 0, 1}, {0x81, TOP | 5, 0, 3, 0, 1}, {0x5d, TOP, 0, 3, 0, 1},
        {0x41, TOP, 0, 3, 0, 0, 1}, {0x41, TOP, 0, 0, 0, 0}, {0x41, TOP, 0, 3, 1, 0}, {0x41, TOP + 0x1000, 0, 3, 0, 0},
        {0x81, TOP, 0, 0, 0, 0}, {0x81, TOP, 0, 3, 1, 0}, {0x81, TOP + 0x1000, 0, 3, 0, 0}, {0x81, 0, 0, 3, 0, 0},
        {0x5e, TOP, 0, 3, 0, 0}, {0x60, TOP, 0, 3, 0, 0}, {0x61, TOP, 0, 3, 0, 0}, {0x64, TOP, 0, 3, 0, 0},
        {0x65, TOP, 0, 3, 0, 1}, {0x400, TOP, TOP + 0x7f8, 3, 0, 0}, {0x400, TOP, 0xfee00300, 3, 0, 1}};
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        IpViewCpu c;
        memset(&c, 0, sizeof c);
        memset(vmcb, 0, sizeof vmcb);
        c.top[0] = TOP;
        c.in = row[i].in;
        put(0x070, row[i].code); put(0x080, row[i].at); put(0x550, row[i].cr3);
        vmcb[0x4cb] = row[i].cpl;
        ip_view_exit(vmcb, &c);
        if (c.seen.stray != row[i].want || c.seen.early != row[i].early) {
            printf("line %d: failed: stray row %u\n", __LINE__, i);
            return 1;
        }
    }
    return 0;
}
/* Two top tables are one process: each frame is the way in, and from one to the other is no way out. */
static int check_both(void)
{
    const uint64_t top[2] = {TOP, TOP ^ 0x40000000}, limit = 1ull << 40;
    BOOLEAN flush;
    IpViewCpu c;
    OK(build(1));
    memset(&c, 0, sizeof c);
    memset(vmcb, 0, sizeof vmcb);
    put(0, 0x00010011);
    CHECK(!ip_view_begin(&map, &types, &view, top, &flush) && ip_view_enter(vmcb, &map, &view, &c) == 1);
    for (unsigned n = 0; n < 2; ++n) {
        fault(top[n], top[n] + 8, 0x200000007ull, 3, 0);
        CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewGoes && c.seen.in == n + 1 && !c.seen.outside);
        OK(in_w(&c, 1));
        CHECK(ip_view_cr3(vmcb, &map, &view, &c, top[!n], limit) && c.seen.same == n + 1 && c.seen.out == n);
        OK(in_w(&c, 1));
        CHECK(ip_view_cr3(vmcb, &map, &view, &c, 0x5000, limit) && c.seen.out == n + 1);
        OK(in_w(&c, 0));
    }
    return 0;
}
static int check_processor(void)
{
    const uint64_t limit = 1ull << 40, walked = 0x200000007ull, final = 0x100000007ull;
    BOOLEAN flush;
    IpViewCpu c;
    OK(build(1));
    memset(&c, 0, sizeof c);
    memset(vmcb, 0, sizeof vmcb);
    put(0, 0x00010011);
    put(0x0b0, map.root);

    /* No watch: nothing to load, no page is ours. */
    CHECK(!ip_view_enter(vmcb, &map, &view, &c) && !get(0x4c8) && get(0) == 0x00010011);
    fault(TOP, TOP, walked, 3, 0);
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewNo && !c.in);
    fault(0, 0x10, walked, 3, 0); /* page 0 is not the watched one either */
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewNo && !c.in);
    ip_view_mark(vmcb, &c); /* nor is a process with CR3 = 0 the watched one */
    CHECK(c.seen.other == 1 && !c.seen.own && !c.seen.missed);

    CHECK(!begin(TOP, &flush));
    ip_view_sync(&map, &view);
    fault(TOP, TOP, walked, 3, 0); /* before the next entry the processor knows nothing of it */
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewNo);
    c.seen.in = c.seen.kept = c.seen.info = 77;
    CHECK(ip_view_enter(vmcb, &map, &view, &c) == 1 && c.top[0] == TOP && !c.seen.in && !c.seen.kept && !c.seen.info);
    OK(in_w(&c, 0));
    CHECK(ip_view_enter(vmcb, &map, &view, &c) == 0);

    /* In at the first walk, with a PCID or without, at any entry of the table. */
    put(0x578, 0x401000);
    fault(TOP | 5, TOP + 0xff8, walked, 3, 0);
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewGoes && c.seen.in == 1 && c.seen.user == 1 && !c.seen.delivery);
    CHECK(!c.seen.outside && c.seen.info == walked && !c.seen.event && c.seen.rip == 0x401000);
    OK(in_w(&c, 1));
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewStale); /* it is writable there */
    fault(TOP, TOP + 0x1000, walked, 3, 0);
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewNo);
    OK(in_w(&c, 1));

    /* The same table again, then another one. */
    CHECK(ip_view_cr3(vmcb, &map, &view, &c, TOP | 0x18, limit) && get(0x550) == (TOP | 0x18) && c.seen.same == 1 && !c.seen.out);
    OK(in_w(&c, 1));
    CHECK(ip_view_cr3(vmcb, &map, &view, &c, TOP + 0x1000, limit) && get(0x550) == TOP + 0x1000 && c.seen.out == 1);
    OK(in_w(&c, 0));

    /* In the delivery of an event, at CPL 0. */
    fault(TOP, TOP, walked, 0, 0x80000060);
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewGoes && c.seen.in == 2 && c.seen.user == 1 && c.seen.delivery == 1);
    CHECK(c.seen.event == 0x80000060);
    /* What the processor cannot form is refused, and nothing happens. Bit 63 is a request with PCIDE only. */
    CHECK(!ip_view_cr3(vmcb, &map, &view, &c, limit, limit) && !ip_view_cr3(vmcb, &map, &view, &c, 1ull << 63, limit));
    CHECK(get(0x550) == TOP && c.seen.out == 1 && c.seen.same == 1);
    OK(in_w(&c, 1));
    put(0x548, 1ull << 17);
    CHECK(ip_view_cr3(vmcb, &map, &view, &c, 1ull << 63 | 0x5007, limit) && get(0x550) == 0x5007 && c.seen.out == 2);
    OK(in_w(&c, 0));
    put(0x548, 0);

    /* Somebody else writes to the frame: in W until its next MOV CR3. */
    fault(0x5000, TOP + 8, final, 0, 0);
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewGoes && c.seen.outside == 1 && c.seen.in == 2);
    OK(in_w(&c, 1));
    CHECK(!ip_view_many(&c));
    c.seen.outside = IpViewOutsideMost - 1;
    CHECK(!ip_view_many(&c));
    ++c.seen.outside;
    CHECK(ip_view_many(&c));
    vmcb[0x4cb] = 3;
    ip_view_mark(vmcb, &c); /* it is not the watched one, wherever it runs */
    CHECK(c.seen.other == 1 && c.seen.kept == 1 && !c.seen.own);
    CHECK(ip_view_cr3(vmcb, &map, &view, &c, 0x5000, limit) && c.seen.out == 3);
    OK(in_w(&c, 0));
    ip_view_mark(vmcb, &c);
    CHECK(c.seen.other == 2 && c.seen.kept == 1);
    put(0x550, TOP | 3);
    ip_view_mark(vmcb, &c);
    CHECK(c.seen.own == 1 && c.seen.missed == 1);
    fault(TOP | 3, TOP, walked, 3, 0);
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewGoes);
    ip_view_mark(vmcb, &c);
    CHECK(c.seen.own == 2 && c.seen.missed == 1);

    /* The watch ends while the processor is in W. */
    CHECK(!end(&flush) && ip_view_enter(vmcb, &map, &view, &c) == 1 && !c.top[0] && c.seen.own == 2); /* what it has counted stays */
    OK(in_w(&c, 0));
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewNo);
    /* So does one that ends and begins between two entries of this processor. */
    CHECK(!begin(TOP, &flush) && ip_view_enter(vmcb, &map, &view, &c) == 1);
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewGoes);
    CHECK(!end(&flush) && !begin(TOP + 0x3000, &flush));
    CHECK(ip_view_enter(vmcb, &map, &view, &c) == 1 && c.top[0] == TOP + 0x3000);
    OK(in_w(&c, 0));
    return 0;
}

int main(void)
{
    if (check_roots() || check_two() || check_pages() || check_refusals() || check_sites() || check_gate() || check_stray() ||
        check_both() || check_processor()) return 1;
    puts("ip_view: all checks passed");
    return 0;
}
