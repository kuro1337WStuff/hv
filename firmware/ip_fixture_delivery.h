/** @file The guest that shows what ip_event.h promises: an instruction that raises an event does
 * so exactly once, however often its delivery is interrupted.
 *
 * Every processor runs chains of one instruction, DlChain times in a row, and counts in the
 * handler. Before each chain it asks the hypervisor to take rights of the page away that the
 * delivery needs, its handler stack or its IDT (IpCallArm). So the first delivery of the chain
 * ends in an exit 400h for certain, and each such request gets all the others out of the guest,
 * which is a stream of kicks that hits them anywhere. How many of them hit a delivery is the
 * machine's affair: the number is printed and not judged.
 *
 * This header has the call and the parts without a machine: the instructions, the memory, the
 * descriptors, the verdict. Host test: lab/tests/ip_fixture_delivery_test.c.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_FIXTURE_DELIVERY_H
#define HV_IP_FIXTURE_DELIVERY_H
#include "ip_fixture_smp.h" /* IpFixtureSmp */
#include "ip_tables.h"

/** Run all chains on all processors. Called as ip_fixture_smp() is, with the requests of
 * ip_call.h still open (IpCallKeep). Behind it the other processors are halted in the guest,
 * `memory` can be used from CPL 3, SMEP and SMAP are off, and FS and GS may be null; the rest is
 * as ip_fixture_smp() leaves it. One line for each processor:
 *
 *   IP:DELIVERY:CPU=:CHAINS=:ARMED=:PAGE:RERUN=:PAGE:INJECT=:KICK:RERUN=:KICK:INJECT=:EXITS=
 *
 * RERUN and INJECT are the two ways of ip_event.h. A failure is a line IP:DELIVERY:FAIL and a
 * stop: "DELIVERY LOST", "DELIVERY TWICE", "DELIVERY FRAME" (the count is right, but a frame has
 * another RIP, CS, SS, RSP or other flags than it should), "DELIVERY TRAP" (an event nobody has
 * raised), "DELIVERY NOT HIT" (the pages did not interrupt each of the deliveries they were taken
 * away for, or the hypervisor went the other way), "DELIVERY NOT STARTED", "DELIVERY STUCK",
 * "DELIVERY MEMORY", or a name of ip_start_build().
 * @param send one message: the APIC ID and the low half of the ICR. */
void ip_fixture_delivery(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low));

/* ---- the instructions ---- */
enum {
    DlChain = 32,   /**< times an instruction stands in its chain */
    DlRounds = 99,  /**< of each chain; a multiple of DlTargets */
    DlChainAt = 0x100, /**< from one chain to the next */
    DlVector = 0x60, DlEnd = 0x61 /**< of INT n, and of the INT n behind a chain */
};
/** Where a chain runs. The bytes are the same in each. */
typedef enum { DlKernel, DlUser, DlCompat, DlPlaces } DlPlace;
/** What is taken away before a round: the write to the frame, the read of the gate, nothing. */
typedef enum { DlStack, DlGate, DlNothing, DlTargets } DlTarget;

_Static_assert(DlRounds % 3 == 0, "each target as often as the others");
enum { DlTf = 0x100, DlIf = 0x200, DlOf = 0x800, DlRf = 0x10000 }; /* RFLAGS (p. 515) */
typedef struct {
    const char *name;
    uint8_t bytes[3], len;
    uint8_t vector;
    uint8_t behind; /**< the frame has the RIP behind it; else its own, and the handler moves on */
    uint8_t inject; /**< the way of ip_event.h: injected again; else the instruction runs again */
    uint8_t places; /**< bits by DlPlace */
    uint32_t flags; /**< RFLAGS while it runs */
} DlKind;
/** #OF is met in compatibility mode only: INTO is #UD in 64-bit code (vol. 3, 24594 Rev. 3.39,
 * p. 1529). STEP is a NOP with TF: a real #DB, which must be told from that of INT1. SHADOW is an
 * INT3 behind an STI that has set IF, so inside an interrupt shadow (p. 1019). The two with TF
 * have no trap behind them, for these instructions clear it (p. 872). With RF there is a
 * breakpoint at the first instruction, which must not hit, the second time neither (p. 713).
 *
 * INT1 may be lost on a processor (ip_event.h, note (d)), and the first loss ends the run. So with
 * HV_IP_SCREEN, for such a machine, it is the last kind, and begins when all processors are through with
 * the others and the counts of those are right. The other images keep the order that they have run with. */
static const DlKind dl_kind[] = {
    {"INTN",    {0xcd, DlVector},   2, DlVector, 1, 0, 7, 0},
    {"INT3",    {0xcc},             1, 3,        1, 0, 7, 0},
#if !HV_IP_SCREEN
    {"INT1",    {0xf1},             1, 1,        1, 0, 7, 0},
#endif
    {"INTO",    {0xce},             1, 4,        1, 0, 1 << DlCompat, DlOf},
    {"UD",      {0x0f, 0x0b},       2, 6,        0, 1, 7, 0},
    {"STEP",    {0x90},             1, 1,        1, 1, 7, DlTf},
    {"SHADOW",  {0xfa, 0xfb, 0xcc}, 3, 3,        1, 0, 1 << DlKernel, 0},
    {"INTN:TF", {0xcd, DlVector},   2, DlVector, 1, 0, 7, DlTf},
    {"INT3:TF", {0xcc},             1, 3,        1, 0, 7, DlTf},
    {"INTN:RF", {0xcd, DlVector},   2, DlVector, 1, 0, 7, DlRf},
#if HV_IP_SCREEN
    {"INT1",    {0xf1},             1, 1,        1, 0, 7, 0},
#endif
};
enum { DlKinds = sizeof dl_kind / sizeof dl_kind[0] };

