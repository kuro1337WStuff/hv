/** @file The guest of packets-card (HV_IP_PACKETS = 1): it only runs, while a real PC gives its orders to the
 * hypervisor through the chip. It sends no order and judges no answer; that is the PC's side.
 *
 * Every processor does the same again and again, as a system with one busy process would: the program of
 * ip_fixture_breakpoint.h at CPL 3, a few passes, and then a halt until the next interrupt of its timer. So there
 * are a process to look at, an address that every processor executes, and interrupts of processor 0, at which the
 * hypervisor looks at the chip.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_FIXTURE_SERVED_H
#define HV_IP_FIXTURE_SERVED_H
#include "ip_fixture_delivery.h"

enum {
    SvSeconds = 120, /**< that it runs; the PC has to be done by then */
    SvPasses = 16,   /**< of the program between two halts */
    SvCount = 200000 /**< of the timer, undivided: some thousand interrupts a second at most */
};

#if HV_IP_LINK /* one name more could change the image of packets-card, which does not use it */
enum {
    SvPlaces = 256   /**< pieces of 2 MiB: a tracking takes two nested tables for each (ip_track_map.h). The reserve of
                      *   ip_map_pages() is too small for that, so it needs the tables of its own, IpTrackTables */
};
/** With the closed port processor 0 also runs one page in each of so many places, once a second and at CPL 0, so a
 * tracking counts them and copies none. Called once before ip_fixture_served(), which has one line more then, in front
 * of the others: IP:SERVED:PLACES=. A machine with too few such places stops with "SERVED PLACES" (ip_fixture.c).
 * @param at SvPlaces addresses in different pieces of 2 MiB, of free memory that is mapped one to one, writable and
 *           executable. They stay in use, and so does the array. */
void ip_fixture_served_places(const uint64_t *at);
#endif

/** Run for SvSeconds, also on a single processor. Lines, once each:
 *   IP:SERVED:PROCESS=:PROGRAM=:BYTES=:CPUS=:SECONDS=   CR3 and what the PC may put a site on, at the start
 *   IP:SERVED:PASSES=:LEAST=:TICKS=                     at the end: passes of processor 0, the fewest of any other
 *                                                       (its own without another one), interrupts of processor 0
 * Stops: "SERVED ROOM", "SERVED NOT STARTED", "SERVED TRAP", "SERVED STUCK" (another processor has made no pass in
 * the last second), or a name of ip_start_build(). It leaves the others running, so the caller has to stop.
 * @param send one message: the APIC ID and the low half of the ICR. */
void ip_fixture_served(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low));
#endif
