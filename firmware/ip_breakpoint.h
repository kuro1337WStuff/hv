/** @file Hidden breakpoints on the processor: what ip_debug.h decides is carried out here. The
 * registers of each processor, its hits and their records, the guest's MOV DR and its MSRs of
 * debugging, and the end of a site that costs too much. Included by ip_host.h only, and only with
 * HV_SITES: without orders, from the guest or by the serial port, nobody arms a site.
 *
 * Nothing here runs a second time, and no exit is added, until the first site is armed. A
 * processor that holds no site has the intercepts and the MSR map of one that never had any.
 *
 * A hit prints nothing: its record goes to memory (IpHv.hits). The only line that a hit can lead to
 * is HV:IP:SITE:DOWN or HV:IP:SITE:PAUSED, at most once for each time that a site is armed.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46, from p. 1400 on of vol. 3,
 * 24594 Rev. 3.39. */
#ifndef HV_IP_BREAKPOINT_H
#define HV_IP_BREAKPOINT_H

/* ip_processors.h */
static int ip_map_take(IpCpu *c, int quit);
static void ip_map_close(IpCpu *c);
static void ip_map_give(int changed);
/* ip_host.h */
static const char *ip_done(IpCpu *c, uint64_t next);
static const char *ip_resume(IpCpu *c);
static const char *ip_refuse_msr(IpCpu *c, uint32_t msr, int write, uint64_t value);
#if HV_TRAPS
/* ip_trapping.h */
static void ip_trap_note(IpCpu *c, unsigned s, const uint64_t reg[IpDebugRegisters], int guest_first);
static void ip_trap_behind(IpCpu *c, int same);
#endif

/* ---- the registers ---- */
/** The MSR of DRn_ADDR_MASK (p. 1227). */
static uint32_t ip_mask_msr(unsigned n) { return n ? 0xc0011018u + n : 0xc0011027u; }

static void ip_debug_registers(const IpCpu *c, IpDebugReal *real)
{
    real->dr[0] = __readdr(0); real->dr[1] = __readdr(1); real->dr[2] = __readdr(2); real->dr[3] = __readdr(3);
    for (unsigned n = 0; n < 4; ++n) real->mask[n] = c->masks ? __readmsr(ip_mask_msr(n)) : 0;
}
/** No breakpoint is enabled in the host (p. 991), so the order does not matter. */
static void ip_debug_put(const IpCpu *c, const IpDebugReal *real)
{
    __writedr(0, real->dr[0]); __writedr(1, real->dr[1]); __writedr(2, real->dr[2]); __writedr(3, real->dr[3]);
    for (unsigned n = 0; c->masks && n < 4; ++n) __writemsr(ip_mask_msr(n), real->mask[n]);
}

/** Something else came before the instruction of the last hit: it hits again. */
static void ip_hit_interrupted(IpCpu *c)
{
    ip_debug_again(&c->debug);
    if (c->hit) ip_debug_mark(c->hit, c->hit_state);
    c->hit = 0;
#if HV_TRAPS
    ip_trap_interrupted(&c->trap);
#endif
}

/** Before every VMRUN, behind the gate of the map and everything that writes EVENTINJ. The list
 * cannot change from here to the VMRUN: whoever wants that waits until this processor has left the
 * guest. No output here, whose windows could take the kick that is meant to end the VMRUN.
 * @return NULL, or "BREAKPOINT LOST" of ip_debug_gate(). */
