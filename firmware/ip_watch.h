/** @file The watch of one process at work: what ip_view.h decides is carried out here. Included by
 * ip_host.h only, behind ip_processors.h, and only with HV_VIEWS. Host test: lab/tests/ip_watch_test.c. */
#ifndef HV_IP_WATCH_H
#define HV_IP_WATCH_H

/** Begin a watch, or end it, and with it the sites that were armed for it only. Every other processor
 * leaves the guest for it. One line, HV:IP:WATCH:ON or :OFF. What was ordered is within the bound of
 * ip_gets_line(). An end without an order always has its line, for nothing else tells it to whoever
 * reads the log; the orders bound these too, for each ends a watch that one of them has begun.
 * @param top  as for ip_view_begin(); NULL: end.
 * @param over why it ends. IpViewOverOutside ends only the watch that this processor has counted for.
 * @return NULL, also when an INIT was taken in the wait and nothing has changed: c->sx; a name of
 *         ip_view_begin() or ip_view_end(); "VIEW NO DECODE ASSISTS": without them the exit at a
 *         write of CR3 does not name the register (p. 996). A refusal has changed nothing. */
static const char *ip_watch(IpCpu *c, const uint64_t top[IpViewTops], IpViewOver over)
{
    IpHv *hv = ip_hv;
    IpDebugSite was[IpDebugSites];
    BOOLEAN flush = FALSE;
    unsigned gone = 0;
    const char *why = 0;
#if HV_TRACKS
    IpTrackSeen tracked;
    uint32_t number = 0, tables = 0; /* of the tracking that ends with the watch; 0: none does */
#endif
    if (!(hv->admit.svm_edx >> 7 & 1)) return "VIEW NO DECODE ASSISTS";
    for (unsigned n = 0; top && n < IpViewTops; ++n)
        if (top[n] && top[n] == hv->apic) return "VIEW PAGE"; /* its rights change with the processors: ip_smp_page() */
    if (!ip_map_take(c, 1)) return 0;
    if (hv->cpus > 1) ip_map_close(c);
    uint64_t process = hv->view.top[0], second = hv->view.top[1];
    if (top) {
        why = ip_view_begin(&hv->map, ip_types(c), &hv->view, top, &flush);
        process = top[0];
        second = top[1];
    } else if (over == IpViewOverOutside && hv->view.id != c->view.id) why = "VIEW NONE";
    else {
#if HV_TRACKS
        /* First, while W still has the watched tables. It is on during a watch only. */
        if (hv->track->on) {
            ip_track_end(&hv->map, &hv->view, hv->track, IpTrackOverWatch, &flush);
            __movsb((unsigned char *)&tracked, (const unsigned char *)&hv->track->seen, sizeof tracked);
            number = hv->track->number;
            tables = hv->track->pages;
        }
#endif
        why = ip_view_end(&hv->map, &hv->view, over, &flush);
    }
    if (!top && !why) gone = ip_view_disarm(&hv->sites);
    const uint32_t id = hv->view.id, pages = hv->view.pages;
    __movsb((unsigned char *)was, (const unsigned char *)hv->sites.site, sizeof was);
#if HV_IP_VIEW == 5
    ip_view_sync(&hv->map, &hv->view);
#endif
    ip_map_give(flush);
    if (flush) ip_flush(c);
#if HV_TRACKS
    if (number) ip_track_line(c, IpTrackOverWatch, &tracked, number, tables);
#endif
    if (why) return why;
    for (unsigned s = 0; s < IpDebugSites; ++s)
        if (gone >> s & 1) ip_site_line(c, "DOWN", s, &was[s], ip_debug_down_name(IpDebugDownView));
    const uint32_t line = (uint32_t)_InterlockedIncrement(&hv->watch_lines);
    if (!ip_gets_line(line) && (top || over == IpViewOverOrder)) return 0;
    ip_out("HV:IP:WATCH:"); ip_out(top ? "ON" : "OFF="); if (!top) ip_out(ip_view_over_name(over));
    ip_field(":ID=", id); ip_field(":CPU=", c->index); ip_field(":N=", line);
    ip_field(":PROCESS=", process); ip_field(":SECOND=", second); ip_field(":PAGES=", pages); ip_out("\r\n");
    return 0;
}

/** Exit 13h: MOV CR3 in W. */
static const char *ip_exit_cr3(IpCpu *c, uint64_t info1, uint64_t next)
{
    const uint64_t value = ip_debug_width(c->vmcb, ip_mov_register(c->vmcb, &c->bank, (unsigned)info1 & 0xf));
    if (!ip_view_cr3(c->vmcb, &ip_hv->map, &ip_hv->view, &c->view, value, ip_hv->cpu.phys_limit))
        return ip_exit_fault(c->vmcb, IP_EVENT_GP0);
    ip_flush(c);
    return ip_done(c, next);
}
#endif
