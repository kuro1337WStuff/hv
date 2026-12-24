/** @file The processors of the machine under the in-place hypervisor: the state of each, what
 * a message of the guest does in each state, the kick, and the gate before a change of the
 * nested map.
 *
 * The rule behind all of it: no processor runs the guest's code outside the hypervisor.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46; "MP" is the
 * MultiProcessor Specification 1.4 (Intel's). "Trial" is a measurement on VMware's nested
 * SVM and says nothing about a physical processor.
 *
 * Order of memory. A store and a later load of another word can pass each other, so where
 * two processors each write one word and then read the other's, the write is a locked one
 * (p. 654). There are eight such pairs, named at the functions: `inside` and the gate,
 * `inside` and `pending`, `inside` and `sending`, `inside` and `noted`, `inside` and `ready`,
 * `state` and `noted`, `state` and `sending`, `state` and `open`.
 *
 * Pure: no message is sent and nothing waits here. Host test: lab/tests/ip_smp_test.c, which
 * runs the functions against each other in every order of their shared accesses. It takes
 * each access as done at once, so it does not show that these writes have to be locked. */
#ifndef HV_IP_SMP_H
#define HV_IP_SMP_H
#include <stddef.h>
#include <stdint.h>
#include <intrin.h>
#include "ip_exit.h" /* ip_vmcb32, ip_vmcb64, ip_vmcb_put32, ip_vmcb_put64 */

/** Stands before every shared access, for the host test. */
#ifndef IP_SMP_STEP
#define IP_SMP_STEP() ((void)0)
#endif

/* ---- states ---- */
typedef enum {
    IpSmpForeign,  /**< where the firmware left it; the guest has sent it nothing. A zeroed record */
    IpSmpInited,   /**< in the INIT state: waits for a STARTUP */
    IpSmpStarting, /**< a STARTUP with the hypervisor's page is out */
    IpSmpGuest,    /**< has a VMCB; in guest mode (`inside`) or in its exit code */
    IpSmpLeaving,  /**< the guest has sent it an INIT; VM_CR.R_INIT is still 1 */
    IpSmpReady,    /**< R_INIT is 0 and GIF is 1: the next INIT is a real one */
    IpSmpReset,    /**< the real INIT is out, and nobody has seen yet that it was taken */
    IpSmpStopped,  /**< halted until the reset, with GIF = 1: ip_halt() */
    IpSmpStates
} IpSmpState;

/** One processor. Zeroed by the loader; `id` is written once. A line of its own for each,
 * so that the exits of one do not take the line of another. */
typedef struct {
    volatile long state;   /**< IpSmpState, by ip_smp_move() and ip_smp_stopped() only */
    volatile long inside;  /**< between ip_smp_enter() and ip_smp_left() */
    volatile long pending; /**< a kick is on its way */
    volatile long noted;   /**< NMIs of the guest that wait for an entry: IpSmpNoted */
    volatile long sending; /**< senders between ip_smp_send_begin() and ip_smp_send_end() */
    volatile long beat;    /**< counts while the processor waits in IpSmpReady */
    volatile long asked;   /**< somebody waits until it has had GIF = 1: ip_smp_ask() */
    volatile long extra;   /**< STARTUPs since its start that found it in the guest: ip_smp_extra() */
    /* Its own from here on: no other processor reads or writes these. */
    long seen;             /**< epoch of the map at its last VMRUN */
    uint32_t id;           /**< APIC ID */
    uint64_t iret;         /**< RIP of the IRET that ends the guest's NMI handler */
    uint64_t debug_rip;    /**< RIP of the last entry, if `debug` */
    uint8_t waiting;       /**< an NMI for the guest that is not injected yet */
    uint8_t masked;        /**< IpSmpMask */
    uint8_t debug;         /**< the last entry injected a #DB */
    uint8_t fill[69];
} IpSmpCpu;
_Static_assert(sizeof(IpSmpCpu) == 128, "whole lines");

/** The bits of `noted`. Both are one NMI for the guest at the next entry. They differ in what
 * an INIT does to them. */
typedef enum {
    IpSmpNotedSent = 1, /**< a message of the guest: behind an INIT it is for the next start */
    IpSmpNotedKick = 2  /**< it was counted as a kick: it arrived before the INIT and ends with
                         * the code that ran then, see ip_smp_fresh() */
} IpSmpNoted;

