/** @file Orders by the serial port: what the analyst's PC sends to the in-place hypervisor and what
 * comes back, while Windows runs and knows nothing of it. The frames, the receiver, the rules of a
 * session, and the list of processes. The PC's side is lab/hvorder.py; the port and the work are in
 * ip_serial.h. The orders by VMMCALL (ip_orders.h) are another way to the same sites, for the bench.
 *
 * One line carries the log and the frames. Every byte of a frame has bit 7 set and the log is ASCII,
 * so a line can come between any two bytes of a frame, and each side sorts the bytes one by one:
 *
 *   00h-7Fh  text of the log; from the PC: ignored
 *   80h-BFh  six bits of a frame
 *   C0h      a frame begins. From the PC, behind the end of a session, it is the knock
 *   C1h      it ends
 *   E0h-EFh  from the hypervisor: so many bytes of the frame have arrived, C0h and C1h with them,
 *            modulo 16
 *   others   ignored. FFh above all: a port that does not answer reads so
 *
 * The bits are those of these bytes, the lowest bit of the first byte first, filled up with zeros:
 *
 *   kind (1), number (1), length of the body (2), body, CRC-32 of all before it (4)
 *
 * with the lowest byte first everywhere and the CRC of zlib. An order's body is as many words of
 * eight bytes as IpSerialKind says.
 *
 * The PC sends at most as many bytes ahead of the acknowledgement as the port can keep: 1, or
 * IpSerialWindow once Hello has said that the port has a FIFO. A byte that is lost all the same ends
 * in no acknowledgement or in ORDER DAMAGED, and the PC sends the frame again.
 *
 * An answer has the number of its order. An order with the number of the one before it is not carried
 * out again: the same answer goes out once more. So the PC may repeat whatever it got no answer to.
 *
 *   kind of an answer   body
 *   order | 80h         as IpSerialKind says
 *   FFh                 refused, and nothing has changed: the kind of the order (1), then the reason in
 *                       ASCII. Number and kind are 0 if the frame was damaged: they may be wrong
 *
 * Listening. The hypervisor listens from the start: processor 0 exits at its interrupts (ip_listen.h)
 * and looks at the port. That costs at most two exits for each interrupt of processor 0, all the time,
 * with a session or without one. While written pages are tracked, every processor does the same as long as it is
 * in the watched process (ip_track_listens()).
 *
 * Not every exit looks, for a look reads the port, and that costs time as well: ip_serial_due(). Looks are at
 * least IP_SERIAL_LOOK apart, 1 ms. From the knock on every exit looks for as long as something waits to go out,
 * and for IP_SERIAL_MOVES behind the last byte or packet that came or went: an exchange loses no time. So an order
 * that comes into a silent line is taken at the first exit of processor 0 that is IP_SERIAL_LOOK or more behind the
 * last look. How late that is depends on the guest's interrupts, and on whatever keeps such an exit from the port:
 * the pause behind an order, or the line of another processor. In trial 638, when every exit of a session looked, a
 * Windows above the image that listens was slower in one benchmark than above the one that does not (observed on
 * VMware nested SVM). That the listening is the cause is inferred: the two images differ in more than that.
 *
 * A session. Hello within IP_SERIAL_KNOCK behind the knock begins it. It ends by Bye, or when for
 * IP_SERIAL_QUIET no good order has come and no byte of an answer has gone out: the PC is gone. A PC
 * that has nothing to ask sends State. The time is looked at when the processor exits, so an idle one
 * ends late, at its next interrupt. The listening goes on behind it. Sites go down with the session,
 * unless Bye says IpSerialKeep: then they hit while nobody is there, the ring keeps IpDebugRecords
 * records, and those behind them are counted as lost. Hello begins with nothing, also in the middle of
 * a session: sites go down, and records that nobody has taken are dropped. Resume leaves both alone.
 * A watch (ip_view.h) ends and stays as the sites do, and the tracking of written pages (ip_track.h) with
 * the watch. What it has caught stays until the next tracking begins, also behind the end of a session.
 *
 * Half of the time is the guest's. Many orders close the gate of the nested map (ip_smp.h), for registers,
 * a site, a watch or a copy, and no processor is in the guest meanwhile. The serial line is slow enough to
 * keep them apart, another carrier need not be. So behind the work for an order, and behind the end of a
 * session, nothing is taken from the PC for as long as that has lasted: ip_serial_rest(). What the PC
 * sends meanwhile waits in the port, which has room for all that may come ahead, and an answer goes out as
 * ever. Whoever carries orders out for another line has to ask ip_serial_rests() before he takes one. The
 * orders by VMMCALL do not ask: only images for the bench have them.
 *
 * Silence. With IpSerialSilence Bye ends the listening too. Then there is no exit that the machine
 * would not make anyway, and the port is looked at only at those. They are few: a Windows with nothing
 * to do was seen to exit about once in ten thousand calls of a program or less (trial 464), and one did
 * not hear a PC that knocked for twelve minutes (trial 466; both observed on VMware nested SVM). A knock
 * that is heard is answered as ever. A session ends the silence, and so does a new start of the machine.
 *
 * Speed, calculated and not measured. Three bytes are four on the line, at 87 us each with 115,200
 * baud. In an exchange the hypervisor looks once for each interrupt of the listening processor, at least, and
 * never waits for the port: without a FIFO one byte goes each way in a look, with one of 16 bytes 15 come
 * and 16 go.
 *
 *                              bytes   the line   64 interrupts a second   1,000 a second
 *                                      alone      no FIFO     FIFO         no FIFO   FIFO
 *   order with three words        45     4 ms     0.7 s       50 ms        45 ms     5 ms
 *   answer: a record             301    26 ms     4.7 s       0.3 s        0.3 s     26 ms
 *   answer: registers            536    47 ms     8.4 s       0.5 s        0.5 s     47 ms
 *   answer: 4 KiB of memory    5,474     0.5 s   86 s         5.3 s        5.5 s     0.5 s
 *           or of a copy
 *
 * Pure. Host test: lab/tests/ip_order_test.c. */
