/** @file VMCB12 validation, VMCB12 -> VMCB02 composition and #VMEXIT copy-back
 * for a guest that runs its own SVM guest.
 *
 * Role names (as in the AMD figure set; the rest of this code base names the
 * levels one step lower): the *host* is this hypervisor, the *guest
 * hypervisor* is its guest, the *nested guest* is the guest's guest.
 *   VMCB01  the host's VMCB that runs the guest hypervisor (host-physical).
 *   VMCB12  the guest hypervisor's VMCB for its nested guest: ordinary guest
 *           memory named by a guest-physical address; hardware never runs it.
 *   VMCB02  the host's private VMCB that hardware runs for the nested guest.
 *
 * Everything here is pure: it reads and writes the byte images it is given
 * and performs no privileged instruction, port or MSR access. Callers resolve
 * every guest-physical address through their checked accessor first and pass
 * host pointers. AMD64 APM Vol. 2 (24593 r3.46) §15.5.1, §15.5.2, §15.6,
 * §15.16, §15.20, §15.25.3–4, Appendix B (offsets), Appendix C (EXITCODEs).
 */
#ifndef HV_NESTED_VMCB_H
#define HV_NESTED_VMCB_H
#include <stddef.h>
#include <stdint.h>
#include "vmcb_exceptions.h"
#ifdef _MSC_VER
#include <intrin.h>
/* Freestanding firmware has no C library: use the string intrinsics. */
#define NESTED_COPY(d,s,n) __movsb((unsigned char *)(d),(const unsigned char *)(s),(size_t)(n))
#define NESTED_ZERO(d,n)   __stosb((unsigned char *)(d),0,(size_t)(n))
#else
#include <string.h>
#define NESTED_COPY(d,s,n) memcpy((d),(s),(size_t)(n))
#define NESTED_ZERO(d,n)   memset((d),0,(size_t)(n))
#endif

/** Byte offsets from the VMCB page base (APM Vol. 2 Appendix B, Tables B-1
 * and B-2; the state-save area starts at 400h). */
enum {
    NV_INTERCEPT_CR=0x000, NV_INTERCEPT_DR=0x004, NV_INTERCEPT_EXC=0x008,
    NV_INTERCEPT_3=0x00c, NV_INTERCEPT_4=0x010, NV_INTERCEPT_5=0x014,
    NV_IOPM_PA=0x040, NV_MSRPM_PA=0x048, NV_TSC_OFFSET=0x050, NV_ASID=0x058,
    NV_TLB_CONTROL=0x05c, NV_INT_CTL=0x060, NV_INT_SHADOW=0x068,
    NV_EXITCODE=0x070, NV_EXITINFO1=0x078, NV_EXITINFO2=0x080, NV_EXITINTINFO=0x088,
    NV_NP=0x090, NV_EVENTINJ=0x0a8, NV_NCR3=0x0b0, NV_VIRT_EXT=0x0b8,
    NV_CLEAN=0x0c0, NV_NRIP=0x0c8,
    NV_ES=0x400, NV_CS=0x410, NV_SS=0x420, NV_DS=0x430, NV_FS=0x440, NV_GS=0x450,
    NV_GDTR=0x460, NV_LDTR=0x470, NV_IDTR=0x480, NV_TR=0x490,
    NV_CPL=0x4cb, NV_EFER=0x4d0, NV_CR4=0x548, NV_CR3=0x550, NV_CR0=0x558,
    NV_DR7=0x560, NV_DR6=0x568, NV_RFLAGS=0x570, NV_RIP=0x578, NV_RSP=0x5d8,
    NV_RAX=0x5f8, NV_STAR=0x600, NV_KERNEL_GS_BASE=0x620, NV_SYSENTER_CS=0x628,
    NV_CR2=0x640, NV_G_PAT=0x668,
    NV_PAGE=4096, NV_MSRPM_BYTES=2*4096, NV_IOPM_BYTES=3*4096
};