/** What all processors share. */
typedef struct {
    volatile long lock;   /**< the map lock: 0, or the index of its owner + 1 */
    volatile long closed; /**< the gate: nobody may enter the guest */
    volatile long epoch;  /**< changes of the map so far */
    volatile long stop;   /**< 0, or the index of the processor that stopped the machine + 1 */
    volatile long ready;  /**< processors in IpSmpReady; for a moment one more, never one less */
    volatile long open;   /**< the guest may write the xAPIC page itself: ip_smp_page() */
} IpSmpBoard;

/** May a processor go from one state to the other? Bit `to` of ip_smp_next[from]. */
static const uint8_t ip_smp_next[IpSmpStates] = {
    1u << IpSmpInited,   /* the sender of an INIT */
    1u << IpSmpStarting, /* the sender of a STARTUP: from here only, see ip_smp_table */
    1u << IpSmpGuest,    /* the processor itself */
    1u << IpSmpLeaving,  /* the sender of an INIT, or the processor itself after its #SX */
    1u << IpSmpReady,    /* the processor itself, once `pending` is 0 */
    1u << IpSmpReset,    /* processor 0, before it sends the real INIT */
    1u << IpSmpInited,   /* processor 0, once ip_smp_taken() says so */
    0};

/** @return 1 if this call made the step; 0 if the state was another one or the step is none. */
static inline int ip_smp_move(IpSmpCpu *c, IpSmpState from, IpSmpState to)
{
    if (!(ip_smp_next[from] >> to & 1)) return 0;
    IP_SMP_STEP();
    return _InterlockedCompareExchange(&c->state, to, from) == (long)from;
}
/** From any state, by the processor itself. */
static inline void ip_smp_stopped(IpSmpCpu *c) { IP_SMP_STEP(); _InterlockedExchange(&c->state, IpSmpStopped); }

/** The step to IpSmpReady, by the processor itself; then it kicks processor 0. That one reads
 * `ready` at every entry, behind the locked write of its `inside`, and looks at the state of
 * each processor only if it is not 0. Counted before the step, so the count is never too small.
 * Is it ahead of the state, processor 0 finds nobody and enters: the kick is still to come.
 * @return 1 if this call made the step. */
static inline int ip_smp_get_ready(IpSmpBoard *b, IpSmpCpu *c)
{
    IP_SMP_STEP();
    _InterlockedIncrement(&b->ready);
    if (ip_smp_move(c, IpSmpLeaving, IpSmpReady)) return 1;
    IP_SMP_STEP();
    _InterlockedDecrement(&b->ready);
    return 0;
}
/** The step from there, by processor 0 before it sends the real INIT.
 * @return 1 if this call made the step. */
static inline int ip_smp_begin_reset(IpSmpBoard *b, IpSmpCpu *c)
{
    if (!ip_smp_move(c, IpSmpReady, IpSmpReset)) return 0;
    IP_SMP_STEP();
    _InterlockedDecrement(&b->ready);
    return 1;
}

/* ---- messages ---- */
typedef enum {
    IpSmpInit, IpSmpStartup, IpSmpNmi,
    IpSmpOther /**< goes out as it is, without a look at any state */
} IpSmpKind;

typedef struct {
    uint32_t low;      /**< ICR bits 31:0 as the guest wrote them */
    uint32_t dest;     /**< 8 bits in xAPIC mode, 32 in x2APIC mode */
    uint8_t kind;      /**< IpSmpKind */
    uint8_t shorthand; /**< bits 19:18 */
    uint8_t logical;   /**< the destination is a logical one */
    uint8_t x2;
} IpSmpMessage;

typedef enum {
    IpSmpNo, IpSmpYes,
    IpSmpMaybe /**< a logical destination in xAPIC mode: only the target's LDR says it */
} IpSmpHit;

/** Is the processor with this APIC ID a target?
 *
 * Shorthands: p. 1138; with 1xb the destination mode is ignored. All ones is the broadcast
 * in both destination modes: FFh (pp. 1139, 1140), FFFFFFFFh in x2APIC mode (pp. 1154,
 * 1156). Logical in x2APIC mode: cluster ID[19:4] in bits 31:16, and bit ID[3:0] (p. 1156).
 * @param self APIC ID of the sender. */
