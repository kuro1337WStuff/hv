/** @file Host-only attempt gate and failure decisions (boot-chain, Fig. 1).
 * All observations are borrowed snapshots. Results describe choices only:
 * no storage, boot, reset, halt, device or processor operations.
 */
#ifndef HV_BOOT_RECOVERY_H
#define HV_BOOT_RECOVERY_H

#include <Uefi.h>

typedef UINT8 HV_BOOT_BUILD[32];

/** Independent authority, not reconstructed from the records under test.
 * Build is a SHA-256 digest in bytes (all zero means absent). Id counts
 * reserved attempts, never decreases or wraps, and is zero only before the
 * first reservation. Reservation must survive an interrupted attempt write.
 */
typedef struct {
    HV_BOOT_BUILD build;
    UINT64 id;
} HV_BOOT_ID;

/** Fig. 1 specifies 16 bytes, not a serialization. These are model fields;
 * distinct roles prevent a copy of an attempt from serving as its own ack.
 * Build binding is separate evidence, not a truncated digest in the record.
 */
enum { HV_BOOT_ATTEMPT = 1, HV_BOOT_ACK = 2 };
typedef struct {
    UINT32 version;
    UINT32 role;
    UINT64 id;
} HV_BOOT_V1;
_Static_assert(sizeof(HV_BOOT_V1) == 16, "v1 attempt size in bytes");

typedef struct {
    HV_BOOT_V1 record;
    HV_BOOT_BUILD build;
} HV_BOOT_BOUND_RECORD;

/** CHECKED requires a complete, authenticated observation, including its
 * build binding. A legacy marker overrides any coexisting valid data.
 * ABSENT is positive evidence of absence, never a read error.
 */
typedef enum {
    HV_BOOT_UNKNOWN, HV_BOOT_ABSENT, HV_BOOT_UNREADABLE, HV_BOOT_LEGACY,
    HV_BOOT_CORRUPT, HV_BOOT_CHECKED
} HV_BOOT_READ;
typedef struct {
    HV_BOOT_READ status;
    HV_BOOT_BOUND_RECORD value;
} HV_BOOT_OBSERVATION;

typedef enum { HV_BOOT_CONTINUE, HV_BOOT_INITIAL_AUTHORIZED } HV_BOOT_ARM;
typedef enum { HV_BOOT_RECOVER, HV_BOOT_PENDING, HV_BOOT_READY } HV_BOOT_STAGE;
typedef struct {
    HV_BOOT_STAGE stage;
    HV_BOOT_BOUND_RECORD attempt;
} HV_BOOT_GATE;

static inline BOOLEAN hv_boot_known_build(const HV_BOOT_BUILD build)
{
    for (UINTN i = 0; i < sizeof(HV_BOOT_BUILD); ++i)
        if (build[i]) return TRUE;
    return FALSE;
}

static inline BOOLEAN hv_boot_same_build(const HV_BOOT_BUILD a, const HV_BOOT_BUILD b)
{
    for (UINTN i = 0; i < sizeof(HV_BOOT_BUILD); ++i)
        if (a[i] != b[i]) return FALSE;
    return TRUE;
}

/** No padding or unchecked record fields enter the equality decision. */
static inline BOOLEAN hv_boot_matches(const HV_BOOT_BOUND_RECORD *value, UINT32 role,
                                      const HV_BOOT_ID *expected)
{
    return expected->id != 0 && value->record.version == 1 && value->record.role == role &&
           value->record.id == expected->id && hv_boot_same_build(value->build, expected->build);
}

/** Start with independent build and last reserved ordinal. Only one-shot
 * initial authorization plus two proven absences can seed an empty history.
 * Otherwise both records must identify the latest reservation. The ack is
 * evidence of external health checks, never implied by runtime commit.
 * PENDING proposes a successor; it grants no permission to proceed.
 */
static inline HV_BOOT_GATE hv_boot_attempt_begin(const HV_BOOT_ID *last, HV_BOOT_ARM arm,
                                                 const HV_BOOT_OBSERVATION *attempt,
                                                 const HV_BOOT_OBSERVATION *ack)
{
    HV_BOOT_GATE result = {0};
    if (!hv_boot_known_build(last->build)) return result;
    if (arm == HV_BOOT_INITIAL_AUTHORIZED) {
        if (last->id != 0 || attempt->status != HV_BOOT_ABSENT || ack->status != HV_BOOT_ABSENT)
            return result;
    } else if (arm != HV_BOOT_CONTINUE || last->id == MAX_UINT64 ||
               attempt->status != HV_BOOT_CHECKED || ack->status != HV_BOOT_CHECKED ||
               !hv_boot_matches(&attempt->value, HV_BOOT_ATTEMPT, last) ||
               !hv_boot_matches(&ack->value, HV_BOOT_ACK, last)) return result;

    result.stage = HV_BOOT_PENDING;
    result.attempt.record = (HV_BOOT_V1){1, HV_BOOT_ATTEMPT, last->id + 1};
    for (UINTN i = 0; i < sizeof(last->build); ++i) result.attempt.build[i] = last->build[i];
    return result;
}

typedef enum { HV_BOOT_WRITE_UNKNOWN, HV_BOOT_WRITE_FAILED, HV_BOOT_WRITE_CONFIRMED } HV_BOOT_WRITE;

/** Consume the previous gate result exactly once. The caller serializes
 * transitions, reserves the proposed id independently, and supplies evidence
 * of this write and a subsequent independent read. Neither alone suffices.
 * A failed or out-of-order confirmation is terminal for this start.
 */
