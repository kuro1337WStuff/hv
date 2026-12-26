/** @file The guest that shows what ip_copy.h promises: a process whose pages belong together at every moment,
 * and copies of it while the other processors change them.
 *
 * What belongs together. Two pages lie side by side, and one store of eight bytes across their border writes the
 * same number to the end of the first and the start of the second. A processor is stopped between two
 * instructions only, so there is no moment at which the two differ. The copy meets both pages a second time, at
 * two other addresses with 64 pages between them. In the same turn the program gives a third address another
 * frame. Whoever writes has a lock, so any number of processors can do it at the same time.
 *
 * An open gate shows in EQUAL, in SLEEP and START if there are more than two processors, and in ENDED if there are
 * two. The other parts, and every part on one processor, show what is copied and nothing of the hold.
 *
 * What it cannot show: a page that a device writes during a hold, and so the mark `changing` of ip_copy.h. The host
 * test of ip_copying.h has such a page.
 *
 * This header has the call and the parts without a machine: the programs, the tables, the list that has to come
 * out, the verdicts. Host test: lab/tests/ip_fixture_copy_run_test.c, for these and for ip_fixture_copy.c from its
 * beginning to its end. */
#ifndef HV_IP_FIXTURE_COPY_H
#define HV_IP_FIXTURE_COPY_H
#include "ip_copy.h"
#include "ip_fixture_delivery.h"

/** Run all parts on all processors, also on a single one, which then shows no more than the list, the parts and
 * the frames. Called as ip_fixture_track() is, and leaves the machine as that does. Lines:
 *
 *   IP:COPY:SILENT:EXITS=         of all processors in CoPasses turns of the program each, before anybody has
 *                                 asked for a copy
 *   IP:COPY:EQUAL:COPIES=:CHANGED=:RAN=:TICKS=
 *                                 copies while all others run the program and take interrupts of their timers.
 *                                 CHANGED: how many had another number than the one before. RAN: before how many
 *                                 the processor that did so least had made a turn or taken an interrupt
 *   IP:COPY:SLEEP:...             the same while they sleep in HLT, but for one if there are three. With two
 *                                 processors nobody runs the program, and CHANGED is 1, the first copy: the part
 *                                 shows then that a sleeper is held and comes back (RAN), and nothing of the pages
 *   IP:COPY:START:COPIES=:CHANGED=
 *                                 copies behind the INIT of a processor, and behind its STARTUP until it runs and
 *                                 CoStarts at least, while another one runs the program. With two processors nobody
 *                                 does, and CHANGED is 1 as in SLEEP
 *   IP:COPY:LIST:RECORDS=:KEPT=:ZERO=:ABSENT=:REFUSED=:COMPARED=:CHANGING=
 *                                 pages of every kind, compared with what the tables say. COMPARED: how many were
 *                                 read twice, which has to be all of KEPT and ZERO. CHANGING: of them, with another
 *                                 content the second time
 *   IP:COPY:FRAMES:KEPT=:REFUSED= physical pages, and those of the hypervisor and the APIC
 *   IP:COPY:PARTS:PARTS=:KEPT=    a process that is larger than the store
 *   IP:COPY:ENDED:BOTH=:FIRST=:NONE=
 *                                 copies while another processor takes a page away, then one with a lower address,
 *                                 and gives them back the other way round. So there is no moment at which only the
 *                                 second one is there. How many copies had both, only the first, and none. Before
 *                                 that: the process passes as another one if its top table leads elsewhere
 *   IP:COPY:HOLD:COPIES=:CLOSING=:WORK=:PAUSE=:SOON=
 *                                 the longest of all, in units of 100 ns: until all were out, and behind that;
 *                                 the shortest time from the end of a hold to the next one; orders that were
 *                                 refused for it. Every copy is ordered again and again without a break
 *
 * A failure is a line IP:COPY:FAIL and a stop: "COPY TORN" (pages of two moments, or a page that is not that of
 * its entry); "HIDDEN PAGE COPIED"; "COPY LIST" (another record than the tables say); "COPY PAGE" (other bytes);
 * "COPY PARTS" (a page twice, or none, or no end); "COPY HALF" (pages that were there at no moment together, in
 * ENDED); "COPY MOVED" (another process passed as the same one, or the other way round); "COPY HOLD LONG";
 * "COPY NO PAUSE" (the next hold came too early); "COPY TOO SOON" (it does not come at all);
 * "COPY EXITS" (one while nothing was asked for); "COPY IDLE" (a processor got nothing done, or the pages did
 * not change, before more than half of the copies: they would show nothing then);
 * "COPY TICK LOST"; "COPY TRAP"; "COPY STUCK"; "COPY NOT STARTED"; "COPY MEMORY"; "COPY ONE PROCESSOR" (the
 * image copy-held needs two); or a name of ip_copy_process() or ip_start_build().
 * @param send one message: the APIC ID and the low half of the ICR. */
