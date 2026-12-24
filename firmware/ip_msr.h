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
 * (p. 1034). The MTRRs exist once (p. 1034), so their writes reach the
 * processor, by the caller: a large page over two memory types is undefined
 * (p. 690), so the nested map is split for the old and the new value first.
 *
 * One of them is held back: MTRRdefType with E clear, which makes all memory UC
 * (p. 688), the VMCB too, and that "should be mapped as writeback" (p. 985). An
 * operating system may clear E for the moment in which it changes the ranges. The
 * guest then reads what it wrote, the register keeps its last value with E set,
 * and the guest's next write with E set goes through. All of the register is held
 * back, not E alone: FE and Type have no effect without E (p. 688), but would have
 * one in a register that keeps it. The ranges written meanwhile are held back with it
 * and count together at that next write, for without E they have no effect either: a
 * guest may clear the one over the hypervisor's memory and write it again. A fixed
 * range whose RdMem or WrMem bits change goes through at once, as a whole: E "does not
 * affect the operation" of these two (p. 688). With CR0.CD set in the guest the difference is
 * small: its accesses go to main memory either way, as CD instead of UC (pp. 661,
 * 672) and with a probe of all caches (p. 1040), and the hypervisor's stay WB, for
 * each side has a CD of its own (p. 1039).
 * A guest that leaves E clear for good and CD clear runs on cached memory where the
 * machine would have none: the ranges in the registers count on. It can measure
 * that. Where the threads of a core share the register, as on Family 1Ah Model 44h
 * (PPR 57896 Rev. 3.00, pp. 43, 173), each still reads E as it wrote it itself.
 *
 * A row that is there for a feature counts only where the processor offers it
 * (ip_msr_offered()). Without the feature the access is carried out as one that
 * no row lists, and the guest gets what the machine gives: a value, or #GP.
 *
 * ip_msr_exit() never touches the guest's RIP or registers, and never stops:
 * it names what the caller still has to do. It writes a real MSR only through
 * IP_MSR_WRITE, which survives a #GP (ip_msr_access.asm). The caller clears
 * VMCB clean bits it uses: bit 0 for TSC_OFFSET, bit 5 for EFER (p. 1012).
 *
 * What the caller has to have set up:
 *  - the MSR_PROT intercept; without it the map is not read and nothing here
 *    exits (pp. 1002-1003);
 *  - a real TSC ratio of 1.0, its reset value, where the processor has the MSR:
 *    another one scales the guest's TSC (p. 1072);
 *  - before it sends an IpMsrIcr message it fences its own stores: WRMSR of an
 *    x2APIC register does not serialize (p. 1153).
 *
 * Not judged: VM_HSAVE_PA values that a model refuses beyond p. 1072, as Family
 * 1Ah Model 44h does from FFFD_0000_0000h and over ASEG and TSEG (PPR 57896
 * Rev. 3.00, p. 216). The guest's copy takes them.
 *
 * PPR 57896 covers Family 1Ah Model 44h B0 only. Where a row below cites it, that is
 * the rule of this one processor, and says nothing about another one or about what a
 * hypervisor below shows. */
#ifndef HV_IP_MSR_H
#define HV_IP_MSR_H
#include <stdint.h>
#include <intrin.h>
#include "stock_exit_msr.h" /* stock_msrpm_bit, StockMsrpmBytes */
#include "stock_npt_plan.h" /* STOCK_MTRR_MAX_VARIABLE */

/* ip_msr_access.asm; the contract is beside the labels. */
int ip_msr_read(uint32_t msr, uint64_t *value);
int ip_msr_write(uint32_t msr, uint64_t value);
void ip_msr_gp_gate(void); /* IDT vector 13, never called */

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
/** RdMem and WrMem, bits 4:3 of each type of a fixed MTRR (p. 696). */
#define IP_MSR_RD_WR_MEM UINT64_C(0x1818181818181818)
/** x2APIC ICR bits that must be zero: 13:12, 17:16, 31:20 (p. 1155). */
#define IP_MSR_ICR_MBZ UINT64_C(0xfff33000)

