#ifndef HV_AMD_VI_ENABLE_H
#define HV_AMD_VI_ENABLE_H

/** @file
 * AMD-Vi start-up sequence and the invalidation commands that must follow
 * a table change, written against an MMIO provider so the same code runs
 * on a host-side fake and, later, on real registers.
 * AMD I/O Virtualization Technology (IOMMU) Specification, 48882 rev 3.11:
 * section 2.3.1 (page 120) for the start order, section 2.4 (pages 122-139)
 * for the command buffer and commands, section 3.4 (pages 214-256) for the
 * registers.
 *
 * Model limits, stated so nobody reads more into a green test:
 *  - Nothing in this wave calls these functions from the boot path, and no
 *    IOMMU has been enabled with them. The provider in the tests is a fake.
 *  - One unit at a time, no interrupts from the IOMMU (completion is
 *    polled through the COMPLETION_WAIT store), no PPR/GA logs, no event
 *    log reader, no exclusion range, no Device Table segmentation, no
 *    suspend/resume, no SEV-SNP (which locks and repurposes MMIO 0020h/
 *    0028h, section 2.12.2).
 *  - A unit that is already enabled, whose control register holds
 *    features this file does not know, or whose status register still
 *    reports the command buffer or the event log running, is refused, not
 *    taken over.
 *  - A start that fails after the enable write is not rolled back and
 *    leaves a unit this file cannot manage. Nothing here establishes what
 *    such a unit does with a device's DMA.
 *
 * Freestanding: <stddef.h>/<stdint.h> only, no library calls.
 */
#include <stddef.h>
#include <stdint.h>
#include "amd_vi_ivrs.h"
#include "amd_vi_dte.h"
#include "amd_vi_pt.h"

/** MMIO register offsets (section 3.4). */
enum {
    AMD_VI_MMIO_DEVTAB_BASE = 0x0000,  /* page 214 */
    AMD_VI_MMIO_COMMAND_BASE = 0x0008, /* page 215 */
    AMD_VI_MMIO_EVENT_BASE = 0x0010,   /* page 216 */
    AMD_VI_MMIO_CONTROL = 0x0018,      /* page 217 */
    AMD_VI_MMIO_EXCLUSION_BASE = 0x0020,  /* page 223 */
    AMD_VI_MMIO_EXCLUSION_LIMIT = 0x0028, /* page 224 */
    AMD_VI_MMIO_EFR = 0x0030,          /* page 225 */
    AMD_VI_MMIO_COMMAND_HEAD = 0x2000, /* page 252 */
    AMD_VI_MMIO_COMMAND_TAIL = 0x2008,
    AMD_VI_MMIO_EVENT_HEAD = 0x2010,   /* page 253 */
    AMD_VI_MMIO_EVENT_TAIL = 0x2018,   /* page 254 */
    AMD_VI_MMIO_STATUS = 0x2020        /* page 254 */
};

/* Control register, MMIO 0018h (pages 217-222). */
#define AMD_VI_CONTROL_IOMMU_EN      (UINT64_C(1) << 0)
#define AMD_VI_CONTROL_HT_TUN_EN     (UINT64_C(1) << 1)
#define AMD_VI_CONTROL_EVENT_LOG_EN  (UINT64_C(1) << 2)
#define AMD_VI_CONTROL_PASS_PW       (UINT64_C(1) << 8)
#define AMD_VI_CONTROL_RES_PASS_PW   (UINT64_C(1) << 9)
#define AMD_VI_CONTROL_COHERENT      (UINT64_C(1) << 10)
#define AMD_VI_CONTROL_ISOC          (UINT64_C(1) << 11)
#define AMD_VI_CONTROL_CMD_BUF_EN    (UINT64_C(1) << 12)
#define AMD_VI_CONTROL_BLK_STOP_MRK  (UINT64_C(1) << 41)  /* reset value 1 where supported */
/** CRW, bits 21:18 (page 220): "Software may safely write 0h to this field,
 * but should ignore the value read." Not judged on a read, written as 0. */
#define AMD_VI_CONTROL_CRW           (UINT64_C(0xf) << 18)
/** The five link settings the IVHD Flags recommend (Table 97). */
#define AMD_VI_CONTROL_IVHD_BITS (AMD_VI_CONTROL_HT_TUN_EN | AMD_VI_CONTROL_PASS_PW | AMD_VI_CONTROL_RES_PASS_PW | \
                                  AMD_VI_CONTROL_COHERENT | AMD_VI_CONTROL_ISOC)