void ip_fixture_copy(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low));

enum {
    CoPasses = 2000,  /**< of SILENT */
    CoCopies = 200,   /**< of EQUAL, SLEEP and ENDED */
    CoStarts = 50,    /**< of START, behind the INIT and behind the STARTUP */
    CoTicks = 3,      /**< that each timer has to make behind the last copy */
    CoPartsMost = 200,/**< until PARTS gives up */
    CoSoonMost = 5000,/**< ms until an order has to be taken: more than a hold with the longest closing */
    /** The bound is 50 ms, looked at behind each page. Beneath another hypervisor a processor can stand still
     * in between, and nobody here can tell: three times as much is too long. */
    CoHoldTimes = 3
};

/* ---- memory ---- */
/** Pages of the region. */
typedef enum {
    CoTopRun,     /**< the first table of the process, with the fixture's memory one to one */
    CoTopBare,    /**< the same process without that: what a copy of all of it finds is the fixture's own */
    CoSecond, CoThird, CoLeaf,
    CoOther,      /**< a second table of somebody else, which has nothing */
    CoCodePage, CoFirst, CoNext, /**< the program, and the two that belong together: side by side only in linear addresses */
    CoFrame, CoFrameToo, /**< those that one address has in turn: each begins with its own address */
    CoShared, CoData, CoZeros,
    CoRegionPages
} CoPage;
enum {
    CoEntry = 254,            /**< of the first table. The fixture's map leaves it empty */
    CoLockAt = 0, CoCountAt = 0x40, /**< in CoShared */
    CoSleepAt = 0x800,        /**< in CoCodePage */
    CoLargeTimes = 9          /**< so often is one large page in the process: more than IpCopyPages */
};
#define CO_AT ((uint64_t)CoEntry << 39)
/** The process, in pages from CO_AT on. */
typedef enum {
    CoAtCode, CoAtFirst, CoAtNext, CoAtFlip, CoAtShared, CoAtLeaf, CoAtData, CoAtZeros,
    CoAtAbsent,               /**< two that are not present, with the same entry */
    CoAtDevice = CoAtAbsent + 2, CoAtHidden,
    CoAtFarFirst = 16, CoAtBetween, CoBetween = 64, CoAtFarNext = CoAtBetween + CoBetween,
    CoAtLarge = 512,
    CoListLarge = 3,          /**< of the pages of the first large one LIST asks for so many */
    CoListEnd = CoAtLarge + CoListLarge
} CoAt;
#define CO_ABSENT UINT64_C(0x0123456789abc0e0)
_Static_assert(CoAtFarNext < CoAtLarge && CoLargeTimes * 512 > IpCopyPages, "one leaf table, and more than the store has room for");

/** Physical addresses that are not in the region. */
typedef struct { uint64_t region, large, device, hidden; } CoWhere;
static inline uint64_t co_frame(const CoWhere *w, unsigned page) { return w->region + 0x1000 * (uint64_t)page; }

