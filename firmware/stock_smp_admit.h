/** @file Per-logical-processor SVM admission and enable (capability-map rows
 * "Enable SVM on each logical processor" and "BSP, then every AP").
 *
 * AMD APM vol. 2 §15.4 (enabling SVM: CPUID Fn8000_0001_ECX[SVM], then
 * VM_CR.SVMDIS, then EFER.SVME), §15.28 (#SX), §15.30.1 (VM_CR, MSR C001_0114h),
 * §15.30.4 (VM_HSAVE_PA, MSR C001_0117h), §3.1.3 and §11.5 (CR4.OSXSAVE,
 * XCR0), vol. 3 Appendix E (CPUID).
 *
 * Everything here is a pure function of a CPUID/MSR provider so the same
 * code runs on the processor being admitted (real instructions) and in a
 * host test (fake provider). No allocation, no I/O, no global state.
 * "Processor" is a logical processor of the machine our hypervisor (L1 in
 * the code's naming) runs on; it is never a guest vCPU.
 */
#ifndef HV_STOCK_SMP_ADMIT_H
#define HV_STOCK_SMP_ADMIT_H
#include <stdint.h>
#include "stock_exit_cpuid.h"

#define STOCK_SMP_MSR_EFER  UINT32_C(0xc0000080)
#define STOCK_SMP_MSR_VM_CR UINT32_C(0xc0010114)
#define STOCK_SMP_MSR_HSAVE UINT32_C(0xc0010117)
#define STOCK_SMP_MSR_PAT   UINT32_C(0x277)
#define STOCK_SMP_MSR_MTRRCAP UINT32_C(0xfe)
#define STOCK_SMP_MSR_MTRRDEF UINT32_C(0x2ff)
#define STOCK_SMP_MSR_DEBUGCTL UINT32_C(0x1d9)
#define STOCK_SMP_MSR_TSC_AUX UINT32_C(0xc0000103)
#define STOCK_SMP_MSR_LBR_SELECT UINT32_C(0xc000010f) /* bit 6: LBR stack enabled (w01_cold.h) */
#define STOCK_SMP_MTRR_VAR_MAX 16u
#define STOCK_SMP_MTRR_FIXED 11u
#define STOCK_SMP_EFER_SVME (UINT64_C(1) << 12)
#define STOCK_SMP_VM_CR_R_INIT (UINT64_C(1) << 1)
#define STOCK_SMP_VM_CR_SVMDIS (UINT64_C(1) << 4)
/** CPUID Fn0000_0001_ECX[26]: XSAVE, XGETBV/XSETBV and XCR0 exist. */
#define STOCK_SMP_CPUID1_XSAVE (UINT32_C(1) << 26)
/** CPUID Fn0000_0001_ECX[27] and Fn0000_0007_ECX_x0[4] are not
 * capabilities: they read back this processor's CR4.OSXSAVE and CR4.PKE
 * (APM vol. 3 Appendix E: "XSAVE (and related) instructions are enabled";
 * vol. 2 §11.5.1). An AP is admitted before it adopts the BSP's CR4, with
 * CR4 = the start page's subset (stock_smp_tramp.h), so these two bits
 * legitimately differ from the BSP row and are never compared. */
#define STOCK_SMP_CPUID1_OSXSAVE (UINT32_C(1) << 27)
#define STOCK_SMP_CPUID7_OSPKE (UINT32_C(1) << 4)

/** Instruction provider for the processor under admission. `cpuid` fills
 * out[0..3] = EAX, EBX, ECX, EDX. `rdmsr`/`wrmsr` must only be called for
 * MSRs this file has already proven to exist; a fake may count calls. */
typedef struct {
    void (*cpuid)(void *ctx, uint32_t leaf, uint32_t subleaf, uint32_t out[4]);
    uint64_t (*rdmsr)(void *ctx, uint32_t msr);
    void (*wrmsr)(void *ctx, uint32_t msr, uint64_t value);
    void *ctx;
} StockSmpCpuOps;

