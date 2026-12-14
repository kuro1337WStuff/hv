/** @file w04_call_stop.h Read-only diagnostics for a refused Windows-stage CALL.
 * All addresses are guest byte addresses. Nothing here admits an instruction,
 * grows the return stack, or supplies a return address to the guest.
 */
#ifndef HV_W04_CALL_STOP_H
#define HV_W04_CALL_STOP_H
#include "w04_post_edge.h"

enum { W04CallOperands=1, W04CallStage=2 };
enum { W04CallFull=1, W04CallBadSlot=2 };
typedef struct {
    unsigned stopped, blockers, verified, stack_proven, direct, in_text;
    unsigned long long slot, destination;
} W04CallStop;

/** Record both conditions even if the original short-circuit tested only depth.
 * At an earlier operand refusal these are observations, not the reason for exit.
 */
static inline unsigned w04_call_blockers(unsigned depth,int slot_ok)
{
    return (depth>=W04PostDepth ? W04CallFull : 0u) | (slot_ok ? 0u : W04CallBadSlot);
}

/** Count the oldest consecutive tracked frames still backed by their original
 * return words. page is the already validated, aligned 4 KiB guest stack page.
 * Never index it with an unchecked guest address or compare a truncated word.
 */
static inline unsigned w04_call_prefix(const unsigned long long *page,unsigned top,unsigned long long rsp,
                                       unsigned depth,const unsigned *sp,const unsigned *ret)
{
    if (depth>W04PostDepth || rsp>top || (rsp&7) || (rsp>>12)!=(top>>12)) return 0;
    for (unsigned i=0;i<depth;++i) {
        unsigned a=sp[i];
        if (a<rsp || a>top || (a&7) || (i && a>=sp[i-1]) || page[(a&4095u)/8]!=ret[i]) return i;
    }
    return depth;
}
#endif
