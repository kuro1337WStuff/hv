/** @file CPUID leaf policy of the stock virtual CPU (EXITCODE 72h).
 * AMD APM vol. 3 (24594 Rev. 3.39) CPUID instruction and Appendix E; vol. 2
 * (24593 Rev. 3.46) §15.9, Table 15-7, p. 998 (CPUID intercept). Pure data and
 * lookup: <stdint.h> only.
 *
 * Three sources, one per word:
 *  - the table: feature words and maxima the board decides;
 *  - the machine: the processor name and the cache and TLB leaves, read once
 *    at boot (stock_cpuid_capture, stock_cpu_exit.h) and kept in a
 *    StockCpuidImage, so that no exit executes CPUID;
 *  - the board: on a board with several vCPUs the processor-count and APIC-ID
 *    fields, from the vCPU count and the asking vCPU's index.
 *
 * Reserved rows answer zero for a whole function-number range that the
 * virtual CPU declares empty. A leaf outside every row has no row here and
 * the handler (stock_exit_cpuid) answers zero in all four registers. CPUID
 * has no exception that fits (vol. 3 CPUID: only #GP under
 * HWCR[CpuidUserDis], physical p. 1500) and the manual gives no value for a
 * function number outside the standard and extended ranges (§E.2, p. 1954).
 * Zero is what a Family 1Ah Model 44h processor without a hypervisor was
 * observed to return there, and for 4000_00xxh, which the manual reserves for
 * hypervisors (§E.3.14, p. 1972). Other models were not observed. */
#ifndef HV_STOCK_EXIT_CPUID_H
#define HV_STOCK_EXIT_CPUID_H
#include <stdint.h>

#define STOCK_CPU_SIGNATURE 0x00020f32u /* virtual FMS, also cold EDX */
/* Fn0000_0001_EDX: FPU DE PSE TSC MSR PAE MCE CX8 APIC MTRR PGE MCA CMOV PAT
 * CLFSH MMX FXSR SSE SSE2. AMD's extended EDX repeats the shared features,
 * FPU DE PSE TSC MSR PAE MCE CX8 APIC MTRR PGE MCA CMOV PAT MMX FXSR, each
 * "same as" its Fn0000_0001_EDX bit (vol. 3 §E.4.2, physical pp. 1976-1977);
 * its bits 11/20/29 are SYSCALL/NX/LM. SSE, SSE2 and CLFSH have no bit there.
 * Fn0000_0001_ECX: SSE3 SSSE3 CX16 SSE4.1 SSE4.2 POPCNT.
 * Fn8000_0008_EBX: EferLmsleUnsupported alone (vol. 3 p. 1984), so that a
 * write of EFER.LMSLE is #GP (vol. 2 p. 520). */
#define STOCK_CPU_BASIC_EDX 0x0789F3FDu
#define STOCK_CPU_BASIC_ECX (0x1u|0x200u|0x2000u|0x80000u|0x100000u|0x800000u)
#define STOCK_CPU_EXT_ECX 0x00000001u /* LAHF/SAHF */
#define STOCK_CPU_EXT_EDX   0x2191fbfdu
#define STOCK_CPU_EXT8_EBX  (1u<<20)

/** Does the guest's CPUID show SVM (Fn8000_0001_ECX[2])? For every rule that
 * depends on what the guest was told, not on what the processor has. Pure. */
static inline int stock_cpuid_shows_svm(void) { return (STOCK_CPU_EXT_ECX>>2)&1; }

/** The leaves whose words are the machine's: 8000_0002h-8000_0004h, the
 * processor name; 8000_0005h, L1 caches and TLBs; 8000_0006h, L2 TLBs, L2 and
 * L3 (vol. 3 §E.4.3-§E.4.5, pp. 1977-1981). */
#define STOCK_CPUID_TAKEN_FIRST 0x80000002u
enum { StockCpuidTakenLeaves=5, StockCpuidTakenL3=4 /* index of 8000_0006h */ };

/** What the board read of the first processor, once, before the first entry.
 * `word` holds EAX, EBX, ECX, EDX of the taken leaves; `l3` those of the
 * Fn8000_001D subleaf that describes a level 3 cache, zero when none does.
 * The other members are for the boot line only: no answer depends on them. */
