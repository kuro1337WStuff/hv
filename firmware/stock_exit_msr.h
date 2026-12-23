/** @file MSR contract of the stock BSP: one disposition per listed MSR.
 * AMD APM vol. 2 (24593 r3.46) §15.11 (MSRPM, Table 15-8, EXITINFO1 0 =
 * RDMSR / 1 = WRMSR), §15.5.2 (state moved by VMSAVE/VMLOAD), Table B-2
 * (state-save area offsets); vol. 3 RDMSR/WRMSR (#GP(0) for an
 * unimplemented MSR). Pure data and lookups.
 *
 * An MSR with no row is outside the contract: the guest gets #GP(0), as it
 * would for an unimplemented MSR on hardware. HV_DBG_CPU adds a named marker.
 * Nothing in this file reads or writes a host MSR.
 *
 * Value checks of WRMSR, for values the processor would refuse. FS.base,
 * GS.base, KernelGsBase, LSTAR and CSTAR take canonical 48-bit addresses
 * only (vol. 2 §4.5.3; vol. 3 SWAPGS, SYSCALL, WRMSR); the board has no
 * five-level paging. PAT takes defined memory types only (vol. 2 §7.8.1).
 * SFMASK bits 63:32 read as zero (vol. 2 §6.1.1).
 * SYSENTER_ESP and SYSENTER_EIP are stored as written: no statement about
 * canonical values for them was found in the APM. MTRR, VM_CR and
 * C001_0000h-C001_003Fh are stored unchecked too; they are Slot rows,
 * software storage that no hardware register is loaded from.
 * C001_0030h-C001_0035h start with the processor name that CPUID gives
 * (stock_vcpu_ready). A guest write is kept for that vCPU and does not change
 * its CPUID, which on a processor returns the state of these registers.
 *
 * DE_CFG (C001_1029h). No text about it was found in the APM, nor in the
 * manual of Family 1Ah Model 44h (57896 Rev. 3.00). Those of Models 02h, 51h,
 * 70h and C0h list it: read-write, bit 1 SerializeLfence, every other bit
 * reserved (57238 Rev. 0.49 vol. 1, p. 275; 58264 Rev. 0.50 vol. 1, p. 282;
 * 57930 Rev. 3.00, p. 247; 58655 Rev. 0.47 vol. 1, p. 282). Reserved is
 * "write-as-read" there: software writes back what it read (57238, p. 27).
 * What another value does is not said. The board keeps every bit and raises no
 * fault; that is its decision. Bit 1 starts as 1 when the machine says that
 * LFENCE is always dispatch serializing (Fn8000_0021_EAX[2]; vol. 2 p. 674),
 * else as 0 (stock_vcpu_ready).
 * Limit: storage only. On a machine without that flag a guest that sets bit 1
 * reads it back as 1, and the machine's LFENCE stays as the machine has it.
 *
 * DebugCtl (1D9h) and the four branch records (1DBh-1DEh; vol. 2 §13.1.1.6
 * and §13.1.1.7, pp. 861-863). DebugCtl keeps LBR (bit 0) and BTF (bit 1)
 * per vCPU, zero after RESET (Table A-5, p. 1233) and unchanged by INIT
 * (Table 14-1, p. 966). A 1 in bits 6:3, which must be zero, is #GP(0)
 * (Table 8-6, p. 720; vol. 3 p. 1842). Bits 63:13 and 10:7 read as zero
 * whatever was written (RAZ: Figure 13-4, p. 455). So do 12, 11 and 2 here,
 * because the virtual CPU reports neither LbrAndPmcFreeze
 * (Fn8000_0022_EAX[2]) nor BUSLOCKTRAP (Fn0000_0007_ECX[24]); the manual
 * does not say what writing an unsupported one does. The records are
 * read-only (p. 863), so WRMSR is #GP(0).
 * Limits: the two bits are storage only. No branch is recorded, the records
 * read 0, and with BTF set RFLAGS.TF still traps after every instruction.
 *
 * Two limits. The HV:MSR:DENIED line of a refused value shows RCX and RAX,
 * not RDX, the half that makes an address non-canonical; its marker, and so
 * its log throttle, is the one of the Gp rows. Nothing forces a new address
 * row to name a check: it can still be given plain Store. */
#ifndef HV_STOCK_EXIT_MSR_H
#define HV_STOCK_EXIT_MSR_H
#include <stdint.h>
#include "hv_config.h"