typedef enum {
    IpMsrEfer, IpMsrVmCr, IpMsrHsave, IpMsrSvmKey, IpMsrRatio, IpMsrTsc,
    IpMsrTscAdjust, IpMsrApicBaseWrite, IpMsrIcrReg, IpMsrMtrrWrite, IpMsrMtrrRange, IpMsrMtrrDefault,
    IpMsrMicrocodeWrite, IpMsrPStateWrite, IpMsrGhcb
} IpMsrKind;
enum { IpMsrR=1, IpMsrW=2, IpMsrRW=3 };
typedef struct { uint32_t first,last; uint8_t exits; uint8_t kind; } IpMsrRow;

static const IpMsrRow ip_msr_rows[]={
    /* TSC: hv's clock, never written. A read gives the host's TSC plus the
     * guest's offset. It exits, because p. 1072 has the offset in RDMSR and
     * the VMCB table (p. 1244) only in RDTSC and RDTSCP, which pass. A write
     * becomes a new offset (p. 987). */
    {0x00000010u,0x00000010u,IpMsrRW,IpMsrTsc},
    /* APIC_BASE: the caller sees a new base and mode before they are written. */
    {0x0000001bu,0x0000001bu,IpMsrW,IpMsrApicBaseWrite},
    /* TSC_ADJUST, where CPUID has it (p. 1961): the guest's own value, "an
     * offset to the TSC" (PPR 57896 Rev. 3.00 p. 121). A write moves the
     * guest's offset by the difference. A write of the TSC moves the value by
     * the same, so that both say how far the counter was moved; the pages do
     * not say whether a processor does that. */
    {0x0000003bu,0x0000003bu,IpMsrRW,IpMsrTscAdjust},
    /* MTRRs: the caller splits the nested map, then writes (p. 690). MTRRcap
     * VCNT says how many variable pairs the processor has (p. 689; PPR 57896
     * Rev. 3.00 p. 123). Listed are STOCK_MTRR_MAX_VARIABLE pairs, all the
     * nested map records; a processor that reports more is refused by the
     * map as "MAP MTRR COUNT". Read too, as MTRRdefType is, for the values that
     * are held back (top of this file). */
    {0x00000200u,0x00000200u+2*STOCK_MTRR_MAX_VARIABLE-1,IpMsrRW,IpMsrMtrrRange},
    {0x00000250u,0x00000250u,IpMsrRW,IpMsrMtrrRange},
    {0x00000258u,0x00000259u,IpMsrRW,IpMsrMtrrRange},
    {0x00000268u,0x0000026fu,IpMsrRW,IpMsrMtrrRange},
    {0x000002ffu,0x000002ffu,IpMsrRW,IpMsrMtrrDefault},
    /* x2APIC ICR: how processors are started; the caller sends (p. 1154). It
     * sends its own messages through the same register, so a read gives the
     * guest's copy. */
    {0x00000830u,0x00000830u,IpMsrRW,IpMsrIcrReg},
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
    /* SMM_ADDR, SMM_MASK: the TSeg and ASeg ranges, which the map keeps apart
     * too (p. 796; PPR 57896 Rev. 3.00 pp. 213-214). With HWCR[0] SmmLock they
     * are read-only, and "writes are ignored" (PPR p. 27): the register has to
     * be read back to know what a write did. */
    {0xc0010112u,0xc0010113u,IpMsrW,IpMsrMtrrWrite},
    /* P0 definition: the TSC counts at the P0 frequency, and a new one moves it
     * unless HWCR[21] LockTscToCurrentP0 is set (PPR 57896 Rev. 3.00, p. 203).
     * Carried out and named. */
    {0xc0010064u,0xc0010064u,IpMsrW,IpMsrPStateWrite},
    /* Microcode: the write is dropped; its value is a linear address. */
    {0xc0010020u,0xc0010020u,IpMsrW,IpMsrMicrocodeWrite},
    /* VM_CR: SVMDIS and LOCK, which make writes of both ignored (p. 1070). The
     * other bits are the guest's copy, without effect: hv's own R_INIT stays. */
    {0xc0010114u,0xc0010114u,IpMsrRW,IpMsrVmCr},
    /* VM_HSAVE_PA: the guest's own value; hv's stays (p. 1072). */
    {0xc0010117u,0xc0010117u,IpMsrRW,IpMsrHsave},
    /* SVM_KEY, where CPUID has SVM-Lock: reads zero, a write is ignored as with
     * a key of zero (pp. 1073-1074). */
    {0xc0010118u,0xc0010118u,IpMsrRW,IpMsrSvmKey},
    /* GHCB: it can be accessed in guest mode only (p. 1087), which the guest must
     * not notice. So it exits, and the access is carried out in host mode, where
     * a system without a hypervisor makes it. */
    {0xc0010130u,0xc0010130u,IpMsrRW,IpMsrGhcb}
};
enum { IpMsrRowCount=sizeof ip_msr_rows/sizeof ip_msr_rows[0] };