/* Intercept bits used by name (Appendix B, vectors 3 and 4). */
#define NV_I3_INTR      (1u<<0)
#define NV_I3_NMI       (1u<<1)
#define NV_I3_SMI       (1u<<2)
#define NV_I3_INIT      (1u<<3)
#define NV_I3_INVD      (1u<<22)
#define NV_I3_INVLPGA   (1u<<26)
#define NV_I3_IOIO      (1u<<27)
#define NV_I3_MSR       (1u<<28)
#define NV_I3_FERR      (1u<<30)
#define NV_I3_SHUTDOWN  (1u<<31)
#define NV_I4_VMRUN     (1u<<0)
#define NV_I4_VMLOAD    (1u<<2)
#define NV_I4_VMSAVE    (1u<<3)
#define NV_I4_STGI      (1u<<4)
#define NV_I4_CLGI      (1u<<5)
#define NV_I4_SKINIT    (1u<<6)
#define NV_I4_MONITOR   (1u<<10)
#define NV_I4_MWAIT     (1u<<11)
#define NV_I4_MWAIT_ARMED (1u<<12)
#define NV_I4_XSETBV    (1u<<13)

/** Intercepts the host needs in VMCB02 whatever VMCB12 and the host's own
 * plan for the guest hypervisor say. Physical events and shutdown belong to
 * the host; an SVM instruction, INVLPGA or XSETBV executed natively by the
 * nested guest would act on host-physical addresses, physical ASIDs or the
 * host's XCR0; INVD would discard dirty cache lines of host memory;
 * MONITOR/MWAIT would park the only processor without a wake source; an
 * endless #DB or #AC delivery loop never reaches an instruction boundary,
 * so the host would never get the processor back; the permission maps must
 * be the host's merged copies. */
#define NV_MANDATORY_EXC ((1u<<1)|(1u<<17))
#define NV_MANDATORY_3 (NV_I3_INTR|NV_I3_NMI|NV_I3_SMI|NV_I3_INIT|NV_I3_INVD|NV_I3_INVLPGA| \
                        NV_I3_IOIO|NV_I3_MSR|NV_I3_FERR|NV_I3_SHUTDOWN)
#define NV_MANDATORY_4 (NV_I4_VMRUN|NV_I4_VMLOAD|NV_I4_VMSAVE|NV_I4_STGI|NV_I4_CLGI| \
                        NV_I4_SKINIT|NV_I4_MONITOR|NV_I4_MWAIT|NV_I4_MWAIT_ARMED|NV_I4_XSETBV)

#define NV_EFER_SVME   (1ull<<12)
#define NV_EFER_LME    (1ull<<8)
#define NV_EFER_LMA    (1ull<<10)
#define NV_EFER_NXE    (1ull<<11)
#define NV_CR0_PE      (1ull<<0)
#define NV_CR0_NW      (1ull<<29)
#define NV_CR0_CD      (1ull<<30)
#define NV_CR0_PG      (1ull<<31)
#define NV_CR4_PAE     (1ull<<5)
#define NV_INT_V_IRQ        (1ull<<8)
#define NV_INT_V_INTR_MASKING (1ull<<24)
#define NV_EXIT_INVALID (~0ull)

static inline uint16_t nv_r16(const uint8_t *p, unsigned off) { return *(const uint16_t *)(p+off); }
static inline uint32_t nv_r32(const uint8_t *p, unsigned off) { return *(const uint32_t *)(p+off); }
static inline uint64_t nv_r64(const uint8_t *p, unsigned off) { return *(const uint64_t *)(p+off); }
static inline void nv_w8(uint8_t *p, unsigned off, uint8_t v) { p[off]=v; }
static inline void nv_w32(uint8_t *p, unsigned off, uint32_t v) { *(uint32_t *)(p+off)=v; }
static inline void nv_w64(uint8_t *p, unsigned off, uint64_t v) { *(uint64_t *)(p+off)=v; }

/** What the host offers the guest hypervisor. Filled once from the host's
 * CPUID at run time (never assumed) and constant afterwards. */