#ifndef HV_IP_ORDER_H
#define HV_IP_ORDER_H
#include <stdint.h>

enum { IpSerialBegin = 0xc0, IpSerialEnd = 0xc1, IpSerialTaken = 0xe0 };
enum {
    IpSerialVersion = 10,
    IpSerialWindow = 15,       /**< the 16 bytes of a FIFO, less one: 16 would look like 0 */
    IpSerialWords = 3,         /**< of an order at most */
    IpSerialFrame = 4 + 4,     /**< what a frame has beside its body */
    IpSerialOrderMost = IpSerialFrame + 8 * IpSerialWords,
    IpSerialPage = 0x1000,     /**< of the guest's memory in one answer, at most */
    IpSerialBodyMost = IpSerialPage,
    IpSerialRefused = 0xff,
    IpSerialSeen = 64          /**< processes in the list */
};
/* In units of ip_clock.h, 100 ns. Starting values. */
#define IP_SERIAL_KNOCK UINT64_C(50000000)   /**< 5 s: Hello has 13 bytes, and an idle processor may take
                                              *   64 interrupts a second or fewer */
#define IP_SERIAL_QUIET UINT64_C(200000000)  /**< 20 s */

/** Bits of the word of Bye. */
enum {
    IpSerialKeep = 1,   /**< the sites stay armed */
    IpSerialSilence = 2 /**< the listening ends */
};
/** A bit beside the privilege level of a site: it hits only in the root of the watched process. */
enum { IpSerialView = 0x100 };
/** The orders, their words, and the body of the answer: words of eight bytes where nothing else is
 * said. Only Hello, Resume and State are taken without a session. A process is its CR3 without bits
 * 11:0. */
