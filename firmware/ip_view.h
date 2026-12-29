/** @file Two nested roots for one guest: W for the process that is watched, O for all others.
 * They lead to the same memory everywhere and differ in rights only.
 *
 * One page differs, the frame of the watched process's top page table, or two if the system gives a
 * process a second one for CPL 3: then both have to be named. In O it is read-only.
 * "Table walks for guest page tables are by default treated as user writes at the nested page
 * table level" (p. 1036), also where every accessed and dirty bit is set already: a plain read
 * of an entry is a write too as long as RogptEn and PagingWriteEn are 0 (VMCB 090h bits 6 and 9,
 * p. 1036; table on p. 1037), and nobody here sets them. So the first walk behind a switch to this
 * process is an exit 400h with EXITINFO1 bit 33 (p. 1038), and the processor goes on in W.
 *
 * The way back is a write of CR3. It is intercepted in W only (VMCB 000h bit 19, p. 1241), so no
 * other process pays for it. A task switch writes CR3 without this exit (p. 998): the processor
 * stays in W until the next MOV CR3.
 *
 * Without a watch there is one root, nothing is intercepted, and no exit is added.
 *
 * What it does not see:
 * - Global pages. Only a TLB miss walks (p. 1035): what the processor still has goes on in O, and MOV
 *   CR3 leaves global translations (p. 622). Those of a kernel do no harm. But if a page of CPL 3 is
 *   global in two processes, the watched one runs in O with the translation that the other has left:
 *   in trial 469 most of the time (observed on VMware nested SVM). Only CPL 0 can make such a page, for
 *   the bit is in the page table.
 *   IpViewSeen.stray counts exits at which that shows. One is proof, none proves nothing, as code at
 *   CPL 3 hardly ever exits by itself. A site that is not for W only hits in O as well, and compares
 *   the process: that is the second line. Its hits there are no proof and are counted apart, in `early`:
 *   the instruction breakpoint and the page fault of the fetch are in one priority group, and the order
 *   within a group is the processor's own affair (pp. 728-729). So a site at the first instruction behind
 *   the way to CPL 3 may hit before the first walk. That this holds for a nested page fault as well is
 *   an inference: no page names one beside a breakpoint.
 * - The end of the process. If its frame becomes ordinary memory, whoever writes to it is in W until
 *   its next write of CR3, and is counted; at IpViewOutsideMost the watch is lifted. If it becomes the
 *   top table of another process, that one is watched from then on: nobody here can tell the two apart.
 * - Two processes with their top tables in one frame. In long mode the table begins at a frame (p. 604),
 *   but in legacy PAE mode it has 32 bytes and CR3 has bits 31:5 of its address (p. 596). A process is
 *   its frame here, so both are watched. The walk reads that table there too (p. 1041).
 *
 * Both roots have the same ASID, and that is all that tells translations of a guest apart (p. 1013).
 * The manual names no flush that comes by itself with another N_CR3: it makes the VMM "responsible for
 * explicitly invalidating any guest translations that may be affected by its actions" (p. 1013). From W
 * to O rights are taken away under one ASID, and for that it asks for TLB command 011b or 001b
 * (p. 1014). So the caller flushes all translations of the guest, the global ones too, at each change
 * of the root: 03h in Table 15-9, or 01h where CPUID does not offer FlushByAsid (p. 1014).
 *
 * W has the tables on the way to the watched frames for itself, four for one, and shares every other
 * one with O. A change below a shared table is one of both roots. Of its own ones ip_view_sync() makes
 * copies again. Every change of the map ends in ip_map_give(), which calls it before the gate opens
 * and the lock is free, or in a stop:
 * - a split, for a hidden page or for memory types: every processor is outside the guest
 *   (ip_map_hold()), so no table changes under one that walks it;
 * - rights that are taken away, as when the APIC's page is closed: the same, and all flush;
 * - the APIC's page is opened (ip_map_open_write()): the others may be in the guest, for it is one
 *   quadword that gives more rights, in W's table too. Until then a store there from W is an exit
 *   400h, and ip_exit_store() carries it out as it does one from O.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Pure: the caller gives the map, the VMCB and the records. Host test: lab/tests/ip_view_test.c. */
#ifndef HV_IP_VIEW_H
#define HV_IP_VIEW_H
#include "ip_debug.h" /* IP_CR3_BASE */
#include "ip_exit.h"  /* ip_vmcb64 */
#include "ip_map.h"
#include "ip_walk.h"  /* ip_walk_plain() */

