/** @file The guest of ip_fixture_copy.h: processor 0 asks for copies and compares them with what it knows itself,
 * while the others change the pages, sleep or start.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_NPT_HOST_TYPES /* its host test has no EDK II */
#include <Uefi.h>
#endif
#include "hv_config.h"
#include "ip_fixture_blocks.h"
#include "ip_fixture_copy.h"

/** What a processor does next. */
typedef enum {
    CoGoSilent = 1, /**< CoPasses turns, and count the exits */
    CoGoProgram,    /**< run the program until `leave`, with interrupts */
    CoGoSleep,      /**< sleep until then, with interrupts */
    CoGoEnds        /**< take two pages away and give them back until then */
} CoGo;
/** One processor, at the start of its block. */
typedef struct {
    DlHead head;
    uint64_t stack[8];              /**< of the programs, which use none */
    volatile uint64_t passes;       /**< CoPlaces */
    volatile uint64_t ticks, exits;
    volatile uint32_t leave;
    volatile uint32_t again;        /**< the timer goes on */
    volatile uint32_t go;           /**< CoGo; 0 again when it is done */
    uint64_t seen, ran;             /**< of processor 0: passes and ticks at the last copy; copies before which they grew */
} CoCpu;
_Static_assert(sizeof(CoCpu) <= DlIdtAt, "the IDT has a page of its own");
_Static_assert(offsetof(CoCpu, head) == 0, "ip_fixture_delivery.asm finds the head at the start of the block");

static const CoPlaces places = {offsetof(CoCpu, passes), offsetof(CoCpu, leave)};
static const DlKind co_flags[2] = {{.flags = 0}, {.flags = DlIf}};
static CoWhere where;
static uint64_t base, own, hz, nx; /* the blocks; the fixture's top table */
static uint32_t cpus;
static const char *part;
static uint64_t copies, soon, longest_closing, longest_work, shortest_pause;
static uint64_t opened, last_hold; /* the guest's TSC at the end of the last hold, and its ticks */

static CoCpu *cpu_of(uint32_t index) { return (CoCpu *)dl_block(base, index + 1); }
static volatile uint64_t *table(unsigned page) { return (volatile uint64_t *)co_frame(&where, page); }
static uint64_t ask_part(IpCopyTell what, uint64_t which, uint64_t word) { return ip_call(IpCallPart, what, which, word, 0); }
#define TOLD(field) ask_part(IpCopyTellTold, 0, offsetof(IpCopyTold, field) / 8)
/** Ticks of the TSC in units of 100 ns. */
static uint64_t units(uint64_t ticks) { return ticks * 1000 / (hz / 10000); }

/** The first processor to fail stops the machine; its line does not mix with that of another. */
__declspec(noreturn) static void fail(uint32_t cpu, const char *name, uint64_t a, uint64_t b)
{
    static volatile long failed;
    if (_InterlockedExchange(&failed, 1)) for (;;) { _disable(); __halt(); }
    ip_say("IP:COPY:FAIL:PART="); ip_say(part); field(":CPU=", cpu); field(":A=", a); field(":B=", b);
    field(":N=", TOLD(number)); field(":END=", TOLD(end)); field(":RECORDS=", TOLD(records)); field(":KEPT=", TOLD(kept));
    ip_say("\r\n");
    stop(name);
}
static void judge(const char *why, uint64_t a, uint64_t b) { if (why) fail(0, why, a, b); }

