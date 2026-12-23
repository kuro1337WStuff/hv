/** @file CPUID leaf policy of the stock virtual CPU (EXITCODE 72h).
 * AMD APM vol. 3 (24594 Rev. 3.39) CPUID instruction and Appendix E; vol. 2
 * (24593 Rev. 3.46) §15.9, Table 15-7, p. 998 (CPUID intercept). Pure data and
 * lookup: <stdint.h> only.
 *
 * Three sources, one per word:
 *  - the table: feature words the board decides;
 *  - the machine: family, model and stepping, the processor name, the cache
 *    and TLB leaves, the largest functions, which topology leaves exist and
 *    the flags of the *_TAKEN masks, read once at boot (stock_cpuid_capture,
 *    stock_cpu_exit.h) and kept in a StockCpuidImage, so that no CPUID exit
 *    executes CPUID;
 *  - the board: every processor count and APIC ID, from the vCPU count and
 *    the asking vCPU's index.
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

/* Fn0000_0001_EDX: FPU DE PSE TSC MSR PAE MCE CX8 APIC MTRR PGE MCA CMOV PAT
 * CLFSH MMX FXSR SSE SSE2. AMD's extended EDX repeats the shared features,
 * FPU DE PSE TSC MSR PAE MCE CX8 APIC MTRR PGE MCA CMOV PAT MMX FXSR, each
 * "same as" its Fn0000_0001_EDX bit (vol. 3 §E.4.2, physical pp. 1976-1977);
 * its bits 11/20/29 are SYSCALL/NX/LM. SSE, SSE2 and CLFSH have no bit there.
 * Fn0000_0001_ECX: SSE3 SSSE3 CX16 SSE4.1 SSE4.2 POPCNT.
 * Fn8000_0008_EBX: EferLmsleUnsupported on every machine (vol. 3 p. 1984), so
 * that a write of EFER.LMSLE is #GP (vol. 2 p. 520). */
#define STOCK_CPU_BASIC_EDX 0x0789F3FDu
#define STOCK_CPU_BASIC_ECX (0x1u|0x200u|0x2000u|0x80000u|0x100000u|0x800000u)
#define STOCK_CPU_EXT_ECX 0x00000001u /* LAHF/SAHF */
#define STOCK_CPU_EXT_EDX   0x2191fbfdu
#define STOCK_CPU_EXT8_EBX  (1u<<20)
/* Flags the guest reads as the machine has them: each states a property of the
 * processor, or names instructions that no row of STOCK_INTERCEPT_POLICY
 * intercepts, and holds in the guest without any work of the board.
 * Fn0000_0001_ECX: PCLMULQDQ, AES, RDRAND (vol. 3 pp. 1956-1957). MOVBE stays
 * off: the device decoder (stock_mmio_exit.h) takes MOV and MOVZX only.
 * Fn0000_0001_EDX: SysEnterSysExit (p. 1958). PSE36 stays off: it promises
 * physical address bits 39:32, and the board says 32 bits.
 * Fn0000_0007_EBX_x0: BMI1, BMI2, ERMS, ADX, CLFLUSHOPT, CLWB, SHA (p. 1961).
 * BMI instructions have a VEX prefix, but the exception tables do not name
 * CR4.OSXSAVE = 0 as a cause of #UD (pp. 1423, 1425, 1462, 1609). RDSEED,
 * EBX[18], stays off on every machine: on Zen 5 its 16-bit and 32-bit forms
 * can return 0 with CF = 1, which means a valid value (p. 1637). That is
 * AMD-SB-7055, seen on Family 1Ah Model 44h with microcode 0B404032h, and
 * hiding the flag is one of the workarounds AMD names there. A rule by family,
 * model and microcode would have to be kept up to date.
 * Fn0000_0007_ECX_x0: GFNI (p. 1962).
 * Fn0000_0007_EDX_x0: FSRM, which the manual of Family 1Ah Model 44h lists
 * (57896 Rev. 3.00, p. 72) and vol. 3 p. 1962 leaves reserved.
 * Fn8000_0001_ECX: ABM, SSE4A, MisAlignSse, 3DNowPrefetch (p. 1975),
 * TopologyExtensions (p. 1974).
 * Fn8000_0001_EDX: MmxExt (p. 1976).
 * Fn8000_001A_EAX: FP128, MOVU, FP256, FP512 (pp. 1989-1990).
 * Fn8000_0008_EBX: BTC_NO, RstrFpErrPtrs (pp. 1984-1985).
 * Fn8000_0021_EAX: SRSO_USER_KERNEL_NO, SRSO_NO, Opcode0F017Reclaim,
 * L2TlbSizeX32, which scales the TLB sizes of Fn8000_0006, NoSmmCtlMSR,
 * NullSelectClearsBase, VERW_CLEAR, LFenceAlwaysSerializing,
 * FsGsBaseWriteNotSerializing, FastShortRepStosb, FastShortRepeCmpsb,
 * AMD_ERMSB, FAST_REP_SCASB and PREFETCHI (pp. 2001-2002). With NoSmmCtlMSR set the
 * SMM_CTL MSR, C001_0116h, does not exist (vol. 2 §15.30.3, p. 1071); the board
 * has no row for it on any machine and answers #GP (stock_exit_msr.h). */