static const char *ip_breakpoint_enter(IpCpu *c)
{
    IpHv *hv = ip_hv;
    IpDebugCpu *d = &c->debug;
    uint8_t *v = c->vmcb;
    IpDebugReal real;
    if (!hv->sites.number) return 0;
#if HV_VIEWS
    d->in = c->view.in;
#endif
#if HV_TRAPS
    const uint32_t pages = c->trap.code[0] ? c->trap.moves : 0;
#if HV_IP_TRAP == 2 /* trap-late: the registers of a page come with the entry behind the one into it */
    d->pages = pages == c->trap.late ? pages : d->pages_were;
    c->trap.late = pages;
#else
    d->pages = pages;
#endif
#endif
    if (ip_debug_stale(d, hv->sites.number, ip_vmcb64(v, 0x560))) {
        if (d->number != hv->sites.number) { /* not at each change of the view */
            uint32_t r[4];
            op_cpuid(0, 0x80000001u, 0, r);
            c->masks = (uint8_t)(r[2] >> 26 & 1); /* p. 874 */
        }
        ip_debug_registers(c, &real);
        HV_LOG_PARTS( ip_part(c, IpPartRead); );
#if HV_TRAPS
        IpDebugList list;
        ip_trap_list(&hv->track->traps, &c->trap, &hv->sites, &list);
        ip_trap_waits(&c->trap, &list, ip_debug_load(d, &list, ip_vmcb64(v, 0x560), &real));
#else
        (void)ip_debug_load(d, &hv->sites, ip_vmcb64(v, 0x560), &real);
#endif
        HV_LOG_PARTS( ip_part(c, IpPartSites); );
        ip_debug_put(c, &real);
        HV_LOG_PARTS( ip_part(c, IpPartWrite); );
    }
    if (ip_debug_entry(v, d)) ip_hit_interrupted(c);
#if HV_IP_BREAKPOINT == 3 /* dbg-b-intr: a waiting interrupt is taken with RF = 1 */
    ip_debug_intr(v, 0);
#endif
    ip_vmcb_put64(v, 0x048, (uint64_t)(d->held ? hv->msrpm_debug : hv->msrpm));
    if (!d->held) return 0;
    /* A #DB clears LBR and BTF (pp. 873-874). Read at each entry, as a #DB of the guest or an INT1
     * may have done it since the last one. */
    c->debugctl = __readmsr(0x1d9);
    ip_debug_registers(c, &real);
    HV_LOG_PARTS( ip_part(c, IpPartCheck); );
    return ip_debug_gate(v, d, &real);
}

/** A real INIT has reset DR0-DR3 of this processor (p. 966), and the VMCB is that of a new start. */
static void ip_breakpoint_init(IpCpu *c)
{
    IpDebugReal real;
    if (!c->debug.number || HV_IP_BREAKPOINT == 5) return; /* 5: dbg-smp-init */
    ip_debug_registers(c, &real);
    ip_debug_init(&c->debug, &real);
    ip_debug_put(c, &real);
    c->hit = 0;
}

/* ---- the guest's memory ---- */
/** What this processor says about memory types. Read again once a guest has changed any. */
static const IpMapCpu *ip_types(IpCpu *c)
{
    const IpHv *hv = ip_hv;
    const long now = hv->types + 1;
    if (c->types_of != now) {
        ip_map_read(&c->types, hv->fn80000001_edx, hv->fn80000008_eax, hv->fn8000001f_ebx);
        c->types_of = now;
    }
    return &c->types;
}
/** The guard page of the stack shows one page of the guest while a record is written. It is
 * read-only then, so a stack that is too deep still faults. */
static void ip_guest_done(IpCpu *c)
{
    if (!c->shown) return;
    *ip_host_leaf(&ip_hv->pool, c->start.cr3, (uint64_t)c->guard) = 0;
    __invlpg(c->guard);
    c->shown = 0;
}
/** Eight bytes of the guest's memory that do not cross a page.
 * @param at physical address, as the guest sees it.
 * @return 0: not plain memory of the guest (ip_walk_plain()), or in its first page: `shown` has no
 *         value for that one. */
static int ip_guest_word(IpCpu *c, uint64_t at, uint64_t *value)
{
    const uint64_t page = at & ~UINT64_C(0xfff);
    if (!page) return 0;
    if (page != c->shown) {
        ip_guest_done(c);
        /* 3: order-hidden reads what is there, also of the hypervisor */
        if (HV_IP_ORDERS != 3 && !ip_walk_plain(&ip_hv->map, ip_types(c), page)) return 0;
        *ip_host_leaf(&ip_hv->pool, c->start.cr3, (uint64_t)c->guard) = ip_host_peek(page);
        __invlpg(c->guard);
        c->shown = page;
    }
    *value = *(const volatile uint64_t *)(c->guard + (at & 0xfff));
    return 1;
}
/** The steps of a walk behind its first. @return IpWalkDone, or why it has ended. */
static IpWalkStep ip_guest_walk(IpCpu *c, IpWalkStep step, IpWalk *w)
{
    uint64_t word;
    while (step == IpWalkOn)
        step = ip_guest_word(c, ip_walk_slot(w) & ~UINT64_C(7), &word) ? ip_walk_step(c->vmcb, w, word) : IpWalkNo;
    return step;
}
/** The words at the top of the guest's stack, eight bytes each in every mode. One walk for each page.
 * @return how many could be read. */
