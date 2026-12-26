/* Host test of firmware/ip_fixture_copy.c as it is, with the rules of its header: all parts in their order, on one,
 * two, four and eight processors, and then with a gate that does not close in one part, which has to end there. And
 * with STARTUPs that are lost behind each INIT: the sender has to go on, to say so, and to stop if none arrives.
 *
 * The programs run in a small interpreter over the page tables that the fixture has made. Beneath them are the real
 * ip_copy.h and ip_copying.h; the lock, the gate and the guest's memory are made here (their own test is
 * ip_copying_test.c). Each processor is a fiber, and the next one goes on every few instructions and at each call, but
 * not while the gate is closed. The time is made here and says nothing about a machine.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_copy_run_test.c */
#include <intrin.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_call.h"
#include "../../firmware/ip_fixture_copy.h"
#include "../../firmware/ip_start_page.h"
#pragma warning(disable : 4702) /* dl_main() has no way back, and the compiler sees it */
__declspec(dllimport) void *__stdcall ConvertThreadToFiber(void *parameter);
__declspec(dllimport) void *__stdcall CreateFiber(size_t stack, void (__stdcall *entry)(void *), void *parameter);
__declspec(dllimport) void __stdcall DeleteFiber(void *fiber);
__declspec(dllimport) void __stdcall SwitchToFiber(void *fiber);

/* ---- what the processor gives to the fixture ---- */
static uint64_t cr3_read(void), tsc_now(void), msr_read(uint32_t msr);
static void cr3_write(uint64_t value), others(void), msr_write(uint32_t msr, uint64_t value);
static void id_read(int r[4]) { r[0] = r[1] = r[2] = r[3] = 0; } /* APIC ID 0 */
static volatile long *failed_at; /* the first processor to fail notes it there, and for good */
static long exchange(volatile long *at, long value) { const long was = *at; *at = value; failed_at = at; return was; }
#define _InterlockedExchange(at, value) exchange(at, value)
#define __readcr3() cr3_read()
#define __writecr3(value) cr3_write(value)
#define __readcr4() UINT64_C(0)
#define __writecr4(value) ((void)(value))
#define __rdtsc() tsc_now()
#define __readmsr(msr) msr_read(msr)
#define __writemsr(msr, value) msr_write(msr, value)
#define __cpuid(r, leaf) id_read(r)
#define _sgdt(at) ((void)(at))
#define __sidt(at) ((void)(at))
#define __halt() exit(1)
#define _mm_pause() others()
#define ip_start_build(page, at, flat, entry, argument) ((void)(entry), (void)(argument), (const char *)0)
#include "../../firmware/ip_fixture_copy.c"

/* ---- the machine ---- */
enum {
    Most = 8, Hz = 10000000, CallTicks = 100, /* of a call. An instruction and a word that is copied are one */
    Between = 97,                             /* instructions until the next processor goes on */
    Tick = 300,                               /* from the write of a timer to its interrupt */
    Start = 0x8000, IP_TRACK_OWN = 0x1000
};
typedef struct {
    uint64_t cr3, exits, due; /* due: of the timer; 0: it does not run */
    DlHead *head;
    int lets, waits, masked;  /* it lets interrupts in; one waits; those of the timer are masked */
    unsigned turns;
    void *fiber;              /* NULL: it waits for a STARTUP */
} Cpu;
typedef struct { __declspec(align(4096)) uint8_t vmcb[0x1000]; uint8_t sx; } IpCpu;
typedef struct { uint32_t cpus; struct { uint64_t hz; } clock; struct { uint64_t reach; } map; uint8_t *track; } IpHv;
static struct {
    Cpu cpu[Most];
    uint64_t tsc;
    uint32_t cpus, now, words; /* words: that the copies have read */
    uint32_t lose, left[Most]; /* STARTUPs that are lost behind each INIT; those still to be lost */
    uint32_t spare, inits[Most]; /* the first INITs of a processor behind which none is lost; those it has had */
    int held, closed;
    const char *open, *stop; /* the part in which the gate does not close, and how that has to end; NULL: none */
    size_t used;
    char log[0x1000];
} mc;
static IpCpu one;
static IpHv board, *ip_hv = &board;
static __declspec(align(4096)) uint8_t store[IP_TRACK_OWN + sizeof(IpCopy)];
static __declspec(align(4096)) uint64_t flat[512], below_root[512]; /* one to one, in pages of 1 GiB */
static __declspec(align(4096)) uint8_t memory[24 << 20], hidden[3][4096];
static jmp_buf ended;

