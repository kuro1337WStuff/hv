/** @file The smallest driver that makes a device write into memory: one NVMe controller, one command, by polling.
 * For a fixture that has to show what a device's write (DMA) does. Included by ip_fixture_track.c only, behind
 * ip_fixture_blocks.h.
 *
 * Identify Controller returns 4096 bytes about the controller itself, the same ones each time. It names no
 * namespace, and nothing of the medium is read or written. One command is outstanding at a time, and there are no
 * queues for I/O.
 *
 * The controller may still be in use when it comes here, as the firmware's driver need not have stopped it. So it is
 * reset first, which takes the firmware's queues away from it, and it is left disabled and without bus mastering.
 * Its interrupts by pin are switched off. One by message, if the firmware has left that on, would be a FIXTURE TRAP.
 *
 * Every wait has an end by the clock and a name. Physical pages: "2.0e" is the NVM Express Base Specification 2.0e of
 * July 29th, 2024; "1.0e" is NVM Express 1.0e of January 23, 2013, for what the newer one leaves to the
 * specification of the PCIe transport. Host test with a model of a controller:
 * lab/tests/ip_fixture_track_run_test.c. */
#ifndef HV_IP_FIXTURE_NVME_H
#define HV_IP_FIXTURE_NVME_H
#include <stdint.h>
#include <intrin.h>
#include "ip_fixture_blocks.h"

/* Registers have to be read and written in their own width (1.0e, p. 32). Macros, so that a host test can be the
 * controller. */
#ifndef NV_READ32
#define NV_READ32(n, at) (*(const volatile uint32_t *)((n)->registers + (at)))
#define NV_READ64(n, at) (*(const volatile uint64_t *)((n)->registers + (at)))
#define NV_WRITE32(n, at, value) ((void)(*(volatile uint32_t *)((n)->registers + (at)) = (value)))
#define NV_WRITE64(n, at, value) ((void)(*(volatile uint64_t *)((n)->registers + (at)) = (value)))
#endif

enum {
    NvCapabilities = 0,    /**< 2.0e, pp. 60-62 */
    NvVersion = 8,         /**< p. 63 */
    NvConfiguration = 0x14, /**< pp. 65-68 */
    NvStatus = 0x1c,       /**< pp. 68-70 */
    NvSizes = 0x24,        /**< of both queues, less one (pp. 70-71) */
    NvSubmission = 0x28,   /**< where they are (p. 71) */
    NvCompletion = 0x30,
    NvDoorbells = 0x1000,  /**< 1.0e, pp. 38-39 */
    NvPages = 2,           /**< of registers that are used here: one of them has the doorbells */
    NvEntries = 16,        /**< of each queue: two at least (2.0e, pp. 70-71) */
    NvCommandMs = 5000
};
#define NV_NOWHERE 0xffffffffu /* no place: an enum constant would be signed */

typedef struct {
    uint64_t registers;              /**< where the caller has mapped them */
    uint64_t submission, completion; /**< a page each */
    uint64_t patience;               /**< for CSTS.RDY, in units of the clock */
    uint32_t place, stride;          /**< bus, device and function; from one doorbell to the next */
    uint32_t tail, head, phase;
} NvController;

/** A dword of the configuration space, through CF8h and CFCh. */
static uint32_t nv_pci(uint32_t place, uint32_t offset)
{
    __outdword(0xcf8, 0x80000000u | place << 8 | offset);
    return __indword(0xcfc);
}
/** The first controller: class code 010802h (1.0e, p. 18). @return its place, or NV_NOWHERE. */
static uint32_t nv_find(void)
{
    for (uint32_t place = 0; place < 0x10000; ++place) {
        const int first = !(place & 7);
        if (nv_pci(place, 0) != 0xffffffffu) {
            if (nv_pci(place, 8) >> 8 == 0x010802) return place;
            if (!first || nv_pci(place, 0xc) >> 23 & 1) continue; /* it has more functions */
        } else if (!first) continue;
        place |= 7;
    }
    return NV_NOWHERE;
}
/** The physical address of its registers: BAR0, and BAR1 if it is one of 64 bits (1.0e, p. 18). 0: it has none. */
static uint64_t nv_registers(uint32_t place)
{
    const uint32_t low = nv_pci(place, 0x10);
    if (low & 1) return 0;
    return (low & ~0xfffu) | ((low >> 1 & 3) == 2 ? (uint64_t)nv_pci(place, 0x14) << 32 : 0);
}

/** Wait for CSTS.RDY. */
static int nv_ready(const NvController *n, uint32_t want)
{
    for (const uint64_t begin = ask(IpAskClock); (NV_READ32(n, NvStatus) & 1) != want; wait_us(100))
        if (ask(IpAskClock) - begin > n->patience) return 0;
    return 1;
}
/** Take the controller over: the order is that of 2.0e, pp. 124-125.
 * @param registers its first NvPages pages, mapped as UC.
 * @param queues    two pages whose linear address is the physical one.
 * @return NULL or the name of a stop. */