typedef struct {
    uint8_t guest_pa_bits;  /**< guest hypervisor's physical-address width (bits), 12..52 */
    uint8_t flush_by_asid;  /**< host CPUID Fn8000_000A_EDX[6]: TLB_CONTROL 03h usable */
    uint8_t page1gb;        /**< guest hypervisor sees CPUID Fn8000_0001_EDX[26] */
    uint8_t reserved;
    uint32_t asid02;        /**< physical ASID of VMCB02: nonzero, not VMCB01's, below host NASID */
    uint32_t guest_nasid;   /**< value reported in guest CPUID Fn8000_000A_EBX */
    uint64_t efer_valid;    /**< EFER bits a VMCB12 may carry (must include SVME) */
    uint64_t cr4_valid;     /**< CR4 bits a VMCB12 may carry */
} NestedCaps;

/** Result of the VMRUN consistency checks. The numeric values are stable:
 * they appear in serial markers and in the host test. */
typedef enum {
    NV_OK=0,
    NV_BAD_EFER_SVME=1,       /**< EFER.SVME is zero */
    NV_BAD_CR0_CD_NW=2,       /**< CR0.CD = 0 and CR0.NW = 1 */
    NV_BAD_CR0_HIGH=3,        /**< CR0[63:32] not zero */
    NV_BAD_CR3_MBZ=4,         /**< long-mode paging and CR3 bit at or above the PA width */
    NV_BAD_CR4_MBZ=5,         /**< CR4 bit outside NestedCaps.cr4_valid */
    NV_BAD_DR6_HIGH=6,        /**< DR6[63:32] not zero */
    NV_BAD_DR7_HIGH=7,        /**< DR7[63:32] not zero */
    NV_BAD_EFER_MBZ=8,        /**< EFER bit outside NestedCaps.efer_valid */
    NV_BAD_LME_PG_NO_PAE=9,   /**< EFER.LME and CR0.PG set, CR4.PAE clear */
    NV_BAD_LME_PG_NO_PE=10,   /**< EFER.LME and CR0.PG set, CR0.PE clear */
    NV_BAD_CS_L_D=11,         /**< EFER.LME, CR0.PG, CR4.PAE, CS.L and CS.D all set */
    NV_BAD_VMRUN_INTERCEPT=12,/**< VMRUN intercept bit clear */
    NV_BAD_MAP_RANGE=13,      /**< MSRPM or IOPM reaches the maximum physical address */
    NV_BAD_EVENT_INJECTION=14,/**< illegal EVENTINJ (§15.20) */
    NV_BAD_ASID_ZERO=15,      /**< ASID is zero */
    NV_BAD_NCR3_MBZ=16,       /**< NP_ENABLE and an MBZ bit of N_CR3 (§15.25.4) */
    NV_BAD_G_PAT=17,          /**< NP_ENABLE and an unsupported or reserved G_PAT field */
    NV_BAD_NP_HOST_PAGING=18, /**< NP_ENABLE while the guest hypervisor has CR0.PG = 0 (§15.25.3) */
    NV_BAD_MAP_ACCESS=19,     /**< enabled MSRPM/IOPM is not readable guest RAM (raised by the caller) */
    NV_BAD_PAE_PDPE=20,       /**< no NP_ENABLE, legacy PAE paging, reserved bit in a PDPE (raised by the caller) */
    NV_CHECK_COUNT
} NestedVmcbCheck;

/** Apply the VMRUN canonicalization-and-consistency checks of APM §15.5.1
 * (plus §15.20 event injection and §15.25.3–4 nested paging) to a VMCB12.
 *
 * @param vmcb12  private 4 KiB snapshot of the guest hypervisor's VMCB
 *                (host pointer; never the live guest page).
 * @param caps    what the host offers; `guest_pa_bits` is the "maximum
 *                supported physical address" of the checks.
 * @param host_cr0 the guest hypervisor's own CR0 at its VMRUN (the "host"
 *                CR0 of §15.25.3).
 * @return NV_OK, or the first failing check in enum order. The caller
 *         reflects any failure as #VMEXIT(VMEXIT_INVALID); nothing is
 *         modified here.
 *
 * Checks that cannot fail are absent on purpose: long mode is always
 * offered, and CR4.CET is outside `cr4_valid`, which subsumes the CET rows.
 */
