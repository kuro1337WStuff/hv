/** @file What single instructions and short pieces of a kernel's entry cost, for the image of
 * `build.cmd inplace cost`: the table of rows, which of them the machine offers, the arithmetic
 * of the numbers, and the text of the one screen with the answer.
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
    IpCostSamples = 101,  /**< samples of a row: enough that the 99th percentile is not the greatest one */
    IpCostRuns = 256,     /**< turns of the loop of one sample */
    IpCostRunsCache = 8,  /**< of the rows that write the caches back (p. 1839), which may take long */
    IpCostRunsWait = 16,  /**< of the rows that wait for the APIC timer */
    IpCostVector = 0xf1,  /**< of the interrupts we send ourselves: in the highest class, so that CR8 = 14
                           *   holds back every other one that the local APIC delivers (p. 1145) */
    IpCostTimerCount = 100, /**< initial count of the APIC timer, with its divider at 1 */
    IpCostLimit = 110,    /**< hundredths: a row above this ratio is named on the screen */
    /** Counts for one instruction: a row that is not slower by more is not named, whatever its ratio.
     * The same instruction differs by some counts from pass to pass: in trial 459 (VMware nested
     * SVM) a read of CR0, without an exit, took 4 before and 8 behind the entry in one start, and
     * 8 and 4 in the next. 10 is more than twice that. The price: a step of up to 100 counts that
     * is slower by 10 or less is only on the serial line. */
    IpCostFloor = 10
};

/** The loop of a row (ip_cost.asm). */
typedef enum {
    IpCostEmpty, IpCostRdtsc, IpCostRdtscp, IpCostCpuid, IpCostRdmsr,
    IpCostWrmsr,   /**< writes the value the MSR has */
    IpCostCommand, /**< WRMSR of 1 to a register that is write-only */
    IpCostFromCr0, IpCostToCr0, IpCostToCr3, IpCostFromCr4, IpCostToCr4, IpCostFromCr8, IpCostToCr8,
    IpCostInvlpg, IpCostWbinvd, IpCostWbnoinvd, IpCostSwapgs, IpCostIn,
    IpCostRead,    /**< of a local APIC register */
    IpCostWrite,   /**< of zero to a local APIC register */
    IpCostPause,
    IpCostUd2,     /**< UD2, a handler that steps over it, IRETQ */
    IpCostInt3,    /**< INT3, a handler that does nothing, IRETQ */
    IpCostFault,   /**< an entry of a page table goes to 0, INVLPG, a read; the handler of #PF writes
                    *   the entry back, IRETQ, and the read runs again */
    IpCostRoots,   /**< two writes of CR3 with two different roots */
    IpCostKeep,    /**< the same with two PCIDs and bit 63 set: the translations stay (p. 622) */
    IpCostDrop,    /**< the same with bit 63 clear: those of the new PCID go (p. 622) */
    IpCostSyscall, /**< SYSRET to CPL 3, SYSCALL there, SWAPGS twice */
    IpCostEntry,   /**< the same, and between the two SWAPGS another CR3, SPEC_CTRL twice, CR3 back */
    IpCostSend,    /**< a message to ourselves until its handler has run, EOI in it */
    IpCostTimer,   /**< the APIC timer is started, and a loop waits for its interrupt */
    IpCostHalt,    /**< the same, waiting in HLT */
    IpCostKinds
} IpCostKind;

/** What a row needs of the processor and the machine; ip_cost_offered(). */
typedef enum {
    IpCostNothing, IpCostTsc, IpCostTscp, IpCostSpec, IpCostBarrier, IpCostLong, IpCostStar, IpCostAux,
    IpCostApic, IpCostPort, IpCostXapic, IpCostIdle, IpCostNoinvd, IpCostTables, IpCostPcid, IpCostUser,
    IpCostKernel, IpCostEvent
} IpCostNeed;

typedef struct {
    const char *name;   /**< at most IpCostName characters */
    uint32_t at;        /**< the MSR, or the offset of the local APIC register */
    uint8_t kind, need; /**< IpCostKind, IpCostNeed */
} IpCostRow;

