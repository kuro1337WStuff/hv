/* Host contract test for the exit-cost profile (firmware/stock_exit_profile.h)
 * and its diagnostic-wire operation (slot 33). The run loop is simulated:
 * no VM, SVM or privileged instruction. Build twice: as is, and with
 * /DHV_WITH_EXIT_PROFILE=0 for the compiled-out contract. */
#define _CRT_SECURE_NO_WARNINGS /* sscanf on the test's own output */
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
#include "../../firmware/stock_hypercall.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

#define TAG 0xABCDEF0123456789ull
static StockHvStats stock_wire_stats; /* same name as the firmware's: the hook macros use it */
static StockHvSession session;
#if HV_WITH_EXIT_PROFILE
static StockXprofTimeline timeline; /* the one vCPU's (StockVcpu.xprof) */
static StockXprofTimeline *asker = &timeline; /* of the vCPU that makes the wire request */
#define TIMELINE asker
#else
#define TIMELINE 0
#endif
static UINT8 cpl = 3;

/* One slot-33 request exactly as stock_cpu_exit hands it to the dispatcher. */
static int wire33(UINT64 subop, UINT64 rdx_in, UINT64 r8_in, UINT64 *rax_out, UINT64 *r10_out)
{
    UINT64 rax = 1, rcx = stock_wire_pack(HV_WIRE_SLOT_EXIT_PROFILE, session.next_seq, subop);
    UINT64 rdx = rdx_in, r8 = r8_in, r10 = HV_WIRE_SENTINEL, r11 = TAG;
    int consumed = stock_wire_dispatch(&rax, &rcx, &rdx, &r8, &r10, &r11, cpl, &session, &stock_wire_stats, TIMELINE);
    *rax_out = rax; *r10_out = r10;
    return consumed;
}

static int establish(UINT64 cls)
{
    UINT64 rax = 1, rcx = stock_wire_pack(HV_WIRE_SLOT_SESSION, 0, 0), rdx = cls, r8 = HV_WIRE_VERSION,
           r10 = HV_WIRE_SENTINEL, r11 = TAG;
    return stock_wire_dispatch(&rax, &rcx, &rdx, &r8, &r10, &r11, cpl, &session, &stock_wire_stats, TIMELINE) &&
           r10 == HV_WIRE_ACCEPTED && rax == HV_WIRE_ACK;
}

#if !HV_WITH_EXIT_PROFILE
int main(void)
{
    UINT64 rax, r10;
    struct { UINT64 last_clock; } run = { 0 };
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    /* A valid layout-2 request must hit the compiled-out path too, not
     * just an old client that the profile could reject for its version. */
    CHECK(wire33(STOCK_XPROF_OP_LATCH_TOTAL, 2, 1000, &rax, &r10) && r10 == HV_WIRE_REJECTED && rax == HV_WIRE_FAILURE);
    CHECK(session.next_seq == 1);
    CHECK(wire33(STOCK_XPROF_OP_LATCH_TOTAL, 1, 1000, &rax, &r10) && r10 == HV_WIRE_REJECTED && rax == HV_WIRE_FAILURE);
    CHECK(session.next_seq == 1);
    STOCK_XPROF_ENTER(0,&run.last_clock); STOCK_XPROF_EXIT(0,0x72); STOCK_XPROF_STOP(0);
    { UINT64 at = STOCK_XPROF_TSC();
      STOCK_XPROF_BOARD(0,2); STOCK_XPROF_EXIT_LOCKED(0,0x72,at,at); STOCK_XPROF_EXIT_WINDOW(0,0x60,at,at,at); STOCK_XPROF_ABORT(0,at,at); }
    (void)run;
    puts("stock exit profile compiled out: PASS");
    return 0;
}
#else

static char out[65536];
static size_t out_len;
static void stock_uart(const char *s)
{
    size_t n = strlen(s);
    if (out_len + n < sizeof out) { memcpy(out + out_len, s, n); out_len += n; out[out_len] = 0; }
}
static void stock_uart_hex(UINT64 v)
{
    char b[17];
    snprintf(b, sizeof b, "%016llX", (unsigned long long)v);
    stock_uart(b);
}

/* Simulated run loop state. */
static UINT64 tsc, ref;
static UINT64 want_count[STOCK_XPROF_KINDS + 1], want_cycles[STOCK_XPROF_KINDS + 1];

static void sim_enter(void)
{
    stock_xprof_enter(&timeline, tsc, &ref);
    if (stock_xprof_latch.serial_request) {
        stock_xprof_serial(&stock_xprof_latch, stock_wire_stats.exits, stock_uart, stock_uart_hex, &timeline);
        tsc += 900; /* serial output time */
        stock_xprof_resume(&timeline, tsc);
    }
}
/* @guest ticks pass between entry and the exit with @code, then L1 handles
 * the exit for @host ticks */
static void sim_exit_begin(UINT64 code, UINT64 guest)
{
    tsc += guest; ref += guest / 250;
    ++stock_wire_stats.exits;
    stock_xprof_exit(&timeline, code, tsc);
}
static void sim_exit(UINT64 code, UINT64 guest, UINT64 host)
{
    unsigned k = stock_xprof_kind(code);
    sim_exit_begin(code, guest);
    tsc += host;
    sim_enter();
    ++want_count[k]; want_cycles[k] += host;
}
/* a wire request is a CPUID exit; @host ticks pass before the next entry */
static int sim_wire(UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax)
{
    UINT64 r10;
    int ok;
    sim_exit_begin(0x72, 40);
    ok = wire33(subop, rdx, r8, rax, &r10) && r10 == HV_WIRE_ACCEPTED;
    if (!ok && !(r10 == HV_WIRE_REJECTED && *rax == HV_WIRE_FAILURE)) *rax = 0xbad;
    tsc += 70;
    sim_enter();
    ++want_count[0x72]; want_cycles[0x72] += 70;
    return ok;
}
static int client_call(void *context, UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax)
{
    (void)context;
    return sim_wire(subop, rdx, r8, rax);
}
static int client_call_v(void *context, UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax);

static void reset(void)
{
    memset(&timeline, 0, sizeof timeline); memset(&stock_xprof_latch, 0, sizeof stock_xprof_latch);
    memset(&stock_wire_stats, 0, sizeof stock_wire_stats);
    memset(&session, 0, sizeof session);
    asker = &timeline;
    memset(want_count, 0, sizeof want_count); memset(want_cycles, 0, sizeof want_cycles);
    tsc = 1000000; ref = 5000; out_len = 0; out[0] = 0;
    sim_enter(); /* first guest entry */
}

static UINT64 lcg_state = 0x9e3779b97f4a7c15ull;
static UINT64 lcg(void)
{
    lcg_state = lcg_state * 6364136223846793005ull + 1442695040888963407ull;
    return lcg_state ^ (lcg_state >> 29);
}

static int in_table(UINT64 code)
{
    return code <= 0xa6 || (code >= 0x400 && code <= 0x407) || code == ~0ull;
}

static int test_kind_map(void)
{
    static const UINT64 edge[] = { 0, 0x72, 0xa6, 0xa7, 0xbf, 0x3ff, 0x400, 0x407, 0x408, 0x7fffffffull,
        0x80000000ull, 0xf0000000ull, 0x100000072ull, 0x8000000000000000ull, ~0ull, ~0ull - 1, ~0ull - 2,
        ~0ull - 3, ~0ull - 4 };
    unsigned seen[STOCK_XPROF_KINDS + 1];
    memset(seen, 0, sizeof seen);
    CHECK(STOCK_XPROF_KINDS == 0xa7 + 8 + 1);
    for (UINT64 code = 0; code < 0x2000; ++code) {
        unsigned k = stock_xprof_kind(code);
        CHECK(k <= STOCK_XPROF_KINDS);
        CHECK((k < STOCK_XPROF_KINDS) == in_table(code));
        if (k < STOCK_XPROF_KINDS) { CHECK(stock_xprof_key(k) == code); CHECK(!seen[k]++); }
    }
    for (unsigned i = 0; i < sizeof edge / sizeof edge[0]; ++i) {
        unsigned k = stock_xprof_kind(edge[i]);
        CHECK(k <= STOCK_XPROF_KINDS);
        CHECK((k < STOCK_XPROF_KINDS) == in_table(edge[i]));
        if (k < STOCK_XPROF_KINDS) CHECK(stock_xprof_key(k) == edge[i]);
    }
    for (unsigned i = 0; i < 2000000; ++i) {
        UINT64 code = lcg();
        unsigned k = stock_xprof_kind(code);
        CHECK(k <= STOCK_XPROF_KINDS && (k < STOCK_XPROF_KINDS) == in_table(code));
    }
    CHECK(stock_xprof_kind(~0ull) == STOCK_XPROF_KINDS - 1); /* VMEXIT_INVALID is the last in-table kind */
    return 0;
}

static const StockXprofSet one_vcpu = { 0, 0 }; /* a board with one vCPU: the timeline asked for is all of it */

/* Sum of per-kind counts equals the run loop's own total; unknown EXITCODEs
 * land in the overflow bucket and nothing outside the object is written. */
static int test_sum_and_overflow(void)
{
    static const UINT64 codes[] = { 0x72, 0x7b, 0x400, 0x78, 0x18, 0x08, 0x6e, 0x7c, 0x60, 0x4e, ~0ull,
        0xa7, 0x408, 0x123456789ull, ~0ull - 1, 0x80000000ull };
    struct { UINT64 before[8]; StockXprofTimeline p; UINT64 after[8]; } box;
    UINT64 total = 0, overflow = 0, sum = 0, t = 77, last_overflow = 0, meta[STOCK_XPROF_META_COUNT], r = 9;
    memset(&box, 0, sizeof box);
    memset(box.before, 0xa5, sizeof box.before); memset(box.after, 0x5a, sizeof box.after);
    stock_xprof_enter(&box.p, t, &r);
    for (unsigned i = 0; i < 300000; ++i) {
        UINT64 code = (i & 3) == 3 ? lcg() : codes[lcg() % (sizeof codes / sizeof codes[0])];
        t += 11; ++total;
        stock_xprof_exit(&box.p, code, t);
        if (!in_table(code)) { ++overflow; last_overflow = code; }
        t += 5;
        stock_xprof_enter(&box.p, t, &r);
    }
    for (unsigned k = 0; k <= STOCK_XPROF_KINDS; ++k) sum += box.p.live.kind[k].count;
    CHECK(sum == total);
    CHECK(overflow > 70000 && box.p.live.kind[STOCK_XPROF_KINDS].count == overflow);
    CHECK(box.p.live.kind[STOCK_XPROF_KINDS].cycles == overflow * 5);
    CHECK(box.p.overflow_last == last_overflow);
    CHECK(box.p.live.host_cycles == total * 5 && box.p.live.guest_cycles == total * 11);
    for (unsigned i = 0; i < 8; ++i)
        CHECK(box.before[i] == 0xa5a5a5a5a5a5a5a5ull && box.after[i] == 0x5a5a5a5a5a5a5a5aull);
    stock_xprof_window_meta(&one_vcpu, &box.p, 0, total, meta);
    CHECK(meta[STOCK_XPROF_META_SUM_COUNTS] == total && meta[STOCK_XPROF_META_TOTAL_EXITS] == total);
    CHECK(meta[STOCK_XPROF_META_OVF_COUNT] == overflow && meta[STOCK_XPROF_META_OVF_LAST] == last_overflow);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES] ==
          meta[STOCK_XPROF_META_TSC_ELAPSED]);
    /* A lost exit is visible as SUM != TOTAL (discriminating direction). */
    stock_xprof_window_meta(&one_vcpu, &box.p, 0, total + 1, meta);
    CHECK(meta[STOCK_XPROF_META_SUM_COUNTS] != meta[STOCK_XPROF_META_TOTAL_EXITS]);
    return 0;
}

