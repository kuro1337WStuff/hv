/** @file CPUID leaf policy of the stock virtual CPU (EXITCODE 72h).
 * AMD APM vol. 3 (24594) CPUID instruction and Appendix E; vol. 2 §15.9
 * (CPUID intercept). Pure data and lookup: <stdint.h> only.
 *
 * No host CPUID word reaches the guest: every answer is a constant.
 * Exact rows carry feature words; Reserved rows answer zero for a whole
 * function-number range that the virtual CPU declares empty. A leaf
 * outside every row has no row here and the handler (stock_exit_cpuid)
 * answers zero in all four registers. CPUID has no exception that fits
 * (vol. 3 CPUID: only #GP under HWCR[CpuidUserDis], physical p. 1500) and
 * the manual gives no value for a function number outside the standard and
 * extended ranges (§E.2, p. 1954): zero is this board's choice, like the
 * Reserved rows. */
#ifndef HV_STOCK_EXIT_CPUID_H
#define HV_STOCK_EXIT_CPUID_H
#include <stdint.h>

#define STOCK_CPU_SIGNATURE 0x00020f32u /* virtual FMS, also cold EDX */
/* Fn0000_0001_EDX: FPU DE PSE TSC MSR PAE MCE CX8 APIC MTRR PGE MCA CMOV PAT
 * CLFSH MMX FXSR SSE SSE2. AMD's extended EDX repeats the shared features,
 * FPU DE PSE TSC MSR PAE MCE CX8 APIC MTRR PGE MCA CMOV PAT MMX FXSR, each
 * "same as" its Fn0000_0001_EDX bit (vol. 3 §E.4.2, physical pp. 1976-1977);
 * its bits 11/20/29 are SYSCALL/NX/LM. SSE, SSE2 and CLFSH have no bit there.
 * Fn0000_0001_ECX: SSE3 SSSE3 CX16 SSE4.1 SSE4.2 POPCNT. */
#define STOCK_CPU_BASIC_EDX 0x0789F3FDu
#define STOCK_CPU_BASIC_ECX (0x1u|0x200u|0x2000u|0x80000u|0x100000u|0x800000u)
#define STOCK_CPU_EXT_ECX 0x00000001u /* LAHF/SAHF */
#define STOCK_CPU_EXT_EDX   0x2191fbfdu

/** One policy row for the inclusive leaf range [first,last]; ECX (subleaf)
 * is ignored by every row. Exact rows have first == last. */
typedef struct {
    uint32_t first, last;
    uint32_t eax, ebx, ecx, edx;
    const char *name;
} StockCpuidRow;

/* Ascending and disjoint. Values are those base c26ac33 answered during the
 * proven Windows boot, except the extended EDX, which now repeats every
 * shared flag of leaf 1. The Reserved rows make its former `default: zero`
 * explicit and bounded to the three architectural function-number ranges:
 * standard 0000_xxxxh, hypervisor 4000_xxxxh, extended 8000_xxxxh.
 * "AuthenticAMD" = EBX 68747541h, EDX 69746E65h, ECX 444D4163h.
 * No XSAVE, x2APIC, MONITOR, RDTSCP, SEV, SVM, 1-GiB pages, hypervisor bit
 * or host identifiers; PlatformAddressWidthFromCpuid uses its legacy 36-bit
 * fallback. */
static const StockCpuidRow stock_cpuid_rows[]={
    {0x00000000u,0x00000000u,6u,0x68747541u,0x444d4163u,0x69746e65u,"max standard leaf + vendor"},
    {0x00000001u,0x00000001u,STOCK_CPU_SIGNATURE,(1u<<16)|(8u<<8),STOCK_CPU_BASIC_ECX,STOCK_CPU_BASIC_EDX,
        "family/model, 64-byte CLFLUSH line, features"},
    {0x00000002u,0x00000005u,0,0,0,0,"reserved standard leaves"},
    {0x00000006u,0x00000006u,0x4u,0,0,0,"ARAT: always-running APIC timer"},
    {0x00000007u,0x00000007u,0,0,0,0,"structured extended features: none"},
    {0x00000008u,0x0000ffffu,0,0,0,0,"reserved standard leaves"},
    {0x40000000u,0x40000000u,0x40000000u,0x614c7648u,0x444d4162u,0x74736554u,"lab hypervisor id, no PV interface"},
    {0x40000001u,0x4000ffffu,0,0,0,0,"no hypervisor feature leaves"},
    {0x80000000u,0x80000000u,0x80000008u,0x68747541u,0x444d4163u,0x69746e65u,"max extended leaf + vendor"},
    {0x80000001u,0x80000001u,STOCK_CPU_SIGNATURE,0,STOCK_CPU_EXT_ECX,STOCK_CPU_EXT_EDX,"extended features"},
    {0x80000002u,0x80000007u,0,0,0,0,"no brand string, cache or power leaves"},
    {0x80000008u,0x80000008u,0x3020u,0,0,0,"48-bit linear, 32-bit physical"},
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
#endif