/** Does the gate stay open now? */
static int is_open(void) { return mc.open && !strcmp(part, mc.open); }
__declspec(noreturn) static void lost(const char *why)
{
    if (is_open() && !mc.now && !strcmp(why, mc.stop)) longjmp(ended, 1); /* processor 0 has the stack of main() */
    printf("%.*sfailed: on %u processors, open in %s: %s\n", (int)mc.used, mc.log, mc.cpus, mc.open ? mc.open : "no part", why);
    exit(1);
}
static uint64_t cr3_read(void) { return mc.cpu[mc.now].cr3; }
static void cr3_write(uint64_t value) { mc.cpu[mc.now].cr3 = value; }
static uint64_t tsc_now(void) { return mc.tsc; }
/** 1Bh: on, x2APIC mode. C0000080h: LMA, LME and NXE. */
static uint64_t msr_read(uint32_t msr) { return msr == 0x1b ? 0xfee00c00 : 0xd00; }
static void timer(Cpu *me)
{
    if (!me->due || mc.tsc < me->due) return;
    me->due = 0;
    if (!me->masked) me->waits = 1;
}
static void msr_write(uint32_t msr, uint64_t value)
{
    Cpu *me = &mc.cpu[mc.now];
    timer(me);
    if (msr == 0x832) me->masked = value >> 16 & 1;
    if (msr == 0x838) me->due = value ? mc.tsc + Tick : 0;
}
/** Let the next processor go on. */
static void others(void)
{
    if (mc.closed) lost("a processor goes on while the gate is closed");
    for (uint32_t n = 1; n < mc.cpus; ++n) {
        const uint32_t next = (mc.now + n) % mc.cpus;
        if (!mc.cpu[next].fiber) continue;
        mc.now = next;
        SwitchToFiber(mc.cpu[next].fiber);
        return;
    }
}

/* ---- the copy ---- */
static int ip_map_take(IpCpu *c, int quit) { (void)c; if (mc.held || !quit) lost("the lock"); return mc.held = 1; }
static void ip_map_close(IpCpu *c) { (void)c; mc.closed = !is_open(); mc.tsc += 50; }
static void ip_map_done(int changed) { if (!mc.held || changed) lost("the lock"); mc.held = mc.closed = 0; }
static uint64_t copy_ticks(const void *clock, uint64_t units) { (void)clock; return units; }
static uint64_t copy_deadline(const void *clock, uint64_t units) { (void)clock; return mc.tsc + units; }
static int copy_due(uint64_t end) { return mc.tsc >= end; }
static int ip_guest_word(IpCpu *c, uint64_t at, uint64_t *value)
{
    (void)c;
    if (!mc.held || (board.cpus > 1 && !mc.closed && !is_open())) lost("a word without a hold");
    if (at < (uint64_t)memory || at >= (uint64_t)memory + sizeof memory) return 0;
    ++mc.tsc;
    if (!(++mc.words % 61) && is_open()) others(); /* no part of a page: else the others are at the same step for each entry */
    *value = *(const uint64_t *)at;
    return 1;
}
static void ip_guest_done(IpCpu *c) { (void)c; }
#define ip_clock_ticks copy_ticks
#define ip_clock_deadline copy_deadline
#define ip_clock_due copy_due
#include "../../firmware/ip_copying.h"
static void vmcb(unsigned at, uint64_t value) { memcpy(one.vmcb + at, &value, 8); }

