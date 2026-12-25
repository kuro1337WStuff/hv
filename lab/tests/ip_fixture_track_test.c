/* The parts of firmware/ip_fixture_track.h without a machine. The packer is not only compared byte by byte:
 * its layers are unpacked and run here by a small interpreter of the few instructions that they have, over
 * the page tables of the fixture, so a wrong offset or key ends in the wrong place.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_track_test.c */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_fixture_track.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

enum { Region = 0x40000000, Full = 0x40200000, Cpus = 4 };
static uint64_t region[TrRegion * 512], full[512 * 512], from[512];
static uint8_t block[0x1000];
static const TrPlaces at = {0x100, 0x108, 0x110, 0x118, 0x120, 0x128, 0x130};

/** Where a user's linear address is, through four levels with P, R/W and U/S set in each. */
static uint8_t *mem(uint64_t top, uint64_t linear)
{
    uint64_t table = top;
    for (unsigned shift = 39;; shift -= 9) {
        if (table - Region >= sizeof region) return 0;
        const uint64_t e = region[(table - Region) / 8 + (linear >> shift & 511)], phys = e & 0x000ffffffffff000ull;
        if ((e & 7) != 7) return 0;
        if (shift == 21 && (e >> 7 & 1)) return phys == Full ? (uint8_t *)full + (linear & 0x1fffff) : 0;
        if (shift == 12) return phys - Region < sizeof region ? (uint8_t *)region + (phys - Region) + (linear & 0xfff) : 0;
        table = phys;
    }
}
static uint64_t get(const uint8_t *p, unsigned bytes)
{
    uint64_t v = 0;
    memcpy(&v, p, bytes);
    return v;
}
static uint64_t *word(uint64_t offset) { return (uint64_t *)(block + offset); }

static uint64_t tsc, stack[8];
/** Every page in which an instruction began, once for each time that the program came into it. */
static uint64_t went[4096];
static unsigned goes;
/** @return the RIP of INT DlEnd; 0: an instruction that is not known, or a page that is not there. */
static uint64_t run(uint64_t top, uint64_t rip)
{
    uint64_t rax = 0, rcx = 0, rdx = 0, rsi = 0, rdi = 0;
    unsigned sp = 8;
    int below = 0, zero = 0;
    goes = 0;
    for (unsigned n = 0; n < 2000000; ++n) {
        const uint8_t *p = mem(top, rip);
        if (!p) return 0;
        if (!goes || went[goes - 1] != rip >> 12) went[goes < 4095 ? goes++ : 4095] = rip >> 12;
        const uint64_t next3 = rip + 7;
        const int32_t disp = (int32_t)get(p + 3, 4);
        if (p[0] == 0xcd) return p[1] == DlEnd ? rip : 0;
        if (!memcmp(p, "\x48\xff\x83", 3)) { ++*word(disp); rip = next3; }
        else if (!memcmp(p, "\x48\xc7\x83", 3)) { *word(disp) = get(p + 7, 4); rip += 11; }
        else if (!memcmp(p, "\x48\x8d\x35", 3)) { rsi = next3 + disp; rip = next3; }
        else if (!memcmp(p, "\x48\x8d\x3d", 3)) { rdi = next3 + disp; rip = next3; }
        else if (p[0] == 0xb9) { rcx = get(p + 1, 4); rip += 5; }
        else if (p[0] == 0xac) { const uint8_t *s = mem(top, rsi++); if (!s) return 0; rax = (rax & ~0xffull) | *s; ++rip; }
        else if (p[0] == 0x34) { rax ^= p[1]; rip += 2; }
        else if (p[0] == 0xaa) { uint8_t *d = mem(top, rdi++); if (!d) return 0; *d = (uint8_t)rax; ++rip; }
        else if (p[0] == 0xe2) { rip += 2; if (--rcx) rip += (int8_t)p[1]; }
        else if (p[0] == 0xe9) rip += 5 + (int32_t)get(p + 1, 4);
        else if (p[0] == 0xff && p[1] == 0x05) { uint8_t *d = mem(top, rip + 6 + (int32_t)get(p + 2, 4)); if (!d) return 0; ++*(uint32_t *)d; rip += 6; }
        else if (p[0] == 0x0f && p[1] == 0x31) { rdx = tsc >> 32; rax = (uint32_t)tsc; tsc += 1000; rip += 2; }
        else if (!memcmp(p, "\x48\xc1\xe2\x20", 4)) { rdx <<= 32; rip += 4; }
        else if (!memcmp(p, "\x48\x09\xd0", 3)) { rax |= rdx; rip += 3; }
        else if (!memcmp(p, "\x48\x3b\x83", 3)) { below = rax < *word(disp); rip = next3; }
        else if (p[0] == 0x72) { rip += 2; if (below) rip += (int8_t)p[1]; }
        else if (!memcmp(p, "\x48\x8b\xbb", 3)) { rdi = *word(disp); rip = next3; }
        else if (!memcmp(p, "\x48\x8b\x8b", 3)) { rcx = *word(disp); rip = next3; }
        else if (!memcmp(p, "\x48\x8b\x93", 3)) { rdx = *word(disp); rip = next3; }
        else if (!memcmp(p, "\x48\x89\x17", 3)) { uint8_t *d = mem(top, rdi); if (!d) return 0; memcpy(d, &rdx, 8); rip += 3; }
        else if (p[0] == 0xff && p[1] == 0xd7) { stack[--sp] = rip + 2; rip = rdi; }
        else if (p[0] == 0xb8) { rax = get(p + 1, 4); rip += 5; }
        else if (p[0] == 0xc3) rip = stack[sp++];
        else if (!memcmp(p, "\x48\x01\x83", 3)) { *word(disp) += rax; rip = next3; }
        else if (!memcmp(p, "\x48\x81\xc2", 3)) { rdx += disp; rip = next3; }
        else if (!memcmp(p, "\x48\x81\xc7", 3)) { rdi += disp; rip = next3; }
        else if (!memcmp(p, "\x48\xff\xc9", 3)) { zero = !--rcx; rip += 3; }
        else if (p[0] == 0x75) { rip += 2; if (!zero) rip += (int8_t)p[1]; }
        else return 0;
    }
    return 0;
}

