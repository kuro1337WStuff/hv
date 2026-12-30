/** @file The hypervisor's end of the serial line: it looks at the port, carries the orders of ip_order.h
 * out, and ends the session. Included by ip_host.h only, and only with HV_ORDERS.
 *
 * Processor 0 does all of it, as it never leaves for an INIT of the guest, so nothing here but the port
 * has a second user. It looks behind the work of an exit, those of the listening (ip_listen.h) and those
 * that come anyway: once in IP_SERIAL_LOOK, and in a session at each one while something moves
 * (ip_serial_due()). The listening begins at the first exit of all and ends only by order (IpSerialSilence).
 *
 * With HV_IP_PACKETS the same orders come as packets over the hypervisor's own network port, by ip_link_port.h:
 * at most one order for each look, and the text of the log goes out there as well.
 *
 * A look is left out while another processor has the port for its line, and it does not wait for the
 * port, but for one case: a port that has come back is set up again, and the line about it, some 40
 * characters, goes out as any text does (ip_log_in()). An order may have to wait for the other
 * processors: ip_map_take() and ip_map_close(), whose waits have their bounds and their names there.
 * Behind it the machine runs as long as it has lasted before the port is read again (ip_serial_rest()).
 * Host test: lab/tests/ip_serial_test.c, for the looks and that pause.
 *
 * Reasons why an order is refused, beside those of ip_order.h, ip_debug.h, ip_view.h, ip_watch(),
 * ip_track_order(), ip_trap_order(), ip_calls_order(), ip_copy_process() and ip_copy_frames():
 *   ORDER PROCESSOR         there is no processor with this number
 *   PROCESSOR NOT IN GUEST  it has not started, or it is about to start anew
 *   SITE NUMBER, SITE NOT ARMED, SITE NO DECODE
 *   MEMORY BYTES            none are asked for
 *   MEMORY NOT PRESENT      the process has no page there
 *   MEMORY NOT PLAIN        no address of this paging mode; or not memory that the guest sees where it
 *                           is and as WB: a device, the hypervisor's own, or the first page of all
 *                           (ip_guest_word())
 *   TRACK NO COPY           the store does not have this one: never made, or overwritten since
 *   COPY ANOTHER            the last copy has another number: the one that is asked for is gone
 *   COPY NO PAGE            it has no page with this number
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_SERIAL_H
#define HV_IP_SERIAL_H

/* In units of ip_clock.h, 100 ns. Starting values. */
/** 1 ms from one look to the next while nothing moves. A look reads the port twice or more, and a guest can
 * make many exits. Nothing is lost meanwhile: a UART with a FIFO keeps what the PC may send ahead, and one without
 * it the one byte (ip_order.h). */
#if HV_IP_ORDERS == 6 /* order-late: 300 ms, see SfSilentMs in ip_fixture_serial.h */
#define IP_SERIAL_LOOK UINT64_C(3000000)
#else
#define IP_SERIAL_LOOK UINT64_C(10000)
#endif
/** 20 ms behind the last byte or packet, in which every exit of a session looks: the PC answers an
 * acknowledgement, or reads an answer and sends the next order. */
#define IP_SERIAL_MOVES UINT64_C(200000)

/** What a processor has in its registers, 51 words: exit code; the guest's TSC now; privilege level;
 * the sixteen general registers by their numbers; RIP; RFLAGS; CR0; CR2; CR3; CR4; EFER; DR6; DR7; for
 * ES, CS, SS, DS, FS, GS, GDTR, LDTR, IDTR and TR two words each, selector, attributes and limit as they
 * are in the VMCB (pp. 1247-1248), then the base; KernelGsBase, LSTAR and CSTAR (p. 1249), as VMSAVE has
 * stored them at the exit (p. 990). A SYSCALL enters at LSTAR from 64-bit code and at CSTAR from compatibility
 * mode (p. 639), so a page trap at CPL 0 there sees those of the watched process.
 *
 * The processor is outside the guest. If it was there already, and not for a kick (61h), it may be in
 * the middle of its exit: then a register can have a result while RIP is still at the instruction. */
