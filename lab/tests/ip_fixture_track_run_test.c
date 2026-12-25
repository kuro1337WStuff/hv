/* Host test of firmware/ip_fixture_track.c as it is: all parts in their order, on one, four and eight processors.
 * So it shows what no test of a single part can: that each finds the pages as it needs them, whatever the parts
 * before have left there.
 *
 * The programs run in the interpreter of ip_fixture_track_cpu.h, over the page tables that the fixture has made.
 * Beneath them are the rules of ip_track.h with their store; what ip_tracking.h does with them, the lock, the
 * tables and the flush, is replaced by a few lines (its own test is ip_tracking_test.c). Each processor is a fiber,
 * and the next one goes on every few instructions and at each call. The time is made here and says nothing about a
 * machine. The NVMe controller is a model that knows Identify and refuses what its specification forbids: the page
 * numbers there are those of ip_fixture_nvme.h. At last one processor runs without the comparison, as in the image
 * track-no-compare, and the fixture has to end in WRITE MISSED.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_track_run_test.c */
#include <intrin.h>
#include <setjmp.h>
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
static uint32_t port_in(uint16_t port), nv_read(uint64_t at);
static void port_out(uint16_t port, uint32_t value), nv_write(uint64_t at, uint64_t value, unsigned bytes);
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
#define __indword(port) port_in(port)
#define __outdword(port, value) port_out(port, value)
#define NV_READ32(n, at) nv_read((n)->registers + (at))
#define NV_READ64(n, at) (nv_read((n)->registers + (at)) | (uint64_t)nv_read((n)->registers + (at) + 4) << 32)
#define NV_WRITE32(n, at, value) nv_write((n)->registers + (at), value, 4)
#define NV_WRITE64(n, at, value) nv_write((n)->registers + (at), value, 8)
#define ip_start_build(page, at, root, entry, argument) ((void)(entry), (void)(argument), (const char *)0)
/* The fixture itself writes into tracked pages with these. */
#define tr_content(page, what, cpu, in) (stored(page), tr_content(page, what, cpu, in))
#define tr_loop(page, writes, until) (stored(page), tr_loop(page, writes, until))
#define tr_brought(page, operand, cpu, in) (stored(page), tr_brought(page, operand, cpu, in))
#include "../../firmware/ip_fixture_track.c"
#undef tr_content
#undef tr_loop
#undef tr_brought
#include "ip_fixture_track_cpu.h"

