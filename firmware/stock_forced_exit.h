/** @file The forced exit: the board ends a guest's run when its next emulated
 * timer is due, or after STOCK_FEXIT_LOOK_NS while an NMI of the guest waits,
 * by arming the processor's own local APIC timer and taking it
 * as #VMEXIT(INTR). Built into an image only with HV_FORCED_EXIT=1
 * (hv_config.h); this header itself is pure and compiles on the host
 * (lab/tests/stock_forced_exit_test.c).
 *
 * Two clocks: the board's time, in ns since its epoch, which moves in steps
 * of 100 ns (the reference counter the run loop samples); and the APIC
 * timer's count, whose rate the manual leaves to the BKDG or PPR (AMD APM
 * vol. 2, 24593 Rev. 3.46, §16.4.1, physical p. 1130), so each run measures
 * it.
 *
 * Physical page numbers below are of APM vol. 2 (24593 Rev. 3.46) unless
 * they say vol. 3 (24594 Rev. 3.39). */
#ifndef HV_STOCK_FORCED_EXIT_H
#define HV_STOCK_FORCED_EXIT_H
#include <stdint.h>
#include "hv_config.h" /* HV_DBG_BOOT: the lines of the setup */
#include "q35_low_ram.h"
#include "stock_ioapic.h"
#include "stock_smp_host.h" /* stock_smp_host_range: is the xAPIC page mapped on L1's tables */
#include "stock_xapic.h"

/** Floor F of an armed delay, ns: a guest with a tiny timer period must not
 * end every entry before it runs. A starting value, not a measurement
 * (manager decision 2, 2026-12-22); revised from the boots' MAXLATE and
 * EARLY. */
#define STOCK_FEXIT_FLOOR_NS UINT64_C(200000)
/** Slice S, the longest armed delay, ns: a rate that changes after it was
 * measured costs at most this much. A starting value, not a measurement
 * (manager decision 2, 2026-12-22). A deadline further away is reached in
 * slices, one empty exit each. */
#define STOCK_FEXIT_SLICE_NS UINT64_C(100000000)

/** The earlier of two deadlines; 0 is none. */
static inline uint64_t stock_fexit_sooner(uint64_t a, uint64_t b)
{
    return !a || (b && b < a) ? b : a;
}

/** The RTC's part of stock_fexit_deadline(): its next periodic interrupt, or
 * 0 when it cannot raise one. */
static inline uint64_t stock_fexit_rtc_deadline(const Q35LowRam *ram, const StockIoapic *io,
                                                uint64_t rtc_next_ns, uint64_t now_ns)
{
    const uint8_t rb = ram->cmos_written[0x0b] ? ram->cmos[0x0b] : 0x02u;
    const uint8_t ra = ram->cmos_written[0x0a] ? ram->cmos[0x0a] : 0x26u;
    const uint32_t irq8 = io->redir[16];
    if (!(rb & 0x40u) || !(ra & 0x0fu) || (irq8 & 0x10000u) || (irq8 & 0xffu) < 16u) return 0;
    return rtc_next_ns ? rtc_next_ns : now_ns;
}

/** The deadline the guest's next emulated timer edge sets, in board ns, or 0
 * for none. The earliest of:
 *  - the guest's local APIC timer (stock_apic_deadline: 0 when stopped,
 *    masked, software-disabled or a spent one-shot);
 *  - the RTC periodic interrupt, only if PIE is set, the rate is 1..15 and
 *    the I/O APIC entry of IRQ8 is unmasked with a vector of 16 or above,
 *    the conditions under which stock_rtc_tick (stock_uefi.h) raises it.
 *    An RTC enabled by this exit and not yet sampled (rtc_next_ns = 0) is
 *    due now: the next sample starts its period.
 * Pure query: nothing is sampled or raised. */
static inline uint64_t stock_fexit_deadline(const StockXapic *apic, const Q35LowRam *ram, const StockIoapic *io,
                                            uint64_t rtc_next_ns, uint64_t now_ns)
{
    return stock_fexit_sooner(stock_apic_deadline(apic), stock_fexit_rtc_deadline(ram, io, rtc_next_ns, now_ns));
}

/** The cover: which vCPU's processor has armed its timer for the board's one
 * RTC. The others arm for their own APIC timer only, so that one edge ends one
 * guest run. Written with the board lock held. Cold: all zero, nobody. */
typedef struct {
    uint64_t ns;     /**< the RTC deadline the holder armed for */
    uint32_t holder; /**< its vCPU number plus 1; 0 = nobody */
} StockFexitCover;

/** vCPU `self` does not enter the guest now: if it has the cover, nobody has. */
static inline void stock_fexit_uncover(StockFexitCover *c, uint32_t self)
{
    if (c->holder == self + 1u) c->holder = 0;
}

/** Before every arming of a board with several vCPUs, whatever the RTC does.
 * The own cover is given up first: whoever has it then entered with a count
 * for the RTC, and one that finds the RTC off does not keep it.
 * @param rtc_ns      stock_fexit_rtc_deadline().
 * @param timekeeper  a waiting processor polls the clock (stock_vcpu_wait.h)
 *                    and raises the RTC's edges.
 * @return the RTC deadline vCPU `self` has to arm for, 0 for none. */
static inline uint64_t stock_fexit_cover(StockFexitCover *c, uint32_t self, uint64_t rtc_ns, int timekeeper)
{
    stock_fexit_uncover(c, self);
    if (!rtc_ns || timekeeper || (c->holder && rtc_ns >= c->ns)) return 0;
    c->holder = self + 1u;
    c->ns = rtc_ns;
    return rtc_ns;
}

/** How soon the board looks again while an NMI of the guest waits and nothing
 * else brings an exit for it (stock_event_nmi_waits), ns. */
#define STOCK_FEXIT_LOOK_NS UINT64_C(1000000)

/** Bounds of the APIC timer's rate, counts per 100 ns in 32.32 fixed point. */
typedef struct { uint64_t lo, hi; } StockFexitRate;