static int test_saturation(void)
{
    StockXprofTimeline p;
    UINT64 r = 0;
    memset(&p, 0, sizeof p);
    CHECK(stock_xprof_add(~0ull - 5, 5) == ~0ull && stock_xprof_add(~0ull - 5, 6) == ~0ull &&
          stock_xprof_add(~0ull, ~0ull) == ~0ull && stock_xprof_add(3, 4) == 7);
    CHECK(stock_xprof_sub(3, 4) == 0 && stock_xprof_sub(9, 4) == 5);
    /* cycles: two intervals of 2^63 + 5 would wrap to 10 */
    stock_xprof_enter(&p, 0, &r);
    stock_xprof_exit(&p, 0x72, 1);
    stock_xprof_enter(&p, 1 + (1ull << 63) + 5, &r);
    CHECK(p.live.kind[0x72].cycles == (1ull << 63) + 5);
    stock_xprof_exit(&p, 0x72, 1 + (1ull << 63) + 5);
    p.exit_tsc = 0; /* same span again without needing a 2^64 clock */
    stock_xprof_enter(&p, (1ull << 63) + 5, &r);
    CHECK(p.live.kind[0x72].cycles == ~0ull && p.live.host_cycles == ~0ull);
    stock_xprof_exit(&p, 0x72, (1ull << 63) + 6);
    stock_xprof_enter(&p, (1ull << 63) + 7, &r);
    CHECK(p.live.kind[0x72].cycles == ~0ull && p.live.host_cycles == ~0ull); /* stays pinned */
    /* count */
    p.live.kind[0x7b].count = ~0ull - 1;
    stock_xprof_exit(&p, 0x7b, (1ull << 63) + 8); stock_xprof_enter(&p, (1ull << 63) + 9, &r);
    CHECK(p.live.kind[0x7b].count == ~0ull);
    stock_xprof_exit(&p, 0x7b, (1ull << 63) + 10); stock_xprof_enter(&p, (1ull << 63) + 11, &r);
    CHECK(p.live.kind[0x7b].count == ~0ull);
    /* a TSC that runs backwards adds nothing and is counted */
    memset(&p, 0, sizeof p);
    stock_xprof_enter(&p, 1000, &r);
    stock_xprof_exit(&p, 0x400, 900);         /* guest interval backwards */
    CHECK(p.live.guest_cycles == 0 && p.live.tsc_backward == 1);
    stock_xprof_enter(&p, 800, &r);              /* host interval backwards */
    CHECK(p.live.kind[stock_xprof_kind(0x400)].cycles == 0 && p.live.host_cycles == 0 && p.live.tsc_backward == 2);
    CHECK(p.live.kind[stock_xprof_kind(0x400)].count == 1);
    return 0;
}

static int rows_match_expected(const StockXprofRow *rows, UINT32 n, const UINT64 *count, const UINT64 *cycles)
{
    UINT32 at = 0;
    for (unsigned k = 0; k < STOCK_XPROF_KINDS; ++k) {
        if (!count[k]) continue;
        if (at >= n || rows[at].key != stock_xprof_key(k) || rows[at].count != count[k] ||
            rows[at].cycles != cycles[k]) return 0;
        ++at;
    }
    return at == n;
}

static void workload(void)
{
    for (unsigned i = 0; i < 5000; ++i) {
        sim_exit(0x7b, 300, 90); sim_exit(0x400, 120, 700);
        if (!(i % 7)) sim_exit(0x78, 50, 100000);
        if (!(i % 11)) sim_exit(0x18, 10, 6);
        if (!(i % 501)) sim_exit(0x4d2, 10, 33); /* outside Table C-1 */
    }
}

static int test_wire(void)
{
    StockXprofRow rows[STOCK_XPROF_KINDS + 2], before[STOCK_XPROF_KINDS + 2];
    UINT64 meta[STOCK_XPROF_META_COUNT], rax, r10, seq, snap_count[STOCK_XPROF_KINDS + 1],
           snap_cycles[STOCK_XPROF_KINDS + 1], total_at_latch;
    UINT32 n = 0, need = 0;
    StockXprofLatch saved; StockXprofTimeline saved_timeline;

    /* --- unestablished session: consumed, REJECTED, nothing latched or changed --- */
    reset(); workload();
    saved = stock_xprof_latch; saved_timeline = timeline;
    CHECK(wire33(STOCK_XPROF_OP_LATCH_TOTAL, STOCK_XPROF_LAYOUT, 1000, &rax, &r10));
    CHECK(r10 == HV_WIRE_REJECTED && rax == HV_WIRE_FAILURE);
    CHECK(!memcmp(&saved, &stock_xprof_latch, sizeof saved) && !memcmp(&saved_timeline, &timeline, sizeof timeline) && !stock_xprof_latch.latched);
    CHECK(wire33(STOCK_XPROF_OP_DUMP, 1, 0, &rax, &r10) && r10 == HV_WIRE_REJECTED);
    CHECK(!stock_xprof_latch.serial_request);
    memset(rows, 0x11, sizeof rows); memcpy(before, rows, sizeof rows);
    CHECK(stock_xprof_client_read(client_call, 0, 0, rows, STOCK_XPROF_KINDS, &n, meta) == StockXprofClientRejected);
    CHECK(n == 0 && !memcmp(rows, before, sizeof rows) && !stock_xprof_latch.latched);

    /* --- a session of another class does not open the diagnostic slot --- */
    reset(); workload();
    CHECK(establish(HV_WIRE_CLASS_QUERY));
    CHECK(wire33(STOCK_XPROF_OP_LATCH_TOTAL, STOCK_XPROF_LAYOUT, 1000, &rax, &r10) && r10 == HV_WIRE_REJECTED);
    CHECK(session.next_seq == 1 && !stock_xprof_latch.latched);
    /* --- another caller tag or CPL is refused by the existing admission --- */
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    cpl = 0;
    CHECK(wire33(STOCK_XPROF_OP_LATCH_TOTAL, STOCK_XPROF_LAYOUT, 1000, &rax, &r10) && r10 == HV_WIRE_REJECTED);
    cpl = 3;
    CHECK(!stock_xprof_latch.latched);

    /* --- valid total read through the client --- */
    reset(); workload();
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    /* READ before any latch is refused and consumes no sequence */
    CHECK(!sim_wire(STOCK_XPROF_OP_READ, 0, STOCK_XPROF_FIELD_COUNT, &rax) && rax == HV_WIRE_FAILURE);
    CHECK(!sim_wire(STOCK_XPROF_OP_READ, STOCK_XPROF_ROW_META, STOCK_XPROF_META_WINDOW, &rax) && rax == HV_WIRE_FAILURE);
    CHECK(session.next_seq == 1);
    memcpy(snap_count, want_count, sizeof snap_count); memcpy(snap_cycles, want_cycles, sizeof snap_cycles);
    ++snap_count[0x72]; /* total window counts the LATCH request itself, cycles pending */
    total_at_latch = stock_wire_stats.exits + 1;
    seq = session.next_seq;
    CHECK(stock_xprof_client_read(client_call, 0, 0, rows, STOCK_XPROF_KINDS, &n, meta) == StockXprofClientOk);
    CHECK(n == 5 && rows_match_expected(rows, n, snap_count, snap_cycles)); /* 18h 72h 78h 7Bh 400h */
    CHECK(rows[0].key == 0x18 && rows[1].key == 0x72 && rows[4].key == 0x400);
    CHECK(session.next_seq == seq + 1 + 3 * n + STOCK_XPROF_META_COUNT);
    CHECK(meta[STOCK_XPROF_META_TOTAL_EXITS] == total_at_latch);
    CHECK(meta[STOCK_XPROF_META_SUM_COUNTS] == total_at_latch);
    CHECK(meta[STOCK_XPROF_META_OVF_COUNT] == snap_count[STOCK_XPROF_KINDS] && meta[STOCK_XPROF_META_OVF_COUNT] == 10);
    CHECK(meta[STOCK_XPROF_META_OVF_CYCLES] == 330 && meta[STOCK_XPROF_META_OVF_LAST] == 0x4d2);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES] ==
          meta[STOCK_XPROF_META_TSC_ELAPSED]);
    CHECK(meta[STOCK_XPROF_META_REF_ELAPSED] && meta[STOCK_XPROF_META_WINDOW] == 0 &&
          meta[STOCK_XPROF_META_TSC_BACKWARD] == 0);

    /* --- short buffer: status + required rows, nothing written, old latch kept --- */
    workload(); /* live table moves on; the latch must not */
    memset(rows, 0x22, sizeof rows); memcpy(before, rows, sizeof rows);
    seq = session.next_seq;
    CHECK(stock_xprof_client_read(client_call, 0, 0, rows, 4, &need, meta) == StockXprofClientShort);
    CHECK(need == 5 && !memcmp(rows, before, sizeof rows));
    CHECK(session.next_seq == seq + 1); /* an accepted, tagged refusal */
    CHECK(sim_wire(STOCK_XPROF_OP_LATCH_TOTAL, STOCK_XPROF_LAYOUT, 0, &rax) &&
          rax == stock_xprof_tagged(STOCK_XPROF_ST_SHORT_BUFFER, 5));
    CHECK(sim_wire(STOCK_XPROF_OP_READ, 4, STOCK_XPROF_FIELD_COUNT, &rax) && rax == snap_count[stock_xprof_kind(0x400)]);
    CHECK(sim_wire(STOCK_XPROF_OP_READ, STOCK_XPROF_ROW_META, STOCK_XPROF_META_TOTAL_EXITS, &rax) && rax == total_at_latch);
    /* exactly enough room succeeds */
    CHECK(stock_xprof_client_read(client_call, 0, 0, rows, need, &n, meta) == StockXprofClientOk && n == 5);
    CHECK(rows[5].key == 0x2222222222222222ull);

    /* --- malformed requests: REJECTED, sequence not consumed --- */
    seq = session.next_seq;
    CHECK(!sim_wire(STOCK_XPROF_OP_READ, n, STOCK_XPROF_FIELD_KEY, &rax) && rax == HV_WIRE_FAILURE);
    CHECK(!sim_wire(STOCK_XPROF_OP_READ, 0, STOCK_XPROF_FIELDS, &rax) && rax == HV_WIRE_FAILURE);
    CHECK(!sim_wire(STOCK_XPROF_OP_READ, STOCK_XPROF_ROW_META, STOCK_XPROF_META_COUNT, &rax));
    CHECK(!sim_wire(STOCK_XPROF_OP_READ, 0x100000000ull, 0, &rax));
    CHECK(!sim_wire(STOCK_XPROF_OP_READ, 0, 0x100000000ull, &rax));
    CHECK(!sim_wire(6, STOCK_XPROF_LAYOUT, 1000, &rax) && rax == HV_WIRE_FAILURE);
    CHECK(!sim_wire(0x800000001ull, STOCK_XPROF_LAYOUT, 1000, &rax));
    CHECK(session.next_seq == seq);
    /* --- tagged statuses --- */
    CHECK(sim_wire(STOCK_XPROF_OP_LATCH_TOTAL, STOCK_XPROF_LAYOUT + 1, 1000, &rax) &&
          rax == stock_xprof_tagged(STOCK_XPROF_ST_BAD_VERSION, STOCK_XPROF_LAYOUT));
    CHECK(sim_wire(STOCK_XPROF_OP_MARK, 0x100000001ull, 0, &rax) &&
          rax == stock_xprof_tagged(STOCK_XPROF_ST_BAD_VERSION, STOCK_XPROF_LAYOUT));
    CHECK(!timeline.marked);
    CHECK(sim_wire(STOCK_XPROF_OP_LATCH_DELTA, STOCK_XPROF_LAYOUT, 1000, &rax) &&
          rax == stock_xprof_tagged(STOCK_XPROF_ST_NO_MARK, 0));
    CHECK(stock_xprof_client_read(client_call, 0, 1, rows, STOCK_XPROF_KINDS, &n, meta) == StockXprofClientNoMark);

    /* --- delta window: exactly the exits between MARK's resume and LATCH --- */
    CHECK(sim_wire(STOCK_XPROF_OP_MARK, STOCK_XPROF_LAYOUT, 0, &rax) &&
          rax == stock_xprof_tagged(STOCK_XPROF_ST_OK, STOCK_XPROF_KINDS));
    memset(want_count, 0, sizeof want_count); memset(want_cycles, 0, sizeof want_cycles);
    for (unsigned i = 0; i < 1234; ++i) sim_exit(0x72, 55, 21);
    for (unsigned i = 0; i < 17; ++i) sim_exit(0x60, 100000, 400);
    sim_exit(0x9999, 1, 2);
    memcpy(snap_count, want_count, sizeof snap_count); memcpy(snap_cycles, want_cycles, sizeof snap_cycles);
    CHECK(stock_xprof_client_read(client_call, 0, 1, rows, STOCK_XPROF_KINDS, &n, meta) == StockXprofClientOk);
    CHECK(n == 2 && rows_match_expected(rows, n, snap_count, snap_cycles));
    CHECK(rows[1].key == 0x72 && rows[1].count == 1234 && rows[1].cycles == 1234 * 21);
    CHECK(meta[STOCK_XPROF_META_TOTAL_EXITS] == 1234 + 17 + 1 && meta[STOCK_XPROF_META_SUM_COUNTS] == 1234 + 17 + 1);
    CHECK(meta[STOCK_XPROF_META_OVF_COUNT] == 1 && meta[STOCK_XPROF_META_OVF_CYCLES] == 2 &&
          meta[STOCK_XPROF_META_OVF_LAST] == 0x9999);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] == 1234 * 21 + 17 * 400 + 2);
    CHECK(meta[STOCK_XPROF_META_GUEST_CYCLES] == 1234 * 55 + 17 * 100000 + 1 + 40); /* +40: run-up to the LATCH exit */
    CHECK(meta[STOCK_XPROF_META_TSC_ELAPSED] == meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES]);
    CHECK(meta[STOCK_XPROF_META_WINDOW] == 1 && meta[STOCK_XPROF_META_SERIAL_CYCLES] == 0);
    /* an empty window has no rows and a zero total */
    CHECK(sim_wire(STOCK_XPROF_OP_MARK, STOCK_XPROF_LAYOUT, 0, &rax));
    CHECK(stock_xprof_client_read(client_call, 0, 1, rows, 0, &n, meta) == StockXprofClientOk && n == 0);
    CHECK(meta[STOCK_XPROF_META_TOTAL_EXITS] == 0 && meta[STOCK_XPROF_META_SUM_COUNTS] == 0 &&
          meta[STOCK_XPROF_META_HOST_CYCLES] == 0 && meta[STOCK_XPROF_META_GUEST_CYCLES] == 40);
    return 0;
}