/** Bits that may be set in a disabled unit's control register without the
 * start being refused: the link settings, the one feature that resets to 1,
 * and the field whose read value is to be ignored. Anything else was turned
 * on by firmware and is not understood here; refusing it is this file's
 * choice, not a rule of the specification. */
#define AMD_VI_CONTROL_EXPECTED_BEFORE (AMD_VI_CONTROL_IVHD_BITS | AMD_VI_CONTROL_BLK_STOP_MRK | AMD_VI_CONTROL_CRW)

/* Status register, MMIO 2020h (section 3.4.16, pages 254-256). */
#define AMD_VI_STATUS_EVENT_LOG_RUN  (UINT64_C(1) << 3)
#define AMD_VI_STATUS_CMD_BUF_RUN    (UINT64_C(1) << 4)

/* Extended Feature Register, MMIO 0030h (pages 225-228). */
#define AMD_VI_EFR_IA_SUP            (UINT64_C(1) << 6)
#define AMD_VI_EFR_HATS_SHIFT        10
#define AMD_VI_EFR_HATS_MASK         UINT64_C(3)

/** Command opcodes, bits 63:60 of the first quadword (section 2.4). */
enum {
    AMD_VI_CMD_COMPLETION_WAIT = 1,          /* 2.4.1 */
    AMD_VI_CMD_INVALIDATE_DEVTAB_ENTRY = 2,  /* 2.4.2 */
    AMD_VI_CMD_INVALIDATE_IOMMU_PAGES = 3,   /* 2.4.3 */
    AMD_VI_CMD_INVALIDATE_IOMMU_ALL = 8      /* 2.4.8 */
};

/** Register access. Offsets are multiples of 8 and every access is 64 bits
 * wide (section 3.4: aligned, at most 64 bits). On hardware the provider
 * maps AmdViIommu.mmio_base; nothing here forms that pointer itself. */
typedef struct {
    uint64_t (*read64)(void *context, uint32_t offset);
    void (*write64)(void *context, uint32_t offset, uint64_t value);
    void *context;
} AmdViMmio;

/** Why a start or a command batch was refused or failed. */
typedef enum {
    AMD_VI_ENABLE_OK = 0,
    AMD_VI_ENABLE_NULL_ARGUMENT,
    /* Required capability absent; no register was touched. */
    AMD_VI_ENABLE_NO_EFR,             /**< unit described without an EFR image (IVHD 10h, IVinfo[EFRSup]=0) */
    AMD_VI_ENABLE_HAT_DISABLED,       /**< IVHD Attributes[HATDis]: no host address translation */
    AMD_VI_ENABLE_HATS_RESERVED,      /**< EFR[HATS] = 11b */
    AMD_VI_ENABLE_LEVEL_UNSUPPORTED,  /**< root level above 4 + EFR[HATS] */
    /* Configuration; no register was touched. */
    AMD_VI_ENABLE_DEVICE_TABLE,       /**< size or address not acceptable */
    AMD_VI_ENABLE_COMMAND_BUFFER,     /**< entries not a power of two in 256..32768, or address */
    AMD_VI_ENABLE_EVENT_LOG,          /**< same rule as the command buffer */
    AMD_VI_ENABLE_WAIT_CELL,          /**< completion store cell missing or not 8-byte aligned */
    AMD_VI_ENABLE_OVERLAP,            /**< two of the four structures share memory */
    AMD_VI_ENABLE_POLL_BUDGET,        /**< zero polls allowed */
    /* Observed on the registers. */
    AMD_VI_ENABLE_EFR_MISMATCH,       /**< MMIO EFR[HATS] differs from the IVHD image: wrong unit? nothing written */
    AMD_VI_ENABLE_ALREADY_ENABLED,    /**< IommuEn, CmdBufEn or EventLogEn already set; nothing written */
    AMD_VI_ENABLE_CONTROL_UNEXPECTED, /**< control holds bits outside AMD_VI_CONTROL_EXPECTED_BEFORE; nothing written */
    AMD_VI_ENABLE_NOT_QUIESCENT,      /**< control shows the unit disabled, status still has CmdBufRun or EventLogRun; nothing written */
    AMD_VI_ENABLE_NOT_RUNNING,        /**< CmdBufRun/EventLogRun did not come up after the enable write */
    AMD_VI_ENABLE_NOT_ENABLED,        /**< command requested on a unit amd_vi_enable did not start */
    AMD_VI_ENABLE_RING_FULL,          /**< no free command slot */
    AMD_VI_ENABLE_COMMAND_HALTED,     /**< CmdBufRun dropped while waiting: a command was rejected */
    AMD_VI_ENABLE_COMPLETION_TIMEOUT  /**< COMPLETION_WAIT store not seen within the poll budget */
} AmdViEnableStatus;

