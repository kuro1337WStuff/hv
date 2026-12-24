/** @file The run of the table of ip_cost.h in the loader of `build.cmd inplace cost`
 * (HV_IP_COST): once before the entry, once behind it, then one line per row:
 *
 *   HV:IP:COST:<row>:BEFORE=<min>/<median>:AFTER=<min>/<median>:EXITS=<n>
 *   HV:IP:COST:<row>:ABSENT   the processor or machine does not offer it: not run
 *
 * The numbers are hexadecimal, as in the other lines. BEFORE and AFTER are counts of the
 * time-stamp counter for one instruction (the counter's rate: HV:IP:CLOCK:HZ): the least
 * and the median of 15 samples. Row EMPTY is one turn of the empty loop, its share of the
 * two readings included; from every other row the empty loop with as many turns, timed
 * just before it, is taken off. EXITS are the hypervisor's exits during the 15 samples of
 * the row behind the entry: 15 x 1024 (3C00h) where every instruction of it exits.
 *
 * Interrupts are off while a row is timed. A row that writes writes the value that was
 * there, so it leaves SPEC_CTRL and every other register as found. What the image does
 * not do is judge a number.
 *
 * Included by ip_loader.c behind ip_host.h; the lines are printed behind the last sample,
 * since a line of a guest is several exits. */
#ifndef HV_IP_COST_RUN_H
#define HV_IP_COST_RUN_H
#include <intrin.h>
#include "ip_cost.h"

/* ip_cost.asm; the contract is at its head. */
typedef uint64_t IpCostLoop(uint64_t runs, uint64_t operand, uint64_t value);
IpCostLoop ip_cost_empty, ip_cost_rdtsc, ip_cost_rdtscp, ip_cost_cpuid, ip_cost_rdmsr, ip_cost_wrmsr,
    ip_cost_from_cr0, ip_cost_to_cr0, ip_cost_to_cr3, ip_cost_from_cr4, ip_cost_to_cr4, ip_cost_from_cr8,
    ip_cost_to_cr8, ip_cost_invlpg, ip_cost_wbinvd, ip_cost_swapgs, ip_cost_in, ip_cost_read, ip_cost_write,
    ip_cost_pause;

static IpCostLoop *const ip_cost_loops[IpCostKinds] = {
    [IpCostEmpty] = ip_cost_empty, [IpCostRdtsc] = ip_cost_rdtsc, [IpCostRdtscp] = ip_cost_rdtscp,
    [IpCostCpuid] = ip_cost_cpuid, [IpCostRdmsr] = ip_cost_rdmsr, [IpCostWrmsr] = ip_cost_wrmsr,
    [IpCostCommand] = ip_cost_wrmsr, [IpCostFromCr0] = ip_cost_from_cr0, [IpCostToCr0] = ip_cost_to_cr0,
    [IpCostToCr3] = ip_cost_to_cr3, [IpCostFromCr4] = ip_cost_from_cr4, [IpCostToCr4] = ip_cost_to_cr4,
    [IpCostFromCr8] = ip_cost_from_cr8, [IpCostToCr8] = ip_cost_to_cr8, [IpCostInvlpg] = ip_cost_invlpg,
    [IpCostWbinvd] = ip_cost_wbinvd, [IpCostSwapgs] = ip_cost_swapgs, [IpCostIn] = ip_cost_in,
    [IpCostRead] = ip_cost_read, [IpCostWrite] = ip_cost_write, [IpCostPause] = ip_cost_pause,
};

/* Numbers only: the loader's image is copied with its variables (ip_image.h). */
static IpCostFacts ip_cost_facts;
static IpCostStat ip_cost_first[IpCostRowCount];

/** The local APIC's registers, where APIC_BASE says they are: ABA, bits 51:12 (p. 1124). */
static inline uint64_t ip_cost_apic(uint64_t offset)
{
    return (ip_cost_facts.apic_base & UINT64_C(0x000ffffffffff000)) + offset;
}