static inline IpSmpHit ip_smp_addressed(const IpSmpMessage *m, uint32_t id, uint32_t self)
{
    switch (m->shorthand) {
    case 1: return id == self ? IpSmpYes : IpSmpNo;
    case 2: return IpSmpYes;
    case 3: return id != self ? IpSmpYes : IpSmpNo;
    }
    if (m->dest == (m->x2 ? UINT32_MAX : 0xffu)) return IpSmpYes;
    if (!m->logical) return m->dest == id ? IpSmpYes : IpSmpNo;
    if (!m->x2) return IpSmpMaybe;
    return m->dest >> 16 == (id >> 4 & 0xffff) && (m->dest >> (id & 15) & 1) ? IpSmpYes : IpSmpNo;
}

/** Read an ICR (format p. 1136, x2APIC p. 1155).
 *
 * An INIT with trigger mode level and L = 0 is the de-assert that MP p. 78 asks for. Table
 * 16-4 (p. 1138) does not list it. It changes no state here and goes out as it is.
 * @param dest ICR bits 63:56 in xAPIC mode, bits 63:32 in x2APIC mode.
 * @param self APIC ID of the sender.
 * @return NULL; "LOGICAL INIT", "LOGICAL STARTUP": the targets are not looked up here;
 *         "INIT TO ITSELF", a broadcast that includes the sender among them. */
static inline const char *ip_smp_parse(uint32_t low, uint32_t dest, int x2, uint32_t self, IpSmpMessage *m)
{
    const unsigned type = low >> 8 & 7;
    m->low = low;
    m->dest = dest;
    m->x2 = x2 != 0;
    m->shorthand = (uint8_t)(low >> 18 & 3);
    m->logical = !m->shorthand && (low >> 11 & 1);
    m->kind = type == 4 ? IpSmpNmi : type == 5 ? IpSmpInit : type == 6 ? IpSmpStartup : IpSmpOther;
    if (type == 5 && (low & 0xc000) == 0x8000) m->kind = IpSmpOther;
    if (m->kind == IpSmpStartup && m->logical) return "LOGICAL STARTUP";
    if (m->kind != IpSmpInit) return 0;
    if (m->logical) return "LOGICAL INIT";
    return ip_smp_addressed(m, self, self) == IpSmpNo ? 0 : "INIT TO ITSELF";
}

typedef enum {
    IpSmpSend,   /**< goes out as the guest wrote it */
    IpSmpDrop,   /**< changes nothing on the machine either: not sent */
    IpSmpTell,   /**< not sent, and a line */
    IpSmpStart,  /**< ip_smp_move() to IpSmpStarting, then a STARTUP with the hypervisor's page */
    IpSmpNote,   /**< ip_smp_note() instead of a message */
    IpSmpWait,   /**< wait until the state is another one, then ask again */
    IpSmpRestart, /**< an INIT for processor 0: execution at the reset vector (p. 1020) */
    IpSmpGive    /**< ip_smp_give(), then kicks until ip_smp_given() */
} IpSmpAct;

/** What becomes of a message, by the state of its target.
 *
 * STARTUP. Only a processor in the INIT state is started. One that has not taken its INIT
 * yet loses the STARTUP (trial 396, 10 of 10), so the three states before it wait. Outside
 * the INIT state a STARTUP does nothing (trial 382); the APM does not say so, and MP p. 79
 * allows one "only one time after RESET or after an INIT". A foreign processor that got no
 * INIT from the guest is not started past the hypervisor: a line instead.
 *
 * NMI. In the INIT state it would be "held pending until the STARTUP IPI has been accepted"
 * (p. 1137), and then run the guest's vector on the hypervisor's start page. So none goes
 * out to a processor on its way there, and it is injected at the first entry. To one in the
 * guest none goes out either: x2APIC mode has no delivery status (p. 1155), so nobody could
 * say that it has arrived before a later INIT does. It is left in `noted`, and a kick, whose
 * arrival `pending` shows, takes the processor out for it. One for a foreign processor goes
 * out in xAPIC mode: nothing of the hypervisor runs there, and the sender waits until it has
 * arrived. In x2APIC mode nobody could say that it arrives before an INIT that follows, so it
 * is not sent, and a line says so.
 *
 * INIT. One that is sent to a processor in the INIT state may be held by the same sentence
 * and would then reset the start code. The state is the same without it: not sent. */
static const uint8_t ip_smp_table[3][IpSmpStates] = {
    /*  foreign    inited      starting   guest      leaving    ready      reset      stopped */
    {IpSmpSend, IpSmpDrop,  IpSmpWait, IpSmpSend, IpSmpDrop, IpSmpDrop, IpSmpDrop, IpSmpDrop},
    {IpSmpTell, IpSmpStart, IpSmpDrop, IpSmpDrop, IpSmpWait, IpSmpWait, IpSmpWait, IpSmpDrop},
    {IpSmpSend, IpSmpNote,  IpSmpNote, IpSmpGive, IpSmpNote, IpSmpNote, IpSmpNote, IpSmpDrop}};