/* ---- on each processor ---- */
void dl_trap(DlTrap *t)
{
    CoCpu *me = (CoCpu *)((uint64_t)t & ~(uint64_t)(DlCpuBytes - 1));
    if (t->vector != DlVector) fail(me->head.index, "COPY TRAP", t->vector, t->rip);
    ++me->ticks;
    if (me->again) apic_write(0x380, 20000);
    apic_write(0xb0, 0);
}
/** Run code of the process. */
static void enter(CoCpu *me, uint64_t start, DlPlace place, int ticks)
{
    uint64_t frame[5];
    dl_enter_frame(frame, &co_flags[ticks], place, start, (uint64_t)(me->stack + 8));
    __writecr3(co_frame(&where, CoTopRun));
    dl_go(&me->head, frame);
    __writecr3(own);
}
static void one_turn(CoCpu *me, int ticks)
{
    me->leave = 1;
    enter(me, CO_AT, DlUser, ticks);
}
/** Until somebody sets `leave`, with an interrupt of the timer (pp. 1130-1132) again and again. */
static void run_on(CoCpu *me, uint64_t start, DlPlace place)
{
    me->again = 1;
    apic_write(0xf0, 0x100 | SgSpurious);
    apic_write(0x3e0, 0xb);
    apic_write(0x320, DlVector);
    apic_write(0x380, 20000);
    enter(me, start, place, 1);
    me->again = 0;
    apic_write(0x320, 0x10000 | DlVector);
    one_turn(me, 1); /* one may have come behind the end: let it in */
}
static void step(CoCpu *me, CoGo what)
{
    switch (what) {
    case CoGoSilent: {
        const uint64_t before = ask(IpAskExits);
        for (unsigned n = 0; n < CoPasses; ++n) one_turn(me, 0);
        me->exits = ask(IpAskExits) - before - 1; /* the question is one */
        break;
    }
    case CoGoProgram: run_on(me, CO_AT, DlUser); break;
    case CoGoSleep: run_on(me, CO_AT + CoSleepAt, DlKernel); break;
    case CoGoEnds: { /* the program uses neither of them */
        volatile uint64_t *const first = table(CoLeaf) + CoAtFarFirst, *const last = table(CoLeaf) + CoAtFarNext;
        const uint64_t entry = *first, behind = *last;
        while (!me->leave) {
            *last = 0;
            _mm_pause();
            *first = 0;
            _mm_pause();
            *first = entry;
            _mm_pause();
            *last = behind;
            _mm_pause();
        }
        break;
    }
    }
}
void dl_main(DlHead *head)
{
    CoCpu *me = (CoCpu *)head;
    sg_load(head->gdtr, head->idtr, IpSelTss);
    head->here = 1;
    for (;;) {
        while (!me->go) _mm_pause();
        step(me, (CoGo)me->go);
        me->go = 0;
    }
}

/* ---- on processor 0 ---- */
static void begin(uint32_t index, CoGo what)
{
    cpu_of(index)->leave = 0;
    cpu_of(index)->go = (uint32_t)what;
}
/** Wait for all others. */
static void finish(void)
{
    for (uint32_t i = 1; i < cpus; ++i) cpu_of(i)->leave = 1;
    for (uint32_t i = 1; i < cpus; ++i)
        for (const uint64_t start = ask(IpAskClock); cpu_of(i)->go; wait_us(50))
            if (ask(IpAskClock) - start > ms(10000)) fail(i, "COPY STUCK", cpu_of(i)->go, 0);
}
/** Order one copy without a break until it is made, as somebody would who wants the machine to stand still. Then:
 * how long was the hold, and how long had the machine run before it?
 * @param process,from,to as for IpCallCopy. */
static void order_copy(uint64_t process, uint64_t from, uint64_t to)
{
    for (const uint64_t start = ask(IpAskClock); !ip_call(IpCallCopy, process, from, to, 0); ++soon)
        if (ask(IpAskClock) - start > ms(CoSoonMost)) fail(0, "COPY TOO SOON", copies, soon);
    const uint64_t hold = TOLD(hold), closed = TOLD(closing), asked = TOLD(tsc) - closed;
    const uint64_t closing = units(closed), work = units(hold) - closing;
    if (closing > longest_closing) longest_closing = closing;
    if (work > longest_work) longest_work = work;
    judge(co_hold(work), work, closing);
    if (copies++) {
        const uint64_t pause = units(asked - opened);
        if (copies == 2 || pause < shortest_pause) shortest_pause = pause;
        judge(co_pause(pause, units(last_hold)), pause, units(last_hold));
    }
    opened = asked + hold;
    last_hold = hold;
}
/** Copy pages of the process.
 * @param pages from, to: CoAt. Both 0: all of it. */
static void copy(CoPage top, unsigned from, unsigned to)
{
    order_copy(co_frame(&where, top), to ? CO_AT + 0x1000 * (uint64_t)from : 0, to ? CO_AT + 0x1000 * (uint64_t)to : 0);
}
static uint64_t record(uint64_t n, unsigned word) { return ask_part(IpCopyTellRecord, n, word); }
enum { CoLinear, CoFrameOf, CoEntryOf, CoPagesOf, CoRest }; /**< the words of IpCopyRecord */
static uint32_t copy_of(uint64_t n) { return (uint32_t)record(n, CoRest); }