/* The client never trusts the reply: a row count above its capacity or a
 * foreign tag stops the read before any row is stored. */
static UINT64 liar_reply;
static unsigned liar_calls;
static int liar_call(void *context, UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax)
{
    (void)context; (void)subop; (void)rdx; (void)r8;
    ++liar_calls;
    *rax = liar_reply;
    return 1;
}
/* A board whose every READ answers the same value. */
static int liar_reads(void *context, UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax)
{
    (void)rdx; (void)r8;
    ++liar_calls;
    *rax = subop == STOCK_XPROF_OP_READ ? *(const UINT64 *)context : liar_reply;
    return 1;
}
/* As liar_reads, but the transport refuses every READ of a vCPU row. */
static int refuse_vcpu_reads(void *context, UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax)
{
    if (subop == STOCK_XPROF_OP_READ && rdx >= STOCK_XPROF_ROW_VCPU && rdx != STOCK_XPROF_ROW_META) return 0;
    return liar_reads(context, subop, rdx, r8, rax);
}
static int test_client_defence(void)
{
    StockXprofRow rows[4], before[4];
    UINT64 meta_smp[STOCK_XPROF_META_SMP_COUNT], vcpu_total;
    StockXprofVcpuRow vcpus[2], vcpus_before[2];
    UINT32 vcpu_count = 99;
    UINT64 answer;
    UINT64 meta[STOCK_XPROF_META_COUNT];
    UINT32 n = 99;
    memset(rows, 0x33, sizeof rows); memcpy(before, rows, sizeof rows);
    liar_reply = stock_xprof_tagged(STOCK_XPROF_ST_OK, 4); liar_calls = 0;
    CHECK(stock_xprof_client_read(liar_call, 0, 0, rows, 3, &n, meta) == StockXprofClientProtocol);
    CHECK(liar_calls == 1 && n == 0 && !memcmp(rows, before, sizeof rows));
    liar_reply = (0x534801ull << 40) | 2; liar_calls = 0; /* another owner's tag */
    CHECK(stock_xprof_client_read(liar_call, 0, 0, rows, 3, &n, meta) == StockXprofClientProtocol);
    CHECK(liar_calls == 1 && n == 0 && !memcmp(rows, before, sizeof rows));
    liar_reply = stock_xprof_tagged(9, 0); liar_calls = 0; /* status this layout does not define */
    CHECK(stock_xprof_client_read(liar_call, 0, 0, rows, 3, &n, meta) == StockXprofClientProtocol && liar_calls == 1);
    /* a success under the other layout's tag is no success */
    liar_reply = stock_xprof_tagged_as(4, STOCK_XPROF_ST_OK, 0); liar_calls = 0;
    CHECK(stock_xprof_client_read(liar_call, 0, 0, rows, 3, &n, meta) == StockXprofClientProtocol && liar_calls == 1);
    memset(vcpus, 0x33, sizeof vcpus); memcpy(vcpus_before, vcpus, sizeof vcpus);
    liar_reply = stock_xprof_tagged(STOCK_XPROF_ST_OK, 0); liar_calls = 0;
    CHECK(stock_xprof_client_read_smp(liar_call, 0, 0, rows, 3, &n, meta_smp, vcpus, 2, &vcpu_count) ==
          StockXprofClientProtocol && liar_calls == 1 && vcpu_count == 0);
    /* a vCPU total no layout 4 board has: no vCPU row is read */
    liar_reply = stock_xprof_tagged_as(4, STOCK_XPROF_ST_OK, 0);
    for (unsigned i = 0; i < 2; ++i) {
        vcpu_total = i ? 256 : 1; liar_calls = 0;
        CHECK(stock_xprof_client_read_smp(liar_reads, &vcpu_total, 0, rows, 3, &n, meta_smp, vcpus, 2,
                                          &vcpu_count) == StockXprofClientProtocol);
        CHECK(liar_calls == 1 + 17 && vcpu_count == 0 && !memcmp(vcpus, vcpus_before, sizeof vcpus));
    }
    /* a failure after the rows were read leaves no row count behind */
    liar_reply = stock_xprof_tagged_as(4, STOCK_XPROF_ST_OK, 2);
    answer = 256; n = 99;
    CHECK(stock_xprof_client_read_smp(liar_reads, &answer, 0, rows, 3, &n, meta_smp, vcpus, 2, &vcpu_count) ==
          StockXprofClientProtocol && n == 0);
    answer = 2; n = 99;
    CHECK(stock_xprof_client_read_smp(refuse_vcpu_reads, &answer, 0, rows, 3, &n, meta_smp, vcpus, 2,
                                      &vcpu_count) == StockXprofClientRejected && n == 0 && vcpu_count == 0);
    return 0;
}

static int test_serial(void)
{
    UINT64 rax, total = 0, sum = 0, rows = 0, k, n, c, m[10];
    const char *line;
    unsigned klines = 0;
    reset(); workload();
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    CHECK(out_len == 0);
    /* NOTE: one line at the next entry, none before it */
    sim_exit_begin(0x72, 40);
    { UINT64 r10; CHECK(wire33(STOCK_XPROF_OP_NOTE, 0x1122334455667788ull, 0x99, &rax, &r10) && r10 == HV_WIRE_ACCEPTED); }
    CHECK(rax == stock_xprof_tagged(STOCK_XPROF_ST_OK, 0) && out_len == 0);
    tsc += 70; sim_enter();
    ++want_count[0x72]; want_cycles[0x72] += 70;
    CHECK(!strcmp(out, "HV:XPROF:NOTE:M=1122334455667788:V=0000000000000099\r\n"));
    CHECK(timeline.live.serial_cycles == 900 && !stock_xprof_latch.serial_request);
    /* DUMP on request */
    out_len = 0; out[0] = 0;
    CHECK(sim_wire(STOCK_XPROF_OP_DUMP, 0xfeed, 0, &rax) && rax == stock_xprof_tagged(STOCK_XPROF_ST_OK, 0));
    CHECK(sscanf(out, "HV:XPROF:BEGIN:V=%llx:MARK=%llx:TOTAL=%llx:SUM=%llx:HOST=%llx:GUEST=%llx:SERIAL=%llx:TSC=%llx:REF=%llx:BACK=%llx\r\n",
                 &m[0], &m[1], &m[2], &m[3], &m[4], &m[5], &m[6], &m[7], &m[8], &m[9]) == 10);
    CHECK(m[0] == STOCK_XPROF_LAYOUT && m[1] == 0xfeed && m[2] == stock_wire_stats.exits && m[3] == m[2]);
    CHECK(m[4] + m[5] + m[6] == m[7] && m[6] == 900 && m[9] == 0);
    total = m[2];
    for (line = strstr(out, "HV:XPROF:K="); line; line = strstr(line + 1, "HV:XPROF:K=")) {
        CHECK(sscanf(line, "HV:XPROF:K=%llx:N=%llx:C=%llx\r\n", &k, &n, &c) == 3);
        CHECK(stock_xprof_kind(k) < STOCK_XPROF_KINDS && n == want_count[stock_xprof_kind(k)] &&
              c == want_cycles[stock_xprof_kind(k)]);
        sum += n; ++klines;
    }
    CHECK(klines == 5);
    line = strstr(out, "HV:XPROF:OVF:");
    CHECK(line && sscanf(line, "HV:XPROF:OVF:N=%llx:C=%llx:LAST=%llx\r\n", &n, &c, &k) == 3);
    CHECK(n == 10 && c == 330 && k == 0x4d2);
    CHECK(sum + n == total);
    line = strstr(out, "HV:XPROF:END:ROWS=");
    CHECK(line && sscanf(line, "HV:XPROF:END:ROWS=%llx\r\n", &rows) == 1 && rows == klines);
    CHECK(!strcmp(line + strlen("HV:XPROF:END:ROWS=0000000000000005"), "\r\n"));
    CHECK(timeline.live.serial_cycles == 1800);
    /* a dump never disturbs the guest's latch */
    CHECK(!stock_xprof_latch.latched);
    return 0;
}

