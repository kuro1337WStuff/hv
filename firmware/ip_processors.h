/** @file Several processors under the in-place hypervisor: what ip_smp.h decides is carried
 * out here. The messages of the guest, the kick, the waits, the change of the nested map,
 * and the way in and out of a processor. Included by ip_host.h only, behind its records,
 * its log and ip_stop().
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. "Trial" is a
 * measurement on VMware's nested SVM and says nothing about a physical processor.
 *
 * Every wait is in the host, with GIF = 0 but for ip_window() in each round, so that an SMI,
 * an NMI and an INIT get through. Each has a bound, and at its end a stop with a name and
 * the line HV:IP:NOANSWER about the processor that did not answer:
 *   ICR BUSY            the own APIC does not get a message out
 *   KICK LOST           a processor does not leave the guest, or a kick never arrives
 *   INIT LOST           a processor does not take the real INIT
 *   PROCESSOR NOT OURS  a STARTUP is out, and the processor does not arrive
 *   HOLD TOO LONG       the gate stays closed
 *   MAP LOCK            the map lock stays taken
 *   WINDOW LOST         a processor outside the guest does not get to its GIF = 1
 * A processor that takes a #SX in a wait gives the wait up and leaves, as the INIT would
 * have ended it on the machine. The one that changes the map finishes first, and the one that
 * starts a processor stays until that has arrived or the second STARTUP is out. */
#ifndef HV_IP_PROCESSORS_H
#define HV_IP_PROCESSORS_H

/** Bounds, in units of the clock. Starting values, not measured: a second is meant to be
 * longer than any stay in SMM. A wait that contains others is longer than they are.
 *
 * What grows with the number of processors is a queue for the log or for processor 0. Calculated
 * for an INIT to 31 others: their HV:IP:LEAVE lines take 31 * 13 ms, and processor 0 needs
 * IpBeatPolls, 1 ms or a little more, for each real INIT. The last one is ready for its STARTUP
 * within a second. IP_WAIT_STATE does not cover 31 real INITs that are all lost once and sent
 * again after IP_WAIT_AGAIN: that ends in INIT LOST. */
#define IP_WAIT_ICR   IP_CLOCK_UNITS_PER_SECOND
#define IP_WAIT_AGAIN IP_CLOCK_UNITS_PER_SECOND        /**< then an INIT or a STARTUP is sent once more */
#define IP_WAIT_KICK  (2 * IP_CLOCK_UNITS_PER_SECOND)
#define IP_WAIT_GATE  (8 * IP_CLOCK_UNITS_PER_SECOND)  /**< a kick, a window, and a real INIT that processor 0 sends meanwhile */
#define IP_WAIT_LOCK  (12 * IP_CLOCK_UNITS_PER_SECOND)
#define IP_WAIT_STATE (24 * IP_CLOCK_UNITS_PER_SECOND) /**< a leave: the map lock, two kicks, a window, `pending`, the real INIT */

enum {
    IpApicSpurious = 0xf0, IpApicEnable = 0x100, /**< APIC_SW_EN */
    IpApicIcrLow = 0x300, IpApicIcrHigh = 0x310, IpApicTimer = 0x320, IpApicTpr = 0x80,
    IpApicBusy = 1u << 12, /**< delivery status (p. 1137) */
    /* ICR low, asserted (p. 1136) */
    IpIcrNmi = 0x4400, IpIcrInit = 0x4500, IpIcrStartup = 0x4600, IpIcrOthers = 0xc0000,
    IpIcrForm = 0xc7ff,    /**< trigger, level, type and vector: all but the destination */
    /** Equal readings of `beat`, IP_CLOCK_POLL_UNITS apart: 1 ms. One that only stood still
     * for so long gets its STARTUP too early, loses it (trial 396), and gets it again. */
    IpBeatPolls = 10000,
    IpNmiWindows = 64      /**< windows in which a pending NMI has to be taken */
};