/** One measurement of the rate. The reference counter (100 ns units) is read
 * before (a) and after (b) each of two reads (c) of the down-counting current
 * count register: a0 c0 b0, a wait, a1 c1 b1. The counter's step is one
 * unit, so the time between c0 and c1 is between a1-b0-1 and b1-a0+1 units.
 * The count register has a step too: up to one count more than c0-c1 can
 * have passed between the two reads. hi allows for it and is rounded up, so
 * that it is not below a constant rate even when both clock reads of a pair
 * return the same value. lo is rounded down but does not allow for it; it is
 * printed and judges the width, and no count is computed from it.
 * @return 1 and the bracket; 0 when the count did not fall, reached 0 (the
 * timer stopped), the two readings are too close, or hi exceeds lo by more
 * than 1 %. */
static inline int stock_fexit_rate(uint64_t a0, uint32_t c0, uint64_t b0, uint64_t a1, uint32_t c1, uint64_t b1,
                                   StockFexitRate *out)
{
    if (c1 >= c0 || !c1 || a1 <= b0 + 1) return 0;
    const uint64_t counts = (uint64_t)(c0 - c1) << 32, most = counts + (UINT64_C(1) << 32);
    const uint64_t shortest = a1 - b0 - 1, longest = b1 - a0 + 1;
    const uint64_t lo = counts / longest, hi = most / shortest + (most % shortest != 0);
    if (hi - lo > lo / 100u) return 0;
    out->lo = lo;
    out->hi = hi;
    return 1;
}

/** The delay to arm for `deadline` when the board's time reads `now`, ns: up
 * to the first 100 ns step at which the reference counter can show the
 * deadline as reached, held within F and S. */
static inline uint64_t stock_fexit_delay(uint64_t deadline, uint64_t now)
{
    const uint64_t target = (deadline + 99u) / 100u * 100u;
    const uint64_t delay = target > now ? target - now : 0;
    return delay < STOCK_FEXIT_FLOOR_NS ? STOCK_FEXIT_FLOOR_NS :
           delay > STOCK_FEXIT_SLICE_NS ? STOCK_FEXIT_SLICE_NS : delay;
}

/** The initial count for a delay of at most 2^32 units of 100 ns at the
 * upper rate bound, rounded up and held to 32 bits. At a constant rate the
 * timer then fires early by less than one count at most: p. 1130 does not say
 * how soon after the write its first step comes. Not 0 (which stops the
 * timer, p. 1130) for a nonzero delay and rate. */
static inline uint32_t stock_fexit_count(uint64_t delay_ns, uint64_t rate_hi)
{
    const uint64_t units = (delay_ns + 99u) / 100u;
    /* units * rate_hi / 2^32 rounded up, without a 128-bit product. */
    const uint64_t count = units * (rate_hi >> 32) + ((units * (rate_hi & 0xffffffffu) + 0xffffffffu) >> 32);
    return count > 0xffffffffu ? 0xffffffffu : (uint32_t)count;
}

/** What the gates of stock_forced_exit.asm count while the window is open.
 * The assembly addresses these fields by their offsets. */
typedef struct {
    volatile int64_t taken;    /**< +0  the timer's vector */
    volatile int64_t spurious; /**< +8  the spurious vector */
    volatile int64_t stray;    /**< +16 another vector of priority class F */
    volatile int64_t vector;   /**< +24 the last such vector */
    volatile int64_t nmi;      /**< +32 NMI */
    volatile int64_t sx;       /**< +40 #SX: a redirected INIT (p. 1050) */
    /** +48 the address of this record, written once by the setup: an NMI that
     * arrives inside a gate tells by it that RAX is these counters. */
    volatile uint64_t self;
} StockFexitCounts;
_Static_assert(sizeof(StockFexitCounts) == 56, "the gates of stock_forced_exit.asm use these offsets");

/** Local APIC registers by their MMIO offset (Table 16-2, p. 1125). */
enum {
    StockFexitVersion = 0x30, StockFexitTpr = 0x80, StockFexitEoi = 0xb0, StockFexitSvr = 0xf0,
    StockFexitIrr = 0x200, StockFexitTimerLvt = 0x320, StockFexitInitialCount = 0x380, StockFexitCurrentCount = 0x390,
    StockFexitDivideConfig = 0x3e0, StockFexitExtFeature = 0x400, StockFexitExtLvt = 0x500
};

enum {
    StockFexitTimerVector = 0xf0,    /**< the board's own timer, priority class F */
    StockFexitSpuriousVector = 0xff, /**< written to the spurious register */
    StockFexitPriority = 0xe0,       /**< TPR while installed: only class F gets through */
    StockFexitLegacyLvts = 6,        /**< 320h-370h: timer, thermal, counter, LINT0, LINT1, error */
    StockFexitExtendedLvts = 8,      /**< 500h-570h (p. 1133) */
    StockFexitLvts = StockFexitLegacyLvts + StockFexitExtendedLvts,
    StockFexitGates = 18,            /**< F0h-FFh, NMI, #SX */
    StockFexitWindows = 16,          /**< passes of the window before "nothing taken" */
    StockFexitTries = 3,             /**< rate measurements; the narrowest is used */
    StockFexitRecords = 4,           /**< INTR exits of a run that are kept one by one */
    StockFexitSnapshots = 4,         /**< times the lines of a run are printed while it goes on */
    StockFexitNows = 2               /**< exits of a run printed at once, of each kind (stock_fexit_unreturned, _lost) */
};
/** Time one rate measurement waits, each of the self-test's two waits, and the
 * longest wait for the request a spent count owes (stock_fexit_lost), in
 * reference counter units: 10 ms. */
#define STOCK_FEXIT_WAIT_UNITS UINT64_C(100000)
/** The self-test's one-shot, ns. */
#define STOCK_FEXIT_TEST_NS UINT64_C(100000)
/** Bound of every wait on a register or the reference counter, in reads: a
 * counter that stands still ends the setup by name instead of hanging. */
#ifndef STOCK_FEXIT_POLLS
#define STOCK_FEXIT_POLLS (UINT64_C(1) << 24)
#endif

/** What the component reads and writes of the processor it runs on. The
 * firmware's set is in stock_uefi.h; the host tests give a fake. */
