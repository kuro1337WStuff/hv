/** @file The guest that shows or refutes what ip_view.h rests on: with the frame of a process's top
 * page table read-only in the root of all others, none of its instructions at CPL 3 runs there. And
 * what it promises: no exit without a watch, a site that costs other processes nothing, a second root
 * that follows the first one, and an end of the watch when others write too often.
 *
 * Every processor goes to and fro between three page tables: its own, that of the watched process
 * and that of another one. The two processes have different programs at the same linear address.
 * Each program begins with VMMCALL at CPL 3, and the hypervisor notes in which root that was. So a
 * miss is found at the very first instruction behind a switch, and not only by a site.
 *
 * All pages of the kernel are global, and CR4.PGE decides whether that counts. With it the kernel
 * goes on without a walk behind MOV CR3, and the first walk is that of the program, or of the
 * delivery of an interrupt: the IDT has a second linear address, which is not global. In DELIVERY the
 * program lies in a page that is global in both processes and begins with INT n. Where the processor
 * still has that page from the other process, nothing but the IDT is left to walk for.
 *
 * What it cannot show: what another processor model keeps in its TLB. It runs on what is there.
 *
 * This header has the call and the parts without a machine: the program, the tables, the phases, the
 * verdict. Host test: lab/tests/ip_fixture_view_test.c.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_FIXTURE_VIEW_H
#define HV_IP_FIXTURE_VIEW_H
#include "ip_fixture_delivery.h"
#include "ip_view.h" /* IpViewSeen */

/** Run all phases on all processors, also on a single one. Called as ip_fixture_delivery() is, and
 * leaves the machine as that does, with CR4.PGE = 0. One line for each phase, the sums of all
 * processors, and behind EXITS what the first one has:
 *
 *   IP:VIEW:<phase>:OWN=:OTHER=:MISSED=:KEPT=:IN=:USER=:DELIVERY=:OUTSIDE=:OUT=:SAME=:STRAY=:EARLY=:TICKS=
 *                  :HITS=:FOREIGN=:EXITS=:TIME=:INFO=:EVENT=:RIP=
 *
 * TICKS are interrupts, HITS and FOREIGN those of the phase's site, TIME is in units of 100 ns; the
 * others are those of IpViewSeen. BEFORE and AFTER have no watch, and an exit for each VMMCALL of the
 * program and for nothing else. USER is the machine's affair and not judged, nor is DELIVERY but in the
 * phase of that name, where one of all processors is enough. PCID is left out, with a line that says so,
 * where CPUID does not offer it (p. 622).
 *
 * Then on processor 0 alone:
 *
 *   IP:VIEW:CHANGE:EXITS=               it is in the second root when a page loses rights in the first,
 *                                       and touches it: an exit each time, and none behind it
 *   IP:VIEW:LIFTED:OUTSIDE=:OUT=:EXITS= it writes to the watched table until the watch is lifted
 *
 * And on all others, left out with a line that says so where there are none:
 *
 *   IP:VIEW:START:IN=:OUT=              each goes into the second root and is started anew there: IN is one
 *                                       for each, and OUT is 0, for the start begins in the first root
 *
 * MISSED refutes the design in every phase but SHARED. There the page of the program is global, in
 * both processes: the translation that one has left serves the other without a walk, and MISSED says
 * whether this processor does that.
 *
 * A failure is a line IP:VIEW:FAIL and a stop: "VIEW MISSED"; "VIEW NOT LEFT" (the other process ran in
 * the root of the watched one); "VIEW PROGRAM" (the program of the wrong process ran); "VIEW PASSES"
 * (the program's count and the hypervisor's differ); "VIEW COUNT" (another number of changes than
 * there were switches, or STRAY is not MISSED, or EARLY is not 0: the site is behind the first
 * instruction, which has walked); "VIEW TICKS" (an interrupt was lost or came twice);
 * "VIEW NO DELIVERY" (the case of DELIVERY never came up); "VIEW SITE" (another number of hits than
 * passes, foreign ones where none may be, or the site has not gone down with the watch); "VIEW EXITS"
 * (one too many without a watch); "VIEW DIFFERS" (the second root has not followed the first one);
 * "VIEW NOT LIFTED"; "VIEW START" (a processor was not in the second root before its start, or still was
 * behind it); "VIEW REJECTED" (an order); "VIEW TRAP"; "VIEW NO TIMER"; "VIEW STUCK"; "VIEW NOT
 * STARTED"; "VIEW MEMORY"; or a name of ip_watch(), ip_view_arm() or ip_start_build().
 * @param send one message: the APIC ID and the low half of the ICR. */
