/** @file The one stop of a board that several processors run.
 *
 * The first processor that reaches a terminal records it; every later one
 * loses and its reason is not recorded. Installing the reason is the claim, so
 * a loser can read whose stop it is from that instant on and never has its own
 * reason to report, also before the flag is up. The flag is raised after the
 * rest of the record is written, so a processor that reads the flag set may
 * read all of it. A waiter of the board lock reads the flag at every poll
 * (stock_board_lock.h), and a processor that claims the stop while it holds the
 * lock is the last one to hold it.
 *
 * All zero is the cold value: the board runs. */
#ifndef HV_STOCK_BOARD_STOP_H
#define HV_STOCK_BOARD_STOP_H
#include <stdint.h>
#include <intrin.h>

typedef struct {
    const char *volatile reason; /* NULL until a processor claims the stop; then the static
                                  * string of the stop line */
    volatile long raised;        /* the board is stopped; set after the two others */
    uint32_t vcpu;               /* vCPU whose processor took it: its run record holds the last exit */
} StockBoardStop;

/** Record the board's stop, once.
 * @param reason static string, not NULL.
 * @param vcpu   vCPU of the calling processor.
 * @return 1 when this call recorded it; 0 when another stop was claimed
 *         before, and nothing is changed. */
static inline int stock_board_stop_claim(StockBoardStop *s, const char *reason, uint32_t vcpu)
{
    if (_InterlockedCompareExchangePointer((void *volatile *)&s->reason, (void *)reason, 0)) return 0;
    s->vcpu = vcpu;
    (void)_InterlockedExchange(&s->raised, 1);
    return 1;
}

/** Whether the board is stopped; `vcpu` may be read when it is (`reason` from
 * the claim on). Does not block. */
static inline int stock_board_stop_raised(const StockBoardStop *s)
{
    const long raised = s->raised;
    _ReadWriteBarrier();
    return raised != 0;
}
#endif