/* ---- the own APIC ---- */
static uint32_t ip_apic_read(const IpCpu *c, unsigned offset)
{
    return c->x2 ? (uint32_t)__readmsr(0x800 + (offset >> 4)) : *(volatile uint32_t *)(ip_hv->apic + offset);
}
static void ip_apic_write(const IpCpu *c, unsigned offset, uint32_t value)
{
    if (c->x2) __writemsr(0x800 + (offset >> 4), value);
    else *(volatile uint32_t *)(ip_hv->apic + offset) = value;
}
/** Has the last message left? x2APIC mode has no such bit (p. 1155). */
static int ip_apic_idle(const IpCpu *c)
{
    if (c->x2 || !(ip_apic_read(c, IpApicIcrLow) & IpApicBusy)) return 1;
    const uint64_t end = ip_clock_deadline(&ip_hv->clock, IP_WAIT_ICR);
    while (ip_apic_read(c, IpApicIcrLow) & IpApicBusy) {
        if (ip_clock_due(end)) return 0;
        _mm_pause();
    }
    return 1;
}
/** Send a message of the hypervisor. The guest may be between its writes of ICR high and
 * low, so high is put back; low cannot be, for a write of it sends. A processor that has just
 * started has APIC_SW_EN = 0 (p. 1125). The manual says what such an APIC accepts, not that
 * it sends, so the bit is set around the message; its LVT entries stay masked.
 *
 * An ICR that stays busy is written all the same: "all requested IPIs will be delivered"
 * without a look at the bit (p. 1137). The caller stops the machine then, and the INIT of a
 * stop must not be the message that is left out: the others would run on.
 * @param low the message, without a destination or with a shorthand.
 * @return 0 if the ICR was busy for IP_WAIT_ICR, before the message or behind it. */
static int ip_apic_try(const IpCpu *c, uint32_t low, uint32_t id)
{
    const uint32_t spurious = ip_apic_read(c, IpApicSpurious);
    int sent = 1;
    if (!(spurious & IpApicEnable)) ip_apic_write(c, IpApicSpurious, spurious | IpApicEnable);
    if (c->x2) {
        _mm_mfence(); /* the WRMSR may pass older stores (p. 1153) */
        __writemsr(0x830, (uint64_t)id << 32 | low);
    } else {
        sent = ip_apic_idle(c);
        const uint32_t high = ip_apic_read(c, IpApicIcrHigh);
        ip_apic_write(c, IpApicIcrHigh, id << 24);
        ip_apic_write(c, IpApicIcrLow, low);
        if (!ip_apic_idle(c)) sent = 0;
        ip_apic_write(c, IpApicIcrHigh, high);
    }
    if (!(spurious & IpApicEnable)) ip_apic_write(c, IpApicSpurious, spurious);
    return sent;
}
static void ip_apic_send(const IpCpu *c, uint32_t low, uint32_t id)
{
    if (!ip_apic_try(c, low, id)) ip_stop("ICR BUSY");
}

/* ---- stops ---- */
/** The first processor that stops the machine goes on and prints, also when it comes here
 * again; every other one ends here. INIT and not NMI: it also takes a processor that runs
 * outside, into the INIT state. One in the guest exits with 5Eh and finds `stop` set. */
static void ip_others_stop(IpCpu *c)
{
    c->ends = 1;
    if (ip_hv->cpus == 1) return;
    const IpSmpStop claim = ip_smp_stop(&ip_hv->board, c->index);
    if (claim == IpSmpStopOther) ip_halt(c);
    if (claim == IpSmpStopFirst) (void)ip_apic_try(c, IpIcrOthers | IpIcrInit, 0);
}
/** A stop with a line about the processor that did not answer. Its record is read before the
 * others are stopped, which changes it, and printed by the one processor that owns the stop. */
__declspec(noreturn) static void ip_stop_for(const char *name, uint32_t which)
{
    const IpSmpCpu *s = &ip_hv->smp[which];
    const long state = s->state, inside = s->inside, pending = s->pending, seen = s->seen, epoch = ip_hv->board.epoch;
    ip_others_stop(ip_cpu());
    ip_field("HV:IP:NOANSWER:CPU=", which); ip_field(":ID=", s->id); ip_field(":STATE=", (uint64_t)state);
    ip_field(":INSIDE=", (uint64_t)inside); ip_field(":PENDING=", (uint64_t)pending);
    ip_field(":SEEN=", (uint64_t)seen); ip_field(":EPOCH=", (uint64_t)epoch); ip_out("\r\n");
    ip_stop(name);
}
/** Whoever holds the map lock now; the caller itself if it was given back just now. */
static uint32_t ip_map_owner(const IpCpu *c)
{
    const long owner = ip_hv->board.lock;
    return owner ? (uint32_t)owner - 1 : c->index;
}
/** An INIT for processor 0 is a restart of the machine: it "transfers control to the same
 * instruction address as RESET" (p. 1020). A stop if the machine is still there behind both
 * ports of ip_reset().
 *
 * The INIT can be that of a stop: processor 0 takes it in a window, behind the look at `stop` in
 * IpExit(). Then the machine belongs to the processor that stops it, with its lines and its
 * minute, and this one halts. So the claim comes first. */