static unsigned ip_guest_stack(IpCpu *c, uint64_t word[IpDebugWords])
{
    const uint64_t stack = ip_walk_stack(c->vmcb);
    uint64_t frame = 0;
    unsigned got = 0;
    for (; got < IpDebugWords; ++got) {
        const uint64_t linear = stack + 8 * got, in = linear & 0xfff;
        if (in > 0xff8) break;
        if (!got || in < 8) {
            IpWalk w;
            if (ip_guest_walk(c, ip_walk_begin(c->vmcb, linear, &w), &w) != IpWalkDone) break;
            frame = w.at & ~UINT64_C(0xfff);
        }
        if (!ip_guest_word(c, frame | in, &word[got])) break;
    }
    ip_guest_done(c);
    return got;
}

/* ---- the list ---- */
/** HV:IP:SITE:ARM, :DISARM, :AGAIN, :DOWN and :PAUSED: the first 32 of a run, then those whose number
 * N is a power of two, for whoever sends orders can send them for ever. */
static void ip_site_line(const IpCpu *c, const char *what, unsigned site, const IpDebugSite *was, const char *why)
{
    const uint32_t n = (uint32_t)_InterlockedIncrement(&ip_hv->site_lines);
    if (!ip_gets_line(n)) return;
    ip_out("HV:IP:SITE:"); ip_out(what); ip_field("=", site); ip_field(":ID=", (uint64_t)was->id);
    ip_field(":CPU=", c->index); ip_field(":N=", n); ip_field(":AT=", was->address);
    ip_field(":PROCESS=", was->process); ip_field(":CPL=", was->cpl);
#if HV_VIEWS
    if (was->view) ip_field(":VIEW=", 1);
#endif
    ip_out(":WHY="); ip_out(why); ip_out("\r\n");
}

/* ---- hits ---- */
/** Take sites down, or pause them (IpDebugDownRepeated). Every processor leaves the guest for it, as
 * for a change of the map. Another one may have done it since, or somebody has armed the place
 * again: then nothing happens. */
static void ip_site_down(IpCpu *c, unsigned sites, IpDebugDown why)
{
    IpHv *hv = ip_hv;
    unsigned gone = 0;
    if (!ip_map_take(c, 1)) return; /* the processor leaves for an INIT; the next hit tries again */
    if (hv->cpus > 1) ip_map_close(c);
    for (unsigned s = 0; s < IpDebugSites; ++s)
        if ((sites >> s & 1) && hv->sites.site[s].id == c->debug.site[s].id && ip_debug_disarm(&hv->sites, s, why)) gone |= 1u << s;
    ip_map_give(0);
    for (unsigned s = 0; s < IpDebugSites; ++s)
        if (gone >> s & 1) ip_site_line(c, why == IpDebugDownRepeated ? "PAUSED" : "DOWN", s, &c->debug.site[s], ip_debug_down_name(why));
}

#if HV_ORDERS
/** The session is over: every site goes down.
 * @return 0: the processor leaves for an INIT, and nothing has changed. */
static int ip_sites_end(IpCpu *c)
{
    IpHv *hv = ip_hv;
    IpDebugSite was[IpDebugSites];
    unsigned gone = 0;
    /* Only the caller arms, so what is not armed here stays so. */
    for (unsigned s = 0; s < IpDebugSites; ++s) gone |= hv->sites.site[s].armed;
    if (!gone) return 1;
    if (!ip_map_take(c, 1)) return 0;
    if (hv->cpus > 1) ip_map_close(c);
    gone = 0;
    for (unsigned s = 0; s < IpDebugSites; ++s) if (ip_debug_disarm(&hv->sites, s, IpDebugDownSession)) gone |= 1u << s;
    __movsb((unsigned char *)was, (const unsigned char *)hv->sites.site, sizeof was);
    ip_map_give(0);
    for (unsigned s = 0; s < IpDebugSites; ++s)
        if (gone >> s & 1) ip_site_line(c, "DOWN", s, &was[s], ip_debug_down_name(IpDebugDownSession));
    return 1;
}
#endif

