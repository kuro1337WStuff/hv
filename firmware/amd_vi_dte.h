#ifndef HV_AMD_VI_DTE_H
#define HV_AMD_VI_DTE_H

/** @file
 * AMD-Vi Device Table: entry builder and a default-deny table.
 * AMD I/O Virtualization Technology (IOMMU) Specification, 48882 rev 3.11,
 * section 2.2.2 (pages 60-78): Figure 7 and Table 7 for the entry layout,
 * Tables 8-10 for what the V/TV/IV/IntCtl/pass bits do, section 2.2.2.2 for
 * the order of changes.
 *
 * Policy held by this file:
 *  - An all-zero entry is NOT deny: with V=0 the IOMMU forwards the device's
 *    transactions untranslated (Table 8). The deny entry is V=1, TV=0 (the
 *    table walk is terminated and the access target aborted, Table 8 and
 *    Table 44) with IV=1, IntCtl=00b and every pass bit clear (fixed,
 *    arbitrated, LINT0/1, NMI, INIT and ExtInt interrupts target aborted,
 *    Tables 9/10). SMI has no pass bit and is not affected (Table 10).
 *  - A table is filled with the deny entry first; only amd_vi_devtab_assign
 *    replaces one, and only with an entry built here, so every DeviceID
 *    that was never assigned stays denied. DeviceIDs beyond the table end
 *    are denied by the IOMMU itself (section 2.2.2, page 61).
 *  - A built entry leaves everything not asked for in its restrictive
 *    state: I=0 (ATS requests aborted), IoCtl=00b (port I/O aborted),
 *    SysMgt=00b, EX=0 (the exclusion range is not honoured), no guest
 *    translation, no interrupt remapping table.
 *
 * Nothing here writes an IOMMU register or issues the invalidation a
 * change needs after the IOMMU is enabled; see amd_vi_enable.h.
 *
 * Freestanding: <stddef.h>/<stdint.h> only, no library calls.
 */
#include <stddef.h>
#include <stdint.h>

/** One 256-bit Device Table entry; q[0] holds bits 63:0 (Figure 7). */
typedef struct { uint64_t q[4]; } AmdViDte;

enum {
    AMD_VI_DTE_BYTES = 32,
    AMD_VI_DEVTAB_ENTRIES_PER_PAGE = 128,   /**< 4096 / 32 */
    AMD_VI_DEVTAB_MAX_ENTRIES = 65536,      /**< one per 16-bit DeviceID, 2 MB */
    AMD_VI_DOMAIN_DENY = 0                  /**< DomainID carried by deny entries */
};

/* q[0], Table 7 bits 63:0. */
#define AMD_VI_DTE_V            (UINT64_C(1) << 0)
#define AMD_VI_DTE_TV           (UINT64_C(1) << 1)
#define AMD_VI_DTE_MODE_SHIFT   9
#define AMD_VI_DTE_ROOT_MASK    UINT64_C(0x000ffffffffff000)  /* bits 51:12 */
#define AMD_VI_DTE_IR           (UINT64_C(1) << 61)
#define AMD_VI_DTE_IW           (UINT64_C(1) << 62)
/* q[1], Table 7 bits 127:64. */
#define AMD_VI_DTE_DOMAIN_MASK  UINT64_C(0xffff)              /* bits 79:64 */
/* q[2], Table 7 bits 191:128. */
#define AMD_VI_DTE_IV           (UINT64_C(1) << 0)            /* bit 128 */
#define AMD_VI_DTE_INIT_PASS    (UINT64_C(1) << 56)           /* bit 184 */
#define AMD_VI_DTE_EINT_PASS    (UINT64_C(1) << 57)           /* bit 185 */
#define AMD_VI_DTE_NMI_PASS     (UINT64_C(1) << 58)           /* bit 186 */
#define AMD_VI_DTE_INTCTL_SHIFT 60                            /* bits 189:188 */
#define AMD_VI_DTE_LINT0_PASS   (UINT64_C(1) << 62)           /* bit 190 */
#define AMD_VI_DTE_LINT1_PASS   (UINT64_C(1) << 63)           /* bit 191 */

/** What the entry does with the device's interrupt messages. Interrupt
 * remapping (IntCtl=10b) is not offered: no remapping table is built. */