typedef struct {
    uint32_t max_std, max_ext, signature;
    uint32_t basic_ecx, basic_edx, ext_ecx, ext_edx;
    uint32_t word[StockCpuidTakenLeaves][4];
    uint32_t l3[4];
} StockCpuidMachine;

/** The taken leaves as the guest reads them. One per board, written before the
 * first entry and only read afterwards. Cold: zero, which answers zero. */
typedef struct { uint32_t word[StockCpuidTakenLeaves][4]; } StockCpuidImage;

/** Fill `image` from `machine`. Every word is the machine's except
 * Fn8000_0006_EDX[31:18] L3Size, in units of 512 KB: it covers the L3 "shared
 * by all logical processors in the package" (vol. 3 p. 1981), which on a
 * package with several L3 caches is their sum. The board shows one L3, so the
 * field becomes the size of one: ways * partitions * line size * sets, each
 * field of Fn8000_001D plus one (pp. 1993-1994). It stays the machine's when
 * no subleaf describes a level 3 cache, when that cache is fully associative
 * (the set count is not valid then), and when one L3 is not smaller. Pure. */
static inline void stock_cpuid_take(const StockCpuidMachine *machine, StockCpuidImage *image)
{
    volatile uint32_t *to=&image->word[0][0]; /* volatile: no memcpy call in a freestanding build */
    const uint32_t *from=&machine->word[0][0], *l3=machine->l3;
    for (unsigned i=0;i<StockCpuidTakenLeaves*4u;++i) to[i]=from[i];
    if (((l3[0]>>5)&7)!=3 || (l3[0]&(1u<<9))) return;
    const uint64_t units=(((uint64_t)(l3[1]>>22)+1)*(((l3[1]>>12)&0x3ffu)+1)*((l3[1]&0xfffu)+1)*((uint64_t)l3[2]+1))>>19;
    const uint32_t edx=machine->word[StockCpuidTakenL3][3];
    if (units && units<(edx>>18)) image->word[StockCpuidTakenL3][3]=(edx&0x3ffffu)|((uint32_t)units<<18);
}

/** One policy row for the inclusive leaf range [first,last]; ECX (subleaf)
 * is ignored by every row. Exact rows have first == last. A row over the
 * taken leaves holds zeros: their words come from the image. */
typedef struct {
    uint32_t first, last;
    uint32_t eax, ebx, ecx, edx;
    const char *name;
} StockCpuidRow;

/* Ascending and disjoint. The feature words are those base c26ac33 answered
 * during the proven Windows boot, except the extended EDX, which repeats every
 * shared flag of leaf 1, and Fn8000_0008_EBX, which was zero. The rows cover
 * the three architectural function-number ranges: standard 0000_xxxxh,
 * hypervisor 4000_xxxxh, extended 8000_xxxxh.
 * "AuthenticAMD" = EBX 68747541h, EDX 69746E65h, ECX 444D4163h.
 * No XSAVE, x2APIC, MONITOR, RDTSCP, SEV, SVM, 1-GiB pages, hypervisor bit
 * or hypervisor name; PlatformAddressWidthFromCpuid uses its legacy 36-bit
 * fallback. */
static const StockCpuidRow stock_cpuid_rows[]={
    {0x00000000u,0x00000000u,6u,0x68747541u,0x444d4163u,0x69746e65u,"max standard leaf + vendor"},
    {0x00000001u,0x00000001u,STOCK_CPU_SIGNATURE,(1u<<16)|(8u<<8),STOCK_CPU_BASIC_ECX,STOCK_CPU_BASIC_EDX,
        "family/model, 64-byte CLFLUSH line, features"},
    {0x00000002u,0x00000005u,0,0,0,0,"reserved standard leaves"},
    {0x00000006u,0x00000006u,0x4u,0,0,0,"ARAT: always-running APIC timer"},
    {0x00000007u,0x00000007u,0,0,0,0,"structured extended features: none"},
    {0x00000008u,0x0000ffffu,0,0,0,0,"reserved standard leaves"},
    {0x40000000u,0x4000ffffu,0,0,0,0,"no hypervisor: as a processor without one"},
    {0x80000000u,0x80000000u,0x80000008u,0x68747541u,0x444d4163u,0x69746e65u,"max extended leaf + vendor"},
    {0x80000001u,0x80000001u,STOCK_CPU_SIGNATURE,0,STOCK_CPU_EXT_ECX,STOCK_CPU_EXT_EDX,"extended features"},
    {STOCK_CPUID_TAKEN_FIRST,STOCK_CPUID_TAKEN_FIRST+StockCpuidTakenLeaves-1u,0,0,0,0,"name, caches and TLBs: the machine's"},
    {0x80000007u,0x80000007u,0,0,0,0,"no power management or RAS features"},
    {0x80000008u,0x80000008u,0x3020u,STOCK_CPU_EXT8_EBX,0,0,"48-bit linear, 32-bit physical, no EFER.LMSLE"},
    {0x80000009u,0x8000ffffu,0,0,0,0,"reserved extended leaves"}
};
enum { StockCpuidRowCount=sizeof(stock_cpuid_rows)/sizeof(stock_cpuid_rows[0]) };

