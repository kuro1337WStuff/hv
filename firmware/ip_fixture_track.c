/** @file The guest of ip_fixture_track.h: a packer in a watched process on every processor, beneath the
 * in-place hypervisor only.
 *
 * Processor 0 gives the orders, compares what was caught with what it knows itself, and prints; another
 * one prints only when it fails. */
#ifndef HV_NPT_HOST_TYPES /* its host test has no EDK II */
#include <Uefi.h>
#endif
#include "hv_config.h"
#include "ip_fixture_blocks.h"
#include "ip_fixture_nvme.h"
#include "ip_fixture_track.h"
#include "ip_view.h" /* IpViewSeen */

/** What a processor does next. */
typedef enum {
    TrGoCount = 1, /**< the packer TrRounds times in each process, and count the exits */
    TrGoUnpack,    /**< once in each */
    TrGoWriter,    /**< a layer through the other address, in the watched one */
    TrGoWrite,     /**< a layer into the page of the next processor, from the process of the fixture */
    TrGoTarget,    /**< run what is there */
    TrGoSelf,      /**< the loop that writes into itself, with interrupts */
    TrGoLater,     /**< two layers into another page with that loop, behind more than TrManyOpens openings */
    TrGoShut,      /**< the loop at CPL 0 without interrupts */
    TrGoTicks,     /**< take interrupts in the process of the fixture for TrShutMs */
    TrGoBack,      /**< write the page TrBrought with an operand that is not the device's, and run it */
    TrGoFound,     /**< run something else in the watched process until the device's write is found, then that page */
    TrGoHot        /**< write and run until tracking ends, for TrHotMs at most */
} TrGo;
/** One processor, at the start of its block. */
typedef struct {
    DlHead head;
    uint64_t stack[8];                              /**< of the programs: tr_fill() calls */
    volatile uint64_t passes, mark, until;          /**< TrPlaces */
    volatile uint64_t first, count, code, sum;
    volatile uint64_t ticks;
    uint64_t exits, in, out, time;                  /**< of TrGoCount; `time` of TrGoHot too */
    uint64_t runs;                                  /**< of TrGoHot */
    volatile uint32_t again;                        /**< the timer goes on */
    volatile uint32_t go;                           /**< TrGo; 0 again when it is done */
} TrCpu;
_Static_assert(sizeof(TrCpu) <= DlIdtAt, "the IDT has a page of its own");
_Static_assert(offsetof(TrCpu, head) == 0, "ip_fixture_delivery.asm finds the head at the start of the block");

static const TrPlaces places = {offsetof(TrCpu, passes), offsetof(TrCpu, mark), offsetof(TrCpu, until), offsetof(TrCpu, first),
                                offsetof(TrCpu, count), offsetof(TrCpu, code), offsetof(TrCpu, sum)};
static const DlKind tr_flags[2] = {{.flags = 0}, {.flags = DlIf}};
static uint64_t base, region, own, hz; /* the blocks; the region of TrPages; the fixture's top table */
static uint32_t cpus;
static uint32_t brought; /* the operand that the device writes: the last bytes of its data */
static const char *part;

static TrCpu *cpu_of(uint32_t index) { return (TrCpu *)dl_block(base, index + 1); }
static uint64_t frame_of(unsigned process, uint32_t cpu, unsigned page) { return region + 0x1000 * (uint64_t)tr_page(process, cpu, page); }
static uint64_t top_of(unsigned process) { return region + 0x1000 * (uint64_t)TrTables * process; }
static uint64_t spare(TrSparePage page) { return region + 0x1000 * (uint64_t)(TrSpare + page); }

