/** @file The watch of one process at work: what ip_view.h decides is carried out here. Included by
 * ip_host.h only, behind ip_processors.h, and only with HV_VIEWS. */
#ifndef HV_IP_WATCH_H
#define HV_IP_WATCH_H

/** Begin a watch, or end it. Every other processor leaves the guest for it.
 * @param top the frame of the process's top page table; 0: end.
 * @return NULL, also when an INIT was taken in the wait and nothing has changed: c->sx; a name of
 *         ip_view_begin() or ip_view_end(); "VIEW NO DECODE ASSISTS": without them the exit at a
 *         write of CR3 does not name the register (p. 996). A refusal has changed nothing. */
static const char *ip_watch(IpCpu *c, uint64_t top)
{
    IpHv *hv = ip_hv;
    BOOLEAN flush = FALSE;
    if (!(hv->admit.svm_edx >> 7 & 1)) return "VIEW NO DECODE ASSISTS";
    if (top && top == hv->apic) return "VIEW PAGE"; /* its rights change with the processors: ip_smp_page() */
    if (!ip_map_take(c, 1)) return 0;
    if (hv->cpus > 1) ip_map_close(c);
    const char *why = top ? ip_view_begin(&hv->map, &hv->view, top, &flush) : ip_view_end(&hv->map, &hv->view, &flush);
    ip_map_give(flush);
    if (flush) ip_flush(c);
    return why;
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