#define STOCK_CPU_TOPOLOGY_EXTENSIONS (1u<<22)
#define STOCK_CPU_BASIC_ECX_TAKEN   0x42000002u
#define STOCK_CPU_BASIC_EDX_TAKEN   0x00000800u
#define STOCK_CPU_STRUCT7_EBX_TAKEN 0x21880308u
#define STOCK_CPU_STRUCT7_ECX_TAKEN 0x00000100u
#define STOCK_CPU_STRUCT7_EDX_TAKEN 0x00000010u
#define STOCK_CPU_EXT_ECX_TAKEN     0x000001e0u /* and TopologyExtensions, on a condition */
#define STOCK_CPU_EXT_EDX_TAKEN     0x00400000u
#define STOCK_CPU_EXT8_EBX_TAKEN    0x20000004u
#define STOCK_CPU_EXT1A_EAX_TAKEN   0x0000000fu
#define STOCK_CPU_EXT21_EAX_TAKEN   0x6019ce66u
/* Every bit of Fn8000_0001_ECX that a guest can read, but CmpLegacy, which
 * several vCPUs add: the board's own and the machine's. stock_cpuid_take()
 * takes no bit that is not here, and stock_svm_ud.h asserts on it. */
#define STOCK_CPU_EXT_ECX_SHOWN (STOCK_CPU_EXT_ECX|STOCK_CPU_EXT_ECX_TAKEN|STOCK_CPU_TOPOLOGY_EXTENSIONS)

/** Does the guest's CPUID show SVM (Fn8000_0001_ECX[2])? That is, was SVM
 * offered: for every rule that depends on what the guest was told, not on what
 * the processor has. It is not the condition for #UD. VMRUN, VMLOAD, VMSAVE,
 * CLGI, VMMCALL and INVLPGA are #UD while EFER.SVME is 0, offered or not, and
 * SKINIT and STGI while SVME and Fn8000_0001_ECX[SKINIT] both are (vol. 2
 * §15.4, p. 984). The two agree as long as the guest cannot set SVME; a board
 * that offers SVM needs a second predicate that reads the vCPU's own SVME.
 * Pure. */
static inline int stock_cpuid_shows_svm(void) { return (STOCK_CPU_EXT_ECX>>2)&1; }

/** The leaves whose words are the machine's: 8000_0002h-8000_0004h, the
 * processor name; 8000_0005h, L1 caches and TLBs; 8000_0006h, L2 TLBs, L2 and
 * L3 (vol. 3 §E.4.3-§E.4.5, pp. 1977-1981). */
