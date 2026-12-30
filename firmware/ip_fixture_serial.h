/** @file The guest that shows what ip_order.h and ip_serial.h promise. It is the PC at the other end of
 * the line as well: IpCallPort hands bytes over in the place of the UART, whose own registers
 * lab/tests/ip_log_test.c has. While the hypervisor listens it does not look at the exits of these
 * calls, so every byte moves at an exit that ip_listen.h has made. In silence they are the exits that
 * come anyway.
 *
 * This header has the parts without a machine: the program that waits, the PC's ear and the verdict on
 * the exits.
 * Host tests: lab/tests/ip_fixture_serial_test.c, and lab/tests/ip_fixture_serial_run_test.c for the count of the
 * looks and the orders into a silent line, with fast and slow timers.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_FIXTURE_SERIAL_H
#define HV_IP_FIXTURE_SERIAL_H
#include "ip_debug.h"
#include "ip_fixture_breakpoint.h" /* bp_program() */
#include "ip_order.h"

/** Run everything, also on a single processor. Called as ip_fixture_delivery() is, and leaves the
 * machine as that does. Lines:
 *
 *   IP:ORDERS:<part>            that part has passed
 *   IP:ORDERS:EXITS:SILENT=:LISTENING=:SESSION=:TICKS=:LISTENED=
 *                               exits of processor 0 in SfTicks interrupts of its timer: in silence, before
 *                               anybody has knocked, and in a session
 *   IP:ORDERS:LOOKS=:EXITS=:LATE=:TRIES=
 *                               looks at the port in a session without orders, and the exits of the listening in the
 *                               same time; then the longest time, in units of 100 ns, that an order into a silent
 *                               line waited for the hypervisor in so many tries
 *   IP:ORDERS:WAIT:TRY=:SHUT=:OUT=:HELD=:SHOWN=
 *                               with several processors: ticks for which the gate was closed for a copy, the shortest
 *                               `out` and the longest `held` of the others beside it (ip_outside.h), and a bit for
 *                               each processor whose `held` was less than half of its `out` in a try up to this one
 *   IP:ORDERS:FAIL:KIND=:GOT=:BYTES=:WORD=[:WHY=]
 *                               the last order and its answer, before a stop; WHY if it was refused
 *
 * Stops: "ORDER DAMAGED" (one with a wrong bit was carried out), "HIDDEN PAGE READ" (memory of the
 * hypervisor came back), "ORDERS EXITS" (one in silence, or more than two for an interrupt else),
 * "ORDERS NOT LISTENED" (none where there have to be some), "ORDERS LOOKS" (more than three quarters of the
 * exits have looked while nothing moved), "ORDERS TOO LATE" (an order into a silent line was not taken at the first
 * interrupt that came 1 ms or more behind it), "ORDERS NO ANSWER", "ORDERS ANSWER"
 * (another one than there should be), "ORDERS REFUSED", "ORDERS MEMORY" (other bytes, or a page table
 * was written), "ORDERS REGISTERS", "ORDERS PROCESSES", "ORDERS SITE", "ORDERS RECORD", "ORDERS PAUSE",
 * "ORDERS OUTSIDE" (the longest stretch of a processor outside the guest is missing, longer than it can have
 * been, of another exit, or not begun anew by the question before; the start of a processor counts as one; or of a
 * wait at the gate `out` is shorter than the wait, or `held` does not end at a window),
 * "ORDERS WATCH" (its state, its sites or its end are not what ip_order.h says),
 * "ORDERS TRACK" (a run of the second process has no record or another one, or its copy other bytes),
 * "ORDERS COPY" (a copy of its memory has other numbers, another list or other bytes),
 * "ORDERS SESSION" (it did not end, or a site was left, or not kept), "ORDERS TRAP", "ORDERS STUCK",
 * "ORDERS NOT STARTED", "ORDERS ROOM", or a name of ip_start_build().
 * @param send one message: the APIC ID and the low half of the ICR. */
void ip_fixture_serial(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low));
/** With HV_IP_PACKETS the orders are packets, by ip_fixture_packets.h and IpCallFrame. Further stops:
 * "ORDERS PACKET" (the hypervisor has sent something that is no packet of its own), "ORDERS LOG" (its text did not
 * begin with its first line), and "FIXTURE LINK FORGED" and "FIXTURE LINK OLD": an order was carried out that
 * nobody with the key has made, or one from before. Further line: IP:ORDERS:LOG:BYTES=:GAPS=.
 *
 * Before it, once: learn the key from the first frame, and prepare the search for it. Stop: "ORDERS NO KEY" (the
 * frame does not have it, or the search does not find it where it is). */
void ip_fixture_key(void);
/** Is the key in this memory, in one of the forms of ip_fixture_packets.h?
 * @param at,bytes readable, whole pages.
 * @return the address; ~0: no. */
uint64_t ip_fixture_key_at(uint64_t at, uint64_t bytes);

