/** @file The hold and the copy that ip_copy.h describes: all processors out of the guest, the pages of a process
 * or a run of frames into the store, and everybody in again. Included by ip_host.h only, behind
 * ip_processors.h, and only with HV_COPIES.
 *
 * What is read goes through ip_guest_word(). So the hypervisor's own memory, a hidden device, any other device
 * and the first page of all are never read, whoever asks and by whatever table.
 *
 * Waits and their stops are those of ip_map_take() and ip_map_close(): MAP LOCK, KICK LOST. The processors that
 * are held wait in ip_enter(), and end the machine with HOLD TOO LONG if the gate stays closed. No code of the
 * guest can bring one about: it has no order for a copy but in the images of ip_fixture_copy.h.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_COPYING_H
#define HV_IP_COPYING_H

/** Behind the store of the tracking, in the same piece of the block. */
static IpCopy *ip_copy_store(const IpHv *hv) { return (IpCopy *)((uint64_t)hv->track + IP_TRACK_OWN); }

/** Begin the hold. @return 0: an INIT was taken in the wait, and nothing has changed. */
static int ip_copy_hold(IpCpu *c, uint64_t *asked)
{
    if (!ip_map_take(c, 1)) return 0;
    *asked = __rdtsc();
#if HV_IP_COPY != 2 /* copy-open: the others run on */
    if (ip_hv->cpus > 1) ip_map_close(c);
#endif
    return 1;
}
/** End it. The map is as it was, so nobody has to flush. */
static void ip_copy_release(IpCpu *c, IpCopy *s, uint64_t asked)
{
    ip_guest_done(c);
#if HV_IP_COPY == 3 /* copy-held: the gate stays closed, and the others have to end it */
    while (ip_hv->board.closed) ip_breath(c);
#endif
    const uint64_t now = __rdtsc();
    s->told.hold = now - asked;
    s->again = now + ip_copy_pause(s->told.hold, ip_clock_ticks(&ip_hv->clock, IP_COPY_PAUSE));
    ip_map_done(0);
}
/** All are out. @return the end of the time for the work. */
static uint64_t ip_copy_starts(const IpCpu *c, IpCopy *s, uint64_t asked)
{
    const uint64_t now = __rdtsc();
    s->told.closing = now - asked;
    s->told.tsc = now + ip_vmcb64(c->vmcb, 0x050); /* TSC_OFFSET (p. 1244) */
    return ip_clock_deadline(&ip_hv->clock, IP_COPY_HOLD);
}

/** Read r->frame and put it on the list.
 * @return IpCopyDone, or why there was no room: then nothing has changed. */
static IpCopyEnd ip_copy_take(IpCpu *c, IpCopy *s, IpCopyRecord *r)
{
    volatile uint64_t *to = (volatile uint64_t *)ip_copy_room(s); /* volatile: no memcpy */
    uint64_t word, any = 0;
    unsigned i = 0;
    if (!to) return IpCopyFull;
    for (; i < 512 && ip_guest_word(c, r->frame + 8ull * i, &word); ++i) {
        to[i] = word;
        any |= word;
    }
    r->what = i < 512 ? IpCopyRefused : any ? IpCopyKept : IpCopyZero;
    return ip_copy_note(s, r) ? IpCopyDone : IpCopyListFull;
}
/** When the first read has to be over, so that the second one has as much time.
 * @param due that of ip_copy_starts(). */
static uint64_t ip_copy_half_time(uint64_t due) { return due - ip_clock_ticks(&ip_hv->clock, IP_COPY_HOLD / 2); }
/** Read all pages of the list again, while still nobody of the guest can write: what is another one now was
 * written by a device. The store has it as it is now. */
static void ip_copy_again(IpCpu *c, IpCopy *s, uint64_t due)
{
    for (uint64_t n = 0; n < s->told.records && !ip_clock_due(due); ++n) {
        IpCopyRecord *r = &s->record[n];
        volatile uint64_t *page = r->copy ? (volatile uint64_t *)s->page[r->copy - 1] : 0;
        uint64_t word;
        int other = 0;
        if (r->what != IpCopyKept && r->what != IpCopyZero) continue;
        for (unsigned i = 0; i < 512 && ip_guest_word(c, r->frame + 8ull * i, &word); ++i) {
            if (word == (page ? page[i] : 0)) continue;
            other = 1;
            if (!page) break;
            page[i] = word;
        }
        ip_copy_compared(s, r, other);
    }
}

