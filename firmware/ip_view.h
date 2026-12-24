/** @file Two nested roots for one guest: W for the process that is watched, O for all others.
 * They lead to the same memory everywhere and differ in rights only.
 *
 * One page differs, the frame of the watched process's top page table. In O it is read-only.
 * "Table walks for guest page tables are by default treated as user writes at the nested page
 * table level" (p. 1036), also where every accessed and dirty bit is set already: a plain read
 * of an entry is a write too as long as RogptEn and PagingWriteEn are 0 (table on p. 1037), and
 * ip_state_controls() leaves both 0. So the first walk behind a switch to this process is an exit
 * 400h with EXITINFO1 bit 33 (p. 1038), and the processor goes on in W.
 *
 * What needs no walk goes on in O: MOV CR3 leaves global translations (p. 622). Those of a kernel
 * do no harm. But if an operating system marks a user page global, the watched process can run in O
 * with a translation that another process has left. ip_fixture_view.h has a phase for that.
 *
 * The way back is a write of CR3. It is intercepted in W only (VMCB 000h bit 19, p. 1241), so no
 * other process pays for it. A task switch writes CR3 without this exit (p. 998): the processor
 * stays in W until the next MOV CR3.
 *
 * Both roots have the same ASID. Another N_CR3 flushes nothing, for translations are tagged by the
 * ASID, and VMRUN does not flush (p. 1013). So the caller flushes all translations of the guest, the
 * global ones too, at each change of the root (03h in Table 15-9, p. 1014).
 *
 * W has four tables of its own, those on the way to that frame, and shares every other one with O.
 * A change below a shared table is one of both roots. Of the four ip_view_sync() makes copies again,
 * and whoever has changed the map calls it before the map lock is free: ip_map_give().
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Pure: the caller gives the map, the VMCB and the records. Host test: lab/tests/ip_view_test.c. */
#ifndef HV_IP_VIEW_H
#define HV_IP_VIEW_H
#include "ip_debug.h" /* IP_CR3_BASE */
#include "ip_exit.h"  /* ip_vmcb64 */
#include "ip_map.h"

enum { IpViewTables = 4 /**< from the root to the page table */ };
#define IP_VIEW_CR3 (UINT32_C(1) << 19) /**< VMCB 000h: intercept writes of CR3 (p. 1241) */

/** The watch, one for all processors. Zeroed: none. Changed with the map lock held and every
 * processor outside the guest. */
typedef struct {
    uint32_t number;            /**< another one after each change */
    uint64_t top;               /**< the frame of the watched top table, 0 for no watch */
    UINT64 table[IpViewTables]; /**< W's own, [0] is its N_CR3. Taken from the pool by the first watch
                                 *   and kept for the next ones */
} IpView;

/** What one processor has counted since the watch began. Quadwords only: IpCallSeen. */
typedef struct {
    uint64_t in;       /**< changes to W while CR3 names the watched table */
    uint64_t user;     /**< of these, at CPL 3 */
    uint64_t delivery; /**< of these, in the delivery of an event */
    uint64_t outside;  /**< changes to W by somebody else, who has written to the frame */
    uint64_t out;      /**< changes to O, each at a write of CR3 */
    uint64_t same;     /**< writes of CR3 in W that name the watched table again */
    uint64_t info;     /**< EXITINFO1 of the last change to W; no count */
    uint64_t own;      /**< ip_view_mark(): code at CPL 3 in the watched process */
    uint64_t missed;   /**< of these, in O. One is enough to refute what this file rests on */
    uint64_t other;    /**< and in any other process */
    uint64_t kept;     /**< of these, in W */
} IpViewSeen;

/** What each processor has loaded. It judges an exit by this and not by the watch, which may have
 * changed since its last entry. */
typedef struct {
    uint32_t number;
    uint8_t in; /**< in W */
    uint64_t top;
    IpViewSeen seen;
} IpViewCpu;

/* ---- the two roots ---- */
/** Make W's four tables follow O's. Each entry is stored once, with its last value, and only if it
 * is another one: safe wherever the change of O was, also behind ip_map_open_write(). */
static inline void ip_view_sync(const IpMap *map, const IpView *view)
{
    UINT64 from = map->root;
    if (!view->top) return;
    for (unsigned level = 0; level < IpViewTables; ++level) {
        const unsigned shift = 39 - 9 * level, at = (unsigned)(view->top >> shift & 511);
        const UINT64 *o = stock_npt_pool_at(&map->pool, from);
        volatile UINT64 *w = stock_npt_pool_at(&map->pool, view->table[level]);
        for (unsigned i = 0; i < 512; ++i) {
            UINT64 entry = o[i];
            if (i == at) entry = shift > 12 ? view->table[level + 1] | IP_MAP_TABLE : entry | 0x42; /* R/W and D */
            if (w[i] != entry) w[i] = entry;
        }
        from = o[at] & STOCK_NPT_FRAME;
    }
}

/** Begin a watch. W is there behind the next ip_view_sync().
 * @param top   CR3 of the process without bits 11:0.
 * @param flush set: every processor has to flush before its next VMRUN.
 * @return NULL; "VIEW TWICE": there is a watch; "VIEW ADDRESS"; "VIEW PAGE": it is not ordinary
 *         memory of the guest; "MAP PAGES OUT". A refusal has changed nothing. */