static uint8_t *page(unsigned process, uint32_t cpu, unsigned which) { return (uint8_t *)region + 0x1000 * tr_page(process, cpu, which); }
static void build(void)
{
    memset(region, 0, sizeof region);
    memset(full, 0, sizeof full);
    memset(block, 0, sizeof block);
    for (unsigned i = 0; i < 512; ++i) from[i] = i < 4 ? 0x1000000ull * i + 0x5000027 : 0;
    for (unsigned p = 0; p < TrProcesses; ++p) {
        tr_tables(region, Region, from, p, Cpus, Full);
        for (uint32_t i = 0; i < Cpus; ++i) {
            tr_content(page(p, i, TrStub), TrStubCode, i, &at);
            for (unsigned n = 0; n < 3; ++n) tr_pack(page(p, i, TrPacked + n), TrLayer1 + n, i, &at);
            tr_pack(page(p, i, TrPackedMore), TrMore, i, &at);
            tr_content(page(p, i, TrWriter), TrWriterCode, i, &at);
            tr_loop(page(p, i, TrSelf), 1, at.until);
            tr_loop(page(p, i, TrIdle), 0, at.until);
            tr_fill(page(p, i, TrFill), &at);
        }
    }
}
static uint64_t top(unsigned process) { return Region + 0x1000ull * TrTables * process; }
/** Went the program through exactly these pages of the processor? */
static int path(uint32_t cpu, const uint8_t *pages, unsigned count)
{
    if (goes != count) return 0;
    for (unsigned i = 0; i < count; ++i) if (went[i] != tr_linear(cpu, pages[i]) >> 12) return 0;
    return 1;
}
static int same(const uint8_t *got, unsigned what, uint32_t cpu)
{
    static uint8_t want[0x1000];
    tr_content(want, what, cpu, &at);
    return !memcmp(got, want, sizeof want);
}

