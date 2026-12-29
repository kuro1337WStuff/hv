/** @file The call view: which functions of its libraries does the watched process call, from where, and how often?
 *
 * The PC names the libraries by their addresses. Everything else of the process is the program, so code that it
 * has unpacked is too. The process has two roots then: W, in which the program runs and no library, and L, in which
 * it is the other way round. The first fetch on the other side is an exit 400h (24593 Rev. 3.46, physical p. 1264;
 * bit 4 of EXITINFO1, p. 1038), and the processor goes on in the other root. No right changes, so no other
 * processor has to leave the guest for it. A frame that has run below CPL 3 runs in both.
 *
 * A way from the program into a library counts as a call. RIP is the function then, and the top of the stack is the
 * return address, as a near CALL pushes it (24594 Rev. 3.39, physical p. 1463). A place is a function together
 * with a return address: its calls are counted, with the time of the first and of the last one. There is no record
 * of a single call.
 *
 * What a count is worth. The processor does not say why it fetches there, so these look like a call too:
 * - a thread that goes on in a library, on a processor whose last one was in the program. A processor also comes to the
 *   process on the program's side, so the same thread does it each time that another process has run while it waited.
 *   Behind a system call it goes on at the RET behind the SYSCALL, and the top of its stack is a true return address: the
 *   one in the library that has called that function;
 * - an exception or an APC, whose handler the system begins in a library;
 * - the way back into a library from a function of the program that it has called;
 * - a jump, whose top of the stack is the return address of an earlier call.
 * All but the last add nothing to the count of a place that the program calls from, as they begin at another function or
 * have another top of the stack. One case does: a thread that is stopped in front of the first instruction of a function,
 * and goes on behind another process, has its call counted twice.
 * So the PC marks a place whose return address lies in a named library (ip_calls_named()): the program has not called
 * there, unless a library has called it and it ends with a jump into one. In front of all other return addresses the PC
 * looks for a CALL, as the top of the stack can be any word.
 *
 * What it does not see: calls from one library to another; library code that the program has copied; calls into a
 * library that has not been named yet; calls into a page that runs in both roots, as one of a library also does behind
 * an instruction of the program that reaches into it, until it is written; and what happens while the view is paused.
 * Behind ip_calls_again() a processor is on the side that it had before the pause, so `returns` can have one too many
 * for each of them.
 *
 * The view is paused as a whole when its exits and those of the page traps take too much of the time. What was
 * counted until then stays, with the time at which it stopped: IpCallsSeen.stopped. Behind ip_calls_again() the
 * counts go on, and IpCallsSeen.missed says for how long nobody has counted.
 *
 * Pure: no lock, no table, no clock. Everything of IpCalls changes with the lock of the map held. A `tsc` is what
 * the guest reads. Host test: lab/tests/ip_calls_test.c. */
#ifndef HV_IP_CALLS_H
#define HV_IP_CALLS_H
#include <intrin.h>
#include <stdint.h>

/** Starting values, none of them measured. */
enum {
    IpCallRanges = 256,         /**< libraries */
    IpCallBits = 13,
    IpCallPlaces = 1 << IpCallBits, /**< of the table */
    IpCallMost = 6144           /**< of them in use at most, so that a search is short and ends */
};

/** Where may a frame of the process run? */
typedef enum {
    IpCallBoth,    /**< in W and in L: no view is on, or it has run below CPL 3 */
    IpCallProgram, /**< in W */
    IpCallLibrary  /**< in L */
} IpCallSide;
/** What a fetch from a frame of such a side comes to. */
typedef enum {
    IpCallStays, /**< this processor is on that side */
    IpCallMoves, /**< it changes the root, and that is no call */
    IpCallComes  /**< it changes the root, and that is a call: ip_calls_count() has to follow */
} IpCallWay;
typedef enum {
    IpCallsNever,
    IpCallsOn,
    IpCallsHot,       /**< paused */
    IpCallsOverOrder,
    IpCallsOverTrack  /**< it ends with the tracking */
} IpCallsState;
/** What ip_calls_order() of ip_calling.h is asked for: a library, going on behind a pause, the end. */
typedef enum { IpCallsName, IpCallsAgain, IpCallsEnd } IpCallsOrder;

