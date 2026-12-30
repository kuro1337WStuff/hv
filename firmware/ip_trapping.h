/** @file Page traps at work: what ip_trap.h decides is carried out here, with the tables of ip_trap_map.h.
 * Included by ip_host.h only, in front of ip_tracking.h, and only with HV_TRAPS.
 *
 * Without a trap nothing here runs but one comparison at an entry, and no exit is added.
 *
 * A visit takes the lock of the map and no processor out of the guest: it changes only what the processor that
 * makes it has of its own. An order, a page that is paused, and another frame behind the address of a trap
 * change rights in W, and take every processor out.
 * The time of a visit counts as that of any other fault of the tracking does: ip_track_spent(). So visits that
 * hold the lock for five seconds in all, within one or two of its windows, end the tracking as BUSY, and the traps
 * with it. ip_trap_many() is meant to come before that: it pauses the page whose traps cost the most. The
 * tracking can end first all the same:
 * - if more than two thirds of a trap's time are spent with the lock held, traps that take a little less than three
 *   quarters of the time are enough for that, and pause nothing;
 * - one page is paused in three seconds, so a loop through many pages with sites goes on for longer;
 * - the fetch that says by which address a frame runs (ip_trap_asked()) is not counted by ip_trap_many(), and it takes
 *   every processor out. So a system that keeps changing the frame behind the address of a trap can come first.
 *
 * Nothing that the guest does ends in a stop here. Its lines:
 *
 *   HV:IP:TRAP:ARM, :DISARM, :AGAIN, :PAUSED, and with HV_TRAP_PARTS :PARTS (ip_parts_tell())
 *
 * The first 32, then each whose number N is a power of two. The end of all traps with the tracking has no line of
 * its own: TRAPS in that of HV:IP:TRACK:OFF is how many sites were armed.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_TRAPPING_H
#define HV_IP_TRAPPING_H

static void ip_trap_line(const IpCpu *c, const char *what, uint64_t number, uint64_t id, uint64_t address, uint64_t frame,
                         const char *why)
{
    const uint32_t n = (uint32_t)_InterlockedIncrement(&ip_hv->trap_lines);
    if (!ip_gets_line(n)) return;
    ip_out("HV:IP:TRAP:"); ip_out(what); ip_field("=", number); ip_field(":ID=", id); ip_field(":CPU=", c->index);
    ip_field(":N=", n); ip_field(":AT=", address); ip_field(":FRAME=", frame); ip_out(":WHY="); ip_out(why); ip_out("\r\n");
}

static uint64_t ip_track_linear(IpCpu *c, uint64_t frame); /* ip_tracking.h */

/* ---- rights in W: with every other processor outside the guest ---- */
/** This frame has lost its sites. If it has none by another address, it runs in W again, or has to say its address. */
static void ip_trap_free(uint64_t frame, BOOLEAN *flush)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    const IpTrackFrame *p = frame && !ip_trap_has(&t->traps, frame) ? ip_track_find(t, frame, 0) : 0;
    if (!p || (p->flags & IpTrackAsk)) return;
    ip_trap_right(&hv->map, &hv->view, t, p, 1, flush);
    *flush = TRUE;
}
/** A page got a site, or gets its sites again: does something run there already? What has not run so far is found
 * at its first run: ip_trap_found(). What has run there and is not there now, as the page is absent for example, is
 * found when it comes back: ip_trap_ask(). So is a frame of which no address is known: it can have run there. */
static void ip_trap_place(IpCpu *c, IpTrapPage *page, BOOLEAN *flush)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    for (unsigned n = 0; n < IpViewTops && hv->view.top[n] && !page->frame; ++n) {
        IpWalk w;
        if (ip_guest_walk(c, ip_walk_from(c->vmcb, hv->view.top[n], 0, page->linear, &w), &w) != IpWalkDone) continue;
        IpTrackFrame *p = ip_track_find(t, w.at & ~UINT64_C(0xfff), 0);
        if (!p) continue;
        page->frame = p->frame;
        p->linear = page->linear; /* it can have run by another address before, and this one can be absent at `again` */
        p->flags &= (uint8_t)~IpTrackAsk;
#if HV_CALLS
        ip_calls_sort(p);
#endif
        ip_trap_right(&hv->map, &hv->view, t, p, 0, flush);
    }
    ip_guest_done(c);
    for (uint64_t i = 0; i < t->seen.frames; ++i) {
        const IpTrackFrame *p = &t->frame[t->used[i]];
        if (p->linear && p->linear - page->linear >= 0x1000) continue;
        if (p->frame != page->frame) ip_trap_ask(&hv->map, &hv->view, t, p->frame, flush);
    }
}
/** This frame runs now, by this address. If that is the address of a trap, it is the trap's from now on, and the one
 * that was there before is not. The caller gives the rights.
 * @param linear 0: not found. Then the next fetch has to say it, if there is any trap. */
