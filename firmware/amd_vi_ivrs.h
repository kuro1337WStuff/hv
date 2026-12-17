#ifndef HV_AMD_VI_IVRS_H
#define HV_AMD_VI_IVRS_H

/** @file
 * Parser for the ACPI I/O Virtualization Reporting Structure (IVRS).
 * AMD I/O Virtualization Technology (IOMMU) Specification, 48882 rev 3.11,
 * chapter 5.2 (pages 289-309). Table and section numbers below are from
 * that revision.
 *
 * The parser turns firmware bytes into a bounded description: the IOMMUs
 * (one per IVHD, the highest IVHD type winning when several describe the
 * same unit, section 5.2 page 290), the DeviceID scopes each one serves
 * (IVHD device entries, Tables 105/107/110) and the memory requirements of
 * IVMD blocks (Table 112). Every address in the description is a system
 * (host) physical address as reported by firmware; nothing is dereferenced
 * except the table bytes handed in.
 *
 * It is a description only. Nothing here touches an IOMMU register, and
 * finding a device in a scope does not show that its DMA is confined.
 *
 * Refusal is whole: a malformed table yields a named status, the offset of
 * the offending byte, and an otherwise all-zero description. Reserved
 * fields that the specification defines as zero are checked; fields it
 * merely calls "reserved" are ignored.
 *
 * Freestanding: <stddef.h>/<stdint.h> only, no library calls.
 */
#include <stddef.h>
#include <stdint.h>

enum {
    AMD_VI_IVRS_HEADER_BYTES = 48,  /**< Table 85: bytes 0-47. */
    AMD_VI_IVRS_MAX_IOMMUS = 8,     /**< description bound, not a spec limit */
    AMD_VI_IVRS_MAX_SCOPES = 96,    /**< description bound, all IOMMUs together */
    AMD_VI_IVRS_MAX_UNITY = 32      /**< description bound, IVMD blocks */
};

/** IVDB block types (section 5.2, Tables 91/96/100/112). */
enum {
    AMD_VI_IVHD_LEGACY = 0x10, AMD_VI_IVHD_EFR = 0x11, AMD_VI_IVHD_MIXED = 0x40,
    AMD_VI_IVMD_ALL = 0x20, AMD_VI_IVMD_SELECT = 0x21, AMD_VI_IVMD_RANGE = 0x22
};

/** IVHD device entry type codes (Tables 105, 107, 110). */
enum {
    AMD_VI_ENTRY_PAD = 0x00, AMD_VI_ENTRY_ALL = 0x01, AMD_VI_ENTRY_SELECT = 0x02,
    AMD_VI_ENTRY_RANGE_START = 0x03, AMD_VI_ENTRY_RANGE_END = 0x04,
    AMD_VI_ENTRY_ALIAS_SELECT = 0x42, AMD_VI_ENTRY_ALIAS_START = 0x43,
    AMD_VI_ENTRY_EXT_SELECT = 0x46, AMD_VI_ENTRY_EXT_START = 0x47,
    AMD_VI_ENTRY_SPECIAL = 0x48, AMD_VI_ENTRY_ACPI_HID = 0xf0
};

/** IVinfo bits (Table 88). */
#define AMD_VI_IVINFO_EFR_SUP       UINT32_C(0x00000001)
#define AMD_VI_IVINFO_DMA_REMAP     UINT32_C(0x00000002)
#define AMD_VI_IVINFO_HT_ATS_RESV   UINT32_C(0x00400000)
#define AMD_VI_IVINFO_MUST_BE_ZERO  UINT32_C(0xff80001c) /* bits 31:23, 4:2 */

/** IVHD Flags bits (Tables 92/97/101). */
enum {
    AMD_VI_IVHD_FLAG_HT_TUN_EN = 0x01, AMD_VI_IVHD_FLAG_PASS_PW = 0x02,
    AMD_VI_IVHD_FLAG_RES_PASS_PW = 0x04, AMD_VI_IVHD_FLAG_ISOC = 0x08,
    AMD_VI_IVHD_FLAG_IOTLB_SUP = 0x10, AMD_VI_IVHD_FLAG_COHERENT = 0x20
};

/** IVHD type 11h/40h IOMMU Attributes (Tables 98/102): host address
 * translation is not supported when this bit is set. */
#define AMD_VI_IVHD_ATTR_HAT_DIS UINT32_C(0x00000001)

/** IVHD device entry "DTE setting" byte (Table 106). */
enum {
    AMD_VI_DTE_SETTING_INIT_PASS = 0x01, AMD_VI_DTE_SETTING_EINT_PASS = 0x02,
    AMD_VI_DTE_SETTING_NMI_PASS = 0x04, AMD_VI_DTE_SETTING_ATC_PERMIT = 0x08,
    AMD_VI_DTE_SETTING_SYSMGT = 0x30, AMD_VI_DTE_SETTING_LINT0_PASS = 0x40,
    AMD_VI_DTE_SETTING_LINT1_PASS = 0x80
};

/** Extended DTE setting (Table 108). */
#define AMD_VI_EXT_ATS_DISABLED  UINT32_C(0x80000000)
#define AMD_VI_EXT_CXL_DEVICE    UINT32_C(0x00000007)
#define AMD_VI_EXT_MUST_BE_ZERO  UINT32_C(0x7ffffff8) /* bits 30:3 */

/** Special device variety (Table 109). */
enum { AMD_VI_SPECIAL_IOAPIC = 1, AMD_VI_SPECIAL_HPET = 2 };

/** IVMD Flags (Table 113). */
enum {
    AMD_VI_IVMD_FLAG_UNITY = 0x01, AMD_VI_IVMD_FLAG_IR = 0x02,
    AMD_VI_IVMD_FLAG_IW = 0x04, AMD_VI_IVMD_FLAG_EXCLUSION = 0x08,
    AMD_VI_IVMD_FLAG_MUST_BE_ZERO = 0xf0
};