/** Fill in the tables.
 * @param from the top table that is in use.
 * @param nx   bit 63 if entries can have it, 0 else (EFER.NXE). It is in the entry of CoAtData only, which no
 *             program uses: the other processors start without it. */
static inline void co_tables(const CoWhere *w, const uint64_t *from, uint64_t nx)
{
    static const uint8_t page[] = {[CoAtCode] = CoCodePage, [CoAtFirst] = CoFirst, [CoAtNext] = CoNext, [CoAtFlip] = CoFrame,
                                   [CoAtShared] = CoShared, [CoAtLeaf] = CoLeaf, [CoAtData] = CoData, [CoAtZeros] = CoZeros};
    static const uint8_t rights[] = {[CoAtCode] = 5, [CoAtFirst] = 7, [CoAtNext] = 7, [CoAtFlip] = 5,
                                     [CoAtShared] = 7, [CoAtLeaf] = 7, [CoAtData] = 5, [CoAtZeros] = 7};
    volatile uint64_t *run = (volatile uint64_t *)co_frame(w, CoTopRun); /* volatile: no memcpy call without a C runtime */
    volatile uint64_t *leaf = (volatile uint64_t *)co_frame(w, CoLeaf), *third = (volatile uint64_t *)co_frame(w, CoThird);
    for (unsigned i = 0; i < 512; ++i) run[i] = from[i];
    run[CoEntry] = *((volatile uint64_t *)co_frame(w, CoTopBare) + CoEntry) = co_frame(w, CoSecond) | 7;
    *(volatile uint64_t *)co_frame(w, CoSecond) = co_frame(w, CoThird) | 7;
    third[0] = co_frame(w, CoLeaf) | 7;
    for (unsigned i = 1; i <= CoLargeTimes; ++i) third[i] = w->large | 0x87; /* PS */
    for (unsigned i = 0; i < sizeof page; ++i) leaf[i] = co_frame(w, page[i]) | rights[i];
    leaf[CoAtData] |= nx;
    leaf[CoAtAbsent] = leaf[CoAtAbsent + 1] = CO_ABSENT;
    leaf[CoAtDevice] = w->device | 7;
    leaf[CoAtHidden] = w->hidden | 7;
    leaf[CoAtFarFirst] = co_frame(w, CoFirst) | 5;
    for (unsigned i = 0; i < CoBetween; ++i) leaf[CoAtBetween + i] = co_frame(w, CoData) | 5;
    leaf[CoAtFarNext] = co_frame(w, CoNext) | 5;
}

/* ---- the programs ---- */
/** Places in the block of a processor, which RBX has: dl_go(). */
typedef struct { uint32_t passes, leave; } CoPlaces;

static inline volatile uint8_t *co_put(volatile uint8_t *to, uint64_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) *to++ = (uint8_t)(value >> 8 * i);
    return to;
}
/** The four bytes of an address in the process, for an instruction of the page CoAtCode.
 * @param behind bytes of the instruction that follow them. */
static inline volatile uint8_t *co_near(const uint8_t *page, volatile uint8_t *to, unsigned at, unsigned in, unsigned behind)
{
    return co_put(to, 0x1000 * (uint64_t)at + in - ((uint64_t)(to - page) + 4 + behind), 4);
}
/** again: mov esi, 1; xchg [lock], esi; test esi, esi; jnz look; mov esi, [count]; inc esi; mov [count], esi;
 * mov edi, esi; shl rdi, 32; or rdi, rsi; mov [the last four bytes of CoAtFirst and the first of CoAtNext], rdi;
 * xor qword [the entry of CoAtFlip], turn; mov dword [lock], 0; inc qword [rbx+passes];
 * look: cmp dword [rbx+leave], 0; jz again; int DlEnd.
 * With `leave` set from the start it is one turn, if nobody else has the lock.
 * An interrupt can come behind each instruction, and its gate saves nothing (ip_fixture_delivery.asm): only
 * registers that a function call keeps. With another one a lock that was taken could look like one that was
 * not, and would stay shut for good.
 * @param turn the bits in which the two frames of CoAtFlip differ. */
