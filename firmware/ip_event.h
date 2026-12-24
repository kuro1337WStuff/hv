/** @file What becomes of an event of the guest whose delivery an exit has interrupted.
 *
 * Such an exit finds the event in EXITINTINFO (088h, p. 994), and it is pending nowhere else
 * (p. 993). Whoever has removed the cause of the exit calls ip_event_back() and enters again.
 * There are two ways: inject the event again, or enter without one, and the instruction that
 * raised it runs again.
 *
 *   EXITINTINFO           saved RIP            the entry             why
 *   V = 0                 -                    nothing               no delivery (p. 994)
 *   type 0, interrupt     the next             injects it            acknowledged, so no longer
 *                         instruction                                pending (p. 993)
 *   type 2, NMI           the next             injects it            the same. ip_smp.h goes on
 *                         instruction                                holding the next one back
 *   type 3, but not       as its handler       injects it with its   p. 995. Of several faults it
 *   vector 1, 3 or 4      shall see it         error code            is the sum, a #DF too (p. 994)
 *   type 3, vector 3      the INT3 (b)         nothing: runs again   (a)
 *   type 3, vector 4      the INTO (b)         nothing: runs again   (a). #UD in 64-bit mode, so
 *                                                                    from other code only (p. 1529)
 *   type 4, INT n         the INT n (b)        nothing: runs again   (a)
 *   type 3, vector 1,     at a fault the       injects it, without   p. 1004. The error code is
 *   DR6 has a cause       instruction, else    error code            undefined (p. 994)
 *                         the next one
 *   type 3, vector 1,     the INT1 (d)         nothing: runs again   there is no injection of
 *   DR6 has none                                                     an INT1 (p. 1016)
 *   type 1, 5, 6, 7       -                    IpEventReserved       "unused and reserved" (p. 994)
 *
 * (a) The frame needs the RIP behind the instruction. An injection takes it from nRIP
 *     (p. 1016), which is zero after every exit that is not for an instruction (p. 993).
 * (b) The manual does not say it for an exit in the delivery. It says it of the exception
 *     intercept of INT3 and INTO (pp. 1003-1004), and that the saved state is that "as of the
 *     moment the intercept triggers" (p. 992). Its description of INT n writes RFLAGS and RIP
 *     last, behind the pushes: in real mode, in protected and long mode and in virtual-8086 mode
 *     (pp. 1521-1526). Observed on VMware nested SVM for INT n, INT3 and INTO at exit 400h, for
 *     the write of the frame and for the read of the gate: RIP at the instruction (trial 441).
 *     Exit 61h and a processor itself have not been observed. HV:IP:RERUN shows the RIP.
 *
 * To run again is what the machine itself does with a fault in the delivery: the instruction
 * is restarted (p. 707), and software interrupts that give way to another event "reoccur"
 * (p. 728). What an interrupted delivery has written is a part of the frame below the stack
 * pointer, and the second one writes it again. The rest of the state is that before the
 * instruction and stays as it was saved:
 *   RF      cleared "after every instruction is successfully executed" (p. 713). This one has
 *           not been: with RF = 1 it runs again without its breakpoint.
 *   TF      INT n, INT3 and INTO clear it on their way into the handler (p. 872), so there is no
 *           trap behind them, the second time neither. VMRUN with TF = 1 makes none before the
 *           first instruction of the guest has completed (p. 990).
 *   shadow  saved and loaded (p. 1019): interrupts stay held back until the instruction is over.
 *   CPL, CS, SS, RSP  INT n assigns those of the handler before its pushes (pp. 1522-1524), but
 *           what a fault has changed is discarded (p. 707). That an exit does the same was
 *           observed as in (b), from CPL 3 too. So the DPL of the gate is checked again.
 *   DR6     a #DB has written it before its delivery (p. 1004), an INT1 has not (c).
 *   CR2     that of the guest's own #PF is written already and is in the VMCB.
 * Compatibility mode has the gates and the frame of 64-bit mode (p. 746). A processor that
 * starts is in real mode; nothing above depends on the mode.
 *
 * INT1 and #DB have the same type and vector (p. 994). A #DB always leaves its cause in DR6:
 * B0-B3, BD, BS, BT, or BLD = 0 (pp. 857, 871). BLD counts only while DebugCtl enables the bus
 * lock trap, for an operating system may write 0 to DR6. No cause means an INT1 (c). A cause proves
 * nothing, for bits 15:13 "are not cleared by the processor" (p. 857) and may be left from an
 * earlier #DB. The event is injected then: if it was an INT1, its handler runs twice, which is
 * the smaller fault, for a #DB that is not injected is lost. The #DB that ip_exit_done() injects
 * has BS set.
 *
 * (c) The manual says that DR6 is written when an enabled debug condition is met (p. 857), and
 *     INT1 is none of those it lists. Observed on VMware nested SVM: DR6 stays as it was.
 * (d) Here the manual rather says the opposite. INT1 is one of its causes of a #DB, and in all
 *     cases but an instruction breakpoint and general detect the saved pointer is that of the
 *     next instruction (p. 712); so it is in the VMCB for a #DB of the trap type (p. 1004). The
 *     row rests on VMware nested SVM alone, where RIP was at the INT1 (trials 229, 230, 441).
 *     A processor that follows those pages loses the event of the INT1 here.
 *
 * Two things the processor has changed for good before the frame is complete, and neither way
 * is right behind them. Nobody else could repair it either: a fault of the guest at the same
 * place leaves the same behind.
 *   - A supervisor shadow stack token is marked busy before the shadow stack is written
 *     (pp. 1523-1524). The next delivery finds it busy: #GP (p. 1178).
 *   - A task gate, in legacy mode only, marks the new TSS busy (pp. 852-853): #GP.
 * Not in the VMCB at all is a #DB that MOV SS holds back (p. 708): any exit there loses it.
 *
 * Not an event to take back: an exit for an INIT (5Eh), which ends the code that ran, and a
 * shutdown (7Fh). An exit for an instruction is never one in a delivery; ip_exit_done() and
 * ip_exit_fault() stop if it is.
 *
 * Page numbers are physical pages of the AMD APM, 24593 Rev. 3.46 (vol. 2) and 24594 Rev. 3.39
 * (vol. 3, from p. 1400 on).
 *
 * Pure: reads and writes the VMCB only. Host test: lab/tests/ip_event_test.c. */