__declspec(noreturn) static void ip_restart(void)
{
    ip_others_stop(ip_cpu());
    ip_out("HV:IP:INIT:FIRST\r\n");
    ip_reset();
    ip_stop("INIT OF PROCESSOR 0");
}

/* ---- what the gates of vector 2 and 30 call ---- */
void IpHostNmi(void)
{
    IpCpu *c = ip_cpu();
    IpSmpCpu *s = &ip_hv->smp[c->index];
    ++c->nmis;
    if (!ip_smp_nmi_ours(s) && HV_FAULT_IP != 15) s->waiting = 1;
}
void IpHostInit(void)
{
    IpCpu *c = ip_cpu();
    if (!c->sx) c->init = __rdtsc(); /* a second INIT belongs to the same leave */
    c->sx = 1;
    (void)ip_smp_init_step(&ip_hv->smp[c->index], IpSmpGuest); /* no sender did: a device or SMM */
}

/* ---- waits ---- */
/** GIF = 1 for a moment, and the end if the machine has stopped. */
static void ip_breath(IpCpu *c)
{
    ip_let_in(c);
    if (ip_hv->board.stop) ip_halt(c);
    _mm_pause();
}
/** After a step of the state: wait until nobody is still sending by the old one. A sender
 * has GIF = 0 and waits for its ICR only. */
static void ip_senders_done(uint32_t which)
{
    const uint64_t end = ip_clock_deadline(&ip_hv->clock, 2 * IP_WAIT_ICR);
    while (ip_hv->smp[which].sending) {
        if (ip_clock_due(end)) ip_stop_for("ICR BUSY", which);
        _mm_pause();
    }
}
/** Processor 0 sends the real INIT to every processor that is ready for it. It is the one
 * to do so because it never leaves: two that send each other an INIT both leave. */
static void ip_serve(IpCpu *c)
{
    IpHv *hv = ip_hv;
    for (uint32_t t; (t = ip_smp_find(hv->smp, hv->cpus, IpSmpReady)) != hv->cpus;) {
        IpSmpCpu *s = &hv->smp[t];
        if (!ip_smp_begin_reset(&hv->board, s)) continue;
        const uint64_t again = ip_clock_deadline(&hv->clock, IP_WAIT_AGAIN);
        const uint64_t end = ip_clock_deadline(&hv->clock, IP_WAIT_KICK);
        int sent = 1;
        long last = s->beat;
        uint32_t still = 0;
        if (HV_FAULT_IP != 14) ip_apic_send(c, IpIcrInit, s->id);
        while (!ip_smp_taken(s, &last, &still, IpBeatPolls)) {
            if (ip_clock_due(end)) ip_stop_for("INIT LOST", t);
            if (sent == 1 && ip_clock_due(again)) {
                ++sent;
                if (HV_FAULT_IP != 14) ip_apic_send(c, IpIcrInit, s->id);
            }
            ip_breath(c);
            (void)ip_clock_poll(&hv->clock);
        }
        (void)ip_smp_move(s, IpSmpReset, IpSmpInited);
    }
}
/** One round of a wait. The caller looks at c->sx behind it. */
static void ip_round(IpCpu *c)
{
    ip_breath(c);
    if (!c->index) ip_serve(c);
}
/** @return 1: a kick is out. 0: ip_smp_kick() says that none is due. */
static int ip_kick(const IpCpu *c, uint32_t which)
{
    IpSmpCpu *s = &ip_hv->smp[which];
    if (!ip_smp_kick(s)) return 0;
    if (HV_FAULT_IP != 12) ip_apic_send(c, IpIcrNmi, s->id);
    ip_smp_send_end(s);
    return 1;
}

/* ---- the nested map ---- */
/** Take the map lock.
 * @param quit give up when an INIT is taken.
 * @return 0: given up. */