static int check_packer(void)
{
    static const uint8_t layers[] = {TrStub, TrTarget, TrOther, TrTarget}, writer[] = {TrWriter, TrTarget}, one[] = {TrTarget};
    build();
    CHECK(tr_fits(1) && tr_fits(8) && tr_fits(15) && !tr_fits(16) && !tr_fits(0) && !tr_fits(0x10000001));
    for (unsigned p = 0; p < TrProcesses; ++p) {
        CHECK(region[512 * TrTables * p] == from[0] && region[512 * TrTables * p + 3] == from[3]);
        for (uint32_t i = 0; i < Cpus; ++i) {
            *word(at.passes) = *word(at.mark) = 0;
            CHECK(run(top(p), tr_linear(i, TrStub)) && path(i, layers, 4));
            CHECK(*word(at.mark) == TrLayer3);
            CHECK(*word(at.passes) == 4);
            CHECK(same(page(p, i, TrTarget), TrLayer3, i) && same(page(p, i, TrOther), TrLayer2, i));
            *word(at.passes) = 0;
            CHECK(run(top(p), tr_linear(i, TrWriter)) && path(i, writer, 2));
            CHECK(*word(at.mark) == TrMore);
            CHECK(*word(at.passes) == 2);
            CHECK(same(page(p, i, TrTarget), TrMore, i));
            tr_content(page(p, i, TrTarget), TrForeign, i, &at);
            CHECK(run(top(p), tr_linear(i, TrTarget)) && *word(at.mark) == TrForeign && path(i, one, 1));
        }
    }
    /* Each processor in each process has frames of its own; only the other address shares one. */
    static uint8_t used[TrRegion];
    memset(used, 0, sizeof used);
    for (unsigned p = 0; p < TrProcesses; ++p) for (uint32_t i = 0; i < 15; ++i) for (unsigned n = 0; n < TrEach; ++n) {
        const unsigned which = tr_page(p, i, n);
        CHECK(which >= TrPages && which < TrRegion);
        if (n != TrAlias) CHECK(!used[which]++);
    }
    CHECK(tr_page(0, 3, TrAlias) == tr_page(0, 3, TrTarget));
    /* No two contents are the same, in no part but the code: else a copy of the wrong one would pass. */
    static uint8_t all[7 * Cpus][0x1000];
    for (unsigned w = 0; w < 7; ++w) for (uint32_t i = 0; i < Cpus; ++i) tr_content(all[w * Cpus + i], w, i, &at);
    for (unsigned a = 0; a < 7 * Cpus; ++a) for (unsigned b = 0; b < a; ++b)
        CHECK(memcmp(all[a] + 64, all[b] + 64, 0x1000 - 64));
    return 0;
}

static int check_programs(void)
{
    static const uint8_t self[] = {TrSelf}, idle[] = {TrIdle};
    build();
    tsc = 0x1fffff000ull;               /* the low half goes round in the middle */
    *word(at.until) = tsc + 20000;
    CHECK(run(top(0), tr_linear(1, TrSelf)) && tsc >= *word(at.until) && path(1, self, 1));
    CHECK(get(page(0, 1, TrSelf) + TrCounterAt, 4) == 21);
    *word(at.until) = tsc + 5000;
    CHECK(run(top(0), tr_linear(1, TrIdle)) && tsc >= *word(at.until) && path(1, idle, 1));
    CHECK(!get(page(0, 1, TrIdle) + TrCounterAt, 4) && get(page(0, 1, TrSelf) + TrCounterAt, 4) == 21);

    *word(at.first) = TR_FULL; *word(at.count) = 512; *word(at.code) = tr_return(1); *word(at.sum) = 0;
    CHECK(run(top(0), tr_linear(0, TrFill)) && *word(at.sum) == 512 * 513 / 2);
    CHECK(goes == 2 * 512 + 1 && went[1] == TR_FULL >> 12 && went[1023] == (TR_FULL >> 12) + 511);
    CHECK(full[0] == tr_return(1) && full[511 * 512] == tr_return(512));
    *word(at.count) = 128; *word(at.code) = tr_return(513); *word(at.sum) = 0;
    CHECK(run(top(0), tr_linear(0, TrFill)) && *word(at.sum) == 128 * (513 + 640) / 2 && full[127 * 512] == tr_return(640));
    return 0;
}

