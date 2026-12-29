/** @file The guest that shows what ip_trap.h promises: more hidden breakpoints in a watched process than the
 * processor has registers, each hit as often as its instruction runs, on every processor.
 *
 * All processors run the same pages at CPL 3, and count in blocks of their own what they have run. So the guest's
 * numbers stand against the hypervisor's, which are sums of all processors (IpTrapTold). A second process has the
 * same programs at the same addresses in other frames, and nothing of it may be counted.
 *
 * This header has the call and the parts without a machine: the pages, the programs, the tables, the verdict.
 * Host test: lab/tests/ip_fixture_trap_test.c.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46; from 1292 on of vol. 3, 24594 Rev. 3.39. */
#ifndef HV_IP_FIXTURE_TRAP_H
#define HV_IP_FIXTURE_TRAP_H
#include "ip_fixture_delivery.h"
#include "ip_trap.h"

/** Run all parts on all processors, also on a single one. Called as ip_fixture_track() is, and leaves the machine
 * as that does. One line for each part, with the sums of all processors:
 *
 *   IP:TRAP:<part>:PASSES=:HITS=:INTERRUPTED=:VISITS=:RESUMED=:SILENT=:WAITS=:EXITS=
 *
 *   HALF    RING with sites in the first half of its pages only. The others get theirs behind it, when they have run
 *   RING    PtRing pages with PtRingSites sites, one after the other. Each processor begins in another page
 *   LOOP    a loop around a site: one visit, however many hits
 *   CALL    a page that calls one without a site in each pass, so each return is a visit
 *   EDGE    a site whose instruction lies in two pages
 *   TIMER   RING with interrupts: each can take a processor out of a page and lead to another visit
 *   BETWEEN LOOP with interrupts. A processor spends its time there with hits, so an interrupt is waiting when the
 *           instruction of one is to run. It comes first, and the site hits again: INTERRUPTED is not 0
 *   MOVED   RING with another frame behind the address of its first page
 *   BACK    RING with the first frame there again, which the tracking has let run before
 *   OTHER   RING in the second process: no visit, no hit
 *   LESS    RING without the sites of its second page, which runs as any other again
 *   FAULT   the instruction of the site raises a #PF, and runs again behind the handler. The frame of a fault has
 *           RF = 1 (p. 713), so the way back is a fetch fault with RF = 1 and no second hit: RESUMED
 *   ORDER   the guest has a breakpoint of its own at the first instruction of a page with a site. Which comes
 *           first, its #DB or the fetch fault? An instruction breakpoint and the page fault of a fetch are in one
 *           group of priorities, and the order within a group is up to the implementation (section 8.5, Table 8-9,
 *           pp. 728-729). The table does not name a nested page fault. FIRST=1: the #DB, and then the handler's
 *           RF = 1 hides the site, which has to be told: SILENT, and a record; 0: the fault, and both hit
 *   OLDER   on processor 0 only. An instruction reaches into the page with the site, and just before it the page that
 *           it begins in has got another frame, one that has never run, without an INVLPG. Then "it is unpredictable
 *           whether the old or updated entry will be used" (p. 624). MET= says how often it was the old one, out of
 *           PtOlders tries: the hypervisor finds by the tables a frame that is not the one that ran, and the way
 *           around costs one visit more. MET=0: the case has not come up, and the part has shown nothing about it
 *   SYSCALL a site at CPL 0 where LSTAR leads to. SYSCALL clears RF (p. 1815), so each one is a visit and a hit
 *   HOT     CALL without a rest until the page is paused (ip_trap_many()): a visit, a hit and a way out in each pass.
 *           The processors take turns, as a thread does that a system moves. No pass is lost by it. Paused, the page
 *           runs without a hit, and set again it hits as often as it runs
 *   COOL    the same turns for PtCoolMs, with a rest behind each that is three quarters as long as the turn. So the
 *           traps take 4/7 of the time, and what counts for the last exit of each turn; 3/4 are too much, and the page
 *           is not paused
 *   END     the tracking has ended, and the sites with it: RING exits for the watch only
 *
 * HOT and COOL have a line of their own. TIME is in units of 100 ns, and in HOT it ends with the pause:
 *
 *   IP:TRAP:<part>:PASSES=:HITS=:TURNS=:TIME=
 *
 * A failure is a line IP:TRAP:FAIL and a stop: "TRAP PASSES" (the program itself went wrong), "TRAP NOT LEFT" (too
 * few visits), "TRAP VISITS" (too many), "TRAP MISSED", "TRAP TWICE" (hits against passes), "TRAP RESUMED",
 * "TRAP NOT INTERRUPTED" (BETWEEN has not met what it is for), "TRAP SILENT" (a hit is said to be missing where none
 * is), "TRAP WAITS", "TRAP ORDER" (now one first and now the other), "TRAP VECTOR" (an event that nobody has
 * raised), "TRAP TOLD" (a site is missing or paused, or has not the records that it should), "TRAP NOT PAUSED" (HOT),
 * "TRAP PAUSED" (COOL), "TRAP STUCK", "TRAP NOT STARTED", "TRAP MEMORY", or a name of ip_watch(), ip_track_order(),
 * ip_trap_order() or ip_start_build().
 * @param send one message: the APIC ID and the low half of the ICR. */
