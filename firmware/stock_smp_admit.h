/** @file Per-logical-processor SVM admission and enable (capability-map rows
 * "Enable SVM on each logical processor" and "BSP, then every AP").
 *
 * AMD APM vol. 2 §15.4 (enabling SVM: CPUID Fn8000_0001_ECX[SVM], then
 * VM_CR.SVMDIS, then EFER.SVME), §15.30.1 (VM_CR, MSR C001_0114h),
 * §15.30.4 (VM_HSAVE_PA, MSR C001_0117h), vol. 3 Appendix E (CPUID).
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

#define STOCK_SMP_MSR_EFER  UINT32_C(0xc0000080)
#define STOCK_SMP_MSR_VM_CR UINT32_C(0xc0010114)
#define STOCK_SMP_MSR_HSAVE UINT32_C(0xc0010117)
#define STOCK_SMP_MSR_PAT   UINT32_C(0x277)
#define STOCK_SMP_EFER_SVME (UINT64_C(1) << 12)
#define STOCK_SMP_VM_CR_SVMDIS (UINT64_C(1) << 4)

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
    StockSmpCpuRow,        /* lacks a CPUID.1 / Fn8000_0001 feature of the BSP */
    StockSmpPhysBits,      /* MAXPHYADDR differs from the BSP */
    StockSmpPatRow,        /* PAT MSR differs from the BSP */
    StockSmpHsaveRange,    /* host save PA zero, unaligned or >= MAXPHYADDR */
    StockSmpEferStuck,     /* EFER.SVME did not read back as 1 */
    StockSmpHsaveStuck,    /* VM_HSAVE_PA did not read back */
    StockSmpAdmitCount
} StockSmpAdmit;

/** Stable upper-case reason text for serial markers; never NULL. */
static inline const char *stock_smp_admit_name(StockSmpAdmit a)
{
    static const char *const names[StockSmpAdmitCount] = {
        "ADMITTED", "NOT AMD", "NO SVM LEAF", "SVM ABSENT", "SVMDIS SET",
        "NO NESTED PAGING", "NO NRIPS", "NO GUEST ASID", "WRONG APIC ID",
        "SVM FEATURE ROW", "CPU FEATURE ROW", "PHYS BITS", "PAT ROW",
        "HSAVE RANGE", "EFER SVME STUCK", "HSAVE STUCK"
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
} StockSmpRow;

/** Read-only admission of the executing processor.
 * @param ops       provider bound to the processor that executes this call.
 * @param apic_id   roster identity this processor is expected to have
 *                  (xAPIC id from the firmware MADT).
 * @param bsp       row of the already admitted BSP, or NULL when admitting
 *                  the BSP itself. An AP must offer at least every feature
 *                  bit of the BSP row, the same MAXPHYADDR and the same PAT,
 *                  because VMCBs, NPT entries and CPUID policy are shared.
 * @param row       out: this processor's row (always written).
 * @return StockSmpAdmitted, or the first failing check. No MSR is written.
 *         VM_CR is read only after CPUID proved SVM present (the MSR does
 *         not exist otherwise, APM vol. 2 §15.30.1).
 */
static inline StockSmpAdmit stock_smp_admit(const StockSmpCpuOps *ops, uint32_t apic_id,
                                            const StockSmpRow *bsp, StockSmpRow *row)
{
    uint32_t r[4];
    static const StockSmpRow zero = {0};
    *row = zero;
    ops->cpuid(ops->ctx, 0, 0, r);
    if (r[0] < 1 || r[1] != 0x68747541u || r[3] != 0x69746e65u || r[2] != 0x444d4163u)
        return StockSmpNotAmd;
    ops->cpuid(ops->ctx, 1, 0, r);
    row->apic_id = r[1] >> 24; row->basic_ecx = r[2]; row->basic_edx = r[3];
    ops->cpuid(ops->ctx, UINT32_C(0x80000000), 0, r);
    if (r[0] < UINT32_C(0x8000000a)) return StockSmpNoSvmLeaf;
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
    row->pat = ops->rdmsr(ops->ctx, STOCK_SMP_MSR_PAT);
    if (row->apic_id != apic_id) return StockSmpWrongApicId;
    if (bsp) {
        if ((row->svm_edx & bsp->svm_edx) != bsp->svm_edx || row->nasid < bsp->nasid)
            return StockSmpSvmRow;
        if ((row->basic_ecx & bsp->basic_ecx) != bsp->basic_ecx ||
            (row->basic_edx & bsp->basic_edx) != bsp->basic_edx ||
            (row->ext_ecx & bsp->ext_ecx) != bsp->ext_ecx ||
            (row->ext_edx & bsp->ext_edx) != bsp->ext_edx) return StockSmpCpuRow;
        if (row->phys_bits != bsp->phys_bits) return StockSmpPhysBits;
        if (row->pat != bsp->pat) return StockSmpPatRow;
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
 *         otherwise the reason. On StockSmpHsaveStuck EFER.SVME is cleared
 *         again so a refused processor can never execute VMRUN.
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
#endif
