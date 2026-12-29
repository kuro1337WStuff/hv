/** @file Host test of what the hypervisor notes with firmware/ip_outside.h: IpExit(), IpHostStart() and ip_enter() run
 * here as they are, for one processor and for two. The clock is made here, so it is known how long each stretch
 * has been, and the two that the PC would be told are compared with that:
 *   an exit counts from itself, and not from an earlier one or from the last window;
 *   a wait at the gate is long in `out`, and in `held` only as long as its longest part without a window;
 *   the start of a processor is in neither.
 * As the entry and the block are the real ones, the second root of the call view is looked at here too: which root
 * ip_enter() loads, that it stops with one that is none of now, and that the store of the calls lies apart. With
 * /DHV_IP_TRAP=1 /DHV_CALLS=1 only that, as in an image without orders, which has no copies in front of the store.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_outside_run_test.c */
#include <intrin.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t UINT8, BOOLEAN;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
#define TRUE 1
#define FALSE 0
#define HV_INPLACE 1
#define HV_FAULT_IP 0
#if HV_IP_TRAP
#define HV_WIRE 1
#else
#define HV_WIRE 0
#define HV_IP_ORDERS 2
#endif
#define HV_BUILD_DEBUG 0
#define HV_CFG_OPT 1
#pragma warning(disable : 4100 4505 4701 4702) /* what the steps below leave unused of the hypervisor */

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s, %u processors\n", __LINE__, #x, ip_hv->cpus); return 1; } } while (0)

/* ---- the machine ---- */
enum {
    Guest = 100000, /* ticks of the guest before an exit */
    Work = 5000,    /* of a WBINVD, which has no window */
    Window = 700,
    Rounds = 20,    /* windows until the gate opens */
    Spare = 200     /* each reading of the clock is one tick more */
};
static uint64_t made_clock = 1000000, readings;
static uint32_t this_cpu; /* the processor that this is */
static unsigned rounds;
static jmp_buf stopped;
static uint64_t gdt_of(uint32_t cpu);
static uint64_t made_dr(void);
static void made_gdtr(void *to) { const uint64_t at = gdt_of(this_cpu); memcpy((uint8_t *)to + 2, &at, 8); }
static uint64_t made_tsc(void)
{
    if (++readings > 1000000) longjmp(stopped, 1); /* a wait that nobody ends */
    return ++made_clock;
}
static uint64_t made_msr(uint32_t msr) { return msr == 0xc0010114u ? 2 : msr == 0xc0000080u ? 0x1d01 : 0; }
#define __rdtsc() made_tsc()
#define _sgdt(to) made_gdtr(to)
#define __readmsr(msr) made_msr(msr)
#define __writemsr(msr, value) ((void)(value))
#define __writecr0(value) ((void)(value))
#define __wbinvd() ((void)(made_clock += Work))
#define __halt() longjmp(stopped, 1)
#define __ud2() longjmp(stopped, 1)
#define _disable() ((void)0)
#define __readdr(n) made_dr()
#define __writedr(n, value) ((void)(value))
#define __svm_stgi() ((void)0)
#define __lidt(from) ((void)(from))
#define IP_LOG_IN(port) ((uint8_t)0x60)
#define IP_LOG_OUT(port, value) ((void)(value))
#include "../../firmware/hv_config.h"
#include "../../firmware/ip_host.h"

static uint64_t gdt_of(uint32_t cpu) { return (uint64_t)ip_cpu_at(ip_hv, cpu)->gdt; }
static uint64_t stray; /* not 0: the root that is in the VMCB behind a reading of a debug register */
static uint64_t made_dr(void)
{
    if (stray) ip_vmcb_put64(ip_cpu_at(ip_hv, this_cpu)->vmcb, 0x0b0, stray);
    return 0;
}
void ip_window(void)
{
    made_clock += Window;
    if (rounds && !--rounds) ip_hv->board.closed = 0;
}
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d) { return 0; }
void ip_end_gate(void) {}
void ip_end_sx_gate(void) {}
uint32_t ip_mmcfg_read(uint64_t at) { return 0; }
void ip_mmcfg_write8(uint64_t at, uint32_t value) {}
void ip_mmcfg_write16(uint64_t at, uint32_t value) {}
void ip_mmcfg_write32(uint64_t at, uint32_t value) {}
int ip_msr_read(uint32_t msr, uint64_t *value) { *value = 0; return 0; }
int ip_msr_write(uint32_t msr, uint64_t value) { return 0; }