typedef enum {
    IpSerialHello = 1,  /**< -: version; window; processors; ticks of the TSC in a second; the guest's
                         *   TSC now; exits of processor 0 */
    IpSerialBye,        /**< IpSerialKeep and IpSerialSilence: nothing */
    IpSerialState,      /**< -: 1 if a session is on; good orders in it; damaged frames since the
                         *   start; then IpHv.heard, since the start as well: exits that listening has
                         *   cost; looks at the port, and those that found it taken; looks left out for
                         *   another processor's line; looks at a port that did not answer; bytes that
                         *   have come; C0h among them */
    IpSerialProcessors, /**< -: for each: APIC ID; IpSmpState; exits; then the longest stretch outside the guest
                         *   and the longest one with GIF = 0 (ip_outside.h), each as ticks of the TSC and the
                         *   code of its exit, both 0 for none. They are since the last order of this kind,
                         *   which begins them anew, also for a PC that never gets the answer. If there are
                         *   too many processors for that, no stretch is told or begun anew: ip_serial_row() */
    IpSerialRegisters,  /**< processor: ip_serial_registers() in ip_serial.h */
    IpSerialPhysical,   /**< address, bytes: the bytes, up to the end of the page */
    IpSerialMemory,     /**< process, address, bytes: the same for a linear address */
    IpSerialProcesses,  /**< -: how many have lost their place, then IpSerialProcess. Every processor
                         *   leaves the guest for it, and what runs there at CPL 3 is met */
    IpSerialResume,     /**< -: as Hello, but the sites and records of before stay */
    IpSerialArm = 16,   /**< process, address, privilege level with IpSerialView or without: site; its
                         *   ID */
    IpSerialDisarm,     /**< site: site; its ID */
    IpSerialAgain,      /**< a site that is paused: site; its ID */
    IpSerialSite,       /**< site: IpDebugDown; ID; process; address; privilege level as for Arm; then for
                         *   each processor: 1 if it has the site in a register; hits; interrupted;
                         *   foreign; waits; kicked (IpDebugCount) */
    IpSerialRecord,     /**< -: records lost so far; the IpDebugDown of each site, a byte each, that of
                         *   site 0 the lowest: so whoever reads records sees at once that a site is
                         *   paused; then the oldest IpDebugRecord if there is one */
    IpSerialWatch,      /**< process, its second top table or 0: the ID of the watch */
    IpSerialUnwatch,    /**< -: the ID of the watch that ends. Its sites go down */
    IpSerialWatching,   /**< -: ID of the last watch, 0 for none; IpViewOver; its two top tables, 0 behind
                         *   its end; pages that all watches have taken; then for each processor: 1 if it
                         *   is in the root of the process now, and the first IpViewTold of IpViewSeen. Read
                         *   without the lock: while a watch begins or ends, the words can be of both */
    IpSerialTrack,      /**< IpTrackKeep: the ID of the tracking of the watched process */
    IpSerialUntrack,    /**< -: the ID of the tracking that ends */
    IpSerialTracking,   /**< -: ID of the last tracking, 0 for none; 1 if it is on; IpTrackOver; IpTrackKeep;
                         *   pages of tables that all trackings have taken; pages open now; then
                         *   IpTrackSeen */
    IpSerialCaught,     /**< number: the ID as before; then the IpTrackRecords from this number on that the
                         *   store has, as many as fit. None: these were all */
    IpSerialCopy,       /**< number of a copy, from the record: its 4 KiB */
    IpSerialOpened,     /**< where to go on, 0 at first: the same for the next order, 0 behind the last;
                         *   then the IpTrackFrames of ip_track_missed(), as many as fit */
    IpSerialPart,       /**< process, from, to: the IpCopyTold of a new copy of its memory, as it was at one
                         *   moment (ip_copy.h). `to` is behind the last byte; both 0: all that a program
                         *   can have. The machine stands still for it. One hold may not take all: the
                         *   answer says where the next order has to go on. The copy before is gone. Refused
                         *   with COPY TOO SOON while that machine has to run (IP_COPY_PAUSE): ask again */
    IpSerialFrames,     /**< address, pages: the same for physical pages, whoever they belong to */
    IpSerialPartNow,    /**< -: the IpCopyTold of the last copy. It stays also behind the end of a session */
    IpSerialPartList,   /**< number of the copy, number of a record from 1: the IpCopyRecords from this one
                         *   on, as many as fit. None: these were all */
    IpSerialPartPage,   /**< number of the copy, number of a page from its record: its 4 KiB */
    IpSerialTrap,       /**< address, privilege level, records that it may make: number of the site, from
                         *   IpTrapFirst on; its ID. A breakpoint of the watched process beyond the four of
                         *   IpSerialArm (ip_trap.h). It needs a tracking and ends with it */
    IpSerialUntrap,     /**< number of the site: the same; its ID */
    IpSerialTrapAgain,  /**< number of a site whose page is paused: the same; its ID. All sites of that page
                         *   are set again */
    IpSerialTraps,      /**< from which site on, 0 at first: the same for the next order, 0 behind the last;
                         *   IpTrapOver; sites that have ended with the last tracking; then an IpTrapTold for
                         *   each armed site, as many as fit */
    IpSerialCalls,      /**< from, to: ID of the call view (ip_calls.h); its libraries. The pages from `from` up to
                         *   `to` of the watched process are a library from now on. The first one begins a view, and
                         *   what the one before has counted is gone. It needs a tracking and ends with it */
    IpSerialUncalls,    /**< -: the same two. The view ends, and its counts stay until the next one begins */
    IpSerialCallsAgain, /**< -: the same two. A paused view counts again */
    IpSerialCalled      /**< from which place on, 0 at first: the same for the next order, 0 behind the last; then
                         *   IpCallsSeen, as it is now; IpTraps.share and least[0]; then the IpCallPlaces from there
                         *   on, as many as fit, each with a word more, 1: its return address lies in one of the
                         *   libraries. If `number` is another one than in the answer before, the places are of
                         *   another view */
} IpSerialKind;

