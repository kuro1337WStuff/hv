/* Host test of firmware/ip_track.h and ip_track_map.h: the states of a page, its openings, the store, and
 * the rights in both roots over a map of ip_map.h. Offsets and bits are written here from AMD APM
 * vol. 2 (24593 Rev. 3.46), physical pp. 613, 616-620 and 1014, not taken from the headers.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_track_test.c */
#include <malloc.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_track_map.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
#define OK(x) do { if (x) return 1; } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

enum { Hz = 1000000 }; /* ticks: 1 ms is 1000 */
#define PAGE UINT64_C(0x5000)
static IpTrack t;
static IpTrackCpu cpu[4];
static IpTrackFrame *place;
static IpTrackWhy why;
static IpTrackOver over;

static void start(IpTrackKeep keep)
{
    if (t.on) ip_track_finish(&t, IpTrackOverOrder);
    ip_track_begin(&t, keep, Hz, 0);
}
static IpTrackStep fault(unsigned c, uint64_t frame, IpTrackKind kind, uint64_t rip, uint64_t now)
{
    const IpTrackFault f = {.frame = frame, .rip = rip, .process = 0x1000, .kind = kind, .cpl = 3};
    return ip_track_fault(&t, &cpu[c], &f, now, &place, &why, &over);
}

/* ---- states ---- */
static int check_states(void)
{
    start(IpTrackKeepFirst);
    CHECK(t.number == 1 && t.on && t.over == IpTrackOn);
    /* what each state allows */
    static const uint8_t may[5][2] = {{0, 1}, {0, 1}, {1, 0}, {1, 1}, {1, 1}};
    for (unsigned s = 0; s < 5; ++s) for (unsigned k = 0; k < 2; ++k) CHECK(ip_track_may(s, k) == may[s][k]);

    /* A write to a page that nobody has run is no business of ours. */
    CHECK(fault(0, PAGE, IpTrackWrite, 0x10, 0) == IpTrackStale && !place && t.seen.stale == 1 && !t.seen.frames);
    CHECK(fault(0, PAGE, IpTrackFetch, 0x20, 1) == IpTrackRuns && why == IpTrackFirst && place->state == IpTrackRun);
    CHECK(t.seen.frames == 1 && t.seen.first == 1 && !t.seen.again && !t.seen.kernel);
    CHECK(fault(1, PAGE, IpTrackFetch, 0x20, 2) == IpTrackStale && t.seen.stale == 2);
    CHECK(fault(0, PAGE, IpTrackWrite, 0x30, 3) == IpTrackMoves && place->state == IpTrackWritten && t.seen.written == 1);
    CHECK(fault(1, PAGE, IpTrackWrite, 0x30, 4) == IpTrackStale);
    CHECK(fault(0, PAGE, IpTrackFetch, 0x40, 5) == IpTrackRuns && why == IpTrackAgain && t.seen.again == 1);
    CHECK(!t.seen.walked && !t.seen.outside);

    IpTrackFault f = {.frame = PAGE, .rip = 0x50, .process = 0x2000, .kind = IpTrackWrite, .walk = 1, .outside = 1};
    CHECK(ip_track_fault(&t, &cpu[0], &f, 6, &place, &why, &over) == IpTrackMoves);
    CHECK(t.seen.walked == 1 && t.seen.outside == 1 && t.seen.written == 2);
    /* below CPL 3: counted apart */
    f = (IpTrackFault){.frame = PAGE + 0x1000, .rip = 0x60, .kind = IpTrackFetch, .cpl = 0};
    CHECK(ip_track_fault(&t, &cpu[0], &f, 7, &place, &why, &over) == IpTrackRuns);
    CHECK(t.seen.kernel == 1 && t.seen.first == 1);
    /* what cannot be copied runs, and is written, without another exit */
    f = (IpTrackFault){.frame = PAGE + 0x2000, .rip = 0x70, .kind = IpTrackFetch, .cpl = 3, .blind = 1};
    CHECK(ip_track_fault(&t, &cpu[0], &f, 8, &place, &why, &over) == IpTrackMoves);
    CHECK(place->state == IpTrackBlind && t.seen.blind == 1 && t.seen.first == 1);
    CHECK(fault(0, PAGE + 0x2000, IpTrackWrite, 0x80, 9) == IpTrackStale);
    /* also one whose memory type has changed since it ran, and with a pair of faults: it is not opened */
    CHECK(fault(0, PAGE + 0x3000, IpTrackFetch, 0x90, 10) == IpTrackRuns);
    CHECK(fault(0, PAGE + 0x3000, IpTrackWrite, 0xa0, 11) == IpTrackMoves);
    f = (IpTrackFault){.frame = PAGE + 0x3000, .rip = 0xa0, .process = 0x1000, .kind = IpTrackFetch, .cpl = 3, .blind = 1};
    CHECK(ip_track_fault(&t, &cpu[0], &f, 12, &place, &why, &over) == IpTrackMoves && place->state == IpTrackBlind);
    return 0;
}

/* EXITINFO1 of a nested page fault (p. 1038) */
static int reads(uint64_t info1, IpTrackKind kind, int walk)
{
    IpTrackFault f = {0};
    return ip_track_read(info1, &f) && f.kind == kind && f.walk == walk;
}
static int check_info(void)
{
    IpTrackFault f = {0};
    CHECK(reads(0x100000015, IpTrackFetch, 0)); /* as the bench gives it: P, US, ID, final address */
    CHECK(reads(0x100000007, IpTrackWrite, 0));
    CHECK(reads(0x200000007, IpTrackWrite, 1));
    CHECK(reads(0x200000017, IpTrackWrite, 1)); /* a walk for a code read is a data write */
    CHECK(!ip_track_read(0x100000014, &f));     /* not present */
    CHECK(!ip_track_read(0x100000005, &f));     /* a read, which every state allows */
    CHECK(!ip_track_read(0x10000001d, &f));     /* a reserved bit */
    return 0;
}