static void *pages(size_t bytes)
{
    void *at = _aligned_malloc(bytes, 0x1000);
    if (!at) { puts("failed: no memory"); exit(1); }
    return memset(at, 0, bytes);
}
static void machine(uint32_t cpus)
{
    IpHv *hv = pages(IP_HV_BYTES);
    ip_hv = hv;
    hv->first = (uint64_t)pages(cpus * IP_CPU_BYTES);
    hv->smp = pages(IP_SMP_BYTES(cpus));
    hv->track = pages(IP_TRACK_BYTES);
    hv->apic = (uint64_t)pages(0x1000);
    hv->clock.hz = 10000000;
    hv->cpus = cpus;
    hv->page_shut = 1;
    for (uint32_t i = 0; i < cpus; ++i) {
        IpCpu *c = ip_cpu_at(hv, i);
        c->index = i;
        c->starts = IpStartsTold + 1; /* no line of the log: it would have windows of its own */
        c->start.efer = made_msr(0xc0000080u);
        c->start.begun = 1;
        hv->smp[i].id = 2 * i;
        hv->smp[i].state = IpSmpGuest;
        ip_state_controls(c->vmcb, (uint64_t)hv->iopm, (uint64_t)hv->msrpm, 0x1000, 1, cpus > 1);
        ip_vmcb_put64(c->vmcb, 0x4d0, 0x1000); /* EFER.SVME */
    }
}

/** The guest of this processor has run, and exits. @return as IpExit(). */
static int leaves(uint32_t cpu, uint64_t code)
{
    IpCpu *c = ip_cpu_at(ip_hv, this_cpu = cpu);
    made_clock += Guest;
    ip_vmcb_put64(c->vmcb, 0x070, code);
    ip_vmcb_put64(c->vmcb, 0x578, 0x1000);
    ip_vmcb_put64(c->vmcb, 0x0c8, 0x1002); /* nRIP */
    return IpExit(&c->start);
}
#if HV_ORDERS
/** Take a stretch, as an answer does. Was it so long, and of this exit? */
static int is(volatile int64_t *longest, uint64_t ticks, uint64_t code)
{
    const uint64_t stretch = ip_outside_take(longest), told = ip_outside_ticks(stretch);
    return told >= ticks && told < ticks + Spare && ip_outside_code(stretch) == code;
}

static int check(uint32_t cpus)
{
    machine(cpus);
    /* INVD (76h, p. 1262 of AMD APM vol. 2, 24593 Rev. 3.46): one piece without a window. Twice, for each counts alone. */
    for (unsigned n = 0; n < 2; ++n) for (uint32_t i = 0; i < cpus; ++i) {
        IpOutside *o = &ip_cpu_at(ip_hv, i)->outside;
        CHECK(!leaves(i, 0x76));
        CHECK(is(&o->out, Work, 0x76));
        CHECK(is(&o->held, Work, 0x76));
    }
    if (cpus == 1) return 0;

    /* An exit that is dealt with at once (IRET, 74h), and then the gate is closed for some rounds. */
    IpCpu *c = ip_cpu_at(ip_hv, 1);
    ip_hv->board.closed = 1;
    rounds = Rounds;
    CHECK(!leaves(1, 0x74) && !rounds);
    CHECK(is(&c->outside.out, Rounds * Window, 0x74));
    CHECK(is(&c->outside.held, 1, 0x74));

    /* A start, long behind the last exit. The exit behind it counts again. */
    made_clock += Guest;
    ip_hv->smp[1].state = IpSmpStarting;
    CHECK(!IpHostStart(&c->start) && ip_hv->smp[1].state == IpSmpGuest);
    CHECK(!c->outside.out && !c->outside.held);
    CHECK(!leaves(1, 0x76) && is(&c->outside.out, Work, 0x76) && is(&c->outside.held, Work, 0x76));
    return 0;
}
#endif

#if HV_CALLS
/** Which root does ip_enter() load for a processor on the side of the libraries, and does it flush for another one? The
 * entry itself is the real one, so a root that its own check does not know would stop here. */