#ifndef HV_IP_EVENT_H
#define HV_IP_EVENT_H
#include "ip_exit.h"

typedef enum {
    IpEventNone,    /**< no delivery was interrupted */
    IpEventInject,  /**< EVENTINJ holds the event */
    IpEventRerun,   /**< the instruction at RIP raises it again */
    IpEventReserved /**< a type that the manual does not have; nothing was written */
} IpEventWay;

/** Does DR6 name the cause of a #DB?
 * @param bus_lock DebugCtl.BLCKDB, bit 2 (p. 871). */
static inline int ip_event_db_cause(uint64_t dr6, int bus_lock)
{
    return (dr6 & 0xe00f) != 0 || (bus_lock && !(dr6 >> 11 & 1));
}

/** Prepare the entry behind an exit that may have interrupted a delivery, by the table above.
 * After ip_exit_begin(), once the cause of the exit is gone. Writes EVENTINJ (0A8h) or nothing.
 * @param bus_lock as for ip_event_db_cause(). */
static inline IpEventWay ip_event_back(uint8_t *vmcb, int bus_lock)
{
    const uint64_t event = ip_vmcb64(vmcb, 0x088);
    const unsigned type = event >> 8 & 7, vector = event & 0xff;
    if (!(event >> 31 & 1)) return IpEventNone;
    if (type == 4) return IpEventRerun;
    if (type != 0 && type != 2 && type != 3) return IpEventReserved;
    if (type == 3 && (vector == 3 || vector == 4)) return IpEventRerun;
    if (type == 3 && vector == 1) {
        if (!ip_event_db_cause(ip_vmcb64(vmcb, 0x568), bus_lock)) return IpEventRerun;
        ip_vmcb_put64(vmcb, 0x0a8, IP_EVENT_DB);
        return IpEventInject;
    }
    /* Bits 30:12 are reserved here and should be zero there (pp. 994, 1017). */
    ip_vmcb_put64(vmcb, 0x0a8, event & UINT64_C(0xffffffff80000fff));
    return IpEventInject;
}
#endif