/* What a guest can have printed ends: the request behind the last table or NOTE
 * line is refused, prints nothing and takes no sequence number. The requests
 * that print nothing go on. */
static int test_serial_limits(void)
{
    static const struct { UINT64 op; unsigned most; } kind[] = {
        { STOCK_XPROF_OP_DUMP, STOCK_XPROF_DUMPS }, { STOCK_XPROF_OP_NOTE, STOCK_XPROF_NOTES } };
    UINT64 rax;
    reset();
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    for (unsigned k = 0; k < 2; ++k) {
        for (unsigned i = 0; i < kind[k].most; ++i) {
            out_len = 0; out[0] = 0;
            CHECK(sim_wire(kind[k].op, 0xfeed, i, &rax) && out_len);
        }
        const UINT32 seq = session.next_seq;
        out_len = 0; out[0] = 0;
        CHECK(!sim_wire(kind[k].op, 0xfeed, 0, &rax) && rax == HV_WIRE_FAILURE);
        CHECK(!out_len && !stock_xprof_latch.serial_request && session.next_seq == seq);
    }
    CHECK(sim_wire(STOCK_XPROF_OP_MARK, STOCK_XPROF_LAYOUT, 0, &rax));
    CHECK(sim_wire(STOCK_XPROF_OP_LATCH_TOTAL, STOCK_XPROF_LAYOUT, 1000, &rax) && stock_xprof_latch.latched);
    return 0;
}

/* The fast-path row is empty: the entry stub retires no exit, so every exit
 * is in a row, a CR8 exit that reaches C (18h, intercepted for a TPR
 * sub-class) included, and host + guest + serial tile the window alone. The
 * two meta fields and the serial line stay in layout 2 and read zero. */
static int test_fast_row_empty(void)
{
    StockXprofRow rows[STOCK_XPROF_KINDS];
    UINT64 meta[STOCK_XPROF_META_COUNT], rax, guest = 0, host = 0, m[10];
    UINT32 row_count = 0;
    const char *line;

    reset();
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    sim_exit(0x7b, 5000, 80); /* before the window: stays out of the delta */
    CHECK(sim_wire(STOCK_XPROF_OP_MARK, STOCK_XPROF_LAYOUT, 0, &rax));
    for (unsigned i = 0; i < 2000; ++i) {
        sim_exit(i & 1 ? 0x7b : 0x400, 900 + i, 60);
        guest += 900 + i; host += 60;
    }
    sim_exit(0x18, 10, 6);
    guest += 10; host += 6;
    CHECK(stock_xprof_client_read(client_call, 0, 1, rows, STOCK_XPROF_KINDS, &row_count, meta) == StockXprofClientOk);
    CHECK(meta[STOCK_XPROF_META_FAST_COUNT] == 0 && meta[STOCK_XPROF_META_FAST_CYCLES] == 0);
    CHECK(meta[STOCK_XPROF_META_TOTAL_EXITS] == 2001 && meta[STOCK_XPROF_META_SUM_COUNTS] == 2001);
    CHECK(row_count == 3 && rows[0].key == 0x18 && rows[0].count == 1 && rows[0].cycles == 6 &&
          rows[1].key == 0x7b && rows[1].count == 1000 && rows[2].key == 0x400 && rows[2].count == 1000);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] == host);
    CHECK(meta[STOCK_XPROF_META_GUEST_CYCLES] == guest + 40); /* +40: run-up to the LATCH exit */
    CHECK(meta[STOCK_XPROF_META_TSC_BACKWARD] == 0 && meta[STOCK_XPROF_META_SERIAL_CYCLES] == 0);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES] == meta[STOCK_XPROF_META_TSC_ELAPSED]);

    /* whole-run serial table: the FAST line is still there, between OVF and
     * END, with both fields zero */
    out_len = 0; out[0] = 0;
    CHECK(sim_wire(STOCK_XPROF_OP_DUMP, 0xfa57, 0, &rax));
    CHECK(sscanf(out, "HV:XPROF:BEGIN:V=%llx:MARK=%llx:TOTAL=%llx:SUM=%llx:HOST=%llx:GUEST=%llx:SERIAL=%llx:TSC=%llx:REF=%llx:BACK=%llx\r\n",
                 &m[0], &m[1], &m[2], &m[3], &m[4], &m[5], &m[6], &m[7], &m[8], &m[9]) == 10);
    line = strstr(out, "HV:XPROF:FAST:N=0000000000000000:C=0000000000000000\r\n");
    CHECK(line && !strstr(line + 1, "HV:XPROF:FAST:"));
    CHECK(m[2] == stock_wire_stats.exits && m[3] == m[2] && m[9] == 0);
    CHECK(m[4] + m[5] + m[6] == m[7]);
    CHECK(strstr(line, "HV:XPROF:END:ROWS=") && strstr(out, "HV:XPROF:OVF:") < line);
    CHECK(strstr(out, "HV:XPROF:K=0000000000000018:N=0000000000000001:"));
    return 0;
}

/* Lock time and aborted entries on one timeline, against a script whose every
 * number is written out. */
static int test_lock_and_abort(void)
{
    StockXprofTimeline p;
    UINT64 r = 0;
    const StockXprofTable *live = &p.live;
    memset(&p, 0, sizeof p);
    stock_xprof_locked(&p, 50); /* no exit yet: nothing to book */
    CHECK(p.live.lock_cycles == 0 && p.live.tsc_backward == 0);
    stock_xprof_enter(&p, 100, &r);
    stock_xprof_exit(&p, 0x78, 1100);      /* 1000 guest */
    stock_xprof_locked(&p, 1130);          /* 30 lock */
    stock_xprof_locked(&p, 9000);          /* a wait took the lock again: still row 78h */
    CHECK(live->lock_cycles == 30);
    stock_xprof_enter(&p, 9100, &r);       /* 9100 - 1130 = 7970 host */
    CHECK(live->kind[0x78].cycles == 7970 && live->host_cycles == 7970 && live->guest_cycles == 1000);
    /* the entry at 9100 is given up: 4 before the abort, 500 of lock wait,
     * then 60 up to the entry that follows */
    stock_xprof_abort(&p, 9104);
    CHECK(!p.running && p.pending);
    stock_xprof_locked(&p, 9604);
    stock_xprof_enter(&p, 9664, &r);
    CHECK(live->kind[STOCK_XPROF_ABORTED].count == 1 && live->kind[STOCK_XPROF_ABORTED].cycles == 64);
    CHECK(live->lock_cycles == 530 && live->guest_cycles == 1000 && live->host_cycles == 8034);
    CHECK(live->kind[0x78].cycles == 7970 && live->kind[0x78].count == 1);
    CHECK(live->host_cycles + live->guest_cycles + live->lock_cycles == 9664 - 100);
    for (unsigned k = 0; k <= STOCK_XPROF_KINDS; ++k) CHECK(live->kind[k].count == (k == 0x78));
    /* the call that follows a #VMEXIT is needed: an entry without it has
     * already booked the whole interval as the exit's work */
    stock_xprof_exit(&p, 0x72, 9700);
    stock_xprof_enter(&p, 9800, &r);
    stock_xprof_locked(&p, 9900);
    CHECK(live->lock_cycles == 530 && live->kind[0x72].cycles == 100);
    /* a TSC step backwards between the exit and the lock adds nothing */
    stock_xprof_exit(&p, 0x72, 9900);
    stock_xprof_locked(&p, 9890);
    CHECK(live->lock_cycles == 530 && live->tsc_backward == 1);
    CHECK(stock_xprof_key(STOCK_XPROF_ABORTED) == 0xf0000000ull &&
          stock_xprof_kind(0xf0000000ull) == STOCK_XPROF_KINDS);
    /* list positions cover every cell but the overflow bucket, keys ascending */
    for (unsigned at = 1; at <= STOCK_XPROF_KINDS; ++at) {
        unsigned k = stock_xprof_listed(at);
        CHECK(k < STOCK_XPROF_CELLS && k != STOCK_XPROF_KINDS);
        CHECK(stock_xprof_key(stock_xprof_listed(at - 1)) < stock_xprof_key(k));
    }
    return 0;
}

/* One vCPU, one scripted run: every reply word, meta field and serial byte
 * is written here as a number worked out by hand from the script (guest
 * ticks, host ticks), not computed by the header under test. @registered:
 * the loop has handed the profile a table of one timeline, or none. */
