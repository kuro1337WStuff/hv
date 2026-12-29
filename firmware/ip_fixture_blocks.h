/** @file What the guests of ip_fixture_delivery.c, ip_fixture_breakpoint.c, ip_fixture_serial.c,
 * ip_fixture_served.c, ip_fixture_view.c, ip_fixture_track.c, ip_fixture_trap.c, ip_fixture_call.c and
 * ip_fixture_copy.c have in common: a block of memory for each processor with its own descriptor tables, the start of
 * the others, and the way into code at CPL 0 or 3 and back (ip_fixture_delivery.asm). Included by those nine only.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_FIXTURE_BLOCKS_H
#define HV_IP_FIXTURE_BLOCKS_H
#include <stddef.h>
#include <intrin.h>
#include "ip_call.h"
#include "ip_fixture_delivery.h"
#if HV_WIRE
#include "ip_orders.h"
#endif
#include "ip_start_page.h"
#pragma intrinsic(_disable)

/** The start of the block of a processor. */
typedef struct {
    uint64_t back;           /**< RSP of dl_go() while other code runs */
    uint64_t top;            /**< of the stack */
    uint32_t index;
    volatile uint32_t here;  /**< set by dl_main() */
    uint8_t gdtr[16], idtr[16];
    uint64_t gdt[DlGdtBytes / 8];
    uint8_t tss[IpTssBytes];
} DlHead;
#define DL_AT(field, at) _Static_assert(offsetof(DlHead, field) == (at), "DlHead." #field " moved: ip_fixture_delivery.asm")
DL_AT(back, 0);
DL_AT(top, 8);

/** The stack of a gate, from RSP up. */
typedef struct {
    uint64_t vector;
    uint64_t rip, cs, rflags, rsp, ss;
} DlTrap;

/* ip_fixture_delivery.asm */
extern void dl_gates(void), dl_end(void), dl_enter(void);
extern void dl_go(DlHead *cpu, const uint64_t frame[5]);
extern void fx_gates(void); /* ip_fixture_gates.asm: FIXTURE TRAP, for every other vector */
extern void sg_load(const uint8_t *gdtr, const uint8_t *idtr, uint64_t tss); /* ip_fixture_smp.asm */
/** The fixture's own. dl_main() has no way back. */
void dl_trap(DlTrap *t);
void dl_main(DlHead *me);

static inline uint64_t ask(uint64_t what) { return ip_call(IpCallAsk, what, 0, 0, 0); }
static inline void field(const char *name, uint64_t value) { ip_say(name); ip_say_hex(value); }
__declspec(noreturn) static inline void stop(const char *name)
{
    ip_send(IpCallStop, name);
    for (;;) { _disable(); __halt(); }
}
#if HV_WIRE
/** Send an order of ip_orders.h that has to be carried out. A refusal stops with its reason.
 * @param rejected the stop if it was not even taken as an order. */
static inline void dl_order(IpOrderClient *client, const char *rejected, IpOrderCall *call, IpOrderKind kind, unsigned site,
                            unsigned cpl, unsigned index, uint64_t rdx, uint64_t r8)
{
    char why[17];
    const IpOrderResult got = ip_order_send(client, call, kind, site, cpl, index, rdx, r8);
    if (got == IpOrderDone) return;
    if (got != IpOrderRefused) stop(rejected);
    ip_order_text(call, why);
    stop(why);
}
#endif
/** A register of the processor's APIC; in x2APIC mode it is an MSR (pp. 1150-1151). */
static inline void apic_write(unsigned offset, uint32_t value)
{
    const uint64_t apic = __readmsr(0x1b);
    if (apic >> 10 & 1) __writemsr(0x800 + (offset >> 4), value);
    else *(volatile uint32_t *)((apic & UINT64_C(0x000ffffffffff000)) + offset) = value;
}
static inline uint32_t apic_read(unsigned offset)
{
    const uint64_t apic = __readmsr(0x1b);
    if (apic >> 10 & 1) return (uint32_t)__readmsr(0x800 + (offset >> 4));
    return *(volatile uint32_t *)((apic & UINT64_C(0x000ffffffffff000)) + offset);
}
static inline uint64_t ms(uint64_t n) { return n * (IP_CLOCK_UNITS_PER_SECOND / 1000); }
static inline void wait_us(uint64_t us)
{
    for (const uint64_t begin = ask(IpAskClock); ask(IpAskClock) - begin < ms(us) / 1000;) _mm_pause();
}

/** Let CPL 3 use [at, at + bytes), whatever the size of its pages. CPL 0 goes on using what lies
 * in them, so SMEP and SMAP go off first; the other processors start without them. */
static inline void dl_user_pages(uint64_t at, uint64_t bytes)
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

