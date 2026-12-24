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
static IpView view;
static uint64_t *tables;

static int build(int page1g)
{
    static const uint64_t wb = 0x0606060606060606ull;
    IpMapCpu c;
    IpMapHidden hidden = {Block, BlockBytes, Block + BlockBytes};
    uint32_t msr;
    memset(&c, 0, sizeof c);
    ip_map_cpu_init(&c, 0x2bd3fbff | (page1g ? 1u << 26 : 0), 0x3028, 0, 0x0007040600070406ull);
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&c, i)) != 0; ++i)
        ip_map_cpu_set(&c, msr, msr == 0xfe ? 0x508 : msr == 0x2ff ? 0xc06 : msr >= 0x250 && msr <= 0x26f ? wb : 0);
    if (!tables) tables = _aligned_malloc(BlockBytes, 4096);
    CHECK(tables);
    memset(tables, 0xcc, BlockBytes);
    memset(&view, 0, sizeof view);
    StockNptPool pool = {.virt = tables, .phys = Block, .pages = Pages};
    const char *why = ip_map_build(&map, &c, &hidden, 1, pool);
    if (why) { printf("build: %s\n", why); return 1; }
    return 0;
}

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
        CHECK(!ip_view_begin(&map, &view, TOP, &flush) && flush && view.top == TOP && view.number == 1);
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
        CHECK(is(ip_view_begin(&map, &view, TOP + 0x1000, &flush), "VIEW TWICE") && view.number == 1 && view.top == TOP);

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
        CHECK(!ip_view_end(&map, &view, &flush) && flush && !view.top && view.number == 2);
        CHECK(walk(map.root, TOP).rights == 7 && walk(map.root, TOP).shift == 12);
        CHECK(is(ip_view_end(&map, &view, &flush), "VIEW NONE") && view.number == 2);

        /* The next one takes no pages but those of its split, and W lets go of the first frame. */
        const uint32_t kept = map.pool.used;
        const uint64_t other = 0x654321000;
        CHECK(!ip_view_begin(&map, &view, other, &flush) && view.number == 3);
        CHECK(map.pool.used == kept + split);
        ip_view_sync(&map, &view);
        CHECK(walk(map.root, other).rights == 5 && walk(view.table[0], other).rights == 7);
        CHECK(walk(map.root, TOP).rights == 7 && walk(view.table[0], TOP).rights == 7);
    }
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
        CHECK(is(ip_view_begin(&map, &view, row[i].top, &flush), row[i].want));
        CHECK(!flush && !view.top && !view.number && !view.table[0] && map.pool.used == used);
    }
    /* A page that somebody else has taken rights from is not ours. */
    CHECK(!ip_map_rights(&map, TOP, IpMapR | IpMapX, &flush));
    CHECK(is(ip_view_begin(&map, &view, TOP, &flush), "VIEW PAGE"));
    CHECK(!ip_map_rights(&map, TOP, IpMapR | IpMapW, &flush));
    CHECK(is(ip_view_begin(&map, &view, TOP, &flush), "VIEW PAGE"));
    CHECK(!ip_map_rights(&map, TOP, 0, &flush));
    CHECK(is(ip_view_begin(&map, &view, TOP, &flush), "VIEW PAGE"));
    /* The pool: two for the split of 1 GiB and four for W. */
    OK(build(1));
    const uint32_t pages = map.pool.pages, now = map.pool.used;
    flush = FALSE;
    map.pool.pages = now + 5;
    CHECK(is(ip_view_begin(&map, &view, TOP, &flush), "MAP PAGES OUT") && !flush && map.pool.used == now && !view.table[0]);
    map.pool.pages = now + 6;
    CHECK(!ip_view_begin(&map, &view, TOP, &flush) && map.pool.used == now + 6);
    CHECK(!ip_view_end(&map, &view, &flush) && !ip_view_begin(&map, &view, TOP, &flush)); /* no page is needed */
    map.pool.pages = pages;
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

    CHECK(!ip_view_begin(&map, &view, TOP, &flush));
    ip_view_sync(&map, &view);
    fault(TOP, TOP, walked, 3, 0); /* before the next entry the processor knows nothing of it */
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewNo);
    c.seen.in = c.seen.kept = c.seen.info = 77;
    CHECK(ip_view_enter(vmcb, &map, &view, &c) == 1 && c.top == TOP && !c.seen.in && !c.seen.kept && !c.seen.info);
    OK(in_w(&c, 0));
    CHECK(ip_view_enter(vmcb, &map, &view, &c) == 0);

    /* In at the first walk, with a PCID or without, at any entry of the table. */
    fault(TOP | 5, TOP + 0xff8, walked, 3, 0);
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewGoes && c.seen.in == 1 && c.seen.user == 1 && !c.seen.delivery);
    CHECK(!c.seen.outside && c.seen.info == walked);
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
    CHECK(!ip_view_end(&map, &view, &flush) && ip_view_enter(vmcb, &map, &view, &c) == 1 && !c.top && !c.seen.own);
    OK(in_w(&c, 0));
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewNo);
    /* So does one that ends and begins between two entries of this processor. */
    CHECK(!ip_view_begin(&map, &view, TOP, &flush) && ip_view_enter(vmcb, &map, &view, &c) == 1);
    CHECK(ip_view_fault(vmcb, &map, &view, &c) == IpViewGoes);
    CHECK(!ip_view_end(&map, &view, &flush) && !ip_view_begin(&map, &view, TOP + 0x3000, &flush));
    CHECK(ip_view_enter(vmcb, &map, &view, &c) == 1 && c.top == TOP + 0x3000);
    OK(in_w(&c, 0));
    return 0;
}

int main(void)
{
    if (check_roots() || check_refusals() || check_processor()) return 1;
    puts("ip_view: all checks passed");
    return 0;
}