#define STOCK_CPUID_TAKEN_FIRST 0x80000002u
enum { StockCpuidTakenLeaves=5, StockCpuidTakenL3=4 /* index of 8000_0006h */,
       StockCpuidListed=8 /* subleaves kept of Fn8000_001D and of Fn8000_0026 */ };

/** What the board read of the first processor, once, before the first entry.
 * A leaf the processor does not have is zero here. */
typedef struct {
    uint32_t max_std, max_ext, signature;
    uint32_t basic_ecx, basic_edx, ext_ecx, ext_edx;
    uint32_t struct7[4];                        /* Fn0000_0007_x0 */
    uint32_t word[StockCpuidTakenLeaves][4];    /* EAX, EBX, ECX, EDX of the taken leaves */
    uint32_t topology_ebx;                      /* Fn0000_000B_EBX_x0 */
    uint32_t ext8_ebx, ext1a_eax, ext21_eax;    /* Fn8000_0008_EBX, Fn8000_001A_EAX, Fn8000_0021_EAX */
    uint32_t cache[StockCpuidListed][4];        /* Fn8000_001D from subleaf 0 up to cache type 0 */
    uint32_t level_ecx[StockCpuidListed];       /* Fn8000_0026_ECX from subleaf 0 up to level type 0 */
} StockCpuidMachine;

/** The machine's part of the guest's CPUID. One per board, written before the
 * first entry and only read afterwards. Cold: zero, which answers what the
 * table and the vCPU count give alone, without a signature or a topology
 * leaf.
 * `signature` is family, model and stepping: Fn0000_0001_EAX, the same word in
 * Fn8000_0001_EAX (vol. 3 pp. 1955, 1973), and RDX after RESET and after INIT
 * (vol. 2 Table 14-1, p. 966; §14.2.1, p. 968). All of them read this member. */
typedef struct {
    uint32_t word[StockCpuidTakenLeaves][4];
    uint32_t max_std, max_ext, signature;
    uint32_t topology;                          /* 1: Fn0000_000B exists */
    uint32_t struct7_max;                       /* Fn0000_0007_EAX_x0 MaxSubFn */
    uint32_t basic_ecx, basic_edx, struct7_ebx, struct7_ecx, struct7_edx; /* the machine's flags within the masks above, */
    uint32_t ext_ecx, ext_edx, ext8_ebx, ext1a_eax, ext21_eax;            /* these too */
    uint32_t cache[StockCpuidListed][4];        /* NumSharingCache zero; zero behind the last cache */
    uint32_t level[StockCpuidListed];           /* LevelType of Fn8000_0026; zero behind the last level */
} StockCpuidImage;

/** What RDMSR of C001_0030h + `i` gives, `i` 0 to 5: eight characters of the
 * processor name, the first in the lowest byte. The manual lists the six MSRs
 * as support of the CPUID name string (vol. 2 Table A-9, p. 1237) and leaves
 * the layout to the model's own manual; that of Family 1Ah Model 44h says that
 * CPUID returns their state, block by block (57896 Rev. 3.00, p. 207). Pure. */
static inline uint64_t stock_cpuid_name_msr(const StockCpuidImage *image, unsigned i)
{
    const uint32_t *half=&image->word[i>>1][(i&1u)<<1];
    return (uint64_t)half[1]<<32|half[0];
}

/** Fill `image` from `machine`. The words of the taken leaves are the
 * machine's, with one exception.
 * Fn8000_0006_EDX[31:18] L3Size, in units of 512 KB, covers the L3 "shared
 * by all logical processors in the package" (vol. 3 p. 1981), which on a
 * package with several L3 caches is their sum. The board shows one L3, so the
 * field becomes the size of one: ways * partitions * line size * sets, each
 * field of Fn8000_001D plus one (pp. 1993-1994). It stays the machine's when
 * no subleaf describes a level 3 cache, when that cache is fully associative
 * (the set count is not valid then), and when one L3 is not smaller.
 * Fn8000_001D comes without its sharing counts, which are the board's, and
 * without its reserved bits, EAX[31:26], EAX[13:10] and EDX[31:2] (pp.
 * 1993-1995). The list of Fn8000_0026 ends at the first level type that is
 * reserved, 0 or above 4 (p. 2006). TopologyExtensions comes only when both
 * leaves it stands for exist. Pure. */