enum {
    IpViewTables = 4, /**< from the root to the page table */
    IpViewTops = 2,   /**< top tables of one process, at most */
    IpViewOwn = 1 + (IpViewTables - 1) * IpViewTops,
    /** Pages of the map's pool for all watches of a run, a part of its reserve that is theirs alone: a
     * split is for ever, and a write of an MTRR that finds no page is a stop. One watch takes up to two
     * for each table, and the first one W's own. */
    IpViewPages = IpMapViewPages,
    /** Changes to W on one processor by others who write to the frame, each two exits that they alone
     * pay for, after which the watch is lifted. A starting value, not measured. */
    IpViewOutsideMost = 0x10000
};
#define IP_VIEW_CR3 (UINT32_C(1) << 19) /**< VMCB 000h: intercept writes of CR3 (p. 1241) */

/** Why there is no watch any more. IpViewOn also if there was none. */
typedef enum { IpViewOn, IpViewOverOrder, IpViewOverOutside, IpViewOverSession } IpViewOver;

/** The watch, one for all processors. Zeroed: none. Changed with the map lock held and every
 * processor outside the guest. */
typedef struct {
    uint32_t number;          /**< another one after each change */
    uint32_t id;              /**< of the last watch: `number` when it began. 0: there was none */
    uint32_t pages;           /**< that all watches have taken from the pool, of IpViewPages */
    uint32_t over;            /**< IpViewOver of the last watch */
    uint64_t top[IpViewTops]; /**< the frames of the watched top tables. [0] is 0 for no watch, [1] for
                               *   a process that has only one */
    UINT64 table[IpViewOwn];  /**< W's own, by ip_view_own(). [0] is its N_CR3. A place that is taken once
                               *   is kept for the next watch */
} IpView;

/** What one processor has counted since the last watch began; it stays behind its end. Quadwords only:
 * IpCallSeen. The first IpViewTold go to the PC as they are: IpSerialWatching in ip_order.h. */
typedef struct {
    uint64_t in;       /**< changes to W while CR3 names a watched table */
    uint64_t user;     /**< of these, at CPL 3 */
    uint64_t delivery; /**< of these, in the delivery of an event */
    uint64_t outside;  /**< changes to W by somebody else, who has written to the frame */
    uint64_t out;      /**< changes to O, each at a write of CR3 */
    uint64_t same;     /**< writes of CR3 in W that name a watched table again */
    uint64_t stray;    /**< exits of the watched process at CPL 3, in O: ip_view_exit() */
    uint64_t early;    /**< hits of a hidden breakpoint there, which may have come before the first walk */
    uint64_t info;     /**< EXITINFO1 of the last change to W, which is no count, */
    uint64_t event;    /**< its EXITINTINFO */
    uint64_t rip;      /**< and its RIP */
    uint64_t own;      /**< ip_view_mark(): code at CPL 3 in the watched process */
    uint64_t missed;   /**< of these, in O. One is enough to refute what this file rests on */
    uint64_t other;    /**< and in any other process */
    uint64_t kept;     /**< of these, in W */
} IpViewSeen;
enum { IpViewTold = 8 };
_Static_assert(offsetof(IpViewSeen, info) == 8 * IpViewTold, "the PC gets the counts of the changes and none of the last one");

/** What each processor has loaded. It judges an exit by this and not by the watch, which may have
 * changed since its last entry. */
typedef struct {
    uint32_t number;
    uint32_t id;              /**< of the watch that `seen` belongs to */
    uint8_t in;               /**< in W */
    uint64_t top[IpViewTops];
    uint64_t root;            /**< N_CR3 of the last entry, 0 before the first: ip_view_gate() */
    IpViewSeen seen;
} IpViewCpu;

/* ---- the two roots ---- */
/** The place in `table` of W's table on the way to top[n], `level` steps below the root. It is that of
 * top[0] as long as both have the same way: the one at this level covers bits 47 - 9 * level and down. */
static inline unsigned ip_view_own(const uint64_t top[IpViewTops], unsigned n, unsigned level)
{
    if (!level) return 0;
    if (n && !((top[0] ^ top[1]) >> (48 - 9 * level))) n = 0;
    return (IpViewTables - 1) * n + level;
}

/** Make W's own tables follow O's. Each entry is stored once, with its last value, and only if it is
 * another one, so it is safe wherever the change of O was. */
static inline void ip_view_sync(const IpMap *map, const IpView *view)
{
    const uint64_t *top = view->top;
    for (unsigned n = 0; n < IpViewTops && top[n]; ++n) {
        UINT64 from = map->root;
        for (unsigned level = 0; level < IpViewTables; ++level) {
            const unsigned shift = 39 - 9 * level, own = ip_view_own(top, n, level);
            const UINT64 *o = stock_npt_pool_at(&map->pool, from);
            volatile UINT64 *w = stock_npt_pool_at(&map->pool, view->table[own]);
            for (unsigned i = 0; i < 512; ++i) {
                UINT64 entry = o[i];
                for (unsigned m = 0; m < IpViewTops && top[m]; ++m)
                    if (i == (top[m] >> shift & 511) && ip_view_own(top, m, level) == own)
                        entry = shift > 12 ? view->table[ip_view_own(top, m, level + 1)] | IP_MAP_TABLE : entry | 0x42; /* R/W, D */
                if (w[i] != entry) w[i] = entry;
            }
            from = o[top[n] >> shift & 511] & STOCK_NPT_FRAME;
        }
    }
}