static inline NestedVmcbCheck nested_vmcb12_check(const uint8_t *vmcb12, const NestedCaps *caps,
                                                 uint64_t host_cr0)
{
    const uint64_t limit=1ull<<caps->guest_pa_bits;
    const uint64_t efer=nv_r64(vmcb12,NV_EFER), cr0=nv_r64(vmcb12,NV_CR0);
    const uint64_t cr3=nv_r64(vmcb12,NV_CR3), cr4=nv_r64(vmcb12,NV_CR4);
    const uint16_t cs_attrib=nv_r16(vmcb12,NV_CS+2);
    const int long_paging=(efer&NV_EFER_LME) && (cr0&NV_CR0_PG);
    if (!(efer&NV_EFER_SVME)) return NV_BAD_EFER_SVME;
    if (!(cr0&NV_CR0_CD) && (cr0&NV_CR0_NW)) return NV_BAD_CR0_CD_NW;
    if (cr0>>32) return NV_BAD_CR0_HIGH;
    if (long_paging && (cr3&~(limit-1))) return NV_BAD_CR3_MBZ;
    if (cr4&~caps->cr4_valid) return NV_BAD_CR4_MBZ;
    if (nv_r64(vmcb12,NV_DR6)>>32) return NV_BAD_DR6_HIGH;
    if (nv_r64(vmcb12,NV_DR7)>>32) return NV_BAD_DR7_HIGH;
    if (efer&~caps->efer_valid) return NV_BAD_EFER_MBZ;
    if (long_paging && !(cr4&NV_CR4_PAE)) return NV_BAD_LME_PG_NO_PAE;
    if (long_paging && !(cr0&NV_CR0_PE)) return NV_BAD_LME_PG_NO_PE;
    if (long_paging && (cr4&NV_CR4_PAE) && (cs_attrib&0x200) && (cs_attrib&0x400)) return NV_BAD_CS_L_D;
    if (!(nv_r32(vmcb12,NV_INTERCEPT_4)&NV_I4_VMRUN)) return NV_BAD_VMRUN_INTERCEPT;
    /* §15.5.1 states the range rule without an "if enabled" qualifier. The
     * map base is used with its low 12 bits ignored (Appendix B). */
    if ((nv_r64(vmcb12,NV_MSRPM_PA)&~0xfffull)>limit-NV_MSRPM_BYTES) return NV_BAD_MAP_RANGE;
    if ((nv_r64(vmcb12,NV_IOPM_PA)&~0xfffull)>limit-NV_IOPM_BYTES) return NV_BAD_MAP_RANGE;
    const uint32_t inj=nv_r32(vmcb12,NV_EVENTINJ);
    if (inj&(1u<<31)) {
        const unsigned type=(inj>>8)&7, vector=inj&0xff;
        if (type==1 || type>=5) return NV_BAD_EVENT_INJECTION;
        if (type==3 && (vector==2 || vector>=32)) return NV_BAD_EVENT_INJECTION;
        /* §15.20's example of an event impossible for the guest mode. */
        if (type==3 && vector==5 && (efer&NV_EFER_LMA) && (cs_attrib&0x200)) return NV_BAD_EVENT_INJECTION;
    }
    if (!nv_r32(vmcb12,NV_ASID)) return NV_BAD_ASID_ZERO;
    if (nv_r64(vmcb12,NV_NP)&1) {
        if (nv_r64(vmcb12,NV_NCR3)&~(limit-1)) return NV_BAD_NCR3_MBZ;
        uint64_t pat=nv_r64(vmcb12,NV_G_PAT);
        for (unsigned i=0;i<8;++i,pat>>=8) {
            const unsigned type=(unsigned)(pat&0xff);
            if (type>7 || type==2 || type==3) return NV_BAD_G_PAT;
        }
        if (!(host_cr0&NV_CR0_PG)) return NV_BAD_NP_HOST_PAGING;
    }
    return NV_OK;
}

/** Merge one permission map for VMCB02: every bit the guest hypervisor set
 * and every bit the host's own policy for the guest hypervisor has.
 * @param dst     host-private destination, `bytes` long.
 * @param map12   host pointer to the guest hypervisor's map (already resolved
 *                through the checked accessor for all `bytes`), or NULL when
 *                VMCB12 has the corresponding PROT bit clear (then all zero).
 * @param policy  the host's map for the guest hypervisor, `bytes` long; never NULL.
 * A set bit can only come from either input; no input can clear a bit. */