/** Admission verdict. Zero is the only value that permits EFER.SVME. */
typedef enum {
    StockSmpAdmitted = 0,
    StockSmpNotAmd,        /* CPUID Fn0000_0000 vendor is not AuthenticAMD */
    StockSmpNoSvmLeaf,     /* max extended leaf below Fn8000_000A */
    StockSmpSvmAbsent,     /* CPUID Fn8000_0001_ECX[2] = 0 */
    StockSmpSvmDisabled,   /* VM_CR.SVMDIS = 1 */
    StockSmpNoNestedPaging,/* Fn8000_000A_EDX[0] = 0 */
    StockSmpNoNrips,       /* Fn8000_000A_EDX[3] = 0 */
    StockSmpNoAsid,        /* Fn8000_000A_EBX < 2: no guest ASID */
    StockSmpWrongApicId,   /* executing processor is not the roster entry */
    StockSmpSvmRow,        /* lacks an SVM feature or ASID the BSP row has */
    StockSmpNoXsave,       /* XCR0 must be loaded but CPUID Fn0000_0001_ECX[XSAVE] = 0 */
    StockSmpXcr0Row,       /* XCR0 to load has a bit outside CPUID Fn0000_000D_x0 EDX:EAX */
    StockSmpCpuRow,        /* lacks a CPUID.1 / Fn0000_0007_x0 / Fn8000_0001 / 001A / 0021 feature of the BSP */
    StockSmpPhysBits,      /* MAXPHYADDR differs from the BSP */
    StockSmpPatRow,        /* PAT MSR differs from the BSP */
    StockSmpInterceptRow,  /* INVPCID / INVLPGB / TLBSYNC presence differs: shared intercept vector 5 */
    StockSmpTscAuxRow,     /* TSC_AUX differs: RDPID cannot be intercepted (stock_cpu_exit.h) */
    StockSmpDebugCtl,      /* DEBUGCTL differs from the BSP (BSP requires 0, w01_cold.h) */
    StockSmpLbrStack,      /* LBR stack recording enabled */
    StockSmpMtrrRow,       /* MTRR default type, variable or fixed ranges differ */
    StockSmpHsaveRange,    /* host save PA zero, unaligned or >= MAXPHYADDR */
    StockSmpEferStuck,     /* EFER.SVME did not read back as 1 */
    StockSmpHsaveStuck,    /* VM_HSAVE_PA did not read back */
    StockSmpXstateRow,     /* XSAVE area size under the BSP's XCR0 differs */
    StockSmpRInitStuck,    /* VM_CR.R_INIT did not read back as 1 */
    StockSmpMemoryType,    /* a page VMRUN uses is not writeback here (stock_memory_type.h) */
    StockSmpAdmitCount
} StockSmpAdmit;

/** Stable upper-case reason text for serial markers; never NULL. */
static inline const char *stock_smp_admit_name(StockSmpAdmit a)
{
    static const char *const names[StockSmpAdmitCount] = {
        "ADMITTED", "NOT AMD", "NO SVM LEAF", "SVM ABSENT", "SVMDIS SET",
        "NO NESTED PAGING", "NO NRIPS", "NO GUEST ASID", "WRONG APIC ID",
        "SVM FEATURE ROW", "NO XSAVE", "XCR0 COMPONENT", "CPU FEATURE ROW", "PHYS BITS", "PAT ROW",
        "INTERCEPT ROW", "TSC AUX ROW", "DEBUGCTL ROW", "LBR STACK", "MTRR ROW",
        "HSAVE RANGE", "EFER SVME STUCK", "HSAVE STUCK", "XSTATE ROW", "VM CR R_INIT STUCK",
        "CONTROL MEMORY TYPE"
    };
    return (unsigned)a < StockSmpAdmitCount ? names[a] : "UNKNOWN";
}

/** Capability row one processor publishes. Filled as far as the checks got;
 * fields after the first failing check are zero. */
