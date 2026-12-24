/** @file The guest of ip_fixture_view.h: two processes on all processors, one of them watched,
 * beneath the in-place hypervisor only.
 *
 * Processor 0 begins and ends each watch and prints; another one prints only when it fails. Page
 * numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#include <Uefi.h>
#include "hv_config.h"
#include "ip_fixture_blocks.h"
#include "ip_fixture_view.h"

/** One processor, at the start of its block. */
typedef struct {
    DlHead head;
    volatile uint64_t passes, mark, left; /**< of the program */
    volatile uint64_t ticks;
    uint64_t exits;
    IpViewSeen seen;
    volatile uint32_t go;                 /**< 1: run `phase`; 0 again when it is done */
} VwCpu;
_Static_assert(sizeof(VwCpu) <= DlIdtAt, "the IDT has a page of its own");
_Static_assert(offsetof(VwCpu, head) == 0, "ip_fixture_delivery.asm finds the head at the start of the block");

static const DlKind vw_flags[2] = {{.flags = 0}, {.flags = DlIf}};
static const VwPhase *phase;
static uint64_t base, tables, own; /* the blocks; the region of VwPages; the top table of all processors */
static uint32_t cpus;

static VwCpu *cpu_of(uint32_t index) { return (VwCpu *)dl_block(base, index + 1); }
static uint64_t top_of(unsigned process) { return tables + 0x1000 * (uint64_t)(VwTop + process); }

/** The first processor to fail stops the machine; its line does not mix with that of another. */
__declspec(noreturn) static void fail(const VwCpu *me, const char *name, uint64_t a, uint64_t b)
{
    static volatile long failed;
    const IpViewSeen *s = &me->seen;
    if (_InterlockedExchange(&failed, 1)) for (;;) { _disable(); __halt(); }
    ip_say("IP:VIEW:FAIL:PHASE="); ip_say(phase->name);
    field(":CPU=", me->head.index); field(":PASSES=", me->passes); field(":TICKS=", me->ticks);
    field(":A=", a); field(":B=", b);
    field(":OWN=", s->own); field(":OTHER=", s->other); field(":MISSED=", s->missed); field(":KEPT=", s->kept);
    field(":IN=", s->in); field(":OUTSIDE=", s->outside); field(":OUT=", s->out); field(":SAME=", s->same);
    ip_say("\r\n");
    stop(name);
}

/* ---- on each processor ---- */
void dl_trap(DlTrap *t)
{
    VwCpu *me = (VwCpu *)((uint64_t)t & ~(uint64_t)(DlCpuBytes - 1));
    if (t->vector != DlVector) fail(me, "VIEW TRAP", t->vector, t->rip);
    ++me->ticks;
    apic_write(0xb0, 0);
}

/** Leave one interrupt of the processor's timer waiting (pp. 1130-1132, 1142). */
static void timer_waits(const VwCpu *me)
{
    apic_write(0xf0, 0x100 | SgSpurious);
    apic_write(0x3e0, 0xb);
    apic_write(0x320, DlVector);
    apic_write(0x380, 1000);
    for (const uint64_t begin = ask(IpAskClock); !(apic_read(sg_irr_at(DlVector)) >> DlVector % 32 & 1);)
        if (ask(IpAskClock) - begin > ms(1000)) fail(me, "VIEW NO TIMER", 0, 0);
}

/** Switch to a process and run its program. */
static void visit(VwCpu *me, const VwPhase *p, unsigned process, unsigned round)
{
    uint64_t frame[5], idle[5];
    const uint64_t cr3 = vw_cr3(p, top_of(process), process + 1, round), stack = (uint64_t)me + DlMainAt; /* nobody uses it */
    dl_enter_frame(frame, &vw_flags[p->timer], DlUser, vw_start(p), stack);
    dl_enter_frame(idle, &vw_flags[1], DlKernel, tables + 0x1000 * (uint64_t)VwIdle, stack);
    if (p->write && process == VwWatched) ((volatile uint64_t *)top_of(process))[VwFree] = 0;
    for (unsigned n = 0; n <= p->same; ++n) {
        me->mark = 0;
        me->left = VwPasses;
        if (p->timer) timer_waits(me);
        __writecr3(cr3);
        if (p->timer && !(round & 1)) dl_go(&me->head, idle);
        dl_go(&me->head, frame);
        if (me->mark != vw_mark(p, process)) fail(me, "VIEW PROGRAM", process, me->mark);
    }
}

