/** @file Rate limit for publishing the guest frame to the outer display
 * (stock board; the copy itself is `stock_scanout` in l1_handoff.c).
 *
 * The copy is L1 work on the exit path. The run loop and the HLT wait call
 * `stock_scanout` after every reference-clock sample (stock_uefi.h), and one
 * copy moves the whole frame, pixel by pixel, to the outer GOP surface. The
 * limit therefore bounds the share of time between two guest entries that
 * the display may take, not only how fresh the picture is.
 *
 * The limit is a display period. It was 333,333 ns before, which allowed up
 * to 3,000 copies a second (10^9 / 333,333). What that cost an exit-dense
 * guest on VMware nested SVM is recorded in journal/trials/261.md. Nothing
 * here touches a device and no hardware behaviour is implied. */
#ifndef HV_STOCK_SCANOUT_H
#define HV_STOCK_SCANOUT_H
#include <stdint.h>

/** Shortest time between two copies, in nanoseconds of the board's reference
 * clock (`stock_elapsed_ns`): one period of a 60 Hz display, rounded up. */
#define STOCK_SCANOUT_PERIOD_NS UINT64_C(16666667)

/** Is a copy of the guest frame due at `now_ns`?
 * @param last_ns reference time of the previous copy; 0 means none was made.
 * @param now_ns  reference time of the current sample, same clock.
 * @return nonzero when no copy was made yet, when a whole period has passed,
 *         or when the clock reads earlier than the previous copy (a clock
 *         that restarted must not freeze the picture); zero otherwise.
 * Pure: no state and no device access. The caller that copies stores
 * `now_ns` as the next `last_ns`. While the clock still reads 0 that stored
 * value means "none yet", so every call copies until the first sample
 * above 0. */
static inline int stock_scanout_due(uint64_t last_ns, uint64_t now_ns)
{
    return !last_ns || now_ns < last_ns || now_ns - last_ns >= STOCK_SCANOUT_PERIOD_NS;
}
#endif
