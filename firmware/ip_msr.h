/** @file The MSRs that the hypervisor under the machine's own operating system
 * does not pass to its guest. Every other MSR is the guest's: without an exit
 * inside the permission map, and carried out for it outside. Page numbers are
 * physical pages of the APM volumes 1-5 PDF (24593 r3.46, 24594 r3.39).
 *
 * The permission map is built from ip_msr_rows and from nothing else: two bits
 * per MSR, read then write, in three ranges of 8192 MSRs; a clear bit passes,
 * and an MSR outside the three ranges always exits (p. 1002).
 *
 * The guest sees SVM switched off by its firmware: VM_CR reads SVMDIS and
 * LOCK, EFER reads without SVME and a write of SVME is #GP(0) (pp. 1070-1071).
 * SVME stays set in the VMCB, where VMRUN needs it (p. 989).
 *
 * PAT has no row: with nested paging the guest reads and writes its own, G_PAT
 * (p. 1034). The MTRRs exist once (p. 1034), so their writes are carried out.
 *
 * ip_msr_exit() never touches the guest's RIP or registers, and never stops:
 * it names what the caller still has to do. It writes a real MSR only through
 * IP_MSR_WRITE, which survives a #GP (ip_msr_access.asm). The caller clears
 * VMCB clean bits it uses: bit 0 for TSC_OFFSET, bit 5 for EFER (p. 1012). */
#ifndef HV_IP_MSR_H
#define HV_IP_MSR_H
#include <stdint.h>
#include <intrin.h>
#include "stock_exit_msr.h" /* stock_msrpm_bit, StockMsrpmBytes */

/* ip_msr_access.asm; the contract is beside the labels. */
int ip_msr_read(uint32_t msr, uint64_t *value);
int ip_msr_write(uint32_t msr, uint64_t value);
int ip_msr_fault_rip(uint64_t *rip);

/* The machine, so that a host test can be it. */
#ifndef IP_MSR_READ
#define IP_MSR_READ(msr,value) ip_msr_read(msr,value)
#define IP_MSR_WRITE(msr,value) ip_msr_write(msr,value)
#endif
#ifndef IP_MSR_CPUID
#define IP_MSR_CPUID(regs,leaf) __cpuidex(regs,(int)(leaf),0)
#endif
#ifndef IP_MSR_TSC
#define IP_MSR_TSC() __rdtsc()
#endif

enum {
    IpMsrEferSce=1u<<0, IpMsrEferLme=1u<<8, IpMsrEferLma=1u<<10,
    IpMsrEferNxe=1u<<11, IpMsrEferSvme=1u<<12, IpMsrEferLmsle=1u<<13,
    IpMsrEferFfxsr=1u<<14, IpMsrEferTce=1u<<15, IpMsrEferMcommit=1u<<17,
    IpMsrEferIntwb=1u<<18, IpMsrEferUaie=1u<<20, IpMsrEferAibrse=1u<<21,
    IpMsrEferTlbi=1u<<24,
    IpMsrEferRaz=0xfe,                    /* bits 7:1, read as zero (p. 519) */
    IpMsrVmCrKept=7,                      /* DPD, R_INIT, DIS_A20M */
    IpMsrVmCrLock=1u<<3, IpMsrVmCrSvmDis=1u<<4,
    IpMsrVmcbTscOffset=0x50, IpMsrVmcbEfer=0x4d0, IpMsrVmcbCr0=0x558
};
/** x2APIC ICR bits that must be zero: 13:12, 17:16, 31:20 (p. 1155). */
#define IP_MSR_ICR_MBZ UINT64_C(0xfff33000)

typedef enum {
    IpMsrEfer, IpMsrVmCr, IpMsrHsave, IpMsrSvmKey, IpMsrRatio, IpMsrTsc,
    IpMsrTscAdjust, IpMsrApicBaseWrite, IpMsrIcrWrite, IpMsrMtrrWrite,
    IpMsrMicrocodeWrite
} IpMsrKind;
enum { IpMsrR=1, IpMsrW=2, IpMsrRW=3 };
typedef struct { uint32_t first,last; uint8_t exits; uint8_t kind; } IpMsrRow;

