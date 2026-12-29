/** @file The rights of ip_track.h in the nested tables of all roots.
 *
 * O is the map's own root, and everybody but the watched process runs in it. The process runs in W. With HV_CALLS
 * it can have a second root (IpTrack.second), whose rights follow the states of the frames as those of W do. No image
 * has it yet. What is said of W here holds for each root of the process, and whoever writes an entry of W goes
 * through ip_track_root(): a right that is taken away in one root and stays in another would let a page run unseen.
 *
 * A second root has to begin as a copy of O's root, with tables of its own on the way to the watched top tables:
 * ip_track_leaf(). As a copy of W it would lead to W's own tables, and ip_track_end() would put them into the free
 * list twice. If a tracking is on already, ip_track_deny() is wrong too: in W it takes the right to run from frames
 * whose state says that they have it. Then ip_track_follow() with `begin` is for the new root only, and behind it
 * ip_track_put() for every frame that has a place.
 *
 * In W nothing may run that has not faulted. NX in an entry of an upper table holds for everything
 * below it (p. 620), so W's own tables (ip_view.h) get it in each entry that leads into a table or a
 * leaf of O, and W goes on without tables of its own there. The first fetch from a frame gives W three
 * tables on the way to it, as far as it has none: their entries are those of O with NX, but for
 * the one on the way. An entry of W leads to a table of its own if it names another table than O's entry in
 * the same place. O's tables stay where they are once they are made, so that is no guess.
 *
 * What it costs. For a frame O has to be split down to 4 KiB, and W needs its tables: at most two pages
 * for each 2 MiB that have a tracked frame, two for each 1 GiB and one for each 512 GiB. Windows
 * scatters the pages of a process, so nearly each frame can need its two. IpTrackTables is the bound for
 * all trackings of a run: the splits in O stay, while W's tables are used again by the next tracking.
 *
 * Every function here wants the lock of the map held and every other processor outside the guest. An
 * entry of an upper table that is in use must not change (p. 624). Whoever takes a right away has to
 * flush (p. 1014), for until then "it is unpredictable whether the old or updated entry will be used"
 * (p. 624): *flush says so. TLB_CONTROL flushes "when the VMRUN instruction is executed on that VMCB"
 * (p. 623), so each processor has to do it with its own. That none may be left out is an inference: of the
 * explicit ways to invalidate on that page only INVLPGB is broadcast to other processors, and the rule for
 * nested tables (p. 1014) names no processor at all.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Pure. Host tests: lab/tests/ip_track_test.c, and ip_track_roots_test.c with a second root. */
#ifndef HV_IP_TRACK_MAP_H
#define HV_IP_TRACK_MAP_H
#include "ip_track.h"
#include "ip_view.h"

/* IP_TRACK_EACH_ROOT(n, t) goes in front of a block, which is done for each root that the process has now.
 * ip_track_root(): the N_CR3 of root n, 0 is W. IpTrackLeaves: an entry in each root, and ip_track_in() is the one in
 * root n. Without HV_CALLS there is no loop, no n and no array, and an image has the code that it had without all this:
 * so no `break` and no `continue` in such a block, and n only as an argument of these two. IpTrackLeaves is no type
 * there, for with one more type name the compiler puts the constants of some images in another order. */
#if HV_CALLS
typedef UINT64 *IpTrackLeaves[2];
#define IP_TRACK_EACH_ROOT(n, t) for (unsigned n = 0; n < ((t)->second ? 2u : 1u); ++n)
#define ip_track_root(view, t, n) ((n) ? (t)->second : (view)->table[0])
#define ip_track_in(leaves, n) ((leaves)[n])
#else
#define IpTrackLeaves UINT64 *
#define IP_TRACK_EACH_ROOT(n, t)
#define ip_track_root(view, t, n) ((view)->table[0])
#define ip_track_in(leaves, n) (leaves)
#endif

/** Does W's entry of an upper table lead to a table of W, where O has `o`? */
static inline int ip_track_own(UINT64 o, UINT64 w)
{
    return (w & 1) && !(w & IP_MAP_PS) && (w & STOCK_NPT_FRAME) != (o & STOCK_NPT_FRAME);
}

/** Make W follow O below one of its own tables, and keep what may run.
 * @param begin 1: nothing may run from here on. */
