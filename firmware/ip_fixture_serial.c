/** @file The guest of ip_fixture_serial.h: processor 0 sends the orders of a PC and compares the answers
 * with what it knows itself; the others run a small program or stand still.
 *
 * The hypervisor moves bytes only at interrupts of processor 0 while it listens. C code runs with IF = 0
 * here, as the gates of ip_fixture_delivery.asm save no register, so each interrupt is taken in ticks().
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_NPT_HOST_TYPES /* its host test has no EDK II */
#include <Uefi.h>
#endif
#include "hv_config.h"
#include "ip_copy.h"
#include "ip_fixture_blocks.h"
#include "ip_fixture_serial.h"
#if HV_IP_PACKETS
#include "ip_fixture_packets.h"
#endif
#include "ip_smp.h" /* IpSmpGuest */
#include "ip_track.h"
#include "ip_view.h" /* IpViewOver */

/** One processor, at the start of its block. */
typedef struct {
    DlHead head;
    uint64_t words[IpDebugWords];   /**< the stack of the program, which uses none */
    volatile uint64_t passes, left; /**< counted by the program */
    volatile uint64_t wait;         /**< interrupts until the program of sf_idle() ends */
    volatile uint32_t again;        /**< the timer goes on without anybody who waits */
    volatile uint32_t go;           /**< 1: run the program; 0 again when it is done */
    uint32_t user;                  /**< at CPL 3 */
} SfCpu;
_Static_assert(sizeof(SfCpu) <= DlIdtAt, "the IDT has a page of its own");
_Static_assert(offsetof(SfCpu, head) == 0, "ip_fixture_delivery.asm finds the head at the start of the block");

/** Pages of block 0. The second process has the first one's memory and one page more, at SfLinear. */
enum {
    SfProgramAt = 0, SfIdleAt = 0x100, SfMarkAt = 0x800, /**< in the page of the program: check_track() */
    SfRootAt = 0x1000, SfTablesAt = 0x2000, SfLeafAt = 0x4000, SfDataAt = 0x5000
};
#define SF_LINEAR UINT64_C(0x00007f0000000000) /**< entry 254 of the first table, which the first process leaves empty */

static const DlKind sf_flags[2] = {{.flags = 0}, {.flags = DlIf}};
static uint64_t base, process, second; /* the blocks; CR3 of the two processes */
static uint32_t cpus;

static SfCpu *cpu_of(uint32_t index) { return (SfCpu *)dl_block(base, index + 1); }
static uint64_t shared(uint64_t at) { return dl_block(base, 0) + at; }

/* ---- on each processor ---- */
void dl_trap(DlTrap *t)
{
    SfCpu *me = (SfCpu *)((uint64_t)t & ~(uint64_t)(DlCpuBytes - 1));
    if (t->vector != DlVector) {
        field("IP:ORDERS:TRAP:VECTOR=", t->vector); field(":RIP=", t->rip); field(":CPU=", me->head.index); ip_say("\r\n");
        stop("ORDERS TRAP");
    }
    if (me->wait) --me->wait;
    if (me->wait || me->again) apic_write(0x380, 20000);
    apic_write(0xb0, 0);
}

static void run(SfCpu *me, uint64_t passes)
{
    uint64_t frame[5];
    me->left = passes;
    dl_enter_frame(frame, &sf_flags[me->again], me->user ? DlUser : DlKernel, shared(SfProgramAt), (uint64_t)me->words);
    dl_go(&me->head, frame);
}

void dl_main(DlHead *head)
{
    SfCpu *me = (SfCpu *)head;
    sg_load(head->gdtr, head->idtr, IpSelTss);
    head->here = 1;
    for (;;) {
        while (!me->go) _mm_pause();
        run(me, me->left);
        me->go = 0;
    }
}

/* ---- on processor 0 ---- */
/** Take so many interrupts of the timer (pp. 1130-1132), halted between them. */
static void ticks(uint64_t many)
{
    SfCpu *me = cpu_of(0);
    uint64_t frame[5];
    me->wait = many;
    apic_write(0x380, 20000);
    dl_enter_frame(frame, &sf_flags[0], DlKernel, shared(SfIdleAt), (uint64_t)me->words);
    dl_go(&me->head, frame);
}
/** Take interrupts until so much time is over.
 * @param step so many between two questions for the time. It ends up to that many late, and the timer of a VM can be
 *             slow: 15 ms for an interrupt were seen beneath VMware. */
static void ticks_for(uint64_t units, uint64_t step)
{
    for (const uint64_t begin = ask(IpAskClock); ask(IpAskClock) - begin < units;) ticks(step);
}
/** @return the exits of this processor in SfTicks interrupts. */
static uint64_t exits(void)
{
    const uint64_t before = ask(IpAskExits);
    ticks(SfTicks);
    return ask(IpAskExits) - before - 1; /* the question is one */
}

/** Run the program on every processor, and wait for all. */
static void run_all(uint64_t passes)
{
    for (uint32_t i = 0; i < cpus; ++i) { cpu_of(i)->passes = 0; cpu_of(i)->left = passes; }
    for (uint32_t i = 1; i < cpus; ++i) cpu_of(i)->go = 1;
    run(cpu_of(0), passes);
    const uint64_t begin = ask(IpAskClock);
    for (uint32_t i = 1; i < cpus; ++i)
        while (cpu_of(i)->go) if (ask(IpAskClock) - begin > ms(10000)) stop("ORDERS STUCK");
}

/* ---- the PC ---- */
static SfHeard heard;
static IpSerialAnswer frame_out; /* an order has the form of an answer */
static uint8_t number;
#if !HV_IP_PACKETS
static uint32_t window = 1;      /* what the PC may do before Hello has told it more */
#endif

__declspec(noreturn) static void fail(const char *name)
{
    const int body = sf_body(&heard);
    field("IP:ORDERS:FAIL:KIND=", frame_out.byte[0]); field(":GOT=", heard.byte[0]); field(":BYTES=", (uint64_t)(int64_t)body);
    field(":WORD=", body >= 8 ? sf_word(&heard, 0) : 0);
    if (heard.byte[0] == IpSerialRefused && body > 1 && body < 32) {
        heard.byte[4 + body] = 0;
        ip_say(":WHY="); ip_say((const char *)heard.byte + 5);
    }
    ip_say("\r\n");
    stop(name);
}
static void passed(const char *part) { ip_say("IP:ORDERS:"); ip_say(part); ip_say("\r\n"); }

#if HV_IP_PACKETS
static SfpPc pc;
static SfpSearch search;
static uint64_t frame_in[IpNetWords];     /* the last one that came */
static uint64_t packet[IpNetWords];       /* the last order, as a frame */
static uint32_t packet_bytes;             /* of its text */

/** @return the bytes of the next frame, which is in frame_in then; 0: none waits. */
static uint32_t frame_take(void)
{
    const uint32_t bytes = (uint32_t)ip_call(IpCallFrame, IpFrameBytes, 0, 0, 0);
    for (uint32_t i = 0; 8 * i < bytes; ++i) frame_in[i] = ip_call(IpCallFrame, IpFrameWord, i, 0, 0);
    if (bytes) (void)ip_call(IpCallFrame, IpFrameTaken, 0, 0, 0);
    return bytes;
}
void ip_fixture_key(void)
{
    if (!sfp_key(&pc, (uint8_t *)frame_in, frame_take()) || !sfp_search(&search, &pc)) stop("ORDERS NO KEY");
}
uint64_t ip_fixture_key_at(uint64_t at, uint64_t bytes) { return sfp_find(&search, at, bytes); }