/** Stable name of a status. */
static inline const char *amd_vi_enable_status_name(AmdViEnableStatus status)
{
    switch (status) {
    case AMD_VI_ENABLE_OK: return "OK";
    case AMD_VI_ENABLE_NULL_ARGUMENT: return "NULL_ARGUMENT";
    case AMD_VI_ENABLE_NO_EFR: return "NO_EFR";
    case AMD_VI_ENABLE_HAT_DISABLED: return "HAT_DISABLED";
    case AMD_VI_ENABLE_HATS_RESERVED: return "HATS_RESERVED";
    case AMD_VI_ENABLE_LEVEL_UNSUPPORTED: return "LEVEL_UNSUPPORTED";
    case AMD_VI_ENABLE_DEVICE_TABLE: return "DEVICE_TABLE";
    case AMD_VI_ENABLE_COMMAND_BUFFER: return "COMMAND_BUFFER";
    case AMD_VI_ENABLE_EVENT_LOG: return "EVENT_LOG";
    case AMD_VI_ENABLE_WAIT_CELL: return "WAIT_CELL";
    case AMD_VI_ENABLE_OVERLAP: return "OVERLAP";
    case AMD_VI_ENABLE_POLL_BUDGET: return "POLL_BUDGET";
    case AMD_VI_ENABLE_EFR_MISMATCH: return "EFR_MISMATCH";
    case AMD_VI_ENABLE_ALREADY_ENABLED: return "ALREADY_ENABLED";
    case AMD_VI_ENABLE_CONTROL_UNEXPECTED: return "CONTROL_UNEXPECTED";
    case AMD_VI_ENABLE_NOT_QUIESCENT: return "NOT_QUIESCENT";
    case AMD_VI_ENABLE_NOT_RUNNING: return "NOT_RUNNING";
    case AMD_VI_ENABLE_NOT_ENABLED: return "NOT_ENABLED";
    case AMD_VI_ENABLE_RING_FULL: return "RING_FULL";
    case AMD_VI_ENABLE_COMMAND_HALTED: return "COMMAND_HALTED";
    case AMD_VI_ENABLE_COMPLETION_TIMEOUT: return "COMPLETION_TIMEOUT";
    }
    return "UNKNOWN";
}

/** Everything amd_vi_enable needs. All four memory areas are system memory
 * the hypervisor owns; "spa" fields are host-physical, pointer fields are
 * the hypervisor's own view of the same memory. */
typedef struct {
    const AmdViIommu *iommu;         /**< the unit, from a parsed IVRS */
    AmdViMmio mmio;                  /**< access to that unit's registers */
    uint64_t device_table_spa;       /**< 4K aligned; already built (amd_vi_devtab_init/assign) */
    uint32_t device_table_entries;   /**< multiple of 128 in 128..65536 */
    uint32_t command_entries;        /**< power of two, 256..32768 (16 bytes each) */
    uint64_t *command_ring;          /**< command_entries * 2 quadwords */
    uint64_t command_ring_spa;       /**< 4K aligned */
    uint64_t event_log_spa;          /**< 4K aligned, event_entries * 16 bytes, zeroed */
    uint32_t event_entries;          /**< power of two, 256..32768 */
    uint32_t poll_budget;            /**< status/store polls per wait, non-zero */
    volatile uint64_t *wait_cell;    /**< COMPLETION_WAIT stores its data here */
    uint64_t wait_cell_spa;          /**< 8-byte aligned */
    const uint16_t *domains;         /**< DomainIDs in use, for the start-up flush without IASup */
    uint32_t domain_count;
    uint8_t root_level;              /**< highest DTE Mode in the Device Table */
    uint8_t spa_bits;                /**< IVinfo[PAsize], 13..52 */
} AmdViEnableConfig;

/** A started unit. Fill by amd_vi_enable only. */
typedef struct {
    AmdViMmio mmio;
    uint64_t *command_ring;
    volatile uint64_t *wait_cell;
    uint64_t wait_cell_spa;
    uint64_t wait_value;        /**< last COMPLETION_WAIT store data; never zero once used */
    uint64_t control_before;    /**< control register as found */
    uint32_t ring_bytes;
    uint32_t tail;              /**< byte offset of the next free command slot */
    uint32_t poll_budget;
    uint8_t ia_sup;             /**< EFR[IASup] of the IVHD image */
    uint8_t enabled;            /**< 1 once the enable write was made and both Run bits seen */
} AmdViUnit;

