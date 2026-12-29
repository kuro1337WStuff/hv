/** @file Written, then executed: which pages of the watched process are copied, and when.
 *
 * While a process is watched (ip_view.h) and tracking is on, no page is writable and executable at the
 * same time in its nested root W. The first fetch from a page ends in an exit: the page is copied,
 * loses the right to be written in both roots, and may run. The first write behind that, from whatever
 * process and through whatever address, ends in an exit too: the page may be written again, and no
 * longer run in W. So each content that a processor has written is copied before its first instruction,
 * and the layers of a packed program can be read one by one. What a device writes is found later: see below.
 *
 *   state     in W   in O   what is known
 *   Not       RW-    RWX    it has not run since tracking began. What was written to it nobody has seen
 *   Written   RW-    RWX    it has run, and was written since, or was open
 *   Run       R-X    R-X    what runs is what was copied, unless a device has written since
 *   Open      RWX    RWX    for a while only: see below
 *   Blind     RWX    RWX    it cannot be copied: memory of a device, or a watched top table
 *
 * O keeps the right to execute everywhere, so no other process has an exit but at a write to a page
 * that the watched one has run. Which frames these are is found by the faults alone.
 *
 * Code at CPL 0 runs in W as well, in the system calls and interrupts of the process. Its pages are
 * treated in the same way, or the frame of one that is given back and used by the process would be
 * writable and executable unseen. They are counted and not copied.
 *
 * Openings. An instruction that writes into its own page needs both rights at once, and would fault for
 * ever. It is known by a pair of faults: the same processor needs the other right to the same frame at
 * the same RIP and CR3, with no fault between. A page that changes sides IpTrackCycles times without a
 * quiet second is opened too: one thread may write what another one runs. The first opening of a page
 * lasts 1 ms, the next one 10 ms and all others 100 ms, until it is quiet for a second. Then it
 * is closed at the next exit, and has to fault again to run. What can delay that exit is said at
 * ip_track_due(). At its closing the page is looked at once more, also if the tracking ends before.
 *
 * Devices. The nested tables are those of a processor; a device has the tables of an IOMMU, and where that
 * translates nothing for it, "no address translation or access checking is performed" (48882 Rev. 3.11,
 * physical p. 114). So a write of a device (DMA) makes no exit, and a program can ask its system for one.
 * To take the right to write away from the device is no way to see it: an IOMMU has no means "to signal a
 * device that it should attempt to retry an access" (p. 52), and the write would be lost. Only a device with
 * ATS and PRI can ask for a page first (p. 46), and PRI is optional (p. 27). But in state Run no processor of
 * the guest can write to the page. If it has another content than at the last look, somebody else has written
 * it: a device, or the firmware in SMM. So the pages in state Run are compared with their copies, or by the
 * hash where the store has none: some of them in turn at the exits of a processor in W, which exits at its
 * interrupts for that; each one before it becomes Written; and all at the end. One with another content is
 * copied, gets a record with IpTrackDevice, and loses the right to run. The caches hide no such write from a
 * look, as "all external bus-mastering devices participate in this cache-coherency protocol" (24593
 * Rev. 3.46, physical p. 656); a device that is allowed to write without that (NoSnoop, 48882 p. 119) is not
 * covered by this sentence.
 *
 * What is not seen:
 * - a content that is written, run and overwritten within one opening. Openings are counted for each
 *   page, with the longest one, and whether the page was another one behind it: that is where to look;
 * - a content that a device has brought into a page in state Run, if another one replaces it before the next
 *   look. The page is named by IpTrackDevice all the same, with the time since its last look, unless the last
 *   content is the old one: that leaves no trace. `gap` and `gap_hashed` are the longest times between two
 *   looks at a page.
 *   There is no look at all pages at a breakpoint or before a copy of the process (ip_copy.h): a hit is an
 *   exit like any other, at which some are compared in turn if the rest is over;
 * - whose content a device has brought, if the system has given the frame to somebody else since the page ran.
 *   The record has IpTrackPassed if the address of the last run does not lead to the frame any more, or by no
 *   way that can be read. Without that mark it still does, or no address is known;
 * - a frame that code at CPL 0 has run first and CPL 3 runs behind it with no write between, or with one
 *   while the page is open for that code. Both must have it mapped for that;
 * - an older content on a processor that did not write the page (24593 Rev. 3.46, physical pages). If the
 *   writer signals that it is done, "the target thread must then execute a serializing instruction"
 *   (p. 671), and a program can leave that out. If the change is a single store within an aligned quadword,
 *   it need not, and can meet old and new instructions side by side (the same page). An exit is not counted
 *   on to end that: VMRUN is not in the list of serializing instructions (p. 675), and where p. 666 calls a
 *   #VMEXIT serializing, it speaks of the write buffers and not of what has been fetched;
 * - what a frame held before its first run. `First` says that the copy may be older than the tracking,
 *   as the page of a library is.
 *
 * Bounds. The store holds IpTrackRecords records, and IpTrackCopies pages, each with the record that it
 * was made for. Of what does not fit, the first or the last is kept, as the order says. A content that the
 * end of an opening shows first gets one of IpTrackHalf copies, so that one loop does not fill the store;
 * behind that it has no record. What is written behind that end and runs is none of these, and nothing is
 * left out because its page was opened often. Each record that the store does not have is counted, also for
 * its frame, so the analyst knows which page to look at. A program can fill the store with layers that it
 * does run, and it can bring the tracking to its end; neither happens without being told. When
 * the tables, the places for frames or the time run out, or a processor makes no progress, tracking ends
 * by itself with a name (IpTrackOver), and the machine goes on.
 *
 * Pure: no lock, no table, no clock. ip_track_map.h has the tables, ip_tracking.h carries it out.
 * The state changes only with the lock of the map held. Host test: lab/tests/ip_track_test.c. */
