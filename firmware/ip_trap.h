/** @file Page traps: more hidden breakpoints in the watched process than the processor has registers.
 *
 * The sites of one page share DR0-DR3. A page with sites runs in neither root of ip_view.h: its first
 * fetch in W is an exit 400h (24593 Rev. 3.46, physical p. 1264; bit 4 of EXITINFO1, p. 1038). The
 * processor that made it loads the sites of this page and goes on in a root of its own, A, in which this
 * page runs and no other. Any other fetch, the kernel's too, is an exit again and leads back to W, or to
 * the A of another page with sites. No right changes at a visit, so no other processor has to leave the
 * guest for it. ip_trap_map.h has the tables of A.
 *
 * A hit is the #DB at the site, as for any other breakpoint (ip_debug.h): the fault itself is none. So a
 * breakpoint of the guest at the same address, an interrupt before the instruction and RF are dealt with in
 * one place only. A visit costs two exits, and each hit one more.
 *
 * Traps need the tracking (ip_track.h), and end with it. An analyst names a linear address, and rights belong
 * to frames. Tracking sees the first run of each frame and with it the address: ip_trap_wants(). So a trap can
 * name a page that does not exist yet, and it follows the address when the system puts another frame there. A
 * frame that has run there comes back without a first run, so its next fetch is stopped once: ip_trap_ask().
 *
 * An instruction can lie in two pages. Then both may run in A. If both have sites, the ones of the page that
 * was fetched last come first, and what finds no register is counted in IpTrapCount.waits.
 *
 * A visit can begin at the instruction of a site with RF = 1, and then no breakpoint there hits (p. 517): the
 * program has one of its own at this address, whose handler has returned; or the page was not there, and the
 * #PF of the fetch has set RF in its frame, as an exception other than a #DB normally does (p. 713). The
 * instruction runs, so this is counted and gets a record: ip_trap_silent(). It is another thing if the processor
 * was at this instruction before, and an exception that it raised or an interrupt came first. The first fetch of
 * that handler leaves A, and its frame has the address of the instruction: ip_trap_left(). The thread is known
 * again by its stack, also on another processor.
 *
 * What it does not see:
 * - a frame that runs in W already through another address, and is mapped at the address of a trap later: it
 *   makes no fault;
 * - a frame that has to say its address (ip_trap_ask()), if the first fetch from it is one with another CR3 on a
 *   processor that has W all the same (ip_view_fault()): it has answered, and the trap does not get it;
 * - a frame that the process has at two addresses, if a site is armed at one of them while its page is absent there
 *   and the other one was found last: only that one is known (IpTrackFrame.linear);
 * - a site inside the page, if the program comes to it behind a MOV SS or POP SS (p. 708), or by an IRET that
 *   sets RF (p. 517). The visit is counted all the same;
 * - what a page does while its sites are paused: the traps took too much of the time, and those of this page the most
 *   of it (ip_trap_many()); or the program went on in frame 0 from here;
 * - a silent visit, if a thread with this stack had an exception at the site before and never came back to it.
 *   The other way round, one that comes back is called silent if more than IpTrapOpen threads are in such
 *   handlers, or if the stack of its handler could not be read.
 *
 * Pure: no lock, no table, no clock. Everything of IpTraps changes with the lock of the map held and every
 * processor outside the guest, but for IpTrapSite.made and what ip_trap_many() counts. Host test:
 * lab/tests/ip_trap_test.c. */
#ifndef HV_IP_TRAP_H
#define HV_IP_TRAP_H
#include <intrin.h>
#include <stdint.h>
#include "ip_debug.h"

/* IP_TRAP_TAKERS: what ip_trap_judge() can pause, which is each page and, with HV_CALLS, the call view behind them. It is
 * a macro so that an image without HV_CALLS has no name more than before: see IpTrackLeaves in ip_track_map.h. */
#if HV_CALLS
#define IP_TRAP_TAKERS (IpTrapPages + 1)
#else
#define IP_TRAP_TAKERS IpTrapPages
#endif

/** Starting values, none of them measured, but for those that follow from the processor. */
enum {
    IpTrapPages = 16,
#if HV_CALLS
    IpTrapOfCalls = -1,     /**< IpTrapPage.id of the call view. No site has it */
#endif
    IpTrapEach = 4,         /**< sites of a page: as many as there are registers */
    IpTrapSites = IpTrapPages * IpTrapEach,
    IpTrapCode = 2,         /**< pages that run in A at the same time: an instruction lies in two at most */
    IpTrapTables = 1 + 3 * IpTrapCode, /**< pages of tables for the A of one processor */
    IpTrapWindow = 3,       /**< seconds after which ip_trap_many() judges what the traps took, */
    IpTrapFree = 4,         /**< of which one part in so many has to be free of them, or a page is paused */
    IpTrapApart = 8,        /**< an exit of a trap counts for so many times what one of its kind has cost, */
    IpTrapRate = 400,       /**< and for 1/400 s at most */
    IpTrapForget = 1024,    /**< `least` grows by one part in so many with each exit of its kind that took longer */
    IpTrapBeats = 512,      /**< so often in a second the processors are added up */
    IpTrapFirst = 0x40,     /**< the number of site 0 for whoever asks. Those of ip_debug_arm() are below */
    IpTrapOpen = 8,         /**< threads of a site that are in a handler and have not run its instruction yet */
    IpTrapLongest = 15      /**< bytes of an instruction at most: a longer one is a #GP (p. 720) */
};

/** What ip_trap_order() can be asked for. */
typedef enum { IpTrapArm, IpTrapDisarm, IpTrapAgain } IpTrapOrder;
/** Why there is no trap any more. */
typedef enum { IpTrapOn, IpTrapOverOrder, IpTrapOverTrack } IpTrapOver;