typedef struct {
    void *context;
    /** 32-bit local APIC register at MMIO offset `offset`, in xAPIC mode, or
     * the x2APIC MSR 800h + offset/16 (p. 1151). */
    uint32_t (*read)(void *context, unsigned offset);
    void (*write)(void *context, unsigned offset, uint32_t value);
    /** The reference counter, 100 ns units; the board's time is this less the
     * epoch. */
    uint64_t (*clock)(void *context);
    /** Ports of the two 8259s. There is one pair for the board and the first
     * processor masks it: both are NULL on every other one. */
    uint8_t (*in8)(void *context, uint16_t port);
    void (*out8)(void *context, uint16_t port, uint8_t value);
    uint64_t (*vm_cr_read)(void *context);
    void (*vm_cr_write)(void *context, uint64_t value);
    /** StockDlWindow (stock_forced_exit.asm): open GIF and IF for one
     * instruction boundary; the gates count into `counts`. */
    void (*window)(void *context, StockFexitCounts *counts);
#if HV_DBG_BOOT
    /** Print one whole serial line. The setup says with it which step comes
     * next: L1's IDT is fail-stop, so a fault in that step prints nothing.
     * NULL on a processor that may not print: the step is in its record. */
    void (*mark)(void *context, const char *line);
#endif
} StockFexitOps;

/** One taken timer interrupt against what was armed, in ns. */
typedef struct {
    uint64_t deadline; /**< the armed deadline; 0: nothing was armed */
    uint64_t late;     /**< exit sample past the deadline */
    uint64_t early;    /**< deadline past the exit sample */
} StockFexitHit;

/** One INTR exit as the lines of the run print it. */
typedef struct {
    uint64_t rip; /**< guest RIP at the exit */
    StockFexitHit hit;
} StockFexitRecord;

/** One INTR exit counted by stock_fexit_same_rip. */
typedef struct {
    uint64_t event; /**< the EVENTINJ image of the entry: vector 7:0, type 10:8 */
    uint64_t rip;   /**< guest RIP of the entry and of the exit */
} StockFexitSameRip;

/** Where a guest stands: at an entry, or at the exit that ended it. */
typedef struct { uint64_t rip, rsp; } StockFexitPlace;

/** State of the forced exit on one processor. Cold: all zero, then `ops`. */
typedef struct {
    const StockFexitOps *ops;
    StockFexitRate rate;
    /** The deadline the running count was written for, board ns; 0 = no
     * count is owed an exit. */
    uint64_t armed;
    /** An initial count was written, and no 0 since. A count can run on while
     * `armed` is 0: the interrupt of an earlier count was taken before it
     * ended. */
    uint8_t counting;
    /* Totals of the run: INTR exits, initial counts written, interrupts
     * taken before their deadline (the end of a slice of a far deadline, or
     * one left pending by an earlier count), interrupts taken with nothing
     * armed, and the largest lateness in ns (stock_fexit_sampled). */
    uint64_t exits, arms, early, stale, maxlate;
#if HV_DBG_COUNTERS
    /* For the printed totals alone. `earlymax`: the most an interrupt came
     * before its deadline, ns, since the totals were last printed while the
     * run goes on. `over`: counts written for another deadline after the armed
     * one had passed and before its interrupt was taken; if that count had
     * ended, its interrupt ends a later run early. `kicks`, `hlts`: runs of
     * the guest that ended with exit 61h and 78h (stock_fexit_ended). `taken`:
     * interrupts of a count that were taken before it was replaced or stopped
     * and so ended no run (stock_fexit_left_over). */
    uint64_t earlymax, over, kicks, hlts, taken;
#endif
    /** The longest an INTR exit waited for the board lock, ns
     * (stock_fexit_waited). */
    uint64_t lockwait;
    /** An INTR exit whose interrupt was taken and which is not in `exits`
     * yet, and the guest RIP at it (stock_fexit_left). */
    uint8_t left;
    uint64_t left_rip;
    /** Interrupts of the timer that never came, and how often the board had to
     * wait to find out (stock_fexit_lost). */
    uint64_t lost, waits;
    /** Those of the board's other processors, for limits that hold for the
     * board. Written under the board lock by the processor that lost one. */
    uint64_t lost_others;
    /** When the lines of the run were last printed while it goes on, board ns
     * (stock_fexit_printed), and how often they were. */
    uint64_t print_from, print_to;
    unsigned snapshots, nows;
    /** On a board with several vCPUs, set before the others are released: its
     * lines name `vcpu`. `refused`: the setup of a processor that is not the
     * first returned a stop name. */
    uint8_t numbered, vcpu, refused;
    /** INTR exits at the RIP an event was injected at (stock_fexit_same_rip),
     * and the first min(samerip, StockFexitRecords) of them. */
    uint64_t samerip;
    StockFexitSameRip same[StockFexitRecords];
    /** The first INTR exits of the run, min(exits, StockFexitRecords) of
     * them. Kept and not printed at the exit: the guest would wait for the
     * serial port, and that wait would count as lateness. */
    StockFexitRecord first[StockFexitRecords];
    /** Window passes since the state was cold, and the reference counter
     * units the self-test took from arming its one-shot until it ended. When
     * the setup returns, `passes` is the self-test's number. `test_count` is
     * the last current count the self-test read; `tested` is 1 once it has
     * begun. */
    uint64_t passes, test_units;
    uint32_t test_count;
    uint8_t tested;
#if HV_DBG_BOOT
    /** The setup's step begun last: 0 none, 1 APIC, 2 VMCR, 3 TEST. Another
     * processor reads it when this one does not arrive. */
    volatile uint8_t step;
#endif
    StockFexitCounts counts;
    /* What stock_fexit_setup found, for stock_fexit_teardown to put back;
     * nothing to put back while `installed` is 0. */
    uint8_t installed, ext, pic[2];
    uint32_t tpr, svr, divide, lvt[StockFexitLvts];
    uint64_t vm_cr;
    uint8_t *idt;
    uint8_t gates[StockFexitGates][16];
} StockFexit;

