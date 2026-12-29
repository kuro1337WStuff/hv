/** @file The loader of `build.cmd inplace ask-cpu` (HV_IP_ASK_CPU): it asks each processor a list of
 * questions in kernel mode, starts the hypervisor, asks the same list as its guest, and compares.
 *
 * THIS IMAGE IS FOR THE VM ONLY, until a review has cleared it for a real machine.
 *
 * It only measures. A difference gets a line and does not stop the image. Nothing is started
 * behind it: the end is the stop ASK DONE. The lines, with hexadecimal numbers as everywhere:
 *
 *   HV:IP:ASK:LIST:NAMED=:MSRS=:WRITTEN=      how many questions of each kind
 *   HV:IP:ASK:NOT:<what>                      a question that is not asked; the reasons are below
 *   HV:IP:ASK:SAW:CPU=0:<name>:VECTOR=:ERROR=:VALUE=  a named question with one answer in both arms,
 *                                             on the first processor only
 *   HV:IP:ASK:DIFFERS:CPU=<n>:<name>:BEFORE:VECTOR=:ERROR=:VALUE=:AFTER:VECTOR=:ERROR=:VALUE=
 *   HV:IP:ASK:TOLD:CPU=<n>:<name>:BEFORE=:AFTER=   a time. Nobody judges it
 *   HV:IP:ASK:CPU=<n>:APIC=:QUESTIONS=:EQUAL=:UNCOMPARED=:DIFFERENT=:ABSENT=:TOLD=
 *   HV:IP:ASK:END:CPUS=:QUESTIONS=:EQUAL=:UNCOMPARED=:DIFFERENT=:ABSENT=:TOLD=   the sum
 *   HV:IP:ASK:EXCEPTION:CPU=:BEHIND=:AT=:VECTOR=:ERROR=:RIP=   one that no question expected. The
 *                                             run ends: refused before the entry, a stop behind it
 *
 * <name> is the name in IP_Q_NAMED, or MSR=<number>, or WRITE:MSR=<number>. VECTOR 0 says that the
 * instruction was carried out, FFh that the question was not asked there.
 *
 * EQUAL counts the same exception with the same error code, or the same value. UNCOMPARED counts
 * those where a value arrived in both arms and was not compared: the register changes by itself
 * (ip_q_moves), or an INIT sets it anew and this is not the first processor (IpQFirst). Nothing is
 * said about these values. ABSENT counts those that neither arm asked. The five add up to QUESTIONS.
 *
 * All 64 bits of a register are compared. Bits that it does not have are undefined in what RDMSR
 * gives (vol. 3 p. 1764), so a difference in such bits alone may be none.
 *
 * The questions run on page tables, a GDT, an IDT and a stack of their own, with interrupts off
 * (ip_q_run in ip_ask_cpu.asm), so that both arms find the same surroundings and the firmware finds
 * its own again. The first processor is asked where the loader runs. The others are asked before the
 * entry by the firmware's MP services, and behind it after an INIT and a STARTUP from here, which is
 * how the hypervisor takes them. Each one has to show that it is a guest first (IpAskBlock).
 *
 * What an INIT changes differs on the others for a reason that is not the hypervisor's (pp. 965-967):
 * these are compared by value on the first processor only (ip_q_inits, IpQFirst).
 *
 * If the exception of a question did not come, the instruction was carried out. What that does:
 *   RDMSR            a value arrives. Of the list only QM_CTR is known to change by a read, its U
 *                    bit (p. 1197); its value is not compared
 *   WRMSR            of the value just read, to registers of ip_q_written only
 *   VMMCALL          with RAX, RCX and RDX 0: whoever takes it does not know the call
 *   VMSAVE, VMLOAD   write to a page of our own, and load the same again: hence this order
 *   INVLPGA          empties a TLB entry of ASID 1
 *   CLGI             holds interrupts back for good. Nothing undoes it, for STGI is not executed
 *   VMRUN            of that page, which is no valid VMCB: #VMEXIT at once
 *   XSETBV           XCR0 holds a wrong value until the question behind it writes the old one. An
 *                    exception that no question expected, just between the two, would leave it so
 *   NX               the page is read. EFER is back behind that one access in either case
 *   DR4 to DR7       no breakpoint is enabled in what is written, and ip_q_run puts all back
 *   MOV SS, INT      the count is 0
 * An exception that finds no gate at all is a shutdown: a reset before the entry, the stop GUEST
 * SHUTDOWN behind it.
 *
 * Not asked:
 *   INVD             it throws away what is not in memory yet, the firmware's data too (p. 675)
 *   STGI, SKINIT     they work without EFER.SVME where CPUID has SKINIT or SVML (pp. 984, 1073), so
 *                    they could be carried out before the entry. UNLOCKED is what CPUID says: bit 0
 *                    SKINIT, bit 1 SVML
 *   VMRUN, VMLOAD, VMSAVE with an RAX that is no page: with SVME set, which it is in a guest, #GP
 *                    comes before the intercept (p. 999), and #UD without SVME. It can be told
 *   MSR 400000F0h    where it exists its read puts the processor to sleep (HV_X64_MSR_GUEST_IDLE,
 *                    Hyper-V TLFS 6.0b, physical pp. 53-54 and 219)
 *   the SVM instructions, if EFER.SVME is set in that arm: they would be carried out
 *
 * "p." is a physical page of AMD APM vol. 2, 24593 Rev. 3.46, in the PDF of volumes 1-5; vol. 3 is
 * 24594 Rev. 3.39, vol. 4 26568 Rev. 3.27. Included by ip_loader.c. Host test:
 * lab/tests/ip_ask_cpu_test.c. */
#ifndef HV_IP_ASK_CPU_H
#define HV_IP_ASK_CPU_H
#include <intrin.h>
#include <stddef.h>
#include "ip_call.h"
#include "ip_start_page.h"
#include "ip_tables.h"

/* ---- the registers ---- */
/** first, first + step, ... up to last. */
typedef struct { uint32_t first, last, step; } IpQRange;
#define IP_Q_MANY(list) ((unsigned)(sizeof(list) / sizeof *(list)))