static uint64_t told(IpTrackTell what, uint64_t which, uint64_t word) { return ip_call(IpCallTold, what, which, word, 0); }
#define SEEN(field) told(IpTrackTellSeen, 0, offsetof(IpTrackSeen, field) / 8)
/** IpTrackOver of the tracking that is on or was the last one. */
static uint64_t over(void) { return told(IpTrackTellNow, 2, 0); }
/** What is known of a page: openings, and its state. */
static uint64_t opens_of(uint64_t frame)
{
    const uint64_t both = told(IpTrackTellFrame, frame, offsetof(IpTrackFrame, opens) / 8);
    return both == ~UINT64_C(0) ? 0 : both & 0xffffffffu;
}
static unsigned state_of(uint64_t frame)
{
    return told(IpTrackTellFrame, frame, offsetof(IpTrackFrame, state) / 8) >> 8 * (offsetof(IpTrackFrame, state) % 8) & 0xff;
}
/** Ticks of the TSC in units of 100 ns. */
static uint64_t units(uint64_t ticks) { return ticks / (hz / 10000) * 1000; }

/** The first processor to fail stops the machine; its line does not mix with that of another. */
__declspec(noreturn) static void fail(uint32_t cpu, const char *name, uint64_t a, uint64_t b)
{
    static volatile long failed;
    if (_InterlockedExchange(&failed, 1)) for (;;) { _disable(); __halt(); }
    ip_say("IP:TRACK:FAIL:PART="); ip_say(part); field(":CPU=", cpu); field(":A=", a); field(":B=", b);
    field(":OVER=", over()); field(":RECORDS=", SEEN(records)); field(":OPENED=", SEEN(opened)); field(":STALE=", SEEN(stale));
    ip_say("\r\n");
    stop(name);
}

/* ---- on each processor ---- */
void dl_trap(DlTrap *t)
{
    TrCpu *me = (TrCpu *)((uint64_t)t & ~(uint64_t)(DlCpuBytes - 1));
    if (t->vector != DlVector) fail(me->head.index, "TRACK TRAP", t->vector, t->rip);
    ++me->ticks;
    if (me->again) apic_write(0x380, 20000);
    apic_write(0xb0, 0);
}
/** Run code in the process whose table is in CR3. */
static void enter(TrCpu *me, uint64_t start, int kernel)
{
    uint64_t frame[5];
    dl_enter_frame(frame, &tr_flags[me->again], kernel ? DlKernel : DlUser, start, (uint64_t)(me->stack + 8));
    dl_go(&me->head, frame);
}
/** Run a page of the watched process or of the other one, up to the last layer. */
static void visit(TrCpu *me, unsigned process, unsigned page, uint64_t passes, unsigned mark)
{
    me->passes = me->mark = 0;
    __writecr3(top_of(process));
    enter(me, tr_linear(me->head.index, page), 0);
    __writecr3(own);
    if (me->passes != passes || me->mark != mark) fail(me->head.index, "TRACK PROGRAM", me->passes, me->mark);
}
static void unpack(TrCpu *me, unsigned process) { visit(me, process, TrStub, 4, TrLayer3); }

static void count(TrCpu *me)
{
    const uint64_t in = ip_call(IpCallSeen, offsetof(IpViewSeen, in) / 8, 0, 0, 0);
    const uint64_t out = ip_call(IpCallSeen, offsetof(IpViewSeen, out) / 8, 0, 0, 0);
    const uint64_t begin = ask(IpAskClock), before = ask(IpAskExits);
    for (unsigned round = 0; round < TrRounds; ++round) {
        unpack(me, TrWatched);
        unpack(me, TrUnwatched);
    }
    me->exits = ask(IpAskExits) - before - 1; /* the question is one */
    me->time = ask(IpAskClock) - begin;
    me->in = ip_call(IpCallSeen, offsetof(IpViewSeen, in) / 8, 0, 0, 0) - in;
    me->out = ip_call(IpCallSeen, offsetof(IpViewSeen, out) / 8, 0, 0, 0) - out;
}
/** Run tr_loop() for a time.
 * @param ticks 1: the timer of the processor interrupts it again and again. */
