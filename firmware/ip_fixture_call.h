/** @file The guest that shows what ip_calls.h promises: every call of a watched process into a library is counted, by
 * its function and its return address, on every processor.
 *
 * All processors run the same pages at CPL 3, and count in blocks of their own what they have run. A pass of a program
 * makes a known number of calls at known places, so the guest's numbers stand against the hypervisor's. A second process
 * has the same programs at the same addresses in other frames, and nothing of it may be counted.
 *
 * This header has the call and the parts without a machine: the pages, the programs, the places, the verdict.
 * Host test: lab/tests/ip_fixture_call_test.c.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46; from 1292 on of vol. 3, 24594 Rev. 3.39. */
#ifndef HV_IP_FIXTURE_CALL_H
#define HV_IP_FIXTURE_CALL_H
#include "ip_calls.h"
#include "ip_fixture_trap.h" /* pt_put(), pt_step(), pt_again() */

/** Run all parts on all processors, also on a single one. Called as ip_fixture_trap() is, and leaves the machine as that
 * does. One line for each part, with the sums of all processors:
 *
 *   IP:CALL:<part>:PASSES=:CALLS=:RETURNS=:PLACES=:EXITS=
 *
 *   MAIN    three calls in a pass: two of one function from two places, and one of another function
 *   BACK    a library function calls one of the program. The way back into the library looks like a call: its function is
 *           the instruction behind the CALL in the library, and the top of the stack is still the outer return address
 *   JUMP    the program jumps into a library. The top of the stack is the return address of the CALL before the jump
 *   WAIT    a library function makes a system call, and the kernel runs the second process before it comes back, as a
 *           system does with a thread that waits. The RET behind the SYSCALL looks like a call then, with a place of its
 *           own. The program's place must not have more than its calls
 *   EARLY   calls into a library that nobody has named: no count
 *   LATE    the same calls behind its name, though its page has run before
 *   OTHER   MAIN in the second process: no count
 *   EDGE    an instruction that begins in a page of the program and ends in one of a library. No root would have both, so
 *           it would go round for ever: it has to end within CfStuckMs, and it is no call
 *   HOT     MAIN without a rest until the view is paused. The processors take turns. Paused, the programs run on and
 *           nothing is counted; behind IpCallsAgain each call counts again
 *   FULL    each call has a top of the stack of its own, until there is no place left. The calls beyond that are
 *           `unplaced`, and none is lost
 *   END     the tracking has ended, and the view with it: MAIN runs and nothing is counted
 *
 * In front of its own line HOT says twice what the rule of ip_trap_many() has to judge by: before its rest, and when the
 * view is paused or HOT gives up. GAPS is a line for each length that a gap had:
 *
 *   IP:CALL:COST:TURNS=:WAY=:LEAST=:HIT=:SUM=:WINDOW=:JUDGED=:AT=
 *   IP:CALL:GAPS:BITS=:IN=:OUT=
 *
 *   WAY, LEAST, HIT  `way` and both of `least` in IpTraps, in ticks. 0: not known, as WAY and HIT are without a trap
 *   SUM, WINDOW      of the last window that was judged: the ticks that counted, and its length. The view is paused if
 *                    SUM is more than 3/4 of WINDOW
 *   JUDGED, AT       the TSC at the end of that window, and when LEAST became as short as it is
 *   BITS, IN, OUT    how many gaps between two exits had so many significant bits: IN behind a way into a library, OUT
 *                    behind one out of it. All since the view began, so the second time less the first is HOT
 *
 * A failure is a line IP:CALL:FAIL and a stop: "CALL PASSES" (the program itself went wrong), "CALL MISSED", "CALL TWICE",
 * "CALL RETURNS", "CALL PLACE" (a count where nobody has called), "CALL UNPLACED", "CALL NOT PAUSED" (HOT), "CALL PAUSED"
 * (any other part), "CALL TRACK OVER" (the tracking has ended by itself: OVER= is its IpTrackOver), "CALL TOLD" (the view
 * is not in the state that it should be in), "CALL VECTOR" (an event that nobody has raised), "CALL STUCK", "CALL NOT
 * STARTED", "CALL MEMORY", or a name of ip_watch(), ip_track_order(), ip_calls_order() or ip_start_build().
 * @param send one message: the APIC ID and the low half of the ICR. */
