/** @file Stopped stock BSP, four-level supervisor data translation.
 * AMD APM vol. 2 §§5.4.2, 15.25. Table addresses are guest physical;
 * each paging slot must resolve to a guest-owned, writable NPT frame.
 */
#ifndef HV_STOCK_DATA_WALK_H
#define HV_STOCK_DATA_WALK_H
#include "w01_memory.h"

typedef struct { UINT64 *entries[4]; unsigned depth; UINT64 gpa; } StockDataWalk;

static BOOLEAN stock_canonical48(UINT64 va)
{
    return va>>47==0 || va>>47==0x1ffffu;
}

/** Restrictive data-access profile: flat 64-bit CPL0, no debug, shadow,
 * LA57, SMAP, protection keys or CET. No exception injection on refusal. */
static BOOLEAN stock_long_mode_profile_cpl(UINT8 *vmcb, UINT32 refused_flags, BOOLEAN allow_user)
{
    UINT8 cpl=FIELD(UINT8,0x4cb);
    return (cpl==0 || (allow_user && cpl==3)) && (FIELD(UINT16,Cs+2)&0x698)==0x298 &&
        (FIELD(UINT64,Cr0)&0x80000001ull)==0x80000001ull && (FIELD(UINT64,GuestEfer)&(1u<<10)) &&
        !(FIELD(UINT64,Cr4)&~0x6f8ull) && (FIELD(UINT64,Cr4)&0x20) &&
        !(FIELD(UINT64,Flags)&refused_flags) && !(FIELD(UINT64,Dr7)&0xff) && !(FIELD(UINT64,0x68)&1);
}
static BOOLEAN stock_long_mode_profile(UINT8 *vmcb, UINT32 refused_flags)
{
    return stock_long_mode_profile_cpl(vmcb,refused_flags,FALSE);
}
static BOOLEAN stock_plain_long_mode(UINT8 *vmcb)
{
    return stock_long_mode_profile(vmcb,0x30100u);
}
/** Restart-only NPT handlers do not retire the instruction; RF alone is
 * consumed by its re-execution and DR7 breakpoints remain refused. */
static BOOLEAN stock_restart_long_mode(UINT8 *vmcb)
{
    return stock_long_mode_profile(vmcb,0x20100u);
}
/** Lazy NPT permission changes must also admit user-mode compatibility code
 * (WoW64) as well as 64-bit CPL0/CPL3 code. Other processor-state checks stay
 * identical to the 64-bit restart profile. */
static BOOLEAN stock_lazy_long_profile(UINT8 *vmcb)
{
    UINT8 cpl=FIELD(UINT8,0x4cb);
    UINT16 attrs=FIELD(UINT16,Cs+2);
    BOOLEAN code64=(attrs&0x698)==0x298;
    BOOLEAN code32=(attrs&0x698)==0x498;
    BOOLEAN mode_ok=(cpl==0 && code64) || (cpl==3 && (code64 || code32));
    return mode_ok && (FIELD(UINT64,Cr0)&0x80000001ull)==0x80000001ull &&
        (FIELD(UINT64,GuestEfer)&(1u<<10)) && !(FIELD(UINT64,Cr4)&~0x6f8ull) &&
        (FIELD(UINT64,Cr4)&0x20) && !(FIELD(UINT64,Flags)&0x20100u) &&
        (cpl!=0 || !(FIELD(UINT64,Dr7)&0xff)) && !(FIELD(UINT64,0x68)&1);
}

/** Resolve an admitted 4 KiB or 2 MiB mapping to a GPA below 4 GiB.
 * A successful walk never grants access to that GPA. The caller must bind
 * it to its own RAM, flash or device. Stage, but do not mutate, A/D bits.
 * Caller owns all state, with no other running CPU, DMA or mapping changes. */
static BOOLEAN stock_data_walk(UINT8 *vmcb, UINT64 va, BOOLEAN store, StockDataWalk *w)
{
    const UINT64 frames=0x000ffffffffff000ull;
    UINT64 table=FIELD(UINT64,Cr3);
    if (!stock_canonical48(va) || (table&~frames)) return FALSE;
    UINT64 nx=FIELD(UINT64,GuestEfer)&(1u<<11)?W01_NX:0;
    w->depth=0;
    for (unsigned shift=39;;shift-=9) {
        UINT64 *address=(UINT64 *)stock_ram_write_at(vmcb,table+((va>>shift)&511)*8);
        if (!address) return FALSE;
        UINT64 raw=*address;
        if (!(raw&1) || (store && !(raw&2)) || (raw&~(frames|nx|0x7ff0000000000fffull))) return FALSE;
        w->entries[w->depth++]=address;
        table=raw&frames;
        if (shift==12 || (raw&0x80)) {
            if ((raw&0x80) && shift!=21) return FALSE; /* unsupported PS/PAT */
            UINT64 mask=(1ull<<shift)-1;
            if (table&mask) return FALSE;
            w->gpa=table+(va&mask);
            return TRUE;
        }
    }
}

static void stock_data_commit(StockDataWalk *w, BOOLEAN store)
{
    for (unsigned n=0;n<w->depth;++n) *w->entries[n]|=(store && n+1==w->depth)?0x60u:0x20u;
}
#endif
