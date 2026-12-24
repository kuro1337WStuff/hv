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
 *                                               records lost so far
 *   Arm            RDX = linear address,        site; its ID; 0
 *                  R8 = process, CPL
 *   Disarm         site                         site; its ID; 0
 *   Site           site                         IpDebugDown; ID, 0 for never armed; processors
 *                                               that have it in a register now
 *   Count          site, processor              hits; interrupted; foreign (IpDebugCount)
 *   Take           -                            1: the oldest record is in hand, 0: there is none;
 *                                               records lost so far; 0
 *   Words          number of the first word     three words of the record in hand, 0 behind its end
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
    IpOrderAsk, IpOrderArm, IpOrderDisarm, IpOrderSite, IpOrderCount, IpOrderTake, IpOrderWords, IpOrderKinds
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
    if (seq != session->next_seq || seq > HV_WIRE_MAX_SEQ) return 0;
    if (data >> 24 || (data & 0xf) >= IpOrderKinds) return 0;
    order->kind = (IpOrderKind)(data & 0xf);
    order->site = (unsigned)(data >> 4) & 3;
    order->cpl = (unsigned)(data >> 6) & 3;
    order->index = (unsigned)(data >> 8) & 0xffff;
    session->next_seq = seq + 1;
    return 1;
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
#endif
