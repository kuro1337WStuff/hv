/** @file The guest of ip_fixture_delivery.h: chains of INT n, INT3, INT1, INTO and others on all
 * processors, while the hypervisor interrupts their delivery.
 *
 * It asks for that itself (IpCallArm), so unlike ip_fixture_smp.c it runs beneath the in-place
 * hypervisor only. Processor 0 prints; another one does so only when it fails. */
#include <Uefi.h>
#include <stddef.h>
#include <intrin.h>
#include "hv_config.h"
#include "ip_call.h"
#include "ip_fixture_delivery.h"
#include "ip_start_page.h"
#pragma intrinsic(_disable)

/** One processor, at the start of its block. The first two are read by ip_fixture_delivery.asm. */
typedef struct {
    uint64_t back;           /**< RSP of dl_go() while a chain runs */
    uint64_t top;            /**< of the stack */
    uint32_t index;
    volatile uint32_t here;
    uint32_t kind, place, round;
    volatile uint32_t count; /**< runs of the handler in this chain */
    volatile uint32_t wrong; /**< frames of them that were not as they should be */
    uint64_t rip;            /**< of the first wrong one */
    uint64_t dr6;            /**< at the last vector 1 */
    uint64_t frame[5];       /**< with which the chain was entered */
    uint32_t chains, armed[2]; /**< run so far; those with a page taken away, by DlKind.inject */
    uint64_t got[IpBackCount], exits; /**< what the hypervisor has counted for them */
    uint8_t gdtr[16], idtr[16];
    uint64_t gdt[DlGdtBytes / 8];
    uint8_t tss[IpTssBytes];
} DlCpu;
_Static_assert(sizeof(DlCpu) <= DlIdtAt, "the IDT has a page of its own");
#define DL_AT(field, at) _Static_assert(offsetof(DlCpu, field) == (at), "DlCpu." #field " moved: ip_fixture_delivery.asm")
DL_AT(back, 0);
DL_AT(top, 8);

/** The stack of a gate, from RSP up. */
typedef struct {
    uint64_t vector;
    uint64_t rip, cs, rflags, rsp, ss;
} DlTrap;

extern void dl_gates(void), dl_end(void), dl_enter(void);
extern void dl_go(DlCpu *cpu, const uint64_t frame[5]);
extern void fx_gates(void); /* ip_fixture_gates.asm: FIXTURE TRAP, for every other vector */
extern void sg_load(const uint8_t *gdtr, const uint8_t *idtr, uint64_t tss); /* ip_fixture_smp.asm */
static const uint8_t dl_vector[] = {1, 3, 4, 6, DlVector}; /* the order of dl_gates */

static uint64_t base;               /* of all blocks */
static uint32_t cpus;
static volatile uint32_t go;        /* all processors are there */
static volatile long done;          /* those that have run all chains */

static uint64_t ask(uint64_t what) { return ip_call(IpCallAsk, what, 0, 0, 0); }
static void field(const char *name, uint64_t value) { ip_say(name); ip_say_hex(value); }
__declspec(noreturn) static void stop(const char *name)
{
    ip_send(IpCallStop, name);
    for (;;) { _disable(); __halt(); }
}
/** One more kick for each of the others, and the page that this processor's next delivery meets. */
static void arm(uint64_t page, unsigned rights) { (void)ip_call(IpCallArm, page, rights, 0, 0); }
static uint64_t ms(uint64_t n) { return n * (IP_CLOCK_UNITS_PER_SECOND / 1000); }
static void wait_us(uint64_t us)
{
    for (const uint64_t begin = ask(IpAskClock); ask(IpAskClock) - begin < ms(us) / 1000;) _mm_pause();
}
static DlCpu *cpu_of(uint32_t index) { return (DlCpu *)dl_block(base, index + 1); }

/** The first processor to fail stops the machine; its line does not mix with that of another. */
__declspec(noreturn) static void fail(const DlCpu *me, const char *name, uint64_t vector, uint64_t rip)
{
    static volatile long failed;
    if (_InterlockedExchange(&failed, 1)) for (;;) { _disable(); __halt(); }
    field("IP:DELIVERY:FAIL:CPU=", me->index);
    ip_say(":KIND="); ip_say(dl_kind[me->kind].name);
    field(":PLACE=", me->place); field(":ROUND=", me->round); field(":COUNT=", me->count);
    field(":WRONG=", me->wrong); field(":VECTOR=", vector); field(":RIP=", rip);
    field(":START=", me->frame[0]); field(":DR6=", me->dr6);
    ip_say("\r\n");
    stop(name);
}