/* ---- the machine ---- */
enum {
    Most = 8, Hz = 10000000,
    FaultTicks = 10000, CallTicks = 100, ReadTicks = 400, /* of a fault, a call and an RDTSC. All else is one, */
    LookTicks = 10,                                       /* but for a page that is compared */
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
    struct {
        uint32_t address, command, config, ready, wait; /* RDY follows EN when it was read so often */
        uint32_t sizes, tail, head, posted, phase, commands;
        uint64_t submission, completion;
    } nv;
    int blind;         /* no difference is acted on: HV_IP_TRACK == 5 */
    size_t used;
    char log[0x2000];
} mc;
static jmp_buf stopped; /* with `blind`, and one processor only: its fiber is that of main() */
static char stop_name[33];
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
    if (r->cpl != 3 && p->state != IpTrackRun) return;
    memcpy(mc.track.stage, (const void *)r->frame, sizeof mc.track.stage);
    hv_sha256(mc.track.stage, sizeof mc.track.stage, r->hash);
    if (r->cpl == 3) (void)ip_track_keep(&mc.track, p, r);
    else ip_track_below(p, r->hash);
}
/** Compare a page in state Run. @return 0: a device has written it, and it has its record. */
static int compare(IpTrackFrame *p)
{
    IpTrack *t = &mc.track;
    const uint8_t *copy = ip_track_copy(t, p->copy);
    uint8_t hash[32];
    if (!copy) hv_sha256((const void *)p->frame, 0x1000, hash);
    const int same = mc.blind || (copy ? !memcmp(copy, (const void *)p->frame, 0x1000) : ip_track_same(p->hash, hash));
    ip_track_compared(t, p, !copy, same ? IpTrackSame : IpTrackOther, mc.tsc);
    mc.tsc += LookTicks;
    if (same) return 1;
    IpTrackRecord r = {.tsc = mc.tsc, .since = p->checked, .process = mc.watched, .linear = p->linear, .frame = p->frame,
                       .cpu = mc.now, .cpl = 3, .why = IpTrackDevice};
    note(p, &r);
    return 0;
}
static void shut(IpTrackOpening *o)
{
    IpTrackRecord r = o->from;
    IpTrackFrame *p = ip_track_close(&mc.track, o, mc.tsc);
    r.why = IpTrackClosed;
    note(p, &r);
}
/** An exit: close what is due, and in W compare some pages in turn. */
static void look(uint64_t rip, uint64_t rcx)
{
    IpTrack *t = &mc.track;
    ++mc.cpu[mc.now].exits;
    for (unsigned i = 0; i < IpTrackOpenings; ++i)
        if (ip_track_due(&t->opening[i], mc.now, rip, rcx, mc.tsc)) shut(&t->opening[i]);
    if (!mc.cpu[mc.now].in || !ip_track_rested(t, mc.tsc)) return;
    const uint64_t begin = mc.tsc;
    for (int hashed = 0; hashed < 2; ++hashed) {
        uint64_t frames = t->seen.frames < IpTrackSearch ? t->seen.frames : IpTrackSearch;
        IpTrackFrame *p;
        for (unsigned n = hashed ? IpTrackHashes : IpTrackLooks; n && (p = ip_track_turn(t, hashed, &frames)) != 0; --n) (void)compare(p);
    }
    ip_track_rest(t, mc.tsc, mc.tsc - begin);
}
/** The end of a tracking: all pages in state Run once more. */
static void finish(IpTrackOver over)
{
    for (int hashed = 0; hashed < 2; ++hashed) {
        uint64_t frames = mc.track.seen.frames;
        for (IpTrackFrame *p; (p = ip_track_turn(&mc.track, hashed, &frames)) != 0;) (void)compare(p);
    }
    ip_track_finish(&mc.track, over);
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
    p = kind == IpTrackWrite ? ip_track_find(t, frame, 0) : 0;
    if (p && p->state == IpTrackRun && !compare(p)) return; /* it can be written by now */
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
    if (end != IpTrackOn) finish(end);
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

/* ---- an NVMe controller, as the firmware has left it: enabled, with queues of its own ---- */
enum { NvPlace = 0x0308, NvStride = 8, NvReads = 3 };
static const uint64_t nv_at = UINT64_C(0x1fd5fc000); /* above 4 GiB */
static uint32_t port_in(uint16_t port)
{
    const uint32_t place = mc.nv.address >> 8 & 0xffff, offset = mc.nv.address & 0xff;
    if (port != 0xcfc || !(mc.nv.address >> 31)) lost("a port that nobody knows");
    if (place == NvPlace) switch (offset) {
        case 0: return 0x12345678;
        case 4: return mc.nv.command | 0x00100000;
        case 8: return 0x01080200;
        case 0xc: return 0;
        case 0x10: return (uint32_t)nv_at | 4;
        case 0x14: return nv_at >> 32;
        default: lost("a configuration register that nobody needs");
    }
    if (place == 0 || place == 2) return offset == 0xc ? 0x00800000 : offset == 8 ? 0x06000000 : 0x11111111; /* two functions */
    if (place == 0x0300) return offset == 0xc ? 0 : offset == 8 ? 0x01060100 : 0x22222222;                    /* AHCI */
    return 0xffffffff;
}
static void port_out(uint16_t port, uint32_t value)
{
    if (port == 0xcf8) mc.nv.address = value;
    else if (port == 0xcfc && mc.nv.address == (0x80000000u | NvPlace << 8 | 4) && !(value >> 16)) {
        if ((value & ~mc.nv.command & 4) && (mc.nv.config & 1 || mc.nv.ready)) lost("NVMe: a bus master with the queues of the firmware");
        mc.nv.command = value;
    } else lost("a store into a configuration register");
}
static uint32_t nv_read(uint64_t at)
{
    const uint64_t offset = at - ((uint64_t)TrRegisters << 39);
    if (!(mc.nv.command & 2)) lost("NVMe: its registers do not answer");
    if (offset == NvStatus && mc.nv.wait && !--mc.nv.wait) mc.nv.ready = mc.nv.config & 1;
    switch (offset) {
    case NvCapabilities: return 2u << 24 | 0xff;
    case NvCapabilities + 4: return 1 | 1u << 5; /* doorbells with a stride of 8, the NVM command set */
    case NvVersion: return 0x00010300;
    case NvConfiguration: return mc.nv.config;
    case NvStatus: return mc.nv.ready;
    default: lost("NVMe: a register that nobody needs");
    }
}
static void nv_dma(uint64_t at, const uint8_t *from, unsigned bytes)
{
    if (at - (uint64_t)memory >= sizeof memory) lost("NVMe: data beside the memory");
    memcpy((void *)at, from, bytes); /* no fault: it is no processor */
}
static void nv_command(void)
{
    static uint8_t data[0x1000]; /* the last four bytes are 0, as those of a controller are that has nothing to say there */
    uint32_t c[16];
    for (unsigned i = 0; i < sizeof data; ++i) data[i] = i < 0xc00 ? (uint8_t)(i * 3 + 1) : 0;
    memcpy(c, (const void *)(mc.nv.submission + 64 * mc.nv.head), sizeof c);
    mc.nv.head = (mc.nv.head + 1) % ((mc.nv.sizes & 0xfff) + 1);
    ++mc.nv.commands;
    const uint64_t first = c[6] | (uint64_t)c[7] << 32, second = c[8] | (uint64_t)c[9] << 32;
    const unsigned room = 0x1000 - (first & 0xfff);
    if ((c[0] & 0xffff) != 6 || c[1] || c[10] != 1) lost("NVMe: another command than Identify Controller");
    if (first & 3 || (room < sizeof data && (!second || second & 0xfff))) lost("NVMe: PRP (pp. 147, 148)");
    nv_dma(first, data, room);
    if (room < sizeof data) nv_dma(second, data + room, sizeof data - room);
    volatile uint32_t *e = (volatile uint32_t *)(mc.nv.completion + 16 * mc.nv.posted);
    e[2] = mc.nv.head;
    e[3] = c[0] >> 16 | mc.nv.phase << 16;
    if (++mc.nv.posted > mc.nv.sizes >> 16) {
        mc.nv.posted = 0;
        mc.nv.phase ^= 1;
    }
}
static void nv_write(uint64_t at, uint64_t value, unsigned bytes)
{
    const uint64_t offset = at - ((uint64_t)TrRegisters << 39);
    const int off = !(mc.nv.config & 1) && !mc.nv.ready;
    if (!(mc.nv.command & 2)) lost("NVMe: its registers do not answer");
    if ((offset == NvSubmission || offset == NvCompletion) != (bytes == 8)) lost("NVMe: another width (1.0e, p. 32)");
    switch (offset) {
    case NvConfiguration:
        if ((value ^ mc.nv.config) & 1) {
            if (mc.nv.wait || (value & 1) == mc.nv.ready) lost("NVMe: EN against RDY (p. 68)");
            mc.nv.wait = NvReads;
            mc.nv.tail = mc.nv.head = mc.nv.posted = 0;
            mc.nv.phase = 1;
            if (value & 1) {
                if (!(mc.nv.command & 4) || !(mc.nv.command >> 10 & 1)) lost("NVMe: no bus master, or INTx");
                if (!(mc.nv.sizes & 0xfff) || !(mc.nv.sizes >> 16) || (mc.nv.submission | mc.nv.completion) & 0xfff) lost("NVMe: its queues");
                for (unsigned i = 0; i < 0x1000; ++i) if (((const uint8_t *)mc.nv.completion)[i]) lost("NVMe: an old entry (p. 118)");
            }
        }
        if (value >> 1 & 0x3ffff7) lost("NVMe: a configuration that it does not have");
        mc.nv.config = (uint32_t)value;
        return;
    case NvSizes: mc.nv.sizes = (uint32_t)value; break;
    case NvSubmission: mc.nv.submission = value; break;
    case NvCompletion: mc.nv.completion = value; break;
    case NvDoorbells:
        if (!mc.nv.ready || value > (mc.nv.sizes & 0xfff)) lost("NVMe: a doorbell before RDY, or a wrong one");
        for (mc.nv.tail = (uint32_t)value; mc.nv.head != mc.nv.tail;) nv_command();
        return;
    case NvDoorbells + NvStride:
        if (value != mc.nv.posted) lost("NVMe: the head of the completions");
        return;
    default: lost("NVMe: a register that nobody needs");
    }
    if (!off) lost("NVMe: a queue of a controller that is enabled (p. 68)");
}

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
    case IpCallStop:
        if (!mc.blind) lost((const char *)text);
        strcpy_s(stop_name, sizeof stop_name, (const char *)text);
        longjmp(stopped, 1);
    case IpCallAsk: value = a == IpAskClock ? mc.tsc : me->exits; break; /* the clock has 10 MHz too */
    case IpCallWatch:
        mc.watched = a;
        if (!a && mc.track.on) finish(IpTrackOverWatch);
        break;
    case IpCallSeen: value = ((const uint64_t *)&me->seen)[a]; break;
    case IpCallTrack:
        if (!a == !mc.track.on) lost(a ? "TRACK TWICE" : "TRACK NONE");
        if (a) ip_track_begin(&mc.track, (IpTrackKeep)a, Hz, mc.tsc);
        else finish(IpTrackOverOrder);
        break;
    case IpCallTold: if (!ip_track_word(&mc.track, (IpTrackTell)a, b, c, &value)) value = ~UINT64_C(0); break;
    default: lost("a call that nobody knows");
    }
    others();
    return value;
}