/** Send `packet`. Nothing is sent twice by itself: on this cable nothing is lost.
 * @param hurt a byte of the packet that gets a wrong bit, on a frame that is good; 0: none. */
static void give(uint32_t hurt)
{
    uint8_t *text = (uint8_t *)packet + IpUdpText;
    __stosb((unsigned char *)&heard, 0, sizeof heard);
    sfp_asks(&pc, (const uint8_t *)packet);
    if (hurt) text[hurt] ^= 2;
    const uint32_t bytes = ip_udp_send(&pc.cable, &pc.to, (uint8_t *)packet, packet_bytes);
    for (uint32_t i = 0; 8 * i < bytes; i += 2) (void)ip_call(IpCallFrame, IpFrameWrite, i, packet[i], packet[i + 1]);
    if (hurt) text[hurt] ^= 2;
    if (!ip_call(IpCallFrame, IpFrameSend, bytes, 0, 0)) fail("ORDERS PACKET");
}
/** Take a frame, if one has come. @return 0: none. */
static int moved(void)
{
    const uint32_t came = frame_take();
    if (came && sfp_take(&pc, (const uint8_t *)frame_in, came, &heard) == SfpWrong) fail("ORDERS PACKET");
    return came != 0;
}
/** An answer to a packet has no number: `number` stays 0. */
static void frame_order(unsigned kind, uint64_t a, uint64_t b, uint64_t c, int words)
{
    const uint64_t word[4] = {a, b, c, 0};
    frame_out.byte[0] = (uint8_t)kind; /* for fail() */
    packet_bytes = sfp_order(&pc, (uint8_t *)packet, kind, word, (uint32_t)words);
}
#else
static uint32_t sent, hurts; /* bytes of the line; the one that gets a wrong bit */
/** Begin to send frame_out. @param hurt a byte of the line that gets a wrong bit; 0: none. */
static void give(uint32_t hurt)
{
    __stosb((unsigned char *)&heard, 0, sizeof heard);
    frame_out.next = 0;
    sent = 0;
    hurts = hurt;
}
/** One call of the port: what the window lets go of the order, and what has come. @return 0: neither. */
static int moved(void)
{
    uint64_t bytes = 0, n = 0;
    while (n < 8 && ip_answer_waits(&frame_out) && sent - heard.taken < window) {
        uint8_t byte = ip_answer_next(&frame_out);
        if (hurts && sent == hurts) byte ^= 2;
        bytes |= (uint64_t)byte << 8 * n++;
        ++sent;
    }
    const uint64_t came = ip_call(IpCallPort, bytes, n, 0, 0);
    for (unsigned i = 0; i < came >> 56; ++i) sf_hear(&heard, (uint8_t)(came >> 8 * i));
    return n || came >> 56;
}
static void frame_order(unsigned kind, uint64_t a, uint64_t b, uint64_t c, int words)
{
    const uint64_t word[4] = {a, b, c, 0};
    ip_answer_open(&frame_out, kind, ++number);
    for (int i = 0; i < words; ++i) ip_answer_word(&frame_out, word[i]);
    ip_answer_close(&frame_out);
}
#endif
/** Hear the answer to what give() has begun. Whatever cannot move yet waits for the next interrupt.
 * @param units to wait.
 * @return 0: there was none. */
static int answered(uint64_t units)
{
    const uint64_t begin = ask(IpAskClock);
    while (!heard.whole) {
        const int more = moved();
        if (ask(IpAskClock) - begin > units) return heard.whole;
        if (!more) ticks(1);
    }
    return 1;
}
static void talk(uint32_t hurt)
{
    give(hurt);
    if (!answered(ms(10000))) fail("ORDERS NO ANSWER");
    if (sf_body(&heard) < 0) fail("ORDERS ANSWER");
}
/** An order that has to be carried out.
 * @param bytes of the answer; -1: any number. */
static void order(IpSerialKind kind, uint64_t a, uint64_t b, uint64_t c, int bytes)
{
    const uint64_t begin = ask(IpAskClock);
    do { /* between two copies the machine has to run for a while */
        frame_order(kind, a, b, c, ip_serial_words(kind));
        talk(0);
    } while (sf_refused(&heard, kind, ip_copy_soon) && ask(IpAskClock) - begin < ms(5000));
    if (heard.byte[0] == IpSerialRefused) fail("ORDERS REFUSED");
    if (heard.byte[0] != (kind | 0x80) || heard.byte[1] != number || (bytes >= 0 && sf_body(&heard) != bytes)) fail("ORDERS ANSWER");
}
/** One that has to be refused.
 * @param name of the stop if it is not. */
static void refused(IpSerialKind kind, uint64_t a, uint64_t b, uint64_t c, const char *why, const char *name)
{
    frame_order(kind, a, b, c, ip_serial_words(kind));
    talk(0);
    if (!sf_refused(&heard, kind, why) || heard.byte[1] != number) fail(name);
}
/** Begin a session. @param kind IpSerialHello or IpSerialResume. */
static void begin_session(IpSerialKind kind)
{
    order(kind, 0, 0, 0, 48);
#if HV_IP_PACKETS /* a window is the serial line's */
    if (sf_word(&heard, 0) != IpSerialVersion || sf_word(&heard, 2) != cpus) fail("ORDERS ANSWER");
#else
    window = (uint32_t)sf_word(&heard, 1);
    if (sf_word(&heard, 0) != IpSerialVersion || window != IpSerialWindow || sf_word(&heard, 2) != cpus) fail("ORDERS ANSWER");
#endif
}
static uint64_t session_on(void) { order(IpSerialState, 0, 0, 0, SfStateBytes); return sf_word(&heard, 0); }

