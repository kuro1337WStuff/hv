/* Host-only diagnostic scope checks using synthetic wire values. */
#include <stdint.h>
#include <stdio.h>
typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
#include "../../firmware/stock_hypercall.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static int request(StockHvSession *session, StockHvStats *stats, UINT64 packed,
                   UINT64 cls, UINT64 version, UINT64 status, UINT64 result, UINT32 next_seq)
{
    UINT64 rax = 1, rcx = packed, r10 = HV_WIRE_SENTINEL, r11 = 123;
    UINT64 before = stats->wire_requests;
    CHECK(stock_wire_dispatch(&rax, &rcx, &cls, &version, &r10, &r11, 0, session, stats, 0));
    CHECK(r10 == status && rax == result);
    CHECK(session->next_seq == next_seq);
    /* Both accepted and denied requests produce an audit receipt. */
    CHECK(stats->wire_requests == before + 1 && stats->wire_last_rcx == packed);
    return 0;
}

int main(void)
{
    const UINT64 count = 0x10000004dull;
    StockHvStats stats = { .exits = count };
    StockHvSession session = { 0 };
    const UINT64 establish = stock_wire_pack(HV_WIRE_SLOT_SESSION, 0, 0);
    const UINT64 read1 = stock_wire_pack(HV_WIRE_SLOT_DIAG, 1, 0);
    const UINT64 read2 = stock_wire_pack(HV_WIRE_SLOT_DIAG, 2, 0);
    CHECK(HV_WIRE_VERSION == 5);

    /* Class is bound at establishment, not selected by the count read. */
    CHECK(!request(&session, &stats, establish, HV_WIRE_CLASS_QUERY, 5,
                   HV_WIRE_ACCEPTED, HV_WIRE_ACK, 1));
    CHECK(!request(&session, &stats, read1, HV_WIRE_CLASS_DIAG, 5,
                   HV_WIRE_REJECTED, HV_WIRE_FAILURE, 1));
    CHECK(!request(&session, &stats, establish, HV_WIRE_CLASS_DIAG, 5,
                   HV_WIRE_ACCEPTED, HV_WIRE_ACK, 1));
    CHECK(!request(&session, &stats, read1, HV_WIRE_CLASS_DIAG, 5,
                   HV_WIRE_ACCEPTED, count, 2));

    /* Version applies to session control. Neither re-establishment with a
     * stale version nor an unassigned or retired slot can consume seq 2. */
    CHECK(!request(&session, &stats, establish, HV_WIRE_CLASS_DIAG, 4,
                   HV_WIRE_REJECTED, HV_WIRE_FAILURE, 2));
    CHECK(!request(&session, &stats, stock_wire_pack(35, 2, 0), HV_WIRE_CLASS_DIAG, 5,
                   HV_WIRE_REJECTED, HV_WIRE_FAILURE, 2));
    CHECK(!request(&session, &stats, stock_wire_pack(4, 2, 0), HV_WIRE_CLASS_DIAG, 5,
                   HV_WIRE_REJECTED, HV_WIRE_FAILURE, 2));
    CHECK(!request(&session, &stats, read2, HV_WIRE_CLASS_DIAG, 5,
                   HV_WIRE_ACCEPTED, count, 3));

    /* Retire with the matching tag and class, then present the correct
     * sequence without an active context. */
    CHECK(!request(&session, &stats, stock_wire_pack(HV_WIRE_SLOT_SESSION, 0, 1),
                   HV_WIRE_CLASS_DIAG, 5, HV_WIRE_ACCEPTED, HV_WIRE_ACK, 3));
    CHECK(!session.valid);
    CHECK(!request(&session, &stats, stock_wire_pack(HV_WIRE_SLOT_DIAG, 3, 0),
                   HV_WIRE_CLASS_DIAG, 5, HV_WIRE_REJECTED, HV_WIRE_FAILURE, 3));

    /* With no context storage at all, the request is not consumed. */
    UINT64 rax = 1, rcx = read1, rdx = HV_WIRE_CLASS_DIAG, r8 = 5;
    UINT64 r10 = HV_WIRE_SENTINEL, r11 = 123, before = stats.wire_requests;
    CHECK(!stock_wire_dispatch(&rax, &rcx, &rdx, &r8, &r10, &r11, 0, NULL, &stats, 0));
    CHECK(rax == 1 && r10 == HV_WIRE_SENTINEL && stats.wire_requests == before);

    puts("diagnostic wire v5: count, scope, denial and recovery PASS");
    return 0;
}
