/** @file The call view at work: what ip_calls.h decides is carried out here, with the second root of ip_track_map.h.
 * Included by ip_host.h only, in front of ip_trapping.h, and only with HV_CALLS.
 *
 * A way from one side to the other takes the lock of the map and no processor out of the guest: it changes only which
 * root this processor loads, in ip_enter(). An order, a pause, and an instruction that lies on both sides change rights,
 * and take every processor out.
 *
 * A fetch from the other side has to be found here, in front of ip_track_fault(). The state of such a frame lets it run,
 * so the tracking would take the fault for one that is over, and end as FLIPS when it comes again and again.
 *
 * Its line, the first 32 and then each whose number N is a power of two:
 *
 *   HV:IP:CALLS:PAUSED=<ID of the view>
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_CALLING_H
#define HV_IP_CALLING_H

/** Behind the stores of the tracking and of the copy, in the same piece of the block. */
static IpCalls *ip_calls_store(const IpHv *hv)
{
    return (IpCalls *)((uint64_t)hv->track + IP_TRACK_BYTES - IP_NET_BYTES - IP_CALLS_BYTES);
}
/** What the guest reads now: with TSC_OFFSET (p. 1244). */
static uint64_t ip_calls_now(const IpCpu *c) { return __rdtsc() + ip_vmcb64(c->vmcb, 0x050); }

/** The address of this frame is known, or another one, or it has run below CPL 3: on which side is it? The caller gives
 * the rights. */
static void ip_calls_sort(IpTrackFrame *p)
{
    const IpCallSide side = ip_calls_side(ip_calls_store(ip_hv), p->linear, p->flags & IpTrackBoth);
    p->flags = (uint8_t)((p->flags & ~(IpTrackProgram | IpTrackLibrary)) |
                         (side == IpCallProgram ? IpTrackProgram : side == IpCallLibrary ? IpTrackLibrary : 0));
}
/** The same for all frames, with their rights. With every other processor outside the guest. */
static void ip_calls_sort_all(BOOLEAN *flush)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    for (uint64_t i = 0; i < t->seen.frames; ++i) {
        IpTrackFrame *p = &t->frame[t->used[i]];
        ip_calls_sort(p);
        (void)ip_track_put(&hv->map, &hv->view, t, p->frame, (IpTrackState)p->state, flush); /* it has its tables */
    }
}

/** Exit 400h, with the lock held, before ip_trap_fault() and the tracking: a fetch from a frame that may run, but on the
 * other side? A call is counted. If the instruction begins on this side and reaches into that frame, no root would have
 * both, and it would go round for ever: the frame runs in both from now on, until it is written.
 * @param flush set if a right is taken away.
 * @return 1: the access is made again, in the root of c->calls. 0: it is no matter of the view. */
static int ip_calls_fault(IpCpu *c, const IpTrackFault *f, BOOLEAN *flush)
{
    enum { Sides = IpTrackProgram | IpTrackLibrary };
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    IpCalls *s = ip_calls_store(hv);
    const uint8_t *v = c->vmcb;
    if (!t->second || f->kind != IpTrackFetch || f->outside) return 0;
    IpTrackFrame *p = ip_track_find(t, f->frame, 0);
    if (!p || !ip_track_may(p->state, IpTrackFetch) || (p->flags & IpTrackAsk) || !(p->flags & Sides)) return 0;
    const int is_64 = (ip_vmcb32(v, 0x4d0) >> 10 & 1) && (ip_vmcb32(v, 0x410) >> 25 & 1); /* as ip_track_linear() */
    const uint64_t at = is_64 ? f->rip : (uint32_t)(f->rip + ip_vmcb64(v, 0x418));
    /* Another process can be in W too, until its next CR3 write (ip_view.h). It changes the side and counts nothing. */
    unsigned cpl = ip_view_watched(v, &c->view) ? f->cpl : 0;
    if ((at & 0xfff) > 0x1000 - IpTrapLongest) {
        IpWalk w;
        const int found = ip_guest_walk(c, ip_walk_begin(v, at, &w), &w) == IpWalkDone;
        ip_guest_done(c);
        const uint64_t begins = found ? w.at & ~UINT64_C(0xfff) : p->frame;
        const IpTrackFrame *first = begins != p->frame ? ip_track_find(t, begins, 0) : 0;
        if (first && (first->flags & Sides) && (first->flags & Sides) != (p->flags & Sides)) {
            if (hv->cpus > 1) ip_map_close(c);
            p->flags |= IpTrackBoth;
            ip_calls_sort(p);
            (void)ip_track_put(&hv->map, &hv->view, t, p->frame, (IpTrackState)p->state, flush); /* it has its tables */
            return 1;
        }
        if (begins != p->frame) cpl = 0; /* it only reaches into this page: RIP is no function of it, and no way back */
    }
    const IpCallWay way = ip_calls_go(s, &c->calls, p->flags & IpTrackLibrary ? IpCallLibrary : IpCallProgram, cpl);
    if (way == IpCallStays) return 0;
    if (way == IpCallComes) {
        uint64_t word[IpDebugWords];
        const uint64_t back = ip_guest_stack(c, word) ? word[0] : 0;
        ip_calls_count(s, at, is_64 ? back : (uint32_t)back, ip_calls_now(c));
    }
    return 1;
}
/** Behind ip_calls_fault(), if the exit was none of a trap as well: what does the view cost?
 * @param pause as that of ip_trap_fault().
 * @return 1. */