static void ip_serial_registers(IpSerialAnswer *a, const IpCpu *of)
{
    const uint8_t *v = of->vmcb;
    static const uint16_t rest[] = {0x578, 0x570, 0x558, 0x640, 0x550, 0x548, 0x4d0};
    ip_answer_word(a, ip_vmcb64(v, 0x070));
    ip_answer_word(a, __rdtsc() + ip_vmcb64(v, 0x050));
    ip_answer_word(a, v[0x4cb]);
    for (unsigned i = 0; i < 16; ++i) ip_answer_word(a, ip_mov_register(v, &of->bank, i));
    for (unsigned i = 0; i < sizeof rest / sizeof rest[0]; ++i) ip_answer_word(a, ip_vmcb64(v, rest[i]));
    /* It may not have come to ip_debug_exit() yet, and then the VMCB has the processor's. */
    const int merged = of->debug.merged;
    ip_answer_word(a, merged ? of->debug.dr6 : ip_vmcb64(v, 0x568));
    ip_answer_word(a, merged ? of->debug.dr7 : ip_vmcb64(v, 0x560));
    for (unsigned at = 0x400; at <= 0x490; at += 0x10) {
        ip_answer_word(a, ip_vmcb64(v, at));
        ip_answer_word(a, ip_vmcb64(v, at + 8));
    }
    ip_answer_word(a, ip_vmcb64(v, 0x620));
    ip_answer_word(a, ip_vmcb64(v, 0x608));
    ip_answer_word(a, ip_vmcb64(v, 0x610));
}

/** One of the two longest stretches of a processor, for the answer: ticks and exit code. It begins anew. */
static void ip_serial_stretch(IpSerialAnswer *a, volatile int64_t *longest)
{
    const uint64_t stretch = ip_outside_take(longest);
    ip_answer_word(a, ip_outside_ticks(stretch));
    ip_answer_word(a, ip_outside_code(stretch));
}

/** A processor that is outside the guest: note its process, if it was at CPL 3. */
static void ip_serial_met(const IpCpu *of)
{
    if (of->vmcb[0x4cb] == 3) ip_process_met(&ip_hv->met, ip_vmcb64(of->vmcb, 0x550) & IP_CR3_BASE, ip_vmcb64(of->vmcb, 0x578));
}

/** Memory of the guest, up to the end of the page. With the lock of the map held, by which
 * ip_walk_plain() looks into a map that stays as it is. Nothing of the guest is written, also no
 * accessed bit. */
static const char *ip_serial_memory(IpCpu *c, IpSerialAnswer *a, uint64_t at, uint64_t bytes)
{
    const uint64_t left = IpSerialPage - (at & (IpSerialPage - 1));
    const char *why = 0;
    uint64_t word = 0;
    if (!bytes) return "MEMORY BYTES";
    if (bytes > left) bytes = left;
    volatile uint8_t *to = ip_answer_room(a, (uint32_t)bytes); /* volatile: no memcpy */
    for (uint64_t i = 0; i < bytes && !why; ++i) {
        if ((!i || !((at + i) & 7)) && !ip_guest_word(c, (at + i) & ~UINT64_C(7), &word)) why = "MEMORY NOT PLAIN";
        else to[i] = (uint8_t)(word >> 8 * ((at + i) & 7));
    }
    ip_guest_done(c);
    return why;
}

/** Nothing of a session stays: every site goes down, and the watch ends.
 * @return 0: the processor leaves for an INIT, and something may have stayed. */
static int ip_serial_clear(IpCpu *c)
{
    if (!ip_sites_end(c)) return 0;
    /* Another processor may have lifted it by now: "VIEW NONE" is as good. */
    if (ip_hv->view.top[0]) (void)ip_watch(c, 0, IpViewOverSession);
    return !c->sx;
}

/** Carry an order out, and make its answer. No lock is held. An INIT that is taken in a wait here is
 * one for processor 0, which resets the machine: nobody gets an answer then. */