/* ---- the programs ---- */
static uint8_t *mem(uint64_t top, uint64_t linear)
{
    const uint64_t *table = (const uint64_t *)top;
    for (unsigned shift = 39;; shift -= 9) {
        const uint64_t e = table[linear >> shift & 511], size = UINT64_C(1) << shift;
        if (!(e & 1)) lost("a program uses a page that is not there");
        if (shift == 12 || (e >> 7 & 1)) return (uint8_t *)((e & UINT64_C(0x000ffffffffff000) & ~(size - 1)) | (linear & (size - 1)));
        table = (const uint64_t *)(e & UINT64_C(0x000ffffffffff000));
    }
}
static uint64_t load(uint64_t top, uint64_t at, unsigned bytes)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < bytes; ++i) v |= (uint64_t)*mem(top, at + i) << 8 * i;
    return v;
}
static void save(uint64_t top, uint64_t at, uint64_t v, unsigned bytes) { for (unsigned i = 0; i < bytes; ++i) *mem(top, at + i) = (uint8_t)(v >> 8 * i); }
/** An interrupt, if one waits and may come. @return 1: it came. */
static int interrupt(Cpu *me)
{
    timer(me);
    if (!me->lets || !me->waits) return 0;
    me->waits = 0;
    DlTrap *t = (DlTrap *)((uint8_t *)me->head + DlOtherAt + 0x1000 - sizeof(DlTrap)); /* it finds its processor by it */
    t->vector = DlVector;
    dl_trap(t);
    return 1;
}
static void run(Cpu *me, uint64_t rip)
{
    const uint64_t top = me->cr3;
    uint64_t reg[8] = {0}; /* RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI */
    int zero = 0, shadow = 0;
    for (unsigned n = 0; n < 200000000; ++n) {
        ++mc.tsc;
        /* The gates of ip_fixture_delivery.asm save nothing, and a C function may leave anything in these. */
        if (!shadow && interrupt(me)) reg[0] = reg[1] = reg[2] = 0x5a5a5a5a;
        shadow = 0;
        if (!(++me->turns % Between)) others();
        const uint8_t *p = mem(top, rip);
        uint8_t *const block = (uint8_t *)me->head;
        const int wide = p[0] == 0x48;
        const uint8_t op = p[wide], form = p[wide + 1];
        const unsigned r = form >> 3 & 7, m = form & 7;
        const int is_near = (form & 0xc7) == 5, direct = form >> 6 == 3; /* [RIP + disp32]; a register */
        int32_t disp;
#define IS(text) (!memcmp(p, text, sizeof text - 1))
#define NEAR(at, size) (memcpy(&disp, p + (at), 4), rip += (size), rip + disp)
#define PLACE(at) (memcpy(&disp, p + (at), 4), block + disp)
        if (IS("\xcd")) { if (p[1] != DlEnd) lost("another interrupt"); return; }
        else if (!wide && (op & 0xf8) == 0xb8) { reg[op & 7] = (uint32_t)load(top, rip + 1, 4); rip += 5; }
        else if (!wide && op == 0x87 && is_near) { const uint64_t at = NEAR(2, 6), was = load(top, at, 4); save(top, at, reg[r], 4); reg[r] = was; }
        else if (!wide && op == 0x85 && direct && r == m) { zero = !(uint32_t)reg[r]; rip += 2; }
        else if (!wide && op == 0x8b && is_near) reg[r] = load(top, NEAR(2, 6), 4);
        else if (!wide && op == 0xff && direct && !r) { reg[m] = (uint32_t)(reg[m] + 1); rip += 2; }
        else if (!wide && op == 0x89 && is_near) save(top, NEAR(2, 6), reg[r], 4);
        else if (!wide && op == 0x89 && direct) { reg[m] = (uint32_t)reg[r]; rip += 2; }
        else if (wide && op == 0xc1 && direct && r == 4) { reg[m] <<= p[3]; rip += 4; }
        else if (wide && op == 0x09 && direct) { reg[m] |= reg[r]; rip += 3; }
        else if (wide && op == 0x89 && is_near) save(top, NEAR(3, 7), reg[r], 8);
        else if (IS("\x48\x81\x35")) {
            const uint32_t with = (uint32_t)load(top, rip + 7, 4);
            const uint64_t at = NEAR(3, 11);
            save(top, at, load(top, at, 8) ^ (uint64_t)(int64_t)(int32_t)with, 8);
        } else if (IS("\xc7\x05")) { const uint64_t v = load(top, rip + 6, 4); save(top, NEAR(2, 10), v, 4); }
        else if (IS("\x48\xff\x83")) { ++*(uint64_t *)PLACE(3); rip += 7; }
        else if (IS("\x83\xbb")) { zero = *(uint32_t *)PLACE(2) == p[6]; rip += 7; }
        else if (IS("\x74")) rip += 2 + (zero ? (int8_t)p[1] : 0);
        else if (IS("\x75")) rip += 2 + (zero ? 0 : (int8_t)p[1]);
        else if (IS("\xeb")) rip += 2 + (int8_t)p[1];
        else if (IS("\xfa")) { me->lets = 0; ++rip; }
        else if (IS("\xfb")) { me->lets = shadow = 1; ++rip; }
        else if (IS("\xf4")) {
            for (++rip; timer(me), !me->waits; ++mc.tsc) others();
        } else lost("an instruction that is not known");
    }
    lost("a program without an end");
}
void dl_go(DlHead *cpu, const uint64_t frame[5])
{
    Cpu *me = &mc.cpu[mc.now];
    me->head = cpu;
    me->lets = frame[2] >> 9 & 1;
    run(me, frame[0]);
    me->lets = 0;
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
    if (low == sg_icr(SgInit, 0, 0)) {
        if (to->fiber) DeleteFiber(to->fiber);
        memset(to, 0, sizeof *to);
        mc.left[id] = mc.inits[id]++ < mc.spare ? 0 : mc.lose;
        return;
    }
    if (low != sg_icr(SgStartup, 0, ip_start_vector(Start))) lost("another message");
    if (to->fiber) return;
    if (mc.left[id]) { --mc.left[id]; return; }
    to->cr3 = (uint64_t)flat;
    to->fiber = CreateFiber(0, started, (void *)dl_block((uint64_t)memory, id + 1));
    if (!to->fiber) lost("no fiber");
}