/* 256..32768 entries, power of two: ComLen/EventLen = log2(entries), 8..15
 * (MMIO 0008h/0010h bits 59:56). Returns 0 for an unacceptable count. */
static inline unsigned amd_vi_ring_length_code(uint32_t entries)
{
    unsigned code = 0;
    if (entries < 256 || entries > 32768 || (entries & (entries - 1))) return 0;
    while ((UINT32_C(1) << code) != entries) ++code;
    return code;
}

static inline int amd_vi_area_ok(uint64_t spa, uint64_t bytes, unsigned spa_bits)
{
    return spa && !(spa & 0xfff) && spa + (bytes - 1) >= spa && !((spa + (bytes - 1)) >> spa_bits);
}

/**
 * Capability gate: can this unit serve v1 page tables of @p root_level?
 * Reads only the IVRS description (which overrides the hardware registers,
 * chapter 5 page 288); touches no register.
 * @return OK, NULL_ARGUMENT, NO_EFR, HAT_DISABLED, HATS_RESERVED or
 *         LEVEL_UNSUPPORTED.
 */
static inline AmdViEnableStatus amd_vi_check_capability(const AmdViIommu *iommu, unsigned root_level)
{
    unsigned hats;
    if (!iommu) return AMD_VI_ENABLE_NULL_ARGUMENT;
    if (!iommu->efr_valid) return AMD_VI_ENABLE_NO_EFR;
    if (iommu->attributes & AMD_VI_IVHD_ATTR_HAT_DIS) return AMD_VI_ENABLE_HAT_DISABLED;
    hats = (unsigned)((iommu->efr >> AMD_VI_EFR_HATS_SHIFT) & AMD_VI_EFR_HATS_MASK);
    if (hats == 3) return AMD_VI_ENABLE_HATS_RESERVED;
    if (root_level < 1 || root_level > 4 + hats) return AMD_VI_ENABLE_LEVEL_UNSUPPORTED;
    return AMD_VI_ENABLE_OK;
}

/**
 * Add the unit's own memory areas to a domain policy as hypervisor-private:
 * a device that could write the Device Table, the command buffer, the event
 * log or the completion cell could undo its own confinement. Call for every
 * policy whose tree will be reachable through this unit, before the tree is
 * created: amd_vi_pt_init seals the policy.
 * @return OK, NULL_ARGUMENT, or the amd_vi_pt_policy_add_private result of
 *         the first failure (POLICY_SEALED when a tree already exists).
 */
static inline AmdViPtStatus amd_vi_enable_add_private(const AmdViEnableConfig *config, AmdViPtPolicy *policy)
{
    AmdViPtStatus status;
    if (!config || !policy) return AMD_VI_PT_NULL_ARGUMENT;
    status = amd_vi_pt_policy_add_private(policy, config->device_table_spa,
                                          (uint64_t)config->device_table_entries * AMD_VI_DTE_BYTES);
    if (status == AMD_VI_PT_OK)
        status = amd_vi_pt_policy_add_private(policy, config->command_ring_spa, (uint64_t)config->command_entries * 16);
    if (status == AMD_VI_PT_OK)
        status = amd_vi_pt_policy_add_private(policy, config->event_log_spa, (uint64_t)config->event_entries * 16);
    if (status == AMD_VI_PT_OK) status = amd_vi_pt_policy_add_private(policy, config->wait_cell_spa, 8);
    return status;
}

/* Free command slots, keeping tail != head after the add (MMIO 2008h: a
 * tail advanced onto the head is undefined). */
static inline uint32_t amd_vi_ring_free(const AmdViUnit *unit)
{
    const uint32_t head = (uint32_t)unit->mmio.read64(unit->mmio.context, AMD_VI_MMIO_COMMAND_HEAD) & UINT32_C(0x7fff0);
    return ((head - unit->tail - 16) & (unit->ring_bytes - 1)) / 16;
}

/* Store one command at the tail. The tail register is not written here:
 * amd_vi_complete publishes a whole batch at once. */
static inline AmdViEnableStatus amd_vi_queue(AmdViUnit *unit, uint64_t q0, uint64_t q1)
{
    volatile uint64_t *slot;
    if (!amd_vi_ring_free(unit)) return AMD_VI_ENABLE_RING_FULL;
    slot = unit->command_ring + unit->tail / 8;
    slot[0] = q0;
    slot[1] = q1;
    unit->tail = (unit->tail + 16) & (unit->ring_bytes - 1);
    return AMD_VI_ENABLE_OK;
}