typedef struct {
    uint32_t apic_id;              /* CPUID Fn0000_0001_EBX[31:24] */
    uint32_t basic_ecx, basic_edx; /* CPUID Fn0000_0001 */
    uint32_t ext_ecx, ext_edx;     /* CPUID Fn8000_0001 */
    uint32_t svm_rev, nasid, svm_edx; /* CPUID Fn8000_000A EAX[7:0], EBX, EDX */
    uint32_t phys_bits;            /* CPUID Fn8000_0008_EAX[7:0] */
    uint64_t vm_cr, pat;
    uint32_t struct7_ebx, struct7_ecx, struct7_edx; /* CPUID Fn0000_0007_x0: INVPCID EBX[10], RDPID ECX[22] */
    uint32_t ext1a_eax, ext21_eax; /* CPUID Fn8000_001A_EAX, Fn8000_0021_EAX */
    uint64_t xcr0_supported;       /* CPUID Fn0000_000D_x0 EDX:EAX (XFeatureSupportedMask), 0 without XSAVE */
    uint32_t ext8_ebx;             /* CPUID Fn8000_0008_EBX: INVLPGB EBX[3] */
    uint32_t lbr_stack;            /* 1 when Fn8000_0022_EAX[1] and MSR C000_010F[6] */
    uint64_t tsc_aux, debugctl;    /* MSR C000_0103h (0 if neither RDTSCP nor RDPID), MSR 1D9h */
    uint32_t mtrr_count;           /* MTRRcap[7:0], 0 without CPUID MTRR */
    uint64_t mtrr_def;             /* MSR 2FFh */
    uint64_t mtrr_var[2 * STOCK_SMP_MTRR_VAR_MAX]; /* MSR 200h + n: base, mask pairs */
    uint64_t mtrr_fixed[STOCK_SMP_MTRR_FIXED];     /* MSR 250h, 258h, 259h, 268h..26Fh when MTRRcap[8] */
} StockSmpRow;

/** Bits of the row that decide the shared "vector 5" intercept word
 * (stock_cpu_exit.h: stock_cpu_host_ready): INVPCID, INVLPGB, TLBSYNC. */
static inline uint32_t stock_smp_intercept_inputs(const StockSmpRow *row)
{
    return ((row->struct7_ebx >> 10) & 1u) | (((row->ext8_ebx >> 3) & 1u) << 1) |
           (((row->svm_edx >> 24) & 1u) << 2);
}

/** Read-only admission of the executing processor.
 * @param ops       provider bound to the processor that executes this call.
 * @param apic_id   roster identity this processor is expected to have
 *                  (xAPIC id from the firmware MADT).
 * @param bsp       row of the already admitted BSP, or NULL when admitting
 *                  the BSP itself. An AP must offer at least every feature
 *                  bit of the BSP row, the same MAXPHYADDR and the same PAT,
 *                  because VMCBs, NPT entries and CPUID policy are shared;
 *                  and the same host preconditions the BSP was admitted
 *                  with: intercept-word inputs, TSC_AUX, DEBUGCTL, no LBR
 *                  stack, and identical MTRRs (INIT does not modify MTRRs,
 *                  APM vol. 2 Table 14-1; the VMCB must be WB, §15.5.1).
 *                  Feature bits are capabilities only: the two CPUID bits
 *                  that mirror CR4 (STOCK_SMP_CPUID1_OSXSAVE,
 *                  STOCK_SMP_CPUID7_OSPKE) are masked on both sides. The
 *                  Fn0000_0007_x0 words are compared because the caller
 *                  copies the BSP's CR4 to an admitted AP: §3.1.3 requires
 *                  CPUID support for a CR4 feature before its bit is set
 *                  (an unsupported bit is reserved, MBZ: #GP).
 * @param xcr0      the XCR0 value the caller will load on this processor
 *                  with XSETBV once it is admitted (the BSP's value), or 0
 *                  when the BSP runs with CR4.OSXSAVE = 0 and no XSETBV
 *                  follows. Non-zero requires XSAVE and every bit inside
 *                  this processor's own XFeatureSupportedMask: XSETBV
 *                  raises #GP for a bit the processor reserves (APM vol. 2
 *                  §11.5.2), and without XSAVE neither CR4.OSXSAVE nor
 *                  XSETBV exists.
 * @param row       out: this processor's row (always written).
 * @return StockSmpAdmitted, or the first failing check. No MSR is written.
 *         VM_CR is read only after CPUID proved SVM present (the MSR does
 *         not exist otherwise, APM vol. 2 §15.30.1).
 */