/** Copy one part of a process, as much of [from, to) as one hold takes.
 * @param process its top page table, in the paging mode that this processor is in.
 * @param to      0 with `from` 0: the end of the lower half (ip_copy_half()).
 * @return NULL, also when an INIT was taken in the wait: c->sx; or ip_copy_soon or a name of ip_copy_walk():
 *         nobody was held then, and the last copy is still there. */
static const char *ip_copy_process(IpCpu *c, uint64_t process, uint64_t from, uint64_t to)
{
    IpCopy *s = ip_copy_store(ip_hv);
    IpCopyWalk w;
    IpCopyEnd end = IpCopyDone;
    IpCopyRecord r;
    uint64_t asked, word;
    if (!from && !to) to = ip_copy_half(c->vmcb);
    const char *why = process ? ip_copy_walk(&w, c->vmcb, process, from, to) : "COPY ROOT";
    if (!why && !ip_clock_due(s->again)) why = ip_copy_soon;
    if (why || !ip_copy_hold(c, &asked)) return why;
    ip_copy_begin(s, c->vmcb, process, from, to);
    const uint64_t due = ip_copy_starts(c, s, asked), half = ip_copy_half_time(due), root = w.level[0].at.at;
    for (unsigned i = 0; i < ip_copy_tops(s); ++i) ip_copy_top(s, i, ip_guest_word(c, root + 8ull * i, &word) ? word : 0);
    while (w.left) {
        if (!ip_guest_word(c, ip_copy_slot(&w), &word)) {
            ip_copy_shut(&w, &r);
            if (!ip_copy_note(s, &r)) { end = IpCopyListFull; break; }
        } else {
            const IpWalkStep step = ip_copy_step(&w, c->vmcb, word, &r);
            if (step == IpWalkOn) continue; /* at most IpCopyLevels times until the next look at the clock */
            if (step == IpWalkDone) end = ip_copy_take(c, s, &r);
            else if (!ip_copy_note(s, &r)) end = IpCopyListFull;
            if (end != IpCopyDone) break;
        }
        ip_copy_pass(&w, r.pages);
        if (w.left && ip_clock_due(half)) { end = IpCopyTime; break; }
    }
    ip_copy_again(c, s, due);
    ip_copy_end(s, end, w.linear);
    ip_copy_release(c, s, asked);
    return 0;
}

/** Copy frames from a physical address on, whoever they belong to: what any other carrier can be built on.
 * @return NULL, also with c->sx; ip_copy_soon; "COPY RANGE": not a whole page, none, or behind the last address. */
static const char *ip_copy_frames(IpCpu *c, uint64_t at, uint64_t pages)
{
    IpCopy *s = ip_copy_store(ip_hv);
    IpCopyEnd end = IpCopyDone;
    uint64_t asked;
    if (at & 0xfff || !pages || at >= ip_hv->map.reach || pages > (ip_hv->map.reach - at) >> 12) return "COPY RANGE";
    if (!ip_clock_due(s->again)) return ip_copy_soon;
    if (!ip_copy_hold(c, &asked)) return 0;
    ip_copy_begin(s, c->vmcb, 0, at, at + (pages << 12));
    const uint64_t due = ip_copy_starts(c, s, asked), half = ip_copy_half_time(due);
    while (pages) {
        IpCopyRecord r = {.linear = at, .frame = at, .pages = 1, .shift = 12};
        end = ip_copy_take(c, s, &r);
        if (end != IpCopyDone) break;
        at += 0x1000;
        if (--pages && ip_clock_due(half)) { end = IpCopyTime; break; }
    }
    ip_copy_again(c, s, due);
    ip_copy_end(s, end, at);
    ip_copy_release(c, s, asked);
    return 0;
}
#endif