void ip_fixture_call(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low));

/* ---- memory ---- */
typedef enum { CfWatched, CfUnwatched, CfProcesses } CfProcess;
/** Pages of a process, for all processors. */
typedef enum {
    CfMain, CfBack, CfJump, CfCallsLate, CfMany, CfWaits,
    CfCalled,             /**< of the program, for the library: a RET */
    CfEdge,
    CfPrograms,           /**< all before this one are the program's */
    CfLibrary = CfPrograms,
    CfLate,               /**< a library with a name of its own */
    CfEdgeEnd,            /**< a library behind CfEdge in the linear addresses: cf_linear() */
    CfKernel,             /**< at CPL 0, where LSTAR leads to */
    CfEach
} CfPage;
/** Functions of CfLibrary, by their place in the page. */
enum { CfOne = 0, CfCallsBack = 0x10, CfTwo = 0x20, CfPops = 0x30, CfWait = 0x40 };
enum {
    CfTables = 4,                       /**< of a process: top, and one on each level below */
    CfFrames = CfTables * CfProcesses,  /**< where the pages begin in the region */
    CfRegion = CfFrames + CfEach * CfProcesses,
    CfEntry = 254                       /**< of the top table. The fixture's map leaves it empty */
};
#define CF_AT ((uint64_t)CfEntry << 39)

/** Place of a page in the page table. Only CfEdgeEnd has a neighbour in front of it. */
static inline unsigned cf_place(unsigned page) { return page == CfEdgeEnd ? 2 * CfEdge + 1 : 2 * page; }
static inline uint64_t cf_linear(unsigned page) { return CF_AT + 0x1000 * (uint64_t)cf_place(page); }
static inline unsigned cf_frame(unsigned process, unsigned page) { return CfFrames + process * CfEach + page; }

/** Fill in the tables of a process.
 * @param at   the zeroed region, `phys` its address.
 * @param from the top table that is in use, with its entries for the memory one to one. */
static inline void cf_tables(uint64_t *at, uint64_t phys, const uint64_t *from, unsigned process)
{
    volatile uint64_t *table = at + 512 * (uint64_t)CfTables * process; /* volatile: no memcpy call without a C runtime */
    const uint64_t self = phys + 0x1000 * (uint64_t)CfTables * process;
    for (unsigned i = 0; i < 512; ++i) table[i] = from[i];
    table[CfEntry] = (self + 0x1000) | 7;
    table[512] = (self + 0x2000) | 7;
    table[1024] = (self + 0x3000) | 7;
    for (unsigned p = 0; p < CfEach; ++p) table[1536 + cf_place(p)] = (phys + 0x1000 * (uint64_t)cf_frame(process, p)) | 7;
}

/* ---- the programs ---- */
/** Places in the block of a processor, which RBX has: dl_go(). `passes` has a quadword for each page. `word` is the
 * last top of the stack that CfMany has made. `home` and `away` have the top tables of the process that runs and of the
 * other one, for CfKernel. */
typedef struct { uint32_t passes, left, word, home, away; } CfPlaces;

/** CALL or JMP with a signed displacement of 32 bits: 5 bytes. @param from the address of the instruction. */
static inline volatile uint8_t *cf_go(volatile uint8_t *to, unsigned opcode, uint64_t from, uint64_t target)
{
    return pt_put(pt_put(to, opcode, 1), (uint32_t)(target - from - 5), 4);
}
/** The program of a page. Each one but CfMany begins with a CALL, so the return address is 5 bytes behind its start.
 * MAIN: again: call CfOne; call CfOne; call CfTwo; inc [passes]; dec [left]; jnz again; int DlEnd.
 * BACK, CALLSLATE, WAITS: again: call CfCallsBack, or CfLate, or CfWait; the rest as MAIN.
 * JUMP: again: call t; the rest as MAIN; t: jmp CfTwo.
 * MANY: again: inc [word]; push [word]; jmp CfPops; behind: the rest as MAIN.
 * EDGE: jmp again; four bytes before the end of the page again: inc [passes]; in CfEdgeEnd the rest as MAIN.
 * LIBRARY: CfOne: ret. CfCallsBack: call CfCalled; ret. CfTwo: ret. CfPops: pop rax; jmp behind. CfWait: syscall; ret.
 * KERNEL: mov rax, [away]; mov cr3, rax; mov rax, [home]; mov cr3, rax; sysretq. Both processes have it at this address.
 * CALLED, LATE: ret. */
