/** @file Invalidation after a nested-table or ASID change. Pure: touches
 * only the VMCB page and the table slot it is handed; no CPUID, no MSR.
 * AMD64 APM Vol. 2 (24593 r3.46) §15.15 (VMCB clean bits), §15.16 and
 * Table 15-9 (TLB_CONTROL), §15.25.1 (ASID 0 is the host), Appendix B. */
#ifndef HV_STOCK_NPT_INVALIDATE_H
#define HV_STOCK_NPT_INVALIDATE_H
#include "stock_npt_types.h"

/** VMCB control-area offsets used here (APM Vol. 2 Table B-1). */
enum {
    StockVmcbAsid=0x058,       /**< guest ASID, 32 bits */
    StockVmcbTlbControl=0x05c, /**< TLB_CONTROL, 8 bits; read at every VMRUN, never cached */
    StockVmcbNpEnable=0x090,   /**< bit 0 NP_ENABLE */
    StockVmcbNestedCr3=0x0b0,  /**< N_CR3 */
    StockVmcbClean=0x0c0       /**< VMCB clean bits, 32 bits */
};
/** TLB_CONTROL encodings (Table 15-9). 07h (non-global only) is unused. */
enum { StockTlbNone=0, StockTlbAll=1, StockTlbAsid=3 };
/** VMCB clean bits (Figure 15-4): a set bit lets the CPU use its cached
 * copy; a cleared bit is always honoured. */
enum { StockCleanAsid=1u<<2, StockCleanNp=1u<<4 };

/** Invalidation capability of this logical processor. */
typedef struct {
    UINT32 nasid;          /**< CPUID Fn8000_000A_EBX: ASIDs 0..nasid-1 exist; 0 is the host */
    BOOLEAN flush_by_asid; /**< CPUID Fn8000_000A_EDX[6] FlushByAsid: 03h is defined */
} StockTlbCaps;

/** Decode CPUID Fn8000_000A (EBX, EDX) as read on the processor that will
 * execute VMRUN. Never assume: a nested host may hide FlushByAsid. */
static inline StockTlbCaps stock_tlb_caps(UINT32 ebx, UINT32 edx)
{
    StockTlbCaps caps;
    caps.nasid=ebx;
    caps.flush_by_asid=(edx&(1u<<6))!=0;
    return caps;
}

/** TLB_CONTROL value that removes this guest's cached translations when it
 * returns to the same ASID: 03h where FlushByAsid is reported, else 01h
 * (flush everything; the only command every SVM processor has). */
static inline UINT8 stock_tlb_flush_command(const StockTlbCaps *caps)
{
    return (UINT8)(caps && caps->flush_by_asid ? StockTlbAsid : StockTlbAll);
}

/** Ask for a flush at the next VMRUN of this VMCB. The request stays in the
 * VMCB until the caller clears it after that VMRUN (the CPU reads the field
 * and does not change it). A pending 01h is never weakened to 03h: another
 * owner may have asked for the wider flush.
 * @param vmcb host-virtual address of the 4 KiB VMCB page. */
static inline void stock_tlb_request(UINT8 *vmcb, const StockTlbCaps *caps)
{
    volatile UINT8 *control=(volatile UINT8 *)(vmcb+StockVmcbTlbControl);
    if (*control!=StockTlbAll) *control=stock_tlb_flush_command(caps);
}

/** Does replacing nested entry `before` by `after` in the same slot take
 * something away from the guest? True for: P cleared, R/W cleared, U/S
 * cleared, NX set, a different frame or page size, or a different
 * PAT/PCD/PWT memory-type index. These are the edits §15.16 requires a
 * flush for ("decreasing permission levels, clearing present bits, or
 * changing address translations"). Accessed and dirty are ignored. */
static inline BOOLEAN stock_npt_edit_narrows(UINT64 before, UINT64 after)
{
    const UINT64 nx=1ull<<63, shape=0x000ffffffffff000ull|0x80|0x18;
    if (!(before&1)) return FALSE;       /* nothing was cached for a not-present entry */
    if (!(after&1)) return TRUE;
    return ((before&2) && !(after&2)) || ((before&4) && !(after&4)) ||
           (!(before&nx) && (after&nx)) || ((before^after)&shape)!=0;
}

/** Store one nested-table entry and request the flush that goes with it.
 * Every change other than accessed/dirty requests one, a grant included:
 * that is stricter than §15.16 needs and is what this hypervisor has always
 * done. No effect when the entry already has the value.
 * @param slot host-virtual address of the entry, in a table the caller owns.
 * @return TRUE when the edit narrowed the guest's access. */