/** @return the words of an order; -1: there is no such order. */
static inline int ip_serial_words(unsigned kind)
{
    switch (kind) {
    case IpSerialHello: case IpSerialResume: case IpSerialState: case IpSerialProcessors: case IpSerialProcesses:
    case IpSerialRecord: case IpSerialUnwatch: case IpSerialWatching: case IpSerialUntrack: case IpSerialTracking:
    case IpSerialPartNow: case IpSerialUncalls: case IpSerialCallsAgain: return 0;
    case IpSerialBye: case IpSerialRegisters: case IpSerialDisarm: case IpSerialAgain: case IpSerialSite:
    case IpSerialTrack: case IpSerialCaught: case IpSerialCopy: case IpSerialOpened: case IpSerialUntrap:
    case IpSerialTrapAgain: case IpSerialTraps: case IpSerialCalled: return 1;
    case IpSerialPhysical: case IpSerialWatch: case IpSerialFrames: case IpSerialPartList: case IpSerialPartPage:
    case IpSerialCalls: return 2;
    case IpSerialMemory: case IpSerialArm: case IpSerialPart: case IpSerialTrap: return 3;
    default: return -1;
    }
}

/** Does this order begin a session? */
static inline int ip_serial_begins(unsigned kind) { return kind == IpSerialHello || kind == IpSerialResume; }

/** CRC-32 as zlib has it. */
static inline uint32_t ip_serial_sum(const uint8_t *bytes, uint32_t count)
{
    uint32_t sum = 0xffffffffu;
    for (uint32_t i = 0; i < count; ++i) {
        sum ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) sum = sum >> 1 ^ (sum & 1 ? 0xedb88320u : 0);
    }
    return ~sum;
}
static inline void ip_serial_put(uint8_t *at, uint64_t value, unsigned bytes)
{
    volatile uint8_t *to = at; /* volatile: no memcpy call without a C runtime */
    for (unsigned i = 0; i < bytes; ++i) to[i] = (uint8_t)(value >> 8 * i);
}
static inline uint64_t ip_serial_get(const uint8_t *at, unsigned bytes)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) value |= (uint64_t)at[i] << 8 * i;
    return value;
}

/** @return words for each processor in the answer to IpSerialProcessors: 7, or the first 3 for all of them if 7 do not
 * fit, which is from 74 processors on. The PC has the number of processors from Hello. From 171 on 3 do not fit
 * either: the answer ends in the middle, and the PC refuses it by its length. */