#ifndef HV_IP_TRACK_H
#define HV_IP_TRACK_H
#include <intrin.h>
#include <stddef.h>
#include <stdint.h>
#if HV_TRAPS
#include "ip_trap.h"
#endif

/** Starting values, none of them measured. */
enum {
    IpTrackCopies = 512,      /**< pages of 4 KiB in the store */
    IpTrackHalf = IpTrackCopies / 2, /**< of them at most for what came while a page was open */
    IpTrackRecords = 1024,
    IpTrackPlaces = 8192,     /**< of the table of frames, a power of two */
    IpTrackFrames = 6144,     /**< of them in use at most, so that a search is short */
    IpTrackTables = 4096,     /**< pages of the map's pool for all trackings of a run: ip_track_map.h. What
                               *   the splits in O have taken comes back with a new start of the machine only */
    IpTrackOpenings = 16,     /**< pages open at the same time */
    IpTrackEach = 2,          /**< of them by one processor: an instruction lies in two pages at most */
    IpTrackCycles = 8,
    IpTrackAgainMost = 64,    /**< faults of a processor at one instruction with no way forward: for the other
                               *   right, or for one that it has, no opening closed and no quiet second
                               *   between. One that lies in two pages and writes to both needs six */
    IpTrackSteps = 3,         /**< lengths of an opening */
    IpTrackLooks = 64,        /**< pages that are compared with their copies at one exit, */
    IpTrackHashes = 2,        /**< and by their hash, which takes far longer */
    IpTrackSearch = 1024,     /**< frames that one exit goes through for each of the two */
    IpTrackShare = 16         /**< one part in so many of the time is for that at most: ip_track_rest() */
};

typedef enum { IpTrackNot, IpTrackWritten, IpTrackRun, IpTrackOpen, IpTrackBlind } IpTrackState;
typedef enum { IpTrackFetch, IpTrackWrite } IpTrackKind;
/** Why it is over. IpTrackOn also if there was none. */
typedef enum {
    IpTrackOn,
    IpTrackOverOrder,
    IpTrackOverWatch,  /**< the watch has ended, for whatever reason */
    IpTrackOverTables, /**< IpTrackTables or the pool of the map is used up */
    IpTrackOverFrames, /**< IpTrackFrames is */
    IpTrackOverBusy,   /**< it has taken half of the time: ip_track_spent() */
    IpTrackOverFlips   /**< IpTrackAgainMost */
} IpTrackOver;
/** What the store keeps when it is full. */
typedef enum { IpTrackKeepFirst = 1, IpTrackKeepLast = 2 } IpTrackKeep;

/** Why a record was made. */
typedef enum {
    IpTrackFirst = 1, /**< the first run since tracking began */
    IpTrackAgain,     /**< it was written, and runs again */
    IpTrackOpened,    /**< it was opened, and has another content than the last record says */
    IpTrackClosed,    /**< the same at the end of the opening: this may have run already */
    IpTrackDevice     /**< it has another content in state Run, in which no processor of the guest can write
                       *   it: this may have run already. The device can still be at it, and then the copy is
                       *   partly old. When the page runs it is copied again: IpTrackAgain */
} IpTrackWhy;
/** What became of the copy. */
typedef enum {
    IpTrackKept = 1, /**< it is a new one */
    IpTrackKnown,    /**< the store had this content, under the number that the record names */
    IpTrackFull      /**< there was no room, and the first ones stay. The hash is all that is left */
} IpTrackStored;

/** What else is known of a page that a device has written. */
typedef enum {
    IpTrackPassed = 1, /**< `linear` does not lead to this frame any more in the watched process, or by no way that
                        *   can be read: the system can have given it to somebody else, and then the content is not
                        *   of this process */
    IpTrackKernel = 2  /**< the content before was seen to run below CPL 3 only, and no record was made of that.
                        *   CPL 3 can have run it too, behind that and without an exit */
} IpTrackMark;

/** One run of a page, 136 bytes. The PC reads it as it is. */
typedef struct {
    uint64_t number;    /**< from 1. 0: free */
    uint64_t tsc;       /**< as the guest reads it */
    uint64_t process;   /**< CR3 without bits 11:0 */
    uint64_t linear;    /**< of the fetch, or of the last one in this page; 0: not found by a walk */
    uint64_t frame;
    uint64_t rip;
    uint64_t cs_base, cr0, efer; /**< with these the PC knows how to read the code */
    uint32_t cs;        /**< attributes in the format of the VMCB, bits 11:0 */
    uint32_t copy;      /**< number of the content, from 1. 0: IpTrackFull */
    uint32_t cpu;
    uint8_t why, stored, cpl, marks; /**< `marks`: IpTrackMark, with IpTrackDevice only */
    uint8_t hash[32];   /**< SHA-256 of the 4 KiB */
    uint64_t opens;     /**< openings of this frame so far */
    uint64_t since;     /**< with IpTrackDevice: when the page last had the content before, as `tsc`. What came
                         *   between the two can have run. The same as `tsc`: no time has passed, or the TSC of
                         *   the finder was behind (ip_track_since()). 0 with every other reason */
} IpTrackRecord;
_Static_assert(sizeof(IpTrackRecord) == 136, "the PC knows this layout");

typedef struct {
    uint8_t hash[32];
    uint64_t number;
    uint64_t open;      /**< 1: one of IpTrackHalf */
    IpTrackRecord from; /**< the one that it was made for: it stays as long as the copy */
} IpTrackCopy;