/** What is read: 40000000h to 400000FFh and 4B564D00h to 4B564D0Fh, where hypervisors have registers
 * of their own; the MSRs of Table A-1 (pp. 1218-1227); TSC_ADJUST (vol. 3 p. 1961); all of 800h to
 * 8FFh, which is #GP(0) outside x2APIC mode (p. 1151). The manual leaves open how many there are of
 * some: 32 machine-check banks (p. 1231) and 16 of each quality-of-service register are read. An
 * address without a register is #GP (vol. 3 p. 1764). */
static const IpQRange ip_q_read[] = {
    {0x10, 0x10, 1}, {0x1b, 0x1b, 1}, {0x3b, 0x3b, 1}, {0x48, 0x49, 1}, {0xe7, 0xe8, 1}, {0xfe, 0xfe, 1},
    {0x10b, 0x10b, 1}, {0x174, 0x176, 1}, {0x179, 0x17b, 1}, {0x1cc, 0x1d4, 1}, {0x1d9, 0x1d9, 1},
    {0x1db, 0x1de, 1}, {0x200, 0x20f, 1}, {0x250, 0x250, 1}, {0x258, 0x259, 1}, {0x268, 0x26f, 1},
    {0x277, 0x277, 1}, {0x2ff, 0x2ff, 1}, {0x400, 0x47f, 1}, {0x6a0, 0x6a0, 1}, {0x6a2, 0x6a2, 1},
    {0x6a4, 0x6a8, 1}, {0x800, 0x8ff, 1}, {0xc81, 0xc81, 1}, {0xc8d, 0xc9f, 1}, {0xda0, 0xda0, 1},
    {0x40000000, 0x400000ef, 1}, {0x400000f1, 0x400000ff, 1}, {0x4b564d00, 0x4b564d0f, 1},
    {0xc0000080, 0xc0000084, 1}, {0xc00000e7, 0xc00000e9, 1}, {0xc0000100, 0xc0000104, 1},
    {0xc0000108, 0xc0000108, 1}, {0xc000010e, 0xc000010f, 1}, {0xc0000200, 0xc000020f, 1},
    {0xc0000280, 0xc000028f, 1}, {0xc0000300, 0xc0000303, 1}, {0xc00003fc, 0xc0000401, 1},
    {0xc0000408, 0xc000040a, 1}, {0xc0000410, 0xc0000410, 1}, {0xc0000420, 0xc0000423, 1},
    {0xc0000600, 0xc000060f, 1}, {0xc0000680, 0xc000068f, 1}, {0xc0002000, 0xc00021ff, 1},
    {0xc0010000, 0xc0010007, 1}, {0xc0010010, 0xc0010010, 1}, {0xc0010015, 0xc001001a, 1},
    {0xc001001d, 0xc001001d, 1}, {0xc0010030, 0xc0010035, 1}, {0xc0010056, 0xc0010056, 1},
    {0xc0010061, 0xc0010063, 1}, {0xc0010074, 0xc0010074, 1}, {0xc0010111, 0xc001011b, 1},
    {0xc001011e, 0xc001011f, 1}, {0xc0010130, 0xc001013a, 1}, {0xc0010140, 0xc0010141, 1},
    {0xc0010200, 0xc001020b, 1}, {0xc0010230, 0xc0010237, 1}, {0xc0010240, 0xc001025f, 1},
    {0xc00102b0, 0xc00102b5, 1}, {0xc0010300, 0xc001031f, 1}, {0xc0010380, 0xc0010386, 1},
    {0xc0010390, 0xc0010392, 1}, {0xc0011019, 0xc001101b, 1}, {0xc0011027, 0xc0011027, 1},
    {0xc0011030, 0xc001103c, 1}, {0xc001103e, 0xc001103f, 1}, {0xc0011095, 0xc0011096, 1},
    {0xc001109a, 0xc001109a, 1},
};
/** Those that count or change by themselves: fault or no fault is compared, the value is not. */
static const IpQRange ip_q_moves[] = {
    {0x10, 0x10, 1},                 /* TSC */
    {0xe7, 0xe8, 1},                 /* MPERF, APERF */
    {0x17a, 0x17a, 1},               /* MCG_STATUS */
    {0x1db, 0x1de, 1},               /* the last branch and the last interrupt */
    {0x401, 0x47d, 4}, {0x402, 0x47e, 4}, {0x403, 0x47f, 4}, /* MCi_STATUS, _ADDR, _MISC with its error counter */
    {0x809, 0x80a, 1},               /* x2APIC: APR, PPR */
    {0x810, 0x828, 1},               /* ISR, TMR, IRR, ESR */
    {0x839, 0x839, 1},               /* the timer's current count */
    {0xc8e, 0xc8e, 1},               /* QM_CTR */
    {0x40000010, 0x40000010, 1},     /* HV_X64_MSR_VP_RUNTIME of the Hyper-V TLFS */
    {0x40000020, 0x40000020, 1},     /* HV_X64_MSR_TIME_REF_COUNT */
    {0xc00000e7, 0xc00000e9, 1},     /* MPerfReadOnly, APerfReadOnly, IRPerfCount */
    {0xc0000300, 0xc0000300, 1},     /* PerfCntrGlobalStatus */
    {0xc0000408, 0xc000040a, 1},     /* MC4_MISC1 to 3 */
    {0xc0000420, 0xc0000423, 1},     /* MCA_QUERY: the VAL bits of all banks (p. 770) */
    {0xc0002001, 0xc00021f1, 16}, {0xc0002002, 0xc00021f2, 16}, {0xc0002003, 0xc00021f3, 16}, /* MCA_STATUS, _ADDR, _MISC0 */
    {0xc0002006, 0xc00021f6, 16},    /* MCA_SYND */
    {0xc0002008, 0xc00021f8, 16}, {0xc0002009, 0xc00021f9, 16}, /* MCA_DESTAT, _DEADDR */
    {0xc000200a, 0xc00021fa, 16}, {0xc000200b, 0xc00021fb, 16}, {0xc000200c, 0xc00021fc, 16},
    {0xc000200d, 0xc00021fd, 16},    /* MCA_MISC1 to 4 */
    {0xc000200e, 0xc00021fe, 16}, {0xc000200f, 0xc00021ff, 16}, /* MCA_SYND1 and 2 */
    {0xc0010004, 0xc0010007, 1},     /* PerfCtr0 to 3 */
    {0xc0010061, 0xc0010061, 1}, {0xc0010063, 0xc0010063, 1}, /* P-state limit and status */
    {0xc001011a, 0xc001011a, 1},     /* Local_SMI_Status */
    {0xc0010201, 0xc001020b, 2},     /* PerfCtr0 to 5 */
    {0xc0010231, 0xc0010237, 2},     /* L2I_PerfCtr */
    {0xc0010241, 0xc001025f, 2},     /* NB_PerfCtr */
    {0xc00102b4, 0xc00102b4, 1},     /* CPPC_STATUS */
    {0xc0010300, 0xc001031f, 1},     /* the last-branch stack */
    {0xc0010380, 0xc0010380, 1}, {0xc0010382, 0xc0010386, 1}, /* IBS memory profiler: count and record */
    {0xc0010392, 0xc0010392, 1},     /* IbsBufferTail */
    {0xc0011030, 0xc0011039, 1}, {0xc001103b, 0xc001103c, 1}, /* IBS: counts and records */
};
/** What an INIT sets anew: EFER, FS.base and GS.base (pp. 965-966), IbsBufferEn (p. 966), the
 * registers of the local APIC (p. 1151). By value on the first processor only. */
