/** @file The one stop of a board that several processors run.
 *
 * The first processor that reaches a terminal records it; every later one
 * loses and its reason is not recorded. The flag is raised after the record is
 * written, so a processor that reads the flag set may read the record. A
 * waiter of the board lock reads the flag at every poll (stock_board_lock.h),
 * and a processor that claims the stop while it holds the lock is the last one
 * to hold it.
 *
 * All zero is the cold value: the board runs. */
#ifndef HV_STOCK_BOARD_STOP_H
#define HV_STOCK_BOARD_STOP_H
#include <stdint.h>
#include <intrin.h>

typedef struct {
    volatile long claimed; /* set by the one processor whose stop this is */
    volatile long raised;  /* the board is stopped; set after the two below */
    const char *reason;    /* static string: the text of the stop line */
    uint32_t vcpu;         /* vCPU whose processor took it: its run record holds the last exit */
} StockBoardStop;

/** Record the board's stop, once.
 * @param reason static string, not NULL.
 * @param vcpu   vCPU of the calling processor.
 * @return 1 when this call recorded it; 0 when another stop was claimed
 *         before, and nothing is changed. */
static inline int stock_board_stop_claim(StockBoardStop *s, const char *reason, uint32_t vcpu)
{
    if (_InterlockedCompareExchange(&s->claimed, 1, 0)) return 0;
    s->reason = reason;
    s->vcpu = vcpu;
    (void)_InterlockedExchange(&s->raised, 1);
    return 1;
}

/** Whether the board is stopped; `reason` and `vcpu` may be read when it is.
 * Does not block. */
static inline int stock_board_stop_raised(const StockBoardStop *s)
{
    const long raised = s->raised;
    _ReadWriteBarrier();
    return raised != 0;
}
#endif