/** Where a listed MSR lives.
 * Pass:  MSRPM read and write bits are clear; the guest reaches the
 *        hardware register, which must be state that VMRUN or VMLOAD/VMSAVE
 *        switch. An exit for a Pass MSR is a containment stop.
 * Vmcb:  emulated from a state-save-area field of the guest VMCB (`where` =
 *        byte offset from the VMCB page base).
 * Slot:  emulated from L1 software storage (`where` + (msr - first) indexes
 *        StockMsrBank.slot).
 * Const: reads return `value`; no storage.
 * Efer:  EFER rules (SVME hidden, LME/LMA/NXE/SCE only) in the handler.
 * Tsc:   guest TSC derived from the reference clock in the handler.
 * Gp:    listed on purpose as absent from the virtual CPU: #GP(0). */
typedef enum {
    StockMsrPass, StockMsrVmcb, StockMsrSlot, StockMsrConst, StockMsrEfer, StockMsrTsc, StockMsrGp
} StockMsrBacking;

/** What WRMSR does for Vmcb/Slot/Const rows.
 * The modes that store come first: the handler compares against the last.
 * Store:  (EDX:EAX & value-mask) replaces the backing value.
 * Canonical: Store, of a canonical 48-bit address only; any other value is
 *         #GP(0) and changes nothing.
 * DebugCtl: Store, of a value without a 1 in STOCK_MSR_DEBUGCTL_MBZ only;
 *         any other value is #GP(0) and changes nothing.
 * Pat:    Store, of a value stock_msr_pat_legal() accepts only; any other
 *         value is #GP(0) and changes nothing.
 * Ignore: accepted and dropped (the base's behaviour for capability and
 *         machine-check registers the firmware and Windows write).
 * Stop:   containment stop; the write would change a fixed board fact.
 * Same:   Const rows only. A write of exactly the value the writing vCPU
 *         reads changes nothing and is accepted; any other value is the same
 *         containment stop as Stop, except that an APIC_BASE value with a bit
 *         of STOCK_APIC_BASE_MBZ is #GP(0).
 * ReadOnly: Const rows only. Every write is #GP(0) and changes nothing. */
typedef enum { StockMsrWriteStore, StockMsrWriteCanonical, StockMsrWriteDebugCtl, StockMsrWritePat, StockMsrWriteIgnore, StockMsrWriteStop, StockMsrWriteSame, StockMsrWriteReadOnly } StockMsrWrite;

/** DebugCtl bits: LBR and BTF, which the board keeps, and the bits 6:3 that
 * must be zero (APM vol. 2 Figure 13-4, p. 862). */
#define STOCK_MSR_DEBUGCTL_KEPT UINT64_C(0x3)
#define STOCK_MSR_DEBUGCTL_MBZ UINT64_C(0x78)

/** Is every PA field of `pat` one of UC 0, WC 1, WT 4, WP 5, WB 6, UC- 7,
 * with the reserved bits 7:3 of its byte zero? APM vol. 2 §7.8.1 Table 7-9:
 * WRMSR of anything else is #GP(0), and VMRUN refuses it as G_PAT
 * (§15.25.4). Pure. */
static inline int stock_msr_pat_legal(uint64_t pat)
{
    for (unsigned i=0;i<8;++i,pat>>=8)
        if ((pat&0xff)>7 || (pat&0xfe)==2) return 0;
    return 1;
}

/** Software MSR storage, one bank per vCPU. Zero at cold start.
 * With HV_DBG_CPU, `same_writes` counts accepted writes on Same rows since
 * then and `same_msr` is the MSR of the latest one. Both are diagnostics
 * for the serial log: no guest-visible value depends on them. */
enum {
    StockMsrSlotMtrr=0,                         /* 200h-2FFh, index = msr - 200h (277h unused) */
    StockMsrSlotAmd=StockMsrSlotMtrr+0x100,     /* C001_0000h-C001_003Fh */
    StockMsrSlotMcgCtl=StockMsrSlotAmd+0x40,
    StockMsrSlotVmCr,
    StockMsrSlotTscAux,
    StockMsrSlotTscBias,                        /* guest TSC minus reference-derived TSC */
    StockMsrSlotDebugCtl,                       /* LBR and BTF; cleared by stock_msr_event_entered() */
    StockMsrSlotDeCfg,                          /* C001_1029h */
    StockMsrSlotCount
};
typedef struct {
    uint64_t slot[StockMsrSlotCount];
#if HV_DBG_CPU
    uint64_t same_writes;
    uint32_t same_msr;
#endif
} StockMsrBank;