/** All chains, one after the other, each with INT DlEnd behind it.
 * @param page DlKinds * DlChainAt bytes. */
static inline void dl_chains(uint8_t *page)
{
    for (unsigned k = 0; k < DlKinds; ++k) {
        volatile uint8_t *to = page + k * DlChainAt; /* volatile: no memcpy call without a C runtime */
        for (unsigned i = 0; i < DlChain; ++i)
            for (unsigned b = 0; b < dl_kind[k].len; ++b) *to++ = dl_kind[k].bytes[b];
        *to++ = 0xcd;
        *to = DlEnd;
    }
}
/** The RIP in the frame when the handler runs for the n-th time, from 1. */
static inline uint64_t dl_rip(const DlKind *k, uint64_t start, uint32_t n)
{
    return start + (uint64_t)k->len * (k->behind ? n : n - 1);
}
/** Everything of a frame but RIP. IF changes in SHADOW, and RF is set by faults (p. 713). */
static inline int dl_frame_same(const DlKind *k, uint64_t cs, uint64_t flags, uint64_t rsp, uint64_t ss,
                                const uint64_t entered[5])
{
    return cs == entered[1] && ((flags ^ (k->flags | 2u)) & ~(uint64_t)(DlIf | DlRf)) == 0 && rsp == entered[3] &&
           ss == entered[4];
}
/** @param count how often the handler ran for one chain.
 * @param wrong  frames that were not as they should be.
 * @return NULL or the name of a stop. The count comes first: an event too many or too few moves
 *         all frames behind it. */
static inline const char *dl_verdict(uint32_t count, uint32_t wrong)
{
    return count < DlChain ? "DELIVERY LOST" : count > DlChain ? "DELIVERY TWICE" : wrong ? "DELIVERY FRAME" : 0;
}
#if HV_IP_SCREEN
/** For the picture: what a failure leaves open and what not. Only INT1, the last kind, has something to say,
 * and only if every processor is through with the others.
 * @param through 1: all processors have run all kinds but the last one.
 * @param vector  that arrived, or that of the kind if one is missing.
 * @param line    from 0 on.
 * @return a line with its end; NULL: there is no such line. */
static inline const char *dl_fail_says(uint32_t kind, int through, uint32_t count, uint64_t vector, unsigned line)
{
    if (kind != DlKinds - 1 || !through) return 0;
    if (line == 0) return "IP:DELIVERY:THE OTHER 9 KINDS ARRIVED ONCE ON EVERY PROCESSOR. ONLY INT1 FAILED.\r\n";
    if (line == 1 && count < DlChain && vector == 1)
        return "IP:DELIVERY:A LOST INT1 IS KNOWN TO BE POSSIBLE: APM 24593 REV. 3.46, PAGES 712 AND 1004.\r\n";
    return 0;
}
#endif

/* ---- memory ---- */
/** The block of a processor. It is aligned to its size, so a handler finds it by its stack. */
enum {
    DlCpuBytes = 0x8000,
    DlIdtAt = 0x1000,    /**< the page of DlGate */
    DlStackAt = 0x2000,  /**< the page of DlStack: used by the handlers of the chains only */
    DlOtherAt = 0x3000,  /**< the stack of every other gate */
    DlMainAt = 0x4000    /**< the stack of the processor, up to the end */
};
/** Block 0 has the chains, block 1 is that of the first processor. */
static inline uint64_t dl_block(uint64_t memory, uint32_t number)
{
    return ((memory + DlCpuBytes - 1) & ~(uint64_t)(DlCpuBytes - 1)) + (uint64_t)number * DlCpuBytes;
}

/* ---- descriptors ---- */
/** Behind those of ip_gdt_build(), all flat with DPL 3 (pp. 561-563). */
enum { DlSelData = 0x33, DlSelCode = 0x3b, DlSelCompat = 0x43, DlGdtBytes = 0x48 };
static inline void dl_gdt_build(uint64_t gdt[DlGdtBytes / 8], uint64_t tss)
{
    ip_gdt_build(gdt, tss);
    gdt[DlSelData >> 3] = UINT64_C(0x00cff3000000ffff);
    gdt[DlSelCode >> 3] = UINT64_C(0x00affb000000ffff);   /* L = 1 */
    gdt[DlSelCompat >> 3] = UINT64_C(0x00cffb000000ffff); /* L = 0, D = 1 */
}
/** The gates behind which a chain may call from CPL 3 have DPL 3 in bits 46:45 (p. 566). */
static inline void dl_idt_gate(uint64_t idt[IpIdtBytes / 8], unsigned vector, uint64_t to, unsigned ist)
{
    ip_idt_gate(idt, vector, to, IpSelCode, ist);
    idt[2 * vector] |= UINT64_C(3) << 45;
}
/** What IRETQ takes from the stack, from RSP up: RIP, CS, RFLAGS, RSP, SS. */
static inline void dl_enter_frame(uint64_t frame[5], const DlKind *k, DlPlace place, uint64_t start, uint64_t rsp)
{
    frame[0] = start;
    frame[1] = place == DlKernel ? IpSelCode : place == DlUser ? DlSelCode : DlSelCompat;
    frame[2] = k->flags | 2u;
    frame[3] = rsp;
    frame[4] = place == DlKernel ? IpSelData : DlSelData;
}
#endif
