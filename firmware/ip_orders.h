/** @file Orders about hidden breakpoints: the wire's slot 37, answered by the in-place hypervisor
 * only (ip_exit_order() in ip_breakpoint.h) and only in an image with HV_WIRE = 1. For the bench:
 * whoever can send a request can send these, at every privilege level.
 *
 * Carrier: VMMCALL with the registers of stock_hypercall.h, inside a session of class DIAG that
 * the same sender has established. The sequence goes on by one for each accepted order.
 *
 *   data of RCX    bits 3:0 the order, 5:4 the site, 7:6 the privilege level, 23:8 a processor or
 *                  the number of a word, 35:24 zero
 *   answer         R10 = REJECTED: no order, or not in its turn; RAX is the wire's failure and
 *                  the sequence stays. Else R10 = ACCEPTED, and RAX = 0: done. RAX = 1: refused,
 *                  and RDX and R8 hold the name of the reason, 16 characters.
 *
 *   order          takes                        answers in RDX, R8, R9
 *   Ask            -                            the process that asks, as Arm takes it; processors;
 *                                               exits of this processor so far
 *   Arm            RDX = linear address,        site; its ID; 0. With 1 in the place of the processor
 *                  R8 = process, CPL            it hits only in the root of a watched process; an image
 *                                               without HV_VIEWS refuses that: "SITE NO VIEWS"
 *   Disarm         site                         site; its ID; 0
 *   Site           site                         IpDebugDown; ID, 0 for never armed; processors
 *                                               that have it in a register now
 *   Count          site, processor              hits; interrupted; foreign (IpDebugCount)
 *   Take           -                            1: the oldest record is in hand, 0: there is none;
 *                                               records lost so far; 0
 *   Words          number of the first word     three words of the record in hand, 0 behind its end
 *   Waits          site, processor              times that the guest has left it no register there;
 *                                               1: it has none now; kicked (IpDebugCount). With
 *                                               waits above 0, hits can be missing, and nobody has
 *                                               counted them
 *
 * A process is its CR3 without bits 11:0. Counts outlive the site until its place is armed again.
 * Arm and Disarm take every processor out of the guest for a moment and print a line, within the
 * bound of ip_site_line(); the others print none. Host test: lab/tests/ip_orders_test.c. */
#ifndef HV_IP_ORDERS_H
#define HV_IP_ORDERS_H
#include <stddef.h>
#include "ip_debug.h"
#include "stock_hypercall.h"

#define HV_WIRE_SLOT_SITES 37u

typedef enum {
    IpOrderAsk, IpOrderArm, IpOrderDisarm, IpOrderSite, IpOrderCount, IpOrderTake, IpOrderWords, IpOrderWaits, IpOrderKinds
} IpOrderKind;
enum { IpRecordWords = sizeof(IpDebugRecord) / 8 };
_Static_assert(sizeof(IpDebugRecord) % 8 == 0, "a record is whole words");

typedef struct {
    IpOrderKind kind;
    unsigned site, cpl, index;
} IpOrder;

/** The data of a request. */
static inline uint64_t ip_order_pack(IpOrderKind kind, unsigned site, unsigned cpl, unsigned index)
{
    return (uint64_t)kind | (uint64_t)(site & 3) << 4 | (uint64_t)(cpl & 3) << 6 | (uint64_t)(index & 0xffff) << 8;
}
/** Is a VMMCALL with these registers for slot 37? Then nobody else gets it, accepted or not. */
static inline int ip_order_is(uint64_t rax, uint64_t rcx, uint64_t r10, uint64_t r11)
{
    return rax == 1 && r10 == HV_WIRE_SENTINEL && r11 && rcx >> 58 == HV_WIRE_SLOT_SITES;
}
/** Take the next order of the session.
 * @param session changed on acceptance only. The caller holds its lock.
 * @return 0: refused by the rules of the wire (stock_wire_dispatch()), or no order. */
static inline int ip_order_next(StockHvSession *session, uint64_t rcx, uint64_t r11, unsigned cpl, IpOrder *order)
{
    unsigned slot;
    UINT32 seq;
    UINT64 data;
    stock_wire_unpack(rcx, &slot, &seq, &data);
    if (!session->valid || session->tag != r11 || session->cpl != cpl || session->cls != HV_WIRE_CLASS_DIAG) return 0;
    if (seq != session->next_seq) return 0; /* 22 bits: behind the last number none fits */
    if (data >> 24 || (data & 0xf) >= IpOrderKinds) return 0;
    order->kind = (IpOrderKind)(data & 0xf);
    order->site = (unsigned)(data >> 4) & 3;
    order->cpl = (unsigned)(data >> 6) & 3;
    order->index = (unsigned)(data >> 8) & 0xffff;
    session->next_seq = seq + 1;
    return 1;
}
/** Can this image carry out an Arm? A site for a watched process only must not become an ordinary one: whoever
 * asks for it relies on other processes having no exits there.
 * @param views HV_VIEWS
 * @return NULL or the name of the refusal. */
