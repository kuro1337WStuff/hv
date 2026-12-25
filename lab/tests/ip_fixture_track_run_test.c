/* Host test of firmware/ip_fixture_track.c as it is: all parts in their order, on one, four and eight processors.
 * So it shows what no test of a single part can: that each finds the pages as it needs them, whatever the parts
 * before have left there.
 *
 * The programs run in the interpreter of ip_fixture_track_cpu.h, over the page tables that the fixture has made.
 * Beneath them are the rules of ip_track.h with their store; what ip_tracking.h does with them, the lock, the
 * tables and the flush, is replaced by a few lines (its own test is ip_tracking_test.c). Each processor is a fiber,
 * and the next one goes on every few instructions and at each call. The time is made here and says nothing about a
 * machine.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_track_run_test.c */
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/hv_sha256.h"
#include "../../firmware/ip_call.h"
#include "../../firmware/ip_fixture_track.h"
#include "../../firmware/ip_start_page.h"
#include "../../firmware/ip_view.h"
#pragma warning(disable : 4702) /* dl_main() has no way back, and the compiler sees it */
__declspec(dllimport) void *__stdcall ConvertThreadToFiber(void *parameter);
__declspec(dllimport) void *__stdcall CreateFiber(size_t stack, void (__stdcall *entry)(void *), void *parameter);
__declspec(dllimport) void __stdcall DeleteFiber(void *fiber);
__declspec(dllimport) void __stdcall SwitchToFiber(void *fiber);

/* ---- what the processor gives to the fixture ---- */
static uint64_t cr3_read(void), tsc_now(void);
static void cr3_write(uint64_t value), others(void), stored(const uint8_t *page);
static uint64_t msr_read(void) { return 0xfee00c00; } /* 1Bh: on, x2APIC mode */
static void id_read(int r[4]) { r[0] = r[1] = r[2] = r[3] = 0; } /* APIC ID 0 */
#define __readcr3() cr3_read()
#define __writecr3(value) cr3_write(value)
#define __readcr4() UINT64_C(0)
#define __writecr4(value) ((void)(value))
#define __rdtsc() tsc_now()
#define __readmsr(msr) msr_read()
#define __writemsr(msr, value) ((void)(msr), (void)(value))
#define __cpuid(r, leaf) id_read(r)
#define _sgdt(at) ((void)(at))
#define __sidt(at) ((void)(at))
#define __halt() exit(1)
#define _mm_pause() others()
#define ip_start_build(page, at, root, entry, argument) ((void)(entry), (void)(argument), (const char *)0)
/* The fixture itself writes into tracked pages with these. */
#define tr_content(page, what, cpu, in) (stored(page), tr_content(page, what, cpu, in))
#define tr_loop(page, writes, until) (stored(page), tr_loop(page, writes, until))
#include "../../firmware/ip_fixture_track.c"
#undef tr_content
#undef tr_loop
#include "ip_fixture_track_cpu.h"

/* ---- the machine ---- */
enum {
    Most = 8, Hz = 10000000,
    FaultTicks = 10000, CallTicks = 100, ReadTicks = 400, /* of a fault, a call and an RDTSC. All else is one */
    Between = 97,                                         /* instructions from one interrupt to the next */
    Start = 0x8000
};
typedef struct {
    uint64_t cr3, exits;
    DlHead *head;
    int in, cpl, lets; /* in W; of the program that runs; it lets interrupts in */
    uint64_t code;     /* where its instruction is */
    unsigned turns;
    IpViewSeen seen;
    IpTrackCpu track;
    void *fiber;       /* NULL: it waits for a STARTUP */
} Cpu;
static struct {
    IpTrack track;
    Cpu cpu[Most];
    uint64_t tsc, watched;
    uint32_t cpus, now;
    size_t used;
    char log[0x2000];
} mc;
static __declspec(align(4096)) uint64_t root[512], below_root[512]; /* one to one, in pages of 1 GiB */
static __declspec(align(4096)) uint8_t memory[24 << 20];

__declspec(noreturn) static void lost(const char *why)
{
    printf("%.*sfailed: on %u processors: %s\n", (int)mc.used, mc.log, mc.cpus, why);
    exit(1);
}
static uint64_t cr3_read(void) { return mc.cpu[mc.now].cr3; }
static uint64_t tsc_now(void) { return mc.tsc; }
static uint64_t clock_read(void) { return mc.tsc += ReadTicks; }
/** Let the next processor go on. */
static void others(void)
{
    for (uint32_t n = 1; n < mc.cpus; ++n) {
        const uint32_t next = (mc.now + n) % mc.cpus;
        if (!mc.cpu[next].fiber) continue;
        mc.now = next;
        SwitchToFiber(mc.cpu[next].fiber);
        return;
    }
}
/** The watch: W from a CR3 that names the watched table to one that does not, with an exit at each. */
static void cr3_write(uint64_t value)
{
    Cpu *me = &mc.cpu[mc.now];
    const int in = mc.watched && value == mc.watched;
    me->cr3 = value;
    if (in == me->in) return;
    me->in = in;
    ++me->exits;
    ++*(in ? &me->seen.in : &me->seen.out);
}