/** What is known of a frame. The PC reads those of ip_track_missed() as they are. */
typedef struct {
    uint64_t frame;     /**< 0: a free place. Frame 0 is never tracked */
    uint64_t rip;       /**< at the last opening */
    uint64_t linear;    /**< as in the record, or a later one: ip_trap_asked(), ip_trap_place() */
    uint64_t longest;   /**< opening, in ticks */
    uint32_t opens, changed; /**< openings; those behind which the page was another one */
    uint32_t lost;      /**< records of it that the store does not have: left out by IpTrackHalf, without a
                         *   place, or overwritten; and looks at which it could not be read */
    uint8_t state;      /**< IpTrackState */
    uint8_t cycles;     /**< from Run to Written, without a quiet second */
    uint8_t step;       /**< length of the next opening */
    uint8_t flags;      /**< IpTrackHashed, IpTrackShut, IpTrackBelow, IpTrackLeft, IpTrackAsk */
    uint64_t busy;      /**< TSC of the last change */
    uint8_t hash[32];   /**< of the last content that was looked at */
    uint64_t checked;   /**< in state Run: TSC of the last look that has found this content */
    uint32_t copy;      /**< number of the copy with this content. 0: there is none, and `hash` is compared */
    uint32_t device;    /**< looks that have found what a device wrote */
} IpTrackFrame;
enum {
    IpTrackHashed = 1, /**< `hash` has a value */
    IpTrackShut = 2,   /**< Written because an opening has ended, not for a write that was seen */
    IpTrackBelow = 4,  /**< `hash` is of a run below CPL 3, which has no record */
    IpTrackLeft = 8,   /**< the end had no time to compare it: ip_track_leave() */
    IpTrackAsk = 16    /**< it does not run in W before a fetch has said by which address: ip_trap_ask() */
};
#if HV_CALLS
/** Also of `flags`, and in force while there is a second root. Neither: the frame runs in both. */
enum {
    IpTrackProgram = 32, /**< it runs in W only */
    IpTrackLibrary = 64, /**< it runs in the second root only */
    IpTrackBoth = 128    /**< its content has run below CPL 3, or an instruction reaches into it from the other side: it has
                          *   neither of the two. The first run behind a write says it anew */
};
#endif
_Static_assert(sizeof(IpTrackFrame) == 104, "the PC knows this layout");

typedef struct {
    uint64_t frame;       /**< 0: free */
    uint64_t rip, count;  /**< RIP and RCX at the fault that has opened it */
    uint64_t began, due, last;
    uint32_t cpu, cpl;    /**< of the opener */
    IpTrackRecord from;   /**< what the caller knows of the fault that has opened it, for the record at
                           *   its end */
} IpTrackOpening;

/** Counts since tracking began. Quadwords only: the PC gets them in this order. */
typedef struct {
    uint64_t records;     /**< made, with those that are no longer or never were in the store */
    uint64_t copies;      /**< different contents, without those that found no room */
    uint64_t full;        /**< records whose content found no room, */
    uint64_t full_first;  /**< and the number of the first of them */
    uint64_t skipped;     /**< records left out by IpTrackHalf */
    uint64_t first, again; /**< first runs, and runs behind a write, at CPL 3 */
    uint64_t kernel;      /**< both at a lower CPL */
    uint64_t written;     /**< changes from Run to Written, */
    uint64_t walked;      /**< of them by a walk of the guest's page tables, */
    uint64_t outside;     /**< of them in O: by another process */
    uint64_t opened, closed, changed;
    uint64_t same;        /**< looks at a page behind an opening that found nothing new */
    uint64_t longest;     /**< opening, in ticks */
    uint64_t stale;       /**< faults at a page that another processor had changed by then */
    uint64_t blind;       /**< frames that cannot be copied */
    uint64_t frames;      /**< places in use */
    uint64_t spent;       /**< ticks */
    uint64_t compared;    /**< looks at a page in state Run, */
    uint64_t hashed;      /**< of them by the hash, */
    uint64_t device;      /**< and those that have found another content */
    uint64_t gap;         /**< longest time between two looks at the same page with a copy, in ticks. One that
                           *   has not ended is not in it before the tracking ends */
    uint64_t gap_hashed;  /**< the same for pages without one: far more time passes there */
    uint64_t comparing;   /**< ticks of `spent` that the looks in turn have taken */
    uint64_t left;        /**< pages in state Run that the end had no time to compare: IpTrackLeft */
    uint64_t gone;        /**< of `compared`: pages that are no plain memory any more, so nobody can say what
                           *   they have. They are not in `device` */
} IpTrackSeen;
enum { IpTrackCounts = sizeof(IpTrackSeen) / 8 };

typedef struct {
    uint64_t open[IpTrackSteps], last, quiet, window, busy;
    uint64_t end; /**< for the last look at all pages in state Run, while every processor waits */
} IpTrackTicks;

/** The tracking, one for all processors. Zeroed by the loader. The arrays come last: what is in front
 * of `frame` is small. */
