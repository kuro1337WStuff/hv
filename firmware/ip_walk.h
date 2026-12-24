/** @file From a linear address of the guest to its physical one, so that the hypervisor can read
 * there: the words on the stack for a record, and the memory that an order asks for.
 *
 * The tables are those of the mode that the guest is in: none, 32-bit entries, PAE, or long mode
 * with four or five levels (pp. 593-615). Nothing is written: accessed and dirty bits stay as they
 * are, so the guest cannot see that somebody has looked. "Not present" is an answer of its own
 * (IpWalkAbsent), for a page that Windows has paged out is no fault of anybody.
 *
 * Every table and the page itself have to be WB memory for the guest and for the MTRRs: the
 * hypervisor reads them as WB, and memory that is WB for one and uncached for the other is not
 * coherent.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Pure: the caller reads the entries. Host test: lab/tests/ip_walk_test.c. */
#ifndef HV_IP_WALK_H
#define HV_IP_WALK_H
#include "ip_exit.h"
#include "ip_map.h"

#define IP_WALK_BASE UINT64_C(0x000ffffffffff000) /**< bits 51:12 (pp. 604, 609, 612) */

typedef enum {
    IpWalkShort, /**< 32-bit entries, two levels (pp. 596-599) */
    IpWalkPae,   /**< 64-bit entries, three levels, the first with four of them (pp. 600-603) */
    IpWalkLong   /**< four or five levels (pp. 604-615) */
} IpWalkMode;
typedef struct {
    uint64_t linear;
    uint64_t at;     /**< physical, as the guest sees it: of the table; behind IpWalkDone of the byte */
    unsigned shift;  /**< an entry of the table covers 1 << shift bytes */
    uint8_t mode;    /**< IpWalkMode */
    uint8_t large;   /**< bit 7 of an entry can make it a leaf: without PAE with CR4.PSE only (p. 598) */
    uint8_t user;    /**< the access is one at CPL 3 */
} IpWalk;
typedef enum {
    IpWalkNo,        /**< not to be read by this way: see ip_walk_from() and ip_walk_step() */
    IpWalkAbsent,    /**< an entry is not present */
    IpWalkOn,        /**< the entry at ip_walk_slot() is next */
    IpWalkDone
} IpWalkStep;

/** Is this selection of the guest's PAT (p. 693) WB? */
static inline int ip_walk_wb(const uint8_t *vmcb, unsigned index)
{
    return (ip_vmcb64(vmcb, 0x668) >> 8 * index & 7) == StockMtrrWb;
}

/** Where the stack of the guest is. Outside 64-bit code SS has a base, and without SS.B (attribute
 * bit 10 at 422h) only SP counts. */
static inline uint64_t ip_walk_stack(const uint8_t *vmcb)
{
    const uint64_t rsp = ip_vmcb64(vmcb, 0x5d8);
    if ((ip_vmcb32(vmcb, 0x4d0) >> 10 & 1) && (ip_vmcb32(vmcb, 0x410) >> 25 & 1)) return rsp;
    return (uint32_t)(ip_vmcb64(vmcb, 0x428) + (ip_vmcb32(vmcb, 0x420) >> 26 & 1 ? (uint32_t)rsp : (uint16_t)rsp));
}

/** Begin a walk in the mode that `vmcb` is in, which are CR0.PG (p. 593), CR4.PSE, PAE, LA57 and
 * PCIDE (pp. 510, 513, 594) and EFER.LMA. CR4.LA57 counts in long mode only (p. 604).
 * @param cr3  of the process: that of `vmcb`, or another one of the same system.
 * @param user 1: end where code at CPL 3 could not read.
 * @return IpWalkOn; IpWalkDone without paging; IpWalkNo: an address that is not canonical, or a root
 *         that is not WB. CR3 bits 4:3 are PCD and PWT (pp. 509, 596) unless CR4.PCIDE is set
 *         (p. 605). */