void dl_trap(DlTrap *t)
{
    DlCpu *me = (DlCpu *)((uint64_t)t & ~(uint64_t)(DlCpuBytes - 1));
    const DlKind *k = &dl_kind[me->kind];
    int step = 1;
    if (t->vector == 1) {
        me->dr6 = __readdr(6);
        step = !(k->flags & DlTf) || (me->dr6 >> 14 & 1); /* STEP has its cause there */
        __writedr(6, 0xffff0ff0u); /* as a debugger does, for the processor never clears it (p. 857) */
    }
    if (t->vector != k->vector) fail(me, "DELIVERY TRAP", t->vector, t->rip);
    const uint32_t n = ++me->count;
    if (n > 2 * DlChain) fail(me, "DELIVERY TWICE", t->vector, t->rip); /* it would never end */
    if (t->rip != dl_rip(k, me->frame[0], n) || !step ||
        !dl_frame_same(k, t->cs, t->rflags, t->rsp, t->ss, me->frame)) {
        if (!me->wrong++) me->rip = t->rip;
    }
    if (!k->behind) t->rip += k->len;
}

/** Load the tables of this processor and run every chain. The other processors do the same at
 * the same time. Whoever is ready goes on kicking until all are, with a pause between two: the
 * others need the map lock too. */
static void run(DlCpu *me)
{
    uint64_t before[IpBackCount];
    sg_load(me->gdtr, me->idtr, IpSelTss);
    __writedr(6, 0xffff0ff0u);
    for (unsigned i = 0; i < IpBackCount; ++i) before[i] = ask(IpAskBack + i);
    const uint64_t exits = ask(IpAskExits), block = (uint64_t)me;
    for (uint32_t kind = 0; kind < DlKinds; ++kind)
        for (uint32_t place = 0; place < DlPlaces; ++place) {
            if (!(dl_kind[kind].places >> place & 1)) continue;
            dl_enter_frame(me->frame, &dl_kind[kind], (DlPlace)place, dl_block(base, 0) + kind * DlChainAt, block + DlCpuBytes);
            me->kind = kind;
            me->place = place;
            __writedr(0, me->frame[0]);
            __writedr(7, dl_kind[kind].flags & DlRf ? 0x401 : 0x400); /* L0, an instruction (pp. 859-860) */
            for (uint32_t round = 0; round < DlRounds; ++round) {
                const DlTarget target = (DlTarget)(round % DlTargets);
                me->round = round;
                me->count = me->wrong = 0;
                arm(target == DlStack ? block + DlStackAt : target == DlGate ? block + DlIdtAt : 0, target == DlStack);
                dl_go(me, me->frame);
                const char *why = dl_verdict(me->count, me->wrong);
                if (why) fail(me, why, dl_kind[kind].vector, me->rip);
                ++me->chains;
                me->armed[dl_kind[kind].inject] += target != DlNothing;
            }
        }
    __writedr(7, 0x400);
    for (unsigned i = 0; i < IpBackCount; ++i) me->got[i] = ask(IpAskBack + i) - before[i];
    me->exits = ask(IpAskExits) - exits;
    _InterlockedIncrement(&done);
    for (const uint64_t begin = ask(IpAskClock); done != (long)cpus;) {
        arm(0, 0);
        wait_us(50);
        if (ask(IpAskClock) - begin > ms(60000)) stop("DELIVERY STUCK");
    }
}

static void print(const DlCpu *c)
{
    field("IP:DELIVERY:CPU=", c->index); field(":CHAINS=", c->chains);
    field(":ARMED=", (uint64_t)c->armed[0] + c->armed[1]);
    field(":PAGE:RERUN=", c->got[IpBackPageRerun]); field(":PAGE:INJECT=", c->got[IpBackPageInject]);
    field(":KICK:RERUN=", c->got[IpBackKickRerun]); field(":KICK:INJECT=", c->got[IpBackKickInject]);
    field(":EXITS=", c->exits);
    ip_say("\r\n");
}

void dl_main(DlCpu *me)
{
    me->here = 1;
    while (!go) _mm_pause();
    run(me);
    for (;;) { _disable(); __halt(); }
}

/** Let CPL 3 use [at, at + bytes), whatever the size of its pages. CPL 0 goes on using what lies
 * in them, so SMEP and SMAP go off first; the other processors start without them. */
