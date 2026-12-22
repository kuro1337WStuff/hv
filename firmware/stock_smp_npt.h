/** @file The epoch of the shared nested page table: how a processor learns
 * that another one changed the tables (capability-map row "Permission or
 * mapping change, then invalidation").
 *
 * AMD APM vol. 2 (24593 Rev. 3.46) §15.16.1 p. 1014: the flush TLB_CONTROL
 * (VMCB 05Ch) asks for is done by VMRUN, which reads the field without
 * changing it; §15.16.2 p. 1014: INVLPGA cannot invalidate a nested
 * translation by guest-physical address.
 *
 * Model. Every processor runs one vCPU on the same nCR3 and any of them may
 * change the tables, while it holds the board lock and no other vCPU is in
 * guest mode (stock_npt_world.h). A change moves the board's epoch. Each vCPU
 * remembers the epoch it last entered the guest with; an entry that finds a
 * different one asks for a flush of its guest translations. Nobody waits for
 * an acknowledgement: the wait is for "not in guest mode", before the change.
 *
 * The epoch and the records are read and written only inside the board lock,
 * which orders them; no fence and no locked instruction is needed.
 */
#ifndef HV_STOCK_SMP_NPT_H
#define HV_STOCK_SMP_NPT_H
#include <stdint.h>

/** A vCPU's record before its first entry: a value the epoch never takes, as
 * it starts at 0 and moves by one per change. */
#define STOCK_SMP_SHOOT_NEVER UINT64_MAX

/** The board's epoch. All zero is the cold value. */
typedef struct {
    volatile uint64_t epoch;
} StockSmpShoot;

/** The editor: publish that the tables changed. @return the new epoch. */
static inline uint64_t stock_smp_shoot_begin(StockSmpShoot *s)
{
    uint64_t e = s->epoch + 1;
    s->epoch = e;
    return e;
}

/** An entry: the epoch of the tables now. */
static inline uint64_t stock_smp_shoot_load(const StockSmpShoot *s) { return s->epoch; }

/** An entry: record the epoch it honours.
 * @param flush_seen  the vCPU's own record of the epoch of its last request.
 * @return 1 when this VMRUN must flush. */
static inline int stock_smp_shoot_publish(uint64_t loaded, uint64_t *flush_seen)
{
    int flush = loaded != *flush_seen;
    *flush_seen = loaded;
    return flush;
}

/** Whether the handlers of a nested page fault changed a table. Each of them
 * requests a flush in the editor's VMCB with every entry it writes, grants
 * included, and that request is the sign: a new handler that writes an entry
 * without requesting one would leave the other vCPUs on the old translation.
 * For a nested page fault only. Other exits set TLB_CONTROL for a change of
 * their own vCPU's paging mode (an EFER or CR4 write), which is no table
 * change.
 * @param tlb_control  VMCB 05Ch after the handlers; the loop cleared it after
 *                     the exit. */
static inline int stock_smp_npt_may_have_changed(uint8_t tlb_control)
{
    return tlb_control != 0;
}
#endif