/* ---- a pair of faults, and cycles ---- */
static int pair(unsigned second_cpu, uint64_t second_rip, uint64_t second_process, int between)
{
    start(IpTrackKeepFirst);
    (void)fault(0, PAGE, IpTrackFetch, 0x100, 1);
    if (between) (void)fault(0, 0x9000, IpTrackFetch, 0x100, 2);
    const IpTrackFault f = {.frame = PAGE, .rip = second_rip, .process = second_process, .kind = IpTrackWrite, .cpl = 3};
    return ip_track_fault(&t, &cpu[second_cpu], &f, 3, &place, &why, &over) == IpTrackOpens;
}
static int check_pairs(void)
{
    CHECK(pair(0, 0x100, 0x1000, 0) && why == IpTrackOpened && place->state == IpTrackOpen);
    CHECK(!pair(1, 0x100, 0x1000, 0));
    CHECK(!pair(0, 0x101, 0x1000, 0));
    CHECK(!pair(0, 0x100, 0x2000, 0));
    CHECK(!pair(0, 0x100, 0x1000, 1));
    /* the fault of the tracking before is none */
    start(IpTrackKeepFirst);
    CHECK(fault(0, PAGE, IpTrackFetch, 0x100, 1) == IpTrackRuns);
    start(IpTrackKeepFirst);
    ip_track_find(&t, PAGE, 1)->state = IpTrackRun;
    CHECK(fault(0, PAGE, IpTrackWrite, 0x100, 2) == IpTrackMoves);

    /* Two threads: one writes, one runs. The ninth run opens the page. */
    start(IpTrackKeepFirst);
    for (unsigned i = 0; i < 8; ++i) {
        CHECK(fault(0, PAGE, IpTrackFetch, 0x200, 10 * i) == IpTrackRuns);
        CHECK(fault(1, PAGE, IpTrackWrite, 0x300, 10 * i + 5) == IpTrackMoves);
    }
    CHECK(fault(0, PAGE, IpTrackFetch, 0x200, 100) == IpTrackOpens && !place->cycles);
    /* With a quiet second in between it does not, and both get on, however often they come back to the same
     * instruction. */
    start(IpTrackKeepFirst);
    for (unsigned i = 0; i < 200; ++i) {
        CHECK(fault(0, PAGE, IpTrackFetch, 0x200, (uint64_t)i * 2 * Hz) == IpTrackRuns);
        CHECK(fault(1, PAGE, IpTrackWrite, 0x300, (uint64_t)i * 2 * Hz + 5) == IpTrackMoves);
    }

    /* Nor does the tracking end by a writer that does get on: 8 layers in each of 200 pages, one instruction. */
    unsigned n = 0;
    start(IpTrackKeepFirst);
    for (unsigned i = 0; i < 1600; ++i) {
        CHECK(fault(1, PAGE + 0x1000ull * (i / 8), IpTrackFetch, 0x200, ++n) == IpTrackRuns);
        CHECK(fault(0, PAGE + 0x1000ull * (i / 8), IpTrackWrite, 0x300, ++n) == IpTrackMoves);
    }

    /* No way forward: the same instruction faults again and again, and nothing is closed. At one page: */
    start(IpTrackKeepFirst);
    n = 0;
    while (n < 1000 && fault(0, PAGE, IpTrackFetch, 0x400, n) != IpTrackEnds) ++n;
    CHECK(n == 64 && over == IpTrackOverFlips);
    /* at two in turn, whose rights it needs in turn; */
    start(IpTrackKeepFirst);
    for (n = 0; n < 1000; ++n)
        if (fault(0, PAGE + 0x1000 * (n % 2), n % 2 ? IpTrackWrite : IpTrackFetch, 0x400, n) == IpTrackEnds) break;
    CHECK(n == 64 && over == IpTrackOverFlips);
    /* and a fault at a third one between does not hide it. */
    start(IpTrackKeepFirst);
    for (n = 0; n < 1000; ++n)
        if (fault(0, PAGE + 0x1000 * (n % 3 == 2), IpTrackFetch, 0x400, n) == IpTrackEnds) break;
    CHECK(n > 64 && n < 200 && over == IpTrackOverFlips);
    /* With a quiet second between them they are rounds of their own, and none of them ends it. */
    start(IpTrackKeepFirst);
    for (n = 0; n < 200; ++n) CHECK(fault(0, PAGE, IpTrackFetch, 0x400, (uint64_t)n * 2 * Hz) != IpTrackEnds);
    /* a loop whose page is closed each time may go on for ever, */
    start(IpTrackKeepFirst);
    for (n = 0; n < 1000; ++n) {
        ++t.closes;
        CHECK(fault(0, PAGE, IpTrackFetch, 0x400, n) != IpTrackEnds);
    }
    /* and so may one that copies over many pages that have run */
    start(IpTrackKeepFirst);
    for (n = 0; n < 1000; ++n) CHECK(fault(1, PAGE + 0x1000 * n, IpTrackFetch, n, n) == IpTrackRuns);
    for (n = 0; n < 1000; ++n) CHECK(fault(0, PAGE + 0x1000 * n, IpTrackWrite, 0x400, 1000 + n) == IpTrackMoves);
    return 0;
}

static int check_frames(void)
{
    start(IpTrackKeepFirst);
    for (unsigned i = 1; i <= IpTrackFrames; ++i) CHECK(fault(0, 0x1000ull * i, IpTrackFetch, i, i) == IpTrackRuns);
    CHECK(fault(0, 0x1000ull * (IpTrackFrames + 1), IpTrackFetch, 1, 1) == IpTrackEnds && over == IpTrackOverFrames);
    /* each has its own place, and one more is not found */
    for (unsigned i = 1; i <= IpTrackFrames; ++i) CHECK(ip_track_find(&t, 0x1000ull * i, 0)->frame == 0x1000ull * i);
    CHECK(!ip_track_find(&t, 0x1000ull * (IpTrackFrames + 1), 0) && t.seen.frames == IpTrackFrames);
    /* frames that are far apart, as those of large memory */
    start(IpTrackKeepFirst);
    for (unsigned i = 1; i <= IpTrackFrames; ++i) CHECK(ip_track_find(&t, (uint64_t)i << 30, 1));
    for (unsigned i = 1; i <= IpTrackFrames; ++i) CHECK(ip_track_find(&t, (uint64_t)i << 30, 0)->frame == (uint64_t)i << 30);
    return 0;
}