/* Append a COMPLETION_WAIT with s=1 (Figure 44), publish the batch by
 * writing the tail register, and poll until the IOMMU has stored the data:
 * every older command has then finished (section 2.4.1). */
static inline AmdViEnableStatus amd_vi_complete(AmdViUnit *unit)
{
    AmdViEnableStatus status;
    const uint64_t value = ++unit->wait_value ? unit->wait_value : ++unit->wait_value;
    *unit->wait_cell = 0;
    status = amd_vi_queue(unit, ((uint64_t)AMD_VI_CMD_COMPLETION_WAIT << 60) |
                                    (unit->wait_cell_spa & UINT64_C(0x000ffffffffffff8)) | 1, value);
    if (status != AMD_VI_ENABLE_OK) return status;
    unit->mmio.write64(unit->mmio.context, AMD_VI_MMIO_COMMAND_TAIL, unit->tail);
    for (uint32_t poll = 0; poll < unit->poll_budget; ++poll) {
        if (*unit->wait_cell == value) return AMD_VI_ENABLE_OK;
        if (!(unit->mmio.read64(unit->mmio.context, AMD_VI_MMIO_STATUS) & AMD_VI_STATUS_CMD_BUF_RUN))
            return AMD_VI_ENABLE_COMMAND_HALTED;
    }
    return AMD_VI_ENABLE_COMPLETION_TIMEOUT;
}

/* Queue a command, first completing the pending batch when the ring could
 * not also hold the COMPLETION_WAIT that must end it. */
static inline AmdViEnableStatus amd_vi_queue_batched(AmdViUnit *unit, uint64_t q0, uint64_t q1)
{
    if (amd_vi_ring_free(unit) < 2) {
        const AmdViEnableStatus status = amd_vi_complete(unit);
        if (status != AMD_VI_ENABLE_OK) return status;
    }
    return amd_vi_queue(unit, q0, q1);
}

/* INVALIDATE_DEVTAB_ENTRY (Figure 45): DeviceID in bits 15:0. */
static inline AmdViEnableStatus amd_vi_queue_devtab(AmdViUnit *unit, uint16_t device_id)
{
    return amd_vi_queue_batched(unit, ((uint64_t)AMD_VI_CMD_INVALIDATE_DEVTAB_ENTRY << 60) | device_id, 0);
}

/* INVALIDATE_IOMMU_PAGES (Figure 46) for a whole domain: S=1, PDE=1,
 * Address[63:12] = 7_FFFF_FFFF_FFFFh (section 2.4.3 software note). */
static inline AmdViEnableStatus amd_vi_queue_domain(AmdViUnit *unit, uint16_t domain_id)
{
    return amd_vi_queue_batched(unit, ((uint64_t)AMD_VI_CMD_INVALIDATE_IOMMU_PAGES << 60) | ((uint64_t)domain_id << 32),
                                UINT64_C(0x7ffffffffffff000) | 3);
}