/** @param kind  not IpSmpOther.
 * @param first the target is processor 0.
 * @param x2    the sender is in x2APIC mode. */
static inline IpSmpAct ip_smp_judge(IpSmpKind kind, IpSmpState state, int first, int x2)
{
    if (kind == IpSmpInit && first && state != IpSmpStopped) return IpSmpRestart;
    if (kind == IpSmpNmi && state == IpSmpForeign && x2) return IpSmpTell;
    return (IpSmpAct)ip_smp_table[kind][state];
}

/** The state an INIT that goes out leads to. The sender makes the step first, then waits
 * until `sending` is 0, and only then sends. */
static inline IpSmpState ip_smp_after_init(IpSmpState state) { return state == IpSmpGuest ? IpSmpLeaving : IpSmpInited; }

/** That step, by the sender of the INIT or by the processor itself after its #SX. An NMI that
 * is still in `noted` was for the code that ends here. It must not run in the next start, so
 * it counts as taken just before the INIT. A foreign processor has none there: what is noted
 * behind its step is for its first start and stays.
 * @return 1 if this call made the step. */
static inline int ip_smp_init_step(IpSmpCpu *c, IpSmpState from)
{
    if (!ip_smp_move(c, from, ip_smp_after_init(from))) return 0;
    if (from != IpSmpGuest) return 1;
    IP_SMP_STEP();
    _InterlockedExchange(&c->noted, 0);
    return 1;
}

/** Around every message to this target that depends on its state, and around a kick: begin,
 * read the state, send, wait for an idle ICR, end. Before an INIT that will be taken for real
 * somebody waits for 0, behind the step of the state: the sender of the INIT for a foreign
 * processor, else the processor itself (ip_smp_calm()). An NMI that was judged by the old
 * state is then at the target before the INIT is, and not in the INIT state. */
static inline void ip_smp_send_begin(IpSmpCpu *c) { IP_SMP_STEP(); _InterlockedIncrement(&c->sending); }
static inline void ip_smp_send_end(IpSmpCpu *c) { IP_SMP_STEP(); _InterlockedDecrement(&c->sending); }

/** Must a message that goes out have left before ip_smp_send_end()? An NMI, see there. An INIT
 * for a processor in the guest as well, with its step of the state: another INIT, of a device
 * or of SMM, can make the target leave in between, and the one that is still to come would find
 * R_INIT = 0 and be a real one that processor 0 has not sent. An INIT for a foreign processor
 * goes out behind ip_smp_send_end(), for its sender waits until `sending` is 0. */
static inline int ip_smp_send_inside(IpSmpKind kind, IpSmpState state) { return kind == IpSmpNmi || state == IpSmpGuest; }

/** May an NMI with a logical destination go out as the guest wrote it, as far as this processor
 * is concerned? Nobody knows whether it is a target, so it cannot be left in `noted`. Asked
 * between ip_smp_send_begin() and ip_smp_send_end(), with the message in between as well. */
static inline int ip_smp_raw_nmi(const IpSmpCpu *c)
{
    IP_SMP_STEP();
    const long state = c->state;
    return state == IpSmpGuest || state == IpSmpForeign;
}

/** Leave an NMI for the first entry.
 * @return 1: the target will find it. 0: it has entered its first guest code or was never
 *         on its way there, and has not seen it: judge the message again. */
static inline int ip_smp_note(IpSmpCpu *c)
{
    IP_SMP_STEP();
    _InterlockedOr(&c->noted, IpSmpNotedSent);
    IP_SMP_STEP();
    const long state = c->state;
    if (state != IpSmpGuest && state != IpSmpForeign) return 1;
    IP_SMP_STEP();
    return !(_InterlockedAnd(&c->noted, ~(long)IpSmpNotedSent) & IpSmpNotedSent);
}

/** Leave an NMI for a processor in the guest. Then ip_smp_kick() until a kick is out or
 * ip_smp_given() says that none is needed. */
static inline void ip_smp_give(IpSmpCpu *c) { IP_SMP_STEP(); _InterlockedOr(&c->noted, IpSmpNotedSent); }
/** @return 1: the processor has the NMI, or is outside and looks at `noted` behind the locked
 *         write of `inside` with which it enters. */
