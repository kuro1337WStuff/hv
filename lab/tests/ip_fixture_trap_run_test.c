/* Host test of firmware/ip_fixture_trap.c as it is: all parts in their order, on one, four and eight processors.
 *
 * The programs run in a small interpreter over the page tables that the fixture has made. Beneath them are the rules
 * of ip_trap.h and ip_debug.h; what ip_trapping.h does with them, the lock, the tables and the flush, is replaced by
 * a few lines (its own test is ip_trapping_test.c). Each processor is a fiber, and the next one goes on every few
 * instructions and at each call. The time is made here and says nothing about a machine.
 *
 * Which comes first at one instruction, the guest's breakpoint or the fetch fault, is not known, so the machine is
 * made both ways, and the part ORDER has to name the right one. At last one processor runs as the images trap-late
 * and trap-kept do, and the fixture has to end in TRAP MISSED and TRAP NOT LEFT.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_trap_run_test.c */
#include <intrin.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_INPLACE 1 /* the image `trap`: hv_config.h makes HV_TRAPS of these */
#define HV_WIRE 1
#define HV_IP_TRAP 1
#include "../../firmware/hv_config.h"
#include "../../firmware/ip_call.h"
#include "../../firmware/ip_fixture_trap.h"
#include "../../firmware/ip_orders.h"
#include "../../firmware/ip_start_page.h"
#include "../../firmware/ip_track.h"
#include "../../firmware/ip_view.h"
#pragma warning(disable : 4702) /* dl_main() has no way back, and the compiler sees it */
__declspec(dllimport) void *__stdcall ConvertThreadToFiber(void *parameter);
__declspec(dllimport) void *__stdcall CreateFiber(size_t stack, void (__stdcall *entry)(void *), void *parameter);
__declspec(dllimport) void __stdcall DeleteFiber(void *fiber);
__declspec(dllimport) void __stdcall SwitchToFiber(void *fiber);

/* ---- what the processor gives to the fixture ---- */
static uint64_t cr2_read(void), cr3_read(void), dr_read(unsigned n);
static void cr3_write(uint64_t value), dr_write(unsigned n, uint64_t value), msr_write(uint32_t msr, uint64_t value), others(void);
static uint64_t msr_read(void) { return 0xfee00c00; } /* 1Bh: on, x2APIC mode */
static void id_read(int r[4]) { r[0] = r[1] = r[2] = r[3] = 0; } /* APIC ID 0 */
#define __readcr2() cr2_read()
#define __readcr3() cr3_read()
#define __writecr3(value) cr3_write(value)
#define __readcr4() UINT64_C(0)
#define __writecr4(value) ((void)(value))
#define __readdr(n) dr_read(n)
#define __writedr(n, value) dr_write(n, value)
#define __readmsr(msr) msr_read()
#define __writemsr(msr, value) msr_write(msr, value)
#define __cpuid(r, leaf) id_read(r)
#define _sgdt(at) ((void)(at))
#define __sidt(at) ((void)(at))
#define __halt() exit(1)
#define _disable() ((void)0)
#define _mm_pause() others()
#define _InterlockedExchange(at, value) (*(at) = 0) /* fail(): here the fixture fails more than once */
#define ip_start_build(page, at, root, entry, argument) ((void)(entry), (void)(argument), (const char *)0)
#include "../../firmware/ip_fixture_trap.c"