static inline void cf_program(uint8_t *page, unsigned which, const CfPlaces *in)
{
    volatile uint8_t *to = page;
    const uint64_t at = cf_linear(which), library = cf_linear(CfLibrary);
    const uint32_t passes = in->passes + 8 * which;
    switch (which) {
    case CfMain:
        to = cf_go(to, 0xe8, at, library + CfOne);
        to = cf_go(to, 0xe8, at + 5, library + CfOne);
        to = cf_go(to, 0xe8, at + 10, library + CfTwo);
        pt_again(pt_step(to, 0, passes), in->left, -35);
        break;
    case CfBack:
    case CfCallsLate:
    case CfWaits:
        to = cf_go(to, 0xe8, at, which == CfBack ? library + CfCallsBack : which == CfWaits ? library + CfWait : cf_linear(CfLate));
        pt_again(pt_step(to, 0, passes), in->left, -25);
        break;
    case CfJump:
        to = cf_go(to, 0xe8, at, at + 27);
        pt_again(pt_step(to, 0, passes), in->left, -25);
        (void)cf_go(page + 27, 0xe9, at + 27, library + CfTwo);
        break;
    case CfMany:
        to = pt_put(pt_put(pt_step(to, 0, in->word), 0xb3ff, 2), in->word, 4);
        to = cf_go(to, 0xe9, at + 13, library + CfPops);
        pt_again(pt_step(to, 0, passes), in->left, -38);
        break;
    case CfEdge:
        (void)cf_go(to, 0xe9, at, at + 0xffc);
        (void)pt_put(page + 0xffc, 0x83ff48 | (uint64_t)(passes & 0xff) << 24, 4);
        break;
    case CfEdgeEnd: pt_again(pt_put(to, (in->passes + 8 * CfEdge) >> 8, 3), in->left, -20); break;
    case CfLibrary:
        (void)pt_put(page + CfOne, 0xc3, 1);
        (void)pt_put(cf_go(page + CfCallsBack, 0xe8, at + CfCallsBack, cf_linear(CfCalled)), 0xc3, 1);
        (void)pt_put(page + CfTwo, 0xc3, 1);
        (void)cf_go(pt_put(page + CfPops, 0x58, 1), 0xe9, at + CfPops + 1, cf_linear(CfMany) + 18);
        (void)pt_put(page + CfWait, 0xc3050f, 3);
        break;
    case CfKernel:
        to = pt_put(pt_put(pt_put(to, 0x838b48, 3), in->away, 4), 0xd8220f, 3);
        to = pt_put(pt_put(pt_put(to, 0x838b48, 3), in->home, 4), 0xd8220f, 3);
        (void)pt_put(to, 0x070f48, 3);
        break;
    case CfCalled:
    case CfLate: (void)pt_put(to, 0xc3, 1); break;
    }
}

/* ---- the parts ---- */
/** What a processor does next. */
typedef enum { CfGoMain = 1, CfGoBack, CfGoJump, CfGoWait, CfGoLate, CfGoOther, CfGoEdge, CfGoMany, CfGoTurn } CfGo;
/** How often each processor does it. A call is two exits, one into the library and one out of it. Behind each part all
 * rest for as long as it took, so that only HOT pauses the view. A machine that is too slow for that ends in CALL PAUSED.
 * How slow that is depends on how many exits run at the same time. In the run test they come one after the other: there
 * 0.25 ms for an exit is not too slow on eight processors, and 0.5 ms is not on four, but is on eight. */
enum {
    CfRounds = 200,       /**< passes of a part */
    CfEdges = 200,
    CfTurn = 200,         /**< passes in a turn of HOT */
    CfPiece = 256,        /**< calls of FULL between two rests, of all processors together */
    CfBeyond = 100,       /**< calls of FULL that find no place */
    CfHotMs = PtHotMs,    /**< until the view has to be paused */
    CfStuckMs = 60000
};
/** A place that the call view has to show: a function, and where it was called from. `away`: the processor leaves the
 * process from there, so no way back into the program follows. */