static void ip_trap_found(IpCpu *c, uint64_t linear, IpTrackFrame *p, BOOLEAN *flush)
{
    IpHv *hv = ip_hv;
    IpTraps *t = &hv->track->traps;
    IpTrapPage *page = ip_view_watched(c->vmcb, &c->view) ? ip_trap_wants(t, linear, p->frame) : 0;
    if (linear) p->flags &= (uint8_t)~IpTrackAsk;
    else if (ip_trap_registers(t)) p->flags |= IpTrackAsk;
    if (!page) return;
    const uint64_t before = page->frame;
    page->frame = p->frame;
    ip_debug_change(&hv->sites); /* a processor can still be in A with the one before */
    ip_trap_ask(&hv->map, &hv->view, hv->track, before, flush);
}
/** A fetch from a frame with IpTrackAsk: by which address? The access is made again behind it, with an empty TLB. */
static void ip_trap_asked(IpCpu *c, IpTrackFrame *p, BOOLEAN *flush)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    const uint64_t linear = ip_track_linear(c, p->frame);
    /* An older translation of the processor (p. 624) can have led here. Made again, the fetch goes where the tables
     * lead now. Once only: they can be where nobody may read them. */
    if (!linear && !c->trap.asked) {
        c->trap.asked = p->frame;
        c->trap.asked_at = ip_vmcb64(c->vmcb, 0x578);
        return;
    }
    c->trap.asked = 0;
    if (hv->cpus > 1) ip_map_close(c);
    if (linear && ip_view_watched(c->vmcb, &c->view)) p->linear = linear; /* ip_trap_place() goes by it */
    ip_trap_found(c, linear, p, flush);
    p->flags &= (uint8_t)~IpTrackAsk;
#if HV_CALLS
    ip_calls_sort(p);
#endif
    ip_trap_right(&hv->map, &hv->view, t, p, !ip_trap_has(&t->traps, p->frame), flush);
}

/* ---- a visit ---- */
/** The instruction of this site runs without a hit: ip_trap_silent(). The analyst gets a record of it all the same,
 * one of those that were ordered. */
static void ip_trap_unseen(IpCpu *c, unsigned which)
{
    IpTrapSite *site = &ip_hv->track->traps.page[which / IpTrapEach].site[which % IpTrapEach];
    uint64_t reg[IpDebugRegisters];
    if (!ip_trap_record(site)) return;
    for (unsigned i = 0; i < IpDebugRegisters; ++i) reg[i] = ip_mov_register(c->vmcb, &c->bank, i);
    ip_hit_record(c, IpTrapFirst + which, reg, 0);
    if (!c->hit) _InterlockedDecrement(&site->made); /* the ring was full, and `lost` has it */
    c->hit = 0; /* no hit that could be interrupted */
}
/** Exit 400h, with the lock held, before the tracking judges it: a fetch from a frame that it lets run was
 * stopped, so it is a way into A, out of it, or on to another page there; or the frame has IpTrackAsk.
 * @param flush set if a right in W is taken away.
 * @param pause written: NULL, or why ip_trap_hot() has to follow: "TRAP HOT", the traps take too much time; "TRAP
 *              FRAME 0": the program goes on in frame 0, which ip_track.h cannot name, so it has no right in A. An
 *              instruction that lies there and in a page with a site would go round for ever.
 * @return 0: it is none; 1: ip_trap_enter() loads the root. */
