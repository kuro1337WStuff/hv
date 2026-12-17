/** @file Who owns a #VMEXIT taken while the nested guest runs on VMCB02.
 *
 * Role names as in nested_vmcb.h: the *host* is this hypervisor, the *guest
 * hypervisor* is its guest, the *nested guest* runs on VMCB02. Hardware
 * intercepts with the union of the guest hypervisor's VMCB12 request and the
 * host's own needs, so every exit lands in the host first; this table says
 * whether the guest hypervisor asked for it (reflect it into VMCB12) or the
 * host must deal with it itself. Pure: no memory outside its arguments.
 * AMD64 APM Vol. 2 (24593 r3.46) Appendix B (intercept vectors), Appendix C
 * (EXITCODEs), §15.10 (IOPM), §15.11 (MSRPM).
 */
#ifndef HV_NESTED_REFLECT_H
#define HV_NESTED_REFLECT_H
#include <stdint.h>

typedef enum {
    NESTED_OWNER_REFLECT=1,      /**< VMCB12 intercepts it: copy the exit into VMCB12 */
    NESTED_OWNER_HOST_EVENT,     /**< 60h–63h INTR/NMI/SMI/INIT: physical events are the host's */
    NESTED_OWNER_NPF,            /**< 400h: the host inspects its composed table first */
    NESTED_OWNER_HOST_REINJECT,  /**< exception only the host intercepts: give it back to the nested guest */
    NESTED_OWNER_HOST_POLICY,    /**< intercepted only by the host's own plan: the host loop decides */
    NESTED_OWNER_STOP_INVALID,   /**< VMEXIT_INVALID on VMCB02: the host's own composition error */
    NESTED_OWNER_STOP_SVM_INSN,  /**< SVM instruction or INVLPGA of the nested guest without a VMCB12 intercept */
    NESTED_OWNER_STOP_SHUTDOWN,  /**< nested-guest shutdown the guest hypervisor did not intercept */
    NESTED_OWNER_STOP_UNKNOWN    /**< EXITCODE without an intercept bit (AVIC, VMGEXIT, PML, undefined) */
} NestedOwner;

/** Map an EXITCODE to its intercept bit (Appendix B vector, Appendix C code).
 * @param exitcode  VMCB EXITCODE.
 * @param word      out: index 0..5 of the intercept dword (VMCB 000h + 4*word).
 * @param bit       out: bit number in that dword.
 * @return 1 when the code is produced by an intercept bit; 0 for codes that
 *         are not (NPF 400h, AVIC 401h/402h, VMGEXIT 403h, PML 407h, INVALID,
 *         undefined). Outputs are unchanged on 0. */
static inline int nested_exit_intercept(uint64_t exitcode, unsigned *word, unsigned *bit)
{
    if (exitcode<0x20) { *word=0; *bit=(unsigned)exitcode; return 1; }        /* CR read, CR write */
    if (exitcode<0x40) { *word=1; *bit=(unsigned)exitcode-0x20; return 1; }   /* DR read, DR write */
    if (exitcode<0x60) { *word=2; *bit=(unsigned)exitcode-0x40; return 1; }   /* exception vector */
    if (exitcode<0x80) { *word=3; *bit=(unsigned)exitcode-0x60; return 1; }   /* INTR .. SHUTDOWN */
    if (exitcode<0xa0) { *word=4; *bit=(unsigned)exitcode-0x80; return 1; }   /* VMRUN .. CR15 write trap */
    if (exitcode<=0xa6) { *word=5; *bit=(unsigned)exitcode-0xa0; return 1; }  /* INVLPGB .. IDLE_HLT */
    return 0;
}

/** MSR permission-map lookup (APM §15.11): two bits per MSR, read then
 * write, in three 2 KiB vectors for MSRs 0000_0000h–0000_1FFFh,
 * C000_0000h–C000_1FFFh and C001_0000h–C001_1FFFh. An MSR outside the three
 * ranges always intercepts.
 * @param msrpm  8 KiB map image (host pointer to a private snapshot).
 * @param msr    MSR number (the nested guest's ECX).
 * @param write  0 RDMSR, nonzero WRMSR (EXITINFO1 bit 0).
 * @return nonzero when the access is intercepted by this map. */