void ip_fixture_view(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low));

/* ---- the program ---- */
enum { VwSwitches = 200, /**< to each process, in a phase, on each processor */
       VwPasses = 3,
       VwSoft = 2,       /**< bytes of the INT n that a program can begin with */
       VwInc = 3,        /**< where the pass is counted in a program without it: the place of a site */
       VwProgramBytes = VwSoft + 32,
       VwBeyond = 16     /**< writes to the watched table when the watch should be lifted already */ };
/** again: [int DlVector;] vmmcall; inc qword [rbx+passes]; mov qword [rbx+mark], who;
 * dec qword [rbx+left]; jnz again; int DlEnd. RBX is the block of the processor, from dl_go().
 * @param soft 1: with that INT n.
 * @param passes,mark,left offsets in the block. */
static inline void vw_program(uint8_t *to, int soft, uint32_t passes, uint32_t mark, uint32_t left, uint8_t who)
{
    const uint8_t code[VwProgramBytes] = {
        0xcd, DlVector,
        0x0f, 0x01, 0xd9,
        0x48, 0xff, 0x83, (uint8_t)passes, (uint8_t)(passes >> 8), 0, 0,
        0x48, 0xc7, 0x83, (uint8_t)mark, (uint8_t)(mark >> 8), 0, 0, who, 0, 0, 0,
        0x48, 0xff, 0x8b, (uint8_t)left, (uint8_t)(left >> 8), 0, 0,
        0x75, (uint8_t)(soft ? -32 : -30),
        0xcd, DlEnd};
    volatile uint8_t *at = to; /* volatile: no memcpy call without a C runtime */
    for (unsigned i = soft ? 0 : VwSoft; i < VwProgramBytes; ++i) *at++ = code[i];
}

/** nop; nop; int DlEnd: where an interrupt that waits is taken at CPL 0. The gates save nothing
 * (ip_fixture_delivery.asm), so it cannot be compiled code. */
static inline void vw_idle(uint8_t *to)
{
    volatile uint8_t *at = to;
    at[0] = at[1] = 0x90;
    at[2] = 0xcd;
    at[3] = DlEnd;
}

/* ---- memory ---- */
typedef enum { VwWatched, VwOther, VwProcesses } VwProcess;
/** Pages of the region with the tables. */
enum {
    VwTop = 0,                       /**< one for each process */
    VwOwn = VwTop + VwProcesses,     /**< three for each process, behind entry VwOwnEntry */
    VwBoth = VwOwn + 3 * VwProcesses,/**< three behind entry VwBothEntry of all top tables */
    VwCode = VwBoth + 3,             /**< the program of each process */
    VwShared = VwCode + VwProcesses, /**< the one that both have */
    VwInt,                           /**< and the one with INT n, which both have too */
    VwIdle,                          /**< vw_idle(), used one to one, where the page is global */
    VwSecond,                        /**< another top table of the watched process, like its first */
    VwSpare,                         /**< loses its rights in CHANGE */
    VwPages
};
/** Entries of a top table that the fixture's map, one to one, leaves empty. */
enum { VwFree = 252, VwBothEntry = 253, VwOwnEntry = 254 };
#define VW_CODE ((uint64_t)VwOwnEntry << 39)       /**< the program of the process, in a 4 KiB page */
#define VW_SHARED (VW_CODE + 0x1000)               /**< the one of both, in a global page */
#define VW_INT (VW_CODE + 0x2000)                  /**< the one of both with INT n, in a global page */
#define VW_LARGE (VW_CODE + 0x323000)              /**< that of the process again, in a 2 MiB page */
#define VW_IDT ((uint64_t)VwBothEntry << 39)       /**< the IDT of processor n at page n, not global */