static const IpQRange ip_q_inits[] = {
    {0x800, 0x8ff, 1}, {0xc0000080, 0xc0000080, 1}, {0xc0000100, 0xc0000101, 1}, {0xc0010390, 0xc0010390, 1},
};
/** The only registers that are written, each with the value just read from it. Nothing uses them
 * meanwhile: no SYSCALL, SYSENTER, SWAPGS or RDTSCP is executed here. */
static const IpQRange ip_q_written[] = {
    {0x174, 0x176, 1},               /* SYSENTER_CS, _ESP, _EIP: for SYSENTER, which long mode does not have (p. 640) */
    {0xc0000081, 0xc0000084, 1},     /* STAR, LSTAR, CSTAR, SFMASK: for SYSCALL and SYSRET (pp. 639-640) */
    {0xc0000102, 0xc0000103, 1},     /* KernelGSbase: for SWAPGS (p. 641); TSC_AUX: for RDTSCP (p. 643) */
};

static uint32_t ip_q_count(const IpQRange *list, unsigned many)
{
    uint32_t n = 0;
    for (unsigned i = 0; i < many; ++i) n += (list[i].last - list[i].first) / list[i].step + 1;
    return n;
}
/** Register `n` of the list, which has more than `n`. */
static uint32_t ip_q_msr(const IpQRange *list, uint32_t n)
{
    for (;; ++list) {
        const uint32_t here = (list->last - list->first) / list->step + 1;
        if (n < here) return list->first + n * list->step;
        n -= here;
    }
}
static int ip_q_listed(const IpQRange *list, unsigned many, uint32_t msr)
{
    for (unsigned i = 0; i < many; ++i)
        if (msr >= list[i].first && msr <= list[i].last && !((msr - list[i].first) % list[i].step)) return 1;
    return 0;
}

/* ---- the questions ---- */
/** What is compared of two answers, beside the vector and the error code. */
typedef enum {
    IpQValue, /**< the value */
    IpQFault, /**< nothing more */
    IpQFirst, /**< the value on the first processor, for an INIT changes it on the others */
    IpQTold   /**< not compared at all, only printed */
} IpQHow;

#define IP_Q_NAMED(X) \
    /* Without EFER.SVME #UD (p. 984). VALUE of VMMCALL is RAX behind it. */ \
    X(Vmmcall, "VMMCALL", Value) X(Vmsave, "VMSAVE", Value) X(Vmload, "VMLOAD", Value) \
    X(Invlpga, "INVLPGA", Value) X(Clgi, "CLGI", Value) X(Vmrun, "VMRUN", Value) X(Unlocked, "UNLOCKED", Value) \
    /* A data breakpoint on the operand of MOV SS, INT 40h behind it; then the same with MOV EAX. Behind \
     * MOV SS no debug exception comes until the next instruction is done (p. 708). WHERE is what the \
     * first #DB would return to: 1 the handler of INT 40h, 2 the INT, 3 the instruction behind it, 4 \
     * another place, 0 none. INTS: how often the handler ran. */ \
    X(SsCount, "DB:MOVSS:COUNT", Value) X(SsDr6, "DB:MOVSS:DR6", Value) X(SsWhere, "DB:MOVSS:WHERE", Value) \
    X(SsInts, "DB:MOVSS:INTS", Value) X(PlainCount, "DB:MOV:COUNT", Value) X(PlainDr6, "DB:MOV:DR6", Value) \
    X(PlainWhere, "DB:MOV:WHERE", Value) X(PlainInts, "DB:MOV:INTS", Value) \
    /* #GP for an index that is none, for XCR0[0] = 0 and for a reserved bit (vol. 4 pp. 3831, 3850-3851) */ \
    X(XgetIndex, "XGETBV:INDEX2", Value) X(Xget, "XGETBV:XCR0", Value) X(XsetIndex, "XSETBV:INDEX2", Value) \
    X(XsetZero, "XSETBV:ZERO", Value) X(XsetReserved, "XSETBV:BIT63", Value) X(XsetSame, "XSETBV:SAME", Value) \
    /* A read of a page whose entry has NX, with EFER.NXE = 0, which makes the bit a reserved one (p. 620). \
     * VALUE: CR2 less the page. BACK: 1 if EFER is behind it what it was. */ \
    X(Nx, "NX:READ", Value) X(NxBack, "NX:EFER:BACK", Value) \
    /* Written and read back; VALUE is what was read. DR6 and DR7: all of the low half that sets no trap, \
     * and bit 32, which is #GP(0) (pp. 858, 861). DR4 and DR5: DR6 and DR7, or #UD with CR4.DE (p. 856) */ \
    X(Dr0, "DR0", Value) X(Dr1, "DR1", Value) X(Dr2, "DR2", Value) X(Dr3, "DR3", Value) \
    X(Dr6Zero, "DR6:ZERO", Value) X(Dr6Ones, "DR6:ONES", Value) X(Dr6High, "DR6:BIT32", Value) \
    X(Dr7Zero, "DR7:ZERO", Value) X(Dr7Ones, "DR7:ONES", Value) X(Dr7High, "DR7:BIT32", Value) \
    X(Dr4, "DR4", Value) X(Dr5, "DR5", Value) X(Dr4De, "DR4:DE", Value) X(Dr5De, "DR5:DE", Value) \
    /* RDTSC, RDMSR 10h, RDTSC. ORDER: 1 if none is less than the one before it. */ \
    X(TscOrder, "TSC:ORDER", Value) X(TscToMsr, "TSC:TO:MSR", Told) X(TscFromMsr, "TSC:FROM:MSR", Told) \
    /* Stored in four sizes (vol. 3 pp. 1803, 1805, 1810). FORMS: bits 0 to 3 for a register of 16, 32 and \
     * 64 bits and for memory, each set if it holds what the manual says and the rest is as it was; of SMSW \
     * against CR0, of the other two against the selector in the 64-bit form. */ \
    X(Smsw, "SMSW", Value) X(SmswForms, "SMSW:FORMS", Value) X(Str, "STR", First) X(StrForms, "STR:FORMS", Value) \
    X(Sldt, "SLDT", First) X(SldtForms, "SLDT:FORMS", Value)