static inline const IpMsrRow *ip_msr_find(uint32_t msr)
{
    for (unsigned i=0;i<IpMsrRowCount;++i)
        if (msr>=ip_msr_rows[i].first && msr<=ip_msr_rows[i].last) return &ip_msr_rows[i];
    return 0;
}

/** What exits besides, on a processor that holds a hidden breakpoint (ip_debug.h). It needs a
 * map of its own, so that nothing exits without one. `kind` is not used: the caller answers. */
static const IpMsrRow ip_msr_debug_rows[]={
    /* DebugCtl: a #DB clears LBR and BTF (pp. 873-874), one that the guest does not see as well.
     * The guest's value is known by its writes, and is put back behind a hit. */
    {0x000001d9u,0x000001d9u,IpMsrW,0},
    /* DR1-DR3_ADDR_MASK and DR0_ADDR_MASK (p. 1227): the one of a held register is 0. */
    {0xc0011019u,0xc001101bu,IpMsrRW,0},
    {0xc0011027u,0xc0011027u,IpMsrRW,0}
};
enum { IpMsrDebugRowCount=sizeof ip_msr_debug_rows/sizeof ip_msr_debug_rows[0] };

/** Make these exit too. */
static inline void ip_msrpm_add(uint8_t *map, const IpMsrRow *rows, unsigned count)
{
    for (unsigned r=0;r<count;++r)
        for (uint32_t msr=rows[r].first;msr<=rows[r].last;++msr) {
            uint32_t bit;
            if (stock_msrpm_bit(msr,&bit)) map[bit>>3]|=(uint8_t)(rows[r].exits<<(bit&7));
        }
}
/** Build the 8 KiB permission map: everything passes but what a row makes
 * exit. `map` is private to hv, 4 KiB aligned, named by MSRPM_BASE_PA. */
static inline void ip_msrpm_build(uint8_t *map, const IpMsrRow *rows, unsigned count)
{
    volatile uint8_t *fill=map; /* volatile: no memset call in a freestanding build */
    for (unsigned i=0;i<StockMsrpmBytes;++i) fill[i]=0;
    ip_msrpm_add(map,rows,count);
}

/** What the processor under the guest has, as far as these MSRs depend on it. */
typedef struct {
    uint64_t efer;       /**< bits a write may set; SVME is never among them */
    uint64_t phys_limit; /**< first physical address the processor cannot form */
    uint8_t svm_lock, tsc_ratio, tsc_adjust;
    uint8_t mtrr_pairs, mtrr_fixed; /**< MTRRcap: VCNT and FIX (p. 689) */
} IpMsrCpu;