static const IpMsrRow ip_msr_rows[]={
    /* TSC: hv's clock, never written. A read gives the host's TSC plus the
     * guest's offset. It exits, because p. 1072 has the offset in RDMSR and
     * the VMCB table (p. 1244) only in RDTSC and RDTSCP, which pass. A write
     * becomes a new offset (p. 987). */
    {0x00000010u,0x00000010u,IpMsrRW,IpMsrTsc},
    /* APIC_BASE: a write is carried out; the caller takes note of the mode. */
    {0x0000001bu,0x0000001bu,IpMsrW,IpMsrApicBaseWrite},
    /* TSC_ADJUST, where CPUID has it (p. 1961): the guest's own value, "an
     * offset to the TSC" (PPR 57896 Rev. 3.00 p. 121). A write moves the
     * guest's offset by the difference. A write of the TSC moves the value by
     * the same, so that both say how far the counter was moved; the pages do
     * not say whether a processor does that. */
    {0x0000003bu,0x0000003bu,IpMsrRW,IpMsrTscAdjust},
    /* MTRRs: carried out, the nested map is split again (pp. 690, 1219-1220). */
    {0x00000200u,0x0000020fu,IpMsrW,IpMsrMtrrWrite},
    {0x00000250u,0x00000250u,IpMsrW,IpMsrMtrrWrite},
    {0x00000258u,0x00000259u,IpMsrW,IpMsrMtrrWrite},
    {0x00000268u,0x0000026fu,IpMsrW,IpMsrMtrrWrite},
    {0x000002ffu,0x000002ffu,IpMsrW,IpMsrMtrrWrite},
    /* x2APIC ICR: how processors are started; the caller sends (p. 1154). */
    {0x00000830u,0x00000830u,IpMsrW,IpMsrIcrWrite},
    /* EFER: without SVME (pp. 519-520, 975). */
    {0xc0000080u,0xc0000080u,IpMsrRW,IpMsrEfer},
    /* TSC ratio, where CPUID has it: the guest's own value, without effect, as
     * on a machine that runs no guest (pp. 1072-1073). */
    {0xc0000104u,0xc0000104u,IpMsrRW,IpMsrRatio},
    /* SYSCFG, IORRs, TOP_MEM, TOP_MEM2: they change memory types too, so as
     * the MTRRs (p. 1230). */
    {0xc0010010u,0xc0010010u,IpMsrW,IpMsrMtrrWrite},
    {0xc0010016u,0xc001001au,IpMsrW,IpMsrMtrrWrite},
    {0xc001001du,0xc001001du,IpMsrW,IpMsrMtrrWrite},
    /* Microcode: the write is dropped; its value is a linear address. */
    {0xc0010020u,0xc0010020u,IpMsrW,IpMsrMicrocodeWrite},
    /* VM_CR: SVMDIS and LOCK, which make writes of both ignored (p. 1070). The
     * other bits are the guest's copy, without effect: hv's own R_INIT stays. */
    {0xc0010114u,0xc0010114u,IpMsrRW,IpMsrVmCr},
    /* VM_HSAVE_PA: the guest's own value; hv's stays (p. 1072). */
    {0xc0010117u,0xc0010117u,IpMsrRW,IpMsrHsave},
    /* SVM_KEY, where CPUID has SVM-Lock: reads zero, a write is ignored as with
     * a key of zero (pp. 1073-1074). */
    {0xc0010118u,0xc0010118u,IpMsrRW,IpMsrSvmKey}
};
enum { IpMsrRowCount=sizeof ip_msr_rows/sizeof ip_msr_rows[0] };

static inline const IpMsrRow *ip_msr_find(uint32_t msr)
{
    for (unsigned i=0;i<IpMsrRowCount;++i)
        if (msr>=ip_msr_rows[i].first && msr<=ip_msr_rows[i].last) return &ip_msr_rows[i];
    return 0;
}

/** Build the 8 KiB permission map: everything passes but what a row makes
 * exit. `map` is private to hv, 4 KiB aligned, named by MSRPM_BASE_PA. */
static inline void ip_msrpm_build(uint8_t *map, const IpMsrRow *rows, unsigned count)
{
    volatile uint8_t *fill=map; /* volatile: no memset call in a freestanding build */
    for (unsigned i=0;i<StockMsrpmBytes;++i) fill[i]=0;
    for (unsigned r=0;r<count;++r)
        for (uint32_t msr=rows[r].first;msr<=rows[r].last;++msr) {
            uint32_t bit;
            if (stock_msrpm_bit(msr,&bit)) map[bit>>3]|=(uint8_t)(rows[r].exits<<(bit&7));
        }
}

/** What the processor under the guest has, as far as these MSRs depend on it. */
typedef struct {
    uint64_t efer;       /**< bits a write may set; SVME is never among them */
    uint64_t phys_limit; /**< first physical address the processor cannot form */
    uint8_t svm_lock, tsc_ratio, tsc_adjust;
} IpMsrCpu;

/** EFER bits by their CPUID flags: "attempting to set an enable bit for a
 * feature that is not supported" is #GP(0) (p. 519). Fn8000_0001 (pp.
 * 1975-1976), Fn8000_0008 (pp. 1984-1985), Fn8000_000A (pp. 1987-1988),
 * Fn8000_0021 (p. 2002), Fn0000_0007 (p. 1961). */
