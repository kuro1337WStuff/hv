/** @file Delivery of an I/O APIC interrupt to the vCPUs its redirection entry
 * names, through the inboxes of the message router (stock_smp_ipi.h).
 *
 * The entry. Intel 82093AA datasheet, physical pp. 11-13. Bits 7:0 vector,
 * "Vector values range from 10h to FEh"; 10:8 delivery mode (000 fixed, 001
 * lowest priority, 010 SMI, 100 NMI, 101 INIT, 111 ExtINT, 011 and 110
 * reserved); 11 destination mode (1 = logical); 12 delivery status; 13 pin
 * polarity; 14 remote IRR; 15 trigger mode (1 = level); 16 mask; 63:56
 * destination. In physical mode the APIC ID is bits 59:56.
 *
 * The two callers. On a board with several vCPUs (HV_STOCK_SMP 2) both device
 * paths make this one call, inside the board lock, through the hook
 * StockPeiPorts.interrupt (stock_board_interrupt(), stock_uefi.h). A board with
 * one vCPU does not call it: there each path still sets the IRR bit itself. The
 * call takes the two halves of the pin's entry (`redir[]` of StockIoapic holds
 * two words per pin):
 *
 *   RTC periodic edge (stock_rtc_tick(), stock_uefi.h), pin 8:
 *     stock_ioapic_route(ipi, ioapic.redir[16], ioapic.redir[17], changed);
 *   AHCI interrupt (stock_pei_mmio(), stock_pei_ports.h), pin 16:
 *     stock_ioapic_route(ipi, ioapic.redir[32], ioapic.redir[33], changed);
 *
 * The caller then has to tell every other vCPU named in `changed` to look (a
 * doorbell and, if it is in guest mode or asleep, a kick). For its own vCPU,
 * if named, it has to merge the inbox (stock_smp_ipi_merge()) before it next
 * reads that local APIC: both call sites run after the exit was booked, where
 * a merge is allowed, and a merge right after the call gives the local APIC
 * that the direct IRR write gave. A verdict other than Routed and Masked is a
 * device interrupt that was dropped: the caller has to report it by name.
 *
 * What is supported. Fixed and lowest priority. The vector goes to the inbox
 * of every addressed vCPU that accepts it (fixed), or of the one the router's
 * arbitration picks (lowest priority; APM vol. 2, 24593 Rev. 3.46, §16.6.2
 * pp. 1140-1141). Every other delivery mode is refused by name and nothing is
 * delivered. Lowest priority exists for a logical destination in the flat
 * model only (§16.6.1 pp. 1139-1140).
 *
 * A vector below 16 is refused here, before any local APIC is looked at, so no
 * local APIC latches Receive Illegal Vector for it (error status register bit
 * 6, §16.4.6 p. 1134).
 *
 * Destinations. Logical: the eight bits 63:56 are matched by each local APIC
 * as for an interprocessor message, FFh reaching all (§16.6.1 pp. 1139-1140).
 * Physical: the datasheet gives a four-bit ID, so an I/O APIC interrupt can
 * reach APIC IDs 0 to 15 only, and no value of those is a broadcast here: 0Fh
 * is vCPU 15. An entry with any of bits 63:60 set in physical mode is refused
 * by name (PhysicalLimit). How such a destination is addressed is not in the
 * datasheet; it is not truncated to four bits and not guessed.
 *
 * Level and edge. The entry's trigger mode and polarity are not acted on:
 * every call is one delivery, as the board's two paths do today. Remote IRR
 * (bit 14) is neither set nor read (stock_ioapic.h stores what the guest
 * writes there), so it blocks nothing. Emulating it needs the trigger-mode
 * register of the local APIC and an end-of-interrupt message back to the I/O
 * APIC (APM vol. 2 pp. 1142-1144), and the board's local APIC model has
 * neither. Consequence, as before: while its condition holds the AHCI path
 * calls again at every access, so the vector can be requested again while it
 * is still in service, where remote IRR would hold a level source back until
 * the EOI; and nothing requests it again by itself after the EOI. Unmasking an
 * entry whose level source is still asserted delivers nothing either, until
 * the device path next calls, although the part delivers for a level on a pin
 * that is not masked (datasheet p. 12). Delivery status (bit 12) is never set:
 * a call delivers at once.
 *
 * Pure: it writes the inboxes and nothing else; the entry is passed by value.
 */