static inline int ip_smp_given(const IpSmpCpu *c)
{
    IP_SMP_STEP();
    if (!c->inside) return 1;
    IP_SMP_STEP();
    return !c->noted;
}

/** Has the processor that was `ready` taken the real INIT? It counts `beat` up while it
 * waits, and in the INIT state it no longer does. Ask once per poll.
 * What it does not show: in SMM the count stands still as well, and there an INIT is not
 * recognized (p. 800). Then the STARTUP is lost and is sent again at the end of its bound.
 * @param last,still the caller's, *still = 0 at the start.
 * @param polls that many equal readings in a row. */
static inline int ip_smp_taken(const IpSmpCpu *c, long *last, uint32_t *still, uint32_t polls)
{
    IP_SMP_STEP();
    const long now = c->beat;
    *still = now == *last ? *still + 1 : 0;
    *last = now;
    return *still >= polls;
}

/** The first processor in this state, or `count`. */
static inline uint32_t ip_smp_find(const IpSmpCpu *cpu, uint32_t count, IpSmpState state)
{
    uint32_t i = 0;
    for (; i < count; ++i) {
        IP_SMP_STEP();
        if (cpu[i].state == (long)state) break;
    }
    return i;
}

/* ---- the kick ---- */
/** Must an NMI be sent, to get this processor out of the guest? Whoever waits for it asks
 * again at every poll: the answer is 1 only for the one that turns `pending` from 0 to 1.
 * So two are on their way only if an NMI of the guest was counted as the first before that
 * one was sent. If those two merge in the target, the guest's is lost (ip_smp_nmi_ours()).
 * Asking once is not enough. Another sender can hold the bit, find the processor outside and
 * take the bit back, while the processor has entered in between; nobody would have sent.
 *
 * `pending` does not say that the kick has arrived: an NMI of the guest can be taken for it
 * before it is sent. So the kicker counts in `sending` as well. While one is on its way
 * another poll writes nothing: two that wait would keep the line from the target.
 *
 * A kicker that takes the bit back and finds it 0 has sent nothing, so the NMI that was
 * counted as its kick was the guest's. It is left in `noted`. The target finds it there at
 * its next entry; if it has entered already, the next poll of the kicker gets it out. If the
 * target has left for an INIT meanwhile, the bit is dropped before the next start.
 * @return 1: send one, now, and then ip_smp_send_end(). 0: it is outside, or one is on its
 *         way. */
static inline int ip_smp_kick(IpSmpCpu *c)
{
    IP_SMP_STEP();
    if (!c->inside) return 0;
    IP_SMP_STEP();
    if (c->pending) return 0;
    ip_smp_send_begin(c);
    IP_SMP_STEP();
    if (!_InterlockedExchange(&c->pending, 1)) {
        IP_SMP_STEP();
        if (c->inside) return 1;
        IP_SMP_STEP();
        if (!_InterlockedExchange(&c->pending, 0)) {
            IP_SMP_STEP();
            _InterlockedOr(&c->noted, IpSmpNotedKick);
        }
    }
    ip_smp_send_end(c);
    return 0;
}

/** By the NMI gate of the host. With GIF = 0 an NMI is "held pending" (p. 1015); the APM does
 * not say whether a second one is kept beside it. If a kick and an NMI of the guest merge,
 * that one counts as the kick, and the guest's is lost.
 * @return 1: it was a kick. 0: the guest's. */
static inline int ip_smp_nmi_ours(IpSmpCpu *c) { IP_SMP_STEP(); return _InterlockedExchange(&c->pending, 0) != 0; }

/** Has every NMI for this processor left its sender? Asked by the processor itself between
 * IpSmpLeaving and IpSmpReady, with `inside` = 0: from then on nobody sends it one. Behind
 * the answer 1 it needs one more moment with GIF = 1, before its step to IpSmpReady. An NMI
 * that is still held then would lose against the real INIT, which has the higher priority
 * (Table 8-9, p. 728), and stay pending in the INIT state (p. 1137).
 * No start clears `pending`: that could clear the bit of a new kick. */
static inline int ip_smp_calm(const IpSmpCpu *c)
{
    IP_SMP_STEP();
    if (c->sending) return 0;
    IP_SMP_STEP();
    return !c->pending;
}