static inline StockSmpAdmit stock_smp_admit(const StockSmpCpuOps *ops, uint32_t apic_id,
                                            const StockSmpRow *bsp, uint64_t xcr0, StockSmpRow *row)
{
    uint32_t r[4];
    static const StockSmpRow zero = {0};
    *row = zero;
    ops->cpuid(ops->ctx, 0, 0, r);
    const uint32_t max_basic = r[0];
    if (max_basic < 1 || r[1] != 0x68747541u || r[3] != 0x69746e65u || r[2] != 0x444d4163u)
        return StockSmpNotAmd;
    ops->cpuid(ops->ctx, 1, 0, r);
    row->apic_id = r[1] >> 24; row->basic_ecx = r[2]; row->basic_edx = r[3];
    ops->cpuid(ops->ctx, UINT32_C(0x80000000), 0, r);
    const uint32_t max_ext = r[0];
    if (max_ext < UINT32_C(0x8000000a)) return StockSmpNoSvmLeaf;
    ops->cpuid(ops->ctx, UINT32_C(0x80000001), 0, r);
    row->ext_ecx = r[2]; row->ext_edx = r[3];
    if (!(r[2] & 4u)) return StockSmpSvmAbsent;
    row->vm_cr = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_VM_CR);
    if (row->vm_cr & STOCK_SMP_VM_CR_SVMDIS) return StockSmpSvmDisabled;
    ops->cpuid(ops->ctx, UINT32_C(0x8000000a), 0, r);
    row->svm_rev = r[0] & 0xffu; row->nasid = r[1]; row->svm_edx = r[3];
    if (!(r[3] & 1u)) return StockSmpNoNestedPaging;
    if (!(r[3] & 8u)) return StockSmpNoNrips;
    if (r[1] < 2) return StockSmpNoAsid;
    ops->cpuid(ops->ctx, UINT32_C(0x80000008), 0, r);
    row->phys_bits = r[0] & 0xffu;
    row->ext8_ebx = r[1];
    row->pat = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_PAT);
    if (max_basic >= 7) {
        ops->cpuid(ops->ctx, 7, 0, r);
        row->struct7_ebx = r[1]; row->struct7_ecx = r[2]; row->struct7_edx = r[3];
    }
    if (max_ext >= UINT32_C(0x8000001a)) {
        ops->cpuid(ops->ctx, UINT32_C(0x8000001a), 0, r);
        row->ext1a_eax = r[0];
    }
    if (max_ext >= UINT32_C(0x80000021)) {
        ops->cpuid(ops->ctx, UINT32_C(0x80000021), 0, r);
        row->ext21_eax = r[0];
    }
    if (max_basic >= 0xd && (row->basic_ecx & STOCK_SMP_CPUID1_XSAVE)) {
        ops->cpuid(ops->ctx, 0xd, 0, r);
        row->xcr0_supported = (uint64_t)r[3] << 32 | r[0];
    }
    if ((row->ext_edx & (1u << 27)) || (row->struct7_ecx & (1u << 22)))
        row->tsc_aux = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_TSC_AUX);
    row->debugctl = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_DEBUGCTL);
    if (max_ext >= UINT32_C(0x80000022)) {
        ops->cpuid(ops->ctx, UINT32_C(0x80000022), 0, r);
        if ((r[0] & 2u) && (ops->rdmsr(ops->ctx, STOCK_SMP_MSR_LBR_SELECT) & 0x40u)) row->lbr_stack = 1;
    }
    if (row->basic_edx & (1u << 12)) {
        uint64_t cap = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_MTRRCAP);
        row->mtrr_count = (uint32_t)(cap & 0xffu);
        if (row->mtrr_count > STOCK_SMP_MTRR_VAR_MAX) return StockSmpMtrrRow;
        row->mtrr_def = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_MTRRDEF);
        for (uint32_t i = 0; i < 2 * row->mtrr_count; ++i)
            row->mtrr_var[i] = ops->rdmsr(ops->ctx, UINT32_C(0x200) + i);
        if (cap & 0x100u) {
            static const uint16_t fixed[STOCK_SMP_MTRR_FIXED] = {
                0x250, 0x258, 0x259, 0x268, 0x269, 0x26a, 0x26b, 0x26c, 0x26d, 0x26e, 0x26f };
            for (unsigned i = 0; i < STOCK_SMP_MTRR_FIXED; ++i)
                row->mtrr_fixed[i] = ops->rdmsr(ops->ctx, fixed[i]);
        }
    }
    if (row->apic_id != apic_id) return StockSmpWrongApicId;
    if (xcr0) {
        if (!(row->basic_ecx & STOCK_SMP_CPUID1_XSAVE)) return StockSmpNoXsave;
        if (xcr0 & ~row->xcr0_supported) return StockSmpXcr0Row;
    }
    if (bsp) {
        const uint32_t ecx1 = bsp->basic_ecx & ~STOCK_SMP_CPUID1_OSXSAVE;
        const uint32_t ecx7 = bsp->struct7_ecx & ~STOCK_SMP_CPUID7_OSPKE;
        if ((row->svm_edx & bsp->svm_edx) != bsp->svm_edx || row->nasid < bsp->nasid)
            return StockSmpSvmRow;
        if ((row->basic_ecx & ecx1) != ecx1 ||
            (row->basic_edx & bsp->basic_edx) != bsp->basic_edx ||
            (row->ext_ecx & bsp->ext_ecx) != bsp->ext_ecx ||
            (row->ext_edx & bsp->ext_edx) != bsp->ext_edx) return StockSmpCpuRow;
        if (row->phys_bits != bsp->phys_bits) return StockSmpPhysBits;
        if (row->pat != bsp->pat) return StockSmpPatRow;
        if (stock_smp_intercept_inputs(row) != stock_smp_intercept_inputs(bsp)) return StockSmpInterceptRow;
        if ((row->struct7_ebx & bsp->struct7_ebx) != bsp->struct7_ebx ||
            (row->struct7_ecx & ecx7) != ecx7) return StockSmpCpuRow;
        /* Every vCPU reads these three words as the BSP has them. Our own
         * code uses nothing of them, so only the guest's bits count. */
        if ((bsp->struct7_edx & ~row->struct7_edx & STOCK_CPU_STRUCT7_EDX_TAKEN) ||
            (bsp->ext1a_eax & ~row->ext1a_eax & STOCK_CPU_EXT1A_EAX_TAKEN) ||
            (bsp->ext21_eax & ~row->ext21_eax & STOCK_CPU_EXT21_EAX_TAKEN)) return StockSmpCpuRow;
        if (row->tsc_aux != bsp->tsc_aux) return StockSmpTscAuxRow;
        if (row->debugctl != bsp->debugctl) return StockSmpDebugCtl;
        if (row->lbr_stack) return StockSmpLbrStack;
        if (row->mtrr_count != bsp->mtrr_count || row->mtrr_def != bsp->mtrr_def) return StockSmpMtrrRow;
        for (uint32_t i = 0; i < 2 * STOCK_SMP_MTRR_VAR_MAX; ++i)
            if (row->mtrr_var[i] != bsp->mtrr_var[i]) return StockSmpMtrrRow;
        for (unsigned i = 0; i < STOCK_SMP_MTRR_FIXED; ++i)
            if (row->mtrr_fixed[i] != bsp->mtrr_fixed[i]) return StockSmpMtrrRow;
    }
    return StockSmpAdmitted;
}