typedef struct { uint64_t from, to; } IpCallRange; /**< linear; `to` is behind the last byte */
/** The PC reads it as it is. */
typedef struct {
    uint64_t function;
    uint64_t back;        /**< the top of the stack; 0: it could not be read, or it is 0 */
    uint64_t count;       /**< 0: a free place */
    uint64_t first, last; /**< TSC. Two processors can differ a little, and `last` never goes back */
} IpCallPlace;
_Static_assert(sizeof(IpCallPlace) == 40, "the PC knows this layout");

/** Quadwords only: the PC gets them in this order. */
typedef struct {
    uint64_t number;   /**< of the views so far, and the ID of the last one. 0: there was none */
    uint64_t state;    /**< IpCallsState */
    uint64_t ranges;   /**< in use */
    uint64_t places;   /**< in use */
    uint64_t calls;    /**< all: the counts of the places and `unplaced` together */
    uint64_t unplaced; /**< of them those that have found no place */
    uint64_t returns;  /**< ways from a library into the program at CPL 3, calls of a library into it as well */
    uint64_t began;    /**< TSC */
    uint64_t stopped;  /**< TSC of the last pause or of the end, whichever has stopped the count; 0: neither yet */
    uint64_t pauses;
    uint64_t missed;   /**< ticks of the pauses that are over */
} IpCallsSeen;

/** One for all processors. Zeroed: there was no view. */
typedef struct {
    IpCallsSeen seen;
    IpCallRange range[IpCallRanges];
    IpCallPlace place[IpCallPlaces];
} IpCalls;
/** One processor. Zeroed: on the side of the program, where it has to be again whenever it comes to the process. */
typedef struct { uint8_t library; } IpCallCpu;

static inline const char *ip_calls_state_name(uint64_t state)
{
    return state == IpCallsOn ? "ON" : state == IpCallsHot ? "HOT" : state == IpCallsOverOrder ? "ORDER" :
           state == IpCallsOverTrack ? "TRACK" : "NEVER";
}

/* ---- orders ---- */
/** Name a library. If no view is on, a new one begins with it, and what the one before has counted is gone. In a
 * paused one the range counts from ip_calls_again() on. The caller sorts the frames anew: ip_calls_side().
 * @return NULL; "CALLS RANGE": empty, no whole pages, with the first page, or not in the lower half of 48 bits,
 *         where programs are; "CALLS TWICE": an earlier range has all of it; "CALLS RANGES": IpCallRanges are in
 *         use. Then nothing has changed. */
static inline const char *ip_calls_name(IpCalls *c, uint64_t from, uint64_t to, uint64_t tsc)
{
    const int on = c->seen.state == IpCallsOn || c->seen.state == IpCallsHot;
    if (((from | to) & 0xfff) || from < 0x1000 || from >= to || to > UINT64_C(1) << 47) return "CALLS RANGE";
    if (!on) {
        const uint64_t number = c->seen.number + 1;
        __stosq((unsigned long long *)c, 0, sizeof *c / 8);
        c->seen.number = number;
        c->seen.state = IpCallsOn;
        c->seen.began = tsc;
    }
    for (unsigned i = 0; i < c->seen.ranges; ++i)
        if (from >= c->range[i].from && to <= c->range[i].to) return "CALLS TWICE";
    if (c->seen.ranges == IpCallRanges) return "CALLS RANGES";
    c->range[c->seen.ranges].from = from;
    c->range[c->seen.ranges++].to = to;
    return 0;
}
/** The exits take too much of the time. The caller lets every frame run in W.
 * @return 0: no view was counting, and nothing has changed. */