/** The coming VMRUN injects `event` (an EVENTINJ image; 0 for none). A #DB
 * clears DebugCtl.LBR and DebugCtl.BTF (APM vol. 2 §13.1.6.1, p. 873;
 * §13.1.6.2, p. 874); any other event leaves the bank alone. Every #DB the
 * board delivers passes here: a reflected one, the single-step trap of a
 * completed instruction, and one whose delivery was interrupted.
 * Limits: a #DB the processor delivers without an exit clears nothing. That
 * is the #DB of INT1, which is outside the #DB intercept (§15.12.2,
 * p. 1004), and any further #DB in the one entry that reflects a #DB, for
 * which stock_exit_inject() drops the intercept. */
static inline void stock_msr_event_entered(StockMsrBank *bank, uint64_t event)
{
    /* V, type 3 (exception), vector 1 (§15.20, Figure 15-5) */
    if ((event&0x800007ffu)==0x80000301u) bank->slot[StockMsrSlotDebugCtl]=0;
}

/** Number of accepted same-value writes that get a serial line. */
enum { StockMsrSameLogLimit=4 };
/** Did the exit that moved StockMsrBank.same_writes from `before` to
 * `after` accept a same-value write that is still to be logged? One line
 * for each of the first StockMsrSameLogLimit, none after that and none for
 * an exit that accepted no such write, so a guest loop cannot flood the
 * log. Pure. */
static inline int stock_msr_same_log_due(uint64_t before, uint64_t after)
{
    return after!=before && after<=StockMsrSameLogLimit;
}

/** The refused MSR accesses of a run that have had their serial line, one
 * entry per MSR and direction. Diagnostics only: no guest-visible value
 * depends on it. Cold: all zero. */
enum { StockMsrRefusedLimit=32 };
typedef struct {
    uint32_t msr[StockMsrRefusedLimit];
    uint32_t writes; /* bit i: entry i was a WRMSR */
    uint32_t count;  /* entries in use; one more once the end was reported */
} StockMsrRefusedLog;
typedef enum {
    StockMsrRefusedKnown=0, /* had its line, or came after the end was reported */
    StockMsrRefusedNew,     /* the first of its kind: it gets a line */
    StockMsrRefusedFull     /* the first one the log has no room for: once per run */
} StockMsrRefusedVerdict;

/** Note a refused RDMSR (`write` 0) or WRMSR (1) of `msr`. The marker lines
 * HV:MSR:UNLISTED and HV:MSR:DENIED stop at 16 of a kind whatever the MSR, so
 * a new one behind them would leave no trace; this tells each of the first
 * StockMsrRefusedLimit apart. Changes only `*log`. */
static inline StockMsrRefusedVerdict stock_msr_refused_note(StockMsrRefusedLog *log, uint32_t msr, int write)
{
    const uint32_t used=log->count<StockMsrRefusedLimit ? log->count : StockMsrRefusedLimit, way=write ? 1u : 0u;
    for (uint32_t i=0;i<used;++i)
        if (log->msr[i]==msr && ((log->writes>>i)&1u)==way) return StockMsrRefusedKnown;
    if (log->count>StockMsrRefusedLimit) return StockMsrRefusedKnown;
    ++log->count;
    if (used==StockMsrRefusedLimit) return StockMsrRefusedFull;
    log->msr[used]=msr;
    log->writes|=way<<used;
    return StockMsrRefusedNew;
}

/** APIC_BASE bit 8, BSC: "this CPU core is the boot core of the BSP. Each
 * CPU core that is not the boot core of the boot processor is an AP", read
 * only (APM vol. 2 §16.3.1, p. 1124). */
enum { StockMsrApicBaseBsc=0x100 };
/** APIC_BASE bits a write may not set: 63:52, 9 and 7:0 are MBZ (Figure
 * 16-2, p. 1124), and bit 10, x2APIC mode, is reserved without the feature
 * (§16.8, p. 1148), which the CPUID shown lacks. */
#define STOCK_APIC_BASE_MBZ UINT64_C(0xfff00000000006ff)

/** Contract row for the inclusive MSR range [first,last].
 * `value`: Const -> the value vCPU 0 reads; Vmcb/Slot with Store -> write
 * mask.
 * `where`: Vmcb -> VMCB offset; Slot and Tsc -> slot of StockMsrBank; Const
 * -> the bits of `value` that only vCPU 0 has, zero in what vCPU k >= 1
 * reads. */
typedef struct {
    uint32_t first, last;
    uint8_t backing, write;
    uint16_t where;
    uint64_t value;
    const char *name;
} StockMsrRow;

#define STOCK_MSR_ALL (~UINT64_C(0))
/* Ascending and disjoint. Derived from what base c26ac33 answered during the
 * proven Windows boot (stock_cpu_exit / stock_run_vcpu); the four Gp rows
 * are additions that name registers of features the virtual CPU lacks, and
 * 1D9h and 1DBh-1DEh are additions for a kernel that uses them on any AMD
 * processor when a debugger sets DR7 bit 8 or 9. */
