#ifndef HV_AMD_VI_PT_H
#define HV_AMD_VI_PT_H

/** @file
 * AMD-Vi version 1 ("host") I/O page tables: a map/unmap builder that
 * refuses to hand a device memory it must not reach.
 * AMD I/O Virtualization Technology (IOMMU) Specification, 48882 rev 3.11,
 * section 2.2.3 (pages 79-86): Table 15 for the level/index layout, Figures
 * 8-10 and Tables 16-18 for the entry formats.
 *
 * Address domains. A device virtual address (DVA, the specification's
 * "GPA" for an untranslated request) is what the device puts on the bus; a
 * system physical address (SPA) is host-physical memory. A table of level
 * L is indexed by DVA bits (12+9L-1):(12+9(L-1)); the tree built here has
 * every level from the root down to 1 (no level skipping), 4 Kbyte leaf
 * pages only (Next Level 000b; no 7h page-size encoding), and a root whose
 * level is the Device Table entry's Mode.
 *
 * What a map request can never do, whatever the caller asks:
 *  - target a hypervisor-private frame, or a frame of this tree itself;
 *  - target a frame an IVMD block marks IR=IW=0 for the device (section
 *    5.2.2.2, page 308);
 *  - target a frame of an IVMD block with a permission the block's IR/IW
 *    flags do not grant, at any DVA (Table 113, page 309: the flags apply
 *    to the memory block whether or not Unity is set);
 *  - reach the memory of an IVMD block that requires a unity mapping other
 *    than by the identity with the block's permissions: not at that DVA
 *    with another target, not from another DVA, and not removed. Table 113
 *    says of Unity: "virtual addresses must be the same value as physical
 *    addresses"; refusing a second DVA for that memory is this file's
 *    reading of that sentence, on the strict side;
 *  - use, as DVA or as SPA, the MSI window FEE0_0000h-FEEF_FFFFh (a DMA
 *    there is an interrupt message, sections 2.1.4.2 and 2.2.9) or the
 *    HyperTransport special range FD_0000_0000h-FF_FFFF_FFFFh (section
 *    2.1.2, Table 3; a translation must not result in a special address).
 * The HyperTransport range is refused even where EFR2[HTRangeIgnore]
 * (MMIO 01A0h bit 11) would allow it to be ordinary memory.
 *
 * Server-model note, erratum 1155 (Revision Guides 58251 and 58730 for
 * Family 1Ah models 00h-1Fh, page 17; also Family 19h 56683/57095/57926):
 * with the IOMMU in pass-through mode, DMA using addresses in
 * FD_0000_0000h-FD_FFFF_FFFFh is target aborted; the workaround is to mark
 * that range reserved; no fix is planned. That range lies inside the
 * HyperTransport range refused above (asserted below), so no map built here
 * can depend on it. The guest's memory map must still mark it reserved;
 * that is outside this file. Applicability to client models is not stated
 * by those guides.
 *
 * The rules are fixed before the first mapping. A policy is built first
 * (amd_vi_pt_policy_*), amd_vi_pt_init copies it into the tree and seals
 * the caller's object, and from then on no function of this file changes
 * the rules a tree was created with: adding to a sealed policy is refused
 * with POLICY_SEALED, and map and unmap consult only the tree's own copy,
 * which has a type of its own (AmdViPtRules) so that it is not handed to
 * a policy function by mistake. A rule that arrives late therefore cannot
 * leave an earlier translation in place that it would have refused; it
 * needs a new policy and a new tree. Code that writes the fields of an
 * AmdViPt directly, or passes its rules on through an untyped pointer, is
 * outside what this file can promise.
 *
 * Requests are validated in full before the first entry is written; a
 * refused request changes nothing. Nothing here touches an IOMMU register
 * or issues an invalidation; see amd_vi_enable.h for what must follow a
 * change once the IOMMU is enabled.
 *
 * Freestanding: <stddef.h>/<stdint.h> only, no library calls.
 */
#include <stddef.h>
#include <stdint.h>
#include "amd_vi_ivrs.h"

enum {
    AMD_VI_PT_PAGE_BYTES = 4096,
    AMD_VI_PT_ENTRIES = 512,
    AMD_VI_PT_POLICY_MAX_SPANS = 48   /**< bound of one policy, not a spec limit */
};

/* Page table entry fields, Figures 9 and 10. */
#define AMD_VI_PTE_PR          (UINT64_C(1) << 0)
#define AMD_VI_PTE_NEXT_SHIFT  9                              /* Next Level, bits 11:9 */
#define AMD_VI_PTE_ADDR_MASK   UINT64_C(0x000ffffffffff000)   /* bits 51:12 */
#define AMD_VI_PTE_IR          (UINT64_C(1) << 61)
#define AMD_VI_PTE_IW          (UINT64_C(1) << 62)

/* Inclusive bounds of the address ranges no mapping may touch. */
#define AMD_VI_MSI_HOLE_FIRST  UINT64_C(0x00000000fee00000)
#define AMD_VI_MSI_HOLE_LAST   UINT64_C(0x00000000feefffff)
#define AMD_VI_HT_HOLE_FIRST   UINT64_C(0x000000fd00000000)
#define AMD_VI_HT_HOLE_LAST    UINT64_C(0x000000ffffffffff)
/* Erratum 1155 reserved range; see the file comment. */
#define AMD_VI_ERRATUM_1155_FIRST UINT64_C(0x000000fd00000000)
#define AMD_VI_ERRATUM_1155_LAST  UINT64_C(0x000000fdffffffff)
_Static_assert(AMD_VI_ERRATUM_1155_FIRST >= AMD_VI_HT_HOLE_FIRST && AMD_VI_ERRATUM_1155_LAST <= AMD_VI_HT_HOLE_LAST,
               "erratum 1155 range must stay inside the refused HyperTransport range");

