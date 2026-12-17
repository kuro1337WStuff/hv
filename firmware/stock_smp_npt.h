/** @file Cross-processor invalidation of the shared nested page table
 * (capability-map row "Permission or mapping change, then invalidation").
 *
 * AMD APM vol. 2 §15.16.1 (TLB_CONTROL, VMCB 05Ch: 01h flushes the whole
 * TLB of the processor that executes VMRUN), §15.25.7 (EXITINFO1 of a
 * nested page fault), §15.25.5 (nested entries: U/S must be 1 for every
 * guest access), §15.21.9 (an intercepted NMI forces #VMEXIT 61h).
 *
 * Model. One dispatcher thread makes every NPT change. Each other
 * processor ("executor") runs one vCPU with VMRUN on the same nCR3. There
 * is no INVLPGB on the bench and INVLPGA cannot flush by guest-physical
 * address, so a change is published as a new epoch and every executor
 * flushes its whole TLB with TLB_CONTROL=1 on its next VMRUN:
 *
 *   dispatcher                       executor (before EVERY VMRUN)
 *   1 write the NPT entries          a e = stock_smp_shoot_load()
 *   2 e = stock_smp_shoot_begin()    b flush = stock_smp_shoot_publish(e)
 *   3 kick each RUNNING executor     c VMCB.TLB_CONTROL = flush ? 1 : 0
 *     (physical NMI -> exit 61h)     d VMRUN
 *   4 wait until, for each of them,  on exit 61h: absorb the NMI, goto a
 *     stock_smp_shoot_settled() or
 *     it has posted an exit
 *   5 only then resume the vCPU whose exit caused the change
 *
 * After step 4 no executor is, or can get, in guest mode with a translation
 * cached before step 1. An executor that already posted an exit is resumed
 * by the dispatcher only, so it runs a-d after step 2. The pure functions
 * below are the whole protocol; lab/tests/stock_smp_npt_test.c explores
 * every interleaving of the two sides and shows that removing the wait, the
 * kick or the flush breaks the property.
 */
#ifndef HV_STOCK_SMP_NPT_H
#define HV_STOCK_SMP_NPT_H
#include <stdint.h>

#define STOCK_SMP_SHOOT_CPUS 8u

/** Shared words. `epoch` is written by the dispatcher only; `seen[n]` by
 * executor n only. Plain aligned 64-bit loads and stores are atomic on
 * AMD64; correctness does not depend on store ordering between the two
 * sides because step 3 forces a fresh a-d pass on every running executor. */
typedef struct {
    volatile uint64_t epoch;
    volatile uint64_t seen[STOCK_SMP_SHOOT_CPUS];
} StockSmpShoot;

/** Dispatcher step 2: publish that the tables changed. @return new epoch. */
static inline uint64_t stock_smp_shoot_begin(StockSmpShoot *s)
{
    uint64_t e = s->epoch + 1;
    s->epoch = e;
    return e;
}

/** Executor step a. */
static inline uint64_t stock_smp_shoot_load(const StockSmpShoot *s) { return s->epoch; }

/** Executor step b: record the epoch this entry honours.
 * @param mine  executor-private: epoch of its last flush.
 * @return 1 when this VMRUN must use TLB_CONTROL = 1. */
static inline int stock_smp_shoot_publish(StockSmpShoot *s, unsigned cpu, uint64_t loaded, uint64_t *mine)
{
    int flush = loaded != *mine;
    *mine = loaded;
    s->seen[cpu] = loaded;
    return flush;
}

/** Dispatcher step 4 predicate for one running executor. */
static inline int stock_smp_shoot_settled(const StockSmpShoot *s, unsigned cpu, uint64_t epoch)
{
    return s->seen[cpu] == epoch;
}

/** Decide after one dispatched exit whether the tables may have changed.
 * The shared handlers flag every change that needs a flush with
 * TLB_CONTROL != 0 in the dispatched VMCB; a nested page fault (400h) they
 * resolved may also have added or widened a mapping without a flag. A
 * fault inside [hole_start, hole_end) is device MMIO that is never mapped
 * (stock_pei_ports.h: "no path maps the faulting GPA") and changes nothing.
 * @param exitcode   VMCB 070h of the dispatched exit.
 * @param tlb_control VMCB 05Ch after dispatch.
 * @param gpa        EXITINFO2 of the dispatched exit (guest-physical).
 */
static inline int stock_smp_npt_may_have_changed(uint64_t exitcode, uint8_t tlb_control, uint64_t gpa,
                                                 uint64_t hole_start, uint64_t hole_end)
{
    if (tlb_control) return 1;
    return exitcode == 0x400 && !(gpa >= hole_start && gpa < hole_end);
}

/** Does the live four-level nested table permit the access that faulted?
 * Used to recognise a fault taken on a translation that another vCPU's
 * exit has already repaired (stale TLB entry): such a fault is retried
 * with a flush instead of being dispatched as a new violation.
 * @param read   returns entry `index` (0..511) of the table page at
 *               host-physical `table_pa`; ctx is opaque. Tables are read,
 *               never written.
 * @param ncr3   VMCB 0B0h (host-physical PML4 base, low 12 bits ignored).
 * @param gpa    EXITINFO2: faulting guest-physical address.
 * @param info1  EXITINFO1: bit 1 write, bit 3 reserved-bit, bit 4 fetch.
 * @return 1 only when every level is present with U/S = 1, R/W = 1 for a
 *         write, no NX on the path for a fetch, and the fault was not a
 *         reserved-bit fault. 1 GiB and 2 MiB leaves end the walk.
 */
static inline int stock_smp_npt_permits(uint64_t (*read)(void *ctx, uint64_t table_pa, unsigned index),
                                        void *ctx, uint64_t ncr3, uint64_t gpa, uint64_t info1)
{
    const uint64_t frame = UINT64_C(0x000ffffffffff000);
    uint64_t table = ncr3 & frame;
    if ((info1 & 8u) || (gpa >> 48)) return 0;
    for (unsigned shift = 39;; shift -= 9) {
        uint64_t e = read(ctx, table, (unsigned)(gpa >> shift) & 511u);
        if (!(e & 1u) || !(e & 4u)) return 0;
        if ((info1 & 2u) && !(e & 2u)) return 0;
        if ((info1 & 0x10u) && (e >> 63)) return 0;
        if (shift == 12) return 1;
        if (e & 0x80u) return shift != 39; /* PS: 1 GiB or 2 MiB leaf; MBZ in a PML4E */
        table = e & frame;
    }
}
#endif