/* ---- the machine ---- */
enum {
    Most = 8, Hz = 10000000,
    ExitTicks = 50, CallTicks = 100, /* an instruction is one */
    Period = 40,                    /* of PtCount: less than the exit into a page, as in trial 574 */
    Between = 97,                   /* instructions until the next processor goes on */
    Start = 0x8000, Kernel = 0x1000 /* a frame of code without a site */
};
typedef struct {
    uint64_t cr2, cr3, dr6, dr7, exits, flags, due, late;
    DlHead *head;
    const uint64_t *from;                       /* the frame that the program was entered with */
    uint64_t rip, rsp, word[IpDebugWords];      /* of the fetch; the top of the stack of a handler */
    unsigned cpl;
    int in, resume;      /* in W or A; the instruction behind a hit still has to run */
    int masked, pending; /* the timer */
    unsigned turns;
    IpViewSeen seen;
    IpTrapCpu trap;
    IpDebugCpu debug;
    IpDebugReal real;
    void *fiber;         /* NULL: it waits for a STARTUP */
} Cpu;
static struct {
    IpTraps traps;
    IpDebugList list;
    Cpu cpu[Most];
    uint64_t tsc, watched;
    uint32_t cpus, now;
    int on;              /* tracking */
    int first;           /* the guest's #DB comes before the fetch fault */
    int late, kept;      /* HV_IP_TRAP == 2 and 3 */
    size_t used;
    char log[0x2000];
} mc;
static jmp_buf stopped; /* with one processor only: its fiber is that of main() */
static char stop_name[33];
static __declspec(align(4096)) uint64_t root[512], below_root[512]; /* one to one, in pages of 1 GiB */
static __declspec(align(4096)) uint8_t memory[24 << 20];
static uint8_t ran[sizeof memory >> 12]; /* the tracking lets this frame run */

__declspec(noreturn) static void lost(const char *why)
{
    printf("%.*sfailed: on %u processors, first %d: %s\n", (int)mc.used, mc.log, mc.cpus, mc.first, why);
    exit(1);
}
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
static uint8_t *ran_at(uint64_t frame)
{
    if (frame - (uint64_t)memory >= sizeof memory) lost("a program beside the memory");
    return &ran[(frame - (uint64_t)memory) >> 12];
}
static uint8_t *mem(uint64_t top, uint64_t linear)
{
    const uint64_t *table = (const uint64_t *)top;
    for (unsigned shift = 39;; shift -= 9) {
        const uint64_t e = table[linear >> shift & 511], size = UINT64_C(1) << shift;
        if ((e & 7) != 7) return 0;
        if (shift == 12 || (shift != 39 && (e >> 7 & 1)))
            return (uint8_t *)((e & UINT64_C(0x000ffffffffff000) & ~(size - 1)) | (linear & (size - 1)));
        table = (const uint64_t *)(e & UINT64_C(0x000ffffffffff000));
    }
}

/* ---- exits ---- */
/** The entry: ip_trap_enter() and ip_breakpoint_enter(). */
static void enters(Cpu *me)
{
    IpTrapCpu *trap = &me->trap;
    IpDebugList list;
    if (trap->code[0] && (!me->in || !mc.on || (trap->process && trap->process != me->cr3))) ip_trap_leave(trap);
    if (!mc.list.number) return;
    const uint32_t pages = trap->code[0] ? trap->moves : 0;
    me->debug.in = (uint8_t)me->in;
    me->debug.pages = !mc.late || pages == me->late ? pages : me->debug.pages_were;
    me->late = pages;
    if (!ip_debug_stale(&me->debug, mc.list.number, me->dr7)) return;
    ip_trap_list(&mc.traps, trap, &mc.list, &list);
    ip_trap_waits(trap, &list, ip_debug_load(&me->debug, &list, me->dr7, &me->real));
}
static void exits(Cpu *me) { ++me->exits; mc.tsc += ExitTicks; }
static void many(Cpu *me) { if (ip_trap_many(&me->trap, mc.tsc, Hz)) lost("a page would be paused"); }
static void records(unsigned which) { (void)ip_trap_record(&mc.traps.page[which / IpTrapEach].site[which % IpTrapEach]); }
/** A fetch. In O everything runs. @param other the frame of RIP.
 * @return 1: there was a fault. */