static void loop(TrCpu *me, uint64_t top, uint64_t start, int kernel, int ticks, uint64_t length)
{
    me->again = (uint32_t)ticks;
    if (ticks) {
        apic_write(0xf0, 0x100 | SgSpurious);
        apic_write(0x3e0, 0xb);
        apic_write(0x320, DlVector);
        apic_write(0x380, 20000);
    }
    me->until = __rdtsc() + hz / 1000 * length;
    __writecr3(top);
    enter(me, start, kernel);
    __writecr3(own);
    if (!ticks) return;
    apic_write(0x320, 0x10000 | DlVector);
    /* One may have come behind the loop: let it in. */
    uint64_t frame[5];
    me->until = 0;
    dl_enter_frame(frame, &tr_flags[1], DlKernel, frame_of(TrUnwatched, me->head.index, TrIdle), (uint64_t)(me->stack + 8));
    me->again = 0;
    dl_go(&me->head, frame);
}
/** Wait until a page is closed. Each question is an exit, at which one that is due is closed. */
static void closed(uint32_t index, uint64_t frame)
{
    for (const uint64_t begin = ask(IpAskClock); state_of(frame) == IpTrackOpen; wait_us(50))
        if (ask(IpAskClock) - begin > ms(5000)) fail(index, "TRACK OPEN LONG", frame, 0);
}
static void later(TrCpu *me)
{
    const uint32_t index = me->head.index;
    const uint64_t frame = frame_of(TrWatched, index, TrOften);
    for (unsigned n = 0; opens_of(frame) <= TrManyOpens; ++n) {
        if (n == TrMoreRounds) fail(index, "TRACK NOT OPENED", opens_of(frame), n);
        loop(me, top_of(TrWatched), tr_linear(index, TrOften), 0, 1, TrSelfMs);
    }
    closed(index, frame);
    unpack(me, TrWatched); /* the last fault is at another page now, so the loop needs both rights anew: */
    loop(me, top_of(TrWatched), tr_linear(index, TrOften), 0, 0, 1); /* first to run, and then to write */
    tr_content((uint8_t *)frame, TrHidden, index, &places);
    closed(index, frame);
    visit(me, TrWatched, TrOften, 1, TrHidden); /* the other half of a pair: the page is opened at once */
    closed(index, frame);
    tr_content((uint8_t *)frame, TrLater, index, &places);
    visit(me, TrWatched, TrOften, 1, TrLater);
}
/** Run the page TrBrought: it has to meet this operand. */
static void meet(TrCpu *me, uint32_t operand)
{
    me->sum = 0;
    visit(me, TrWatched, TrLead, 1, TrBroughtRan);
    if (me->sum != operand) fail(me->head.index, "TRACK PROGRAM", me->sum, operand);
}
static void back(TrCpu *me)
{
    tr_brought((uint8_t *)frame_of(TrWatched, me->head.index, TrBrought), ~brought, me->head.index, &places);
    meet(me, ~brought);
}
static void found(TrCpu *me)
{
    const uint32_t index = me->head.index;
    const uint64_t frame = frame_of(TrWatched, index, TrBrought);
    for (unsigned n = 0; state_of(frame) == IpTrackRun && n < TrLookRounds; ++n)
        loop(me, top_of(TrWatched), tr_linear(index, TrIdle), 0, 1, TrLookMs);
    meet(me, brought); /* if it was not found, that shows in the records */
}
/** This processor runs so many pages in the watched process, and they return code and so on. CR3 has that one.
 * @param page the first one, of TR_FULL. */