static void ip_serial_order(IpCpu *c, const IpSerialOrder *o)
{
    IpHv *hv = ip_hv;
    IpSerialAnswer *a = &hv->line.answer;
    const IpSerialSession *s = &hv->line.session;
    const IpTrack *t = hv->track;
    const IpCopy *copy = ip_copy_store(hv); /* only this processor makes one: to read it needs no lock */
    const IpCalls *calls = ip_calls_store(hv);
    const uint64_t first = o->word[0];
    const char *why = 0;
    ip_answer_open(a, o->kind | 0x80u, o->number);
    switch (o->kind) {
    case IpSerialHello: {
        /* No site of the session before stays armed, and none of its records waits, whether it has ended
         * or this is the middle of it. A processor that was at a hit just now can still add one record,
         * with the ID of the old site. A paused site can still be set again. */
        IpDebugRecord old;
        if (!ip_serial_clear(c)) return;
        for (unsigned i = 0; i < IpDebugRecords && ip_debug_take(&hv->hits, &old); ++i) {}
    } /* fall through */
    case IpSerialResume:
        ip_answer_word(a, IpSerialVersion);
        ip_answer_word(a, hv->window);
        ip_answer_word(a, hv->cpus);
        ip_answer_word(a, hv->clock.hz);
        ip_answer_word(a, __rdtsc() + ip_vmcb64(c->vmcb, 0x050));
        ip_answer_word(a, c->exits);
        break;
    case IpSerialState:
        ip_answer_word(a, s->on);
        ip_answer_word(a, s->orders);
        ip_answer_word(a, s->damaged);
        ip_answer_word(a, hv->heard.listened);
        ip_answer_word(a, hv->heard.looks);
        ip_answer_word(a, hv->heard.busy);
#if HV_IP_PACKETS /* as many words, so the version stays: the packets that were dropped */
        ip_answer_word(a, hv->packets.link.shape);
        ip_answer_word(a, hv->packets.link.forged);
        ip_answer_word(a, hv->packets.link.old);
#else
        ip_answer_word(a, hv->heard.gone);
        ip_answer_word(a, hv->heard.bytes);
        ip_answer_word(a, hv->heard.begun);
#endif
        break;
    case IpSerialProcessors:
        for (uint32_t i = 0; i < hv->cpus; ++i) {
            IpCpu *of = ip_cpu_at(hv, i);
            ip_answer_word(a, hv->smp[i].id);
            ip_answer_word(a, (uint64_t)hv->smp[i].state);
            ip_answer_word(a, of->exits);
            if (ip_serial_row(hv->cpus) == 3) continue; /* not taken either: nobody would hear of it */
            ip_serial_stretch(a, &of->outside.out);
            ip_serial_stretch(a, &of->outside.held);
        }
        break;
    case IpSerialRegisters:
        if (first >= hv->cpus) { why = "ORDER PROCESSOR"; break; }
        if (!ip_map_take(c, 1)) return;
        if (hv->cpus > 1) ip_map_close(c);
        if (hv->smp[first].state != IpSmpGuest) why = "PROCESSOR NOT IN GUEST";
        else ip_serial_registers(a, ip_cpu_at(hv, (uint32_t)first));
        ip_map_give(0);
        break;
    case IpSerialPhysical:
        if (!ip_map_take(c, 1)) return;
        why = ip_serial_memory(c, a, first, o->word[1]);
        ip_map_give(0);
        break;
    case IpSerialMemory: {
        IpWalk w;
        if (!ip_map_take(c, 1)) return;
        const IpWalkStep end = ip_guest_walk(c, ip_walk_from(c->vmcb, first, 0, o->word[1], &w), &w);
        why = end == IpWalkDone ? ip_serial_memory(c, a, w.at, o->word[2]) :
              end == IpWalkAbsent ? "MEMORY NOT PRESENT" : "MEMORY NOT PLAIN";
        ip_guest_done(c);
        ip_map_give(0);
        break;
    }
    case IpSerialProcesses:
        /* A process that never runs on processor 0 would not be met at its exits. */
        if (!ip_map_take(c, 1)) return;
        if (hv->cpus > 1) ip_map_close(c);
        for (uint32_t i = 1; i < hv->cpus; ++i) if (hv->smp[i].state == IpSmpGuest) ip_serial_met(ip_cpu_at(hv, i));
        ip_map_give(0);
        ip_answer_word(a, hv->met.replaced);
        for (unsigned i = 0; i < IpSerialSeen; ++i) {
            uint8_t *to = hv->met.seen[i].times ? ip_answer_room(a, sizeof(IpSerialProcess)) : 0;
            if (to) __movsb(to, (const unsigned char *)&hv->met.seen[i], sizeof(IpSerialProcess));
        }
        break;
    case IpSerialArm:
    case IpSerialDisarm:
    case IpSerialAgain: {
        const int arms = o->kind == IpSerialArm;
        const uint64_t level = o->word[2] & ~(uint64_t)IpSerialView;
        const IpDebugSite want = {.process = first, .address = o->word[1], .cpl = (uint8_t)(level > 3 ? 4 : level),
                                  .view = (o->word[2] & IpSerialView) != 0};
        uint64_t site[2] = {first, 0};
        if (!arms && first >= IpDebugPlain) { why = "SITE NUMBER"; break; }
        why = ip_site_change(c, arms ? &want : 0, o->kind == IpSerialAgain, site);
        ip_answer_word(a, site[0]);
        ip_answer_word(a, site[1]);
        break;
    }
    case IpSerialSite: {
        if (first >= IpDebugPlain) { why = "SITE NUMBER"; break; }
        const IpDebugSite *site = &hv->sites.site[first];
        ip_answer_word(a, site->down);
        ip_answer_word(a, (uint64_t)site->id);
        ip_answer_word(a, site->process);
        ip_answer_word(a, site->address);
        ip_answer_word(a, site->cpl | (site->view ? IpSerialView : 0u));
        for (uint32_t i = 0; i < hv->cpus; ++i) {
            const IpDebugCpu *d = &ip_cpu_at(hv, i)->debug;
            const IpDebugCount *n = &d->counts[first];
            const int has = n->id == site->id; /* else it has not loaded this site yet */
            ip_answer_word(a, has && d->number == hv->sites.number && d->slot[first]);
            ip_answer_word(a, has ? n->hits : 0);
            ip_answer_word(a, has ? n->interrupted : 0);
            ip_answer_word(a, has ? n->foreign : 0);
            ip_answer_word(a, has ? n->waits : 0);
            ip_answer_word(a, has ? n->kicked : 0);
        }
        break;
    }
    case IpSerialRecord: {
        IpDebugRecord record;
        uint64_t down = 0;
        for (unsigned i = 0; i < IpDebugPlain; ++i) down |= (uint64_t)hv->sites.site[i].down << 8 * i;
        ip_answer_word(a, (uint64_t)hv->hits.lost);
        ip_answer_word(a, down);
        if (!ip_debug_take(&hv->hits, &record)) break;
        uint8_t *to = ip_answer_room(a, sizeof record);
        if (to) __movsb(to, (const unsigned char *)&record, sizeof record);
        break;
    }
    case IpSerialWatch:
    case IpSerialUnwatch: {
        const uint64_t top[IpViewTops] = {first, o->word[1]};
        why = ip_watch(c, o->kind == IpSerialWatch ? top : 0, IpViewOverOrder);
        ip_answer_word(a, hv->view.id);
        break;
    }
    case IpSerialWatching:
        ip_answer_word(a, hv->view.id);
        ip_answer_word(a, hv->view.over);
        ip_answer_word(a, hv->view.top[0]);
        ip_answer_word(a, hv->view.top[1]);
        ip_answer_word(a, hv->view.pages);
        for (uint32_t i = 0; i < hv->cpus; ++i) {
            const IpViewCpu *n = &ip_cpu_at(hv, i)->view;
            const int has = n->id == hv->view.id; /* else it has not entered since */
            ip_answer_word(a, has && n->in);
            for (unsigned k = 0; k < IpViewTold; ++k) ip_answer_word(a, has ? ((const uint64_t *)&n->seen)[k] : 0);
        }
        break;
    case IpSerialTrack:
    case IpSerialUntrack:
        /* 0 is no value of an order here, but the end in ip_track_order(). */
        why = o->kind == IpSerialTrack && !first ? "TRACK KEEP" : ip_track_order(c, o->kind == IpSerialTrack ? first : 0);
        ip_answer_word(a, t->number);
        break;
    case IpSerialTracking:
        /* With the lock of the map held here and below: with it a record changes, and is overwritten. */
        if (!ip_map_take(c, 1)) return;
        ip_answer_word(a, t->number);
        ip_answer_word(a, t->on);
        ip_answer_word(a, t->over);
        ip_answer_word(a, t->keep);
        ip_answer_word(a, t->pages);
        ip_answer_word(a, (uint64_t)t->opens);
        for (unsigned i = 0; i < IpTrackCounts; ++i) ip_answer_word(a, ((const uint64_t *)&t->seen)[i]);
        ip_map_done(0);
        break;
    case IpSerialCaught:
        if (!ip_map_take(c, 1)) return;
        ip_answer_word(a, t->number);
        for (const IpTrackRecord *r = ip_track_next(t, first); r; r = ip_track_next(t, r->number + 1)) {
            uint8_t *to = ip_answer_room(a, sizeof *r);
            if (!to) break;
            __movsb(to, (const unsigned char *)r, sizeof *r);
        }
        ip_map_done(0);
        break;
    case IpSerialCopy: {
        if (!ip_map_take(c, 1)) return;
        const uint8_t *page = ip_track_copy(t, first);
        if (!page) why = "TRACK NO COPY";
        else __movsb(ip_answer_room(a, IpSerialPage), page, IpSerialPage);
        ip_map_done(0);
        break;
    }
    case IpSerialOpened: {
        if (!ip_map_take(c, 1)) return;
        uint8_t *next = ip_answer_room(a, 8), *to;
        uint64_t at = first;
        const IpTrackFrame *p;
        while ((p = ip_track_missed(t, &at)) != 0 && (to = ip_answer_room(a, sizeof *p)) != 0) {
            __movsb(to, (const unsigned char *)p, sizeof *p);
            ++at;
        }
        ip_serial_put(next, p ? at : 0, 8);
        ip_map_done(0);
        break;
    }
    case IpSerialTrap:
    case IpSerialUntrap:
    case IpSerialTrapAgain: {
        uint64_t site[2] = {0, 0};
        why = ip_trap_order(c, o->kind == IpSerialTrap ? IpTrapArm : o->kind == IpSerialUntrap ? IpTrapDisarm : IpTrapAgain,
                            first, (unsigned)(o->word[1] > 3 ? 4 : o->word[1]), o->word[2], site);
        ip_answer_word(a, site[0]);
        ip_answer_word(a, site[1]);
        break;
    }
    case IpSerialTraps: {
        if (!ip_map_take(c, 1)) return;
        uint8_t *next = ip_answer_room(a, 8), *to;
        uint64_t which = first;
        IpTrapTold told;
        int more;
        ip_answer_word(a, t->traps.over);
        ip_answer_word(a, t->traps.gone);
        while ((more = ip_trap_tell(&which, &told)) != 0 && (to = ip_answer_room(a, sizeof told)) != 0) {
            __movsb(to, (const unsigned char *)&told, sizeof told);
            ++which;
        }
        ip_serial_put(next, more ? which : 0, 8);
        ip_map_done(0);
        HV_LOG_PARTS( if (!first) ip_parts_tell(); ); /* once for an answer in several pieces */
        break;
    }
    case IpSerialCalls:
    case IpSerialUncalls:
    case IpSerialCallsAgain:
        why = ip_calls_order(c, o->kind == IpSerialCalls ? IpCallsName : o->kind == IpSerialUncalls ? IpCallsEnd : IpCallsAgain,
                             first, o->word[1]);
        ip_answer_word(a, calls->seen.number);
        ip_answer_word(a, calls->seen.ranges);
        break;
    case IpSerialCalled: {
        if (!ip_map_take(c, 1)) return;
        uint8_t *next = ip_answer_room(a, 8), *to;
        uint64_t which = first;
        const IpCallPlace *p;
        for (unsigned i = 0; i < sizeof calls->seen / 8; ++i) ip_answer_word(a, ((const uint64_t *)&calls->seen)[i]);
        ip_answer_word(a, t->traps.share);
        ip_answer_word(a, t->traps.least[0]);
        while ((p = ip_calls_next(calls, &which)) != 0 && (to = ip_answer_room(a, sizeof *p + 8)) != 0) {
            ip_serial_put(to + sizeof *p, (uint64_t)ip_calls_named(calls, p->back), 8);
            __movsb(to, (const unsigned char *)p, sizeof *p);
            ++which;
        }
        ip_serial_put(next, p ? which : 0, 8);
        ip_map_done(0);
        break;
    }
    case IpSerialPart:
    case IpSerialFrames:
        why = o->kind == IpSerialPart ? ip_copy_process(c, first, o->word[1], o->word[2]) : ip_copy_frames(c, first, o->word[1]);
        if (c->sx) return;
        if (why) break;
        /* fall through */
    case IpSerialPartNow:
        for (unsigned i = 0; i < IpCopyWords; ++i) ip_answer_word(a, ((const uint64_t *)&copy->told)[i]);
        break;
    case IpSerialPartList: {
        const IpCopyRecord *r;
        uint8_t *to;
        if (first != copy->told.number) { why = "COPY ANOTHER"; break; }
        for (uint64_t n = o->word[1]; (r = ip_copy_record(copy, n)) != 0 && (to = ip_answer_room(a, sizeof *r)) != 0; ++n)
            __movsb(to, (const unsigned char *)r, sizeof *r);
        break;
    }
    case IpSerialPartPage: {
        const uint8_t *page = ip_copy_page(copy, o->word[1]);
        if (first != copy->told.number) why = "COPY ANOTHER";
        else if (!page) why = "COPY NO PAGE";
        else __movsb(ip_answer_room(a, IpSerialPage), page, IpSerialPage);
        break;
    }
    }
    if (why) ip_answer_refuse(a, o, why);
    else ip_answer_close(a);
}