typedef enum {
    /** IV=1, IntCtl=00b, pass bits clear: every interrupt the Device Table
     * controls is target aborted. The safe state, and the deny entry's. */
    AMD_VI_INTR_BLOCK = 0,
    /** IV=1, IntCtl=01b: fixed and arbitrated interrupts are forwarded
     * unmapped (Table 9), and the pass bits named in @c pass_setting are
     * set. The device can then raise any vector at any processor; this
     * confines its DMA, not its interrupts. */
    AMD_VI_INTR_FORWARD_UNMAPPED = 1
} AmdViInterruptPolicy;

/** IVHD "DTE setting" bits (Table 106) that amd_vi_dte_build may copy into
 * an entry: INITPass 01h, EIntPass 02h, NMIPass 04h, Lint0Pass 40h,
 * Lint1Pass 80h. SysMgt (30h) and ATCPermit (08h) are not accepted. */
#define AMD_VI_DTE_PASS_SETTING_MASK 0xc7u

/** Why an entry or table request was refused. */
typedef enum {
    AMD_VI_DTE_OK = 0,
    AMD_VI_DTE_NULL_ARGUMENT,
    AMD_VI_DTE_DOMAIN_RESERVED,   /**< DomainID 0 belongs to the deny entry */
    AMD_VI_DTE_MODE,              /**< levels outside 1..max_mode, or max_mode outside 4..6 */
    AMD_VI_DTE_ROOT_ALIGNMENT,    /**< root table address not 4K aligned */
    AMD_VI_DTE_ROOT_RANGE,        /**< root address zero or beyond the physical address width */
    AMD_VI_DTE_INTERRUPT_POLICY,  /**< not an AmdViInterruptPolicy value */
    AMD_VI_DTE_PASS_BITS,         /**< pass_setting has other bits, or is set with BLOCK */
    AMD_VI_DTE_TABLE_SIZE,        /**< entries not a multiple of 128 in 128..65536 */
    AMD_VI_DTE_DEVICE_RANGE       /**< DeviceID beyond the table */
} AmdViDteStatus;

/** Stable name of a status. */
static inline const char *amd_vi_dte_status_name(AmdViDteStatus status)
{
    switch (status) {
    case AMD_VI_DTE_OK: return "OK";
    case AMD_VI_DTE_NULL_ARGUMENT: return "NULL_ARGUMENT";
    case AMD_VI_DTE_DOMAIN_RESERVED: return "DOMAIN_RESERVED";
    case AMD_VI_DTE_MODE: return "MODE";
    case AMD_VI_DTE_ROOT_ALIGNMENT: return "ROOT_ALIGNMENT";
    case AMD_VI_DTE_ROOT_RANGE: return "ROOT_RANGE";
    case AMD_VI_DTE_INTERRUPT_POLICY: return "INTERRUPT_POLICY";
    case AMD_VI_DTE_PASS_BITS: return "PASS_BITS";
    case AMD_VI_DTE_TABLE_SIZE: return "TABLE_SIZE";
    case AMD_VI_DTE_DEVICE_RANGE: return "DEVICE_RANGE";
    }
    return "UNKNOWN";
}

/** What to put in the entry of a device that is given a translation. */
typedef struct {
    uint64_t root_spa;     /**< host-physical address of the root I/O page table (amd_vi_pt.h) */
    uint16_t domain_id;    /**< non-zero; devices sharing it must share root and mode (Table 7) */
    uint8_t mode;          /**< page table levels, 1..max_mode (Table 7 Mode) */
    uint8_t max_mode;      /**< 4 + EFR[HATS] of the serving IOMMU: 4, 5 or 6 (MMIO 0030h) */
    uint8_t spa_bits;      /**< IVinfo[PAsize], 13..52 */
    uint8_t allow_read;    /**< non-zero sets IR: DMA reads allowed where the page tables allow */
    uint8_t allow_write;   /**< non-zero sets IW */
    uint8_t interrupts;    /**< AmdViInterruptPolicy */
    uint8_t pass_setting;  /**< FORWARD_UNMAPPED only: Table 106 pass bits to copy */
} AmdViDteRequest;

/** The deny entry (see the file comment). Pure. */
static inline AmdViDte amd_vi_dte_deny(void)
{
    AmdViDte dte;
    dte.q[0] = AMD_VI_DTE_V;
    dte.q[1] = AMD_VI_DOMAIN_DENY;
    dte.q[2] = AMD_VI_DTE_IV;
    dte.q[3] = 0;
    return dte;
}