/** The table, in the order of the run and of the lines; row 0 is the empty loop, and the timer's
 * row stands before that of HLT, which relies on it. MSR numbers: p. 1228 (48h and 49h: p. 530).
 * APIC offsets: p. 1125.
 *
 * SPEC_CTRL has no exit of ours in it. Where Fn8000_000A_EDX[SpecCtrl] (bit 20) is set, a guest's
 * write updates a register of the guest, which VMRUN loaded from the VMCB, and the processor
 * follows the OR of it and the host's (p. 1116). */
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
    {"RDMSR-LSTAR", 0xc0000082u, IpCostRdmsr, IpCostStar},
    {"WRMSR-LSTAR", 0xc0000082u, IpCostWrmsr, IpCostStar},
    {"RDMSR-APICBASE", 0x1b, IpCostRdmsr, IpCostApic},
    {"WRMSR-PREDCMD", 0x49, IpCostCommand, IpCostBarrier},
    {"MOV-TO-CR3", 0, IpCostToCr3, IpCostNothing},
    {"CR3-TWO-ROOTS", 0, IpCostRoots, IpCostTables},
    {"CR3-PCID-KEEP", 0, IpCostKeep, IpCostPcid},
    {"CR3-PCID-DROP", 0, IpCostDrop, IpCostPcid},
    {"MOV-FROM-CR0", 0, IpCostFromCr0, IpCostNothing},
    {"MOV-TO-CR0", 0, IpCostToCr0, IpCostNothing},
    {"MOV-FROM-CR4", 0, IpCostFromCr4, IpCostNothing},
    {"MOV-TO-CR4", 0, IpCostToCr4, IpCostNothing},
    {"MOV-FROM-CR8", 0, IpCostFromCr8, IpCostNothing}, /* CR8 is there in 64-bit mode (p. 514) */
    {"MOV-TO-CR8", 0, IpCostToCr8, IpCostNothing},
    {"INVLPG", 0, IpCostInvlpg, IpCostNothing},
    {"WBINVD", 0, IpCostWbinvd, IpCostNothing},
    {"WBNOINVD", 0, IpCostWbnoinvd, IpCostNoinvd},
    {"SWAPGS", 0, IpCostSwapgs, IpCostLong}, /* 64-bit mode only (p. 1811) */
    {"UD2", 0, IpCostUd2, IpCostNothing},
    {"INT3", 0, IpCostInt3, IpCostNothing},
    {"PAGE-FAULT", 0, IpCostFault, IpCostTables},
    {"SYSCALL-SYSRET", 0, IpCostSyscall, IpCostUser},
    {"KERNEL-ENTRY", 0x48, IpCostEntry, IpCostKernel},
    {"IN-PMTIMER", 0, IpCostIn, IpCostPort},
    {"APIC-ID", 0x20, IpCostRead, IpCostXapic},
    {"APIC-EOI", 0xb0, IpCostWrite, IpCostIdle},
    {"APIC-SELF-IPI", 0x300, IpCostSend, IpCostEvent},
    {"APIC-TIMER", 0x380, IpCostTimer, IpCostEvent},
    {"HLT-TIMER", 0x380, IpCostHalt, IpCostEvent},
    {"PAUSE", 0, IpCostPause, IpCostNothing},
};
enum { IpCostRowCount = sizeof ip_cost_rows / sizeof ip_cost_rows[0], IpCostName = 18 };

/** What the choice of rows depends on. A CPUID word is 0 where the leaf is not there. */
typedef struct {
    uint32_t std1_c;    /**< Fn0000_0001_ECX (p. 1957) */
    uint32_t std1_d;    /**< Fn0000_0001_EDX (pp. 1957-1958) */
    uint32_t std7_c;    /**< Fn0000_0007_ECX, subleaf 0 (p. 1961) */
    uint32_t ext1_d;    /**< Fn8000_0001_EDX (p. 1976) */
    uint32_t ext8_b;    /**< Fn8000_0008_EBX (p. 1984) */
    uint32_t spurious;  /**< APIC register F0h; 0 where the registers are not in memory */
    uint32_t gates;     /**< entries of the firmware's IDT */
    uint32_t slot;      /**< an entry of the firmware's PML4 that is free for our own pages; 0: none */
    uint64_t apic_base; /**< MSR 1Bh; 0 where CPUID has no APIC */
    uint16_t pm_port;   /**< the I/O port of the ACPI PM timer; 0: it is a register in memory */
    uint8_t in_service; /**< the local APIC has an interrupt in service */
} IpCostFacts;

/** May the row run? A row that may not is printed as absent and none of its instructions
 * is executed. */