typedef struct {
    uint64_t address;       /**< linear */
    long id;                /**< as IpDebugSite.id. It stays when the site is gone */
    uint32_t most;          /**< records that it may make. Behind them it only counts */
    volatile long made;     /**< and those that it has: ip_trap_record() */
    uint64_t open[IpTrapOpen]; /**< RSP of those threads, 0: none. Read and written with the lock of the map */
    uint8_t next;           /**< the place in `open` that is given away next when none is free */
    uint8_t cpl;
} IpTrapSite;
typedef struct {
    uint64_t linear;        /**< its first byte */
    uint64_t frame;         /**< what runs there; 0: not known, so its sites wait for the next fetch, or are paused */
    long id;                /**< of its first site: another one is another page, whose visits begin at 0 */
    uint8_t sites;          /**< bit s: site[s] is armed. 0: this place is free */
    uint8_t hot;            /**< 1: paused, and the page runs in W: until ip_trap_again() */
    volatile int64_t took;  /**< ticks of all processors in this beat: ip_trap_many() */
    int64_t sum;            /**< and in the beats of this window: ip_trap_judge() */
    volatile int64_t cost;  /**< what its exits have cost in this window, on all processors together */
    IpTrapSite site[IpTrapEach];
} IpTrapPage;
#if HV_IP_CALLS
enum { IpTrapGaps = 40 };   /**< lengths of a gap that IpTrapSeen tells apart */
/** What ip_trap_many() had to judge by, for the fixture of the call view: ip_trap_cost_word(). The rule reads none of it.
 * Quadwords only. */
typedef struct {
    uint64_t sum;           /**< ticks that counted in the last window that was judged, */
    uint64_t window;        /**< its length, */
    uint64_t judged;        /**< and the TSC at its end */
    uint64_t at;            /**< the TSC when `least` of a way was last made shorter */
    uint64_t gap[2][IpTrapGaps]; /**< how many gaps had n significant bits, the last one: or more. [0]: behind a way into a
                             *   library; [1]: behind one out of it */
} IpTrapSeen;
#endif
/** One for all processors. Zeroed: no trap. */
typedef struct {
    uint32_t epoch;         /**< goes up with each change of W's tables: an A that was built before is old */
    uint32_t over;          /**< IpTrapOver of the last ones */
    uint32_t gone;          /**< sites that the last ip_trap_end() has taken away */
    volatile int64_t beat;  /**< the TSC when the beat of ip_trap_many() began, */
    int64_t window;         /**< and the window of ip_trap_judge() */
#if HV_CALLS
    volatile uint64_t share; /**< thousandths of the last window that was judged, for which the exits of traps and calls
                              *   counted together. 0 also as long as none was since the view began or went on */
#endif
    volatile uint64_t way;  /**< ticks from a visit to the hit of its first instruction, 0: not seen yet */
    volatile uint64_t least[2]; /**< few ticks behind a way into a page or out of it, and behind a hit: the fewest, but for
                                 *   what IpTrapForget adds; 0: none yet */
    IpTrapPage page[IP_TRAP_TAKERS]; /**< behind IpTrapPages: only `id`, `took`, `sum` and `cost`, and never a site */
#if HV_IP_CALLS
    IpTrapSeen seen;
#endif
} IpTraps;

/** What one processor has counted at one site. Only that processor writes it. */
typedef struct {
    long id;                /**< of the site; another one: these are the numbers of an earlier site */
    uint64_t hits;
    uint64_t interrupted;   /**< of those, as in IpDebugCount: the program has passed hits - interrupted times */
    uint64_t waits;         /**< times that it was in the page without a register for the site: above 0, hits
                             *   can be missing */
    uint64_t silent;        /**< times that the instruction ran without a hit, as RF was set: ip_trap_silent() */
} IpTrapCount;
/** One processor. Zeroed by the loader. */
typedef struct {
    uint64_t code[IpTrapCode];   /**< the frames that run in A, the one of the last fault first. [0] is 0: it is
                                  *   in W or in O */
    uint64_t process;            /**< CR3 without bits 11:0 in A, 0 if that is not the watched process: then no
                                  *   site of a page is loaded */
    uint64_t table[IpTrapTables]; /**< A's own, by ip_trap_own(). [0] is its N_CR3, 0: it has none yet */
    uint32_t moves;              /**< goes up when `code` changes. Never 0 behind the first time */
    uint32_t built, epoch;       /**< `moves` and IpTraps.epoch when A was built, */
    uint32_t was_built, was_epoch; /**< and those of the last entry with A: ip_trap_gate() */
#if HV_IP_TRAP == 2
    uint32_t late;               /**< trap-late: what the entry before this one should have loaded */
#endif
#if HV_TRAP_PARTS
    uint64_t stored;             /**< entries of A that ip_trap_build() has stored since the start */
#endif
    uint64_t hit;                /**< bit n: site n is one of the hit that is resumed */
    uint64_t asked;              /**< the frame of a fetch whose address was not found, and is made again: ip_trap_asked() */
    uint64_t asked_at;           /**< and RIP then. Another fetch is not that one */
    uint64_t stack;              /**< RSP at `at` */
    long at_id;                  /**< IpTrapSite.id of `at` */
    uint8_t at;                  /**< 1 + the site whose instruction is to run next with RF = 1; 0: none */
    uint8_t given;               /**< 1: the guest has got a #DB there, whose frame has RF = 0 */
    uint8_t came;                /**< 1: the last ip_trap_go() was a new visit */
    uint8_t page;                /**< 1 + the place of the page of the last visit; 0: none yet */
    uint8_t was_page;            /**< `page` at its last exit of a trap */
    uint8_t was_hit;             /**< 1: its last exit of a trap was a hit; 0: a way into a page or out of it */
    long hot;                    /**< the IpTrapPage.id that ip_trap_hot() has to pause; 0: what is in A */
    uint64_t last;               /**< the TSC at that exit, */
    uint64_t entered;            /**< and RIP, if it was a visit whose first instruction can hit; else 0 */
    uint8_t place[IpTrapEach];   /**< 1 + the number of the site behind IpDebugPlain in the list; 0: none */
    long visited[IpTrapPages];   /**< the IpTrapPage.id that `visits` belongs to */
    uint64_t visits[IpTrapPages];
    uint64_t resumed[IpTrapPages]; /**< of these, those that began with RF = 1: behind a hit in W, or an exception
                                  *   that the instruction has raised. So RF outlives an exit 400h at its fetch */
    IpTrapCount count[IpTrapSites];
} IpTrapCpu;