/* ---- the parts ---- */
#if HV_IP_PACKETS
/** State's counts of the packets that were dropped: shape, forged, old. */
static void dropped(uint64_t count[3])
{
    order(IpSerialState, 0, 0, 0, SfStateBytes);
    for (unsigned i = 0; i < 3; ++i) count[i] = sf_word(&heard, 6 + i);
}
static void check_frames(void)
{
    static uint64_t old[IpNetWords];
    uint64_t before[3], after[3], site, id;
    if (session_on()) fail("ORDERS SESSION");
    refused(IpSerialProcessors, 0, 0, 0, "ORDER ALONE", "ORDERS ANSWER");
    begin_session(IpSerialHello);
    frame_order(99, 0, 0, 0, 0);
    talk(0);
    if (!sf_refused(&heard, 99, "ORDER UNKNOWN")) fail("ORDERS ANSWER");
    frame_order(IpSerialArm, process, shared(SfProgramAt), 0, 2);
    talk(0);
    if (!sf_refused(&heard, IpSerialArm, "ORDER LENGTH")) fail("ORDERS ANSWER");
    if (session_on() != 1 || sf_word(&heard, 2) != 2) fail("ORDERS ANSWER");
    dropped(before);
    /* Longer than any order: nobody answers. */
    frame_order(IpSerialArm, process, shared(SfProgramAt), 0, 4);
    give(0);
    if (answered(ms(500))) fail("ORDERS ANSWER");
    /* One bit of the address is wrong, and the HMAC is that of the right one. */
    frame_order(IpSerialArm, process, shared(SfProgramAt), 0, 3);
    give(IpLinkHead + 16);
    if (answered(ms(500))) stop("FIXTURE LINK FORGED");
    for (unsigned s = 0; s < IpDebugPlain; ++s) {
        order(IpSerialSite, s, 0, 0, (int)(8 * (5 + 6 * cpus)));
        if (sf_word(&heard, 1) || sf_word(&heard, 2)) stop("FIXTURE LINK FORGED");
    }
    /* A good one, and again when the site is down: it is from before. */
    order(IpSerialArm, process, shared(SfProgramAt), 0, 16);
    site = sf_word(&heard, 0);
    __movsq((unsigned long long *)old, (const unsigned long long *)packet, IpNetWords);
    const uint32_t bytes = packet_bytes;
    order(IpSerialDisarm, site, 0, 0, 16);
    __movsq((unsigned long long *)packet, (const unsigned long long *)old, IpNetWords);
    packet_bytes = bytes;
    give(0);
    if (answered(ms(500))) stop("FIXTURE LINK OLD");
    refused(IpSerialDisarm, site, 0, 0, "SITE NOT ARMED", "FIXTURE LINK OLD");
    dropped(after);
    for (unsigned i = 0; i < 3; ++i) if (after[i] != before[i] + 1) fail("ORDERS ANSWER");
    /* The answer was lost, and the PC repeats the order: the same answer, and one site, not two. */
    order(IpSerialArm, process, shared(SfProgramAt), 0, 16);
    site = sf_word(&heard, 0); id = sf_word(&heard, 1);
    talk(0);
    if (heard.byte[0] != (IpSerialArm | 0x80) || sf_word(&heard, 0) != site || sf_word(&heard, 1) != id) fail("ORDERS SITE");
    refused(IpSerialArm, process, shared(SfProgramAt), 0, "SITE TWICE", "ORDERS SITE");
    order(IpSerialDisarm, site, 0, 0, 16);
    refused(IpSerialSite, IpDebugPlain, 0, 0, "SITE NUMBER", "ORDERS SITE");
    passed("PACKETS");
}
#else
static void check_frames(void)
{
    uint64_t site, id;
    if (session_on()) fail("ORDERS SESSION");
    refused(IpSerialProcessors, 0, 0, 0, "ORDER ALONE", "ORDERS ANSWER");
    begin_session(IpSerialHello);
    /* Bit 1 of the address of the site, whose bits 5:0 are byte 17 of the line. */
    frame_order(IpSerialArm, process, shared(SfProgramAt), 0, 3);
    talk(17);
    if (!sf_refused(&heard, 0, "ORDER DAMAGED") || heard.byte[1]) fail("ORDER DAMAGED");
    frame_order(99, 0, 0, 0, 0);
    talk(0);
    if (!sf_refused(&heard, 99, "ORDER UNKNOWN")) fail("ORDERS ANSWER");
    frame_order(IpSerialArm, process, shared(SfProgramAt), 0, 2);
    talk(0);
    if (!sf_refused(&heard, IpSerialArm, "ORDER LENGTH")) fail("ORDERS ANSWER");
    frame_order(IpSerialArm, process, shared(SfProgramAt), 0, 4);
    talk(0);
    if (!sf_refused(&heard, 0, "ORDER TOO LONG")) fail("ORDERS ANSWER");
    /* None of them has changed anything. */
    for (unsigned s = 0; s < IpDebugPlain; ++s) {
        order(IpSerialSite, s, 0, 0, (int)(8 * (5 + 6 * cpus)));
        if (sf_word(&heard, 1) || sf_word(&heard, 2)) fail("ORDERS SITE");
    }
    if (session_on() != 1 || sf_word(&heard, 2) != 4) fail("ORDERS ANSWER");
    /* Looks, bytes, and frames that have begun. */
    if (!sf_word(&heard, 4) || sf_word(&heard, 7) <= sf_word(&heard, 8) || !sf_word(&heard, 8)) fail("ORDERS ANSWER");
    /* The answer was lost, and the PC repeats the order: one site, not two. */
    order(IpSerialArm, process, shared(SfProgramAt), 0, 16);
    site = sf_word(&heard, 0); id = sf_word(&heard, 1);
    talk(0);
    if (heard.byte[0] != (IpSerialArm | 0x80) || sf_word(&heard, 0) != site || sf_word(&heard, 1) != id) fail("ORDERS SITE");
    refused(IpSerialArm, process, shared(SfProgramAt), 0, "SITE TWICE", "ORDERS SITE");
    order(IpSerialDisarm, site, 0, 0, 16);
    refused(IpSerialDisarm, site, 0, 0, "SITE NOT ARMED", "ORDERS SITE");
    refused(IpSerialSite, IpDebugPlain, 0, 0, "SITE NUMBER", "ORDERS SITE");
    passed("FRAMES");
}
#endif

/** A session in which nothing moves: few exits look at the port, and an order is heard in time all the same. */
static void check_looks(void)
{
    uint64_t longest = 0;
    order(IpSerialState, 0, 0, 0, SfStateBytes);
    const uint64_t exits_before = sf_word(&heard, 3), looks_before = sf_word(&heard, 4);
    ticks_for(ms(SfLooksMs), 100);
    order(IpSerialState, 0, 0, 0, SfStateBytes);
    const uint64_t listened = sf_word(&heard, 3) - exits_before, looks = sf_word(&heard, 4) - looks_before;
    const char *why = sf_looks(looks, listened);
    unsigned tries = 0;
    for (; !why && tries < SfLates; ++tries) {
        ticks_for(ms(SfSilentMs), 1);
        frame_order(IpSerialState, 0, 0, 0, 0);
        give(0);
        while (moved()) {} /* all of it fits into the window, and no call of this guest makes the hypervisor look */
        const uint64_t given = ask(IpAskClock);
        /* The last look was before `given`. So an interrupt that begins 1 ms behind it exits when the next one is due. */
        for (uint64_t from = given; !why && !heard.taken && !heard.whole; from = ask(IpAskClock)) {
            ticks(1);
            (void)moved();
            if (from - given > ms(1) && !heard.taken && !heard.whole) why = "ORDERS TOO LATE";
        }
        const uint64_t late = ask(IpAskClock) - given;
        if (late > longest) longest = late;
        if (!why && !answered(ms(10000))) fail("ORDERS NO ANSWER");
        if (!why && sf_body(&heard) != SfStateBytes) fail("ORDERS ANSWER");
    }
    field("IP:ORDERS:LOOKS=", looks); field(":EXITS=", listened); field(":LATE=", longest);
    field(":TRIES=", tries); ip_say("\r\n");
    if (why) stop(why);
    passed("LOOKS");
}

