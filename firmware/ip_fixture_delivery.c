/** @file The guest of ip_fixture_delivery.h: chains of INT n, INT3, INT1, INTO and others on all
 * processors, while the hypervisor interrupts their delivery.
 *
 * It asks for that itself (IpCallArm), so unlike ip_fixture_smp.c it runs beneath the in-place
 * hypervisor only. Processor 0 prints; another one does so only when it fails. */
#include <Uefi.h>
#include "hv_config.h"
#include "ip_fixture_blocks.h"

/** One processor, at the start of its block. */
typedef struct {
    DlHead head;
    uint32_t kind, place, round;
    volatile uint32_t count; /**< runs of the handler in this chain */
    volatile uint32_t wrong; /**< frames of them that were not as they should be */
    uint64_t rip;            /**< of the first wrong one */
    uint64_t dr6;            /**< at the last vector 1 */
    uint64_t frame[5];       /**< with which the chain was entered */
    uint32_t chains, armed[2]; /**< run so far; those with a page taken away, by DlKind.inject */
    uint64_t got[IpBackCount], exits; /**< what the hypervisor has counted for them */
} DlCpu;
_Static_assert(sizeof(DlCpu) <= DlIdtAt, "the IDT has a page of its own");
_Static_assert(offsetof(DlCpu, head) == 0, "ip_fixture_delivery.asm finds the head at the start of the block");

static uint64_t base;               /* of all blocks */
static uint32_t cpus;
static volatile uint32_t go;        /* all processors are there */
static volatile long done;          /* those that have run all chains */
#if HV_IP_SCREEN
static volatile long others;        /* those that have run all but INT1, the last kind */
#endif

/** One more kick for each of the others, and the page that this processor's next delivery meets. */
static void arm(uint64_t page, unsigned rights) { (void)ip_call(IpCallArm, page, rights, 0, 0); }
static DlCpu *cpu_of(uint32_t index) { return (DlCpu *)dl_block(base, index + 1); }

/** The first processor to fail stops the machine; its line does not mix with that of another. */
__declspec(noreturn) static void fail(const DlCpu *me, const char *name, uint64_t vector, uint64_t rip)
{
    static volatile long failed;
    if (_InterlockedExchange(&failed, 1)) for (;;) { _disable(); __halt(); }
    field("IP:DELIVERY:FAIL:CPU=", me->head.index);
    ip_say(":KIND="); ip_say(dl_kind[me->kind].name);
    field(":PLACE=", me->place); field(":ROUND=", me->round); field(":COUNT=", me->count);
    field(":WRONG=", me->wrong); field(":VECTOR=", vector); field(":RIP=", rip);
    field(":START=", me->frame[0]); field(":DR6=", me->dr6);
    ip_say("\r\n");
#if HV_IP_SCREEN /* for the picture: what this end leaves open and what not */
    if (me->kind == DlKinds - 1 && others == (long)cpus) {
        ip_say("IP:DELIVERY:THE OTHER 9 KINDS ARRIVED ONCE ON EVERY PROCESSOR. ONLY INT1 FAILED.\r\n");
        if (me->count < DlChain && vector == 1)
            ip_say("IP:DELIVERY:A LOST INT1 IS KNOWN TO BE POSSIBLE: APM 24593 REV. 3.46, PAGES 712 AND 1004.\r\n");
    }
#endif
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

/** Count this processor and wait until all are counted. Whoever is ready goes on kicking until then,
 * with a pause between two: the others need the map lock too. */
static void meet(volatile long *ready)
{
    _InterlockedIncrement(ready);
    for (const uint64_t begin = ask(IpAskClock); *ready != (long)cpus;) {
        arm(0, 0);
        wait_us(50);
        if (ask(IpAskClock) - begin > ms(60000)) stop("DELIVERY STUCK");
    }
}

/** Load the tables of this processor and run every chain. The other processors do the same at
 * the same time. */
static void run(DlCpu *me)
{
    uint64_t before[IpBackCount];
    sg_load(me->head.gdtr, me->head.idtr, IpSelTss);
    __writedr(6, 0xffff0ff0u);
    for (unsigned i = 0; i < IpBackCount; ++i) before[i] = ask(IpAskBack + i);
    const uint64_t exits = ask(IpAskExits), block = (uint64_t)me;
    for (uint32_t kind = 0; kind < DlKinds; ++kind) {
#if HV_IP_SCREEN /* the screen would stand still for the whole run */
        if (!me->head.index) { field("IP:DELIVERY:STEP=", kind + 1); field(":OF=", DlKinds); ip_say("\r\n"); }
        if (kind == DlKinds - 1) { /* INT1, whose loss must not hide a failure of the others */
            if (ask(IpAskBack + IpBackPageRerun) - before[IpBackPageRerun] != me->armed[0] ||
                ask(IpAskBack + IpBackPageInject) - before[IpBackPageInject] != me->armed[1]) stop("DELIVERY NOT HIT");
            meet(&others);
        }
#endif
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
                dl_go(&me->head, me->frame);
                const char *why = dl_verdict(me->count, me->wrong);
                if (why) fail(me, why, dl_kind[kind].vector, me->rip);
                ++me->chains;
                me->armed[dl_kind[kind].inject] += target != DlNothing;
            }
        }
    }
    __writedr(7, 0x400);
    for (unsigned i = 0; i < IpBackCount; ++i) me->got[i] = ask(IpAskBack + i) - before[i];
    me->exits = ask(IpAskExits) - exits;
    meet(&done);
}