/* ---- the list ---- */
/** Sites in a set. No POPCNT: it is a feature that nobody here asks the processor for. */
static inline unsigned ip_trap_bits(unsigned sites)
{
    unsigned n = 0;
    for (; sites; sites &= sites - 1) ++n;
    return n;
}
/** Registers that a page needs at most. An ordinary site takes one of the four in each page. */
static inline unsigned ip_trap_registers(const IpTraps *t)
{
    unsigned most = 0;
    for (unsigned p = 0; p < IpTrapPages; ++p) {
        const unsigned n = ip_trap_bits(t->page[p].sites);
        if (n > most) most = n;
    }
    return most;
}
#if HV_CALLS
/** The first trap, or a view without one beside it: what an exit costs is measured anew. Traps and the call view measure
 * it together, so a short time in an earlier view would hide the cost of the first exits behind it. */
static inline void ip_trap_anew(IpTraps *t)
{
    if (!ip_trap_registers(t)) t->way = t->least[0] = t->least[1] = 0;
}
#endif
static inline unsigned ip_trap_plain(const IpDebugList *list)
{
    unsigned n = 0;
    for (unsigned s = 0; s < IpDebugPlain; ++s) n += list->site[s].armed != 0;
    return n;
}
/** May an ordinary site be armed here, beside the traps?
 * @return NULL; "SITE TWICE": a trap has this address. Behind the hit of the ordinary one the instruction runs with
 *         RF = 1, and the trap would never hit; "TRAP NO REGISTER": a page needs all that are left. */
static inline const char *ip_trap_beside(const IpTraps *t, const IpDebugList *list, uint64_t address)
{
    for (unsigned which = 0; which < IpTrapSites; ++which) {
        const IpTrapPage *page = &t->page[which / IpTrapEach];
        if ((page->sites >> which % IpTrapEach & 1) && page->site[which % IpTrapEach].address == address) return "SITE TWICE";
    }
    const unsigned most = ip_trap_registers(t);
    return most && most + ip_trap_plain(list) >= IpTrapEach ? "TRAP NO REGISTER" : 0;
}
/** @param list  that of the ordinary sites: both have their IDs from it, and each processor sees by its number
 *               that something has changed.
 * @param which  written on success: the number of the site.
 * @return NULL; "SITE ADDRESS": not canonical with 48 bits, or in the first page; "SITE PRIVILEGE"; "TRAP
 *         RECORDS": more than the ring holds; "SITE TWICE": also if an ordinary one has this address, as in
 *         ip_trap_beside(); "TRAP PAUSED": its page is, so the site would not hit before ip_trap_again(); "TRAP NO
 *         REGISTER": this page has as many sites as the ordinary ones leave registers; "TRAP PAGES": IpTrapPages
 *         are in use. */
static inline const char *ip_trap_arm(IpTraps *t, IpDebugList *list, uint64_t address, unsigned cpl, uint64_t most,
                                      unsigned *which)
{
    IpTrapPage *page = 0, *free = 0;
    unsigned s = 0;
    if ((address + (UINT64_C(1) << 47)) >> 48 || address < 0x1000) return "SITE ADDRESS";
    if (cpl > 3) return "SITE PRIVILEGE";
    if (most > IpDebugRecords) return "TRAP RECORDS";
    for (unsigned i = 0; i < IpDebugPlain; ++i)
        if (list->site[i].armed && list->site[i].address == address) return "SITE TWICE";
    for (unsigned p = IpTrapPages; p-- > 0;) {
        IpTrapPage *at = &t->page[p];
        if (!at->sites) free = at;
        else if (at->linear == (address & ~UINT64_C(0xfff))) page = at;
    }
    for (unsigned i = 0; page && i < IpTrapEach; ++i)
        if ((page->sites >> i & 1) && page->site[i].address == address && page->site[i].cpl == cpl) return "SITE TWICE";
    if (page && page->hot) return "TRAP PAUSED";
    if ((page ? ip_trap_bits(page->sites) : 0u) + ip_trap_plain(list) >= IpTrapEach) return "TRAP NO REGISTER";
    if (!page) {
        if (!free) return "TRAP PAGES";
        page = free;
        page->linear = address & ~UINT64_C(0xfff);
        page->frame = 0;
        page->hot = 0;
        page->took = page->sum = page->cost = 0;
    }
    while (page->sites >> s & 1) ++s;
    ip_debug_change(list);
    if (!page->sites) page->id = list->number;
    page->site[s].address = address;
    page->site[s].id = list->number;
    page->site[s].most = (uint32_t)most;
    page->site[s].made = 0;
    __stosq((unsigned long long *)page->site[s].open, 0, IpTrapOpen);
    page->site[s].cpl = (uint8_t)cpl;
#if HV_CALLS
    ip_trap_anew(t); /* in front of the site. `over` does not say what the call view has measured */
#endif
    page->sites |= (uint8_t)(1u << s);
#if !HV_CALLS
    if (t->over != IpTrapOn) t->way = t->least[0] = t->least[1] = 0; /* the first one: what a trap costs is measured anew */
#endif
    t->over = IpTrapOn;
    *which = (unsigned)(page - t->page) * IpTrapEach + s;
    return 0;
}
/** @param frame written: the frame that has no site any more and may run in W again, or 0.
 * @return 0: there is no such site, and nothing has changed. */