/* ---- the calls: ip_call.h ---- */
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    Cpu *me = &mc.cpu[mc.now];
    const uint64_t text[5] = {a, b, c, d, 0};
    uint64_t value = 0;
    const char *why = 0;
    mc.tsc += CallTicks;
    ++me->exits;
    switch (op) {
    case IpCallText:
        if (mc.used + 33 > sizeof mc.log) lost("too many lines");
        strcpy_s(mc.log + mc.used, sizeof mc.log - mc.used, (const char *)text);
        mc.used += strlen(mc.log + mc.used);
        break;
    case IpCallStop: lost((const char *)text);
    case IpCallAsk:
        value = a == IpAskClock ? mc.tsc : a == IpAskExits ? me->exits : a == IpAskBlock ? (uint64_t)hidden :
                a == IpAskBlockBytes ? 0x2000 : a == IpAskLow ? (uint64_t)hidden[2] : 0; /* the clock has 10 MHz too */
        break;
    case IpCallCopy:
        why = a ? ip_copy_process(&one, a, b, c) : ip_copy_frames(&one, b, c);
        value = !why;
        if (why != ip_copy_soon) break;
        why = 0;
        mc.tsc += 10 * CallTicks; /* so that a pause is not thousands of orders */
        break;
    case IpCallPart: if (!ip_copy_word(ip_copy_store(ip_hv), (IpCopyTell)a, b, c, &value)) value = ~UINT64_C(0); break;
    default: lost("a call that nobody knows");
    }
    if (why) lost(why);
    others();
    return value;
}