static inline void stock_cpuid_take(const StockCpuidMachine *machine, StockCpuidImage *image)
{
    volatile uint32_t *to=&image->word[0][0]; /* volatile: no memcpy call in a freestanding build */
    const uint32_t *from=&machine->word[0][0], *l3=0;
    for (unsigned i=0;i<StockCpuidTakenLeaves*4u;++i) to[i]=from[i];
    image->max_std=machine->max_std; image->max_ext=machine->max_ext; image->signature=machine->signature;
    image->topology=(machine->topology_ebx&0xffffu)!=0;
    image->basic_ecx=machine->basic_ecx&STOCK_CPU_BASIC_ECX_TAKEN;
    image->basic_edx=machine->basic_edx&STOCK_CPU_BASIC_EDX_TAKEN;
    image->struct7_max=machine->struct7[0];
    image->struct7_ebx=machine->struct7[1]&STOCK_CPU_STRUCT7_EBX_TAKEN;
    image->struct7_ecx=machine->struct7[2]&STOCK_CPU_STRUCT7_ECX_TAKEN;
    image->struct7_edx=machine->struct7[3]&STOCK_CPU_STRUCT7_EDX_TAKEN;
    image->ext_ecx=machine->ext_ecx&STOCK_CPU_EXT_ECX_SHOWN&(machine->max_ext>=0x8000001eu ? ~0u : ~STOCK_CPU_TOPOLOGY_EXTENSIONS);
    image->ext_edx=machine->ext_edx&STOCK_CPU_EXT_EDX_TAKEN;
    image->ext1a_eax=machine->ext1a_eax&STOCK_CPU_EXT1A_EAX_TAKEN;
    image->ext8_ebx=machine->ext8_ebx&STOCK_CPU_EXT8_EBX_TAKEN;
    image->ext21_eax=machine->ext21_eax&STOCK_CPU_EXT21_EAX_TAKEN;
    for (unsigned i=0, caches=1, levels=1;i<StockCpuidListed;++i) {
        const uint32_t *cache=machine->cache[i], type=(machine->level_ecx[i]>>8)&0xffu;
        caches=caches && (cache[0]&0x1fu);
        levels=levels && type-1u<4u;
        image->cache[i][0]=caches ? cache[0]&0x3ffu : 0;
        image->cache[i][1]=caches ? cache[1] : 0;
        image->cache[i][2]=caches ? cache[2] : 0;
        image->cache[i][3]=caches ? cache[3]&3u : 0;
        image->level[i]=levels ? type : 0;
        if (caches && !l3 && ((cache[0]>>5)&7)==3) l3=cache;
    }
    if (!l3 || (l3[0]&(1u<<9))) return;
    const uint64_t units=(((uint64_t)(l3[1]>>22)+1)*(((l3[1]>>12)&0x3ffu)+1)*((l3[1]&0xfffu)+1)*((uint64_t)l3[2]+1))>>19;
    const uint32_t edx=machine->word[StockCpuidTakenL3][3];
    if (units && units<(edx>>18)) image->word[StockCpuidTakenL3][3]=(edx&0x3ffffu)|((uint32_t)units<<18);
}