static void ip_hit_record(IpCpu *c, unsigned site, const uint64_t reg[IpDebugRegisters], int guest_first)
{
    const uint8_t *v = c->vmcb;
    long number;
    IpDebugRecord *r = ip_debug_claim(&ip_hv->hits, &number);
    c->hit = r;
    if (!r) return;
    r->tsc = __rdtsc() + ip_vmcb64(v, 0x050); /* the guest's: with TSC_OFFSET (p. 1244) */
    r->rip = ip_vmcb64(v, 0x578);
    r->rflags = ip_vmcb64(v, 0x570);
    r->cr3 = ip_vmcb64(v, 0x550);
    __movsq(r->reg, reg, IpDebugRegisters); /* no loop: the compiler makes a call of memcpy of it */
    r->cpu = c->index;
#if HV_TRAPS
    r->silent = site >= IpTrapFirst;
    r->id = r->silent ? c->trap.at_id : c->debug.site[site].id;
    r->site = (uint8_t)(site < IpDebugPlain || r->silent ? site : IpTrapFirst + c->trap.place[site - IpDebugPlain] - 1u);
#else
    r->id = c->debug.site[site].id;
    r->site = (uint8_t)site;
#endif
    r->cpl = v[0x4cb];
    r->words = (uint8_t)ip_guest_stack(c, r->stack);
    c->hit_state = ip_debug_whole(r, number, guest_first ? IpDebugGuestFirst : 0);
}

/** Exit 41h: a #DB, intercepted only while this processor holds a site. */
static const char *ip_exit_breakpoint(IpCpu *c)
{
    IpDebugCpu *d = &c->debug;
    uint8_t *v = c->vmcb;
    uint64_t reg[IpDebugRegisters];
    const IpDebugVerdict whose = ip_debug_judge(d, ip_vmcb64(v, 0x550), v[0x4cb]);
    const unsigned many = ip_debug_count(d, whose);
    for (unsigned i = 0; i < IpDebugRegisters; ++i) reg[i] = ip_mov_register(v, &c->bank, i);
    c->hit = 0;
#if HV_TRAPS
    c->trap.hit = 0;
    for (unsigned s = 0; s < IpDebugSites; ++s) if (whose.mine >> s & 1) ip_trap_note(c, s, reg, whose.guest);
#else
    for (unsigned s = 0; s < IpDebugSites; ++s) if (whose.mine >> s & 1) ip_hit_record(c, s, reg, whose.guest);
#endif
    if (whose.guest) {
        /* What EXITINTINFO may hold is not put back: the frame of this #DB is the one that the
         * processor would have written. */
        ip_debug_give(v, d);
        c->hit = 0;
#if HV_TRAPS
        c->trap.hit = 0;
#endif
        return 0;
    }
    HV_LOG_PARTS( ip_part(c, IpPartJudge); );
    if (__readmsr(0x1d9) != c->debugctl) __writemsr(0x1d9, c->debugctl);
    HV_LOG_PARTS( ip_part(c, IpPartControl); );
    ip_debug_go_on(v, d, c->bank.rcx);
#if HV_IP_BREAKPOINT == 2 /* dbg-hit-norf */
    ip_vmcb_put64(v, 0x570, ip_vmcb64(v, 0x570) & ~IP_FLAG_RF);
#endif
#if HV_TRAPS
    /* The sites behind IpDebugPlain are not in the list: their page is paused as a whole. */
    const unsigned all = whose.mine | whose.foreign, plain = (1u << IpDebugPlain) - 1;
    const int same = ip_debug_same(d, ip_vmcb64(v, 0x578), reg);
    HV_LOG_PARTS( if (whose.mine & ~plain) ip_parts_is(&c->parts, IpPartsHit); );
    if (all & ~plain) ip_trap_behind(c, same);
    if (same && (all & plain)) ip_site_down(c, all & plain, IpDebugDownRepeated);
    else if (many & plain) ip_site_down(c, many & plain, IpDebugDownForeign);
#else
    if (ip_debug_same(d, ip_vmcb64(v, 0x578), reg)) ip_site_down(c, whose.mine | whose.foreign, IpDebugDownRepeated);
    else if (many) ip_site_down(c, many, IpDebugDownForeign);
#endif
    return ip_resume(c);
}

/* ---- the guest's own use ---- */
/** Exits 20h-3Fh: MOV DR. EXITINFO1 has the number of the general register, with the decode assists
 * (Table 15-3, p. 996), without which no site is armed. */