static const StockMsrRow stock_msr_rows[]={
    {0x00000010u,0x00000010u,StockMsrTsc,  StockMsrWriteStore, StockMsrSlotTscBias,0,"TSC"},
    /* xAPIC on at FEE0_0000h; BSP on vCPU 0 only. Windows was observed
     * rewriting the value it reads late in boot; disabling or relocating it
     * and a changed BSC bit stay stops. */
    {0x0000001bu,0x0000001bu,StockMsrConst,StockMsrWriteSame,  StockMsrApicBaseBsc,UINT64_C(0xfee00900),"APIC_BASE"},
    {0x0000008bu,0x0000008bu,StockMsrConst,StockMsrWriteIgnore,0,0,"PATCH_LEVEL"},
    {0x000000feu,0x000000feu,StockMsrConst,StockMsrWriteIgnore,0,8,"MTRRcap"},                      /* 8 variable, no fixed */
    {0x00000174u,0x00000174u,StockMsrVmcb, StockMsrWriteStore, 0x628,UINT64_C(0xffffffff),"SYSENTER_CS"},
    {0x00000175u,0x00000175u,StockMsrVmcb, StockMsrWriteStore, 0x630,STOCK_MSR_ALL,"SYSENTER_ESP"},
    {0x00000176u,0x00000176u,StockMsrVmcb, StockMsrWriteStore, 0x638,STOCK_MSR_ALL,"SYSENTER_EIP"},
    {0x00000179u,0x00000179u,StockMsrConst,StockMsrWriteIgnore,0,0,"MCG_CAP"},
    {0x0000017au,0x0000017au,StockMsrConst,StockMsrWriteIgnore,0,0,"MCG_STATUS"},
    {0x0000017bu,0x0000017bu,StockMsrSlot, StockMsrWriteStore, StockMsrSlotMcgCtl,STOCK_MSR_ALL,"MCG_CTL"},
    {0x000001d9u,0x000001d9u,StockMsrSlot, StockMsrWriteDebugCtl,StockMsrSlotDebugCtl,STOCK_MSR_DEBUGCTL_KEPT,"DebugCtl"},
    {0x000001dbu,0x000001deu,StockMsrConst,StockMsrWriteReadOnly,0,0,"branch records"},
    {0x00000200u,0x00000276u,StockMsrSlot, StockMsrWriteStore, StockMsrSlotMtrr,STOCK_MSR_ALL,"MTRR"},
    {0x00000277u,0x00000277u,StockMsrVmcb, StockMsrWritePat, 0x668,STOCK_MSR_ALL,"PAT"},          /* G_PAT */
    {0x00000278u,0x000002ffu,StockMsrSlot, StockMsrWriteStore, StockMsrSlotMtrr+0x78,STOCK_MSR_ALL,"MTRR"},
    {0x00000400u,0x000004ffu,StockMsrConst,StockMsrWriteIgnore,0,0,"MC bank"},
    {0x00000800u,0x000008ffu,StockMsrGp,   StockMsrWriteStop,  0,0,"x2APIC"},
    {0x40000000u,0x400000ffu,StockMsrGp,   StockMsrWriteStop,  0,0,"hypervisor synthetic"},
    {0xc0000080u,0xc0000080u,StockMsrEfer, StockMsrWriteStore, 0x4d0,0,"EFER"},
    {0xc0000081u,0xc0000081u,StockMsrVmcb, StockMsrWriteStore, 0x600,STOCK_MSR_ALL,"STAR"},
    {0xc0000082u,0xc0000082u,StockMsrVmcb, StockMsrWriteCanonical, 0x608,STOCK_MSR_ALL,"LSTAR"},
    {0xc0000083u,0xc0000083u,StockMsrVmcb, StockMsrWriteCanonical, 0x610,STOCK_MSR_ALL,"CSTAR"},
    {0xc0000084u,0xc0000084u,StockMsrVmcb, StockMsrWriteStore, 0x618,UINT64_C(0xffffffff),"SFMASK"},
    {0xc0000100u,0xc0000100u,StockMsrVmcb, StockMsrWriteCanonical, 0x448,STOCK_MSR_ALL,"FS.base"},
    {0xc0000101u,0xc0000101u,StockMsrVmcb, StockMsrWriteCanonical, 0x458,STOCK_MSR_ALL,"GS.base"},
    {0xc0000102u,0xc0000102u,StockMsrVmcb, StockMsrWriteCanonical, 0x620,STOCK_MSR_ALL,"KernelGsBase"},
    {0xc0000103u,0xc0000103u,StockMsrSlot, StockMsrWriteStore, StockMsrSlotTscAux,UINT64_C(0xffffffff),"TSC_AUX"},
    {0xc0000104u,0xc0000104u,StockMsrGp,   StockMsrWriteStop,  0,0,"TSC ratio"},
    {0xc0010000u,0xc001003fu,StockMsrSlot, StockMsrWriteStore, StockMsrSlotAmd,STOCK_MSR_ALL,"AMD C001_00xx"},
    {0xc0010114u,0xc0010114u,StockMsrSlot, StockMsrWriteStore, StockMsrSlotVmCr,STOCK_MSR_ALL,"VM_CR"},
    {0xc0010117u,0xc0010117u,StockMsrGp,   StockMsrWriteStop,  0,0,"VM_HSAVE_PA"},
    {0xc0011029u,0xc0011029u,StockMsrSlot, StockMsrWriteStore, StockMsrSlotDeCfg,STOCK_MSR_ALL,"DE_CFG"}
};
enum { StockMsrRowCount=sizeof(stock_msr_rows)/sizeof(stock_msr_rows[0]) };