/** Zero the block of a processor and fill in its head and its tables. The vectors of dl_gates and
 * DlEnd can be called from CPL 3. */
static inline void dl_prepare(DlHead *h, uint32_t index)
{
    static const uint8_t vector[] = {1, 3, 4, 6, DlVector}; /* the order of dl_gates */
    const uint64_t block = (uint64_t)h;
    uint64_t *idt = (uint64_t *)(block + DlIdtAt);
    __stosq((unsigned long long *)block, 0, DlCpuBytes / 8);
    h->index = index;
    h->top = block + DlCpuBytes;
    const uint64_t stacks[IpIstCount] = {block + DlStackAt + 0x1000, block + DlOtherAt + 0x1000, block + DlOtherAt + 0x1000};
    ip_tss_build(h->tss, stacks);
    dl_gdt_build(h->gdt, (uint64_t)h->tss);
    for (unsigned v = 0; v < 256; ++v) ip_idt_gate(idt, v, (uint64_t)fx_gates + 16 * v, IpSelCode, 2);
    for (unsigned i = 0; i < sizeof vector; ++i) dl_idt_gate(idt, vector[i], (uint64_t)dl_gates + 16 * i, 1);
    dl_idt_gate(idt, DlEnd, (uint64_t)dl_end, 2);
    h->gdtr[0] = DlGdtBytes - 1; ip_put64(h->gdtr + 2, (uint64_t)h->gdt);
    h->idtr[0] = 0xff; h->idtr[1] = 0x0f; ip_put64(h->idtr + 2, (uint64_t)idt);
}

enum {
    DlAgainMs = 10,   /**< between two STARTUPs behind the first two */
    DlStartMs = 20000 /**< for one start. Not measured; a good one does not wait for it */
};
/** Both STARTUPs of a start can be lost: the hypervisor says of its lines HV:IP:LEAVE when (ip_host.h). So
 * the sender goes on, and a processor that runs already does not notice.
 * @param sent the clock behind the last STARTUP.
 * @return 1 if it was time for another one. */
static inline uint32_t dl_again(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low), uint32_t id, uint64_t *sent)
{
    if (ask(IpAskClock) - *sent < ms(DlAgainMs)) return 0;
    send(id, sg_icr(SgStartup, 0, ip_start_vector(with->start_page)));
    *sent = ask(IpAskClock); /* the hypervisor may have held the sender */
    return 1;
}
/** The line about it. The start needed more than two, or it took longer than DlAgainMs: the line does not say which.
 * In dl_start(), CLOSED above 10.2 ms in the HV:IP:LEAVE before it fits two lost ones; a shorter one rules nothing out (DARK there). */
static inline void dl_again_line(uint32_t id, uint32_t times)
{
    if (!times) return;
    field("IP:FIXTURE:STARTUP:AGAIN:ID=", id); field(":TIMES=", times); ip_say("\r\n");
}

/** Start each of the others in dl_main(), also out of it: its block is written between the INIT and
 * the STARTUP, when it no longer uses it. INIT, 10 ms, STARTUP, 200 us, STARTUP, as ip_fixture.c, and
 * then dl_again() until it has arrived. Behind all of them the sum, if there is one: the end page of
 * ip_screen.h has room for the last lines only.
 * @param lost the stop if one does not arrive within DlStartMs. */
static inline void dl_start(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low), const char *lost)
{
    int r[4];
    uint32_t all = 0;
    uint32_t n = 0;
    __cpuid(r, 1);
    const uint32_t own = (uint32_t)r[1] >> 24;
    for (uint32_t i = 0; i < with->cpus; ++i) {
        const uint32_t id = with->ids[i];
        if (id == own) continue;
        DlHead *h = (DlHead *)dl_block(with->memory, ++n + 1);
        const char *why = ip_start_build((uint8_t *)with->start_page, with->start_page, __readcr3(), (uint64_t)dl_enter, (uint64_t)h);
        if (why) stop(why);
        send(id, sg_icr(SgInit, 0, 0));
        wait_us(10000);
        dl_prepare(h, n);
        send(id, sg_icr(SgStartup, 0, ip_start_vector(with->start_page)));
        wait_us(200);
        send(id, sg_icr(SgStartup, 0, ip_start_vector(with->start_page)));
        const uint64_t begin = ask(IpAskClock);
        uint64_t sent = begin;
        uint32_t times = 0;
        while (!h->here && ask(IpAskClock) - begin <= ms(DlStartMs)) times += dl_again(with, send, id, &sent);
        dl_again_line(id, times);
        if (!h->here) stop(lost);
        all += times;
    }
    if (all) { field("IP:FIXTURE:STARTUP:AGAIN:STARTS:ALL=", all); ip_say("\r\n"); }
}
#endif