static void check_silent(void)
{
    uint64_t exits = 0;
    part = "SILENT";
    for (uint32_t i = 1; i < cpus; ++i) begin(i, CoGoSilent);
    step(cpu_of(0), CoGoSilent);
    finish();
    for (uint32_t i = 0; i < cpus; ++i) exits += cpu_of(i)->exits;
    if (exits) fail(0, "COPY EXITS", exits, cpus);
    field("IP:COPY:SILENT:EXITS=", exits); ip_say("\r\n");
}

/** One copy up to CoAtFarNext, and compare what belongs together. @return the number that the pages have. */
static uint32_t equal(void)
{
    const unsigned near = co_number(CoAtFirst), far = co_number(CoAtFarFirst), flip = co_number(CoAtFlip);
    copy(CoTopRun, 0, CoAtFarNext + 1);
    if (TOLD(end) != IpCopyDone || TOLD(records) != co_number(CoAtFarNext)) fail(0, "COPY LIST", TOLD(records), co_number(CoAtFarNext));
    const uint32_t a[2] = {(uint32_t)(ask_part(IpCopyTellPage, copy_of(near), 511) >> 32), (uint32_t)ask_part(IpCopyTellPage, copy_of(near + 1), 0)};
    const uint32_t b[2] = {(uint32_t)(ask_part(IpCopyTellPage, copy_of(far), 511) >> 32),
                           (uint32_t)ask_part(IpCopyTellPage, copy_of(co_number(CoAtFarNext)), 0)};
    const uint32_t count = (uint32_t)ask_part(IpCopyTellPage, copy_of(co_number(CoAtShared)), CoCountAt / 8);
    judge(co_equal(a, b, count), (uint64_t)a[0] << 32 | a[1], (uint64_t)b[0] << 32 | b[1]);
    /* The program goes on, and the entry is another one long since. The page is still that of the record. */
    const uint64_t frame = record(flip, CoFrameOf);
    judge(co_own(frame, ask_part(IpCopyTellPage, copy_of(flip), 0)), frame, record(flip, CoEntryOf));
    return a[0];
}
/** Another one. @return 1: the number is not the last one. */
static unsigned changes(uint32_t *last)
{
    const uint32_t was = *last;
    return (*last = equal()) != was;
}
static void check_equal(const char *name, int sleep)
{
    uint64_t ticks = 0, changed = 0, least = CoCopies;
    uint32_t last = ~0u;
    part = name;
    for (uint32_t i = 1; i < cpus; ++i) cpu_of(i)->ran = 0;
    /* One runs the program while the others sleep, if there is one to spare. */
    for (uint32_t i = 1; i < cpus; ++i) begin(i, sleep && (i > 1 || cpus == 2) ? CoGoSleep : CoGoProgram);
    for (unsigned n = 0; n < CoCopies; ++n) {
        if (cpus == 1) one_turn(cpu_of(0), 0);
        changed += changes(&last);
        for (uint32_t i = 1; i < cpus; ++i) {
            CoCpu *c = cpu_of(i);
            const uint64_t did = c->passes + c->ticks;
            c->ran += !n || did != c->seen;
            c->seen = did;
        }
    }
    for (uint32_t i = 1; i < cpus; ++i) {
        ticks += cpu_of(i)->ticks;
        if (cpu_of(i)->ran < least) least = cpu_of(i)->ran;
    }
    /* Before the verdicts: a processor that does not come back and a program that stands still look alike in CHANGED. */
    ip_say("IP:COPY:"); ip_say(name); field(":COPIES=", CoCopies); field(":CHANGED=", changed); field(":RAN=", least);
    field(":TICKS=", ticks); ip_say("\r\n");
    if (!sleep || cpus > 2) judge(co_busy(changed, CoCopies), changed, last); /* else nobody runs the program */
    for (uint32_t i = 1; i < cpus; ++i) { /* each interrupt has asked for the next one: with one lost there is no other */
        const uint64_t was = cpu_of(i)->ticks;
        const char *why = co_busy(cpu_of(i)->ran, CoCopies);
        if (why) fail(i, why, cpu_of(i)->ran, was);
        for (const uint64_t start = ask(IpAskClock); cpu_of(i)->ticks - was < CoTicks; wait_us(50))
            if (ask(IpAskClock) - start > ms(1000)) fail(i, "COPY TICK LOST", was, cpu_of(i)->ticks);
    }
    finish();
}