/** Leaf permissions; a mapping has at least one. */
enum { AMD_VI_PERM_READ = 1, AMD_VI_PERM_WRITE = 2 };

/** Why a request was refused. AMD_VI_PT_OK is the only accepting value. */
typedef enum {
    AMD_VI_PT_OK = 0,
    AMD_VI_PT_NULL_ARGUMENT,
    AMD_VI_PT_LEVEL,           /**< root level outside 1..max, or max outside 4..6 */
    AMD_VI_PT_POOL,            /**< pool empty, not 4K aligned, wrapping, or beyond the address width */
    AMD_VI_PT_ADDRESS_WIDTH,   /**< physical address width outside 13..52 */
    AMD_VI_PT_PERMISSION,      /**< permissions not READ, WRITE or both */
    AMD_VI_PT_EMPTY,           /**< zero length */
    AMD_VI_PT_ALIGNMENT,       /**< address or length not a multiple of 4K */
    AMD_VI_PT_OVERFLOW,        /**< address + length wraps */
    AMD_VI_PT_DVA_RANGE,       /**< DVA beyond what the root level translates */
    AMD_VI_PT_SPA_RANGE,       /**< SPA beyond the physical address width */
    AMD_VI_PT_MSI_HOLE,        /**< DVA or SPA in FEE0_0000h-FEEF_FFFFh */
    AMD_VI_PT_HT_HOLE,         /**< DVA or SPA in FD_0000_0000h-FF_FFFF_FFFFh */
    AMD_VI_PT_TABLE_FRAME,     /**< SPA is a frame of this page table pool */
    AMD_VI_PT_PRIVATE_FRAME,   /**< SPA is a hypervisor-private frame */
    AMD_VI_PT_IVMD_FORBIDDEN,  /**< SPA is in an IVMD block with IR=IW=0 */
    AMD_VI_PT_IVMD_PERMISSION, /**< SPA is in an IVMD block whose IR/IW do not grant a requested permission */
    AMD_VI_PT_UNITY_CONFLICT,  /**< DVA or SPA is in a unity range and the request is not that identity */
    AMD_VI_PT_UNITY_REQUIRED,  /**< unmap would remove part of a unity range */
    AMD_VI_PT_ALREADY_MAPPED,  /**< a page of the DVA range is already mapped */
    AMD_VI_PT_NOT_MAPPED,      /**< unmap of a page that is not mapped */
    AMD_VI_PT_POOL_EXHAUSTED,  /**< not enough free table pages for the request */
    AMD_VI_PT_POLICY_FULL,     /**< policy holds AMD_VI_PT_POLICY_MAX_SPANS already (or claims more) */
    AMD_VI_PT_POLICY_SEALED,   /**< a tree was created from the policy; it can no longer change */
    AMD_VI_PT_SPAN_CONFLICT    /**< a unity range overlaps a range it cannot coexist with */
} AmdViPtStatus;

/** Stable name of a status. */
static inline const char *amd_vi_pt_status_name(AmdViPtStatus status)
{
    switch (status) {
    case AMD_VI_PT_OK: return "OK";
    case AMD_VI_PT_NULL_ARGUMENT: return "NULL_ARGUMENT";
    case AMD_VI_PT_LEVEL: return "LEVEL";
    case AMD_VI_PT_POOL: return "POOL";
    case AMD_VI_PT_ADDRESS_WIDTH: return "ADDRESS_WIDTH";
    case AMD_VI_PT_PERMISSION: return "PERMISSION";
    case AMD_VI_PT_EMPTY: return "EMPTY";
    case AMD_VI_PT_ALIGNMENT: return "ALIGNMENT";
    case AMD_VI_PT_OVERFLOW: return "OVERFLOW";
    case AMD_VI_PT_DVA_RANGE: return "DVA_RANGE";
    case AMD_VI_PT_SPA_RANGE: return "SPA_RANGE";
    case AMD_VI_PT_MSI_HOLE: return "MSI_HOLE";
    case AMD_VI_PT_HT_HOLE: return "HT_HOLE";
    case AMD_VI_PT_TABLE_FRAME: return "TABLE_FRAME";
    case AMD_VI_PT_PRIVATE_FRAME: return "PRIVATE_FRAME";
    case AMD_VI_PT_IVMD_FORBIDDEN: return "IVMD_FORBIDDEN";
    case AMD_VI_PT_IVMD_PERMISSION: return "IVMD_PERMISSION";
    case AMD_VI_PT_UNITY_CONFLICT: return "UNITY_CONFLICT";
    case AMD_VI_PT_UNITY_REQUIRED: return "UNITY_REQUIRED";
    case AMD_VI_PT_ALREADY_MAPPED: return "ALREADY_MAPPED";
    case AMD_VI_PT_NOT_MAPPED: return "NOT_MAPPED";
    case AMD_VI_PT_POOL_EXHAUSTED: return "POOL_EXHAUSTED";
    case AMD_VI_PT_POLICY_FULL: return "POLICY_FULL";
    case AMD_VI_PT_POLICY_SEALED: return "POLICY_SEALED";
    case AMD_VI_PT_SPAN_CONFLICT: return "SPAN_CONFLICT";
    }
    return "UNKNOWN";
}