static int ip_map_take(IpCpu *c, int quit)
{
    const uint64_t end = ip_clock_deadline(&ip_hv->clock, IP_WAIT_LOCK);
    while (!ip_smp_lock(&ip_hv->board, c->index)) {
        if (ip_clock_due(end)) ip_stop_for("MAP LOCK", ip_map_owner(c));
        ip_round(c);
        if (quit && c->sx) return 0;
    }
    return 1;
}
/** Close the gate and get every processor out of the guest. With the lock held. */
static void ip_map_close(IpCpu *c)
{
    IpHv *hv = ip_hv;
    const uint64_t end = ip_clock_deadline(&hv->clock, IP_WAIT_KICK);
    ip_smp_close(&hv->board);
    for (uint32_t t; (t = ip_smp_inside(hv->smp, hv->cpus)) != hv->cpus;) {
        if (ip_clock_due(end)) ip_stop_for("KICK LOST", t);
        for (uint32_t i = t; i < hv->cpus; ++i) (void)ip_kick(c, i);
        ip_round(c);
    }
}
/** Open the gate if it is closed, and give the lock back. The second root is as it has to be.
 * @param changed every processor has to flush before its next VMRUN (p. 1014). */
static void ip_map_done(int changed)
{
    IpSmpBoard *b = &ip_hv->board;
    if (b->closed || changed) ip_smp_open(b, changed);
    ip_smp_unlock(b);
}
/** The same behind any work on the map: the second root follows the first one. */
static void ip_map_give(int changed)
{
#if HV_TRACKS
    ip_track_roots(&ip_hv->map, &ip_hv->view, ip_hv->track);
#if HV_TRAPS
    ++ip_hv->track->traps.epoch;
#endif
#elif HV_VIEWS && HV_IP_VIEW != 5 /* view-old: ip_watch() does it, and nobody else */
    ip_view_sync(&ip_hv->map, &ip_hv->view);
#endif
    ip_map_done(changed);
}

/** Before the map is made to suit *m with `value` in `msr` (0: as it is): close the gate if a
 * leaf has to be split, for a table in use must not change (p. 624). With the lock held. A
 * single processor is outside the guest already. */
static void ip_map_hold(IpCpu *c, IpMapCpu *m, uint32_t msr, uint64_t value)
{
    if (ip_hv->cpus == 1 || ip_hv->board.closed) return;
    if (!ip_map_suits(&ip_hv->map, m, msr, value)) ip_map_close(c);
}

/* ---- the xAPIC page ---- */
/** A processor has just come into the guest: if all are there now, the guest may write the page
 * itself (ip_smp_page()). An INIT that is taken in the wait ends the try.
 * @return 1: this call has opened it. */
static int ip_page_open(IpCpu *c)
{
    IpHv *hv = ip_hv;
    const char *why = 0;
    int opened = 0;
    if (hv->page_shut || c->x2 || !ip_map_take(c, 1)) return 0;
    if (!ip_smp_page_open(&hv->board) && (HV_IP_PAGE_FAULT == 2 || ip_smp_all_guest(hv->smp, hv->cpus))) {
        ip_smp_page(&hv->board, 1);
        why = ip_map_open_write(&hv->map, hv->apic);
        opened = 1;
    }
    if (!why) why = ip_smp_page_gate(&hv->board, hv->smp, hv->cpus);
    if (why) ip_stop(why);
    ip_map_give(0);
    return opened;
}
/** A processor leaves the guest for an INIT: nobody may write the page from here on. */
static void ip_page_close(IpCpu *c)
{
    IpHv *hv = ip_hv;
    BOOLEAN flush = FALSE;
    (void)ip_map_take(c, 0);
    if (ip_smp_page_open(&hv->board)) {
        ip_map_close(c);
        for (uint32_t t = 0; t < hv->cpus; ++t) if (t != c->index) ip_smp_ask(&hv->smp[t]);
        const uint64_t end = ip_clock_deadline(&hv->clock, IP_WAIT_KICK);
        for (uint32_t t = 0; t < hv->cpus; ++t) while (t != c->index && !ip_smp_answered(&hv->smp[t])) {
            if (ip_clock_due(end)) ip_stop_for("WINDOW LOST", t);
            ip_round(c);
        }
        const char *why = ip_map_rights(&hv->map, hv->apic, IpMapR, &flush);
        if (why) ip_stop(why);
        ip_smp_page(&hv->board, 0);
    }
    ip_map_give(flush);
}

/* ---- messages of the guest ---- */
/** An NMI for a processor in the guest. No window and no way out in between: on the machine the
 * message has left when the sender goes on, and the target needs nothing of the sender. */