/** Start the last processor out of dl_main() once more, as dl_start() does, with copies behind each message. The
 * second one runs the program meanwhile, if it is not the last. */
static void check_start(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    int r[4];
    uint32_t id = 0, last = ~0u;
    DlHead *h = &cpu_of(cpus - 1)->head;
    const uint64_t before = copies;
    uint64_t changed = 0, made;
    part = "START";
    if (cpus > 2) begin(1, CoGoProgram);
    __cpuid(r, 1);
    for (uint32_t i = 0; i < with->cpus; ++i) if (with->ids[i] != (uint32_t)r[1] >> 24) id = with->ids[i];
    judge(ip_start_build((uint8_t *)with->start_page, with->start_page, __readcr3(), (uint64_t)dl_enter, (uint64_t)h), 0, 0);
    send(id, sg_icr(SgInit, 0, 0));
    for (unsigned n = 0; n < CoStarts; ++n) changed += changes(&last);
    wait_us(10000);
    dl_prepare(h, cpus - 1);
    send(id, sg_icr(SgStartup, 0, ip_start_vector(with->start_page)));
    changed += changes(&last);
    wait_us(200);
    send(id, sg_icr(SgStartup, 0, ip_start_vector(with->start_page)));
    const uint64_t start = ask(IpAskClock);
    uint64_t sent = start;
    uint32_t times = 0;
    while (!h->here || copies - before < 2 * CoStarts) {
        if (!h->here) {
            if (ask(IpAskClock) - start > ms(DlStartMs)) fail(cpus - 1, "COPY NOT STARTED", id, times);
            times += dl_again(with, send, id, &sent);
        }
        changed += changes(&last);
    }
    dl_again_line(id, times);
    made = copies - before;
    field("IP:COPY:START:COPIES=", made); field(":CHANGED=", changed); ip_say("\r\n");
    if (cpus > 2) judge(co_busy(changed, made), changed, made);
    finish();
}

/** Are the 4 KiB of a copy those of a page that nobody changes? */
static void same_page(uint64_t n, uint64_t at)
{
    for (unsigned i = 0; i < 512; ++i)
        if (ask_part(IpCopyTellPage, copy_of(n), i) != ((const volatile uint64_t *)at)[i]) fail(0, "COPY PAGE", n, i);
}
static void check_list(void)
{
    static IpCopyRecord r;
    uint64_t n = 0;
    part = "LIST";
    copy(CoTopBare, 0, CoListEnd);
    const uint64_t records = TOLD(records);
    if (TOLD(end) != IpCopyDone || TOLD(next) || records != co_number(CoListEnd) - 1) fail(0, "COPY LIST", records, co_number(CoListEnd) - 1);
    const uint64_t pages = TOLD(kept) + TOLD(zero);
    if (TOLD(compared) != pages) fail(0, "COPY LIST", TOLD(compared), pages); /* each has to be read twice */
    for (unsigned w = 0; w < CoWants; ++w) for (unsigned i = 0; i < co_records(&co_want[w]); ++i) {
        const unsigned at = co_want[w].at + i;
        ++n;
        for (unsigned word = 0; word < sizeof r / 8; ++word) ((volatile uint64_t *)&r)[word] = record(n, word);
        judge(co_record(&r, &co_want[w], i, at < CoAtLarge ? table(CoLeaf)[at] : table(CoThird)[1], nx), n, r.entry);
    }
    same_page(co_number(CoAtCode), co_frame(&where, CoCodePage));
    same_page(co_number(CoAtData), co_frame(&where, CoData));
    same_page(co_number(CoAtFarNext - 1), co_frame(&where, CoData));
    same_page(co_number(CoAtLarge + 1), where.large + 0x1000);
    field("IP:COPY:LIST:RECORDS=", records); field(":KEPT=", TOLD(kept)); field(":ZERO=", TOLD(zero));
    field(":ABSENT=", TOLD(absent)); field(":REFUSED=", TOLD(refused)); field(":COMPARED=", TOLD(compared));
    field(":CHANGING=", TOLD(changing)); ip_say("\r\n");
}