/** EFER bits by their CPUID flags: "attempting to set an enable bit for a
 * feature that is not supported" is #GP(0) (p. 518). Fn8000_0001 (pp.
 * 1975-1976), Fn8000_0008 (pp. 1984-1985), Fn8000_000A (pp. 1987-1988),
 * Fn8000_0021 (p. 2002), Fn0000_0007 (p. 1961). Reads MTRRcap, so it needs the
 * #GP gate as ip_msr_guest_init() does. */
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
    uint64_t cap=0;
    if (IP_MSR_READ(0xfeu,&cap)) cap=0;
    cpu->mtrr_pairs=(uint8_t)cap;
    cpu->mtrr_fixed=(uint8_t)((cap>>8)&1);
}

enum { IpMsrRanges=2*STOCK_MTRR_MAX_VARIABLE+11 }; /**< variable MTRRs, then the fixed ones */

/** The guest's own copies, one per processor. */
typedef struct {
    uint64_t vm_cr, hsave_pa, tsc_ratio, tsc_adjust;
    uint64_t icr;      /**< x2APIC ICR: the guest's last message. The caller sets
                        * it once a message of an IpMsrIcr result was accepted */
    uint64_t hwcr;     /**< HWCR at the start, for the log: bit 0 SmmLock, bit 21
                        * LockTscToCurrentP0 (PPR 57896 pp. 203-204) */
    uint64_t unlisted; /**< exits that no row lists, carried out or refused */
    uint64_t mtrr_def; /**< MTRRdefType as the guest wrote it, while mtrr_off */
    uint64_t mtrr[IpMsrRanges]; /**< ranges it wrote while mtrr_off, by ip_msr_range() */
    uint64_t mtrr_held[2];      /**< which of them: one bit each */
    uint8_t mtrr_off;  /**< its last write of MTRRdefType had E clear and is held back. The
                        * caller clears it once an IpMsrMtrrOn result is carried out */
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
    /* In x2APIC mode the register still holds the guest's message. */
    uint64_t base=0;
    guest->icr=0;
    if (!IP_MSR_READ(0x1bu,&base) && (base&0xc00)==0xc00) (void)IP_MSR_READ(0x830u,&guest->icr);
    guest->hwcr=0;
    (void)IP_MSR_READ(0xc0010015u,&guest->hwcr);
    guest->unlisted=0;
    guest->mtrr_def=0;
    guest->mtrr_held[0]=guest->mtrr_held[1]=0;
    guest->mtrr_off=0;
}

/** Place of a range's MSR in IpMsrGuest.mtrr. */
static inline unsigned ip_msr_range(uint32_t msr)
{
    if (msr<0x250) return msr-0x200;
    return 2*STOCK_MTRR_MAX_VARIABLE+(msr==0x250 ? 0 : msr<0x268 ? msr-0x257 : msr-0x265);
}

/** What the guest has in an MSR whose register holds `live`: its own value where one is
 * held back, with the RdMem and WrMem bits of the register. Any MSR may be given. */
static inline uint64_t ip_msr_range_value(const IpMsrGuest *guest, uint32_t msr, uint64_t live)
{
    const IpMsrRow *row=ip_msr_find(msr);
    if (!guest->mtrr_off || !row || row->kind!=IpMsrMtrrRange) return live;
    const unsigned at=ip_msr_range(msr);
    if (!(guest->mtrr_held[at>>6]>>(at&63)&1)) return live;
    return msr<0x250 ? guest->mtrr[at] : (guest->mtrr[at]&~IP_MSR_RD_WR_MEM)|(live&IP_MSR_RD_WR_MEM);
}

/** The caller has carried out a write of an IpMsrMtrr result: an older value that is held
 * back for this MSR no longer counts. Any MSR may be given. */
static inline void ip_msr_range_written(IpMsrGuest *guest, uint32_t msr)
{
    const IpMsrRow *row=ip_msr_find(msr);
    if (!row || row->kind!=IpMsrMtrrRange) return;
    const unsigned at=ip_msr_range(msr);
    guest->mtrr_held[at>>6]&=~(UINT64_C(1)<<(at&63));
}