static void fill(TrCpu *me, uint64_t page, uint64_t number, uint64_t pages)
{
    me->first = TR_FULL + 0x1000 * page;
    me->count = pages;
    me->code = tr_return(number);
    me->sum = 0;
    enter(me, tr_linear(me->head.index, TrFill), 0);
    if (me->sum != pages * (2 * number + pages - 1) / 2) fail(me->head.index, "TRACK PROGRAM", me->sum, number);
}
static void hot(TrCpu *me)
{
    const uint64_t begin = ask(IpAskClock);
    me->runs = 0;
    __writecr3(top_of(TrWatched));
    while ((me->time = ask(IpAskClock) - begin) < ms(TrHotMs) && !over()) {
        fill(me, (uint64_t)me->head.index * TrHotPages, 1 + me->runs % 0x1000000, TrHotPages);
        me->runs += TrHotPages;
    }
    __writecr3(own);
}
static void step(TrCpu *me, TrGo what)
{
    const uint32_t index = me->head.index, next = (index + 1) % cpus;
    switch (what) {
    case TrGoCount: count(me); break;
    case TrGoUnpack: unpack(me, TrWatched); unpack(me, TrUnwatched); break;
    case TrGoWriter: visit(me, TrWatched, TrWriter, 2, TrMore); break;
    case TrGoWrite: tr_content((uint8_t *)frame_of(TrWatched, next, TrTarget), TrForeign, next, &places); break;
    case TrGoTarget: visit(me, TrWatched, TrTarget, 1, TrForeign); break;
    case TrGoSelf: loop(me, top_of(TrWatched), tr_linear(index, TrSelf), 0, 1, TrSelfMs); break;
    case TrGoLater: later(me); break;
    case TrGoHot: hot(me); break;
    case TrGoShut: loop(me, top_of(TrWatched), tr_linear(index, TrSelf), 1, 0, TrShutMs); break;
    case TrGoTicks: loop(me, own, frame_of(TrUnwatched, index, TrIdle), 1, 1, TrShutMs + 500); break;
    case TrGoBack: back(me); break;
    case TrGoFound: found(me); break;
    }
}
void dl_main(DlHead *head)
{
    TrCpu *me = (TrCpu *)head;
    sg_load(head->gdtr, head->idtr, IpSelTss);
    head->here = 1;
    for (;;) {
        while (!me->go) _mm_pause();
        step(me, (TrGo)me->go);
        me->go = 0;
    }
}

/* ---- on processor 0 ---- */
/** All do it at the same time, or processor 0 one thing and the others another. */
static void all(TrGo first, TrGo others)
{
    for (uint32_t i = 1; i < cpus; ++i) cpu_of(i)->go = (uint32_t)others;
    step(cpu_of(0), first);
    for (uint32_t i = 1; i < cpus; ++i)
        for (const uint64_t begin = ask(IpAskClock); cpu_of(i)->go; wait_us(50))
            if (ask(IpAskClock) - begin > ms(60000)) fail(i, "TRACK STUCK", cpu_of(i)->go, 0);
}
/** Tracking is off. @param watch 1: but the process is watched. */
static void check_count(const char *name, int watch)
{
    uint64_t sum[3] = {0, 0, 0};
    part = name;
    all(TrGoCount, TrGoCount);
    for (uint32_t i = 0; i < cpus; ++i) {
        const TrCpu *c = cpu_of(i);
        const char *why = tr_exits(watch, c->exits, c->in, c->out, TrRounds);
        if (why) fail(i, why, c->exits, c->in);
        sum[0] += c->exits; sum[1] += c->in; sum[2] += c->out;
    }
    ip_say("IP:TRACK:"); ip_say(name); field(":EXITS=", sum[0]); field(":IN=", sum[1]); field(":OUT=", sum[2]);
    field(":TIME=", cpu_of(0)->time); ip_say("\r\n");
}

/** Compare a copy with the content that it has to be.
 * @return 512, or the first quadword that is another one. */
static unsigned differs(uint32_t cpu, uint64_t number, unsigned content)
{
    static uint64_t want[512];
    unsigned i = 0;
    tr_content((uint8_t *)want, content, cpu, &places);
    while (i < 512 && told(IpTrackTellCopy, number, i) == want[i]) ++i;
    return i;
}
/** One record, a quadword at a time. */
static void get_record(uint64_t number, IpTrackRecord *r)
{
    for (unsigned i = 0; i < sizeof *r / 8; ++i) ((volatile uint64_t *)r)[i] = told(IpTrackTellRecord, number, i);
}
static void check_copy(uint32_t cpu, uint64_t number, unsigned content)
{
    const unsigned at = differs(cpu, number, content);
    if (at != 512) fail(cpu, "TRACK COPY", number, at);
}
/** Compare all that was caught so far with tr_caught[].
 * @param count how many of those have to be there from each processor. */
