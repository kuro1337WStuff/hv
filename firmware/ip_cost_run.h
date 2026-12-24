/** @file The run of the table of ip_cost.h in the loader of `build.cmd inplace cost`
 * (HV_IP_COST): twice before the entry, twice behind it, then one line per row, and the answer
 * on the screen. The second run of each two is kept: the first finds cold caches, and a clock
 * of the core that may still rise, which would change every ratio, since the time-stamp counter
 * does not follow it.
 *
 *   HV:IP:COST:<row>:BEFORE=<min>/<median>/<p99>:AFTER=<min>/<median>/<p99>:EXITS=<n>
 *   HV:IP:COST:<row>:ABSENT    the processor or machine does not offer it: not run
 *   HV:IP:COST:<row>:NOANSWER  an interrupt of our own did not come, in one of the passes
 *
 * The numbers are hexadecimal, as in the other lines. BEFORE and AFTER are counts of the
 * time-stamp counter for one instruction or one turn (the counter's rate: HV:IP:CLOCK:HZ): the
 * least, the median and the 99th percentile of 101 samples. Row EMPTY is one turn of the empty
 * loop, its share of the two readings included; from every other row the empty loop with as many
 * turns, timed just before it, is taken off. EXITS are the hypervisor's exits during all samples
 * of the row behind the entry: 101 x 256 (6500h) where every instruction of it exits once. The
 * hypervisor's own lines HV:IP:EXITS fall into samples of the rows that exit, and make their
 * 99th percentile longer.
 *
 * It runs on the first processor. The others stay with the firmware, and with more than one the
 * local APIC's page is read-only in the nested map until all are guests: each store to it exits
 * here (ip_exit_store), as it does not once an operating system has started them all. With the
 * local APIC in x2APIC mode its registers are not in memory, and the APIC's and HLT's rows are
 * ABSENT.
 *
 * Interrupts are off while a row is timed, but for the rows that wait for one of their own. They
 * take vector IpCostVector; that the firmware does not use it is assumed. Every register that a
 * row changes has its old value behind it, with these exceptions: PRED_CMD and EOI are commands
 * and keep nothing, CR2 has the address of the last page fault, the low half of the local APIC's
 * interrupt command register has our last message, and the local APIC's timer starts its period,
 * or what was left of a single one, anew. What the image does not do is say why a number is what
 * it is.
 *
 * Included by ip_loader.c behind ip_host.h and ip_firmware.h; the lines are printed behind the
 * last sample, since a line of a guest is several exits. Host test, on a machine made of
 * variables: lab/tests/ip_cost_run_test.c. "p." as in ip_cost.h. */
#ifndef HV_IP_COST_RUN_H
#define HV_IP_COST_RUN_H
#include <intrin.h>
#include "ip_cost.h"
#include "ip_firmware.h"

/* ip_cost.asm; the contracts are there. */
typedef uint64_t IpCostLoop(uint64_t runs, uint64_t operand, uint64_t value, uint64_t other);
IpCostLoop ip_cost_empty, ip_cost_rdtsc, ip_cost_rdtscp, ip_cost_cpuid, ip_cost_rdmsr, ip_cost_wrmsr,
    ip_cost_from_cr0, ip_cost_to_cr0, ip_cost_to_cr3, ip_cost_two_roots, ip_cost_from_cr4, ip_cost_to_cr4,
    ip_cost_from_cr8, ip_cost_to_cr8, ip_cost_invlpg, ip_cost_wbinvd, ip_cost_wbnoinvd, ip_cost_swapgs, ip_cost_in,
    ip_cost_read, ip_cost_write, ip_cost_pause, ip_cost_ud2, ip_cost_int3, ip_cost_fault, ip_cost_syscall,
    ip_cost_entry, ip_cost_interrupt, ip_cost_halt;
/* Gates and entry points, never called from here. */
void ip_cost_ud_gate(void), ip_cost_bp_gate(void), ip_cost_pf_gate(void), ip_cost_irq_gate(void),
    ip_cost_syscall_in(void), ip_cost_entry_in(void);