static inline void nested_merge_map(uint8_t *dst, const uint8_t *map12, const uint8_t *policy,
                                    size_t bytes)
{
    for (size_t i=0;i<bytes;i+=8) {
        const uint64_t l1=map12 ? *(const volatile uint64_t *)(map12+i) : 0;
        *(volatile uint64_t *)(dst+i)=l1|*(const volatile uint64_t *)(policy+i);
    }
}

/** State that VMRUN and #VMEXIT do not switch (APM §15.5.2: FS, GS, TR, LDTR
 * with hidden state, KernelGsBase, STAR, LSTAR, CSTAR, SFMASK, SYSENTER_CS,
 * SYSENTER_ESP, SYSENTER_EIP). Copy it between two VMCB images; both are
 * host pointers to whole VMCB pages. Used for the emulated VMLOAD/VMSAVE and
 * to carry the live values across the VMCB01 <-> VMCB02 switch. */
static inline void nested_vmload_state_copy(uint8_t *dst, const uint8_t *src)
{
    NESTED_COPY(dst+NV_FS,src+NV_FS,32);
    NESTED_COPY(dst+NV_LDTR,src+NV_LDTR,16);
    NESTED_COPY(dst+NV_TR,src+NV_TR,16);
    NESTED_COPY(dst+NV_STAR,src+NV_STAR,NV_CR2-NV_STAR);
}

/** Guest-hypervisor state that VMRUN saves and #VMEXIT reloads (APM §15.5.1
 * "Saving Host State"). The host keeps it here, not at VM_HSAVE_PA. */
typedef struct {
    uint8_t es[16], cs[16], ss[16], ds[16], gdtr[16], idtr[16];
    uint64_t efer, cr0, cr3, cr4, rflags, rip, rsp, rax;
} NestedHost;

/** Record the guest hypervisor's state at its intercepted VMRUN.
 * @param vmcb01    host's VMCB for the guest hypervisor, as left by the
 *                  VMRUN intercept (#VMEXIT 80h).
 * @param next_rip  address of the instruction after VMRUN (VMCB01 nRIP). */
static inline void nested_host_save(NestedHost *h, const uint8_t *vmcb01, uint64_t next_rip)
{
    NESTED_COPY(h->es,vmcb01+NV_ES,16); NESTED_COPY(h->cs,vmcb01+NV_CS,16);
    NESTED_COPY(h->ss,vmcb01+NV_SS,16); NESTED_COPY(h->ds,vmcb01+NV_DS,16);
    NESTED_COPY(h->gdtr,vmcb01+NV_GDTR,16); NESTED_COPY(h->idtr,vmcb01+NV_IDTR,16);
    h->efer=nv_r64(vmcb01,NV_EFER); h->cr0=nv_r64(vmcb01,NV_CR0);
    h->cr3=nv_r64(vmcb01,NV_CR3); h->cr4=nv_r64(vmcb01,NV_CR4);
    h->rflags=nv_r64(vmcb01,NV_RFLAGS); h->rip=next_rip;
    h->rsp=nv_r64(vmcb01,NV_RSP); h->rax=nv_r64(vmcb01,NV_RAX);
}

/** Reload the guest hypervisor's state into VMCB01 as #VMEXIT does (APM
 * §15.6): saved registers back, CR0.PE forced 1, RFLAGS.VM and RF clear,
 * CPL 0, all DR7 breakpoints disabled, no interrupt shadow and no pending
 * event injection. CR2 and DR6 are not part of the saved host state: the
 * caller leaves the nested guest's values in place, as hardware does. */