/** Why a table was refused. AMD_VI_IVRS_OK is the only accepting value. */
typedef enum {
    AMD_VI_IVRS_OK = 0,
    AMD_VI_IVRS_NULL_ARGUMENT,      /**< table or out pointer is null */
    AMD_VI_IVRS_TOO_SHORT,          /**< fewer than 48 readable bytes */
    AMD_VI_IVRS_BAD_SIGNATURE,      /**< bytes 0-3 are not "IVRS" */
    AMD_VI_IVRS_BAD_LENGTH,         /**< Length < 48 or > readable bytes */
    AMD_VI_IVRS_BAD_CHECKSUM,       /**< byte sum over Length is not zero */
    AMD_VI_IVRS_BAD_REVISION,       /**< Revision is not 01h or 02h (Table 87) */
    AMD_VI_IVRS_IVINFO_RESERVED,    /**< IVinfo bits 31:23 or 4:2 set (Table 88) */
    AMD_VI_IVRS_HEADER_RESERVED,    /**< header bytes 40-47 not zero (Table 86) */
    AMD_VI_IVRS_BLOCK_TRUNCATED,    /**< block header or Length runs past the table */
    AMD_VI_IVRS_BLOCK_TYPE_UNKNOWN, /**< not 10h/11h/40h/20h/21h/22h */
    AMD_VI_IVRS_BLOCK_TYPE_NOT_ALLOWED, /**< 40h in revision 1; 11h/40h without EFRSup */
    AMD_VI_IVRS_IVHD_LENGTH,        /**< IVHD Length shorter than its header */
    AMD_VI_IVRS_IVHD_NO_DEVICE_ENTRY, /**< IVHD without a device entry (5.2.2.1) */
    AMD_VI_IVRS_IOMMU_BASE,         /**< MMIO base zero or not 16K aligned */
    AMD_VI_IVRS_IOMMU_CONFLICT,     /**< same unit twice at one type, or bases disagree */
    AMD_VI_IVRS_ENTRY_TRUNCATED,    /**< device entry runs past the block end */
    AMD_VI_IVRS_ENTRY_TYPE_UNKNOWN, /**< reserved device entry type */
    AMD_VI_IVRS_ENTRY_TYPE_NOT_ALLOWED, /**< variable-length entry outside a 40h IVHD */
    AMD_VI_IVRS_ENTRY_ORDER,        /**< fixed-length entry after a variable one */
    AMD_VI_IVRS_ENTRY_RESERVED,     /**< a field defined as zero/enumerated is not */
    AMD_VI_IVRS_RANGE_UNTERMINATED, /**< start of range without a type 4 entry next */
    AMD_VI_IVRS_RANGE_END_ORPHAN,   /**< type 4 entry without a start before it */
    AMD_VI_IVRS_RANGE_REVERSED,     /**< range end below range start */
    AMD_VI_IVRS_ALIAS_OVERLAP,      /**< an alias entry and another entry of the IVHD include the same DeviceID (Table 107) */
    AMD_VI_IVRS_ALIAS_TARGET,       /**< an alias names a DeviceID that no select or range entry of the IVHD includes (5.2.2.1) */
    AMD_VI_IVRS_SPECIAL_VARIETY,    /**< special device variety not IOAPIC/HPET */
    AMD_VI_IVRS_IVMD_LENGTH,        /**< IVMD Length is not 32 */
    AMD_VI_IVRS_IVMD_ORPHAN,        /**< IVMD before any IVHD (5.2.2) */
    AMD_VI_IVRS_IVMD_FLAGS,         /**< reserved flag set, or Unity with IR=IW=0 */
    AMD_VI_IVRS_IVMD_RESERVED,      /**< IVMD bytes 10-15 not zero (Table 111) */
    AMD_VI_IVRS_IVMD_RANGE,         /**< empty/wrapping memory block or reversed DeviceIDs */
    AMD_VI_IVRS_NO_IOMMU,           /**< no IVHD block at all */
    AMD_VI_IVRS_CAPACITY            /**< more units/scopes/IVMDs than the description holds */
} AmdViIvrsStatus;

/** One IOMMU, taken from the highest-type IVHD that describes it. */
typedef struct {
    uint64_t mmio_base;         /**< host-physical base of the MMIO registers */
    uint64_t efr;               /**< EFR image, MMIO 0030h (types 11h/40h only) */
    uint64_t efr2;              /**< EFR2 image, MMIO 01A0h (types 11h/40h only) */
    uint32_t attributes;        /**< 10h: Feature Reporting (Table 94); 11h/40h: Attributes (Table 98) */
    uint16_t device_id;         /**< DeviceID (bus:dev.fn) of the IOMMU function */
    uint16_t capability_offset; /**< offset of the capability block in PCI config space */
    uint16_t pci_segment;       /**< PCI Segment Group of the unit and its devices */
    uint16_t info;              /**< IOMMU info (Table 93): MSInum 4:0, UnitID 12:8 */
    uint16_t first_scope;       /**< index into AmdViIvrs.scopes */
    uint16_t scope_count;
    uint8_t ivhd_type;          /**< 10h, 11h or 40h */
    uint8_t flags;              /**< IVHD Flags (AMD_VI_IVHD_FLAG_*) */
    uint8_t efr_valid;          /**< 1 when efr/efr2 were present (type 11h/40h) */
    uint8_t reserved;
} AmdViIommu;

