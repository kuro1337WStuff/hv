/** @file VMCB01 intercept policy of the stock BSP as one explicit table.
 * AMD APM vol. 2 (24593 r3.46) Appendix B Table B-1 (intercept vectors at
 * VMCB 000h-014h), Appendix C ("intercept exit codes are equal to the bit
 * position of the corresponding flag in the VMCB's intercept vector"),
 * §15.10.1 (IOPM). Pure data: <stdint.h> only, host-testable.
 *
 * The table is the single source: the compile-time vector constants, the
 * run-time row list, the per-entry control check and the "was this exit
 * requested" test in the dispatcher all derive from STOCK_INTERCEPT_POLICY. */
#ifndef HV_STOCK_EXIT_POLICY_H
#define HV_STOCK_EXIT_POLICY_H
#include <stdint.h>

/* X(control-area byte offset, bit mask, Table B-1 function, why it is set).
 * A bit that is not listed is 0: the guest runs that operation natively.
 * Base c26ac33 also set vector 3 bit 17 with the comment "VMMCALL"; Table
 * B-1 defines that bit as the POPF intercept (VMMCALL is vector 4 bit 1,
 * listed below) and no POPF handler ever existed, so it is not carried over.
 * Base c26ac33 also set vector 4 bit 8, the ICEBP intercept, with no
 * handler: the first guest INT1 (opcode F1h) stopped the run. It is not
 * requested either. The processor then delivers the instruction's #DB
 * through the guest IDT itself; that event does not trigger the #DB
 * exception intercept of the row at 008h (§15.9 Table 15-7, §15.12.2), so
 * it causes no exit at all. The other route, keeping the intercept and
 * injecting the #DB, is one EVENTINJ does not support (§15.20: "Hypervisor
 * software should emulate the injection of ICEBP").
 * Neither CR8 intercept (vector 0 bits 8 and 24) is a row. V_INTR_MASKING
 * is always set, so MOV to and from CR8 reads and writes V_TPR and nothing
 * else (§15.21.2), and the processor compares a pending virtual interrupt
 * with it (§15.21.4). The CR8-write bit is set per entry by the guest event
 * layer for one state only, a nonzero TPR sub-class (stock_event.h); the
 * CR8-read bit is never set.
 * No debug register access is a row (the word at 004h is 0). MOV DR runs in
 * the processor, which knows the fixed bits, DR4 and DR5, general detect and
 * #UD for DR8-DR15 (§13.1.1, pp. 856-861; §13.1.3.5, p. 871). VMRUN and
 * #VMEXIT switch DR6 and DR7 (pp. 987, 991). DR0-DR3 stay in the processor,
 * which is the vCPU's own for the whole boot; that they survive VMRUN and
 * #VMEXIT is not a sentence of the manual, but what the lists on those pages
 * leave out, and what trial 325 saw on VMware. L1 is safe from the guest's
 * breakpoints: #VMEXIT disables them in DR7 (p. 991).
 * Base c26ac33 intercepted all 32 exception vectors and injected each one
 * again. Bits 2 and 9 are not requested because the effect of setting them is
 * undefined (vmcb_exceptions.h, physical pp. 1004 and 1005); the NMI has the
 * row at 00Ch bit 1. Three more are not requested:
 *  - #PF (vector 14, bit 14 at 008h). The board runs with nested paging, so
 *    the guest's own page tables are its business: "Guest faults ... are
 *    delivered to the guest as normal #PF exceptions without any VMM
 *    intervention, unless the VMM is intercepting guest #PF exceptions"
 *    (§15.25.7). The processor writes CR2 and pushes the error code
 *    (§8.2.15); the intercept did the same from EXITINFO2 and EXITINFO1
 *    (§15.12.15) at one #VMEXIT per guest page fault. A #PF during the
 *    delivery of another event is then combined by the processor (§8.2.9,
 *    §15.12): what that changes is in the limits of stock_event.h.
 *  - #BP and #OF (vectors 3 and 4). L1 reflected an intercepted INT3 or
 *    INTO with the RIP already advanced. A guest #PF inside that delivery,
 *    which L1 does not see, would return past the instruction and lose
 *    the trap, where a processor restarts it (§8.2.15: the saved pointer
 *    is the instruction that caused the #PF). Nothing on the board needs to
 *    see either trap, so the processor delivers them.
 * EXITCODEs 42h, 43h, 44h, 49h and 4Eh keep their Table C-1 rows: one that arrives
 * anyway is contained by the dispatcher as an exit nobody requested.
 * Vector 5 (014h) is not listed here because each of its bits exists only
 * when the host CPU reports the instruction (STOCK_POLICY_VECTOR5_GATED). */