/**
 * Start one IOMMU.
 *
 * Preconditions: the Device Table at @c device_table_spa is complete
 * (every entry deny or assigned, page tables built, unity ranges mapped),
 * the command ring and event log are zeroed, and all four areas are private
 * in every domain policy (amd_vi_enable_add_private). The IOMMU must be
 * disabled, as firmware leaves it without pre-boot DMA protection, and
 * quiescent.
 *
 * Disabled and quiescent are two observations. Control (0018h) holds what
 * software last asked for; Status (2020h) holds what the unit is doing.
 * After CmdBufEn is cleared "commands previously fetched are completed"
 * (MMIO 0018h, page 221), and CmdBufRun "does not change to 0 until
 * command processing stops for cause" (MMIO 2020h, page 256). Writing the
 * command head pointer while CmdBufRun = 1 or the event tail pointer while
 * EventLogRun = 1 is undefined (section 3.4.15, pages 252 and 254), as is
 * changing the event log base while EventLogRun = 1 (MMIO 0010h, page
 * 216); "CmdBufRun must be 0b to modify the command buffer registers
 * properly" (section 2.4, page 123). So clear enable bits alone do not
 * license step 3: both Run bits must read 0 as well. Status is read once;
 * a caller that expects the unit to drain may call again. The text read
 * for this file does not say that a Run bit clears when its enable bit is
 * cleared; on a unit where it stays set the start is refused every time,
 * and this file has no means to stop the unit. PprLogRun and GALogRun are
 * not examined: this file writes none of those logs' registers, and their
 * enable bits are refused as unknown control bits.
 *
 * Sequence, in this order (section 2.3.1):
 *  1. capability gate on the IVHD image (amd_vi_check_capability) and
 *     configuration checks: no register access;
 *  2. read EFR (0030h), Control (0018h) and Status (2020h), in that order,
 *     stopping at the first refusal: a HATS mismatch (EFR_MISMATCH), a unit
 *     that is already enabled (ALREADY_ENABLED), unknown control bits
 *     (CONTROL_UNEXPECTED), a disabled unit whose Status still reports
 *     CmdBufRun or EventLogRun (NOT_QUIESCENT): nothing written;
 *  3. write Device Table Base (0000h); Command Buffer Base (0008h), head
 *     (2000h) and tail (2008h) = 0; exclusion base and limit (0020h, 0028h)
 *     = 0, so no range bypasses translation; Event Log Base (0010h), head
 *     (2010h) and tail (2018h) = 0;
 *  4. one write of Control with EventLogEn, CmdBufEn, IommuEn and the link
 *     settings the IVHD Flags recommend (Table 97);
 *  5. poll Status (2020h) for CmdBufRun and EventLogRun;
 *  6. flush what the unit may have cached before: INVALIDATE_IOMMU_ALL when
 *     EFR[IASup], else INVALIDATE_DEVTAB_ENTRY for every Device Table index
 *     followed by INVALIDATE_IOMMU_PAGES for every listed domain (that
 *     order, section 2.4.11.1); then COMPLETION_WAIT and wait for its store.
 *
 * @param unit    Receives the running state; @c enabled is 1 only on OK.
 * @param config  See AmdViEnableConfig; not retained.
 * @return OK or the reason. Refusals in steps 1-2 leave the unit exactly
 *         as found. A failure in steps 5-6 (NOT_RUNNING, RING_FULL,
 *         COMMAND_HALTED, COMPLETION_TIMEOUT) leaves the registers as
 *         steps 3-4 wrote them, IommuEn included; nothing is rolled back
 *         and @c enabled stays 0. That state is unmanaged, and no claim is
 *         made about it: the start-up flush did not complete, so what the
 *         unit cached before may still be in use, and command processing
 *         or event logging may not be running. The caller must not treat
 *         any device behind the unit as isolated.
 */