static inline HV_BOOT_GATE hv_boot_attempt_confirm(const HV_BOOT_GATE *previous,
                                                   const HV_BOOT_ID *reserved, HV_BOOT_WRITE write,
                                                   const HV_BOOT_OBSERVATION *readback)
{
    if (previous->stage != HV_BOOT_PENDING || write != HV_BOOT_WRITE_CONFIRMED ||
        readback->status != HV_BOOT_CHECKED || !hv_boot_known_build(reserved->build) ||
        !hv_boot_matches(&previous->attempt, HV_BOOT_ATTEMPT, reserved) ||
        !hv_boot_matches(&readback->value, HV_BOOT_ATTEMPT, reserved)) return (HV_BOOT_GATE){0};
    return (HV_BOOT_GATE){HV_BOOT_READY, previous->attempt};
}

/** Fig. 1 inset b. The seam describes the actual failure, not an earlier
 * checkpoint. Only positive precommit, complete native rollback plus loader
 * unwind, and proof of no AP launch together allow verified recovery.
 */
typedef enum { HV_BOOT_QUIET, HV_BOOT_LAB_DIAG, HV_BOOT_LAB_DMA } HV_BOOT_MODE;
typedef enum {
    HV_BOOT_SEAM_UNKNOWN, HV_BOOT_PRECOMMIT, HV_BOOT_RECOVERY_RETURNED,
    HV_BOOT_COMMITTED_TERMINAL, HV_BOOT_COMMITTED_OTHER, HV_BOOT_RUNTIME_FATAL
} HV_BOOT_SEAM;
typedef enum {
    HV_BOOT_ROLLBACK_UNKNOWN, HV_BOOT_ROLLBACK_UNSAFE, HV_BOOT_ROLLBACK_COMPLETE
} HV_BOOT_ROLLBACK;
typedef enum {
    HV_BOOT_AP_UNKNOWN, HV_BOOT_AP_POSSIBLE, HV_BOOT_AP_TIMEOUT, HV_BOOT_AP_NONE
} HV_BOOT_AP;

typedef struct {
    HV_BOOT_MODE mode;
    HV_BOOT_SEAM seam;
    HV_BOOT_ROLLBACK rollback;
    HV_BOOT_AP ap;
    BOOLEAN warm_reset_diag; /**< QUIET unsafe rollback: warm first, then cold. */
    const HV_BOOT_ID *active;  /**< Current attempt; NULL if not established. */
    const HV_BOOT_ID *capture; /**< Complete capture authority or NULL. */
    const HV_BOOT_ID *reset;   /**< Complete reset authority or NULL. */
} HV_BOOT_FAILURE;

typedef enum {
    HV_BOOT_HALT, HV_BOOT_VERIFIED_RECOVERY, HV_BOOT_WARM_RESET, HV_BOOT_COLD_RESET,
    HV_BOOT_WARM_THEN_COLD, HV_BOOT_OOB_HARD_RESET, HV_BOOT_RETAIN, HV_BOOT_POLL_RESET
} HV_BOOT_DISPOSITION;

/** Retention requires both independent authorities for this exact attempt. */
static inline BOOLEAN hv_boot_can_retain(const HV_BOOT_FAILURE *f)
{
    return f->active && f->capture && f->reset && f->active->id != 0 &&
           f->active->id == f->capture->id && f->active->id == f->reset->id &&
           hv_boot_known_build(f->active->build) &&
           hv_boot_same_build(f->active->build, f->capture->build) &&
           hv_boot_same_build(f->active->build, f->reset->build);
}

/** Decide only. VERIFIED_RECOVERY requires a separately verified target;
 * a returned recovery cannot recurse. Unknown modes and seams halt.
 */
static inline HV_BOOT_DISPOSITION hv_loader_failure_policy_decide(const HV_BOOT_FAILURE *f)
{
    if (f->mode != HV_BOOT_QUIET && f->mode != HV_BOOT_LAB_DIAG && f->mode != HV_BOOT_LAB_DMA)
        return HV_BOOT_HALT;
    switch (f->seam) {
    case HV_BOOT_PRECOMMIT:
        if (f->rollback == HV_BOOT_ROLLBACK_COMPLETE && f->ap == HV_BOOT_AP_NONE)
            return HV_BOOT_VERIFIED_RECOVERY;
        if (f->mode == HV_BOOT_LAB_DMA)
            return hv_boot_can_retain(f) ? HV_BOOT_RETAIN : HV_BOOT_OOB_HARD_RESET;
        if (f->mode == HV_BOOT_LAB_DIAG) return HV_BOOT_OOB_HARD_RESET;
        return f->warm_reset_diag == TRUE ? HV_BOOT_WARM_THEN_COLD : HV_BOOT_COLD_RESET;
    case HV_BOOT_RECOVERY_RETURNED:
        return f->mode == HV_BOOT_LAB_DIAG ? HV_BOOT_WARM_RESET : HV_BOOT_HALT;
    case HV_BOOT_COMMITTED_TERMINAL:
    case HV_BOOT_COMMITTED_OTHER:
        if (f->mode == HV_BOOT_LAB_DMA) return hv_boot_can_retain(f) ? HV_BOOT_RETAIN : HV_BOOT_HALT;
        if (f->mode == HV_BOOT_LAB_DIAG && f->seam == HV_BOOT_COMMITTED_TERMINAL)
            return HV_BOOT_WARM_RESET;
        return HV_BOOT_COLD_RESET;
    case HV_BOOT_RUNTIME_FATAL:
        if (f->mode == HV_BOOT_LAB_DMA) return HV_BOOT_POLL_RESET;
        return f->mode == HV_BOOT_LAB_DIAG ? HV_BOOT_OOB_HARD_RESET : HV_BOOT_HALT;
    default:
        return HV_BOOT_HALT;
    }
}
#endif
