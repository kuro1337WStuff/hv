/** @file Written, then executed, at work: what ip_track.h decides is carried out here, with the tables of
 * ip_track_map.h. Included by ip_host.h only, behind ip_processors.h, and only with HV_TRACKS.
 *
 * While no tracking is on nothing here runs but two comparisons at an exit and two at an entry, and no
 * exit is added.
 *
 * A fault of a tracked page takes the lock of the map and every other processor out of the guest, as a
 * change of rights needs it. So a page is copied while nobody can write to it but a device. All
 * waits are those of ip_map_take() and ip_map_close(), with their bounds and names. An INIT that is taken
 * in the wait for the lock comes first, and nothing has changed; behind that the work is finished.
 *
 * Nothing that the guest does ends in a stop here. What runs out ends the tracking (IpTrackOver), with
 * one line:
 *
 *   HV:IP:TRACK:ON, HV:IP:TRACK:OFF=<why>
 *
 * The first 32, then each whose number N is a power of two, and every end that is not by ORDER; each
 * end belongs to an order that has begun it. RECORDS, COPIES, FULL and OPENED are those of IpTrackSeen,
 * PAGES the tables that all trackings have taken.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_TRACKING_H
#define HV_IP_TRACKING_H

static void ip_track_line(const IpCpu *c, uint32_t over, const IpTrackSeen *seen, uint32_t number, uint32_t pages)
{
    const uint32_t line = (uint32_t)_InterlockedIncrement(&ip_hv->track_lines);
    if (!ip_gets_line(line) && (over == IpTrackOn || over == IpTrackOverOrder)) return;
    ip_out("HV:IP:TRACK:"); ip_out(over == IpTrackOn ? "ON" : "OFF="); if (over != IpTrackOn) ip_out(ip_track_over_name(over));
    ip_field(":ID=", number); ip_field(":CPU=", c->index); ip_field(":N=", line);
    ip_field(":RECORDS=", seen->records); ip_field(":COPIES=", seen->copies); ip_field(":FULL=", seen->full);
    ip_field(":OPENED=", seen->opened); ip_field(":FRAMES=", seen->frames); ip_field(":PAGES=", pages); ip_out("\r\n");
}

/** Read a page of the guest into `stage`, with every processor outside the guest. The type that the guest's
 * PAT gives the page hides no write from this one: memory that is WB for the host is CD or WC+ where the guest
 * does not cache it, accesses to both snoop the caches, and #VMEXIT flushes the write combiners (p. 1040).
 * @return 0: it cannot be read (ip_guest_word()). */
static int ip_track_stage(IpCpu *c, uint64_t frame, uint8_t hash[32])
{
    IpTrack *t = ip_hv->track;
    volatile uint64_t *to = (volatile uint64_t *)t->stage; /* volatile: no memcpy */
    uint64_t word;
    unsigned i = 0;
    while (i < 512 && ip_guest_word(c, frame + 8ull * i, &word)) to[i++] = word;
    ip_guest_done(c);
    if (i != 512) return 0;
    hv_sha256(t->stage, sizeof t->stage, hash);
    return 1;
}
/** The linear address of a fetch from this frame: that of RIP, or the next page, into which the
 * instruction reaches. CS has a base outside 64-bit code only.
 * @return 0: neither leads there. */
static uint64_t ip_track_linear(IpCpu *c, uint64_t frame)
{
    const uint8_t *v = c->vmcb;
    const int is_64 = (ip_vmcb32(v, 0x4d0) >> 10 & 1) && (ip_vmcb32(v, 0x410) >> 25 & 1);
    uint64_t at = ip_vmcb64(v, 0x578), found = 0;
    if (!is_64) at = (uint32_t)(at + ip_vmcb64(v, 0x418));
    for (unsigned n = 0; n < 2 && !found; ++n) {
        IpWalk w;
        if (ip_guest_walk(c, ip_walk_begin(v, at, &w), &w) == IpWalkDone && (w.at & ~UINT64_C(0xfff)) == frame) found = at;
        at = (at | 0xfff) + 1;
    }
    ip_guest_done(c);
    return found;
}
/** What is known of a fault, all but the hash and the reason. */
static void ip_track_record(IpCpu *c, IpTrackRecord *r, const IpTrackFault *f)
{
    const uint8_t *v = c->vmcb;
    __stosb((unsigned char *)r, 0, sizeof *r);
    r->tsc = __rdtsc() + ip_vmcb64(v, 0x050); /* the guest's: with TSC_OFFSET (p. 1244) */
    r->process = f->process;
    r->linear = ip_track_linear(c, f->frame);
    r->frame = f->frame;
    r->rip = f->rip;
    r->cs_base = ip_vmcb64(v, 0x418);
    r->cr0 = ip_vmcb64(v, 0x558);
    r->efer = ip_vmcb64(v, 0x4d0) & ~(uint64_t)IpEferSvme; /* the guest has not set that one */
    r->cs = ip_vmcb32(v, 0x410) >> 16 & 0xfff;
    r->cpu = c->index;
    r->cpl = f->cpl;
}