static IpCostLoop *const ip_cost_loops[IpCostKinds] = {
    [IpCostEmpty] = ip_cost_empty, [IpCostRdtsc] = ip_cost_rdtsc, [IpCostRdtscp] = ip_cost_rdtscp,
    [IpCostCpuid] = ip_cost_cpuid, [IpCostRdmsr] = ip_cost_rdmsr, [IpCostWrmsr] = ip_cost_wrmsr,
    [IpCostCommand] = ip_cost_wrmsr, [IpCostFromCr0] = ip_cost_from_cr0, [IpCostToCr0] = ip_cost_to_cr0,
    [IpCostToCr3] = ip_cost_to_cr3, [IpCostFromCr4] = ip_cost_from_cr4, [IpCostToCr4] = ip_cost_to_cr4,
    [IpCostFromCr8] = ip_cost_from_cr8, [IpCostToCr8] = ip_cost_to_cr8, [IpCostInvlpg] = ip_cost_invlpg,
    [IpCostWbinvd] = ip_cost_wbinvd, [IpCostWbnoinvd] = ip_cost_wbnoinvd, [IpCostSwapgs] = ip_cost_swapgs,
    [IpCostIn] = ip_cost_in, [IpCostRead] = ip_cost_read, [IpCostWrite] = ip_cost_write,
    [IpCostPause] = ip_cost_pause, [IpCostUd2] = ip_cost_ud2, [IpCostInt3] = ip_cost_int3,
    [IpCostFault] = ip_cost_fault, [IpCostRoots] = ip_cost_two_roots, [IpCostKeep] = ip_cost_two_roots,
    [IpCostDrop] = ip_cost_two_roots, [IpCostSyscall] = ip_cost_syscall, [IpCostEntry] = ip_cost_entry,
    [IpCostSend] = ip_cost_interrupt, [IpCostTimer] = ip_cost_interrupt, [IpCostHalt] = ip_cost_halt,
};

/* Against the rule of ip_image.h, ip_cost_pages and ip_cost_roots hold addresses of this image
 * when it is copied. The hypervisor, which runs in the copy, uses neither; the loader stays
 * where it is, and ip_cost_map() writes them again in front of every run. */
static IpCostFacts ip_cost_facts;
static IpCostResult ip_cost_result[IpCostRowCount];

/* ---- page tables of our own ---- */
/** Two roots that are copies of the firmware's, which itself is not written, with one entry more:
 * IpCostFacts.slot leads by the three tables to two pages. The firmware maps memory at its own
 * address (UEFI p. 112), and with five-level paging the loader has refused (STATE LA57). */
enum { CostRootA, CostRootB, CostPointers, CostDirectory, CostTable, CostPage, CostPages };
static __declspec(align(4096)) uint64_t ip_cost_pages[CostPages][512];
static uint64_t ip_cost_roots[2]; /**< the operand of ip_cost_entry */

static uint64_t ip_cost_place(unsigned page) { return (uint64_t)ip_cost_facts.slot << 39 | (uint64_t)page << 12; }
/** Entry bits (pp. 609 and 619): P, R/W, U/S, A, D. */
enum { CostP = 1, CostW = 2, CostU = 4, CostA = 0x20, CostD = 0x40 };

static void ip_cost_map(void)
{
    const uint64_t *root = (const uint64_t *)(__readcr3() & UINT64_C(0x000ffffffffff000));
    const uint32_t slot = ip_cost_facts.slot;
    if (!slot) return;
    for (unsigned r = CostRootA; r <= CostRootB; ++r) {
        __movsq(ip_cost_pages[r], root, 512);
        ip_cost_pages[r][slot] = (uint64_t)ip_cost_pages[CostPointers] | CostP | CostW | CostU;
        ip_cost_roots[r] = (uint64_t)ip_cost_pages[r];
    }
    ip_cost_pages[CostPointers][0] = (uint64_t)ip_cost_pages[CostDirectory] | CostP | CostW | CostU;
    ip_cost_pages[CostDirectory][0] = (uint64_t)ip_cost_pages[CostTable] | CostP | CostW | CostU;
    /* Page 0 is for CPL 3: SYSCALL, 0F 05 (vol. 3 p. 1815). Page 1 is the same memory for CPL 0
     * only, so that SMAP has nothing to say about a read of it (p. 514). */
    ip_cost_pages[CostPage][0] = 0x050f;
    ip_cost_pages[CostTable][0] = (uint64_t)ip_cost_pages[CostPage] | CostP | CostU | CostA;
    ip_cost_pages[CostTable][1] = (uint64_t)ip_cost_pages[CostPage] | CostP | CostW | CostA | CostD;
}