void ip_fixture_trap(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low));

/* ---- memory ---- */
typedef enum { PtWatched, PtUnwatched, PtProcesses } PtProcess;
/** Pages of a process, for all processors. */
typedef enum {
    PtRing = 12,          /**< pages 0 to 11 */
    PtLoop = PtRing,
    PtCall,
    PtEdge,
    PtFaulty,
    PtTraps,              /**< all before this one have sites: IpTrapPages of them */
    PtCalled = PtTraps,
    PtEdgeEnd,            /**< behind PtEdge in the linear addresses only: pt_linear() */
    PtOlder,
    PtOlderEnd,           /**< behind PtOlder in the same way. It has a site when another page has given up its trap */
    PtUser,
    PtKernel,             /**< at CPL 0, for PtUser. Its site comes behind that of PtOlderEnd */
    PtEach
} PtPage;
enum {
    PtTables = 4,                       /**< of a process: top, and one on each level below */
    PtFrames = PtTables * PtProcesses,  /**< where the pages begin in the region */
    PtMoved = PtFrames + PtEach * PtProcesses, /**< the other frame of page 0 */
    PtHoles,                            /**< one for each processor: absent until its #PF */
    PtRegion = 512,
    PtEntry = 254,                      /**< of the top table. The fixture's map leaves it empty */
    PtHoleAt = 256,                     /**< place of the first hole in the page table */
    PtRingSites = 30,
    PtSites = PtRingSites + PtTraps - PtRing + 2
};
#define PT_AT ((uint64_t)PtEntry << 39)
_Static_assert((int)PtTraps == (int)IpTrapPages, "the traps are used up to the last page");

/** Place of a page in the page table. PtEdgeEnd has to follow PtEdge, so two places lie between the others. */
static inline unsigned pt_place(unsigned page)
{
    return page == PtEdgeEnd ? 2 * PtEdge + 1 : page == PtOlderEnd ? 2 * PtOlder + 1 : 2 * page;
}
static inline uint64_t pt_linear(unsigned page) { return PT_AT + 0x1000 * (uint64_t)pt_place(page); }
static inline uint64_t pt_hole(uint32_t cpu) { return PT_AT + 0x1000 * (uint64_t)(PtHoleAt + cpu); }
static inline unsigned pt_frame(unsigned process, unsigned page) { return PtFrames + process * PtEach + page; }
static inline int pt_fits(uint32_t cpus) { return cpus && cpus <= PtRegion - PtHoles && cpus <= 512 - PtHoleAt; }
_Static_assert(2 * PtEach < PtHoleAt, "the holes lie behind the pages");

/** Fill in the tables of a process.
 * @param at   the zeroed region, `phys` its address.
 * @param from the top table that is in use, with its entries for the memory one to one. */