static inline void nested_host_restore(uint8_t *vmcb01, const NestedHost *h)
{
    NESTED_COPY(vmcb01+NV_ES,h->es,16); NESTED_COPY(vmcb01+NV_CS,h->cs,16);
    NESTED_COPY(vmcb01+NV_SS,h->ss,16); NESTED_COPY(vmcb01+NV_DS,h->ds,16);
    NESTED_COPY(vmcb01+NV_GDTR,h->gdtr,16); NESTED_COPY(vmcb01+NV_IDTR,h->idtr,16);
    nv_w64(vmcb01,NV_EFER,h->efer); nv_w64(vmcb01,NV_CR0,h->cr0|NV_CR0_PE);
    nv_w64(vmcb01,NV_CR3,h->cr3); nv_w64(vmcb01,NV_CR4,h->cr4);
    nv_w64(vmcb01,NV_RFLAGS,h->rflags&~((1ull<<16)|(1ull<<17)));
    nv_w64(vmcb01,NV_RIP,h->rip); nv_w64(vmcb01,NV_RSP,h->rsp); nv_w64(vmcb01,NV_RAX,h->rax);
    nv_w8(vmcb01,NV_CPL,0);
    nv_w64(vmcb01,NV_DR7,0x400);
    nv_w64(vmcb01,NV_INT_SHADOW,0);
    nv_w64(vmcb01,NV_EVENTINJ,0);
}

/** Build VMCB02 from a validated VMCB12 snapshot and the host's own VMCB01.
 *
 * Field rules (APM Appendix B offsets):
 *  - intercept words 000h–014h: VMCB12 OR VMCB01 OR mandatory (NV_MANDATORY_EXC,
 *    NV_MANDATORY_3, NV_MANDATORY_4; OR only, so a guest-hypervisor bit can
 *    never clear a host bit), without the undefined exception intercepts 2
 *    and 9 (vmcb_exceptions.h); CR8 read/write added
 *    when VMCB12 has V_INTR_MASKING = 0, because VMCB02 always runs with
 *    V_INTR_MASKING = 1 and the nested guest must not reach the physical TPR.
 *  - IOPM/MSRPM bases: the host's merged private maps (see nested_merge_map).
 *  - TSC_OFFSET: VMCB01 + VMCB12 (mod 2^64).
 *  - ASID: `caps->asid02`; TLB_CONTROL: 03h (FlushByAsid) or 01h when
 *    `flush`, else 0.
 *  - 060h: V_TPR, V_IRQ, V_INTR_PRIO, V_IGN_TPR, V_INTR_VECTOR from VMCB12;
 *    V_INTR_MASKING = 1; VGIF, vNMI, AVIC bits 0.
 *  - INTERRUPT_SHADOW, EVENTINJ, nRIP: VMCB12's.
 *  - 090h: NP_ENABLE only. N_CR3: `npt02_root` when VMCB12 has NP_ENABLE,
 *    else VMCB01's N_CR3.
 *  - save area: ES, CS, SS, DS, GDTR, IDTR, CPL, EFER, CR0, CR2, CR3, CR4,
 *    DR6, DR7, RFLAGS, RIP, RSP, RAX from VMCB12; G_PAT from VMCB12 with
 *    NP_ENABLE, else VMCB01's; the §15.5.2 state from VMCB01.
 *  - everything else zero (pause filter, AVIC, LBR/VMSAVE virtualization,
 *    clean bits, CET, SEV).
 *
 * @param vmcb02       host-private page, overwritten completely.
 * @param vmcb12       validated private snapshot (nested_vmcb12_check == NV_OK).
 * @param vmcb01       the host's VMCB for the guest hypervisor.
 * @param iopm02_pa    host-physical address of the merged 12 KiB IOPM.
 * @param msrpm02_pa   host-physical address of the merged 8 KiB MSRPM.
 * @param npt02_root   host-physical NPT02 root; used only with NP_ENABLE in VMCB12.
 * @param flush        nonzero: flush `asid02` translations at the next VMRUN.
 * Preconditions: all pointers are distinct whole pages owned by the host.
 */