#define IP_Q_ENUM(id, name, how) IpQ##id,
#define IP_Q_ROW(id, name, how) {name, IpQ##how},
enum { IP_Q_NAMED(IP_Q_ENUM) IpQNamed };
static const struct { const char *name; IpQHow how; } ip_q_named[IpQNamed] = {IP_Q_NAMED(IP_Q_ROW)};

enum { IpQNotAsked = 0xff };
typedef struct {
    uint64_t value;  /**< 0 where the instruction gives none */
    uint32_t error, vector;
} IpQAnswer;

static uint32_t ip_q_reads(void) { return ip_q_count(ip_q_read, IP_Q_MANY(ip_q_read)); }
static uint32_t ip_q_writes(void) { return ip_q_count(ip_q_written, IP_Q_MANY(ip_q_written)); }
static uint32_t ip_q_all(void) { return IpQNamed + ip_q_reads() + ip_q_writes(); }
/** The register of question `n`, which is no named one. */
static uint32_t ip_q_register(uint32_t n)
{
    const uint32_t reads = ip_q_reads();
    n -= IpQNamed;
    return n < reads ? ip_q_msr(ip_q_read, n) : ip_q_msr(ip_q_written, n - reads);
}
static IpQHow ip_q_how(uint32_t n)
{
    if (n < IpQNamed) return ip_q_named[n].how;
    const uint32_t msr = ip_q_register(n);
    return ip_q_listed(ip_q_moves, IP_Q_MANY(ip_q_moves), msr) ? IpQFault
         : ip_q_listed(ip_q_inits, IP_Q_MANY(ip_q_inits), msr) ? IpQFirst : IpQValue;
}
/** @param first the answers are the first processor's. */
static int ip_q_by_value(IpQHow how, int first) { return how == IpQValue || (how == IpQFirst && first); }
static int ip_q_same(IpQHow how, int first, const IpQAnswer *a, const IpQAnswer *b)
{
    if (a->vector != b->vector || a->error != b->error) return 0;
    return !ip_q_by_value(how, first) || a->value == b->value;
}

/* ---- asking ---- */
/** What ip_q_run works with. The offsets up to 180h are in ip_ask_cpu.asm. */
typedef struct {
    uint64_t cr3, cr4;
    uint64_t top, enter_top; /**< stacks: of the questions; of ip_q_enter, which calls ip_q_run */
    uint8_t gdtr[16], idtr[16];
    volatile uint32_t status, done, came; /**< status: what ip_q_run returned */
    uint32_t at;             /**< the question under way */
    uint8_t kept[0x130];     /**< what ip_q_run puts back */
    IpQAnswer *answers;      /**< ip_q_all() of them */
    uint64_t block;          /**< the hypervisor's, for one that has to be its guest; 0 before the entry */
    uint32_t guest;          /**< it has shown that it is */
    uint32_t selector;       /**< IpSelData, for the MOV SS */
    uint8_t *svm;            /**< a page of our own, for the SVM instructions */
    const uint64_t *nx;      /**< the page whose entry has NX */
    uint64_t gdt[IpGdtBytes / 8];
} IpQWorld;
_Static_assert(offsetof(IpQWorld, gdtr) == 0x20 && offsetof(IpQWorld, idtr) == 0x30 && offsetof(IpQWorld, status) == 0x40 &&
               offsetof(IpQWorld, done) == 0x44 && offsetof(IpQWorld, came) == 0x48 && offsetof(IpQWorld, kept) == 0x50 &&
               offsetof(IpQWorld, answers) == 0x180 && !(offsetof(IpQWorld, selector) & 1) && sizeof(IpQWorld) <= 0x1000,
               "ip_ask_cpu.asm has these offsets");

/* ip_ask_cpu.asm; the contracts are there. */
extern volatile uint32_t ip_q_vector, ip_q_error, ip_q_db_count, ip_q_ints;
extern volatile uint64_t ip_q_cr2, ip_q_rip, ip_q_db_dr6, ip_q_db_rip;
extern const uint8_t ip_q_gates[], ip_q_int_ss[], ip_q_int_plain[];
void ip_q_db_gate(void), ip_q_int_gate(void), ip_q_nmi_gate(void), ip_q_enter(void);
uint32_t ip_q_run(IpQWorld *w);
uint32_t ip_q_rdmsr(uint32_t msr, uint64_t *value), ip_q_wrmsr(uint32_t msr, uint64_t value);
uint32_t ip_q_vmmcall(uint64_t rax, uint64_t rcx, uint64_t rdx, uint64_t *answer);
uint32_t ip_q_vmrun(uint64_t page), ip_q_vmload(uint64_t page), ip_q_vmsave(uint64_t page), ip_q_clgi(uint64_t page),
    ip_q_invlpga(uint64_t page);
uint32_t ip_q_xgetbv(uint32_t index, uint64_t *value), ip_q_xsetbv(uint32_t index, uint64_t value);
uint32_t ip_q_dr4(uint64_t *value), ip_q_dr5(uint64_t *value), ip_q_to_dr6(uint64_t value), ip_q_to_dr7(uint64_t value);
uint32_t ip_q_nx(const uint64_t *page, uint64_t efer, uint64_t *value);
void ip_q_break(const uint16_t *selector, uint32_t plain), ip_q_store(uint64_t out[12]), ip_q_tsc(uint64_t out[3]);