static inline uint32_t ip_serial_row(uint32_t cpus) { return 8 * 7 * cpus <= IpSerialBodyMost ? 7 : 3; }

/* ---- from the PC ---- */
typedef struct {
    uint8_t kind, number;
    uint64_t word[IpSerialWords];
} IpSerialOrder;
/** Zeroed: outside a frame. */
typedef struct {
    uint8_t bytes[IpSerialOrderMost];
    uint32_t have;      /**< whole bytes so far; IpSerialOrderMost + 1: too many */
    uint32_t bits, held; /**< `held` bits that are no whole byte yet */
    uint8_t in;         /**< inside a frame */
    uint8_t taken;      /**< bytes of the line for this frame, modulo 256 */
} IpSerialReceiver;
typedef enum {
    IpSerialNone,  /**< not a byte of a frame: no acknowledgement */
    IpSerialByte,  /**< one more */
    IpSerialWhole  /**< and the frame has ended: ip_serial_open() */
} IpSerialTook;

/** Take one byte of the line. C0h begins anew wherever it comes, so nothing that was lost or left
 * over can spoil the next frame. */
static inline IpSerialTook ip_serial_take(IpSerialReceiver *r, uint8_t byte)
{
    if (byte == IpSerialBegin) {
        r->in = r->taken = 1;
        r->have = r->bits = r->held = 0;
        return IpSerialByte;
    }
    if (!r->in || byte < 0x80 || byte > IpSerialEnd) return IpSerialNone;
    ++r->taken;
    if (byte == IpSerialEnd) {
        r->in = 0;
        return IpSerialWhole;
    }
    r->bits |= (uint32_t)(byte & 63) << r->held;
    r->held += 6;
    if (r->held < 8) return IpSerialByte;
    if (r->have < IpSerialOrderMost) r->bytes[r->have++] = (uint8_t)r->bits;
    else r->have = IpSerialOrderMost + 1;
    r->bits >>= 8;
    r->held -= 8;
    return IpSerialByte;
}
/** What the PC gets for the bytes so far. */
static inline uint8_t ip_serial_taken(const IpSerialReceiver *r) { return (uint8_t)(IpSerialTaken | (r->taken & 15)); }

/** Read the order out of a whole frame.
 * @param order number and kind are 0 for the first two reasons.
 * @return NULL; "ORDER TOO LONG"; "ORDER DAMAGED": the length or the sum does not fit; "ORDER UNKNOWN":
 *         no such kind; "ORDER LENGTH": another number of words than that kind has. */
static inline const char *ip_serial_open(const IpSerialReceiver *r, IpSerialOrder *order)
{
    order->kind = order->number = 0;
    if (r->have > IpSerialOrderMost) return "ORDER TOO LONG";
    if (r->have < IpSerialFrame || r->bits) return "ORDER DAMAGED";
    const uint32_t body = r->have - IpSerialFrame;
#if !defined(HV_IP_ORDERS) || HV_IP_ORDERS != 4 /* order-sum: a damaged order is carried out */
    if (ip_serial_get(r->bytes + 2, 2) != body) return "ORDER DAMAGED";
    if (ip_serial_get(r->bytes + 4 + body, 4) != ip_serial_sum(r->bytes, 4 + body)) return "ORDER DAMAGED";
#endif
    order->kind = r->bytes[0];
    order->number = r->bytes[1];
    const int words = ip_serial_words(order->kind);
    if (words < 0) return "ORDER UNKNOWN";
    if (body != 8 * (uint32_t)words) return "ORDER LENGTH";
    for (int i = 0; i < words; ++i) order->word[i] = ip_serial_get(r->bytes + 4 + 8 * i, 8);
    return 0;
}

/* ---- to the PC ---- */
/** One answer. It stays until the next one, to be sent again. */
typedef struct {
    uint32_t bytes; /**< of the frame so far; with its sum once it is closed */
    uint32_t next;  /**< the byte of the line that goes out next */
    uint32_t line;  /**< bytes of the line; 0: there is no answer */
    uint8_t byte[IpSerialFrame + IpSerialBodyMost];
} IpSerialAnswer;