static inline int ip_calls_pause(IpCalls *c, uint64_t tsc)
{
    if (c->seen.state != IpCallsOn) return 0;
    c->seen.state = IpCallsHot;
    c->seen.stopped = tsc;
    ++c->seen.pauses;
    return 1;
}
/** @return NULL; "CALLS NOT PAUSED". */
static inline const char *ip_calls_again(IpCalls *c, uint64_t tsc)
{
    if (c->seen.state != IpCallsHot) return "CALLS NOT PAUSED";
    c->seen.state = IpCallsOn;
    if (tsc > c->seen.stopped) c->seen.missed += tsc - c->seen.stopped;
    return 0;
}
/** The view ends. Its counts stay for the PC until the next one begins.
 * @return 0: there is none, and nothing has changed. */
static inline int ip_calls_end(IpCalls *c, IpCallsState over, uint64_t tsc)
{
    if (c->seen.state != IpCallsOn && c->seen.state != IpCallsHot) return 0;
    if (c->seen.state == IpCallsOn) c->seen.stopped = tsc;
    c->seen.state = over;
    return 1;
}

/** Is this address in a library that the view has, also while it does not count? */
static inline int ip_calls_named(const IpCalls *c, uint64_t linear)
{
    for (unsigned i = 0; i < c->seen.ranges; ++i)
        if (linear >= c->range[i].from && linear < c->range[i].to) return 1;
    return 0;
}

/* ---- exits ---- */
/** @param linear by which the frame runs.
 * @param below  1: it has run below CPL 3. */
static inline IpCallSide ip_calls_side(const IpCalls *c, uint64_t linear, int below)
{
    if (c->seen.state != IpCallsOn || below) return IpCallBoth;
    return ip_calls_named(c, linear) ? IpCallLibrary : IpCallProgram;
}
/** A fetch was stopped. Where does this processor go on?
 * @param side of the frame that was fetched from.
 * @param cpl  another one than 3: it is neither a call nor a return. */
static inline IpCallWay ip_calls_go(IpCalls *c, IpCallCpu *own, IpCallSide side, unsigned cpl)
{
    if (side == IpCallBoth || own->library == (side == IpCallLibrary)) return IpCallStays;
    own->library = side == IpCallLibrary;
    if (cpl != 3) return IpCallMoves;
    if (own->library) return IpCallComes;
    ++c->seen.returns;
    return IpCallMoves;
}
/** Count a call.
 * @param back the top of the stack, or 0. */
static inline void ip_calls_count(IpCalls *c, uint64_t function, uint64_t back, uint64_t tsc)
{
    /* No _rotl64(): with /O1 that is a call, and the loader has no C runtime. */
    uint32_t at = (uint32_t)((function ^ (back << 32 | back >> 32)) * UINT64_C(0x9e3779b97f4a7c15) >> (64 - IpCallBits));
    IpCallPlace *p;
    ++c->seen.calls;
    while (p = &c->place[at], p->count && (p->function != function || p->back != back)) at = (at + 1) & (IpCallPlaces - 1);
    if (!p->count) {
        if (c->seen.places == IpCallMost) {
            ++c->seen.unplaced;
            return;
        }
        ++c->seen.places;
        p->function = function;
        p->back = back;
        p->first = p->last = tsc;
    }
    ++p->count;
    if (tsc > p->last) p->last = tsc;
}

/* ---- for the PC ---- */
/** The first place in use from this one on. A place stays where it is as long as the view has its number, so whoever
 * asks in several steps gets each one once.
 * @param which from 0 on. It becomes that of the place.
 * @return NULL: there is none. */
static inline const IpCallPlace *ip_calls_next(const IpCalls *c, uint64_t *which)
{
    for (; *which < IpCallPlaces; ++*which)
        if (c->place[*which].count) return &c->place[*which];
    return 0;
}
#endif