/** NULL, or "SMM REGISTERS OPEN": without HWCR[0] SmmLock the guest can move the
 * SMM areas, and p. 1024 wants such writes intercepted. SMM_ADDR and SMM_MASK
 * exit for the map; SMM_BASE (C001_0111h) and SMM_CTL (C001_0116h) pass. With
 * SmmLock the processor protects all of them. */
static inline const char *ip_msr_smm_open(const IpMsrGuest *guest)
{
    return guest->hwcr&1 ? 0 : "SMM REGISTERS OPEN";
}

typedef enum {
    IpMsrNext,      /**< done: the guest goes on behind the instruction */
    IpMsrGp,        /**< #GP(0) in the guest, RIP stays; nothing was changed */
    IpMsrEferSet,   /**< VMCB EFER changed: flush this guest's TLB (p. 1013) */
    IpMsrTscSet,    /**< VMCB TSC_OFFSET changed */
    /* The next three: nothing written. The caller writes *value with
     * ip_msr_write() and sets guest->icr for a message; 1 there is #GP(0) in the
     * guest as well. Reserved bits were judged here already. */
    IpMsrApicBase,  /**< APIC_BASE: the caller may refuse the base */
    IpMsrIcr,       /**< a message to send */
    IpMsrMtrr,      /**< a memory-type register: stop the other processors, split
                     * the nested map for the old and the new value, then write.
                     * SYSCFG bits 23, 24 and 26 cannot be taken back (p. 525) */
    IpMsrMtrrOn,    /**< MTRRdefType with E set, nothing written: the caller makes it count
                     * together with every range that ip_msr_range_value() gives */
    IpMsrMtrrOff,   /**< MTRRdefType with E clear, held back: flush this guest's TLB,
                     * as the write would have done (p. 1014) */
    IpMsrMicrocode, /**< dropped; *value is the address the guest gave */
    IpMsrPState     /**< the P0 definition written: the rate of hv's clock may
                     * have moved */
} IpMsrResult;

/** Memory types of the MTRRs: UC, WC, WT, WP, WB (p. 682). */
static inline int ip_msr_type_ok(uint64_t type) { return type<8 && (0x73u>>type&1); }

/** Would the processor refuse `v` for a reserved bit or encoding of a register
 * whose write the caller carries out? So that a #GP needs no stop. IORRs,
 * TOP_MEM and TOP_MEM2 ignore their reserved bits (pp. 699-701), and nothing
 * is judged in SMM_ADDR and SMM_MASK, whose reserved bits read as zero
 * (p. 797). */
static inline int ip_msr_reserved(uint32_t msr, uint64_t v)
{
    if (msr>=0x200 && msr<0x200+2*STOCK_MTRR_MAX_VARIABLE) /* variable MTRRs: mask, then base (p. 686) */
        return msr&1 ? (v&UINT64_C(0xfff00000000007ff))!=0
                     : (v&UINT64_C(0xfff0000000000f00))!=0 || !ip_msr_type_ok(v&0xff);
    if (msr>=0x250 && msr<=0x26f) { /* fixed MTRRs: eight types; bits 4:3 of each
                                     * are RdMem and WrMem (p. 682) */
        for (unsigned i=0;i<64;i+=8)
            if ((v>>i&0xe0) || !ip_msr_type_ok(v>>i&7)) return 1;
        return 0;
    }
    if (msr==0x2ff) return (v&~UINT64_C(0xcff))!=0 || !ip_msr_type_ok(v&0xff); /* p. 688 */
    if (msr==0xc0010010u) return (v&~UINT64_C(0x07fc0000))!=0;          /* SYSCFG, p. 524 */
    if (msr==0x1b) /* APIC_BASE: 63:52, 9, 7:0; EXTD without AE (p. 1149) */
        return (v&UINT64_C(0xfff00000000002ff))!=0 || (v&0xc00)==0x400;
    return 0;
}

static inline uint64_t *ip_msr_field(uint8_t *vmcb, unsigned offset)
{
    return (uint64_t*)(vmcb+offset);
}

/** Does this processor offer what the row of `msr` is there for? The x2APIC
 * registers are there in x2APIC mode only (p. 1151). GHCB: never, see its row. */