static inline int nested_msrpm_intercepts(const uint8_t *msrpm, uint32_t msr, int write)
{
    uint32_t base;
    if (msr<=0x1fffu) base=0;
    else if (msr>=0xc0000000u && msr<=0xc0001fffu) base=0x800;
    else if (msr>=0xc0010000u && msr<=0xc0011fffu) base=0x1000;
    else return 1;
    const uint32_t n=(msr&0x1fffu)*2u+(write?1u:0u);
    return (msrpm[base+n/8]>>(n&7))&1;
}

/** I/O permission-map lookup (APM §15.10): one bit per port; an access is
 * intercepted when the bit of any port it touches is set.
 * @param iopm   12 KiB map image (host pointer to a private snapshot).
 * @param info1  EXITINFO1 of the IOIO exit: port in bits 31:16, operand size
 *               one-hot in bits 4 (8), 5 (16), 6 (32).
 * @return nonzero when the access is intercepted by this map. */
static inline int nested_iopm_intercepts(const uint8_t *iopm, uint64_t info1)
{
    const uint32_t port=(uint32_t)(info1>>16)&0xffffu;
    const uint32_t bytes=(info1&0x40)?4u:(info1&0x20)?2u:1u;
    for (uint32_t p=port;p<port+bytes;++p)      /* p <= 0x10002: inside the 12 KiB map */
        if ((iopm[p/8]>>(p&7))&1) return 1;
    return 0;
}

/** Decide the owner of one exit from the nested guest.
 *
 * @param exitcode    VMCB02 EXITCODE.
 * @param info1       VMCB02 EXITINFO1 (used for IOIO and MSR only).
 * @param intercepts  the six VMCB12 intercept dwords (000h..014h) as
 *                    snapshotted at the emulated VMRUN.
 * @param msrpm12     private snapshot of the guest hypervisor's MSRPM, or
 *                    NULL when VMCB12 had MSR_PROT clear.
 * @param iopm12      private snapshot of its IOPM, or NULL when IOIO_PROT clear.
 * @param msr         nested guest's ECX at the exit (used for 7Ch only).
 * @return the owner. Fixed precedence: VMEXIT_INVALID and physical events
 *         are never reflected, whatever VMCB12 asks; a nested page fault is
 *         always inspected by the host first; otherwise the VMCB12 bit (and
 *         for 7Bh/7Ch the map bit) decides, and without it the host owns the
 *         exit. No VMCB12 content can turn a host-owned stop into a resume.
 */
static inline NestedOwner nested_exit_owner(uint64_t exitcode, uint64_t info1,
                                            const uint32_t intercepts[6],
                                            const uint8_t *msrpm12, const uint8_t *iopm12,
                                            uint32_t msr)
{
    unsigned word, bit;
    if (exitcode==~0ull) return NESTED_OWNER_STOP_INVALID;
    if (exitcode>=0x60 && exitcode<=0x63) return NESTED_OWNER_HOST_EVENT;
    if (exitcode==0x400) return NESTED_OWNER_NPF;
    if (!nested_exit_intercept(exitcode,&word,&bit)) return NESTED_OWNER_STOP_UNKNOWN;
    int wanted=(intercepts[word]>>bit)&1;
    if (wanted && exitcode==0x7b) wanted=iopm12 && nested_iopm_intercepts(iopm12,info1);
    if (wanted && exitcode==0x7c) wanted=msrpm12 && nested_msrpm_intercepts(msrpm12,msr,(int)(info1&1));
    if (wanted) return NESTED_OWNER_REFLECT;
    if (exitcode>=0x40 && exitcode<0x60) return NESTED_OWNER_HOST_REINJECT;
    /* Their operands are in the guest hypervisor's physical and ASID space. */
    if (exitcode==0x7a || exitcode==0x80 || (exitcode>=0x82 && exitcode<=0x86)) return NESTED_OWNER_STOP_SVM_INSN;
    if (exitcode==0x7f) return NESTED_OWNER_STOP_SHUTDOWN;
    return NESTED_OWNER_HOST_POLICY;
}
#endif
