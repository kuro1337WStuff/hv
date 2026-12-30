/** @file The nested tables of page traps (ip_trap.h): A, the root of one processor in which a page with sites
 * runs and nothing else, and the right that such a page has not in W.
 *
 * A lies over W. Only the tables on the way to the pages that run are A's own, seven for two pages. Every other
 * entry is the one of W with NX, and "a page-map level-4 NX bit controls the ability to execute code from all"
 * pages below it (p. 620). So A has the rights of W for reads and writes everywhere, also at the watched top
 * tables, and what changes in a table that A shares is right in A at once. What changes in one that A has copied
 * makes A old: IpTraps.epoch. ip_trap_build() makes it anew before the next entry.
 *
 * The code pages have entries of 4 KiB in W, and W has tables of its own down to them: a frame gets both when it
 * runs for the first time (ip_track_leaf()), and keeps them until the tracking ends.
 *
 * All roots have one ASID, so a processor flushes when it loads another one (pp. 1013-1014), and when A has been
 * built again under the same address: ip_trap_gate(). It does so however few entries were stored: one that takes a right
 * away or leads elsewhere is enough (p. 1014).
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Pure. Host tests: lab/tests/ip_trap_test.c, and ip_track_roots_test.c with a second root. */
#ifndef HV_IP_TRAP_MAP_H
#define HV_IP_TRAP_MAP_H
#include "ip_track_map.h"

/** Can each of so many processors have its tables? What the map keeps for itself in the pool stays there, as for
 * ip_track_room().
 * @param missing processors that have none yet. */
static inline int ip_trap_room(const IpMap *map, const IpTrack *t, UINT32 missing)
{
    UINT32 pages = missing * IpTrapTables, left = 0;
    for (UINT64 page = t->free; page && left < pages; page = *stock_npt_pool_at(&map->pool, page)) ++left;
    pages -= left;
    return pages <= ip_map_room(map) && pages <= IpTrackTables - t->pages;
}
/** Tables for one processor, behind ip_trap_room(). They stay its own. */
static inline void ip_trap_take(IpMap *map, IpTrack *t, IpTrapCpu *c)
{
    for (unsigned i = 0; i < IpTrapTables && !c->table[i]; ++i) c->table[i] = ip_track_take(map, t);
}

/** The place in `table` of A's table on the way to code[n], `level` steps below the root. It is that of code[0]
 * as long as both have the same way, as in ip_view_own(). */
static inline unsigned ip_trap_own(const uint64_t code[IpTrapCode], unsigned n, unsigned level)
{
    if (!level) return 0;
    if (n && !((code[0] ^ code[1]) >> (48 - 9 * level))) n = 0;
    return 3 * n + level;
}
/** Build A for the pages in c->code. The processor is outside the guest, and W cannot change meanwhile. A page
 * that the tracking does not let run has no right here either: its fetch is a fault, and the tracking's. Nor has
 * one with IpTrackAsk.
 * An entry is stored only if it is another one than A's table has now, as in ip_view_sync(): for a page that was the last
 * one too that is none, and beneath another hypervisor each store can be dear. It is compared with the table and not with
 * what is remembered of it, so it does not matter who has had the table before. All 64 bits count, also A and D, which the
 * processor can have set (p. 1036). */