/**
 * Build the entry for a device that translates through a v1 I/O page table.
 *
 * @param request  Validated in full before anything is produced.
 * @param out      Receives the entry; on refusal it receives the deny
 *                 entry, so a caller that ignores the status installs deny.
 * @return AMD_VI_DTE_OK or the first reason in this order: null argument,
 *         domain, mode, root alignment, root range, interrupt policy,
 *         pass bits.
 *
 * The result has V=1, TV=1, Mode, root pointer, IR/IW as asked, the
 * DomainID, and the interrupt fields of the chosen policy; every other bit
 * is zero. Pure: no memory other than @p out is written.
 */
static inline AmdViDteStatus amd_vi_dte_build(const AmdViDteRequest *request, AmdViDte *out)
{
    uint64_t q2 = AMD_VI_DTE_IV;
    if (!out) return AMD_VI_DTE_NULL_ARGUMENT;
    *out = amd_vi_dte_deny();
    if (!request) return AMD_VI_DTE_NULL_ARGUMENT;
    if (request->domain_id == AMD_VI_DOMAIN_DENY) return AMD_VI_DTE_DOMAIN_RESERVED;
    if (request->max_mode < 4 || request->max_mode > 6 || request->mode < 1 || request->mode > request->max_mode)
        return AMD_VI_DTE_MODE;
    if (request->root_spa & 0xfff) return AMD_VI_DTE_ROOT_ALIGNMENT;
    if (request->spa_bits < 13 || request->spa_bits > 52 || !request->root_spa ||
        (request->root_spa >> request->spa_bits))
        return AMD_VI_DTE_ROOT_RANGE;
    if (request->interrupts == AMD_VI_INTR_FORWARD_UNMAPPED) {
        const unsigned pass = request->pass_setting;
        if (pass & ~AMD_VI_DTE_PASS_SETTING_MASK) return AMD_VI_DTE_PASS_BITS;
        q2 |= UINT64_C(1) << AMD_VI_DTE_INTCTL_SHIFT;
        if (pass & 0x01) q2 |= AMD_VI_DTE_INIT_PASS;
        if (pass & 0x02) q2 |= AMD_VI_DTE_EINT_PASS;
        if (pass & 0x04) q2 |= AMD_VI_DTE_NMI_PASS;
        if (pass & 0x40) q2 |= AMD_VI_DTE_LINT0_PASS;
        if (pass & 0x80) q2 |= AMD_VI_DTE_LINT1_PASS;
    } else if (request->interrupts != AMD_VI_INTR_BLOCK) {
        return AMD_VI_DTE_INTERRUPT_POLICY;
    } else if (request->pass_setting) {
        return AMD_VI_DTE_PASS_BITS;
    }
    out->q[0] = AMD_VI_DTE_V | AMD_VI_DTE_TV | ((uint64_t)request->mode << AMD_VI_DTE_MODE_SHIFT) |
                request->root_spa | (request->allow_read ? AMD_VI_DTE_IR : 0) |
                (request->allow_write ? AMD_VI_DTE_IW : 0);
    out->q[1] = request->domain_id;
    out->q[2] = q2;
    out->q[3] = 0;
    return AMD_VI_DTE_OK;
}

/* entries must be whole 4K pages of entries, at most one per DeviceID. */
static inline int amd_vi_devtab_entries_valid(uint32_t entries)
{
    return entries >= AMD_VI_DEVTAB_ENTRIES_PER_PAGE && entries <= AMD_VI_DEVTAB_MAX_ENTRIES &&
           entries % AMD_VI_DEVTAB_ENTRIES_PER_PAGE == 0;
}

/**
 * Size[8:0] of the Device Table Base Address Register (MMIO 0000h, page
 * 214): the table is (Size + 1) * 4 Kbytes.
 * @param entries  Table length in entries.
 * @param size     Receives the field value on OK; untouched otherwise.
 */
static inline AmdViDteStatus amd_vi_devtab_size_field(uint32_t entries, uint32_t *size)
{
    if (!size) return AMD_VI_DTE_NULL_ARGUMENT;
    if (!amd_vi_devtab_entries_valid(entries)) return AMD_VI_DTE_TABLE_SIZE;
    *size = entries / AMD_VI_DEVTAB_ENTRIES_PER_PAGE - 1;
    return AMD_VI_DTE_OK;
}