static void ip_give(const IpCpu *c, uint32_t which)
{
    IpSmpCpu *s = &ip_hv->smp[which];
    const uint64_t end = ip_clock_deadline(&ip_hv->clock, IP_WAIT_KICK);
    if (HV_FAULT_IP != 15) ip_smp_give(s);
    while (!ip_smp_given(s) && !ip_kick(c, which)) {
        if (ip_clock_due(end)) ip_stop_for("KICK LOST", which);
        _mm_pause();
    }
}
/** A STARTUP with the hypervisor's page, after the step to IpSmpStarting. Only this sender
 * repeats a lost one, so it does so even if it has to leave itself: the target would stay in
 * IpSmpStarting, and the next sender would end in PROCESSOR NOT OURS. */
static void ip_start(IpCpu *c, uint32_t which, uint32_t vector)
{
    IpHv *hv = ip_hv;
    IpSmpCpu *s = &hv->smp[which];
    const uint32_t message = IpIcrStartup | (uint32_t)(hv->low >> 12);
    const uint64_t end = ip_clock_deadline(&hv->clock, IP_WAIT_STATE);
    int sent = 1;
    ip_senders_done(which);
    ip_smp_fresh(s);
    ip_cpu_at(hv, which)->vector = vector;
    const char *why = ip_smp_page_gate(&hv->board, hv->smp, hv->cpus);
    if (why) ip_stop(why);
    const uint64_t again = ip_clock_deadline(&hv->clock, IP_WAIT_AGAIN);
    if (HV_FAULT_IP != 11) ip_apic_send(c, message, s->id);
    while (s->state == IpSmpStarting) {
        if (ip_clock_due(end)) ip_stop_for("PROCESSOR NOT OURS", which);
        if (sent == 1 && ip_clock_due(again)) {
            ++sent;
            ip_tell(c, "HV:IP:STARTUP:AGAIN:CPU=", which);
            if (HV_FAULT_IP != 11) ip_apic_send(c, message, s->id);
        }
        ip_round(c);
        if (c->sx && sent == 2) return;
    }
}
/** One message for one processor, by the table of ip_smp.h. Returns early when an INIT was
 * taken in a wait: c->sx.
 *
 * An INIT for a processor in the guest goes out once. A second one could arrive after the
 * target has cleared R_INIT, as a real INIT that processor 0 has not sent, and x2APIC mode has
 * no delivery status to rule that out (p. 1155). If the one is lost, the next STARTUP for the
 * processor ends in INIT LOST. */
static void ip_message_to(IpCpu *c, const IpSmpMessage *m, uint32_t which)
{
    IpSmpCpu *s = &ip_hv->smp[which];
    const uint64_t end = ip_clock_deadline(&ip_hv->clock, IP_WAIT_STATE);
    for (;;) {
        ip_smp_send_begin(s);
        const IpSmpState state = (IpSmpState)s->state;
        const IpSmpAct act = ip_smp_judge((IpSmpKind)m->kind, state, !which, m->x2);
        const int inside = act == IpSmpSend && ip_smp_send_inside((IpSmpKind)m->kind, state);
        const int goes = inside && (m->kind == IpSmpNmi || ip_smp_init_step(s, state));
        if (goes) ip_apic_send(c, m->low & IpIcrForm, s->id);
        ip_smp_send_end(s);
        if (goes) return;
        switch (act) {
        case IpSmpSend:
            if (inside || !ip_smp_init_step(s, state)) break;
            ip_senders_done(which);
            ip_apic_send(c, m->low & IpIcrForm, s->id);
            return;
        case IpSmpDrop:
            if (m->kind == IpSmpStartup && state == IpSmpGuest && ip_smp_extra(s))
                ip_tell(c, "HV:IP:STARTUP:TO:RUNNING:CPU=", which);
            return;
        case IpSmpTell:
            ip_tell(c, m->kind == IpSmpNmi ? "HV:IP:NMI:NOT:SENT:CPU=" : "HV:IP:STARTUP:WITHOUT:INIT:CPU=", which);
            return;
        case IpSmpStart:
            if (!ip_smp_move(s, IpSmpInited, IpSmpStarting)) break;
            ip_start(c, which, m->low & 0xff);
            return;
        case IpSmpNote:
            if (ip_smp_note(s)) return;
            break;
        case IpSmpGive:
            ip_give(c, which);
            return;
        case IpSmpWait:
            if (ip_clock_due(end)) ip_stop_for(state == IpSmpStarting ? "PROCESSOR NOT OURS" : "INIT LOST", which);
            ip_round(c);
            if (c->sx) return;
            break;
        case IpSmpRestart:
            ip_restart();
        }
    }
}
/** An NMI with a logical destination in xAPIC mode, which only the LDR of each processor
 * decides: any of them can be a target. It goes out as the guest wrote it, ICR high is in the
 * register already. Every processor is counted in `sending` from before the look at its state
 * until the ICR is idle, so that none gets it in the INIT state (p. 1137).
 * @return NULL; "LOGICAL NMI": a processor is in a state in which it must not get one. */