/** Copy frames. @return how many are in the store. */
static uint64_t frames(uint64_t at, uint64_t pages)
{
    order_copy(0, at, pages);
    if (TOLD(end) != IpCopyDone || TOLD(process)) fail(0, "COPY LIST", at, pages);
    return TOLD(kept);
}
static void check_frames(void)
{
    uint64_t refused = 0;
    part = "FRAMES";
    if (frames(ask(IpAskBlock), 1)) fail(0, "HIDDEN PAGE COPIED", record(1, CoFrameOf), 1);
    refused += TOLD(refused);
    if (frames(ask(IpAskBlock) + ask(IpAskBlockBytes) - 0x1000, 1)) fail(0, "HIDDEN PAGE COPIED", record(1, CoFrameOf), 2);
    refused += TOLD(refused);
    if (frames(ask(IpAskLow), 1)) fail(0, "HIDDEN PAGE COPIED", record(1, CoFrameOf), 3);
    refused += TOLD(refused);
    if (frames(where.device, 1)) fail(0, "COPY LIST", where.device, 0);
    refused += TOLD(refused);
    const uint64_t kept = frames(co_frame(&where, CoFrame), 2);
    if (refused != 4 || kept != 2) fail(0, "COPY LIST", refused, kept);
    for (unsigned n = 1; n <= 2; ++n) {
        const uint64_t at = co_frame(&where, CoFrame + n - 1);
        if (record(n, CoLinear) != at || record(n, CoFrameOf) != at) fail(0, "COPY LIST", n, at);
        same_page(n, at);
    }
    field("IP:COPY:FRAMES:KEPT=", kept); field(":REFUSED=", refused); ip_say("\r\n");
}

/** All of the process, which the store has no room for, one part after the other. */
static void check_parts(void)
{
    uint64_t next = 0, parts = 0, kept = 0, large = 0, behind = 0;
    part = "PARTS";
    do {
        order_copy(co_frame(&where, CoTopBare), next, next ? UINT64_C(1) << 47 : 0);
        const uint64_t records = TOLD(records), end = TOLD(end);
        if (parts && (TOLD(moved) || TOLD(from) != next)) fail(0, "COPY MOVED", TOLD(moved), next);
        for (uint64_t n = 1; n <= records; ++n) {
            const uint64_t linear = record(n, CoLinear);
            const uint32_t number = copy_of(n);
            if (linear < behind) fail(0, "COPY PARTS", linear, behind);
            behind = linear + (record(n, CoPagesOf) << 12);
            if (!number || linear < CO_AT + 0x1000 * CoAtLarge) continue;
            if (linear != CO_AT + 0x1000 * (CoAtLarge + large)) fail(0, "COPY PARTS", linear, large);
            judge(ask_part(IpCopyTellPage, number, 0) == where.large + 0x1000 * (large % 512) ? 0 : "COPY PAGE", linear, number);
            ++large;
        }
        kept += TOLD(kept);
        next = TOLD(next);
        if (!next != (end == IpCopyDone) || (next && next < behind) || ++parts > CoPartsMost) fail(0, "COPY PARTS", next, end);
    } while (next);
    if (parts < 2 || large != 512 * CoLargeTimes || kept != large + co_number(CoAtLarge) - 1 - 4) fail(0, "COPY PARTS", kept, large);
    field("IP:COPY:PARTS:PARTS=", parts); field(":KEPT=", kept); ip_say("\r\n");
}