static inline void ip_trap_build(const IpMap *map, const IpView *view, IpTrack *t, IpTrapCpu *c)
{
    const uint64_t *code = c->code;
    const uint32_t epoch = *(const volatile uint32_t *)&t->traps.epoch; /* first: what changes from here on makes A old */
    for (unsigned n = 0; n < IpTrapCode && code[n]; ++n) {
        UINT64 from = view->table[0];
        for (unsigned level = 0; level < IpViewTables; ++level) {
            const unsigned shift = 39 - 9 * level, own = ip_trap_own(code, n, level);
            const UINT64 *w = stock_npt_pool_at(&map->pool, from);
            volatile UINT64 *a = stock_npt_pool_at(&map->pool, c->table[own]);
            for (unsigned i = 0; i < 512 && (!n || own > 3); ++i) { /* else code[0] has filled it */
#if HV_IP_TRAP == 3 /* trap-kept: what runs in W runs in A too, so nobody leaves it */
                UINT64 entry = w[i];
#else
                UINT64 entry = w[i] ? w[i] | STOCK_NPT_NX : 0;
#endif
                for (unsigned m = 0; m < IpTrapCode && code[m]; ++m) {
                    if (i != (code[m] >> shift & 511) || ip_trap_own(code, m, level) != own) continue;
                    const IpTrackFrame *p = shift > 12 ? 0 : ip_track_find(t, code[m], 0);
                    if (shift > 12) entry = c->table[ip_trap_own(code, m, level + 1)] | IP_MAP_TABLE;
                    else if (p && ip_track_may(p->state, IpTrackFetch) && !(p->flags & IpTrackAsk)) entry = w[i] & ~STOCK_NPT_NX;
                }
                if (a[i] == entry) continue;
                a[i] = entry;
#if HV_TRAP_PARTS
                ++c->stored;
#endif
            }
            from = w[code[n] >> shift & 511] & STOCK_NPT_FRAME;
        }
    }
    c->built = c->moves;
    c->epoch = epoch;
}
/** Has A to be built before this processor enters with it? */
static inline int ip_trap_old(const IpTraps *t, const IpTrapCpu *c) { return c->built != c->moves || c->epoch != t->epoch; }

/** Take a tracked frame the right to run in every root of the process, or give it back. A is not one of them. The caller
 * has the gate closed.
 * @param runs 1: it runs there, if its state says so.
 * @param flush set if a right is taken away. */
static inline void ip_trap_right(const IpMap *map, const IpView *view, IpTrack *t, const IpTrackFrame *p, int runs,
                                 BOOLEAN *flush)
{
    IP_TRACK_EACH_ROOT(n, t) {
        UINT64 *table = stock_npt_pool_at(&map->pool, ip_track_root(view, t, n));
        for (unsigned shift = 39; shift > 12; shift -= 9)
            table = stock_npt_pool_at(&map->pool, table[p->frame >> shift & 511] & STOCK_NPT_FRAME);
        volatile UINT64 *leaf = &table[p->frame >> 12 & 511];
        const UINT64 now = *leaf, entry = ip_track_sided(
            runs && ip_track_may(p->state, IpTrackFetch) ? now & ~STOCK_NPT_NX : now | STOCK_NPT_NX, t, p, n);
        ++t->traps.epoch; /* once for each root is as good as once: it is only asked whether it is another one */
        if (entry != now) {
            *leaf = entry;
            if (stock_npt_edit_narrows(now, entry)) {
                ++t->takes; /* the same */
                *flush = TRUE;
            }
        }
    }
}

/** This frame has run at the address of a trap, and another one is there now, or none. It can come back with the same
 * content, which is no fault of the tracking. So its next fetch in W or A is one, and says by which address:
 * ip_trap_asked(). The caller has the gate closed. */
static inline void ip_trap_ask(const IpMap *map, const IpView *view, IpTrack *t, uint64_t frame, BOOLEAN *flush)
{
    IpTrackFrame *p = frame ? ip_track_find(t, frame, 0) : 0;
    if (!p) return;
    p->flags |= IpTrackAsk;
    ip_trap_right(map, view, t, p, 0, flush);
}

/** The last check before VMRUN.
 * @return NULL; "TRAP OLD": the processor is in A and has another root loaded, or one that was built for other
 *         pages; "TRAP STALE": A is another one than at the last entry with it, and TLB_CONTROL (05Ch, p. 1244)
 *         leaves translations of that one. */
static inline const char *ip_trap_gate(const uint8_t *vmcb, IpTrapCpu *c)
{
    if (!c->code[0]) return 0;
    if (c->built != c->moves || ip_vmcb64(vmcb, 0x0b0) != c->table[0]) return "TRAP OLD";
    if ((c->was_built != c->built || c->was_epoch != c->epoch) && vmcb[0x05c] != 1 && vmcb[0x05c] != 3) return "TRAP STALE";
    c->was_built = c->built;
    c->was_epoch = c->epoch;
    return 0;
}
#endif