/** Row that lists `msr` in `rows[0..count)`, or NULL when the MSR is
 * outside the contract. Rows must be ascending and disjoint. */
static inline const StockMsrRow *stock_msr_find_in(const StockMsrRow *rows, unsigned count, uint32_t msr)
{
    unsigned lo=0, hi=count;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        if (msr<rows[mid].first) hi=mid;
        else if (msr>rows[mid].last) lo=mid+1;
        else return &rows[mid];
    }
    return 0;
}
static inline const StockMsrRow *stock_msr_find(uint32_t msr)
{
    return stock_msr_find_in(stock_msr_rows,StockMsrRowCount,msr);
}

enum { StockMsrpmBytes=2*4096 };
/** Bit index of the READ permission bit of `msr` in the MSRPM (the write
 * bit is the next one), per APM Table 15-8: 0000_0000h-1FFFh at byte 000h,
 * C000_0000h-1FFFh at 800h, C001_0000h-1FFFh at 1000h; two bits per MSR.
 * Returns 0 for an MSR outside the three ranges: such an MSR always
 * intercepts and cannot be passed through. */
static inline int stock_msrpm_bit(uint32_t msr, uint32_t *bit)
{
    uint32_t base;
    if (msr<=0x1fffu) base=0;
    else if (msr>=0xc0000000u && msr<=0xc0001fffu) base=0x800u*8;
    else if (msr>=0xc0010000u && msr<=0xc0011fffu) base=0x1000u*8;
    else return 0;
    *bit=base+(msr&0x1fffu)*2;
    return 1;
}

/** Build the 8 KiB MSRPM from contract rows: everything intercepts (also
 * the reserved fourth vector) except both bits of each Pass MSR. Returns 0,
 * leaving the map intercept-all, when a Pass row names an MSR the MSRPM
 * cannot express. `msrpm` is an L1 host-virtual pointer to the two private
 * pages named by MSRPM_BASE_PA; call before the first VMRUN. */
static inline int stock_msrpm_build(uint8_t *msrpm, const StockMsrRow *rows, unsigned count)
{
    int ok=1;
    volatile uint8_t *fill=msrpm; /* volatile: no memset call in a freestanding build */
    for (unsigned i=0;i<StockMsrpmBytes;++i) fill[i]=0xff;
    for (unsigned r=0;r<count && ok;++r) {
        if (rows[r].backing!=StockMsrPass) continue;
        uint32_t bit;
        if (!stock_msrpm_bit(rows[r].first,&bit) || !stock_msrpm_bit(rows[r].last,&bit)) ok=0;
    }
    for (unsigned r=0;r<count && ok;++r) {
        if (rows[r].backing!=StockMsrPass) continue;
        for (uint32_t msr=rows[r].first;;++msr) {
            uint32_t bit=0;
            (void)stock_msrpm_bit(msr,&bit);
            msrpm[bit>>3]&=(uint8_t)~(3u<<(bit&7));
            if (msr==rows[r].last) break;
        }
    }
    return ok;
}

/** Does the map intercept this access? `write` 0 = RDMSR, 1 = WRMSR. An
 * MSR outside the three ranges always intercepts (APM §15.11). */
static inline int stock_msrpm_intercepts(const uint8_t *msrpm, uint32_t msr, int write)
{
    uint32_t bit;
    if (!stock_msrpm_bit(msr,&bit)) return 1;
    bit+=write?1u:0u;
    return (msrpm[bit>>3]>>(bit&7))&1;
}
#endif