static inline void co_program(uint8_t *page, const CoPlaces *in, uint32_t turn)
{
    volatile uint8_t *to = page, *skip, *again;
    to = co_put(to, 0x1be, 5);
    to = co_near(page, co_put(to, 0x3587, 2), CoAtShared, CoLockAt, 0);
    to = co_put(to, 0x75f685, 3);
    skip = to++;
    to = co_near(page, co_put(to, 0x358b, 2), CoAtShared, CoCountAt, 0);
    to = co_put(to, 0xc6ff, 2);
    to = co_near(page, co_put(to, 0x3589, 2), CoAtShared, CoCountAt, 0);
    to = co_put(to, 0xf789, 2);
    to = co_put(to, 0x20e7c148, 4);
    to = co_put(to, 0xf70948, 3);
    to = co_near(page, co_put(to, 0x3d8948, 3), CoAtFirst, 0xffc, 0);
    to = co_near(page, co_put(to, 0x358148, 3), CoAtLeaf, 8 * CoAtFlip, 4);
    to = co_put(to, turn, 4);
    to = co_near(page, co_put(to, 0x05c7, 2), CoAtShared, CoLockAt, 4);
    to = co_put(to, 0, 4);
    to = co_put(co_put(to, 0x83ff48, 3), in->passes, 4);
    *skip = (uint8_t)(to - skip - 1);
    to = co_put(co_put(to, 0xbb83, 2), in->leave, 4);
    to = co_put(to, 0x7400, 2);
    again = to++;
    *again = (uint8_t)(page - to);
    (void)co_put(to, 0xcd | DlEnd << 8, 2);
}
/** again: cli; cmp dword [rbx+leave], 0; jnz end; sti; hlt; jmp again; end: int DlEnd, as a system waits: the
 * interrupt shadow behind STI lets no interrupt in before the HLT (AMD APM vol. 2, 24593 Rev. 3.46, physical
 * p. 1019). At CPL 0. */
static inline void co_sleep(uint8_t *at, const CoPlaces *in)
{
    volatile uint8_t *to = co_put(at, 0xbb83fa, 3);
    to = co_put(to, in->leave, 4);
    to = co_put(to, 0xebf4fb047500, 6);
    to = co_put(to, 0xf2, 1);
    (void)co_put(to, 0xcd | DlEnd << 8, 2);
}

/* ---- the list ---- */
typedef struct { uint16_t at, pages; uint8_t what, rights, shift; } CoWant;
/** What has to come out for CO_AT to CoListEnd, in this order. Pages with a copy have a record each. */
static const CoWant co_want[] = {
    {CoAtCode, 1, IpCopyKept, IpCopyU | IpCopyX, 12},
    {CoAtFirst, 2, IpCopyKept, IpCopyW | IpCopyU | IpCopyX, 12},
    {CoAtFlip, 1, IpCopyKept, IpCopyU | IpCopyX, 12},
    {CoAtShared, 2, IpCopyKept, IpCopyW | IpCopyU | IpCopyX, 12},
    {CoAtData, 1, IpCopyKept, IpCopyU | IpCopyX, 12}, /* without IpCopyX where entries have NX: co_record() */
    {CoAtZeros, 1, IpCopyZero, IpCopyW | IpCopyU | IpCopyX, 12},
    {CoAtAbsent, 2, IpCopyAbsent, 0, 12},
    {CoAtDevice, 1, IpCopyRefused, IpCopyW | IpCopyU | IpCopyX, 12},
    {CoAtHidden, 1, IpCopyRefused, IpCopyW | IpCopyU | IpCopyX, 12},
    {CoAtFarFirst, CoBetween + 2, IpCopyKept, IpCopyU | IpCopyX, 12},
    {CoAtLarge, CoListLarge, IpCopyKept, IpCopyW | IpCopyU | IpCopyX, 21}};