static inline void ip_answer_open(IpSerialAnswer *a, unsigned kind, unsigned number)
{
    a->byte[0] = (uint8_t)kind;
    a->byte[1] = (uint8_t)number;
    a->bytes = 4;
    a->line = a->next = 0;
}
/** @return the place for so many bytes more; NULL: the body has no room for them. */
static inline uint8_t *ip_answer_room(IpSerialAnswer *a, uint32_t bytes)
{
    if (bytes > 4 + IpSerialBodyMost - a->bytes) return 0;
    uint8_t *at = a->byte + a->bytes;
    a->bytes += bytes;
    return at;
}
static inline void ip_answer_word(IpSerialAnswer *a, uint64_t value)
{
    uint8_t *at = ip_answer_room(a, 8);
    if (at) ip_serial_put(at, value, 8);
}
/** Close the frame. It is ready to go out. */
static inline void ip_answer_close(IpSerialAnswer *a)
{
    ip_serial_put(a->byte + 2, a->bytes - 4, 2);
    ip_serial_put(a->byte + a->bytes, ip_serial_sum(a->byte, a->bytes), 4);
    a->bytes += 4;
    a->line = 2 + (a->bytes * 8 + 5) / 6;
    a->next = 0;
}
static inline void ip_answer_refuse(IpSerialAnswer *a, const IpSerialOrder *order, const char *why)
{
    ip_answer_open(a, IpSerialRefused, order->number);
    uint8_t *at = ip_answer_room(a, 1);
    if (at) *at = order->kind;
    for (; *why && (at = ip_answer_room(a, 1)) != 0; ++why) *at = (uint8_t)*why;
    ip_answer_close(a);
}
static inline int ip_answer_waits(const IpSerialAnswer *a) { return a->next < a->line; }
/** The next byte for the line. Only while ip_answer_waits(). */
static inline uint8_t ip_answer_next(IpSerialAnswer *a)
{
    const uint32_t n = a->next++;
    if (!n) return IpSerialBegin;
    if (n == a->line - 1) return IpSerialEnd;
    const uint32_t bit = 6 * (n - 1), at = bit >> 3;
    const uint32_t two = a->byte[at] | (at + 1 < a->bytes ? (uint32_t)a->byte[at + 1] << 8 : 0);
    return (uint8_t)(0x80 | (two >> (bit & 7) & 63));
}

/* ---- the session ---- */
/** Zeroed: nobody has knocked. Times are values of the TSC. */
typedef struct {
    uint64_t end;      /**< it closes then, unless a good order comes before */
    uint32_t orders;   /**< good ones in this session */
    uint32_t damaged;  /**< frames that ip_serial_open() has refused */
    uint8_t open;      /**< from the knock to the end of the session, or until nobody has said Hello */
    uint8_t on;        /**< a session */
    uint8_t leaves;    /**< Bye has come: the end is behind its answer */
    uint8_t keeps;     /**< it said IpSerialKeep; until the next session */
    uint8_t silent;    /**< it said IpSerialSilence; until the next session */
    uint8_t number;    /**< of the last order that has an answer */
    uint8_t answered;  /**< there is one in this session */
} IpSerialSession;
typedef enum {
    IpSerialDo,     /**< carry it out */
    IpSerialRepeat, /**< send the last answer again */
    IpSerialAlone   /**< refuse it: there is no session */
} IpSerialTurn;

/** Does processor 0 have to exit at its interrupts? */
static inline int ip_serial_listens(const IpSerialSession *s) { return s->open || !s->silent; }
/** A byte has come behind the end of a session, or before the first.
 * @return 1: it was a knock. */
