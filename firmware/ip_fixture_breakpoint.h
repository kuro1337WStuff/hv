/** @file The guest that shows what ip_debug.h promises: a hidden breakpoint hits as often as its
 * instruction runs, on every processor, and the guest finds nothing of it.
 *
 * All processors run the same small program at the same time, BpPasses times round, in one phase
 * after the other. Its first instruction counts the passes in memory, so the guest's own number
 * stands against the hypervisor's. The sites are armed and read by the orders of ip_orders.h.
 *
 * This header has the call and the parts without a machine: the program, the phases, the verdict.
 * Host test: lab/tests/ip_fixture_breakpoint_test.c.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_FIXTURE_BREAKPOINT_H
#define HV_IP_FIXTURE_BREAKPOINT_H
#include "ip_fixture_delivery.h"

/** Run all phases on all processors, also on a single one. Called as ip_fixture_delivery() is, and
 * leaves the machine as that does. One line for each phase, with the sums of all processors:
 *
 *   IP:BREAKPOINT:<phase>:PASSES=:HITS=:INTERRUPTED=:FOREIGN=:OWN=:TICKS=:RECORDS=:LOST=:EXITS=
 *
 * OWN is the guest's own #DB and #BP, TICKS its timer interrupts, EXITS those of the hypervisor
 * while the program ran. A failure is a line IP:BREAKPOINT:FAIL and a stop. By processor:
 * "BREAKPOINT PASSES" (the program itself went wrong), "BREAKPOINT MISSED", "BREAKPOINT TWICE" (its
 * hits against its passes), "BREAKPOINT FOREIGN", "BREAKPOINT OWN" (another number of the guest's
 * own than it should have), "BREAKPOINT TRAP" (one that nobody has raised, or its frame or DR6 is
 * wrong), "RESUME FLAG SEEN" (the frame of an interrupt has RF), "DEBUG REGISTER SEEN" (the guest
 * reads another value than it wrote). For all together: "BREAKPOINT REPEATED" or "FOREIGN HITS"
 * (the hypervisor has taken the site down), "BREAKPOINT NOT HELD" (a processor has it in no
 * register), "BREAKPOINT RECORD" (a record is wrong), "BREAKPOINT RECORDS" (their number is),
 * "BREAKPOINT NOT INTERRUPTED" (the timer never met a hit), "BREAKPOINT EXITS" (more of them behind
 * the last disarm than before the first arm), "BREAKPOINT REJECTED" (an order), "BREAKPOINT
 * PROCESS" (the hypervisor names another CR3 or number of processors), "BREAKPOINT STUCK",
 * "BREAKPOINT NOT STARTED", "BREAKPOINT MEMORY", a name of ip_debug_arm() or of ip_start_build().
 * @param send one message: the APIC ID and the low half of the ICR. */
void ip_fixture_breakpoint(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low));

/* ---- the program ---- */
enum {
    BpPasses = 2000,
    BpTicks = 200,  /**< timer interrupts in a phase at most: with one always waiting at the next hit
                     *   the program would never get on */
    BpInc = 0, BpNop = 7, BpEnd = 20, BpProgramBytes = 22,
    BpSpare = 0x80, /**< an address that nobody executes, for sites that are there for their kicks */
    BpProgramAt = 0x100 /**< from one program to the next */
};
/** again: inc qword [rbx+passes]; four NOPs; dec qword [rbx+left]; jnz again; int DlEnd. With int3
 * the first NOP is one. RBX is the block of the processor, from dl_go().
 * @param passes,left offsets in it. */
static inline void bp_program(uint8_t *to, uint32_t passes, uint32_t left, int int3)
{
    const uint8_t code[BpProgramBytes] = {
        0x48, 0xff, 0x83, (uint8_t)passes, (uint8_t)(passes >> 8), 0, 0,
        0x90, 0x90, 0x90, 0x90,
        0x48, 0xff, 0x8b, (uint8_t)left, (uint8_t)(left >> 8), 0, 0,
        0x75, (uint8_t)(BpInc - BpEnd),
        0xcd, DlEnd};
    volatile uint8_t *at = to; /* volatile: no memcpy call without a C runtime */
    for (unsigned i = 0; i < BpProgramBytes; ++i) at[i] = code[i];
    if (int3) at[BpNop] = 0xcc;
}

/* ---- the phases ---- */
typedef enum { BpNothing, BpHits, BpForeign } BpWant;
typedef struct {
    const char *name;
    uint8_t armed;   /**< with a site; without one the exits are compared */
    uint8_t cpl;     /**< that of the site */
    uint8_t want;    /**< BpWant: what the hypervisor makes of a pass */
    uint8_t user;    /**< the program runs at CPL 3 */
    uint8_t second;  /**< in another process: the same memory with another CR3 */
    uint8_t timer;   /**< with IF = 1 and an interrupt every now and then */
    uint8_t own;     /**< bit n: the guest has a breakpoint of its own in DRn, at NOP n */
    uint8_t same;    /**< the one in DR0 is at the site instead */
    uint8_t int3;    /**< the program with INT3, and the site is at that. Kicks all the time */
    uint8_t restart; /**< the others are started again, by INIT, while the site is armed */
} BpPhase;
static const BpPhase bp_phase[] = {
    {.name = "BEFORE"},
    {.name = "KERNEL",  .armed = 1, .want = BpHits},
    {.name = "RESTART", .armed = 1, .want = BpHits, .restart = 1},
    {.name = "TIMER",   .armed = 1, .want = BpHits, .timer = 1},
    {.name = "USER",    .armed = 1, .want = BpHits, .cpl = 3, .user = 1, .timer = 1},
    {.name = "LEVEL",   .armed = 1, .want = BpForeign, .cpl = 3},
    {.name = "PROCESS", .armed = 1, .want = BpForeign, .second = 1},
    {.name = "OWN",     .armed = 1, .want = BpHits, .own = 7},
    /* All four: the site waits. Then the guest gives them up, and it hits again. */
    {.name = "FOUR",    .armed = 1, .want = BpHits, .own = 15},
    {.name = "SAME",    .armed = 1, .want = BpHits, .own = 1, .same = 1},
    {.name = "INT3",    .armed = 1, .want = BpHits, .int3 = 1},
    {.name = "AFTER"}};
enum { BpPhases = sizeof bp_phase / sizeof bp_phase[0] };
static inline unsigned bp_rounds(const BpPhase *p) { return p->own == 15 ? 2 : 1; }

/** What one processor has seen in one phase. */
typedef struct { uint64_t passes, hits, interrupted, foreign, own; } BpSeen;
/** @return NULL or the name of a stop. */
static inline const char *bp_verdict(const BpPhase *p, const BpSeen *s)
{
    const uint64_t ran = s->hits - s->interrupted, hits = p->want == BpHits ? BpPasses : 0;
    uint64_t own = p->int3 ? BpPasses : 0;
    for (unsigned n = 0; n < 4; ++n) own += p->own >> n & 1 ? BpPasses : 0;
    if (s->passes != (uint64_t)BpPasses * bp_rounds(p)) return "BREAKPOINT PASSES";
    if (s->interrupted > s->hits || ran < hits) return "BREAKPOINT MISSED";
    if (ran > hits) return "BREAKPOINT TWICE";
    if (s->foreign != (p->want == BpForeign ? BpPasses : 0u)) return "BREAKPOINT FOREIGN";
    return s->own != own ? "BREAKPOINT OWN" : 0;
}
#endif