/**
 * Fill a Device Table with the deny entry.
 *
 * @param table    Host-virtual view of @p entries entries of 4K-aligned
 *                 system memory the hypervisor owns. Must not yet be
 *                 visible to an enabled IOMMU: this is construction, not an
 *                 update (no invalidation is issued).
 * @param entries  A multiple of 128 in 128..65536. A table shorter than
 *                 65536 still denies the DeviceIDs it does not reach.
 * @return OK, NULL_ARGUMENT or TABLE_SIZE; nothing is written on refusal.
 */
static inline AmdViDteStatus amd_vi_devtab_init(AmdViDte *table, uint32_t entries)
{
    const AmdViDte deny = amd_vi_dte_deny();
    if (!table) return AMD_VI_DTE_NULL_ARGUMENT;
    if (!amd_vi_devtab_entries_valid(entries)) return AMD_VI_DTE_TABLE_SIZE;
    for (uint32_t i = 0; i < entries; ++i) table[i] = deny;
    return AMD_VI_DTE_OK;
}

/**
 * Give one DeviceID a translation.
 *
 * @param table      A table initialised by amd_vi_devtab_init.
 * @param entries    Its length.
 * @param device_id  Device Table index: the source DeviceID the IOMMU sees
 *                   (AmdViDeviceScope.source_id), not necessarily the
 *                   device's own bus:device.function.
 * @param request    As for amd_vi_dte_build.
 * @return OK, or the refusal; on refusal the table is unchanged.
 *
 * The four quadwords are stored one 64-bit write each, the one holding V
 * and TV last (section 2.2.2.2: "the values of TV and V must be in the
 * final change"). If the IOMMU is already enabled the caller must follow
 * with INVALIDATE_DEVTAB_ENTRY for @p device_id and a COMPLETION_WAIT
 * (section 2.4.2) before relying on the new entry; until then the IOMMU may
 * still use the cached deny entry.
 */
static inline AmdViDteStatus amd_vi_devtab_assign(AmdViDte *table, uint32_t entries, uint16_t device_id,
                                                  const AmdViDteRequest *request)
{
    AmdViDte dte;
    AmdViDteStatus status;
    volatile uint64_t *slot;
    if (!table) return AMD_VI_DTE_NULL_ARGUMENT;
    if (!amd_vi_devtab_entries_valid(entries)) return AMD_VI_DTE_TABLE_SIZE;
    if (device_id >= entries) return AMD_VI_DTE_DEVICE_RANGE;
    status = amd_vi_dte_build(request, &dte);
    if (status != AMD_VI_DTE_OK) return status;
    slot = table[device_id].q;
    slot[3] = dte.q[3];
    slot[1] = dte.q[1];
    slot[2] = dte.q[2];
    slot[0] = dte.q[0];
    return AMD_VI_DTE_OK;
}

/**
 * Return one DeviceID to the deny entry.
 *
 * Stores the quadword holding V/TV first, so translation stops with a
 * single 64-bit write, then the interrupt and domain quadwords. If the
 * IOMMU is enabled the caller must follow with INVALIDATE_DEVTAB_ENTRY for
 * @p device_id, INVALIDATE_IOMMU_PAGES for the DomainID the device leaves
 * and a COMPLETION_WAIT (section 2.4.2); the device can use cached
 * translations until that completes.
 *
 * @return OK, NULL_ARGUMENT, TABLE_SIZE or DEVICE_RANGE.
 */
static inline AmdViDteStatus amd_vi_devtab_revoke(AmdViDte *table, uint32_t entries, uint16_t device_id)
{
    const AmdViDte deny = amd_vi_dte_deny();
    volatile uint64_t *slot;
    if (!table) return AMD_VI_DTE_NULL_ARGUMENT;
    if (!amd_vi_devtab_entries_valid(entries)) return AMD_VI_DTE_TABLE_SIZE;
    if (device_id >= entries) return AMD_VI_DTE_DEVICE_RANGE;
    slot = table[device_id].q;
    slot[0] = deny.q[0];
    slot[2] = deny.q[2];
    slot[1] = deny.q[1];
    slot[3] = deny.q[3];
    return AMD_VI_DTE_OK;
}

#endif