/** The session ends, or the wait for Hello, and with it every site and the watch, unless they are kept.
 * Tried again at the next look if an INIT comes first. */
static void ip_serial_end(IpCpu *c, const char *why)
{
    IpHv *hv = ip_hv;
    const IpSerialSession *s = &hv->line.session;
    if (!s->keeps && !ip_serial_clear(c)) return;
    if (ip_gets_line(hv->knocks)) {
        ip_out("HV:IP:SESSION:OFF="); ip_out(why); ip_field(":N=", hv->knocks);
        ip_field(":ORDERS=", s->on ? s->orders : 0); ip_field(":DAMAGED=", s->damaged);
        ip_field(":LISTENED=", hv->heard.listened); ip_field(":EXITS=", c->exits);
        ip_field(":SILENT=", s->silent); ip_out("\r\n");
    }
    ip_serial_close(&hv->line.session);
}

#if HV_IP_PACKETS
enum {
    IpPacketsLook = 4, /**< packets of one kind that go out for each look: the guest waits for them */
    /** Frames that one look takes. Only the last one can be an order: what is dropped, and a repeat, must not use
     * the look up. With one frame for each look 128 frames a second that somebody else sent kept every order out
     * while processor 0 made 64 exits a second: they filled the port, and behind 20 s without an order the session
     * ended. 16 are what the port of ip_net_82574.h can hold, so one look empties it. The guest pays with at most
     * 16 HMACs of IpLinkOrderMost bytes, and with a copy and the checksums of 16 frames; one that is longer than an
     * order has no HMAC. More frames than that for each look still keep orders out. */
    IpPacketsIn = 16
};