static const char *ip_logical_nmi(const IpCpu *c, uint32_t low)
{
    IpHv *hv = ip_hv;
    const char *why = 0;
    for (uint32_t t = 0; t < hv->cpus; ++t) {
        ip_smp_send_begin(&hv->smp[t]);
        if (!ip_smp_raw_nmi(&hv->smp[t])) why = "LOGICAL NMI";
    }
    if (!why) {
        ip_apic_write(c, IpApicIcrLow, low);
        if (!ip_apic_idle(c)) why = "ICR BUSY";
    }
    for (uint32_t t = 0; t < hv->cpus; ++t) ip_smp_send_end(&hv->smp[t]);
    return why;
}
/** The guest writes its ICR. An INIT, a STARTUP and an NMI go out as one message for each
 * processor of the MADT, so that one that is not in it is never started outside.
 * @param out 1: the caller carries the write out as it is.
 * @return NULL, or the name of a stop: those of ip_smp_parse() and ip_logical_nmi();
 *         "STARTUP TO NOBODY". */
static const char *ip_message(IpCpu *c, uint32_t low, uint32_t dest, int *out)
{
    const IpHv *hv = ip_hv;
    const uint32_t self = hv->smp[c->index].id;
    unsigned hits = 0;
    IpSmpMessage m;
    const char *why = ip_smp_parse(low, dest, c->x2, self, &m);
    *out = 0;
    if (why) return why;
    if (m.kind == IpSmpOther) { *out = 1; return 0; }
    for (uint32_t t = 0; t < hv->cpus; ++t) {
        const IpSmpHit hit = ip_smp_addressed(&m, hv->smp[t].id, self);
        if (hit == IpSmpNo) continue;
        ++hits;
        if (hit == IpSmpMaybe) return ip_logical_nmi(c, m.low); /* it is this answer for all or for none */
        ip_message_to(c, &m, t);
        if (c->sx) return 0;
    }
    if (hits) return 0;
    if (m.kind == IpSmpStartup) return "STARTUP TO NOBODY";
    ip_tell(c, "HV:IP:MESSAGE:NOBODY=", (uint64_t)dest << 32 | low);
    return 0;
}

/* ---- in and out ---- */
/** The processor has taken a redirected INIT: get it ready for the real one (p. 1020). GIF
 * stays 0 from the last window on: a real INIT before the state says `ready` would be one
 * that nobody has sent.
 * @return 1, for IpExit() and IpHostStart(). */
static int ip_leave(IpCpu *c)
{
    IpHv *hv = ip_hv;
    IpSmpCpu *s = &hv->smp[c->index], *first = &hv->smp[0];
    if (hv->board.stop) ip_halt(c); /* the INIT of a stop, taken in a window: nothing to close or to say */
    if (!c->index) ip_restart();
    if (HV_IP_PAGE_FAULT != 1) ip_page_close(c); /* before the line: a STARTUP that comes while the page is open is lost */
    const uint64_t closed = __rdtsc() - c->init; /* with what the processor still had to finish */
    if (c->starts <= IpStartsTold) {
        uint64_t dark = 0;
        for (uint32_t t = 0; t < hv->cpus; ++t) {
            const uint64_t ticks = ip_cpu_at(hv, t)->darkest;
            if (ticks > dark) dark = ticks;
        }
        ip_field("HV:IP:LEAVE:CPU=", c->index); ip_field(":TPR=", ip_apic_read(c, IpApicTpr));
        ip_field(":SPURIOUS=", ip_apic_read(c, IpApicSpurious));
        ip_field(":TIMER=", ip_apic_read(c, IpApicTimer));
        ip_field(":CLOSED=", ip_clock_units(&hv->clock, closed));
        ip_field(":DARK=", ip_clock_units(&hv->clock, dark)); ip_out("\r\n");
    }
    uint64_t end = ip_clock_deadline(&hv->clock, IP_WAIT_KICK);
    while (!ip_smp_calm(s)) {
        if (ip_clock_due(end)) ip_stop_for("KICK LOST", c->index);
        ip_breath(c);
    }
    ip_let_in(c);
    c->sx = 0;
    if (ip_smp_page_open(&hv->board)) ip_stop("APIC PAGE OPEN");
    __writemsr(0xc0010114u, __readmsr(0xc0010114u) & ~UINT64_C(2));
    (void)ip_smp_get_ready(&hv->board, s);
    /* Processor 0 looks for a ready one behind its `inside`. If it is in the guest it gets a
     * kick; one of another sender may be withdrawn, so ask until one is out or it is outside. */
    end = ip_clock_deadline(&hv->clock, IP_WAIT_KICK);
    while (first->inside) {
        if (ip_kick(c, 0)) break;
        if (ip_clock_due(end)) ip_stop_for("KICK LOST", 0);
        _mm_pause();
    }
    return 1;
}
#if HV_TRACKS
static const char *ip_track_enter(IpCpu *c, int port); /* ip_tracking.h */
#endif
#if HV_TRAPS
static void ip_trap_enter(IpCpu *c); /* ip_trapping.h */
#endif
/** The last thing before VMRUN, on every way to it.
 * @return 0: enter. 1: the processor waits for a real INIT. */