static void print(const DlCpu *c)
{
    field("IP:DELIVERY:CPU=", c->head.index); field(":CHAINS=", c->chains);
    field(":ARMED=", (uint64_t)c->armed[0] + c->armed[1]);
    field(":PAGE:RERUN=", c->got[IpBackPageRerun]); field(":PAGE:INJECT=", c->got[IpBackPageInject]);
    field(":KICK:RERUN=", c->got[IpBackKickRerun]); field(":KICK:INJECT=", c->got[IpBackKickInject]);
    field(":EXITS=", c->exits);
    ip_say("\r\n");
}

#if HV_IP_SCREEN
/** The lines of all processors in one, for a picture has no room for 32 of them. */
static void print_all(void)
{
    uint64_t chains = 0, armed = 0, got[IpBackCount] = {0};
    for (uint32_t i = 0; i < cpus; ++i) {
        const DlCpu *c = cpu_of(i);
        chains += c->chains;
        armed += (uint64_t)c->armed[0] + c->armed[1];
        for (unsigned k = 0; k < IpBackCount; ++k) got[k] += c->got[k];
    }
    field("IP:DELIVERY:ALL:CPUS=", cpus); field(":CHAINS=", chains); field(":ARMED=", armed);
    field(":PAGE:RERUN=", got[IpBackPageRerun]); field(":PAGE:INJECT=", got[IpBackPageInject]);
    field(":KICK:RERUN=", got[IpBackKickRerun]); field(":KICK:INJECT=", got[IpBackKickInject]);
    ip_say("\r\n");
}
#endif

void dl_main(DlHead *me)
{
    me->here = 1;
    while (!go) _mm_pause();
    run((DlCpu *)me);
    for (;;) { _disable(); __halt(); }
}

void ip_fixture_delivery(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint8_t gdtr[16], idtr[16];
    base = with->memory;
    cpus = with->cpus;
    if (dl_block(base, cpus + 1) > with->memory + with->memory_bytes) stop("DELIVERY MEMORY");
    __stosq((unsigned long long *)dl_block(base, 0), 0, DlCpuBytes / 8);
    dl_chains((uint8_t *)dl_block(base, 0));
    dl_prepare(&cpu_of(0)->head, 0);
    dl_user_pages(dl_block(base, 0), (uint64_t)(cpus + 1) * DlCpuBytes);
    dl_start(with, send, "DELIVERY NOT STARTED");
    _sgdt(gdtr);
    __sidt(idtr);
    go = 1;
    run(cpu_of(0));
    sg_load(gdtr, idtr, 0);
    for (uint32_t i = 0; i < cpus; ++i) print(cpu_of(i));
#if HV_IP_SCREEN
    print_all();
#endif
    /* Each page taken away has interrupted one delivery, and went the way of the table. */
    for (uint32_t i = 0; i < cpus; ++i) {
        const DlCpu *c = cpu_of(i);
        if (c->got[IpBackPageRerun] != c->armed[0] || c->got[IpBackPageInject] != c->armed[1]) stop("DELIVERY NOT HIT");
    }
}
