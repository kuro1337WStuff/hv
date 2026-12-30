/** @file Host test of what the hypervisor notes with firmware/ip_outside.h: IpExit(), IpHostStart() and ip_enter() run
 * here as they are, for one processor and for two. The clock is made here, so it is known how long each stretch
 * has been, and the two that the PC would be told are compared with that:
 *   an exit counts from itself, and not from an earlier one or from the last window;
 *   a wait at the gate is long in `out`, and in `held` only as long as its longest part without a window;
 *   the start of a processor is in neither.
 * As the entry and the block are the real ones, the second root of the call view is looked at here too: which root
 * ip_enter() loads, that it stops with one that is none of now, and that the store of the calls lies apart. With
 * /DHV_IP_TRAP=1 /DHV_CALLS=1 only that, as in an image without orders, which has no copies in front of the store. With
 * /DHV_IP_VIEW=1 it is the image that has the second root and no tracking, where other code brings a change of the map there.
 * With /DHV_TRAP_PARTS=1 a processor makes the three exits of a page trap, and something in each part of them takes a time
 * of its own: it has to show in that part and in no other (ip_trap_parts.h).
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
#if HV_IP_TRAP || HV_IP_VIEW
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
static uint64_t debug_control; /* the guest's DebugCtl, 1D9h (p. 1219); 277h is the PAT with its reset value (p. 1230) */
static uint64_t control_reads; /* ticks that reading it takes */
static uint64_t save_area;     /* what VM_HSAVE_PA, C001_0117h, was last given */
static uint64_t made_msr(uint32_t msr)
{
    if (msr == 0x1d9) made_clock += control_reads;
    return msr == 0xc0010114u ? 2 : msr == 0xc0000080u ? 0x1d01 : msr == 0x1d9 ? debug_control
         : msr == 0x277 ? UINT64_C(0x0007040600070406) : 0;
}
static void made_write(uint32_t msr, uint64_t value) { if (msr == 0xc0010117u) save_area = value; }
#define __rdtsc() made_tsc()
#define _sgdt(to) made_gdtr(to)
#define __readmsr(msr) made_msr(msr)
#define __writemsr(msr, value) made_write(msr, value)
#define __writecr0(value) ((void)(value))
#define __readcr0() UINT64_C(0x80010011)
#define __readcr3() UINT64_C(0)
#define __readcr4() UINT64_C(0x660)
static uint64_t dropped[4]; /* the last pages whose translation INVLPG has dropped */
static unsigned drops;
#define __invlpg(at) ((void)(dropped[drops++ % 4] = (uint64_t)(at)))
#define __wbinvd() ((void)(made_clock += Work))
#define __halt() longjmp(stopped, 1)
#define __ud2() longjmp(stopped, 1)
#define _disable() ((void)0)
static uint64_t debug_register[4], dr_reads, dr_writes; /* what they hold, and ticks that an access takes */
#define __readdr(n) (made_clock += dr_reads, made_dr(), debug_register[(n) & 3])
#define __writedr(n, value) ((void)(made_clock += dr_writes, debug_register[(n) & 3] = (value)))
#define __svm_stgi() ((void)0)
#define __lidt(from) ((void)(from))
#define IP_LOG_IN(port) ((uint8_t)0x60)
#define IP_LOG_OUT(port, value) ((void)(value))
#include "../../firmware/hv_config.h"
#if HV_TRAP_PARTS
/* A step that reads no clock and touches no register takes its time here. */
#include "../../firmware/hv_sha256.h"
#include "../../firmware/ip_trap_map.h"
#include "../../firmware/ip_order.h"
static uint64_t judges, stores, lists, loads, gates, looks, orders;
static long too_hot; /* the page that has to be paused */
#define ip_trap_many(...) (made_clock += judges, too_hot | ip_trap_many(__VA_ARGS__))
#define ip_trap_build(...) (made_clock += stores, ip_trap_build(__VA_ARGS__))
#define ip_trap_list(...) (made_clock += lists, ip_trap_list(__VA_ARGS__))
#define ip_track_load(...) (made_clock += loads, ip_track_load(__VA_ARGS__))
#define ip_trap_gate(...) (made_clock += gates, ip_trap_gate(__VA_ARGS__))
#define ip_track_rested(...) (made_clock += looks, ip_track_rested(__VA_ARGS__))
#define ip_serial_due(...) (made_clock += orders, ip_serial_due(__VA_ARGS__))
#endif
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
    if (rounds && !--rounds) ip_hv->board.closed = ip_hv->board.lock = 0;
}
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d) { return 0; }
void ip_end_gate(void) {}
void ip_end_sx_gate(void) {}
uint32_t ip_mmcfg_read(uint64_t at) { return 0; }
void ip_mmcfg_write8(uint64_t at, uint32_t value) {}
void ip_mmcfg_write16(uint64_t at, uint32_t value) {}
void ip_mmcfg_write32(uint64_t at, uint32_t value) {}
/* The registers of the memory types are there, and all memory is WB, 06h (p. 682): MTRRcap FEh with its reset value
 * (p. 1229), MTRRdefType 2FFh with E and FE, bits 11 and 10 (p. 688), and the fixed ranges from 250h to 26Fh (p. 1230). */