/** What a span of system physical memory means to a domain. */
typedef enum {
    AMD_VI_SPAN_PRIVATE = 1,  /**< hypervisor-private: never a mapping target */
    AMD_VI_SPAN_UNITY,        /**< IVMD unity/exclusion: reached only as DVA == SPA with @c perms, not removable */
    AMD_VI_SPAN_FORBIDDEN,    /**< IVMD IR=IW=0: never a mapping target for this domain */
    AMD_VI_SPAN_LIMITED       /**< IVMD without Unity, IR or IW alone: a target at any DVA, with at most @c perms */
} AmdViSpanKind;

/** A 4K-aligned inclusive SPA range [first, last]. */
typedef struct {
    uint64_t first;
    uint64_t last;
    uint8_t kind;   /**< AmdViSpanKind */
    uint8_t perms;  /**< UNITY: the AMD_VI_PERM_* the identity carries; LIMITED: the most a mapping may carry; else 0 */
} AmdViSpan;

/** The memory rules of one domain. Built with amd_vi_pt_policy_*, then
 * handed to amd_vi_pt_init, which seals it. */
typedef struct {
    AmdViSpan spans[AMD_VI_PT_POLICY_MAX_SPANS];
    uint32_t count;
    uint8_t spa_bits;  /**< IVinfo[PAsize] */
    uint8_t sealed;    /**< 1 once a tree was created from it: every add is then refused */
} AmdViPtPolicy;

/** The rules of an existing tree: the content of the policy it was created
 * from. A type of its own on purpose: no amd_vi_pt_policy_* function and no
 * amd_vi_pt_init accepts it, so the tree's copy cannot be handed back to
 * them by mistake. Written by amd_vi_pt_init only. */
typedef struct {
    AmdViSpan spans[AMD_VI_PT_POLICY_MAX_SPANS];
    uint32_t count;
    uint8_t spa_bits;  /**< IVinfo[PAsize] */
} AmdViPtRules;

/** One page table tree, bump-allocated from a caller-owned pool. */
typedef struct {
    uint64_t *pages;      /**< host-virtual view of the pool, page_count * 512 entries */
    uint64_t pool_spa;    /**< SPA of pages[0]; page i is at pool_spa + i * 4096 */
    uint32_t page_count;
    uint32_t pages_used;  /**< root included; pages are never returned */
    uint8_t root_level;   /**< the Device Table entry's Mode for this tree */
    AmdViPtRules rules;   /**< the tree's own copy of its rules */
} AmdViPt;

static inline int amd_vi_ranges_meet(uint64_t a_first, uint64_t a_last, uint64_t b_first, uint64_t b_last)
{
    return a_first <= b_last && b_first <= a_last;
}

/* Round [start, start+length) out to whole 4K pages as an inclusive range. */
static inline AmdViPtStatus amd_vi_round_out(uint64_t start, uint64_t length, uint64_t *first, uint64_t *last)
{
    if (!length) return AMD_VI_PT_EMPTY;
    if (start + (length - 1) < start) return AMD_VI_PT_OVERFLOW;
    *first = start & ~UINT64_C(0xfff);
    *last = (start + (length - 1)) | UINT64_C(0xfff);
    return AMD_VI_PT_OK;
}

/**
 * Start an empty, unsealed policy. Calling it on an object a tree was
 * created from starts a new policy in that object; the tree keeps the rules
 * it copied.
 * @param spa_bits  Width of a system physical address, IVinfo[PAsize]
 *                  (Table 88); 13..52.
 * @return OK, NULL_ARGUMENT or ADDRESS_WIDTH (policy then has width 0 and
 *         amd_vi_pt_init refuses it with ADDRESS_WIDTH).
 */
static inline AmdViPtStatus amd_vi_pt_policy_init(AmdViPtPolicy *policy, unsigned spa_bits)
{
    if (!policy) return AMD_VI_PT_NULL_ARGUMENT;
    policy->count = 0;
    policy->spa_bits = 0;
    policy->sealed = 0;
    if (spa_bits < 13 || spa_bits > 52) return AMD_VI_PT_ADDRESS_WIDTH;
    policy->spa_bits = (uint8_t)spa_bits;
    return AMD_VI_PT_OK;
}

/* Append a span after checking it against the ones already present. An
 * identical span is accepted without being stored twice. A unity range may
 * not overlap private or forbidden memory, nor a LIMITED range that does
 * not grant its permissions: firmware would be demanding device access to
 * memory that must stay out of reach, and that is reported, not resolved.
 * Two different unity ranges that overlap are refused as well, even with
 * equal permissions (ranges are not merged; a limit of this model, not a
 * rule of the specification). PRIVATE, FORBIDDEN and LIMITED ranges may
 * overlap each other: every one of them is checked on each map request, so
 * the strictest applies. A sealed policy takes nothing, not even a span it
 * already holds. */