static int test_one_vcpu_reference(int registered)
{
    static StockXprofTimeline *const one[1] = { &timeline };
    static const UINT64 delta_rows[3][3] = {
        { 0x78, 1, 100000 }, { 0x7b, 1, 400 }, { ~0ull, 1, 10 } };
    static const UINT64 delta_meta[14] = { 3, 3, 0, 0, 0x9999, 100410, 5390, 0, 105800, 21, 0, 1, 0, 0 };
    static const UINT64 total_rows[5][3] = {
        { 0x72, 26, 1750 }, { 0x78, 1, 100000 }, { 0x7b, 2, 600 }, { 0x400, 1, 300 }, { ~0ull, 1, 10 } };
    static const UINT64 total_meta[14] = { 32, 32, 1, 50, 0x9999, 102710, 9890, 0, 112600, 35, 0, 0, 0, 0 };
    static const char rows_text[] =
        "HV:XPROF:K=0000000000000078:N=0000000000000001:C=00000000000186A0\r\n"
        "HV:XPROF:K=000000000000007B:N=0000000000000002:C=0000000000000258\r\n"
        "HV:XPROF:K=0000000000000400:N=0000000000000001:C=000000000000012C\r\n"
        "HV:XPROF:K=FFFFFFFFFFFFFFFF:N=0000000000000001:C=000000000000000A\r\n"
        "HV:XPROF:OVF:N=0000000000000001:C=0000000000000032:LAST=0000000000009999\r\n"
        "HV:XPROF:FAST:N=0000000000000000:C=0000000000000000\r\n"
        "HV:XPROF:END:ROWS=0000000000000005\r\n";
    char want[2048];
    UINT64 rax;
    reset();
    if (registered) stock_xprof_board(one, 1);
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    sim_exit(0x7b, 1000, 200);
    sim_exit(0x400, 2000, 300);
    sim_exit(0x9999, 500, 50);
    CHECK(sim_wire(2, 2, 100, &rax) && rax == 0x5850020300000000ull); /* LATCH_DELTA, no MARK */
    reset();
    if (registered) stock_xprof_board(one, 1);
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    sim_exit(0x7b, 1000, 200);
    sim_exit(0x400, 2000, 300);
    sim_exit(0x9999, 500, 50);
    CHECK(sim_wire(0, 2, 0, &rax) && rax == 0x58500200000000B0ull); /* MARK: 176 kinds */
    sim_exit(0x7b, 5000, 400);
    sim_exit(0x78, 100, 100000);
    sim_exit(~0ull, 250, 10);
    CHECK(sim_wire(2, 2, 100, &rax) && rax == 0x5850020000000003ull);
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned f = 0; f < 3; ++f) CHECK(sim_wire(3, i, f, &rax) && rax == delta_rows[i][f]);
    for (unsigned i = 0; i < 14; ++i) CHECK(sim_wire(3, 0xffffffffull, i, &rax) && rax == delta_meta[i]);
    CHECK(sim_wire(1, 2, 100, &rax) && rax == 0x5850020000000005ull);
    for (unsigned i = 0; i < 5; ++i)
        for (unsigned f = 0; f < 3; ++f) CHECK(sim_wire(3, i, f, &rax) && rax == total_rows[i][f]);
    for (unsigned i = 0; i < 14; ++i) CHECK(sim_wire(3, 0xffffffffull, i, &rax) && rax == total_meta[i]);
    out_len = 0; out[0] = 0;
    CHECK(sim_wire(5, 0xfeed, 0, &rax) && rax == 0x5850020000000000ull);
    snprintf(want, sizeof want, "%s%s%s",
        "HV:XPROF:BEGIN:V=0000000000000002:MARK=000000000000FEED:TOTAL=000000000000003E:SUM=000000000000003E"
        ":HOST=00000000000199B0:GUEST=0000000000002B52:SERIAL=0000000000000000:TSC=000000000001C502"
        ":REF=0000000000000023:BACK=0000000000000000\r\n",
        "HV:XPROF:K=0000000000000072:N=0000000000000038:C=0000000000000F50\r\n", rows_text);
    CHECK(!strcmp(out, want));
    /* the dump's own 900 ticks are serial time in the next table */
    out_len = 0; out[0] = 0;
    CHECK(sim_wire(5, 0xfeee, 0, &rax) && rax == 0x5850020000000000ull);
    snprintf(want, sizeof want, "%s%s%s",
        "HV:XPROF:BEGIN:V=0000000000000002:MARK=000000000000FEEE:TOTAL=000000000000003F:SUM=000000000000003F"
        ":HOST=00000000000199F6:GUEST=0000000000002B7A:SERIAL=0000000000000384:TSC=000000000001C8F4"
        ":REF=0000000000000023:BACK=0000000000000000\r\n",
        "HV:XPROF:K=0000000000000072:N=0000000000000039:C=0000000000000F96\r\n", rows_text);
    CHECK(!strcmp(out, want));
    /* replies that change nothing: another layout, a short buffer, READ past
     * the rows and past the 14 totals, the per-vCPU selector */
    CHECK(sim_wire(1, 4, 100, &rax) && rax == 0x5850020200000002ull);
    CHECK(sim_wire(0, 4, 0, &rax) && rax == 0x5850020200000002ull);
    CHECK(sim_wire(1, 2, 4, &rax) && rax == 0x5850020100000005ull);
    CHECK(!sim_wire(3, 5, 0, &rax) && rax == HV_WIRE_FAILURE);
    CHECK(!sim_wire(3, 0xffffffffull, 14, &rax) && rax == HV_WIRE_FAILURE);
    CHECK(!sim_wire(3, 0x100000000ull, 0, &rax) && rax == HV_WIRE_FAILURE);
    out_len = 0; out[0] = 0;
    CHECK(sim_wire(4, 0x0102030405060708ull, 0x99, &rax) && rax == 0x5850020000000000ull);
    CHECK(!strcmp(out, "HV:XPROF:NOTE:M=0102030405060708:V=0000000000000099\r\n"));
    CHECK(timeline.live.lock_cycles == 0);
    return 0;
}

/* Several vCPUs. Each has a clock of its own, far from the others, so that a
 * sample of one processor subtracted from another's shows. */
#define VCPUS 255
static StockXprofTimeline vt[VCPUS];
static StockXprofTimeline *vp[VCPUS];
static UINT64 vclk[VCPUS];

static void reset_vcpus(unsigned n)
{
    memset(vt, 0, sizeof vt); memset(&stock_xprof_latch, 0, sizeof stock_xprof_latch);
    memset(&stock_wire_stats, 0, sizeof stock_wire_stats); memset(&session, 0, sizeof session);
    for (unsigned v = 0; v < VCPUS; ++v) { vp[v] = &vt[v]; vclk[v] = (UINT64)(v + 1) << 40; }
    stock_xprof_board(vp, n);
    asker = &vt[0];
    ref = 100; out_len = 0; out[0] = 0;
}

/* The run-loop order of one processor: @ticks pass, then the call. */
static void v_enter(unsigned v, UINT64 ticks)
{
    vclk[v] += ticks;
    stock_xprof_enter(&vt[v], vclk[v], &ref);
}
static void v_exit(unsigned v, UINT64 code, UINT64 guest, UINT64 lock)
{
    UINT64 at = vclk[v] + guest;
    vclk[v] = at + lock;
    ++stock_wire_stats.exits;
    STOCK_XPROF_EXIT_LOCKED(&vt[v], code, at, vclk[v]);
}
static void v_abort(unsigned v, UINT64 before, UINT64 lock)
{
    UINT64 at = vclk[v] + before;
    vclk[v] = at + lock;
    STOCK_XPROF_ABORT(&vt[v], at, vclk[v]);
}
/* A request of vCPU @v whose #VMEXIT is already booked: no TSC passes. */
static int v_wire(unsigned v, UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax)
{
    UINT64 r10;
    asker = &vt[v];
    return wire33(subop, rdx, r8, rax, &r10) && r10 == HV_WIRE_ACCEPTED;
}

/* Every word of the latch, as vCPU @v reads it, against literals. */
static int latch_is(unsigned v, const UINT64 (*rows)[3], UINT32 row_count, const UINT64 *meta,
                    const UINT64 (*vcpu)[6], unsigned n)
{
    UINT64 rax;
    for (UINT32 i = 0; i < row_count; ++i)
        for (unsigned f = 0; f < 3; ++f) CHECK(v_wire(v, 3, i, f, &rax) && rax == rows[i][f]);
    CHECK(!v_wire(v, 3, row_count, 0, &rax));
    for (unsigned i = 0; i < 17; ++i) CHECK(v_wire(v, 3, 0xffffffffull, i, &rax) && rax == meta[i]);
    CHECK(!v_wire(v, 3, 0xffffffffull, 17, &rax));
    for (unsigned k = 0; k < n; ++k)
        for (unsigned f = 0; f < 6; ++f) CHECK(v_wire(v, 3, 0x100000000ull + k, f, &rax) && rax == vcpu[k][f]);
    CHECK(!v_wire(v, 3, 0x100000000ull + n, 0, &rax) && !v_wire(v, 3, 0x100000000ull, 6, &rax));
    return 0;
}

/* MARK with the four states a vCPU can be in: 0 asks, 1 is in guest mode, 2
 * waits after HLT, 3 has never entered. */
static int test_mark_states(void)
{
    static const UINT64 early_rows[2][3] = { { 0x400, 1, 25 }, { 0xf0000000ull, 1, 10 } };
    static const UINT64 early_meta[17] = { 1, 1, 0, 0, 0, 35, 200, 0, 251, 30, 0, 1, 0, 0, 4, 16, 251 };
    static const UINT64 early_vcpu[4][6] = {
        { 0, 0, 0, 0, 0, 0 }, { 1, 35, 200, 16, 251, 0 }, { 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0 } };
    static const UINT64 rows[5][3] = {
        { 0x61, 1, 7 }, { 0x72, 1, 9 }, { 0x7b, 1, 0 }, { 0x400, 1, 25 }, { 0xf0000000ull, 1, 10 } };
    static const UINT64 meta[17] = { 4, 4, 0, 0, 0, 51, 550, 0, 96, 40, 0, 1, 0, 0, 4, 29, 630 };
    static const UINT64 vcpu[4][6] = {
        { 0, 0, 90, 6, 96, 0 }, { 2, 44, 200, 16, 260, 0 }, { 1, 7, 60, 3, 70, 0 }, { 1, 0, 200, 4, 204, 0 } };
    static const UINT64 again_rows[1][3] = { { 0x60, 1, 2 } };
    static const UINT64 again_meta[17] = { 1, 1, 0, 0, 0, 2, 27, 0, 11, 0, 0, 1, 0, 0, 4, 3, 32 };
    static const UINT64 again_vcpu[4][6] = {
        { 1, 2, 16, 3, 21, 0 }, { 0, 0, 11, 0, 11, 0 }, { 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0 } };
    UINT64 rax;

    reset_vcpus(4);
    v_enter(0, 0); v_enter(1, 0); v_enter(2, 0);
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    v_exit(2, 0x78, 100, 10);                  /* 2 waits */
    v_exit(1, 0x7b, 50, 10); v_enter(1, 10);   /* 1 is in guest mode */
    v_exit(0, 0x72, 500, 2);
    CHECK(v_wire(0, 2, 4, 1000, &rax) && rax == 0x5850040300000000ull); /* no MARK yet */
    ref = 110;
    CHECK(v_wire(0, 0, 4, 0, &rax) && rax == 0x58500400000000B1ull);    /* 177 rows at most */
    v_enter(0, 8);

    v_exit(1, 0x400, 100, 5); v_enter(1, 25);
    v_abort(1, 4, 10); v_enter(1, 6);
    ref = 140;
    v_exit(1, 0x72, 100, 1);                   /* 2 still waits, 3 has not entered */
    CHECK(v_wire(1, 2, 4, 1000, &rax) && rax == 0x5850040000000002ull);
    CHECK(!latch_is(1, early_rows, 2, early_meta, early_vcpu, 4));
    v_enter(1, 9);

    v_enter(2, 390);                           /* the wait that MARK fell into stays outside */
    v_exit(2, 0x61, 60, 3); v_enter(2, 7);
    v_enter(3, 0);
    v_exit(3, 0x7b, 200, 4);                   /* 3 is left waiting */
    ref = 150;
    v_exit(0, 0x72, 90, 6);
    CHECK(v_wire(0, 2, 4, 1000, &rax) && rax == 0x5850040000000005ull);
    CHECK(!latch_is(0, rows, 5, meta, vcpu, 4));
    /* too small a buffer keeps the latch, vCPU rows included, although every
     * total has moved on since */
    v_enter(0, 3); v_exit(0, 0x60, 8, 1);
    CHECK(v_wire(0, 2, 4, 0, &rax) && (rax >> 32) == 0x58500401ull);
    CHECK(!latch_is(0, rows, 5, meta, vcpu, 4));

    /* a second MARK replaces the first on every vCPU: 0 asks, 1 and 2 are in
     * guest mode, 3 waits */
    CHECK(v_wire(0, 0, 4, 0, &rax));
    v_enter(0, 5);
    v_exit(0, 0x60, 16, 3); v_enter(0, 2);
    v_exit(1, 0x72, 11, 0);
    CHECK(v_wire(1, 2, 4, 1000, &rax) && rax == 0x5850040000000001ull);
    CHECK(!latch_is(1, again_rows, 1, again_meta, again_vcpu, 4));

    /* a vCPU that had not entered at MARK asks: the reference span is still
     * the MARK's, and its own window starts at its first entry */
    reset_vcpus(2);
    v_enter(0, 0);
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    v_exit(0, 0x72, 5, 0);
    ref = 200;
    CHECK(v_wire(0, 0, 4, 0, &rax));
    v_enter(0, 1);
    ref = 230;
    v_enter(1, 0); v_exit(1, 0x72, 9, 2);
    CHECK(v_wire(1, 2, 4, 1000, &rax) && rax == 0x5850040000000000ull);
    CHECK(v_wire(1, 3, 0xffffffffull, 9, &rax) && rax == 30);
    CHECK(v_wire(1, 3, 0xffffffffull, 8, &rax) && rax == 11);
    CHECK(v_wire(1, 3, 0xffffffffull, 0, &rax) && rax == 0);
    return 0;
}