static void check_caught(const char *name, unsigned count)
{
    static IpTrackRecord r;
    static uint64_t copies[TrWriterCode + 1];
    const uint64_t records = SEEN(records);
    const char *why = tr_on(over());
    part = name;
    if (why) fail(0, why, records, 0);
    for (uint32_t cpu = 0; cpu < cpus; ++cpu) {
        unsigned got = 0;
        for (unsigned i = 0; i <= TrWriterCode; ++i) ((volatile uint64_t *)copies)[i] = 0;
        for (uint64_t n = 1; n <= records; ++n) {
            get_record(n, &r);
            if (r.frame < frame_of(TrWatched, cpu, 0) || r.frame > frame_of(TrWatched, cpu, TrEach - 1)) continue;
            if (got < count) {
                const TrCaught *want = &tr_caught[got];
                why = tr_record(&r, want, cpu, frame_of(TrWatched, cpu, want->page), top_of(TrWatched), copies);
                if (why) fail(cpu, why, n, got);
                if (want->stored == IpTrackKept) check_copy(cpu, r.copy, want->content);
            }
            ++got;
        }
        why = tr_count(got, count);
        if (why) fail(cpu, why, got, count);
    }
    why = tr_count(records, (uint64_t)count * cpus); /* nothing from anybody else */
    if (why) fail(0, why, records, count);
    ip_say("IP:TRACK:"); ip_say(name); field(":RECORDS=", records); field(":COPIES=", SEEN(copies)); field(":KERNEL=", SEEN(kernel));
    field(":WRITTEN=", SEEN(written)); field(":OUTSIDE=", SEEN(outside)); field(":OPENED=", SEEN(opened));
    field(":PAGES=", told(IpTrackTellNow, 3, 0)); ip_say("\r\n");
}

/** What is known of the pages that write into themselves.
 * @param many processors that had one. */
static void check_opened(const char *name, uint32_t many, int kernel, uint64_t length)
{
    uint64_t opens = 0, changed = 0, longest = 0;
    part = name;
    const char *why = tr_on(over());
    if (why) fail(0, why, 0, 0);
    for (uint32_t i = 0; i < many; ++i) {
        const uint64_t frame = frame_of(TrWatched, i, TrSelf), both = told(IpTrackTellFrame, frame, offsetof(IpTrackFrame, opens) / 8);
        const uint64_t most = units(told(IpTrackTellFrame, frame, offsetof(IpTrackFrame, longest) / 8));
        if (both == ~UINT64_C(0)) fail(i, "TRACK NOT OPENED", frame, 0);
        why = tr_opened(both & 0xffffffffu, both >> 32, most, kernel, kernel && cpus == 1, ms(length));
        if (why) fail(i, why, both, most);
        opens += both & 0xffffffffu;
        changed += both >> 32;
        if (most > longest) longest = most;
    }
    ip_say("IP:TRACK:"); ip_say(name); field(":OPENED=", opens); field(":CHANGED=", changed); field(":LONGEST=", longest);
    field(":SPIN=", ms(length)); ip_say("\r\n");
}

/** The layers TrHidden and TrLater of each processor: the store has them once. */
static void check_later(void)
{
    uint64_t opens = 0, layers = 0, inside = 0;
    part = "LATER";
    const uint64_t records = SEEN(records);
    const char *why = tr_on(over());
    if (why) fail(0, why, records, 0);
    for (uint32_t cpu = 0; cpu < cpus; ++cpu) {
        const uint64_t frame = frame_of(TrWatched, cpu, TrOften);
        for (unsigned layer = TrHidden; layer <= TrLater; ++layer) {
            uint64_t got = 0;
            for (uint64_t n = 1; n <= records; ++n) {
                if (told(IpTrackTellRecord, n, offsetof(IpTrackRecord, frame) / 8) != frame ||
                    differs(cpu, told(IpTrackTellRecord, n, offsetof(IpTrackRecord, copy) / 8) >> 32, layer) != 512) continue;
                ++got;
                inside += (told(IpTrackTellRecord, n, offsetof(IpTrackRecord, why) / 8) >> 32 & 0xff) == IpTrackClosed;
            }
            why = tr_count(got, 1);
            if (why) fail(cpu, why, layer, opens_of(frame));
            layers += got;
        }
        opens += opens_of(frame);
    }
    field("IP:TRACK:LATER:LAYERS=", layers); field(":INSIDE=", inside); field(":OPENED=", opens); ip_say("\r\n");
}
/** The device writes over the operand of each processor. All others are in the process of the fixture, where nobody
 * compares pages. So the page is in state Run still, which no write of a processor leaves behind. */
