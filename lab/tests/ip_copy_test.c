/* Host test of firmware/ip_copy.h: the walk through all tables of a process in every paging mode, the list with
 * its rights, large pages and pages that are not there, parts that go on where the last one ended, and a store
 * and a list that are full. The loop around it is that of ip_copying.h in short; its own test has the real one.
 * Rights and the bits of an entry that is not present are written from AMD APM vol. 2 (24593 Rev. 3.46), physical
 * pp. 618-620, and not taken from the header. The forms of the entries are those of ip_walk_test.c.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_copy_test.c */
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_copy.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }
static __declspec(align(4096)) uint8_t vmcb[4096];
static void put(unsigned at, uint64_t v) { memcpy(vmcb + at, &v, 8); }

/* Tables at physical 1000h and so on. */
enum { Tables = 8, I4 = 0xff, I3 = 0x1da, I2 = 0x1ad, I1 = 0x43 };
static uint64_t memory[Tables][512], hole; /* hole: a table that cannot be read */
static uint32_t *half(unsigned table) { return (uint32_t *)memory[table]; }
static IpCopy store;
#define LINEAR UINT64_C(0x00007ff6b5a43000)
#define LARGE UINT64_C(0x00007ff6b5c00000) /* the next 2 MiB behind those with LINEAR */
#define LOWER (UINT64_C(1) << 47)
#define EMPTY UINT64_C(0x23456000)         /* a page of zeros */
#define ALL (~UINT64_C(0))

static void fresh(void)
{
    memset(vmcb, 0, sizeof vmcb);
    memset(memory, 0, sizeof memory);
    memset(&store, 0, sizeof store);
    hole = 0;
    put(0x4d0, 1 << 12 | 1 << 11 | 1 << 10 | 1 << 8); /* EFER: SVME, NXE, LMA, LME */
    put(0x548, 0x20);
    put(0x558, 0x80010001);
    put(0x668, 0x0007040600070406);
    memory[1][I4] = 0x2007;
    memory[2][I3] = 0x3007;
    memory[3][I2] = 0x4007;
    memory[4][I1] = 0x8000123456789007;
}
static int word_at(uint64_t at, uint64_t *value)
{
    if (at < 0x1000 || at >= Tables * 0x1000 || (hole && at >> 12 == hole >> 12)) return 0;
    *value = memory[at >> 12][at >> 3 & 511];
    return 1;
}
/** @param most so many looks at the clock until the time is over. */
static const char *copy(uint64_t process, uint64_t from, uint64_t to, uint64_t most)
{
    IpCopyWalk w;
    IpCopyRecord r;
    IpCopyEnd end = IpCopyDone;
    uint64_t word;
    const char *why = ip_copy_walk(&w, vmcb, process, from, to);
    if (why) return why;
    const uint64_t root = w.level[0].at.at;
    ip_copy_begin(&store, vmcb, process, from, to);
    for (unsigned i = 0; i < ip_copy_tops(&store); ++i) ip_copy_top(&store, i, word_at(root + 8ull * i, &word) ? word : 0);
    while (w.left) {
        if (!word_at(ip_copy_slot(&w), &word)) ip_copy_shut(&w, &r);
        else {
            const IpWalkStep step = ip_copy_step(&w, vmcb, word, &r);
            if (step == IpWalkOn) continue;
            if (step == IpWalkDone) {
                uint8_t *at = ip_copy_room(&store);
                if (!at) { end = IpCopyFull; break; }
                memcpy(at, &r.frame, 8);
                r.what = r.frame == EMPTY ? IpCopyZero : IpCopyKept;
            }
        }
        if (!ip_copy_note(&store, &r)) { end = IpCopyListFull; break; }
        ip_copy_pass(&w, r.pages);
        if (w.left && !--most) { end = IpCopyTime; break; }
    }
    ip_copy_end(&store, end, w.linear);
    return 0;
}
static int same(uint64_t n, uint64_t linear, uint64_t frame, uint64_t entry, uint64_t pages, uint32_t kept, unsigned what,
                unsigned rights, unsigned shift)
{
    const IpCopyRecord *r = ip_copy_record(&store, n);
    uint64_t first = 0;
    if (r && r->copy) memcpy(&first, ip_copy_page(&store, r->copy), 8);
    return r && r->linear == linear && r->frame == frame && r->entry == entry && r->pages == pages && r->copy == kept &&
           r->what == what && r->rights == rights && r->shift == shift && !r->changing && first == (kept ? frame : 0);
}