/** One policy row for the inclusive leaf range [first,last]: the table's part
 * of the answer, the same for every subleaf. Exact rows have first == last.
 * What the image and the vCPU count add is in stock_cpuid_answer(); a row over
 * leaves that are theirs alone holds zeros. */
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
    {0x00000000u,0x00000000u,6u,0x68747541u,0x444d4163u,0x69746e65u,"max standard leaf, at least 6, + vendor"},
    {0x00000001u,0x00000001u,0,(1u<<16)|(8u<<8),STOCK_CPU_BASIC_ECX,STOCK_CPU_BASIC_EDX,
        "machine's signature, 64-byte CLFLUSH line, features"},
    {0x00000002u,0x00000005u,0,0,0,0,"reserved standard leaves"},
    {0x00000006u,0x00000006u,0x4u,0,0,0,"ARAT: always-running APIC timer"},
    {0x00000007u,0x00000007u,0,0,0,0,"structured extended features: the machine's flags, subleaf 0"},
    {0x00000008u,0x0000ffffu,0,0,0,0,"0Bh: topology; the others empty"},
    {0x40000000u,0x4000ffffu,0,0,0,0,"no hypervisor: as a processor without one"},
    {0x80000000u,0x80000000u,0x80000008u,0x68747541u,0x444d4163u,0x69746e65u,"max extended leaf, at least 8000_0008h, + vendor"},
    {0x80000001u,0x80000001u,0,0,STOCK_CPU_EXT_ECX,STOCK_CPU_EXT_EDX,"machine's signature, extended features"},
    {STOCK_CPUID_TAKEN_FIRST,STOCK_CPUID_TAKEN_FIRST+StockCpuidTakenLeaves-1u,0,0,0,0,"name, caches and TLBs: the machine's"},
    {0x80000007u,0x80000007u,0,0,0,0,"no power management or RAS features"},
    {0x80000008u,0x80000008u,0x3020u,STOCK_CPU_EXT8_EBX,0,0,"48-bit linear, 32-bit physical, no EFER.LMSLE"},
    {0x80000009u,0x8000ffffu,0,0,0,0,"1Dh, 1Eh, 26h: topology; 1Ah, 21h: machine's flags; the others empty"}
};
enum { StockCpuidRowCount=sizeof(stock_cpuid_rows)/sizeof(stock_cpuid_rows[0]) };

/** Row that covers `leaf` (the guest's EAX at CPUID), or NULL when the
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

/** Bits of an APIC ID that tell `n` processors apart: the least s with 2^s >= n.
 * `n` is 1..255. */
static inline unsigned stock_cpuid_id_bits(unsigned n)
{
    unsigned s=0;
    while ((1u<<s)<n) ++s;
    return s;
}

/** What stock_cpuid_answer() did. */
typedef enum {
    StockCpuidAnswered=0, /* a row lists the leaf; the four words are set */
    StockCpuidUnlisted,   /* no row lists the leaf; the four words are zero */
    StockCpuidBadVcpu     /* caller error in k or n; nothing is written */
} StockCpuidVerdict;

/** The four CPUID words of `leaf` as vCPU `k` of `n` reads them: the image's
 * for a taken leaf, else the leaf's row with the machine's flags and, when
 * they are larger, its largest functions. The board is one package of n
 * single-threaded cores with APIC IDs 0 to n-1 that share one L3; s is
 * stock_cpuid_id_bits(n). For n >= 2 (AMD APM vol. 3 (24594) App. E, Table E-5,
 * p. 2007):
 *  - Fn0000_0001 EBX[31:24] LocalApicId = k and EBX[23:16]
 *    LogicalProcessorCount = n (p. 1956); EDX[28] HTT = 1;
 *  - Fn8000_0001 ECX[1] CmpLegacy = 1;
 *  - Fn8000_0008 ECX[7:0] NC = n-1 and ECX[15:12] ApicIdSize = s (p. 1985:
 *    2^ApicIdSize is the number of IDs of the package; zero would mean the
 *    legacy method).
 * For every n, and only on a machine that has the leaf:
 *  - Fn0000_0007 (pp. 1960-1962): subleaf 0 the machine's largest subleaf and
 *    its flags; every other subleaf zero, none of its features is offered;
 *  - Fn0000_000B (pp. 1963-1965): subleaf 0 the thread level, one thread and
 *    width 0; subleaf 1 the core level, n and width s; EDX the APIC ID;
 *  - Fn8000_001D (pp. 1993-1995): the machine's caches; an L3 is shared by n,
 *    every other cache by nobody;
 *  - Fn8000_001E (pp. 1995-1996): APIC ID k, compute unit k with one thread,
 *    node 0 of one;
 *  - Fn8000_0026 (pp. 2005-2006): the machine's level types; the core level
 *    has one processor and width 0, every level above it n and s. All cores
 *    are alike, so the fields for unlike ones are zero.
 * Behind the last level of Fn0000_000B and Fn8000_0026 the manual fixes EAX
 * and the level type, both zero. ECX[7:0] = subleaf and EDX = APIC ID there
 * are what a Family 1Ah Model 44h processor was observed to return.
 * @param image the board's image (stock_cpuid_take).
 * @param leaf guest EAX at CPUID.
 * @param sub  guest ECX at CPUID; an input of the four leaves with subleaves.
 * @param k    index of the asking vCPU, which is its guest APIC ID.
 * @param n    vCPU count, 1..255: the 8-bit APIC ID without the broadcast
 *             FFh.
 * @param w    receives EAX, EBX, ECX, EDX.
 * A count of 0 or above 255, or k >= n, is refused and not clamped. Pure. */