static int check_roots(void)
{
    enum { O = 0x1000, W = 0x2000, Second = 0x3000 };
    static const struct { uint32_t was, number; uint64_t second; uint8_t in; uint64_t want; } step[] = {
        {1, 1, Second, 1, Second}, /* it stays on its side */
        {1, 1, 0, 1, W},           /* the second root has ended */
        {1, 2, Second, 1, W},      /* this one is of another tracking */
        {1, 1, Second, 0, O}       /* the process has gone */
    };
    for (unsigned i = 0; i < sizeof step / sizeof step[0]; ++i) {
        machine(1);
        IpCpu *c = ip_cpu_at(ip_hv, 0);
        ip_hv->map.root = O;
        ip_hv->view.table[0] = W;
        ip_hv->track->number = step[i].number;
        ip_hv->track->second = step[i].second;
        c->view.in = step[i].in;
        c->track.was = step[i].was;
        c->calls.library = 1;
        const uint64_t before = step[i].want == Second ? W : Second;
        ip_vmcb_put64(c->vmcb, 0x0b0, before);
        c->view.root = before; /* of the last entry: ip_view_gate() */
        ip_vmcb_put32(c->vmcb, 0x05c, 0);
        CHECK(!leaves(0, 0x76));
        CHECK(ip_vmcb64(c->vmcb, 0x0b0) == step[i].want && c->calls.library == (step[i].want == Second));
        CHECK(ip_vmcb32(c->vmcb, 0x05c)); /* another root under the same ASID */
    }
    return 0;
}

/** Does the next exit of processor 0 end in a stop with this line? */
static int stops(const char *line)
{
    jmp_buf before;
    memcpy(before, stopped, sizeof before);
    memset(&ip_log, 0, sizeof ip_log);
    if (!setjmp(stopped)) (void)leaves(0, 0x76);
    memcpy(stopped, before, sizeof before);
    readings = 0; /* the wait for the reset has used them up */
    return strstr(ip_log.ring, line) != 0;
}
/** The last check of ip_enter(). Nothing in the hypervisor changes the root between the load and that check, so this does:
 * with a new list of sites the entry reads the debug registers there. */
static int check_known(void)
{
    enum { O = 0x1000, W = 0x2000, Second = 0x3000 };
    for (unsigned ended = 0; ended < 2; ++ended) {
        machine(1);
        IpCpu *c = ip_cpu_at(ip_hv, 0);
        ip_hv->map.root = O;
        ip_hv->view.table[0] = W;
        ip_hv->track->number = c->track.was = 1;
        ip_hv->track->second = ended ? 0 : Second;
        ip_hv->sites.number = 1;
        c->view.in = 1;
        ip_vmcb_put64(c->vmcb, 0x0b0, W);
        stray = Second;
        if (ended) CHECK(stops("HV:IP:STOP=TRACK ROOT"));
        else CHECK(!leaves(0, 0x76) && ip_vmcb64(c->vmcb, 0x0b0) == Second);
        stray = 0;
    }
    return 0;
}

/** The store of the calls has a place of its own in the block: behind the record of the tracking and the copies, and in
 * front of the rings of the network port. */
static int check_stores(void)
{
    machine(1);
    const uint64_t track = (uint64_t)ip_hv->track, calls = (uint64_t)ip_calls_store(ip_hv);
    CHECK(!(calls & 0xfff) && calls >= track + sizeof(IpTrack));
#if HV_COPIES
    CHECK(calls >= (uint64_t)ip_copy_store(ip_hv) + sizeof(IpCopy));
#endif
    CHECK(calls + sizeof(IpCalls) <= track + IP_TRACK_BYTES - IP_NET_BYTES);
    return 0;
}
#endif

int main(void)
{
    if (setjmp(stopped)) {
        printf("failed: the hypervisor has stopped on processor %u: %.400s\n", this_cpu, ip_log.ring);
        return 1;
    }
#if HV_ORDERS
    if (check(1) || check(2)) return 1;
#endif
#if HV_CALLS
    if (check_roots() || check_known() || check_stores()) return 1;
#endif
    puts(HV_ORDERS ? "ip_outside_run: exits, a wait at the gate and a start are noted as long as they were"
                   : "ip_outside_run: the second root and the store of the calls, without orders");
    return 0;
}