static inline AmdViPtStatus amd_vi_pt_policy_add(AmdViPtPolicy *policy, uint64_t first, uint64_t last,
                                                 AmdViSpanKind kind, unsigned perms)
{
    if (!policy) return AMD_VI_PT_NULL_ARGUMENT;
    if (policy->sealed) return AMD_VI_PT_POLICY_SEALED;
    if (policy->spa_bits < 13 || policy->spa_bits > 52) return AMD_VI_PT_ADDRESS_WIDTH;
    if (kind == AMD_VI_SPAN_UNITY) {
        if (last >> policy->spa_bits) return AMD_VI_PT_SPA_RANGE;
        if (amd_vi_ranges_meet(first, last, AMD_VI_MSI_HOLE_FIRST, AMD_VI_MSI_HOLE_LAST)) return AMD_VI_PT_MSI_HOLE;
        if (amd_vi_ranges_meet(first, last, AMD_VI_HT_HOLE_FIRST, AMD_VI_HT_HOLE_LAST)) return AMD_VI_PT_HT_HOLE;
    }
    for (uint32_t i = 0; i < policy->count; ++i) {
        const AmdViSpan *s = &policy->spans[i];
        if (s->first == first && s->last == last && s->kind == kind && s->perms == perms) return AMD_VI_PT_OK;
        if (!amd_vi_ranges_meet(first, last, s->first, s->last)) continue;
        if (kind == AMD_VI_SPAN_UNITY && s->kind == AMD_VI_SPAN_LIMITED) {
            if (perms & ~(unsigned)s->perms) return AMD_VI_PT_SPAN_CONFLICT;
        } else if (kind == AMD_VI_SPAN_LIMITED && s->kind == AMD_VI_SPAN_UNITY) {
            if (s->perms & ~perms) return AMD_VI_PT_SPAN_CONFLICT;
        } else if (kind == AMD_VI_SPAN_UNITY || s->kind == AMD_VI_SPAN_UNITY) {
            return AMD_VI_PT_SPAN_CONFLICT;
        }
    }
    if (policy->count >= AMD_VI_PT_POLICY_MAX_SPANS) return AMD_VI_PT_POLICY_FULL;
    policy->spans[policy->count].first = first;
    policy->spans[policy->count].last = last;
    policy->spans[policy->count].kind = (uint8_t)kind;
    policy->spans[policy->count].perms = (uint8_t)perms;
    ++policy->count;
    return AMD_VI_PT_OK;
}

/**
 * Declare host-physical memory the domain's devices must never reach: the
 * hypervisor image, its stacks and page tables, VMCBs, nested page tables,
 * the Device Table, the IOMMU command buffer and event log, other guests.
 *
 * @param start, length  Byte range (SPA); rounded out to whole 4K pages.
 * @return OK; EMPTY, OVERFLOW; NULL_ARGUMENT; POLICY_SEALED once a tree
 *         was created from the policy; ADDRESS_WIDTH for a policy whose
 *         init was refused; SPAN_CONFLICT when it overlaps a unity range
 *         already in the policy; POLICY_FULL. The policy is unchanged on
 *         refusal.
 */
static inline AmdViPtStatus amd_vi_pt_policy_add_private(AmdViPtPolicy *policy, uint64_t start, uint64_t length)
{
    uint64_t first, last;
    const AmdViPtStatus status = amd_vi_round_out(start, length, &first, &last);
    if (status != AMD_VI_PT_OK) return status;
    return amd_vi_pt_policy_add(policy, first, last, AMD_VI_SPAN_PRIVATE, 0);
}

/**
 * Add the IVMD requirements that apply to one device (section 5.2.2.2,
 * pages 307-309, Tables 112/113).
 *
 * @param ivrs         A description with status OK.
 * @param pci_segment  Segment of the device.
 * @param device_id    DeviceID the IVMD blocks would name. Call once per
 *                     device that shares the tree, and again with the
 *                     device's source DeviceID if it differs (IVMD blocks
 *                     may name either, section 5.2.2.2).
 *
 * Per applicable block, memory block rounded out to 4K (Table 112 allows
 * rounding the length up; a 4K leaf grants the whole page either way):
 *  - ExclusionRange=1: a unity range, read and write (Table 113: IR, IW
 *    and Unity are ignored). The exclusion range register is never
 *    programmed by this hypervisor; an identity mapping gives the device
 *    the same untranslated view of that memory. Refusing other DVAs for
 *    that memory, as for any unity range, is stricter than the
 *    specification asks for an exclusion range.
 *  - Unity=1: a unity range with the block's IR/IW.
 *  - Unity=0, IR=IW=0: forbidden as a mapping target (page 308: "not to
 *    be mapped into the peripheral device address space").
 *  - Unity=0, IR or IW alone: a LIMITED range. Table 113 defines IW=0 as
 *    "not writeable" and IR=0 as "not readable" for the memory block, and
 *    Unity=0 as "any virtual address translation may be used": the block
 *    may be a mapping target at any DVA, but never with the permission
 *    its flags withhold.
 *  - Unity=0, IR=IW=1: readable and writable at any address; nothing is
 *    withheld, nothing is added.
 *
 * Nothing here maps a non-unity block: the specification does not say
 * that system software must give the device a translation for it, and the
 * DVA would be the caller's choice.
 *
 * Which devices a block applies to is decided by its type, DeviceID fields
 * and segment alone: a type 20h block applies to every device of every
 * unit and segment (page 309: "to all devices in a system when IVMD type =
 * 20h"), types 21h/22h to the DeviceIDs they name on their segment. The
 * specification also says an IVMD "provides memory range information
 * related to the IVHD that immediately precedes it" (section 5.2, page
 * 290); the position of a block is not used here. Under that other
 * reading a type 20h block would bind only the devices of the preceding
 * IVHD's unit. Where the two differ, this choice gives the identity
 * mapping of a unity or exclusion block to more devices, and applies
 * every restriction to more devices as well: IR=IW=0, a LIMITED block's
 * permissions, and a unity block's own permissions and identity-only
 * rule.
 *
 * @return OK, or NULL_ARGUMENT / POLICY_SEALED / ADDRESS_WIDTH / OVERFLOW /
 *         SPA_RANGE / MSI_HOLE / HT_HOLE / SPAN_CONFLICT / POLICY_FULL. All or nothing:
 *         on refusal the policy is exactly as before the call. A sealed
 *         policy is refused even when no block applies to the device.
 */