/* ---- the gate ---- */
/** Take the map lock if it is free. No queue: one that is sent an INIT gives its try up. */
static inline int ip_smp_lock(IpSmpBoard *b, uint32_t me)
{
    IP_SMP_STEP();
    return !_InterlockedCompareExchange(&b->lock, (long)me + 1, 0);
}
static inline void ip_smp_unlock(IpSmpBoard *b) { IP_SMP_STEP(); _InterlockedExchange(&b->lock, 0); }

/** Close the gate, with the lock held. Then ip_smp_kick() every other processor until
 * ip_smp_inside() finds none. */
static inline void ip_smp_close(IpSmpBoard *b) { IP_SMP_STEP(); _InterlockedExchange(&b->closed, 1); }

/** @return the first processor that is still in the guest, or `count`. */
static inline uint32_t ip_smp_inside(const IpSmpCpu *cpu, uint32_t count)
{
    uint32_t i = 0;
    for (; i < count; ++i) {
        IP_SMP_STEP();
        if (cpu[i].inside) break;
    }
    return i;
}

/** Open the gate. The epoch first: stores of one processor are seen in their order, and the
 * reader loads in the other one (p. 653).
 * @param changed the map asks for a flush. */
static inline void ip_smp_open(IpSmpBoard *b, int changed)
{
    IP_SMP_STEP();
    if (changed) _InterlockedIncrement(&b->epoch);
    IP_SMP_STEP();
    _InterlockedExchange(&b->closed, 0);
}

typedef enum {
    IpSmpEnterGo,    /**< VMRUN has to follow */
    IpSmpEnterFlush, /**< the same, with TLB_CONTROL set: the map has changed (p. 1014) */
    IpSmpEnterHeld   /**< the gate is closed or the machine has stopped; `inside` is 0 again */
} IpSmpEnter;

/** The last question before VMRUN. The first look at the gate writes nothing: a waiter that
 * set `inside` at every try could be kicked at every try, and the changer might never find
 * it outside. The second look, behind the locked write, is the one that counts.
 * @param epoch written unless held; `seen` gets it from ip_smp_entry_gate(). */
static inline IpSmpEnter ip_smp_enter(const IpSmpBoard *b, IpSmpCpu *c, long *epoch)
{
    IP_SMP_STEP();
    if (b->closed) return IpSmpEnterHeld;
    IP_SMP_STEP();
    _InterlockedExchange(&c->inside, 1);
    IP_SMP_STEP();
    const long closed = b->closed;
    IP_SMP_STEP();
    if (closed || b->stop) {
        IP_SMP_STEP();
        _InterlockedExchange(&c->inside, 0);
        return IpSmpEnterHeld;
    }
    IP_SMP_STEP();
    *epoch = b->epoch;
    return *epoch == c->seen ? IpSmpEnterGo : IpSmpEnterFlush;
}

/** After ip_smp_enter() has let the processor through, the last thing before VMRUN: does the
 * VMCB flush what the map no longer says? Counts the epoch as seen.
 * @return NULL, or "ENTRY STALE MAP". */
static inline const char *ip_smp_entry_gate(IpSmpCpu *c, const uint8_t *vmcb, long epoch)
{
    if (epoch != c->seen && !vmcb[0x05c]) return "ENTRY STALE MAP";
    c->seen = epoch;
    return 0;
}

/* ---- the xAPIC page ---- */
/** The guest may write the page itself while every processor runs its code under the
 * hypervisor: an INIT is a #SX then, and nobody is in the INIT state, where a STARTUP that
 * nobody has seen would start the guest's code outside. Both changes are made with the map
 * lock held.
 *
 * To open: ip_smp_all_guest(), then ip_smp_page(b, 1), and only then the right in the map.
 * Whoever can write the page finds `open` set at its next exit (p. 653), and waits there for
 * its idle ICR before ip_smp_left(). To close, by a processor that leaves, behind its step to
 * IpSmpLeaving: the gate closed and everybody outside, then ip_smp_ask() for each of the
 * others and ip_smp_answered(), then the right away, ip_smp_page(b, 0), and the gate open with
 * a flush. */
static inline void ip_smp_page(IpSmpBoard *b, int open) { IP_SMP_STEP(); _InterlockedExchange(&b->open, open); }
static inline int ip_smp_page_open(const IpSmpBoard *b) { IP_SMP_STEP(); return b->open != 0; }

/** An INIT that is on its way by an exit does not hide here: its sender makes the step of the
 * state first. */