typedef struct {
    uint32_t number;      /**< of the trackings so far, and the ID of the last one. 0: there was none */
    uint32_t on;
    uint32_t over;        /**< IpTrackOver of the last one */
    uint32_t keep;        /**< IpTrackKeep */
    uint32_t pages;       /**< of the map's pool, that all trackings have taken: of IpTrackTables */
    uint32_t closes;      /**< goes up with each closing: ip_track_fault() */
    volatile long opens;  /**< pages open now. Read without the lock as a hint */
    uint32_t takes;       /**< goes up when a right is taken away: ip_track_gate() */
    uint64_t free;        /**< first table page that nobody uses, by its address; 0: none */
#if HV_CALLS
    uint64_t second;      /**< N_CR3 of a root beside W, 0: there is none. ip_track_map.h */
#endif
    uint64_t window, busy, before; /**< ip_track_spent() */
    uint64_t rest;        /**< TSC before which no page is compared in turn: ip_track_rest() */
    uint32_t turn[2];     /**< where to go on in `used`, for pages with a copy and for those without */
#if HV_TRAPS
    IpTraps traps;        /**< they end with the tracking: ip_trap_end(), and not by ip_track_begin() */
#endif
    IpTrackTicks ticks;
    IpTrackSeen seen;
    IpTrackOpening opening[IpTrackOpenings];
    IpTrackFrame frame[IpTrackPlaces];
    uint16_t used[IpTrackFrames]; /**< the places of the first `seen.frames` frames, as they came */
    IpTrackRecord record[IpTrackRecords];
    IpTrackCopy copy[IpTrackCopies];
    uint8_t stage[0x1000]; /**< the page that is being looked at */
    uint8_t page[IpTrackCopies][0x1000];
} IpTrack;

/** The last fault of one processor. Zeroed by the loader. */
typedef struct {
    uint64_t frame, rip, process, when;
    uint32_t number, closes; /**< of the tracking then */
    uint32_t again;          /**< IpTrackAgainMost */
    uint32_t takes;          /**< at the last entry: ip_track_gate() */
    uint32_t was;            /**< number of the tracking that was on at the last entry, 0 for none. A fault
                              *   is judged by this, as the tracking may have ended since */
    uint8_t kind;
} IpTrackCpu;

static inline const char *ip_track_over_name(uint32_t over)
{
    static const char *const name[] = {"ON", "ORDER", "WATCH", "TABLES", "FRAMES", "BUSY", "FLIPS"};
    return over < sizeof name / sizeof name[0] ? name[over] : "?";
}

/** @param hz ticks of the TSC in a second. */
static inline void ip_track_times(IpTrackTicks *t, uint64_t hz)
{
    t->open[0] = hz / 1000;
    t->open[1] = hz / 100;
    t->open[2] = hz / 10;
    t->last = t->quiet = hz;
    t->window = t->busy = 5 * hz;
    t->end = hz / 20;
}
/** Ticks from `then` to `now`, which can be the TSCs of two processors. The order of its values is promised for
 * one TSC, and with TscInvariant the rate (24593 Rev. 3.46, physical pp. 887, 888); that two agree is not in
 * these sections, and ip_alike_tsc() does not find a small difference. So a TSC that is behind gives 0. */
static inline uint64_t ip_track_since(uint64_t now, uint64_t then)
{
    const uint64_t ticks = now - then;
    return (int64_t)ticks > 0 ? ticks : 0;
}
/** Begin with empty stores. The caller has seen that none is on, and does the tables. */
static inline void ip_track_begin(IpTrack *t, IpTrackKeep keep, uint64_t hz, uint64_t now)
{
    __stosb((unsigned char *)&t->seen, 0, offsetof(IpTrack, stage) - offsetof(IpTrack, seen));
    ip_track_times(&t->ticks, hz);
    ++t->number;
    t->on = 1;
    t->over = IpTrackOn;
    t->keep = keep;
    t->opens = 0;
    t->window = now;
    t->busy = t->before = 0;
    t->rest = now;
    t->turn[0] = t->turn[1] = 0;
}
/** Records and copies stay for the PC. The caller gives the rights back first. */
static inline void ip_track_finish(IpTrack *t, IpTrackOver over)
{
    t->on = 0;
    t->over = over;
    t->opens = 0;
    for (unsigned i = 0; i < IpTrackOpenings; ++i) t->opening[i].frame = 0;
}

/* ---- frames ---- */
/** @param add 1: take a place for a frame that has none.
 * @return NULL: it has none; with `add`, IpTrackFrames are in use. */
static inline IpTrackFrame *ip_track_find(IpTrack *t, uint64_t frame, int add)
{
    uint32_t at = (uint32_t)((frame >> 12) * UINT64_C(0x9e3779b97f4a7c15) >> 40) & (IpTrackPlaces - 1);
    while (t->frame[at].frame && t->frame[at].frame != frame) at = (at + 1) & (IpTrackPlaces - 1);
    if (t->frame[at].frame) return &t->frame[at];
    if (!add || t->seen.frames >= IpTrackFrames) return 0;
    t->used[t->seen.frames++] = (uint16_t)at;
    t->frame[at].frame = frame;
    return &t->frame[at];
}
/** May this access be made in this state? Reads always may. */
static inline int ip_track_may(unsigned state, IpTrackKind kind)
{
    return state >= IpTrackOpen || (kind == IpTrackWrite ? state != IpTrackRun : state == IpTrackRun);
}

/* ---- a fault ---- */
typedef struct {
    uint64_t frame, rip, process;
    IpTrackKind kind;
    uint8_t cpl;
    uint8_t walk;    /**< a write by a walk of the guest's page tables */
    uint8_t outside; /**< in O */
    uint8_t blind;   /**< a fetch from memory that cannot be copied */
} IpTrackFault;
typedef enum {
    IpTrackStale, /**< the page has the right by now: flush, and the access is made again */
    IpTrackRuns,  /**< to Run: take the right to write away, copy if CPL is 3, let it run */
    IpTrackMoves, /**< to Written or Blind: nothing to copy */
    IpTrackOpens, /**< to Open: copy, then give both rights; ip_track_open() has to follow */
    IpTrackEnds   /**< tracking is over: *over says why */
} IpTrackStep;