/** Enable SVM on the executing, already admitted processor and give it its
 * own host save area (APM vol. 2 §15.4, §15.30.4).
 * @param hsave_pa  host-physical address of a 4 KiB page owned by this
 *                  processor only. Checked before any write because a WRMSR
 *                  with low 12 bits set or >= MAXPHYADDR raises #GP.
 * @param row       this processor's admitted row (supplies MAXPHYADDR).
 * @param efer_out  out: EFER as read back after the write (0 on range error).
 * @return StockSmpAdmitted with EFER.SVME = 1 and VM_HSAVE_PA = hsave_pa;
 *         otherwise the reason. StockSmpHsaveRange writes nothing.
 *         StockSmpEferStuck has written EFER once and SVME read back 0.
 *         StockSmpHsaveStuck has set EFER.SVME and written VM_HSAVE_PA,
 *         then writes EFER without SVME again; *efer_out is the read-back
 *         of that last write, so the caller can see whether SVME is
 *         really clear. VM_HSAVE_PA is left as the processor kept it. The
 *         caller must not execute VMRUN after any refusal.
 */
static inline StockSmpAdmit stock_smp_enable(const StockSmpCpuOps *ops, uint64_t hsave_pa,
                                             const StockSmpRow *row, uint64_t *efer_out)
{
    *efer_out = 0;
    if (!hsave_pa || (hsave_pa & 0xfffu) || row->phys_bits < 32 || row->phys_bits > 52 ||
        (hsave_pa >> row->phys_bits)) return StockSmpHsaveRange;
    uint64_t efer = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_EFER);
    ops->wrmsr(ops->ctx, STOCK_SMP_MSR_EFER, efer | STOCK_SMP_EFER_SVME);
    *efer_out = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_EFER);
    if (!(*efer_out & STOCK_SMP_EFER_SVME)) return StockSmpEferStuck;
    ops->wrmsr(ops->ctx, STOCK_SMP_MSR_HSAVE, hsave_pa);
    if (ops->rdmsr(ops->ctx, STOCK_SMP_MSR_HSAVE) != hsave_pa) {
        ops->wrmsr(ops->ctx, STOCK_SMP_MSR_EFER, efer & ~STOCK_SMP_EFER_SVME);
        *efer_out = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_EFER);
        return StockSmpHsaveStuck;
    }
    return StockSmpAdmitted;
}

