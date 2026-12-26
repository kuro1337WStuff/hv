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
 * name a page that does not exist yet, and it follows the address when the system puts another frame there.
 *
 * An instruction can lie in two pages. Then both may run in A. If both have sites, the ones of the page that
 * was fetched last come first, and what finds no register is counted in IpTrapCount.waits.
 *
 * What it does not see:
 * - a frame that runs in W already through another address, and is mapped at the address of a trap later: it
 *   makes no fault;
 * - a site inside the page, if the program comes to it behind a MOV SS or POP SS (p. 708), or by an IRET that
 *   sets RF (p. 517). The visit is counted all the same;
 * - what a page does while its sites are paused, because a processor came to them too often: ip_trap_many().
 *
 * Pure: no lock, no table, no clock. Everything of IpTraps changes with the lock of the map held and every
 * processor outside the guest, but for IpTrapSite.made. Host test: lab/tests/ip_trap_test.c. */
#ifndef HV_IP_TRAP_H
#define HV_IP_TRAP_H
#include <intrin.h>
#include <stdint.h>
#include "ip_debug.h"

/** Starting values, none of them measured, but for those that follow from the processor. */
enum {
    IpTrapPages = 16,
    IpTrapEach = 4,         /**< sites of a page: as many as there are registers */
    IpTrapSites = IpTrapPages * IpTrapEach,
    IpTrapCode = 2,         /**< pages that run in A at the same time: an instruction lies in two at most */
    IpTrapTables = 1 + 3 * IpTrapCode, /**< pages of tables for the A of one processor */
    IpTrapHotMost = 50000,  /**< visits and hits of one processor in a second, after which a page is paused */
    IpTrapFirst = 0x40,     /**< the number of site 0 for whoever asks. Those of ip_debug_arm() are below */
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
    uint8_t cpl;
} IpTrapSite;
typedef struct {
    uint64_t linear;        /**< its first byte */
    uint64_t frame;         /**< what runs there; 0: nothing has so far */
    long id;                /**< of its first site: another one is another page, whose visits begin at 0 */
    uint8_t sites;          /**< bit s: site[s] is armed. 0: this place is free */
    uint8_t hot;            /**< 1: paused, and the page runs in W: until ip_trap_again() */
    IpTrapSite site[IpTrapEach];
} IpTrapPage;
/** One for all processors. Zeroed: no trap. */
typedef struct {
    uint32_t epoch;         /**< goes up with each change of W's tables: an A that was built before is old */
    uint32_t over;          /**< IpTrapOver of the last ones */
    uint32_t gone;          /**< sites that the last ip_trap_end() has taken away */
    IpTrapPage page[IpTrapPages];
} IpTraps;

/** What one processor has counted at one site. Only that processor writes it. */
typedef struct {
    long id;                /**< of the site; another one: these are the numbers of an earlier site */
    uint64_t hits;
    uint64_t interrupted;   /**< of those, as in IpDebugCount: the program has passed hits - interrupted times */
    uint64_t waits;         /**< times that it was in the page without a register for the site: above 0, hits
                             *   can be missing */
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
    uint64_t hit;                /**< bit n: site n is one of the hit that is resumed */
    uint32_t events;             /**< since `window`, a value of the TSC: ip_trap_many() */
    uint64_t window;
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
 *         ip_trap_beside(); "TRAP NO REGISTER": this page has as many sites as the ordinary ones leave registers;
 *         "TRAP PAGES": IpTrapPages are in use. */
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
    if ((page ? ip_trap_bits(page->sites) : 0u) + ip_trap_plain(list) >= IpTrapEach) return "TRAP NO REGISTER";
    if (!page) {
        if (!free) return "TRAP PAGES";
        page = free;
        page->linear = address & ~UINT64_C(0xfff);
        page->frame = 0;
        page->hot = 0;
    }
    while (page->sites >> s & 1) ++s;
    ip_debug_change(list);
    if (!page->sites) page->id = list->number;
    page->site[s].address = address;
    page->site[s].id = list->number;
    page->site[s].most = (uint32_t)most;
    page->site[s].made = 0;
    page->site[s].cpl = (uint8_t)cpl;
    page->sites |= (uint8_t)(1u << s);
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
    }
    c->code[0] = frame;
    c->code[1] = other;
    c->process = process;
    if (!++c->moves) c->moves = 1;
    return 1;
}
/** A visit or a hit. Whoever is watched can cause as many as it likes, and each costs an exit or two.
 * @param hz ticks of the TSC in a second.
 * @return 1: IpTrapHotMost of them in one second: the pages in `code` have to be paused. */
static inline int ip_trap_many(IpTrapCpu *c, uint64_t now, uint64_t hz)
{
    if (now - c->window >= hz) {
        c->window = now;
        c->events = 0;
    }
    return ++c->events >= IpTrapHotMost;
}
/** The counts of a site, from 0 if they were those of an earlier one.
 * @param id of the site that this processor has loaded. The one in IpTraps can be another one by now. */
static inline IpTrapCount *ip_trap_count(IpTrapCpu *c, unsigned which, long id)
{
    IpTrapCount *n = &c->count[which];
    if (n->id != id) {
        n->id = id;
        n->hits = n->interrupted = n->waits = 0;
    }
    return n;
}
/** A #DB in A, which ip_debug.h has found to be that of a site behind IpDebugPlain.
 * @param s  its number in the list that is loaded.
 * @param id and its ID there.
 * @return the number of the site here. */
static inline unsigned ip_trap_hit(IpTrapCpu *c, unsigned s, long id)
{
    const unsigned which = c->place[s - IpDebugPlain] - 1u;
    ++ip_trap_count(c, which, id)->hits;
    c->hit |= UINT64_C(1) << which;
    return which;
}
/** Something else came before the instruction of the last hit: its sites hit again. */
static inline void ip_trap_interrupted(IpTrapCpu *c)
{
    for (unsigned which = 0; which < IpTrapSites && c->hit; ++which)
        if (c->hit >> which & 1) ++c->count[which].interrupted;
    c->hit = 0;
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
/** One site, 13 quadwords. The PC reads it as it is. */
typedef struct {
    uint64_t number;        /**< from IpTrapFirst on */
    uint64_t id, address;
    uint64_t frame;         /**< 0: nothing has run there since it was armed */
    uint64_t cpl;
    uint64_t hot;           /**< 1: paused */
    uint64_t most, made;    /**< records */
    uint64_t hits, interrupted, waits; /**< of all processors */
    uint64_t visits, resumed; /**< of its page: IpTrapCpu */
} IpTrapTold;
_Static_assert(sizeof(IpTrapTold) == 104, "the PC knows this layout");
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
        to->hits = to->interrupted = to->waits = to->visits = to->resumed = 0;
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
    }
    if (c->visited[p] != t->page[p].id) return;
    to->visits += c->visits[p];
    to->resumed += c->resumed[p];
}
#endif