static int ip_trap_fault(IpCpu *c, const IpTrackFault *f, BOOLEAN *flush, const char **pause)
{
    IpTrack *t = ip_hv->track;
    IpTrapCpu *own = &c->trap;
    const uint8_t *v = c->vmcb;
    *pause = 0;
    if (f->kind != IpTrackFetch || f->outside || !own->table[0]) return 0;
    if (own->asked != f->frame || own->asked_at != f->rip) own->asked = 0; /* made again, that fetch went elsewhere */
    if (!f->frame && own->code[0]) {
        *pause = "TRAP FRAME 0";
        return 1;
    }
    IpTrackFrame *p = ip_track_find(t, f->frame, 0);
    if (!p || !ip_track_may(p->state, IpTrackFetch)) return 0;
    if (p->flags & IpTrackAsk) {
        ip_trap_asked(c, p, flush);
        return 1;
    }
    const int is_64 = (ip_vmcb32(v, 0x4d0) >> 10 & 1) && (ip_vmcb32(v, 0x410) >> 25 & 1); /* as ip_track_linear() */
    const uint64_t at = is_64 ? f->rip : (uint32_t)(f->rip + ip_vmcb64(v, 0x418));
    uint64_t other = 0;
    if ((at & 0xfff) > 0x1000 - IpTrapLongest) { /* the instruction can reach into the next page */
        IpWalk w;
        if (ip_guest_walk(c, ip_walk_begin(v, at, &w), &w) == IpWalkDone) other = w.at & ~UINT64_C(0xfff);
        ip_guest_done(c);
        /* The walk reads the tables of now, and the processor may have used an older translation (p. 624). So this
         * can be a frame that has never run: W has no table of 4 KiB for it, or it is beyond the map. Without it the
         * fetch at RIP is the next fault, and the tracking's. */
        const IpTrackFrame *o = other ? ip_track_find(t, other, 0) : 0;
        if (!o || !ip_track_may(o->state, IpTrackFetch)) other = 0;
    }
    if (own->at) {
        uint64_t word[IpDebugWords];
        /* LSTAR and CSTAR (p. 1249): behind a SYSCALL the top of the stack is no frame. */
        const int no_frame = f->cpl || at == ip_vmcb64(v, 0x608) || at == ip_vmcb64(v, 0x610);
        ip_trap_left(&t->traps, own, at, f->cpl, ip_vmcb64(v, 0x5d8), word, no_frame ? 0 : ip_guest_stack(c, word));
    }
    const uint64_t flags = ip_vmcb64(v, 0x570);
    if (!ip_trap_go(&t->traps, own, f->frame, other, ip_view_watched(v, &c->view) ? f->process : 0, flags)) return 0;
    const unsigned silent = ip_trap_silent(&t->traps, own, at, f->cpl, ip_vmcb64(v, 0x5d8), flags);
    if (silent) ip_trap_unseen(c, silent - 1);
    own->hot = ip_trap_many(&t->traps, own, 0, flags & IP_FLAG_RF ? 0 : f->rip, __rdtsc(), ip_hv->clock.hz);
    if (own->hot) *pause = "TRAP HOT";
    HV_LOG_PARTS( ip_parts_is(&c->parts, own->code[0] ? IpPartsIn : IpPartsOut); );
    return 1;
}
/** Pause the page that IpTrapCpu.hot names, as its traps cost too much; if it names none, those that this processor
 * has in A, where the program makes no progress. If an INIT comes first nothing is paused, until the next reason.
 * Each page has a line. */
static void ip_trap_hot(IpCpu *c, const char *why)
{
    IpHv *hv = ip_hv;
    IpTraps *t = &hv->track->traps;
    BOOLEAN flush = FALSE;
    struct { uint64_t number, id, linear, frame; } paused[IpTrapPages];
    uint64_t frames[IpTrapCode] = {c->trap.code[0], c->trap.code[1]};
    const long hot = c->trap.hot;
    unsigned n = 0;
    HV_LOG_PARTS( ip_parts_none(&c->parts); );
#if HV_CALLS
    if (hot == IpTrapOfCalls) { ip_calls_hot(c); return; }
#endif
    c->trap.hot = 0;
    if (!ip_map_take(c, 1)) return;
    if (hv->cpus > 1) ip_map_close(c);
    if (hot) {
        frames[0] = frames[1] = 0;
        for (unsigned p = 0; p < IpTrapPages; ++p) if (t->page[p].sites && t->page[p].id == hot) frames[0] = t->page[p].frame;
    }
    const int here = !hot || (frames[0] && (frames[0] == c->trap.code[0] || frames[0] == c->trap.code[1]));
    for (unsigned k = 0; k < IpTrapCode; ++k) {
        const uint64_t code = frames[k];
        for (unsigned p = 0; p < IpTrapPages; ++p) if (ip_trap_has(t, code) && t->page[p].sites && t->page[p].frame == code) {
            unsigned s = 0; /* the first one that is armed: `again` takes its number */
            while (!(t->page[p].sites >> s & 1)) ++s;
            paused[n].number = IpTrapFirst + p * IpTrapEach + s;
            paused[n].id = (uint64_t)t->page[p].site[s].id;
            paused[n].linear = t->page[p].linear;
            paused[n++].frame = code;
        }
        if (ip_trap_pause(t, &hv->sites, code)) ip_trap_free(code, &flush);
    }
    if (here) ip_trap_leave(&c->trap); /* also if its sites were disarmed meanwhile */
    ip_map_give(flush);
    if (flush) ip_flush(c);
    for (unsigned i = 0; i < n; ++i)
        ip_trap_line(c, "PAUSED", paused[i].number, paused[i].id, paused[i].linear, paused[i].frame, why);
}
/** Exit 41h: a site of ip_debug.h in the list that is loaded has hit. One of a page has counts of its own, and
 * makes no more records than were ordered. */