/** Before VMRUN: make the running count match `deadline` (board ns, 0 = none).
 * Unchanged and not yet fired: nothing is touched. Otherwise the reference
 * counter is read once and the initial count written; with no deadline the
 * timer is stopped if a count was written since it was last stopped, also when
 * none is owed an exit any more.
 * @param epoch the reference counter's value at board time 0. */
static inline void stock_fexit_arm(StockFexit *s, uint64_t deadline, uint64_t epoch)
{
    if (deadline ? deadline == s->armed : !s->counting) return;
    if (!deadline) {
        s->ops->write(s->ops->context, StockFexitInitialCount, 0);
        s->counting = 0;
    } else {
        const uint64_t now = (s->ops->clock(s->ops->context) - epoch) * 100u;
#if HV_DBG_COUNTERS
        s->over += s->armed && s->armed <= now;
#endif
        s->ops->write(s->ops->context, StockFexitInitialCount,
                      stock_fexit_count(stock_fexit_delay(deadline, now), s->rate.hi));
        s->counting = 1;
        ++s->arms;
    }
    s->armed = deadline;
}

/** Stop the timer, so that no count ends from here on. */
static inline void stock_fexit_disarm(StockFexit *s)
{
    stock_fexit_arm(s, 0, 0);
}

/** The lines of the run were printed between two exits' clock samples, from
 * `from` to `to` (board ns): that time is no lateness of the forced exit. */
static inline void stock_fexit_printed(StockFexit *s, uint64_t from, uint64_t to)
{
    s->print_from = from;
    s->print_to = to;
}

/** How long the armed deadline has passed at `now`, ns, without the part of
 * that time in which the lines of the run were last printed. A deadline that
 * fell due during the print is late from the end of the print; one that was
 * late before it keeps that lateness. The print can be another processor's,
 * whose readings of the clock may be ahead of `now`: only the part before
 * `now` is taken out.
 * Precondition: s->armed <= now. */
static inline uint64_t stock_fexit_late(const StockFexit *s, uint64_t now)
{
    const uint64_t from = s->armed > s->print_from ? s->armed : s->print_from;
    const uint64_t to = s->print_to < now ? s->print_to : now;
    return now - s->armed - (to > from ? to - from : 0u);
}

/** The clock sample of an exit, any exit: if the timer is armed and its
 * deadline has passed, the guest's edge is late (stock_fexit_late), whatever
 * ended the guest's run. Call it once per exit, before anything arms or
 * disarms the timer or accounts for its interrupt. Time L1 itself spent past
 * the deadline (a wait for the board lock, a disk command, other serial
 * output) counts too.
 * @param now the board's time sampled at this exit, ns. */
static inline void stock_fexit_sampled(StockFexit *s, uint64_t now)
{
    if (!s->armed || now <= s->armed) return;
    const uint64_t late = stock_fexit_late(s, now);
    if (late > s->maxlate) s->maxlate = late;
}

/** An INTR exit whose interrupt was taken at `from`, before the board lock,
 * and whose clock sample under the lock is `to`: keep the longest such wait.
 * It is part of the lateness too and tells which part the lock had. Both are
 * the calling processor's own readings, so from <= to. Lines of the run
 * printed in between are no wait. Another processor may have printed them and
 * read the clock for it: of its print only the part between `from` and `to` is
 * taken out, also when it began before `from`. */
static inline void stock_fexit_waited(StockFexit *s, uint64_t from, uint64_t to)
{
    const uint64_t first = s->print_from > from ? s->print_from : from;
    const uint64_t last = s->print_to < to ? s->print_to : to;
    const uint64_t wait = to - from - (last > first ? last - first : 0u);
    if (wait > s->lockwait) s->lockwait = wait;
}

/** Whether the timer's vector is on its way to L1: the timer entry's Delivery
 * Status (bit 12, p. 1129) or the vector's bit in IRR (p. 1142; vectors E0h to
 * FFh are register 270h, p. 1143) is set. The status is read first: it is
 * cleared once the IRR bit is set (p. 1129), and with GIF = 0 nothing takes
 * the request from IRR between the two reads (Table 15-10, p. 1015). */
static inline int stock_fexit_requested(const StockFexit *s)
{
    void *c = s->ops->context;
    if (s->ops->read(c, StockFexitTimerLvt) & 0x1000u) return 1;
    return (int)((s->ops->read(c, StockFexitIrr + (StockFexitTimerVector >> 5) * 0x10u) >>
                  (StockFexitTimerVector & 31)) & 1u);
}

/** Before stock_fexit_arm() with the same `deadline`: does the count that it
 * replaces or stops leave an interrupt behind? The armed deadline has passed,
 * another one or none is wanted, and the timer's request still waits. The clock
 * sample of any vCPU's exit can have raised the guest's edge first, and an
 * entry given up before VMRUN gets here without an exit of its own. The manual
 * does not say that a new initial count withdraws a request (p. 1130; only its
 * delivery is said to reset the IRR bit, p. 1145), so it would end the guest's
 * next run at once, long before the new deadline.
 * No if the new deadline has passed too: that edge is still to be raised by an
 * exit's clock sample, and the request brings the exit at once. A new count
 * would bring it only after STOCK_FEXIT_FLOOR_NS.
 * Not seen, and the cost is one such run each: a request that comes only after
 * this look, and that of a slice, which ends before its deadline.
 * @param now the board's latest time, ns. No register is read unless the armed
 *            deadline has passed and is replaced by none or a later one. */
static inline int stock_fexit_left_over(const StockFexit *s, uint64_t deadline, uint64_t now)
{
    return s->armed && now >= s->armed && (!deadline || deadline > now) && stock_fexit_requested(s);
}

