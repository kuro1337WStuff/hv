/** @file How an exit of the in-place hypervisor ends: the instruction counts as
 * executed, or it raises a fault in the guest. And what the SVM instructions answer.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Pure: reads and writes the VMCB only. NULL is success, everything else the name of a
 * stop with nothing changed. Host test: lab/tests/ip_exit_test.c. */
#ifndef HV_IP_EXIT_H
#define HV_IP_EXIT_H
#include "ip_gate.h"  /* ip_vmcb32 */
#include "ip_state.h" /* ip_vmcb_put32, ip_vmcb_put64 */

/** EVENTINJ: vector in 7:0, type 3 (exception) in 10:8, error code valid in 11, valid
 * in 31, error code in 63:32 (p. 1017). */
#define IP_EVENT_DB UINT64_C(0x80000301)
#define IP_EVENT_UD UINT64_C(0x80000306)
#define IP_EVENT_GP0 UINT64_C(0x80000b0d)

static inline uint64_t ip_vmcb64(const uint8_t *vmcb, unsigned at) { return *(const volatile uint64_t *)(vmcb + at); }

/** Call first after every #VMEXIT: what the last entry asked for once must not be asked
 * for again. Clears EVENTINJ (0A8h) and TLB_CONTROL (05Ch), which VMRUN "reads, but does
 * not change" (p. 1014). TLB_CONTROL is one byte: ALLOW_LARGER_RAP, the bit behind it
 * (p. 1244), stays. */
static inline void ip_exit_begin(uint8_t *vmcb)
{
    ip_vmcb_put64(vmcb, 0x0a8, 0);
    *(volatile uint8_t *)(vmcb + 0x05c) = 0;
}

/** End the instruction as one that has executed.
 *
 * RIP moves on; the interrupt shadow covered this one instruction (p. 1019); RF is
 * cleared after every instruction that executes successfully (p. 517); with TF a #DB
 * follows, with DR6.BS set and DR7.GD clear (pp. 871-872).
 * @param next RIP behind the instruction: nRIP (0C8h), or EXITINFO2 for a port (p. 1001).
 *             Outside 64-bit code only its low 32 bits count.
 * @param btf  DebugCtl.BTF of the guest: then only control transfers trap, and no
 *             instruction that is completed here is one.
 * @return NULL; "EXIT NEXT RIP": not 1 to 15 bytes behind RIP; "EXIT DURING DELIVERY":
 *         EXITINTINFO is valid (p. 994), so the exit interrupted an event. */
static inline const char *ip_exit_done(uint8_t *vmcb, uint64_t next, int btf)
{
    /* EFER.LMA and CS.L: attribute bit 9 at 412h (pp. 988, 1247). */
    const int code64 = (ip_vmcb32(vmcb, 0x4d0) >> 10 & 1) && (ip_vmcb32(vmcb, 0x410) >> 25 & 1);
    const uint64_t rip = ip_vmcb64(vmcb, 0x578), flags = ip_vmcb64(vmcb, 0x570);
    const uint64_t bytes = code64 ? next - rip : (uint32_t)(next - rip);
    if (ip_vmcb32(vmcb, 0x088) >> 31) return "EXIT DURING DELIVERY";
    if (!bytes || bytes > 15) return "EXIT NEXT RIP";
    ip_vmcb_put64(vmcb, 0x578, code64 ? next : (uint32_t)next);
    ip_vmcb_put64(vmcb, 0x570, flags & ~UINT64_C(0x10000));
    ip_vmcb_put32(vmcb, 0x068, ip_vmcb32(vmcb, 0x068) & ~1u);
    if ((flags >> 8 & 1) && !btf) {
        ip_vmcb_put64(vmcb, 0x568, (ip_vmcb64(vmcb, 0x568) & ~UINT64_C(0xf)) | 1u << 14);
        ip_vmcb_put64(vmcb, 0x560, ip_vmcb64(vmcb, 0x560) & ~UINT64_C(0x2000));
        ip_vmcb_put64(vmcb, 0x0a8, IP_EVENT_DB);
    }
    return 0;
}

/** Raise a fault at the instruction. RIP, flags and shadow stay as they were saved.
 * @param event IP_EVENT_UD or IP_EVENT_GP0. */
static inline const char *ip_exit_fault(uint8_t *vmcb, uint64_t event)
{
    if (ip_vmcb32(vmcb, 0x088) >> 31) return "EXIT DURING DELIVERY";
    ip_vmcb_put64(vmcb, 0x0a8, event);
    return 0;
}

typedef enum {
    IpSvmNone,  /**< not an exit of an SVM instruction that is answered here */
    IpSvmUd,    /**< #UD, as with SVM switched off */
    IpSvmNop,   /**< completes without effect */
    IpSvmSkinit /**< the caller prints a line, then #UD: it would run on this machine */
} IpSvmAnswer;

/** The answer for a guest that sees SVM switched off by its firmware. SKINIT and STGI can
 * be used if EFER.SVME is 1 or CPUID shows SKINIT, and are #UD otherwise (p. 984); with
 * SVM-Lock they run with EFER.SVME = 0 too (p. 1073). The other five are #UD (p. 984).
 * @param code     EXITCODE (pp. 1263-1264). VMMCALL (81h) is not answered here.
 * @param unlocked CPUID Fn8000_0001_ECX[12] SKINIT or Fn8000_000A_EDX[2] SVML. */
static inline IpSvmAnswer ip_exit_svm(uint64_t code, int unlocked)
{
    switch (code) {
    case 0x7a: case 0x80: case 0x82: case 0x83: case 0x85: return IpSvmUd;
    case 0x84: return unlocked ? IpSvmNop : IpSvmUd;
    case 0x86: return unlocked ? IpSvmSkinit : IpSvmUd;
    default: return IpSvmNone;
    }
}
#endif