/** Fill the region but for the programs. Every page is writable; those of the programs are the user's.
 * @param at     the zeroed region, `phys` its address.
 * @param from   the top table that is in use, with its entries for the memory one to one. It gets the
 *               entry of VW_IDT too.
 * @param large  the 2 MiB region of each process.
 * @param idt    the page of the first processor's IDT; the next ones follow `step` bytes apart.
 * @param cpus   at most 512. */
static inline void vw_tables(uint64_t *at, uint64_t phys, uint64_t *from, const uint64_t large[VwProcesses], uint64_t idt,
                             uint64_t step, uint32_t cpus)
{
#define VW_PAGE(n) (at + 512 * (n))
#define VW_PHYS(n) (phys + 0x1000 * (uint64_t)(n))
    from[VwBothEntry] = VW_PHYS(VwBoth) | 3;
    VW_PAGE(VwBoth)[0] = VW_PHYS(VwBoth + 1) | 3;
    VW_PAGE(VwBoth + 1)[0] = VW_PHYS(VwBoth + 2) | 3;
    for (uint32_t i = 0; i < cpus; ++i) VW_PAGE(VwBoth + 2)[i] = (idt + i * step) | 3;
    for (unsigned p = 0; p < VwProcesses; ++p) {
        const unsigned own = VwOwn + 3 * p;
        volatile uint64_t *top = VW_PAGE(VwTop + p); /* volatile: no memcpy call without a C runtime */
        for (unsigned i = 0; i < 512; ++i) top[i] = from[i];
        top[VwOwnEntry] = VW_PHYS(own) | 7;
        VW_PAGE(own)[0] = VW_PHYS(own + 1) | 7;
        VW_PAGE(own + 1)[0] = VW_PHYS(own + 2) | 7;
        VW_PAGE(own + 1)[1] = large[p] | 0x87;             /* PS (p. 613) */
        VW_PAGE(own + 2)[0] = VW_PHYS(VwCode + p) | 7;
        VW_PAGE(own + 2)[1] = VW_PHYS(VwShared) | 0x107;   /* G (p. 623) */
        VW_PAGE(own + 2)[2] = VW_PHYS(VwInt) | 0x107;
    }
    volatile uint64_t *second = VW_PAGE(VwSecond);
    for (unsigned i = 0; i < 512; ++i) second[i] = VW_PAGE(VwTop + VwWatched)[i];
#undef VW_PAGE
#undef VW_PHYS
}

/* ---- the phases ---- */
typedef enum { VwNoSite, VwViewSite, VwOldSite } VwSite;
typedef struct {
    const char *name;
    uint8_t none;   /**< without a watch */
    uint8_t fresh;  /**< accessed and dirty bits are clear at the start; else all are set */
    uint8_t global; /**< CR4.PGE */
    uint8_t large;
    uint8_t same;   /**< each switch twice: the second one names the table that is in use */
    uint8_t two;    /**< and the watched process goes from one of its two top tables to the other */
    uint8_t timer;  /**< an interrupt waits at each switch: taken at CPL 0 or behind IRETQ in turn */
    uint8_t soft;   /**< the program begins with INT n, whose delivery needs a page that is not global */
    uint8_t write;  /**< somebody else writes to the watched table before each switch to it */
    uint8_t pcid;   /**< each table has its own, and every other round asks to keep translations */
    uint8_t shared;
    uint8_t site;   /**< VwSite: a hidden breakpoint in the program of the watched process, at an address
                     *   that both have. VwViewSite: for the second root only */
} VwPhase;
static const VwPhase vw_phase[] = {
    {.name = "BEFORE", .none = 1, .global = 1},
    {.name = "FRESH", .fresh = 1},
    {.name = "SET"},
    {.name = "GLOBAL", .global = 1},
    {.name = "LARGE",  .global = 1, .large = 1},
    {.name = "SAME",   .global = 1, .same = 1},
    {.name = "TWO",    .global = 1, .same = 1, .two = 1},
    {.name = "TIMER",  .global = 1, .timer = 1},
    {.name = "DELIVERY", .global = 1, .soft = 1},
    {.name = "WRITE",  .global = 1, .write = 1},
    {.name = "PCID",   .global = 1, .pcid = 1},
    {.name = "SHARED", .global = 1, .shared = 1},
    {.name = "SITE",   .global = 1, .site = VwViewSite},
    {.name = "OLD",    .global = 1, .site = VwOldSite},
    /* Behind CHANGE, LIFTED and START. */
    {.name = "AFTER",  .none = 1, .global = 1}};