static int typed;
static uint64_t smm[2];     /* SMM_ADDR and SMM_MASK, C001_0112h and C001_0113h (p. 1237) */
static uint64_t smm_drops;  /* bits of SMM_ADDR that do not take what is written */
int ip_msr_read(uint32_t msr, uint64_t *value)
{
    *value = !typed ? 0 : msr == 0xfe ? 0x508 : msr == 0x2ff ? 0xc06 : msr >= 0x250 && msr <= 0x26f ? UINT64_C(0x0606060606060606)
           : msr - 0xc0010112u < 2 ? smm[msr - 0xc0010112u] : 0;
    return 0;
}
int ip_msr_write(uint32_t msr, uint64_t value)
{
    if (msr == 0xc0010112u) smm[0] = value & ~smm_drops;
    if (msr == 0xc0010113u) smm[1] = value;
    return 0;
}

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
#if HV_TRACKS
    hv->track = pages(IP_TRACK_BYTES);
#endif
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

/** The guest of this processor has run, and exits at `rip`. #VMEXIT clears EVENTINJ (AMD APM vol. 3, 24594 Rev. 3.39,
 * physical p. 1835). @return as IpExit(). */
static int leaves_at(uint32_t cpu, uint64_t code, uint64_t rip)
{
    IpCpu *c = ip_cpu_at(ip_hv, this_cpu = cpu);
    made_clock += Guest;
    ip_vmcb_put64(c->vmcb, 0x070, code);
    ip_vmcb_put64(c->vmcb, 0x0a8, 0);
    ip_vmcb_put64(c->vmcb, 0x578, rip);
    ip_vmcb_put64(c->vmcb, 0x0c8, rip + 2); /* nRIP */
    return IpExit(&c->start);
}
static int leaves(uint32_t cpu, uint64_t code) { return leaves_at(cpu, code, 0x1000); }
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
    save_area = 0;
    CHECK(!IpHostStart(&c->start) && ip_hv->smp[1].state == IpSmpGuest);
    /* VMRUN saves the host's state there (p. 1072): a page of this processor, not shared with another one. */
    CHECK(save_area == (uint64_t)c->save && !(save_area & 0xfff) && save_area != (uint64_t)ip_cpu_at(ip_hv, 0)->save);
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

/** What an exit leaves for the next entry in TLB_CONTROL (05Ch, p. 1244) and EVENTINJ (0A8h, p. 1245; the encoding is on
 * p. 1017). */