#ifndef IP_Q_CPUID
#define IP_Q_CPUID(r, leaf) __cpuid(r, (int)(leaf))
#endif

/** Write an answer down. The error code counts only behind an exception. */
static void ip_q_note(IpQWorld *w, uint32_t n, uint32_t vector, uint64_t value)
{
    IpQAnswer *a = &w->answers[n];
    a->value = value;
    a->error = vector ? ip_q_error : 0;
    a->vector = vector;
    w->at = n + 1;
}
static void ip_q_svm(IpQWorld *w)
{
    const uint64_t page = (uint64_t)w->svm;
    uint64_t efer = 0, answer = 0;
    uint32_t vector;
    int r1[4], ra[4] = {0, 0, 0, 0};
    if (!ip_q_rdmsr(0xc0000080u, &efer) && !(efer >> 12 & 1)) {
        vector = ip_q_vmmcall(0, 0, 0, &answer);
        ip_q_note(w, IpQVmmcall, vector, answer);
        ip_q_note(w, IpQVmsave, ip_q_vmsave(page), 0);
        ip_q_note(w, IpQVmload, ip_q_vmload(page), 0);
        ip_q_note(w, IpQInvlpga, ip_q_invlpga(page), 0);
        ip_q_note(w, IpQClgi, ip_q_clgi(page), 0);
        ip_q_note(w, IpQVmrun, ip_q_vmrun(page), 0);
    }
    IP_Q_CPUID(r1, 0x80000001u);
    if (r1[2] >> 2 & 1) IP_Q_CPUID(ra, 0x8000000au);
    ip_q_note(w, IpQUnlocked, 0, (uint64_t)(r1[2] >> 12 & 1) | (uint64_t)(ra[3] >> 2 & 1) << 1);
}
static void ip_q_debug(IpQWorld *w, uint32_t plain)
{
    const uint32_t n = plain ? IpQPlainCount : IpQSsCount;
    const uint64_t at = (uint64_t)(plain ? ip_q_int_plain : ip_q_int_ss);
    ip_q_break((const uint16_t *)&w->selector, plain);
    const uint64_t rip = ip_q_db_rip;
    ip_q_note(w, n, 0, ip_q_db_count);
    ip_q_note(w, n + 1, 0, ip_q_db_dr6);
    ip_q_note(w, n + 2, 0, !ip_q_db_count ? 0 : rip == (uint64_t)ip_q_int_gate ? 1 : rip == at ? 2 : rip == at + 2 ? 3 : 4);
    ip_q_note(w, n + 3, 0, ip_q_ints);
}
static void ip_q_xcr(IpQWorld *w)
{
    uint64_t none = 0, xcr0 = 0, now;
    uint32_t vector = ip_q_xgetbv(2, &none);
    ip_q_note(w, IpQXgetIndex, vector, none);
    vector = ip_q_xgetbv(0, &xcr0);
    ip_q_note(w, IpQXget, vector, xcr0);
    ip_q_note(w, IpQXsetIndex, ip_q_xsetbv(2, xcr0), 0);
    ip_q_note(w, IpQXsetZero, ip_q_xsetbv(0, 0), 0);
    ip_q_note(w, IpQXsetReserved, ip_q_xsetbv(0, xcr0 | UINT64_C(1) << 63), 0);
    vector = ip_q_xsetbv(0, xcr0);
    now = 0;
    if (!vector) (void)ip_q_xgetbv(0, &now);
    ip_q_note(w, IpQXsetSame, vector, now);
}
static void ip_q_no_execute(IpQWorld *w)
{
    uint64_t efer = 0, now = 0, value = 0;
    if (ip_q_rdmsr(0xc0000080u, &efer)) return;
    const uint32_t vector = ip_q_nx(w->nx, efer, &value);
    ip_q_note(w, IpQNx, vector, vector ? ip_q_cr2 - (uint64_t)w->nx : value);
    (void)ip_q_rdmsr(0xc0000080u, &now);
    ip_q_note(w, IpQNxBack, 0, now == efer);
}
static void ip_q_dr(IpQWorld *w)
{
    const uint64_t cr4 = __readcr4();
    uint64_t value;
    uint32_t vector;
    /* A canonical address, another one for each. */
    __writedr(0, UINT64_C(0x123456789abc)); ip_q_note(w, IpQDr0, 0, __readdr(0));
    __writedr(1, UINT64_C(0x123456789abd)); ip_q_note(w, IpQDr1, 0, __readdr(1));
    __writedr(2, UINT64_C(0x123456789abe)); ip_q_note(w, IpQDr2, 0, __readdr(2));
    __writedr(3, UINT64_C(0x123456789abf)); ip_q_note(w, IpQDr3, 0, __readdr(3));
    vector = ip_q_to_dr6(0); ip_q_note(w, IpQDr6Zero, vector, __readdr(6));
    vector = ip_q_to_dr6(0xffffffffu); ip_q_note(w, IpQDr6Ones, vector, __readdr(6));
    vector = ip_q_to_dr6(UINT64_C(1) << 32); ip_q_note(w, IpQDr6High, vector, __readdr(6));
    /* No enable bit, 7:0, and not GD, 13, is ever set. */
    vector = ip_q_to_dr7(0); ip_q_note(w, IpQDr7Zero, vector, __readdr(7));
    vector = ip_q_to_dr7(0xffffdf00u); ip_q_note(w, IpQDr7Ones, vector, __readdr(7));
    vector = ip_q_to_dr7(UINT64_C(1) << 32 | 0x400); ip_q_note(w, IpQDr7High, vector, __readdr(7));
    (void)ip_q_to_dr6(0xffff0ff1u);
    (void)ip_q_to_dr7(0x700);
    __writecr4(cr4 & ~UINT64_C(8));
    value = 0; vector = ip_q_dr4(&value); ip_q_note(w, IpQDr4, vector, value);
    value = 0; vector = ip_q_dr5(&value); ip_q_note(w, IpQDr5, vector, value);
    __writecr4(cr4 | 8);
    value = 0; vector = ip_q_dr4(&value); ip_q_note(w, IpQDr4De, vector, value);
    value = 0; vector = ip_q_dr5(&value); ip_q_note(w, IpQDr5De, vector, value);
    __writecr4(cr4);
}
/** @param full what the register of 64 bits has to hold. */
static uint64_t ip_q_forms(const uint64_t out[4], uint64_t full)
{
    const uint64_t rest = UINT64_C(0xa5a5a5a5a5a50000) | (full & 0xffff);
    return (uint64_t)(out[0] == rest) | (uint64_t)(out[1] == (uint32_t)full) << 1 | (uint64_t)(out[2] == full) << 2 |
           (uint64_t)(out[3] == rest) << 3;
}
/** Ask them all; called by ip_q_run only. */
void ip_q_questions(IpQWorld *w)
{
    const uint32_t reads = ip_q_reads(), all = ip_q_all();
    uint64_t t[3], out[12];
    if (w->block) {
        uint64_t answer = 0;
        w->guest = !ip_q_vmmcall(IP_CALL_KEY, IpCallAsk, IpAskBlock, &answer) && answer == w->block;
        if (!w->guest) return;
    }
    ip_q_svm(w);
    ip_q_debug(w, 0);
    ip_q_debug(w, 1);
    ip_q_xcr(w);
    ip_q_no_execute(w);
    ip_q_dr(w);
    ip_q_tsc(t);
    ip_q_note(w, IpQTscOrder, 0, t[0] <= t[1] && t[1] <= t[2]);
    ip_q_note(w, IpQTscToMsr, 0, t[1] - t[0]);
    ip_q_note(w, IpQTscFromMsr, 0, t[2] - t[1]);
    ip_q_store(out);
    ip_q_note(w, IpQSmsw, 0, out[2]);
    ip_q_note(w, IpQSmswForms, 0, ip_q_forms(out, __readcr0()));
    ip_q_note(w, IpQStr, 0, out[6]);
    ip_q_note(w, IpQStrForms, 0, ip_q_forms(out + 4, out[6] & 0xffff));
    ip_q_note(w, IpQSldt, 0, out[10]);
    ip_q_note(w, IpQSldtForms, 0, ip_q_forms(out + 8, out[10] & 0xffff));
    for (uint32_t n = IpQNamed; n < all; ++n) {
        const uint32_t msr = ip_q_register(n);
        uint64_t value = 0;
        uint32_t vector = ip_q_rdmsr(msr, &value);
        if (n >= IpQNamed + reads) {
            if (vector) continue; /* there is nothing to write back */
            vector = ip_q_wrmsr(msr, value);
            value = 0;
            if (!vector) (void)ip_q_rdmsr(msr, &value);
        }
        ip_q_note(w, n, vector, value);
    }
}