static void check_moved(uint64_t entry, uint64_t moved, uint64_t records)
{
    table(CoTopBare)[CoEntry] = entry;
    copy(CoTopBare, CoAtFarFirst, CoAtFarNext + 1);
    if (TOLD(moved) != moved) fail(0, "COPY MOVED", TOLD(moved), moved);
    if (TOLD(end) != IpCopyDone || TOLD(records) != records) fail(0, "COPY LIST", TOLD(records), records);
}
/** A process that ends between two copies, and pages that go and come while they are made. */
static void check_ended(void)
{
    const uint64_t entry = co_frame(&where, CoSecond) | 7, all = CoBetween + 2;
    uint64_t had[3] = {0}; /* so many of the two pages */
    part = "ENDED";
    copy(CoTopRun, 0, 1);
    check_moved(entry, ~UINT64_C(0), all); /* the last copy was of another top table */
    check_moved(entry, 0, all);
    check_moved(co_frame(&where, CoOther) | 7, 1, 0);
    check_moved(0, 1, 0);
    check_moved(entry, 0, all);
    if (cpus > 1) begin(1, CoGoEnds);
    for (unsigned n = 0; cpus > 1 && n < CoCopies; ++n) {
        copy(CoTopBare, CoAtFarFirst, CoAtFarNext + 1);
        const uint64_t kept = TOLD(kept), first = (record(1, CoLinear) - CO_AT) >> 12, last = (record(TOLD(records), CoLinear) - CO_AT) >> 12;
        judge(co_half(kept, first, last), kept, first << 32 | last);
        ++had[kept - CoBetween];
    }
    finish();
    field("IP:COPY:ENDED:BOTH=", had[2]); field(":FIRST=", had[1]); field(":NONE=", had[0]); ip_say("\r\n");
}

void ip_fixture_copy(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint8_t gdtr[16], idtr[16];
    base = with->memory;
    cpus = with->cpus;
    part = "START";
    if (HV_IP_COPY == 3 && cpus < 2) stop("COPY ONE PROCESSOR");
    /* Region 0 may begin inside the last block. */
    where.region = sg_region_at(base, cpus, 1);
    where.large = sg_region_at(base, cpus, 2);
    where.device = __readmsr(0x1b) & UINT64_C(0x000ffffffffff000);
    where.hidden = ask(IpAskBlock);
    if (dl_block(base, cpus + 1) > where.region || where.large + SgRegionBytes > base + with->memory_bytes) stop("COPY MEMORY");
    dl_prepare(&cpu_of(0)->head, 0);
    dl_user_pages(dl_block(base, 0), (uint64_t)(cpus + 1) * DlCpuBytes);
    own = __readcr3() & IP_CR3_BASE;
    nx = (__readmsr(0xc0000080) >> 11 & 1) << 63;
    __stosq((unsigned long long *)where.region, 0, CoRegionPages * 0x1000 / 8);
    for (unsigned i = 0; i < 512; ++i) *(volatile uint64_t *)(where.large + 0x1000 * (uint64_t)i) = where.large + 0x1000 * (uint64_t)i;
    co_tables(&where, (const uint64_t *)own, nx);
    co_program((uint8_t *)co_frame(&where, CoCodePage), &places, (uint32_t)(co_frame(&where, CoFrame) ^ co_frame(&where, CoFrameToo)));
    co_sleep((uint8_t *)co_frame(&where, CoCodePage) + CoSleepAt, &places);
    *table(CoFrame) = co_frame(&where, CoFrame);
    *table(CoFrameToo) = co_frame(&where, CoFrameToo);
    for (unsigned i = 0; i < 512; ++i) table(CoData)[i] = UINT64_C(0x0101010101010101) * (i & 0xff) + i;
    uint64_t start = ask(IpAskClock), ticks = __rdtsc();
    wait_us(20000);
    ticks = __rdtsc() - ticks;
    hz = ticks * IP_CLOCK_UNITS_PER_SECOND / (ask(IpAskClock) - start);
    if (hz < 1000000) stop("COPY MEMORY");
    dl_start(with, send, "COPY NOT STARTED");
    _sgdt(gdtr);
    __sidt(idtr);
    sg_load(cpu_of(0)->head.gdtr, cpu_of(0)->head.idtr, IpSelTss);

    check_silent();
    check_equal("EQUAL", 0);
    if (cpus > 1) {
        check_equal("SLEEP", 1);
        check_start(with, send);
    }
    check_list();
    check_frames();
    check_parts();
    check_ended();
    field("IP:COPY:HOLD:COPIES=", copies); field(":CLOSING=", longest_closing); field(":WORK=", longest_work);
    field(":PAUSE=", shortest_pause); field(":SOON=", soon); ip_say("\r\n");
    sg_load(gdtr, idtr, 0);
}