static inline int ip_cost_offered(const IpCostRow *row, const IpCostFacts *f)
{
    /* The registers are in memory with AE (bit 11) set and EXTD (bit 10) clear (p. 1124);
     * in x2APIC mode they are not (p. 1151). */
    const int xapic = (f->apic_base & 0xc00) == 0x800;
    const int msr = f->std1_d >> 5 & 1; /* RDMSR and WRMSR (p. 1958) */
    /* SPEC_CTRL has a bit for IBRS, STIBP, SSBD and PSFD, each with its own flag
     * (pp. 530-532). That one flag is enough for the register is our reading. */
    const int spec = (f->ext8_b & (1u << 14 | 1u << 15 | 1u << 24 | 1u << 28)) != 0;
    const int star = (f->ext1_d >> 29 & 1) && (f->ext1_d >> 11 & 1); /* LM and SysCallSysRet */
    if ((row->kind == IpCostRdmsr || row->kind == IpCostWrmsr || row->kind == IpCostCommand) && !msr) return 0;
    if (row->kind == IpCostFault && f->gates <= 14) return 0; /* its handler needs a gate */
    switch ((IpCostNeed)row->need) {
    case IpCostNothing: return 1;
    case IpCostTsc: return (f->std1_d | f->ext1_d) >> 4 & 1; /* either leaf (vol. 3 p. 1769) */
    case IpCostTscp: return f->ext1_d >> 27 & 1;             /* RDTSCP (p. 1771) */
    case IpCostSpec: return spec;
    case IpCostBarrier: return f->ext8_b >> 12 & 1;          /* IBPB (p. 533) */
    case IpCostLong: return f->ext1_d >> 29 & 1;             /* LM */
    case IpCostStar: return star;
    /* "RDPID instruction and TSC_AUX MSR support" (p. 1962), or RDTSCP, which reads it. */
    case IpCostAux: return (f->ext1_d >> 27 & 1) || (f->std7_c >> 22 & 1);
    case IpCostApic: return f->std1_d >> 9 & 1;              /* APIC (p. 1958) */
    case IpCostPort: return f->pm_port != 0;
    case IpCostXapic: return xapic;
    /* A write of EOI ends the interrupt in service (p. 1146): only where there is none. */
    case IpCostIdle: return xapic && !f->in_service;
    case IpCostNoinvd: return f->ext8_b >> 9 & 1;            /* WBNOINVD (p. 1984) */
    case IpCostTables: return f->slot != 0;
    /* ECX[PCID] (p. 622). The APM's table calls bit 17 reserved (p. 1957); it is PCID in the
     * PPRs of Family 1Ah: 57883 Rev. 0.51 vol. 1 p. 90 and 57896 Rev. 3.00 p. 68, which has it
     * fixed at 0 for Model 44h. */
    case IpCostPcid: return f->slot && (f->std1_c >> 17 & 1);
    case IpCostUser: return f->slot && msr && star;
    case IpCostKernel: return f->slot && msr && star && spec;
    /* An interrupt of our own arrives only if the APIC accepts it (APIC_SW_EN, bit 8 of F0h,
     * p. 1123), no other is in service in front of it, and the IDT has its gate. */
    case IpCostEvent: return xapic && !f->in_service && (f->spurious >> 8 & 1) && f->gates > IpCostVector;
    }
    return 0;
}

static inline uint32_t ip_cost_runs(uint8_t kind)
{
    switch (kind) {
    case IpCostWbinvd: case IpCostWbnoinvd: return IpCostRunsCache;
    case IpCostTimer: case IpCostHalt: return IpCostRunsWait;
    default: return IpCostRuns;
    }
}
/** By how many a sample is divided. SWAPGS runs twice in each turn, which leaves GS.base
 * and KernelGSbase as they were (p. 1811), and so do the two writes of CR3. */
static inline uint32_t ip_cost_instructions(uint8_t kind)
{
    const int twice = kind == IpCostSwapgs || kind == IpCostRoots || kind == IpCostKeep || kind == IpCostDrop;
    return ip_cost_runs(kind) * (twice ? 2 : 1);
}

typedef struct { uint64_t min, median, high; } IpCostStat; /**< high: the 99th percentile */

/** The least, the median and the 99th percentile of `n` > 0 samples, which are sorted in place.
 * The median of an even count is the mean of the two in the middle, rounded down. The
 * percentile is the least sample that 99 of 100 do not exceed. */
static inline IpCostStat ip_cost_stat(uint64_t *sample, unsigned n)
{
    for (unsigned i = 1; i < n; ++i) {
        const uint64_t x = sample[i];
        unsigned j = i;
        for (; j && sample[j - 1] > x; --j) sample[j] = sample[j - 1];
        sample[j] = x;
    }
    const uint64_t low = sample[(n - 1) / 2], up = sample[n / 2];
    const IpCostStat stat = {sample[0], low + (up - low) / 2, sample[(99 * n + 99) / 100 - 1]};
    return stat;
}

