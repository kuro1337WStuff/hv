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
    uint64_t exits, time;
    IpViewSeen seen;                      /**< of its last run */
    volatile uint32_t go;                 /**< VwGo; 0 again when it is done */
} VwCpu;
/** What another processor does next: run `phase`; take the watched table and wait there; or only count. The
 * last two leave in `seen` all that the hypervisor has counted since the watch began. */
typedef enum { VwGoRun = 1, VwGoIn, VwGoSeen } VwGo;
_Static_assert(sizeof(VwCpu) <= DlIdtAt, "the IDT has a page of its own");
_Static_assert(offsetof(VwCpu, head) == 0, "ip_fixture_delivery.asm finds the head at the start of the block");

static const DlKind vw_flags[2] = {{.flags = 0}, {.flags = DlIf}};
static const VwPhase *phase;
static uint64_t base, tables, own; /* the blocks; the region of VwPages; the top table of all processors */
static uint32_t cpus;
static IpOrderClient client = {ip_order_call, 0x56494557 /* "VIEW" */, 0};

static VwCpu *cpu_of(uint32_t index) { return (VwCpu *)dl_block(base, index + 1); }
static uint64_t page_at(unsigned page) { return tables + 0x1000 * (uint64_t)page; }
static uint64_t top_of(unsigned process) { return page_at(VwTop + process); }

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
    field(":STRAY=", s->stray); field(":EARLY=", s->early);
    ip_say("\r\n");
    stop(name);
}

/** What the hypervisor has counted on this processor, less `from`: behind the end of a watch it keeps
 * the last one's. */
static void seen_since(IpViewSeen *to, const IpViewSeen *from)
{
    for (unsigned i = 0; i < sizeof *to / 8; ++i)
        ((uint64_t *)to)[i] = ip_call(IpCallSeen, i, 0, 0, 0) - (from ? ((const uint64_t *)from)[i] : 0);
}

/* ---- on each processor ---- */
void dl_trap(DlTrap *t)
{
    VwCpu *me = (VwCpu *)((uint64_t)t & ~(uint64_t)(DlCpuBytes - 1));
    if (t->vector != DlVector || (phase->soft && t->rip != VW_INT + VwSoft)) fail(me, "VIEW TRAP", t->vector, t->rip);
    ++me->ticks;
    if (phase->timer) apic_write(0xb0, 0);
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
    const uint64_t stack = (uint64_t)me + DlMainAt; /* nobody uses it */
    dl_enter_frame(frame, &vw_flags[p->timer], DlUser, vw_start(p), stack);
    dl_enter_frame(idle, &vw_flags[1], DlKernel, page_at(VwIdle), stack);
    if (p->write && process == VwWatched) ((volatile uint64_t *)top_of(process))[VwFree] = 0;
    for (unsigned n = 0; n <= p->same; ++n) {
        me->mark = 0;
        me->left = VwPasses;
        if (p->timer) timer_waits(me);
        __writecr3(vw_cr3(p, page_at(vw_top(p, process, round, n)), process + 1, round));
        if (p->timer && !(round & 1)) dl_go(&me->head, idle);
        dl_go(&me->head, frame);
        if (me->mark != vw_mark(p, process)) fail(me, "VIEW PROGRAM", process, me->mark);
    }
}