static int check_exits(void)
{
    enum { Call = 0x81 }; /* VMMCALL, p. 1263 */
    machine(1);
    IpCpu *c = ip_cpu_at(ip_hv, 0);
    /* VMRUN does not change TLB_CONTROL (p. 1014): a flush that the last entry has done is not asked for again. The first
     * exit is only there because the entry behind it can load another root, with a flush of its own. */
    CHECK(!leaves(0, 0x76));
    c->vmcb[0x05c] = 1;
    CHECK(!leaves(0, 0x76) && !c->vmcb[0x05c] && !ip_vmcb64(c->vmcb, 0x0a8));

    /* A single step over an instruction that exits ends in #DB (p. 872), but not if DebugCtl.BTF, bit 1, asks for
     * control transfers only (pp. 862, 874). INVD is none. */
    ip_vmcb_put64(c->vmcb, 0x570, 0x102);
    CHECK(!leaves(0, 0x76) && ip_vmcb64(c->vmcb, 0x0a8) == 0x80000301);
    ip_vmcb_put64(c->vmcb, 0x570, 0x102);
    debug_control = 2;
    CHECK(!leaves(0, 0x76) && !ip_vmcb64(c->vmcb, 0x0a8));
    debug_control = 0;
    ip_vmcb_put64(c->vmcb, 0x570, 2);

    /* The loader's calls work until it says that it has left. Behind that, VMMCALL is #UD, as without a hypervisor
     * that intercepts it (p. 1015). */
    static const uint64_t call[] = {IpCallText, IpCallLeft, IpCallText};
    for (unsigned i = 0; i < 3; ++i) {
        ip_vmcb_put64(c->vmcb, 0x5f8, IP_CALL_KEY);
        c->bank.rcx = call[i];
        CHECK(!leaves(0, Call) && ip_vmcb64(c->vmcb, 0x0a8) == (i == 2 ? 0x80000306u : 0));
    }
    return 0;
}

#if HV_VIEWS
enum { MapRoot = 0x1000, WatchRoot = 0x2000, WatchedTop = 0x5000 };
/** Processor `cpu` runs in the root of the map, or in that of the watched process. */
static IpCpu *in_root(uint32_t cpus, uint32_t cpu, int in)
{
    machine(cpus);
    IpCpu *c = ip_cpu_at(ip_hv, cpu);
    ip_hv->map.root = MapRoot;
    ip_hv->view.table[0] = WatchRoot;
    ip_hv->view.top[0] = c->view.top[0] = WatchedTop;
    c->view.in = (uint8_t)in;
    c->view.root = in ? WatchRoot : MapRoot; /* of the last entry */
    ip_vmcb_put64(c->vmcb, 0x0b0, c->view.root);
    return c;
}
static int check_views(void)
{
    /* INIT makes CR3 0 (p. 965), so the watched process is gone: the processor goes on in the map's own root, which is
     * N_CR3 (0B0h, p. 1245). */
    IpCpu *c = in_root(2, 1, 1);
    this_cpu = 1;
    ip_hv->smp[1].state = IpSmpStarting;
    CHECK(!IpHostStart(&c->start) && !c->view.in && ip_vmcb64(c->vmcb, 0x0b0) == MapRoot);

    /* A nested page fault (400h, p. 1264) at the watched table, whose address is in EXITINFO2 (p. 1038), loads the other
     * root under the same ASID. So the old translations have to go: TLB_CONTROL (05Ch, p. 1244) is 1 or 3 (p. 1014). */
    c = in_root(1, 0, 0);
    ip_vmcb_put64(c->vmcb, 0x078, UINT64_C(0x100000007));
    ip_vmcb_put64(c->vmcb, 0x080, WatchedTop);
    CHECK(!leaves(0, 0x400) && c->view.in && ip_vmcb64(c->vmcb, 0x0b0) == WatchRoot);
    CHECK(c->vmcb[0x05c] == 1 || c->vmcb[0x05c] == 3);
    return 0;
}