/* ---- the surroundings ---- */
/** The entry of the page at `at` in tables whose root is `pool`, with all tables on the way.
 * @return NULL: no page is left in the pool, or `at` is not below 2^47. */
static uint64_t *ip_q_leaf(uint64_t *pool, uint32_t *used, uint32_t most, uint64_t at)
{
    uint64_t *table = pool;
    if (at >> 47) return 0;
    for (unsigned shift = 39; shift > 12; shift -= 9) {
        uint64_t *slot = &table[at >> shift & 511];
        if (!*slot) {
            if (*used == most) return 0;
            *slot = (uint64_t)(pool + 512 * (*used)++) | 3;
        }
        table = (uint64_t *)(*slot & ~UINT64_C(0xfff));
    }
    return &table[at >> 12 & 511];
}
/** Map all pages of [at, at + bytes) to themselves, present and writable. Without NX, or nothing here
 * could be reached while EFER.NXE is clear: the bit is a reserved one then (p. 620). */
static int ip_q_map(uint64_t *pool, uint32_t *used, uint32_t most, uint64_t at, uint64_t bytes)
{
    const uint64_t end = at + bytes;
    for (at &= ~UINT64_C(0xfff); at < end; at += 0x1000) {
        uint64_t *leaf = ip_q_leaf(pool, used, most, at);
        if (!leaf) return 0;
        *leaf = at | 3;
    }
    return 1;
}

enum { IpQStack = 0x4000, IpQCpus = 255 };
static struct {
    IpQWorld *world;
    uint8_t *low;                        /**< the start page of the others */
    IpQAnswer *before;                   /**< of the first processor, then of the others; behind them all one more set */
    uint32_t others;
    struct { UINTN number; uint32_t apic; } other[IpQCpus];
} ip_q;
static struct { uint32_t questions, equal, uncompared, different, absent, told; } ip_q_sum;

static VOID EFIAPI ip_q_there(VOID *with)
{
    IpQWorld *w = with;
    w->status = ip_q_run(w);
    w->done = 1;
}
/** Make the world ready for one processor. */
static void ip_q_ready(IpQAnswer *answers, uint64_t block)
{
    IpQWorld *w = ip_q.world;
    const uint32_t all = ip_q_all();
    w->status = w->done = w->came = w->at = w->guest = 0;
    w->answers = answers;
    w->block = block;
    __stosb(w->svm, 0, 0x1000);
    for (uint32_t n = 0; n < all; ++n) {
        answers[n].value = 0;
        answers[n].error = 0;
        answers[n].vector = IpQNotAsked;
    }
}
/** What came of the questions of one processor. @return NULL, or the name of the end. */
static const char *ip_q_outcome(uint32_t cpu)
{
    const IpQWorld *w = ip_q.world;
    if (w->status == 1) {
        ip_field("HV:IP:ASK:EXCEPTION:CPU=", cpu); ip_field(":BEHIND=", w->block != 0); ip_field(":AT=", w->at);
        ip_field(":VECTOR=", ip_q_vector); ip_field(":ERROR=", ip_q_error); ip_field(":RIP=", ip_q_rip); ip_out("\r\n");
        return "ASK EXCEPTION";
    }
    if (w->status) return "ASK CR4";
    return w->block && !w->guest ? "ASK NOT A GUEST" : 0;
}

