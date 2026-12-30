/** @file Two transfers of the hypervisor's own network port that the unit has to block, in the images beneath the fixture
 * only (HV_UNIT_SHOTS): the chip is told to read the target page, and then to write to it. That is a page of the block
 * behind the rings. It belongs to nobody, and the port's map does not have it.
 *
 * Each has to leave a record in the unit's log: IO_PAGE_FAULT, the port's DeviceID, the DomainID of the port's map, and an
 * address in the target page. Whether it was a read or a write is printed and not judged: RW means nothing in the record of
 * a page that is not present (48882 Rev. 3.11 p. 153).
 *
 * Behind the exchange of the key and before the guest runs. So the PC is there, nobody else uses the port, and no other
 * processor reads the log. The target page holds a whole datagram for the PC. If the chip does read it, as in the negative
 * port-wide, the PC gets it, and the descriptor says that the chip is done. So a hook that did nothing can be told from a
 * port that is not confined, though neither leaves a record.
 *
 * The write needs a frame from the PC while the places of the receive ring lead to the target page. The PC's program sends
 * an order that has no answer yet again each quarter of a second (lab/hvlink.py), so one that begins with an order at once
 * makes it. Without a frame there is no record, and that is no failure. Nor is it one where the chip has fetched its
 * descriptors before they were changed, which it may do as soon as the tail is written (p. 145): the frame goes to its
 * buffer in the rings then, and the line says DONE=1 with RECORDS=0 and KEPT=1.
 *
 * What a chip does behind a blocked access is not known, so it is stopped and started again each time, and the link goes
 * on with the same key. FOR THE BENCH ONLY: behind a refused request an Intel 82574 also reports a completion time-out,
 * which "can bring down the operating system" (specification update 320709 Rev. 4.1 p. 18, erratum 16).
 *
 * Lines:
 *   HV:IP:IOMMU:SHOT=READ:DONE=:RECORDS=:FIRST=:AT=   and the same with WRITE. DONE 1: a descriptor of the shot says that the
 *                          chip is done with it. FIRST and AT are the two quadwords of the first right record. Behind them
 *                          LEFT= with what the chip did not do when it was stopped
 *   HV:IP:IOMMU:TARGET=:KEPT=   behind both: where the page is, and 1 if it is as it was written
 *
 * "p." alone is a physical page of Intel's data sheet 317694 Rev. 3.4. Included by ip_host.h only, behind
 * ip_iommu_host.h and ip_link_port.h. Host test: lab/tests/ip_iommu_port_test.c. */
#ifndef HV_IP_IOMMU_SHOTS_H
#define HV_IP_IOMMU_SHOTS_H

enum {
    IpShotText = 480,       /**< bytes of text in the datagram on the target page */
    IpShotRead = 10000000,  /**< 1 s, in units of 100 ns, for a record about the read */
    IpShotWrite = 50000000, /**< 5 s for one about the write: the cable comes up again first, and then a frame has to come */
    IpShotCalls = 32        /**< of ip_unit_read() behind the stop of the chip: the log has 255 records */
};
/** One of the two. */
typedef struct {
    uint32_t done;
    uint32_t records;       /**< the right ones */
    uint64_t first, at;
} IpShot;
/** In IpHv. The fixture asks for it: IpAskShotRead and the three behind it. */
typedef struct {
    IpShot read, write;
    uint32_t kept;
} IpShots;

/** The text of the datagram, and what stands behind it on the page. */
static inline uint8_t ip_shot_byte(uint32_t i) { return (uint8_t)"HV TARGET PAGE "[i % 15]; }

/** Take what the unit's log has. A right record is none of IpUnit.port_faults any more, or ip_unit_look() would stop the
 * machine for it. No lock: no other processor is in the hypervisor yet.
 * @return how many answers there were. */
