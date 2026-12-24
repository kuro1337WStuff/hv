/** @file What single instructions cost, for the image of `build.cmd inplace cost`: the
 * table of rows, which of them the processor offers, and the arithmetic of the numbers.
 *
 * Pure: no instruction of the machine, no access to it. ip_cost_run.h times the rows with
 * the loops of ip_cost.asm and prints them. Host test: lab/tests/ip_cost_test.c.
 *
 * "p." is a physical page of AMD APM vols. 1-5: vol. 2 is 24593 Rev. 3.46, vol. 3 is
 * 24594 Rev. 3.39. */
#ifndef HV_IP_COST_H
#define HV_IP_COST_H
#include <stdint.h>

enum {
    IpCostRuns = 1024,    /**< turns of the loop of one sample */
    IpCostRunsCache = 64, /**< of WBINVD, which writes the caches back (p. 1839) */
    IpCostSamples = 15    /**< samples of a row */
};

/** The loop of a row (ip_cost.asm). */
typedef enum {
    IpCostEmpty, IpCostRdtsc, IpCostRdtscp, IpCostCpuid, IpCostRdmsr,
    IpCostWrmsr,   /**< writes the value the MSR has */
    IpCostCommand, /**< WRMSR of 1 to a register that is write-only */
    IpCostFromCr0, IpCostToCr0, IpCostToCr3, IpCostFromCr4, IpCostToCr4, IpCostFromCr8, IpCostToCr8,
    IpCostInvlpg, IpCostWbinvd, IpCostSwapgs, IpCostIn,
    IpCostRead,    /**< of a local APIC register */
    IpCostWrite,   /**< of zero to a local APIC register */
    IpCostPause, IpCostKinds
} IpCostKind;

/** What a row needs of the processor and the machine; ip_cost_offered(). */
typedef enum {
    IpCostNothing, IpCostTsc, IpCostTscp, IpCostSpec, IpCostBarrier, IpCostLong, IpCostSyscall, IpCostAux,
    IpCostApic, IpCostPort, IpCostXapic, IpCostIdle
} IpCostNeed;

typedef struct {
    const char *name;
    uint32_t at;        /**< the MSR, or the offset of the local APIC register */
    uint8_t kind, need; /**< IpCostKind, IpCostNeed */
} IpCostRow;

/** The table, in the order of the run and of the lines; row 0 is the empty loop. MSR
 * numbers: p. 1228 (48h and 49h: pp. 530 and 532). APIC offsets: p. 1125. */
static const IpCostRow ip_cost_rows[] = {
    {"EMPTY", 0, IpCostEmpty, IpCostNothing},
    {"RDTSC", 0, IpCostRdtsc, IpCostTsc},
    {"RDTSCP", 0, IpCostRdtscp, IpCostTscp},
    {"CPUID0", 0, IpCostCpuid, IpCostNothing},
    {"RDMSR-SPECCTRL", 0x48, IpCostRdmsr, IpCostSpec},
    {"WRMSR-SPECCTRL", 0x48, IpCostWrmsr, IpCostSpec},
    {"RDMSR-EFER", 0xc0000080u, IpCostRdmsr, IpCostLong},
    {"WRMSR-EFER", 0xc0000080u, IpCostWrmsr, IpCostLong},
    {"RDMSR-FSBASE", 0xc0000100u, IpCostRdmsr, IpCostLong},
    {"WRMSR-FSBASE", 0xc0000100u, IpCostWrmsr, IpCostLong},
    {"RDMSR-GSBASE", 0xc0000101u, IpCostRdmsr, IpCostLong},
    {"WRMSR-GSBASE", 0xc0000101u, IpCostWrmsr, IpCostLong},
    {"RDMSR-KERNELGSBASE", 0xc0000102u, IpCostRdmsr, IpCostLong},
    {"WRMSR-KERNELGSBASE", 0xc0000102u, IpCostWrmsr, IpCostLong},
    {"RDMSR-TSCAUX", 0xc0000103u, IpCostRdmsr, IpCostAux},
    {"WRMSR-TSCAUX", 0xc0000103u, IpCostWrmsr, IpCostAux},
    {"RDMSR-LSTAR", 0xc0000082u, IpCostRdmsr, IpCostSyscall},
    {"WRMSR-LSTAR", 0xc0000082u, IpCostWrmsr, IpCostSyscall},
    {"RDMSR-APICBASE", 0x1b, IpCostRdmsr, IpCostApic},
    {"WRMSR-PREDCMD", 0x49, IpCostCommand, IpCostBarrier},
    {"MOV-TO-CR3", 0, IpCostToCr3, IpCostNothing},
    {"MOV-FROM-CR0", 0, IpCostFromCr0, IpCostNothing},
    {"MOV-TO-CR0", 0, IpCostToCr0, IpCostNothing},
    {"MOV-FROM-CR4", 0, IpCostFromCr4, IpCostNothing},
    {"MOV-TO-CR4", 0, IpCostToCr4, IpCostNothing},
    {"MOV-FROM-CR8", 0, IpCostFromCr8, IpCostNothing}, /* CR8 is there in 64-bit mode (p. 514) */
    {"MOV-TO-CR8", 0, IpCostToCr8, IpCostNothing},
    {"INVLPG", 0, IpCostInvlpg, IpCostNothing},
    {"WBINVD", 0, IpCostWbinvd, IpCostNothing},
    {"SWAPGS", 0, IpCostSwapgs, IpCostLong}, /* 64-bit mode only (p. 1811) */
    {"IN-PMTIMER", 0, IpCostIn, IpCostPort},
    {"APIC-ID", 0x20, IpCostRead, IpCostXapic},
    {"APIC-EOI", 0xb0, IpCostWrite, IpCostIdle},
    {"PAUSE", 0, IpCostPause, IpCostNothing},
};
enum { IpCostRowCount = sizeof ip_cost_rows / sizeof ip_cost_rows[0] };