static int fetch(Cpu *me, uint64_t frame, uint64_t linear, uint64_t other)
{
    const uint64_t *code = me->trap.code;
    if (!mc.on || !me->in) return 0;
    uint8_t *may = frame == Kernel ? 0 : ran_at(frame);
    if (!may || *may) {
        const int sites = ip_trap_has(&mc.traps, frame);
        if (code[0] ? frame == code[0] || frame == code[1] || (mc.kept && !sites) : !sites) return 0;
        if (me->trap.at) ip_trap_left(&mc.traps, &me->trap, me->rip, me->cpl, me->rsp, me->word, me->cpl ? 0 : IpDebugWords);
        if (!ip_trap_go(&mc.traps, &me->trap, frame, other, me->cr3, me->flags)) lost("a fault without a reason");
        const unsigned silent = ip_trap_silent(&mc.traps, &me->trap, me->rip, me->cpl, me->rsp, me->flags);
        if (silent) records(silent - 1);
        if (code[0]) many(me);
    } else {
        IpTrapPage *page = ip_trap_wants(&mc.traps, linear, frame);
        *may = 1;
        if (page) {
            page->frame = frame;
            ip_debug_change(&mc.list);
        }
    }
    exits(me);
    enters(me);
    return 1;
}
/** A gate of the guest: its code is in a page without a site, and its stack begins with the frame.
 * @param error 1: with an error code. */
static void kernel(Cpu *me, int error, uint64_t rip, uint64_t flags)
{
    const uint64_t frame[5] = {6, rip, me->from[1], flags, me->from[3]};
    for (unsigned i = 0; i < IpDebugWords; ++i) me->word[i] = frame[i + !error];
    me->rip = Kernel;
    me->rsp = (uint64_t)me->head + DlOtherAt + 0x1000 - 40 - 8 * (uint64_t)error;
    me->cpl = 0;
    (void)fetch(me, Kernel, Kernel, 0);
}

static uint64_t cr2_read(void) { return mc.cpu[mc.now].cr2; }
static uint64_t cr3_read(void) { return mc.cpu[mc.now].cr3; }
/** The watch: W from a CR3 that names the watched table to one that does not, with an exit at each. */
static void cr3_write(uint64_t value)
{
    Cpu *me = &mc.cpu[mc.now];
    const int in = mc.watched && value == mc.watched;
    me->cr3 = value;
    if (in == me->in) return;
    me->in = in;
    exits(me);
    ++*(in ? &me->seen.in : &me->seen.out);
    enters(me);
}
static uint64_t dr_read(unsigned n)
{
    if (n != 6) lost("a debug register that nobody reads");
    return mc.cpu[mc.now].dr6;
}
static void dr_write(unsigned n, uint64_t value)
{
    Cpu *me = &mc.cpu[mc.now];
    if (n == 6) me->dr6 = value;
    else if (n == 7) { me->dr7 = value; enters(me); }
    else *(me->debug.held >> n & 1 ? &me->debug.own.dr[n] : &me->real.dr[n]) = value;
}
static void msr_write(uint32_t msr, uint64_t value)
{
    Cpu *me = &mc.cpu[mc.now];
    if (msr == 0x838) me->due = value ? mc.tsc + value / PtCount * Period : 0; /* the initial count */
    else if (msr == 0x832) me->masked = value >> 16 & 1;     /* its LVT */
}