static inline IpWalkStep ip_walk_from(const uint8_t *vmcb, uint64_t cr3, int user, uint64_t linear, IpWalk *w)
{
    const uint64_t cr4 = ip_vmcb64(vmcb, 0x548);
    const int is_long = ip_vmcb32(vmcb, 0x4d0) >> 10 & 1;
    w->linear = is_long ? linear : (uint32_t)linear;
    w->at = w->linear;
    w->shift = 12;
    w->user = (uint8_t)user;
    w->large = 1;
    w->mode = IpWalkLong;
    if (!(ip_vmcb64(vmcb, 0x558) >> 31 & 1)) return IpWalkDone;
    if (is_long) {
        w->shift = cr4 >> 12 & 1 ? 48 : 39;
        if ((linear + (UINT64_C(1) << (w->shift + 8))) >> (w->shift + 9)) return IpWalkNo;
        w->at = cr3 & IP_WALK_BASE;
    } else if (cr4 >> 5 & 1) {
        w->mode = IpWalkPae;
        w->shift = 30;
        w->at = cr3 & 0xffffffe0u;
    } else {
        w->mode = IpWalkShort;
        w->shift = 22;
        w->large = cr4 >> 4 & 1;
        w->at = cr3 & 0xfffff000u;
    }
    return ip_walk_wb(vmcb, is_long && (cr4 >> 17 & 1) ? 0 : (unsigned)(cr3 >> 3) & 3) ? IpWalkOn : IpWalkNo;
}
/** A walk for the code that runs in `vmcb`. */
static inline IpWalkStep ip_walk_begin(const uint8_t *vmcb, uint64_t linear, IpWalk *w)
{
    return ip_walk_from(vmcb, ip_vmcb64(vmcb, 0x550), vmcb[0x4cb] == 3, linear, w);
}
/** Physical address of the entry that the next step needs. In PAE mode the first table has the four
 * entries that bits 31:30 of an address can name. */
static inline uint64_t ip_walk_slot(const IpWalk *w)
{
    return w->mode == IpWalkShort ? w->at + (w->linear >> w->shift & 1023) * 4 : w->at + (w->linear >> w->shift & 511) * 8;
}

/** @param word the eight bytes at ip_walk_slot() with bits 2:0 clear. An entry of four bytes is one
 *              half of them.
 * @return IpWalkNo: not for CPL 3 where the access is one (bit 2), not WB, or a bit is set that must
 *         be 0: bits 8:7 in a table above those of 1 GiB leaves (pp. 608, 612, 616); in a large leaf
 *         the bits between PAT and its address (pp. 603, 613), without PAE bit 21 (p. 599); in PAE mode
 *         bits 62:52, and in its first table also 63, 8:5 and 2:1 (p. 601); NX while EFER.NXE is 0
 *         (p. 620). */
static inline IpWalkStep ip_walk_step(const uint8_t *vmcb, IpWalk *w, uint64_t word)
{
    const int is_short = w->mode == IpWalkShort, first_pae = w->mode == IpWalkPae && w->shift == 30;
    const uint64_t entry = is_short ? (uint32_t)(word >> 8 * (ip_walk_slot(w) & 4)) : word;
    const int leaf = w->shift == 12 || (!first_pae && w->large && (entry >> 7 & 1));
    const uint64_t span = (UINT64_C(1) << w->shift) - 1;
    /* The PAT bit is bit 7 of a 4 KiB leaf, bit 12 of a larger one, and 0 above (p. 692). */
    const unsigned high = leaf ? (unsigned)(entry >> (w->shift == 12 ? 7 : 12)) & 1 : 0;
    if (!(entry & 1)) return IpWalkAbsent;
    if (w->mode == IpWalkPae && (entry & (first_pae ? UINT64_C(0xfff00000000001e6) : UINT64_C(0x7ff0000000000000)))) return IpWalkNo;
    if ((w->shift > 30 && (entry & 0x180)) || (entry >> 63 && !(ip_vmcb32(vmcb, 0x4d0) >> 11 & 1))) return IpWalkNo;
    if (w->user && !first_pae && !(entry >> 2 & 1)) return IpWalkNo;
    if (!ip_walk_wb(vmcb, high << 2 | ((unsigned)(entry >> 3) & 3))) return IpWalkNo;
    if (!leaf) {
        w->at = entry & IP_WALK_BASE;
        w->shift = is_short ? 12 : w->shift - 9;
        return IpWalkOn;
    }
    if (is_short && w->shift == 22) {
        if (entry >> 21 & 1) return IpWalkNo;
        w->at = (entry >> 13 & 0xff) << 32 | (entry & 0xffc00000u) | (w->linear & span); /* p. 599 */
        return IpWalkDone;
    }
    if (entry & span & ~UINT64_C(0x1fff)) return IpWalkNo;
    w->at = (entry & IP_WALK_BASE & ~span) | (w->linear & span);
    return IpWalkDone;
}

/** May the hypervisor read this page of the guest? It must be where the guest sees it: not one of
 * the hypervisor's or of a hidden device, which show another page. And WB by the MTRRs, in no IORR
 * and not in SMM memory, where a read is not one of memory.
 * @param page physical address, a multiple of 4 KiB. */
static inline int ip_walk_plain(const IpMap *map, const IpMapCpu *cpu, uint64_t page)
{
    UINT64 to;
    if (page >= map->reach || !ip_map_target(map, page, 12, &to) || to != page) return 0;
    /* Bit 40 says memory by SYSCFG and TOP_MEM. It is not asked for: a machine can leave
     * MtrrVarDramEn clear, and the hypervisor's own block is judged by the MTRRs alone as well. */
    return (ip_map_type(cpu, page) & ~(UINT64_C(1) << 40)) == StockMtrrWb;
}
#endif