static void ip_q_say_answer(const IpQAnswer *a)
{
    ip_field(":VECTOR=", a->vector); ip_field(":ERROR=", a->error); ip_field(":VALUE=", a->value);
}
static void ip_q_say_question(const char *head, uint32_t cpu, uint32_t n)
{
    ip_field(head, cpu); ip_out(":");
    if (n < IpQNamed) ip_out(ip_q_named[n].name);
    else ip_field(n < IpQNamed + ip_q_reads() ? "MSR=" : "WRITE:MSR=", ip_q_register(n));
}
/** Compare the two sets of answers of one processor and say what differs. */
static void ip_q_compare(uint32_t cpu, uint32_t apic, const IpQAnswer *before, const IpQAnswer *after)
{
    const uint32_t all = ip_q_all();
    uint32_t equal = 0, uncompared = 0, different = 0, absent = 0, told = 0;
    for (uint32_t n = 0; n < all; ++n) {
        const IpQAnswer *a = &before[n], *b = &after[n];
        const IpQHow how = ip_q_how(n);
        if (how == IpQTold) {
            ++told;
            ip_q_say_question("HV:IP:ASK:TOLD:CPU=", cpu, n);
            ip_field(":BEFORE=", a->value); ip_field(":AFTER=", b->value); ip_out("\r\n");
        } else if (!ip_q_same(how, !cpu, a, b)) {
            ++different;
            ip_q_say_question("HV:IP:ASK:DIFFERS:CPU=", cpu, n);
            ip_out(":BEFORE"); ip_q_say_answer(a); ip_out(":AFTER"); ip_q_say_answer(b); ip_out("\r\n");
        } else if (a->vector == IpQNotAsked) {
            ++absent;
        } else if (!a->vector && !ip_q_by_value(how, !cpu)) {
            ++uncompared;
        } else {
            ++equal;
            if (cpu || n >= IpQNamed) continue;
            ip_q_say_question("HV:IP:ASK:SAW:CPU=", cpu, n);
            ip_q_say_answer(a); ip_out("\r\n");
        }
    }
    ip_field("HV:IP:ASK:CPU=", cpu); ip_field(":APIC=", apic); ip_field(":QUESTIONS=", all); ip_field(":EQUAL=", equal);
    ip_field(":UNCOMPARED=", uncompared); ip_field(":DIFFERENT=", different); ip_field(":ABSENT=", absent);
    ip_field(":TOLD=", told); ip_out("\r\n");
    ip_q_sum.questions += all; ip_q_sum.equal += equal; ip_q_sum.uncompared += uncompared; ip_q_sum.different += different;
    ip_q_sum.absent += absent; ip_q_sum.told += told;
}

/** Get the memory, build the tables, and ask every processor without the hypervisor. What is allocated
 * stays allocated after a refusal; it is loader data, which the operating system gets.
 * @param cpus of the MADT, the first one included.
 * @return NULL, or the name of the refusal. */
static const char *ip_q_before(EFI_BOOT_SERVICES *bs, uint64_t image, uint64_t image_bytes, uint32_t cpus)
{
    static EFI_GUID guid = EFI_MP_SERVICES_PROTOCOL_GUID;
    EFI_MP_SERVICES_PROTOCOL *mp = 0;
    UINTN total = 0, enabled = 0, self = 0;
    const uint32_t all = ip_q_all();
    if (cpus > 1 && (bs->LocateProtocol(&guid, 0, (void **)&mp) != EFI_SUCCESS || !mp ||
                     mp->GetNumberOfProcessors(mp, &total, &enabled) != EFI_SUCCESS || mp->WhoAmI(mp, &self) != EFI_SUCCESS))
        return "NO MP SERVICES";
    for (UINTN i = 0; i < total; ++i) {
        static EFI_PROCESSOR_INFORMATION info;
        if (i == self || mp->GetProcessorInfo(mp, i, &info) != EFI_SUCCESS || !(info.StatusFlag & PROCESSOR_ENABLED_BIT)) continue;
        if (ip_q.others == IpQCpus) return "ASK PROCESSORS";
        ip_q.other[ip_q.others].number = i;
        ip_q.other[ip_q.others++].apic = (uint32_t)info.ProcessorId;
    }
    if (ip_q.others + 1 != cpus) return "ASK PROCESSORS";

    /* The IDT, the world, the SVM instructions' page, the NX page, the two stacks, the answers; in front
     * of them the page tables: a root, two on the way to each of three ranges, and the last ones. */
    const uint64_t answers = (uint64_t)(cpus + 1) * all * sizeof(IpQAnswer), rest = 4 * 0x1000 + 2 * IpQStack + answers;
    const uint32_t most = (uint32_t)(1 + 3 * 4 + (image_bytes >> 21) + (rest >> 21) + 2);
    const UINTN pages = most + (UINTN)((rest + 0xfff) >> 12);
    EFI_PHYSICAL_ADDRESS block = 0xffffffffu, low = 0xfffff; /* 32-bit code loads CR3 */
    if (bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, pages, &block) != EFI_SUCCESS) return "ASK MEMORY";
    if (bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, 1, &low) != EFI_SUCCESS || !ip_start_vector(low)) return "ASK LOW PAGE";
    __stosb((uint8_t *)block, 0, pages << 12);
    uint64_t *pool = (uint64_t *)block, *idt = (uint64_t *)(block + ((uint64_t)most << 12)), *leaf;
    uint32_t used = 1;
    IpQWorld *w = (IpQWorld *)((uint8_t *)idt + 0x1000);
    w->svm = (uint8_t *)w + 0x1000;
    w->nx = (const uint64_t *)(w->svm + 0x1000);
    w->top = (uint64_t)w->nx + 0x1000 + IpQStack;
    w->enter_top = w->top + IpQStack;
    ip_q.world = w;
    ip_q.low = (uint8_t *)low;
    ip_q.before = (IpQAnswer *)w->enter_top;
    if (!ip_q_map(pool, &used, most, image, image_bytes) || !ip_q_map(pool, &used, most, block, (uint64_t)pages << 12) ||
        !ip_q_map(pool, &used, most, low, 0x1000)) return "ASK MAP";
    leaf = ip_q_leaf(pool, &used, most, (uint64_t)w->nx);
    *leaf |= UINT64_C(1) << 63;

    int r1[4];
    IP_Q_CPUID(r1, 1);
    w->cr3 = block;
    w->cr4 = 0x620u | (uint32_t)(r1[3] >> 7 & 1) << 6 | (uint32_t)(r1[2] >> 26 & 1) << 18; /* PAE, OSFXSR, OSXMMEXCPT; MCE; OSXSAVE */
    w->selector = IpSelData;
    ip_gdt_build(w->gdt, 0); /* TR is never loaded */
    for (unsigned v = 0; v < 32; ++v) ip_idt_gate(idt, v, (uint64_t)ip_q_gates + 16 * v, IpSelCode, 0);
    ip_idt_gate(idt, 1, (uint64_t)ip_q_db_gate, IpSelCode, 0);
    ip_idt_gate(idt, 2, (uint64_t)ip_q_nmi_gate, IpSelCode, 0);
    ip_idt_gate(idt, 0x40, (uint64_t)ip_q_int_gate, IpSelCode, 0);
    w->gdtr[0] = IpGdtBytes - 1;
    ip_put64(w->gdtr + 2, (uint64_t)w->gdt);
    w->idtr[0] = 0xff;
    w->idtr[1] = 0x0f;
    ip_put64(w->idtr + 2, (uint64_t)idt);

    ip_field("HV:IP:ASK:LIST:NAMED=", IpQNamed); ip_field(":MSRS=", ip_q_reads()); ip_field(":WRITTEN=", ip_q_writes()); ip_out("\r\n");
    ip_out("HV:IP:ASK:NOT:INVD\r\nHV:IP:ASK:NOT:STGI\r\nHV:IP:ASK:NOT:SKINIT\r\nHV:IP:ASK:NOT:VMRUN:VMLOAD:VMSAVE:UNALIGNED\r\n"
           "HV:IP:ASK:NOT:MSR=00000000400000F0\r\n");
    ip_q_ready(ip_q.before, 0);
    ip_q_there(w);
    const char *why = ip_q_outcome(0);
    for (uint32_t i = 0; i < ip_q.others && !why; ++i) {
        ip_q_ready(ip_q.before + (uint64_t)(i + 1) * all, 0);
        const EFI_STATUS status = mp->StartupThisAP(mp, ip_q_there, ip_q.other[i].number, 0, 10000000, w, 0);
        if (status != EFI_SUCCESS || !w->done) return "PROCESSOR NO ANSWER";
        why = ip_q_outcome(i + 1);
    }
    return why;
}

