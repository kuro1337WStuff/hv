/* Host test of firmware/ip_copying.h: nothing of the guest is read before every processor is out, the gate opens
 * again on every way, the time of a hold has its bound whatever is asked for, a stream of orders leaves the machine
 * half of its time, and an order that is refused or that an INIT ends leaves the last copy as it was. The rules and
 * the store are the real ones; the lock, the gate, the clock and the guest's memory are made here, and note what is
 * asked of them. VMCB offsets are written from AMD APM
 * vol. 2 (24593 Rev. 3.46), physical pp. 1244 and 1247-1250, and not taken from the headers.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_copying_test.c */
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_copy.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

/* ---- what ip_host.h, ip_processors.h and ip_breakpoint.h give it ---- */
#define IP_TRACK_OWN 0x2000
typedef struct { uint8_t vmcb[0x1000]; uint8_t sx; } IpCpu;
typedef struct {
    uint32_t cpus;
    struct { uint64_t hz; } clock;
    struct { uint64_t reach; } map;
    uint8_t *track;
} IpHv;
static struct { uint8_t track[IP_TRACK_OWN]; IpCopy copy; uint8_t behind[0x1000]; } block;
static IpHv board, *ip_hv = &board;
static IpCpu one;
static uint64_t ticks, each, slow; /* now; of a word that is read; of a closing */
static int held, closed, shown, wrong, leaves;
static char steps[32];
static uint64_t reads;

enum { Hz = 10000000 }; /* a tick is a unit of ip_clock.h */
#define __rdtsc() (ticks)
static uint64_t ip_clock_ticks(const void *clock, uint64_t units) { (void)clock; return units; }
static uint64_t ip_clock_deadline(const void *clock, uint64_t units) { (void)clock; return ticks + units; }
static int ip_clock_due(uint64_t end) { return (int64_t)(ticks - end) >= 0; }
static void step(char what) { const size_t n = strlen(steps); if (n + 1 < sizeof steps) steps[n] = what; }
static int ip_map_take(IpCpu *c, int quit)
{
    wrong += held || !quit;
    if (leaves) { c->sx = 1; return 0; }
    held = 1;
    step('t');
    return 1;
}
static void ip_map_close(IpCpu *c) { (void)c; wrong += !held || closed; closed = 1; ticks += slow; step('c'); }
static void ip_map_done(int changed) { wrong += !held || shown || changed; held = closed = 0; step('g'); }

/* Tables and a few pages, and behind them plain memory whose words are their addresses. */
enum { Ram = 0x200000, Pages = 16, Plain = 0x10000000, Device = 0x30000000 };
#define TOP ((uint64_t)Ram)
#define PAGE(n) (TOP + 0x1000ull * (n))
#define CODE UINT64_C(0x400000)
static uint64_t ram[Pages][512];
static struct { uint64_t at, value; unsigned page, word; } device; /* it writes a word before this read, from 1; 0: never */
static int ip_guest_word(IpCpu *c, uint64_t at, uint64_t *value)
{
    (void)c;
    wrong += !held || closed != (board.cpus > 1) || (at & 7);
    ticks += each;
    if (++reads == device.at) ram[device.page][device.word] = device.value;
    if (at >= Ram && at < PAGE(Pages)) *value = ram[(at - Ram) >> 12][at >> 3 & 511];
    else if (at >= Plain && at < Device) *value = at;
    else return 0;
    shown = 1;
    return 1;
}
static void ip_guest_done(IpCpu *c) { (void)c; shown = 0; }
#include "../../firmware/ip_copying.h"

static void put(unsigned at, uint64_t value) { memcpy(one.vmcb + at, &value, 8); }
static const IpCopyTold *fresh(uint32_t cpus)
{
    memset(&block, 0, sizeof block);
    memset(&one, 0, sizeof one);
    memset(ram, 0, sizeof ram);
    memset(steps, 0, sizeof steps);
    memset(&device, 0, sizeof device);
    board = (IpHv){.cpus = cpus, .clock = {Hz}, .map = {UINT64_C(1) << 32}, .track = block.track};
    ticks = 5000;
    each = slow = reads = 0;
    held = closed = shown = wrong = leaves = 0;
    put(0x4d0, 0x1d00);
    put(0x548, 0x20);
    put(0x558, 0x80010001);
    put(0x668, 0x0007040600070406);
    put(0x050, 1000);
    ram[0][0] = PAGE(1) | 7;
    ram[1][0] = PAGE(2) | 7;
    ram[2][2] = PAGE(3) | 7;
    ram[3][0] = PAGE(8) | 7;
    ram[3][1] = PAGE(9) | 7;       /* zeros */
    ram[3][2] = 0x123400;          /* not present */
    ram[3][3] = Device | 7;
    ram[3][4] = PAGE(8) | 5;       /* another address of the first */
    for (unsigned i = 0; i < 512; ++i) ram[8][i] = 7 * i;
    return &block.copy.told;
}
static const IpCopyRecord *record(uint64_t n) { return ip_copy_record(&block.copy, n); }
/** The machine has run for as long as it has to before the next hold. */
static void later(void) { if (!ip_clock_due(block.copy.again)) ticks = block.copy.again; }

