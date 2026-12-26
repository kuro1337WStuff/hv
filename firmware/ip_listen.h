/** @file How one processor listens while its guest runs: it exits at the guest's interrupts, looks, and
 * lets them in. The first one does so for the serial port, from its first exit on until the PC orders
 * silence (ip_order.h). While written pages are tracked, each one does that is in the watched process, and
 * any does for a page that is open, until it is closed (ip_track_listens()). Else nothing of this is in the
 * VMCB, and no exit comes from here.
 *
 * Two steps take turns:
 *
 *   IpListenIntr   INTR is intercepted. The interrupt exits (60h) when the guest could take it, and
 *                  "is left pending" (p. 992).
 *   IpListenReady  INTR is not intercepted, so at the next entry the guest takes it, before the
 *                  virtual interrupt that the hypervisor has made pending: a physical one has the
 *                  priority (p. 1019). The virtual one stays pending while the guest can take none:
 *                  with IF = 0, in an interrupt shadow (p. 1019), or with a virtual GIF of 0
 *                  (p. 1075), which the guest does not have here. It exits "just before" it would
 *                  be taken (64h, pp. 1008, 1019-1020). That is when the guest can take the next
 *                  interrupt, and INTR is intercepted again.
 *
 * So an interrupt costs at most two exits on this processor, and none is lost or late by more than
 * those. One that arrives while the handler of the last one runs gets in without an exit.
 * The virtual interrupt never gets into the guest: its intercept is set whenever it is pending, and
 * ip_entry_gate() checks that. It ignores the TPR (p. 1019), or a handler that has raised CR8 would
 * hold it back and with it the next look. V_TPR stays the guest's.
 *
 * The numbers of the exits are on p. 1262.
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Pure: reads and writes the VMCB only. Host test: lab/tests/ip_listen_test.c. */
#ifndef HV_IP_LISTEN_H
#define HV_IP_LISTEN_H
#include "ip_exit.h"

/** Take the listening out of the VMCB, or begin it with IpListenIntr. Not between ip_debug_entry() and the
 * VMRUN: it takes the intercept of INTR away whoever has set it. */
static inline void ip_listen_set(uint8_t *vmcb, IpListen *now, IpListen step)
{
    const uint32_t vector3 = ip_vmcb32(vmcb, IpVmcbVector3) & ~(uint32_t)(IpV3Intr | IpV3Vintr);
    const uint32_t interrupt = ip_vmcb32(vmcb, IpVmcbInterrupt) & 0xff;
    ip_vmcb_put32(vmcb, IpVmcbVector3, vector3 | (step == IpListenIntr ? IpV3Intr : step == IpListenReady ? IpV3Vintr : 0));
    ip_vmcb_put32(vmcb, IpVmcbInterrupt, interrupt | (step == IpListenReady ? IpIntVirq | IpIntIgnoreTpr : 0));
    *now = step;
}
/** Before every VMRUN, behind ip_debug_entry(), which has its own say about the intercept of INTR
 * and has taken it away unless it wants it. If it does, for the entry that resumes a hit, the
 * virtual interrupt goes away: it would exit between the hit and its instruction, and the next
 * interrupt exits without it. */
static inline void ip_listen_entry(uint8_t *vmcb, IpListen *now)
{
    if (*now == IpListenIntr || (*now == IpListenReady && (ip_vmcb32(vmcb, IpVmcbVector3) & IpV3Intr)))
        ip_listen_set(vmcb, now, IpListenIntr);
}
/** An exit has come.
 * @return 1: it was one of the listening, and the next step is set. */
static inline int ip_listen_exit(uint8_t *vmcb, IpListen *now, uint64_t code)
{
    if (*now == IpListenIntr && code == 0x60) ip_listen_set(vmcb, now, IpListenReady);
    else if (*now == IpListenReady && code == 0x64) ip_listen_set(vmcb, now, IpListenIntr);
    else return 0;
    return 1;
}
#endif