/* ---- tracking ---- */
static void note(IpTrackFrame *p, IpTrackRecord *r)
{
    if (r->cpl != 3) return;
    memcpy(mc.track.stage, (const void *)r->frame, sizeof mc.track.stage);
    hv_sha256(mc.track.stage, sizeof mc.track.stage, r->hash);
    (void)ip_track_keep(&mc.track, p, r);
}
static void shut(IpTrackOpening *o)
{
    IpTrackRecord r = o->from;
    IpTrackFrame *p = ip_track_close(&mc.track, o, mc.tsc);
    r.why = IpTrackClosed;
    note(p, &r);
}
/** An exit: close what is due. */
static void look(uint64_t rip, uint64_t rcx)
{
    ++mc.cpu[mc.now].exits;
    for (unsigned i = 0; i < IpTrackOpenings; ++i)
        if (ip_track_due(&mc.track.opening[i], mc.now, rip, rcx, mc.tsc)) shut(&mc.track.opening[i]);
}
static void fault(uint64_t frame, uint64_t linear, IpTrackKind kind, uint64_t rip)
{
    IpTrack *t = &mc.track;
    Cpu *me = &mc.cpu[mc.now];
    const IpTrackFault f = {.frame = frame, .rip = rip, .process = me->cr3, .kind = kind, .cpl = (uint8_t)me->cpl, .outside = !me->in};
    IpTrackRecord r = {.tsc = mc.tsc, .process = me->cr3, .linear = linear, .frame = frame, .rip = rip, .efer = 0x500,
                       .cs = me->cpl ? 0x2fb : 0x29b, .cpu = mc.now, .cpl = (uint8_t)me->cpl};
    IpTrackFrame *p;
    IpTrackWhy why = IpTrackFirst;
    IpTrackOver end = IpTrackOn;
    IpTrackOpening *o;
    ++me->exits;
    const IpTrackStep next = ip_track_fault(t, &me->track, &f, mc.tsc, &p, &why, &end);
    if (next == IpTrackStale) lost("a fault without a reason");
    while (next == IpTrackOpens && (o = ip_track_crowded(t, mc.now)) != 0) shut(o);
    if (next == IpTrackOpens || next == IpTrackRuns) {
        r.why = (uint8_t)why;
        note(p, &r);
    }
    mc.tsc += FaultTicks;
    if (next == IpTrackOpens) ip_track_open(t, p, mc.now, f.cpl, rip, 0, mc.tsc)->from = r;
    if (ip_track_spent(t, mc.tsc, FaultTicks) && end == IpTrackOn) end = IpTrackOverBusy;
    if (end != IpTrackOn) ip_track_finish(t, end);
}
/** An access. In O a page can always run, and in both a write to one that runs is seen.
 * @return 1: there was a fault. */
static int touch(uint64_t at, uint64_t linear, IpTrackKind kind, uint64_t rip)
{
    if (!mc.track.on || (!mc.cpu[mc.now].in && kind == IpTrackFetch)) return 0;
    const IpTrackFrame *p = ip_track_find(&mc.track, at & ~UINT64_C(0xfff), 0);
    if (ip_track_may(p ? p->state : IpTrackNot, kind)) return 0;
    fault(at & ~UINT64_C(0xfff), linear, kind, rip);
    return 1;
}
static void stored(const uint8_t *page)
{
    mc.cpu[mc.now].cpl = 0;
    while (touch((uint64_t)page, (uint64_t)page, IpTrackWrite, (uint64_t)page)) {}
}

/* ---- a program ---- */
static uint64_t *word(uint64_t offset) { return (uint64_t *)((uint8_t *)mc.cpu[mc.now].head + offset); }
static uint8_t *mem(uint64_t top, uint64_t linear, TrAccess how, uint64_t rip)
{
    uint64_t at = linear;
    if (top != (uint64_t)root) {
        const uint64_t *table = (const uint64_t *)top;
        for (unsigned shift = 39;; shift -= 9) {
            const uint64_t e = table[linear >> shift & 511], size = UINT64_C(1) << shift;
            if ((e & 7) != 7) return 0;
            at = (e & UINT64_C(0x000ffffffffff000) & ~(size - 1)) | (linear & (size - 1));
            if (shift == 12 || (e >> 7 & 1)) break;
            table = (const uint64_t *)(e & UINT64_C(0x000ffffffffff000));
        }
    }
    /* Behind a fault the instruction begins again, so in the end it has all its rights at the same time. */
    if (how == TrFetches) {
        mc.cpu[mc.now].code = at;
        while (touch(at, linear, IpTrackFetch, rip)) {}
    } else if (how == TrWrites) while (touch(mc.cpu[mc.now].code, rip, IpTrackFetch, rip) || touch(at, linear, IpTrackWrite, rip)) {}
    return (uint8_t *)at;
}
static void turn(uint64_t rip, uint64_t rcx)
{
    Cpu *me = &mc.cpu[mc.now];
    ++mc.tsc;
    if (++me->turns % Between) return;
    if (me->lets && ip_track_listens(&mc.track, mc.now, me->in)) look(rip, rcx);
    others();
}
void dl_go(DlHead *cpu, const uint64_t frame[5])
{
    Cpu *me = &mc.cpu[mc.now];
    me->head = cpu;
    me->cpl = frame[1] & 3;
    me->lets = frame[2] >> 9 & 1;
    if (!tr_run(me->cr3, frame[0])) lost("a program left its way");
    me->cpl = 0;
}
void dl_gates(void) {}
void dl_end(void) {}
void dl_enter(void) {}
void fx_gates(void) {}
void sg_load(const uint8_t *gdtr, const uint8_t *idtr, uint64_t tss) { (void)gdtr; (void)idtr; (void)tss; }

