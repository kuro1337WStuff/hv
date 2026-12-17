/** @file Synthetic, host-only attempt histories and Fig. 1 containment cases. */
#include "../../firmware/hv_boot_recovery.h"
#include <stdio.h>
#include <string.h>

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const HV_BOOT_OBSERVATION absent = { .status = HV_BOOT_ABSENT };
static const HV_BOOT_READ bad_reads[] = {
    HV_BOOT_UNKNOWN, HV_BOOT_ABSENT, HV_BOOT_UNREADABLE, HV_BOOT_LEGACY, HV_BOOT_CORRUPT
};

/** Construct the independently observed record, never from the proposed write. */
static HV_BOOT_OBSERVATION checked(const HV_BOOT_ID *id, UINT32 role)
{
    HV_BOOT_OBSERVATION seen = { .status = HV_BOOT_CHECKED, .value.record = {1, role, id->id} };
    memcpy(seen.value.build, id->build, sizeof(id->build));
    return seen;
}

static int starts(void)
{
    HV_BOOT_ID last = {0};
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_INITIAL_AUTHORIZED, &absent, &absent).stage == HV_BOOT_RECOVER);
    last.build[31] = 0xa5;
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &absent, &absent).stage == HV_BOOT_RECOVER);
    HV_BOOT_OBSERVATION marker = checked(&last, HV_BOOT_ATTEMPT);
    HV_BOOT_OBSERVATION ack = checked(&last, HV_BOOT_ACK);
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &ack).stage == HV_BOOT_RECOVER);
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_INITIAL_AUTHORIZED, &marker, &absent).stage == HV_BOOT_RECOVER);
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_INITIAL_AUTHORIZED, &absent, &ack).stage == HV_BOOT_RECOVER);
    for (UINTN i = 0; i < COUNT(bad_reads); ++i) {
        HV_BOOT_OBSERVATION bad = { .status = bad_reads[i] };
        if (bad.status == HV_BOOT_ABSENT) continue;
        CHECK(hv_boot_attempt_begin(&last, HV_BOOT_INITIAL_AUTHORIZED, &bad, &absent).stage == HV_BOOT_RECOVER);
        CHECK(hv_boot_attempt_begin(&last, HV_BOOT_INITIAL_AUTHORIZED, &absent, &bad).stage == HV_BOOT_RECOVER);
    }

    HV_BOOT_GATE first = hv_boot_attempt_begin(&last, HV_BOOT_INITIAL_AUTHORIZED, &absent, &absent);
    CHECK(first.stage == HV_BOOT_PENDING && first.attempt.record.id == 1);
    last.id = 1;
    marker = checked(&last, HV_BOOT_ATTEMPT);
    HV_BOOT_GATE ready = hv_boot_attempt_confirm(&first, &last, HV_BOOT_WRITE_CONFIRMED, &marker);
    CHECK(ready.stage == HV_BOOT_READY && ready.attempt.record.id == 1);
    CHECK(hv_boot_attempt_confirm(&ready, &last, HV_BOOT_WRITE_CONFIRMED, &marker).stage == HV_BOOT_RECOVER);
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &absent).stage == HV_BOOT_RECOVER);
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_INITIAL_AUTHORIZED, &absent, &absent).stage == HV_BOOT_RECOVER);
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &marker).stage == HV_BOOT_RECOVER);

    ack = checked(&last, HV_BOOT_ACK);
    HV_BOOT_GATE second = hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &ack);
    CHECK(second.stage == HV_BOOT_PENDING && second.attempt.record.id == 2);
    CHECK(hv_boot_attempt_confirm(&second, &last, HV_BOOT_WRITE_CONFIRMED, &marker).stage == HV_BOOT_RECOVER);
    last.id = 2;
    /* A crash after reservation can leave an internally consistent old pair. */
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &ack).stage == HV_BOOT_RECOVER);
    CHECK(hv_boot_attempt_confirm(&second, &last, HV_BOOT_WRITE_CONFIRMED, &marker).stage == HV_BOOT_RECOVER);
    marker = checked(&last, HV_BOOT_ATTEMPT);
    CHECK(hv_boot_attempt_confirm(&second, &last, HV_BOOT_WRITE_CONFIRMED, &marker).stage == HV_BOOT_READY);
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &ack).stage == HV_BOOT_RECOVER);
    ack.value.record.id = 3;
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &ack).stage == HV_BOOT_RECOVER);
    ack.value.record.id = 2;
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &ack).attempt.record.id == 3);
    return 0;
}