enum {
    SfTicks = 50,                         /**< interrupts of one count of exits */
    SfPasses = 16,                        /**< of the program with a site, on each processor */
    SfRepeats = IpDebugSameMost + 2000,   /**< enough for a pause: nothing in a pass changes a register */
    SfUserPasses = 0x10000,               /**< at CPL 3, again and again for SfUserMs */
    SfUserMs = 100,                       /**< many interrupts, whatever the timer's rate */
    SfWaits = 8,                          /**< tries of a wait at the gate */
    SfLates = 8,                          /**< orders into a silent line */
    SfSilentMs = 50,                      /**< silence before each, and one interrupt at most: longer than
                                           *   IP_SERIAL_MOVES. With three interrupts more it has to be shorter than the
                                           *   time between two looks of order-late, 300 ms, or that one can end well:
                                           *   so it holds to 80 ms for an interrupt. That time cannot be much longer:
                                           *   with a timer slower than IP_SERIAL_MOVES each byte of Hello waits for it,
                                           *   and all of them have IP_SERIAL_KNOCK */
    SfLooksMs = 500,                      /**< of the count of looks, and 100 interrupts at least */
    SfAnswerMost = IpSerialFrame + IpSerialBodyMost,
    SfStateBytes = 72,                    /**< of the answer to State */
    SfRecordAt = 16,                      /**< of the answer to Record, before the record */
    SfRegisterWords = 51, SfCr3 = 23, SfGdtBase = 41 /**< of ip_serial_registers() */
};

/* ---- the program that waits ---- */
enum { SfIdleBytes = 17 };
/** again: cli; cmp qword [rbx+wait], 0; jz end; sti; hlt; jmp again; end: int DlEnd. As a system
 * waits: the interrupt shadow behind STI (p. 1019) lets no interrupt in before the HLT. RBX is the block
 * of the processor, from dl_go().
 * @param wait offset in it of the interrupts to come. */
static inline void sf_idle(uint8_t *to, uint32_t wait)
{
    const uint8_t code[SfIdleBytes] = {
        0xfa, 0x48, 0x83, 0xbb, (uint8_t)wait, (uint8_t)(wait >> 8), 0, 0, 0,
        0x74, 4, 0xfb, 0xf4, 0xeb, (uint8_t)-15, 0xcd, DlEnd};
    volatile uint8_t *at = to; /* volatile: no memcpy call without a C runtime */
    for (unsigned i = 0; i < SfIdleBytes; ++i) at[i] = code[i];
}

/* ---- what the PC hears ---- */
/** Zeroed before each order. */
typedef struct {
    uint32_t have, bits, held;
    uint32_t taken;     /**< bytes of the order that the hypervisor has, by its acknowledgements */
    uint8_t in, whole;
    uint8_t byte[SfAnswerMost + 1];
} SfHeard;

static inline void sf_hear(SfHeard *h, uint8_t byte)
{
    if ((byte & 0xf0) == IpSerialTaken) {
        h->taken += (byte - h->taken) & 15;
        return;
    }
    if (byte == IpSerialBegin) {
        h->in = 1;
        h->whole = 0;
        h->have = h->bits = h->held = 0;
        return;
    }
    if (!h->in || byte < 0x80 || byte > IpSerialEnd) return;
    if (byte == IpSerialEnd) {
        h->in = 0;
        h->whole = 1;
        return;
    }
    h->bits |= (uint32_t)(byte & 63) << h->held;
    h->held += 6;
    if (h->held < 8) return;
    if (h->have < sizeof h->byte) h->byte[h->have++] = (uint8_t)h->bits;
    h->bits >>= 8;
    h->held -= 8;
}
/** @return bytes of the body of a whole answer; -1: it is damaged. */
static inline int sf_body(const SfHeard *h)
{
    if (!h->whole || h->have < IpSerialFrame || h->have > SfAnswerMost) return -1;
    const uint32_t body = h->have - IpSerialFrame;
    if (ip_serial_get(h->byte + 2, 2) != body) return -1;
    return ip_serial_get(h->byte + 4 + body, 4) == ip_serial_sum(h->byte, 4 + body) ? (int)body : -1;
}
static inline uint64_t sf_word(const SfHeard *h, unsigned index) { return ip_serial_get(h->byte + 4 + 8 * index, 8); }

/** Is the answer the refusal of this order for this reason? */
static inline int sf_refused(const SfHeard *h, unsigned kind, const char *why)
{
    const int body = sf_body(h);
    int n = 1;
    if (body < 1 || h->byte[0] != IpSerialRefused || h->byte[4] != kind) return 0;
    for (; *why && n < body; ++why, ++n) if (h->byte[4 + n] != (uint8_t)*why) return 0;
    return !*why && n == body;
}

/* ---- the exits ---- */
/** @param silent,listening,session exits in SfTicks interrupts: behind the order of silence, without a
 *        session, in one.
 * @return NULL or the name of a stop. */
static inline const char *sf_exits(uint64_t silent, uint64_t listening, uint64_t session)
{
    /* One step can be left from before, and one can begin behind the last interrupt. */
    const uint64_t most = 2 * SfTicks + 2;
    if (silent || listening > most || session > most) return "ORDERS EXITS";
    return listening && session ? 0 : "ORDERS NOT LISTENED";
}
/** @param looks,exits of the same time in a session, of which the PC was silent for nearly all.
 * @return NULL or the name of a stop. Both exits of an interrupt are close together, so with 1 ms between two looks
 *         at most one of them looks. The quarter above that half is for the exits behind an answer, all of which look.
 *         By a model that is enough from 0.3 ms for an interrupt on. With a faster timer a VM that stands still for
 *         400 ms or more of the count leaves too few other exits, and a good image can stop. The fastest timer that
 *         was seen beneath VMware had 0.53 ms, on the average of 20 s. */
static inline const char *sf_looks(uint64_t looks, uint64_t exits)
{
    if (!looks || !exits) return "ORDERS NOT LISTENED";
    return 4 * looks > 3 * exits ? "ORDERS LOOKS" : 0;
}
#endif