/** The guest writes an MSR: 7Ch (p. 1263) with EXITINFO1 = 1 (p. 1003). */
static int writes_msr(IpCpu *c, uint32_t msr, uint64_t value)
{
    c->bank.rcx = msr;
    c->bank.rdx = value >> 32;
    ip_vmcb_put64(c->vmcb, 0x5f8, (uint32_t)value);
    ip_vmcb_put64(c->vmcb, 0x078, 1);
    ip_vmcb_put32(c->vmcb, 0x05c, 0);
    return leaves(0, 0x7c);
}
/** The size of the page at `at` below this root, as the power of 2. */
static unsigned leaf_at(uint64_t root, uint64_t at) { return stock_npt_lookup(&ip_hv->map.pool, root, at, 52).shift; }

enum { Top = 0x12345000, First = 0x16000000 };
/** A machine with a whole map, where the process of Top is watched. TSeg is at First, and off. */
static int mapped(uint32_t cpus)
{
    enum { Block = 0x40000000, BlockBytes = 0x200000 };
    const uint64_t top[2] = {Top, 0};
    const IpMapHidden hidden = {Block, BlockBytes, Block + BlockBytes};
    BOOLEAN flush = FALSE;
    IpMapCpu types;
    machine(cpus);
    IpHv *hv = ip_hv;
    this_cpu = 0;
    typed = 1;
    smm[0] = First;
    smm[1] = 0;
    hv->fn80000001_edx = 0x2fd3fbff;
    hv->fn80000008_eax = 0x3028;
    ip_map_read(&types, hv->fn80000001_edx, hv->fn80000008_eax, 0);
    const StockNptPool pool = {.virt = pages(BlockBytes), .phys = Block, .pages = BlockBytes >> 12};
    CHECK(!ip_map_build(&hv->map, &types, &hidden, 1, pool));
    CHECK(!ip_view_begin(&hv->map, &types, &hv->view, top, &flush));
    ip_view_sync(&hv->map, &hv->view);
    return 0;
}

/** The guest moves TSeg, which has a memory type of its own, while a process is watched. Its smallest size is 128 KiB
 * (p. 797), so there no page of 2 MiB is left, in neither root. With a second processor, that one has to flush too. */
static int check_types(uint32_t cpus)
{
    enum { Next = 0x18000000, Dropped = 0x400000 };
    const uint64_t mask = UINT64_C(0xfffffe0000); /* 128 KiB, p. 796 */
    if (mapped(cpus)) return 1;
    IpHv *hv = ip_hv;
    IpCpu *c = ip_cpu_at(hv, 0);
    const uint64_t o = hv->map.root, w = hv->view.table[0];
    ip_vmcb_put64(c->vmcb, 0x0b0, o);

    /* A write that changes no type. The first one is also the first entry of the watch, which has a flush of its own. */
    CHECK(!writes_msr(c, 0xc0010113u, 0));
    CHECK(!writes_msr(c, 0xc0010113u, 0) && !c->vmcb[0x05c]);
    CHECK(leaf_at(o, First) == 21 && leaf_at(w, First) == 21);
    /* The other processor has no reason to flush yet. Then it is in its exit code, so nobody has to wait for it. */
    IpCpu *other = cpus > 1 ? ip_cpu_at(hv, 1) : 0;
    if (other) {
        ip_vmcb_put64(other->vmcb, 0x0b0, o);
        CHECK(!leaves(1, 0x76));
        CHECK(!leaves(1, 0x76) && !other->vmcb[0x05c]);
        ip_smp_left(&hv->smp[1]);
    }

    /* TE, bit 1, turns TSeg on (p. 797). The pages are others now under the same ASID: TLB_CONTROL is 1 or 3 (pp. 1014,
     * 1244). A table that a trap has made from the old ones is old. */
#if HV_TRAPS
    const uint32_t epoch = hv->track->traps.epoch;
#endif
    CHECK(!writes_msr(c, 0xc0010113u, mask | 2) && smm[1] == (mask | 2));
    CHECK(leaf_at(o, First) == 12 && leaf_at(w, First) == 12);
    CHECK(c->vmcb[0x05c] == 1 || c->vmcb[0x05c] == 3);
    if (other) {
        CHECK(!leaves(1, 0x76) && (other->vmcb[0x05c] == 1 || other->vmcb[0x05c] == 3));
        ip_smp_left(&hv->smp[1]);
    }
#if HV_TRAPS
    CHECK(hv->track->traps.epoch != epoch);
#endif

    /* The register has the last word: this one, made for the test, does not take one bit of the address. TSeg is where
     * the register says and not where the guest has asked for it. */
    smm_drops = Dropped;
    CHECK(leaf_at(o, Next) == 21);
    CHECK(!writes_msr(c, 0xc0010112u, Next | Dropped) && smm[0] == Next);
    CHECK(leaf_at(o, Next) == 12 && leaf_at(w, Next) == 12);
    smm_drops = 0;
    typed = 0;
    return 0;
}
#endif