static void user_pages(uint64_t at, uint64_t bytes)
{
    const uint64_t cr4 = __readcr4();
    if (cr4 >> 20 & 3) __writecr4(cr4 & ~(UINT64_C(3) << 20));
    for (const uint64_t end = at + bytes; at < end; at += 0x1000) {
        uint64_t *table = (uint64_t *)(__readcr3() & ~UINT64_C(0xfff));
        for (unsigned shift = 39;; shift -= 9) {
            uint64_t *slot = &table[at >> shift & 511];
            *slot |= 4;
            if (shift == 12 || (*slot >> 7 & 1)) break;
            table = (uint64_t *)(*slot & UINT64_C(0x000ffffffffff000));
        }
    }
    __writecr3(__readcr3());
}

static void prepare(uint32_t index)
{
    DlCpu *c = cpu_of(index);
    const uint64_t block = (uint64_t)c;
    uint64_t *idt = (uint64_t *)(block + DlIdtAt);
    __stosq((unsigned long long *)block, 0, DlCpuBytes / 8);
    c->index = index;
    c->top = block + DlCpuBytes;
    const uint64_t stacks[IpIstCount] = {block + DlStackAt + 0x1000, block + DlOtherAt + 0x1000, block + DlOtherAt + 0x1000};
    ip_tss_build(c->tss, stacks);
    dl_gdt_build(c->gdt, (uint64_t)c->tss);
    for (unsigned v = 0; v < 256; ++v) ip_idt_gate(idt, v, (uint64_t)fx_gates + 16 * v, IpSelCode, 2);
    for (unsigned i = 0; i < sizeof dl_vector; ++i) dl_idt_gate(idt, dl_vector[i], (uint64_t)dl_gates + 16 * i, 1);
    dl_idt_gate(idt, DlEnd, (uint64_t)dl_end, 2);
    c->gdtr[0] = DlGdtBytes - 1; ip_put64(c->gdtr + 2, (uint64_t)c->gdt);
    c->idtr[0] = 0xff; c->idtr[1] = 0x0f; ip_put64(c->idtr + 2, (uint64_t)idt);
}

void ip_fixture_delivery(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint8_t gdtr[16], idtr[16];
    int r[4];
    uint32_t n = 0;
    base = with->memory;
    cpus = with->cpus;
    if (dl_block(base, cpus + 1) > with->memory + with->memory_bytes) stop("DELIVERY MEMORY");
    __stosq((unsigned long long *)dl_block(base, 0), 0, DlCpuBytes / 8);
    dl_chains((uint8_t *)dl_block(base, 0));
    for (uint32_t i = 0; i < cpus; ++i) prepare(i);
    user_pages(dl_block(base, 0), (uint64_t)(cpus + 1) * DlCpuBytes);
    __cpuid(r, 1);
    const uint32_t own = (uint32_t)r[1] >> 24;
    for (uint32_t i = 0; i < cpus; ++i) {
        const uint32_t id = with->ids[i];
        if (id == own) continue;
        const DlCpu *c = cpu_of(++n);
        const char *why = ip_start_build((uint8_t *)with->start_page, with->start_page, __readcr3(), (uint64_t)dl_enter, (uint64_t)c);
        if (why) stop(why);
        /* INIT, 10 ms, STARTUP, 200 us, STARTUP, as ip_fixture.c does it. */
        send(id, sg_icr(SgInit, 0, 0));
        wait_us(10000);
        send(id, sg_icr(SgStartup, 0, ip_start_vector(with->start_page)));
        wait_us(200);
        send(id, sg_icr(SgStartup, 0, ip_start_vector(with->start_page)));
        for (const uint64_t begin = ask(IpAskClock); !c->here;)
            if (ask(IpAskClock) - begin > ms(1000)) stop("DELIVERY NOT STARTED");
    }
    _sgdt(gdtr);
    __sidt(idtr);
    go = 1;
    run(cpu_of(0));
    sg_load(gdtr, idtr, 0);
    for (uint32_t i = 0; i < cpus; ++i) print(cpu_of(i));
    /* Each page taken away has interrupted one delivery, and went the way of the table. */
    for (uint32_t i = 0; i < cpus; ++i) {
        const DlCpu *c = cpu_of(i);
        if (c->got[IpBackPageRerun] != c->armed[0] || c->got[IpBackPageInject] != c->armed[1]) stop("DELIVERY NOT HIT");
    }
}