/** At an exit other than 60h, behind stock_fexit_sampled(): did the platform
 * lose the timer's interrupt? The armed deadline has passed, the one-shot
 * stands at 0, where it stops and raises its interrupt (p. 1130), and no
 * request is found. The guest itself only sees a delay: this exit's clock
 * sample raises its edge. No register is read unless the deadline has passed.
 * A masked timer entry (p. 1130) or a software-disabled APIC (p. 1135) would
 * raise none either; the setup leaves the entry unmasked and the APIC enabled,
 * and nothing changes them before the teardown.
 *
 * What looks alike and is not counted:
 *  - a count that ends between the reads: the count is read first, so its
 *    request is looked for after it has ended;
 *  - a request that comes later than the count shows 0. The manual does not
 *    say how soon it follows, and an outer hypervisor may post it later. It is
 *    waited for, at most STOCK_FEXIT_WAIT_UNITS, with the guest standing
 *    still; `waits` counts these. After StockFexitNows losses the board looks
 *    once and does not wait: a guest whose timer is dead would otherwise stand
 *    still that long at each of its ticks;
 *  - a timer the HLT handler has stopped, an interrupt already taken, or the
 *    spurious vector taken in its place (stock_handle_intr): `armed` is 0.
 * What is missed: the end of a slice before its deadline (it is noticed when
 * the deadline has passed), and a loss while an earlier request of the same
 * vector still waits, because IRR has one bit for both. Two failures are no
 * loss by this rule and leave `lost` at 0: a count that stands above 0, and a
 * request that is there but never ends the guest's run. `maxlate` shows them.
 * A lost count is spent, so the next entry arms again. Should its interrupt
 * come after all, it is counted as stale or early as well.
 * @param now the board's time sampled at this exit, ns.
 * @return 1 if it was counted. */
static inline int stock_fexit_lost(StockFexit *s, uint64_t now)
{
    if (!s->armed || now <= s->armed) return 0;
    void *c = s->ops->context;
    if (s->ops->read(c, StockFexitCurrentCount) || stock_fexit_requested(s)) return 0;
    if (s->lost + s->lost_others < StockFexitNows) {
        ++s->waits;
        const uint64_t from = s->ops->clock(c);
        for (uint64_t polls = 0; polls < STOCK_FEXIT_POLLS; ++polls) {
            /* Read before the look and judged behind it, as in the self-test. */
            const uint64_t at = s->ops->clock(c);
            if (stock_fexit_requested(s)) return 0;
            if (at - from >= STOCK_FEXIT_WAIT_UNITS) break;
        }
    }
    ++s->lost;
    s->armed = 0;
    return 1;
}

/** The timer's interrupt has been taken: the one-shot is spent, so the next
 * entry arms again, also for an unchanged deadline.
 * @param now the board's time sampled at this exit, ns. */
static inline StockFexitHit stock_fexit_fired(StockFexit *s, uint64_t now)
{
    StockFexitHit hit = { s->armed, 0, 0 };
    if (!s->armed) ++s->stale;
    else if (now < s->armed) {
        hit.early = s->armed - now;
        ++s->early;
#if HV_DBG_COUNTERS
        if (hit.early > s->earlymax) s->earlymax = hit.early;
#endif
    }
    else hit.late = stock_fexit_late(s, now);
    s->armed = 0;
    return hit;
}

/** An INTR exit at guest `rip` whose interrupt has just been taken, before the
 * board lock. The run can stop between here and stock_fexit_count_exit(); the
 * end of the run then counts it (stock_fexit_end, stock_uefi.h), so that
 * `exits` is the number of all of them. */
static inline void stock_fexit_left(StockFexit *s, uint64_t rip)
{
    s->left = 1;
    s->left_rip = rip;
}

#if HV_DBG_COUNTERS
/** What ended a run of the guest, called at every exit. A processor that
 * computes and is reached by the others' kicks has many exits 61h and few 78h,
 * an idle one has many 78h. A kick taken in a sleep or beside an exit 60h ended
 * no run and is not counted. */
static inline void stock_fexit_ended(StockFexit *s, uint64_t exitcode)
{
    s->kicks += exitcode == 0x61;
    s->hlts += exitcode == 0x78;
}
#endif

/** Count one INTR exit and keep it if it is among the first. */
static inline void stock_fexit_count_exit(StockFexit *s, uint64_t rip, StockFexitHit hit)
{
    s->left = 0;
    if (s->exits < StockFexitRecords) {
        s->first[s->exits].rip = rip;
        s->first[s->exits].hit = hit;
    }
    ++s->exits;
}

/** The end of the timer on a processor that gives nothing back, because it
 * halts with GIF = 0 until a RESET: the count is stopped and the timer entry
 * masked (p. 1130), and an INTR exit that was taken and not yet accounted for
 * is counted. Its other entries stay masked: what they held after INIT is 0
 * in the extended ones, which is unmasked with vector 0 (Table 16-2, p. 1125).
 * The manual does not say whether masking withdraws a request that is already
 * in IRR; GIF = 0 holds one that stays (Table 15-10, p. 1015).
 * Also for a setup that refused. Nothing on a processor whose setup changed
 * nothing. The first processor calls it too, before stock_fexit_teardown(). */
static inline void stock_fexit_retire(StockFexit *s)
{
    if (!s->installed) return;
    s->ops->write(s->ops->context, StockFexitInitialCount, 0);
    s->ops->write(s->ops->context, StockFexitTimerLvt, 0x10000u | StockFexitTimerVector);
    s->counting = 0;
    s->armed = 0;
    if (s->left) stock_fexit_count_exit(s, s->left_rip, (StockFexitHit){0, 0, 0});
}

/** An INTR exit of an entry that injected `event` (EVENTINJ, 0 = none): count
 * it if the guest is still at the RIP and RSP the event was injected at and
 * EXITINTINFO names no interrupted delivery. The delivery pushes a frame, so
 * a guest inside the handler has another RSP, also when the event came at the
 * handler's own first instruction. This is an observation and not a
 * loss. The processor takes an injected event before the first guest
 * instruction and records it in EXITINTINFO while it is being delivered (APM
 * vol. 2 §15.20, physical p. 1016); V = 0 stands for a delivery that succeeded
 * (§15.7.3, p. 995), and a handler that has already returned to this RIP looks
 * the same. An outer hypervisor that dropped the event would look the same
 * too, and no field tells the two apart, so nothing is stopped or injected
 * again here.
 * @param entry       where the event was injected.
 * @param exitintinfo EXITINTINFO of this exit; bit 31 is V.
 * @param now         where the guest is at this exit.
 * @return 1 if it was counted. */
