/** @file May the in-place hypervisor take this processor, and which VMCB fields do the
 * features need that its guest sees in the machine's own CPUID?
 *
 * Only the hypervisor's needs refuse. PAT, TSC_AUX, DebugCtl, the LBR stack, the MTRRs
 * and XCR0 belong to the guest and are not looked at.
 *
 * Page numbers are physical pages of the APM volumes 1-5 PDF (24593 r3.46, 24594
 * r3.39). Pure: CPUID and RDMSR come from the caller. NULL is success, everything else
 * the name of the refusal. Host test: lab/tests/ip_admit_test.c. */
#ifndef HV_IP_ADMIT_H
#define HV_IP_ADMIT_H
#include <stdint.h>
#include "ip_state.h"        /* ip_vmcb_put64 */
#include "stock_smp_admit.h" /* StockSmpCpuOps */

/** What the admission found. */
typedef struct {
    uint32_t svm_ecx, svm_edx; /**< Fn8000_000A, for the log */
    uint64_t spec_ctrl;        /**< MSR 48h as the firmware left it; 0 without `guest_spec_ctrl` */
    uint8_t guest_spec_ctrl;   /**< VMRUN loads the guest's SPEC_CTRL from the VMCB */
    uint8_t invlpgb;           /**< INVLPGB and TLBSYNC have to be enabled in the VMCB */
    uint8_t larger_rap;        /**< the return address predictor's size is in the VMCB */
    uint8_t unlocked;          /**< for ip_exit_svm(): STGI and SKINIT work without SVME */
} IpAdmit;

/** Fn8000_000A bits that the manual names (pp. 1986-1988), and EDX[31], which PPR 57896
 * Rev. 3.00 p. 101 names, for Family 1Ah Model 44h B0 only: a report about the shutdown
 * intercept. That another processor means the same by it is assumed. EDX[11]: observed on
 * family 1Ah model 44h stepping 0, meaning not published (reserved on p. 1988 and on
 * PPR p. 101), nothing switched on for it. Any other bit outside may
 * promise the guest something that a VMCB field we do not know has to switch on. */
#define IP_SVM_ECX_KNOWN UINT32_C(0x0000007f)
#define IP_SVM_EDX_KNOWN UINT32_C(0xffbfbdff)

/** Read-only check of the processor this runs on.
 * VM_CR is read only after CPUID has shown SVM, as on p. 985.
 * @param out written on success only.
 * @return NULL; "ADMIT NOT AMD"; "ADMIT NO SVM"; "ADMIT SVM DISABLED": VM_CR.SVMDIS;
 *         "ADMIT NO NESTED PAGING"; "ADMIT NO NEXT RIP"; "ADMIT NO ASID": fewer than
 *         two; "ADMIT NO NX"; "ADMIT UNKNOWN SVM FEATURE": a bit outside the two masks. */
static inline const char *ip_admit(const StockSmpCpuOps *ops, IpAdmit *out)
{
    uint32_t r[4];
    IpAdmit a = {0};
    ops->cpuid(ops->ctx, 0, 0, r);
    if (r[1] != 0x68747541u || r[3] != 0x69746e65u || r[2] != 0x444d4163u) return "ADMIT NOT AMD";
    ops->cpuid(ops->ctx, 0x80000000u, 0, r);
    const uint32_t extended = r[0];
    if (extended < 0x8000000au) return "ADMIT NO SVM";
    ops->cpuid(ops->ctx, 0x80000001u, 0, r);
    if (!(r[2] >> 2 & 1)) return "ADMIT NO SVM";
    if (!(r[3] >> 20 & 1)) return "ADMIT NO NX";
    const uint32_t skinit = r[2] >> 12 & 1;
    if (ops->rdmsr(ops->ctx, STOCK_SMP_MSR_VM_CR) & STOCK_SMP_VM_CR_SVMDIS) return "ADMIT SVM DISABLED";
    ops->cpuid(ops->ctx, 0x8000000au, 0, r);
    a.svm_ecx = r[2];
    a.svm_edx = r[3];
    if (!(a.svm_edx & 1)) return "ADMIT NO NESTED PAGING";
    if (!(a.svm_edx >> 3 & 1)) return "ADMIT NO NEXT RIP";
    if (r[1] < 2) return "ADMIT NO ASID";
    if ((a.svm_ecx & ~IP_SVM_ECX_KNOWN) || (a.svm_edx & ~IP_SVM_EDX_KNOWN)) return "ADMIT UNKNOWN SVM FEATURE";
    a.unlocked = (uint8_t)(skinit | (a.svm_edx >> 2 & 1));
    ops->cpuid(ops->ctx, 0x80000008u, 0, r);
    a.invlpgb = (uint8_t)(r[1] >> 3 & a.svm_edx >> 24 & 1);
    if (extended >= 0x80000021u) {
        ops->cpuid(ops->ctx, 0x80000021u, 0, r);
        a.larger_rap = (uint8_t)(r[0] >> 24 & 1);
    }
    a.guest_spec_ctrl = (uint8_t)(a.svm_edx >> 20 & 1);
    if (a.guest_spec_ctrl) a.spec_ctrl = ops->rdmsr(ops->ctx, 0x48);
    *out = a;
    return 0;
}

/** What it takes besides when the machine has several processors: the messages between them
 * have to be seen. In xAPIC mode one is a store to the APIC's page, which is read-only in
 * the nested map then, and its value is only in the instruction bytes that the decode
 * assists save (EDX[7], p. 1988; ip_apic_store.h). In x2APIC mode it is a WRMSR.
 * @param apic_base MSR 1Bh: AE is bit 11, EXTD bit 10 (p. 1124).
 * @return NULL; "ADMIT APIC OFF": the hypervisor could not send a message either;
 *         "ADMIT NO DECODE ASSISTS". */
static inline const char *ip_admit_several(const IpAdmit *a, uint64_t apic_base)
{
    if (!(apic_base >> 11 & 1)) return "ADMIT APIC OFF";
    return (apic_base >> 10 & 1) || (a->svm_edx >> 7 & 1) ? 0 : "ADMIT NO DECODE ASSISTS";
}

/** The table from CPUID bit to VMCB field. Call after ip_state_controls(), which writes
 * the quadwords at 058h and 090h whole.
 *
 * | the guest sees                | here                         | page       |
 * |-------------------------------|------------------------------|------------|
 * | Fn8000_0008_EBX[3] INVLPGB    | 090h bit 7, with EDX[24]     | 1245, 1725 |
 * | Fn8000_0021_EAX[24] ERAPS     | 058h bit 40                  | 1116, 1244 |
 * | SPEC_CTRL, with EDX[20]       | 6E0h, the firmware's value   | 1116, 1250 |
 *
 * INVLPGB without EDX[24] needs nothing. It wants the same ASID for this guest on every
 * processor (p. 1725), and ip_state_controls() gives all of them the same.
 *
 * With `guest_spec_ctrl` the processor works with the OR of the host's and the guest's
 * SPEC_CTRL (p. 1116): the caller writes 0 to the host's before the first VMRUN, or the
 * guest could not clear a bit that the firmware had set. */
static inline void ip_admit_vmcb(uint8_t *vmcb, const IpAdmit *a)
{
    if (a->invlpgb) vmcb[0x090] |= 0x80;
    if (a->larger_rap) vmcb[0x05d] |= 1;
    if (a->guest_spec_ctrl) ip_vmcb_put64(vmcb, 0x6e0, a->spec_ctrl);
}
#endif