/** Read EXITINFO1 of an exit 400h (24593 Rev. 3.46, physical p. 1038): bit 0, the page was present, so a
 * right is missing; bit 1 a write, bit 3 a reserved bit, bit 4 a code read; bit 33, it was in a walk of
 * the guest's page tables, and those "are always treated as data writes, even if the access itself is a
 * code read".
 * @param f `kind` and `walk` are written.
 * @return 0: it is no fetch and no write that a right of the page has stopped. */
static inline int ip_track_read(uint64_t info1, IpTrackFault *f)
{
    f->walk = info1 >> 33 & 1;
    f->kind = (info1 >> 4 & 1) && !f->walk ? IpTrackFetch : IpTrackWrite;
    return (info1 & 1) && !(info1 >> 3 & 1) && (f->kind == IpTrackFetch || (info1 >> 1 & 1));
}

/** Decide about a nested page fault of the tracked page, and change the state of its frame.
 * @param why  written with IpTrackRuns and IpTrackOpens: for the record.
 * @param over written with IpTrackEnds. */
static inline IpTrackStep ip_track_fault(IpTrack *t, IpTrackCpu *c, const IpTrackFault *f, uint64_t now,
                                         IpTrackFrame **place, IpTrackWhy *why, IpTrackOver *over)
{
    IpTrackFrame *p = ip_track_find(t, f->frame, f->kind == IpTrackFetch);
    const int here = c->number == t->number && c->rip == f->rip && c->process == f->process;
    const int pair = here && c->frame == f->frame && c->kind != f->kind;
    const int has = !p || ip_track_may(p->state, f->kind);
    /* Between two closings only: a loop comes back to the same instruction for ever, and may. One that
     * copies to many pages needs the same right to another page each time: that is a way forward. So is the
     * same right to the same page if another processor has taken it since: IpTrackCycles is for these two. And
     * an instruction that gets nowhere faults again at once: behind a quiet second it is another round. */
    c->again = here && c->closes == t->closes && now - c->when <= t->ticks.quiet
                   ? c->again + (c->kind != f->kind || (c->frame == f->frame && has)) : 0;
    c->when = now;
    c->number = t->number;
    c->closes = t->closes;
    c->frame = f->frame;
    c->rip = f->rip;
    c->process = f->process;
    c->kind = (uint8_t)f->kind;
    *place = p;
    if (c->again >= IpTrackAgainMost) { *over = IpTrackOverFlips; return IpTrackEnds; }
    if (!p && f->kind == IpTrackFetch) { *over = IpTrackOverFrames; return IpTrackEnds; }
    if (has) { ++t->seen.stale; return IpTrackStale; }
    if (ip_track_since(now, p->busy) > t->ticks.quiet) p->cycles = p->step = 0;
    p->busy = now;
#if !defined(HV_IP_TRACK) || HV_IP_TRACK != 3 /* no-open: nothing has both rights, ever */
    if (!f->blind && (pair || (f->kind == IpTrackFetch && p->cycles >= IpTrackCycles))) {
        *why = IpTrackOpened;
        p->state = IpTrackOpen;
        p->cycles = 0;
        return IpTrackOpens;
    }
#else
    (void)pair;
#endif
    if (f->kind == IpTrackWrite) {
        ++t->seen.written;
        t->seen.walked += f->walk;
        t->seen.outside += f->outside;
        p->state = IpTrackWritten;
        p->flags &= (uint8_t)~IpTrackShut;
        p->cycles += p->cycles < IpTrackCycles;
        return IpTrackMoves;
    }
    if (f->blind) {
        ++t->seen.blind;
        p->state = IpTrackBlind;
        return IpTrackMoves;
    }
    *why = p->state == IpTrackNot ? IpTrackFirst : IpTrackAgain;
    if (f->cpl != 3) ++t->seen.kernel;
    else if (p->state == IpTrackNot) ++t->seen.first;
    else ++t->seen.again;
    p->state = IpTrackRun;
    p->checked = now; /* the caller reads the page behind this */
    return IpTrackRuns;
}

/* ---- openings ---- */
/** Is there a page that has to be closed before this processor may open another one? Its own oldest if
 * it has IpTrackEach: they belong to an instruction that is behind it. Else, with all places taken, the
 * oldest of all.
 * @return NULL: no. */
static inline IpTrackOpening *ip_track_crowded(IpTrack *t, uint32_t cpu)
{
    IpTrackOpening *own = 0, *all = 0;
    unsigned mine = 0, used = 0;
    for (unsigned i = 0; i < IpTrackOpenings; ++i) {
        IpTrackOpening *o = &t->opening[i];
        if (!o->frame) continue;
        ++used;
        if (!all || (int64_t)(o->began - all->began) < 0) all = o;
        if (o->cpu != cpu) continue;
        ++mine;
        if (!own || (int64_t)(o->began - own->began) < 0) own = o;
    }
    return mine >= IpTrackEach ? own : used == IpTrackOpenings ? all : 0;
}
/** Behind IpTrackOpens, and with room by ip_track_crowded().
 * @return the opening. The caller fills `from`. */
static inline IpTrackOpening *ip_track_open(IpTrack *t, IpTrackFrame *p, uint32_t cpu, uint32_t cpl, uint64_t rip,
                                            uint64_t count, uint64_t now)
{
    IpTrackOpening *o = t->opening;
    while (o->frame) ++o;
    o->frame = p->frame;
    o->rip = rip;
    o->count = count;
    o->began = now;
    o->due = now + t->ticks.open[p->step];
    o->last = o->due + t->ticks.last;
    o->cpu = cpu;
    o->cpl = cpl;
    p->rip = rip;
    p->step += p->step < IpTrackSteps - 1;
    ++p->opens;
    ++t->seen.opened;
    ++t->opens;
    return o;
}
/** Does this processor have to exit at its interrupts? Each one that is in W does while a tracking is on: a
 * page that is open is closed there, and pages in state Run are compared, or a program that stays on its
 * processor would have neither. An interrupt that is intercepted causes an exit and is held pending (24593
 * Rev. 3.46, physical p. 1006). Outside of W it is for pages that are open only: the opener does, and all do
 * if that was below CPL 3: ip_track_due(). What is said there about putting an exit off holds for both.
 * @param in 1: it is in W. */