static inline int ip_trap_disarm(IpTraps *t, IpDebugList *list, unsigned which, uint64_t *frame)
{
    *frame = 0;
    if (which >= IpTrapSites || !(t->page[which / IpTrapEach].sites >> which % IpTrapEach & 1)) return 0;
    IpTrapPage *page = &t->page[which / IpTrapEach];
    page->sites &= (uint8_t)~(1u << which % IpTrapEach);
    ip_debug_change(list);
    if (page->sites) return 1;
    *frame = page->frame;
    page->frame = 0;
    t->over = IpTrapOverOrder;
    for (unsigned p = 0; p < IpTrapPages; ++p) {
        if (t->page[p].sites) t->over = IpTrapOn;
        if (t->page[p].sites && !t->page[p].hot && t->page[p].frame == *frame) *frame = 0; /* another address of it has some */
    }
    return 1;
}
/** Pause the pages of this frame. The caller gives it the right to run in W back.
 * @return 0: it has none, and nothing has changed. */
static inline int ip_trap_pause(IpTraps *t, IpDebugList *list, uint64_t frame)
{
    int some = 0;
    for (unsigned p = 0; p < IpTrapPages && frame; ++p) {
        IpTrapPage *page = &t->page[p];
        if (!page->sites || page->hot || page->frame != frame) continue;
        page->hot = 1;
        page->frame = 0;
        some = 1;
    }
    if (some) ip_debug_change(list);
    return some;
}
/** Set the sites of a paused page again. Their numbers, IDs and counts stay. The frame has to be found anew.
 * @return NULL; "TRAP NOT PAUSED". */
static inline const char *ip_trap_again(IpTraps *t, IpDebugList *list, unsigned which)
{
    if (which >= IpTrapSites || !(t->page[which / IpTrapEach].sites >> which % IpTrapEach & 1) ||
        !t->page[which / IpTrapEach].hot) return "TRAP NOT PAUSED";
    t->page[which / IpTrapEach].hot = 0;
    t->page[which / IpTrapEach].took = t->page[which / IpTrapEach].sum = t->page[which / IpTrapEach].cost = 0;
    ip_debug_change(list);
    return 0;
}
/** All are gone. The caller gives the rights in W back, or has ended W's tables.
 * @return how many there were. */
static inline unsigned ip_trap_end(IpTraps *t, IpDebugList *list, IpTrapOver over)
{
    unsigned gone = 0;
    for (unsigned p = 0; p < IpTrapPages; ++p) {
        gone += ip_trap_bits(t->page[p].sites);
        t->page[p].sites = 0;
        t->page[p].frame = 0;
    }
    t->gone = gone;
    if (!gone) return 0;
    t->over = over;
    ip_debug_change(list);
    return gone;
}
static inline const char *ip_trap_over_name(uint32_t over)
{
    return over == IpTrapOverOrder ? "ORDER" : over == IpTrapOverTrack ? "TRACK" : "ON";
}

/* ---- frames ---- */
/** Has this frame sites, so that it must not run in W? */
static inline int ip_trap_has(const IpTraps *t, uint64_t frame)
{
    for (unsigned p = 0; p < IpTrapPages && frame; ++p)
        if (t->page[p].sites && !t->page[p].hot && t->page[p].frame == frame) return 1;
    return 0;
}
/** A frame may run now, and this address leads to it.
 * @param linear 0: not known.
 * @return the page with sites whose frame it has to become; NULL: none, or it is already. */
static inline IpTrapPage *ip_trap_wants(IpTraps *t, uint64_t linear, uint64_t frame)
{
    for (unsigned p = 0; p < IpTrapPages && linear; ++p) {
        IpTrapPage *page = &t->page[p];
        if (page->sites && !page->hot && page->linear == (linear & ~UINT64_C(0xfff))) return page->frame == frame ? 0 : page;
    }
    return 0;
}

/* ---- one processor ---- */
/** Back to W, or to O. The caller loads that root and flushes. */
static inline void ip_trap_leave(IpTrapCpu *c)
{
    c->code[0] = c->code[1] = 0;
    if (!++c->moves) c->moves = 1;
}
/** A fetch in W or in A was stopped, from a frame that ip_track.h lets run. Where does it go on?
 * @param frame   of EXITINFO2: not always that of RIP (24593 Rev. 3.46, physical p. 1038).
 * @param other   the frame of RIP, if the instruction begins there and reaches into `frame`; else 0.
 * @param process CR3 without bits 11:0, or 0: IpTrapCpu.process.
 * @param flags   RFLAGS.
 * @return 1: in another root, or in A with other pages. 0: nothing changes, so it is no fault of a trap. */