/** The answer to IpSerialProcessors: words for a processor, behind its first three. */
enum { Out = 3, OutCode, Held, HeldCode, Row };
static void check_processors(const IpFixtureSmp *with)
{
    static uint64_t out[IpSerialBodyMost / (8 * Row)];
    const uint64_t begin = __rdtsc();
    order(IpSerialProcessors, 0, 0, 0, (int)(8 * Row * cpus));
    for (uint32_t i = 0; i < cpus; ++i) {
        int known = 0;
        for (uint32_t n = 0; n < cpus; ++n) known += with->ids[n] == sf_word(&heard, Row * i);
        if (known != 1 || sf_word(&heard, Row * i + 1) != IpSmpGuest || !sf_word(&heard, Row * i + 2)) fail("ORDERS ANSWER");
        /* dl_start() has sent each of the others an INIT, whose exit is a #SX (5Eh, p. 1262), and has started it 10 ms
         * later or more. That is no stretch outside. The code stays in the VMCB, so a stretch would have it. */
        if (sf_word(&heard, Row * i + OutCode) == 0x5e) fail("ORDERS OUTSIDE");
    }
    /* That has begun the longest stretches anew. This order closes the gate: the others, which only spin, leave
     * the guest for its NMI (61h, p. 1262) and for nothing else. A stretch is told when it has ended, so each of
     * them has to have run in the guest again before the next question. */
    order(IpSerialRegisters, 0, 0, 0, 8 * SfRegisterWords);
    run_all(1);
    order(IpSerialProcessors, 0, 0, 0, (int)(8 * Row * cpus));
    const uint64_t most = __rdtsc() - begin;
    for (uint32_t i = 0; i < cpus; ++i) {
        const uint64_t held = sf_word(&heard, Row * i + Held);
        out[i] = sf_word(&heard, Row * i + Out);
        if (!out[i] || !held || out[i] > most || held > most) fail("ORDERS OUTSIDE");
        if (i && (held > out[i] || sf_word(&heard, Row * i + OutCode) != 0x61 || sf_word(&heard, Row * i + HeldCode) != 0x61))
            fail("ORDERS OUTSIDE");
    }
    order(IpSerialProcessors, 0, 0, 0, (int)(8 * Row * cpus));
    for (uint32_t i = 1; i < cpus; ++i) if (sf_word(&heard, Row * i + Out) == out[i]) fail("ORDERS OUTSIDE");
    /* Between these two questions nobody has closed the gate, so processor 0 had no window: its `held` ends at an entry. */
    if (!sf_word(&heard, Held)) fail("ORDERS OUTSIDE");
    /* Each processor has tables of its own, and all of them are found. */
    uint64_t found = 0;
    for (uint32_t i = 0; i < cpus; ++i) {
        order(IpSerialRegisters, i, 0, 0, 8 * SfRegisterWords);
        if (sf_word(&heard, 2) || sf_word(&heard, SfCr3) != process) fail("ORDERS REGISTERS");
        for (uint32_t n = 0; n < cpus; ++n) if (sf_word(&heard, SfGdtBase) == (uint64_t)cpu_of(n)->head.gdt) found |= UINT64_C(1) << n;
        /* This one waits in sf_idle(), with RBX (3 behind the first three words) as dl_go() has set it. */
        if (!i && (sf_word(&heard, 6) != (uint64_t)cpu_of(0) || sf_word(&heard, 19) - shared(SfIdleAt) >= SfIdleBytes)) fail("ORDERS REGISTERS");
    }
    if (found != (UINT64_C(1) << cpus) - 1) fail("ORDERS REGISTERS");
    refused(IpSerialRegisters, cpus, 0, 0, "ORDER PROCESSOR", "ORDERS REGISTERS");
    passed("PROCESSORS");
}

static void same_bytes(uint64_t at, int bytes)
{
    const volatile uint8_t *want = (const volatile uint8_t *)at;
    if (sf_body(&heard) != bytes) fail("ORDERS MEMORY");
    for (int i = 0; i < bytes; ++i) if (heard.byte[4 + i] != want[i]) fail("ORDERS MEMORY");
}
static void check_memory(void)
{
    const uint64_t data = shared(SfDataAt), block = ask(IpAskBlock);
    volatile uint64_t *leaf = (volatile uint64_t *)shared(SfLeafAt);
    for (unsigned i = 0; i < 0x1000; ++i) ((volatile uint8_t *)data)[i] = (uint8_t)(i * 7 + (i >> 8));
    /* Its second page is not there, and its third is the first of the hypervisor's. */
    leaf[0] = data | 3;
    leaf[1] = 0;
    leaf[2] = block | 3;
    order(IpSerialPhysical, data, 0x1000, 0, -1);
    same_bytes(data, 0x1000);
    order(IpSerialPhysical, data + 0xff3, 100, 0, -1);
    same_bytes(data + 0xff3, 13);
    order(IpSerialMemory, second, SF_LINEAR + 5, 3, -1);
    same_bytes(data + 5, 3);
    order(IpSerialMemory, second, SF_LINEAR, 0x1000, -1);
    same_bytes(data, 0x1000);
    if (leaf[0] != (data | 3) || leaf[1]) fail("ORDERS MEMORY"); /* no accessed bit */
    refused(IpSerialMemory, second, SF_LINEAR + 0x1000, 8, "MEMORY NOT PRESENT", "ORDERS MEMORY");
    refused(IpSerialMemory, process, SF_LINEAR, 8, "MEMORY NOT PRESENT", "ORDERS MEMORY");
    refused(IpSerialMemory, process, UINT64_C(1) << 47, 8, "MEMORY NOT PLAIN", "ORDERS MEMORY");
    refused(IpSerialPhysical, data, 0, 0, "MEMORY BYTES", "ORDERS MEMORY");
    /* The hypervisor's own: by its address, by a page table that leads there, as a page table. */
    refused(IpSerialPhysical, block, 64, 0, "MEMORY NOT PLAIN", "HIDDEN PAGE READ");
    refused(IpSerialPhysical, block + ask(IpAskBlockBytes) - 8, 8, 0, "MEMORY NOT PLAIN", "HIDDEN PAGE READ");
    refused(IpSerialPhysical, ask(IpAskLow), 64, 0, "MEMORY NOT PLAIN", "HIDDEN PAGE READ");
    refused(IpSerialMemory, second, SF_LINEAR + 0x2000, 64, "MEMORY NOT PLAIN", "HIDDEN PAGE READ");
    refused(IpSerialMemory, block, 0, 64, "MEMORY NOT PLAIN", "HIDDEN PAGE READ");
    /* A device: the page of the APIC. */
    refused(IpSerialPhysical, __readmsr(0x1b) & UINT64_C(0x000ffffffffff000), 4, 0, "MEMORY NOT PLAIN", "ORDERS MEMORY");
    passed("MEMORY");
}