static inline void ip_track_follow(const IpMap *map, const IpView *view, UINT64 from, UINT64 own, unsigned shift, int begin)
{
    const UINT64 *o = stock_npt_pool_at(&map->pool, from);
    volatile UINT64 *w = stock_npt_pool_at(&map->pool, own);
    for (unsigned i = 0; i < 512; ++i) {
        const UINT64 now = w[i];
        if (shift > 12 && ip_track_own(o[i], now)) {
            ip_track_follow(map, view, o[i] & STOCK_NPT_FRAME, now & STOCK_NPT_FRAME, shift - 9, begin);
            continue;
        }
        UINT64 entry = o[i] | (begin ? STOCK_NPT_NX : now & STOCK_NPT_NX); /* upper ones never lose it */
        if (!o[i]) entry = 0; /* above the reach */
        const UINT64 frame = entry & STOCK_NPT_FRAME;
        if (shift == 12 && frame && (frame == view->top[0] || frame == view->top[1])) entry |= 0x42; /* as ip_view_sync() */
        if (entry != now) w[i] = entry;
    }
}
/** In place of ip_view_sync() while tracking is on. */
static inline void ip_track_sync(const IpMap *map, const IpView *view, const IpTrack *t)
{
    (void)t; /* without HV_CALLS */
    IP_TRACK_EACH_ROOT(n, t) { ip_track_follow(map, view, map->root, ip_track_root(view, t, n), 39, 0); }
}
/** Behind any work on O: W follows it. While tracking is on it must not get back what it may not run. */
static inline void ip_track_roots(const IpMap *map, const IpView *view, const IpTrack *t)
{
    if (t->on) ip_track_sync(map, view, t);
    else ip_view_sync(map, view);
}
/** Tracking begins, behind an ip_view_sync(): nothing may run in any root of the process. */
static inline void ip_track_deny(const IpMap *map, const IpView *view, IpTrack *t, BOOLEAN *flush)
{
    IP_TRACK_EACH_ROOT(n, t) { ip_track_follow(map, view, map->root, ip_track_root(view, t, n), 39, 1); }
#if HV_TRAPS
    ++t->traps.epoch;
#endif
    ++t->takes;
    *flush = TRUE;
}

/** A table for W: one that a tracking has left, or a new one.
 * @return its address; the caller has asked ip_track_room(). */
static inline UINT64 ip_track_take(IpMap *map, IpTrack *t)
{
    UINT64 page = t->free;
    if (page) t->free = *stock_npt_pool_at(&map->pool, page);
    else {
        (void)stock_npt_pool_take(&map->pool, &page);
        ++t->pages;
    }
    return page;
}
/** Are there tables enough to give this frame rights of its own in all roots? O cannot use those that a
 * tracking has left. What the map keeps for itself in the pool stays there: without it a write of an MTRR
 * would stop the machine ("MAP PAGES OUT"), and a program must not be able to bring that about. */
static inline int ip_track_room(const IpMap *map, const IpView *view, const IpTrack *t, UINT64 gpa)
{
    UINT32 pages = 0, mine = 0, left = 0;
    IP_TRACK_EACH_ROOT(n, t) {
        pages = 0; /* O is split once for all of them, so each root counts the same */
        const UINT64 *o = stock_npt_pool_at(&map->pool, map->root);
        const UINT64 *w = stock_npt_pool_at(&map->pool, ip_track_root(view, t, n));
        for (unsigned shift = 39; shift > 12; shift -= 9) {
            const UINT64 from = o ? o[gpa >> shift & 511] : 0, to = w ? w[gpa >> shift & 511] : 0;
            const int own = w && (!o || ip_track_own(from, to));
            if (o && (from & IP_MAP_PS)) o = 0;
            else if (o) o = stock_npt_pool_at(&map->pool, from & STOCK_NPT_FRAME);
            pages += !o;
            mine += !own;
            w = own ? stock_npt_pool_at(&map->pool, to & STOCK_NPT_FRAME) : 0;
        }
    }
    for (UINT64 page = t->free; page && left < mine; page = *stock_npt_pool_at(&map->pool, page)) ++left;
    pages += mine - left;
    return pages <= ip_map_room(map) && pages <= IpTrackTables - t->pages;
}

/** The entry for a 4 KiB page in each root of the process. O is split down to it, and each of them has tables of its
 * own on the way behind this call.
 * @param from what O has there. */
static inline const char *ip_track_leaf(IpMap *map, const IpView *view, IpTrack *t, UINT64 gpa, IpTrackLeaves *leaf,
                                        UINT64 *from, BOOLEAN *flush)
{
    UINT64 *slot;
    const UINT32 used = map->pool.used;
    const char *why = ip_map_leaf(map, gpa, &slot, flush);
    if (why) return why;
    t->pages += map->pool.used - used;
    IP_TRACK_EACH_ROOT(n, t) {
        const UINT64 *o = stock_npt_pool_at(&map->pool, map->root);
        UINT64 *w = stock_npt_pool_at(&map->pool, ip_track_root(view, t, n));
        for (unsigned shift = 39; shift > 12; shift -= 9) {
            const unsigned at = gpa >> shift & 511;
            const UINT64 *next = stock_npt_pool_at(&map->pool, o[at] & STOCK_NPT_FRAME);
            if (!ip_track_own(o[at], w[at])) {
                const UINT64 page = ip_track_take(map, t);
                UINT64 *own = stock_npt_pool_at(&map->pool, page);
                for (unsigned i = 0; i < 512; ++i) own[i] = next[i] ? next[i] | STOCK_NPT_NX : 0;
                *(volatile UINT64 *)&w[at] = page | IP_MAP_TABLE;
                *flush = TRUE;
            }
            w = stock_npt_pool_at(&map->pool, w[at] & STOCK_NPT_FRAME);
            o = next;
        }
        ip_track_in(*leaf, n) = &w[gpa >> 12 & 511];
    }
    *from = *slot;
    return 0;
}