static inline int ip_trap_go(const IpTraps *t, IpTrapCpu *c, uint64_t frame, uint64_t other, uint64_t process,
                             uint64_t flags)
{
    c->came = 0;
    if (other == frame) other = 0;
    if (!ip_trap_has(t, frame) && !ip_trap_has(t, other)) {
        if (!c->code[0]) return 0;
        ip_trap_leave(c);
        return 1;
    }
    if (c->code[0] == frame && c->code[1] == other && c->process == process) return 0;
    for (unsigned p = 0; p < IpTrapPages; ++p) {
        const IpTrapPage *page = &t->page[p];
        /* Of two pages, the one that it has been in is no new visit. */
        if (!process || !page->sites || page->hot || page->frame != frame || frame == c->code[0] || frame == c->code[1]) continue;
        if (c->visited[p] != page->id) { c->visited[p] = page->id; c->visits[p] = c->resumed[p] = 0; }
        ++c->visits[p];
        c->resumed[p] += (flags & IP_FLAG_RF) != 0;
        c->came = 1;
        c->page = (uint8_t)(1 + p);
    }
    c->code[0] = frame;
    c->code[1] = other;
    c->process = process;
    if (!++c->moves) c->moves = 1;
    return 1;
}
/** The end of a beat. What all processors have counted in it is cut to the time that has passed, so several of them at
 * once count as one. After IpTrapWindow seconds: if less than one part in IpTrapFree was free of traps, the page whose
 * exits have cost the most is paused, and the count begins anew. That is not the one with the largest count: beside a
 * loop on one processor, a page with rare calls on several others can count for more. So
 * - a loop with a trap in it is paused after 5.3 s at the latest, whether an exit takes 4 us or 0.4 ms, and after 6 s
 *   if a way out takes nine to eleven times as long as a way in;
 * - one run of less than 2.2 s in any three pauses nothing, on however many processors. Many short runs can count for
 *   more than they last, each for up to a beat and 1/IpTrapRate s, 4.5 ms;
 * - nor do fewer than 300 exits in a second, whatever their cost is taken for, nor those whose cost is known and is
 *   less than 3/32 of the time together: at 4 us each, 23000 in a second. Spread evenly, more than that can be paused:
 *   an exit counts for up to IpTrapApart times its cost.
 * It can be wrong where `least` stands for the cost, which is with the call view, with a site that is not at the first
 * instruction, and with a page that hits without being left:
 * - it pauses what costs little, if there are more than 300 exits in a second and no short time behind any of them yet,
 *   or none behind the last 4000 to 6000 at 4 us each. With more than about 1500 exits in a second a short time now and
 *   then is not enough: in a host model an even program is paused with one in 2152 exits at 10000 in a second, and with
 *   one in 362 at 20000. For the page traps an interrupt soon behind an exit gives such a time. For the call view it
 *   does not, as what has run below CPL 3 is in both roots (ip_calls_side()) and makes no exit here. That is concluded
 *   from the code, and no trial has shown it;
 * - it pauses a loop later, if a time was short by chance. One that was 1/20 of the others changes nothing for a loop
 *   that takes 0.4 ms for an exit, and one of 1/1000 makes it 6 s. Ten of 1/20 in each second hide that loop for good;
 * - it does not pause a loop whose way out takes more than eleven times as long as its way in.
 *
 * Such short times come in numbers. In trial 629 (VMware nested SVM) a loop of calls had 56 to 295 gaps below 64 ticks
 * among 0.7 to 1.1 million, in six of ten boots on two processors and in none of ten on four. The shortest of these was
 * 7 to 9 ticks, and that of the other boots above 11000, but for one of 4305. In that image the TSC is read seven times
 * from a way in to the exit behind it, and eight times from a way out. So it went on by about one with each reading,
 * while whole exits ran. That VMware held it back is an inference: beneath a hypervisor our RDTSC is a guest's, which
 * it can intercept or give an offset (24593 Rev. 3.46, physical pp. 1241, 1244). `least` never grew in that image, and
 * five of the six were not paused. With what IpTrapForget adds, a host model with the counts of those boots pauses them
 * if the short gaps come behind each other, or none before the time that the logs give for the first one. The order of
 * the rest is not in the logs. The weak case is single ones, spread evenly over the whole window: with 150 in a million
 * 0.82 to 0.87 of it count, and it is paused; with 240 to 270 only 0.71 to 0.75, and it is not.
 *
 * It leans towards the pause. A pause that was not due is told, with its time, and costs the analyst the order to go on
 * and what the program did there meanwhile. One that is missing is not told: the program crawls, and can see it in its
 * own timing.
 *
 * The beat and the window can begin on one processor and end on another. The manual promises the order of its values
 * for one TSC, and a constant rate with TscInvariant (24593 Rev. 3.46, physical pp. 887, 888); that two agree is not
 * in these sections. Less than 0.9 ms between them changes nothing but that length. More can take a part of each beat
 * away, and a loop beside calls on another processor may not be paused then. ip_alike_tsc() refuses such a machine at
 * the start if its TSCWITHIN is below that: it was 17 us at most in trials 595 and 597, on VMware. The guest's TSC
 * ratio is not in it, as `now` is read in host mode (physical p. 1072). With Microsoft's hypervisor beneath, a TSC can
 * jump forward or backward later on (TLFS 6.0b, section 8.7, physical p. 83). Behind a jump back of IpTrapWindow
 * seconds or more the window begins anew; behind a shorter one nothing is judged until the TSC is where it was.
 *
 * One processor at a time is here, unless it is held up for a whole beat. Then a window can be judged wrongly or begin
 * anew, and the next one is whole. One that is held up between its reading of the TSC and the exchange of `beat` comes
 * with a `now` from before a beat that another one has begun. That is no jump, and ip_trap_many() leaves it out.
 *
 * With the call view, `share` keeps how near the last window came to a pause, for a loop that is not paused is not told.
 * Where `least` is far too short the share is too small as well: 0.24 to 0.59 in the five boots of trial 629 that were
 * not paused.
 * @param ran ticks of this beat; below 0: the TSC has jumped back by IpTrapWindow seconds or more.
 * @return 0, or the IpTrapPage.id of the page that has to be paused. */