/* ---- openings ---- */
static IpTrackOpening *open_at(unsigned c, uint64_t frame, uint64_t now)
{
    /* Behind a closing the page has to fault again to run. If the write of this instruction was the last
     * fault, the fetch is the other half of the pair; if a fetch was, the write that follows is. */
    const int half = cpu[c].number == t.number && cpu[c].frame == frame && cpu[c].kind == IpTrackWrite;
    const IpTrackStep fetch = fault(c, frame, IpTrackFetch, 0x100, now);
    if (fetch != (half ? IpTrackOpens : IpTrackRuns)) return 0;
    if (!half && fault(c, frame, IpTrackWrite, 0x100, now) != IpTrackOpens) return 0;
    ip_track_open(&t, place, c, 3, 0x100, 7, now);
    for (unsigned i = 0; i < IpTrackOpenings; ++i) if (t.opening[i].frame == frame) return &t.opening[i];
    return 0;
}
static int check_openings(void)
{
    ip_track_finish(&t, IpTrackOverOrder);
    CHECK(!ip_track_listens(&t, 0, 0) && !ip_track_listens(&t, 0, 1));
    start(IpTrackKeepFirst);
    /* in W always, for a device can write to what runs there */
    CHECK(!ip_track_listens(&t, 0, 0) && ip_track_listens(&t, 0, 1));
    static const uint64_t length[] = {1000, 10000, 100000, 100000};
    uint64_t now = 0;
    for (unsigned i = 0; i < 4; ++i) {
        IpTrackOpening *o = open_at(0, PAGE, now);
        CHECK(o && o->due == now + length[i] && o->last == o->due + Hz && t.opens == 1);
        /* the opener, and whoever can run the page: the opener may sleep */
        CHECK(ip_track_listens(&t, 0, 0) && !ip_track_listens(&t, 1, 0) && ip_track_listens(&t, 1, 1));
        /* not before it is due, and not at the instruction that needs it */
        CHECK(!ip_track_due(o, 0, 0x200, 7, o->due - 1));
        CHECK(ip_track_due(o, 0, 0x200, 7, o->due) && ip_track_due(o, 0, 0x100, 6, o->due));
        CHECK(!ip_track_due(o, 0, 0x100, 7, o->due) && !ip_track_due(o, 0, 0x100, 7, o->last - 1));
        CHECK(ip_track_due(o, 0, 0x100, 7, o->last));
        /* another processor only behind the last moment */
        CHECK(!ip_track_due(o, 1, 0x200, 7, o->last - 1) && ip_track_due(o, 1, 0x100, 7, o->last));
        now = o->due + 5;
        const uint32_t closes = t.closes;
        IpTrackFrame *p = ip_track_close(&t, o, now);
        CHECK(p->state == IpTrackWritten && (p->flags & IpTrackShut) && !o->frame && !t.opens);
        CHECK(!ip_track_due(o, 0, 0x200, 7, now + 100 * Hz) && !ip_track_listens(&t, 0, 0) && !ip_track_listens(&t, 1, 0));
        CHECK(p->opens == i + 1 && p->longest == length[i] + 5 && t.seen.longest == length[i] + 5);
        CHECK(t.seen.opened == i + 1 && t.seen.closed == i + 1 && t.closes == closes + 1);
        now += 10;
    }
    /* quiet for a second: short again */
    IpTrackOpening *o = open_at(0, PAGE, now + 2 * Hz);
    CHECK(o && o->due == now + 2 * Hz + 1000);

    /* Code below CPL 3 can keep interrupts away from its processor: all others look after its page. */
    for (o->cpl = 0; o->cpl < 3; ++o->cpl)
        CHECK(ip_track_listens(&t, 0, 0) && ip_track_listens(&t, 1, 0) && ip_track_listens(&t, 2, 1));

    /* Two more processors, each with a TSC behind the last one's: no opening of centuries, and no quiet second. */
    start(IpTrackKeepFirst);
    o = open_at(0, PAGE, 1000);
    CHECK(o);
    const IpTrackFrame *const early = ip_track_close(&t, o, 900);
    CHECK(!early->longest && !t.seen.longest && early->busy == 900);
    o = open_at(1, PAGE, 800);
    CHECK(o && o->due == 800 + 10000);

    /* a third one of the same processor: its oldest goes first */
    start(IpTrackKeepFirst);
    CHECK(!ip_track_crowded(&t, 0));
    IpTrackOpening *first = open_at(0, PAGE, 10);
    CHECK(first && !ip_track_crowded(&t, 0));
    CHECK(open_at(0, PAGE + 0x1000, 20) && ip_track_crowded(&t, 0) == first && !ip_track_crowded(&t, 1));
    /* all places taken: the oldest of all */
    start(IpTrackKeepFirst);
    memset(cpu, 0, sizeof cpu);
    for (unsigned i = 0; i < IpTrackOpenings; ++i) {
        CHECK(!ip_track_crowded(&t, 99));
        ip_track_open(&t, ip_track_find(&t, 0x1000ull * (i + 1), 1), 100 + i, 3, 0, 0, i == 5 ? 1 : 50 + i);
    }
    CHECK(ip_track_crowded(&t, 99) && ip_track_crowded(&t, 99)->frame == 0x6000);
    ip_track_finish(&t, IpTrackOverWatch);
    CHECK(!t.on && t.over == IpTrackOverWatch && !t.opens && !t.opening[5].frame && !ip_track_listens(&t, 100, 1));
    return 0;
}