static inline int ip_smp_all_guest(const IpSmpCpu *cpu, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        IP_SMP_STEP();
        if (cpu[i].state != IpSmpGuest) return 0;
    }
    return 1;
}

/** Ask a processor that is outside the guest for a moment with GIF = 1. An INIT that it has
 * accepted is taken there, and its state says so. Without that a STARTUP that follows would
 * find it in IpSmpGuest and be dropped. */
static inline void ip_smp_ask(IpSmpCpu *c) { IP_SMP_STEP(); _InterlockedExchange(&c->asked, 1); }
/** @return 1: it has had one since, or it has left the guest for good. */
static inline int ip_smp_answered(const IpSmpCpu *c)
{
    IP_SMP_STEP();
    if (!c->asked) return 1;
    IP_SMP_STEP();
    return c->state != IpSmpGuest;
}
/** By the processor itself, around its moment with GIF = 1. Read before it: a question that
 * comes in between is for the next one. */
static inline long ip_smp_asked(const IpSmpCpu *c) { IP_SMP_STEP(); return c->asked; }
static inline void ip_smp_answer(IpSmpCpu *c, long asked)
{
    if (!asked) return;
    IP_SMP_STEP();
    _InterlockedExchange(&c->asked, 0);
}

/** Asked behind every opening with the lock held, and before a STARTUP goes out, behind the step
 * to IpSmpStarting: of `state` and `open` one of the two sees what the other wrote. Before its
 * step to IpSmpReady a processor asks ip_smp_page_open() alone: its own state still allows an
 * open page there.
 * @return NULL, or "APIC PAGE OPEN": the guest can write the page while a processor is, or is
 *         about to be, where a raw message starts it outside the hypervisor. */
static inline const char *ip_smp_page_gate(const IpSmpBoard *b, const IpSmpCpu *cpu, uint32_t count)
{
    if (!ip_smp_page_open(b)) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        IP_SMP_STEP();
        const long state = cpu[i].state;
        if (state != IpSmpGuest && state != IpSmpLeaving && state != IpSmpStopped) return "APIC PAGE OPEN";
    }
    return 0;
}

/** First after every #VMEXIT, and after an ip_smp_enter() that no VMRUN follows. */
static inline void ip_smp_left(IpSmpCpu *c) { IP_SMP_STEP(); _InterlockedExchange(&c->inside, 0); }

/* ---- the stop ---- */
typedef enum {
    IpSmpStopFirst, /**< this processor stops the machine now */
    IpSmpStopOwn,   /**< it did so before: a fault in the output of its stop, or the second step */
    IpSmpStopOther  /**< another one did */
} IpSmpStop;

/** Claim the stop of the machine. */
static inline IpSmpStop ip_smp_stop(IpSmpBoard *b, uint32_t me)
{
    IP_SMP_STEP();
    const long owner = _InterlockedCompareExchange(&b->stop, (long)me + 1, 0);
    return !owner ? IpSmpStopFirst : owner == (long)me + 1 ? IpSmpStopOwn : IpSmpStopOther;
}

/* ---- the guest's NMI ---- */
/** An injected NMI does not hold back the next one (p. 1016), while on the machine the next
 * one waits "until an IRET instruction is executed to completion" (p. 708). */
typedef enum {
    IpSmpOpen,
    IpSmpHandler,  /**< injected; the IRET is intercepted */
    IpSmpReturning /**< exit 74h was at the IRET, which has not executed yet */
} IpSmpMask;
enum { IpSmpV3Iret = 1u << 20 };                       /**< intercept at 00Ch (p. 1242) */
#define IP_EVENT_NMI UINT64_C(0x80000200)              /* type 2, the vector is ignored (p. 1017) */

/** Before every entry. Something else that is to be injected goes first. A #DB is noted for
 * ip_smp_event_back(), for the exit clears EVENTINJ (p. 1835). */
static inline void ip_smp_nmi_entry(IpSmpCpu *c, uint8_t *vmcb)
{
    c->debug = ip_vmcb64(vmcb, 0x0a8) == IP_EVENT_DB;
    c->debug_rip = ip_vmcb64(vmcb, 0x578);
    IP_SMP_STEP();
    if (c->noted && _InterlockedExchange(&c->noted, 0)) c->waiting = 1;
    if (!c->waiting || c->masked || (ip_vmcb32(vmcb, 0x0a8) >> 31)) return;
    ip_vmcb_put64(vmcb, 0x0a8, IP_EVENT_NMI);
    ip_vmcb_put32(vmcb, 0x00c, ip_vmcb32(vmcb, 0x00c) | IpSmpV3Iret);
    c->waiting = 0;
    c->masked = IpSmpHandler;
}