/** Begin a watch. W is there behind the next ip_view_sync().
 * @param types what this processor says about memory types.
 * @param top   CR3 of the process without bits 11:0, and that of its second table or 0.
 * @param flush set: every processor has to flush before its next VMRUN.
 * @return NULL; "VIEW TWICE": there is a watch; "VIEW ADDRESS"; "VIEW PAGE": the guest does not have the
 *         frame at its own address with all rights, or it is no WB memory (ip_walk_plain()), so it is one
 *         of the hypervisor or of a device; "VIEW PAGES OUT": all of IpViewPages or of the pool is in
 *         use. A refusal has changed nothing. */
static inline const char *ip_view_begin(IpMap *map, const IpMapCpu *types, IpView *view, const uint64_t top[IpViewTops],
                                        BOOLEAN *flush)
{
    const unsigned tops = top[1] ? 2 : 1, own = 1 + (IpViewTables - 1) * tops;
    const UINT32 used = map->pool.used;
    UINT32 pages = 0; /* at most: two frames can share a split */
    if (view->top[0]) return "VIEW TWICE";
    if (top[0] == top[1]) return "VIEW ADDRESS";
    for (unsigned n = 0; n < tops; ++n) {
        if (!top[n] || (top[n] & 0xfff) || top[n] >= map->reach) return "VIEW ADDRESS";
        const StockNptLookup now = stock_npt_lookup(&map->pool, map->root, top[n], 52);
        if (!now.rights.present || !now.rights.write || !now.rights.exec || now.frame != top[n] ||
            !ip_walk_plain(map, types, top[n])) return "VIEW PAGE";
        pages += (now.shift - 12u) / 9;
    }
    for (unsigned i = 0; i < own; ++i) pages += !view->table[i];
    if (pages > ip_map_room(map) || pages > IpViewPages - view->pages) return "VIEW PAGES OUT";
    for (unsigned n = 0; n < tops; ++n) {
#if HV_IP_VIEW == 2 /* view-open: the frame stays writable in O */
        const char *why = ip_map_rights(map, top[n], IpMapR | IpMapW | IpMapX, flush);
#else
        const char *why = ip_map_rights(map, top[n], IpMapR | IpMapX, flush);
#endif
        if (why) return why;
    }
    for (unsigned i = 0; i < own; ++i) if (!view->table[i]) (void)stock_npt_pool_take(&map->pool, &view->table[i]);
    view->pages += map->pool.used - used;
    view->top[0] = top[0];
    view->top[1] = top[1];
    view->id = ++view->number;
    view->over = IpViewOn;
    *flush = TRUE;
    return 0;
}

/** End it. The frames are writable in O again, and a processor that still had the old translation
 * would exit at a page that nobody knows: hence the flush.
 * @return NULL; "VIEW NONE". */
static inline const char *ip_view_end(IpMap *map, IpView *view, IpViewOver over, BOOLEAN *flush)
{
    if (!view->top[0]) return "VIEW NONE";
    for (unsigned n = 0; n < IpViewTops && view->top[n]; ++n) {
        const char *why = ip_map_rights(map, view->top[n], IpMapR | IpMapW | IpMapX, flush);
        if (why) return why;
    }
    view->top[0] = view->top[1] = 0;
    ++view->number;
    view->over = over;
    *flush = TRUE;
    return 0;
}
static inline const char *ip_view_over_name(uint32_t over)
{
    return over == IpViewOverOrder ? "ORDER" : over == IpViewOverOutside ? "OUTSIDE" : over == IpViewOverSession ? "SESSION" : "ON";
}

/* ---- one processor ---- */
/** Load a root. The caller flushes. The next VMRUN reads both fields from the VMCB because nobody here
 * sets a bit of VMCB Clean (0C0h, p. 1011); whoever does has to clear I and NP here (p. 1012). */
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
    if (c->id != view->id) for (unsigned i = 0; i < sizeof c->seen / 8; ++i) seen[i] = 0;
    c->number = view->number;
    c->id = view->id;
    c->top[0] = view->top[0];
    c->top[1] = view->top[1];
    ip_view_set(vmcb, map, view, c, 0);
    return 1;
}
/** The last check before VMRUN, and what it enters with.
 * @return NULL; "VIEW STALE": another root than at the last entry, and TLB_CONTROL (05Ch, p. 1244)
 *         leaves translations of that one. 07h does too: it spares the global ones (Table 15-9, p. 1014). */