#if HV_TRAP_PARTS
enum { Site = 0x400010, SiteFrame = 0x7000000, Elsewhere = 0x500000, OtherFrame = 0x7400000 };
/** A fetch at CPL 3 that the nested tables do not allow: P, US and ID in EXITINFO1 (p. 1038). */
static int fetches(IpCpu *c, uint64_t rip, uint64_t frame)
{
    ip_vmcb_put64(c->vmcb, 0x078, UINT64_C(0x100000015));
    ip_vmcb_put64(c->vmcb, 0x080, frame);
    return leaves_at(c->index, 0x400, rip);
}
/** The site hits: its bit is in DR6 (p. 857). */
static int hits(IpCpu *c)
{
    ip_vmcb_put64(c->vmcb, 0x568, UINT64_C(0xffff0ff0) | c->debug.held);
    return leaves_at(c->index, 0x41, Site);
}
/** Processor `cpu` is in the watched process, in front of a page with one site. That page and another one run there. */
static int trapped(uint32_t cpus, uint32_t cpu)
{
    const uint64_t frames[] = {SiteFrame, OtherFrame};
    BOOLEAN flush = FALSE;
    unsigned which;
    if (mapped(cpus)) return 1;
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    IpCpu *c = ip_cpu_at(hv, cpu);
    memset(debug_register, 0, sizeof debug_register);
    ip_vmcb_put64(c->vmcb, 0x0b0, hv->map.root);
    CHECK(!leaves(cpu, 0x76)); /* it has seen the watch */
    ip_track_begin(t, IpTrackKeepFirst, hv->clock.hz, made_clock);
    ip_track_deny(&hv->map, &hv->view, t, &flush);
    t->rest = made_clock + (UINT64_C(1) << 40); /* no look at pages in turn */
    CHECK(!ip_trap_arm(&t->traps, &hv->sites, Site, 3, 0, &which));
    t->traps.page[which / IpTrapEach].frame = SiteFrame;
    ip_trap_take(&hv->map, t, &c->trap);
    for (unsigned i = 0; i < 2; ++i) {
        ip_track_find(t, frames[i], 1)->state = IpTrackRun;
        CHECK(!ip_track_put(&hv->map, &hv->view, t, frames[i], IpTrackRun, &flush));
    }
    ip_vmcb_put64(c->vmcb, 0x550, Top);
    c->vmcb[0x4cb] = 3;
    ip_view_set(c->vmcb, &hv->map, &hv->view, &c->view, 1);
    c->view.root = ip_vmcb64(c->vmcb, 0x0b0);
    c->track.was = t->number;
    c->track.takes = t->takes;
    CHECK(!leaves(cpu, 0x76)); /* and the list */
    return 0;
}
/** Is this what the row has, for one exit more than `was`? A part that is not named is short: only the clock was read. */
typedef struct { unsigned part; uint64_t ticks; } Took;
static int took(const IpPartsRow *now, const IpPartsRow *was, const Took *want, unsigned wants)
{
    uint64_t all = 0;
    if (now->exits != was->exits + 1) return 0;
    for (unsigned i = 0; i < IpPartWhole; ++i) {
        const uint64_t ticks = now->sum[i] - was->sum[i];
        uint64_t due = 0;
        for (unsigned n = 0; n < wants; ++n) if (want[n].part == i) due += want[n].ticks;
        all += ticks;
        if (ticks < due || ticks >= due + Spare) {
            printf("%s%llu ticks, and %llu were due\n", ip_parts_field((IpPart)i) + 1, (unsigned long long)ticks, (unsigned long long)due);
            return 0;
        }
    }
    return now->sum[IpPartWhole] - was->sum[IpPartWhole] == all;
}
#define TOOK(row, was, ...) \
    took(row, was, (const Took[]){__VA_ARGS__}, sizeof((const Took[]){__VA_ARGS__}) / sizeof(Took))