static inline void nested_vmcb02_build(uint8_t *vmcb02, const uint8_t *vmcb12, const uint8_t *vmcb01,
                                       const NestedCaps *caps, uint64_t iopm02_pa,
                                       uint64_t msrpm02_pa, uint64_t npt02_root, int flush)
{
    static const unsigned words[]={NV_INTERCEPT_CR,NV_INTERCEPT_DR,NV_INTERCEPT_EXC,
                                   NV_INTERCEPT_3,NV_INTERCEPT_4,NV_INTERCEPT_5};
    const uint64_t int12=nv_r64(vmcb12,NV_INT_CTL);
    const int np12=(int)(nv_r64(vmcb12,NV_NP)&1);
    NESTED_ZERO(vmcb02,NV_PAGE);
    for (unsigned i=0;i<sizeof(words)/sizeof(words[0]);++i) {
        uint32_t v=nv_r32(vmcb12,words[i])|nv_r32(vmcb01,words[i]);
        if (words[i]==NV_INTERCEPT_EXC) v=(v|NV_MANDATORY_EXC)&VMCB_EXCEPTIONS_ALL;
        if (words[i]==NV_INTERCEPT_3) v|=NV_MANDATORY_3;
        if (words[i]==NV_INTERCEPT_4) v|=NV_MANDATORY_4;
        if (words[i]==NV_INTERCEPT_CR && !(int12&NV_INT_V_INTR_MASKING)) v|=(1u<<8)|(1u<<24);
        nv_w32(vmcb02,words[i],v);
    }
    nv_w64(vmcb02,NV_IOPM_PA,iopm02_pa);
    nv_w64(vmcb02,NV_MSRPM_PA,msrpm02_pa);
    nv_w64(vmcb02,NV_TSC_OFFSET,nv_r64(vmcb01,NV_TSC_OFFSET)+nv_r64(vmcb12,NV_TSC_OFFSET));
    nv_w32(vmcb02,NV_ASID,caps->asid02);
    nv_w8(vmcb02,NV_TLB_CONTROL,(uint8_t)(flush ? (caps->flush_by_asid ? 3 : 1) : 0));
    nv_w64(vmcb02,NV_INT_CTL,(int12&(0x0full|NV_INT_V_IRQ|(0xfull<<16)|(1ull<<20)|(0xffull<<32)))|
                              NV_INT_V_INTR_MASKING);
    nv_w64(vmcb02,NV_INT_SHADOW,nv_r64(vmcb12,NV_INT_SHADOW)&1);
    nv_w64(vmcb02,NV_EXITCODE,NV_EXIT_INVALID);
    nv_w64(vmcb02,NV_NP,1);
    nv_w64(vmcb02,NV_EVENTINJ,nv_r64(vmcb12,NV_EVENTINJ));
    nv_w64(vmcb02,NV_NCR3,np12 ? npt02_root : nv_r64(vmcb01,NV_NCR3));
    nv_w64(vmcb02,NV_NRIP,nv_r64(vmcb12,NV_NRIP));

    NESTED_COPY(vmcb02+NV_ES,vmcb12+NV_ES,64);        /* ES, CS, SS, DS */
    NESTED_COPY(vmcb02+NV_GDTR,vmcb12+NV_GDTR,16);
    NESTED_COPY(vmcb02+NV_IDTR,vmcb12+NV_IDTR,16);
    nested_vmload_state_copy(vmcb02,vmcb01);
    nv_w8(vmcb02,NV_CPL,vmcb12[NV_CPL]);
    nv_w64(vmcb02,NV_EFER,nv_r64(vmcb12,NV_EFER));
    nv_w64(vmcb02,NV_CR4,nv_r64(vmcb12,NV_CR4));
    nv_w64(vmcb02,NV_CR3,nv_r64(vmcb12,NV_CR3));
    nv_w64(vmcb02,NV_CR0,nv_r64(vmcb12,NV_CR0));
    nv_w64(vmcb02,NV_DR7,nv_r64(vmcb12,NV_DR7));
    nv_w64(vmcb02,NV_DR6,nv_r64(vmcb12,NV_DR6));
    nv_w64(vmcb02,NV_RFLAGS,nv_r64(vmcb12,NV_RFLAGS));
    nv_w64(vmcb02,NV_RIP,nv_r64(vmcb12,NV_RIP));
    nv_w64(vmcb02,NV_RSP,nv_r64(vmcb12,NV_RSP));
    nv_w64(vmcb02,NV_RAX,nv_r64(vmcb12,NV_RAX));
    nv_w64(vmcb02,NV_CR2,nv_r64(vmcb12,NV_CR2));
    nv_w64(vmcb02,NV_G_PAT,nv_r64(np12 ? vmcb12 : vmcb01,NV_G_PAT));
}