static int check_long(void)
{
    const uint64_t away = 0x5a5a5a5a5a5a5a5a;
    const IpCopyTold *t = &store.told;
    fresh();
    memory[4][I1 + 1] = memory[4][I1 + 2] = away;
    memory[4][I1 + 4] = EMPTY | 5;
    memory[4][I1 + 5] = 0x23457017; /* PCD: not WB */
    CHECK(!copy(0x1000, 0, LOWER, ALL) && t->number == 1 && t->end == IpCopyDone && !t->next && t->to == LOWER);
    CHECK(t->records == 4 && t->kept == 1 && t->zero == 1 && t->absent == 2 && t->refused == 1 && t->moved == ALL);
    CHECK(t->process == 0x1000 && t->cr0 == 0x80010001 && t->cr4 == 0x20 && t->efer == 0xd00); /* 1000h is not the guest's */
    CHECK(same(1, LINEAR, 0x123456789000, 0x8000123456789007, 1, 1, IpCopyKept, IpCopyW | IpCopyU, 12));
    CHECK(same(2, LINEAR + 0x1000, 0, away, 2, 0, IpCopyAbsent, 0, 12));
    CHECK(same(3, LINEAR + 0x4000, EMPTY, EMPTY | 5, 1, 0, IpCopyZero, IpCopyU | IpCopyX, 12));
    CHECK(same(4, LINEAR + 0x5000, 0, 0x23457017, 1, 0, IpCopyRefused, IpCopyW | IpCopyU | IpCopyX, 12));
    CHECK(!ip_copy_record(&store, 0) && !ip_copy_record(&store, 5) && !ip_copy_page(&store, 0) && !ip_copy_page(&store, 2));
    /* A right that any level does not give is not there. */
    memory[3][I2] = 0x4005;
    CHECK(!copy(0x1000, LINEAR, LINEAR + 0x1000, ALL) && ip_copy_record(&store, 1)->rights == IpCopyU && t->number == 2);
    memory[3][I2] = 0x4007;
    memory[2][I3] = 0x3003;
    CHECK(!copy(0x1000, LINEAR, LINEAR + 0x1000, ALL) && ip_copy_record(&store, 1)->rights == IpCopyW);
    memory[2][I3] = 0x8000000000003007;
    memory[4][I1] = 0x7007;
    CHECK(!copy(0x1000, LINEAR, LINEAR + 0x1000, ALL) && ip_copy_record(&store, 1)->rights == (IpCopyW | IpCopyU));
    return 0;
}
static int check_large(void)
{
    fresh();
    memory[3][I2 + 1] = 0x400000e7;
    CHECK(!copy(0x1000, LARGE + 0x5000, LARGE + 0x8000, ALL) && store.told.records == 3 && store.told.kept == 3);
    for (unsigned i = 0; i < 3; ++i)
        CHECK(same(i + 1, LARGE + 0x5000 + 0x1000 * i, 0x40005000 + 0x1000 * i, 0x400000e7, 1, i + 1, IpCopyKept, 7, 21));
    /* All of it, and what is before and behind. */
    CHECK(!copy(0x1000, 0, LOWER, ALL) && store.told.kept == 513 && !store.told.next);
    CHECK(same(513, LARGE + 0x1ff000, 0x401ff000, 0x400000e7, 1, 513, IpCopyKept, 7, 21));
    memory[3][I2 + 1] = 0x400000e6; /* not present: one record for its 2 MiB, or for what was asked for of them */
    CHECK(!copy(0x1000, LARGE + 0x5000, LARGE + 0x8000, ALL) && same(1, LARGE + 0x5000, 0, 0x400000e6, 3, 0, IpCopyAbsent, 0, 21));
    CHECK(!copy(0x1000, LARGE, LOWER, ALL) && same(1, LARGE, 0, 0x400000e6, 512, 0, IpCopyAbsent, 0, 21));
    memory[3][I2 + 2] = 0x406000e7; /* from the middle of it into the next one, which is there */
    CHECK(!copy(0x1000, LARGE + 0x1fe000, LARGE + 0x201000, ALL) && store.told.records == 2);
    CHECK(same(1, LARGE + 0x1fe000, 0, 0x400000e6, 2, 0, IpCopyAbsent, 0, 21) && same(2, LARGE + 0x200000, 0x40600000, 0x406000e7, 1, 1, IpCopyKept, 7, 21));
    return 0;
}
/** Two neighbours with no table in common but the first. */
static int check_border(void)
{
    const uint64_t border = UINT64_C(6) << 39;
    fresh();
    memory[1][5] = 0x2007;
    memory[2][511] = 0x3007;
    memory[3][511] = 0x4007;
    memory[4][511] = 0x8007;
    memory[1][6] = 0x5007;
    memory[5][0] = 0x6007;
    memory[6][0] = 0x7007;
    memory[7][0] = 0x9007;
    CHECK(!copy(0x1000, border - 0x1000, border + 0x1000, ALL) && store.told.records == 2);
    CHECK(same(1, border - 0x1000, 0x8000, 0x8007, 1, 1, IpCopyKept, 7, 12) && same(2, border, 0x9000, 0x9007, 1, 2, IpCopyKept, 7, 12));
    return 0;
}
/** A table that cannot be read. */
static int check_shut(void)
{
    fresh();
    memory[3][I2 + 1] = 0x400000e7;
    hole = 0x4000;
    CHECK(!copy(0x1000, LARGE - 0x200000, LARGE + 0x1000, ALL) && store.told.records == 2 && store.told.refused == 512);
    CHECK(same(1, LARGE - 0x200000, 0x4000, 0x4007, 512, 0, IpCopyRefused, 7, 21));
    CHECK(same(2, LARGE, 0x40000000, 0x400000e7, 1, 1, IpCopyKept, 7, 21));
    hole = 0x1000;
    CHECK(!copy(0x1000, 0, LOWER, ALL) && store.told.records == 1 && !store.told.kept);
    CHECK(same(1, 0, 0x1000, 0, LOWER >> 12, 0, IpCopyRefused, 7, 48));
    return 0;
}
static int check_range(void)
{
    const uint64_t upper = 0xffff800000000000;
    fresh();
    memory[1][256] = 0x5007;
    memory[5][0] = 0x6007;
    memory[6][0] = 0x7007;
    memory[7][0] = 0x9003;
    memory[7][511] = 0xa003;
    CHECK(!copy(0x1000, 0, LOWER, ALL) && store.told.kept == 1); /* nothing of the kernel's */
    CHECK(!copy(0x1000, upper, upper + 0x1000, ALL) && same(1, upper, 0x9000, 0x9003, 1, 1, IpCopyKept, IpCopyW | IpCopyX, 12));
    CHECK(!copy(0x1000, upper, 0, ALL) && store.told.end == IpCopyDone && store.told.kept == 2);
    const uint64_t number = store.told.number;
    CHECK(is(copy(0x1000, 0, LOWER + 0x1000, ALL), "COPY RANGE") && is(copy(0x1000, LOWER, upper, ALL), "COPY RANGE"));
    CHECK(is(copy(0x1000, 0, 0, ALL), "COPY RANGE") && is(copy(0x1000, 0x2000, 0x1000, ALL), "COPY RANGE"));
    CHECK(is(copy(0x1000, 1, 0x1000, ALL), "COPY RANGE") && is(copy(0x1000, 0, 0x1001, ALL), "COPY RANGE"));
    CHECK(is(copy(0x1010, 0, LOWER, ALL), "COPY ROOT")); /* PCD */
    put(0x558, 0x10001);
    CHECK(is(copy(0x1000, 0, LOWER, ALL), "COPY NOT PAGED") && store.told.number == number);
    put(0x558, 0x80010001);
    CHECK(ip_copy_half(vmcb) == LOWER);
    put(0x548, 0x1020); /* LA57 */
    CHECK(ip_copy_half(vmcb) == UINT64_C(1) << 56);
    put(0x4d0, 0);
    CHECK(ip_copy_half(vmcb) == UINT64_C(1) << 31 && is(copy(0x1000, 0, 0x100001000, ALL), "COPY RANGE"));
    return 0;
}
/** One hold after the other, each a bit further, has what a single one has. */
static int check_parts(void)
{
    uint64_t from = 0, kept = 0, absent = 0, parts = 0;
    fresh();
    memory[3][I2 + 1] = 0x400000e7;
    memory[3][I2 + 2] = 0x400000e6;
    CHECK(!copy(0x1000, 0, LOWER, ALL) && store.told.kept == 513 && store.told.absent == 512);
    do {
        CHECK(!copy(0x1000, from, LOWER, 7) && (!parts || !store.told.moved));
        CHECK(store.told.end == (store.told.next ? IpCopyTime : IpCopyDone) && (!store.told.next || store.told.next > from));
        kept += store.told.kept;
        absent += store.told.absent;
        from = store.told.next;
    } while (from && ++parts < 1000);
    CHECK(!from && parts > 70 && kept == 513 && absent == 512);
    return 0;
}
/** The top table tells another process. */
static int check_moved(void)
{
    fresh();
    CHECK(!copy(0x1000, 0, LOWER, ALL) && store.told.moved == ALL);
    memory[1][I4] |= 0x20;   /* accessed */
    memory[1][3] = 0x5007;   /* a new one */
    memory[1][300] = 0x6003; /* the kernel's */
    CHECK(!copy(0x1000, 0, LOWER, ALL) && !store.told.moved);
    memory[1][300] = 0x7003;
    memory[1][3] = 0x6007;
    CHECK(!copy(0x1000, 0, LOWER, ALL) && store.told.moved == 1);
    memory[1][3] = 0;
    CHECK(!copy(0x1000, 0, LOWER, ALL) && store.told.moved == 1);
    memory[1][300] = 0;
    CHECK(!copy(0x1000, 0xffff800000000000, 0, ALL) && store.told.moved == 1);
    memcpy(memory[5], memory[1], 0x1000);
    CHECK(!copy(0x5000, 0, LOWER, ALL) && store.told.moved == ALL);
    ip_copy_begin(&store, vmcb, 0, 0x1000, 0x2000); /* frames */
    CHECK(store.told.moved == ALL && !copy(0x5000, 0, LOWER, ALL) && store.told.moved == ALL);
    return 0;
}
static int check_others(void)
{
    /* PAE: four entries in the first table, which does not begin with a page and has no rights. */
    fresh();
    memset(memory, 0, sizeof memory);
    put(0x4d0, 1 << 11);
    memory[1][4 + 2] = 0x2001;
    memory[2][0x1ff] = 0x3007;
    memory[3][1] = 0x45678007;
    CHECK(!copy(0x1020, 0x80000000, 0x100000000, ALL) && store.told.records == 1);
    CHECK(same(1, 0xbfe01000, 0x45678000, 0x45678007, 1, 1, IpCopyKept, 7, 12));
    memory[1][4 + 2] = 0x5001;
    memory[1][4 + 4] = 0x7001; /* behind the four */
    CHECK(!copy(0x1020, 0x80000000, 0x100000000, ALL) && store.told.moved == 1);
    /* Two levels of 32-bit entries. */
    fresh();
    memset(memory, 0, sizeof memory);
    put(0x4d0, 0);
    put(0x548, 0x10); /* PSE */
    half(1)[0x301] = 0x2007;
    half(1)[0x302] = 0x00c00087;
    half(2)[5] = 0x56789003;
    half(2)[6] = 0x7a7a7a7a;
    CHECK(!copy(0x1000, 0xc0000000, 0xc0802000, ALL) && store.told.records == 4);
    CHECK(same(1, 0xc0405000, 0x56789000, 0x56789003, 1, 1, IpCopyKept, IpCopyW | IpCopyX, 12));
    CHECK(same(2, 0xc0406000, 0, 0x7a7a7a7a, 1, 0, IpCopyAbsent, 0, 12));
    CHECK(same(3, 0xc0800000, 0xc00000, 0xc00087, 1, 2, IpCopyKept, 7, 22) && same(4, 0xc0801000, 0xc01000, 0xc00087, 1, 3, IpCopyKept, 7, 22));
    half(1)[0x301] = 0x3007;
    CHECK(!copy(0x1000, 0xc0000000, 0xc0802000, ALL) && store.told.moved == 1);
    return 0;
}
/** Which neighbours without a copy share a record. */
static int check_neighbours(void)
{
    IpCopyRecord r = {.linear = 0x1000, .frame = 0x9000, .entry = 0x9007, .pages = 1, .what = IpCopyRefused, .rights = 7, .shift = 12};
    fresh();
    ip_copy_begin(&store, vmcb, 0x1000, 0, LOWER);
    CHECK(ip_copy_note(&store, &r) && store.told.records == 1);
    r.linear += 0x1000;
    r.frame += 0x1000; /* as in a large page, or in a run of frames */
    CHECK(ip_copy_note(&store, &r) && store.told.records == 1 && ip_copy_record(&store, 1)->pages == 2 && store.told.refused == 2);
    r.linear += 0x1000; /* the same frame once more */
    CHECK(ip_copy_note(&store, &r) && store.told.records == 2);
    r.linear += 0x2000; /* not the next address */
    r.frame += 0x1000;
    CHECK(ip_copy_note(&store, &r) && store.told.records == 3);
    r.linear += 0x1000;
    r.frame += 0x1000;
    r.rights = 5;
    CHECK(ip_copy_note(&store, &r) && store.told.records == 4);
    r.linear += 0x1000;
    r.frame += 0x1000;
    r.shift = 21;
    CHECK(ip_copy_note(&store, &r) && store.told.records == 5 && store.told.refused == 6);
    return 0;
}
static int check_full(void)
{
    IpCopyRecord r = {.what = IpCopyAbsent, .pages = 1, .shift = 12};
    uint64_t value;
    fresh();
    ip_copy_begin(&store, vmcb, 0x1000, 0, LOWER);
    for (uint64_t n = 0; n < IpCopyRecords; ++n) {
        r.linear = 0x1000 * n;
        r.entry = 2 * n + 2;
        CHECK(ip_copy_note(&store, &r));
    }
    const uint64_t absent = store.told.absent;
    r.linear += 0x1000;
    CHECK(ip_copy_note(&store, &r) && store.told.absent == absent + 1); /* the same entry again: no new record */
    r.linear += 0x1000;
    r.entry += 2;
    CHECK(!ip_copy_note(&store, &r) && store.told.absent == absent + 1 && store.told.records == IpCopyRecords);
    r.what = IpCopyKept;
    CHECK(!ip_copy_note(&store, &r) && !store.told.kept);
    store.told.kept = IpCopyPages - 1;
    CHECK(ip_copy_room(&store) == store.page[IpCopyPages - 1]);
    store.told.kept = IpCopyPages;
    CHECK(!ip_copy_room(&store));
    /* The store is full in the middle of a large page, and the next part begins with the page that had no room. */
    fresh();
    memory[1][I4] = memory[2][I3] = memory[3][I2] = 0;
    for (unsigned i = 0; i < 9; ++i) memory[3][i] = (0x40000000 + 0x200000ull * i) | 0xe7;
    memory[1][0] = 0x2007;
    memory[2][0] = 0x3007;
    CHECK(!copy(0x1000, 0x1000, LOWER, ALL) && store.told.end == IpCopyFull && store.told.kept == IpCopyPages);
    CHECK(store.told.next == 0x1000 + 0x1000ull * IpCopyPages);
    CHECK(!copy(0x1000, store.told.next, LOWER, ALL) && store.told.end == IpCopyDone && store.told.kept == 9 * 512 - 1 - IpCopyPages);
    CHECK(ip_copy_record(&store, 1)->linear == 0x1001000);
    /* word by word */
    CHECK(ip_copy_word(&store, IpCopyTellTold, 0, 7, &value) && value == store.told.kept && !ip_copy_word(&store, IpCopyTellTold, 0, 20, &value));
    CHECK(ip_copy_word(&store, IpCopyTellRecord, 1, 0, &value) && value == 0x1001000 && !ip_copy_word(&store, IpCopyTellRecord, 1, 5, &value));
    CHECK(ip_copy_word(&store, IpCopyTellPage, 1, 0, &value) && value == 0x41001000 && !ip_copy_word(&store, IpCopyTellPage, 1, 512, &value));
    CHECK(!ip_copy_word(&store, IpCopyTellRecord, 0, 0, &value) && !ip_copy_word(&store, IpCopyTellPage, 9999, 0, &value) &&
          !ip_copy_word(&store, (IpCopyTell)3, 1, 0, &value));
    return 0;
}

int main(void)
{
    if (check_long() || check_large() || check_border() || check_shut() || check_range() || check_parts() || check_moved() || check_others() || check_neighbours() || check_full()) return 1;
    puts("ip_copy_test: ok");
    return 0;
}