static const char *ip_exit_dr(IpCpu *c, uint64_t code, uint64_t info1, uint64_t next)
{
    IpDebugCpu *d = &c->debug;
    uint8_t *v = c->vmcb;
    const unsigned n = ip_debug_register(d, code), number = (unsigned)info1 & 0xf;
    uint64_t value, back = 0;
    if (n == 8) return "UNLISTED EXIT";
    if (ip_debug_detect(v, d)) return 0;
    if (!(code & 0x10)) {
        value = ip_debug_read(v, d, n);
#if HV_IP_BREAKPOINT == 4 /* dbg-shadow-raw: what the processor has */
        IpDebugReal real;
        ip_debug_registers(c, &real);
        if (n < 4) value = real.dr[n];
#endif
        ip_mov_put(v, &c->bank, number, value);
        return ip_done(c, next);
    }
    value = ip_debug_width(v, ip_mov_register(v, &c->bank, number));
    /* p. 1755. The processor checks it before the intercept (p. 998), but if it did not, the write
     * below would fault in the host. */
    if (n >= 6 && value >> 32) return ip_exit_fault(v, IP_EVENT_GP0);
    if (n == 6) {
        __writedr(6, ip_debug_ask(6, value));
        back = __readdr(6);
    } else if (n == 7) {
        __writedr(7, ip_debug_ask(7, value));
        back = __readdr(7);
        __writedr(7, 0x400);
    }
    ip_debug_write(v, d, n, value, back);
    if (n == 7 && ip_debug_enabled(value) == 0xf) ip_tell(c, "HV:IP:SITE:WAITS:CPU=", c->index);
    return ip_done(c, next);
}

/** The MSRs that only msrpm_debug makes exit (ip_msr_debug_rows).
 * @param why what the exit comes to, if it was one of them.
 * @return 0: it was not. */
static int ip_exit_debug_msr(IpCpu *c, uint32_t msr, int write, uint64_t value, uint64_t next, const char **why)
{
    IpDebugCpu *d = &c->debug;
    const unsigned n = msr == 0xc0011027u ? 0 : msr - 0xc0011018u;
    if (msr != 0x1d9 && (n > 3 || msr != ip_mask_msr(n))) return 0;
    const int held = msr != 0x1d9 && (d->held >> n & 1);
    if (write) {
        /* The processor says which values it takes. No breakpoint is enabled meanwhile (p. 991). */
        if (ip_msr_write(msr, value)) {
            *why = ip_refuse_msr(c, msr, 1, value);
            return 1;
        }
        if (held) {
            d->own.mask[n] = __readmsr(msr);
            __writemsr(msr, 0);
        }
    } else {
        if (ip_msr_read(msr, &value)) {
            *why = ip_refuse_msr(c, msr, 0, 0);
            return 1;
        }
        if (held) value = d->own.mask[n];
        ip_vmcb_put64(c->vmcb, 0x5f8, (uint32_t)value);
        c->bank.rdx = value >> 32;
    }
    *why = ip_done(c, next);
    return 1;
}

/* ---- orders ---- */
/** Change the list while no processor is in the guest.
 * @param want   what to arm: process, cpl, address and view. NULL to disarm or set again.
 * @param again  1: set the paused site `answer[0]` again; else disarm it, or arm `want`.
 * @param answer the site, below IpDebugSites if there is no `want`; on success the site and its ID.
 * @return NULL, or why not. With c->sx the processor leaves for an INIT, and nothing has changed. */
static const char *ip_site_change(IpCpu *c, const IpDebugSite *want, int again, uint64_t answer[2])
{
    IpHv *hv = ip_hv;
    unsigned which = want ? 0 : (unsigned)answer[0];
    const char *why = 0;
    /* ip_exit_dr() finds the register of a MOV DR with them only. */
    if (!(hv->admit.svm_edx >> 7 & 1)) return "SITE NO DECODE";
    if (!ip_map_take(c, 1)) return 0;
    if (hv->cpus > 1) ip_map_close(c);
#if HV_VIEWS
#if HV_TRAPS
    if (want || again) why = ip_trap_beside(&hv->track->traps, &hv->sites, want ? want->address : hv->sites.site[which].address);
    if (!why) /* else the traps need the registers, or have this address */
#endif
    if (want && want->view) why = ip_view_arm(&hv->view, &hv->sites, want->process, want->cpl, want->address, &which);
    else
#endif
    if (want) why = ip_debug_arm(&hv->sites, want->process, want->cpl, want->address, &which);
    else if (again) why = ip_debug_rearm(&hv->sites, which);
    else if (!ip_debug_disarm(&hv->sites, which, IpDebugDownOrder)) why = "SITE NOT ARMED";
    IpDebugSite now;
    __movsb((unsigned char *)&now, (const unsigned char *)&hv->sites.site[which], sizeof now);
    ip_map_give(0);
    if (why) return why;
    answer[0] = which;
    answer[1] = (uint64_t)now.id;
    ip_site_line(c, want ? "ARM" : again ? "AGAIN" : "DISARM", which, &now, "ORDER");
    return 0;
}
#if HV_WIRE
/** The orders that only read the list and the counters. The gate is open, so another processor may
 * be about to change what they say. */