static inline int stock_fexit_same_rip(StockFexit *s, uint64_t event, StockFexitPlace entry, uint64_t exitintinfo,
                                       StockFexitPlace now)
{
    if (!event || now.rip != entry.rip || now.rsp != entry.rsp || (exitintinfo & UINT64_C(0x80000000))) return 0;
    if (s->samerip < StockFexitRecords) {
        s->same[s->samerip].event = event;
        s->same[s->samerip].rip = now.rip;
    }
    ++s->samerip;
    return 1;
}

/** Whether the handler of `event`, whose exit stock_fexit_same_rip() has just
 * counted, would have made an exit of its own before it returned. If so, the
 * guest most likely never ran it: the entry that injected the event is the one
 * that 60h ended, so no other exit came between.
 *  - type 0, its vector still in service: a handler ends with an EOI, and the
 *    guest's xAPIC page is not mapped, so the EOI is an exit;
 *  - type 2 without vNMI: the entry intercepts IRET (stock_event.h), ahead of
 *    any exception (APM vol. 2 Table 15-7, physical p. 999).
 * Not certain: a guest may return without EOI, or leave an NMI handler
 * without IRET. Types 3 and 4 return with no exit and are never named here. */
static inline int stock_fexit_unreturned(uint64_t event, const uint32_t isr[8], int vnmi)
{
    const unsigned type = (unsigned)(event >> 8) & 7u, vector = (unsigned)event & 0xffu;
    return type == 0 ? (int)((isr[vector >> 5] >> (vector & 31u)) & 1u) : type == 2 && !vnmi;
}

/** Which local APIC L1 runs with, from its APIC_BASE (MSR 1Bh: ABA bits
 * 51:12, AE bit 11, EXTD bit 10, p. 1124). In xAPIC mode the register page
 * must be mapped writable 1:1 on L1's page tables (stock_smp_host_range,
 * whose `read` and `table_limit` these are); its cacheability is not
 * checked. No register is touched.
 * @param x2   receives 1 for x2APIC mode: registers are MSRs.
 * @param base receives the register page's address (xAPIC mode).
 * @return NULL, or the stop name. */
static inline const char *stock_fexit_apic_mode(uint64_t apic_base,
                                                uint64_t (*read)(void *ctx, uint64_t table_pa, unsigned index),
                                                void *ctx, uint64_t cr3, uint64_t cr4, uint64_t efer,
                                                uint64_t table_limit, int *x2, uint64_t *base)
{
    if (!(apic_base & 0x800u)) return "HOST APIC DISABLED";
    *x2 = (apic_base & 0x400u) != 0;
    *base = apic_base & UINT64_C(0x000ffffffffff000);
    if (!*x2 && !stock_smp_host_range(read, ctx, cr3, cr4, efer, table_limit, *base, 0x1000, StockHostWrite))
        return "HOST APIC UNMAPPED";
    return 0;
}

/** Vector of gate `i` in the order of StockDlGateTargets
 * (stock_forced_exit.asm): F0h-FFh, then NMI (2), then #SX (30). */
static inline unsigned stock_fexit_gate_vector(unsigned i)
{
    return i < 16 ? (unsigned)StockFexitTimerVector + i : i == 16 ? 2u : 30u;
}

/** Point the 16-byte long-mode gate of `vector` at `gate` to `target` and
 * leave its selector and type bytes (p. 566). Every gate but the NMI's gets
 * IST 0, the stack in use: an NMI can arrive while such a gate runs, and on
 * the same IST its frame would overwrite the first one (p. 750). The NMI's
 * keeps the IST it has. */
static inline void stock_fexit_gate_target(volatile uint8_t *gate, unsigned vector, uint64_t target)
{
    gate[0] = (uint8_t)target;
    gate[1] = (uint8_t)(target >> 8);
    if (vector != 2u) gate[4] = 0;
    for (unsigned i = 0; i < 6; ++i) gate[6 + i] = (uint8_t)(target >> (16 + 8 * i));
}

static inline unsigned stock_fexit_lvt_offset(unsigned i)
{
    return i < StockFexitLegacyLvts ? StockFexitTimerLvt + 16u * i :
           StockFexitExtLvt + 16u * (i - StockFexitLegacyLvts);
}

/** Whether setup masks an LVT entry other than the timer's: unmasked (bit
 * 16) with message type (bits 10:8) fixed or external (p. 1129). NMI and SMI
 * entries stay. */
static inline int stock_fexit_lvt_silenced(uint32_t value)
{
    const unsigned type = (value >> 8) & 7u;
    return !(value & 0x10000u) && (type == 0 || type == 7u);
}
/** Delivery Status (12) and Remote IRR (14) of an LVT entry are read-only
 * (Figure 16-7, p. 1129). */
#define STOCK_FEXIT_LVT_READONLY UINT32_C(0x5000)

/** What one pass over the window found. */
typedef enum {
    StockFexitTookTimer, StockFexitTookSpurious, StockFexitTookNothing,
    StockFexitTookStray, StockFexitTookNmi, StockFexitTookInit
} StockFexitTook;

/** The stop name of a result, NULL for one the run goes on from. */
static inline const char *stock_fexit_took_stop(StockFexitTook took)
{
    return took == StockFexitTookNothing ? "INTR NOT TAKEN" : took == StockFexitTookStray ? "HOST VECTOR" :
           took == StockFexitTookNmi ? "PHYSICAL NMI" : took == StockFexitTookInit ? "PHYSICAL INIT" : 0;
}

/** Take what the local APIC holds pending for L1: open the window until a
 * gate counts a vector or a redirected INIT, at most StockFexitWindows times.
 * An NMI alone does not end it: it is an event of its own beside the
 * interrupt, which would otherwise stay behind. A taken timer
 * vector gets its EOI (a write of 0, p. 1146; a non-zero one is #GP in x2APIC
 * mode, p. 1152); the spurious vector gets none (p. 1134). An NMI, a
 * redirected INIT or another vector of class F is named, not handled. Only
 * what came in this call decides: the counts are totals of the run.
 * Touches this processor's state only, so it needs no board lock.
 * @param nmis  NULL: an NMI is StockFexitTookNmi. Else the number of NMIs that
 *              came is stored here and decides nothing: where processors kick
 *              each other, stock_kick_check() judges them. */
