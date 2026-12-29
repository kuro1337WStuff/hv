/** @file How long a processor is outside the guest, for the PC that asks with IpSerialProcessors (ip_order.h).
 * When the guest's system has stood still for a moment, this says whether the hypervisor had its processors
 * so long. Each processor keeps two longest stretches, with the code of the exit that each was in:
 *
 *   out    from an exit to the entry behind it. No instruction of the guest runs on this processor meanwhile.
 *   held   the part of it in one piece with GIF = 0: it begins at the exit or behind a window (ip_window()),
 *          and ends at the next window or at the entry. NMI, INIT and an external SMI are held pending so
 *          long (p. 1015). An interrupt is held for all of `out`, as IF is 0 in a window.
 *
 * A processor that waits, for the gate of the nested map for example, has a window in each round. So `held`
 * stays short there, and only `out` shows the wait.
 *
 * Both are since the last question, and the question begins them anew. No stretch is lost by that, and none
 * is told twice. One that has not ended is told by a later answer: processor 0 answers in the middle of one.
 * Its pieces up to a window count for `held` at once. So `held` can be of a stretch whose `out` is in the next
 * answer, and longer than the `out` beside it.
 *
 * What the two do not say:
 *  - many short exits in a row are no long one. The count of the exits shows them;
 *  - the start of a processor is in neither. Nor is its way out for an INIT in `out`: no entry ends it. Of that
 *    way `held` has the pieces up to the last window, and not the one behind it;
 *  - the few instructions between the guest and the readings of the TSC are missing;
 *  - an SMI in a window is in `out`. So is the time for which a hypervisor underneath takes the processor away
 *    behind an exit. What it takes while the guest runs is in neither.
 *
 * Page numbers: physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Pure. Host tests: lab/tests/ip_outside_test.c, and ip_outside_run_test.c for the places in ip_host.h and
 * ip_processors.h that call it. */
#ifndef HV_IP_OUTSIDE_H
#define HV_IP_OUTSIDE_H
#include <intrin.h>
#include <stdint.h>

/** Zeroed: no exit yet. A stretch is its ticks << 16 | the low 16 bits of the exit code, 0 for none: one aligned
 * quadword in write-back memory, whose loads and stores are atomic (p. 659). So the two are always of the same
 * exit, and the longer stretch is the larger number. The codes that need more bits, F000_0000h and -1 to -6
 * (p. 1264), all end in a stop (ip_exit_one()), so none of them is told here. */
typedef struct {
    uint64_t exited;            /**< the TSC at the last exit; 0: the processor has started since */
    volatile int64_t out, held; /**< written by this processor, and taken by processor 0 */
} IpOutside;

/** Keep a stretch if it is the longest. If it is taken between the two accesses, this one counts for the next
 * question: whoever takes writes nothing but 0. */
static inline void ip_outside_note(volatile int64_t *longest, uint64_t ticks, uint64_t code)
{
    const int64_t stretch = (int64_t)(ticks << 16 | (code & 0xffff));
    if (stretch > *longest) *longest = stretch;
}
/** GIF is about to be 1 again. @param ticks since it became 0. @param code of the last exit. */
static inline void ip_outside_held(IpOutside *o, uint64_t ticks, uint64_t code)
{
    if (o->exited) ip_outside_note(&o->held, ticks, code);
}
/** The guest is entered next. */
static inline void ip_outside_end(IpOutside *o, uint64_t tsc, uint64_t code)
{
    if (o->exited) ip_outside_note(&o->out, tsc - o->exited, code);
}

/** Processor 0, for an answer: take the longest one, and begin anew. */
static inline uint64_t ip_outside_take(volatile int64_t *longest) { return (uint64_t)_InterlockedExchange64(longest, 0); }
static inline uint64_t ip_outside_ticks(uint64_t stretch) { return stretch >> 16; }
static inline uint64_t ip_outside_code(uint64_t stretch) { return stretch & 0xffff; }
#endif