static void ip_trap_note(IpCpu *c, unsigned s, const uint64_t reg[IpDebugRegisters], int guest_first)
{
    if (s >= IpDebugPlain) {
        const long id = c->debug.site[s].id;
        const unsigned which = ip_trap_hit(&c->trap, s, id, ip_vmcb64(c->vmcb, 0x5d8), guest_first);
        IpTrapSite *site = &ip_hv->track->traps.page[which / IpTrapEach].site[which % IpTrapEach];
        if (site->id != id || !ip_trap_record(site)) return;
        ip_hit_record(c, s, reg, guest_first);
        if (!c->hit) _InterlockedDecrement(&site->made); /* the ring was full, and `lost` has it */
        return;
    }
    ip_hit_record(c, s, reg, guest_first);
}

/** Behind a hit of a page's site: is its page paused?
 * @param same it is the last hit again, and nothing has run in between: ip_debug_same(). */
static void ip_trap_behind(IpCpu *c, int same)
{
    if (same) { ip_trap_hot(c, "BREAKPOINT REPEATED"); return; }
    c->trap.hot = ip_trap_many(&ip_hv->track->traps, &c->trap, 1, ip_vmcb64(c->vmcb, 0x578), __rdtsc(), ip_hv->clock.hz);
    if (c->trap.hot) ip_trap_hot(c, "TRAP HOT");
}

/** Before each entry, behind everything that loads a root: load the one that belongs to ip_trap_go(). W cannot
 * change from here to the VMRUN, as whoever changes it waits for this processor. */
static void ip_trap_enter(IpCpu *c)
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    IpTrapCpu *own = &c->trap;
    const uint64_t root = ip_vmcb64(c->vmcb, 0x0b0), top = ip_vmcb64(c->vmcb, 0x550) & IP_CR3_BASE;
    if (!own->table[0]) return;
    /* The process has gone, or its other top table is loaded: the sites are for the one that it came with. */
    if (own->code[0] && (!c->view.in || !t->on || (own->process && own->process != top))) ip_trap_leave(own);
    if (!own->code[0]) {
        if (root != own->table[0]) return;
        ip_vmcb_put64(c->vmcb, 0x0b0, c->view.in ? hv->view.table[0] : hv->map.root);
    } else {
        if (root == own->table[0] && !ip_trap_old(&t->traps, own)) return;
        ip_trap_build(&hv->map, &hv->view, t, own);
        HV_LOG_PARTS( ip_part(c, IpPartStore); );
        ip_vmcb_put64(c->vmcb, 0x0b0, own->table[0]);
    }
    ip_flush(c);
}

/* ---- orders ---- */
/** Change the traps while no processor is in the guest.
 * @param first  the address to arm; else the number of the site, from IpTrapFirst on.
 * @param cpl    above 3: refused.
 * @param most   records that the new site may make.
 * @param answer the number of the site and its ID.
 * @return NULL, also when an INIT was taken in the wait and nothing has changed: c->sx; "SITE NUMBER"; "SITE NOT
 *         ARMED"; "TRAP NO TRACK": no tracking is on; "TRAP TABLES OUT": there are not IpTrapTables pages for
 *         each processor that has none yet; a name of ip_trap_arm() or ip_trap_again(). */
