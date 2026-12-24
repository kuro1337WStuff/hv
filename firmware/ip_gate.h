/** @file The check before every VMRUN of the in-place hypervisor.
 *
 * Each rule here is one whose breach does not end in VMEXIT_INVALID with a clue
 * but in a machine that hangs, or in a guest that runs outside our control. Page
 * numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Interrupts belong to the guest. With V_INTR_MASKING = 0 "EFLAGS.IF controls both
 * virtual and physical interrupts", and a write of CR8 reaches the APIC's TPR
 * (pp. 1017-1018). With 1 the host's IF at VMRUN would decide, which is 0 here: no
 * timer interrupt would ever arrive.
 *
 * With several processors two events exit all the same: an NMI, by which one processor
 * takes another out of the guest, and #SX, which an INIT turns into (p. 1050). Without
 * either a processor would stay in the guest, or leave the hypervisor.
 *
 * Two kinds of entry may intercept INTR: the one that resumes a hit of a hidden breakpoint
 * with RF = 1 (ip_debug.h), and those of a processor that listens to the serial port
 * (ip_listen.h). The interrupt stays pending (p. 992) and gets in at the next entry. The
 * second kind also has a virtual interrupt pending in turn, which must never reach the guest:
 * only with its intercept.
 *
 * Pure. Host test: lab/tests/ip_gate_test.c. */
#ifndef HV_IP_GATE_H
#define HV_IP_GATE_H
#include <stdint.h>

/** Offsets in the VMCB (Tables B-1 and B-2, pp. 1241-1249). */
enum {
    IpVmcbExceptions = 0x008, IpVmcbVector3 = 0x00c, IpVmcbVector4 = 0x010, IpVmcbAsid = 0x058, IpVmcbInterrupt = 0x060,
    IpVmcbNested = 0x090, IpVmcbGuestEfer = 0x4d0
};
enum {
    IpV2Sx = 1u << 30,    /* exception vector 30 */
    IpV3Interrupts = 0xf, /* INTR, NMI, SMI, INIT (p. 1241) */
    IpV3Intr = 1u << 0,
    IpV3Nmi = 1u << 1,
    IpV3Vintr = 1u << 4,  /* the virtual interrupt (p. 1241) */
    IpV3Msr = 1u << 28,   /* shutdown is bit 31 */
    IpV4Vmrun = 1u << 0,
    IpIntVirq = 1u << 8, IpIntIgnoreTpr = 1u << 20, IpIntMasking = 1u << 24, /* p. 1244 */
    IpEferNxe = 1u << 11, IpEferSvme = 1u << 12
};

/** What a processor that listens to the serial port waits for: ip_listen.h. */
typedef enum {
    IpListenNo,
    IpListenIntr, /**< the guest's next interrupt, which exits */
    IpListenReady /**< that the guest has taken it: a virtual one is pending and exits */
} IpListen;

static inline uint32_t ip_vmcb32(const uint8_t *vmcb, unsigned at) { return *(const volatile uint32_t *)(vmcb + at); }

/** May this VMCB be entered?
 * @param vmcb      the VMCB, 4 KiB; only read.
 * @param host_efer EFER of the processor that will execute VMRUN. NXE has to be set
 *                  there: the host's own page tables and the nested ones, which are
 *                  walked in the host's paging mode (p. 1035), carry NX bits.
 * @param several   the machine has more than one processor.
 * @param resumes   this entry resumes a hit of a hidden breakpoint. INTR may be
 *                  intercepted then, if the guest has RF = 1 and IF = 1.
 * @param listens   what the processor listens for. IpListenIntr needs the intercept of INTR,
 *                  IpListenReady the virtual interrupt with its intercept.
 * @return NULL, or the name of the first rule that is broken:
 *   "ENTRY INTR MASKING", "ENTRY VIRTUAL INTERRUPT" (one is pending that would get into the
 *   guest, or that nobody waits for), "ENTRY INTERRUPT CONTROL" (any other bit of 060h above
 *   V_TPR: virtual GIF, virtual NMI, AVIC; p. 1244; or one that IpListenReady needs is
 *   missing), "ENTRY INTERRUPT INTERCEPT" (an INTR, SMI, INIT or virtual interrupt would
 *   exit, or an NMI on a single processor, and nobody here takes it; or an NMI would not,
 *   with several, or what the processor listens for would not), "ENTRY SX
 *   INTERCEPT" (with several), "ENTRY MSR INTERCEPT", "ENTRY SHUTDOWN INTERCEPT",
 *   "ENTRY VMRUN INTERCEPT", "ENTRY ASID", "ENTRY SVME" (p. 989), "ENTRY NESTED
 *   PAGING", "ENTRY HOST NXE". */
static inline const char *ip_entry_gate(const uint8_t *vmcb, uint64_t host_efer, int several, int resumes, IpListen listens)
{
    const uint32_t interrupt = ip_vmcb32(vmcb, IpVmcbInterrupt), vector3 = ip_vmcb32(vmcb, IpVmcbVector3);
    const uint32_t flags = ip_vmcb32(vmcb, 0x570);
    const uint32_t may = listens == IpListenNo && resumes && (flags >> 16 & 1) && (flags >> 9 & 1) ? IpV3Intr : 0;
    const uint32_t control = listens == IpListenReady ? IpIntVirq | IpIntIgnoreTpr : 0;
    const uint32_t exits = (several ? (uint32_t)IpV3Nmi : 0) |
                           (listens == IpListenIntr ? IpV3Intr : listens == IpListenReady ? IpV3Vintr : 0);
    if (interrupt & IpIntMasking) return "ENTRY INTR MASKING";
    if ((interrupt & IpIntVirq) && (listens != IpListenReady || !(vector3 & IpV3Vintr))) return "ENTRY VIRTUAL INTERRUPT";
    if ((interrupt & ~0xffu) != control || ip_vmcb32(vmcb, IpVmcbInterrupt + 4)) return "ENTRY INTERRUPT CONTROL";
    if ((vector3 & (IpV3Interrupts | IpV3Vintr) & ~may) != exits) return "ENTRY INTERRUPT INTERCEPT";
    if (several && !(ip_vmcb32(vmcb, IpVmcbExceptions) & IpV2Sx)) return "ENTRY SX INTERCEPT";
    if (!(vector3 & IpV3Msr)) return "ENTRY MSR INTERCEPT";
    if (!(vector3 >> 31)) return "ENTRY SHUTDOWN INTERCEPT";
    if (!(ip_vmcb32(vmcb, IpVmcbVector4) & IpV4Vmrun)) return "ENTRY VMRUN INTERCEPT";
    if (!ip_vmcb32(vmcb, IpVmcbAsid)) return "ENTRY ASID";
    if (!(ip_vmcb32(vmcb, IpVmcbGuestEfer) & IpEferSvme)) return "ENTRY SVME";
    if (!(ip_vmcb32(vmcb, IpVmcbNested) & 1)) return "ENTRY NESTED PAGING";
    if (!(host_efer & IpEferNxe)) return "ENTRY HOST NXE";
    return 0;
}
#endif