static void __stdcall started(void *head) { dl_main((DlHead *)head); }
static void send(uint32_t id, uint32_t low)
{
    Cpu *to = &mc.cpu[id];
    if (low != sg_icr(SgStartup, 0, ip_start_vector(Start)) || to->fiber) return;
    to->cr3 = (uint64_t)root;
    to->fiber = CreateFiber(0, started, (void *)dl_block((uint64_t)memory, id + 1));
    if (!to->fiber) lost("no fiber");
}

/* ---- the calls: ip_call.h ---- */
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    Cpu *me = &mc.cpu[mc.now];
    const uint64_t text[5] = {a, b, c, d, 0};
    uint64_t value = 0;
    mc.tsc += CallTicks;
    look(0, 0);
    switch (op) {
    case IpCallText:
        if (mc.used + 33 > sizeof mc.log) lost("too many lines");
        strcpy_s(mc.log + mc.used, sizeof mc.log - mc.used, (const char *)text);
        mc.used += strlen(mc.log + mc.used);
        break;
    case IpCallStop: lost((const char *)text);
    case IpCallAsk: value = a == IpAskClock ? mc.tsc : me->exits; break; /* the clock has 10 MHz too */
    case IpCallWatch:
        mc.watched = a;
        if (!a && mc.track.on) ip_track_finish(&mc.track, IpTrackOverWatch);
        break;
    case IpCallSeen: value = ((const uint64_t *)&me->seen)[a]; break;
    case IpCallTrack:
        if (!a == !mc.track.on) lost(a ? "TRACK TWICE" : "TRACK NONE");
        if (a) ip_track_begin(&mc.track, (IpTrackKeep)a, Hz, mc.tsc);
        else ip_track_finish(&mc.track, IpTrackOverOrder);
        break;
    case IpCallTold: if (!ip_track_word(&mc.track, (IpTrackTell)a, b, c, &value)) value = ~UINT64_C(0); break;
    default: lost("a call that nobody knows");
    }
    others();
    return value;
}

int main(void)
{
    static const char *const parts[] = {"NONE:", "WATCH:", "LAYERS:", "ALIAS:", "OUTSIDE:", "SELF:", "LATER:", "SHUT:", "OFF:",
                                        "FULL:KEEP=0000000000000001:", "FULL:KEEP=0000000000000002:",
                                        "HOT:OVER=0000000000000005:", /* BUSY: a fault takes 1 ms here */
                                        "END:OVER=0000000000000002", "AFTER:"};
    static const uint32_t machines[] = {1, 4, Most};
    static const uint32_t ids[Most] = {0, 1, 2, 3, 4, 5, 6, 7};
    void *const first = ConvertThreadToFiber(0);
    for (unsigned i = 0; i < 512; ++i) {
        root[i] = (uint64_t)below_root | 7;
        below_root[i] = 0x87;
    }
    root[TrEntry] = 0;
    for (unsigned n = 0; n < sizeof machines / sizeof machines[0]; ++n) {
        const IpFixtureSmp with = {.start_page = Start, .memory = (uint64_t)memory, .memory_bytes = sizeof memory,
                                   .ids = ids, .cpus = machines[n]};
        memset(&mc, 0, sizeof mc);
        mc.cpus = machines[n];
        mc.cpu[0].fiber = first;
        mc.cpu[0].cr3 = (uint64_t)root;
        ip_fixture_track(&with, send);
        const char *line = mc.log;
        for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; ++i) {
            if (strncmp(line, "IP:TRACK:", 9) || strncmp(line + 9, parts[i], strlen(parts[i]))) lost(parts[i]);
            line = strchr(line, '\n') + 1;
        }
        if (*line) lost("more lines than parts");
        /* The first layer of LATER was written while its page was open, or the part shows less than it says. */
        const char *inside = strstr(mc.log, ":INSIDE=");
        if (!inside || strtoull(inside + 8, 0, 16) != mc.cpus) lost("LATER has no layer from an opening");
        for (uint32_t i = 1; i < mc.cpus; ++i) DeleteFiber(mc.cpu[i].fiber);
    }
    puts("ip_fixture_track_run: each part finds the pages that it needs, on 1, 4 and 8 processors");
    return 0;
}