static inline const char *ip_view_gate(const uint8_t *vmcb, IpViewCpu *c)
{
    const uint64_t root = ip_vmcb64(vmcb, 0x0b0);
    if (c->root && c->root != root && vmcb[0x05c] != 1 && vmcb[0x05c] != 3) return "VIEW STALE";
    c->root = root;
    return 0;
}

/** Is it the frame of a watched table, as this processor knows them? */
static inline int ip_view_top(const IpViewCpu *c, uint64_t frame)
{
    return frame && (frame == c->top[0] || frame == c->top[1]);
}
static inline int ip_view_watched(const uint8_t *vmcb, const IpViewCpu *c)
{
    return ip_view_top(c, ip_vmcb64(vmcb, 0x550) & IP_CR3_BASE);
}

/** After every #VMEXIT, before the exit is dealt with: does the watched process run in O? Its first
 * walk is no sign of that. Nor is an exit for an interrupt, an NMI (60h to 64h) or an INIT (5Eh): it can
 * come behind the IRETQ to CPL 3 and before the first instruction there. A breakpoint (41h) may, so it has
 * a count of its own. */
static inline void ip_view_exit(const uint8_t *vmcb, IpViewCpu *c)
{
    const uint64_t code = ip_vmcb64(vmcb, 0x070);
    if (c->in || vmcb[0x4cb] != 3 || !ip_view_watched(vmcb, c) || code == 0x5e || (code >= 0x60 && code <= 0x64)) return;
    if (code == 0x41) ++c->seen.early;
    else if (code != 0x400 || !ip_view_top(c, ip_vmcb64(vmcb, 0x080) & ~UINT64_C(0xfff))) ++c->seen.stray;
}

typedef enum {
    IpViewNo,   /**< at another page */
    IpViewGoes, /**< W is loaded: the caller flushes, and the access is made again */
    IpViewStale /**< in W, where the page is writable: the translation is one of O */
} IpViewFault;
/** Exit 400h. Whoever writes to the frame from outside is in W too, until its next write of CR3. */
static inline IpViewFault ip_view_fault(uint8_t *vmcb, const IpMap *map, const IpView *view, IpViewCpu *c)
{
    if (!ip_view_top(c, ip_vmcb64(vmcb, 0x080) & ~UINT64_C(0xfff))) return IpViewNo;
    if (c->in) return IpViewStale;
    if (ip_view_watched(vmcb, c)) {
        ++c->seen.in;
        c->seen.user += vmcb[0x4cb] == 3;
        c->seen.delivery += ip_vmcb32(vmcb, 0x088) >> 31; /* EXITINTINFO.V (p. 994) */
    } else ++c->seen.outside;
    c->seen.info = ip_vmcb64(vmcb, 0x078);
    c->seen.event = ip_vmcb64(vmcb, 0x088);
    c->seen.rip = ip_vmcb64(vmcb, 0x578);
    ip_view_set(vmcb, map, view, c, 1);
    return IpViewGoes;
}
/** Behind IpViewGoes: has this processor had so many writes from outside that the watch has to end? */
static inline int ip_view_many(const IpViewCpu *c) { return c->seen.outside >= IpViewOutsideMost; }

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
#if HV_IP_VIEW != 4 /* view-kept: the next process runs in W */
        ip_view_set(vmcb, map, view, c, 0);
#endif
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

/* ---- sites for W only ---- */
/** Arm a site that has a register only while a processor is in W: the same address in another process
 * costs nothing.
 * @return NULL; "SITE NOT WATCHED": this process is not the watched one; a name of ip_debug_arm(). */
static inline const char *ip_view_arm(const IpView *view, IpDebugList *list, uint64_t process, unsigned cpl,
                                      uint64_t address, unsigned *which)
{
    if (!process || (process != view->top[0] && process != view->top[1])) return "SITE NOT WATCHED";
    const char *why = ip_debug_arm(list, process, cpl, address, which);
    if (!why) list->site[*which].view = 1;
    return why;
}
/** The watch is over, and with it every such site. A paused one cannot be set again either.
 * @return the set of those that were armed. */
static inline unsigned ip_view_disarm(IpDebugList *list)
{
    unsigned gone = 0;
    for (unsigned s = 0; s < IpDebugSites; ++s) {
        IpDebugSite *site = &list->site[s];
        if (!site->view) continue;
        if (ip_debug_disarm(list, s, IpDebugDownView)) gone |= 1u << s;
        else if (site->down == IpDebugDownRepeated) site->down = IpDebugDownView;
    }
    return gone;
}
#endif