#define STOCK_INTERCEPT_POLICY(X) \
    X(0x000,1u<<20,       "CR4 write",           "CR4 is checked against the virtual CPU before it takes effect") \
    X(0x008,0xffffbde3u,  "exception 0, 1, 5-8, 10-13, 15-31", "observed and re-injected; #BP, #OF and #PF are the guest's") \
    X(0x00c,1u<<0,        "INTR",                "physical interrupt belongs to L1") \
    X(0x00c,1u<<1,        "NMI",                 "physical NMI belongs to L1") \
    X(0x00c,1u<<2,        "SMI",                 "physical SMI belongs to L1") \
    X(0x00c,1u<<3,        "INIT",                "physical INIT belongs to L1") \
    X(0x00c,1u<<14,       "RDTSC",               "guest TSC is derived from the reference clock") \
    X(0x00c,1u<<15,       "RDPMC",               "no host performance counter reaches the guest") \
    X(0x00c,1u<<18,       "CPUID",               "CPUID answers come from the leaf policy; outside it they are zero") \
    X(0x00c,1u<<19,       "RSM",                 "no guest SMM, so RSM is #UD") \
    X(0x00c,1u<<22,       "INVD",                "global cache operation") \
    X(0x00c,1u<<24,       "HLT",                 "a halted vCPU is L1 software state") \
    X(0x00c,1u<<26,       "INVLPGA",             "SVM instruction; SVM is not offered to the guest") \
    X(0x00c,1u<<27,       "IOIO_PROT",           "ports are emulated board devices (IOPM)") \
    X(0x00c,1u<<28,       "MSR_PROT",            "MSRs follow the MSR contract (MSRPM)") \
    X(0x00c,1u<<29,       "task switch",         "hardware task switches are not virtualized") \
    X(0x00c,1u<<30,       "FERR_FREEZE",         "legacy x87 error freeze is terminal") \
    X(0x00c,1u<<31,       "shutdown",            "a guest triple fault must not shut L1 down") \
    X(0x010,1u<<0,        "VMRUN",               "mandatory (APM §15.5.1); SVM is not offered to the guest") \
    X(0x010,1u<<1,        "VMMCALL",             "no VMMCALL interface is offered") \
    X(0x010,1u<<2,        "VMLOAD",              "SVM is not offered to the guest") \
    X(0x010,1u<<3,        "VMSAVE",              "SVM is not offered to the guest") \
    X(0x010,1u<<4,        "STGI",                "SVM is not offered to the guest") \
    X(0x010,1u<<5,        "CLGI",                "SVM is not offered to the guest") \
    X(0x010,1u<<6,        "SKINIT",              "SVM is not offered to the guest") \
    X(0x010,1u<<7,        "RDTSCP",              "RDTSCP is not in the virtual CPU; TSC_AUX is not switched") \
    X(0x010,1u<<9,        "WBINVD",              "global cache operation") \
    X(0x010,1u<<10,       "MONITOR",             "MONITOR/MONITORX are not in the virtual CPU: #UD") \
    X(0x010,1u<<11,       "MWAIT",               "MWAIT/MWAITX are not in the virtual CPU: #UD") \
    X(0x010,1u<<12,       "MWAIT conditional",   "MWAIT/MWAITX are not in the virtual CPU: #UD") \
    X(0x010,1u<<13,       "XSETBV",              "XCR0 is fixed for the BSP lifetime") \
    X(0x010,1u<<14,       "RDPRU",               "RDPRU (MPERF/APERF) is not in the virtual CPU: #UD")

#define STOCK_POLICY_AT000(o,m,n,w) |((o)==0x000?(m):0u)
#define STOCK_POLICY_AT004(o,m,n,w) |((o)==0x004?(m):0u)
#define STOCK_POLICY_AT008(o,m,n,w) |((o)==0x008?(m):0u)
#define STOCK_POLICY_AT00C(o,m,n,w) |((o)==0x00c?(m):0u)
#define STOCK_POLICY_AT010(o,m,n,w) |((o)==0x010?(m):0u)
/** Compile-time intercept vectors 0-4, the OR of the table rows per offset. */
#define STOCK_POLICY_VECTOR0 (0u STOCK_INTERCEPT_POLICY(STOCK_POLICY_AT000))
#define STOCK_POLICY_VECTOR1 (0u STOCK_INTERCEPT_POLICY(STOCK_POLICY_AT004))
#define STOCK_POLICY_VECTOR2 (0u STOCK_INTERCEPT_POLICY(STOCK_POLICY_AT008))
#define STOCK_POLICY_VECTOR3 (0u STOCK_INTERCEPT_POLICY(STOCK_POLICY_AT00C))
#define STOCK_POLICY_VECTOR4 (0u STOCK_INTERCEPT_POLICY(STOCK_POLICY_AT010))
/** Vector 5 bits L1 sets when, and only when, the host BSP reports the
 * instruction: bit 0 INVLPGB (CPUID Fn8000_0008_EBX[3]), bit 2 INVPCID
 * (Fn0000_0007_EBX[10]), bit 4 TLBSYNC (Fn8000_000A_EDX[24]). The actual
 * value is computed once at BSP admission (stock_cpu_host_ready). */