static inline AmdViEnableStatus amd_vi_enable(AmdViUnit *unit, const AmdViEnableConfig *config)
{
    AmdViEnableStatus status;
    uint64_t control, efr, device_table_bytes, command_bytes, event_bytes;
    const uint64_t run = AMD_VI_STATUS_CMD_BUF_RUN | AMD_VI_STATUS_EVENT_LOG_RUN;
    uint32_t size_field = 0;
    unsigned command_code, event_code;
    const AmdViMmio *mmio;

    if (!unit) return AMD_VI_ENABLE_NULL_ARGUMENT;
    unit->enabled = 0;
    if (!config || !config->mmio.read64 || !config->mmio.write64) return AMD_VI_ENABLE_NULL_ARGUMENT;
    status = amd_vi_check_capability(config->iommu, config->root_level);
    if (status != AMD_VI_ENABLE_OK) return status;

    device_table_bytes = (uint64_t)config->device_table_entries * AMD_VI_DTE_BYTES;
    command_bytes = (uint64_t)config->command_entries * 16;
    event_bytes = (uint64_t)config->event_entries * 16;
    command_code = amd_vi_ring_length_code(config->command_entries);
    event_code = amd_vi_ring_length_code(config->event_entries);
    if (config->spa_bits < 13 || config->spa_bits > 52 ||
        amd_vi_devtab_size_field(config->device_table_entries, &size_field) != AMD_VI_DTE_OK ||
        !amd_vi_area_ok(config->device_table_spa, device_table_bytes, config->spa_bits))
        return AMD_VI_ENABLE_DEVICE_TABLE;
    if (!command_code || !config->command_ring ||
        !amd_vi_area_ok(config->command_ring_spa, command_bytes, config->spa_bits))
        return AMD_VI_ENABLE_COMMAND_BUFFER;
    if (!event_code || !amd_vi_area_ok(config->event_log_spa, event_bytes, config->spa_bits))
        return AMD_VI_ENABLE_EVENT_LOG;
    if (!config->wait_cell || !config->wait_cell_spa || (config->wait_cell_spa & 7) ||
        ((config->wait_cell_spa + 7) >> config->spa_bits))
        return AMD_VI_ENABLE_WAIT_CELL;
    if (amd_vi_ranges_meet(config->device_table_spa, config->device_table_spa + device_table_bytes - 1,
                           config->command_ring_spa, config->command_ring_spa + command_bytes - 1) ||
        amd_vi_ranges_meet(config->device_table_spa, config->device_table_spa + device_table_bytes - 1,
                           config->event_log_spa, config->event_log_spa + event_bytes - 1) ||
        amd_vi_ranges_meet(config->command_ring_spa, config->command_ring_spa + command_bytes - 1,
                           config->event_log_spa, config->event_log_spa + event_bytes - 1) ||
        amd_vi_ranges_meet(config->wait_cell_spa, config->wait_cell_spa + 7,
                           config->device_table_spa, config->device_table_spa + device_table_bytes - 1) ||
        amd_vi_ranges_meet(config->wait_cell_spa, config->wait_cell_spa + 7,
                           config->command_ring_spa, config->command_ring_spa + command_bytes - 1) ||
        amd_vi_ranges_meet(config->wait_cell_spa, config->wait_cell_spa + 7,
                           config->event_log_spa, config->event_log_spa + event_bytes - 1))
        return AMD_VI_ENABLE_OVERLAP;
    if (!config->poll_budget) return AMD_VI_ENABLE_POLL_BUDGET;
    if (config->domain_count && !config->domains) return AMD_VI_ENABLE_NULL_ARGUMENT;

    mmio = &config->mmio;
    efr = mmio->read64(mmio->context, AMD_VI_MMIO_EFR);
    if (((efr ^ config->iommu->efr) >> AMD_VI_EFR_HATS_SHIFT) & AMD_VI_EFR_HATS_MASK) return AMD_VI_ENABLE_EFR_MISMATCH;
    control = mmio->read64(mmio->context, AMD_VI_MMIO_CONTROL);
    if (control & (AMD_VI_CONTROL_IOMMU_EN | AMD_VI_CONTROL_CMD_BUF_EN | AMD_VI_CONTROL_EVENT_LOG_EN))
        return AMD_VI_ENABLE_ALREADY_ENABLED;
    if (control & ~AMD_VI_CONTROL_EXPECTED_BEFORE) return AMD_VI_ENABLE_CONTROL_UNEXPECTED;
    if (mmio->read64(mmio->context, AMD_VI_MMIO_STATUS) & run) return AMD_VI_ENABLE_NOT_QUIESCENT;

    unit->mmio = *mmio;
    unit->command_ring = config->command_ring;
    unit->wait_cell = config->wait_cell;
    unit->wait_cell_spa = config->wait_cell_spa;
    unit->wait_value = 0;
    unit->control_before = control;
    unit->ring_bytes = (uint32_t)command_bytes;
    unit->tail = 0;
    unit->poll_budget = config->poll_budget;
    unit->ia_sup = (config->iommu->efr & AMD_VI_EFR_IA_SUP) ? 1 : 0;

    mmio->write64(mmio->context, AMD_VI_MMIO_DEVTAB_BASE, config->device_table_spa | size_field);
    mmio->write64(mmio->context, AMD_VI_MMIO_COMMAND_BASE, config->command_ring_spa | ((uint64_t)command_code << 56));
    mmio->write64(mmio->context, AMD_VI_MMIO_COMMAND_HEAD, 0);
    mmio->write64(mmio->context, AMD_VI_MMIO_COMMAND_TAIL, 0);
    mmio->write64(mmio->context, AMD_VI_MMIO_EXCLUSION_BASE, 0);
    mmio->write64(mmio->context, AMD_VI_MMIO_EXCLUSION_LIMIT, 0);
    mmio->write64(mmio->context, AMD_VI_MMIO_EVENT_BASE, config->event_log_spa | ((uint64_t)event_code << 56));
    mmio->write64(mmio->context, AMD_VI_MMIO_EVENT_HEAD, 0);
    mmio->write64(mmio->context, AMD_VI_MMIO_EVENT_TAIL, 0);

    control = (control & AMD_VI_CONTROL_BLK_STOP_MRK) | AMD_VI_CONTROL_EVENT_LOG_EN | AMD_VI_CONTROL_CMD_BUF_EN |
              AMD_VI_CONTROL_IOMMU_EN;
    if (config->iommu->flags & AMD_VI_IVHD_FLAG_HT_TUN_EN) control |= AMD_VI_CONTROL_HT_TUN_EN;
    if (config->iommu->flags & AMD_VI_IVHD_FLAG_PASS_PW) control |= AMD_VI_CONTROL_PASS_PW;
    if (config->iommu->flags & AMD_VI_IVHD_FLAG_RES_PASS_PW) control |= AMD_VI_CONTROL_RES_PASS_PW;
    if (config->iommu->flags & AMD_VI_IVHD_FLAG_ISOC) control |= AMD_VI_CONTROL_ISOC;
    if (config->iommu->flags & AMD_VI_IVHD_FLAG_COHERENT) control |= AMD_VI_CONTROL_COHERENT;
    mmio->write64(mmio->context, AMD_VI_MMIO_CONTROL, control);

    status = AMD_VI_ENABLE_NOT_RUNNING;
    for (uint32_t poll = 0; poll < config->poll_budget; ++poll) {
        if ((mmio->read64(mmio->context, AMD_VI_MMIO_STATUS) & run) == run) {
            status = AMD_VI_ENABLE_OK;
            break;
        }
    }
    if (status != AMD_VI_ENABLE_OK) return status;

    if (unit->ia_sup) {
        status = amd_vi_queue_batched(unit, (uint64_t)AMD_VI_CMD_INVALIDATE_IOMMU_ALL << 60, 0);
    } else {
        for (uint32_t id = 0; id < config->device_table_entries && status == AMD_VI_ENABLE_OK; ++id)
            status = amd_vi_queue_devtab(unit, (uint16_t)id);
        for (uint32_t i = 0; i < config->domain_count && status == AMD_VI_ENABLE_OK; ++i)
            status = amd_vi_queue_domain(unit, config->domains[i]);
    }
    if (status == AMD_VI_ENABLE_OK) status = amd_vi_complete(unit);
    if (status != AMD_VI_ENABLE_OK) return status;
    unit->enabled = 1;
    return AMD_VI_ENABLE_OK;
}