static inline void pt_tables(uint64_t *at, uint64_t phys, const uint64_t *from, unsigned process)
{
    volatile uint64_t *table = at + 512 * (uint64_t)PtTables * process; /* volatile: no memcpy call without a C runtime */
    const uint64_t self = phys + 0x1000 * (uint64_t)PtTables * process;
    for (unsigned i = 0; i < 512; ++i) table[i] = from[i];
    table[PtEntry] = (self + 0x1000) | 7;
    table[512] = (self + 0x2000) | 7;
    table[1024] = (self + 0x3000) | 7;
    for (unsigned p = 0; p < PtEach; ++p) table[1536 + pt_place(p)] = (phys + 0x1000 * (uint64_t)pt_frame(process, p)) | 7;
}

/* ---- the programs ---- */
/** Places in the block of a processor, which RBX has: dl_go(). `passes` has a quadword for each page. */
typedef struct { uint32_t passes, left, hole; } PtPlaces;

static inline volatile uint8_t *pt_put(volatile uint8_t *to, uint64_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) *to++ = (uint8_t)(value >> 8 * i);
    return to;
}
/** inc qword [rbx+at] or dec qword [rbx+at]: 7 bytes. */
static inline volatile uint8_t *pt_step(volatile uint8_t *to, int down, uint32_t at)
{
    return pt_put(pt_put(to, down ? 0x8bff48 : 0x83ff48, 3), at, 4);
}
/** dec qword [rbx+left]; jnz back; int DlEnd: 15 bytes.
 * @param back from the end of the JNZ. */
static inline void pt_again(volatile uint8_t *to, uint32_t left, int back)
{
    to = pt_step(to, 1, left);
    to = pt_put(pt_put(to, 0x850f, 2), (uint32_t)back, 4);
    (void)pt_put(to, 0xcd | DlEnd << 8, 2);
}
/** The program of a page.
 * RING: inc [passes]; nop; nop; dec [left]; jz end; jmp to the next page; end: int DlEnd.
 * LOOP: again: inc [passes]; dec [left]; jnz again; int DlEnd.
 * CALL: again: call PtCalled; and as LOOP. PtCalled is a RET.
 * EDGE: jmp again; four bytes before the end of the page again: inc [passes]; the rest as LOOP.
 * FAULTY: mov rax, [rbx+hole]; inc qword [rax]; inc [passes]; dec [left]; jnz to the first; int DlEnd.
 * OLDER: mov rax, [rbx+hole]; inc qword [rax]; jmp to four bytes before the end of the page: inc [passes] of
 *        PtOlderEnd; dec [left]; jnz to the first; int DlEnd.
 * USER: again: syscall; dec [left]; jnz again; int DlEnd. PtKernel: inc [passes]; sysretq. */
static inline void pt_program(uint8_t *page, unsigned which, const PtPlaces *in)
{
    volatile uint8_t *to = page;
    const uint32_t passes = in->passes + 8 * which;
    if (which < PtRing) {
        to = pt_put(pt_step(to, 0, passes), 0x9090, 2);
        to = pt_step(to, 1, in->left);
        to = pt_put(pt_put(to, 0x840f, 2), 5, 4);
        to = pt_put(pt_put(to, 0xe9, 1), (uint32_t)(pt_linear((which + 1) % PtRing) - pt_linear(which) - 27), 4);
        (void)pt_put(to, 0xcd | DlEnd << 8, 2);
    } else if (which == PtLoop) pt_again(pt_step(to, 0, passes), in->left, -20);
    else if (which == PtCall) {
        to = pt_put(pt_put(to, 0xe8, 1), (uint32_t)(pt_linear(PtCalled) - pt_linear(PtCall) - 5), 4);
        pt_again(pt_step(to, 0, passes), in->left, -25);
    } else if (which == PtCalled) (void)pt_put(to, 0xc3, 1);
    else if (which == PtEdge) {
        (void)pt_put(pt_put(to, 0xe9, 1), 0xffc - 5, 4);
        (void)pt_put(page + 0xffc, 0x83ff48 | (uint64_t)(passes & 0xff) << 24, 4);
    } else if (which == PtEdgeEnd) pt_again(pt_put(to, (in->passes + 8 * PtEdge) >> 8, 3), in->left, -20);
    else if (which == PtFaulty) {
        to = pt_put(pt_put(to, 0x838b48, 3), in->hole, 4);
        to = pt_step(pt_put(to, 0x00ff48, 3), 0, passes);
        pt_again(to, in->left, -30);
    } else if (which == PtOlder) {
        to = pt_put(pt_put(to, 0x838b48, 3), in->hole, 4);
        (void)pt_put(pt_put(pt_put(to, 0x00ff48, 3), 0xe9, 1), 0xffc - 15, 4);
        (void)pt_put(page + 0xffc, 0x83ff48 | (uint64_t)((in->passes + 8 * PtOlderEnd) & 0xff) << 24, 4);
    } else if (which == PtOlderEnd) pt_again(pt_put(to, passes >> 8, 3), in->left, -0x1010);
    else if (which == PtUser) pt_again(pt_put(to, 0x050f, 2), in->left, -15);
    else if (which == PtKernel) (void)pt_put(pt_step(to, 0, passes), 0x070f48, 3);
}