static inline int ip_serial_knock(IpSerialSession *s, uint8_t byte, uint64_t now, uint64_t knock)
{
    if (byte != IpSerialBegin) return 0;
    s->on = s->answered = s->leaves = 0;
    s->end = now + knock;
    s->open = 1;
    return 1;
}
/** A good order, by whatever line it came. Hello and Resume begin a session, also in the middle of one: a PC
 * that has begun anew knows nothing of the numbers before. State without a session puts no end off.
 * @param quiet    ticks of IP_SERIAL_QUIET.
 * @param numbered 1: an order with the number of the last one is that one again. 0: the line finds its repeats
 *                 itself, and this is none. */
static inline IpSerialTurn ip_order_turn(IpSerialSession *s, const IpSerialOrder *order, uint64_t now, uint64_t quiet,
                                         int numbered)
{
    if (ip_serial_begins(order->kind)) {
        s->on = 1;
        s->orders = 0;
        s->keeps = s->silent = 0;
    } else if (!s->on) return order->kind == IpSerialState ? IpSerialDo : IpSerialAlone;
    else if (numbered && s->answered && s->number == order->number) {
        s->end = now + quiet;
        return IpSerialRepeat;
    }
    s->end = now + quiet;
    s->number = order->number;
    s->answered = 1;
    s->leaves = order->kind == IpSerialBye;
    if (s->leaves) {
        s->keeps = (order->word[0] & IpSerialKeep) != 0;
        s->silent = (order->word[0] & IpSerialSilence) != 0;
    }
    ++s->orders;
    return IpSerialDo;
}
/** The same for the serial line. The link has ip_link_turn() in ip_link.h. */
static inline IpSerialTurn ip_serial_turn(IpSerialSession *s, const IpSerialOrder *order, uint64_t now, uint64_t quiet)
{
    return ip_order_turn(s, order, now, quiet, 1);
}
/** The port has taken bytes of an answer: a long one may take longer than IP_SERIAL_QUIET. It has an
 * end, and a transmitter that is stuck takes none. */
static inline void ip_serial_sent(IpSerialSession *s, uint64_t now, uint64_t quiet)
{
    if (s->on) s->end = now + quiet;
}
/** Has the session, or the wait for Hello, to end now?
 * @param waits bytes still have to go out.
 * @return NULL, or "BYE", "KNOCK ALONE" or "SESSION QUIET". */
static inline const char *ip_serial_over(const IpSerialSession *s, uint64_t now, int waits)
{
    if (!s->open) return 0;
    if (s->leaves && !waits) return "BYE";
    if ((int64_t)(now - s->end) < 0) return 0;
    return s->on ? "SESSION QUIET" : "KNOCK ALONE";
}
static inline void ip_serial_close(IpSerialSession *s) { s->open = s->on = s->answered = s->leaves = 0; }

/* ---- the line ---- */
/** The hypervisor's end of the line. Zeroed: nobody has knocked. */
typedef struct {
    IpSerialSession session;
    IpSerialReceiver from;
    IpSerialAnswer answer;  /**< to the last good order. It stays, to be sent again */
    IpSerialAnswer refusal; /**< of a frame that holds no order, or of an order without a session. It
                             *   has a place of its own, or it would cost the PC the answer that it
                             *   asks for again */
    uint8_t refuses;        /**< the refusal is what goes out */
    uint8_t owes;           /**< an acknowledgement */
    uint64_t rests;         /**< TSC: nothing is taken from the PC before it */
    uint64_t moves;         /**< TSC: every exit looks before it, from the knock on */
} IpSerialLine;

/** Something was done for the PC. The machine runs at least as long as that has lasted before the next.
 * @param began,now values of the TSC around all of it, with whatever closes the gate. */
static inline void ip_serial_rest(IpSerialLine *l, uint64_t began, uint64_t now) { l->rests = now + (now - began); }
/** Has the machine still to run before anything is taken from the PC? */
static inline int ip_serial_rests(const IpSerialLine *l, uint64_t now) { return (int64_t)(now - l->rests) < 0; }
/** Something has come or gone, so more of it is likely to follow at once.
 * @param now   the TSC behind the work of that look.
 * @param moves ticks of IP_SERIAL_MOVES. */