static const char *nv_start(NvController *n, uint32_t place, uint64_t registers, uint64_t queues)
{
    /* Its registers answer, and it has no INTx (1.0e, p. 17). The upper half is the status, where a 0 changes
     * nothing. If it may not write to memory now, it may only behind the reset: until then its queues are those of
     * the firmware. */
    const uint32_t command = (nv_pci(place, 4) & 0xffff) | 0x402;
    __outdword(0xcfc, command);
    n->place = place;
    n->registers = registers;
    n->submission = queues;
    n->completion = queues + 0x1000;
    n->tail = n->head = 0;
    n->phase = 1; /* of the first round (2.0e, p. 118) */
    const uint64_t can = NV_READ64(n, NvCapabilities);
    n->stride = 4u << (can >> 32 & 15);
    /* CAP.TO has units of 500 ms, up to FFh. A controller that may need longer says so in CRTO only (2.0e, p. 62), and
     * ends here as NOT READY if it does. */
    n->patience = ms(500 * ((can >> 24 & 0xff) + 1));
    if (can >> 48 & 15) return "NVME PAGE SIZE"; /* it cannot have pages of 4 KiB */
    if (n->stride >= 0x1000) return "NVME STRIDE";
    /* To clear EN while RDY is 0 has undefined results, and so has to set it while RDY is 1 (2.0e, p. 68). */
    const uint32_t was = NV_READ32(n, NvConfiguration);
    if (was & 1) {
        if (!nv_ready(n, 1)) return "NVME NOT READY";
        NV_WRITE32(n, NvConfiguration, was & ~1u);
    }
    if (!nv_ready(n, 0)) return "NVME NOT READY";
    __outdword(0xcfc, (nv_pci(place, 4) & 0xffff) | 4);
    __stosq((unsigned long long *)queues, 0, 0x2000 / 8);
    NV_WRITE32(n, NvSizes, (NvEntries - 1) | (NvEntries - 1) << 16);
    NV_WRITE64(n, NvSubmission, n->submission);
    NV_WRITE64(n, NvCompletion, n->completion);
    /* Pages of 4 KiB, round robin, and the command sets that it names. */
    const uint32_t set = (can >> 44 & 1 ? 7u : can >> 43 & 1 ? 6u : 0u) << 4;
    NV_WRITE32(n, NvConfiguration, set);
    NV_WRITE32(n, NvConfiguration, set | 1);
    return nv_ready(n, 1) ? 0 : "NVME NOT READY";
}
/** Have the controller write what it says of itself: Identify with CNS = 01h (2.0e, pp. 259-260). When its entry in
 * the completion queue is seen, the command has been executed (1.0e, p. 105).
 *
 * No fence. A store to the queue is seen before the one to the doorbell, and a load of the data comes behind that
 * of the entry: rules g and a of table 7-4 (24593 Rev. 3.46, physical p. 665).
 * @param first  where the data begin, on a multiple of 4 (2.0e, p. 147).
 * @param second the page for those that `first` leaves no room for: from its beginning (p. 148).
 * @return NULL or the name of a stop. */
static const char *nv_identify(NvController *n, uint64_t first, uint64_t second)
{
    volatile uint32_t *to = (volatile uint32_t *)(n->submission + 64 * (uint64_t)n->tail);
    const volatile uint32_t *from = (const volatile uint32_t *)(n->completion + 16 * (uint64_t)n->head);
    const uint32_t id = n->tail;
    for (unsigned i = 0; i < 16; ++i) to[i] = 0;
    to[0] = 0x06 | id << 16; /* 2.0e, p. 105 */
    to[6] = (uint32_t)first;  /* p. 107 */
    to[7] = (uint32_t)(first >> 32);
    to[8] = (uint32_t)second;
    to[9] = (uint32_t)(second >> 32);
    to[10] = 1;
    n->tail = (n->tail + 1) % NvEntries;
    NV_WRITE32(n, NvDoorbells, n->tail);
    for (const uint64_t begin = ask(IpAskClock); (from[3] >> 16 & 1) != n->phase; _mm_pause())
        if (ask(IpAskClock) - begin > ms(NvCommandMs)) return "NVME NO ANSWER";
    const uint32_t end = from[3]; /* status, phase, identifier (p. 109) */
    if ((end & 0xffff) != id || end >> 17) return "NVME COMMAND";
    if (++n->head == NvEntries) {
        n->head = 0;
        n->phase ^= 1;
    }
    NV_WRITE32(n, NvDoorbells + n->stride, n->head);
    return 0;
}
/** Its queues are no longer read or written behind that. @return as nv_start(). */
static const char *nv_stop(NvController *n)
{
    NV_WRITE32(n, NvConfiguration, NV_READ32(n, NvConfiguration) & ~1u);
    if (!nv_ready(n, 0)) return "NVME NOT READY";
    const uint32_t command = nv_pci(n->place, 4) & 0xfffb;
    __outdword(0xcfc, command);
    return 0;
}
#endif
