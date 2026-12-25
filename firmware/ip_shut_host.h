/** @file The exits of ip_shut.h and ip_shut_moves.h: a guest that writes to what is closed, or that
 * would bring it back. Included by ip_host.h only, in images with HV_IP_LINK.
 *
 * What stops the machine here, and which privilege level of the guest can get there:
 *   LINK BUSES MOVED  a store to the page of a visible bridge needs a mapping that the kernel has made;
 *                     CF8h and CFCh need CPL <= IOPL or the port's bit in the TSS, which are checked
 *                     before the intercept (p. 1001). So CPL 0, and CPL 3 where the kernel lets it.
 *   PCI STORE FORM    the same mapping: a store there, or to a closed range, that is no plain MOV. On
 *                     the page of a visible bridge also one that crosses a doubleword, and so every one
 *                     of 8 bytes: ip_shut_store_fits() says why it is not carried out
 *   PCI STORE BYTES   the same mapping: the processor gave no instruction bytes for the store
 *   PCI FAULT KIND    the same mapping: a fetch from such a page, or page tables of the guest in it
 *   EXIT DURING DELIVERY
 *                     CPL 0 only: a stack or a descriptor table there, used while an exception or an
 *                     interrupt is delivered. ip_exit_store() asks this before anything else
 *   LINK BASE MOVED   CPL 0 only, by WRMSR
 *   LINK SLEEP ASKED, LINK SLEEP WAIT, LINK NOT OFF
 *                     by a port, as CF8h
 *   PORT STRING       the same port: INS or OUTS that touches the upper byte of PM1 control
 *   LINK OFF SEEN     the same port, only in the bench's image off-stop (HV_FAULT_IP 19): instead of
 *                     the write that switches the machine off
 * Every wait here has a bound: IP_WAIT_STATE for the other processors, IP_RESET_WAIT for the machine
 * to go off, and with HV_IP_PACKETS those of ip_packets_last() for the line in front of that.
 *
 * Lines:
 *   HV:IP:LINK:OFF    once, before the machine is switched off, with what the guest wrote to PM1a and
 *                     PM1b control (IpShutSleep.asked)
 *   HV:IP:LINK:WROTE  a write of the guest that was judged and let through, printed behind it. MEMORY
 *                     and PORT: to a visible bridge, AT is the address, or what CF8h held plus the
 *                     distance of the port from CFCh. PM1: to PM1 control without SLP_EN, AT is the
 *                     port. BASE: to C001_0058h with the value that it has, which is not written again.
 *                     The first 32 of each kind on all processors together, then each whose number N is
 *                     a power of two. One is left out while the log's card is behind a bridge that the
 *                     guest has closed, because the line would open it again (ip_way_shut()): the next N
 *                     shows the gap. Otherwise nobody came that way without such a line, and that no stop
 *                     came says nothing about it. A read of PM1 control exits too and has no line
 *
 * "p." is a physical page of the AMD APM volumes 1-5 PDF (24593 Rev. 3.46). */
#ifndef HV_IP_SHUT_HOST_H
#define HV_IP_SHUT_HOST_H
#include "ip_shut_line.h"

/** HV:IP:LINK:WROTE. Behind the write and not before it: the output has windows, and what was judged
 * before one may be different behind it. An INIT in the output came behind the instruction then.
 * @param count of its kind, in IpHv. @param name the line up to the value of AT. */
static void ip_link_wrote(volatile long *count, const char *name, uint64_t at, uint32_t bytes, uint64_t value)
{
    const uint32_t n = (uint32_t)_InterlockedIncrement(count);
    if (!ip_gets_line(n) || ip_way_shut(&ip_hv->way, &ip_log)) return;
    if (bytes < 8) value &= (UINT64_C(1) << 8 * bytes) - 1;
    ip_field(name, at); ip_field(":BYTES=", bytes); ip_field(":VALUE=", value); ip_field(":N=", n); ip_out("\r\n");
}

/** A nested page fault at an address of ip_shut.h. A write to a closed range is lost, as one to a
 * hidden page of configuration space is. One to a visible bridge is made if no bus number changes.
 * @param why the answer for ip_exit_store(), written if this returns 1.
 * @return 0: the address is neither. */
static int ip_exit_shut_store(IpCpu *c, const char **why)
{
    const IpPciHide *h = &ip_hv->hide;
    const uint64_t where = ip_vmcb64(c->vmcb, 0x080), place = (where - h->memory) >> 12;
    IpMovStore store;
    if (ip_shut_by_memory(&h->shut, where)) {
        *why = ip_exit_pci_store(c);
        return 1;
    }
    const uint32_t *first = place < 0x10000 ? ip_shut_bridge(&h->shut, (uint32_t)place) : 0;
    if (!first) return 0;
    *why = ip_pci_bridge_store(c->vmcb, &c->bank, ip_mmcfg_read((where & ~UINT64_C(0xfff)) + IpShutBuses), *first, &store);
    if (*why) return 1;
    IP_WAY_WRITE(where, store.bytes, (uint32_t)store.value);
    ip_link_wrote(&ip_hv->wrote.memory, "HV:IP:LINK:WROTE=MEMORY:AT=", where, store.bytes, store.value);
    *why = ip_done(c, store.next);
    return 1;
}