static int check_records(void)
{
    uint64_t copies[TrWriterCode + 1] = {0};
    const uint64_t frame = 0x7000, where = tr_linear(2, TrTarget);
    const IpTrackRecord good = {.number = 1, .process = 0x5000, .linear = where, .frame = frame, .rip = where, .efer = 0x500, .cs = 0x29b,
                                .copy = 9, .why = IpTrackFirst, .stored = IpTrackKept, .cpl = 3};
    IpTrackRecord r = good;
    const TrCaught *first = &tr_caught[1], *again = &tr_caught[4];
    CHECK(!tr_record(&r, first, 2, frame, 0x5000, copies) && copies[TrLayer1] == 9);
#define BAD(field, value) do { r = good; r.field = value; CHECK(is(tr_record(&r, first, 2, frame, 0x5000, copies), "TRACK RECORD")); } while (0)
    BAD(frame, 0x8000); BAD(linear, where + 0x1000); BAD(rip, where + 1); BAD(process, 0x6000); BAD(why, IpTrackAgain);
    BAD(stored, IpTrackKnown); BAD(cpl, 0); BAD(opens, 1); BAD(cs_base, 1); BAD(cs, 0x9b); BAD(efer, 0x100); BAD(copy, 0);
    copies[TrLayer1] = 9;
    r = good;
    r.why = IpTrackAgain; r.stored = IpTrackKnown;
    CHECK(!tr_record(&r, again, 2, frame, 0x5000, copies));
    r.copy = 8; /* known, but as another one */
    CHECK(is(tr_record(&r, again, 2, frame, 0x5000, copies), "TRACK RECORD"));
    CHECK(!tr_count(7, 7) && is(tr_count(6, 7), "WRITE MISSED") && is(tr_count(8, 7), "TRACK RECORDS"));
    CHECK(!tr_on(IpTrackOn) && is(tr_on(IpTrackOverFlips), "FRAME FLIP LIMIT") && is(tr_on(IpTrackOverBusy), "TRACK OVER"));

    /* What has to be caught, by the rules of ip_track.h itself: run the parts through it. */
    static IpTrack t;
    static const struct { uint8_t page, content; } runs[] = {
        {TrStub, TrStubCode}, {TrTarget, TrLayer1}, {TrOther, TrLayer2}, {TrTarget, TrLayer3}, {TrStub, TrStubCode},
        {TrTarget, TrLayer1}, {TrOther, TrLayer2}, {TrTarget, TrLayer3}, {TrWriter, TrWriterCode}, {TrTarget, TrMore}, {TrTarget, TrForeign}};
    uint8_t holds[TrEach];
    IpTrackCpu c = {0};
    unsigned n = 0;
    memset(holds, 0xff, sizeof holds);
    ip_track_begin(&t, IpTrackKeepFirst, 1000000, 1);
    for (unsigned i = 0; i < sizeof runs / sizeof runs[0]; ++i) {
        IpTrackFault f = {.frame = 0x1000ull * (1 + runs[i].page), .rip = 0x100 + i, .kind = IpTrackWrite, .cpl = 3};
        IpTrackFrame *p;
        IpTrackWhy why = IpTrackFirst;
        IpTrackOver over;
        const int stub = runs[i].page == TrStub || runs[i].page == TrWriter; /* nobody writes those */
        p = ip_track_find(&t, f.frame, 0);
        if (!stub && p && !ip_track_may(p->state, IpTrackWrite)) CHECK(ip_track_fault(&t, &c, &f, 1, &p, &why, &over) == IpTrackMoves);
        holds[runs[i].page] = runs[i].content;
        if (p && ip_track_may(p->state, IpTrackFetch)) continue;
        f.kind = IpTrackFetch;
        f.rip += 0x1000;
        CHECK(ip_track_fault(&t, &c, &f, 1, &p, &why, &over) == IpTrackRuns);
        IpTrackRecord made = {.why = (uint8_t)why, .cpl = 3, .frame = f.frame};
        made.hash[0] = (uint8_t)(1 + holds[runs[i].page]);
        const IpTrackRecord *kept = ip_track_keep(&t, p, &made);
        CHECK(kept && n < TrOutsideEnd && tr_caught[n].page == runs[i].page && tr_caught[n].content == holds[runs[i].page]);
        CHECK(kept->why == tr_caught[n].why && kept->stored == tr_caught[n].stored);
        ++n;
    }
    CHECK(n == TrOutsideEnd && !t.seen.opened);
    return 0;
}