/** A copy of the page that check_memory() has filled, with its two neighbours: nothing, and the hypervisor's. */
static void check_copy(void)
{
#define TOLD(field) sf_word(&heard, offsetof(IpCopyTold, field) / 8)
    enum { Told = 8 * IpCopyWords };
    const uint64_t data = shared(SfDataAt), block = ask(IpAskBlock);
    IpCopyRecord r[2];
    order(IpSerialPartNow, 0, 0, 0, Told);
    if (TOLD(end) != IpCopyNever) fail("ORDERS COPY");
    refused(IpSerialPart, second, SF_LINEAR + 1, SF_LINEAR + 0x1000, "COPY RANGE", "ORDERS COPY");
    refused(IpSerialPart, 0, 0, 0, "COPY ROOT", "ORDERS COPY");
    refused(IpSerialFrames, data, 0, 0, "COPY RANGE", "ORDERS COPY");
    for (unsigned n = 1; n <= 2; ++n) {
        order(IpSerialPart, second, SF_LINEAR, SF_LINEAR + 0x3000, Told);
        if (TOLD(number) != n || TOLD(end) != IpCopyDone || TOLD(process) != second || TOLD(records) != 2 || TOLD(kept) != 1 ||
            TOLD(refused) != 1 || TOLD(moved) != (n == 1 ? ~UINT64_C(0) : 0)) fail("ORDERS COPY");
    }
    order(IpSerialPartList, 2, 1, 0, sizeof r);
    __movsb((unsigned char *)r, heard.byte + 4, sizeof r);
    if (r[0].linear != SF_LINEAR || r[0].frame != data || r[0].entry != (data | 3) || r[0].what != IpCopyKept || r[0].copy != 1 ||
        r[1].linear != SF_LINEAR + 0x2000 || r[1].frame != block || r[1].what != IpCopyRefused || r[1].copy) fail("ORDERS COPY");
    order(IpSerialPartList, 2, 2, 0, sizeof r[0]);
    order(IpSerialPartList, 2, 3, 0, 0);
    order(IpSerialPartPage, 2, 1, 0, IpSerialPage);
    same_bytes(data, 0x1000);
    refused(IpSerialPartPage, 2, 2, 0, "COPY NO PAGE", "ORDERS COPY");
    refused(IpSerialPartPage, 1, 1, 0, "COPY ANOTHER", "ORDERS COPY");
    refused(IpSerialPartList, 1, 1, 0, "COPY ANOTHER", "ORDERS COPY");
    order(IpSerialFrames, data, 1, 0, Told);
    if (TOLD(number) != 3 || TOLD(process) || TOLD(kept) != 1) fail("ORDERS COPY");
    order(IpSerialPartPage, 3, 1, 0, IpSerialPage);
    same_bytes(data, 0x1000);
    order(IpSerialFrames, block, 1, 0, Told);
    if (TOLD(kept) || TOLD(refused) != 1) fail("HIDDEN PAGE READ");
    order(IpSerialPartNow, 0, 0, 0, Told);
    if (TOLD(number) != 4) fail("ORDERS COPY");
    passed("COPY");
}

/** The others wait at the gate for as long as a copy of many pages takes, with a window in each round: `out` has all of
 * the wait, and `held` only its longest part without a window. A machine beneath this one can take a processor away in
 * such a part, so there are several tries, and each processor has to show it in one of them. */
static void check_waits(void)
{
    const uint64_t pages = (uint64_t)(SgRegions - 1) * SgRegionBytes >> 12, all = (UINT64_C(1) << cpus) - 2;
    uint64_t shown = 0;
    if (cpus < 2) return;
    order(IpSerialProcessors, 0, 0, 0, (int)(8 * Row * cpus)); /* begins them anew */
    for (unsigned n = 1; n <= SfWaits && shown != all; ++n) {
        order(IpSerialFrames, sg_region_at(base, cpus, 1), pages, 0, 8 * IpCopyWords);
        const uint64_t shut = TOLD(hold) - TOLD(closing); /* all were out for so long at least */
        uint64_t least = ~UINT64_C(0), most = 0;
        run_all(1); /* a wait is told when it has ended */
        order(IpSerialProcessors, 0, 0, 0, (int)(8 * Row * cpus));
        for (uint32_t i = 1; i < cpus; ++i) {
            const uint64_t out = sf_word(&heard, Row * i + Out), held = sf_word(&heard, Row * i + Held);
            if (out < shut) fail("ORDERS OUTSIDE");
            if (held < out / 2) shown |= UINT64_C(1) << i;
            if (out < least) least = out;
            if (held > most) most = held;
        }
        field("IP:ORDERS:WAIT:TRY=", n); field(":SHUT=", shut); field(":OUT=", least); field(":HELD=", most);
        field(":SHOWN=", shown); ip_say("\r\n");
    }
    if (shown != all) fail("ORDERS OUTSIDE");
    passed("WAITS");
}
#undef TOLD

static void check_processes(void)
{
    SfCpu *me = cpu_of(0);
    me->user = 1;
    me->again = 1;
    apic_write(0x380, 20000);
    __writecr3(second);
    for (const uint64_t begin = ask(IpAskClock); ask(IpAskClock) - begin < ms(SfUserMs);) run(me, SfUserPasses);
    __writecr3(process);
    me->user = me->again = 0;
    /* The others are at CPL 3 in the first process while the list is asked for. */
    for (uint32_t i = 1; i < cpus; ++i) {
        SfCpu *c = cpu_of(i);
        c->user = 1;
        c->passes = 0;
        c->left = ~UINT64_C(0) >> 1;
        c->go = 1;
        for (const uint64_t begin = ask(IpAskClock); !c->passes;) if (ask(IpAskClock) - begin > ms(1000)) stop("ORDERS STUCK");
    }
    order(IpSerialProcesses, 0, 0, 0, -1);
    int seen = 0;
    for (int i = 0; 8 + 32 * (i + 1) <= sf_body(&heard); ++i) {
        const uint64_t cr3 = sf_word(&heard, 1 + 4 * i), first = sf_word(&heard, 2 + 4 * i), last = sf_word(&heard, 3 + 4 * i);
        if (first - shared(SfProgramAt) >= BpProgramBytes || last - shared(SfProgramAt) >= BpProgramBytes) fail("ORDERS PROCESSES");
        seen |= cr3 == second ? 1 : cr3 == process ? 2 : 4;
    }
    if (seen != (cpus > 1 ? 3 : 1)) fail("ORDERS PROCESSES");
    for (uint32_t i = 1; i < cpus; ++i) {
        SfCpu *c = cpu_of(i);
        /* Its DEC can write over this one, so again. */
        for (const uint64_t begin = ask(IpAskClock); c->go;) {
            c->left = 1;
            if (ask(IpAskClock) - begin > ms(1000)) stop("ORDERS STUCK");
        }
        c->user = 0;
    }
    passed("PROCESSES");
}