static int check_process(void)
{
    for (uint32_t cpus = 1; cpus <= 2; ++cpus) {
        const IpCopyTold *t = fresh(cpus);
        slow = 300;
        each = 1;
        CHECK(!ip_copy_process(&one, TOP, 0, 0) && !one.sx && !wrong && !held && !shown && !strcmp(steps, cpus > 1 ? "tcg" : "tg"));
        CHECK(t->number == 1 && t->end == IpCopyDone && !t->next && !t->from && t->to == UINT64_C(1) << 47);
        CHECK(t->records == 5 && t->kept == 2 && t->zero == 1 && t->absent == 1 && t->refused == 1);
        CHECK(t->compared == 3 && !t->changing); /* what is not in memory, or no memory, is not read again */
        CHECK(!memcmp(ip_copy_page(&block.copy, 1), ram[8], 0x1000) && !memcmp(ip_copy_page(&block.copy, 2), ram[8], 0x1000));
        CHECK(record(1)->linear == CODE && record(1)->frame == PAGE(8) && record(1)->what == IpCopyKept);
        CHECK(record(2)->frame == PAGE(9) && record(2)->what == IpCopyZero && !record(2)->copy);
        CHECK(record(3)->entry == 0x123400 && record(3)->what == IpCopyAbsent);
        CHECK(record(4)->frame == Device && record(4)->what == IpCopyRefused && !record(4)->copy);
        CHECK(record(5)->linear == CODE + 0x4000 && record(5)->frame == PAGE(8) && record(5)->rights == (IpCopyU | IpCopyX));
        /* The clocks: the guest's TSC when all were out, the time until then, and all of it. */
        const uint64_t closing = cpus > 1 ? 300 : 0;
        CHECK(t->closing == closing && t->tsc == 5000 + closing + 1000 && t->hold == closing + reads && ticks == 5000 + t->hold);
        for (unsigned i = 0; i < sizeof block.track; ++i) CHECK(!block.track[i]); /* what the tracking has caught */
        for (unsigned i = 0; i < sizeof block.behind; ++i) CHECK(!block.behind[i]);
    }
    return 0;
}
/** A refusal costs nobody a hold, and the last copy is still there. */
static int check_refused(void)
{
    const IpCopyTold *t = fresh(2);
    CHECK(!ip_copy_process(&one, TOP, CODE, CODE + 0x1000) && t->records == 1);
    memset(steps, 0, sizeof steps);
    CHECK(is(ip_copy_process(&one, TOP, CODE + 1, CODE + 0x1000), "COPY RANGE") && is(ip_copy_process(&one, 0, 0, 0), "COPY ROOT"));
    CHECK(is(ip_copy_process(&one, TOP | 0x10, 0, 0), "COPY ROOT"));
    CHECK(is(ip_copy_frames(&one, Plain + 1, 1), "COPY RANGE") && is(ip_copy_frames(&one, Plain, 0), "COPY RANGE"));
    CHECK(is(ip_copy_frames(&one, UINT64_C(1) << 32, 1), "COPY RANGE") && is(ip_copy_frames(&one, 0xfffff000, 2), "COPY RANGE"));
    CHECK(is(ip_copy_frames(&one, 0, ~UINT64_C(0)), "COPY RANGE") && is(ip_copy_frames(&one, (UINT64_C(1) << 32) + 0x1000, 1), "COPY RANGE"));
    CHECK(is(ip_copy_process(&one, TOP, 0, 0), "COPY TOO SOON") && is(ip_copy_frames(&one, Plain, 1), "COPY TOO SOON"));
    CHECK(!steps[0] && t->number == 1 && t->records == 1);
    later();
    leaves = 1;
    CHECK(!ip_copy_process(&one, TOP, 0, 0) && one.sx);
    CHECK(!ip_copy_frames(&one, Plain, 1) && !steps[0] && t->number == 1 && t->records == 1 && !held && !wrong);
    return 0;
}
/** Between two holds the machine runs, at least as long as it stood still and never less than IP_COPY_PAUSE. */
static int check_pause(void)
{
    static const uint64_t closings[] = {0, 7 * IP_COPY_PAUSE};
    for (unsigned n = 0; n < 2; ++n) {
        const IpCopyTold *t = fresh(2);
        slow = closings[n];
        CHECK(!ip_copy_process(&one, TOP, 0, 0) && t->hold == closings[n]);
        const uint64_t open = ticks, wait = n ? t->hold : IP_COPY_PAUSE;
        ticks = open + wait - 1;
        CHECK(is(ip_copy_process(&one, TOP, 0, 0), "COPY TOO SOON") && is(ip_copy_frames(&one, Plain, 1), "COPY TOO SOON"));
        CHECK(ticks == open + wait - 1 && t->number == 1);
        ++ticks;
        CHECK(!ip_copy_frames(&one, Plain, 1) && t->number == 2 && !held && !wrong);
    }
    /* Somebody who orders again and again, the longest holds there are. */
    (void)fresh(4);
    const uint64_t begin = ticks;
    uint64_t stood = 0, most = 0, made = 0;
    each = 3;
    slow = 2000;
    for (unsigned n = 0; n < 200000; ++n, ticks += 100) {
        const uint64_t before = ticks;
        const char *why = n & 1 ? ip_copy_process(&one, TOP, UINT64_C(1) << 39, UINT64_C(1) << 47) : ip_copy_frames(&one, Plain, 0x2000);
        CHECK(!why || (is(why, "COPY TOO SOON") && ticks == before));
        if (why) continue;
        ++made;
        stood += ticks - before;
        if (ticks - before > most) most = ticks - before;
    }
    CHECK(made > 10 && most > IP_COPY_HOLD && 2 * stood <= ticks - begin + most);
    return 0;
}
/** A machine on which each word takes long, or a process without end. */
static int check_time(void)
{
    const IpCopyTold *t = fresh(4);
    uint64_t from = 0, kept = 0, parts = 0;
    each = 200;
    slow = 9 * IP_COPY_HOLD; /* the others come late: that is no time of the work */
    do {
        later();
        const uint64_t begin = ticks;
        CHECK(!ip_copy_process(&one, TOP, from, UINT64_C(1) << 47) && !held && !wrong);
        CHECK(t->closing == slow && t->hold == ticks - begin && t->hold - t->closing < IP_COPY_HOLD + 600 * each);
        CHECK(t->end == (t->next ? IpCopyTime : IpCopyDone) && (!t->next || t->next > from));
        kept += t->kept;
        from = t->next;
    } while (from && ++parts < 10000);
    CHECK(!from && parts && parts < 8 && kept == 2); /* few: each had half of the time for its first read */
    /* 2^27 empty entries by three tables */
    for (unsigned i = 0; i < 512; ++i) {
        ram[4][i] = PAGE(5) | 7;
        ram[5][i] = PAGE(6) | 7;
    }
    ram[0][1] = PAGE(4) | 7;
    each = slow = 1;
    later();
    CHECK(!ip_copy_process(&one, TOP, UINT64_C(1) << 39, UINT64_C(1) << 40) && t->end == IpCopyTime && !t->records);
    CHECK(t->next > UINT64_C(1) << 39 && t->hold < IP_COPY_HOLD + 1200);
    later();
    CHECK(!ip_copy_frames(&one, Plain, 0x2000) && t->end == IpCopyTime && t->next == Plain + (t->kept << 12) && t->hold < IP_COPY_HOLD + 1200);
    return 0;
}
/** The list is full, and what comes next is a page, an entry without one, or a table that cannot be read. */
static int check_list(void)
{
    static const uint64_t last[] = {PAGE(3) | 7, (Plain + 0x10000) | 7, Device | 7};
    const uint64_t from = UINT64_C(2) << 39, full = from + (UINT64_C(16) << 21), to = full + (UINT64_C(1) << 21);
    for (unsigned n = 0; n < 3; ++n) {
        const IpCopyTold *t = fresh(2);
        ram[0][2] = PAGE(4) | 7;
        ram[4][0] = PAGE(5) | 7;
        for (unsigned i = 0; i < 16; ++i) ram[5][i] = (Plain + 0x1000ull * i) | 7; /* each word another entry, not present */
        ram[5][16] = last[n];
        CHECK(!ip_copy_process(&one, TOP, from, to) && t->end == IpCopyListFull && t->next == full && !held && !wrong);
        CHECK(t->records == IpCopyRecords && t->absent == IpCopyRecords && !t->kept && !t->refused);
        later();
        CHECK(!ip_copy_process(&one, TOP, full, to) && t->end == IpCopyDone && t->records);
    }
    return 0;
}
/** A device writes during the hold. Two pages, the second one all zeros: reads 1 to 1024, and once more up to 2048. */
static int check_devices(void)
{
    /* into a page behind its first read: it has the mark, and the store has what is there now */
    const IpCopyTold *t = fresh(2);
    device.at = 600; device.page = 8; device.word = 5; device.value = 4711;
    CHECK(!ip_copy_frames(&one, PAGE(8), 2) && t->end == IpCopyDone && t->compared == 2 && t->changing == 1 && reads == 2048);
    CHECK(record(1)->changing == 1 && !record(2)->changing && record(1)->copy == 1 && t->kept == 1 && t->zero == 1);
    CHECK(((const uint64_t *)ip_copy_page(&block.copy, 1))[5] == 4711 && !memcmp(ip_copy_page(&block.copy, 1), ram[8], 0x1000));
    /* the next copy has no mark of this one */
    later();
    CHECK(!ip_copy_frames(&one, PAGE(8), 2) && t->compared == 2 && !t->changing && !record(1)->changing && !wrong && !held);

    /* into one that was all zeros, which is not in the store: the mark alone */
    t = fresh(2);
    device.at = 1030; device.page = 9; device.word = 511; device.value = 1;
    CHECK(!ip_copy_frames(&one, PAGE(8), 2) && t->compared == 2 && t->changing == 1 && !record(1)->changing);
    CHECK(record(2)->changing == 1 && record(2)->what == IpCopyZero && !record(2)->copy && t->kept == 1);

    /* behind the second read of this word: the copy is the page as it was between the two reads, and that is true */
    t = fresh(2);
    device.at = 1030; device.page = 8; device.word = 3; device.value = 4711;
    CHECK(!ip_copy_frames(&one, PAGE(8), 2) && t->compared == 2 && !t->changing && !record(1)->changing);
    CHECK(((const uint64_t *)ip_copy_page(&block.copy, 1))[3] == 21 && ram[8][3] == 4711);

    /* also in a copy of a process, whose first page is there by two addresses: both have the mark */
    t = fresh(1);
    CHECK(!ip_copy_process(&one, TOP, CODE, CODE + 0x5000) && t->compared == 3 && !t->changing);
    const uint64_t first = reads - 3 * 512;
    t = fresh(1);
    device.at = first + 1; device.page = 8; device.word = 9; device.value = 4711;
    CHECK(!ip_copy_process(&one, TOP, CODE, CODE + 0x5000) && t->compared == 3 && t->changing == 2 && t->records == 5);
    CHECK(record(1)->changing && !record(2)->changing && !record(3)->changing && !record(4)->changing && record(5)->changing && !wrong);

    /* Each page takes a fifth of the time: three are read in the first half, and two of them again. The header tells. */
    t = fresh(2);
    each = IP_COPY_HOLD / 5 / 512 + 1;
    CHECK(!ip_copy_frames(&one, Plain, 9) && t->end == IpCopyTime && t->kept == 3 && t->next == Plain + 0x3000);
    CHECK(t->compared == 2 && !t->changing && t->hold < IP_COPY_HOLD + 600 * each && !wrong);
    return 0;
}
static int check_frames(void)
{
    const IpCopyTold *t = fresh(2);
    CHECK(!ip_copy_frames(&one, PAGE(8), 2) && !strcmp(steps, "tcg") && t->end == IpCopyDone && !t->process && t->records == 2);
    CHECK(record(1)->linear == PAGE(8) && record(1)->frame == PAGE(8) && !record(1)->entry && !record(1)->rights && record(1)->shift == 12);
    CHECK(record(2)->what == IpCopyZero && !memcmp(ip_copy_page(&block.copy, 1), ram[8], 0x1000));
    later();
    CHECK(!ip_copy_frames(&one, Device, 3) && t->records == 1 && record(1)->pages == 3 && record(1)->what == IpCopyRefused);
    CHECK(t->moved == ~UINT64_C(0)); /* frames have no top table, also behind other frames */
    later();
    CHECK(!ip_copy_frames(&one, 0xfffff000, 1) && t->end == IpCopyDone && t->refused == 1); /* the last of all */
    later();
    /* More than the store has room for: as many as it has, and where to go on. */
    CHECK(!ip_copy_frames(&one, Plain, IpCopyPages + 1) && t->end == IpCopyFull && t->kept == IpCopyPages && !held && !wrong);
    CHECK(t->next == Plain + 0x1000ull * IpCopyPages && *(const uint64_t *)ip_copy_page(&block.copy, IpCopyPages) == t->next - 0x1000);
    later();
    CHECK(!ip_copy_frames(&one, t->next, 1) && t->end == IpCopyDone && t->kept == 1);
    return 0;
}

int main(void)
{
    if (check_process() || check_refused() || check_pause() || check_time() || check_list() || check_devices() || check_frames()) return 1;
    puts("ip_copying_test: ok");
    return 0;
}