static int interrupted_and_corrupt(void)
{
    HV_BOOT_ID last = { .build = {0x74}, .id = MAX_UINT64 - 1 };
    HV_BOOT_ID next = last;
    next.id = MAX_UINT64;
    HV_BOOT_OBSERVATION marker = checked(&last, HV_BOOT_ATTEMPT);
    HV_BOOT_OBSERVATION ack = checked(&last, HV_BOOT_ACK);
    HV_BOOT_OBSERVATION written = checked(&next, HV_BOOT_ATTEMPT);
    HV_BOOT_OBSERVATION final_ack = checked(&next, HV_BOOT_ACK);
    HV_BOOT_GATE pending = hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &ack);
    CHECK(pending.stage == HV_BOOT_PENDING && pending.attempt.record.id == MAX_UINT64);
    CHECK(hv_boot_attempt_confirm(&pending, &next, HV_BOOT_WRITE_CONFIRMED, &written).stage == HV_BOOT_READY);
    CHECK(hv_boot_attempt_begin(&next, HV_BOOT_CONTINUE, &written, &final_ack).stage == HV_BOOT_RECOVER);
    CHECK(hv_boot_attempt_begin(&last, (HV_BOOT_ARM)99, &marker, &ack).stage == HV_BOOT_RECOVER);
    CHECK(hv_boot_attempt_confirm(&pending, &next, HV_BOOT_WRITE_UNKNOWN, &written).stage == HV_BOOT_RECOVER);
    HV_BOOT_GATE stopped = hv_boot_attempt_confirm(&pending, &next, HV_BOOT_WRITE_FAILED, &written);
    CHECK(stopped.stage == HV_BOOT_RECOVER);
    CHECK(hv_boot_attempt_confirm(&stopped, &next, HV_BOOT_WRITE_CONFIRMED, &written).stage == HV_BOOT_RECOVER);
    CHECK(hv_boot_attempt_confirm(&pending, &next, HV_BOOT_WRITE_CONFIRMED, &final_ack).stage == HV_BOOT_RECOVER);

    for (UINTN i = 0; i < COUNT(bad_reads); ++i) {
        HV_BOOT_OBSERVATION bad = marker;
        bad.status = bad_reads[i];
        CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &bad, &ack).stage == HV_BOOT_RECOVER);
        bad.value = ack.value;
        CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &bad).stage == HV_BOOT_RECOVER);
        bad.value = written.value;
        CHECK(hv_boot_attempt_confirm(&pending, &next, HV_BOOT_WRITE_CONFIRMED, &bad).stage == HV_BOOT_RECOVER);
    }
    /* Corrupt one byte at a time across version, role, ordinal and digest. */
    for (UINTN i = 0; i < sizeof(HV_BOOT_V1) + sizeof(HV_BOOT_BUILD); ++i) {
        HV_BOOT_OBSERVATION bad = marker;
        ((UINT8 *)&bad.value)[i] ^= 1;
        CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &bad, &ack).stage == HV_BOOT_RECOVER);
        bad = ack;
        ((UINT8 *)&bad.value)[i] ^= 1;
        CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &bad).stage == HV_BOOT_RECOVER);
        bad = written;
        ((UINT8 *)&bad.value)[i] ^= 1;
        CHECK(hv_boot_attempt_confirm(&pending, &next, HV_BOOT_WRITE_CONFIRMED, &bad).stage == HV_BOOT_RECOVER);
    }
    last.build[31] ^= 1;
    CHECK(hv_boot_attempt_begin(&last, HV_BOOT_CONTINUE, &marker, &ack).stage == HV_BOOT_RECOVER);
    next.build[31] ^= 1;
    written = checked(&next, HV_BOOT_ATTEMPT);
    CHECK(hv_boot_attempt_confirm(&pending, &next, HV_BOOT_WRITE_CONFIRMED, &written).stage == HV_BOOT_RECOVER);
    return 0;
}