/** One message to another processor: INIT, 4500h, or STARTUP, 4600h and the vector (p. 1136). */
static void ip_q_send(uint32_t apic, uint32_t low)
{
    const uint64_t base = __readmsr(0x1b), flags = __readeflags();
    _disable(); /* the two halves belong together */
    _mm_mfence();
    if (base >> 10 & 1) {
        __writemsr(0x830, (uint64_t)apic << 32 | low);
    } else {
        volatile uint32_t *page = (volatile uint32_t *)(base & UINT64_C(0x000ffffffffff000));
        page[0x310 / 4] = apic << 24;
        page[0x300 / 4] = low;
        for (unsigned i = 0; i < 1000000 && (page[0x300 / 4] >> 12 & 1); ++i) _mm_pause();
    }
    __writeeflags(flags);
}
/** Wait at most `ms` for a word of the world. */
static int ip_q_wait(EFI_BOOT_SERVICES *bs, const volatile uint32_t *word, unsigned ms)
{
    for (; !*word && ms; --ms) bs->Stall(1000);
    return *word != 0;
}
/** Start one of the others as a guest; it asks and halts (ip_q_enter). The second STARTUP goes only to
 * one that did not come, for the hypervisor names one that finds its processor running. */
static const char *ip_q_start(EFI_BOOT_SERVICES *bs, uint32_t apic)
{
    IpQWorld *w = ip_q.world;
    const uint32_t startup = 0x4600u | ip_start_vector((uint64_t)ip_q.low);
    const char *why = ip_start_build(ip_q.low, (uint64_t)ip_q.low, w->cr3, (uint64_t)ip_q_enter, (uint64_t)w);
    if (why) return why;
    ip_q_send(apic, 0x4500);
    bs->Stall(10000);
    ip_q_send(apic, startup);
    if (!ip_q_wait(bs, &w->came, 200)) ip_q_send(apic, startup);
    if (!ip_q_wait(bs, &w->came, 1000)) return "ASK NO START";
    return ip_q_wait(bs, &w->done, 30000) ? 0 : "ASK NO ANSWER";
}
/** Ask every processor again as a guest of the hypervisor, compare and print. @return the name of the stop. */
static const char *ip_q_behind(EFI_BOOT_SERVICES *bs)
{
    const uint32_t all = ip_q_all(), first = (uint32_t)(__readmsr(0x1b) >> 10 & 1);
    const uint64_t block = ip_call(IpCallAsk, IpAskBlock, 0, 0, 0);
    IpQAnswer *after = ip_q.before + (uint64_t)(ip_q.others + 1) * all;
    int r1[4];
    IP_Q_CPUID(r1, 1);
    ip_q_ready(after, block);
    ip_q_there(ip_q.world);
    const char *why = ip_q_outcome(0);
    if (why) return why;
#if HV_IP_ASK_CPU == 2 /* the negative: this one, and no other, has to be named beside those of the image itself */
    after[IpQDr0].value ^= 1;
#endif
    ip_q_compare(0, first ? (uint32_t)__readmsr(0x802) : (uint32_t)r1[1] >> 24, ip_q.before, after);
    for (uint32_t i = 0; i < ip_q.others; ++i) {
        ip_q_ready(after, block);
        why = ip_q_start(bs, ip_q.other[i].apic);
        if (!why) why = ip_q_outcome(i + 1);
        if (why) return why;
        ip_q_compare(i + 1, ip_q.other[i].apic, ip_q.before + (uint64_t)(i + 1) * all, after);
    }
    ip_field("HV:IP:ASK:END:CPUS=", ip_q.others + 1u); ip_field(":QUESTIONS=", ip_q_sum.questions);
    ip_field(":EQUAL=", ip_q_sum.equal); ip_field(":UNCOMPARED=", ip_q_sum.uncompared); ip_field(":DIFFERENT=", ip_q_sum.different);
    ip_field(":ABSENT=", ip_q_sum.absent); ip_field(":TOLD=", ip_q_sum.told); ip_out("\r\n");
    return "ASK DONE";
}
#endif