/** How a scope was declared. */
typedef enum {
    AMD_VI_SCOPE_ALL = 1,       /**< type 1: every DeviceID of the unit */
    AMD_VI_SCOPE_SELECT,        /**< type 2 */
    AMD_VI_SCOPE_RANGE,         /**< types 3+4 */
    AMD_VI_SCOPE_ALIAS_SELECT,  /**< type 42h: device uses source_id on the bus */
    AMD_VI_SCOPE_ALIAS_RANGE,   /**< types 43h+4 */
    AMD_VI_SCOPE_EXT_SELECT,    /**< type 46h */
    AMD_VI_SCOPE_EXT_RANGE,     /**< types 47h+4 */
    AMD_VI_SCOPE_SPECIAL,       /**< type 48h: IOAPIC/HPET, not bus enumerable */
    AMD_VI_SCOPE_ACPI_HID       /**< type F0h: ACPI named device */
} AmdViScopeKind;

/** One IVHD device entry (or start/end pair). DeviceIDs are inclusive. */
typedef struct {
    uint32_t table_offset; /**< offset of the entry in the IVRS (F0h: HID @+4, CID @+12, UID @+22) */
    uint32_t ext_setting;  /**< Table 108, EXT kinds only, else 0 */
    uint16_t first;        /**< first DeviceID covered; SPECIAL/ACPI_HID: the source DeviceID */
    uint16_t last;         /**< last DeviceID covered */
    uint16_t source_id;    /**< DeviceID seen by the IOMMU: alias target, special/HID source, else 0 */
    uint16_t iommu;        /**< index into AmdViIvrs.iommus */
    uint8_t kind;          /**< AmdViScopeKind */
    uint8_t dte_setting;   /**< Table 106 */
    uint8_t handle;        /**< SPECIAL: IOAPIC ID or HPET number */
    uint8_t variety;       /**< SPECIAL: AMD_VI_SPECIAL_*; ACPI_HID: UID format */
    uint8_t uid_length;    /**< ACPI_HID: UID bytes at table_offset + 22 */
    uint8_t reserved[3];
} AmdViScope;

/** One IVMD block. The memory block is a host-physical byte range exactly
 * as reported; consumers round it out to 4K (Table 112). */
typedef struct {
    uint64_t start;          /**< host-physical start */
    uint64_t length;         /**< bytes, non-zero, start+length does not wrap */
    uint16_t first;          /**< first DeviceID (ALL: 0000h) */
    uint16_t last;           /**< last DeviceID (ALL: FFFFh) */
    uint16_t pci_segment;    /**< valid for SELECT/RANGE */
    uint8_t type;            /**< AMD_VI_IVMD_ALL/SELECT/RANGE */
    uint8_t flags;           /**< AMD_VI_IVMD_FLAG_* */
} AmdViUnityRange;

/** Bounded description of one IVRS. Valid only when status == OK. */
typedef struct {
    AmdViIvrsStatus status;
    uint32_t error_offset;     /**< table offset the refusal refers to, else 0 */
    uint32_t ivinfo;           /**< raw IVinfo (Table 88) */
    uint8_t revision;          /**< 1 or 2 */
    uint8_t iommu_count;
    uint8_t unity_count;
    uint8_t superseded_blocks; /**< IVHDs ignored because a higher type describes the unit */
    uint16_t scope_count;
    uint16_t scope_overlaps;   /**< non-alias scopes that overlap an earlier non-alias scope of the same unit */
    /** All-zero type 0 entries skipped in the IVHD blocks that were kept.
     * Exact: a pad is four bytes and the table Length field is 32 bits, so
     * there are fewer than 2^30 of them. */
    uint32_t pad_entries;
    AmdViIommu iommus[AMD_VI_IVRS_MAX_IOMMUS];
    AmdViScope scopes[AMD_VI_IVRS_MAX_SCOPES];
    AmdViUnityRange unity[AMD_VI_IVRS_MAX_UNITY];
} AmdViIvrs;

/** Result of resolving one DeviceID against the description. */
typedef struct {
    uint16_t iommu;        /**< index into AmdViIvrs.iommus */
    uint16_t scope;        /**< index into AmdViIvrs.scopes of the deciding entry */
    uint16_t source_id;    /**< Device Table index the IOMMU will use for this device */
    uint8_t dte_setting;   /**< Table 106 */
    uint8_t reserved;
    uint32_t ext_setting;  /**< Table 108, 0 unless an extended entry decided */
} AmdViDeviceScope;

typedef enum {
    AMD_VI_LOOKUP_FOUND = 0,
    AMD_VI_LOOKUP_NOT_COVERED,  /**< no IOMMU scope names this DeviceID */
    AMD_VI_LOOKUP_AMBIGUOUS,    /**< two IOMMUs on the segment both claim it */
    AMD_VI_LOOKUP_INVALID       /**< null argument or description not OK */
} AmdViLookupStatus;

/** IVinfo[PAsize]: width in bits of a system physical address (Table 88). */
static inline unsigned amd_vi_ivinfo_pa_bits(uint32_t ivinfo) { return (ivinfo >> 8) & 0x7f; }
/** IVinfo[VAsize]: width in bits of a device virtual address (Table 88). */
static inline unsigned amd_vi_ivinfo_va_bits(uint32_t ivinfo) { return (ivinfo >> 15) & 0x7f; }