static void bring(NvController *n)
{
    for (uint32_t i = 0; i < cpus; ++i) {
        const uint64_t frame = frame_of(TrWatched, i, TrBrought);
        const char *why = nv_identify(n, spare(TrHead) + 4, frame);
        if (why) fail(i, why, NV_READ32(n, NvStatus), 0);
        const uint32_t got = *(const volatile uint32_t *)frame;
        if (got != brought || state_of(frame) != IpTrackRun) fail(i, "TRACK DEVICE", got, state_of(frame));
    }
}
static void check_device(void)
{
    static NvController n;
    static IpTrackRecord r;
    static uint64_t want[512];
    part = "DEVICE";
    const uint32_t place = nv_find();
    const uint64_t registers = place == NV_NOWHERE ? 0 : nv_registers(place);
    if (!registers) fail(0, "TRACK NO CONTROLLER", place, 0);
    /* PWT and PCD select PA3, which is UC after a reset (24593 Rev. 3.46, physical p. 693) unless the firmware has
     * written another type there (p. 692). With nested paging that stays UC whatever the nested entry says, and is
     * CD where an MTRR has another type (tables 15-19 and 15-20, p. 1040). Neither is cacheable (pp. 660, 661). */
    volatile uint64_t *table = (volatile uint64_t *)spare(TrMaps);
    table[0] = (spare(TrMaps) + 0x1000) | 3;
    table[512] = (spare(TrMaps) + 0x2000) | 3;
    for (unsigned i = 0; i < NvPages; ++i) table[1024 + i] = (registers + 0x1000 * (uint64_t)i) | 0x1b;
    ((volatile uint64_t *)own)[TrRegisters] = spare(TrMaps) | 3;
    __writecr3(own);
    const char *why = nv_start(&n, place, (uint64_t)TrRegisters << 39, spare(TrQueues));
    if (!why) why = nv_identify(&n, spare(TrPlain), 0);
    if (why) fail(0, why, place, NV_READ32(&n, NvStatus));
    brought = *(const volatile uint32_t *)(spare(TrPlain) + 0xffc);

    for (uint32_t i = 0; i < cpus; ++i) tr_lead((uint8_t *)frame_of(TrWatched, i, TrLead), &places);
    ip_call(IpCallTrack, IpTrackKeepFirst, 0, 0, 0);
    all(TrGoBack, TrGoBack);
    bring(&n);
    all(TrGoFound, TrGoFound);
    all(TrGoBack, TrGoBack);
    bring(&n);
    all(TrGoBack, TrGoBack);
    bring(&n);
    why = nv_stop(&n); /* before anything is judged, as a stop there would leave it enabled */
    if (why) fail(0, why, place, 0);
    why = tr_on(over());
    if (why) fail(0, why, 0, 0);
    ip_call(IpCallTrack, 0, 0, 0, 0);

    const uint64_t records = SEEN(records), left = SEEN(left);
    if (left) fail(0, "TRACK LEFT", left, records); /* the end had no time for them: no write was missed */
    uint64_t sum = 0;
    for (uint32_t cpu = 0; cpu < cpus; ++cpu) {
        const uint64_t frame = frame_of(TrWatched, cpu, TrBrought);
        uint64_t copies[2];
        unsigned got = 0;
        copies[0] = copies[1] = 0;
        /* How many first: behind a write that nobody saw, each record would be compared with that of another run. */
        for (uint64_t k = 1; k <= records; ++k) got += told(IpTrackTellRecord, k, offsetof(IpTrackRecord, frame) / 8) == frame;
        why = tr_count(got, TrDevicesEnd);
        if (why) fail(cpu, why, got, left);
        sum += got;
        got = 0;
        for (uint64_t k = 1; k <= records; ++k) {
            if (told(IpTrackTellRecord, k, offsetof(IpTrackRecord, frame) / 8) != frame) continue;
            const TrCaught *is = &tr_devices[got];
            get_record(k, &r);
            why = tr_device(&r, is, cpu, frame, top_of(TrWatched), copies);
            if (why) fail(cpu, why, k, got);
            tr_brought((uint8_t *)want, is->content ? brought : ~brought, cpu, &places);
            for (unsigned i = 0; i < 512 && is->stored == IpTrackKept; ++i)
                if (told(IpTrackTellCopy, r.copy, i) != want[i]) fail(cpu, "TRACK COPY", r.copy, i);
            ++got;
        }
    }
    why = tr_count(SEEN(device), (uint64_t)TrDevicesFound * cpus);
    if (why) fail(0, why, SEEN(device), records);
    ip_say("IP:TRACK:DEVICE"); field(":RECORDS=", sum); field(":FOUND=", SEEN(device)); field(":COMPARED=", SEEN(compared));
    field(":LEFT=", left); field(":GAP=", units(SEEN(gap))); field(":VERSION=", NV_READ32(&n, NvVersion)); ip_say("\r\n");
}
static void check_full(IpTrackKeep keep)
{
    uint64_t copy[3];
    part = "FULL";
    ip_call(IpCallTrack, keep, 0, 0, 0);
    __writecr3(top_of(TrWatched));
    fill(cpu_of(0), 0, 1, TrFullPages);
    fill(cpu_of(0), 0, TrFullPages + 1, TrFullRuns - TrFullPages);
    __writecr3(own);
    for (unsigned n = 0; n < 3; ++n) copy[n] = told(IpTrackTellCopy, tr_full_ask(keep, n), 0);
    const uint64_t records = SEEN(records), copies = SEEN(copies), full = SEEN(full), first = SEEN(full_first);
    const char *why = tr_on(over());
    if (!why) why = tr_full(keep, records, copies, full, first, copy);
    if (why) fail(0, why, copies, full);
    ip_call(IpCallTrack, 0, 0, 0, 0);
    field("IP:TRACK:FULL:KEEP=", keep); field(":RECORDS=", records); field(":COPIES=", copies); field(":FULL=", full);
    field(":FIRST=", first); ip_say("\r\n");
}
static void check_hot(void)
{
    uint64_t runs = 0;
    part = "HOT";
    ip_call(IpCallTrack, IpTrackKeepLast, 0, 0, 0);
    all(TrGoHot, TrGoHot);
    for (uint32_t i = 0; i < cpus; ++i) runs += cpu_of(i)->runs;
    const uint64_t end = over(), spent = units(SEEN(spent)), time = cpu_of(0)->time;
    const char *why = tr_hot(end, spent, time);
    if (why) fail(0, why, spent, time);
    if (!end) ip_call(IpCallTrack, 0, 0, 0, 0);
    field("IP:TRACK:HOT:OVER=", end); field(":RUNS=", runs); field(":SPENT=", spent); field(":TIME=", time); ip_say("\r\n");
}