/* ---- the sites ---- */
typedef struct { uint8_t page; uint16_t at; } PtSite;
static inline unsigned pt_sites_of(unsigned page)
{
    return page < PtRing ? 2 + (page & 1) : page < PtTraps || page == PtOlderEnd || page == PtKernel;
}
/** The n-th site, in the order of the pages. An instruction runs once in a pass, so each hits once. */
static inline PtSite pt_site(unsigned n)
{
    PtSite s = {0, 0};
    while (n >= pt_sites_of(s.page)) n -= pt_sites_of(s.page++);
    s.at = (uint16_t)(s.page < PtRing ? (n ? 6 + n : 0) : s.page == PtCall ? 5 : s.page == PtEdge ? 0xffc : s.page == PtFaulty ? 7 :
                      s.page == PtOlderEnd ? 3 : 0);
    return s;
}

/* ---- the parts ---- */
/** What a processor does next. */
typedef enum {
    PtGoRing = 1, PtGoLoop, PtGoCall, PtGoEdge, PtGoTimer, PtGoBetween, PtGoOther, PtGoFault, PtGoOrder, PtGoOlder, PtGoSyscall,
    PtGoTurn
} PtGo;
/** How often each processor does it. Behind each part all rest for as long as it took, so in three seconds a part of
 * T seconds makes 1.5 s + T/2 of traps at most, and 2.25 s are too much (ip_trap_many()). The longest part, CALL, makes
 * 3000 exits. So only HOT pauses a page, unless an exit takes more than 0.5 ms. In trial 595 it was less than 0.25 ms on
 * one processor, 0.45 ms on two and 0.31 ms on four: the time from the end of the firmware, or from the last reset of a
 * processor, to the power-off, by the exits of one processor. A slower machine ends in TRAP TOLD. */
enum {
    PtRounds = 50,   /**< through the ring */
    PtLoops = 2000, PtCalls = 1000, PtEdges = 1000, PtFaults = 200, PtOrders = 200, PtSyscalls = 200,
    PtOlders = 7,    /**< each with a frame in another 2 MiB, where nothing has run: regions 2 to 8 of the fixture */
    PtTurn = 1000,   /**< passes in a turn of HOT and COOL */
    PtHotMs = 4500,  /**< until the page has to be paused: a window, and the turn in which it ends. No longer: with the lock
                      *   held for nearly all of a trap, the tracking ends itself behind five seconds (ip_track_spent()) */
    PtCoolMs = 13000, /**< three windows, whenever the first one begins */
    PtTicks = 200,   /**< timer interrupts at most: with one always waiting the program would never get on */
    PtCount = 20000  /**< of the timer for the first one. Each has so much more time than the one before: with equal
                      *   times all of trial 574 came in the exit that leads back into the page, and none at a hit */
};
_Static_assert(PtRounds * (PtRing + PtRingSites) + 3 * PtTicks <= 3 * PtCalls && PtLoops + 3 * PtTicks <= 3 * PtCalls, "CALL is the longest part");
_Static_assert(PtCoolMs > 4 * 1000 * IpTrapWindow, "COOL lasts for whole windows");
_Static_assert(PtHotMs >= 1000 * IpTrapWindow + 3 * PtTurn / 2, "HOT lasts for a window and a turn, at 0.5 ms an exit");

