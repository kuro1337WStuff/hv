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
 *   IP:BREAKPOINT:<phase>:PASSES=:HITS=:INTERRUPTED=:FOREIGN=:WAITS=:OWN=:TICKS=:RECORDS=:LOST=:EXITS=:KICKED=
 *
 * WAITS is how often the guest has left the site no register, OWN the guest's own #DB and #BP, TICKS
 * its timer interrupts, EXITS those of the hypervisor while the program ran, KICKED the NMIs between
 * a hit and its instruction (IpDebugCount). A failure is a line IP:BREAKPOINT:FAIL and a stop. By
 * processor:
 * "BREAKPOINT PASSES" (the program itself went wrong), "BREAKPOINT MISSED", "BREAKPOINT TWICE" (its
 * hits against its passes), "BREAKPOINT FOREIGN", "BREAKPOINT WAITS" (another number than the guest
 * has caused, or the site has no register at the end), "BREAKPOINT OWN" (another number of the
 * guest's own than it should have), "BREAKPOINT TRAP" (one that nobody has raised, or its frame or
 * DR6 is wrong), "RESUME FLAG SEEN" (the frame of an interrupt has RF), "DEBUG REGISTER SEEN" (the
 * guest reads another value than it wrote). For all together: "BREAKPOINT REPEATED" or "FOREIGN HITS"
 * (the hypervisor has paused the site or taken it down), "BREAKPOINT NOT HELD" (a processor has it in no
 * register), "BREAKPOINT RECORD" (a record is wrong), "BREAKPOINT RECORDS" (their number is),
 * "BREAKPOINT NOT INTERRUPTED" (the timer never met a hit), "BREAKPOINT NOT KICKED" (with several
 * processors: too few kicks have met the program of INT3, or none of them came between a hit and its
 * instruction), "BREAKPOINT EXITS" (more of them behind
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
    BpKicks = 8,    /**< that each of the others has to have met in the program of INT3 */
    BpRepeats = 250, /**< of INT3 until then, at most. The first orders print a line each, and the
                     *   others are through the program before it is out */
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
    uint8_t int3;    /**< the program with INT3, and the site is at that. Kicks all the time, and the
                      *   phase is repeated until enough have met it (bp_kicked()). Whether one came
                      *   in the delivery of an INT3 is shown by HV:IP:RERUN only */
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

/** The kicks that a processor has met in the program of INT3, which exits for its hits and for
 * nothing else: one hit in a pass, or bp_verdict() finds it. */
static inline uint64_t bp_kicks(uint64_t passes, uint64_t exits) { return exits > passes ? exits - passes : 0; }
/** @param kicks   the fewest that one of the others has met.
 * @param at_site those of all processors between a hit and its instruction (IpDebugCount.kicked).
 *                With one of them and no "BREAKPOINT TWICE" the processor saves RF at exit 61h.
 * @return 1: enough, or the phase needs none. A single processor is never kicked. */
static inline int bp_kicked(const BpPhase *p, uint32_t cpus, uint64_t kicks, uint64_t at_site)
{
    return !p->int3 || cpus == 1 || (kicks >= BpKicks && at_site);
}

/** What one processor has seen in one phase. */
typedef struct { uint64_t passes, hits, interrupted, foreign, own, waits; } BpSeen;
/** @param repeats how often the phase has run.
 * @return NULL or the name of a stop. */
static inline const char *bp_verdict(const BpPhase *p, unsigned repeats, const BpSeen *s)
{
    const uint64_t passes = (uint64_t)BpPasses * repeats;
    const uint64_t ran = s->hits - s->interrupted, hits = p->want == BpHits ? passes : 0;
    uint64_t own = p->int3 ? passes : 0;
    for (unsigned n = 0; n < 4; ++n) own += p->own >> n & 1 ? passes : 0;
    if (s->passes != passes * bp_rounds(p)) return "BREAKPOINT PASSES";
    if (s->interrupted > s->hits || ran < hits) return "BREAKPOINT MISSED";
    if (ran > hits) return "BREAKPOINT TWICE";
    if (s->foreign != (p->want == BpForeign ? passes : 0u)) return "BREAKPOINT FOREIGN";
    if (s->waits != (p->own == 15 ? repeats : 0u)) return "BREAKPOINT WAITS";
    return s->own != own ? "BREAKPOINT OWN" : 0;
}
#endif
