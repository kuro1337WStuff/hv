/** @file What the look program (ip_look.c) says about a network controller: the bridges above
 * it, what else is behind them, and the size of its ranges. It decides nothing.
 *
 * Works on a list of the functions that ip_look_pci() saw. What a function says of itself is not
 * trusted: a way that does not fit ends with a name.
 *
 * "TI p." is a page of a bridge's data sheet, XIO2001, SCPS212J: header type 1 p. 42, bus
 * numbers p. 49, PCI Express capability p. 65, link status pp. 70-71. That a port of a board has
 * the registers at the same places is from memory: the PCI specifications are not at hand.
 * "UEFI p." is a physical page of UEFI 2.11.
 *
 * Pure. Host test: lab/tests/ip_look_net_test.c. */
#ifndef HV_IP_LOOK_NET_H
#define HV_IP_LOOK_NET_H
#include "ip_look.h"
#include "stock_smp_madt.h" /* stock_smp_le64 */

enum {
    IpNetFunctions = 512, /**< functions the list holds */
    IpNetWay = 8,         /**< bridges between a controller and its root bus */
    IpNetNames = 8,       /**< places that are named of what else is behind a bridge */
    IpNetRanges = 8       /**< descriptors that are read of one BAR */
};

typedef struct {
    uint32_t at;         /**< bus << 16 | device << 11 | function << 8 */
    uint32_t id;         /**< device ID << 16 | vendor ID */
    uint32_t class_code; /**< 08h: class, subclass, interface, revision */
    uint32_t buses;      /**< 18h: of a bridge primary, secondary, subordinate from bit 0 on */
    uint8_t header;      /**< bits 6:0 of the header type */
} IpNetFunction;
/** Zeroed before the walk. */
typedef struct {
    IpNetFunction f[IpNetFunctions];
    uint32_t count;
    uint32_t lost; /**< functions that found no room: then nothing is said about a way */
} IpNetList;

static inline void ip_net_note(IpNetList *l, const IpLookFunction *f)
{
    if (l->count == IpNetFunctions) { ++l->lost; return; }
    IpNetFunction *n = &l->f[l->count++];
    n->at = f->at;
    n->id = f->reg[0];
    n->class_code = f->reg[2];
    n->buses = f->reg[6];
    n->header = f->reg[3] >> 16 & 0x7f;
}
/** Class 02h, a network controller, with the header of a device. */
static inline int ip_net_is(const IpNetFunction *f) { return f->class_code >> 24 == 2 && !f->header; }

/** The bridges from a function up to its root bus, the nearest first.
 * @param way     receives their numbers in the list.
 * @param bridges how many; those that were found before a refusal too.
 * @return NULL: the last bus is one that no bridge names; "LIST CUT"; "TWO BRIDGES": two name one
 *         bus; "BUS NUMBERS": a bridge that is not above the bus it names, or does not hold it;
 *         "WAY TOO LONG". The bus number falls with each step, so the walk ends. */
static inline const char *ip_net_way(const IpNetList *l, uint32_t at, uint32_t way[IpNetWay], uint32_t *bridges)
{
    *bridges = 0;
    if (l->lost) return "LIST CUT";
    for (uint32_t bus = at >> 16; bus;) {
        uint32_t found = 0, which = 0;
        for (uint32_t i = 0; i < l->count; ++i)
            if (l->f[i].header == 1 && (l->f[i].buses >> 8 & 0xff) == bus) { ++found; which = i; }
        if (!found) return 0;
        if (found > 1) return "TWO BRIDGES";
        const IpNetFunction *b = &l->f[which];
        if (b->at >> 16 >= bus || (b->buses >> 16 & 0xff) < bus) return "BUS NUMBERS";
        if (*bridges == IpNetWay) return "WAY TOO LONG";
        way[(*bridges)++] = which;
        bus = b->at >> 16;
    }
    return 0;
}

/** What is behind a bridge of the way beside the controller and the bridges of the way itself.
 * Another function of the controller's own device counts.
 * @param names receives the numbers in the list of the first IpNetNames.
 * @return how many there are. */
