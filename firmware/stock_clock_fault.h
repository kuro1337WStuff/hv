/** @file Deliberate guest-clock faults of the clock-fault image (stock board,
 * `build.cmd l1-stock-uefi ... clock-fault`, HV_FAULT_CLOCK = 1 in hv_config.h)
 * and, at the end of the file, of clock-fault-cross (HV_FAULT_CLOCK = 2).
 *
 * A test fixture, not a feature. A guest benchmark that checks its clock
 * must be shown to notice a clock that runs backward. This rule decides when
 * the board hands the guest one RDTSC value below the one before it, and
 * which value. The call site is `stock_handle_rdtsc` in stock_uefi.h; no
 * other image contains the rule, its state or its serial line.
 *
 * The fault goes to a guest that reads the TSC in a tight loop at CPL 3 and
 * nowhere else: it needs STOCK_CLOCK_FAULT_STREAK RDTSC exits in a row, all
 * at CPL 3 and from the same guest RIP, with no other exit of any kind
 * between them. It repeats once for each such streak. RDMSR(10h) does not
 * pass through the rule.
 *
 * The streak is short because a guest loop is interrupted often. What one
 * boot showed: in journal trial 263 the image took 1,253 faults in the
 * 114,688 timed iterations of the benchmark's `rdtsc_lfence` row, about
 * 70 % of the 1,792 streaks that would fit. That is one boot; nothing
 * guarantees it on another.
 *
 * Pure: the caller owns the state, nothing here touches a device, and no
 * hardware behaviour is implied. Host test: lab/tests/stock_clock_fault_test.c. */
#ifndef HV_STOCK_CLOCK_FAULT_H
#define HV_STOCK_CLOCK_FAULT_H
#include <stdint.h>

/** Length of a streak, in RDTSC exits: consecutive exits of the run, all at
 * CPL 3 and at the same guest RIP, no other exit between them. The exit
 * that completes a streak of this length gets the faulted value. */
#define STOCK_CLOCK_FAULT_STREAK 64u
/** Size of the backward step, in guest TSC ticks: the faulted value is this
 * far below the value handed out by the exit before it. */
#define STOCK_CLOCK_FAULT_BACK   1000u

/** State of the rule for one processor and one run. All zero at the start
 * of a run; changed only by `stock_clock_fault_tsc`. */
typedef struct {
    uint64_t last_exit;  /**< `exit_seq` of the latest RDTSC exit seen */
    uint64_t last_rip;   /**< guest RIP of that exit */
    uint64_t last_value; /**< value handed to the guest by that exit, guest TSC ticks */
    uint64_t streak;     /**< exits in the current streak; 0 before the first exit, right after a fault and after an exit that was not at CPL 3 */
    uint64_t injected;   /**< faulted values handed out so far in this run */
} StockClockFault;

/** The value to hand to the guest for one RDTSC exit.
 * @param f        state of the rule; zero-initialised before the first call.
 * @param exit_seq number of this exit in the run's count of all exits, of
 *                 every kind. Two RDTSC exits are consecutive when their
 *                 numbers differ by exactly 1.
 * @param cpl      privilege level the guest ran at when it executed the
 *                 RDTSC, 0 to 3. Only CPL 3 counts: a stall loop of the
 *                 guest's kernel reads the TSC in the same tight way and
 *                 must not be faulted, and the serial lines should name the
 *                 benchmark's loop. A real-mode guest reports 0 and so
 *                 never counts; a virtual-8086 guest reports 3 and counts.
 * @param rip      guest RIP of the intercepted RDTSC instruction.
 * @param tsc      the true guest TSC for this exit, in guest TSC ticks.
 * @return `tsc`, except on the exit that completes a streak: then the value
 *         returned by the previous call minus STOCK_CLOCK_FAULT_BACK, or 0
 *         when that previous value is smaller than STOCK_CLOCK_FAULT_BACK.
 *         A faulted value is therefore below its predecessor unless the
 *         predecessor was 0.
 * Precondition: called once for each RDTSC exit, in order, with the
 * `exit_seq` of that exit.
 * Side effects: `*f` only. An exit that was not at CPL 3 closes the streak,
 * as an exit of another kind does, and gets the true value. An exit at
 * CPL 3 continues the streak when one is open, `exit_seq` follows the
 * previous one directly and `rip` is the same; otherwise it starts a streak
 * of 1. A fault counts in `injected` and closes the streak, so the next
 * exit gets the true value and another STOCK_CLOCK_FAULT_STREAK exits are
 * needed for the next fault. */
static inline uint64_t stock_clock_fault_tsc(StockClockFault *f, uint64_t exit_seq, unsigned cpl, uint64_t rip, uint64_t tsc)
{
    uint64_t value = tsc;
    if (cpl != 3)
        f->streak = 0;
    else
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

/** clock-fault-cross: the vCPU whose programs read a late TSC, and by how many
 * guest TSC ticks. 1 ms, at the board's 25 ticks per 100 ns: far more than one
 * processor needs to hand a value to another, so a program that compares the
 * two sees the lag at almost every handover to this vCPU. */
#define STOCK_CLOCK_LAG_VCPU  1u
#define STOCK_CLOCK_LAG_TICKS 250000u

/** The value to hand out for one RDTSC exit in the clock-fault-cross image.
 * The lag is constant, so the values that one program reads on the late vCPU
 * alone still rise, as the manual has it for one counter (AMD APM vol. 2,
 * 24593 Rev. 3.46, §13.2.4, physical p. 887). Only a comparison between
 * processors, or a thread that moves to the late one, can show the fault.
 * @param vcpu number of the vCPU that executed the RDTSC.
 * @param cpl  its privilege level then. Only CPL 3 lags: the guest's kernel
 *             keeps the board's clock.
 * @param tsc  the true guest TSC for this exit.
 * @return `tsc`, or for CPL 3 on STOCK_CLOCK_LAG_VCPU STOCK_CLOCK_LAG_TICKS
 *         less, not below 0. */
static inline uint64_t stock_clock_lag_tsc(uint32_t vcpu, unsigned cpl, uint64_t tsc)
{
    if (vcpu != STOCK_CLOCK_LAG_VCPU || cpl != 3) return tsc;
    return tsc < STOCK_CLOCK_LAG_TICKS ? 0 : tsc - STOCK_CLOCK_LAG_TICKS;
}
#endif