/** Each verdict refuses what it is there for: the runs show good copies only, but for the open gate. */
static void verdicts(void)
{
    static const uint32_t seven[2] = {7, 7}, eight[2] = {8, 8}, torn[2] = {7, 8};
    if (co_equal(seven, seven, 7) || co_equal(seven, seven, 8)) lost("co_equal() refuses a good copy");
    if (!co_equal(torn, seven, 8) || !co_equal(seven, torn, 8) || !co_equal(seven, eight, 8) || !co_equal(seven, seven, 9) || !co_equal(eight, eight, 7))
        lost("co_equal() takes a torn copy");
    if (co_own(0x5000, 0x5000) || !co_own(0x5000, 0x6000)) lost("co_own()");
    if (co_hold(IP_COPY_HOLD) || !co_hold(CoHoldTimes * IP_COPY_HOLD + 1)) lost("co_hold()");
    if (co_pause(IP_COPY_PAUSE, 5) || co_pause(3 * IP_COPY_PAUSE, 3 * IP_COPY_PAUSE)) lost("co_pause() refuses a pause");
    if (!co_pause(IP_COPY_PAUSE / 2, 5) || !co_pause(3 * IP_COPY_PAUSE, 3 * IP_COPY_PAUSE + 1)) lost("co_pause() takes none");
    if (co_busy(4, 8) || co_busy(5, 9) || !co_busy(3, 8) || !co_busy(4, 9)) lost("co_busy()");
    const uint64_t first = CoAtFarFirst, last = CoAtFarNext, all = last - first + 1;
    if (co_half(all, first, last) || co_half(all - 1, first, last - 1) || co_half(all - 2, first + 1, last - 1))
        lost("co_half() refuses a good copy");
    if (!co_half(all - 1, first + 1, last) || !co_half(all - 1, first, last) || !co_half(0, ~UINT64_C(0), ~UINT64_C(0)) ||
        !co_half(all - 2, first, last - 2) || !co_half(all - 2, first + 2, last)) lost("co_half() takes half of a copy");
    const uint64_t entry = 0x5007;
    const CoWant want = {CoAtFirst, 2, IpCopyKept, 7, 12}, away = {CoAtHidden, 1, IpCopyRefused, 7, 12};
    const IpCopyRecord good = {.linear = CO_AT + 0x1000 * CoAtFirst, .frame = 0x5000, .entry = entry, .pages = 1, .copy = 1, .what = IpCopyKept, .rights = 7, .shift = 12};
    IpCopyRecord r = good;
    if (co_record(&r, &want, 0, entry, 0)) lost("co_record() refuses a good record");
#define WRONG(field, value) r = good; r.field = value; if (!co_record(&r, &want, 0, entry, 0)) lost("co_record() takes another " #field)
    WRONG(linear, good.linear + 0x1000);
    WRONG(frame, 0x6000);
    WRONG(entry, 0x5005);
    WRONG(pages, 2);
    WRONG(copy, 0);
    WRONG(what, IpCopyZero);
    WRONG(rights, 5);
    WRONG(shift, 21);
    r = good;
    const char *why = co_record(&r, &away, 0, entry, 0);
    if (!why || strcmp(why, "HIDDEN PAGE COPIED")) lost("co_record() takes a hidden page");
}