static void run(VwCpu *me, const VwPhase *p)
{
    uint8_t idtr[16] = {0xff, 0x0f};
    const uint64_t cr4 = __readcr4() & ~UINT64_C(0x20080), before = ask(IpAskExits);
    if (p->timer) {
        ip_put64(idtr + 2, VW_IDT + 0x1000 * (uint64_t)me->head.index);
        __lidt(idtr);
    }
    /* PGE is bit 7 and PCIDE bit 17. Each change of PGE empties the TLB (p. 623). */
    __writecr4(cr4 | (p->global ? 0x80 : 0) | (p->pcid ? 0x20000 : 0));
    for (unsigned round = 0; round < VwSwitches; ++round) {
        /* Not all in step: some processors are in one process while the others are in the other. */
        const unsigned first = me->head.index & 1;
        visit(me, p, first, round);
        visit(me, p, !first, round);
        __writecr3(vw_cr3(p, own, 0, round));
    }
    __writecr3(own); /* bits 11:0 have to be 0 in every use of it without a PCID */
    __writecr4(cr4);
    if (p->timer) {
        apic_write(0x320, 0x10000 | DlVector);
        __lidt(me->head.idtr);
    }
    me->exits = ask(IpAskExits) - before - 1; /* the question is one */
    for (unsigned i = 0; i < sizeof me->seen / 8; ++i) ((uint64_t *)&me->seen)[i] = ip_call(IpCallSeen, i, 0, 0, 0);
}

void dl_main(DlHead *head)
{
    VwCpu *me = (VwCpu *)head;
    sg_load(head->gdtr, head->idtr, IpSelTss);
    head->here = 1;
    for (;;) {
        while (!me->go) _mm_pause();
        run(me, phase);
        me->go = 0;
    }
}

/* ---- on processor 0 ---- */
/** Set or clear bits in every present entry of a table and of those below it. Tables that others
 * share are met more than once.
 * @param leaf,table the bits of an entry that maps a page, and of one that leads on. */
static void bits(uint64_t table_at, unsigned shift, uint64_t leaf, uint64_t table, int set)
{
    uint64_t *entry = (uint64_t *)table_at;
    for (unsigned i = 0; i < 512; ++i) {
        if (!(entry[i] & 1)) continue;
        const int last = shift == 12 || (shift < 39 && (entry[i] >> 7 & 1));
        const uint64_t which = last ? leaf : table;
        entry[i] = set ? entry[i] | which : entry[i] & ~which;
        if (!last) bits(entry[i] & IP_CR3_BASE, shift - 9, leaf, table, set);
    }
}

static int others_run(void)
{
    for (uint32_t i = 1; i < cpus; ++i) if (cpu_of(i)->go) return 1;
    return 0;
}

