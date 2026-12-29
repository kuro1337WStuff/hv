/** @file The guest of ip_fixture_served.h. C code runs with IF = 0, as the gates of ip_fixture_delivery.asm save no
 * register; the interrupts are taken in the program and in the halt behind it. */
#include <Uefi.h>
#include "hv_config.h"
#include "ip_fixture_blocks.h"
#include "ip_fixture_serial.h" /* bp_program(), sf_idle() */
#include "ip_fixture_served.h"

/** One processor, at the start of its block. */
typedef struct {
    DlHead head;
    uint64_t words[IpDebugWords];   /**< the stack of the program, which uses none */
    volatile uint64_t passes, left; /**< counted by the program */
    volatile uint64_t wait;         /**< interrupts until sf_idle() ends */
    volatile uint64_t ticks;
    uint64_t seen;                  /**< its passes a second before the end; processor 0 writes it */
} SvCpu;
_Static_assert(sizeof(SvCpu) <= DlIdtAt, "the IDT has a page of its own");
_Static_assert(offsetof(SvCpu, head) == 0, "ip_fixture_delivery.asm finds the head at the start of the block");

enum { SvProgramAt = 0, SvIdleAt = 0x100 }; /* in block 0 */
static const DlKind sv_closed = {.flags = 0}, sv_open = {.flags = DlIf};
static uint64_t base; /* the blocks */

static SvCpu *cpu_of(uint32_t index) { return (SvCpu *)dl_block(base, index + 1); }

void dl_trap(DlTrap *t)
{
    SvCpu *me = (SvCpu *)((uint64_t)t & ~(uint64_t)(DlCpuBytes - 1));
    if (t->vector != DlVector) {
        field("IP:SERVED:TRAP:VECTOR=", t->vector); field(":RIP=", t->rip); field(":CPU=", me->head.index); ip_say("\r\n");
        stop("SERVED TRAP");
    }
    ++me->ticks;
    if (me->wait) --me->wait;
    apic_write(0x380, SvCount); /* one-shot (p. 1130) */
    apic_write(0xb0, 0);
}

static void timer_on(void)
{
    apic_write(0xf0, 0x100 | SgSpurious);
    apic_write(0x3e0, 0xb);
    apic_write(0x320, DlVector);
    apic_write(0x380, SvCount);
}
#if HV_IP_LINK
static const uint64_t *places;
void ip_fixture_served_places(const uint64_t *at)
{
    places = at;
    for (uint32_t i = 0; i < SvPlaces; ++i) *(volatile uint8_t *)at[i] = 0xc3; /* ret */
}
#endif
/** The program, and a halt until the next interrupt. */
static void turn(SvCpu *me)
{
    uint64_t frame[5];
    me->left = SvPasses;
    dl_enter_frame(frame, &sv_open, DlUser, dl_block(base, 0) + SvProgramAt, (uint64_t)me->words);
    dl_go(&me->head, frame);
    me->wait = 1;
    dl_enter_frame(frame, &sv_closed, DlKernel, dl_block(base, 0) + SvIdleAt, (uint64_t)me->words);
    dl_go(&me->head, frame);
}

void dl_main(DlHead *head)
{
    sg_load(head->gdtr, head->idtr, IpSelTss);
    head->here = 1;
    timer_on();
    for (;;) turn((SvCpu *)head);
}

void ip_fixture_served(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    SvCpu *me;
    base = with->memory;
    me = cpu_of(0);
    if (dl_block(base, with->cpus + 1) > with->memory + with->memory_bytes) stop("SERVED ROOM");
    __stosq((unsigned long long *)dl_block(base, 0), 0, DlCpuBytes / 8);
    bp_program((uint8_t *)dl_block(base, 0) + SvProgramAt, offsetof(SvCpu, passes), offsetof(SvCpu, left), 0);
    sf_idle((uint8_t *)dl_block(base, 0) + SvIdleAt, offsetof(SvCpu, wait));
    dl_prepare(&me->head, 0);
    dl_user_pages(dl_block(base, 0), (uint64_t)(with->cpus + 1) * DlCpuBytes);
    dl_start(with, send, "SERVED NOT STARTED");
    sg_load(me->head.gdtr, me->head.idtr, IpSelTss);
#if HV_IP_LINK
    field("IP:SERVED:PLACES=", SvPlaces); ip_say("\r\n");
    uint64_t round = 0;
#endif
    field("IP:SERVED:PROCESS=", __readcr3()); field(":PROGRAM=", dl_block(base, 0) + SvProgramAt); field(":BYTES=", BpProgramBytes);
    field(":CPUS=", with->cpus); field(":SECONDS=", SvSeconds); ip_say("\r\n");
    timer_on();

    const uint64_t begin = ask(IpAskClock);
    int last = 0;
    for (uint64_t now = begin; now - begin < ms(1000) * SvSeconds; now = ask(IpAskClock)) {
        if (!last && now - begin >= ms(1000) * (SvSeconds - 1)) {
            for (uint32_t i = 1; i < with->cpus; ++i) cpu_of(i)->seen = cpu_of(i)->passes;
            last = 1;
        }
#if HV_IP_LINK
        if (now >= round) {
            for (uint32_t i = 0; i < SvPlaces; ++i) ((void (*)(void))places[i])();
            round = now + ms(1000);
        }
#endif
        turn(me);
    }
    uint64_t least = ~UINT64_C(0);
    for (uint32_t i = 1; i < with->cpus; ++i) {
        const uint64_t passes = cpu_of(i)->passes;
        if (last && passes == cpu_of(i)->seen) stop("SERVED STUCK");
        if (passes < least) least = passes;
    }
    if (with->cpus == 1) least = me->passes;
    apic_write(0x320, 0x10000 | DlVector);
    field("IP:SERVED:PASSES=", me->passes); field(":LEAST=", least); field(":TICKS=", me->ticks); ip_say("\r\n");
}