/** Take the network port for processor 0. Only a stop on another processor can have it, and that one keeps
 * it: ip_packets_last(). @return 1: ip_packets_give() has to follow. */
static int ip_packets_take(void) { return !_InterlockedCompareExchange(&ip_hv->packets_lock, 1, 0); }
static void ip_packets_give(void) { _InterlockedExchange(&ip_hv->packets_lock, 0); }

/** The last text for the PC, behind ip_others_stop(): nobody looks any more. The port stays with this
 * processor.
 *
 * Processor 0 may be in the middle of a look. The INIT of the stop is held pending there until GIF is 1
 * (p. 1015), so it comes to the end of its packets and gives the port back; behind that it finds the port
 * taken. If this processor has it itself, a fault has ended its look: it goes on, and IpFault() counts. */
static void ip_packets_last(const IpCpu *c)
{
    IpHv *hv = ip_hv;
    const long me = (long)c->index + 1;
    const uint64_t end = ip_clock_deadline(&hv->clock, IP_CLOCK_UNITS_PER_SECOND);
    for (long owner; (owner = _InterlockedCompareExchange(&hv->packets_lock, me, 0)) != 0 && owner != me;) {
        if (ip_clock_due(end)) return;
        _mm_pause();
    }
    const int taken = ip_log_take_lock();
    ip_link_port_drain(&hv->packets, ip_log.ring, IpLogRing, ip_log.written, &hv->clock, IP_CLOCK_UNITS_PER_SECOND);
    ip_log_give(taken);
}