/** Look at a page that runs at CPL 3, or has run: the copy and its record. What runs below is only counted. */
static void ip_track_note(IpCpu *c, IpTrackFrame *p, IpTrackRecord *r)
{
    if (r->cpl != 3) return;
    if (ip_track_stage(c, r->frame, r->hash)) (void)ip_track_keep(ip_hv->track, p, r);
    else ++p->lost;
}

/** The end of an opening: look at the page once more. Its rights are the caller's work. */
static void ip_track_last(IpCpu *c, IpTrackOpening *o)
{
    IpTrack *t = ip_hv->track;
    IpTrackRecord r;
    __movsb((unsigned char *)&r, (const unsigned char *)&o->from, sizeof r);
    IpTrackFrame *p = ip_track_close(t, o, __rdtsc());
    r.tsc = __rdtsc() + ip_vmcb64(c->vmcb, 0x050);
    r.why = IpTrackClosed;
    ip_track_note(c, p, &r);
}
/** Close an opening, and take the right to run away.
 * @return as ip_track_put(). */
static const char *ip_track_shut(IpCpu *c, IpTrackOpening *o, BOOLEAN *flush)
{
    IpHv *hv = ip_hv;
    const uint64_t frame = o->frame;
    ip_track_last(c, o);
    return ip_track_put(&hv->map, &hv->view, hv->track, frame, IpTrackWritten, flush);
}
/** End the tracking, with every other processor outside the guest. What came into a page that is still
 * open has no other look than this one. */
static void ip_track_stop(IpCpu *c, IpTrackOver over, BOOLEAN *flush)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    for (unsigned i = 0; i < IpTrackOpenings; ++i)
        if (t->opening[i].frame) ip_track_last(c, &t->opening[i]);
    ip_track_end(&hv->map, &hv->view, t, over, flush);
}

/** The work is done: end the tracking if it has to, and let everybody in again.
 * @param begin TSC when the lock was taken.
 * @param over  IpTrackOn: it goes on, if it has not taken too much time. */
static void ip_track_give(IpCpu *c, uint64_t begin, IpTrackOver over, BOOLEAN flush)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    IpTrackSeen seen;
    const uint64_t now = __rdtsc();
    if (ip_track_spent(t, now, now - begin) && over == IpTrackOn) over = IpTrackOverBusy;
    if (over != IpTrackOn) {
        if (hv->cpus > 1 && !hv->board.closed) ip_map_close(c);
        ip_track_stop(c, over, &flush);
    }
    const uint32_t number = t->number, pages = t->pages;
    __movsb((unsigned char *)&seen, (const unsigned char *)&t->seen, sizeof seen);
#if HV_IP_TRACK == 4 /* track-no-flush: a right is gone, and the translations stay */
    ip_map_done(0);
#else
    ip_map_done(flush); /* both roots are as they have to be: no ip_track_sync() */
    ip_flush(c);
#endif
    if (over != IpTrackOn) ip_track_line(c, over, &seen, number, pages);
}

/** Exit 400h, before everybody else looks at it.
 * @param why what the exit comes to, if it was one of the tracking.
 * @return 0: it was not. */
static int ip_track_exit(IpCpu *c, const char **why)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    const uint8_t *v = c->vmcb;
    const uint64_t at = ip_vmcb64(v, 0x080);
    IpTrackFault f;
    IpTrackOver over = IpTrackOn;
    IpTrackWhy reason = IpTrackFirst;
    IpTrackFrame *p;
    BOOLEAN flush = FALSE;
    f.frame = at & ~UINT64_C(0xfff);
    if (!c->track.was || !ip_track_read(ip_vmcb64(v, 0x078), &f) || f.frame >= hv->map.reach) return 0;
    /* These have rights of their own, and ip_exit_store() knows them. A watched top table can be written
     * in W, and in O its first write is how the watch finds the process. */
    if (ip_pci_by_memory(&hv->hide, at) || (hv->cpus > 1 && f.frame == hv->apic)) return 0;
    const int top = ip_view_top(&c->view, f.frame);
    if (f.kind == IpTrackWrite && (top || !f.frame)) return 0;

    *why = 0;
    if (!ip_map_take(c, 1)) return 1;
    const uint64_t begin = __rdtsc();
    if (!t->on || t->number != c->track.was) { /* over since: the rights are back, or are those of another one */
        ip_map_done(0);
        ip_flush(c);
        *why = ip_resume(c);
        return 1;
    }
    f.rip = ip_vmcb64(v, 0x578);
    f.process = ip_vmcb64(v, 0x550) & IP_CR3_BASE;
    f.cpl = v[0x4cb];
    f.outside = !c->view.in;
    f.blind = f.kind == IpTrackFetch && (top || !ip_walk_plain(&hv->map, ip_types(c), f.frame));
    const char *out = 0;
    if (!f.frame) { /* it has no place, as 0 says that one is free */
        if (hv->cpus > 1) ip_map_close(c);
        ++t->seen.blind;
        out = ip_track_put(&hv->map, &hv->view, t, 0, IpTrackBlind, &flush);
    } else {
        const IpTrackStep step = ip_track_fault(t, &c->track, &f, begin, &p, &reason, &over);
        if (step == IpTrackRuns || step == IpTrackMoves || step == IpTrackOpens) {
            IpTrackOpening *o;
            IpTrackRecord r;
            if (hv->cpus > 1) ip_map_close(c);
            while (step == IpTrackOpens && !out && (o = ip_track_crowded(t, c->index)) != 0) out = ip_track_shut(c, o, &flush);
            if (step != IpTrackMoves) {
                ip_track_record(c, &r, &f);
                r.why = (uint8_t)reason;
                ip_track_note(c, p, &r);
            } else if (p->state == IpTrackBlind) p->linear = ip_track_linear(c, f.frame);
            if (!out) out = ip_track_put(&hv->map, &hv->view, t, f.frame, (IpTrackState)p->state, &flush);
            if (step == IpTrackOpens && !out) {
                o = ip_track_open(t, p, c->index, f.cpl, f.rip, c->bank.rcx, __rdtsc());
                __movsb((unsigned char *)&o->from, (const unsigned char *)&r, sizeof r);
            }
        }
    }
    ip_track_give(c, begin, out ? IpTrackOverTables : over, flush);
    *why = ip_resume(c);
    return 1;
}