static inline long ip_trap_judge(IpTraps *t, int64_t ran, int64_t now, int64_t hz)
{
    int64_t its[IP_TRAP_TAKERS], all = 0, sum = 0, greatest = 0;
    long hot = 0;
    for (unsigned p = 0; p < IP_TRAP_TAKERS; ++p) all += its[p] = _InterlockedExchange64(&t->page[p].took, 0);
    /* An exit counts for 1/IpTrapRate s at most, so behind a rest the beat is long, and only that much of it was busy. */
    const int64_t window = now - t->window, span = hz / IpTrapBeats + hz / IpTrapRate, most = ran < span ? ran : span;
    const int64_t passed = all < most ? all : most;
    if (ran > 0 && all) for (unsigned p = 0; p < IP_TRAP_TAKERS; ++p) t->page[p].sum += its[p] * passed / all;
    if (ran > 0 && window >= 0 && window < IpTrapWindow * hz) return 0;
    t->window = now;
    for (unsigned p = 0; p < IP_TRAP_TAKERS; ++p) {
        const int64_t of = _InterlockedExchange64(&t->page[p].cost, 0);
        sum += t->page[p].sum;
        t->page[p].sum = 0;
        if (of <= greatest) continue;
        greatest = of;
        hot = t->page[p].id;
    }
#if HV_CALLS
    t->share = window < 1000 ? 0 : (uint64_t)(sum / (window / 1000));
#endif
#if HV_IP_CALLS
    t->seen.sum = (uint64_t)sum;
    t->seen.window = (uint64_t)window;
    t->seen.judged = (uint64_t)now;
#endif
#if HV_IP_TRAP == 4 /* trap-endless: nothing is ever too much */
    hot = 0;
#endif
    return ran > 0 && window > 0 && sum > window - window / IpTrapFree ? hot : 0;
}
/** An exit of a trap: into a page, out of it, or a hit. Whoever is watched can cause as many as it likes. How much of
 * the time do they take?
 *
 * Their number does not say it, nor does the time in the handler: what the change to the host and back costs, and the
 * translations that are gone behind it, lies outside. In trial 597 (VMware nested SVM) each call of a function with a
 * site took about 2 ms longer, for a hit and, on average, two visits with their ways out. A fault of the tracking had
 * the lock for 15 us on one processor and for 30 us on four in trial 486. So the cost is measured from one exit to the
 * next on the same processor, and what one processor has found holds for all:
 * - a visit whose first instruction has the site hits before anything of the program has run. That time is all cost:
 *   `way`, for a way in or out, as both load another root. Something else can come in between, so a longer one makes
 *   it twice as much at most;
 * - as long as there was no such visit, a short time behind a way in or out is taken: `least`. A shorter one replaces it
 *   at once. One that was short by chance must not hide the cost of all others for good, so with each longer one it
 *   grows by 1/IpTrapForget and a tick, but not above that one. Two processors can do so at the same time. Each load and
 *   each store is whole (24593 Rev. 3.46, section 7.3.2, physical p. 659), and the value of one of them stays;
 * - a hit loads no other root and flushes nothing. It costs a short time behind a hit, found in the same way, and never
 *   more than a way.
 * An exit counts for the time until the next one on its processor, but for IpTrapApart times its cost at most, as
 * others of its kind can take longer, and never for more than 1/IpTrapRate s. So a loop counts in full, also if its
 * thread moves.
 * @param hit 1: a hit; 0: behind ip_trap_go().
 * @param rip where it hit, or where the fetch was stopped; 0: with RF = 1, so the instruction does not hit.
 * @param hz  ticks of the TSC in a second.
 * @return 0, or the IpTrapPage.id of the page that has to be paused: ip_trap_judge(). */
static inline long ip_trap_many(IpTraps *t, IpTrapCpu *c, int hit, uint64_t rip, uint64_t now, uint64_t hz)
{
    if (c->was_page) {
        const uint64_t longest = hz / IpTrapRate, since = now - c->last, gap = since < longest ? since : longest;
        const uint64_t least = t->least[c->was_hit], grown = least + least / IpTrapForget + 1, way = t->way;
        t->least[c->was_hit] = least && grown < gap ? grown : gap;
        if (hit && rip == c->entered) t->way = way && gap / 2 > way ? 2 * way : gap;
        uint64_t each = t->way ? t->way : t->least[0];
        if (c->was_hit && (!each || t->least[1] < each)) each = t->least[1];
        (void)_InterlockedExchangeAdd64(&t->page[c->was_page - 1].took, (int64_t)(gap / IpTrapApart < each ? gap : IpTrapApart * each));
        (void)_InterlockedExchangeAdd64(&t->page[c->was_page - 1].cost, (int64_t)(gap < each ? gap : each));
    }
    c->last = now;
    c->was_hit = (uint8_t)hit;
    c->was_page = c->page;
    c->entered = !hit && c->came ? rip : 0;

    const int64_t beat = (int64_t)(hz / IpTrapBeats), began = t->beat, ran = (int64_t)now - began;
    if (ran < beat && ran > -IpTrapWindow * (int64_t)hz) return 0;
    if (_InterlockedCompareExchange64(&t->beat, (int64_t)now, began) != began) return 0; /* another one judges */
    return ip_trap_judge(t, ran, (int64_t)now, (int64_t)hz);
}
#if HV_CALLS
/** The call view (ip_calls.h) begins, or goes on behind a pause: what it has cost before does not count, and without a
 * trap beside it what one of its exits costs is measured anew. */
static inline void ip_trap_calls_begin(IpTraps *t)
{
    IpTrapPage *view = &t->page[IpTrapPages];
    view->id = IpTrapOfCalls;
    view->took = view->sum = view->cost = 0;
    ip_trap_anew(t);
    t->share = 0;
#if HV_IP_CALLS
    __stosq((unsigned long long *)&t->seen, 0, sizeof t->seen / 8);
#endif
}
/** An exit of the call view: a way into a library or out of it, which loads another root as a way into a page does.
 * Calls and traps have one budget, so two that are bearable alone can be too much together. Then the one that has cost
 * the most is paused, and the call view counts as one.
 * @return as ip_trap_many(); IpTrapOfCalls: the call view has to be paused. */