static int check_parts(uint32_t cpus, uint32_t cpu)
{
    enum { Judge = 3000, Read = 5000, Write = 7000, Control = 110000, Store = 230000, List = 41000, Load = 53000, Gate = 67000,
           Look = 83000, Order = 97000 };
    static const IpPartsRow none = {0};
    IpPartsRow was;
    if (trapped(cpus, cpu)) return 1;
    IpHv *hv = ip_hv;
    IpCpu *c = ip_cpu_at(hv, cpu);
    const IpPartsRow *in = &c->parts.row[IpPartsIn], *hit = &c->parts.row[IpPartsHit], *out = &c->parts.row[IpPartsOut];
    CHECK(!in->exits && !hit->exits && !out->exits);
    judges = Judge; dr_reads = Read; dr_writes = Write; control_reads = Control;
    stores = Store; lists = List; loads = Load; gates = Gate; looks = Look; orders = Order;
    const uint64_t asks = cpu ? 0 : Order; /* processor 0 alone answers the PC */

    /* The way in stores the tables, and reads, writes and reads the registers. A processor that waits for the lock does
     * so in front of all that; with a second one there are windows in which it is given back. */
    if (cpus > 1) {
        hv->board.lock = 1 + !cpu;
        rounds = Rounds;
    }
    const uint64_t begun = made_clock + Guest + 1;
    CHECK(!fetches(c, Site, SiteFrame) && !rounds && c->trap.code[0] == SiteFrame && c->debug.held);
    CHECK(TOOK(in, &none, {IpPartTake, cpus > 1 ? Rounds * Window : 0}, {IpPartJudge, Judge}, {IpPartLook, Look},
               {IpPartOrder, asks}, {IpPartStore, Store}, {IpPartRead, 4 * Read}, {IpPartSites, List},
               {IpPartWrite, 4 * Write}, {IpPartCheck, Control + 4 * Read}, {IpPartLast, Gate}));
    CHECK(!in->gaps && !hit->exits && !out->exits);
    const uint64_t stored = c->trap.stored; /* one page: one table on each level, with one entry at least that leads to it */
    CHECK(stored >= IpViewTables && stored <= IpViewTables * 512);

    /* The hit stores nothing and loads nothing. The gate is closed for a while. */
    if (cpus > 1) {
        hv->board.closed = 1;
        rounds = Rounds;
    }
    const uint64_t left = made_clock;
    CHECK(!hits(c) && !rounds && c->debug.resume);
    CHECK(TOOK(hit, &none, {IpPartControl, Control}, {IpPartDone, Judge}, {IpPartLook, Look},
               {IpPartEnter, cpus > 1 ? Rounds * Window : 0}, {IpPartCheck, Control + 4 * Read}, {IpPartLast, Gate}));
    CHECK(hit->gaps == 1 && hit->sum[IpPartOutside] == Guest + 1 && left + Guest + 1 + hit->sum[IpPartWhole] == made_clock);

    /* The way out loads W again and gives the registers back. */
    CHECK(!fetches(c, Elsewhere, OtherFrame) && !c->trap.code[0] && !c->debug.held);
    CHECK(TOOK(out, &none, {IpPartJudge, Judge}, {IpPartLook, Look}, {IpPartOrder, asks}, {IpPartRoot, Load},
               {IpPartRead, 4 * Read}, {IpPartSites, List}, {IpPartWrite, 4 * Write}, {IpPartLast, Gate}));
    CHECK(out->gaps == 1 && out->sum[IpPartOutside] == Guest + 1);
    /* Nothing is missing between the first reading and the last. */
    CHECK(in->sum[IpPartWhole] + hit->sum[IpPartOutside] + hit->sum[IpPartWhole] + out->sum[IpPartOutside] +
          out->sum[IpPartWhole] == made_clock - begun);

    /* The line HV:IP:EXITS= comes in front of the handler. Nothing else takes a time here. */
    was = *in;
    c->exits = 4095;
    judges = dr_reads = dr_writes = control_reads = stores = lists = loads = gates = looks = orders = 0;
    CHECK(!fetches(c, Site, SiteFrame) && in->exits == was.exits + 1);
    CHECK(c->trap.stored == stored); /* the same page again: every entry is there */
    if (cpus > 1) CHECK(in->sum[IpPartExit] - was.sum[IpPartExit] >= Window);
    CHECK(in->sum[IpPartTake] - was.sum[IpPartTake] < Spare);

    /* Another exit between the way in and the hit is in no row, nor is the time around it. */
    CHECK(!leaves_at(cpu, 0x76, Site));
    was = *hit;
    CHECK(!hits(c) && hit->exits == was.exits + 1 && hit->gaps == was.gaps);

    /* The way out finds that the page has to be paused: with that work it is no longer the way of a trap. */
    was = *out;
    too_hot = hv->track->traps.page[c->trap.page - 1].id;
    CHECK(!fetches(c, Elsewhere, OtherFrame));
    too_hot = 0;
    CHECK(hv->track->traps.page[c->trap.page - 1].hot && out->exits == was.exits);
    typed = 0;
    return 0;
}