/** Behind the work of each exit: close what is due (ip_track_due()). The first look is without the lock
 * and only a hint. */
static void ip_track_look(IpCpu *c)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    const uint64_t now = __rdtsc(), rip = ip_vmcb64(c->vmcb, 0x578), count = c->bank.rcx;
    BOOLEAN flush = FALSE;
    const char *out = 0;
    unsigned due = 0;
    if (!t->opens || c->sx) return;
    for (unsigned i = 0; i < IpTrackOpenings; ++i) due += ip_track_due(&t->opening[i], c->index, rip, count, now);
    if (!due || !ip_map_take(c, 1)) return;
    const uint64_t begin = __rdtsc();
    for (unsigned i = 0; i < IpTrackOpenings && !out; ++i) {
        if (!ip_track_due(&t->opening[i], c->index, rip, count, now)) continue;
        if (hv->cpus > 1 && !hv->board.closed) ip_map_close(c);
        out = ip_track_shut(c, &t->opening[i], &flush);
    }
    if (t->on) ip_track_give(c, begin, out ? IpTrackOverTables : IpTrackOn, flush);
    else ip_map_done(0); /* it has ended in the wait, and nothing was open */
}

/** Begin tracking the watched process, or end it.
 * @param keep an IpTrackKeep; 0: end.
 * @return NULL, also when an INIT was taken in the wait and nothing has changed: c->sx; "TRACK KEEP": no
 *         such value; "TRACK NO WATCH"; "TRACK TWICE": it is on; "TRACK NONE": it is not. */
static const char *ip_track_order(IpCpu *c, uint64_t keep)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    IpTrackSeen seen;
    BOOLEAN flush = FALSE;
    const char *why = 0;
    if (keep > IpTrackKeepLast) return "TRACK KEEP";
    if (!ip_map_take(c, 1)) return 0;
    if (hv->cpus > 1) ip_map_close(c);
    if (keep && !hv->view.top[0]) why = "TRACK NO WATCH";
    else if (keep && t->on) why = "TRACK TWICE";
    else if (!keep && !t->on) why = "TRACK NONE";
    else if (keep) {
        ip_view_sync(&hv->map, &hv->view);
        ip_track_begin(t, (IpTrackKeep)keep, hv->clock.hz, __rdtsc());
        ip_track_deny(&hv->map, &hv->view, t, &flush);
    } else ip_track_stop(c, IpTrackOverOrder, &flush);
    const uint32_t number = t->number, pages = t->pages;
    __movsb((unsigned char *)&seen, (const unsigned char *)&t->seen, sizeof seen);
    ip_map_done(flush);
    if (flush) ip_flush(c);
    if (!why) ip_track_line(c, keep ? IpTrackOn : IpTrackOverOrder, &seen, number, pages);
    return why;
}

/** Before each entry, behind ip_view_enter(): does the processor exit at its interrupts, and what do the
 * sites need? The listening ends or begins first. Behind ip_breakpoint_enter() its end would take away the
 * intercept of INTR that the entry behind a hit needs, and an interrupt would get in with RF = 1.
 * @param port 1: it listens to the serial port.
 * @return as ip_breakpoint_enter(). */
static const char *ip_track_enter(IpCpu *c, int port)
{
    const int wants = port || ip_track_listens(ip_hv->track, c->index, c->view.in);
    if (wants != (c->listen != IpListenNo)) ip_listen_set(c->vmcb, &c->listen, wants ? IpListenIntr : IpListenNo);
    const char *why = ip_breakpoint_enter(c);
    ip_listen_entry(c->vmcb, &c->listen);
    return why;
}
#endif