static inline StockFexitTook stock_fexit_take(StockFexit *s, int64_t *nmis)
{
    StockFexitCounts *n = &s->counts;
    const int64_t taken = n->taken, spurious = n->spurious, stray = n->stray, nmi = n->nmi, sx = n->sx;
    for (unsigned i = 0; i < StockFexitWindows; ++i) {
        ++s->passes;
        s->ops->window(s->ops->context, n);
        if (n->taken != taken || n->spurious != spurious || n->stray != stray || n->sx != sx) break;
    }
    if (n->taken != taken) s->ops->write(s->ops->context, StockFexitEoi, 0);
    if (nmis) *nmis = n->nmi - nmi;
    if (n->sx != sx) return StockFexitTookInit;
    if (!nmis && n->nmi != nmi) return StockFexitTookNmi;
    if (n->stray != stray) return StockFexitTookStray;
    if (n->taken != taken) return StockFexitTookTimer;
    return n->spurious != spurious ? StockFexitTookSpurious : StockFexitTookNothing;
}

/** One rate measurement with the timer masked and dividing by 16. The timer
 * is stopped again. @return 1 and the bracket; 0 when refused. */
static inline int stock_fexit_measure(const StockFexitOps *ops, StockFexitRate *out)
{
    void *c = ops->context;
    ops->write(c, StockFexitInitialCount, 0xffffffffu);
    const uint64_t a0 = ops->clock(c);
    const uint32_t c0 = ops->read(c, StockFexitCurrentCount);
    const uint64_t b0 = ops->clock(c);
    uint64_t a1 = b0, polls = 0;
    while (a1 - b0 < STOCK_FEXIT_WAIT_UNITS && polls++ < STOCK_FEXIT_POLLS) a1 = ops->clock(c);
    const uint32_t c1 = ops->read(c, StockFexitCurrentCount);
    const uint64_t b1 = ops->clock(c);
    ops->write(c, StockFexitInitialCount, 0);
    return a1 - b0 >= STOCK_FEXIT_WAIT_UNITS && stock_fexit_rate(a0, c0, b0, a1, c1, b1, out);
}

#if HV_DBG_BOOT
static inline void stock_fexit_step(StockFexit *s, uint8_t step, const char *line)
{
    s->step = step;
    if (s->ops->mark) s->ops->mark(s->ops->context, line);
}
#endif

/** Prepare the calling processor's host for forced exits, once, before the
 * first guest entry. Preconditions: L1 on its own IDT `idt` (256 gates),
 * GIF = 0, RFLAGS.IF = 0, `s` cold.
 *
 * In order: read and keep what is about to change; TPR E0h, so that fixed
 * interrupts of classes 1-14 stay pending (they must exceed PPR, p. 1145;
 * with V_INTR_MASKING the APIC TPR governs physical interrupts while the
 * guest runs, p. 1018); mask both 8259s (ports 21h and A1h; ExtINT goes
 * straight to the core, p. 1141); software-enable the APIC with spurious
 * vector FFh (with ASE = 0 no LVT mask can be cleared, p. 1123); mask every
 * fixed or external LVT entry; the timer masked, dividing by 16 (Table 16-3,
 * p. 1132); the gates; VM_CR.R_INIT, so that an INIT the window releases is
 * #SX (p. 1070); the rate; a self-test one-shot taken through the window.
 * The self-test opens the window once the count reads 0, and again until the
 * timer's vector is taken: an outer hypervisor may show the count at 0 before
 * it posts the interrupt. When 10 ms have passed since arming it waits once
 * more, 10 ms from the clock read that showed it: L1 may have been descheduled
 * for all of the first wait. Then it gives up, or, should the reference
 * counter stand still, after STOCK_FEXIT_POLLS count reads and window passes.
 * With HV_DBG_BOOT three lines go out through ops->mark: HV:FEXIT:SETUP:APIC
 * before the first local APIC register is touched, HV:FEXIT:SETUP:VMCR before
 * VM_CR is written and HV:FEXIT:SETUP:TEST before the self-test, the first
 * time L1 takes an interrupt. If the machine halts with one of them as its last line, it
 * halted in that step or behind it, before the next line; behind VMCR comes
 * the rate measurement.
 * What is done to the host's interrupt sources (the 8259 masks, the LVT
 * masks, TPR) is meant for VMware nested SVM. Observed there
 * (journal/trials/283.md): the setup is accepted and no run ended on another
 * vector; what TPR held back does not show. Nothing is claimed for a physical
 * machine: what platform firmware leaves armed is not known.
 *
 * @param targets gate targets, StockDlGateTargets of stock_forced_exit.asm.
 * @return NULL, or the stop name: enter no guest then. Either way
 * stock_fexit_teardown() puts back what was changed. */