/* ---- the store ---- */
static void hash_of(uint8_t hash[32], unsigned content)
{
    memset(hash, 0, 32);
    memcpy(hash, &content, sizeof content);
    hash[31] = 0x5a;
}
static const IpTrackRecord *look(uint64_t frame, IpTrackWhy reason, unsigned content)
{
    IpTrackRecord r = {.frame = frame, .linear = frame + 0x400000, .why = (uint8_t)reason, .cpl = 3};
    memset(t.stage, 0, sizeof t.stage);
    memcpy(t.stage, &content, sizeof content);
    hash_of(r.hash, content);
    return ip_track_keep(&t, ip_track_find(&t, frame, 1), &r);
}
/** @return the IpTrackStored of the record; -1: there is none. */
static int stored(uint64_t frame, IpTrackWhy reason, unsigned content)
{
    const IpTrackRecord *r = look(frame, reason, content);
    return r ? (int)r->stored : -1;
}
static int has(uint64_t number, unsigned content)
{
    const uint8_t *page = ip_track_copy(&t, number);
    unsigned got;
    if (!page) return 0;
    memcpy(&got, page, sizeof got);
    return got == content;
}
static int check_store(void)
{
    /* two contents are the same by all bytes of the hash */
    for (unsigned i = 0; i < 32; ++i) {
        uint8_t one[32] = {0}, other[32] = {0};
        CHECK(ip_track_same(one, other));
        other[i] = 0x80;
        CHECK(!ip_track_same(one, other));
    }
    start(IpTrackKeepFirst);
    const IpTrackRecord *r = look(PAGE, IpTrackFirst, 11);
    CHECK(r && r->number == 1 && r->copy == 1 && r->stored == IpTrackKept && r->linear == PAGE + 0x400000);
    r = look(PAGE, IpTrackAgain, 12);
    CHECK(r && r->number == 2 && r->copy == 2 && r->stored == IpTrackKept);
    /* a layer like an earlier one: a record, and no second copy */
    r = look(PAGE, IpTrackAgain, 11);
    CHECK(r && r->number == 3 && r->copy == 1 && r->stored == IpTrackKnown && t.seen.copies == 2);
    r = look(PAGE + 0x1000, IpTrackFirst, 12);
    CHECK(r && r->number == 4 && r->copy == 2 && r->stored == IpTrackKnown);
    /* written with the same content and run again: that is an event */
    r = look(PAGE, IpTrackAgain, 11);
    CHECK(r && r->number == 5 && t.seen.same == 0);
    CHECK(has(1, 11) && has(2, 12) && !ip_track_copy(&t, 3) && !ip_track_copy(&t, 0));
    CHECK(ip_track_next(&t, 0)->number == 1 && ip_track_next(&t, 5)->number == 5 && !ip_track_next(&t, 6));

    /* around an opening only what is new */
    IpTrackFrame *p = ip_track_find(&t, PAGE, 0);
    CHECK(!look(PAGE, IpTrackOpened, 11) && t.seen.same == 1);
    CHECK(!look(PAGE, IpTrackClosed, 11) && t.seen.same == 2 && !p->changed);
    r = look(PAGE, IpTrackClosed, 13);
    CHECK(r && r->why == IpTrackClosed && r->copy == 3 && p->changed == 1 && t.seen.changed == 1);
    p->flags |= IpTrackShut;
    CHECK(!look(PAGE, IpTrackAgain, 13) && t.seen.same == 3 && !(p->flags & IpTrackShut));
    CHECK(look(PAGE, IpTrackAgain, 13));
    /* Behind a closing the kernel ran it, for which nobody looks at it. Then it was written: a record */
    p->flags |= IpTrackShut;
    p->state = IpTrackRun;
    CHECK(fault(1, PAGE, IpTrackWrite, 0x500, 1) == IpTrackMoves && look(PAGE, IpTrackAgain, 13));

    /* However often a page was opened, each new content has its record, once: at the end of an opening, */
    for (p->opens = 100; p->opens < 140; ++p->opens) {
        r = look(PAGE, IpTrackClosed, 1000 + p->opens);
        CHECK(r && r->stored == IpTrackKept && r->opens == p->opens && has(r->copy, 1000 + p->opens));
        p->flags |= IpTrackShut;
        CHECK(!look(PAGE, IpTrackAgain, 1000 + p->opens) && !look(PAGE, IpTrackOpened, 1000 + p->opens));
    }
    /* or written behind that, and run or opened anew */
    r = look(PAGE, IpTrackAgain, 3000);
    CHECK(r && r->stored == IpTrackKept && has(r->copy, 3000));
    r = look(PAGE, IpTrackOpened, 3001);
    CHECK(r && r->stored == IpTrackKept && has(r->copy, 3001) && !p->lost && !t.seen.skipped);

    /* full, and the first ones stay */
    start(IpTrackKeepFirst);
    for (unsigned i = 1; i <= IpTrackCopies; ++i) CHECK(stored(0x1000ull * i, IpTrackFirst, i) == IpTrackKept);
    CHECK(!t.seen.full);
    r = look(0x1000ull * 600, IpTrackFirst, 600);
    CHECK(r && r->stored == IpTrackFull && !r->copy && r->number == 513 && t.seen.full == 1 && t.seen.full_first == 513);
    CHECK(look(0x1000ull * 601, IpTrackFirst, 601) && t.seen.full == 2 && t.seen.full_first == 513);
    CHECK(stored(0x1000ull * 602, IpTrackFirst, 5) == IpTrackKnown && has(1, 1) && has(512, 512));
    for (unsigned i = 516; i <= IpTrackRecords; ++i) CHECK(look(0x1000ull, IpTrackAgain, 1 + i % 2));
    CHECK(!look(0x1000, IpTrackAgain, 1) && t.seen.records == IpTrackRecords + 1 && ip_track_find(&t, 0x1000, 0)->lost == 1);
    CHECK(ip_track_next(&t, 1)->number == 1 && ip_track_next(&t, IpTrackRecords) && !ip_track_next(&t, IpTrackRecords + 1));

    /* Records run out before copies: a new content still gets both, and the record is found. */
    start(IpTrackKeepFirst);
    for (unsigned i = 0; i < IpTrackRecords + 5; ++i) (void)look(PAGE, IpTrackAgain, 1 + i % 2);
    CHECK(ip_track_find(&t, PAGE, 0)->lost == 5 && t.seen.copies == 2);
    r = look(PAGE + 0x1000, IpTrackFirst, 777);
    CHECK(r && r->number == IpTrackRecords + 6 && r->copy == 3 && r->stored == IpTrackKept && has(3, 777));
    CHECK(ip_track_next(&t, IpTrackRecords + 1) == r && !ip_track_next(&t, IpTrackRecords + 7));
    CHECK(!ip_track_find(&t, PAGE + 0x1000, 0)->lost && !t.seen.full);

    /* full, and the last ones stay */
    start(IpTrackKeepLast);
    CHECK(!ip_track_copy(&t, 1) && !ip_track_next(&t, 1)); /* nothing of the tracking before */
    for (unsigned i = 1; i <= IpTrackCopies + 3; ++i) CHECK(stored(0x1000ull * i, IpTrackFirst, i) == IpTrackKept);
    CHECK(!ip_track_copy(&t, 3) && has(4, 4) && has(515, 515) && t.seen.copies == 515 && !t.seen.full);
    /* one that has lost its place comes back as a new one */
    r = look(0x1000, IpTrackAgain, 1);
    CHECK(r->stored == IpTrackKept && r->copy == 516 && has(516, 1));
    while (t.seen.records < IpTrackRecords + 10) CHECK(look(0x1000, IpTrackAgain, 1));
    /* The records 1 to 10 have lost their places. Those of the copies 5 to 10 are still with them. */
    for (unsigned i = 1; i <= 12; ++i) {
        r = ip_track_next(&t, i);
        CHECK(r && r->number == (i < 5 ? 5u : i) && ip_track_find(&t, 0x1000ull * i, 0)->lost == (i < 5 ? 1u : 0u));
    }
    CHECK(ip_track_next(&t, 1034) && !ip_track_next(&t, 1035));
    return 0;
}