/** Take all records. @return how many. @param id 0: whatever they are. */
static uint64_t take_records(uint64_t site, uint64_t id, uint64_t *lost)
{
    IpDebugRecord r;
    for (uint64_t n = 0;; ++n) {
        order(IpSerialRecord, 0, 0, 0, -1);
        *lost = sf_word(&heard, 0);
        if (sf_body(&heard) == SfRecordAt) return n;
        if (sf_body(&heard) != SfRecordAt + sizeof r) fail("ORDERS RECORD");
        __movsb((unsigned char *)&r, heard.byte + 4 + SfRecordAt, sizeof r);
        if (id && (r.rip != shared(SfProgramAt) || r.cr3 != process || r.cpl || r.site != site || (uint64_t)r.id != id ||
                   r.cpu >= cpus || r.words != IpDebugWords || !(r.state & IpDebugWhole))) fail("ORDERS RECORD");
    }
}
/** What the last answer to Record says of a site. */
static IpDebugDown told(uint64_t site) { return (IpDebugDown)(sf_word(&heard, 1) >> 8 * site & 0xff); }
/** Ask for a site, and compare it. @return hits of all processors. */
static uint64_t site_state(uint64_t site, uint64_t id, IpDebugDown down)
{
    uint64_t hits = 0;
    order(IpSerialSite, site, 0, 0, (int)(8 * (5 + 6 * cpus)));
    if (sf_word(&heard, 0) != down || sf_word(&heard, 1) != id || sf_word(&heard, 2) != process ||
        sf_word(&heard, 3) != shared(SfProgramAt) || sf_word(&heard, 4)) fail("ORDERS SITE");
    for (uint32_t i = 0; i < cpus; ++i) {
        if (sf_word(&heard, 5 + 6 * i) != (down == IpDebugUp) || sf_word(&heard, 8 + 6 * i)) fail("ORDERS SITE");
        hits += sf_word(&heard, 6 + 6 * i);
    }
    return hits;
}
static void check_sites(void)
{
    uint64_t lost, before, site, id;
    order(IpSerialRecord, 0, 0, 0, SfRecordAt);
    before = sf_word(&heard, 0);
    order(IpSerialArm, process, shared(SfProgramAt), 0, 16);
    site = sf_word(&heard, 0); id = sf_word(&heard, 1);
    run_all(SfPasses);
    for (uint32_t i = 0; i < cpus; ++i) if (cpu_of(i)->passes != SfPasses) fail("ORDERS SITE");
    if (site_state(site, id, IpDebugUp) != (uint64_t)SfPasses * cpus) fail("ORDERS SITE");
    const uint64_t records = take_records(site, id, &lost);
    if (records + lost - before != (uint64_t)SfPasses * cpus || told(site) != IpDebugUp) fail("ORDERS RECORD");
    passed("SITE");

    /* Nothing but hits, with the same registers: the site is paused, and the program goes on. */
    run_all(0x1000);
    refused(IpSerialAgain, site, 0, 0, "SITE NOT PAUSED", "ORDERS PAUSE");
    cpu_of(0)->passes = 0;
    run(cpu_of(0), SfRepeats);
    if (cpu_of(0)->passes != SfRepeats) fail("ORDERS PAUSE");
    const uint64_t hits = site_state(site, id, IpDebugDownRepeated);
    if (hits < IpDebugSameMost || hits >= SfRepeats + (uint64_t)(SfPasses + 0x1000) * cpus) fail("ORDERS PAUSE");
    (void)take_records(site, 0, &lost);
    if (told(site) != IpDebugDownRepeated) fail("ORDERS PAUSE");
    order(IpSerialAgain, site, 0, 0, 16);
    if (sf_word(&heard, 0) != site || sf_word(&heard, 1) == id) fail("ORDERS PAUSE");
    id = sf_word(&heard, 1);
    run_all(SfPasses);
    if (site_state(site, id, IpDebugUp) != (uint64_t)SfPasses * cpus) fail("ORDERS PAUSE");
    (void)take_records(site, id, &lost);
    if (told(site) != IpDebugUp) fail("ORDERS PAUSE");
    order(IpSerialDisarm, site, 0, 0, 16);
    run_all(SfPasses);
    if (site_state(site, id, IpDebugDownOrder) != (uint64_t)SfPasses * cpus) fail("ORDERS SITE");
    passed("PAUSE");
}

/** Begin a watch of the second process, with a site for its root only. @return the ID of the watch. */
static uint64_t begin_watch(uint64_t *site, uint64_t *id)
{
    order(IpSerialWatch, second, 0, 0, 8);
    const uint64_t watch = sf_word(&heard, 0);
    order(IpSerialArm, second, shared(SfProgramAt), IpSerialView, 16);
    *site = sf_word(&heard, 0);
    *id = sf_word(&heard, 1);
    return watch;
}
/** Ask for the watch, and compare it. Only this processor has ever been in the second process.
 * @param now    1: it is in the root of that process.
 * @param in,out its changes of the root since the watch began. */
static void watch_state(uint64_t watch, IpViewOver over, uint64_t now, uint64_t in, uint64_t out)
{
    order(IpSerialWatching, 0, 0, 0, (int)(8 * (5 + (1 + IpViewTold) * cpus)));
    if (sf_word(&heard, 0) != watch || sf_word(&heard, 1) != (uint64_t)over || sf_word(&heard, 3) || !sf_word(&heard, 4) ||
        sf_word(&heard, 2) != (over == IpViewOn ? second : 0)) fail("ORDERS WATCH");
    for (uint32_t i = 0; i < cpus; ++i) for (unsigned n = 0; n <= IpViewTold; ++n) {
        const uint64_t want = i ? 0 : n == 0 ? now : n == 1 ? in : n == 5 ? out : 0;
        if (sf_word(&heard, 5 + (1 + IpViewTold) * i + n) != want) fail("ORDERS WATCH");
    }
}
/** Ask for the site of begin_watch(). A processor has a register for it only while it is in that root. */
static void watched_site(uint64_t site, uint64_t id, IpDebugDown down, uint64_t held, uint64_t hits)
{
    order(IpSerialSite, site, 0, 0, (int)(8 * (5 + 6 * cpus)));
    if (sf_word(&heard, 0) != down || sf_word(&heard, 1) != id || sf_word(&heard, 2) != second ||
        sf_word(&heard, 3) != shared(SfProgramAt) || sf_word(&heard, 4) != IpSerialView) fail("ORDERS WATCH");
    for (uint32_t i = 0; i < cpus; ++i)
        if (sf_word(&heard, 5 + 6 * i) != (i ? 0 : held) || sf_word(&heard, 6 + 6 * i) != (i ? 0 : hits) ||
            sf_word(&heard, 8 + 6 * i)) fail("ORDERS WATCH");
}
static void check_watch(void)
{
    const uint64_t cr4 = __readcr4(), program = shared(SfProgramAt);
    uint64_t site, id, watch;
    IpDebugRecord r;
    __writecr4(cr4 & ~UINT64_C(0x80)); /* PGE: a global translation needs no walk, and so no other root */
    refused(IpSerialUnwatch, 0, 0, 0, "VIEW NONE", "ORDERS WATCH");
    refused(IpSerialArm, second, program, IpSerialView, "SITE NOT WATCHED", "ORDERS WATCH");
    refused(IpSerialWatch, 0, 0, 0, "VIEW ADDRESS", "ORDERS WATCH");
    refused(IpSerialWatch, second + 1, 0, 0, "VIEW ADDRESS", "ORDERS WATCH");
    refused(IpSerialWatch, second, second, 0, "VIEW ADDRESS", "ORDERS WATCH");
    refused(IpSerialWatch, ask(IpAskBlock), 0, 0, "VIEW PAGE", "ORDERS WATCH");
    refused(IpSerialWatch, __readmsr(0x1b) & UINT64_C(0x000ffffffffff000), 0, 0, "VIEW PAGE", "ORDERS WATCH"); /* the APIC's */

    watch = begin_watch(&site, &id);
    refused(IpSerialWatch, process, 0, 0, "VIEW TWICE", "ORDERS WATCH");
    refused(IpSerialArm, process, program, IpSerialView, "SITE NOT WATCHED", "ORDERS WATCH");
    watch_state(watch, IpViewOn, 0, 0, 0);
    run_all(SfPasses); /* the same address in the other process */
    watched_site(site, id, IpDebugUp, 0, 0);
    __writecr3(second);
    run(cpu_of(0), SfPasses);
    watch_state(watch, IpViewOn, 1, 1, 0);
    watched_site(site, id, IpDebugUp, 1, SfPasses);
    __writecr3(process);
    watch_state(watch, IpViewOn, 0, 1, 1);
    watched_site(site, id, IpDebugUp, 0, SfPasses);
    for (unsigned n = 0; n < SfPasses; ++n) {
        order(IpSerialRecord, 0, 0, 0, SfRecordAt + sizeof r);
        __movsb((unsigned char *)&r, heard.byte + 4 + SfRecordAt, sizeof r);
        if (r.rip != program || r.cr3 != second || r.cpl || r.site != site || (uint64_t)r.id != id) fail("ORDERS RECORD");
    }
    order(IpSerialUnwatch, 0, 0, 0, 8);
    if (sf_word(&heard, 0) != watch) fail("ORDERS WATCH");
    watch_state(watch, IpViewOverOrder, 0, 1, 1);
    watched_site(site, id, IpDebugDownView, 0, SfPasses);
    order(IpSerialRecord, 0, 0, 0, SfRecordAt); /* no more than the passes of the second process */
    if (told(site) != IpDebugDownView) fail("ORDERS WATCH");
    passed("WATCH");

    /* It ends as the sites do: at a Hello in the middle, and with the session unless Bye keeps it. */
    watch = begin_watch(&site, &id);
    begin_session(IpSerialHello);
    watch_state(watch, IpViewOverSession, 0, 0, 0);
    watched_site(site, id, IpDebugDownSession, 0, 0);
    watch = begin_watch(&site, &id);
    order(IpSerialBye, IpSerialKeep, 0, 0, 0);
    if (session_on()) fail("ORDERS SESSION");
    __writecr3(second);
    run(cpu_of(0), SfPasses);
    __writecr3(process);
    begin_session(IpSerialResume); /* Hello would end it by itself */
    watch_state(watch, IpViewOn, 0, 1, 1);
    watched_site(site, id, IpDebugUp, 0, SfPasses);
    order(IpSerialBye, 0, 0, 0, 0);
    if (session_on()) fail("ORDERS SESSION");
    begin_session(IpSerialResume);
    watch_state(watch, IpViewOverSession, 0, 1, 1);
    watched_site(site, id, IpDebugDownSession, 0, SfPasses);
    __writecr4(cr4);
    passed("WATCH END");
}