/** Independent expectations from Fig. 1 inset b, without capture/reset authority. */
static int failure_matrix(void)
{
    static const struct {
        HV_BOOT_MODE mode;
        HV_BOOT_DISPOSITION unsafe, returned, terminal, other, fatal;
    } rows[] = {
        {HV_BOOT_QUIET, HV_BOOT_COLD_RESET, HV_BOOT_HALT, HV_BOOT_COLD_RESET,
         HV_BOOT_COLD_RESET, HV_BOOT_HALT},
        {HV_BOOT_LAB_DIAG, HV_BOOT_OOB_HARD_RESET, HV_BOOT_WARM_RESET, HV_BOOT_WARM_RESET,
         HV_BOOT_COLD_RESET, HV_BOOT_OOB_HARD_RESET},
        {HV_BOOT_LAB_DMA, HV_BOOT_OOB_HARD_RESET, HV_BOOT_HALT, HV_BOOT_HALT,
         HV_BOOT_HALT, HV_BOOT_POLL_RESET}
    };
    static const HV_BOOT_AP aps[] = {
        HV_BOOT_AP_UNKNOWN, HV_BOOT_AP_POSSIBLE, HV_BOOT_AP_TIMEOUT, HV_BOOT_AP_NONE
    };
    static const HV_BOOT_ROLLBACK rollbacks[] = {
        HV_BOOT_ROLLBACK_UNKNOWN, HV_BOOT_ROLLBACK_UNSAFE, HV_BOOT_ROLLBACK_COMPLETE
    };
    for (UINTN i = 0; i < COUNT(rows); ++i) {
        HV_BOOT_FAILURE f = { .mode = rows[i].mode, .seam = HV_BOOT_PRECOMMIT };
        for (UINTN a = 0; a < COUNT(aps); ++a) {
            for (UINTN r = 0; r < COUNT(rollbacks); ++r) {
                f.ap = aps[a];
                f.rollback = rollbacks[r];
                BOOLEAN safe = f.ap == HV_BOOT_AP_NONE && f.rollback == HV_BOOT_ROLLBACK_COMPLETE;
                CHECK(hv_loader_failure_policy_decide(&f) == (safe ? HV_BOOT_VERIFIED_RECOVERY : rows[i].unsafe));
            }
        }
        /* Even positive rollback and no-launch evidence cannot override these seams. */
        f.seam = HV_BOOT_RECOVERY_RETURNED;
        CHECK(hv_loader_failure_policy_decide(&f) == rows[i].returned);
        f.seam = HV_BOOT_COMMITTED_TERMINAL;
        CHECK(hv_loader_failure_policy_decide(&f) == rows[i].terminal);
        f.seam = HV_BOOT_COMMITTED_OTHER;
        CHECK(hv_loader_failure_policy_decide(&f) == rows[i].other);
        f.seam = HV_BOOT_RUNTIME_FATAL;
        CHECK(hv_loader_failure_policy_decide(&f) == rows[i].fatal);
        f.seam = HV_BOOT_SEAM_UNKNOWN;
        CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_HALT);
    }
    HV_BOOT_FAILURE f = { .mode = HV_BOOT_QUIET, .seam = HV_BOOT_PRECOMMIT, .warm_reset_diag = TRUE };
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_WARM_THEN_COLD);
    f.seam = HV_BOOT_COMMITTED_OTHER;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_COLD_RESET);
    f = (HV_BOOT_FAILURE){ .mode = (HV_BOOT_MODE)99, .seam = HV_BOOT_PRECOMMIT,
                           .ap = HV_BOOT_AP_NONE, .rollback = HV_BOOT_ROLLBACK_COMPLETE };
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_HALT);
    return 0;
}

static int retention(void)
{
    HV_BOOT_ID active = { .build = {1}, .id = 2 }, capture = active, reset = active;
    HV_BOOT_FAILURE f = { .mode = HV_BOOT_LAB_DMA, .seam = HV_BOOT_PRECOMMIT,
                          .ap = HV_BOOT_AP_TIMEOUT, .active = &active, .capture = &capture };
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_OOB_HARD_RESET);
    f.reset = &reset;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_RETAIN);
    capture.id = 1;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_OOB_HARD_RESET);
    capture = active;
    reset.build[31] ^= 1;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_OOB_HARD_RESET);
    reset = active;
    f.seam = HV_BOOT_COMMITTED_TERMINAL;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_RETAIN);
    f.seam = HV_BOOT_COMMITTED_OTHER;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_RETAIN);
    reset.id = 1;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_HALT);
    reset = active;
    capture.build[31] ^= 1;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_HALT);
    f.capture = NULL;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_HALT);
    capture = active;
    f.capture = &capture;
    f.seam = HV_BOOT_RECOVERY_RETURNED;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_HALT);
    f.seam = HV_BOOT_RUNTIME_FATAL;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_POLL_RESET);
    f.seam = HV_BOOT_PRECOMMIT;
    f.active = NULL;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_OOB_HARD_RESET);
    f.active = &active;
    active.id = capture.id = reset.id = 0;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_OOB_HARD_RESET);
    active.id = capture.id = reset.id = 2;
    active.build[0] = capture.build[0] = reset.build[0] = 0;
    CHECK(hv_loader_failure_policy_decide(&f) == HV_BOOT_OOB_HARD_RESET);
    return 0;
}

int main(void)
{
    if (starts() || interrupted_and_corrupt() || failure_matrix() || retention()) return 1;
    puts("boot recovery: attempt sequence, write/readback, identity, exhaustion and containment passed");
    return 0;
}