static int check_verdicts(void)
{
    enum { Ms = 10000 };
    CHECK(!tr_exits(0, 0, 0, 0, 50) && !tr_exits(1, 100, 50, 50, 50));
    CHECK(is(tr_exits(0, 1, 0, 0, 50), "TRACK EXITS") && is(tr_exits(1, 101, 50, 50, 50), "TRACK EXITS"));
    CHECK(is(tr_exits(1, 99, 49, 50, 50), "TRACK EXITS") && is(tr_exits(1, 0, 0, 0, 50), "TRACK EXITS"));

    CHECK(!tr_opened(3, 1, 1000 * Ms, 0, 0, 700 * Ms) && is(tr_opened(3, 1, 1000 * Ms + 1, 0, 0, 700 * Ms), "TRACK OPEN LONG"));
    CHECK(is(tr_opened(0, 0, 0, 0, 0, 700 * Ms), "TRACK NOT OPENED") && is(tr_opened(1, 0, 5, 0, 0, 700 * Ms), "TRACK RECORD"));
    CHECK(!tr_opened(3, 0, 2000 * Ms, 1, 0, 3000 * Ms) && is(tr_opened(3, 0, 2000 * Ms + 1, 1, 0, 3000 * Ms), "TRACK OPEN LONG"));
    CHECK(!tr_opened(1, 0, 3000 * Ms, 1, 1, 3000 * Ms) && is(tr_opened(1, 0, 1000 * Ms, 1, 1, 3000 * Ms), "TRACK NOT OPENED"));

    CHECK(!tr_hot(IpTrackOverBusy, 0, 0) && is(tr_hot(IpTrackOverFlips, 0, 0), "FRAME FLIP LIMIT") && is(tr_hot(IpTrackOverTables, 0, 0), "TRACK OVER"));
    CHECK(!tr_hot(IpTrackOn, 7000 * Ms, 12000 * Ms) && is(tr_hot(IpTrackOn, 7001 * Ms, 12000 * Ms), "TRACK TOO BUSY"));
    return 0;
}

/** The store itself says what the verdict on a full one has to be. */
static int check_full(void)
{
    static IpTrack t;
    for (unsigned keep = IpTrackKeepFirst; keep <= IpTrackKeepLast; ++keep) {
        ip_track_begin(&t, (IpTrackKeep)keep, 1000000, 1);
        for (unsigned k = 0; k <= TrFullRuns; ++k) {
            IpTrackRecord r = {.why = IpTrackFirst, .cpl = 3};
            const uint64_t code = tr_return(k);
            memcpy(r.hash, &code, 8);
            memcpy(t.stage, &code, 8);
            (void)ip_track_keep(&t, ip_track_find(&t, 0x1000ull * (k + 1), 1), &r);
        }
        uint64_t copy[3], bad[3];
        for (unsigned n = 0; n < 3; ++n) if (!ip_track_word(&t, IpTrackTellCopy, tr_full_ask((IpTrackKeep)keep, n), 0, &copy[n])) copy[n] = ~0ull;
        const IpTrackSeen *s = &t.seen;
        CHECK(!tr_full((IpTrackKeep)keep, s->records, s->copies, s->full, s->full_first, copy));
        CHECK(is(tr_full((IpTrackKeep)keep, s->records - 1, s->copies, s->full, s->full_first, copy), "WRITE MISSED"));
        CHECK(is(tr_full((IpTrackKeep)keep, s->records, s->copies - 1, s->full, s->full_first, copy), "TRACK FULL"));
        CHECK(is(tr_full((IpTrackKeep)keep, s->records, s->copies, s->full + 1, s->full_first, copy), "TRACK FULL"));
        CHECK(is(tr_full((IpTrackKeep)keep, s->records, s->copies, s->full, s->full_first + 1, copy), "TRACK FULL"));
        for (unsigned n = 0; n < 3; ++n) {
            memcpy(bad, copy, sizeof bad);
            bad[n] ^= 0x100;
            CHECK(is(tr_full((IpTrackKeep)keep, s->records, s->copies, s->full, s->full_first, bad), n == 2 ? "TRACK FULL" : "TRACK COPY"));
        }
    }
    return 0;
}

int main(void)
{
    if (check_packer() || check_programs() || check_records() || check_verdicts() || check_full()) return 1;
    puts("ip_fixture_track: the packer unpacks, and each verdict has its name");
    return 0;
}