/** Ask for the tracking, and compare it. Pages of the fixture run in the second process as well, but at
 * CPL 0, so they have no records.
 * @param runs of the program that were caught. */
static void track_state(uint64_t id, IpTrackOver over, IpTrackKeep keep, uint64_t runs)
{
    IpTrackSeen seen;
    order(IpSerialTracking, 0, 0, 0, 8 * 6 + sizeof seen);
    if (sf_word(&heard, 0) != id || sf_word(&heard, 1) != (over == IpTrackOn) || sf_word(&heard, 2) != (uint64_t)over ||
        sf_word(&heard, 3) != (uint64_t)keep || !sf_word(&heard, 4)) fail("ORDERS TRACK");
    __movsb((unsigned char *)&seen, heard.byte + 4 + 8 * 6, sizeof seen);
    if (seen.records != runs || seen.copies != runs || seen.first != (runs != 0) || seen.again != (runs ? runs - 1 : 0) ||
        (runs && seen.outside < runs - 1) || seen.full || seen.skipped) fail("ORDERS TRACK");
}
/** The first process writes into the page of the program, and the second one runs it at CPL 3. The orders
 * are sent from the first one only: sf_idle() lies in the same page and runs at CPL 0. */
static void write_and_run(uint64_t mark)
{
    SfCpu *me = cpu_of(0);
    *(volatile uint64_t *)shared(SfMarkAt) = mark;
    me->user = 1;
    __writecr3(second);
    run(me, 1);
    __writecr3(process);
    me->user = 0;
}
static void check_track(void)
{
    enum { Runs = 3 };
    const uint64_t cr4 = __readcr4(), program = shared(SfProgramAt);
    IpTrackRecord r;
    __writecr4(cr4 & ~UINT64_C(0x80)); /* PGE, as in check_watch() */
    refused(IpSerialTrack, IpTrackKeepFirst, 0, 0, "TRACK NO WATCH", "ORDERS TRACK");
    refused(IpSerialUntrack, 0, 0, 0, "TRACK NONE", "ORDERS TRACK");
    order(IpSerialWatch, second, 0, 0, 8);
    refused(IpSerialTrack, 0, 0, 0, "TRACK KEEP", "ORDERS TRACK");
    refused(IpSerialTrack, IpTrackKeepLast + 1, 0, 0, "TRACK KEEP", "ORDERS TRACK");
    order(IpSerialTrack, IpTrackKeepFirst, 0, 0, 8);
    const uint64_t id = sf_word(&heard, 0);
    refused(IpSerialTrack, IpTrackKeepFirst, 0, 0, "TRACK TWICE", "ORDERS TRACK");
    order(IpSerialCaught, 0, 0, 0, 8);
    for (unsigned n = 1; n <= Runs; ++n) write_and_run(n);
    track_state(id, IpTrackOn, IpTrackKeepFirst, Runs);

    order(IpSerialCaught, Runs, 0, 0, 8 + sizeof r); /* the last one only */
    order(IpSerialCaught, Runs + 1, 0, 0, 8);
    order(IpSerialCaught, 0, 0, 0, 8 + Runs * sizeof r);
    if (sf_word(&heard, 0) != id) fail("ORDERS TRACK");
    for (unsigned n = 1; n <= Runs; ++n) {
        __movsb((unsigned char *)&r, heard.byte + 4 + 8 + (n - 1) * sizeof r, sizeof r);
        if (r.number != n || r.copy != n || r.stored != IpTrackKept || r.why != (n == 1 ? IpTrackFirst : IpTrackAgain) ||
            r.process != second || r.linear != program || r.frame != program || r.rip != program || r.cpl != 3 || r.cpu)
            fail("ORDERS TRACK");
    }
    /* The whole page, as it was at that run: the mark is the only difference to now. */
    for (unsigned n = 1; n <= Runs; ++n) {
        order(IpSerialCopy, n, 0, 0, IpSerialPage);
        for (unsigned i = 0; i < IpSerialPage / 8; ++i)
            if (sf_word(&heard, i) != (8 * i == SfMarkAt ? n : ((volatile uint64_t *)program)[i])) fail("ORDERS TRACK");
    }
    refused(IpSerialCopy, 0, 0, 0, "TRACK NO COPY", "ORDERS TRACK");
    refused(IpSerialCopy, Runs + 1, 0, 0, "TRACK NO COPY", "ORDERS TRACK");
    order(IpSerialOpened, 0, 0, 0, -1);
    if (sf_word(&heard, 0) || (sf_body(&heard) - 8) % (int)sizeof(IpTrackFrame)) fail("ORDERS TRACK");

    /* Behind the end a run leaves nothing, and what was caught is still there. */
    order(IpSerialUntrack, 0, 0, 0, 8);
    if (sf_word(&heard, 0) != id) fail("ORDERS TRACK");
    write_and_run(Runs + 1);
    track_state(id, IpTrackOverOrder, IpTrackKeepFirst, Runs);
    order(IpSerialCaught, 0, 0, 0, 8 + Runs * sizeof r);

    /* A new one begins with nothing, and ends with the watch, as the PC begins anew. */
    order(IpSerialTrack, IpTrackKeepLast, 0, 0, 8);
    if (sf_word(&heard, 0) != id + 1) fail("ORDERS TRACK");
    order(IpSerialCaught, 0, 0, 0, 8);
    write_and_run(1);
    begin_session(IpSerialHello);
    track_state(id + 1, IpTrackOverWatch, IpTrackKeepLast, 1);
    __writecr4(cr4);
    passed("TRACK");
}