/* ---- what a device writes ---- */
/** A page that has run at `now`, with this content in the store. */
static IpTrackFrame *ran(uint64_t frame, unsigned content, uint64_t now)
{
    if (fault(0, frame, IpTrackFetch, 0x100, now) != IpTrackRuns) return 0;
    IpTrackFrame *p = place;
    return look(frame, why, content) ? p : 0;
}
/** Does the PC get the name of this page? */
static int named(const IpTrackFrame *p)
{
    const IpTrackFrame *q;
    for (uint64_t at = 0; (q = ip_track_missed(&t, &at)) != 0; ++at) if (q == p) return 1;
    return 0;
}
static int check_devices(void)
{
    IpTrackRecord low = {.linear = 0x5010, .hash = {1}}; /* a run at CPL 0 */
    uint64_t frames = 100, at = 0;
    start(IpTrackKeepFirst);
    CHECK(!t.seen.frames && (frames = t.seen.frames) == 0 && !ip_track_turn(&t, 0, &frames));
    /* Three pages with a copy and one without come in turn, each kind for itself. */
    IpTrackFrame *p[4];
    for (unsigned i = 0; i < 3; ++i) CHECK((p[i] = ran(PAGE + 0x1000ull * i, 10 + i, 100 + i)) != 0 && p[i]->checked == 100 + i);
    const IpTrackFault f = {.frame = PAGE + 0x3000, .rip = 0x100, .kind = IpTrackFetch, .cpl = 0};
    CHECK(ip_track_fault(&t, &cpu[0], &f, 103, &p[3], &why, &over) == IpTrackRuns);
    ip_track_below(p[3], &low);
    CHECK(ip_track_same(p[3]->hash, low.hash) && !p[3]->copy && t.seen.records == 3 && p[3]->linear == 0x5010);
    /* the same content at another address, and then at one that no walk has found: the last one that is known stays */
    low.linear = 0x6010;
    ip_track_below(p[3], &low);
    low.linear = 0;
    ip_track_below(p[3], &low);
    CHECK(p[3]->linear == 0x6010);
    for (unsigned i = 0; i < 7; ++i) {
        frames = t.seen.frames;
        CHECK(ip_track_turn(&t, 0, &frames) == p[i % 3]);
    }
    for (unsigned i = 0; i < 2; ++i) { frames = t.seen.frames; CHECK(ip_track_turn(&t, 1, &frames) == p[3] && !ip_track_turn(&t, 1, &frames)); }
    /* one that is written, open or blind is not compared: a processor may write there, or nothing is known of it */
    static const uint8_t others[] = {IpTrackWritten, IpTrackOpen, IpTrackBlind};
    for (unsigned i = 0; i < 3; ++i) {
        p[1]->state = others[i];
        frames = t.seen.frames;
        for (IpTrackFrame *q; (q = ip_track_turn(&t, 0, &frames)) != 0;) CHECK(q != p[1]);
        CHECK(!frames);
    }
    p[1]->state = IpTrackRun;

    /* the same content: known up to now, and the longest time between two looks is counted for each kind */
    ip_track_compared(&t, p[0], 0, IpTrackSame, 600);
    ip_track_compared(&t, p[3], 1, IpTrackSame, 1103);
    CHECK(p[0]->checked == 600 && p[0]->state == IpTrackRun && t.seen.gap == 500 && t.seen.gap_hashed == 1000);
    CHECK(t.seen.compared == 2 && t.seen.hashed == 1 && !t.seen.device && !ip_track_missed(&t, &at));
    /* the last look was that of a processor whose TSC is ahead */
    ip_track_compared(&t, p[2], 0, IpTrackSame, 50);
    CHECK(p[2]->checked == 50 && t.seen.gap == 500);
    /* another one: the page cannot run, has its name, and `checked` is that of the last look with the old content */
    ip_track_compared(&t, p[0], 0, IpTrackOther, 900);
    CHECK(p[0]->checked == 600 && p[0]->state == IpTrackWritten && p[0]->device == 1 && t.seen.device == 1 && t.seen.gap == 500);
    at = 0;
    CHECK(ip_track_missed(&t, &at) == p[0]);
    CHECK(stored(PAGE, IpTrackDevice, 20) == IpTrackKept && t.seen.records == 4);
    /* and if the device brings the old one back: that is a record too, and needs no second copy */
    CHECK(fault(0, PAGE, IpTrackFetch, 0x100, 1000) == IpTrackRuns && why == IpTrackAgain && stored(PAGE, why, 20) == IpTrackKnown);
    ip_track_compared(&t, p[0], 0, IpTrackOther, 1100);
    CHECK(stored(PAGE, IpTrackDevice, 10) == IpTrackKnown && t.seen.device == 2 && t.seen.copies == 4);
    CHECK(p[0]->copy == 1); /* the next look compares with the copy of this content, not with the one before */
    /* What has run below CPL 3 only has no record: a closing makes one, though the content is the same. The next does not. */
    hash_of(low.hash, 30);
    ip_track_below(p[3], &low);
    CHECK(stored(PAGE + 0x3000, IpTrackClosed, 30) == IpTrackKept && p[3]->copy == 5);
    CHECK(stored(PAGE + 0x3000, IpTrackClosed, 30) == -1 && t.seen.copies == 5);
    /* The end had no time for a page: the time that nobody looked at it counts, it stays as it is, and it has its name. */
    CHECK(!named(p[1]) && !named(p[2]));
    ip_track_leave(&t, p[1], 0, 1101);
    CHECK(t.seen.left == 1 && t.seen.gap == 1000 && p[1]->state == IpTrackRun && p[1]->checked == 101 && named(p[1]) && !named(p[2]));
    /* One that cannot be read any more is lost, and nobody says that a device wrote it. */
    ip_track_compared(&t, p[1], 0, IpTrackGone, 1201);
    CHECK(t.seen.gone == 1 && t.seen.device == 2 && !p[1]->device && p[1]->lost == 1 && p[1]->state == IpTrackWritten && t.seen.gap == 1100);

    /* All together rest for fifteen times what it took. */
    start(IpTrackKeepFirst);
    CHECK(ip_track_rested(&t, 0));
    ip_track_rest(&t, 1000, 10);
    CHECK(!ip_track_rested(&t, 1149) && ip_track_rested(&t, 1150) && t.seen.comparing == 10);
    ip_track_finish(&t, IpTrackOverOrder);
    CHECK(!ip_track_rested(&t, 5000));

    /* A device can write without end. That leaves half of the store to all others, and the page has its name. */
    start(IpTrackKeepFirst);
    (void)ip_track_find(&t, PAGE, 1);
    for (unsigned i = 1; i <= 1000; ++i) CHECK((look(PAGE, IpTrackDevice, i) != 0) == (i <= IpTrackHalf));
    CHECK(t.seen.skipped == 744 && t.seen.copies == IpTrackHalf && !t.seen.full);
    CHECK(stored(PAGE + 0x1000, IpTrackFirst, 5000) == IpTrackKept);
    return 0;
}

/* What came while a page was open has half of the store. */
static int check_half(void)
{
    start(IpTrackKeepFirst);
    IpTrackFrame *p = ip_track_find(&t, PAGE, 1);
    for (unsigned i = 1; i <= 1000; ++i) CHECK((look(PAGE, IpTrackClosed, i) != 0) == (i <= 256));
    CHECK(p->lost == 744 && t.seen.skipped == 744 && t.seen.records == 256 && t.seen.copies == 256 && !t.seen.full);
    uint64_t at = 0;
    CHECK(ip_track_missed(&t, &at) == p); /* it has its name */
    p->flags |= IpTrackShut;
    CHECK(!look(PAGE, IpTrackAgain, 1000) && p->lost == 744); /* it is counted already */
    p->flags |= IpTrackShut;
    CHECK(stored(PAGE, IpTrackAgain, 2000) == IpTrackKept); /* the closing has not shown it: written since */
    CHECK(stored(PAGE, IpTrackClosed, 7) == IpTrackKnown);  /* this one needs no room */
    /* The other half is for everybody, also for this page if the write was seen. */
    CHECK(stored(PAGE, IpTrackAgain, 2001) == IpTrackKept);
    for (unsigned i = 1; i < 255; ++i) CHECK(stored(PAGE + 0x1000ull * i, IpTrackFirst, 3000 + i) == IpTrackKept);
    CHECK(stored(0x900000, IpTrackFirst, 4000) == IpTrackFull && t.seen.full == 1 && p->lost == 744);

    /* The last ones stay: what others have pushed out makes room, and comes back when it runs again. */
    start(IpTrackKeepLast);
    p = ip_track_find(&t, PAGE, 1);
    for (unsigned i = 1; i <= 257; ++i) CHECK((look(PAGE, IpTrackClosed, i) != 0) == (i <= 256));
    for (unsigned i = 0; i < 512; ++i) CHECK(stored(PAGE + 0x1000, IpTrackAgain, 5000 + i) == IpTrackKept);
    CHECK(!look(PAGE, IpTrackClosed, 257)); /* nothing has run there */
    p->flags |= IpTrackShut;
    CHECK(stored(PAGE, IpTrackAgain, 257) == IpTrackKept && stored(PAGE, IpTrackClosed, 258) == IpTrackKept);
    for (unsigned i = 0; i < 512; ++i) CHECK(stored(PAGE + 0x1000, IpTrackAgain, 6000 + i) == IpTrackKept);
    CHECK(stored(PAGE, IpTrackOpened, 258) == IpTrackKept && !look(PAGE, IpTrackOpened, 258));
    return 0;
}