#define STOCK_POLICY_VECTOR5_GATED ((1u<<0)|(1u<<2)|(1u<<4))

/** One named intercept request. `offset` is the VMCB control-area byte
 * offset of the 32-bit intercept vector, `mask` the bits this row owns. */
typedef struct {
    uint16_t offset;
    uint32_t mask;
    const char *name, *why;
} StockInterceptRow;
#define STOCK_POLICY_ROW(o,m,n,w) {(o),(m),(n),(w)},
static const StockInterceptRow stock_intercept_rows[]={ STOCK_INTERCEPT_POLICY(STOCK_POLICY_ROW) };
enum { StockInterceptRowCount=sizeof(stock_intercept_rows)/sizeof(stock_intercept_rows[0]) };

/** Fill `vectors[0..5]` with the policy for a BSP whose admitted vector-5
 * value is `vector5`. Returns 0 (and writes nothing) when `vector5` holds a
 * bit outside STOCK_POLICY_VECTOR5_GATED. No side effects. */
static inline int stock_policy_vectors(uint32_t vector5, uint32_t vectors[6])
{
    if (!vectors || (vector5&~STOCK_POLICY_VECTOR5_GATED)) return 0;
    vectors[0]=STOCK_POLICY_VECTOR0; vectors[1]=STOCK_POLICY_VECTOR1; vectors[2]=STOCK_POLICY_VECTOR2;
    vectors[3]=STOCK_POLICY_VECTOR3; vectors[4]=STOCK_POLICY_VECTOR4; vectors[5]=vector5;
    return 1;
}

/** Did this policy request the intercept that reports `code`? Codes 00h-BFh
 * are bit positions in vectors 0-5 (Appendix C). NPF (400h) is requested by
 * NP_ENABLE, which the stock BSP always sets; VMEXIT_INVALID (-1) needs no
 * request. Every other code (AVIC, VMGEXIT, PML, SEV-ES, host-reserved)
 * belongs to a feature L1 never enables, so it was not requested. */
static inline int stock_policy_requested(uint64_t code, const uint32_t vectors[6])
{
    if (code<0xc0) return (vectors[code>>5]>>(code&31))&1;
    return code==0x400 || code==~UINT64_C(0);
}

/** I/O port policy rows: inclusive port range and whether accesses exit.
 * The stock board emulates every port, so one row intercepts all 64 K. */
typedef struct { uint16_t first, last; uint8_t intercept; const char *why; } StockPortRow;
static const StockPortRow stock_port_rows[]={
    {0x0000,0xffff,1,"all ports belong to the emulated Q35 board; no host port is exposed"}
};
enum { StockPortRowCount=sizeof(stock_port_rows)/sizeof(stock_port_rows[0]),
       StockIopmBytes=3*4096 };

/** Build the 12 KiB IOPM (APM §15.10.1: one bit per port, 1 = intercept;
 * an access wider than a byte checks every byte, hence the bits past port
 * FFFFh). Start from intercept-everything, including the unused tail, then
 * open only ports a row marks pass-through. `iopm` is an L1 host-virtual
 * pointer to the three private, identity-mapped pages named by IOPM_BASE_PA.
 * The fill goes through a volatile pointer so a freestanding build does not
 * turn it into a memset call. */
static inline void stock_policy_build_iopm(uint8_t *iopm, const StockPortRow *rows, unsigned count)
{
    volatile uint8_t *fill=iopm;
    for (unsigned i=0;i<StockIopmBytes;++i) fill[i]=0xff;
    for (unsigned r=0;r<count;++r) {
        if (rows[r].intercept) continue;
        for (uint32_t port=rows[r].first;port<=rows[r].last;++port)
            iopm[port>>3]&=(uint8_t)~(1u<<(port&7));
    }
}
#endif