/** The order `traps` prints one line for each kind and each of sum, least and most, for all processors together. */
static int check_told(void)
{
    static const char *const names[] = {"EXIT", "TAKE", "JUDGE", "CONTROL", "DONE", "LOOK", "ORDER", "ENTER", "STORE", "ROOT",
                                        "READ", "SITES", "WRITE", "CHECK", "LAST", "WHOLE", "OUTSIDE"};
    IpSerialOrder o = {.kind = IpSerialTraps, .number = 1};
    char want[IpLineMost];
    machine(2);
    IpCpu *c = ip_cpu_at(ip_hv, this_cpu = 0);
    for (uint32_t cpu = 0; cpu < 2; ++cpu) for (unsigned kind = 0; kind < IpPartsKinds; ++kind) {
        IpPartsRow *row = &ip_cpu_at(ip_hv, cpu)->parts.row[kind];
        row->exits = 1 + kind;
        row->gaps = kind;
        for (unsigned i = 0; i < IpParts; ++i) {
            row->sum[i] = 1000 * (1 + kind) + i;
            row->least[i] = 100 + 10 * i + cpu;
            row->most[i] = 5000 + 10 * i + cpu;
        }
    }
    for (uint32_t cpu = 0; cpu < 2; ++cpu) ip_cpu_at(ip_hv, cpu)->trap.stored = 2048 + cpu;
    memset(&ip_log, 0, sizeof ip_log);
    ip_serial_order(c, &o);
    unsigned lines = 0;
    for (const char *at = ip_log.ring; (at = strstr(at, "HV:IP:TRAP:PARTS=")) != 0; ++at) ++lines;
    CHECK(lines == 9 && !c->used);
    CHECK(strstr(ip_log.ring, "HV:IP:TRAP:STORED=0000000000000001:ENTRIES=0000000000001001\r\n"));
    for (unsigned w = 0; w < 3; ++w) { /* HIT: it is the first with a time outside */
        int n = snprintf(want, sizeof want, "HV:IP:TRAP:PARTS=%016X:HIT:%s:EXITS=%016X:GAPS=%016X", 1,
                         w == 0 ? "SUM" : w == 1 ? "LEAST" : "MOST", 4, 2);
        for (unsigned i = 0; i < IpParts; ++i)
            n += snprintf(want + n, sizeof want - n, ":%s=%016X", names[i], w == 0 ? 2 * (2000 + i) : w == 1 ? 100 + 10 * i : 5001 + 10 * i);
        snprintf(want + n, sizeof want - n, "\r\n");
        CHECK(strstr(ip_log.ring, want));
    }
    /* The rest of an answer that comes in pieces has none. Nor has an order behind the first 32, but for powers of two. */
    memset(&ip_log, 0, sizeof ip_log);
    o.word[0] = 1;
    ip_serial_order(c, &o);
    CHECK(!strstr(ip_log.ring, "PARTS") && ip_hv->parts_asked == 1);
    o.word[0] = 0;
    for (unsigned n = 2; n <= 64; ++n) {
        memset(&ip_log, 0, sizeof ip_log);
        ip_serial_order(c, &o);
        CHECK((strstr(ip_log.ring, "HV:IP:TRAP:PARTS=") != 0) == (n <= 32 || n == 64));
    }
    return 0;
}
#endif