/* ---- a program that wants to run a content without a record ---- */
static uint64_t now;
static unsigned content, last;
/** One processor needs a right to PAGE, and gets it as ip_tracking.h does it.
 * @return 1: tracking has ended. */
static int need(unsigned c, IpTrackKind kind, uint64_t rip)
{
    const IpTrackFrame *p = ip_track_find(&t, PAGE, 0);
    if (ip_track_may(p ? p->state : IpTrackNot, kind)) return 0;
    const IpTrackStep step = fault(c, PAGE, kind, rip, ++now);
    if (step == IpTrackRuns || step == IpTrackOpens) (void)look(PAGE, why, content);
    if (step == IpTrackOpens) ip_track_open(&t, place, c, 3, rip, 0, now);
    return step == IpTrackEnds;
}
/** The end of the opening, if there is one. */
static void shut(void)
{
    if (!t.opening[0].frame) return;
    if ((int64_t)(now - t.opening[0].due) < 0) now = t.opening[0].due;
    (void)ip_track_close(&t, &t.opening[0], now);
    (void)look(PAGE, IpTrackClosed, content);
}
/** Has the store what is in the page, or has IpTrackHalf left it out, with a count? */
static int kept(void)
{
    uint8_t hash[32];
    unsigned half = 0;
    hash_of(hash, content);
    for (unsigned i = 0; i < IpTrackCopies; ++i) {
        if (t.copy[i].number && !memcmp(t.copy[i].hash, hash, 32)) return 1;
        half += t.copy[i].number && t.copy[i].open;
    }
    return half >= 256 && ip_track_find(&t, PAGE, 0)->lost;
}
static int check_program(void)
{
    /* A page that was opened 21 times. A layer is written into it while it is open, and the program is elsewhere
     * when it is closed. Then it goes to the instruction whose write has opened the page, which is a pair. */
    start(IpTrackKeepFirst);
    memset(cpu, 0, sizeof cpu);
    now = 0;
    content = last = 1;
    while (t.seen.opened < 21) {
        CHECK(!need(0, IpTrackFetch, 0x110) && !need(0, IpTrackWrite, 0x100) && !need(0, IpTrackFetch, 0x100) && t.opens);
        content = ++last;
        shut();
    }
    for (unsigned i = 0; i < 10; ++i) {
        CHECK(!need(0, IpTrackWrite, 0x900)); /* a layer to be seen, whose first instruction writes */
        content = ++last;
        CHECK(!need(0, IpTrackFetch, 0x100) && !need(0, IpTrackWrite, 0x100) && t.opens);
        content = ++last;                     /* the one to be hidden */
        shut();
        CHECK(kept());                        /* also if it has run by now and never does again */
        CHECK(!need(0, IpTrackFetch, 0x100) && t.opens && kept());
        shut();
    }

    /* And any order at all of two processors that write new and old contents, run them from three places, write into
     * their own page, fault elsewhere, wait, and exit. Only what is gone within one opening may be missing. */
    unsigned random = 1, ran = 0, opened = 0;
    for (unsigned n = 0; n < 400000; ++n) {
        if (!(n % 2000)) {
            start(n / 2000 % 2 ? IpTrackKeepLast : IpTrackKeepFirst);
            memset(cpu, 0, sizeof cpu);
        }
        random = random * 1103515245 + 12345;
        const unsigned c = random >> 16 & 1, what = (random >> 17) % 9;
        const uint64_t rip = 0x100 + (random >> 22) % 3;
        int over_now = 0;
        const IpTrackFrame *p = ip_track_find(&t, PAGE, 0);
        const int closed = !p || p->state != IpTrackOpen;
        switch (what) {
        case 0: case 1: case 2: /* run what is there */
            over_now = need(c, IpTrackFetch, rip);
            if (!over_now && closed) { ++ran; CHECK(kept()); }
            break;
        case 3: case 4: /* write */
            over_now = need(c, IpTrackWrite, rip);
            content = what == 3 ? ++last : last - (random >> 24) % 4;
            break;
        case 5: /* an instruction that writes into its own page */
            for (unsigned i = 0; i < 4 && !over_now; ++i) over_now = need(c, i % 2 ? IpTrackWrite : IpTrackFetch, rip);
            if (!over_now) { CHECK(t.opens); content = ++last; }
            break;
        case 6: (void)fault(c, PAGE + 0x1000, random >> 25 & 1 ? IpTrackWrite : IpTrackFetch, rip, ++now); break;
        case 7: now += random >> 25 & 1 ? 2 * Hz : 100; break;
        case 8: if (!closed) { ++opened; shut(); CHECK(kept()); } break;
        }
        if (over_now || !t.on) n += 1999 - n % 2000;
    }
    CHECK(ran > 50000 && opened > 20000); /* the orders that matter do come */
    return 0;
}