static inline AmdViPtStatus amd_vi_pt_policy_add_ivmd(AmdViPtPolicy *policy, const AmdViIvrs *ivrs,
                                                      uint16_t pci_segment, uint16_t device_id)
{
    uint32_t before;
    if (!policy || !ivrs || ivrs->status != AMD_VI_IVRS_OK) return AMD_VI_PT_NULL_ARGUMENT;
    if (policy->sealed) return AMD_VI_PT_POLICY_SEALED;
    before = policy->count;
    for (unsigned i = 0; i < ivrs->unity_count; ++i) {
        const AmdViUnityRange *u = &ivrs->unity[i];
        uint64_t first, last;
        AmdViPtStatus status;
        AmdViSpanKind kind;
        unsigned perms = 0;
        if (u->type != AMD_VI_IVMD_ALL &&
            (u->pci_segment != pci_segment || device_id < u->first || device_id > u->last))
            continue;
        if (u->flags & AMD_VI_IVMD_FLAG_EXCLUSION) {
            kind = AMD_VI_SPAN_UNITY;
            perms = AMD_VI_PERM_READ | AMD_VI_PERM_WRITE;
        } else {
            if (u->flags & AMD_VI_IVMD_FLAG_IR) perms |= AMD_VI_PERM_READ;
            if (u->flags & AMD_VI_IVMD_FLAG_IW) perms |= AMD_VI_PERM_WRITE;
            if (u->flags & AMD_VI_IVMD_FLAG_UNITY) kind = AMD_VI_SPAN_UNITY;
            else if (perms == (AMD_VI_PERM_READ | AMD_VI_PERM_WRITE)) continue;
            else kind = perms ? AMD_VI_SPAN_LIMITED : AMD_VI_SPAN_FORBIDDEN;
        }
        status = amd_vi_round_out(u->start, u->length, &first, &last);
        if (status == AMD_VI_PT_OK) status = amd_vi_pt_policy_add(policy, first, last, kind, perms);
        if (status != AMD_VI_PT_OK) {
            policy->count = before;
            return status;
        }
    }
    return AMD_VI_PT_OK;
}

/* Index into a table of the given level (Table 15). */
static inline unsigned amd_vi_pt_index(uint64_t dva, unsigned level)
{
    return (unsigned)(dva >> (12 + 9 * (level - 1))) & (AMD_VI_PT_ENTRIES - 1);
}

/* Table a present directory entry points to. Entries are only ever written
 * by this file and always point into the pool. */
static inline uint64_t *amd_vi_pt_next(const AmdViPt *pt, uint64_t entry)
{
    return pt->pages + ((entry & AMD_VI_PTE_ADDR_MASK) - pt->pool_spa) / AMD_VI_PT_PAGE_BYTES * AMD_VI_PT_ENTRIES;
}

/* Level 1 table for a DVA, or NULL with *absent = the level of the table
 * whose entry is not present. Reads only. */
static inline uint64_t *amd_vi_pt_leaf_table(const AmdViPt *pt, uint64_t dva, unsigned *absent)
{
    uint64_t *table = pt->pages;
    for (unsigned level = pt->root_level; level > 1; --level) {
        const uint64_t entry = table[amd_vi_pt_index(dva, level)];
        if (!(entry & AMD_VI_PTE_PR)) {
            *absent = level;
            return NULL;
        }
        table = amd_vi_pt_next(pt, entry);
    }
    return table;
}

/**
 * Start an empty tree in a caller-owned pool and fix its rules.
 *
 * @param pt          Receives the tree state, including a copy of the
 *                    rules of @p policy that every later map and unmap
 *                    consults.
 * @param policy      The complete rules of the domain, from
 *                    amd_vi_pt_policy_init. Sealed on OK: later adds to it
 *                    are refused with POLICY_SEALED. A policy that is
 *                    already sealed may start further trees.
 * @param pages       Host-virtual view of @p page_count 4K pages of system
 *                    memory, contiguous in SPA, owned by the hypervisor.
 * @param pool_spa    SPA of the first page, 4K aligned. The root table is
 *                    the first page, so this is also the root pointer for
 *                    the Device Table entry.
 * @param page_count  At least 1. A tree needs one table per 2 MB of mapped
 *                    DVA space plus the directories above them.
 * @param root_level  Levels of translation = DTE Mode, 1..max_level. Level
 *                    L translates DVAs below 2^(12+9L) (level 6: all).
 * @param max_level   4 + EFR[HATS] of the serving IOMMU: 4, 5 or 6.
 * @return OK; NULL_ARGUMENT, ADDRESS_WIDTH (the policy has no valid
 *         width), POLICY_FULL (its span count exceeds what a policy can
 *         hold: not an object the policy functions produced), LEVEL, POOL
 *         (empty, misaligned, wrapping, or reaching beyond the policy's
 *         address width). Only the root page is cleared; after a refusal
 *         @p pt is unusable (root_level 0) and @p policy is as it was.
 */
