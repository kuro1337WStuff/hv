/** @file Extended-state part of the stopped single-BSP stock entry contract.
 * Include after the fixed VMCB / normal stock memory layout. This does not
 * admit a guest, configure intercept handling or enable SVM on the host.
 */
#ifndef HV_STOCK_SWITCH_H
#define HV_STOCK_SWITCH_H
#include "stock_xstate.h"
#include "stock_cr4.h"

/** Microsoft x64, AMD APM vol. 2 §§15.5–15.6, 15.17 and 11.5. Raw assembly
 * entry for an admitted BSP only. vmcb_pa and ext_host_pa are distinct L1
 * host-physical addresses (identity-mapped); frame and banks are disjoint
 * private L1 allocations. Precondition: GIF = 0 (the caller's CLGI); the
 * stub executes neither CLGI nor STGI. VMRUN supplies guest RAX/RSP/RIP,
 * frame supplies the other 14 GPRs; VMSAVE/VMLOAD switch FS, GS, TR, LDTR,
 * KernelGsBase, STAR/LSTAR/CSTAR/SFMASK and the SYSENTER MSRs both ways.
 * One VMRUN per call: returns at the #VMEXIT, which always needs dispatch,
 * after restoring L1 vector and VMLOAD state, still with GIF = 0. No EFI
 * calls, allocation, or live host interrupt handling in the transition.
 * The same object serves builds with and without the exit profile
 * (stock_exit_profile.h). */
extern void StockSwitch(UINTN vmcb_pa, UINT64 frame[14], UINTN ext_host_pa, StockXstatePair *banks);

/* Called only on the cold, cleared, independently admitted control arena.
 * Code is an unused private page in the stock layout, not guest firmware. */
static inline StockXstatePair *stock_cpu_banks(StockArena *arena)
{
    _Static_assert(Code==W01Pdpt+1 && Iopm==Code+1 && StockGuestX==StockHostX+1 &&
                   sizeof(StockXstatePair)==2*W01Page,"private stock BSP layout");
    return (StockXstatePair *)w01_page(arena,StockHostX);
}

/** Necessary extended-state checks on every resume, not the general
 * containment policy. Caller must own the all-intercept MSRPM, host GDT,
 * ASID, VMCB and control arena, keep interrupts excluded, and deny guest
 * changes to the admitted xstate policy. CPUID masking alone is insufficient.
 * `vmcb` is the VMCB to enter; `arena` is the control arena, whose Msrpm page
 * is the one MSR permission map that VMCB must name, wherever it lies itself.
 * cpu_bytes is the successful result of stock_xstate_cpu_bytes() on this
 * BSP, at cold creation. L1 must not change XCR0 during this BSP's lifetime. */
static inline int stock_switch_fp_ready(UINT8 *vmcb, StockArena *arena, unsigned cpu_bytes, UINT64 host_cr0,
                                        UINT64 host_cr4, UINT64 host_efer)
{
    const UINT64 host_enable=(1u<<9)|(1u<<18); /* OSFXSR + OSXSAVE */
    const UINT32 exits=(1u<<18)|(1u<<28)|(1u<<30); /* CPUID, MSR, legacy FERR freeze */
    const UINT32 svm=(1u<<13)|1u|(1u<<2)|(1u<<3); /* XSETBV, VMRUN, VMLOAD, VMSAVE */
    return vmcb && arena && cpu_bytes>=576 && cpu_bytes<=sizeof(StockXstatePage) &&
           !(host_cr0&0xc) && (host_cr4&host_enable)==host_enable && !(host_efer&(1u<<14)) &&
           !(FIELD(UINT64,Cr4)&~(UINT64)STOCK_CPU_CR4) && !(FIELD(UINT64,GuestEfer)&(1u<<14)) &&
           (FIELD(UINT16,2)&(1u<<4)) && (FIELD(UINT32,Intercepts)&exits)==exits &&
           (FIELD(UINT32,SvmIntercepts)&svm)==svm && FIELD(UINT64,0xb8)==0 &&
           FIELD(UINT64,MsrpmPa)==(UINTN)w01_page(arena,Msrpm);
}

typedef enum { StockEntryRefused, StockEntryExited, StockEntryFerrFreeze } StockEntryResult;

#ifdef _MSC_VER
/** Enter only after general admission, on the processor that supplied the
 * cold CPUID size and XCR0. Changed controls or XCR0 refuse before entry.
 * Legacy FERR freeze is a distinct terminal after an actual entry, never
 * an invitation to resume (APM vol. 2 §15.14.2). Other exits still require
 * dispatch. Pointers come from the L1 reservation, never from L2.
 * `arena` is the board's control arena; only stock_switch_fp_ready uses it,
 * as an address. The other four pointers are the arguments of StockSwitch
 * and are not derived here: `vmcb` and `frame` are the VMCB page and the
 * 14-register bank of the vCPU to enter; `ext_host` (the page the stub
 * stores the host's VMSAVE state in) and `banks` (host XSAVE image, then the
 * guest image of the vCPU bound to this processor) belong to the executing
 * processor.
 * The caller owns all four and keeps them distinct; nothing here writes
 * through them except the stub. For the first vCPU on the first processor
 * they are pages Vmcb, Code, W01ExtHost and StockHostX of the control
 * arena (bound by stock_vcpu_cold_first and stock_cpu_bind_first,
 * stock_vcpu.h). */
static inline StockEntryResult stock_switch_enter(UINT8 *vmcb, StockArena *arena, UINT64 *frame, UINT8 *ext_host,
                                                  StockXstatePair *banks, unsigned cpu_bytes, UINT64 cold_xcr0)
{
    if (!stock_switch_fp_ready(vmcb,arena,cpu_bytes,__readcr0(),__readcr4(),__readmsr(MSR_EFER)) ||
        _xgetbv(0)!=cold_xcr0 || !stock_xstate_shape(cold_xcr0,cold_xcr0,cpu_bytes)) return StockEntryRefused;
    StockSwitch((UINTN)vmcb,frame,(UINTN)ext_host,banks);
    return FIELD(UINT64,ExitCode)==0x7e?StockEntryFerrFreeze:StockEntryExited;
}
#endif
#endif