static inline int ip_msr_offered(const IpMsrCpu *cpu, uint32_t msr, IpMsrKind kind)
{
    uint64_t base=0;
    switch (kind) {
    case IpMsrTscAdjust: return cpu->tsc_adjust;
    case IpMsrRatio: return cpu->tsc_ratio;
    case IpMsrSvmKey: return cpu->svm_lock;
    case IpMsrGhcb: return 0;
    case IpMsrIcrReg: return !IP_MSR_READ(0x1bu,&base) && (base&0xc00)==0xc00;
    case IpMsrMtrrRange: return msr<0x250 ? (msr-0x200)>>1<cpu->mtrr_pairs : cpu->mtrr_fixed;
    default: return 1;
    }
}

/** One MSR exit (EXITCODE 7Ch) of the processor this runs on; `write` is
 * EXITINFO1. *value is EDX:EAX, in for a write, out for a read that ends in
 * IpMsrNext. The processor has checked the guest's CPL before (p. 1003). */
static inline IpMsrResult ip_msr_exit(const IpMsrCpu *cpu, IpMsrGuest *guest,
                                      uint8_t *vmcb, uint32_t msr, int write,
                                      uint64_t *value)
{
    const IpMsrRow *row=ip_msr_find(msr);
    if (!row || !(row->exits&(write?IpMsrW:IpMsrR)) || !ip_msr_offered(cpu,msr,(IpMsrKind)row->kind)) {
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
        if (!write) *value=0;
        return IpMsrNext;
    case IpMsrRatio:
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
        if (!write) { *value=guest->tsc_adjust; return IpMsrNext; }
        *ip_msr_field(vmcb,IpMsrVmcbTscOffset)+=v-guest->tsc_adjust;
        guest->tsc_adjust=v;
        return IpMsrTscSet;
    case IpMsrApicBaseWrite:
        return ip_msr_reserved(msr,v) ? IpMsrGp : IpMsrApicBase;
    case IpMsrIcrReg:
        if (!write) { *value=guest->icr; return IpMsrNext; }
        return v&IP_MSR_ICR_MBZ ? IpMsrGp : IpMsrIcr;
    case IpMsrMtrrWrite:
        return ip_msr_reserved(msr,v) ? IpMsrGp : IpMsrMtrr;
    case IpMsrMtrrRange: {
        uint64_t live=0;
        if ((!write || guest->mtrr_off) && IP_MSR_READ(msr,&live)) return IpMsrGp;
        if (!write) { *value=ip_msr_range_value(guest,msr,live); return IpMsrNext; }
        if (ip_msr_reserved(msr,v)) return IpMsrGp;
        if (!guest->mtrr_off || (msr>=0x250 && ((v^live)&IP_MSR_RD_WR_MEM))) return IpMsrMtrr;
        const unsigned at=ip_msr_range(msr);
        guest->mtrr[at]=v;
        guest->mtrr_held[at>>6]|=UINT64_C(1)<<(at&63);
        return IpMsrNext;
    }
    case IpMsrMtrrDefault:
        if (!write) {
            if (guest->mtrr_off) *value=guest->mtrr_def;
            else if (IP_MSR_READ(msr,value)) return IpMsrGp;
            return IpMsrNext;
        }
        if (ip_msr_reserved(msr,v)) return IpMsrGp;
        if (v>>11&1) return IpMsrMtrrOn;
        if (!guest->mtrr_off) guest->mtrr_held[0]=guest->mtrr_held[1]=0;
        guest->mtrr_def=v;
        guest->mtrr_off=1;
        return IpMsrMtrrOff;
    case IpMsrMicrocodeWrite:
        return IpMsrMicrocode;
    case IpMsrPStateWrite:
        return IP_MSR_WRITE(msr,v) ? IpMsrGp : IpMsrPState;
    case IpMsrGhcb: /* carried out above */
        break;
    }
    return IpMsrGp;
}
#endif