static inline const char *ip_order_views(const IpOrder *order, int views)
{
    return order->index && !views ? "SITE NO VIEWS" : 0;
}
/** A name in two registers. The rest behind 16 characters is cut. */
static inline void ip_order_name(const char *name, uint64_t part[2])
{
    part[0] = part[1] = 0;
    for (unsigned i = 0; i < 16 && name[i]; ++i) part[i >> 3] |= (uint64_t)(uint8_t)name[i] << (8 * (i & 7));
}
/** Word n of a record, 0 behind its end. */
static inline uint64_t ip_order_word(const IpDebugRecord *record, unsigned n)
{
    return n < IpRecordWords ? ((const volatile uint64_t *)record)[n] : 0;
}

/* ---- the sender's side ---- */
/** The registers of a request and of its answer, in the order of ip_order_call.asm. */
typedef struct { uint64_t rax, rcx, rdx, r8, r9, r10, r11; } IpOrderCall;
_Static_assert(offsetof(IpOrderCall, r11) == 0x30, "ip_order_call.asm");
void ip_order_call(IpOrderCall *call);

/** One session. `send` is ip_order_call(), or a function that also catches its #UD. */
typedef struct {
    void (*send)(IpOrderCall *call);
    uint64_t tag; /**< not 0 */
    uint32_t seq; /**< of the next order */
} IpOrderClient;
typedef enum {
    IpOrderDone,
    IpOrderRefused,  /**< ip_order_text() has the reason */
    IpOrderRejected, /**< not taken as an order at all */
    IpOrderNobody    /**< nobody has answered */
} IpOrderResult;

/** @return IpOrderDone: accepted. What RAX holds is the caller's affair. */
static inline IpOrderResult ip_order_request(const IpOrderClient *to, IpOrderCall *call, unsigned slot, uint32_t seq,
                                             uint64_t data, uint64_t rdx, uint64_t r8)
{
    call->rax = 1;
    call->rcx = stock_wire_pack(slot, seq, data);
    call->rdx = rdx;
    call->r8 = r8;
    call->r9 = 0;
    call->r10 = HV_WIRE_SENTINEL;
    call->r11 = to->tag;
    to->send(call);
    return call->r10 == HV_WIRE_ACCEPTED ? IpOrderDone : call->r10 == HV_WIRE_REJECTED ? IpOrderRejected : IpOrderNobody;
}
/** Establish the session and ask for the exit count, as lab/guest/hvwire.c does: with
 * ip_order_close() these are the three requests that a judge of the log expects of every sender.
 * @param call RAX is the exits of this processor so far. */
static inline IpOrderResult ip_order_open(IpOrderClient *to, IpOrderCall *call)
{
    const IpOrderResult got = ip_order_request(to, call, HV_WIRE_SLOT_SESSION, 0, 0, HV_WIRE_CLASS_DIAG, HV_WIRE_VERSION);
    if (got != IpOrderDone) return got;
    to->seq = 2;
    return ip_order_request(to, call, HV_WIRE_SLOT_DIAG, 1, 0, 0, 0);
}
static inline IpOrderResult ip_order_close(const IpOrderClient *to, IpOrderCall *call)
{
    return ip_order_request(to, call, HV_WIRE_SLOT_SESSION, 0, 1, HV_WIRE_CLASS_DIAG, HV_WIRE_VERSION);
}
/** @param call RDX, R8 and R9 are the answer. */
static inline IpOrderResult ip_order_send(IpOrderClient *to, IpOrderCall *call, IpOrderKind kind, unsigned site,
                                          unsigned cpl, unsigned index, uint64_t rdx, uint64_t r8)
{
    const IpOrderResult got = ip_order_request(to, call, HV_WIRE_SLOT_SITES, to->seq, ip_order_pack(kind, site, cpl, index), rdx, r8);
    if (got != IpOrderDone) return got;
    ++to->seq;
    return call->rax ? IpOrderRefused : IpOrderDone;
}
static inline void ip_order_text(const IpOrderCall *call, char text[17])
{
    for (unsigned i = 0; i < 16; ++i) text[i] = (char)((i < 8 ? call->rdx : call->r8) >> (8 * (i & 7)));
    text[16] = 0;
}
#endif