/* ---- the local APIC ---- */
/** Its registers, where APIC_BASE says they are: ABA, bits 51:12 (p. 1124). */
static inline uint64_t ip_cost_apic(uint64_t offset)
{
    return (ip_cost_facts.apic_base & UINT64_C(0x000ffffffffff000)) + offset;
}
static inline uint32_t ip_cost_apic_read(uint64_t offset) { return *(const volatile uint32_t *)ip_cost_apic(offset); }
static inline void ip_cost_apic_write(uint64_t offset, uint32_t value) { *(volatile uint32_t *)ip_cost_apic(offset) = value; }

/** The timer's registers (pp. 1130-1132): LVT entry 320h, initial count 380h, current count 390h,
 * divider 3E0h. Bit 17 of the entry: periodic. */
typedef struct { uint32_t entry, initial, left, divide; } IpCostTimerWas;
static IpCostTimerWas ip_cost_timer_take(void)
{
    const IpCostTimerWas was = {ip_cost_apic_read(0x320), ip_cost_apic_read(0x380), ip_cost_apic_read(0x390),
                                ip_cost_apic_read(0x3e0)};
    ip_cost_apic_write(0x380, 0);            /* stops it */
    ip_cost_apic_write(0x3e0, 0xb);          /* divide by 1 (Table 16-3) */
    ip_cost_apic_write(0x320, IpCostVector); /* one-shot, not masked */
    return was;
}
/** The count comes last: divider and entry have to stand before it (p. 1130). */
static void ip_cost_timer_give(const IpCostTimerWas *was)
{
    ip_cost_apic_write(0x380, 0);
    ip_cost_apic_write(0x3e0, was->divide);
    ip_cost_apic_write(0x320, was->entry);
    ip_cost_apic_write(0x380, was->entry >> 17 & 1 ? was->initial : was->left);
}

/* ---- the machine ---- */
static void ip_cost_look(uint16_t pm_port)
{
    IpCostFacts *f = &ip_cost_facts;
    uint8_t idtr[16];
    int r[4];
    __cpuid(r, 0);
    const uint32_t basic = (uint32_t)r[0];
    __cpuid(r, 1);
    f->std1_c = (uint32_t)r[2];
    f->std1_d = (uint32_t)r[3];
    if (basic >= 7) { __cpuidex(r, 7, 0); f->std7_c = (uint32_t)r[2]; }
    __cpuid(r, (int)0x80000000u);
    const uint32_t extended = (uint32_t)r[0];
    if (extended >= 0x80000001u) { __cpuid(r, (int)0x80000001u); f->ext1_d = (uint32_t)r[3]; }
    if (extended >= 0x80000008u) { __cpuid(r, (int)0x80000008u); f->ext8_b = (uint32_t)r[1]; }
    f->pm_port = pm_port;
    __sidt(idtr);
    f->gates = (ip_le16(idtr) + 1u) / 16;
    const uint64_t *root = (const uint64_t *)(__readcr3() & UINT64_C(0x000ffffffffff000));
    for (uint32_t i = 255; i && !f->slot; --i) if (!root[i]) f->slot = i;
    if (f->std1_d >> 9 & 1) f->apic_base = __readmsr(0x1b);
    /* ISR, eight registers 100h to 170h (p. 1125). Here, in no handler, it stays empty. */
    if ((f->apic_base & 0xc00) == 0x800) {
        f->spurious = ip_cost_apic_read(0xf0);
        for (unsigned at = 0x100; at <= 0x170; at += 0x10) f->in_service |= ip_cost_apic_read(at) != 0;
    }
}

/** What a loop of ip_cost.asm is called with. */
typedef struct { uint64_t operand, value, other; } IpCostCall;

/** @return 0: the loop has waited in vain; *stat is not written then. */
static int ip_cost_time(IpCostLoop *loop, uint64_t runs, const IpCostCall *call, IpCostStat *stat)
{
    uint64_t sample[IpCostSamples];
    for (unsigned i = 0; i < IpCostSamples; ++i)
        if ((sample[i] = loop(runs, call->operand, call->value, call->other)) == 0) return 0;
    *stat = ip_cost_stat(sample, IpCostSamples);
    return 1;
}

/** Time one row with everything set up for it, and undo that. In the IDT of `probe_idt`, a copy of
 * the firmware's, stands the gate of this row only.
 * @param exits NULL, or the hypervisor's exits in the samples, which only a guest may ask.
 * @param why   a name of probe_begin(); nothing was run then.
 * @return an IpCostState but IpCostAbsent. */