/** The guest writes C001_0058h. */
static const char *ip_exit_link_base(IpCpu *c, uint64_t value, uint64_t next)
{
    const char *why = ip_shut_base_write(ip_hv->link_base, value);
    if (why) return why;
    ip_link_wrote(&ip_hv->wrote.base, "HV:IP:LINK:WROTE=BASE:AT=", 0xc0010058u, 8, value);
    return ip_done(c, next);
}

/** The guest has asked for sleep or for power-off, with all writes that this takes. First every other
 * processor has to be out of the guest, or one could still set a waking vector behind the look at it.
 * Without a vector the writes are made as they were asked for, with GIF = 1: the chipset may answer
 * SLP_EN by an SMI, which would be held back otherwise (p. 1015).
 *
 * A FACS is flushed before it is read, from the caches of all processors (p. 674). The guest may have
 * written it by a mapping of another memory type than the hypervisor's. */
__declspec(noreturn) static void ip_link_sleeps(IpCpu *c)
{
    IpHv *hv = ip_hv;
    const IpShutSleep *s = &hv->sleep;
    uint64_t end = ip_clock_deadline(&hv->clock, IP_WAIT_STATE);
    ip_others_stop(c);
    if (hv->cpus > 1)
        for (uint32_t i; (i = ip_shut_running(hv->smp, hv->cpus, c->index)) != hv->cpus;) {
            if (ip_clock_due(end)) ip_stop_for("LINK SLEEP WAIT", i);
            ip_let_in(c); /* not ip_breath(): the stop that it would obey is this processor's own */
            _mm_pause();
        }
    for (uint32_t i = 0; i < s->tables; ++i) {
        _mm_clflush((const void *)s->facs[i]);
        _mm_clflush((const void *)(s->facs[i] + 63));
        _mm_mfence();
        const char *why = ip_shut_wakes((const uint8_t *)s->facs[i]);
        if (why) ip_stop(why);
    }
    ip_field("HV:IP:LINK:OFF:CPU=", c->index); ip_field(":PM1=", (uint64_t)s->asked[0]);
    ip_field(":PM1B=", (uint64_t)s->asked[1]); ip_out("\r\n");
#if HV_FAULT_IP == 19
    ip_stop("LINK OFF SEEN");
#else
    ip_log_drain(&ip_log);
#if HV_IP_PACKETS
    ip_packets_last(c);
#endif
    ip_end_gates();
    end = ip_clock_deadline(&hv->clock, IP_RESET_WAIT);
    IP_RESET_GIF(1);
    for (uint32_t i = 0; i < s->blocks; ++i)
        IP_PCI_OUT((uint16_t)(s->asked[i] >> 32), (unsigned)(s->asked[i] >> 48 & 7), (uint32_t)s->asked[i]);
    while (!ip_clock_due(end)) _mm_pause();
    IP_RESET_GIF(0);
    ip_stop("LINK NOT OFF");
#endif
}

/** An access to the upper byte of PM1 control, which ip_shut_sleep_block() has found. */
static const char *ip_exit_pm1(IpCpu *c, uint64_t info1, uint32_t block)
{
    StockIoio io;
    uint64_t rax = ip_vmcb64(c->vmcb, 0x5f8);
    const char *why = stock_ioio_decode(info1, &io);
    if (why) return why;
    if (io.string) return "PORT STRING";
    switch (ip_shut_pm1(&ip_hv->sleep, block, &io, (uint32_t)rax)) {
    case IpShutSleeps: ip_link_sleeps(c);
    case IpShutKept: break;
    case IpShutCarry:
        if (io.in) {
            /* IN leaves the rest of RAX alone, but one of 4 bytes clears the upper half. */
            const uint64_t kept = io.bytes == 4 ? 0 : ~UINT64_C(0) << 8 * io.bytes;
            ip_vmcb_put64(c->vmcb, 0x5f8, (rax & kept) | IP_PCI_IN(io.port, io.bytes));
        } else {
            IP_PCI_OUT(io.port, io.bytes, (uint32_t)rax);
            ip_link_wrote(&ip_hv->wrote.pm1, "HV:IP:LINK:WROTE=PM1:AT=", io.port, io.bytes, rax);
        }
    }
    return ip_done(c, ip_vmcb64(c->vmcb, 0x080));
}
#endif