static inline StockCpuidVerdict stock_cpuid_answer(const StockCpuidImage *image, uint32_t leaf, uint32_t sub, unsigned k,
                                                   unsigned n, uint32_t w[4])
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
    switch (leaf) {
    case 0x00000000u: if (image->max_std>w[0]) w[0]=image->max_std; break;
    case 0x80000000u: if (image->max_ext>w[0]) w[0]=image->max_ext; break;
    case 0x00000001u:
        w[0]=image->signature; w[2]|=image->basic_ecx; w[3]|=image->basic_edx;
        if (n>1u) { w[1]=(w[1]&0x0000ffffu)|(n<<16)|(k<<24); w[3]|=1u<<28; }
        break;
    case 0x00000007u:
        if (!sub) { w[0]=image->struct7_max; w[1]=image->struct7_ebx; w[2]=image->struct7_ecx; w[3]=image->struct7_edx; }
        break;
    case 0x0000000bu:
        if (!image->topology) break;
        if (sub<2u) { w[0]=sub ? stock_cpuid_id_bits(n) : 0; w[1]=sub ? n : 1u; w[2]=(sub+1u)<<8; }
        w[2]|=sub&0xffu; w[3]=k;
        break;
    case 0x80000001u: w[0]=image->signature; w[2]|=image->ext_ecx|(n>1u ? 1u<<1 : 0); w[3]|=image->ext_edx; break;
    case 0x80000008u:
        w[1]|=image->ext8_ebx;
        if (n>1u) w[2]=(w[2]&~0xf0ffu)|(stock_cpuid_id_bits(n)<<12)|(n-1u);
        break;
    case 0x8000001au: w[0]=image->ext1a_eax; break;
    case 0x8000001du:
        if (!(image->ext_ecx&STOCK_CPU_TOPOLOGY_EXTENSIONS) || sub>=StockCpuidListed) break;
        for (unsigned i=0;i<4;++i) w[i]=image->cache[sub][i];
        if (((w[0]>>5)&7)==3) w[0]|=(n-1u)<<14;
        break;
    case 0x8000001eu:
        if (image->ext_ecx&STOCK_CPU_TOPOLOGY_EXTENSIONS) w[0]=w[1]=k;
        break;
    case 0x80000021u: w[0]=image->ext21_eax; break;
    case 0x80000026u: {
        if (!image->level[0]) break;
        const uint32_t type=sub<StockCpuidListed ? image->level[sub] : 0;
        if (type) { w[0]=type==1u ? 0 : stock_cpuid_id_bits(n); w[1]=type==1u ? 1u : n; }
        w[2]=(type<<8)|(sub&0xffu); w[3]=k;
        break;
    }
    default: break;
    }
    return StockCpuidAnswered;
}
#endif