static IpCostState ip_cost_row(const IpCostRow *row, IpCostStat *out, uint64_t *exits, const char **why)
{
    static const IpCostCall nothing = {0, 0, 0};
    const uint8_t kind = row->kind;
    const uint32_t runs = ip_cost_runs(kind);
    const int cpl3 = kind == IpCostSyscall || kind == IpCostEntry, pcid = kind == IpCostKeep || kind == IpCostDrop;
    const int timer = kind == IpCostTimer || kind == IpCostHalt, event = timer || kind == IpCostSend;
    const int tables = cpl3 || pcid || kind == IpCostRoots || kind == IpCostFault;
    IpCostCall call = nothing;
    IpCostStat empty = {0, 0, 0}, took;
    IpCostTimerWas was = {0, 0, 0, 0};
    uint64_t msr[4] = {0, 0, 0, 0};
    uint16_t selector[8];
    Probe probe;
    if ((*why = probe_begin(&probe)) != 0) return IpCostSilent;
    const uint64_t cr3 = __readcr3(), cr4 = __readcr4(), cr8 = __readcr8();
    if (kind != IpCostEmpty) (void)ip_cost_time(ip_cost_empty, runs, &nothing, &empty);

    ip_selectors(selector);
    switch (kind) {
    case IpCostRdmsr: call.operand = row->at; break;
    case IpCostWrmsr: call.operand = row->at; call.value = __readmsr(row->at); break;
    case IpCostCommand: call.operand = row->at; call.value = 1; break; /* PRED_CMD: IBPB, bit 0 (p. 533) */
    case IpCostToCr0: call.value = __readcr0(); break;
    case IpCostToCr3: call.value = cr3; break;
    case IpCostToCr4: call.value = cr4; break;
    case IpCostToCr8: call.value = cr8; break;
    case IpCostInvlpg: call.operand = (uint64_t)&probe; break; /* of the stack */
    case IpCostIn: call.operand = ip_cost_facts.pm_port; break;
    case IpCostRead:
    case IpCostWrite: call.operand = ip_cost_apic(row->at); break; /* EOI: software writes zero (p. 1146) */
    case IpCostUd2: ip_idt_gate(probe_idt, 6, (uint64_t)ip_cost_ud_gate, selector[1], 0); break;
    case IpCostInt3: ip_idt_gate(probe_idt, 3, (uint64_t)ip_cost_bp_gate, selector[1], 0); break;
    case IpCostFault:
        ip_idt_gate(probe_idt, 14, (uint64_t)ip_cost_pf_gate, selector[1], 0);
        call.operand = (uint64_t)&ip_cost_pages[CostTable][1];
        call.value = ip_cost_pages[CostTable][1];
        call.other = ip_cost_place(1);
        break;
    case IpCostRoots: call.value = ip_cost_roots[0]; call.other = ip_cost_roots[1]; break;
    case IpCostKeep: /* PCIDs 1 and 2; bit 63 of the source is not stored (p. 622) */
    case IpCostDrop:
        call.value = ip_cost_roots[0] | 1 | (uint64_t)(kind == IpCostKeep) << 63;
        call.other = ip_cost_roots[1] | 2 | (uint64_t)(kind == IpCostKeep) << 63;
        break;
    case IpCostSyscall: call.operand = ip_cost_place(0); break;
    case IpCostEntry:
        call.operand = ip_cost_place(0);
        call.value = __readmsr(row->at);
        call.other = (uint64_t)ip_cost_roots;
        break;
    case IpCostSend: /* fixed, edge, to itself: shorthand 01b (pp. 1136-1138) */
        call.operand = ip_cost_apic(0); call.other = ip_cost_apic(row->at); call.value = 1u << 18 | IpCostVector;
        break;
    case IpCostTimer:
    case IpCostHalt:
        call.operand = ip_cost_apic(0); call.other = ip_cost_apic(row->at); call.value = IpCostTimerCount;
        break;
    default: break;
    }

    if (tables) __writecr3(ip_cost_roots[0]); /* PCID 0, which setting PCIDE needs (p. 622) */
    if (pcid) __writecr4(cr4 | 1u << 17);
    if (cpl3) { /* EFER.SCE (p. 519); STAR, LSTAR, SFMASK (p. 639) */
        for (unsigned i = 0; i < 4; ++i) msr[i] = __readmsr(i == 3 ? 0xc0000084u : 0xc0000080u + i);
        __writemsr(0xc0000080u, msr[0] | 1);
        __writemsr(0xc0000081u, (uint64_t)(selector[1] | 3) << 48 | (uint64_t)selector[1] << 32);
        __writemsr(0xc0000082u, kind == IpCostEntry ? (uint64_t)ip_cost_entry_in : (uint64_t)ip_cost_syscall_in);
        __writemsr(0xc0000084u, 0x200); /* IF */
    }
    if (event) {
        ip_idt_gate(probe_idt, IpCostVector, (uint64_t)ip_cost_irq_gate, selector[1], 0);
        __writecr8(14);
        if (timer) was = ip_cost_timer_take();
    }

    const uint64_t before = exits ? ip_call(IpCallAsk, IpAskExits, 0, 0, 0) : 0;
    const int came = ip_cost_time(ip_cost_loops[kind], runs, &call, &took);
    if (exits) *exits = ip_cost_exits(before, ip_call(IpCallAsk, IpAskExits, 0, 0, 0));

    if (timer) ip_cost_timer_give(&was);
    if (event) __writecr8(cr8);
    if (cpl3) for (unsigned i = 4; i--;) __writemsr(i == 3 ? 0xc0000084u : 0xc0000080u + i, msr[i]);
    if (pcid) {
        __writecr3(ip_cost_roots[0]);
        __writecr4(cr4);
    }
    if (tables) __writecr3(cr3);
    probe_end(&probe);
    if (!came) return IpCostSilent;
    *out = ip_cost_over(took, empty);
    return IpCostRan;
}