static void run_phase(const VwPhase *p)
{
    IpViewSeen all;
    uint64_t ticks = 0, exits = 0;
    __stosq((unsigned long long *)&all, 0, sizeof all / 8); /* no memset call without a C runtime */
    phase = p;
    for (unsigned process = 0; process < VwProcesses; ++process) bits(top_of(process), 39, 0x60, 0x20, !p->fresh); /* D and A */
    for (uint32_t i = 0; i < cpus; ++i) cpu_of(i)->passes = cpu_of(i)->ticks = 0;
    ip_call(IpCallWatch, top_of(VwWatched), 0, 0, 0);
    for (uint32_t i = 1; i < cpus; ++i) cpu_of(i)->go = 1;
    run(cpu_of(0), p);
    for (const uint64_t begin = ask(IpAskClock); others_run(); wait_us(50))
        if (ask(IpAskClock) - begin > ms(60000)) stop("VIEW STUCK");
    ip_call(IpCallWatch, 0, 0, 0, 0);
    for (uint32_t i = 0; i < cpus; ++i) {
        const VwCpu *c = cpu_of(i);
        const char *why = vw_verdict(p, &c->seen, c->passes, c->ticks);
        if (why) fail(c, why, c->seen.info, c->exits);
        for (unsigned n = 0; n < sizeof all / 8; ++n) ((uint64_t *)&all)[n] += ((const uint64_t *)&c->seen)[n];
        ticks += c->ticks;
        exits += c->exits;
    }
    ip_say("IP:VIEW:"); ip_say(p->name);
    field(":OWN=", all.own); field(":OTHER=", all.other); field(":MISSED=", all.missed); field(":KEPT=", all.kept);
    field(":IN=", all.in); field(":USER=", all.user); field(":DELIVERY=", all.delivery); field(":OUTSIDE=", all.outside);
    field(":OUT=", all.out); field(":SAME=", all.same); field(":TICKS=", ticks); field(":EXITS=", exits);
    field(":INFO=", cpu_of(0)->seen.info);
    ip_say("\r\n");
}

void ip_fixture_view(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint8_t gdtr[16], idtr[16];
    int r[4];
    base = with->memory;
    cpus = with->cpus;
    /* Region 0 may begin inside the last block. */
    tables = sg_region_at(base, cpus, 1);
    const uint64_t large[VwProcesses] = {sg_region_at(base, cpus, 2), sg_region_at(base, cpus, 3)};
    if (cpus > 512 || dl_block(base, cpus + 1) > tables || large[1] + SgRegionBytes > base + with->memory_bytes)
        stop("VIEW MEMORY");
    dl_prepare(&cpu_of(0)->head, 0);
    dl_user_pages(dl_block(base, 0), (uint64_t)(cpus + 1) * DlCpuBytes);
    own = __readcr3() & IP_CR3_BASE;
    bits(own, 39, 0x100, 0, 1); /* the kernel is global, for as long as CR4.PGE is set */
    __stosq((unsigned long long *)tables, 0, VwPages * 0x1000 / 8);
    vw_tables((uint64_t *)tables, tables, (uint64_t *)own, large, dl_block(base, 1) + DlIdtAt, DlCpuBytes, cpus);
    for (unsigned p = 0; p <= VwProcesses; ++p) {
        uint8_t *code = (uint8_t *)(tables + 0x1000 * (uint64_t)(p < VwProcesses ? VwCode + p : VwShared));
        vw_program(code, offsetof(VwCpu, passes), offsetof(VwCpu, mark), offsetof(VwCpu, left), (uint8_t)(p + 1));
        if (p < VwProcesses)
            vw_program((uint8_t *)(large[p] + VW_LARGE % SgRegionBytes), offsetof(VwCpu, passes), offsetof(VwCpu, mark),
                       offsetof(VwCpu, left), (uint8_t)(p + 1));
    }
    vw_idle((uint8_t *)(tables + 0x1000 * (uint64_t)VwIdle));
    dl_start(with, send, "VIEW NOT STARTED");
    _sgdt(gdtr);
    __sidt(idtr);
    sg_load(cpu_of(0)->head.gdtr, cpu_of(0)->head.idtr, IpSelTss);
    __cpuid(r, 1);
    for (unsigned i = 0; i < VwPhases; ++i) {
        if (!vw_phase[i].pcid || (r[2] >> 17 & 1)) run_phase(&vw_phase[i]);
        else { ip_say("IP:VIEW:"); ip_say(vw_phase[i].name); ip_say(":LEFT OUT\r\n"); }
    }
    sg_load(gdtr, idtr, 0);
}