static void run(VwCpu *me, const VwPhase *p)
{
    uint8_t idtr[16] = {0xff, 0x0f};
    IpViewSeen start;
    seen_since(&start, 0);
    const uint64_t cr4 = __readcr4() & ~UINT64_C(0x20080), begin = ask(IpAskClock), before = ask(IpAskExits);
    if (p->timer || p->soft) {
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
    if (p->timer) apic_write(0x320, 0x10000 | DlVector);
    if (p->timer || p->soft) __lidt(me->head.idtr);
    me->exits = ask(IpAskExits) - before - 1; /* the question is one */
    me->time = ask(IpAskClock) - begin;
    seen_since(&me->seen, &start);
}

void dl_main(DlHead *head)
{
    VwCpu *me = (VwCpu *)head;
    sg_load(head->gdtr, head->idtr, IpSelTss);
    head->here = 1;
    for (;;) {
        while (!me->go) _mm_pause();
        if (me->go == VwGoRun) run(me, phase);
        else {
            if (me->go == VwGoIn) __writecr3(top_of(VwWatched)); /* CR4.PGE is 0: the next instruction is fetched by a walk */
            seen_since(&me->seen, 0);
        }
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

static void order(IpOrderCall *call, IpOrderKind kind, unsigned site, unsigned cpl, unsigned index, uint64_t rdx, uint64_t r8)
{
    dl_order(&client, "VIEW REJECTED", call, kind, site, cpl, index, rdx, r8);
}
/** Arm a site where the program of the watched process counts its passes. @return its number. */
static unsigned arm(int view)
{
    IpOrderCall call;
    order(&call, IpOrderArm, 0, 3, (unsigned)view, VW_CODE + VwInc, top_of(VwWatched));
    return (unsigned)call.rdx;
}
/** Behind the end of a watch: a site for the second root only is down for that reason, any other one is
 * up, and goes down here. */
static void site_ends(unsigned site, int view)
{
    IpOrderCall call;
    order(&call, IpOrderSite, site, 0, 0, 0, 0);
    if (call.rdx != (view ? IpDebugDownView : IpDebugUp)) stop("VIEW SITE");
    if (!view) order(&call, IpOrderDisarm, site, 0, 0, 0, 0);
}

static int others_run(void)
{
    for (uint32_t i = 1; i < cpus; ++i) if (cpu_of(i)->go) return 1;
    return 0;
}
static void others_go(VwGo what) { for (uint32_t i = 1; i < cpus; ++i) cpu_of(i)->go = (uint32_t)what; }
static void others_end(void)
{
    for (const uint64_t begin = ask(IpAskClock); others_run(); wait_us(50))
        if (ask(IpAskClock) - begin > ms(60000)) stop("VIEW STUCK");
}

static void run_phase(const VwPhase *p)
{
    IpViewSeen all;
    IpOrderCall call;
    uint64_t ticks = 0, exits = 0, hits = 0, foreign = 0;
    unsigned site = 0;
    __stosq((unsigned long long *)&all, 0, sizeof all / 8); /* no memset call without a C runtime */
    phase = p;
    for (unsigned process = 0; process < VwProcesses; ++process) bits(top_of(process), 39, 0x60, 0x20, !p->fresh); /* D and A */
    bits(page_at(VwSecond), 39, 0x60, 0x20, !p->fresh);
    for (uint32_t i = 0; i < cpus; ++i) cpu_of(i)->passes = cpu_of(i)->ticks = 0;
    if (!p->none) ip_call(IpCallWatch, top_of(VwWatched), p->two ? page_at(VwSecond) : 0, 0, 0);
    if (p->site) site = arm(p->site == VwViewSite);
    others_go(VwGoRun);
    run(cpu_of(0), p);
    others_end();
    if (!p->none) ip_call(IpCallWatch, 0, 0, 0, 0);
    /* The hypervisor's numbers of the processors are not the fixture's, but each has to have the same
     * counts of the site. */
    for (uint32_t i = 0; i < cpus; ++i) {
        const VwCpu *c = cpu_of(i);
        VwCount count = {.passes = c->passes, .ticks = c->ticks, .exits = c->exits};
        if (p->site) {
            order(&call, IpOrderCount, site, 0, i, 0, 0);
            count.hits = call.rdx - call.r8;
            count.foreign = call.r9;
        }
        const char *why = vw_verdict(p, &c->seen, &count);
        if (why) fail(c, why, p->site ? count.hits : c->seen.info, p->site ? count.foreign : c->exits);
        for (unsigned n = 0; n < sizeof all / 8; ++n) ((uint64_t *)&all)[n] += ((const uint64_t *)&c->seen)[n];
        ticks += c->ticks;
        exits += c->exits;
        hits += count.hits;
        foreign += count.foreign;
    }
    if (p->site) site_ends(site, p->site == VwViewSite);
    ip_say("IP:VIEW:"); ip_say(p->name);
    field(":OWN=", all.own); field(":OTHER=", all.other); field(":MISSED=", all.missed); field(":KEPT=", all.kept);
    field(":IN=", all.in); field(":USER=", all.user); field(":DELIVERY=", all.delivery); field(":OUTSIDE=", all.outside);
    field(":OUT=", all.out); field(":SAME=", all.same); field(":STRAY=", all.stray); field(":EARLY=", all.early);
    field(":TICKS=", ticks);
    field(":HITS=", hits); field(":FOREIGN=", foreign); field(":EXITS=", exits); field(":TIME=", cpu_of(0)->time);
    field(":INFO=", cpu_of(0)->seen.info); field(":EVENT=", cpu_of(0)->seen.event); field(":RIP=", cpu_of(0)->seen.rip);
    ip_say("\r\n");
    if (p->soft && !all.delivery) stop("VIEW NO DELIVERY");
}

/** While this processor is in the second root, a page loses rights in the first one and gets them back
 * at its next touch (IpCallArm). The first page has its entry in the page table of the watched frame, of
 * which the second root has a copy; for the other one a leaf of 2 MiB is split, in the directory above.
 * Without IpCallArm neither touch would exit. */
static void check_change(void)
{
    const uint64_t page[2] = {page_at(VwSpare), sg_region_at(base, cpus, 4)};
    IpViewSeen seen;
    uint64_t exits = 0;
    ip_call(IpCallWatch, top_of(VwWatched), 0, 0, 0);
    __writecr3(top_of(VwWatched)); /* CR4.PGE is 0: the next instruction is fetched by a walk */
    for (unsigned i = 0; i < 4; ++i) {
        volatile uint64_t *at = (volatile uint64_t *)page[i >> 1];
        ip_call(IpCallArm, page[i >> 1], i & 1 ? IpMapR : 0, 0, 0);
        const uint64_t before = ask(IpAskExits);
        *at = i;
        const uint64_t between = ask(IpAskExits);
        *at = i;
        const uint64_t first = between - before - 1, again = ask(IpAskExits) - between - 1; /* each question is one */
        if (first != 1 || again) {
            field("IP:VIEW:FAIL:CHANGE=", i); field(":FIRST=", first); field(":AGAIN=", again); ip_say("\r\n");
            stop("VIEW DIFFERS");
        }
        exits += first;
    }
    __writecr3(own);
    seen_since(&seen, 0);
    ip_call(IpCallWatch, 0, 0, 0, 0);
    if (seen.in != 1 || seen.out != 1 || seen.outside || seen.same) stop("VIEW COUNT"); /* it was not in the second root */
    field("IP:VIEW:CHANGE:EXITS=", exits); ip_say("\r\n");
}

/** Write to the watched table from outside until the watch is lifted, and with it a site. */
static void check_lifted(void)
{
    IpViewSeen seen;
    ip_call(IpCallWatch, top_of(VwWatched), 0, 0, 0);
    const unsigned site = arm(1);
    const uint64_t before = ask(IpAskExits);
    for (unsigned n = 0; n < IpViewOutsideMost + VwBeyond; ++n) {
        ((volatile uint64_t *)top_of(VwWatched))[VwFree] = 0;
        __writecr3(own);
    }
    const uint64_t exits = ask(IpAskExits) - before - 1;
    seen_since(&seen, 0);
    field("IP:VIEW:LIFTED:OUTSIDE=", seen.outside); field(":OUT=", seen.out); field(":EXITS=", exits); ip_say("\r\n");
    const char *why = vw_lifted(&seen, exits);
    if (why) stop(why);
    site_ends(site, 1);
}

/** Start all other processors anew while each is in the second root. INIT gives them another CR3 without a
 * write of it. If one went on in the second root, the write of CR3 in the start page would exit, and the
 * hypervisor would count it as the way out. */
static void check_start(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint64_t in = 0, out = 0;
    if (cpus == 1) { ip_say("IP:VIEW:START:LEFT OUT\r\n"); return; }
    ip_call(IpCallWatch, top_of(VwWatched), 0, 0, 0);
    for (unsigned again = 0; again < 2; ++again) {
        if (again) dl_start(with, send, "VIEW NOT STARTED"); /* this clears `seen` as well */
        others_go(again ? VwGoSeen : VwGoIn);
        others_end();
        in = out = 0;
        for (uint32_t i = 1; i < cpus; ++i) {
            const IpViewSeen *s = &cpu_of(i)->seen;
            in += s->in;
            out += s->out;
            if (vw_stayed(s)) continue;
            field("IP:VIEW:FAIL:START=", again); field(":CPU=", i); field(":IN=", s->in); field(":OUT=", s->out);
            field(":OUTSIDE=", s->outside); field(":SAME=", s->same); field(":STRAY=", s->stray); ip_say("\r\n");
            stop("VIEW START");
        }
    }
    ip_call(IpCallWatch, 0, 0, 0, 0);
    field("IP:VIEW:START:IN=", in); field(":OUT=", out); ip_say("\r\n");
}

void ip_fixture_view(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint8_t gdtr[16], idtr[16];
    int r[4];
    IpOrderCall call;
    base = with->memory;
    cpus = with->cpus;
    /* Region 0 may begin inside the last block. */
    tables = sg_region_at(base, cpus, 1);
    const uint64_t large[VwProcesses] = {sg_region_at(base, cpus, 2), sg_region_at(base, cpus, 3)};
    if (cpus > 512 || dl_block(base, cpus + 1) > tables || sg_region_at(base, cpus, 5) > base + with->memory_bytes)
        stop("VIEW MEMORY");
    dl_prepare(&cpu_of(0)->head, 0);
    dl_user_pages(dl_block(base, 0), (uint64_t)(cpus + 1) * DlCpuBytes);
    own = __readcr3() & IP_CR3_BASE;
    bits(own, 39, 0x100, 0, 1); /* the kernel is global, for as long as CR4.PGE is set */
    __stosq((unsigned long long *)tables, 0, VwPages * 0x1000 / 8);
    vw_tables((uint64_t *)tables, tables, (uint64_t *)own, large, dl_block(base, 1) + DlIdtAt, DlCpuBytes, cpus);
    for (unsigned p = 0; p <= VwProcesses + 1; ++p) { /* those of the processes, VwShared and VwInt */
        vw_program((uint8_t *)page_at(VwCode + p), p > VwProcesses, offsetof(VwCpu, passes), offsetof(VwCpu, mark),
                   offsetof(VwCpu, left), (uint8_t)(p + 1));
        if (p < VwProcesses)
            vw_program((uint8_t *)(large[p] + VW_LARGE % SgRegionBytes), 0, offsetof(VwCpu, passes), offsetof(VwCpu, mark),
                       offsetof(VwCpu, left), (uint8_t)(p + 1));
    }
    vw_idle((uint8_t *)page_at(VwIdle));
    dl_start(with, send, "VIEW NOT STARTED");
    _sgdt(gdtr);
    __sidt(idtr);
    sg_load(cpu_of(0)->head.gdtr, cpu_of(0)->head.idtr, IpSelTss);
    __cpuid(r, 1);
    if (ip_order_open(&client, &call) != IpOrderDone) stop("VIEW REJECTED");
    for (unsigned i = 0; i < VwPhases; ++i) {
        if (i == VwPhases - 1) {
            check_change();
            check_lifted();
            check_start(with, send);
        }
        if (!vw_phase[i].pcid || (r[2] >> 17 & 1)) run_phase(&vw_phase[i]);
        else { ip_say("IP:VIEW:"); ip_say(vw_phase[i].name); ip_say(":LEFT OUT\r\n"); }
    }
    if (ip_order_close(&client, &call) != IpOrderDone) stop("VIEW REJECTED");
    sg_load(gdtr, idtr, 0);
}