int main(void)
{
    static const char *const parts[] = {"SILENT:EXITS=0000000000000000", "EQUAL:", "SLEEP:", "START:", "LIST:", "FRAMES:", "PARTS:", "ENDED:", "HOLD:"};
    static const struct { uint32_t cpus; const char *open, *stop; uint32_t lose, spare; } machines[] = {
        {1}, {2}, {4}, {Most}, {2, "EQUAL", "COPY TORN"}, {4, "EQUAL", "COPY TORN"}, {4, "SLEEP", "COPY TORN"}, {4, "START", "COPY TORN"},
        {2, "ENDED", "COPY HALF"}, {4, "ENDED", "COPY HALF"},
        {2, 0, 0, 1}, {2, 0, 0, 2}, {4, 0, 0, 5},
        {2, "START", "COPY NOT STARTED", ~0u}, {2, "START", "COPY NOT STARTED", ~0u, 1}}; /* in dl_start(); in check_start() */
    static const uint32_t ids[Most] = {0, 1, 2, 3, 4, 5, 6, 7};
    void *const first = ConvertThreadToFiber(0);
    verdicts();
    for (unsigned i = 0; i < 512; ++i) {
        flat[i] = (uint64_t)below_root | 7;
        below_root[i] = 0x87;
    }
    flat[CoEntry] = 0;
    vmcb(0x4d0, 0xd00);
    vmcb(0x548, 0x20);
    vmcb(0x558, 0x80010001);
    vmcb(0x668, 0x0007040600070406);
    for (unsigned n = 0; n < sizeof machines / sizeof machines[0]; ++n) {
        const IpFixtureSmp with = {.start_page = Start, .memory = (uint64_t)memory, .memory_bytes = sizeof memory,
                                   .ids = ids, .cpus = machines[n].cpus};
        memset(&mc, 0, sizeof mc);
        memset(store, 0, sizeof store);
        if (failed_at) *failed_at = 0;
        copies = soon = longest_closing = longest_work = 0; /* the loader does that */
        mc.cpus = machines[n].cpus;
        mc.open = machines[n].open;
        mc.stop = machines[n].stop;
        mc.lose = machines[n].lose;
        mc.spare = machines[n].spare;
        mc.cpu[0].fiber = first;
        mc.cpu[0].cr3 = (uint64_t)flat;
        board = (IpHv){.cpus = mc.cpus, .clock = {Hz}, .map = {UINT64_C(1) << 48}, .track = store};
        if (setjmp(ended)) {
            if (mc.lose && mc.inits[mc.cpus - 1] != mc.spare + 1) lost("an end at another start"); /* both have the same name */
            for (uint32_t i = 1; i < mc.cpus; ++i) if (mc.cpu[i].fiber) DeleteFiber(mc.cpu[i].fiber);
            continue;
        }
        ip_fixture_copy(&with, send);
        if (mc.open) lost("an open gate has passed");
        const char *line = mc.log;
        for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; ++i) {
            if (mc.cpus == 1 && (i == 2 || i == 3)) continue;
            /* The first two of a start say nothing. Each processor is started once, and the last one again in START. */
            for (uint32_t k = i == 0 ? mc.cpus - 1 : i == 3; mc.lose > 1 && k; --k) {
                char want[80];
                const uint32_t id = i ? mc.cpus - 1 : mc.cpus - k;
                sprintf_s(want, sizeof want, "IP:FIXTURE:STARTUP:AGAIN:ID=%016X:TIMES=%016X\r\n", id, mc.lose - 1);
                if (strncmp(line, want, strlen(want))) lost("a lost STARTUP without its line");
                line += strlen(want);
            }
            if (!i && mc.lose > 1) {
                char want[80];
                sprintf_s(want, sizeof want, "IP:FIXTURE:STARTUP:AGAIN:STARTS:ALL=%016X\r\n", (mc.cpus - 1) * (mc.lose - 1));
                if (strncmp(line, want, strlen(want))) lost("lost STARTUPs without their sum");
                line += strlen(want);
            }
            if (strncmp(line, "IP:COPY:", 8) || strncmp(line + 8, parts[i], strlen(parts[i]))) lost(parts[i]);
            line = strchr(line, '\n') + 1;
        }
        if (*line) lost("more lines than parts");
        for (uint32_t i = 1; i < mc.cpus; ++i) DeleteFiber(mc.cpu[i].fiber);
    }
    puts("ip_fixture_copy_run: each part passes on 1, 2, 4 and 8 processors, an open gate ends four of them, and lost STARTUPs are sent again");
    return 0;
}