/* Serial table of two vCPUs, byte for byte; both clients on the wrong board. */
static int test_two_vcpu_output(void)
{
    /* the header line after MARK, the same for both forms of the table */
    static const char totals[] =
        ":TOTAL=0000000000000004:SUM=0000000000000004"
        ":HOST=00000000000000B8:GUEST=00000000000001DC:SERIAL=0000000000000000:TSC=00000000000000D9"
        ":REF=000000000000001E:BACK=0000000000000000:VCPUS=0000000000000002:LOCK=000000000000003E"
        ":ELAPSED=00000000000002D2\r\n";
    static const char table[] =
        "HV:XPROF:K=0000000000000072:N=0000000000000001:C=000000000000000A\r\n"
        "HV:XPROF:K=0000000000000078:N=0000000000000001:C=0000000000000000\r\n"
        "HV:XPROF:K=000000000000007B:N=0000000000000001:C=0000000000000032\r\n"
        "HV:XPROF:K=0000000000000400:N=0000000000000001:C=0000000000000064\r\n"
        "HV:XPROF:K=00000000F0000000:N=0000000000000001:C=0000000000000018\r\n"
        "HV:XPROF:OVF:N=0000000000000000:C=0000000000000000:LAST=0000000000000000\r\n"
        "HV:XPROF:FAST:N=0000000000000000:C=0000000000000000\r\n";
    static const char vcpu_lines[] = /* the stop dump's only */
        "HV:XPROF:VCPU:ID=0000000000000000:EXITS=0000000000000002:HOST=000000000000003C"
        ":GUEST=000000000000008C:LOCK=0000000000000011:TSC=00000000000000D9:BACK=0000000000000000\r\n"
        "HV:XPROF:VCPU:ID=0000000000000001:EXITS=0000000000000002:HOST=000000000000007C"
        ":GUEST=0000000000000150:LOCK=000000000000002D:TSC=00000000000001F9:BACK=0000000000000000\r\n";
    static const char end[] = "HV:XPROF:END:ROWS=0000000000000005\r\n";
    char want[2048];
    static StockXprofTimeline saved[2];
    static StockXprofLatch latch;
    StockXprofRow rows[4];
    StockXprofVcpuRow vcpus[2];
    UINT64 meta[17], rax, r10, seq;
    UINT32 count = 9, vcpu_count = 9;

    reset_vcpus(2);
    v_enter(0, 0); v_enter(1, 0);
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    v_exit(0, 0x7b, 100, 10); v_enter(0, 50);
    v_exit(1, 0x400, 300, 30); v_enter(1, 100);
    v_abort(1, 4, 10); v_enter(1, 20);
    v_exit(1, 0x78, 36, 5);
    v_exit(0, 0x72, 40, 7);
    ref = 130;
    /* the guest cannot name the stop dump's mark: refused, nothing asked for,
     * no sequence number used */
    seq = session.next_seq;
    CHECK(!v_wire(0, 5, 0x53544f50ull, 0, &rax) && rax == HV_WIRE_FAILURE);
    CHECK(!stock_xprof_latch.serial_request && session.next_seq == seq);
    CHECK(v_wire(0, 5, 0xfeed, 0, &rax) && rax == 0x5850040000000000ull);
    v_enter(0, 10);
    stock_xprof_serial(&stock_xprof_latch, stock_wire_stats.exits, stock_uart, stock_uart_hex, &vt[0]);
    snprintf(want, sizeof want, "HV:XPROF:BEGIN:V=0000000000000004:MARK=000000000000FEED%s%s%s", totals, table, end);
    CHECK(!strcmp(out, want));
    out_len = 0; out[0] = 0;
    STOCK_XPROF_STOP(&vt[0]);
    snprintf(want, sizeof want, "HV:XPROF:BEGIN:V=0000000000000004:MARK=0000000053544F50%s%s%s%s", totals, table,
             vcpu_lines, end);
    CHECK(!strcmp(out, want));

    /* a layout 2 request on two vCPUs: refused by version, nothing changes */
    CHECK(v_wire(0, 1, 4, 100, &rax) && rax == 0x5850040000000005ull);
    saved[0] = vt[0]; saved[1] = vt[1]; latch = stock_xprof_latch;
    CHECK(v_wire(0, 0, 2, 0, &rax) && rax == 0x5850040200000004ull);
    CHECK(v_wire(0, 1, 2, 100, &rax) && rax == 0x5850040200000004ull);
    CHECK(v_wire(0, 2, 2, 100, &rax) && rax == 0x5850040200000004ull);
    asker = &vt[0];
    CHECK(stock_xprof_client_read(client_call_v, 0, 0, rows, 4, &count, meta) == StockXprofClientBadVersion);
    CHECK(count == 0 && !memcmp(&latch, &stock_xprof_latch, sizeof latch));
    CHECK(!vt[0].marked && !vt[1].marked && !memcmp(&saved[1], &vt[1], sizeof vt[1]));
    CHECK(!memcmp(&saved[0].latched, &vt[0].latched, sizeof vt[0].latched));

    /* a layout 4 request on one vCPU */
    reset(); workload();
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    latch = stock_xprof_latch; saved[0] = timeline;
    CHECK(wire33(1, 4, 100, &rax, &r10) && r10 == HV_WIRE_ACCEPTED && rax == 0x5850020200000002ull);
    CHECK(wire33(0, 4, 0, &rax, &r10) && rax == 0x5850020200000002ull);
    CHECK(!memcmp(&latch, &stock_xprof_latch, sizeof latch) && !memcmp(&saved[0], &timeline, sizeof timeline));
    CHECK(stock_xprof_client_read_smp(client_call, 0, 0, rows, 4, &count, meta, vcpus, 2, &vcpu_count) ==
          StockXprofClientBadVersion);
    CHECK(count == 0 && vcpu_count == 0 && !stock_xprof_latch.latched && !timeline.marked);
    /* with one vCPU the guest may name any mark, the stop's included */
    CHECK(wire33(5, 0x53544f50ull, 0, &rax, &r10) && r10 == HV_WIRE_ACCEPTED && rax == 0x5850020000000000ull);
    CHECK(stock_xprof_latch.serial_request && stock_xprof_latch.dump_mark == 0x53544f50ull);
    return 0;
}

/* Every cell nonzero and one entry aborted: the most rows a latch holds, and
 * the last of them read back. */
static int test_full_table(void)
{
    UINT64 rax;
    reset_vcpus(2);
    v_enter(0, 0); v_enter(1, 0);
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    for (UINT64 code = 0; code <= 0x408; ++code) {
        if (code > 0xa6 && code < 0x400) continue;
        v_exit(0, code == 0x408 ? ~0ull : code, 1, 0); v_enter(0, 3);
    }
    v_abort(1, 4, 2); v_enter(1, 5);
    v_exit(0, 0x72, 1, 0);
    CHECK(v_wire(0, 1, 4, 176, &rax) && rax == 0x58500401000000B1ull); /* short: 177 rows needed */
    CHECK(v_wire(0, 1, 4, 177, &rax) && rax == 0x58500400000000B1ull);
    CHECK(v_wire(0, 3, 0, 0, &rax) && rax == 0);
    CHECK(v_wire(0, 3, 175, 0, &rax) && rax == 0xf0000000ull);
    CHECK(v_wire(0, 3, 175, 1, &rax) && rax == 1);
    CHECK(v_wire(0, 3, 175, 2, &rax) && rax == 9);
    CHECK(v_wire(0, 3, 176, 0, &rax) && rax == ~0ull);
    CHECK(v_wire(0, 3, 176, 1, &rax) && rax == 1);
    CHECK(v_wire(0, 3, 176, 2, &rax) && rax == 3);
    CHECK(!v_wire(0, 3, 177, 0, &rax));
    return 0;
}

/* One-vCPU numbers of a delta window that the reference run cannot show: it
 * has no backward TSC step, and no cell or sum near its limit. */
static int test_one_vcpu_limits(void)
{
    UINT64 rax;
    reset();
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    sim_exit_begin(0x7b, 100); tsc -= 40; sim_enter(); /* one step back before MARK */
    CHECK(sim_wire(0, 2, 0, &rax));
    for (unsigned i = 0; i < 2; ++i) { sim_exit_begin(0x7b, 100); tsc -= 40; sim_enter(); }
    CHECK(sim_wire(2, 2, 100, &rax) && rax == 0x5850020000000001ull);
    CHECK(sim_wire(3, 0xffffffffull, 10, &rax) && rax == 2);
    CHECK(sim_wire(1, 2, 100, &rax));
    CHECK(sim_wire(3, 0xffffffffull, 10, &rax) && rax == 3);

    /* a base above its live cell gives 0, never a wrapped difference */
    reset();
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    sim_exit(0x7b, 10, 5); sim_exit(0x400, 10, 5);
    CHECK(sim_wire(0, 2, 0, &rax));
    sim_exit(0x7b, 10, 5); sim_exit(0x400, 10, 5);
    timeline.base.kind[0x7b].count = timeline.live.kind[0x7b].count + 5;
    timeline.base.kind[stock_xprof_kind(0x400)].cycles = timeline.live.kind[stock_xprof_kind(0x400)].cycles + 5;
    CHECK(sim_wire(2, 2, 100, &rax) && rax == 0x5850020000000001ull);
    CHECK(sim_wire(3, 0, 0, &rax) && rax == 0x400);
    CHECK(sim_wire(3, 0, 1, &rax) && rax == 1);
    CHECK(sim_wire(3, 0, 2, &rax) && rax == 0);

    /* the sum of the counts stays at 2^64-1 */
    timeline.live.kind[0x7b].count = (1ull << 63) + 5;
    timeline.live.kind[stock_xprof_kind(0x400)].count = (1ull << 63) + 5;
    CHECK(sim_wire(1, 2, 100, &rax));
    CHECK(sim_wire(3, 0xffffffffull, 1, &rax) && rax == ~0ull);
    return 0;
}

/* Run @t's next entry through the hook and say what it printed. */
static int entry_says(StockXprofTimeline *t, const char *line)
{
    struct { UINT64 last_clock; } storage = { 1 }, *run = &storage;
    out_len = 0; out[0] = 0;
    STOCK_XPROF_ENTER(t, &run->last_clock);
    return !strcmp(out, line);
}