static inline int ip_track_listens(const IpTrack *t, uint32_t cpu, int in)
{
    if (in) return t->on != 0;
    if (!t->opens) return 0;
    for (unsigned i = 0; i < IpTrackOpenings; ++i)
        if (t->opening[i].frame && (t->opening[i].cpu == cpu || t->opening[i].cpl != 3)) return 1;
    return 0;
}
/** Is it time to close it, at an exit of processor `cpu`? The opener closes it once it is due, but not
 * while it stands at the instruction that needs the page: an interrupt can come before that has run, and
 * it would fault and open the page for ever. A repeated string instruction stays at its RIP and counts
 * RCX. Behind `last`, a second later, everybody closes it wherever the opener is.
 *
 * So a page is open until the first exit behind `due`. The opener exits at its next interrupt. Code at
 * CPL 3 cannot put that off while IOPL is below 3, by the descriptions of the instructions (24594
 * Rev. 3.39, physical pages): CLI is a #GP, or with CR4.PVI = 1 clears VIF and not IF (p. 1709); POPF
 * and IRET leave IF as it is (pp. 1617, 1618, 1732, 1733). Table 8-12 has no such condition for IRET,
 * nor for POPF with PVI = 1 (24593 Rev. 3.46, physical pp. 756, 759). This relies on the descriptions;
 * if the table were right, such a page would stay open until the next exit of any kind.
 *
 * The processor of the opener can sleep: behind a HLT it goes on at an interrupt (24594 Rev. 3.39, physical
 * p. 1714), and nobody knows when one comes. So each processor in W listens too and closes the page behind
 * `last`. If none is in W, none can run the page, and the way back into W is an exit (ip_view.h), at which
 * a page behind `last` is closed before anything runs.
 *
 * Code at CPL 0 can put the exit off, with IF = 0 (24593 Rev. 3.46, physical p. 708) or with a high CR8
 * (pp. 731, 1018). If it is such code which opens the page, all processors listen, and the closing takes the opener
 * out of the guest with an NMI: open until the first interrupt of any processor behind `last`. That no TPR
 * holds an NMI back is an inference: it cannot be masked (p. 713), and the APIC sends it directly to the core
 * (p. 1123). On a machine with one processor nobody can do that: open until the code lets
 * interrupts in or exits by itself. The same holds for code that opens the page at CPL 3 and goes on in a
 * kernel that keeps interrupts away, while no other processor is in W. The longest opening is counted for
 * each page, so that shows. */
static inline int ip_track_due(const IpTrackOpening *o, uint32_t cpu, uint64_t rip, uint64_t count, uint64_t now)
{
    if (!o->frame) return 0;
    if ((int64_t)(now - o->last) >= 0) return 1;
    return cpu == o->cpu && (int64_t)(now - o->due) >= 0 && (rip != o->rip || count != o->count);
}
/** The page has lost the right to run, and has to fault for it.
 * @return its frame. */
static inline IpTrackFrame *ip_track_close(IpTrack *t, IpTrackOpening *o, uint64_t now)
{
    IpTrackFrame *p = ip_track_find(t, o->frame, 0);
    const uint64_t ticks = ip_track_since(now, o->began);
    if (ticks > p->longest) p->longest = ticks;
    if (ticks > t->seen.longest) t->seen.longest = ticks;
    p->state = IpTrackWritten;
    p->flags |= IpTrackShut;
    p->busy = now;
    o->frame = 0;
    ++t->closes;
    ++t->seen.closed;
    --t->opens;
    return p;
}

/* ---- the store ---- */
static inline int ip_track_same(const uint8_t *a, const uint8_t *b)
{
    unsigned differ = 0;
    for (unsigned i = 0; i < 32; ++i) differ |= a[i] ^ b[i];
    return !differ;
}
/** The copy with this number, if the store still has it. */
static inline const uint8_t *ip_track_copy(const IpTrack *t, uint64_t number)
{
    const uint32_t at = (uint32_t)((number - 1) % IpTrackCopies);
    return number && t->copy[at].number == number ? t->page[at] : 0;
}
/** The first record from this number on that the store has, by itself or with a copy. NULL: none. */
static inline const IpTrackRecord *ip_track_next(const IpTrack *t, uint64_t number)
{
    if (!number) number = 1;
    const IpTrackRecord *r = &t->record[(number - 1) % IpTrackRecords], *next = 0;
    if (r->number == number) return r;
    for (unsigned i = 0; i < IpTrackRecords + IpTrackCopies; ++i) {
        r = i < IpTrackRecords ? &t->record[i] : &t->copy[i - IpTrackRecords].from;
        if (r->number >= number && (!next || r->number < next->number)) next = r;
    }
    return next;
}
/** The first frame from this place on of which something can have run that the store does not show: it was
 * open, a device wrote it while it could run, the end had no time to look for that, a record of it is lost,
 * or it cannot be copied. NULL: none.
 * @param at of 0 to IpTrackPlaces - 1; it becomes the place of the frame. */