/** Require the executing processor's XSAVE area to have the first
 * processor's size: the entry stub switches both images of a processor by
 * the size admitted on the first one (stock_switch_fp_ready).
 * CPUID Fn0000_000D_EBX_x0 XFeatureEnabledSizeMax is the "Size in bytes of
 * XSAVE/XRSTOR area for the currently enabled features in XCR0" (APM vol. 3
 * Appendix E), so the caller has loaded the first processor's XCR0 here.
 * @param bsp_bytes  that leaf's EBX on the first processor under its XCR0.
 * @return StockSmpAdmitted or StockSmpXstateRow. Writes nothing. */
static inline StockSmpAdmit stock_smp_xstate_row(const StockSmpCpuOps *ops, uint32_t bsp_bytes)
{
    uint32_t r[4];
    ops->cpuid(ops->ctx, 0xd, 0, r);
    return r[1] == bsp_bytes ? StockSmpAdmitted : StockSmpXstateRow;
}

/** Turn INIT redirection on for the executing processor, so that an INIT
 * that no intercept takes arrives as #SX (vector 30) instead of
 * reinitializing the processor (APM vol. 2 §15.30.1: VM_CR bit 1 R_INIT,
 * "If set, non-intercepted INIT signals are converted into an #SX
 * exception"; §15.28). Needed before the processor first sets GIF outside a
 * guest: a held INIT is then "Taken normally" without it (§15.21.8 Table
 * 15-12).
 * @param ops  provider bound to an admitted processor (VM_CR exists).
 * @param old  out: VM_CR as read before the write, for a later restore.
 * @return StockSmpAdmitted with R_INIT set and every other bit written back
 *   as read; StockSmpRInitStuck if the bit does not read back as 1. */
static inline StockSmpAdmit stock_smp_redirect_init(const StockSmpCpuOps *ops, uint64_t *old)
{
    *old = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_VM_CR);
    ops->wrmsr(ops->ctx, STOCK_SMP_MSR_VM_CR, *old | STOCK_SMP_VM_CR_R_INIT);
    return ops->rdmsr(ops->ctx, STOCK_SMP_MSR_VM_CR) & STOCK_SMP_VM_CR_R_INIT ? StockSmpAdmitted
                                                                             : StockSmpRInitStuck;
}
/** Finish the BSP launch probe before any further VMRUN (AMD APM vol. 2
 * §15.30.4). With GIF clear and SVM enabled, restore the stock VMCB's
 * host-save page (guest_hsave: valid, aligned host-physical byte address).
 * Count the probe in *passed only if its exit matched and the full MSR
 * reads back correctly. Return NULL to continue, or a fatal stop reason:
 * on mismatch the caller must skip AP startup and the stock guest. */
static inline const char *stock_smp_finish_bsp_probe(const StockSmpCpuOps *ops, uint64_t guest_hsave,
                                                     int exit_matched, uint32_t *passed)
{
    ops->wrmsr(ops->ctx, STOCK_SMP_MSR_HSAVE, guest_hsave);
    if (ops->rdmsr(ops->ctx, STOCK_SMP_MSR_HSAVE) != guest_hsave) return "FAIL:HSAVE RESTORE";
    if (exit_matched) ++*passed;
    return 0;
}
#endif