/** Frames of the PC, up to the first order. One that is refused has its answer behind this.
 * @param came 1: a frame came, 0: none. It also counts if the link has dropped it: somebody who sends many would else
 *             fill the places of the port between two looks. One that the port itself has dropped (ip_net_take())
 *             does not count: its place is free again. Not written without the port.
 * @return 1: `order` has to be carried out. */
static int ip_packets_in(IpSerialOrder *order, uint64_t now, uint64_t quiet, int *came)
{
    IpHv *hv = ip_hv;
    IpSerialAnswer *a = &hv->line.answer;
    IpSerialSession *s = &hv->line.session;
    const char *why = 0;
    if (!ip_packets_take()) return 0;
    IpLinkTook took;
    uint32_t left = IpPacketsIn;
    do took = ip_link_port_take(&hv->packets, order, &why);
    while ((took == IpLinkDrop || took == IpLinkAgain) && --left);
    *came = took != IpLinkNone || left != IpPacketsIn;
    if (took == IpLinkRefuse) ++s->damaged;
    if (took == IpLinkDo && ip_link_turn(s, order, now, quiet) == IpSerialAlone) why = "ORDER ALONE";
    if (why) {
        ip_answer_refuse(a, order, why);
        ip_link_answer(&hv->packets.link, a->bytes - 4); /* without the CRC, which is the serial line's */
    }
    ip_packets_give();
    return took == IpLinkDo && !why;
}
/** Does anything have to go out, pieces of the answer or text of the log? */
static int ip_packets_wait(void)
{
    const IpLink *k = &ip_hv->packets.link;
    return ip_link_waits(k) || ip_log.written != (uint32_t)k->log;
}
/** What has to go out: pieces of the answer, and text of the log when none of them waits.
 * @param made an order was carried out just now.
 * @param went receives the packets that went out.
 * @return pieces are left. */