static inline AmdViPtStatus amd_vi_pt_init(AmdViPt *pt, AmdViPtPolicy *policy, uint64_t *pages, uint64_t pool_spa,
                                           uint32_t page_count, unsigned root_level, unsigned max_level)
{
    volatile uint64_t *root = pages;
    volatile AmdViSpan *spans;
    if (!pt) return AMD_VI_PT_NULL_ARGUMENT;
    pt->pages = NULL;
    pt->pool_spa = 0;
    pt->page_count = pt->pages_used = 0;
    pt->root_level = 0;
    if (!policy || !pages) return AMD_VI_PT_NULL_ARGUMENT;
    if (policy->spa_bits < 13 || policy->spa_bits > 52) return AMD_VI_PT_ADDRESS_WIDTH;
    if (policy->count > AMD_VI_PT_POLICY_MAX_SPANS) return AMD_VI_PT_POLICY_FULL;
    if (max_level < 4 || max_level > 6 || root_level < 1 || root_level > max_level) return AMD_VI_PT_LEVEL;
    if (!page_count || (pool_spa & 0xfff) || !pool_spa ||
        pool_spa + (uint64_t)page_count * AMD_VI_PT_PAGE_BYTES - 1 < pool_spa ||
        ((pool_spa + (uint64_t)page_count * AMD_VI_PT_PAGE_BYTES - 1) >> policy->spa_bits))
        return AMD_VI_PT_POOL;
    for (unsigned i = 0; i < AMD_VI_PT_ENTRIES; ++i) root[i] = 0;
    /* Field by field through a volatile pointer, so a freestanding build
     * keeps the loop instead of calling memcpy. */
    policy->sealed = 1;
    spans = pt->rules.spans;
    for (uint32_t i = 0; i < policy->count; ++i) {
        spans[i].first = policy->spans[i].first;
        spans[i].last = policy->spans[i].last;
        spans[i].kind = policy->spans[i].kind;
        spans[i].perms = policy->spans[i].perms;
    }
    pt->rules.count = policy->count;
    pt->rules.spa_bits = policy->spa_bits;
    pt->pages = pages;
    pt->pool_spa = pool_spa;
    pt->page_count = page_count;
    pt->pages_used = 1;
    pt->root_level = (uint8_t)root_level;
    return AMD_VI_PT_OK;
}

/* Checks shared by map and unmap on the DVA range; *last is inclusive. */
static inline AmdViPtStatus amd_vi_pt_check_dva(const AmdViPt *pt, uint64_t dva, uint64_t length, uint64_t *last)
{
    if (!length) return AMD_VI_PT_EMPTY;
    if ((dva | length) & 0xfff) return AMD_VI_PT_ALIGNMENT;
    if (dva + (length - 1) < dva) return AMD_VI_PT_OVERFLOW;
    *last = dva + (length - 1);
    if (pt->root_level < 6 && (*last >> (12 + 9 * pt->root_level))) return AMD_VI_PT_DVA_RANGE;
    return AMD_VI_PT_OK;
}

/* The DVA range must be free. Counts exactly the table pages a commit will
 * allocate: a missing table of level j is new to this request unless the
 * previous 2 MB chunk lies under the same table (and so counted it). */
static inline AmdViPtStatus amd_vi_pt_check_free(const AmdViPt *pt, uint64_t dva, uint64_t last, uint64_t *needed)
{
    uint64_t cur = dva, previous = 0;
    int first_chunk = 1;
    *needed = 0;
    for (;;) {
        const uint64_t chunk_last = (cur | UINT64_C(0x1fffff)) < last ? (cur | UINT64_C(0x1fffff)) : last;
        unsigned absent = 0;
        const uint64_t *leaf = amd_vi_pt_leaf_table(pt, cur, &absent);
        if (leaf) {
            for (uint64_t a = cur;; a += AMD_VI_PT_PAGE_BYTES) {
                if (leaf[amd_vi_pt_index(a, 1)] & AMD_VI_PTE_PR) return AMD_VI_PT_ALREADY_MAPPED;
                if (a + (AMD_VI_PT_PAGE_BYTES - 1) == chunk_last) break;
            }
        } else {
            for (unsigned level = absent - 1; level >= 1; --level)
                if (first_chunk || (cur >> (12 + 9 * level)) != (previous >> (12 + 9 * level))) ++*needed;
        }
        first_chunk = 0;
        previous = cur;
        if (chunk_last == last) return AMD_VI_PT_OK;
        cur = chunk_last + 1;
    }
}