/* A loop that runs several vCPUs and never registered them says so, once. */
static int test_unregistered_board(void)
{
    reset_vcpus(0);
    CHECK(entry_says(&vt[0], ""));
    memset(&vt[0], 0, sizeof vt[0]); /* the same record, cold again: still one vCPU */
    CHECK(entry_says(&vt[0], ""));
    CHECK(entry_says(&vt[1], "HV:XPROF:NOBOARD\r\n"));
    CHECK(entry_says(&vt[1], ""));
    CHECK(entry_says(&vt[2], ""));
    reset_vcpus(1); /* a table of one is no table for a second vCPU */
    CHECK(entry_says(&vt[0], ""));
    CHECK(entry_says(&vt[1], "HV:XPROF:NOBOARD\r\n"));
    reset_vcpus(2);
    CHECK(entry_says(&vt[0], ""));
    CHECK(entry_says(&vt[1], ""));
    return 0;
}

/* A backward step, and saturation, of one vCPU among several. */
static int test_vcpu_anomalies(void)
{
    UINT64 rax, meta[17], field[6];
    reset_vcpus(3);
    v_enter(0, 0); v_enter(1, 0); v_enter(2, 0);
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    v_exit(1, 0x7b, 100, 0);
    vclk[1] -= 40; v_enter(1, 0);              /* vCPU 1's TSC runs backwards */
    v_exit(2, 0x7b, 100, 8); v_enter(2, 8);
    v_exit(0, 0x72, 100, 0);
    CHECK(v_wire(0, 1, 4, 100, &rax));
    CHECK(v_wire(0, 3, 0xffffffffull, 10, &rax) && rax == 1);
    for (unsigned v = 0; v < 3; ++v)
        CHECK(v_wire(0, 3, 0x100000000ull + v, 5, &rax) && rax == (v == 1));
    CHECK(vt[0].live.tsc_backward == 0 && vt[2].live.tsc_backward == 0);

    /* sums over vCPUs stay at 2^64-1 */
    for (unsigned v = 1; v < 3; ++v) {
        vt[v].live.lock_cycles = (1ull << 63) + 5;
        vt[v].live.kind[0x7b].count = (1ull << 63) + 5;
        vt[v].live.kind[0x7b].cycles = (1ull << 63) + 5;
        vt[v].live.host_cycles = (1ull << 63) + 5;
    }
    stock_xprof_window_meta(&stock_xprof_latch.board, &vt[0], 0, stock_wire_stats.exits, meta);
    CHECK(meta[15] == ~0ull && meta[1] == ~0ull && meta[5] == ~0ull);
    stock_xprof_cell(&stock_xprof_latch.board, &vt[0], 0, 0x7b, &field[0], &field[1]);
    CHECK(field[0] == ~0ull && field[1] == ~0ull);
    vt[0].live.lock_cycles = ~0ull - 3;        /* one vCPU's own accumulator */
    v_enter(0, 0); v_exit(0, 0x72, 1, 100);
    CHECK(vt[0].live.lock_cycles == ~0ull);

    /* OVF_LAST is the lowest-numbered vCPU's, whatever ran last */
    reset_vcpus(3);
    v_enter(0, 0); v_enter(1, 0); v_enter(2, 0);
    v_exit(1, 0x9999, 1, 0); v_exit(2, 0x8888, 1, 0);
    stock_xprof_window_meta(&stock_xprof_latch.board, &vt[0], 0, stock_wire_stats.exits, meta);
    CHECK(meta[2] == 2 && meta[4] == 0x9999);
    v_exit(0, 0x7777, 1, 0);
    stock_xprof_window_meta(&stock_xprof_latch.board, &vt[0], 0, stock_wire_stats.exits, meta);
    CHECK(meta[2] == 3 && meta[4] == 0x7777);
    return 0;
}

/* The model of the randomised test keeps no counter. It logs every stretch
 * of TSC and every exit with the vCPU and the TSC at which it began, and a
 * window is what began at or after that vCPU's window start: its first entry
 * (total), or after a MARK the last entry if it was in guest mode, else its
 * next entry. */
enum { SegHost, SegGuest, SegLock, SegSerial, SegExit };
typedef struct { UINT64 at, len; UINT16 code; UINT8 vcpu, what; } Seg;
#define SEGS 200000
static Seg seg[SEGS];
static unsigned segs;
static struct { UINT64 first, entered, since, taken; UINT16 code; UINT8 state; } mv[VCPUS];
enum { ModelCold, ModelGuest, ModelPending };
static UINT64 first_ref_of[VCPUS], mark_ref;
#define NEVER (~0ull)

/* EXITCODEs of the run in key order, then one outside Table C-1. */
static const UINT64 model_code[] = { 0x60, 0x61, 0x72, 0x78, 0x7b, 0x400, 0x407, 0xf0000000ull, ~0ull, 0x9999 };
enum { ModelCpuid = 2, ModelAbort = 7, ModelOverflow = 9, ModelCodes = 10 };

static void log_seg(unsigned v, unsigned what, unsigned code, UINT64 at, UINT64 len)
{
    Seg s = { at, len, (UINT16)code, (UINT8)v, (UINT8)what };
    if (segs < SEGS) seg[segs++] = s;
}
static void m_enter(unsigned v, UINT64 ticks)
{
    UINT64 t = vclk[v] + ticks;
    if (mv[v].state == ModelPending) log_seg(v, SegHost, mv[v].code, mv[v].taken, t - mv[v].taken);
    if (mv[v].state == ModelCold) { mv[v].first = t; first_ref_of[v] = ref; }
    if (mv[v].since == NEVER) mv[v].since = t;
    mv[v].state = ModelGuest; mv[v].entered = t;
    v_enter(v, ticks);
}
static void m_exit(unsigned v, unsigned code, UINT64 guest, UINT64 lock)
{
    UINT64 at = vclk[v] + guest;
    log_seg(v, SegGuest, code, mv[v].entered, guest);
    log_seg(v, SegExit, code, at, 0);
    log_seg(v, SegLock, code, at, lock);
    mv[v].state = ModelPending; mv[v].code = (UINT16)code; mv[v].taken = at + lock;
    v_exit(v, model_code[code], guest, lock);
}
static void m_abort(unsigned v, UINT64 before, UINT64 lock)
{
    UINT64 at = vclk[v] + before;
    log_seg(v, SegHost, ModelAbort, mv[v].entered, before);
    log_seg(v, SegExit, ModelAbort, mv[v].entered, 0); /* in a window with its stretch */
    log_seg(v, SegLock, ModelAbort, at, lock);
    mv[v].state = ModelPending; mv[v].code = ModelAbort; mv[v].taken = at + lock;
    v_abort(v, before, lock);
}
static void m_serial(unsigned v, UINT64 ticks)
{
    stock_xprof_serial(&stock_xprof_latch, stock_wire_stats.exits, stock_uart, stock_uart_hex, &vt[v]);
    log_seg(v, SegSerial, 0, vclk[v], ticks);
    vclk[v] += ticks; mv[v].entered = vclk[v];
    stock_xprof_resume(&vt[v], vclk[v]);
}
typedef struct {
    UINT64 count[ModelCodes], cycles[ModelCodes];
    UINT64 vcpu[VCPUS][6], host, guest, lock, serial, elapsed, exits, total_exits, tsc, ref;
} Want;

/* What a LATCH that vCPU @r asks now must report; its #VMEXIT is booked. */
static void model_window(Want *w, unsigned n, unsigned r, int delta)
{
    memset(w, 0, sizeof *w);
    for (unsigned i = 0; i < segs; ++i) {
        const Seg *s = &seg[i];
        UINT64 start = delta ? mv[s->vcpu].since : mv[s->vcpu].first;
        if (s->at < start) continue;
        if (s->what == SegExit) {
            ++w->count[s->code];
            if (s->code != ModelAbort) { ++w->vcpu[s->vcpu][0]; ++w->exits; }
        } else if (s->what == SegHost) { w->cycles[s->code] += s->len; w->vcpu[s->vcpu][1] += s->len; w->host += s->len; }
        else if (s->what == SegGuest) { w->vcpu[s->vcpu][2] += s->len; w->guest += s->len; }
        else if (s->what == SegLock) { w->vcpu[s->vcpu][3] += s->len; w->lock += s->len; }
        else w->serial += s->len;
    }
    if (delta) { --w->count[ModelCpuid]; --w->vcpu[r][0]; --w->exits; } /* the request itself */
    for (unsigned v = 0; v < n; ++v) {
        UINT64 start = delta ? mv[v].since : mv[v].first;
        UINT64 end = mv[v].state == ModelGuest ? mv[v].entered : mv[v].taken;
        if (mv[v].state != ModelCold && start != NEVER && end > start) w->vcpu[v][4] = end - start;
        w->elapsed += w->vcpu[v][4];
    }
    w->tsc = w->vcpu[r][4];
    w->ref = ref - (delta ? mark_ref : first_ref_of[r]);
    w->total_exits = w->exits;
}

/* A request of the client functions: one CPUID exit of the asking vCPU. The
 * model takes its window where the hypervisor takes the latch. */
static Want client_want;
static int client_call_v(void *context, UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax)
{
    unsigned v = (unsigned)(asker - vt);
    int ok;
    (void)context;
    m_exit(v, ModelCpuid, 40, 3);
    if (subop == 1 || subop == 2) model_window(&client_want, stock_xprof_latch.board.count, v, subop == 2);
    ok = v_wire(v, subop, rdx, r8, rax);
    m_enter(v, 70);
    return ok;
}

static int check_latch(const Want *w, unsigned n, int delta, const StockXprofRow *rows, UINT32 row_count,
                       const UINT64 *meta, const StockXprofVcpuRow *vcpus)
{
    UINT32 at = 0;
    UINT64 cycles = 0;
    for (unsigned c = 0; c < ModelOverflow; ++c) {
        if (!w->count[c]) continue;
        CHECK(at < row_count && rows[at].key == model_code[c] && rows[at].count == w->count[c] &&
              rows[at].cycles == w->cycles[c]);
        cycles += rows[at].cycles;
        ++at;
    }
    CHECK(at == row_count);
    CHECK(meta[0] == w->total_exits && meta[1] == w->exits && meta[2] == w->count[ModelOverflow] &&
          meta[3] == w->cycles[ModelOverflow] && meta[4] == (meta[4] ? 0x9999u : 0u));
    CHECK(meta[5] == w->host && meta[6] == w->guest && meta[7] == w->serial && meta[8] == w->tsc &&
          meta[9] == w->ref && meta[10] == 0 && meta[11] == (UINT64)delta && !meta[12] && !meta[13]);
    CHECK(meta[14] == n && meta[15] == w->lock && meta[16] == w->elapsed);
    CHECK(meta[5] + meta[6] + meta[15] + meta[7] + meta[13] == meta[16]);
    CHECK(cycles + meta[3] == meta[5]);
    for (unsigned v = 0; v < n; ++v)
        for (unsigned f = 0; f < 6; ++f) CHECK(vcpus[v].field[f] == w->vcpu[v][f]);
    return 0;
}