static int ip_enter(IpCpu *c)
{
    IpHv *hv = ip_hv;
    IpSmpCpu *s = &hv->smp[c->index];
    const int several = hv->cpus > 1;
    const char *why;
    uint64_t end = 0;
    long epoch = 0;
    int held = 0;
    while (several) {
        if (c->sx) return ip_leave(c);
        const IpSmpEnter go = ip_smp_enter(&hv->board, s, &epoch);
        if (go == IpSmpEnterHeld) {
            if (!held) end = ip_clock_deadline(&hv->clock, IP_WAIT_GATE);
            else if (ip_clock_due(end)) ip_stop_for("HOLD TOO LONG", ip_map_owner(c));
            held = 1;
            ip_round(c);
            continue;
        }
        if (!c->index && hv->board.ready && ip_smp_find(hv->smp, hv->cpus, IpSmpReady) != hv->cpus) {
            ip_smp_left(s);
            ip_serve(c);
            continue;
        }
        if (go == IpSmpEnterFlush && HV_FAULT_IP != 13) ip_flush(c);
        ip_smp_nmi_entry(s, c->vmcb);
        break;
    }
#if HV_VIEWS
    /* `inside` is set: whoever changes the watch waits for this processor from here on. */
    if (ip_view_enter(c->vmcb, &hv->map, &hv->view, &c->view)) ip_flush(c);
#endif
    HV_LOG_PARTS( ip_part(c, IpPartEnter); );
#if HV_TRAPS
    ip_trap_enter(c); /* behind whatever has loaded a root, and before the registers of its page */
#if HV_CALLS
    /* It comes to the process on the program's side, and so it does to a second root of another tracking. */
    if (!c->view.in || !hv->track->second || c->track.was != hv->track->number) c->calls.library = 0;
    if (!c->trap.code[0] && ip_track_load(c->vmcb, &hv->map, &hv->view, hv->track, c->view.in, c->calls.library)) ip_flush(c);
#endif
#endif
    HV_LOG_PARTS( ip_part(c, IpPartRoot); );
#if HV_SITES
    IpListen listens = IpListenNo;
#if HV_TRACKS
#if HV_ORDERS
    why = ip_track_enter(c, !c->index && hv->hears);
#else
    why = ip_track_enter(c, 0);
#endif
    listens = c->listen;
#else
    why = ip_breakpoint_enter(c);
#endif
    if (!why) why = ip_entry_gate(c->vmcb, c->start.efer, several, c->debug.resume, listens);
#else
    why = ip_entry_gate(c->vmcb, c->start.efer, several, 0, IpListenNo);
#endif
    if (!why && several) why = ip_smp_entry_gate(s, c->vmcb, epoch);
#if HV_VIEWS
    if (!why) why = ip_view_gate(c->vmcb, &c->view);
#endif
#if HV_TRAPS
    if (!why) why = ip_trap_gate(c->vmcb, &c->trap);
#endif
#if HV_TRACKS
    if (!why) why = ip_track_gate(hv->track, &c->track, c->vmcb);
#if HV_CALLS
    if (!why && !c->trap.code[0]) why = ip_track_known(c->vmcb, &hv->map, &hv->view, hv->track);
#endif
#endif
    if (why) ip_stop(why);
#if HV_ORDERS
    ip_dark_end(c);
    ip_outside_end(&c->outside, __rdtsc(), ip_vmcb64(c->vmcb, 0x070));
    HV_LOG_PARTS( ip_parts_enter(&c->parts, IP_CLOCK_TSC()); );
#else
    if (several) ip_dark_end(c);
#endif
    return 0;
}