static inline long ip_trap_many_calls(IpTraps *t, IpTrapCpu *c, uint64_t now, uint64_t hz)
{
    c->came = 0; /* no site is at the first instruction there, so the next hit does not say what a way costs */
    c->page = 1 + IpTrapPages;
    return ip_trap_many(t, c, 0, 0, now, hz);
}
#endif
#if HV_IP_CALLS
/** In front of ip_trap_many_calls(), with the lock of the map held: how long was the gap that ends with this exit?
 * @param library 1: the exit is a way into a library, so the gap lies behind one out of it. */
static inline void ip_trap_seen(IpTraps *t, const IpTrapCpu *c, int library, uint64_t now)
{
    const uint64_t since = now - c->last;
    unsigned long highest;
    if (!c->was_page) return;
    if (!t->least[0] || since < t->least[0]) t->seen.at = now;
    const unsigned bits = _BitScanReverse64(&highest, since) ? 1 + highest : 0;
    ++t->seen.gap[library != 0][bits < IpTrapGaps ? bits : IpTrapGaps - 1];
}
/** The numbers of ip_trap_cost_word(): `way`, both of `least`, and from IpTrapCostSeen on the quadwords of IpTrapSeen. */
enum { IpTrapCostWay, IpTrapCostLeast, IpTrapCostHit, IpTrapCostSeen };
/** @return all ones: there is no such number. */
static inline uint64_t ip_trap_cost_word(const IpTraps *t, uint64_t which)
{
    if (which == IpTrapCostWay) return t->way;
    if (which < IpTrapCostSeen) return t->least[which - IpTrapCostLeast];
    which -= IpTrapCostSeen;
    return which < sizeof t->seen / 8 ? ((const uint64_t *)&t->seen)[which] : ~UINT64_C(0);
}
#endif
/** The counts of a site, from 0 if they were those of an earlier one.
 * @param id of the site that this processor has loaded. The one in IpTraps can be another one by now. */
static inline IpTrapCount *ip_trap_count(IpTrapCpu *c, unsigned which, long id)
{
    IpTrapCount *n = &c->count[which];
    if (n->id != id) {
        n->id = id;
        n->hits = n->interrupted = n->waits = n->silent = 0;
    }
    return n;
}
/** The instruction of this site is the next to run, with RF = 1. */
static inline void ip_trap_here(IpTrapCpu *c, unsigned which, long id, uint64_t stack, int given)
{
    c->at = (uint8_t)(1 + which);
    c->at_id = id;
    c->stack = stack;
    c->given = given != 0;
}
/** A #DB in A, which ip_debug.h has found to be that of a site behind IpDebugPlain.
 * @param s     its number in the list that is loaded.
 * @param id    and its ID there.
 * @param stack RSP.
 * @param given the guest gets a #DB too.
 * @return the number of the site here. */
static inline unsigned ip_trap_hit(IpTrapCpu *c, unsigned s, long id, uint64_t stack, int given)
{
    const unsigned which = c->place[s - IpDebugPlain] - 1u;
    ++ip_trap_count(c, which, id)->hits;
    c->hit |= UINT64_C(1) << which;
    ip_trap_here(c, which, id, stack, given);
    return which;
}
/** Something else came before the instruction of the last hit, with RF = 0 in its frame: its sites hit again. */
static inline void ip_trap_interrupted(IpTrapCpu *c)
{
    for (unsigned which = 0; which < IpTrapSites && c->hit; ++which)
        if (c->hit >> which & 1) ++c->count[which].interrupted;
    c->hit = 0;
    c->at = 0;
}
/** In front of ip_trap_go(), if `at` is not 0: has the instruction there run? If not, the processor is at the first
 * instruction of a handler, and the frame on the stack has the address of the site. The thread will be back.
 * @param linear address of the instruction that was to be fetched.
 * @param cpl    of it. A handler that the program could write itself counts for nothing.
 * @param stack  RSP. The same as at the site: no frame was written.
 * @param word   the top of the stack, `words` of them. None at the entry of a SYSCALL: it writes no frame
 *               (24594 Rev. 3.39, physical pp. 1814-1815), and RSP and the words are the program's. */
static inline void ip_trap_left(IpTraps *t, IpTrapCpu *c, uint64_t linear, unsigned cpl, uint64_t stack,
                                const uint64_t word[IpDebugWords], unsigned words)
{
    const unsigned which = c->at - 1u;
    IpTrapSite *site = &t->page[which / IpTrapEach].site[which % IpTrapEach];
    const int same = site->id == c->at_id;
    if (same && site->address == linear) return; /* its second page */
    c->at = 0;
    if (!same) return;
    /* This thread was here, so it is in no handler from before: one that returned with RF = 0 has left its entry. */
    for (unsigned i = 0; i < IpTrapOpen; ++i) if (site->open[i] == c->stack) site->open[i] = 0;
    if (cpl || stack == c->stack) return;
    for (unsigned e = 0; e < 2; ++e) { /* without an error code, and with one */
        if (words < e + 3 || word[e] != site->address || (word[e + 1] & 3) != site->cpl) continue;
        if (!(word[e + 2] & IP_FLAG_RF) && !c->given) continue;
        unsigned place = 0;
        while (place < IpTrapOpen && site->open[place]) ++place;
        if (place == IpTrapOpen) place = site->next++ % IpTrapOpen;
        site->open[place] = c->stack;
        return;
    }
}
/** Behind ip_trap_go(): has the visit begun at the instruction of a site, with RF = 1?
 * @param linear address of the instruction.
 * @param stack  RSP.
 * @return 1 + the number of the site, if this thread was not there before: the instruction runs now, and nobody
 *         has seen it. 0: no. */