/* What the fixture reads, a quadword at a time. */
static int check_word(void)
{
    uint64_t v = 0;
    start(IpTrackKeepFirst);
    CHECK(look(PAGE, IpTrackFirst, 77) && look(PAGE + 0x1000, IpTrackFirst, 78));
    CHECK(ip_track_word(&t, IpTrackTellNow, 0, 0, &v) && v == 1 && ip_track_word(&t, IpTrackTellNow, 1, 0, &v) && v == t.number);
    CHECK(!ip_track_word(&t, IpTrackTellNow, 5, 0, &v));
    CHECK(ip_track_word(&t, IpTrackTellSeen, 0, 0, &v) && v == 2 && !ip_track_word(&t, IpTrackTellSeen, 0, IpTrackCounts, &v));
    CHECK(ip_track_word(&t, IpTrackTellRecord, 2, 4, &v) && v == PAGE + 0x1000 && !ip_track_word(&t, IpTrackTellRecord, 3, 4, &v));
    CHECK(!ip_track_word(&t, IpTrackTellRecord, 0, 0, &v) && !ip_track_word(&t, IpTrackTellRecord, 1, 17, &v));
    CHECK(ip_track_word(&t, IpTrackTellCopy, 2, 0, &v) && v == 78 && !ip_track_word(&t, IpTrackTellCopy, 2, 512, &v));
    CHECK(ip_track_word(&t, IpTrackTellFrame, PAGE, 0, &v) && v == PAGE && !ip_track_word(&t, IpTrackTellFrame, 0x9000, 0, &v));
    CHECK(!ip_track_word(&t, IpTrackTellFrame, 0, 0, &v) && !ip_track_word(&t, (IpTrackTell)9, 0, 0, &v));

    /* Frames that were open, have lost a record or cannot be copied, from one place to the next: each once,
     * and nothing behind the last place. */
    uint64_t at = 0;
    CHECK(!ip_track_missed(&t, &at) && at == IpTrackPlaces);
    t.frame[IpTrackPlaces - 1].frame = 0x5000;
    t.frame[IpTrackPlaces - 1].opens = 1;
    ip_track_find(&t, PAGE, 0)->opens = 2;
    ip_track_find(&t, PAGE + 0x1000, 0)->lost = 4;
    ip_track_find(&t, PAGE + 0x2000, 1)->state = IpTrackBlind;
    unsigned found = 0, places = 0;
    for (at = 0; ip_track_missed(&t, &at); ++at, ++places) found += t.frame[at].opens + t.frame[at].lost;
    CHECK(found == 7 && places == 4 && at == IpTrackPlaces);
    at = ~0ull; /* the PC can send anything */
    CHECK(!ip_track_missed(&t, &at));
    return 0;
}

/* ---- time, and the gate ---- */
static int check_time(void)
{
    start(IpTrackKeepFirst);
    CHECK(!ip_track_spent(&t, 100, 4999999) && ip_track_spent(&t, 200, 1));
    start(IpTrackKeepFirst);
    CHECK(!ip_track_spent(&t, 100, 4999999));
    CHECK(!ip_track_spent(&t, 10 * Hz, 4999999)); /* long behind it */
    CHECK(t.seen.spent == 9999998);
    /* no edge of a window hides a piece of more than five seconds */
    start(IpTrackKeepFirst);
    CHECK(!ip_track_spent(&t, 4 * Hz, 4 * Hz) && ip_track_spent(&t, 6 * Hz, Hz));
    start(IpTrackKeepFirst);
    CHECK(!ip_track_spent(&t, 9 * Hz, 4 * Hz) && ip_track_spent(&t, 11 * Hz, 4 * Hz));
    /* a processor whose TSC is behind the begin of the window does not begin another one, which would forget the time */
    start(IpTrackKeepFirst);
    t.window = 1000;
    CHECK(!ip_track_spent(&t, 1100, 4999999) && ip_track_spent(&t, 900, 1));

    static uint8_t vmcb[0x1000];
    IpTrackCpu c = {.takes = t.takes};
    CHECK(!ip_track_gate(&t, &c, vmcb) && c.was == t.number);
    ++t.takes;
    CHECK(is(ip_track_gate(&t, &c, vmcb), "TRACK STALE"));
    vmcb[0x5c] = 7; /* spares the global ones */
    CHECK(is(ip_track_gate(&t, &c, vmcb), "TRACK STALE"));
    vmcb[0x5c] = 3;
    CHECK(!ip_track_gate(&t, &c, vmcb));
    vmcb[0x5c] = 0;
    CHECK(!ip_track_gate(&t, &c, vmcb));
    ++t.takes;
    vmcb[0x5c] = 1;
    CHECK(!ip_track_gate(&t, &c, vmcb));
    ip_track_finish(&t, IpTrackOverOrder);
    CHECK(!ip_track_gate(&t, &c, vmcb) && !c.was);
    CHECK(is(ip_track_over_name(IpTrackOverFlips), "FLIPS") && is(ip_track_over_name(7), "?"));
    return 0;
}

/* ---- both roots: 1 TiB of WB memory, the block at 40000000h and what is shown for it behind ---- */
enum { Block = 0x40000000, BlockBytes = 0x1800000, Pages = BlockBytes >> 12 };
#define TOP UINT64_C(0x123456000)
static IpMap map;
static IpMapCpu types;
static IpView view;
static uint64_t *tables;

static int build(int page1g)
{
    static const uint64_t wb = 0x0606060606060606ull;
    IpMapHidden hidden = {Block, BlockBytes, Block + BlockBytes};
    const uint64_t top[2] = {TOP, 0};
    BOOLEAN flush = FALSE;
    uint32_t msr;
    memset(&types, 0, sizeof types);
    ip_map_cpu_init(&types, 0x2bd3fbff | (page1g ? 1u << 26 : 0), 0x3028, 0, 0x0007040600070406ull);
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&types, i)) != 0; ++i)
        ip_map_cpu_set(&types, msr, msr == 0xfe ? 0x508 : msr == 0x2ff ? 0xc06 : msr >= 0x250 && msr <= 0x26f ? wb : 0);
    if (!tables) tables = _aligned_malloc(BlockBytes, 4096);
    CHECK(tables);
    memset(tables, 0xcc, BlockBytes);
    memset(&view, 0, sizeof view);
    t.pages = 0;
    t.free = 0;
    StockNptPool pool = {.virt = tables, .phys = Block, .pages = Pages};
    CHECK(!ip_map_build(&map, &types, &hidden, 1, pool));
    CHECK(!ip_view_begin(&map, &types, &view, top, &flush));
    ip_view_sync(&map, &view);
    return 0;
}
typedef struct { uint64_t frame; unsigned rights, shift; } Walk;
static Walk walk(uint64_t root, uint64_t gpa)
{
    Walk w = {.rights = 7};
    for (unsigned shift = 39;; shift -= 9) {
        if (root < Block || root - Block >= BlockBytes || (root & 0xfff)) return (Walk){.shift = 99};
        const uint64_t e = tables[(root - Block) / 8 + (gpa >> shift & 511)], address = e & 0x000ffffffffff000ull;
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
        root = address;
    }
}
static int rights(uint64_t gpa, unsigned in_w, unsigned in_o)
{
    const Walk w = walk(view.table[0], gpa), o = walk(map.root, gpa);
    if (w.shift == 12 && o.shift == 12 && w.frame == gpa && o.frame == gpa && w.rights == in_w && o.rights == in_o) return 1;
    printf("%llx: W %u %u, O %u %u\n", (unsigned long long)gpa, w.rights, w.shift, o.rights, o.shift);
    return 0;
}
/* All other memory: both lead to the same place, O allows everything, and W everything but to run.
 * @param x 4: tracking is off, and it may run in W. */