/* Everything a map request must satisfy; writes nothing. */
static inline AmdViPtStatus amd_vi_pt_check_map(const AmdViPt *pt, uint64_t dva, uint64_t spa, uint64_t length,
                                                unsigned perms, uint64_t *needed)
{
    const AmdViPtRules *rules;
    uint64_t dva_last, spa_last, pool_last;
    AmdViPtStatus status;
    if (!pt || !pt->pages || !pt->root_level) return AMD_VI_PT_NULL_ARGUMENT;
    rules = &pt->rules;
    if (!perms || (perms & ~(unsigned)(AMD_VI_PERM_READ | AMD_VI_PERM_WRITE))) return AMD_VI_PT_PERMISSION;
    status = amd_vi_pt_check_dva(pt, dva, length, &dva_last);
    if (status != AMD_VI_PT_OK) return status;
    if (spa & 0xfff) return AMD_VI_PT_ALIGNMENT;
    if (spa + (length - 1) < spa) return AMD_VI_PT_OVERFLOW;
    spa_last = spa + (length - 1);
    if (spa_last >> rules->spa_bits) return AMD_VI_PT_SPA_RANGE;
    if (amd_vi_ranges_meet(dva, dva_last, AMD_VI_MSI_HOLE_FIRST, AMD_VI_MSI_HOLE_LAST) ||
        amd_vi_ranges_meet(spa, spa_last, AMD_VI_MSI_HOLE_FIRST, AMD_VI_MSI_HOLE_LAST))
        return AMD_VI_PT_MSI_HOLE;
    if (amd_vi_ranges_meet(dva, dva_last, AMD_VI_HT_HOLE_FIRST, AMD_VI_HT_HOLE_LAST) ||
        amd_vi_ranges_meet(spa, spa_last, AMD_VI_HT_HOLE_FIRST, AMD_VI_HT_HOLE_LAST))
        return AMD_VI_PT_HT_HOLE;
    pool_last = pt->pool_spa + (uint64_t)pt->page_count * AMD_VI_PT_PAGE_BYTES - 1;
    if (amd_vi_ranges_meet(spa, spa_last, pt->pool_spa, pool_last)) return AMD_VI_PT_TABLE_FRAME;
    for (uint32_t i = 0; i < rules->count; ++i) {
        const AmdViSpan *s = &rules->spans[i];
        const int target = amd_vi_ranges_meet(spa, spa_last, s->first, s->last);
        if (s->kind == AMD_VI_SPAN_UNITY) {
            /* The range is reached only by the identity: neither another
             * target at its DVAs nor its frames from another DVA. */
            if ((target || amd_vi_ranges_meet(dva, dva_last, s->first, s->last)) && (spa != dva || perms != s->perms))
                return AMD_VI_PT_UNITY_CONFLICT;
        } else if (target) {
            if (s->kind == AMD_VI_SPAN_PRIVATE) return AMD_VI_PT_PRIVATE_FRAME;
            if (s->kind == AMD_VI_SPAN_FORBIDDEN) return AMD_VI_PT_IVMD_FORBIDDEN;
            if (perms & ~(unsigned)s->perms) return AMD_VI_PT_IVMD_PERMISSION;
        }
    }
    status = amd_vi_pt_check_free(pt, dva, dva_last, needed);
    if (status != AMD_VI_PT_OK) return status;
    if (*needed > pt->page_count - pt->pages_used) return AMD_VI_PT_POOL_EXHAUSTED;
    return AMD_VI_PT_OK;
}

/* Write the entries of a request that amd_vi_pt_check_map accepted. A new
 * table is cleared before the directory entry that makes it reachable is
 * stored, and each entry is one 64-bit store, so a walker never sees a
 * half-built entry or table. */
static inline void amd_vi_pt_commit_map(AmdViPt *pt, uint64_t dva, uint64_t spa, uint64_t length, unsigned perms)
{
    const uint64_t leaf_bits = AMD_VI_PTE_PR | ((perms & AMD_VI_PERM_READ) ? AMD_VI_PTE_IR : 0) |
                               ((perms & AMD_VI_PERM_WRITE) ? AMD_VI_PTE_IW : 0);
    for (uint64_t done = 0; done < length; done += AMD_VI_PT_PAGE_BYTES) {
        const uint64_t a = dva + done;
        volatile uint64_t *table = pt->pages;
        for (unsigned level = pt->root_level; level > 1; --level) {
            volatile uint64_t *slot = &table[amd_vi_pt_index(a, level)];
            uint64_t entry = *slot;
            if (!(entry & AMD_VI_PTE_PR)) {
                const uint32_t page = pt->pages_used++;
                volatile uint64_t *fresh = pt->pages + (size_t)page * AMD_VI_PT_ENTRIES;
                for (unsigned i = 0; i < AMD_VI_PT_ENTRIES; ++i) fresh[i] = 0;
                /* Directory entries grant both permissions; the leaf and the
                 * Device Table entry restrict (permissions are ANDed down
                 * the walk, Table 18). Next Level is the level pointed to. */
                entry = (pt->pool_spa + (uint64_t)page * AMD_VI_PT_PAGE_BYTES) |
                        ((uint64_t)(level - 1) << AMD_VI_PTE_NEXT_SHIFT) | AMD_VI_PTE_IR | AMD_VI_PTE_IW | AMD_VI_PTE_PR;
                *slot = entry;
            }
            table = amd_vi_pt_next(pt, entry);
        }
        table[amd_vi_pt_index(a, 1)] = (spa + done) | leaf_bits;
    }
}

/**
 * Map [dva, dva+length) to [spa, spa+length) with 4K pages.
 *
 * @param pt      A tree from amd_vi_pt_init; its own rules are consulted.
 * @param dva     Device virtual address, 4K aligned.
 * @param spa     System physical address, 4K aligned.
 * @param length  Bytes, a non-zero multiple of 4K.
 * @param perms   AMD_VI_PERM_READ, AMD_VI_PERM_WRITE or both.
 * @return OK, or the first failing check in this order: NULL_ARGUMENT,
 *         PERMISSION, EMPTY, ALIGNMENT, OVERFLOW, DVA_RANGE,
 *         SPA_RANGE, MSI_HOLE, HT_HOLE, TABLE_FRAME, then per span of its rules
 *         UNITY_CONFLICT / PRIVATE_FRAME / IVMD_FORBIDDEN /
 *         IVMD_PERMISSION, then ALREADY_MAPPED, POOL_EXHAUSTED.
 *
 * All or nothing: on refusal no entry and no pool page has changed. On an
 * enabled IOMMU a new mapping needs no invalidation unless the unit
 * reports NpCache (Capability 00h bit 26), in which case not-present
 * entries may be cached and INVALIDATE_IOMMU_PAGES must follow.
 */