static inline const IpTrackFrame *ip_track_missed(const IpTrack *t, uint64_t *at)
{
    for (; *at < IpTrackPlaces; ++*at) {
        const IpTrackFrame *p = &t->frame[*at];
        if (p->frame && (p->opens || p->device || p->lost || (p->flags & IpTrackLeft) || p->state == IpTrackBlind)) return p;
    }
    return 0;
}
/** A page was looked at: make a record, and keep the content if it is a new one.
 * Not for a page that was opened, closed, or runs again only because it was closed, and has the content
 * of the last look: that is `same`. But with IpTrackKeepLast the store can have lost that content since, and
 * then a new run brings it back. Nor if a device has brought the old content back since the look that found
 * another one. What a device has brought need not have run, so it is one of IpTrackHalf too; when it does run,
 * that is IpTrackAgain.
 * @param r     all but `number`, `copy`, `stored` and `opens`; `hash` is that of t->stage.
 * @return the record in the store; NULL: none was made, or none was kept. */
static inline const IpTrackRecord *ip_track_keep(IpTrack *t, IpTrackFrame *p, IpTrackRecord *r)
{
    const int same = (p->flags & (IpTrackHashed | IpTrackBelow)) == IpTrackHashed && ip_track_same(p->hash, r->hash);
    const int late = r->why == IpTrackClosed || r->why == IpTrackDevice;
    const int open = late || (same && (p->flags & IpTrackShut)); /* another one was written since */
    unsigned half = 0;
    if (r->why == IpTrackClosed && !same) { ++p->changed; ++t->seen.changed; }
    __movsb(p->hash, r->hash, 32);
    p->flags = (uint8_t)((p->flags | IpTrackHashed) & ~IpTrackBelow);
    if (r->why != IpTrackClosed) p->flags &= (uint8_t)~IpTrackShut;
    if (r->linear) p->linear = r->linear;
    r->copy = 0;
    r->stored = IpTrackFull;
    for (unsigned i = 0; i < IpTrackCopies && !r->copy; ++i) {
        if (!t->copy[i].number) continue;
        half += (unsigned)t->copy[i].open;
        if (!ip_track_same(t->copy[i].hash, r->hash)) continue;
        r->copy = (uint32_t)t->copy[i].number;
        r->stored = IpTrackKnown;
    }
    p->copy = r->copy;
    if (same && (late || ((open || r->why == IpTrackOpened) && (r->copy || t->keep == IpTrackKeepFirst)))) {
        ++t->seen.same;
        return 0;
    }
    if (open && !r->copy && half >= IpTrackHalf) {
        ++p->lost;
        ++t->seen.skipped;
        return 0;
    }
    r->opens = p->opens;
    r->number = ++t->seen.records;
    IpTrackCopy *copy = 0;
    if (!r->copy && (t->keep == IpTrackKeepLast || t->seen.copies < IpTrackCopies)) {
        const uint32_t at = (uint32_t)(t->seen.copies % IpTrackCopies);
        copy = &t->copy[at];
        /* A record is lost when neither the copy nor the store has it any more. */
        if (copy->number && t->record[(copy->from.number - 1) % IpTrackRecords].number != copy->from.number)
            ++ip_track_find(t, copy->from.frame, 0)->lost;
        p->copy = r->copy = (uint32_t)++t->seen.copies;
        r->stored = IpTrackKept;
        copy->number = r->copy;
        copy->open = open != 0;
        __movsb(copy->hash, r->hash, 32);
        __movsb((unsigned char *)&copy->from, (const unsigned char *)r, sizeof *r);
        __movsb(t->page[at], t->stage, 0x1000);
    }
    if (!r->copy && !t->seen.full++) t->seen.full_first = r->number;
    if (t->keep == IpTrackKeepFirst && r->number > IpTrackRecords) {
        p->lost += !copy;
        return copy ? &copy->from : 0;
    }
    IpTrackRecord *to = &t->record[(r->number - 1) % IpTrackRecords];
    if (to->number && t->copy[(to->copy - 1) % IpTrackCopies].from.number != to->number)
        ++ip_track_find(t, to->frame, 0)->lost;
    __movsb((unsigned char *)to, (const unsigned char *)r, sizeof *to);
    return to;
}

/** A page runs below CPL 3: it has no record, and only its hash is kept, for ip_track_compared(), and the
 * address, which a record with IpTrackDevice names. If that is the content of the last look, what else is
 * known of it stays.
 * @param r `linear` and `hash` are used. */
static inline void ip_track_below(IpTrackFrame *p, const IpTrackRecord *r)
{
    if (r->linear) p->linear = r->linear;
    if ((p->flags & IpTrackHashed) && ip_track_same(p->hash, r->hash)) return;
    __movsb(p->hash, r->hash, 32);
    p->flags |= IpTrackHashed | IpTrackBelow;
    p->copy = 0;
}

/* ---- what a device has written ---- */
/** The next page in state Run, in turn.
 * @param hashed 0: one whose content the store has; 1: one of the others.
 * @param frames that may still be gone through. It goes down. With no more than `seen.frames` at the start no
 *               page comes twice.
 * @return NULL: none in these. */