static inline void ip_msr_cpu_read(IpMsrCpu *cpu)
{
    int r[4];
    IP_MSR_CPUID(r,0);
    const uint32_t basic=(uint32_t)r[0];
    IP_MSR_CPUID(r,0x80000000u);
    const uint32_t extended=(uint32_t)r[0];
    uint32_t std7_b=0, x1_c=0, x1_d=0, x8_a=0, x8_b=0, xa_c=0, xa_d=0, x21_a=0;
    if (basic>=7) { IP_MSR_CPUID(r,7); std7_b=(uint32_t)r[1]; }
    if (extended>=0x80000001u) { IP_MSR_CPUID(r,0x80000001u); x1_c=(uint32_t)r[2]; x1_d=(uint32_t)r[3]; }
    if (extended>=0x80000008u) { IP_MSR_CPUID(r,0x80000008u); x8_a=(uint32_t)r[0]; x8_b=(uint32_t)r[1]; }
    if (extended>=0x8000000au) { IP_MSR_CPUID(r,0x8000000au); xa_c=(uint32_t)r[2]; xa_d=(uint32_t)r[3]; }
    if (extended>=0x80000021u) { IP_MSR_CPUID(r,0x80000021u); x21_a=(uint32_t)r[0]; }
    uint64_t efer=0;
    if (x1_d&(1u<<11)) efer|=IpMsrEferSce;
    if (x1_d&(1u<<29)) {
        efer|=IpMsrEferLme;
        if (!(x8_b&(1u<<20))) efer|=IpMsrEferLmsle;
    }
    if (x1_d&(1u<<20)) efer|=IpMsrEferNxe;
    if (x1_d&(1u<<25)) efer|=IpMsrEferFfxsr;
    if (x1_c&(1u<<17)) efer|=IpMsrEferTce;
    if (x8_b&(1u<<8)) efer|=IpMsrEferMcommit;
    if (x8_b&(1u<<13)) efer|=IpMsrEferIntwb;
    if (x21_a&(1u<<7)) efer|=IpMsrEferUaie;
    if (x21_a&(1u<<8)) efer|=IpMsrEferAibrse;
    if (xa_c&(1u<<5)) efer|=IpMsrEferTlbi;
    cpu->efer=efer;
    cpu->phys_limit=UINT64_C(1)<<(x8_a&0xff);
    cpu->svm_lock=(uint8_t)((xa_d>>2)&1);
    cpu->tsc_ratio=(uint8_t)((xa_d>>4)&1);
    cpu->tsc_adjust=(uint8_t)((std7_b>>1)&1);
}

/** The guest's own copies, one per processor. */
typedef struct {
    uint64_t vm_cr, hsave_pa, tsc_ratio, tsc_adjust;
    uint64_t unlisted; /**< exits that no row lists, carried out or refused */
} IpMsrGuest;

/** Take the values the firmware left. On the processor the guest will run on,
 * before hv changes VM_CR, VM_HSAVE_PA or any other MSR of this file. */
static inline void ip_msr_guest_init(const IpMsrCpu *cpu, IpMsrGuest *guest)
{
    uint64_t vm_cr=0;
    (void)IP_MSR_READ(0xc0010114u,&vm_cr);
    guest->vm_cr=(vm_cr&IpMsrVmCrKept)|IpMsrVmCrLock|IpMsrVmCrSvmDis;
    guest->hsave_pa=0;
    (void)IP_MSR_READ(0xc0010117u,&guest->hsave_pa);
    guest->tsc_ratio=UINT64_C(1)<<32; /* its reset value, 1.0 */
    if (cpu->tsc_ratio) (void)IP_MSR_READ(0xc0000104u,&guest->tsc_ratio);
    guest->tsc_adjust=0;
    if (cpu->tsc_adjust) (void)IP_MSR_READ(0x3bu,&guest->tsc_adjust);
    guest->unlisted=0;
}

typedef enum {
    IpMsrNext,      /**< done: the guest goes on behind the instruction */
    IpMsrGp,        /**< #GP(0) in the guest, RIP stays; nothing was changed */
    IpMsrEferSet,   /**< VMCB EFER changed: flush this guest's TLB (p. 1013) */
    IpMsrTscSet,    /**< VMCB TSC_OFFSET changed */
    IpMsrApicBase,  /**< APIC_BASE written */
    IpMsrIcr,       /**< nothing written: the caller sends the message in *value
                     * with ip_msr_write(); 1 there is #GP(0) as well */
    IpMsrMtrr,      /**< a memory-type register written: split the nested map */
    IpMsrMicrocode  /**< dropped; *value is the address the guest gave */
} IpMsrResult;