static int others(const uint64_t *but, unsigned count, unsigned x)
{
    for (unsigned n = 0; n < 512 + 1024 + 1024; ++n) {
        const uint64_t gpa = n < 512 ? (TOP & ~0x1fffffull) + 0x1000ull * n
                           : n < 1536 ? (TOP & ~0x3fffffffull) + 0x100000ull * (n - 512) : 0x40000000ull * (n - 1536);
        const Walk w = walk(view.table[0], gpa), o = walk(map.root, gpa);
        unsigned skip = gpa == TOP;
        for (unsigned i = 0; i < count; ++i) skip |= gpa == but[i];
        if (skip) continue;
        CHECK(w.shift == o.shift && w.frame == o.frame && o.rights == 7 && w.rights == (3 | x));
    }
    return 0;
}
static const char *put(uint64_t frame, IpTrackState state, BOOLEAN *flush)
{
    *flush = FALSE;
    ip_track_find(&t, frame, 1)->state = (uint8_t)state;
    return ip_track_put(&map, &view, &t, frame, state, flush);
}
static int check_roots(void)
{
    /* beside the watched frame, in the next 2 MiB, the next GiB and the next 512 GiB */
    static const uint64_t at[] = {TOP + 0x1000, TOP ^ 0x200000, TOP ^ 0x40000000, TOP ^ 0x8000000000};
    BOOLEAN flush = FALSE;
    for (int page1g = 0; page1g < 2; ++page1g) {
        OK(build(page1g));
        start(IpTrackKeepFirst);
        uint32_t takes = t.takes;
        ip_track_deny(&map, &view, &t, &flush);
        CHECK(flush && t.takes == takes + 1 && !t.pages);
        OK(others(0, 0, 0));
        CHECK(rights(TOP, 3, 5));
        const uint32_t used = map.pool.used;
        for (unsigned i = 0; i < 4; ++i) {
            CHECK(!put(at[i], IpTrackRun, &flush) && flush);
            CHECK(rights(at[i], 5, 5) && rights(TOP, 3, 5));
            OK(others(at, i + 1, 0));
        }
        /* only what was needed: none for the first; O's splits and W's tables for the others */
        CHECK(t.pages == map.pool.used - used && t.pages == (page1g ? 0u + 2 + 4 + 5 : 0u + 2 + 3 + 4));

        takes = t.takes;
        CHECK(!put(at[1], IpTrackWritten, &flush) && flush && t.takes == takes + 1 && rights(at[1], 3, 7)); /* X in W is gone */
        CHECK(!put(at[1], IpTrackRun, &flush) && flush && rights(at[1], 5, 5));                               /* W in O is */
        CHECK(!put(at[1], IpTrackOpen, &flush) && !flush && t.takes == takes + 2 && rights(at[1], 7, 7)); /* only more */
        CHECK(!put(at[1], IpTrackWritten, &flush) && flush && rights(at[1], 3, 7));
        CHECK(!put(at[1], IpTrackRun, &flush) && !put(TOP, IpTrackBlind, &flush) && rights(TOP, 7, 5));

        /* a change of O elsewhere arrives in W and leaves what may run */
        CHECK(!ip_map_rights(&map, TOP + 0x7000, IpMapR, &flush));
        ip_track_roots(&map, &view, &t);
        CHECK(rights(TOP + 0x7000, 1, 5 & 1) && rights(at[0], 5, 5) && rights(at[1], 5, 5) && rights(at[3], 5, 5));
        CHECK(rights(TOP, 7, 5));
        CHECK(!ip_map_open_write(&map, TOP + 0x7000));
        CHECK(!ip_map_rights(&map, TOP + 0x7000, 7, &flush));
        ip_track_sync(&map, &view, &t);
        OK(others(at, 4, 0));

        /* no table for one more: nothing changes, and what has its tables goes on */
        const uint64_t more = TOP ^ 0x10000000000 >> 1 ^ 0x3000000000, kept = map.pool.used;
        const uint32_t pages = t.pages;
        map.pool.used = map.pool.pages - (page1g ? 3 : 2);
        CHECK(!ip_track_room(&map, &view, &t, more) && ip_track_room(&map, &view, &t, at[2]));
        CHECK(is(put(more, IpTrackRun, &flush), "TRACK TABLES OUT") && !flush && t.pages == pages);
        CHECK(!put(at[2], IpTrackWritten, &flush));
        map.pool.used = (UINT32)kept;
        t.pages = IpTrackTables - 1;
        CHECK(is(put(more, IpTrackRun, &flush), "TRACK TABLES OUT") && map.pool.used == kept);
        t.pages = pages;

        /* the end: as if it had never been, and W's tables are there for the next one */
        takes = t.takes;
        flush = FALSE;
        ip_track_end(&map, &view, &t, IpTrackOverOrder, &flush);
        CHECK(flush && t.takes == takes + 1 && !t.on && t.over == IpTrackOverOrder);
        OK(others(0, 0, 4));
        CHECK(rights(TOP, 7, 5));
        start(IpTrackKeepLast);
        ip_track_deny(&map, &view, &t, &flush);
        for (unsigned i = 0; i < 4; ++i) CHECK(!put(at[i], IpTrackRun, &flush) && rights(at[i], 5, 5));
        CHECK(t.pages == pages && map.pool.used == kept);
        OK(others(at, 4, 0));
        ip_track_end(&map, &view, &t, IpTrackOverWatch, &flush);
        CHECK(!ip_view_end(&map, &view, IpViewOverOrder, &flush));
    }
    return 0;
}

/* Whatever trackings take, the map keeps its reserve: behind them the guest can still give one page a memory
 * type of its own, for which a leaf is split. Each frame here is in 2 MiB of its own. */
static int check_reserve(void)
{
    enum { Reserve = 300 };
    BOOLEAN flush = FALSE;
    uint64_t region = 0x8000000000ull;
    OK(build(1));
    CHECK(map.pool.used + Reserve + IpTrackTables <= map.pool.pages);
    map.pool.pages = map.pool.used + Reserve + IpTrackTables;
    for (unsigned n = 0; n < 3; ++n) {
        const char *end = 0;
        ip_track_roots(&map, &view, &t);
        start(IpTrackKeepFirst);
        ip_track_deny(&map, &view, &t, &flush);
        for (; !end; region += 0x200000) end = put(region, IpTrackRun, &flush);
        CHECK(is(end, "TRACK TABLES OUT") && t.pages <= IpTrackTables && t.pages > IpTrackTables - 4);
        CHECK(ip_map_room(&map) >= Reserve);
        ip_track_end(&map, &view, &t, IpTrackOverTables, &flush);
    }
    IpMapCpu mine = types;
    CHECK(!ip_map_write(&map, &mine, 0x200, 0x7000001000ull, &flush) && !ip_map_write(&map, &mine, 0x201, 0xfffffff800ull, &flush));
    return 0;
}

int main(void)
{
    if (check_states() || check_info() || check_pairs() || check_frames() || check_openings() || check_store() || check_devices() || check_half() ||
        check_program() || check_word() || check_time() || check_roots() || check_reserve()) return 1;
    puts("ip_track: all checks passed");
    return 0;
}