static inline const char *stock_fexit_setup(StockFexit *s, const StockFexitOps *ops, uint8_t *idt,
                                            const uint64_t targets[StockFexitGates])
{
    void *c = ops->context;
    s->ops = ops;
    HV_LOG_BOOT( stock_fexit_step(s, 1, "HV:FEXIT:SETUP:APIC\r\n"); );
    const uint32_t version = ops->read(c, StockFexitVersion);
    /* Extended APIC space: version bit 31; XLC = bits 23:16 of 400h (p. 1127). */
    const unsigned ext = version & 0x80000000u ? (ops->read(c, StockFexitExtFeature) >> 16) & 0xffu : 0;
    /* Max LVT Entries, bits 23:16, is the number of entries less one. */
    if (((version >> 16) & 0xffu) + 1u < StockFexitLegacyLvts || ext > StockFexitExtendedLvts)
        return "HOST TIMER LVT";
    s->ext = (uint8_t)ext;
    s->tpr = ops->read(c, StockFexitTpr);
    s->svr = ops->read(c, StockFexitSvr);
    s->divide = ops->read(c, StockFexitDivideConfig);
    for (unsigned i = 0; i < StockFexitLegacyLvts + ext; ++i) s->lvt[i] = ops->read(c, stock_fexit_lvt_offset(i));
    if (ops->in8) {
        s->pic[0] = ops->in8(c, 0x21);
        s->pic[1] = ops->in8(c, 0xa1);
    }
    s->vm_cr = ops->vm_cr_read(c);
    s->idt = idt;
    for (unsigned g = 0; g < StockFexitGates; ++g) {
        const volatile uint8_t *from = idt + 16u * stock_fexit_gate_vector(g);
        for (unsigned i = 0; i < 16; ++i) ((volatile uint8_t *)s->gates[g])[i] = from[i];
    }
    s->installed = 1;

    /* The host's interrupt sources, here and in the LVT loop below; put back
     * by stock_fexit_teardown(). Observed on VMware nested SVM only. */
    ops->write(c, StockFexitTpr, StockFexitPriority);
    if (ops->out8) {
        ops->out8(c, 0x21, 0xff);
        ops->out8(c, 0xa1, 0xff);
    }
    /* Spurious register: VEC 7:0, ASE 8 (p. 1135). */
    ops->write(c, StockFexitSvr, (s->svr & ~0xffu) | 0x100u | StockFexitSpuriousVector);
    for (unsigned i = 1; i < StockFexitLegacyLvts + ext; ++i)
        if (stock_fexit_lvt_silenced(s->lvt[i]))
            ops->write(c, stock_fexit_lvt_offset(i), (s->lvt[i] | 0x10000u) & ~STOCK_FEXIT_LVT_READONLY);
    /* Timer entry: VEC 7:0, M 16, TMM 17 = 0 one-shot; no message type (p. 1130). */
    ops->write(c, StockFexitTimerLvt, 0x10000u | StockFexitTimerVector);
    ops->write(c, StockFexitDivideConfig, 3); /* DV = 011b: by 16 */
    s->counts.self = (uint64_t)(uintptr_t)&s->counts;
    for (unsigned g = 0; g < StockFexitGates; ++g)
        stock_fexit_gate_target(idt + 16u * stock_fexit_gate_vector(g), stock_fexit_gate_vector(g), targets[g]);
    HV_LOG_BOOT( stock_fexit_step(s, 2, "HV:FEXIT:SETUP:VMCR\r\n"); );
    if (!(s->vm_cr & 2u)) ops->vm_cr_write(c, s->vm_cr | 2u); /* set already where several processors run */
    if (!(ops->vm_cr_read(c) & 2u)) return "HOST INIT REDIRECT";

    int measured = 0;
    for (unsigned t = 0; t < StockFexitTries; ++t) {
        StockFexitRate r;
        if (stock_fexit_measure(ops, &r) && (!measured || r.hi - r.lo < s->rate.hi - s->rate.lo)) {
            s->rate.lo = r.lo;
            s->rate.hi = r.hi;
            measured = 1;
        }
    }
    if (!measured) return "HOST TIMER RATE";

    HV_LOG_BOOT( stock_fexit_step(s, 3, "HV:FEXIT:SETUP:TEST\r\n"); );
    s->tested = 1;
    ops->write(c, StockFexitTimerLvt, StockFexitTimerVector);
    const uint64_t from = ops->clock(c);
    ops->write(c, StockFexitInitialCount, stock_fexit_count(STOCK_FEXIT_TEST_NS, s->rate.hi));
    StockFexitTook took = StockFexitTookNothing;
    uint64_t until = from + STOCK_FEXIT_WAIT_UNITS;
    int second = 0;
    for (uint64_t polls = 0; polls < STOCK_FEXIT_POLLS; ++polls) {
        /* Read before the passes and judged behind them: time lost during a
         * round does not end the test before another round has looked. */
        const uint64_t now = ops->clock(c);
        s->test_count = ops->read(c, StockFexitCurrentCount);
        if (!s->test_count) {
            took = stock_fexit_take(s, 0);
            if (took != StockFexitTookNothing && took != StockFexitTookSpurious) break;
            polls += StockFexitWindows;
        }
        if (now < until) continue;
        if (second) break;
        second = 1;
        until = now + STOCK_FEXIT_WAIT_UNITS;
    }
    s->test_units = ops->clock(c) - from;
    ops->write(c, StockFexitInitialCount, 0);
    if (took == StockFexitTookTimer) return 0;
    return took == StockFexitTookNothing || took == StockFexitTookSpurious ? "HOST TIMER" : stock_fexit_took_stop(took);
}

/** Put back what stock_fexit_setup changed, with the timer stopped: timer
 * entry and divide, the LVT masks it set, the spurious register, TPR, the
 * 8259 masks, VM_CR and the gates. Preconditions of the setup. No effect
 * when nothing was changed. */
static inline void stock_fexit_teardown(StockFexit *s)
{
    if (!s->installed) return;
    void *c = s->ops->context;
    s->ops->write(c, StockFexitInitialCount, 0);
    s->ops->write(c, StockFexitTimerLvt, s->lvt[0] & ~STOCK_FEXIT_LVT_READONLY);
    s->ops->write(c, StockFexitDivideConfig, s->divide);
    for (unsigned i = 1; i < (unsigned)StockFexitLegacyLvts + s->ext; ++i)
        if (stock_fexit_lvt_silenced(s->lvt[i]))
            s->ops->write(c, stock_fexit_lvt_offset(i), s->lvt[i] & ~STOCK_FEXIT_LVT_READONLY);
    s->ops->write(c, StockFexitSvr, s->svr);
    s->ops->write(c, StockFexitTpr, s->tpr);
    s->ops->out8(c, 0x21, s->pic[0]);
    s->ops->out8(c, 0xa1, s->pic[1]);
    s->ops->vm_cr_write(c, s->vm_cr);
    for (unsigned g = 0; g < StockFexitGates; ++g) {
        volatile uint8_t *to = s->idt + 16u * stock_fexit_gate_vector(g);
        for (unsigned i = 0; i < 16; ++i) to[i] = s->gates[g][i];
    }
    s->installed = 0;
    s->armed = 0;
    s->counting = 0;
}
#endif