/** What a sample took beyond the empty loop, never below zero: the least against the least, the
 * median against the median, and the percentile against the median, for a disturbance of the
 * empty loop says nothing about this one. */
static inline IpCostStat ip_cost_over(IpCostStat loop, IpCostStat empty)
{
    const IpCostStat stat = {loop.min > empty.min ? loop.min - empty.min : 0,
                             loop.median > empty.median ? loop.median - empty.median : 0,
                             loop.high > empty.median ? loop.high - empty.median : 0};
    return stat;
}

/** The exits of a row from the hypervisor's count asked before and behind it. A request is
 * an exit itself and counted before it is answered (IpExit, ip_host.h): the second one is
 * in the difference, and taken off. */
static inline uint64_t ip_cost_exits(uint64_t before, uint64_t behind) { return behind - before - 1; }

typedef enum {
    IpCostAbsent, /**< not offered, not run */
    IpCostRan,
    IpCostSilent  /**< an interrupt of our own did not come; the row has no numbers */
} IpCostState;

/** One row's result. The numbers are of a whole sample, beyond the empty loop. */
typedef struct {
    IpCostStat before, after;
    uint64_t exits;
    uint8_t state; /**< IpCostState */
} IpCostResult;

/** Hundredths, rounded down: how many times as long as before, by the medians. UINT64_MAX where
 * the row took nothing beyond the empty loop before, and does now. */
static inline uint64_t ip_cost_ratio(const IpCostResult *r)
{
    if (r->before.median) return r->after.median * 100 / r->before.median;
    return r->after.median ? UINT64_MAX : 100;
}

/** The rows that wait for the APIC timer. Most of their time is the wait, and how long that is
 * need not have to do with us: in trial 459 (VMware nested SVM) the ratio of APIC-TIMER was 0.82
 * and 2.72 in two starts, with no exit. The screen has them on a line of their own. */
static inline int ip_cost_noisy(uint8_t kind) { return kind == IpCostTimer || kind == IpCostHalt; }

/** Is it slower as a guest, so that the screen names it? Above IpCostLimit, by more than
 * IpCostFloor for each instruction, and not a noisy one. */
static inline int ip_cost_slower(uint8_t kind, const IpCostResult *r)
{
    return r->state == IpCostRan && !ip_cost_noisy(kind) && r->after.median > r->before.median &&
           r->after.median - r->before.median > IpCostFloor * ip_cost_instructions(kind) &&
           r->after.median * 100 > r->before.median * IpCostLimit;
}

/** Can exits of ours be in the medians? An exit lengthens one sample, and in fewer than half of
 * them a stray one does not move the median. */
static inline int ip_cost_ours(const IpCostResult *r) { return r->exits > IpCostSamples / 2; }

/** The slower rows by falling ratio; equal ones in the order of the table.
 * @return how many there are in order[]. */
static inline unsigned ip_cost_order(const IpCostResult result[IpCostRowCount], uint8_t order[IpCostRowCount])
{
    unsigned count = 0;
    for (unsigned i = 0; i < IpCostRowCount; ++i) {
        if (!ip_cost_slower(ip_cost_rows[i].kind, &result[i])) continue;
        const uint64_t ratio = ip_cost_ratio(&result[i]);
        unsigned j = count++;
        for (; j && ip_cost_ratio(&result[order[j - 1]]) < ratio; --j) order[j] = order[j - 1];
        order[j] = (uint8_t)i;
    }
    return count;
}

/* ---- the screen ---- */
/** The text fits a console of 80 columns and 25 rows, the least that UEFI 2.11 has (its physical
 * p. 502), with room for the loader's own lines: two columns of IpCostLines rows. */
enum { IpCostLines = 16, IpCostColumn = 39, IpCostScreen = 24 * 81 };

typedef struct { char *at, *end; } IpCostText;
static inline void ip_cost_put(IpCostText *t, char c) { if (t->at < t->end) *t->at++ = c; }
/** @param width spaces follow up to it. */
static inline void ip_cost_word(IpCostText *t, const char *word, unsigned width)
{
    unsigned n = 0;
    for (; word[n]; ++n) ip_cost_put(t, word[n]);
    for (; n < width; ++n) ip_cost_put(t, ' ');
}
/** A decimal number; spaces stand before it up to `width`.
 * @param tail text behind the digits, part of the width. */