static inline const char *ip_view_begin(IpMap *map, IpView *view, uint64_t top, BOOLEAN *flush)
{
    if (view->top) return "VIEW TWICE";
    if (!top || (top & 0xfff) || top >= map->reach) return "VIEW ADDRESS";
    const StockNptLookup now = stock_npt_lookup(&map->pool, map->root, top, 52);
    if (!now.rights.present || !now.rights.write || !now.rights.exec || now.frame != top) return "VIEW PAGE";
    if ((now.shift - 12u) / 9 + (view->table[0] ? 0 : IpViewTables) > ip_map_room(map)) return "MAP PAGES OUT";
#if HV_IP_VIEW == 2 /* view-open: the frame stays writable in O */
    const char *why = ip_map_rights(map, top, IpMapR | IpMapW | IpMapX, flush);
#else
    const char *why = ip_map_rights(map, top, IpMapR | IpMapX, flush);
#endif
    if (why) return why;
    if (!view->table[0])
        for (unsigned level = 0; level < IpViewTables; ++level) (void)stock_npt_pool_take(&map->pool, &view->table[level]);
    view->top = top;
    ++view->number;
    *flush = TRUE;
    return 0;
}

/** End it. The frame is writable in O again, and a processor that still had the old translation
 * would exit at a page that nobody knows: hence the flush.
 * @return NULL; "VIEW NONE". */
static inline const char *ip_view_end(IpMap *map, IpView *view, BOOLEAN *flush)
{
    if (!view->top) return "VIEW NONE";
    const char *why = ip_map_rights(map, view->top, IpMapR | IpMapW | IpMapX, flush);
    if (why) return why;
    view->top = 0;
    ++view->number;
    *flush = TRUE;
    return 0;
}

/* ---- one processor ---- */
/** Load a root. The caller flushes. */
static inline void ip_view_set(uint8_t *vmcb, const IpMap *map, const IpView *view, IpViewCpu *c, int in)
{
    const uint32_t cr = ip_vmcb32(vmcb, 0x000);
    c->in = (uint8_t)in;
    ip_vmcb_put64(vmcb, 0x0b0, in ? view->table[0] : map->root);
    ip_vmcb_put32(vmcb, 0x000, in ? cr | IP_VIEW_CR3 : cr & ~IP_VIEW_CR3);
}

/** Before each entry, where the watch can no longer change: a new one, or none any more. It begins
 * in O, also for a processor whose CR3 is the watched one: its next walk is an exit.
 * @return 1: the caller flushes. */
static inline int ip_view_enter(uint8_t *vmcb, const IpMap *map, const IpView *view, IpViewCpu *c)
{
    volatile uint64_t *seen = (volatile uint64_t *)&c->seen; /* volatile: no memset call without a C runtime */
    if (c->number == view->number) return 0;
    for (unsigned i = 0; i < sizeof c->seen / 8; ++i) seen[i] = 0;
    c->number = view->number;
    c->top = view->top;
    ip_view_set(vmcb, map, view, c, 0);
    return 1;
}

static inline int ip_view_watched(const uint8_t *vmcb, const IpViewCpu *c)
{
    return c->top && (ip_vmcb64(vmcb, 0x550) & IP_CR3_BASE) == c->top;
}

typedef enum {
    IpViewNo,   /**< at another page */
    IpViewGoes, /**< W is loaded: the caller flushes, and the access is made again */
    IpViewStale /**< in W, where the page is writable: the translation is one of O */
} IpViewFault;
/** Exit 400h. Whoever writes to the frame from outside is in W too, until its next write of CR3. */
static inline IpViewFault ip_view_fault(uint8_t *vmcb, const IpMap *map, const IpView *view, IpViewCpu *c)
{
    if (!c->top || (ip_vmcb64(vmcb, 0x080) & ~UINT64_C(0xfff)) != c->top) return IpViewNo;
    if (c->in) return IpViewStale;
    if (ip_view_watched(vmcb, c)) {
        ++c->seen.in;
        c->seen.user += vmcb[0x4cb] == 3;
        c->seen.delivery += ip_vmcb32(vmcb, 0x088) >> 31; /* EXITINTINFO.V (p. 994) */
    } else ++c->seen.outside;
    c->seen.info = ip_vmcb64(vmcb, 0x078);
    ip_view_set(vmcb, map, view, c, 1);
    return IpViewGoes;
}

/** Exit 13h, in W only: carry the write out. The intercept comes before the flush that belongs to
 * it (p. 998), so the caller flushes in any case. That is more than was asked for where bit 63 says
 * that nothing need be flushed.
 * @param value of the general register, 32 bits of it outside 64-bit code.
 * @param limit the first physical address that the processor cannot form.
 * @return 0: #GP(0), nothing is changed. The processor checks that before the intercept (p. 998); if
 *         it did not, such a CR3 would make the VMRUN fail (p. 989). */
static inline int ip_view_cr3(uint8_t *vmcb, const IpMap *map, const IpView *view, IpViewCpu *c, uint64_t value,
                              uint64_t limit)
{
    if (ip_vmcb64(vmcb, 0x548) >> 17 & 1) value &= ~(UINT64_C(1) << 63); /* PCIDE: not stored (p. 622) */
    if (value >= limit) return 0;
    ip_vmcb_put64(vmcb, 0x550, value);
    if (ip_view_watched(vmcb, c)) ++c->seen.same;
    else {
        ++c->seen.out;
        ip_view_set(vmcb, map, view, c, 0);
    }
    return 1;
}

/** Code at CPL 3 says that it runs, with an instruction that exits by itself: in which root? */
static inline void ip_view_mark(const uint8_t *vmcb, IpViewCpu *c)
{
    if (ip_view_watched(vmcb, c)) {
        ++c->seen.own;
        c->seen.missed += !c->in;
    } else {
        ++c->seen.other;
        c->seen.kept += c->in;
    }
}
#endif
