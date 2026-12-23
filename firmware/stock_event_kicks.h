/** @file Counter of the entries with an injected event that a kick ended.
 *
 * A kick (stock_kick.h) is a physical NMI, and the NMI intercept ends the
 * guest with it. It can arrive just before a VMRUN whose EVENTINJ is valid.
 * AMD APM vol. 2 (24593 Rev. 3.46): the event is taken "unconditionally before
 * executing the first guest instruction" (§15.20, physical p. 1016), and an
 * exit during its delivery reports it in EXITINTINFO (§15.7.2, physical p.
 * 993; §15.7.3, p. 995), from where the board injects it again. What a
 * platform does is a matter of observation. This file counts how often the two
 * met. Whether an event was lost only the guest can tell: smp_stress_guest.asm,
 * part EVENTS.
 *
 * STOCK_EVENT_KICKS is 1 in images with HV_STOCK_SMP = 2 and the `boot`
 * component. In every other image nothing of this file is compiled, and the
 * wire refuses HV_WIRE_SLOT_EVENT_KICKS (stock_hypercall.h).
 *
 * The includer supplies UINT64. */
#ifndef HV_STOCK_EVENT_KICKS_H
#define HV_STOCK_EVENT_KICKS_H
#include "hv_config.h"
#if HV_STOCK_SMP >= 2 && HV_DBG_BOOT
#define STOCK_EVENT_KICKS 1

/** One vCPU's counts (StockRun), or the board's (StockHvStats). Cold: zero.
 * Written and read inside the board lock. */
typedef struct {
    UINT64 injected; /**< VMRUNs with an event in EVENTINJ */
    UINT64 kicked;   /**< of them, those that a physical NMI ended (EXITCODE 61h). The event may have been
                      *   delivered long before: `kicked` counts entries, not lost events */
    UINT64 cut;      /**< of those, the ones with EXITINTINFO valid: the delivery was not complete */
} StockEventKicks;

/** Book one VMRUN. Call after #VMEXIT and before stock_event_exited(), which
 * clears `submitted`. An entry given up before VMRUN is not booked.
 * @param submitted   StockEvents.submitted: the image the entry ran with, 0 = none.
 * @param exitcode    EXITCODE of the exit.
 * @param exitintinfo VMCB 088h of the exit. */
static inline void stock_event_kicks_book(StockEventKicks *c, UINT64 submitted, UINT64 exitcode, UINT64 exitintinfo)
{
    if (!submitted) return;
    ++c->injected;
    if (exitcode != 0x61) return;
    ++c->kicked;
    if (exitintinfo & 0x80000000u) ++c->cut;
}
#else
#define STOCK_EVENT_KICKS 0
#endif
#endif