static inline void ip_cost_number(IpCostText *t, uint64_t value, const char *tail, unsigned width)
{
    char digit[20];
    unsigned n = 0, more = 0;
    do digit[n++] = (char)('0' + value % 10); while ((value /= 10) != 0);
    while (tail[more]) ++more;
    for (unsigned i = n + more; i < width; ++i) ip_cost_put(t, ' ');
    while (n) ip_cost_put(t, digit[--n]);
    ip_cost_word(t, tail, 0);
}
/** Counts in five characters: from 100000 on in thousands, K, or millions, M. */
static inline void ip_cost_counts(IpCostText *t, uint64_t value, unsigned width)
{
    if (value < 100000) ip_cost_number(t, value, "", width);
    else if (value < 10000000) ip_cost_number(t, value / 1000, "K", width);
    else ip_cost_number(t, value / 1000000, "M", width);
}
/** One row in IpCostColumn characters: name, medians before and as a guest for one instruction,
 * ratio, and a star for ip_cost_ours(). */
static inline void ip_cost_entry_text(IpCostText *t, unsigned row, const IpCostResult *r)
{
    const uint32_t each = ip_cost_instructions(ip_cost_rows[row].kind);
    const uint64_t ratio = ip_cost_ratio(r);
    ip_cost_word(t, ip_cost_rows[row].name, IpCostName);
    ip_cost_counts(t, r->before.median / each, 6);
    ip_cost_counts(t, r->after.median / each, 7);
    if (ratio >= 100000) ip_cost_word(t, "   >999", 0);
    else {
        const char part[4] = {'.', (char)('0' + ratio / 10 % 10), (char)('0' + ratio % 10), 0};
        ip_cost_number(t, ratio / 100, part, 7);
    }
    ip_cost_put(t, ip_cost_ours(r) ? '*' : ' ');
}

/** Write the answer: a title, the slower rows by falling ratio, at most 2 x IpCostLines of them,
 * the noisy ones with their medians, and one line about all others. It has to do without the
 * serial line, which a PC may not have.
 * @param out IpCostScreen characters, ended by a zero. At most 20 lines of at most 79. */
static inline void ip_cost_screen(const IpCostResult result[IpCostRowCount], char out[IpCostScreen])
{
    IpCostText t = {out, out + IpCostScreen - 1};
    uint8_t order[IpCostRowCount];
    const unsigned slow = ip_cost_order(result, order);
    const unsigned shown = slow < 2 * IpCostLines ? slow : 2 * IpCostLines;
    unsigned ran = 0, silent = 0, noisy = 0;
    for (unsigned i = 0; i < IpCostRowCount; ++i) {
        ran += result[i].state == IpCostRan;
        silent += result[i].state == IpCostSilent;
    }
    ip_cost_word(&t, "SLOWER AS A GUEST: median TSC counts, before and as a guest. * = our own exits\r\n", 0);
    for (unsigned i = 0; i < shown && i < IpCostLines; ++i) {
        ip_cost_entry_text(&t, order[i], &result[order[i]]);
        if (i + IpCostLines < shown) {
            ip_cost_put(&t, ' ');
            ip_cost_entry_text(&t, order[i + IpCostLines], &result[order[i + IpCostLines]]);
        }
        ip_cost_word(&t, "\r\n", 0);
    }
    if (slow > shown) {
        ip_cost_number(&t, slow - shown, " more above 1.10, on the serial line only\r\n", 0);
    }
    for (unsigned i = 0; i < IpCostRowCount; ++i) {
        const IpCostResult *r = &result[i];
        const uint32_t each = ip_cost_instructions(ip_cost_rows[i].kind);
        if (r->state != IpCostRan || !ip_cost_noisy(ip_cost_rows[i].kind)) continue;
        ip_cost_word(&t, noisy++ ? ", " : "NOISY, not compared: ", 0);
        ip_cost_word(&t, ip_cost_rows[i].name, 0);
        ip_cost_put(&t, ' '); ip_cost_counts(&t, r->before.median / each, 0);
        ip_cost_put(&t, ' '); ip_cost_counts(&t, r->after.median / each, 0);
        if (ip_cost_ours(r)) ip_cost_put(&t, '*');
    }
    if (noisy) ip_cost_word(&t, "\r\n", 0);
    ip_cost_word(&t, "REST: ", 0);
    ip_cost_number(&t, ran - slow - noisy, " up to 1.10 or 10 counts more, ", 0);
    ip_cost_number(&t, IpCostRowCount - ran - silent, " not offered, ", 0);
    ip_cost_number(&t, silent, " without an answer\r\n", 0);
    *t.at = 0;
}
#endif