/* ---- a program ---- */
/** The guest's own gate of an interrupt or a #DB, on a stack in the block of the processor. */
static void event(Cpu *me, uint64_t vector, uint64_t rip)
{
    DlTrap *t = (DlTrap *)((uint8_t *)me->head + DlOtherAt + 0x1000 - sizeof *t);
    kernel(me, 0, rip, me->flags);
    me->resume = 0;
    t->vector = vector;
    t->rip = rip;
    t->cs = DlSelCode;
    t->rflags = me->flags;
    dl_trap(t);
    if (t->rip != rip) lost("a handler has moved RIP");
    me->flags = t->rflags;
}
/** Breakpoints at an instruction. @return 1: there was a #DB, and all begins again. */
static int breaks(Cpu *me, uint64_t rip)
{
    IpDebugCpu *d = &me->debug;
    int mine = 0;
    if (me->flags & DlRf) return 0;
    const int guest = (me->dr7 & 3) && (d->held & 1 ? d->own.dr[0] : me->real.dr[0]) == rip; /* it uses DR0 only */
    for (unsigned s = 0; s < IpDebugSites; ++s) mine |= d->slot[s] && d->site[s].address == rip;
    if (!mine && !guest) return 0;
    if (d->held) exits(me);
    me->trap.hit = 0;
    for (unsigned s = 0; s < IpDebugSites; ++s) if (d->slot[s] && d->site[s].address == rip) {
        if (s < IpDebugPlain || d->site[s].process != me->cr3) lost("a hit of a site that is not of this process");
        records(ip_trap_hit(&me->trap, s, d->site[s].id, me->rsp, guest));
        many(me);
    }
    if (guest) {
        me->trap.hit = 0;
        me->dr6 = IP_DR6_NONE | 1;
        event(me, 1, rip);
    } else {
        me->flags |= DlRf;
        me->resume = 1;
        enters(me);
    }
    return 1;
}
static uint64_t *word(const Cpu *me, const uint8_t *disp)
{
    int32_t at;
    memcpy(&at, disp, 4);
    return (uint64_t *)((uint8_t *)me->head + at);
}
static uint64_t jump(uint64_t next, const uint8_t *rel)
{
    int32_t by;
    memcpy(&by, rel, 4);
    return next + (int64_t)by;
}
void dl_go(DlHead *cpu, const uint64_t frame[5])
{
    Cpu *me = &mc.cpu[mc.now];
    uint64_t rip = frame[0], rax = 0, back = 0;
    int zero = 0;
    me->head = cpu;
    me->from = frame;
    me->flags = frame[2];
    if ((frame[1] & 3) != 3) lost("a program below CPL 3");
    for (;;) {
        if (++me->turns % Between == 0) others();
        if (me->debug.number != mc.list.number) enters(me); /* it was kicked for a change of the list */
        if (me->due && mc.tsc >= me->due) {
            me->due = 0;
            me->pending |= !me->masked;
        }
        if (me->pending && (me->flags & DlIf)) {
            me->pending = 0;
            if (me->resume) { /* before the instruction of a hit */
                exits(me);
                ip_trap_interrupted(&me->trap);
                me->flags &= ~(uint64_t)DlRf;
            }
            event(me, DlVector, rip);
            continue;
        }
        const uint8_t *first = mem(me->cr3, rip);
        uint8_t i[8];
        if (!first) lost("a program left its way");
        for (unsigned b = 0; b < sizeof i; ++b) {
            const uint8_t *p = mem(me->cr3, rip + b);
            i[b] = p ? *p : 0;
        }
        const unsigned size = i[0] == 0x90 || i[0] == 0xc3 ? 1 : i[0] == 0xcd ? 2 : i[0] == 0xe8 || i[0] == 0xe9 ? 5 : i[0] == 0x0f ? 6
                              : i[0] == 0x48 && i[1] == 0xff && !i[2] ? 3 : 7;
        const uint64_t here = (uint64_t)first & ~UINT64_C(0xfff), next = rip + size;
        me->rip = rip;
        me->rsp = frame[3];
        me->cpl = 3;
        if (mc.first && breaks(me, rip)) continue;
        if (fetch(me, here, rip, here)) continue;
        if ((next - 1) >> 12 != rip >> 12) {
            const uint8_t *behind = mem(me->cr3, (rip | 0xfff) + 1);
            if (!behind) lost("a program left its way");
            if (fetch(me, (uint64_t)behind & ~UINT64_C(0xfff), (rip | 0xfff) + 1, here)) continue;
        }
        if (!mc.first && breaks(me, rip)) continue;

        ++mc.tsc;
        if (i[0] == 0xcd && i[1] == DlEnd) break;
        if (i[0] == 0x90) rip = next;
        else if (i[0] == 0xc3) rip = back;
        else if (i[0] == 0xe8) { back = next; rip = jump(next, i + 1); }
        else if (i[0] == 0xe9) rip = jump(next, i + 1);
        else if (i[0] == 0x0f && (i[1] == 0x84 || i[1] == 0x85)) rip = zero == (i[1] == 0x84) ? jump(next, i + 2) : next;
        else if (size == 3) {
            uint64_t *to = (uint64_t *)mem(me->cr3, rax);
            if (!to) { /* #PF: a write at CPL 3 to a page that is not there. Its frame has RF = 1 (p. 713) */
                PtFault *f = (PtFault *)((uint8_t *)me->head + DlOtherAt + 0x1000 - sizeof *f);
                kernel(me, 1, rip, me->flags | DlRf);
                me->resume = 0;
                me->cr2 = rax;
                f->error = 6;
                f->rip = rip;
                f->rflags = me->flags | DlRf;
                pt_fault(f);
                me->flags = f->rflags;
                continue;
            }
            ++*to;
            rip = next;
        } else if (!memcmp(i, "\x48\xff\x83", 3)) { ++*word(me, i + 3); rip = next; }
        else if (!memcmp(i, "\x48\xff\x8b", 3)) { zero = !--*word(me, i + 3); rip = next; }
        else if (!memcmp(i, "\x48\x8b\x83", 3)) { rax = *word(me, i + 3); rip = next; }
        else lost("an instruction that nobody knows");
        me->flags &= ~(uint64_t)DlRf;
        me->resume = 0;
    }
    me->resume = 0;
    me->flags = 0;
    kernel(me, 0, rip + 2, 0);
}
void dl_gates(void) {}
void dl_end(void) {}
void dl_enter(void) {}
void fx_gates(void) {}
void pt_gate(void) {}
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
static uint64_t trap_order(uint64_t what, uint64_t b, uint64_t c)
{
    const char *why = 0;
    uint64_t gone;
    unsigned which = (unsigned)(b - IpTrapFirst);
    if (!mc.on) lost("TRAP NO TRACK");
    if (what == IpTrapArm) why = ip_trap_arm(&mc.traps, &mc.list, b, c & 0xff, c >> 8, &which);
    else if (what != IpTrapDisarm || !ip_trap_disarm(&mc.traps, &mc.list, which, &gone)) why = "SITE NOT ARMED";
    if (why) lost(why);
    IpTrapPage *page = &mc.traps.page[which / IpTrapEach];
    if (what == IpTrapArm && !page->frame) { /* ip_trap_place(): has it run already? */
        const uint64_t frame = (uint64_t)mem(mc.watched, page->linear);
        if (frame && *ran_at(frame)) page->frame = frame;
    }
    return IpTrapFirst + which;
}
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    Cpu *me = &mc.cpu[mc.now];
    const uint64_t text[5] = {a, b, c, d, 0};
    uint64_t value = 0;
    IpTrapTold told;
    mc.tsc += CallTicks;
    ++me->exits;
    switch (op) {
    case IpCallText:
        if (mc.used + 33 > sizeof mc.log) lost("too many lines");
        strcpy_s(mc.log + mc.used, sizeof mc.log - mc.used, (const char *)text);
        mc.used += strlen(mc.log + mc.used);
        break;
    case IpCallStop:
        if (!mc.late && !mc.kept) lost((const char *)text);
        strcpy_s(stop_name, sizeof stop_name, (const char *)text);
        longjmp(stopped, 1);
    case IpCallAsk: value = a == IpAskClock ? mc.tsc : me->exits; break; /* the clock has 10 MHz too */
    case IpCallWatch: mc.watched = a; break;
    case IpCallSeen: value = ((const uint64_t *)&me->seen)[a]; break;
    case IpCallTrack:
        if (!a == !mc.on) lost(a ? "TRACK TWICE" : "TRACK NONE");
        mc.on = a != 0;
        memset(ran, 0, sizeof ran);
        if (!a) (void)ip_trap_end(&mc.traps, &mc.list, IpTrapOverTrack);
        break;
    case IpCallTrap: value = trap_order(a, b, c); break;
    case IpCallTrapTold:
        value = ~UINT64_C(0);
        if (b >= sizeof told / 8 || !ip_trap_next(&mc.traps, &a, &told)) break;
        for (uint32_t i = 0; i < mc.cpus; ++i) ip_trap_add(&mc.traps, &mc.cpu[i].trap, &told);
        value = ((const uint64_t *)&told)[b];
        break;
    default: lost("a call that nobody knows");
    }
    others();
    return value;
}