static inline BOOLEAN stock_npt_store(UINT8 *vmcb, const StockTlbCaps *caps,
                                      volatile UINT64 *slot, UINT64 value)
{
    const UINT64 before=*slot;
    if (!((before^value)&~0x60ull)) return FALSE;
    *slot=value;
    stock_tlb_request(vmcb,caps);
    return stock_npt_edit_narrows(before,value);
}

/** Write the guest ASID and clear clean bit 2 so the CPU reloads it
 * (§15.15.2: clear the bit whenever the field is modified). */
static inline void stock_vmcb_set_asid(UINT8 *vmcb, UINT32 asid)
{
    *(volatile UINT32 *)(vmcb+StockVmcbAsid)=asid;
    *(volatile UINT32 *)(vmcb+StockVmcbClean)&=~(UINT32)StockCleanAsid;
}

/** Write NP_ENABLE and N_CR3 and clear clean bit 4 (NP group: N_CR3,
 * G_PAT; NP_ENABLE is cleared with it, which is always safe).
 * @param ncr3 system-physical address of the nested PML4 (§15.25.3). */
static inline void stock_vmcb_set_nested(UINT8 *vmcb, UINT64 np_enable, UINT64 ncr3)
{
    *(volatile UINT64 *)(vmcb+StockVmcbNpEnable)=np_enable;
    *(volatile UINT64 *)(vmcb+StockVmcbNestedCr3)=ncr3;
    *(volatile UINT32 *)(vmcb+StockVmcbClean)&=~(UINT32)StockCleanNp;
}

/** ASID allocator of ONE logical processor (TLB tags are per processor).
 * Inside an epoch every ASID is issued at most once. When the ASIDs run
 * out a new epoch starts: all earlier leases are stale and the whole TLB
 * must be flushed before any ASID is used again (§15.16.1). */
typedef struct {
    UINT32 nasid; /**< ASIDs 1..nasid-1 are usable */
    UINT32 next;  /**< next ASID to issue in this epoch */
    UINT64 epoch; /**< 0 = pool not initialised; starts at 1 */
} StockAsidPool;

/** An ASID together with the epoch it was issued in. */
typedef struct { UINT32 asid; UINT64 epoch; } StockAsidLease;

/** @return FALSE (pool stays closed) unless at least one guest ASID exists. */
static inline BOOLEAN stock_asid_pool_init(StockAsidPool *pool, UINT32 nasid)
{
    pool->nasid=0; pool->next=0; pool->epoch=0;
    if (nasid<2) return FALSE;
    pool->nasid=nasid; pool->next=1; pool->epoch=1;
    return TRUE;
}

/** Is this lease still the owner of its ASID on this pool's processor? */
static inline BOOLEAN stock_asid_current(const StockAsidPool *pool, const StockAsidLease *lease)
{
    return pool->epoch && lease->epoch==pool->epoch && lease->asid && lease->asid<pool->next;
}

/** Issue an ASID that no lease of the current epoch holds.
 * @param flush_all set TRUE when this call started a new epoch: the caller
 *        must enter with TLB_CONTROL = 01h before the returned ASID runs,
 *        and every older lease must be replaced before its vCPU runs.
 *        Otherwise set FALSE.
 * @return FALSE on a closed pool; *lease and *flush_all are then unchanged. */
static inline BOOLEAN stock_asid_take(StockAsidPool *pool, StockAsidLease *lease, BOOLEAN *flush_all)
{
    if (!pool->epoch) return FALSE;
    BOOLEAN rolled=FALSE;
    if (pool->next>=pool->nasid) { ++pool->epoch; pool->next=1; rolled=TRUE; }
    lease->asid=pool->next++; lease->epoch=pool->epoch;
    *flush_all=rolled;
    return TRUE;
}

/** Give a VMCB a fresh ASID: the alternative to a flush command where
 * FlushByAsid is absent (§15.16.1). Writes the ASID, clears clean bit 2,
 * and requests 01h when the pool rolled into a new epoch.
 * @return FALSE on a closed pool; the VMCB and lease are then unchanged. */
static inline BOOLEAN stock_vmcb_fresh_asid(UINT8 *vmcb, StockAsidPool *pool, StockAsidLease *lease)
{
    BOOLEAN flush_all;
    if (!stock_asid_take(pool,lease,&flush_all)) return FALSE;
    stock_vmcb_set_asid(vmcb,lease->asid);
    if (flush_all) *(volatile UINT8 *)(vmcb+StockVmcbTlbControl)=StockTlbAll;
    return TRUE;
}
#endif