void ip_fixture_track(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint8_t gdtr[16], idtr[16];
    base = with->memory;
    cpus = with->cpus;
    part = "START";
    /* Region 0 may begin inside the last block. */
    region = sg_region_at(base, cpus, 1);
    const uint64_t full = sg_region_at(base, cpus, 2);
    if (!tr_fits(cpus) || dl_block(base, cpus + 1) > region || full + SgRegionBytes > base + with->memory_bytes) stop("TRACK MEMORY");
    dl_prepare(&cpu_of(0)->head, 0);
    dl_user_pages(dl_block(base, 0), (uint64_t)(cpus + 1) * DlCpuBytes);
    own = __readcr3() & IP_CR3_BASE;
    __stosq((unsigned long long *)region, 0, TrRegion * 0x1000 / 8);
    __stosq((unsigned long long *)full, 0, SgRegionBytes / 8);
    for (unsigned p = 0; p < TrProcesses; ++p) {
        tr_tables((uint64_t *)region, region, (const uint64_t *)own, p, cpus, full);
        for (uint32_t i = 0; i < cpus; ++i) {
            tr_content((uint8_t *)frame_of(p, i, TrStub), TrStubCode, i, &places);
            for (unsigned n = 0; n < 3; ++n) tr_pack((uint8_t *)frame_of(p, i, TrPacked + n), TrLayer1 + n, i, &places);
            tr_pack((uint8_t *)frame_of(p, i, TrPackedMore), TrMore, i, &places);
            tr_content((uint8_t *)frame_of(p, i, TrWriter), TrWriterCode, i, &places);
            tr_loop((uint8_t *)frame_of(p, i, TrSelf), 1, places.until);
            tr_loop((uint8_t *)frame_of(p, i, TrOften), 1, places.until);
            tr_loop((uint8_t *)frame_of(p, i, TrIdle), 0, places.until);
            tr_fill((uint8_t *)frame_of(p, i, TrFill), &places);
        }
    }
    uint64_t begin = ask(IpAskClock), ticks = __rdtsc();
    wait_us(20000);
    ticks = __rdtsc() - ticks;
    hz = ticks * IP_CLOCK_UNITS_PER_SECOND / (ask(IpAskClock) - begin);
    if (hz < 1000000) stop("TRACK MEMORY");
    dl_start(with, send, "TRACK NOT STARTED");
    _sgdt(gdtr);
    __sidt(idtr);
    sg_load(cpu_of(0)->head.gdtr, cpu_of(0)->head.idtr, IpSelTss);

    check_count("NONE", 0);
    ip_call(IpCallWatch, top_of(TrWatched), 0, 0, 0);
    check_count("WATCH", 1);
    ip_call(IpCallTrack, IpTrackKeepFirst, 0, 0, 0);
    all(TrGoUnpack, TrGoUnpack);
    all(TrGoUnpack, TrGoUnpack);
    check_caught("LAYERS", TrLayersEnd);
    all(TrGoWriter, TrGoWriter);
    check_caught("ALIAS", TrAliasEnd);
    all(TrGoWrite, TrGoWrite);
    all(TrGoTarget, TrGoTarget);
    check_caught("OUTSIDE", TrOutsideEnd);
    all(TrGoSelf, TrGoSelf);
    check_opened("SELF", cpus, 0, TrSelfMs);
    ip_call(IpCallTrack, 0, 0, 0, 0);
    ip_call(IpCallTrack, IpTrackKeepFirst, 0, 0, 0); /* with eight processors IpTrackHalf is too little for both */
    all(TrGoLater, TrGoLater);
    check_later();
    ip_call(IpCallTrack, 0, 0, 0, 0);
    ip_call(IpCallTrack, IpTrackKeepFirst, 0, 0, 0); /* what is known of the page begins anew */
    all(TrGoShut, TrGoTicks);
    check_opened("SHUT", 1, 1, TrShutMs);
    ip_call(IpCallTrack, 0, 0, 0, 0);
    check_device();
    check_count("OFF", 1);
    check_full(IpTrackKeepFirst);
    check_full(IpTrackKeepLast);
    check_hot();
    part = "END";
    ip_call(IpCallTrack, IpTrackKeepFirst, 0, 0, 0);
    all(TrGoUnpack, TrGoUnpack);
    ip_call(IpCallWatch, 0, 0, 0, 0);
    if (told(IpTrackTellNow, 0, 0) || over() != IpTrackOverWatch) fail(0, "TRACK OVER", told(IpTrackTellNow, 0, 0), 0);
    field("IP:TRACK:END:OVER=", over()); ip_say("\r\n");
    check_count("AFTER", 0);
    sg_load(gdtr, idtr, 0);
}