/** Stable name of a status, for a serial marker or a test message. */
static inline const char *amd_vi_ivrs_status_name(AmdViIvrsStatus status)
{
    switch (status) {
    case AMD_VI_IVRS_OK: return "OK";
    case AMD_VI_IVRS_NULL_ARGUMENT: return "NULL_ARGUMENT";
    case AMD_VI_IVRS_TOO_SHORT: return "TOO_SHORT";
    case AMD_VI_IVRS_BAD_SIGNATURE: return "BAD_SIGNATURE";
    case AMD_VI_IVRS_BAD_LENGTH: return "BAD_LENGTH";
    case AMD_VI_IVRS_BAD_CHECKSUM: return "BAD_CHECKSUM";
    case AMD_VI_IVRS_BAD_REVISION: return "BAD_REVISION";
    case AMD_VI_IVRS_IVINFO_RESERVED: return "IVINFO_RESERVED";
    case AMD_VI_IVRS_HEADER_RESERVED: return "HEADER_RESERVED";
    case AMD_VI_IVRS_BLOCK_TRUNCATED: return "BLOCK_TRUNCATED";
    case AMD_VI_IVRS_BLOCK_TYPE_UNKNOWN: return "BLOCK_TYPE_UNKNOWN";
    case AMD_VI_IVRS_BLOCK_TYPE_NOT_ALLOWED: return "BLOCK_TYPE_NOT_ALLOWED";
    case AMD_VI_IVRS_IVHD_LENGTH: return "IVHD_LENGTH";
    case AMD_VI_IVRS_IVHD_NO_DEVICE_ENTRY: return "IVHD_NO_DEVICE_ENTRY";
    case AMD_VI_IVRS_IOMMU_BASE: return "IOMMU_BASE";
    case AMD_VI_IVRS_IOMMU_CONFLICT: return "IOMMU_CONFLICT";
    case AMD_VI_IVRS_ENTRY_TRUNCATED: return "ENTRY_TRUNCATED";
    case AMD_VI_IVRS_ENTRY_TYPE_UNKNOWN: return "ENTRY_TYPE_UNKNOWN";
    case AMD_VI_IVRS_ENTRY_TYPE_NOT_ALLOWED: return "ENTRY_TYPE_NOT_ALLOWED";
    case AMD_VI_IVRS_ENTRY_ORDER: return "ENTRY_ORDER";
    case AMD_VI_IVRS_ENTRY_RESERVED: return "ENTRY_RESERVED";
    case AMD_VI_IVRS_RANGE_UNTERMINATED: return "RANGE_UNTERMINATED";
    case AMD_VI_IVRS_RANGE_END_ORPHAN: return "RANGE_END_ORPHAN";
    case AMD_VI_IVRS_RANGE_REVERSED: return "RANGE_REVERSED";
    case AMD_VI_IVRS_ALIAS_OVERLAP: return "ALIAS_OVERLAP";
    case AMD_VI_IVRS_ALIAS_TARGET: return "ALIAS_TARGET";
    case AMD_VI_IVRS_SPECIAL_VARIETY: return "SPECIAL_VARIETY";
    case AMD_VI_IVRS_IVMD_LENGTH: return "IVMD_LENGTH";
    case AMD_VI_IVRS_IVMD_ORPHAN: return "IVMD_ORPHAN";
    case AMD_VI_IVRS_IVMD_FLAGS: return "IVMD_FLAGS";
    case AMD_VI_IVRS_IVMD_RESERVED: return "IVMD_RESERVED";
    case AMD_VI_IVRS_IVMD_RANGE: return "IVMD_RANGE";
    case AMD_VI_IVRS_NO_IOMMU: return "NO_IOMMU";
    case AMD_VI_IVRS_CAPACITY: return "CAPACITY";
    }
    return "UNKNOWN";
}

/* Little-endian field readers; the table has no alignment guarantee. */
static inline uint16_t amd_vi_rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((unsigned)p[1] << 8));
}
static inline uint32_t amd_vi_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t amd_vi_rd64(const uint8_t *p)
{
    return (uint64_t)amd_vi_rd32(p) | ((uint64_t)amd_vi_rd32(p + 4) << 32);
}

/* Zero the whole description and record why and where. The byte loop is
 * volatile so a freestanding build keeps it instead of calling memset. */
static inline AmdViIvrsStatus amd_vi_ivrs_refuse(AmdViIvrs *out, AmdViIvrsStatus why, size_t offset)
{
    volatile uint8_t *bytes = (volatile uint8_t *)out;
    for (size_t i = 0; i < sizeof(*out); ++i) bytes[i] = 0;
    out->status = why;
    out->error_offset = (uint32_t)offset;
    return why;
}

/* Header size of an IVHD by type (Tables 90, 95, 99); 0 for other types. */
static inline size_t amd_vi_ivhd_header_bytes(uint8_t type)
{
    if (type == AMD_VI_IVHD_LEGACY) return 24;
    if (type == AMD_VI_IVHD_EFR || type == AMD_VI_IVHD_MIXED) return 40;
    return 0;
}

static inline int amd_vi_ivdb_is_ivmd(uint8_t type)
{
    return type == AMD_VI_IVMD_ALL || type == AMD_VI_IVMD_SELECT || type == AMD_VI_IVMD_RANGE;
}

/* Rank used to pick one IVHD per unit: 40h over 11h over 10h (5.2, page
 * 290: type 11h supersedes type 10h; 40h is 11h plus ACPI HID entries). */
static inline unsigned amd_vi_ivhd_rank(uint8_t type)
{
    return type == AMD_VI_IVHD_MIXED ? 3u : type == AMD_VI_IVHD_EFR ? 2u : 1u;
}

/* Same unit: same segment, DeviceID and capability offset (5.2.2.1: the
 * capability offset distinguishes several IOMMUs in one function). */
static inline int amd_vi_ivhd_same_unit(const uint8_t *a, const uint8_t *b)
{
    return amd_vi_rd16(a + 16) == amd_vi_rd16(b + 16) && amd_vi_rd16(a + 4) == amd_vi_rd16(b + 4) &&
           amd_vi_rd16(a + 6) == amd_vi_rd16(b + 6);
}

static inline int amd_vi_scope_is_alias(const AmdViScope *scope)
{
    return scope->kind == AMD_VI_SCOPE_ALIAS_SELECT || scope->kind == AMD_VI_SCOPE_ALIAS_RANGE;
}