/** The first processor starts. The pages with the loader's code, which the operating system will own, are in the
 * hypervisor's tables no more, nor in the TLB: a change of a table alone does not say which entry is used (p. 624).
 * VMRUN saves the host's state in this processor's own page (p. 1072). */
static int check_bridge(void)
{
    enum { Bridge = 0x7654000, Pages = 2, Tables = 8 };
    machine(1);
    IpCpu *c = ip_cpu_at(ip_hv, this_cpu = 0);
    uint64_t *table = pages(Tables * 0x1000);
    ip_hv->pool = (StockNptPool){.virt = (UINT64 *)table, .phys = (uint64_t)table, .pages = Tables};
    CHECK(stock_npt_pool_take(&ip_hv->pool, &c->start.cr3));
    CHECK(!ip_host_map(&ip_hv->pool, c->start.cr3, Bridge, Pages * 0x1000, IpMapExec));
    ip_hv->bridge = Bridge;
    ip_hv->bridge_bytes = Pages * 0x1000;
    for (uint64_t at = Bridge; at < Bridge + Pages * 0x1000; at += 0x1000)
        CHECK(*ip_host_leaf(&ip_hv->pool, c->start.cr3, at) & 1);
    drops = 0;
    save_area = 0;
    CHECK(!IpHostStart(&c->start) && drops == Pages);
    for (unsigned i = 0; i < Pages; ++i)
        CHECK(!*ip_host_leaf(&ip_hv->pool, c->start.cr3, Bridge + i * 0x1000) && dropped[i] == Bridge + i * 0x1000);
    CHECK(save_area == (uint64_t)c->save);
    return 0;
}

int main(void)
{
    if (setjmp(stopped)) {
        printf("failed: the hypervisor has stopped on processor %u: %.400s\n", this_cpu, ip_log.ring);
        return 1;
    }
#if HV_ORDERS
    if (check(1) || check(2)) return 1;
#endif
#if HV_TRAP_PARTS
    if (check_parts(1, 0) || check_parts(2, 0) || check_parts(2, 1) || check_told()) return 1;
#endif
    if (check_exits() || check_bridge()) return 1;
#if HV_VIEWS
    if (check_views() || check_types(1) || check_types(2)) return 1;
#endif
#if HV_CALLS
    if (check_roots() || check_known() || check_stores()) return 1;
#endif
    puts(HV_ORDERS ? "ip_outside_run: exits, a wait at the gate and a start are noted as long as they were"
         : HV_CALLS ? "ip_outside_run: the second root and the store of the calls, without orders"
                    : "ip_outside_run: the second root, without tracking");
    return 0;
}