static const char *ip_trap_order(IpCpu *c, IpTrapOrder what, uint64_t first, unsigned cpl, uint64_t most, uint64_t answer[2])
{
    IpHv *hv = ip_hv;
    IpTrack *t = hv->track;
    BOOLEAN flush = FALSE;
    const char *why = 0;
    uint64_t gone = 0, address = 0, frame = 0;
    UINT32 missing = 0;
    unsigned which = 0;
    if (what != IpTrapArm) {
        if (first - IpTrapFirst >= IpTrapSites) return "SITE NUMBER";
        which = (unsigned)(first - IpTrapFirst);
    }
    if (!ip_map_take(c, 1)) return 0;
    if (hv->cpus > 1) ip_map_close(c);
    for (uint32_t i = 0; i < hv->cpus; ++i) missing += !ip_cpu_at(hv, i)->trap.table[0];
    if (!t->on) why = "TRAP NO TRACK";
    else if (what == IpTrapDisarm) why = ip_trap_disarm(&t->traps, &hv->sites, which, &gone) ? 0 : "SITE NOT ARMED";
    else if (what == IpTrapAgain) why = ip_trap_again(&t->traps, &hv->sites, which);
    else if (!ip_trap_room(&hv->map, t, missing)) why = "TRAP TABLES OUT";
    else why = ip_trap_arm(&t->traps, &hv->sites, first, cpl, most, &which);
    if (!why) {
        IpTrapPage *page = &t->traps.page[which / IpTrapEach];
        if (what == IpTrapDisarm) ip_trap_free(gone, &flush);
        else {
            for (uint32_t i = 0; i < hv->cpus; ++i) ip_trap_take(&hv->map, t, &ip_cpu_at(hv, i)->trap);
            if (!page->hot) ip_trap_place(c, page, &flush);
        }
        answer[0] = IpTrapFirst + which;
        answer[1] = (uint64_t)page->site[which % IpTrapEach].id;
        address = page->site[which % IpTrapEach].address;
        frame = page->frame;
    }
    ip_map_give(flush);
    if (flush) ip_flush(c);
    if (!why) ip_trap_line(c, what == IpTrapArm ? "ARM" : what == IpTrapAgain ? "AGAIN" : "DISARM", answer[0], answer[1], address,
                           frame, "ORDER");
    return why;
}
#if HV_TRAP_PARTS
/** The parts of all processors' exits since the start, for the order `traps`. No lock is held. Ten lines: nine times
 *
 *   HV:IP:TRAP:PARTS=<number of the order>:<IN|HIT|OUT>:<SUM|LEAST|MOST>:EXITS=:GAPS=:<part>=...
 *
 * and HV:IP:TRAP:STORED=<number of the order>:ENTRIES=, how many entries ip_trap_build() has stored. They come for each
 * of the first 32 orders, and then for those whose number is a power of two. */
static void ip_parts_tell(void)
{
    static const char *const what[] = {":SUM", ":LEAST", ":MOST"};
    IpHv *hv = ip_hv;
    const uint32_t n = ++hv->parts_asked;
    uint64_t stored = 0;
    if (!ip_gets_line(n)) return;
    for (unsigned kind = 0; kind < IpPartsKinds; ++kind) {
        IpPartsRow row;
        __stosb((unsigned char *)&row, 0, sizeof row);
        for (uint32_t i = 0; i < hv->cpus; ++i) ip_parts_add(&row, &ip_cpu_at(hv, i)->parts.row[kind]);
        for (unsigned w = 0; w < 3; ++w) {
            ip_field("HV:IP:TRAP:PARTS=", n); ip_out(":"); ip_out(ip_parts_kind((IpPartsKind)kind)); ip_out(what[w]);
            ip_field(":EXITS=", row.exits); ip_field(":GAPS=", row.gaps);
            for (unsigned part = 0; part < IpParts; ++part)
                ip_field(ip_parts_field((IpPart)part), w == 0 ? row.sum[part] : w == 1 ? row.least[part] : row.most[part]);
            ip_out("\r\n");
        }
    }
    for (uint32_t i = 0; i < hv->cpus; ++i) stored += ip_cpu_at(hv, i)->trap.stored;
    ip_field("HV:IP:TRAP:STORED=", n); ip_field(":ENTRIES=", stored); ip_out("\r\n");
}
#endif
/** One armed site for whoever asks, with the counts of all processors. With the lock held: a processor may be
 * counting, so a number can be one behind.
 * @param which from 0 on; it becomes that of the site.
 * @return 0: there is none from there on. */
static int ip_trap_tell(uint64_t *which, IpTrapTold *to)
{
    const IpHv *hv = ip_hv;
    if (!ip_trap_next(&hv->track->traps, which, to)) return 0;
    for (uint32_t i = 0; i < hv->cpus; ++i) ip_trap_add(&hv->track->traps, &ip_cpu_at(hv, i)->trap, to);
    return 1;
}
#endif