enum { CoWants = sizeof co_want / sizeof co_want[0] };
static inline unsigned co_records(const CoWant *w) { return w->what == IpCopyKept ? w->pages : 1; }
/** The number of the record with a page, from 1; behind the last page: one more than there are. */
static inline unsigned co_number(unsigned at)
{
    unsigned n = 1;
    for (unsigned i = 0; i < CoWants; n += co_records(&co_want[i++]))
        if (at < (unsigned)co_want[i].at + co_want[i].pages) return n + (co_want[i].what == IpCopyKept ? at - co_want[i].at : 0);
    return n;
}
/** @param n     of the record within the pages of `w`.
 * @param entry of the leaf table, as it is now. @param nx as for co_tables(). */
static inline const char *co_record(const IpCopyRecord *r, const CoWant *w, unsigned n, uint64_t entry, uint64_t nx)
{
    const uint64_t in = w->shift > 12 ? 0x1000 * (uint64_t)n : 0;
    const uint64_t frame = w->what == IpCopyAbsent ? 0 : (entry & UINT64_C(0x000ffffffffff000)) + in;
    const unsigned rights = w->rights & (w->at == CoAtData && nx ? ~(unsigned)IpCopyX : ~0u);
    if (w->at == CoAtHidden && r->what != IpCopyRefused) return "HIDDEN PAGE COPIED";
    return r->linear == CO_AT + 0x1000 * ((uint64_t)w->at + n) && r->frame == frame && r->entry == entry &&
           r->pages == (w->what == IpCopyKept ? 1u : w->pages) && !r->copy == (w->what != IpCopyKept) && r->what == w->what &&
           r->rights == rights && r->shift == w->shift ? 0 : "COPY LIST";
}

/* ---- verdicts: NULL or the name of a stop ---- */
/** @param near,far the number at the end of the first page and at the start of the next one, at both addresses.
 * @param count what the program has counted: it does so just before it writes the pages. */
static inline const char *co_equal(const uint32_t near[2], const uint32_t far[2], uint32_t count)
{
    return near[0] == near[1] && far[0] == far[1] && near[0] == far[0] && count - near[0] <= 1 ? 0 : "COPY TORN";
}
/** One copy of ENDED: from CoAtFarFirst to CoAtFarNext, whose entries the other processor takes away.
 * @param first,last the pages of the first and the last record, from CO_AT on. */
static inline const char *co_half(uint64_t kept, uint64_t first, uint64_t last)
{
    const int has_first = first == CoAtFarFirst, has_last = last == CoAtFarNext;
    return kept == (uint64_t)CoBetween + has_first + has_last && kept == last - first + 1 && has_first >= has_last ? 0 : "COPY HALF";
}
/** The frame of a record, and the first word of its page, which is its own address. */
static inline const char *co_own(uint64_t frame, uint64_t word) { return frame == word ? 0 : "COPY TORN"; }
/** @param work units of 100 ns behind the time until all were out. */
static inline const char *co_hold(uint64_t work) { return work <= CoHoldTimes * IP_COPY_HOLD ? 0 : "COPY HOLD LONG"; }
/** @param pause from the end of a hold to the next one, in units of 100 ns by the fixture's own measure of the
 *              TSC. That is a short one, and may be off by some percent. The same error is in `hold`.
 * @param hold how long that one was, with its closing. */
static inline const char *co_pause(uint64_t pause, uint64_t hold)
{
    return pause >= hold && pause >= IP_COPY_PAUSE - IP_COPY_PAUSE / 10 ? 0 : "COPY NO PAUSE";
}
/** @param times before how many of the copies something has happened. A processor beneath another hypervisor
 *              can stand still for longer than a pause, so not before all of them. */
static inline const char *co_busy(uint64_t times, uint64_t of) { return 2 * times >= of ? 0 : "COPY IDLE"; }
#endif