/* A scope that lists bus members. SPECIAL and ACPI_HID name a source
 * DeviceID instead. */
static inline int amd_vi_scope_is_member(const AmdViScope *scope)
{
    return scope->kind != AMD_VI_SCOPE_SPECIAL && scope->kind != AMD_VI_SCOPE_ACPI_HID;
}

/* Section 5.2.2.1 (page 293): "A DeviceID used as an alias must be included
 * in the device list (either "select" or "range")." Checks every alias
 * scope of a finished unit: its target must lie in a member scope that is
 * not itself an alias (types 1, 2, 3, 46h, 47h), in any position of the
 * block. Not counting an alias entry as the listing of a target is this
 * parser's reading of "select or range"; it refuses a chain of aliases.
 * Returns the scope index of the first alias without a target, or
 * scope_count when all have one. */
static inline unsigned amd_vi_ivrs_alias_without_target(const AmdViIvrs *out, const AmdViIommu *unit)
{
    for (unsigned a = unit->first_scope; a < out->scope_count; ++a) {
        const AmdViScope *alias = &out->scopes[a];
        unsigned m;
        if (!amd_vi_scope_is_alias(alias)) continue;
        for (m = unit->first_scope; m < out->scope_count; ++m) {
            const AmdViScope *member = &out->scopes[m];
            if (amd_vi_scope_is_member(member) && !amd_vi_scope_is_alias(member) &&
                alias->source_id >= member->first && alias->source_id <= member->last)
                break;
        }
        if (m == out->scope_count) return a;
    }
    return out->scope_count;
}

/* Append one scope to the unit being built, after comparing it with the
 * earlier scopes of the same unit (SPECIAL/ACPI_HID name a source, not a
 * member range, and are not compared).
 *
 * An alias entry that shares a DeviceID with any other member entry is
 * refused. Table 107 (page 305): "When an Alias device type entry is used,
 * the IVHD block cannot contain a device type entry of type 1 (ALL), 2
 * (Select), or 3 (Start of Range) that includes the same peripherals." The
 * same refusal for an extended entry (46h/47h) or a second alias entry is
 * this parser's reading: either would give the peripheral two answers to
 * which Device Table entry its transactions use.
 *
 * Entries that are not aliases may overlap; that is counted. */
static inline AmdViIvrsStatus amd_vi_ivrs_add_scope(AmdViIvrs *out, AmdViIommu *unit, const AmdViScope *scope)
{
    if (amd_vi_scope_is_member(scope)) {
        unsigned overlaps = 0;
        for (unsigned i = unit->first_scope; i < out->scope_count; ++i) {
            const AmdViScope *old = &out->scopes[i];
            if (!amd_vi_scope_is_member(old)) continue;
            if (scope->first > old->last || old->first > scope->last) continue;
            if (amd_vi_scope_is_alias(scope) || amd_vi_scope_is_alias(old)) return AMD_VI_IVRS_ALIAS_OVERLAP;
            overlaps = 1;
        }
        out->scope_overlaps = (uint16_t)(out->scope_overlaps + overlaps);
    }
    if (out->scope_count >= AMD_VI_IVRS_MAX_SCOPES) return AMD_VI_IVRS_CAPACITY;
    out->scopes[out->scope_count++] = *scope;
    ++unit->scope_count;
    return AMD_VI_IVRS_OK;
}

/* Walk the device entries of one IVHD at table[block .. block+length).
 * unit == NULL validates only (a superseded block is still checked in
 * full); otherwise each entry is appended to the description. */