/** Row that answers `leaf` (the guest's EAX at CPUID), or NULL when the
 * leaf is outside every row. Subleaf-independent; no side effects. */
static inline const StockCpuidRow *stock_cpuid_find(uint32_t leaf)
{
    unsigned lo=0, hi=StockCpuidRowCount;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        if (leaf<stock_cpuid_rows[mid].first) hi=mid;
        else if (leaf>stock_cpuid_rows[mid].last) lo=mid+1;
        else return &stock_cpuid_rows[mid];
    }
    return 0;
}

/** What stock_cpuid_answer() did. */
typedef enum {
    StockCpuidAnswered=0, /* a row lists the leaf; the four words are set */
    StockCpuidUnlisted,   /* no row lists the leaf; the four words are zero */
    StockCpuidBadVcpu     /* caller error in k or n; nothing is written */
} StockCpuidVerdict;

/** The four CPUID words of `leaf` as vCPU `k` of `n` reads them: the image's
 * for a taken leaf, else the leaf's row, and for n >= 2 the fields that
 * describe one package of n single-threaded cores (AMD APM vol. 3 (24594)
 * App. E, Table E-5, p. 2007):
 *  - Fn0000_0001 EBX[31:24] LocalApicId = k and EBX[23:16]
 *    LogicalProcessorCount = n (p. 1956); EDX[28] HTT = 1;
 *  - Fn8000_0001 ECX[1] CmpLegacy = 1;
 *  - Fn8000_0008 ECX[7:0] NC = n-1 and ECX[15:12] ApicIdSize = the least s
 *    with 2^s >= n (p. 1985: 2^ApicIdSize is the number of IDs of the
 *    package; zero would mean the legacy method).
 * With n = 1 every word is the row's or the image's.
 * @param image the board's image (stock_cpuid_take).
 * @param leaf guest EAX at CPUID; every row ignores ECX.
 * @param k    index of the asking vCPU, which is its guest APIC ID.
 * @param n    vCPU count, 1..255: the 8-bit APIC ID without the broadcast
 *             FFh.
 * @param w    receives EAX, EBX, ECX, EDX.
 * A count of 0 or above 255, or k >= n, is refused and not clamped. Pure. */
static inline StockCpuidVerdict stock_cpuid_answer(const StockCpuidImage *image, uint32_t leaf, unsigned k, unsigned n,
                                                   uint32_t w[4])
{
    if (!n || n>255u || k>=n) return StockCpuidBadVcpu;
    const uint32_t taken=leaf-STOCK_CPUID_TAKEN_FIRST; /* wraps below the first */
    if (taken<StockCpuidTakenLeaves) {
        for (unsigned i=0;i<4;++i) w[i]=image->word[taken][i];
        return StockCpuidAnswered;
    }
    const StockCpuidRow *row=stock_cpuid_find(leaf);
    w[0]=row?row->eax:0; w[1]=row?row->ebx:0; w[2]=row?row->ecx:0; w[3]=row?row->edx:0;
    if (!row) return StockCpuidUnlisted;
    if (n>1u) {
        if (leaf==1u) {
            w[1]=(w[1]&0x0000ffffu)|(n<<16)|(k<<24);
            w[3]|=1u<<28;
        } else if (leaf==0x80000001u) w[2]|=1u<<1;
        else if (leaf==0x80000008u) {
            unsigned size=0;
            while ((1u<<size)<n) ++size;
            w[2]=(w[2]&~0xf0ffu)|(size<<12)|(n-1u);
        }
    }
    return StockCpuidAnswered;
}
#endif