typedef struct { uint8_t go, page, library; uint16_t back, function; uint8_t away; } CfWay;
static const CfWay cf_way[] = {
    {CfGoMain, CfMain, CfLibrary, 5, CfOne},
    {CfGoMain, CfMain, CfLibrary, 10, CfOne},
    {CfGoMain, CfMain, CfLibrary, 15, CfTwo},
    {CfGoBack, CfBack, CfLibrary, 5, CfCallsBack},
    {CfGoBack, CfBack, CfLibrary, 5, CfCallsBack + 5}, /* the way back from CfCalled */
    {CfGoJump, CfJump, CfLibrary, 5, CfTwo},
    {CfGoLate, CfCallsLate, CfLate, 5, 0},
    {CfGoWait, CfWaits, CfLibrary, 5, CfWait, 1},
    {CfGoWait, CfWaits, CfLibrary, 5, CfWait + 2}, /* the RET behind the SYSCALL, with the return address of the call */
};
enum { CfWays = sizeof cf_way / sizeof cf_way[0] };
static inline uint64_t cf_function(unsigned way) { return cf_linear(cf_way[way].library) + cf_way[way].function; }
static inline uint64_t cf_back(unsigned way) { return cf_linear(cf_way[way].page) + cf_way[way].back; }
/** Which place is it? @return CfWays: none that a part makes. */
static inline unsigned cf_way_of(uint64_t function, uint64_t back)
{
    unsigned way = 0;
    while (way < CfWays && (cf_function(way) != function || cf_back(way) != back)) ++way;
    return way;
}

/* ---- the verdict ---- */
/** Of all processors, since the part began. */
typedef struct {
    uint64_t passes, calls, returns, unplaced;
    uint64_t way[CfWays]; /**< the counts of the places */
    uint64_t strange;     /**< counts of places that cf_way[] does not have */
} CfSeen;
/** @param passes that the programs have to make.
 * @param named  0: the library of the part has no name, or its process is not watched, so nothing counts.
 * @return NULL or the name of a stop. What is missing comes before what is too much: whoever misses a way out of a
 *         library misses the next call too. */
static inline const char *cf_verdict(CfGo go, uint64_t passes, int named, const CfSeen *s)
{
    uint64_t all = 0, out = 0;
    if (s->passes != passes) return "CALL PASSES";
    for (unsigned n = 0; n < CfWays; ++n) {
        const uint64_t want = named && cf_way[n].go == go ? passes : 0;
        all += want;
        if (!cf_way[n].away) out += want;
        if (s->way[n] < want) return "CALL MISSED";
    }
    for (unsigned n = 0; n < CfWays; ++n)
        if (s->way[n] > (named && cf_way[n].go == go ? passes : 0)) return "CALL TWICE";
    if (s->strange) return "CALL PLACE";
    if (s->unplaced) return "CALL UNPLACED";
    if (s->calls != all) return s->calls < all ? "CALL MISSED" : "CALL TWICE";
    return s->returns != out ? "CALL RETURNS" : 0;
}
/** The part HOT, when the view is paused: each call of all turns but the last one is counted, and some of that one.
 * @return NULL or the name of a stop. */
static inline const char *cf_hot(uint64_t passes, uint64_t calls, uint64_t turns)
{
    if (!turns || passes != turns * CfTurn) return "CALL PASSES";
    return calls < 3 * (passes - CfTurn) ? "CALL MISSED" : calls > 3 * passes ? "CALL TWICE" : 0;
}
/** The ways back into the program in HOT, FULL and END.
 * @param open so many calls may be without one: the pause of HOT can come inside a call. More ways back than calls
 *        are too many as well, as the difference has no sign.
 * @return NULL or the name of a stop. */
static inline const char *cf_returns(uint64_t calls, uint64_t returns, uint64_t open)
{
    return calls - returns > open ? "CALL RETURNS" : 0;
}
/** The part FULL. @param places in use before it. @param calls that it has made, each with a place of its own.
 * @return NULL or the name of a stop. */
static inline const char *cf_full(uint64_t places, uint64_t calls, uint64_t counted, uint64_t now, uint64_t unplaced)
{
    if (counted != calls) return counted < calls ? "CALL MISSED" : "CALL TWICE";
    if (now != IpCallMost) return "CALL PLACE";
    return unplaced != places + calls - IpCallMost ? "CALL UNPLACED" : 0;
}
#endif