/** Write a #VMEXIT into the guest hypervisor's VMCB12 as hardware would
 * (APM §15.6, §15.7.1): the nested guest's state from VMCB02 (ES, CS, SS,
 * DS, GDTR, IDTR, CPL, EFER, CR0, CR2, CR3, CR4, DR6, DR7, RFLAGS, RIP, RSP,
 * RAX, and G_PAT when the guest hypervisor enabled nested paging),
 * INTERRUPT_SHADOW, V_TPR and V_IRQ, then EXITCODE, EXITINFO1, EXITINFO2,
 * EXITINTINFO and nRIP. EVENTINJ.V is cleared: the event was consumed by the
 * entry (the APM does not state this; the base run loop already relies on
 * hardware doing it). Every other VMCB12 byte (intercepts, maps, ASID,
 * N_CR3, the §15.5.2 state, ...) is left as the guest hypervisor wrote it.
 *
 * @param vmcb12  host pointer to the live guest page, resolved for 4 KiB
 *                writable guest RAM through the caller's checked accessor.
 * @param vmcb02  the host's VMCB as left by the hardware #VMEXIT.
 * @param np12    nonzero when the snapshotted VMCB12 had NP_ENABLE.
 * The exit fields are parameters, not read from VMCB02, because a reflected
 * nested page fault carries values derived from the NPT12 walk. */
static inline void nested_vmcb12_exit(uint8_t *vmcb12, const uint8_t *vmcb02, int np12,
                                      uint64_t exitcode, uint64_t info1, uint64_t info2,
                                      uint64_t exitintinfo)
{
    static const unsigned qwords[]={NV_EFER,NV_CR4,NV_CR3,NV_CR0,NV_DR7,NV_DR6,NV_RFLAGS,
                                    NV_RIP,NV_RSP,NV_RAX,NV_CR2};
    NESTED_COPY(vmcb12+NV_ES,vmcb02+NV_ES,64);
    NESTED_COPY(vmcb12+NV_GDTR,vmcb02+NV_GDTR,16);
    NESTED_COPY(vmcb12+NV_IDTR,vmcb02+NV_IDTR,16);
    nv_w8(vmcb12,NV_CPL,vmcb02[NV_CPL]);
    for (unsigned i=0;i<sizeof(qwords)/sizeof(qwords[0]);++i)
        nv_w64(vmcb12,qwords[i],nv_r64(vmcb02,qwords[i]));
    if (np12) nv_w64(vmcb12,NV_G_PAT,nv_r64(vmcb02,NV_G_PAT));
    nv_w64(vmcb12,NV_INT_SHADOW,nv_r64(vmcb02,NV_INT_SHADOW)&1);
    const uint64_t live=0x0full|NV_INT_V_IRQ;
    nv_w64(vmcb12,NV_INT_CTL,(nv_r64(vmcb12,NV_INT_CTL)&~live)|(nv_r64(vmcb02,NV_INT_CTL)&live));
    nv_w64(vmcb12,NV_EXITCODE,exitcode);
    nv_w64(vmcb12,NV_EXITINFO1,info1);
    nv_w64(vmcb12,NV_EXITINFO2,info2);
    nv_w64(vmcb12,NV_EXITINTINFO,exitintinfo);
    nv_w64(vmcb12,NV_NRIP,nv_r64(vmcb02,NV_NRIP));
    nv_w32(vmcb12,NV_EVENTINJ,nv_r32(vmcb12,NV_EVENTINJ)&~(1u<<31));
}

/** Report a failed VMRUN consistency check to the guest hypervisor: only the
 * exit fields change (APM §15.5.1: "#VMEXIT with error code VMEXIT_INVALID");
 * the guest state in VMCB12 is what the guest hypervisor wrote.
 * @param vmcb12  host pointer to the live, writable guest page. */
static inline void nested_vmcb12_invalid(uint8_t *vmcb12)
{
    nv_w64(vmcb12,NV_EXITCODE,NV_EXIT_INVALID);
    nv_w64(vmcb12,NV_EXITINFO1,0);
    nv_w64(vmcb12,NV_EXITINFO2,0);
    nv_w64(vmcb12,NV_EXITINTINFO,0);
}
#endif