static inline unsigned ip_trap_silent(IpTraps *t, IpTrapCpu *c, uint64_t linear, unsigned cpl, uint64_t stack, uint64_t flags)
{
    if (!c->came || !(flags & IP_FLAG_RF)) return 0;
    for (unsigned which = 0; which < IpTrapSites; ++which) {
        const IpTrapPage *page = &t->page[which / IpTrapEach];
        IpTrapSite *site = &t->page[which / IpTrapEach].site[which % IpTrapEach];
        if (!(page->sites >> which % IpTrapEach & 1) || page->hot || page->frame != c->code[0]) continue;
        if (site->address != linear || site->cpl != cpl) continue;
        ip_trap_here(c, which, site->id, stack, 0);
        for (unsigned i = 0; i < IpTrapOpen; ++i) if (site->open[i] == stack) {
            site->open[i] = 0;
            return 0;
        }
        ++ip_trap_count(c, which, site->id)->silent;
        return 1 + which;
    }
    return 0;
}
/** What this processor has to load in A: the ordinary sites in their places, and behind them those of the pages
 * in `code`. In front of ip_debug_load(). */
static inline void ip_trap_list(const IpTraps *t, IpTrapCpu *c, const IpDebugList *plain, IpDebugList *to)
{
    unsigned n = IpDebugPlain;
    to->number = plain->number;
    for (unsigned s = 0; s < IpDebugSites; ++s) to->site[s] = plain->site[s];
    for (unsigned s = 0; s < IpTrapEach; ++s) c->place[s] = 0;
    for (unsigned k = 0; k < IpTrapCode && c->code[k] && c->process; ++k)
        for (unsigned which = 0; which < IpTrapSites; ++which) {
            const IpTrapPage *page = &t->page[which / IpTrapEach];
            const IpTrapSite *site = &page->site[which % IpTrapEach];
            if (!(page->sites >> which % IpTrapEach & 1) || page->hot || page->frame != c->code[k]) continue;
            if (n == IpDebugSites) { ++ip_trap_count(c, which, site->id)->waits; continue; }
            to->site[n].process = c->process;
            to->site[n].address = site->address;
            to->site[n].id = site->id;
            to->site[n].cpl = site->cpl;
            to->site[n].armed = 1;
            to->site[n].down = IpDebugUp;
            to->site[n].view = 0;
            c->place[n++ - IpDebugPlain] = (uint8_t)(1 + which);
        }
}
/** Behind ip_debug_load(): sites that have found no register.
 * @param list    what was loaded.
 * @param waiting what ip_debug_load() has returned. */
static inline void ip_trap_waits(IpTrapCpu *c, const IpDebugList *list, unsigned waiting)
{
    for (unsigned s = 0; s < IpTrapEach; ++s)
        if ((waiting >> (IpDebugPlain + s) & 1) && c->place[s])
            ++ip_trap_count(c, c->place[s] - 1u, list->site[IpDebugPlain + s].id)->waits;
}
/** May this site make one more record? Several processors can ask at the same time. If the ring has no room
 * for it, the caller takes it back from `made`. */
static inline int ip_trap_record(IpTrapSite *site)
{
    for (long made = site->made; (uint32_t)made < site->most; made = site->made)
        if (_InterlockedCompareExchange(&site->made, made + 1, made) == made) return 1;
    return 0;
}

/* ---- for the PC ---- */
/** One site, 14 quadwords. The PC reads it as it is. */
typedef struct {
    uint64_t number;        /**< from IpTrapFirst on */
    uint64_t id, address;
    uint64_t frame;         /**< IpTrapPage.frame. 0: the site waits for the next fetch there, or is paused */
    uint64_t cpl;
    uint64_t hot;           /**< 1: paused */
    uint64_t most, made;    /**< records */
    uint64_t hits, interrupted, waits; /**< of all processors */
    uint64_t visits, resumed; /**< of its page: IpTrapCpu */
    uint64_t silent;        /**< of the site, of all processors */
} IpTrapTold;
_Static_assert(sizeof(IpTrapTold) == 112, "the PC knows this layout");
/** The first site from this one on, without the counts.
 * @param which from 0 on. It becomes that of the site.
 * @return 0: there is none. */
static inline int ip_trap_next(const IpTraps *t, uint64_t *which, IpTrapTold *to)
{
    for (; *which < IpTrapSites; ++*which) {
        const IpTrapPage *page = &t->page[*which / IpTrapEach];
        const IpTrapSite *site = &page->site[*which % IpTrapEach];
        if (!(page->sites >> *which % IpTrapEach & 1)) continue;
        to->number = IpTrapFirst + *which;
        to->id = (uint64_t)site->id;
        to->address = site->address;
        to->frame = page->frame;
        to->cpl = site->cpl;
        to->hot = page->hot;
        to->most = site->most;
        to->made = (uint64_t)site->made;
        to->hits = to->interrupted = to->waits = to->visits = to->resumed = to->silent = 0;
        return 1;
    }
    return 0;
}
/** Add what one processor has counted. */
static inline void ip_trap_add(const IpTraps *t, const IpTrapCpu *c, IpTrapTold *to)
{
    const unsigned which = (unsigned)to->number - IpTrapFirst, p = which / IpTrapEach;
    const IpTrapCount *n = &c->count[which];
    if ((uint64_t)n->id == to->id) {
        to->hits += n->hits;
        to->interrupted += n->interrupted;
        to->waits += n->waits;
        to->silent += n->silent;
    }
    if (c->visited[p] != t->page[p].id) return;
    to->visits += c->visits[p];
    to->resumed += c->resumed[p];
}
#endif