/** The machine as the firmware leaves it to the fixture. */
static void anew(uint32_t processors, int first, void *fiber)
{
    memset(&mc, 0, sizeof mc);
    memset(ran, 0, sizeof ran);
    memset(number, 0, sizeof number); /* the fixture runs once in a machine */
    mc.cpus = processors;
    mc.first = first;
    for (unsigned i = 0; i < Most; ++i) mc.cpu[i].dr7 = 0x400;
    mc.cpu[0].fiber = fiber;
    mc.cpu[0].cr3 = (uint64_t)root;
}
static uint64_t value_of(const char *name, const char *what)
{
    const char *line = strstr(mc.log, name), *at = line ? strstr(line, what) : 0;
    if (!at || at > strchr(line, '\n')) lost(what);
    return strtoull(at + strlen(what), 0, 16);
}
int main(void)
{
    static const char *const parts[] = {"HALF:", "RING:", "LOOP:", "CALL:", "EDGE:", "TIMER:", "BETWEEN:", "MOVED:", "OTHER:", "LESS:",
                                        "FAULT:", "ORDER:", "END:"};
    static const uint32_t machines[] = {1, 4, Most};
    static const uint32_t ids[Most] = {0, 1, 2, 3, 4, 5, 6, 7};
    static const struct { const char *part, *stop; } wrong[2] = {{"HALF:", "TRAP MISSED"}, {"CALL:", "TRAP NOT LEFT"}};
    void *const fiber = ConvertThreadToFiber(0);
    IpFixtureSmp with = {.start_page = Start, .memory = (uint64_t)memory, .memory_bytes = sizeof memory, .ids = ids};
    for (unsigned i = 0; i < 512; ++i) {
        root[i] = (uint64_t)below_root | 7;
        below_root[i] = 0x87;
    }
    root[PtEntry] = 0;
    for (unsigned n = 0; n < 2 * sizeof machines / sizeof machines[0]; ++n) {
        with.cpus = machines[n / 2];
        anew(with.cpus, n & 1, fiber);
        ip_fixture_trap(&with, send);
        const char *line = mc.log;
        for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; ++i) {
            if (strncmp(line, "IP:TRAP:", 8) || strncmp(line + 8, parts[i], strlen(parts[i]))) lost(parts[i]);
            line = strchr(line, '\n') + 1;
        }
        if (*line) lost("more lines than parts");
        if (value_of("IP:TRAP:ORDER:", ":FIRST=") != (uint64_t)mc.first) lost("ORDER names the wrong one");
        if (value_of("IP:TRAP:OTHER:", ":HITS=") || value_of("IP:TRAP:OTHER:", ":VISITS=")) lost("the other process has counts");
        for (uint32_t i = 1; i < mc.cpus; ++i) DeleteFiber(mc.cpu[i].fiber);
    }

    with.cpus = 1;
    for (volatile int n = 0; n < 2; ++n) {
        anew(1, 0, fiber);
        mc.late = !n;
        mc.kept = n;
        if (!setjmp(stopped)) {
            ip_fixture_trap(&with, send);
            lost("a defect has changed nothing");
        }
        const char *line = strstr(mc.log, "IP:TRAP:FAIL:PART=");
        if (!line || strncmp(line + 18, wrong[n].part, strlen(wrong[n].part)) || strcmp(stop_name, wrong[n].stop)) lost(stop_name);
    }
    puts("ip_fixture_trap_run: all parts on 1, 4 and 8 processors, in both orders, and both defects");
    return 0;
}