static void ip_cost_look(uint16_t pm_port)
{
    IpCostFacts *f = &ip_cost_facts;
    int r[4];
    __cpuid(r, 0);
    const uint32_t basic = (uint32_t)r[0];
    __cpuid(r, 1);
    f->std1_d = (uint32_t)r[3];
    if (basic >= 7) { __cpuidex(r, 7, 0); f->std7_c = (uint32_t)r[2]; }
    __cpuid(r, (int)0x80000000u);
    const uint32_t extended = (uint32_t)r[0];
    if (extended >= 0x80000001u) { __cpuid(r, (int)0x80000001u); f->ext1_d = (uint32_t)r[3]; }
    if (extended >= 0x80000008u) { __cpuid(r, (int)0x80000008u); f->ext8_b = (uint32_t)r[1]; }
    f->pm_port = pm_port;
    if (f->std1_d >> 9 & 1) f->apic_base = __readmsr(0x1b);
    /* ISR, eight registers 100h to 170h (p. 1125). Here, in no handler, it stays empty. */
    if ((f->apic_base & 0xc00) == 0x800)
        for (unsigned at = 0x100; at <= 0x170; at += 0x10)
            f->in_service |= *(const volatile uint32_t *)ip_cost_apic(at) != 0;
}

static IpCostStat ip_cost_time(IpCostLoop *loop, uint64_t runs, uint64_t operand, uint64_t value)
{
    uint64_t sample[IpCostSamples];
    for (unsigned i = 0; i < IpCostSamples; ++i) sample[i] = loop(runs, operand, value);
    return ip_cost_stat(sample, IpCostSamples);
}

/** What a row writes. */
static uint64_t ip_cost_value(const IpCostRow *row)
{
    switch (row->kind) {
    case IpCostWrmsr: return __readmsr(row->at);
    case IpCostCommand: return 1; /* PRED_CMD: IBPB, bit 0 (p. 533) */
    case IpCostToCr0: return __readcr0();
    case IpCostToCr3: return __readcr3();
    case IpCostToCr4: return __readcr4();
    case IpCostToCr8: return __readcr8();
    default: return 0; /* EOI: "writing a value of zero" (p. 1146) */
    }
}

/** What a row's instruction works on; `page` is memory for INVLPG. */
static uint64_t ip_cost_operand(const IpCostRow *row, const void *page)
{
    switch (row->kind) {
    case IpCostRdmsr:
    case IpCostWrmsr:
    case IpCostCommand: return row->at;
    case IpCostInvlpg: return (uint64_t)page;
    case IpCostIn: return ip_cost_facts.pm_port;
    case IpCostRead:
    case IpCostWrite: return ip_cost_apic(row->at);
    default: return 0;
    }
}

/** Time every row that is offered into out[]. With `exits`, which only a guest may give,
 * ask the hypervisor for its count before and behind the samples of each. */
static void ip_cost_pass(IpCostStat out[IpCostRowCount], uint64_t *exits)
{
    volatile uint8_t page = 0;
    for (unsigned i = 0; i < IpCostRowCount; ++i) {
        const IpCostRow *row = &ip_cost_rows[i];
        if (!ip_cost_offered(row, &ip_cost_facts)) continue;
        const uint64_t flags = __readeflags();
        _disable();
        const uint32_t runs = ip_cost_runs(row->kind);
        IpCostStat empty = {0, 0};
        if (row->kind != IpCostEmpty) empty = ip_cost_time(ip_cost_empty, runs, 0, 0);
        const uint64_t value = ip_cost_value(row), operand = ip_cost_operand(row, (const void *)&page);
        const uint64_t before = exits ? ip_call(IpCallAsk, IpAskExits, 0, 0, 0) : 0;
        const IpCostStat took = ip_cost_time(ip_cost_loops[row->kind], runs, operand, value);
        if (exits) exits[i] = ip_cost_exits(before, ip_call(IpCallAsk, IpAskExits, 0, 0, 0));
        __writeeflags(flags);
        out[i] = ip_cost_each(took, empty, ip_cost_instructions(row->kind));
    }
}

/** The pass before the entry. `pm_port`: the PM timer's I/O port, or 0. */
static void ip_cost_before(uint16_t pm_port)
{
    ip_cost_look(pm_port);
    ip_cost_pass(ip_cost_first, 0);
}

/** The pass behind the entry and the lines. @return the name of the stop. */
static const char *ip_cost_behind(void)
{
    IpCostStat behind[IpCostRowCount];
    uint64_t exits[IpCostRowCount];
    ip_cost_pass(behind, exits);
    for (unsigned i = 0; i < IpCostRowCount; ++i) {
        ip_out("HV:IP:COST:"); ip_out(ip_cost_rows[i].name);
        if (!ip_cost_offered(&ip_cost_rows[i], &ip_cost_facts)) { ip_out(":ABSENT\r\n"); continue; }
        ip_field(":BEFORE=", ip_cost_first[i].min); ip_field("/", ip_cost_first[i].median);
        ip_field(":AFTER=", behind[i].min); ip_field("/", behind[i].median);
        ip_field(":EXITS=", exits[i]); ip_out("\r\n");
    }
    return "COST DONE";
}
#endif
