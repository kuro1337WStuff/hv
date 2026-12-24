/** @file From a linear address of the guest to its physical one, so that the hypervisor can read a
 * few words there. It is for a record that says what was on the stack: whatever is unusual ends the
 * walk, and the record has no words.
 *
 * Long mode with four levels only (pp. 604-615). Every table and the page itself have to be WB
 * memory for the guest and for the MTRRs: the hypervisor reads them as WB, and memory that is WB
 * for one and uncached for the other is not coherent. Accessed bits are not set.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Pure: the caller reads the entries. Host test: lab/tests/ip_walk_test.c. */
#ifndef HV_IP_WALK_H
#define HV_IP_WALK_H
#include "ip_exit.h"
#include "ip_map.h"

#define IP_WALK_BASE UINT64_C(0x000ffffffffff000) /**< bits 51:12 (pp. 604, 609, 612) */

typedef struct {
    uint64_t linear;
    uint64_t at;     /**< physical, as the guest sees it: of the table; behind IpWalkDone of the byte */
    unsigned shift;  /**< an entry of the table covers 1 << shift bytes */
    uint8_t user;    /**< the access is one at CPL 3 */
} IpWalk;
typedef enum { IpWalkNo, IpWalkOn, IpWalkDone } IpWalkStep;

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

/** @return 0: not long mode, five levels (CR4.LA57, p. 513), an address that is not canonical, or a
 *          root that is not WB. CR3 bits 4:3 are PCD and PWT unless CR4.PCIDE is set (pp. 509, 605). */
static inline int ip_walk_begin(const uint8_t *vmcb, uint64_t linear, IpWalk *w)
{
    const uint64_t cr3 = ip_vmcb64(vmcb, 0x550), cr4 = ip_vmcb64(vmcb, 0x548);
    if (!(ip_vmcb32(vmcb, 0x4d0) >> 10 & 1) || (cr4 >> 12 & 1) || (linear + (UINT64_C(1) << 47)) >> 48) return 0;
    if (!ip_walk_wb(vmcb, cr4 >> 17 & 1 ? 0 : (unsigned)(cr3 >> 3) & 3)) return 0;
    w->linear = linear;
    w->at = cr3 & IP_WALK_BASE;
    w->shift = 39;
    w->user = vmcb[0x4cb] == 3;
    return 1;
}
/** Physical address of the entry that the next step needs. */
static inline uint64_t ip_walk_slot(const IpWalk *w) { return w->at + (w->linear >> w->shift & 511) * 8; }

/** @param entry what is at ip_walk_slot().
 * @return IpWalkNo: not present, not for CPL 3 where the access is one (bit 2), not WB, or a bit is
 *         set that must be 0: PS (bit 7) in the highest table (p. 612), and in a large leaf the bits
 *         between PAT and its address (p. 613). */
static inline IpWalkStep ip_walk_step(const uint8_t *vmcb, IpWalk *w, uint64_t entry)
{
    const int leaf = w->shift == 12 || (entry >> 7 & 1);
    const uint64_t span = (UINT64_C(1) << w->shift) - 1;
    /* The PAT bit is bit 7 of a 4 KiB leaf, bit 12 of a larger one, and 0 above (p. 692). */
    const unsigned high = leaf ? (unsigned)(entry >> (w->shift == 12 ? 7 : 12)) & 1 : 0;
    if (!(entry & 1) || (w->user && !(entry >> 2 & 1)) || (leaf && w->shift == 39)) return IpWalkNo;
    if (!ip_walk_wb(vmcb, high << 2 | ((unsigned)(entry >> 3) & 3))) return IpWalkNo;
    if (!leaf) {
        w->at = entry & IP_WALK_BASE;
        w->shift -= 9;
        return IpWalkOn;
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