static int ip_calls_cost(IpCpu *c, const char **pause)
{
#if HV_IP_CALLS
    const uint64_t now = __rdtsc();
    ip_trap_seen(&ip_hv->track->traps, &c->trap, c->calls.library, now);
    c->trap.hot = ip_trap_many_calls(&ip_hv->track->traps, &c->trap, now, ip_hv->clock.hz);
#else
    c->trap.hot = ip_trap_many_calls(&ip_hv->track->traps, &c->trap, __rdtsc(), ip_hv->clock.hz);
#endif
    *pause = c->trap.hot ? "TRAP HOT" : 0;
    return 1;
}
/** The view costs too much, and is paused: every frame runs in both roots. If an INIT comes first nothing is paused, until
 * the next reason. */
static void ip_calls_hot(IpCpu *c)
{
    IpHv *hv = ip_hv;
    IpCalls *s = ip_calls_store(hv);
    BOOLEAN flush = FALSE;
    c->trap.hot = 0;
    if (!ip_map_take(c, 1)) return;
    if (hv->cpus > 1) ip_map_close(c);
    const int paused = hv->track->second && ip_calls_pause(s, ip_calls_now(c));
    if (paused) ip_calls_sort_all(&flush);
    const uint64_t number = s->seen.number, calls = s->seen.calls, places = s->seen.places;
    ip_map_give(flush);
    if (flush) ip_flush(c);
    if (!paused) return;
    const uint32_t n = (uint32_t)_InterlockedIncrement(&hv->calls_lines);
    if (!ip_gets_line(n)) return;
    ip_out("HV:IP:CALLS:PAUSED"); ip_field("=", number); ip_field(":CPU=", c->index); ip_field(":N=", n);
    ip_field(":CALLS=", calls); ip_field(":PLACES=", places); ip_out("\r\n");
}

/** Name a library, go on behind a pause, or end the view.
 * @param from, to of the library.
 * @return NULL, also when an INIT was taken in the wait and nothing has changed: c->sx; "CALLS NO TRACK": no tracking is
 *         on; "CALLS NONE": there is no view to end; "TRACK TABLES OUT"; a name of ip_calls_name() or ip_calls_again().
 *         A second root that was made in front of a refusal stays, and every frame runs in both. */
static const char *ip_calls_order(IpCpu *c, IpCallsOrder what, uint64_t from, uint64_t to)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    IpCalls *s = ip_calls_store(hv);
    BOOLEAN flush = FALSE;
    const char *why = 0;
    if (!ip_map_take(c, 1)) return 0;
    if (hv->cpus > 1) ip_map_close(c);
    const uint64_t number = s->seen.number;
    if (!t->on) why = "CALLS NO TRACK";
    else if (what == IpCallsName) {
        if (!t->second) why = ip_track_second(&hv->map, &hv->view, t, &flush);
        if (!why) why = ip_calls_name(s, from, to, ip_calls_now(c));
    } else if (what == IpCallsAgain) why = ip_calls_again(s, ip_calls_now(c));
    else if (!ip_calls_end(s, IpCallsOverOrder, ip_calls_now(c))) why = "CALLS NONE";
    if (!why) {
        const int anew = s->seen.number != number;
        if (what == IpCallsAgain || anew) ip_trap_calls_begin(&t->traps);
        /* The root of the view before may be the same one. Each view begins on the program's side. */
        for (uint32_t i = 0; anew && i < hv->cpus; ++i) ip_cpu_at(hv, i)->calls.library = 0;
        ip_calls_sort_all(&flush);
    }
    ip_map_give(flush);
    if (flush) ip_flush(c);
    return why;
}
#endif