static inline AmdViPtStatus amd_vi_pt_map(AmdViPt *pt, uint64_t dva, uint64_t spa, uint64_t length, unsigned perms)
{
    uint64_t needed;
    const AmdViPtStatus status = amd_vi_pt_check_map(pt, dva, spa, length, perms, &needed);
    if (status == AMD_VI_PT_OK) amd_vi_pt_commit_map(pt, dva, spa, length, perms);
    return status;
}

/**
 * Map every unity range of the tree's rules as the identity with its
 * permissions. Call once on a fresh tree, before the tree is given to a
 * device.
 *
 * All or nothing across the ranges. Each range is checked like a map
 * request (a unity range that names a table frame, for example, is refused
 * with TABLE_FRAME). The pool check adds up the per-range needs, which can
 * overstate the total when two ranges share a table; that can only cause a
 * POOL_EXHAUSTED refusal in a nearly full pool, never an overrun.
 */
static inline AmdViPtStatus amd_vi_pt_map_unity(AmdViPt *pt)
{
    uint64_t total = 0;
    if (!pt || !pt->pages || !pt->root_level) return AMD_VI_PT_NULL_ARGUMENT;
    for (int commit = 0; commit < 2; ++commit) {
        for (uint32_t i = 0; i < pt->rules.count; ++i) {
            const AmdViSpan *s = &pt->rules.spans[i];
            const uint64_t length = s->last - s->first + 1;
            uint64_t needed;
            AmdViPtStatus status;
            if (s->kind != AMD_VI_SPAN_UNITY) continue;
            if (commit) {
                amd_vi_pt_commit_map(pt, s->first, s->first, length, s->perms);
                continue;
            }
            status = amd_vi_pt_check_map(pt, s->first, s->first, length, s->perms, &needed);
            if (status != AMD_VI_PT_OK) return status;
            total += needed;
            if (total > pt->page_count - pt->pages_used) return AMD_VI_PT_POOL_EXHAUSTED;
        }
    }
    return AMD_VI_PT_OK;
}

/**
 * Remove the mappings of [dva, dva+length).
 *
 * @return OK, or NULL_ARGUMENT, EMPTY, ALIGNMENT, OVERFLOW, DVA_RANGE,
 *         UNITY_REQUIRED (the range touches a unity range of the tree's
 *         rules), NOT_MAPPED (some page of the range has no mapping).
 *
 * All or nothing. Leaf entries are cleared to zero (PR=0, Table 16);
 * directory tables are kept. On an enabled IOMMU the frames are still
 * reachable through cached translations until the caller has issued
 * INVALIDATE_IOMMU_PAGES for the domain and a COMPLETION_WAIT has finished
 * (section 2.4.1); do not reuse the frames before that.
 */
static inline AmdViPtStatus amd_vi_pt_unmap(AmdViPt *pt, uint64_t dva, uint64_t length)
{
    uint64_t last;
    AmdViPtStatus status;
    if (!pt || !pt->pages || !pt->root_level) return AMD_VI_PT_NULL_ARGUMENT;
    status = amd_vi_pt_check_dva(pt, dva, length, &last);
    if (status != AMD_VI_PT_OK) return status;
    for (uint32_t i = 0; i < pt->rules.count; ++i) {
        const AmdViSpan *s = &pt->rules.spans[i];
        if (s->kind == AMD_VI_SPAN_UNITY && amd_vi_ranges_meet(dva, last, s->first, s->last))
            return AMD_VI_PT_UNITY_REQUIRED;
    }
    for (int commit = 0; commit < 2; ++commit) {
        for (uint64_t a = dva;; a += AMD_VI_PT_PAGE_BYTES) {
            unsigned absent;
            volatile uint64_t *leaf = amd_vi_pt_leaf_table(pt, a, &absent);
            if (!leaf || !(leaf[amd_vi_pt_index(a, 1)] & AMD_VI_PTE_PR)) return AMD_VI_PT_NOT_MAPPED;
            if (commit) leaf[amd_vi_pt_index(a, 1)] = 0;
            if (a + (AMD_VI_PT_PAGE_BYTES - 1) == last) break;
        }
    }
    return AMD_VI_PT_OK;
}

/**
 * Software walk of one DVA, for audits and tests.
 * @param spa    Receives the SPA of the byte at @p dva when mapped.
 * @param perms  Receives the leaf's AMD_VI_PERM_* bits when mapped.
 * @return 1 when mapped, 0 when not (outputs untouched) or on a null or
 *         unusable argument.
 */
static inline int amd_vi_pt_lookup(const AmdViPt *pt, uint64_t dva, uint64_t *spa, unsigned *perms)
{
    unsigned absent;
    const uint64_t *leaf;
    uint64_t entry;
    if (!pt || !pt->pages || !pt->root_level || !spa || !perms) return 0;
    if (pt->root_level < 6 && (dva >> (12 + 9 * pt->root_level))) return 0;
    leaf = amd_vi_pt_leaf_table(pt, dva, &absent);
    if (!leaf) return 0;
    entry = leaf[amd_vi_pt_index(dva, 1)];
    if (!(entry & AMD_VI_PTE_PR)) return 0;
    *spa = (entry & AMD_VI_PTE_ADDR_MASK) | (dva & 0xfff);
    *perms = ((entry & AMD_VI_PTE_IR) ? (unsigned)AMD_VI_PERM_READ : 0u) |
             ((entry & AMD_VI_PTE_IW) ? (unsigned)AMD_VI_PERM_WRITE : 0u);
    return 1;
}

#endif
