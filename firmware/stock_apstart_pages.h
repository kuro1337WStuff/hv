/** @file The pages that were made executable for a started vCPU before it
 * reached 64-bit mode: the record stock_apstart_page() keeps (stock_apstart.h)
 * and the ownership audit reads (stock_npt_ownership.h).
 *
 * Board state, one record for all vCPUs: read and written by the holder of the
 * board lock only. An entry is never removed, by an INIT or a STARTUP neither,
 * so the number of entries of one vCPU is its page count for the whole boot.
 * It says that a page was granted, not what its leaf is now: a rebuilt window
 * has the cold leaf again.
 *
 * With HV_STOCK_SMP >= 2 only. Include after w01_memory.h, which supplies
 * stock_ram's type and the integer types. */
#ifndef HV_STOCK_APSTART_PAGES_H
#define HV_STOCK_APSTART_PAGES_H

/** One page granted to one vCPU. */
typedef struct {
    UINT32 number; /**< guest-physical address >> 12 */
    UINT32 vcpu;   /**< the vCPU whose fetch it was granted for */
} StockApstartGrant;

/** Room for every vCPU's limit (stock_apstart.h checks that). */
#define STOCK_APSTART_GRANTS 4096u
static StockApstartGrant stock_apstart_grants[STOCK_APSTART_GRANTS];
static unsigned stock_apstart_grant_count;

/** Whether the page of `gpa` was granted to any vCPU. */
static inline BOOLEAN stock_apstart_granted(UINT64 gpa)
{
    for (unsigned i=0;i<stock_apstart_grant_count;++i)
        if (stock_apstart_grants[i].number==(gpa>>12)) return TRUE;
    return FALSE;
}

/** Whether `entry` is a leaf a granted page can have besides the cold one:
 * its own frame, read+execute, or writable and executable once it was written
 * (accessed and dirty ignored). FALSE for a page that is not in the record,
 * whatever its leaf. */
static inline BOOLEAN stock_apstart_leaf(UINT64 entry, UINT64 gpa)
{
    const UINT64 own=stock_ram.backing_pa+gpa, leaf=entry&~0x60ull;
    return (leaf==(own|5ull) || leaf==(own|7ull)) && stock_apstart_granted(gpa);
}
#endif