static inline uint32_t ip_net_beside(const IpNetList *l, uint32_t bridge, uint32_t at, const uint32_t way[IpNetWay],
                                     uint32_t bridges, uint32_t names[IpNetNames])
{
    const uint32_t first = l->f[bridge].buses >> 8 & 0xff, last = l->f[bridge].buses >> 16 & 0xff;
    uint32_t count = 0;
    for (uint32_t i = 0; i < l->count; ++i) {
        const uint32_t bus = l->f[i].at >> 16;
        int own = l->f[i].at == at;
        for (uint32_t w = 0; w < bridges; ++w) own |= way[w] == i;
        if (own || bus < first || bus > last) continue;
        if (count < IpNetNames) names[count] = i;
        ++count;
    }
    return count;
}

/** The first bridge of the way, from the nearest on, behind which there is something else.
 * @param names, count as ip_net_beside() gives them for that bridge; `count` is 0 without one.
 * @return its place in `way`. `bridges`: none, and the controller is alone on its whole way up. */
static inline uint32_t ip_net_shared(const IpNetList *l, uint32_t at, const uint32_t way[IpNetWay], uint32_t bridges,
                                     uint32_t names[IpNetNames], uint32_t *count)
{
    *count = 0;
    for (uint32_t i = 0; i < bridges; ++i)
        if ((*count = ip_net_beside(l, way[i], at, way, bridges, names)) != 0) return i;
    return bridges;
}

/** The functions of the device at `at`, bit n for function n: a port that is function 0 of
 * several cannot be hidden by itself. */
static inline uint32_t ip_net_siblings(const IpNetList *l, uint32_t at)
{
    uint32_t mask = 0;
    for (uint32_t i = 0; i < l->count; ++i)
        if ((l->f[i].at ^ at) >> 11 == 0) mask |= 1u << (l->f[i].at >> 8 & 7);
    return mask;
}

typedef struct {
    uint32_t there; /**< 0: no PCI Express capability, and the rest is zero */
    uint32_t type;  /**< device/port type: 7 is a bridge to PCI (TI p. 65); from memory: 0 endpoint,
                     *   4 root port, 5 and 6 switch */
    uint32_t speed, width, active; /**< link status bits 3:0, 9:4 and 13 */
} IpNetExpress;
/** @param capability where capability 10h starts, 0 for none (ip_pci_capability()). One so near the
 *                   end that its link status is outside the 256 bytes counts as none. */
static inline IpNetExpress ip_net_express(IpPciRead read, void *ctx, uint32_t at, uint32_t capability)
{
    IpNetExpress e = {0, 0, 0, 0, 0};
    if (capability < 0x40 || capability > 0xec) return e;
    const uint32_t head = read(ctx, at | capability), link = read(ctx, at | (capability + 0x10)) >> 16;
    e.there = 1;
    e.type = head >> 20 & 15;
    e.speed = link & 15;
    e.width = link >> 4 & 0x3f;
    e.active = link >> 13 & 1;
    return e;
}

typedef struct { uint64_t base, bytes; uint8_t kind; /**< 0 memory, 1 I/O ports, 2 buses */ } IpNetRange;
/** The list that EFI_PCI_IO_PROTOCOL.GetBarAttributes() gives: address space descriptors of 46
 * bytes, then an end tag, 79h (UEFI p. 734). Its size is not told, so each descriptor is read
 * only after the one before was whole, and IpNetRanges of them at most.
 * @param count how many were written, also with a refusal.
 * @return NULL; "NO LIST"; "BAR DESCRIPTOR": something else stands there; "BAR LIST CUT". */
static inline const char *ip_net_ranges(const uint8_t *d, IpNetRange range[IpNetRanges], uint32_t *count)
{
    *count = 0;
    if (!d) return "NO LIST";
    for (;; d += 46) {
        if (d[0] == 0x79) return 0;
        if (d[0] != 0x8a || d[1] != 0x2b || d[2] || d[3] > 2) return "BAR DESCRIPTOR";
        if (*count == IpNetRanges) return "BAR LIST CUT";
        IpNetRange *r = &range[(*count)++];
        r->kind = d[3];
        r->base = stock_smp_le64(d + 0x0e);
        r->bytes = stock_smp_le64(d + 0x26);
    }
}
#endif