/** Does a page with PCD and PWT, the APIC's in the hypervisor's tables, have the type UC?
 * They select PA3, bits 26:24 of the PAT, and 0 is UC (p. 693). */
static int ip_pat_uncached(uint64_t pat) { return !(pat >> 24 & 7); }

/** The first start of a processor, before anything of it is changed: is it like processor 0,
 * and what has the firmware left in it? The manual does not promise that the processors of
 * a machine are alike, and the tables for the guest are made once.
 *
 * Not checked: the difference between its TSC and that of processor 0 (ip_skew_check()).
 * Every wait here ends by the TSC of the processor that waits.
 * @return NULL; a name of ip_admit() or ip_admit_several(); "PROCESSOR DIFFERS"; "APIC BASE
 *         MOVED"; "HOST PAT": PA0 is not WB or PA3 not UC, on which the hypervisor's own
 *         tables rely. */
static const char *ip_join(IpCpu *c)
{
    const IpHv *hv = ip_hv;
    const IpAdmit *a = &hv->admit;
    const IpMsrCpu *p = &hv->cpu;
    const StockSmpCpuOps ops = {op_cpuid, op_rdmsr, op_wrmsr, 0};
    const uint64_t base = __readmsr(0x1b), pat = __readmsr(0x277);
    uint32_t r[4], edx, eax, ebx = 0;
    IpAdmit admit;
    IpMsrCpu cpu;
    const char *why = ip_admit(&ops, &admit);
    if (!why) why = ip_admit_several(&admit, base);
    if (why) return why;
    ip_msr_cpu_read(&cpu);
    op_cpuid(0, 0x80000001u, 0, r); edx = r[3];
    op_cpuid(0, 0x80000008u, 0, r); eax = r[0];
    op_cpuid(0, 0x80000000u, 0, r);
    if (r[0] >= 0x8000001fu) { op_cpuid(0, 0x8000001fu, 0, r); ebx = r[1]; }
    if (admit.svm_ecx != a->svm_ecx || admit.svm_edx != a->svm_edx || admit.guest_spec_ctrl != a->guest_spec_ctrl ||
        admit.invlpgb != a->invlpgb || admit.larger_rap != a->larger_rap || admit.unlocked != a->unlocked ||
        cpu.efer != p->efer || cpu.phys_limit != p->phys_limit || cpu.svm_lock != p->svm_lock ||
        cpu.tsc_ratio != p->tsc_ratio || cpu.tsc_adjust != p->tsc_adjust || cpu.mtrr_pairs != p->mtrr_pairs ||
        cpu.mtrr_fixed != p->mtrr_fixed || edx != hv->fn80000001_edx || eax != hv->fn80000008_eax ||
        ebx != hv->fn8000001f_ebx || ip_tsc_facts() != hv->clock.facts) return "PROCESSOR DIFFERS";
    if ((base & UINT64_C(0x000ffffffffff000)) != hv->apic) return "APIC BASE MOVED";
    if ((pat & 7) != StockMtrrWb || !ip_pat_uncached(pat)) return "HOST PAT";
    ip_msr_guest_init(p, &c->guest);
    ip_state_controls(c->vmcb, (uint64_t)hv->iopm, (uint64_t)hv->msrpm, hv->map.root, 1, 1);
    ip_admit_vmcb(c->vmcb, &admit);
    ip_vmcb_put64(c->vmcb, 0x558, c->start.live.cr0); /* INIT keeps CD and NW (p. 965) */
    ip_vmcb_put64(c->vmcb, 0x668, pat);               /* and the PAT (p. 966) */
    return 0;
}
/** Its MTRRs against the shared map and against the hypervisor's own memory. */
static const char *ip_join_map(IpCpu *c)
{
    IpHv *hv = ip_hv;
    IpMapCpu m;
    BOOLEAN flush = FALSE;
    (void)ip_map_take(c, 0);
    ip_map_read(&m, hv->fn80000001_edx, hv->fn80000008_eax, hv->fn8000001f_ebx);
    ip_map_hold(c, &m, 0, 0);
    const char *why = ip_map_fit(&hv->map, &m, &flush);
    if (!why) why = ip_map_own_type(&hv->map, &m);
    if (!why) ip_map_give(flush);
    return why;
}
#endif