/** Give a frame the rights of its state in all roots.
 * @param flush set if a right is taken away or a table is another one.
 * @return NULL; "TRACK TABLES OUT", and nothing has changed. */
static inline const char *ip_track_put(IpMap *map, const IpView *view, IpTrack *t, UINT64 frame, IpTrackState state,
                                       BOOLEAN *flush)
{
    IpTrackLeaves leaf;
    UINT64 from;
    BOOLEAN taken = FALSE;
    if (!ip_track_room(map, view, t, frame)) return "TRACK TABLES OUT";
    const char *why = ip_track_leaf(map, view, t, frame, &leaf, &from, &taken);
    if (why) return why;
    if (state != IpTrackBlind) { /* that one keeps in O whatever it has */
#if defined(HV_IP_TRACK) && HV_IP_TRACK == 2 /* track-one-root: O stays writable */
        const unsigned rights = IpMapR | IpMapW | IpMapX;
#else
        const unsigned rights = state == IpTrackRun ? IpMapR | IpMapX : IpMapR | IpMapW | IpMapX;
#endif
        why = ip_map_rights(map, frame, rights, &taken);
        if (why) return why;
        from = (*ip_track_in(leaf, 0) & STOCK_NPT_FRAME) | 0x25 | (state == IpTrackRun ? 0 : 0x42);
    } else if (frame == view->top[0] || frame == view->top[1]) from |= 0x42;
    if (state == IpTrackNot || state == IpTrackWritten) from |= STOCK_NPT_NX;
#if HV_TRAPS
    const IpTrackFrame *p = ip_track_find(t, frame, 0);
    if (ip_trap_has(&t->traps, frame) || (p && (p->flags & IpTrackAsk))) from |= STOCK_NPT_NX; /* ip_trap_map.h */
    ++t->traps.epoch;
#endif
    IP_TRACK_EACH_ROOT(n, t) {
        if (stock_npt_edit_narrows(*ip_track_in(leaf, n), from)) taken = TRUE;
        *(volatile UINT64 *)ip_track_in(leaf, n) = from;
    }
    if (taken) { ++t->takes; *flush = TRUE; }
    return 0;
}

/** One of the tables of a root of the process and all below it, but for those of the watch: nobody uses them any more.
 * The watch has none in a second root, so all of that go. */
static inline void ip_track_drop(const IpMap *map, const IpView *view, IpTrack *t, UINT64 from, UINT64 own, unsigned shift)
{
    const UINT64 *o = stock_npt_pool_at(&map->pool, from), *w = stock_npt_pool_at(&map->pool, own);
    int watch = 0;
    for (unsigned i = 0; shift > 12 && i < 512; ++i)
        if (ip_track_own(o[i], w[i])) ip_track_drop(map, view, t, o[i] & STOCK_NPT_FRAME, w[i] & STOCK_NPT_FRAME, shift - 9);
    for (unsigned i = 0; i < IpViewOwn; ++i) watch |= view->table[i] == own;
    if (watch) return;
    *stock_npt_pool_at(&map->pool, own) = t->free;
    t->free = own;
}
/** Tracking ends: every frame gets its rights in O back, and W the ones of O. A second root ends with it. Needs no
 * table, so it cannot fail. */
static inline void ip_track_end(IpMap *map, const IpView *view, IpTrack *t, IpTrackOver over, BOOLEAN *flush)
{
    for (unsigned i = 0; i < IpTrackPlaces; ++i)
        if (t->frame[i].frame && t->frame[i].state == IpTrackRun) (void)ip_map_open_write(map, t->frame[i].frame);
    IP_TRACK_EACH_ROOT(n, t) { ip_track_drop(map, view, t, map->root, ip_track_root(view, t, n), 39); }
#if HV_CALLS
    t->second = 0;
#endif
    ip_view_sync(map, view);
    ip_track_finish(t, over);
#if HV_TRAPS
    ++t->traps.epoch;
#endif
    ++t->takes;
    *flush = TRUE;
}
#endif