enum { VwPhases = sizeof vw_phase / sizeof vw_phase[0] };

static inline uint64_t vw_start(const VwPhase *p)
{
    return p->large ? VW_LARGE : p->shared ? VW_SHARED : p->soft ? VW_INT : VW_CODE;
}
/** What the program has to leave in `mark`. */
static inline uint8_t vw_mark(const VwPhase *p, unsigned process)
{
    return (uint8_t)(p->shared ? VwProcesses + 1 : p->soft ? VwProcesses + 2 : process + 1);
}
/** The page of the region with the top table for a run of a process.
 * @param n 0, or 1 for the second run of a switch. */
static inline unsigned vw_top(const VwPhase *p, unsigned process, unsigned round, unsigned n)
{
    return p->two && process == VwWatched && ((round + n) & 1) ? VwSecond : VwTop + process;
}
/** CR3 with a PCID in bits 11:0; bit 63 asks to invalidate nothing (p. 622). */
static inline uint64_t vw_cr3(const VwPhase *p, uint64_t top, unsigned pcid, unsigned round)
{
    return p->pcid ? top | pcid | (uint64_t)(round & 1) << 63 : top;
}

/** What one processor has counted in one phase beside IpViewSeen: passes and ticks by the guest itself,
 * exits of its run, hits and foreign ones of its site. */
typedef struct { uint64_t passes, ticks, exits, hits, foreign; } VwCount;
/** On one processor in one phase. @return NULL or the name of a stop. */
static inline const char *vw_verdict(const VwPhase *p, const IpViewSeen *s, const VwCount *c)
{
    const uint64_t runs = (uint64_t)VwSwitches * (1 + p->same), each = runs * VwPasses, own = p->none ? 0 : each;
    const uint64_t outside = p->write ? VwSwitches : 0, same = p->write || p->same ? VwSwitches : 0;
    const uint64_t changes = p->none ? 0 : VwSwitches;
    if (c->passes != 2 * each || s->own != own || s->other != 2 * each - own) return "VIEW PASSES";
    if (s->missed && !p->shared) return "VIEW MISSED";
    if (s->kept) return "VIEW NOT LEFT";
    if (s->outside != outside || s->same != same || s->out != s->in + s->outside || s->stray != s->missed || s->early)
        return "VIEW COUNT";
    if (p->shared ? s->in > changes : s->in + s->outside != changes) return "VIEW COUNT";
    if (c->ticks != (p->timer ? 2 * runs : p->soft ? 2 * each : 0)) return "VIEW TICKS";
    if (c->hits != (p->site ? each : 0) || c->foreign != (p->site == VwOldSite ? each : 0)) return "VIEW SITE";
    return p->none && c->exits != c->passes ? "VIEW EXITS" : 0;
}
/** Processor 0 has written IpViewOutsideMost + VwBeyond times to the watched table from outside, with a
 * write of CR3 behind each. The last write that counts lifts the watch, and leaves no second root.
 * @return NULL or the name of a stop. */
static inline const char *vw_lifted(const IpViewSeen *s, uint64_t exits)
{
    const uint64_t most = IpViewOutsideMost;
    return s->outside != most || s->out != most - 1 || exits != 2 * most - 1 ? "VIEW NOT LIFTED" : 0;
}
/** One processor in START, before its start and behind it: it has gone into the second root once, and no
 * write of CR3 has taken it out. */
static inline int vw_stayed(const IpViewSeen *s)
{
    return s->in == 1 && !s->out && !s->outside && !s->same && !s->stray;
}
#endif