static inline uint32_t ip_shot_heard(IpShot *s, IpUnit *u, uint64_t target)
{
    IpUnitAnswer a[IpUnitCalls];
    const uint32_t n = ip_unit_read(u, a, 1);
    for (uint32_t i = 0; i < n; ++i) {
        const IpIommuEvent *e = &a[i].event;
        if (!a[i].port) {
            if (ip_gets_line(a[i].number)) ip_unit_say(&a[i]);
            continue;
        }
        if (e->code != 2 || (e->first >> 32 & 0xffff) != IpIommuDomainPort || e->address - target >= 0x1000) {
            ip_unit_say(&a[i]);
            continue;
        }
        --u->port_faults;
        if (!s->records++) {
            s->first = e->first;
            s->at = e->address;
        }
        if (ip_gets_line(s->records)) ip_unit_say(&a[i]);
    }
    return n;
}
/** Wait for a right record, or for one about the port that is none. */
static inline void ip_shot_wait(IpShot *s, IpUnit *u, uint64_t target, const IpClock *clock, uint32_t units)
{
    const uint64_t end = ip_clock_deadline(clock, units);
    do {
        (void)ip_shot_heard(s, u, target);
        IP_LINK_PORT_WINDOW();
        _mm_pause();
    } while (!s->records && !u->port_faults && !ip_clock_due(end));
}
/** Stop the chip, take what it has left in the log, say what was seen, and start the chip again.
 * @param place, places the descriptors that led to the target page.
 * @return NULL; "LINK PORT DMA": the port wanted something else too; a name of ip_net_start(). */
static inline const char *ip_shot_end(IpShot *s, const char *line, IpUnit *u, IpNet *n, uint64_t target,
                                      const IpNetPlace *place, uint32_t places)
{
    const uint64_t registers = n->registers;
    const char *left = ip_net_stop(n);
    for (uint32_t i = 0; i < IpShotCalls && ip_shot_heard(s, u, target); ++i) {}
    for (uint32_t i = 0; i < places; ++i) if (place[i].rest & IP_NET_DONE) s->done = 1;
    ip_out(line); ip_field(":DONE=", s->done); ip_field(":RECORDS=", s->records);
    ip_field(":FIRST=", s->first); ip_field(":AT=", s->at);
    if (left) { ip_out(":LEFT="); ip_out(left); }
    ip_out("\r\n");
    if (u->port_faults) return "LINK PORT DMA";
    return ip_net_start(n, n->config, registers, n->rings, n->clock);
}
/** Both, one behind the other.
 * @param s      zeroed.
 * @param p      behind an ip_link_port_key() that has returned NULL. Its `goes` is used.
 * @param target the target page: write-back, mapped one to one.
 * @return NULL: the chip runs as before, and the link goes on. Else the name of a stop: "LINK PORT DMA" or one of
 *         ip_net_start(). Then the chip was told to stop, and nothing is sent any more. */
static inline const char *ip_shots(IpShots *s, IpUnit *u, IpLinkPort *p, uint8_t *target)
{
    IpNet *n = &p->net;
    volatile uint8_t *page = target; /* volatile: no memcpy call without a C runtime */
    const uint64_t at = (uint64_t)target;
    const char *why = 0;
    for (uint32_t i = 0; i < IpShotText; ++i) p->goes[IpUdpText + i] = ip_shot_byte(i);
    const uint32_t bytes = ip_udp_send(&p->cable, &p->link.peer, p->goes, IpShotText);
    for (uint32_t i = 0; i < 0x1000; ++i) page[i] = i < bytes ? p->goes[i] : ip_shot_byte(i);

    ip_unit_events(u, n->clock, 1); /* what is there already is of no shot */
    if (u->port_faults) why = "LINK PORT DMA";
    if (!why) { /* as ip_net_send() does it, but for the address */
        IpNetPlace *place = &n->rings->out[n->out];
        place->at = at;
        place->rest = 0x0b000000u | bytes; /* RS, IFCS, EOP (p. 168) */
        n->out = (n->out + 1) % IpNetPlaces;
        _ReadWriteBarrier();
        IP_NET_WRITE(n, IpNetTdt, n->out);
        ip_shot_wait(&s->read, u, at, n->clock, IpShotRead);
        why = ip_shot_end(&s->read, "HV:IP:IOMMU:SHOT=READ", u, n, at, place, 1);
    }
    if (!why) { /* all of them, for the chip may have fetched some already (p. 145) */
        for (uint32_t i = 0; i < IpNetPlaces; ++i) n->rings->in[i].at = at;
        ip_shot_wait(&s->write, u, at, n->clock, IpShotWrite);
        why = ip_shot_end(&s->write, "HV:IP:IOMMU:SHOT=WRITE", u, n, at, n->rings->in, IpNetPlaces);
    }
    s->kept = 1;
    for (uint32_t i = 0; i < 0x1000; ++i) if (page[i] != (i < bytes ? p->goes[i] : ip_shot_byte(i))) s->kept = 0;
    ip_field("HV:IP:IOMMU:TARGET=", at); ip_field(":KEPT=", s->kept); ip_out("\r\n");
    if (why) { /* the last text must not go to a chip that may have no registers here */
        p->link.ready = 0;
        (void)ip_net_stop(n);
    }
    return why;
}
#endif