/**
 * Make a Device Table entry change take effect on a running unit.
 *
 * Call after amd_vi_devtab_assign or amd_vi_devtab_revoke for
 * @p device_id. Issues INVALIDATE_DEVTAB_ENTRY for the device, then
 * INVALIDATE_IOMMU_PAGES for the whole of @p domain_id (required when a
 * device leaves a domain, section 2.4.2; harmless when it joins one), then
 * COMPLETION_WAIT, and returns once the completion store is seen. Until
 * then the IOMMU may act on the old entry and old translations.
 *
 * @param domain_id  The DomainID the device left (revoke) or joined
 *                   (assign).
 * @return OK, NULL_ARGUMENT, NOT_ENABLED, RING_FULL, COMMAND_HALTED or
 *         COMPLETION_TIMEOUT. After anything but OK the change must be
 *         treated as not in force.
 */
static inline AmdViEnableStatus amd_vi_sync_device(AmdViUnit *unit, uint16_t device_id, uint16_t domain_id)
{
    AmdViEnableStatus status;
    if (!unit) return AMD_VI_ENABLE_NULL_ARGUMENT;
    if (!unit->enabled) return AMD_VI_ENABLE_NOT_ENABLED;
    status = amd_vi_queue_devtab(unit, device_id);
    if (status == AMD_VI_ENABLE_OK) status = amd_vi_queue_domain(unit, domain_id);
    if (status == AMD_VI_ENABLE_OK) status = amd_vi_complete(unit);
    return status;
}

/**
 * Make a page table change take effect on a running unit.
 *
 * Call after amd_vi_pt_unmap (always) or amd_vi_pt_map (when the unit
 * caches not-present entries). A single 4K page is invalidated by address
 * (S=0, PDE=0); anything larger flushes the whole domain, which the
 * specification always permits (section 2.4.3 implementation note). Then
 * COMPLETION_WAIT; when this returns OK no transaction through the removed
 * translation is in flight (section 2.4.1) and the frames may be reused.
 *
 * @param dva     4K-aligned device virtual address.
 * @param length  Bytes, non-zero.
 * @return as amd_vi_sync_device.
 */
static inline AmdViEnableStatus amd_vi_sync_pages(AmdViUnit *unit, uint16_t domain_id, uint64_t dva, uint64_t length)
{
    AmdViEnableStatus status;
    if (!unit) return AMD_VI_ENABLE_NULL_ARGUMENT;
    if (!unit->enabled) return AMD_VI_ENABLE_NOT_ENABLED;
    if (length == AMD_VI_PT_PAGE_BYTES && !(dva & 0xfff))
        status = amd_vi_queue_batched(unit, ((uint64_t)AMD_VI_CMD_INVALIDATE_IOMMU_PAGES << 60) |
                                                ((uint64_t)domain_id << 32), dva);
    else
        status = amd_vi_queue_domain(unit, domain_id);
    if (status == AMD_VI_ENABLE_OK) status = amd_vi_complete(unit);
    return status;
}

#endif
