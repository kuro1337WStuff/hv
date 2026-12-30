/** @file The rings of a network port for host tests of firmware/ip_link_port.h and of the drivers below it, on pages where
 * each access of the code under test is seen, and a device that writes there in between. That code needs no hook for it.
 *
 * Between ring_watch() and ring_rest() nobody may touch the pages. An access ends in an exception. Its handler notes
 * the place, opens the pages, and lets the processor carry out that one instruction with the trap flag set. Behind it
 * the device has its turn, and the pages are closed again. So the device can act between any two accesses, and a run is
 * the same each time.
 *
 * An instruction that reads and writes counts as a write. Of one that moves several bytes the first place is noted.
 *
 * In the tests of the link page 0 is a place of the receive ring, page 1 one of the send ring. In those of a driver page 0
 * holds the descriptors. */
#ifndef IP_LINK_RING_H
#define IP_LINK_RING_H
#include <stdint.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

enum { RingPage = 0x1000, RingBytes = 2 * RingPage };
static uint8_t *ring_;
static struct {
    void (*device)(void);       /**< its turn, behind each access */
    uint32_t accesses, at;      /**< so far; the place of the last one */
    uint32_t read[RingBytes];   /**< how often each byte was read */
    uint32_t wrote[RingBytes];  /**< and written */
    uint8_t first[RingBytes];   /**< what its first read has found */
    int on, stepping;
} watch;

static inline void ring_right(DWORD right)
{
    DWORD old;
    if (!VirtualProtect(ring_, RingBytes, right, &old)) ExitProcess(3);
}
static LONG CALLBACK ring_seen(EXCEPTION_POINTERS *e)
{
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && watch.on && !watch.stepping) {
        const uint64_t at = r->ExceptionInformation[1] - (uint64_t)(uintptr_t)ring_;
        if (at >= RingBytes) return EXCEPTION_CONTINUE_SEARCH;
        ring_right(PAGE_READWRITE);
        watch.at = (uint32_t)at;
        ++watch.accesses;
        if (r->ExceptionInformation[0]) ++watch.wrote[at];
        else if (!watch.read[at]++) watch.first[at] = ring_[at];
        watch.stepping = 1;
        e->ContextRecord->EFlags |= 0x100;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (r->ExceptionCode == EXCEPTION_SINGLE_STEP && watch.stepping) {
        watch.stepping = 0;
        watch.device();
        ring_right(PAGE_NOACCESS);
        e->ContextRecord->EFlags &= ~0x100u;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
/** Once, before the others.
 * @param pages RingBytes on a page boundary that the code under test uses; NULL: new ones. */
static inline void ring_new(void *pages)
{
    ring_ = pages ? pages : VirtualAlloc(0, RingBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!ring_ || !AddVectoredExceptionHandler(1, ring_seen)) ExitProcess(3);
}
static inline void ring_watch(void (*device)(void))
{
    memset(&watch, 0, sizeof watch);
    watch.device = device;
    watch.on = 1;
    ring_right(PAGE_NOACCESS);
}
static inline void ring_rest(void)
{
    ring_right(PAGE_READWRITE);
    watch.on = 0;
}
/** For the chip of the test, which is called while the pages are watched: its accesses are its own. */
static inline void ring_open(void) { if (watch.on) ring_right(PAGE_READWRITE); }
static inline void ring_shut(void) { if (watch.on) ring_right(PAGE_NOACCESS); }
#endif