static inline uint64_t *ip_msr_field(uint8_t *vmcb, unsigned offset)
{
    return (uint64_t*)(vmcb+offset);
}

/** One MSR exit (EXITCODE 7Ch) of the processor this runs on; `write` is
 * EXITINFO1. *value is EDX:EAX, in for a write, out for a read that ends in
 * IpMsrNext. The processor has checked the guest's CPL before (p. 1003). */
static inline IpMsrResult ip_msr_exit(const IpMsrCpu *cpu, IpMsrGuest *guest,
                                      uint8_t *vmcb, uint32_t msr, int write,
                                      uint64_t *value)
{
    const IpMsrRow *row=ip_msr_find(msr);
    if (!row || !(row->exits&(write?IpMsrW:IpMsrR))) {
        ++guest->unlisted;
        if (write) return IP_MSR_WRITE(msr,*value) ? IpMsrGp : IpMsrNext;
        uint64_t read=0;
        if (IP_MSR_READ(msr,&read)) return IpMsrGp;
        *value=read;
        return IpMsrNext;
    }
    const uint64_t v=write?*value:0;
    switch ((IpMsrKind)row->kind) {
    case IpMsrEfer: {
        uint64_t *efer=ip_msr_field(vmcb,IpMsrVmcbEfer);
        if (!write) { *value=*efer&~(uint64_t)IpMsrEferSvme; return IpMsrNext; }
        /* LMA keeps the processor's value (p. 520); LME does not change while
         * paging is on (p. 975). */
        if (v&~(cpu->efer|IpMsrEferLma|IpMsrEferRaz)) return IpMsrGp;
        if ((v^*efer)&IpMsrEferLma) return IpMsrGp;
        if (((v^*efer)&IpMsrEferLme) && (*ip_msr_field(vmcb,IpMsrVmcbCr0)>>31&1)) return IpMsrGp;
        *efer=(v&~(uint64_t)IpMsrEferRaz)|IpMsrEferSvme;
        return IpMsrEferSet;
    }
    case IpMsrVmCr:
        if (!write) { *value=guest->vm_cr; return IpMsrNext; }
        if (v&~(uint64_t)(IpMsrVmCrKept|IpMsrVmCrLock|IpMsrVmCrSvmDis)) return IpMsrGp;
        guest->vm_cr=(v&IpMsrVmCrKept)|IpMsrVmCrLock|IpMsrVmCrSvmDis;
        return IpMsrNext;
    case IpMsrHsave:
        if (!write) { *value=guest->hsave_pa; return IpMsrNext; }
        if ((v&0xfff) || v>=cpu->phys_limit) return IpMsrGp;
        guest->hsave_pa=v;
        return IpMsrNext;
    case IpMsrSvmKey:
        if (!cpu->svm_lock) return IpMsrGp;
        if (!write) *value=0;
        return IpMsrNext;
    case IpMsrRatio:
        if (!cpu->tsc_ratio) return IpMsrGp;
        if (!write) { *value=guest->tsc_ratio; return IpMsrNext; }
        if (v>>40) return IpMsrGp;
        guest->tsc_ratio=v;
        return IpMsrNext;
    case IpMsrTsc: {
        uint64_t *offset=ip_msr_field(vmcb,IpMsrVmcbTscOffset);
        if (!write) { *value=IP_MSR_TSC()+*offset; return IpMsrNext; }
        const uint64_t next=v-IP_MSR_TSC();
        if (cpu->tsc_adjust) guest->tsc_adjust+=next-*offset;
        *offset=next;
        return IpMsrTscSet;
    }
    case IpMsrTscAdjust:
        if (!cpu->tsc_adjust) return IpMsrGp;
        if (!write) { *value=guest->tsc_adjust; return IpMsrNext; }
        *ip_msr_field(vmcb,IpMsrVmcbTscOffset)+=v-guest->tsc_adjust;
        guest->tsc_adjust=v;
        return IpMsrTscSet;
    case IpMsrApicBaseWrite:
        return IP_MSR_WRITE(msr,v) ? IpMsrGp : IpMsrApicBase;
    case IpMsrIcrWrite: {
        /* Outside x2APIC mode the register does not exist (p. 1151). */
        uint64_t base=0;
        if (IP_MSR_READ(0x1bu,&base) || (base&0xc00)!=0xc00 || (v&IP_MSR_ICR_MBZ)) return IpMsrGp;
        return IpMsrIcr;
    }
    case IpMsrMtrrWrite:
        return IP_MSR_WRITE(msr,v) ? IpMsrGp : IpMsrMtrr;
    case IpMsrMicrocodeWrite:
        return IpMsrMicrocode;
    }
    return IpMsrGp;
}
#endif