static inline AmdViIvrsStatus amd_vi_ivrs_walk_entries(const uint8_t *table, size_t block, size_t length,
                                                       AmdViIvrs *out, AmdViIommu *unit, uint16_t unit_index,
                                                       size_t *where)
{
    const uint8_t block_type = table[block];
    const size_t end = block + length;
    size_t off = block + amd_vi_ivhd_header_bytes(block_type);
    unsigned real_entries = 0, seen_variable = 0;

    while (off < end) {
        const uint8_t *e = table + off;
        const uint8_t type = e[0];
        size_t size = type < 0x40 ? 4u : type < 0x80 ? 8u : 22u; /* Table 103; F0h minimum */
        AmdViScope scope = { 0 };
        *where = off;
        /* Only F0h has a defined variable length, so no other type at or
         * above 80h can be stepped over. */
        if (type >= 0x80 && type != AMD_VI_ENTRY_ACPI_HID) return AMD_VI_IVRS_ENTRY_TYPE_UNKNOWN;
        if (type >= 0x80 && block_type != AMD_VI_IVHD_MIXED) return AMD_VI_IVRS_ENTRY_TYPE_NOT_ALLOWED;
        if (end - off < size) return AMD_VI_IVRS_ENTRY_TRUNCATED;
        if (type >= 0x80) {
            size += e[21];
            if (end - off < size) return AMD_VI_IVRS_ENTRY_TRUNCATED;
            seen_variable = 1;
        } else if (seen_variable) {
            return AMD_VI_IVRS_ENTRY_ORDER; /* 5.2.2.1: fixed entries first */
        }
        scope.table_offset = (uint32_t)off;
        scope.iommu = unit_index;
        scope.dte_setting = e[3];
        scope.first = scope.last = amd_vi_rd16(e + 1);

        switch (type) {
        case AMD_VI_ENTRY_PAD:
            if (e[1] | e[2] | e[3]) return AMD_VI_IVRS_ENTRY_RESERVED;
            if (unit) ++out->pad_entries;
            off += size;
            continue;
        case AMD_VI_ENTRY_ALL:
            scope.kind = AMD_VI_SCOPE_ALL;
            scope.first = 0;
            scope.last = 0xffff;
            break;
        case AMD_VI_ENTRY_SELECT:
            scope.kind = AMD_VI_SCOPE_SELECT;
            break;
        case AMD_VI_ENTRY_RANGE_START:
            scope.kind = AMD_VI_SCOPE_RANGE;
            break;
        case AMD_VI_ENTRY_RANGE_END:
            return AMD_VI_IVRS_RANGE_END_ORPHAN;
        case AMD_VI_ENTRY_ALIAS_SELECT:
        case AMD_VI_ENTRY_ALIAS_START:
            if (e[4] | e[7]) return AMD_VI_IVRS_ENTRY_RESERVED;
            scope.kind = type == AMD_VI_ENTRY_ALIAS_SELECT ? AMD_VI_SCOPE_ALIAS_SELECT : AMD_VI_SCOPE_ALIAS_RANGE;
            scope.source_id = amd_vi_rd16(e + 5);
            break;
        case AMD_VI_ENTRY_EXT_SELECT:
        case AMD_VI_ENTRY_EXT_START:
            scope.ext_setting = amd_vi_rd32(e + 4);
            if (scope.ext_setting & AMD_VI_EXT_MUST_BE_ZERO) return AMD_VI_IVRS_ENTRY_RESERVED;
            scope.kind = type == AMD_VI_ENTRY_EXT_SELECT ? AMD_VI_SCOPE_EXT_SELECT : AMD_VI_SCOPE_EXT_RANGE;
            break;
        case AMD_VI_ENTRY_SPECIAL:
            if (e[1] | e[2]) return AMD_VI_IVRS_ENTRY_RESERVED;
            if (e[7] != AMD_VI_SPECIAL_IOAPIC && e[7] != AMD_VI_SPECIAL_HPET) return AMD_VI_IVRS_SPECIAL_VARIETY;
            scope.kind = AMD_VI_SCOPE_SPECIAL;
            scope.handle = e[4];
            scope.variety = e[7];
            scope.source_id = scope.first = scope.last = amd_vi_rd16(e + 5);
            break;
        case AMD_VI_ENTRY_ACPI_HID:
            /* Table 110: format 0 has no UID, formats 1 (integer) and 2
             * (string) have one; other formats are undefined. */
            if (e[20] > 2 || (e[20] == 0) != (e[21] == 0)) return AMD_VI_IVRS_ENTRY_RESERVED;
            scope.kind = AMD_VI_SCOPE_ACPI_HID;
            scope.variety = e[20];
            scope.uid_length = e[21];
            scope.source_id = scope.first;
            break;
        default:
            return AMD_VI_IVRS_ENTRY_TYPE_UNKNOWN;
        }

        if (type == AMD_VI_ENTRY_RANGE_START || type == AMD_VI_ENTRY_ALIAS_START || type == AMD_VI_ENTRY_EXT_START) {
            /* The end of range entry must follow immediately (5.2.2.1). */
            const uint8_t *tail = e + size;
            if (end - off < size + 4 || tail[0] != AMD_VI_ENTRY_RANGE_END) return AMD_VI_IVRS_RANGE_UNTERMINATED;
            *where = off + size;
            if (tail[3]) return AMD_VI_IVRS_ENTRY_RESERVED; /* Table 105: DTE byte 00h */
            scope.last = amd_vi_rd16(tail + 1);
            if (scope.last < scope.first) return AMD_VI_IVRS_RANGE_REVERSED;
            size += 4;
        }
        ++real_entries;
        if (unit) {
            AmdViIvrsStatus status;
            *where = off; /* the entry, or the start entry of a range pair */
            status = amd_vi_ivrs_add_scope(out, unit, &scope);
            if (status != AMD_VI_IVRS_OK) return status;
        }
        off += size;
    }
    if (unit) {
        const unsigned orphan = amd_vi_ivrs_alias_without_target(out, unit);
        if (orphan != out->scope_count) {
            *where = out->scopes[orphan].table_offset;
            return AMD_VI_IVRS_ALIAS_TARGET;
        }
    }
    *where = block;
    return real_entries ? AMD_VI_IVRS_OK : AMD_VI_IVRS_IVHD_NO_DEVICE_ENTRY;
}

/**
 * Parse an IVRS into a bounded description.
 *
 * @param table      Readable copy or mapping of the ACPI table, starting at
 *                   the "IVRS" signature. Not retained.
 * @param available  Bytes readable at @p table. The table's own Length
 *                   field must fit inside it.
 * @param out        Receives the description. On any refusal it is all
 *                   zero except @c status and @c error_offset, so a caller
 *                   that ignores the return value still sees no IOMMU.
 * @return AMD_VI_IVRS_OK, or the first reason found in table order
 *         (header, then block framing for the whole table, then block
 *         contents).
 *
 * Checks, in order: signature, Length, checksum, Revision, IVinfo and
 * header reserved fields (Tables 86-88); block framing and type against the
 * revision and IVinfo[EFRSup] (Table 86 notes, pages 298/300); every device
 * entry of every IVHD including ones superseded by a higher type; every
 * IVMD (Tables 112/113). One unit is kept per (segment, DeviceID,
 * capability offset): the IVHD of the highest type; lower types are
 * counted in @c superseded_blocks.
 *
 * Relations between device entries, judged within the IVHD that is kept
 * for a unit (the entries of a superseded IVHD are checked one by one, not
 * against each other):
 *  - an alias entry (42h, 43h) that includes a DeviceID another entry of
 *    the block includes is refused with ALIAS_OVERLAP (Table 107, page
 *    305). Such a table would leave open which Device Table entry the
 *    peripheral's transactions use, and with it whose translation.
 *  - an alias whose target DeviceID is in no select or range entry of the
 *    block is refused with ALIAS_TARGET (section 5.2.2.1, page 293): the
 *    Device Table entry the peripheral uses would have no description.
 *  - entries that are not aliases (types 1, 2, 3, 46h, 47h) may overlap;
 *    they are accepted and counted in @c scope_overlaps. Each of them
 *    names the peripheral's own DeviceID as the source, so only the DTE
 *    setting and extended setting can differ, and amd_vi_ivrs_find_device
 *    takes both from the later entry (an AtsDisabled bit of an earlier
 *    entry is not carried over). The specification states no order of
 *    precedence; a caller that wants none assumed refuses when
 *    @c scope_overlaps is non-zero.
 *
 * The two alias refusals follow the specification text, except where
 * marked as this parser's reading: the overlap of an alias with a 46h/47h
 * entry or with a second alias, and an alias entry not counting as the
 * listing of a target. Whether firmware in the field keeps to the text
 * has not been examined with this parser: no captured table has been run
 * through it, and a table in which a plain range runs into an alias range
 * describes no IOMMU here.
 *
 * All-zero type 0 entries used as alignment padding are accepted and
 * counted in @c pad_entries (Table 105 defines the type with all-zero
 * contents).
 *
 * No side effects beyond writing @p out. Safe to call again on new bytes.
 */