static inline IpTrackFrame *ip_track_turn(IpTrack *t, int hashed, uint64_t *frames)
{
    uint32_t *const turn = &t->turn[hashed];
    while (*frames) {
        IpTrackFrame *p = &t->frame[t->used[*turn]];
        *turn = *turn + 1 < t->seen.frames ? *turn + 1 : 0;
        --*frames;
        if (p->state == IpTrackRun && !ip_track_copy(t, p->copy) == hashed) return p;
    }
    return 0;
}
/** What a look at a page in state Run has found. */
typedef enum {
    IpTrackOther, /**< another content */
    IpTrackSame,  /**< the old one */
    IpTrackGone   /**< it cannot be read: it is no plain memory any more */
} IpTrackLook;
/** So long nobody has looked at this page. */
static inline void ip_track_waited(IpTrack *t, const IpTrackFrame *p, int hashed, uint64_t now)
{
    uint64_t *const longest = hashed ? &t->seen.gap_hashed : &t->seen.gap;
    const uint64_t ticks = ip_track_since(now, p->checked);
    if (ticks > *longest) *longest = ticks;
}
/** The end has no time for this page: it is counted, and has its name by ip_track_missed(). */
static inline void ip_track_leave(IpTrack *t, IpTrackFrame *p, int hashed, uint64_t now)
{
    ip_track_waited(t, p, hashed, now);
    ++t->seen.left;
    p->flags |= IpTrackLeft;
}
/** A page in state Run was compared. If it has not the old content it loses the right to run, which is the
 * caller's work, as is the record; `checked` stays for that.
 * @param now the TSC before its first byte was read: what was written behind that may be missed. */
static inline void ip_track_compared(IpTrack *t, IpTrackFrame *p, int hashed, IpTrackLook found, uint64_t now)
{
    ip_track_waited(t, p, hashed, now);
    ++t->seen.compared;
    t->seen.hashed += hashed != 0;
    if (found == IpTrackSame) { p->checked = now; return; }
    if (found == IpTrackOther) {
        ++t->seen.device;
        ++p->device;
    } else {
        ++t->seen.gone;
        ++p->lost;
    }
    p->state = IpTrackWritten;
    p->flags &= (uint8_t)~IpTrackShut;
    p->busy = now;
}
/** Is it time to compare some pages in turn, at an exit of a processor in W? */
static inline int ip_track_rested(const IpTrack *t, uint64_t now) { return t->on && (int64_t)(now - t->rest) >= 0; }
/** Pages were compared in turn. All processors together rest for so long that it is one part in IpTrackShare
 * of the time. That is far from what ends the tracking (ip_track_spent()), where it counts as well.
 * @param ticks that it has taken. */
static inline void ip_track_rest(IpTrack *t, uint64_t now, uint64_t ticks)
{
    t->seen.comparing += ticks;
    t->rest = now + (IpTrackShare - 1) * ticks;
}

/* ---- for whoever asks ---- */
/** What IpCallTold can ask for, a quadword at a time. */
typedef enum {
    IpTrackTellNow,    /**< which: 0 on, 1 number, 2 IpTrackOver, 3 pages, 4 open now */
    IpTrackTellSeen,   /**< word: of IpTrackSeen */
    IpTrackTellRecord, /**< which: number of the record; word: of 17 */
    IpTrackTellCopy,   /**< which: number of the copy; word: of 512 */
    IpTrackTellFrame   /**< which: its address; word: of 13 */
} IpTrackTell;
/** @return 0: there is none. */
static inline int ip_track_word(const IpTrack *t, IpTrackTell what, uint64_t which, uint64_t word, uint64_t *value)
{
    const uint64_t now[] = {t->on, t->number, t->over, t->pages, (uint64_t)t->opens};
    const uint64_t *from = 0;
    uint64_t words = 0;
    switch (what) {
    case IpTrackTellNow: from = now; word = which; words = sizeof now / 8; break;
    case IpTrackTellSeen: from = (const uint64_t *)&t->seen; words = IpTrackCounts; break;
    case IpTrackTellRecord: {
        const IpTrackRecord *r = ip_track_next(t, which);
        if (r && r->number == which) from = (const uint64_t *)r;
        words = sizeof *r / 8;
        break;
    }
    case IpTrackTellCopy: from = (const uint64_t *)ip_track_copy(t, which); words = 0x1000 / 8; break;
    case IpTrackTellFrame:
        for (unsigned i = 0; i < IpTrackPlaces && which && !from; ++i)
            if (t->frame[i].frame == which) from = (const uint64_t *)&t->frame[i];
        words = sizeof(IpTrackFrame) / 8;
        break;
    }
    if (!from || word >= words) return 0;
    *value = from[word];
    return 1;
}

/* ---- the time, and the last check ---- */
/** Work of the tracking is done, with the lock held. Whoever is watched can make faults as often as it
 * likes, and each may take every processor out of the guest. So tracking ends once it has taken five
 * seconds of this window of five and the one before. Both count, or nearly ten seconds could come in one
 * piece, longer than others wait at the gate. What an exit costs outside of the handler is not in this, nor
 * is ip_track_sync() behind other work on the map, an order of the PC for example.
 * @return 1: it has to end, IpTrackOverBusy. */
static inline int ip_track_spent(IpTrack *t, uint64_t now, uint64_t ticks)
{
    const uint64_t ran = ip_track_since(now, t->window);
    if (ran >= t->ticks.window) {
        t->before = ran < 2 * t->ticks.window ? t->busy : 0;
        t->window = now;
        t->busy = 0;
    }
    t->busy += ticks;
    t->seen.spent += ticks;
    return t->before + t->busy >= t->ticks.busy;
}
/** The last check before VMRUN: has a right been taken away since the last entry of this processor, and
 * its translations stay? TLB_CONTROL is byte 05Ch of the VMCB (24593 Rev. 3.46, physical p. 1244), and 1
 * and 3 are the commands for a right that was taken away (p. 1014).
 * @return NULL, or "TRACK STALE". */
static inline const char *ip_track_gate(const IpTrack *t, IpTrackCpu *c, const uint8_t *vmcb)
{
    if (c->takes != t->takes && vmcb[0x05c] != 1 && vmcb[0x05c] != 3) return "TRACK STALE";
    c->takes = t->takes;
    c->was = t->on ? t->number : 0;
    return 0;
}
#endif