static int test_random_vcpus(unsigned n, unsigned steps)
{
    static Want want;
    static StockXprofVcpuRow vcpus[VCPUS + 1], untouched[VCPUS + 1];
    StockXprofRow rows[ModelCodes];
    UINT64 meta[17], rax;
    UINT32 row_count, vcpu_count;
    int marked = 0;
    unsigned latches = 0, deltas = 0;
    unsigned at_mark[3] = { 0, 0, 0 }; /* states of the other vCPUs when a MARK ran */

    reset_vcpus(n);
    memset(mv, 0, sizeof mv); segs = 0; lcg_state = 0x123456789ull + n;
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    m_enter(0, 1); /* the first processor runs from the start; the others join, or never do */
    for (unsigned step = 0; step < steps; ++step) {
        unsigned v = (unsigned)(lcg() % n), what = (unsigned)(lcg() % 64);
        ref += lcg() % 3;
        if (mv[v].state == ModelCold) { /* the last one stays out for the first quarter */
            if (what < 16 && (v + 1 < n || step > steps / 4)) m_enter(v, 1 + lcg() % 500);
        }
        else if (mv[v].state == ModelPending) { m_enter(v, 1 + lcg() % 2000); }
        else if (what < 6) m_abort(v, lcg() % 9, lcg() % 90);
        else if (what < 12) m_exit(v, 3, lcg() % 1000, lcg() % 50); /* HLT: stays until picked again */
        else if (what == 12) {
            m_exit(v, ModelCpuid, lcg() % 100, lcg() % 50);
            CHECK(v_wire(v, 0, 4, 0, &rax) && (rax >> 32) == 0x58500400ull);
            for (unsigned u = 0; u < n; ++u) {
                if (u != v) ++at_mark[mv[u].state];
                mv[u].since = mv[u].state == ModelGuest ? mv[u].entered : NEVER;
            }
            mark_ref = ref; marked = 1;
            m_enter(v, 1 + lcg() % 100);
        } else if (what == 13 && (step & 3) == 0) {
            int delta = marked && (lcg() & 3);
            asker = &vt[v];
            m_exit(v, ModelCpuid, lcg() % 100, lcg() % 50);
            model_window(&want, n, v, delta);
            CHECK(v_wire(v, delta ? 2 : 1, 4, ModelCodes, &rax) && (rax >> 32) == 0x58500400ull);
            row_count = (UINT32)rax;
            for (UINT32 i = 0; i < row_count && i < ModelCodes; ++i)
                CHECK(v_wire(v, 3, i, 0, &rows[i].key) && v_wire(v, 3, i, 1, &rows[i].count) &&
                      v_wire(v, 3, i, 2, &rows[i].cycles));
            for (unsigned i = 0; i < 17; ++i) CHECK(v_wire(v, 3, 0xffffffffull, i, &meta[i]));
            for (unsigned u = 0; u < n; ++u)
                for (unsigned f = 0; f < 6; ++f) CHECK(v_wire(v, 3, 0x100000000ull + u, f, &vcpus[u].field[f]));
            CHECK(!check_latch(&want, n, delta, rows, row_count, meta, vcpus));
            ++latches; deltas += delta;
            m_enter(v, 1 + lcg() % 100);
        } else if (what == 14 && (step & 15) == 0) {
            m_exit(v, ModelCpuid, lcg() % 100, lcg() % 50);
            CHECK(v_wire(v, 4, step, v, &rax));
            out_len = 0; out[0] = 0;
            m_enter(v, 1 + lcg() % 100);
            m_serial(v, 1 + lcg() % 5000);
        } else {
            static const unsigned pick[] = { 0, 1, 4, 5, 6, 8, ModelOverflow };
            m_exit(v, pick[lcg() % 7], lcg() % 3000, lcg() % 60);
        }
    }
    CHECK(segs < SEGS && latches > 8 && deltas > 4);
    CHECK(at_mark[ModelCold] && at_mark[ModelGuest] && at_mark[ModelPending]);

    /* the layout 4 client function reads what the model says, with as many
     * vCPU rows as the board has and never more than the caller holds */
    if (mv[0].state == ModelPending) m_enter(0, 1);
    for (int delta = 0; delta <= 1; ++delta) {
        asker = &vt[0];
        memset(vcpus, 0x5c, sizeof vcpus);
        CHECK(stock_xprof_client_read_smp(client_call_v, 0, delta, rows, ModelCodes, &row_count, meta,
                                          vcpus, n, &vcpu_count) == StockXprofClientOk);
        CHECK(vcpu_count == n && !check_latch(&client_want, n, delta, rows, row_count, meta, vcpus));
        CHECK(vcpus[n].field[0] == 0x5c5c5c5c5c5c5c5cull);
        memset(vcpus, 0x5c, sizeof vcpus); memcpy(untouched, vcpus, sizeof vcpus);
        CHECK(stock_xprof_client_read_smp(client_call_v, 0, delta, rows, ModelCodes, &row_count, meta,
                                          vcpus, n - 1, &vcpu_count) == StockXprofClientShort);
        CHECK(vcpu_count == n && !memcmp(vcpus, untouched, sizeof vcpus));
    }
    return 0;
}

/* The real hook macros, with the real TSC, in run-loop order. */
static int test_hooks(void)
{
    struct { UINT64 last_clock; } run_storage = { 123 }, *run = &run_storage;
    UINT64 meta[STOCK_XPROF_META_COUNT];
    memset(&timeline, 0, sizeof timeline); memset(&stock_xprof_latch, 0, sizeof stock_xprof_latch);
    memset(&stock_wire_stats, 0, sizeof stock_wire_stats);
    out_len = 0; out[0] = 0;
    for (unsigned i = 0; i < 1000; ++i) {
        UINT64 reason = (i & 1) ? 0x7b : 0x400;
        STOCK_XPROF_ENTER(&timeline,&run->last_clock);
        ++stock_wire_stats.exits;
        STOCK_XPROF_EXIT(&timeline,reason);
        run->last_clock += 3;
    }
    stock_xprof_window_meta(&one_vcpu, &timeline, 0, stock_wire_stats.exits, meta);
    CHECK(meta[STOCK_XPROF_META_SUM_COUNTS] == 1000 && meta[STOCK_XPROF_META_TOTAL_EXITS] == 1000);
    CHECK(timeline.live.kind[0x7b].count == 500);
    CHECK(meta[STOCK_XPROF_META_TSC_BACKWARD] == 0);
    CHECK(meta[STOCK_XPROF_META_FAST_COUNT] == 0 && meta[STOCK_XPROF_META_FAST_CYCLES] == 0);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES] == meta[STOCK_XPROF_META_TSC_ELAPSED]);
    CHECK(meta[STOCK_XPROF_META_REF_ELAPSED] == 3000);
    STOCK_XPROF_STOP(&timeline);
    CHECK(strstr(out, "HV:XPROF:BEGIN:V=0000000000000002:MARK=0000000053544F50:TOTAL=00000000000003E8:SUM=00000000000003E8:"));
    CHECK(strstr(out, "HV:XPROF:K=000000000000007B:N=00000000000001F4:C="));
    CHECK(strstr(out, "HV:XPROF:FAST:N=0000000000000000:C=0000000000000000\r\n"));
    CHECK(strstr(out, "HV:XPROF:END:ROWS=0000000000000002\r\n"));

    /* the hooks of a loop with two vCPUs: the table, the lock wait of an exit
     * and an aborted entry */
    static StockXprofTimeline *table[2];
    reset_vcpus(1); /* cold records; the hook below hands over both */
    table[0] = &vt[0]; table[1] = &vt[1];
    STOCK_XPROF_BOARD(table, 2);
    CHECK(stock_xprof_latch.board.count == 2 && stock_xprof_latch.board.timeline == table);
    stock_xprof_enter(&vt[0], 100, &ref);
    STOCK_XPROF_EXIT_LOCKED(&vt[0], 0x72, 130, 137);
    stock_xprof_enter(&vt[0], 150, &ref);
    STOCK_XPROF_ABORT(&vt[0], 152, 170);
    stock_xprof_enter(&vt[0], 173, &ref);
    CHECK(vt[0].live.guest_cycles == 30 && vt[0].live.lock_cycles == 25 && vt[0].live.host_cycles == 18 &&
          vt[0].live.kind[0x72].cycles == 13 && vt[0].live.kind[STOCK_XPROF_ABORTED].cycles == 5);
    /* with one vCPU the hook is EXIT: the loop's two samples are not used */
    reset_vcpus(1);
    stock_xprof_enter(&vt[0], STOCK_XPROF_TSC(), &ref);
    STOCK_XPROF_EXIT_LOCKED(&vt[0], 0x72, 1, 2);
    CHECK(vt[0].live.kind[0x72].count == 1 && vt[0].live.lock_cycles == 0 && vt[0].live.tsc_backward == 0);
#if HV_FORCED_EXIT
    /* an exit 60h: 30 guest, 11 in the window that takes the interrupt, 9 for
     * the lock, 20 up to the next entry. The window is the exit's work */
    reset_vcpus(1);
    STOCK_XPROF_BOARD(table, 2);
    stock_xprof_enter(&vt[0], 100, &ref);
    STOCK_XPROF_EXIT_WINDOW(&vt[0], 0x60, 130, 141, 150);
    stock_xprof_enter(&vt[0], 170, &ref);
    CHECK(vt[0].live.guest_cycles == 30 && vt[0].live.lock_cycles == 9 && vt[0].live.host_cycles == 31 &&
          vt[0].live.kind[0x60].count == 1 && vt[0].live.kind[0x60].cycles == 31);
    /* with one vCPU there is no wait: all of it is the exit's work */
    reset_vcpus(1);
    stock_xprof_enter(&vt[0], 100, &ref);
    STOCK_XPROF_EXIT_WINDOW(&vt[0], 0x60, 130, 141, 150);
    stock_xprof_enter(&vt[0], 170, &ref);
    CHECK(vt[0].live.guest_cycles == 30 && vt[0].live.lock_cycles == 0 && vt[0].live.host_cycles == 40 &&
          vt[0].live.kind[0x60].count == 1 && vt[0].live.kind[0x60].cycles == 40);
#endif
    return 0;
}

int main(void)
{
    if (test_kind_map()) return 1;
    if (test_sum_and_overflow()) return 1;
    if (test_saturation()) return 1;
    if (test_wire()) return 1;
    if (test_client_defence()) return 1;
    if (test_serial()) return 1;
    if (test_serial_limits()) return 1;
    if (test_fast_row_empty()) return 1;
    if (test_lock_and_abort()) return 1;
    if (test_one_vcpu_reference(0)) return 1;
    if (test_one_vcpu_reference(1)) return 1;
    if (test_mark_states()) return 1;
    if (test_two_vcpu_output()) return 1;
    if (test_vcpu_anomalies()) return 1;
    if (test_full_table()) return 1;
    if (test_one_vcpu_limits()) return 1;
    if (test_unregistered_board()) return 1;
    if (test_random_vcpus(2, 20000)) return 1;
    if (test_random_vcpus(4, 30000)) return 1;
    if (test_random_vcpus(255, 30000)) return 1;
    if (test_hooks()) return 1;
    puts("stock exit profile: PASS");
    return 0;
}
#endif