/** Time every row that is offered. A row that got no answer before is not asked again, and HLT, which
 * waits without a bound, not where the timer's row in front of it got none.
 * @param behind as a guest.
 * @return NULL, or a name of probe_begin(). */
static const char *ip_cost_pass(int behind)
{
    int timer = 1;
    ip_cost_map();
    for (unsigned i = 0; i < IpCostRowCount; ++i) {
        const IpCostRow *row = &ip_cost_rows[i];
        IpCostResult *r = &ip_cost_result[i];
        const char *why = 0;
        if (!ip_cost_offered(row, &ip_cost_facts) || r->state == IpCostSilent) continue;
        r->state = row->kind == IpCostHalt && !timer
                       ? IpCostSilent
                       : (uint8_t)ip_cost_row(row, behind ? &r->after : &r->before, behind ? &r->exits : 0, &why);
        if (why) return why;
        if (row->kind == IpCostTimer) timer = r->state == IpCostRan;
    }
    return 0;
}

/** Two runs of the table; the second one's numbers replace the first one's.
 * @param turn called in front of each. @return as ip_cost_pass(). */
static const char *ip_cost_twice(int behind, void (*turn)(void))
{
    turn();
    const char *why = ip_cost_pass(behind);
    if (why) return why;
    turn();
    return ip_cost_pass(behind);
}

/** The runs before the entry. `pm_port`: the PM timer's I/O port, or 0. `turn` and @return as for
 * ip_cost_twice(). */
static const char *ip_cost_before(uint16_t pm_port, void (*turn)(void))
{
    ip_cost_look(pm_port);
    return ip_cost_twice(0, turn);
}

static void ip_cost_field(const char *name, const IpCostStat *stat, uint32_t each)
{
    ip_field(name, stat->min / each); ip_field("/", stat->median / each); ip_field("/", stat->high / each);
}

/** The runs behind the entry, the lines, and the answer for the screen in `text`.
 * @param turn as for ip_cost_twice().
 * @return the name of the stop: "COST DONE", or one of probe_begin(), without lines and text. */
static const char *ip_cost_behind(char text[IpCostScreen], void (*turn)(void))
{
    text[0] = 0;
    const char *why = ip_cost_twice(1, turn);
    if (why) return why;
    for (unsigned i = 0; i < IpCostRowCount; ++i) {
        const IpCostResult *r = &ip_cost_result[i];
        const uint32_t each = ip_cost_instructions(ip_cost_rows[i].kind);
        ip_out("HV:IP:COST:"); ip_out(ip_cost_rows[i].name);
        if (r->state != IpCostRan) { ip_out(r->state == IpCostAbsent ? ":ABSENT\r\n" : ":NOANSWER\r\n"); continue; }
        ip_cost_field(":BEFORE=", &r->before, each); ip_cost_field(":AFTER=", &r->after, each);
        ip_field(":EXITS=", r->exits); ip_out("\r\n");
    }
    ip_cost_screen(ip_cost_result, text);
    return "COST DONE";
}
#endif