static inline void ip_serial_moved(IpSerialLine *l, uint64_t now, uint64_t moves) { l->moves = now + moves; }
/** Does this exit look at the port? The wait for Hello counts as a session: without a FIFO each of its bytes
 * needs a look of its own.
 * @param look  TSC: IP_SERIAL_LOOK behind the last look.
 * @param waits something has to go out. */
static inline int ip_serial_due(const IpSerialLine *l, uint64_t now, uint64_t look, int waits)
{
    if ((int64_t)(now - look) >= 0) return 1;
    return l->session.open && (waits || (int64_t)(now - l->moves) < 0);
}

/** A byte has come.
 * @return 1: a frame has ended, and ip_serial_frame() has to follow. */
static inline int ip_serial_byte(IpSerialLine *l, uint8_t byte, uint64_t now, uint64_t knock)
{
    if (!l->session.open) {
        if (!ip_serial_knock(&l->session, byte, now, knock)) return 0;
        l->answer.line = l->answer.next = 0;
        l->refuses = 0;
    }
    const IpSerialTook took = ip_serial_take(&l->from, byte);
    if (took != IpSerialNone) l->owes = 1;
    return took == IpSerialWhole;
}
/** @return 1: `order` has to be carried out, and its answer goes into l->answer. 0: the line has
 *         already what goes out. The reason of a good order without a session is "ORDER ALONE". */
static inline int ip_serial_frame(IpSerialLine *l, IpSerialOrder *order, uint64_t now, uint64_t quiet)
{
    const char *why = ip_serial_open(&l->from, order);
    if (why) ++l->session.damaged;
    else {
        const IpSerialTurn turn = ip_serial_turn(&l->session, order, now, quiet);
        if (turn != IpSerialAlone) {
            l->refuses = 0;
            l->answer.next = 0;
            if (turn == IpSerialRepeat) return 0;
            l->answer.line = 0; /* the one before must not go out while this order is carried out */
            return 1;
        }
        why = "ORDER ALONE";
    }
    ip_answer_refuse(&l->refusal, order, why);
    l->refuses = 1;
    return 0;
}
static inline int ip_serial_waits(const IpSerialLine *l)
{
    return l->owes || ip_answer_waits(l->refuses ? &l->refusal : &l->answer);
}
/** The next byte to go out, only while ip_serial_waits(). An acknowledgement goes first, also in the
 * middle of an answer: it is no byte of a frame. */
static inline uint8_t ip_serial_next(IpSerialLine *l)
{
    if (!l->owes) return ip_answer_next(l->refuses ? &l->refusal : &l->answer);
    l->owes = 0;
    return ip_serial_taken(&l->from);
}

/* ---- processes ---- */
/** A process that has been met at CPL 3. The PC tells by the memory at these addresses which one it
 * is: no list of the operating system is read, and nothing in the guest helps. */
typedef struct {
    uint64_t process;
    uint64_t first, last; /**< RIP when it was met first and last */
    uint32_t times;
    uint32_t turn;        /**< grows with each meeting of any process: the largest is the last one */
} IpSerialProcess;
_Static_assert(sizeof(IpSerialProcess) == 32, "goes to the PC as it is");
/** Zeroed: empty. The one that has not been met for the longest time gives its place up. */
typedef struct {
    uint32_t turn, replaced;
    IpSerialProcess seen[IpSerialSeen];
} IpSerialList;
_Static_assert(8 + sizeof(((IpSerialList *)0)->seen) <= IpSerialBodyMost, "the list fits into an answer");

static inline void ip_process_met(IpSerialList *list, uint64_t process, uint64_t rip)
{
    IpSerialProcess *p = 0, *oldest = &list->seen[0];
    for (unsigned i = 0; i < IpSerialSeen && !p; ++i) {
        IpSerialProcess *at = &list->seen[i];
        if (!at->times || at->process == process) p = at;
        else if (at->turn < oldest->turn) oldest = at;
    }
    if (!p) {
        p = oldest;
        p->times = 0;
        ++list->replaced;
    }
    if (!p->times) {
        p->process = process;
        p->first = rip;
    }
    p->last = rip;
    p->turn = ++list->turn;
    if (p->times != ~0u) ++p->times;
}
#endif