/* ---- the verdict ---- */
/** Of one page with its sites, for all processors, since the part began. */
typedef struct { uint64_t passes, hits, interrupted, visits, resumed, waits, silent; } PtSeen;
typedef struct {
    uint64_t passes, hits, visits, resumed;
    uint64_t older; /**< so many visits more are right too */
    int more;    /**< 1: interrupts can lead to more visits, also with RF = 1 */
    int between; /**< 1: one has to come between a hit and its instruction */
} PtWant;
/** What a part has to show at a page that has sites. For PtLoop in PtGoOrder that is pt_order(). */
static inline PtWant pt_want(PtGo go, unsigned page, uint64_t cpus)
{
    PtWant w = {0, 0, 0, 0, 0, go == PtGoTimer || go == PtGoBetween, 0};
    if ((go == PtGoRing || go == PtGoTimer || go == PtGoOther) && page < PtRing) {
        w.passes = cpus * PtRounds;
        if (go != PtGoOther) w.hits = w.visits = w.passes;
    } else if ((go == PtGoLoop || go == PtGoBetween) && page == PtLoop) {
        w.between = go == PtGoBetween;
        w.passes = w.hits = cpus * PtLoops;
        w.visits = cpus;
    } else if (go == PtGoCall && page == PtCall) {
        w.passes = w.hits = cpus * PtCalls;
        w.visits = w.passes + cpus;
    } else if (go == PtGoEdge && page == PtEdge) {
        w.passes = w.hits = cpus * PtEdges;
        w.visits = cpus;
    } else if (go == PtGoFault && page == PtFaulty) {
        w.passes = w.hits = w.resumed = cpus * PtFaults;
        w.visits = 2 * w.passes;
    } else if (go == PtGoOrder && page == PtLoop) w.passes = cpus * PtOrders;
    else if (go == PtGoOlder && page == PtOlderEnd) {
        w.passes = w.hits = w.visits = PtOlders + 1; /* the first is no try */
        w.older = PtOlders;
    } else if (go == PtGoSyscall && page == PtKernel) w.passes = w.hits = w.visits = cpus * PtSyscalls;
    return w;
}
/** The visits come before the hits: whoever does not leave a page misses the sites of the next one too, and the
 * name has to say what is wrong.
 * @param s one site, with the visits of its page.
 * @return NULL or the name of a stop. */
static inline const char *pt_verdict(const PtWant *want, const PtSeen *s)
{
    if (s->passes != want->passes) return "TRAP PASSES";
    if (s->visits < want->visits) return "TRAP NOT LEFT";
    if (s->visits > want->visits + want->older && !want->more) return "TRAP VISITS";
    if (s->waits) return "TRAP WAITS";
    if (s->silent) return "TRAP SILENT";
    if (s->interrupted > s->hits || s->hits - s->interrupted < want->hits) return "TRAP MISSED";
    if (s->hits - s->interrupted > want->hits) return "TRAP TWICE";
    if (want->between && !s->interrupted) return "TRAP NOT INTERRUPTED";
    return s->resumed < want->resumed || (s->resumed > want->resumed && !want->more) ? "TRAP RESUMED" : 0;
}
/** The part ORDER: `runs` visits, each beginning at an instruction that has both breakpoints.
 * @param own   #DBs that the guest's handler has seen.
 * @param first written: 1 if the guest's #DB came before the fetch fault.
 * @return NULL or the name of a stop. */
static inline const char *pt_order(uint64_t runs, uint64_t own, const PtSeen *s, int *first)
{
    *first = !s->hits;
    if (s->passes != runs || own != runs) return "TRAP PASSES";
    if (s->waits) return "TRAP WAITS";
    if (!s->hits) return s->resumed == runs && s->silent == runs ? 0 : "TRAP ORDER";
    return s->hits - s->interrupted == runs && !s->silent ? 0 : "TRAP ORDER";
}
/** The part HOT, when the page is paused: each pass of all turns but the last one has hit, and some of that one.
 * @return NULL or the name of a stop. */
static inline const char *pt_hot(uint64_t passes, uint64_t hits, uint64_t turns)
{
    if (!turns || passes != turns * PtTurn) return "TRAP PASSES";
    return hits < passes - PtTurn ? "TRAP MISSED" : hits > passes ? "TRAP TWICE" : 0;
}
#endif