/** After every exit, before its answer changes RIP. An exit at the same RIP leaves it open
 * whether the IRET has executed, and counts as not. An IRET that faults keeps NMIs masked
 * until the IRET of the fault's handler (p. 708); here they are open from the first exit in
 * that handler on. */
static inline void ip_smp_nmi_exit(IpSmpCpu *c, uint8_t *vmcb)
{
    const uint64_t rip = ip_vmcb64(vmcb, 0x578);
    if (c->masked == IpSmpHandler && ip_vmcb64(vmcb, 0x070) == 0x74) {
        c->masked = IpSmpReturning;
        c->iret = rip;
        ip_vmcb_put32(vmcb, 0x00c, ip_vmcb32(vmcb, 0x00c) & ~(uint32_t)IpSmpV3Iret);
    } else if (c->masked == IpSmpReturning && rip != c->iret) c->masked = IpSmpOpen;
}

/** An exit for an event from outside (61h, 5Eh) interrupted the delivery of another one: that
 * one is no longer pending anywhere and goes back into EVENTINJ (pp. 993-994, 1016). After
 * ip_exit_begin().
 *
 * A #DB that the last entry injected is taken "before executing the first guest instruction"
 * (p. 1016), so while it is delivered RIP is still that of the entry, and it can be injected
 * again. Not told apart from it: an INT1 at this same RIP, once the handler of the injected
 * one has returned there without any exit. That guest gets one #DB more.
 * @return NULL; "EXIT IN SOFTWARE INTERRUPT": INTn, INT3 or INTO, which need the RIP behind
 *         the instruction, and nRIP is zero after these exits (p. 993); "EXIT IN DEBUG
 *         EXCEPTION": any other vector 1 can come from INT1, which cannot be injected
 *         (p. 1016), and EXITINTINFO calls that one an exception like the others (p. 994). */
static inline const char *ip_smp_event_back(const IpSmpCpu *c, uint8_t *vmcb)
{
    const uint64_t event = ip_vmcb64(vmcb, 0x088);
    const unsigned type = event >> 8 & 7, vector = event & 0xff;
    if (!(event >> 31 & 1)) return 0;
    if (type == 4 || (type == 3 && (vector == 3 || vector == 4))) return "EXIT IN SOFTWARE INTERRUPT";
    if (type == 3 && vector == 1) {
        if (!c->debug || ip_vmcb64(vmcb, 0x578) != c->debug_rip) return "EXIT IN DEBUG EXCEPTION";
        ip_vmcb_put64(vmcb, 0x0a8, IP_EVENT_DB); /* the error code is undefined without EV (p. 994) */
        return 0;
    }
    ip_vmcb_put64(vmcb, 0x0a8, event & UINT64_C(0xffffffff80000fff));
    return 0;
}

/** A STARTUP is dropped because its target is in the guest. The first one behind a start is
 * the second of the two that MP p. 77 asks for. Another one can belong to an INIT that the
 * target has not taken yet, and then the guest waits for a processor that never comes.
 * @return 1: worth a line. */
static inline int ip_smp_extra(IpSmpCpu *c) { IP_SMP_STEP(); return _InterlockedIncrement(&c->extra) > 1; }

/** For a new start, by the sender that has made the step to IpSmpStarting and before its
 * STARTUP goes out: of two senders only one gets here, and the target does not run yet.
 * `pending` and `sending` stay: other processors may be at work on them.
 *
 * Call it once `sending` has been 0 behind that step. A kicker that got an NMI of the code
 * before the INIT counted as its kick has then left it in `noted`, and it is dropped here.
 * Dropped any earlier, the kicker could still come. A message that was left there behind the
 * INIT is for this start and stays.
 *
 * `asked` can be left over from a closing that found the processor on its way out. The next
 * one could take a moment before its own question for the answer. Nobody asks now: the page
 * is closed while a processor starts. */
static inline void ip_smp_fresh(IpSmpCpu *c)
{
    IP_SMP_STEP();
    _InterlockedAnd(&c->noted, ~(long)IpSmpNotedKick);
    IP_SMP_STEP();
    _InterlockedExchange(&c->asked, 0);
    c->extra = 0;
    c->waiting = 0;
    c->masked = IpSmpOpen;
    c->iret = 0;
}
#endif
