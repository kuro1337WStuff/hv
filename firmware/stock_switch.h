/** @file Extended-state part of the stopped single-BSP stock entry contract.
 * Include after the fixed VMCB / normal stock memory layout. This does not
 * admit a guest, configure intercept handling or enable SVM on the host.
 */
#ifndef HV_STOCK_SWITCH_H
#define HV_STOCK_SWITCH_H
#include "stock_xstate.h"
#include "stock_exit_policy.h" /* stock_policy_exceptions_whole */
#ifdef _MSC_VER /* like stock_switch_enter() below: other compilers only use the checks in this file */
#include "stock_exit_profile.h" /* HV_WITH_EXIT_PROFILE and, when it is 1, StockSwitchFast */
#endif

/** Microsoft x64, AMD APM vol. 2 §§15.5–15.6, 15.17 and 11.5. Raw assembly
 * entry for an admitted BSP only. vmcb_pa and ext_host_pa are distinct L1
 * host-physical addresses (identity-mapped); frame and banks are disjoint
 * private L1 allocations. Precondition: GIF = 0 (the caller's CLGI); the
 * stub executes neither CLGI nor STGI. VMRUN supplies guest RAX/RSP/RIP,
 * frame supplies the other 14 GPRs; VMSAVE/VMLOAD switch FS, GS, TR, LDTR,
 * KernelGsBase, STAR/LSTAR/CSTAR/SFMASK and the SYSENTER MSRs both ways.
 * tpr_ptr, when non-null, lets the stub retire runs of long-mode CR8 exits
 * itself. Returns at a #VMEXIT that needs dispatch, after restoring L1
 * vector and VMLOAD state, still with GIF = 0. No EFI calls, allocation, or
 * live host interrupt handling in the transition.
 *
 * stock_switch.asm exports exactly one of the two entries, chosen by
 * HV_WITH_EXIT_PROFILE on the ml64 command line; this header declares the
 * same one, so a C object and a stub built with different values fail to
 * link. StockSwitchProfiled is StockSwitch with one more argument.
 * @param fast private L1 object, never null, disjoint from the others. The
 * stub zeroes it on entry and reports the CR8 exits (EXITCODE 08h/18h, APM
 * vol. 2 Appendix C) it retired without returning, with their summed RDTSC
 * ticks (APM vol. 3, RDTSC). Guest-visible behaviour is identical. */
#if defined(_MSC_VER) && HV_WITH_EXIT_PROFILE
extern void StockSwitchProfiled(UINTN vmcb_pa, UINT64 frame[14], UINTN ext_host_pa, StockXstatePair *banks,
                                UINT32 *tpr_ptr, StockSwitchFast *fast);
#else
extern void StockSwitch(UINTN vmcb_pa, UINT64 frame[14], UINTN ext_host_pa, StockXstatePair *banks, UINT32 *tpr_ptr);
#endif

/* Called only on the cold, cleared, independently admitted control arena.
 * Code is an unused private page in the stock layout, not guest firmware. */
static inline StockXstatePair *stock_cpu_banks(UINT8 *vmcb)
{
    _Static_assert(Code==W01Pdpt+1 && Iopm==Code+1 && StockGuestX==StockHostX+1 &&
                   sizeof(StockXstatePair)==2*W01Page,"private stock BSP layout");
    return (StockXstatePair *)w01_page(vmcb,StockHostX);
}

/** Necessary extended-state checks on every resume, not the general
 * containment policy. Caller must own the all-intercept MSRPM, host GDT,
 * ASID, VMCB and control arena, keep interrupts excluded, and deny guest
 * changes to the admitted xstate policy. CPUID masking alone is insufficient.
 * cpu_bytes is the successful result of stock_xstate_cpu_bytes() on this
 * BSP, at cold creation. L1 must not change XCR0 during this BSP's lifetime. */
static inline int stock_switch_fp_ready(UINT8 *vmcb, unsigned cpu_bytes, UINT64 host_cr0,
                                        UINT64 host_cr4, UINT64 host_efer)
{
    const UINT64 host_enable=(1u<<9)|(1u<<18); /* OSFXSR + OSXSAVE */
    const UINT32 exits=(1u<<18)|(1u<<28)|(1u<<30); /* CPUID, MSR, legacy FERR freeze */
    const UINT32 svm=(1u<<13)|1u|(1u<<2)|(1u<<3); /* XSETBV, VMRUN, VMLOAD, VMSAVE */
    return vmcb && cpu_bytes>=576 && cpu_bytes<=sizeof(StockXstatePage) &&
           !(host_cr0&0xc) && (host_cr4&host_enable)==host_enable && !(host_efer&(1u<<14)) &&
           !(FIELD(UINT64,Cr4)&~0x6ffull) && !(FIELD(UINT64,GuestEfer)&(1u<<14)) &&
           (FIELD(UINT16,2)&(1u<<4)) && (FIELD(UINT32,Intercepts)&exits)==exits &&
           (FIELD(UINT32,SvmIntercepts)&svm)==svm && FIELD(UINT64,0xb8)==0 &&
           FIELD(UINT64,MsrpmPa)==(UINTN)w01_page(vmcb,Msrpm);
}

typedef enum { StockEntryRefused, StockEntryExited, StockEntryFerrFreeze } StockEntryResult;

#ifdef _MSC_VER
#if HV_WITH_EXIT_PROFILE
/** The stub's report of the single stock BSP's latest entry. BSP-private:
 * StockSwitchProfiled writes it during stock_switch_enter() and the
 * STOCK_XPROF_EXIT hook that follows in the run loop reads it by this name;
 * no other processor or context uses it. */
static StockSwitchFast stock_switch_fast;
#endif
/** Enter only after general admission, on the BSP that supplied the cold
 * CPUID size and XCR0. Changed controls or XCR0 refuse before entry.
 * Legacy FERR freeze is a distinct terminal after an actual entry, never
 * an invitation to resume (APM vol. 2 §15.14.2). Other exits still require
 * dispatch. Pointers come from the L1 reservation, never from L2. */
static inline StockEntryResult stock_switch_enter(UINT8 *vmcb, unsigned cpu_bytes, UINT64 cold_xcr0, UINT32 *tpr_ptr)
{
    if (!stock_switch_fp_ready(vmcb,cpu_bytes,__readcr0(),__readcr4(),__readmsr(MSR_EFER)) ||
        _xgetbv(0)!=cold_xcr0 || !stock_xstate_shape(cold_xcr0,cold_xcr0,cpu_bytes)) return StockEntryRefused;
    UINT32 *fast=(tpr_ptr && stock_policy_exceptions_whole(FIELD(UINT32,Exceptions)))?tpr_ptr:0;
#if HV_WITH_EXIT_PROFILE
    StockSwitchProfiled((UINTN)vmcb,(UINT64 *)w01_page(vmcb,Code),(UINTN)w01_page(vmcb,W01ExtHost),
                        stock_cpu_banks(vmcb),fast,&stock_switch_fast);
#else
    StockSwitch((UINTN)vmcb,(UINT64 *)w01_page(vmcb,Code),(UINTN)w01_page(vmcb,W01ExtHost),stock_cpu_banks(vmcb),fast);
#endif
    return FIELD(UINT64,ExitCode)==0x7e?StockEntryFerrFreeze:StockEntryExited;
}
#endif
#endif