static int ip_packets_out(int made, uint64_t now, uint64_t quiet, uint32_t *went)
{
    IpHv *hv = ip_hv;
    IpLinkPort *p = &hv->packets;
    const IpSerialAnswer *a = &hv->line.answer;
    if (!ip_packets_take()) return 1; /* the machine stops, and nothing goes out from here any more */
    /* No line: ip_serial_order() has given up for an INIT, and nobody gets an answer. */
    if (made && a->line) ip_link_answer(&p->link, a->bytes - 4);
    *went = ip_link_port_answer(p, a->byte, IpPacketsLook);
    if (*went && !p->repeats) ip_serial_sent(&hv->line.session, now, quiet);
    const int waits = ip_link_waits(&p->link);
    if (!waits && ip_log.written != (uint32_t)p->link.log) {
        if (!_InterlockedCompareExchange(&hv->log_lock, 1, 0)) {
            *went += ip_link_port_log(p, ip_log.ring, IpLogRing, ip_log.written, IpPacketsLook);
            ip_log_give(1);
        } else ++hv->heard.busy;
    }
    ip_packets_give();
    return waits;
}
#else
/** Take the log for bytes, if nobody has it. @return 1: ip_log_give() has to follow. */
static int ip_serial_port(void)
{
    if (_InterlockedCompareExchange(&ip_hv->log_lock, 1, 0)) return 0;
    ip_pci_log_way(&ip_hv->way, &ip_log);
    return 1;
}
#if HV_IP_ORDERS >= 2 /* the guest is the PC: IpCallPort */
static unsigned ip_serial_in(uint8_t *to, unsigned most)
{
    unsigned n = 0;
    for (volatile uint8_t *at = to; n < ip_hv->port.in_count && n < most; ++n) at[n] = ip_hv->port.in[n];
    ip_hv->port.in_count = 0; /* `most` is all that it can have */
    return n;
}
static unsigned ip_serial_places(void) { return sizeof ip_hv->port.out; }
static unsigned ip_serial_room(void) { return ip_hv->port.out_count ? 0 : ip_serial_places(); }
static void ip_serial_out(uint8_t byte) { ip_hv->port.out[ip_hv->port.out_count++] = byte; }
#else
static unsigned ip_serial_in(uint8_t *to, unsigned most) { return ip_log_in(&ip_log, to, most); }
static unsigned ip_serial_places(void) { return ip_log_places(&ip_log); }
static unsigned ip_serial_room(void) { return ip_log_room(&ip_log); }
static void ip_serial_out(uint8_t byte) { ip_log_put(&ip_log, byte); }
#endif
#endif
/** Processor 0, behind the work of each exit. */
static void ip_serial_look(IpCpu *c)
{
    IpHv *hv = ip_hv;
    IpSerialLine *l = &hv->line;
    IpSerialSession *s = &l->session;
    const uint64_t now = __rdtsc(), code = ip_vmcb64(c->vmcb, 0x070);
    /* Not at a hit, which never touches the port. Not in the middle of a line that the loader or the
     * fixture sends in pieces: an order can have a line of its own. */
    if (c->sx || c->used || code == 0x41) return;
#if HV_IP_ORDERS >= 2 || HV_IP_PACKETS >= 2 /* the calls of the fixture must not do the work of the listening */
    if (hv->hears && code == 0x81) return;
#endif
    const int open = s->open, on = s->on;
    if (on) ip_serial_met(c); /* also at an exit that does not look: more of them, more processes */
#if HV_IP_PACKETS
    const int holds = ip_packets_wait();
#elif HV_IP_ORDERS == 7 /* order-often: every exit of a session looks */
    const int holds = 1;
#else
    const int holds = ip_serial_waits(l);
#endif
    if (!ip_serial_due(l, now, hv->look, holds)) return;
    const uint64_t quiet = ip_clock_ticks(&hv->clock, IP_SERIAL_QUIET);
    const int rests = ip_serial_rests(l, now);
    IpSerialOrder order;
    int carry = 0, came = -1; /* -1: the port was not read */
    uint32_t went = 0;
    hv->heard.looks += !rests;
#if HV_IP_PACKETS
    if (!rests) carry = ip_packets_in(&order, now, quiet, &came);
#else
    if (!rests && ip_serial_port()) {
        const uint64_t knock = ip_clock_ticks(&hv->clock, IP_SERIAL_KNOCK);
        uint8_t in[16];
        const unsigned n = ip_serial_in(in, sizeof in);
        came = n != 0;
        hv->heard.gone += ip_log.gone;
        hv->heard.bytes += n;
        for (unsigned i = 0; i < n; ++i) hv->heard.begun += in[i] == IpSerialBegin;
        /* What comes behind an order in the same look is lost: the PC waits for the answer. */
        for (unsigned i = 0; i < n && !carry; ++i)
            carry = ip_serial_byte(l, in[i], now, knock) && ip_serial_frame(l, &order, now, quiet);
        if (carry && ip_serial_begins(order.kind)) hv->window = ip_serial_places() > 1 ? IpSerialWindow : 1;
        ip_log_give(1);
    } else hv->heard.busy += !rests;
#endif
    hv->knocks += s->open && !open;
    if (s->on && !on && ip_gets_line(hv->knocks)) {
        ip_field("HV:IP:SESSION:ON=", hv->knocks); ip_field(":WINDOW=", hv->window); ip_field(":EXITS=", c->exits); ip_out("\r\n");
    }
    const uint64_t began = __rdtsc();
    if (carry) ip_serial_order(c, &order);
#if HV_IP_PACKETS
    const int waits = ip_packets_out(carry, now, quiet, &went);
#else
    if (ip_serial_waits(l) && ip_serial_port()) {
        int answers = 0;
        for (unsigned room = ip_serial_room(); room && ip_serial_waits(l); --room, ++went) {
            answers |= !l->owes;
            ip_serial_out(ip_serial_next(l));
        }
        if (answers) ip_serial_sent(s, now, quiet);
        ip_log_give(1);
    }
    const int waits = ip_serial_waits(l);
#endif
    const char *why = ip_serial_over(s, __rdtsc(), waits);
    if (why) ip_serial_end(c, why);
    if (carry || why) ip_serial_rest(l, began, __rdtsc());
    if (came > 0 || went) ip_serial_moved(l, __rdtsc(), ip_clock_ticks(&hv->clock, IP_SERIAL_MOVES));
    /* In a session a look that could not read the port was none, and the next exit tries again. */
    if (!open || came >= 0) hv->look = now + ip_clock_ticks(&hv->clock, IP_SERIAL_LOOK);
    hv->hears = (uint8_t)ip_serial_listens(s); /* ip_enter() is next, and sets the VMCB */
}
#endif
