/** @file May a line about a guest's write go to the log now? For ip_shut_host.h, whose lines come right
 * behind a write that the guest has made to a visible bridge.
 *
 * It is not in ip_pci_way.h, which images without HV_IP_LINK include too: a function there that nobody
 * calls has changed the bytes of their images.
 *
 * Host test: lab/tests/ip_pci_way_test.c. */
#ifndef HV_IP_SHUT_LINE_H
#define HV_IP_SHUT_LINE_H
#include "ip_pci_way.h"

/** Would a line now have to open the way to the log's card first? A write that closes the way must not be
 * undone by the line that reports it. */
static inline int ip_way_shut(const IpPciWay *w, const IpLog *log)
{
    return w->on && (log->gone || IP_LOG_IN((uint16_t)(w->base + IpUartLsr)) == 0xff);
}
#endif