/** What the choice of rows depends on. A CPUID word is 0 where the leaf is not there. */
typedef struct {
    uint32_t std1_d;    /**< Fn0000_0001_EDX (pp. 1957-1958) */
    uint32_t std7_c;    /**< Fn0000_0007_ECX, subleaf 0 (p. 1961) */
    uint32_t ext1_d;    /**< Fn8000_0001_EDX (pp. 1975-1976) */
    uint32_t ext8_b;    /**< Fn8000_0008_EBX (p. 1984) */
    uint64_t apic_base; /**< MSR 1Bh; 0 where CPUID has no APIC */
    uint16_t pm_port;   /**< the I/O port of the ACPI PM timer; 0: it is a register in memory */
    uint8_t in_service; /**< the local APIC has an interrupt in service */
} IpCostFacts;

/** May the row run? A row that may not is printed as absent and none of its instructions
 * is executed. */
static inline int ip_cost_offered(const IpCostRow *row, const IpCostFacts *f)
{
    /* RDMSR and WRMSR: Fn0000_0001_EDX[MSR] (p. 1958). */
    if ((row->kind == IpCostRdmsr || row->kind == IpCostWrmsr || row->kind == IpCostCommand) && !(f->std1_d >> 5 & 1))
        return 0;
    /* The registers are in memory with AE (bit 11) set and EXTD (bit 10) clear (p. 1124);
     * in x2APIC mode they are not (p. 1151). */
    const int xapic = (f->apic_base & 0xc00) == 0x800;
    switch ((IpCostNeed)row->need) {
    case IpCostNothing: return 1;
    case IpCostTsc: return (f->std1_d | f->ext1_d) >> 4 & 1; /* either leaf (vol. 3 p. 1769) */
    case IpCostTscp: return f->ext1_d >> 27 & 1;             /* RDTSCP (p. 1771) */
    /* SPEC_CTRL has a bit for IBRS, STIBP, SSBD and PSFD, each with its own flag
     * (pp. 530-532). That one flag is enough for the register is our reading. */
    case IpCostSpec: return (f->ext8_b & (1u << 14 | 1u << 15 | 1u << 24 | 1u << 28)) != 0;
    case IpCostBarrier: return f->ext8_b >> 12 & 1;          /* IBPB (p. 533) */
    case IpCostLong: return f->ext1_d >> 29 & 1;             /* LM */
    case IpCostSyscall: return (f->ext1_d >> 29 & 1) && (f->ext1_d >> 11 & 1); /* LM and SysCallSysRet */
    /* "RDPID instruction and TSC_AUX MSR support" (p. 1962), or RDTSCP, which reads it. */
    case IpCostAux: return (f->ext1_d >> 27 & 1) || (f->std7_c >> 22 & 1);
    case IpCostApic: return f->std1_d >> 9 & 1;              /* APIC (p. 1958) */
    case IpCostPort: return f->pm_port != 0;
    case IpCostXapic: return xapic;
    /* A write of EOI ends the interrupt in service (p. 1146): only where there is none. */
    case IpCostIdle: return xapic && !f->in_service;
    }
    return 0;
}

static inline uint32_t ip_cost_runs(uint8_t kind) { return kind == IpCostWbinvd ? IpCostRunsCache : IpCostRuns; }
/** The instructions a sample times: SWAPGS runs twice in each turn, which leaves GS.base
 * and KernelGSbase as they were (p. 1811). */
static inline uint32_t ip_cost_instructions(uint8_t kind) { return ip_cost_runs(kind) * (kind == IpCostSwapgs ? 2 : 1); }

typedef struct { uint64_t min, median; } IpCostStat;

/** Least and median of `n` > 0 samples, which are sorted in place. The median of an even
 * count is the mean of the two in the middle, rounded down. */
static inline IpCostStat ip_cost_stat(uint64_t *sample, unsigned n)
{
    for (unsigned i = 1; i < n; ++i) {
        const uint64_t x = sample[i];
        unsigned j = i;
        for (; j && sample[j - 1] > x; --j) sample[j] = sample[j - 1];
        sample[j] = x;
    }
    const uint64_t low = sample[(n - 1) / 2], high = sample[n / 2];
    const IpCostStat stat = {sample[0], low + (high - low) / 2};
    return stat;
}

/** Counts for one instruction: what the loop took beyond the empty one, divided by the
 * number of instructions, rounded down; never below zero. */
static inline uint64_t ip_cost_one(uint64_t loop, uint64_t empty, uint64_t instructions)
{
    return loop > empty ? (loop - empty) / instructions : 0;
}
/** ip_cost_one() of the least and of the median, each against the empty loop's own. */
static inline IpCostStat ip_cost_each(IpCostStat loop, IpCostStat empty, uint64_t instructions)
{
    const IpCostStat stat = {ip_cost_one(loop.min, empty.min, instructions),
                             ip_cost_one(loop.median, empty.median, instructions)};
    return stat;
}

/** The exits of a row from the hypervisor's count asked before and behind it. A request is
 * an exit itself and counted before it is answered (IpExit, ip_host.h): the second one is
 * in the difference, and taken off. */
static inline uint64_t ip_cost_exits(uint64_t before, uint64_t behind) { return behind - before - 1; }
#endif