/** Behind the end of a session: nobody has one, and its site is down for that reason.
 * @param hits that it had before. */
static void session_over(uint64_t site, uint64_t id, uint64_t hits)
{
    if (session_on()) fail("ORDERS SESSION");
    run_all(SfPasses);
    begin_session(IpSerialHello);
    if (site_state(site, id, IpDebugDownSession) != hits) fail("ORDERS SESSION");
}
/** @return the exits in silence. */
static uint64_t check_end(void)
{
    const uint64_t all = (uint64_t)SfPasses * cpus;
    uint64_t lost;
    order(IpSerialArm, process, shared(SfProgramAt), 0, 16);
    uint64_t site = sf_word(&heard, 0), id = sf_word(&heard, 1);
    /* The PC begins anew in the middle: neither the site nor the records of before are there. */
    run_all(SfPasses);
    begin_session(IpSerialHello);
    if (site_state(site, id, IpDebugDownSession) != all) fail("ORDERS SESSION");
    order(IpSerialRecord, 0, 0, 0, SfRecordAt);
    order(IpSerialArm, process, shared(SfProgramAt), 0, 16);
    site = sf_word(&heard, 0); id = sf_word(&heard, 1);
    order(IpSerialBye, 0, 0, 0, 0);
    session_over(site, id, 0);
    order(IpSerialArm, process, shared(SfProgramAt), 0, 16);
    site = sf_word(&heard, 0); id = sf_word(&heard, 1);
    ticks_for(IP_SERIAL_QUIET + ms(2000), 100); /* the PC says nothing more */
    session_over(site, id, 0);
    passed("END");

    /* A site that is kept hits while nobody is there, and a knock without Hello leaves it alone. */
    order(IpSerialRecord, 0, 0, 0, SfRecordAt);
    const uint64_t before = sf_word(&heard, 0);
    order(IpSerialArm, process, shared(SfProgramAt), 0, 16);
    site = sf_word(&heard, 0); id = sf_word(&heard, 1);
    order(IpSerialBye, IpSerialKeep, 0, 0, 0);
#if !HV_IP_PACKETS /* packets have no knock */
    (void)ip_call(IpCallPort, IpSerialBegin, 1, 0, 0);
    ticks_for(IP_SERIAL_KNOCK + ms(2000), 100);
    (void)ip_call(IpCallPort, 0, 0, 0, 0);
#endif
    run_all(SfPasses);
    if (session_on()) fail("ORDERS SESSION");
    begin_session(IpSerialResume);
    if (site_state(site, id, IpDebugUp) != all) fail("ORDERS SESSION");
    if (take_records(site, id, &lost) + lost - before != all) fail("ORDERS RECORD");
    passed("KEPT");

    /* Silence. The knock comes at an exit of the port's call, and without Hello it changes nothing. */
    order(IpSerialBye, IpSerialSilence, 0, 0, 0);
    const uint64_t silent = exits();
#if HV_IP_PACKETS /* State without a session changes nothing either */
    if (session_on()) fail("ORDERS SESSION");
#else
    (void)ip_call(IpCallPort, IpSerialBegin, 1, 0, 0);
    ticks_for(IP_SERIAL_KNOCK + ms(2000), 100);
    (void)ip_call(IpCallPort, 0, 0, 0, 0);
#endif
    if (exits()) stop("ORDERS EXITS");
    session_over(site, id, all);
    order(IpSerialBye, 0, 0, 0, 0);
    if (!exits()) stop("ORDERS NOT LISTENED");
    passed("SILENCE");
    return silent;
}

void ip_fixture_serial(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low))
{
    uint8_t gdtr[16], idtr[16];
    base = with->memory;
    cpus = with->cpus;
    if (dl_block(base, cpus + 1) > with->memory + with->memory_bytes) stop("ORDERS ROOM");
    __stosq((unsigned long long *)shared(0), 0, DlCpuBytes / 8);
    bp_program((uint8_t *)shared(SfProgramAt), offsetof(SfCpu, passes), offsetof(SfCpu, left), 0);
    sf_idle((uint8_t *)shared(SfIdleAt), offsetof(SfCpu, wait));
    dl_prepare(&cpu_of(0)->head, 0);
    dl_user_pages(shared(0), (uint64_t)(cpus + 1) * DlCpuBytes);
    process = __readcr3();
    second = shared(SfRootAt);
    __movsq((unsigned long long *)second, (const unsigned long long *)(process & IP_CR3_BASE), 512);
    ((volatile uint64_t *)second)[SF_LINEAR >> 39 & 511] = shared(SfTablesAt) | 3;
    *(volatile uint64_t *)shared(SfTablesAt) = shared(SfTablesAt + 0x1000) | 3;
    *(volatile uint64_t *)shared(SfTablesAt + 0x1000) = shared(SfLeafAt) | 3;
    dl_start(with, send, "ORDERS NOT STARTED");
    _sgdt(gdtr);
    __sidt(idtr);
    sg_load(cpu_of(0)->head.gdtr, cpu_of(0)->head.idtr, IpSelTss);
    apic_write(0xf0, 0x100 | SgSpurious);
    apic_write(0x3e0, 0xb);
    apic_write(0x320, DlVector);

    const uint64_t listening = exits();
    check_frames();
    const uint64_t in_session = exits();
    check_looks();
    check_processors(with);
    check_memory();
    check_copy();
    check_waits();
    check_processes();
    check_sites();
    check_watch();
    check_track();
    order(IpSerialState, 0, 0, 0, SfStateBytes);
    const uint64_t listened = sf_word(&heard, 3), silent = check_end();
    field("IP:ORDERS:EXITS:SILENT=", silent); field(":LISTENING=", listening); field(":SESSION=", in_session);
    field(":TICKS=", SfTicks); field(":LISTENED=", listened); ip_say("\r\n");
    const char *why = sf_exits(silent, listening, in_session);
    if (why) stop(why);
#if HV_IP_PACKETS
    field("IP:ORDERS:LOG:BYTES=", pc.text); field(":GAPS=", pc.gaps); ip_say("\r\n");
    if (!pc.begins) stop("ORDERS LOG");
#endif
    apic_write(0x320, 0x10000 | DlVector);
    sg_load(gdtr, idtr, 0);
}
