/** @file Deliberate guest-clock fault of the clock-fault image (stock board,
 * `build.cmd l1-stock-uefi ... clock-fault`, HV_FAULT_CLOCK in hv_config.h).
 *
 * A test fixture, not a feature. A guest benchmark that checks its clock
 * must be shown to notice a clock that runs backward. This rule decides when
 * the board hands the guest one RDTSC value below the one before it, and
 * which value. The call site is `stock_handle_rdtsc` in stock_uefi.h; no
 * other image contains the rule, its state or its serial line.
 *
 * The fault goes to a guest that reads the TSC in a tight loop and nowhere
 * else: it needs STOCK_CLOCK_FAULT_STREAK RDTSC exits in a row from the
 * same guest RIP with no other exit of any kind between them. It repeats
 * once for each such streak. RDMSR(10h) does not pass through the rule.
 *
 * Pure: the caller owns the state, nothing here touches a device, and no
 * hardware behaviour is implied. Host test: lab/tests/stock_clock_fault_test.c. */
#ifndef HV_STOCK_CLOCK_FAULT_H
#define HV_STOCK_CLOCK_FAULT_H
#include <stdint.h>

/** Length of a streak, in RDTSC exits: consecutive exits of the run, all at
 * the same guest RIP, no other exit between them. The exit that completes
 * a streak of this length gets the faulted value. */
#define STOCK_CLOCK_FAULT_STREAK 4096u
/** Size of the backward step, in guest TSC ticks: the faulted value is this
 * far below the value handed out by the exit before it. */
#define STOCK_CLOCK_FAULT_BACK   1000u

/** State of the rule for one processor and one run. All zero at the start
 * of a run; changed only by `stock_clock_fault_tsc`. */
typedef struct {
    uint64_t last_exit;  /**< `exit_seq` of the latest RDTSC exit seen */
    uint64_t last_rip;   /**< guest RIP of that exit */
    uint64_t last_value; /**< value handed to the guest by that exit, guest TSC ticks */
    uint64_t streak;     /**< exits in the current streak; 0 before the first exit and right after a fault */
    uint64_t injected;   /**< faulted values handed out so far in this run */
} StockClockFault;

/** The value to hand to the guest for one RDTSC exit.
 * @param f        state of the rule; zero-initialised before the first call.
 * @param exit_seq number of this exit in the run's count of all exits, of
 *                 every kind. Two RDTSC exits are consecutive when their
 *                 numbers differ by exactly 1.
 * @param rip      guest RIP of the intercepted RDTSC instruction.
 * @param tsc      the true guest TSC for this exit, in guest TSC ticks.
 * @return `tsc`, except on the exit that completes a streak: then the value
 *         returned by the previous call minus STOCK_CLOCK_FAULT_BACK, or 0
 *         when that previous value is smaller than STOCK_CLOCK_FAULT_BACK.
 *         A faulted value is therefore below its predecessor unless the
 *         predecessor was 0.
 * Precondition: called once for each RDTSC exit, in order, with the
 * `exit_seq` of that exit.
 * Side effects: `*f` only. The exit continues the streak when one is open,
 * `exit_seq` follows the previous one directly and `rip` is the same;
 * otherwise it starts a streak of 1. A fault counts in `injected` and
 * closes the streak, so the next exit gets the true value and another
 * STOCK_CLOCK_FAULT_STREAK exits are needed for the next fault. */
static inline uint64_t stock_clock_fault_tsc(StockClockFault *f, uint64_t exit_seq, uint64_t rip, uint64_t tsc)
{
    uint64_t value = tsc;
    f->streak = f->streak > 0 && exit_seq == f->last_exit + 1 && rip == f->last_rip ? f->streak + 1 : 1;
    if (f->streak == STOCK_CLOCK_FAULT_STREAK) {
        value = f->last_value < STOCK_CLOCK_FAULT_BACK ? 0 : f->last_value - STOCK_CLOCK_FAULT_BACK;
        f->injected += 1;
        f->streak = 0;
    }
    f->last_exit = exit_seq;
    f->last_rip = rip;
    f->last_value = value;
    return value;
}
#endif