static inline AmdViIvrsStatus amd_vi_ivrs_parse(const uint8_t *table, size_t available, AmdViIvrs *out)
{
    size_t length, off, where = 0;
    uint32_t ivinfo;
    uint8_t sum = 0, revision;
    unsigned ivhd_seen = 0;
    AmdViIvrsStatus status;

    if (!out) return AMD_VI_IVRS_NULL_ARGUMENT;
    amd_vi_ivrs_refuse(out, AMD_VI_IVRS_NULL_ARGUMENT, 0);
    if (!table) return AMD_VI_IVRS_NULL_ARGUMENT;
    if (available < AMD_VI_IVRS_HEADER_BYTES) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_TOO_SHORT, 0);
    if (table[0] != 'I' || table[1] != 'V' || table[2] != 'R' || table[3] != 'S')
        return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_BAD_SIGNATURE, 0);
    length = amd_vi_rd32(table + 4);
    if (length < AMD_VI_IVRS_HEADER_BYTES || length > available) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_BAD_LENGTH, 4);
    for (off = 0; off < length; ++off) sum = (uint8_t)(sum + table[off]);
    if (sum) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_BAD_CHECKSUM, 9);
    revision = table[8];
    if (revision != 1 && revision != 2) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_BAD_REVISION, 8);
    ivinfo = amd_vi_rd32(table + 36);
    if (ivinfo & AMD_VI_IVINFO_MUST_BE_ZERO) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IVINFO_RESERVED, 36);
    if (amd_vi_rd64(table + 40)) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_HEADER_RESERVED, 40);

    /* Pass 1: block framing and types, so later passes can index freely. */
    for (off = AMD_VI_IVRS_HEADER_BYTES; off < length;) {
        size_t block_length, minimum;
        uint8_t type;
        if (length - off < 4) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_BLOCK_TRUNCATED, off);
        type = table[off];
        block_length = amd_vi_rd16(table + off + 2);
        minimum = amd_vi_ivhd_header_bytes(type);
        if (minimum) {
            if ((type == AMD_VI_IVHD_MIXED && revision == 1) ||
                (type != AMD_VI_IVHD_LEGACY && !(ivinfo & AMD_VI_IVINFO_EFR_SUP)))
                return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_BLOCK_TYPE_NOT_ALLOWED, off);
            if (block_length < minimum) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IVHD_LENGTH, off + 2);
            ++ivhd_seen;
        } else if (amd_vi_ivdb_is_ivmd(type)) {
            if (block_length != 32) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IVMD_LENGTH, off + 2);
            if (!ivhd_seen) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IVMD_ORPHAN, off);
        } else {
            return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_BLOCK_TYPE_UNKNOWN, off);
        }
        if (block_length > length - off) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_BLOCK_TRUNCATED, off + 2);
        off += block_length;
    }
    if (!ivhd_seen) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_NO_IOMMU, AMD_VI_IVRS_HEADER_BYTES);

    /* Pass 2: contents. */
    for (off = AMD_VI_IVRS_HEADER_BYTES; off < length; off += amd_vi_rd16(table + off + 2)) {
        const uint8_t *b = table + off;
        const size_t block_length = amd_vi_rd16(b + 2);

        if (amd_vi_ivdb_is_ivmd(b[0])) {
            AmdViUnityRange *u;
            const uint64_t start = amd_vi_rd64(b + 16), bytes = amd_vi_rd64(b + 24);
            const uint8_t flags = b[1];
            if ((flags & AMD_VI_IVMD_FLAG_MUST_BE_ZERO) ||
                (!(flags & AMD_VI_IVMD_FLAG_EXCLUSION) && (flags & AMD_VI_IVMD_FLAG_UNITY) &&
                 !(flags & (AMD_VI_IVMD_FLAG_IR | AMD_VI_IVMD_FLAG_IW))))
                return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IVMD_FLAGS, off + 1);
            for (unsigned i = 10; i < 16; ++i)
                if (b[i]) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IVMD_RESERVED, off + i);
            if (!bytes || start + bytes < start) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IVMD_RANGE, off + 16);
            if (b[0] == AMD_VI_IVMD_RANGE && amd_vi_rd16(b + 6) < amd_vi_rd16(b + 4))
                return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IVMD_RANGE, off + 4);
            if (out->unity_count >= AMD_VI_IVRS_MAX_UNITY) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_CAPACITY, off);
            u = &out->unity[out->unity_count++];
            u->start = start;
            u->length = bytes;
            u->type = b[0];
            u->flags = flags;
            if (b[0] == AMD_VI_IVMD_ALL) {
                u->first = 0;
                u->last = 0xffff;
                u->pci_segment = 0;
            } else {
                u->first = amd_vi_rd16(b + 4);
                u->last = b[0] == AMD_VI_IVMD_RANGE ? amd_vi_rd16(b + 6) : u->first;
                u->pci_segment = amd_vi_rd16(b + 8);
            }
            continue;
        }

        {
            AmdViIommu *unit = NULL;
            uint16_t unit_index = 0;
            const uint64_t base = amd_vi_rd64(b + 8);
            int selected = 1;

            if (!base || (base & 0x3fff)) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IOMMU_BASE, off + 8);
            /* Compare with every other IVHD: pick the highest type per
             * unit, refuse duplicates and register blocks shared by two
             * different units. */
            for (size_t other = AMD_VI_IVRS_HEADER_BYTES; other < length; other += amd_vi_rd16(table + other + 2)) {
                const uint8_t *o = table + other;
                if (other == off || !amd_vi_ivhd_header_bytes(o[0])) continue;
                if (amd_vi_ivhd_same_unit(b, o)) {
                    if (o[0] == b[0] || amd_vi_rd64(o + 8) != base)
                        return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IOMMU_CONFLICT, off > other ? off : other);
                    if (amd_vi_ivhd_rank(o[0]) > amd_vi_ivhd_rank(b[0])) selected = 0;
                } else if (amd_vi_rd64(o + 8) == base) {
                    return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_IOMMU_CONFLICT, off > other ? off : other);
                }
            }
            if (selected) {
                if (out->iommu_count >= AMD_VI_IVRS_MAX_IOMMUS) return amd_vi_ivrs_refuse(out, AMD_VI_IVRS_CAPACITY, off);
                unit_index = out->iommu_count;
                unit = &out->iommus[out->iommu_count++];
                unit->ivhd_type = b[0];
                unit->flags = b[1];
                unit->device_id = amd_vi_rd16(b + 4);
                unit->capability_offset = amd_vi_rd16(b + 6);
                unit->mmio_base = base;
                unit->pci_segment = amd_vi_rd16(b + 16);
                unit->info = amd_vi_rd16(b + 18);
                unit->attributes = amd_vi_rd32(b + 20);
                unit->first_scope = out->scope_count;
                if (b[0] != AMD_VI_IVHD_LEGACY) {
                    unit->efr = amd_vi_rd64(b + 24);
                    unit->efr2 = amd_vi_rd64(b + 32);
                    unit->efr_valid = 1;
                }
            } else {
                ++out->superseded_blocks;
            }
            status = amd_vi_ivrs_walk_entries(table, off, block_length, out, unit, unit_index, &where);
            if (status != AMD_VI_IVRS_OK) return amd_vi_ivrs_refuse(out, status, where);
        }
    }

    out->status = AMD_VI_IVRS_OK;
    out->error_offset = 0;
    out->ivinfo = ivinfo;
    out->revision = revision;
    return AMD_VI_IVRS_OK;
}