static const char *ip_order_read(const IpCpu *c, const IpOrder *o, uint64_t answer[3])
{
    const IpHv *hv = ip_hv;
    const IpDebugSite *site = &hv->sites.site[o->site];
    if (o->kind == IpOrderAsk) {
        answer[0] = ip_vmcb64(c->vmcb, 0x550) & IP_CR3_BASE;
        answer[1] = hv->cpus;
        answer[2] = c->exits;
    } else if (o->kind == IpOrderSite) {
        answer[0] = site->down;
        answer[1] = (uint64_t)site->id;
        for (uint32_t i = 0; i < hv->cpus; ++i) {
            const IpDebugCpu *d = &ip_cpu_at(hv, i)->debug;
            answer[2] += d->number == hv->sites.number && d->slot[o->site];
        }
    } else {
        if (o->index >= hv->cpus) return "SITE PROCESSOR";
        const IpDebugCpu *d = &ip_cpu_at(hv, o->index)->debug;
        const IpDebugCount *n = &d->counts[o->site];
        if (n->id != site->id) return 0; /* it has not loaded this site yet */
        if (o->kind == IpOrderWaits) {
            answer[0] = n->waits;
            answer[1] = d->waiting >> o->site & 1;
            answer[2] = n->kicked;
            return 0;
        }
        answer[0] = n->hits;
        answer[1] = n->interrupted;
        answer[2] = n->foreign;
    }
    return 0;
}
/** A VMMCALL for slot 37 (ip_orders.h).
 * @return 0: it is none. */
static int ip_exit_order(IpCpu *c)
{
    IpHv *hv = ip_hv;
    IpBank *b = &c->bank;
    uint8_t *v = c->vmcb;
    uint64_t answer[3] = {0, 0, 0};
    const char *why = 0;
    IpOrder o;
    if (!ip_order_is(ip_vmcb64(v, 0x5f8), b->rcx, b->r10, b->r11)) return 0;
    const int taken = ip_log_take_lock();
    if (!taken && ip_in_haste(c)) return 1;
    /* The lock is that of the session, of the ring's one reader and of the record in hand. */
    const int next = taken && ip_order_next(&hv->session, b->rcx, b->r11, v[0x4cb], &o);
    if (next && o.kind == IpOrderTake) {
        answer[0] = (uint64_t)ip_debug_take(&hv->hits, &hv->hand);
        answer[1] = (uint32_t)hv->hits.lost;
    } else if (next && o.kind == IpOrderWords)
        for (unsigned i = 0; i < 3; ++i) answer[i] = ip_order_word(&hv->hand, o.index + i);
    ip_log_give(taken);
    if (!next) {
        b->r10 = HV_WIRE_REJECTED;
        ip_vmcb_put64(v, 0x5f8, HV_WIRE_FAILURE);
        return 1;
    }
    if (o.kind == IpOrderArm) {
        const IpDebugSite want = {.process = b->r8, .address = b->rdx, .cpl = (uint8_t)o.cpl, .view = o.index != 0};
        why = ip_order_views(&o, HV_VIEWS);
        if (!why) why = ip_site_change(c, &want, 0, answer);
    } else if (o.kind == IpOrderDisarm) {
        answer[0] = o.site;
        why = ip_site_change(c, 0, 0, answer);
    } else if (o.kind != IpOrderTake && o.kind != IpOrderWords) why = ip_order_read(c, &o, answer);
    if (why) ip_order_name(why, answer);
    b->r10 = HV_WIRE_ACCEPTED;
    ip_vmcb_put64(v, 0x5f8, why != 0);
    b->rdx = answer[0];
    b->r8 = answer[1];
    b->r9 = answer[2];
    return 1;
}
#endif
#endif