#ifndef HV_STOCK_IOAPIC_ROUTE_H
#define HV_STOCK_IOAPIC_ROUTE_H
#include <stdint.h>
#include "stock_smp_ipi.h"

/** Low half of a redirection entry. */
#define STOCK_IOAPIC_LOGICAL (UINT32_C(1) << 11)
#define STOCK_IOAPIC_MASKED (UINT32_C(1) << 16)

/** What became of one interrupt. Only Routed reaches a vCPU. */
typedef enum {
    StockIoapicRouted = 0,
    StockIoapicMasked,         /* bit 16: ignored and not held (datasheet p. 12) */
    StockIoapicDeliveryMode,   /* SMI, NMI, INIT, ExtINT or a reserved mode */
    StockIoapicVector,         /* outside 10h..FEh */
    StockIoapicPhysicalLimit,  /* physical destination with bits 63:60 set */
    StockIoapicNoArbitration,  /* lowest priority in physical or cluster mode */
    StockIoapicNoTarget,       /* the destination names no vCPU */
    StockIoapicNotAccepted,    /* no addressed local APIC accepts */
    StockIoapicVerdictCount
} StockIoapicVerdict;

static inline const char *stock_ioapic_route_name(StockIoapicVerdict v)
{
    static const char *const names[StockIoapicVerdictCount] = {
        "ROUTED", "MASKED", "DELIVERY MODE", "VECTOR", "PHYSICAL ID ABOVE 15",
        "NO LOWEST PRIORITY", "NO SUCH VCPU", "APIC DISABLED"
    };
    return (unsigned)v < StockIoapicVerdictCount ? names[v] : "UNKNOWN";
}

/** Deliver the interrupt of one redirection entry. Caller holds the board
 * lock.
 * @param s           the router state: the vCPUs and their records.
 * @param low, high   the two halves of the entry as the guest wrote them.
 * @param changed_out STOCK_SMP_IPI_WORDS(s->count) words: cleared, then the
 *                    vCPUs whose inbox took the vector. May be NULL.
 * @return the verdict; for every value but Routed nothing is written except
 *         the cleared `changed_out`. */
static inline StockIoapicVerdict stock_ioapic_route(StockSmpIpi *s, uint32_t low, uint32_t high,
                                                    uint32_t *changed_out)
{
    const unsigned vector = low & 0xffu, mode = (low >> 8) & 7u;
    const int logical = (low & STOCK_IOAPIC_LOGICAL) != 0;
    if (changed_out) for (unsigned w = 0; w < STOCK_SMP_IPI_WORDS(s->count); ++w) changed_out[w] = 0;
    if (low & STOCK_IOAPIC_MASKED) return StockIoapicMasked;
    if (mode > 1u) return StockIoapicDeliveryMode;
    if (vector < 0x10u || vector > 0xfeu) return StockIoapicVector;
    if (!logical && (high >> 28)) return StockIoapicPhysicalLimit;
    if (!logical && mode == 1u) return StockIoapicNoArbitration;
    /* What the local APICs receive, in the router's terms: vector,
     * destination mode and destination, no shorthand. Bits of the entry that
     * stand where the ICR has other fields are not passed on. */
    const uint32_t message = vector | (low & STOCK_IOAPIC_LOGICAL), to = high & 0xff000000u;
    int any = 0;
    for (unsigned i = 0; i < s->count && !any; ++i) any = stock_smp_ipi_addressed(s, i, 0, message, to);
    if (!any) return StockIoapicNoTarget;
    if (mode == 1u) {
        int flat = 0;
        const int target = stock_smp_ipi_arbitrate(s, 0, message, to, &flat);
        if (!flat) return StockIoapicNoArbitration; /* cluster model */
        if (target < 0) return StockIoapicNotAccepted;
        stock_smp_ipi_request(&s->vcpu[target], vector);
        stock_smp_ipi_mark(changed_out, (unsigned)target);
        return StockIoapicRouted;
    }
    unsigned applied = 0;
    for (unsigned i = 0; i < s->count; ++i) {
        if (!stock_smp_ipi_addressed(s, i, 0, message, to) || !stock_smp_ipi_accepts(&s->vcpu[i])) continue;
        stock_smp_ipi_request(&s->vcpu[i], vector);
        stock_smp_ipi_mark(changed_out, i);
        ++applied;
    }
    return applied ? StockIoapicRouted : StockIoapicNotAccepted;
}
#endif