/**
 * Resolve the bus:device.function of a peripheral to the IOMMU that serves
 * it and the Device Table index that IOMMU will use for its transactions.
 *
 * @param ivrs         A description with status OK.
 * @param pci_segment  PCI Segment Group of the device.
 * @param device_id    DeviceID (bus << 8 | dev << 3 | fn) of the device.
 * @param found        Receives the result when FOUND; untouched otherwise.
 *
 * An alias entry never shares a DeviceID with another entry of its unit
 * (the parser refuses that table), so @c source_id does not depend on
 * entry order: it is the alias target when an alias entry includes the
 * DeviceID and the DeviceID itself otherwise. An alias target is always a
 * DeviceID that a select or range entry of the same unit includes, so
 * looking it up finds its own settings on that unit, unless another unit
 * of the segment lists it too (AMBIGUOUS). A caller that assigns the
 * device must program the Device Table entry at @c source_id, and must
 * treat every other device that resolves to the same @c source_id as
 * sharing its translation. Where several non-alias entries include the
 * DeviceID (@c scope_overlaps), the DTE settings are those of the last one
 * in table order. SPECIAL and ACPI_HID scopes are not bus members and
 * never decide a lookup; iterate AmdViIvrs.scopes for them.
 *
 * NOT_COVERED means no IOMMU translates the device: its DMA cannot be
 * confined by anything described here.
 */
static inline AmdViLookupStatus amd_vi_ivrs_find_device(const AmdViIvrs *ivrs, uint16_t pci_segment,
                                                        uint16_t device_id, AmdViDeviceScope *found)
{
    int have = 0;
    AmdViDeviceScope best = { 0 };

    if (!ivrs || !found || ivrs->status != AMD_VI_IVRS_OK) return AMD_VI_LOOKUP_INVALID;
    for (unsigned u = 0; u < ivrs->iommu_count; ++u) {
        const AmdViIommu *unit = &ivrs->iommus[u];
        int unit_hit = 0;
        if (unit->pci_segment != pci_segment) continue;
        for (unsigned i = unit->first_scope; i < (unsigned)unit->first_scope + unit->scope_count; ++i) {
            const AmdViScope *s = &ivrs->scopes[i];
            if (s->kind == AMD_VI_SCOPE_SPECIAL || s->kind == AMD_VI_SCOPE_ACPI_HID) continue;
            if (device_id < s->first || device_id > s->last) continue;
            if (have && !unit_hit) return AMD_VI_LOOKUP_AMBIGUOUS;
            unit_hit = have = 1;
            best.iommu = (uint16_t)u;
            best.scope = (uint16_t)i;
            best.dte_setting = s->dte_setting;
            best.ext_setting = s->ext_setting;
            best.source_id = amd_vi_scope_is_alias(s) ? s->source_id : device_id;
        }
    }
    if (!have) return AMD_VI_LOOKUP_NOT_COVERED;
    *found = best;
    return AMD_VI_LOOKUP_FOUND;
}

#endif