/** The machine as the firmware leaves it to the fixture. */
static void anew(uint32_t processors, void *fiber)
{
    memset(&mc, 0, sizeof mc);
    mc.cpus = processors;
    mc.cpu[0].fiber = fiber;
    mc.cpu[0].cr3 = (uint64_t)root;
    root[TrRegisters] = 0;
    mc.nv.command = processors == 1 ? 3 : 7; /* the firmware can have left it without bus mastering, and enabled */
    mc.nv.config = mc.nv.ready = 1;
}
int main(void)
{
    static const char *const parts[] = {"NONE:", "WATCH:", "LAYERS:", "ALIAS:", "OUTSIDE:", "SELF:", "LATER:", "SHUT:", "DEVICE:", "OFF:",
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
        anew(machines[n], first);
        ip_fixture_track(&with, send);
        const char *line = mc.log;
        for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; ++i) {
            if (strncmp(line, "IP:TRACK:", 9) || strncmp(line + 9, parts[i], strlen(parts[i]))) lost(parts[i]);
            line = strchr(line, '\n') + 1;
        }
        if (*line) lost("more lines than parts");
        if (mc.nv.commands != 1 + 3 * mc.cpus || mc.nv.config & 1 || mc.nv.ready || mc.nv.command & 4) lost("NVMe: not left as it should be");
        /* The first layer of LATER was written while its page was open, or the part shows less than it says. */
        const char *inside = strstr(mc.log, ":INSIDE=");
        if (!inside || strtoull(inside + 8, 0, 16) != mc.cpus) lost("LATER has no layer from an opening");
        for (uint32_t i = 1; i < mc.cpus; ++i) DeleteFiber(mc.cpu[i].fiber);
    }
    const IpFixtureSmp alone = {.start_page = Start, .memory = (uint64_t)memory, .memory_bytes = sizeof memory, .ids = ids, .cpus = 1};
    anew(1, first);
    mc.blind = 1;
    if (!setjmp(stopped)) {
        ip_fixture_track(&alone, send);
        lost("without the comparison all is as with it");
    }
    if (strcmp(stop_name, "WRITE MISSED") || !strstr(mc.log, "IP:TRACK:FAIL:PART=DEVICE:")) lost(stop_name);
    puts("ip_fixture_track_run: each part finds the pages that it needs, on 1, 4 and 8 processors");
    return 0;
}
