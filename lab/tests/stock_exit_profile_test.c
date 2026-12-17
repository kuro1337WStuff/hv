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
static UINT8 cpl = 3;

/* One slot-33 request exactly as stock_cpu_exit hands it to the dispatcher. */
static int wire33(UINT64 subop, UINT64 rdx_in, UINT64 r8_in, UINT64 *rax_out, UINT64 *r10_out)
{
    UINT64 rax = 1, rcx = stock_wire_pack(HV_WIRE_SLOT_EXIT_PROFILE, session.next_seq, subop);
    UINT64 rdx = rdx_in, r8 = r8_in, r10 = HV_WIRE_SENTINEL, r11 = TAG;
    int consumed = stock_wire_dispatch(&rax, &rcx, &rdx, &r8, &r10, &r11, cpl, &session, &stock_wire_stats);
    *rax_out = rax; *r10_out = r10;
    return consumed;
}

static int establish(UINT64 cls)
{
    UINT64 rax = 1, rcx = stock_wire_pack(HV_WIRE_SLOT_SESSION, 0, 0), rdx = cls, r8 = HV_WIRE_VERSION,
           r10 = HV_WIRE_SENTINEL, r11 = TAG;
    return stock_wire_dispatch(&rax, &rcx, &rdx, &r8, &r10, &r11, cpl, &session, &stock_wire_stats) &&
           r10 == HV_WIRE_ACCEPTED && rax == HV_WIRE_ACK;
}

#if !HV_WITH_EXIT_PROFILE
int main(void)
{
    UINT64 rax, r10;
    struct { UINT64 last_clock; } run = { 0 };
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    /* Compiled out: slot 33 is consumed and REJECTED, as before the feature. */
    CHECK(wire33(1, 1, 1000, &rax, &r10) && r10 == HV_WIRE_REJECTED && rax == HV_WIRE_FAILURE);
    CHECK(session.next_seq == 1);
    STOCK_XPROF_ENTER(&run); STOCK_XPROF_EXIT(0x72); STOCK_XPROF_STOP();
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

/* Simulated run loop state. sim_fast is the entry stub's report for the
 * entry in progress: zero unless a test fills it before the exit. */
static UINT64 tsc, ref;
static UINT64 want_count[STOCK_XPROF_KINDS + 1], want_cycles[STOCK_XPROF_KINDS + 1];
static StockSwitchFast sim_fast;
static StockSwitchFast stock_switch_fast; /* same name as the firmware's (stock_switch.h): STOCK_XPROF_EXIT reads it */

static void sim_enter(void)
{
    stock_xprof_enter(&stock_exit_profile, tsc, &ref);
    if (stock_exit_profile.serial_request) {
        stock_xprof_serial(&stock_exit_profile, stock_wire_stats.exits, stock_uart, stock_uart_hex);
        tsc += 900; /* serial output time */
        stock_xprof_resume(&stock_exit_profile, tsc);
    }
}
/* @guest ticks pass between entry and the exit with @code that reaches C
 * (sim_fast says how much of that the stub spent on CR8 exits it retired
 * itself), then L1 handles the exit for @host ticks */
static void sim_exit_begin(UINT64 code, UINT64 guest)
{
    tsc += guest; ref += guest / 250;
    ++stock_wire_stats.exits;
    stock_xprof_exit(&stock_exit_profile, code, tsc, &sim_fast);
    memset(&sim_fast, 0, sizeof sim_fast); /* as the stub does at its next entry */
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

static void reset(void)
{
    memset(&stock_exit_profile, 0, sizeof stock_exit_profile);
    memset(&stock_wire_stats, 0, sizeof stock_wire_stats);
    memset(&session, 0, sizeof session);
    memset(want_count, 0, sizeof want_count); memset(want_cycles, 0, sizeof want_cycles);
    memset(&sim_fast, 0, sizeof sim_fast);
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

/* Sum of per-kind counts equals the run loop's own total; unknown EXITCODEs
 * land in the overflow bucket and nothing outside the object is written. */
static int test_sum_and_overflow(void)
{
    static const UINT64 codes[] = { 0x72, 0x7b, 0x400, 0x78, 0x18, 0x08, 0x6e, 0x7c, 0x60, 0x4e, ~0ull,
        0xa7, 0x408, 0x123456789ull, ~0ull - 1, 0x80000000ull };
    struct { UINT64 before[8]; StockExitProfile p; UINT64 after[8]; } box;
    UINT64 total = 0, overflow = 0, sum = 0, t = 77, last_overflow = 0, meta[STOCK_XPROF_META_COUNT], r = 9;
    memset(&box, 0, sizeof box);
    memset(box.before, 0xa5, sizeof box.before); memset(box.after, 0x5a, sizeof box.after);
    stock_xprof_enter(&box.p, t, &r);
    for (unsigned i = 0; i < 300000; ++i) {
        UINT64 code = (i & 3) == 3 ? lcg() : codes[lcg() % (sizeof codes / sizeof codes[0])];
        t += 11; ++total;
        stock_xprof_exit(&box.p, code, t, 0);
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
    stock_xprof_window_meta(&box.p, 0, total, meta);
    CHECK(meta[STOCK_XPROF_META_SUM_COUNTS] == total && meta[STOCK_XPROF_META_TOTAL_EXITS] == total);
    CHECK(meta[STOCK_XPROF_META_OVF_COUNT] == overflow && meta[STOCK_XPROF_META_OVF_LAST] == last_overflow);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES] ==
          meta[STOCK_XPROF_META_TSC_ELAPSED]);
    /* A lost exit is visible as SUM != TOTAL (discriminating direction). */
    stock_xprof_window_meta(&box.p, 0, total + 1, meta);
    CHECK(meta[STOCK_XPROF_META_SUM_COUNTS] != meta[STOCK_XPROF_META_TOTAL_EXITS]);
    return 0;
}

static int test_saturation(void)
{
    StockExitProfile p;
    UINT64 r = 0;
    memset(&p, 0, sizeof p);
    CHECK(stock_xprof_add(~0ull - 5, 5) == ~0ull && stock_xprof_add(~0ull - 5, 6) == ~0ull &&
          stock_xprof_add(~0ull, ~0ull) == ~0ull && stock_xprof_add(3, 4) == 7);
    CHECK(stock_xprof_sub(3, 4) == 0 && stock_xprof_sub(9, 4) == 5);
    /* cycles: two intervals of 2^63 + 5 would wrap to 10 */
    stock_xprof_enter(&p, 0, &r);
    stock_xprof_exit(&p, 0x72, 1, 0);
    stock_xprof_enter(&p, 1 + (1ull << 63) + 5, &r);
    CHECK(p.live.kind[0x72].cycles == (1ull << 63) + 5);
    stock_xprof_exit(&p, 0x72, 1 + (1ull << 63) + 5, 0);
    p.exit_tsc = 0; /* same span again without needing a 2^64 clock */
    stock_xprof_enter(&p, (1ull << 63) + 5, &r);
    CHECK(p.live.kind[0x72].cycles == ~0ull && p.live.host_cycles == ~0ull);
    stock_xprof_exit(&p, 0x72, (1ull << 63) + 6, 0);
    stock_xprof_enter(&p, (1ull << 63) + 7, &r);
    CHECK(p.live.kind[0x72].cycles == ~0ull && p.live.host_cycles == ~0ull); /* stays pinned */
    /* count */
    p.live.kind[0x7b].count = ~0ull - 1;
    stock_xprof_exit(&p, 0x7b, (1ull << 63) + 8, 0); stock_xprof_enter(&p, (1ull << 63) + 9, &r);
    CHECK(p.live.kind[0x7b].count == ~0ull);
    stock_xprof_exit(&p, 0x7b, (1ull << 63) + 10, 0); stock_xprof_enter(&p, (1ull << 63) + 11, &r);
    CHECK(p.live.kind[0x7b].count == ~0ull);
    /* a TSC that runs backwards adds nothing and is counted */
    memset(&p, 0, sizeof p);
    stock_xprof_enter(&p, 1000, &r);
    stock_xprof_exit(&p, 0x400, 900, 0);         /* guest interval backwards */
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
    StockExitProfile saved;

    /* --- unestablished session: consumed, REJECTED, nothing latched or changed --- */
    reset(); workload();
    saved = stock_exit_profile;
    CHECK(wire33(STOCK_XPROF_OP_LATCH_TOTAL, STOCK_XPROF_LAYOUT, 1000, &rax, &r10));
    CHECK(r10 == HV_WIRE_REJECTED && rax == HV_WIRE_FAILURE);
    CHECK(!memcmp(&saved, &stock_exit_profile, sizeof saved) && !stock_exit_profile.latched);
    CHECK(wire33(STOCK_XPROF_OP_DUMP, 1, 0, &rax, &r10) && r10 == HV_WIRE_REJECTED);
    CHECK(!stock_exit_profile.serial_request);
    memset(rows, 0x11, sizeof rows); memcpy(before, rows, sizeof rows);
    CHECK(stock_xprof_client_read(client_call, 0, 0, rows, STOCK_XPROF_KINDS, &n, meta) == StockXprofClientRejected);
    CHECK(n == 0 && !memcmp(rows, before, sizeof rows) && !stock_exit_profile.latched);

    /* --- a session of another class does not open the diagnostic slot --- */
    reset(); workload();
    CHECK(establish(HV_WIRE_CLASS_QUERY));
    CHECK(wire33(STOCK_XPROF_OP_LATCH_TOTAL, STOCK_XPROF_LAYOUT, 1000, &rax, &r10) && r10 == HV_WIRE_REJECTED);
    CHECK(session.next_seq == 1 && !stock_exit_profile.latched);
    /* --- another caller tag or CPL is refused by the existing admission --- */
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    cpl = 0;
    CHECK(wire33(STOCK_XPROF_OP_LATCH_TOTAL, STOCK_XPROF_LAYOUT, 1000, &rax, &r10) && r10 == HV_WIRE_REJECTED);
    cpl = 3;
    CHECK(!stock_exit_profile.latched);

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
    CHECK(!stock_exit_profile.marked);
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
static int test_client_defence(void)
{
    StockXprofRow rows[4], before[4];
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
    CHECK(stock_exit_profile.live.serial_cycles == 900 && !stock_exit_profile.serial_request);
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
    CHECK(stock_exit_profile.live.serial_cycles == 1800);
    /* a dump never disturbs the guest's latch */
    CHECK(!stock_exit_profile.latched);
    return 0;
}

/* The entry stub's CR8 loop (stock_switch.asm): the exits it retires are a
 * row of their own, their cycles leave guest time, and the count of exits
 * that reach C does not move. Dropping the row breaks the tiling. */
static int test_fast_path(void)
{
    StockXprofRow rows[STOCK_XPROF_KINDS];
    UINT64 meta[STOCK_XPROF_META_COUNT], rax, guest = 0, host = 0, fast = 0, retired = 0, m[10], n = 0, c = 0, r = 0;
    UINT32 row_count = 0;
    const char *line;
    StockExitProfile p;
    StockSwitchFast report;

    reset();
    CHECK(establish(HV_WIRE_CLASS_DIAG));
    /* a full batch before the window: it must stay out of the delta */
    sim_fast.retired = 1023; sim_fast.cycles = 4000;
    sim_exit(0x7b, 5000, 80);
    CHECK(sim_wire(STOCK_XPROF_OP_MARK, STOCK_XPROF_LAYOUT, 0, &rax));
    for (unsigned i = 0; i < 2000; ++i) {
        UINT64 batch = i % 5 ? i % 1024 : 0, in_stub = batch * 37, span = in_stub + 900 + i;
        sim_fast.retired = batch; sim_fast.cycles = in_stub;
        sim_exit(i & 1 ? 0x7b : 0x400, span, 60);
        guest += span - in_stub; host += 60; fast += in_stub; retired += batch;
    }
    /* 1023 retired, then the 1024th CR8 exit of the batch is the one C sees */
    sim_fast.retired = 1023; sim_fast.cycles = 1023 * 50;
    sim_exit(0x18, 1023 * 50 + 10, 6);
    guest += 10; host += 6; fast += 1023 * 50; retired += 1023;
    CHECK(retired > 100 * 2001 && fast); /* far more exits retired in the stub than reach C */
    CHECK(stock_xprof_client_read(client_call, 0, 1, rows, STOCK_XPROF_KINDS, &row_count, meta) == StockXprofClientOk);
    CHECK(meta[STOCK_XPROF_META_FAST_COUNT] == retired && meta[STOCK_XPROF_META_FAST_CYCLES] == fast);
    /* exits that reach C: 2001, whatever the stub retired; the fast row is in no kind */
    CHECK(meta[STOCK_XPROF_META_TOTAL_EXITS] == 2001 && meta[STOCK_XPROF_META_SUM_COUNTS] == 2001);
    CHECK(row_count == 3 && rows[0].key == 0x18 && rows[0].count == 1 && rows[0].cycles == 6 &&
          rows[1].key == 0x7b && rows[1].count == 1000 && rows[2].key == 0x400 && rows[2].count == 1000);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] == host);
    CHECK(meta[STOCK_XPROF_META_GUEST_CYCLES] == guest + 40); /* +40: run-up to the LATCH exit */
    CHECK(meta[STOCK_XPROF_META_TSC_BACKWARD] == 0 && meta[STOCK_XPROF_META_SERIAL_CYCLES] == 0);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES] +
          meta[STOCK_XPROF_META_SERIAL_CYCLES] + meta[STOCK_XPROF_META_FAST_CYCLES] ==
          meta[STOCK_XPROF_META_TSC_ELAPSED]);
    /* the row carries weight: the three other terms alone are short by exactly its cycles */
    CHECK(meta[STOCK_XPROF_META_TSC_ELAPSED] - (meta[STOCK_XPROF_META_HOST_CYCLES] +
          meta[STOCK_XPROF_META_GUEST_CYCLES] + meta[STOCK_XPROF_META_SERIAL_CYCLES]) == fast);

    /* whole-run serial table: FAST line, not a K line, and the same identity */
    out_len = 0; out[0] = 0;
    CHECK(sim_wire(STOCK_XPROF_OP_DUMP, 0xfa57, 0, &rax));
    CHECK(sscanf(out, "HV:XPROF:BEGIN:V=%llx:MARK=%llx:TOTAL=%llx:SUM=%llx:HOST=%llx:GUEST=%llx:SERIAL=%llx:TSC=%llx:REF=%llx:BACK=%llx\r\n",
                 &m[0], &m[1], &m[2], &m[3], &m[4], &m[5], &m[6], &m[7], &m[8], &m[9]) == 10);
    line = strstr(out, "HV:XPROF:FAST:");
    CHECK(line && sscanf(line, "HV:XPROF:FAST:N=%llx:C=%llx\r\n", &n, &c) == 2);
    CHECK(n == retired + 1023 && c == fast + 4000);
    CHECK(m[2] == stock_wire_stats.exits && m[3] == m[2] && m[9] == 0);
    CHECK(m[4] + m[5] + m[6] + c == m[7] && m[4] + m[5] + m[6] != m[7]);
    CHECK(strstr(line, "HV:XPROF:END:ROWS=") && strstr(out, "HV:XPROF:OVF:") < line);
    CHECK(!strstr(out, "HV:XPROF:K=0000000000000008:")); /* no CR8 read reached C */

    /* a report larger than its interval (only a TSC that did not run forward
     * can produce one) is cut to the interval and counted; the stub's own
     * backward pairs are carried over; the window still tiles */
    memset(&p, 0, sizeof p);
    stock_xprof_enter(&p, 100, &r);
    report.retired = 3; report.cycles = 500; report.backward = 2;
    stock_xprof_exit(&p, 0x7b, 400, &report);
    CHECK(p.live.fast_count == 3 && p.live.fast_cycles == 300 && p.live.guest_cycles == 0 &&
          p.live.tsc_backward == 3);
    stock_xprof_enter(&p, 450, &r);
    report.retired = 1; report.cycles = 20; report.backward = 0;
    stock_xprof_exit(&p, 0x7b, 500, &report);
    stock_xprof_window_meta(&p, 0, 2, meta);
    CHECK(meta[STOCK_XPROF_META_FAST_COUNT] == 4 && meta[STOCK_XPROF_META_FAST_CYCLES] == 320 &&
          meta[STOCK_XPROF_META_GUEST_CYCLES] == 30 && meta[STOCK_XPROF_META_HOST_CYCLES] == 50 &&
          meta[STOCK_XPROF_META_TSC_ELAPSED] == 400 && meta[STOCK_XPROF_META_TSC_BACKWARD] == 3);
    /* saturating, like every other accumulator */
    p.live.fast_count = ~0ull - 1; p.live.fast_cycles = ~0ull - 5;
    stock_xprof_enter(&p, 600, &r);
    report.retired = 9; report.cycles = 50;
    stock_xprof_exit(&p, 0x7b, 700, &report);
    CHECK(p.live.fast_count == ~0ull && p.live.fast_cycles == ~0ull);
    return 0;
}

/* The real hook macros, with the real TSC, in run-loop order. */
static int test_hooks(void)
{
    struct { UINT64 last_clock; } run_storage = { 123 }, *run = &run_storage;
    UINT64 meta[STOCK_XPROF_META_COUNT], in_stub = 0;
    volatile unsigned spin;
    memset(&stock_exit_profile, 0, sizeof stock_exit_profile);
    memset(&stock_wire_stats, 0, sizeof stock_wire_stats);
    out_len = 0; out[0] = 0;
    for (unsigned i = 0; i < 1000; ++i) {
        UINT64 reason = (i & 1) ? 0x7b : 0x400;
        STOCK_XPROF_ENTER(run);
        /* what the stub does between the two hooks: zero its report, then
         * time each CR8 exit it retires with a pair of TSC samples */
        memset(&stock_switch_fast, 0, sizeof stock_switch_fast);
        if (i % 4 == 0) {
            UINT64 begin = __rdtsc();
            for (spin = 0; spin < 50; ++spin) { }
            stock_switch_fast.cycles = __rdtsc() - begin;
            stock_switch_fast.retired = 2;
            in_stub += stock_switch_fast.cycles;
        }
        ++stock_wire_stats.exits;
        STOCK_XPROF_EXIT(reason);
        run->last_clock += 3;
    }
    stock_xprof_window_meta(&stock_exit_profile, 0, stock_wire_stats.exits, meta);
    CHECK(meta[STOCK_XPROF_META_SUM_COUNTS] == 1000 && meta[STOCK_XPROF_META_TOTAL_EXITS] == 1000);
    CHECK(stock_exit_profile.live.kind[0x7b].count == 500);
    CHECK(meta[STOCK_XPROF_META_TSC_BACKWARD] == 0);
    CHECK(meta[STOCK_XPROF_META_FAST_COUNT] == 500 && in_stub && meta[STOCK_XPROF_META_FAST_CYCLES] == in_stub);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES] +
          meta[STOCK_XPROF_META_FAST_CYCLES] == meta[STOCK_XPROF_META_TSC_ELAPSED]);
    CHECK(meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES] < meta[STOCK_XPROF_META_TSC_ELAPSED]);
    CHECK(meta[STOCK_XPROF_META_REF_ELAPSED] == 3000);
    STOCK_XPROF_STOP();
    CHECK(strstr(out, "HV:XPROF:BEGIN:V=0000000000000002:MARK=0000000053544F50:TOTAL=00000000000003E8:SUM=00000000000003E8:"));
    CHECK(strstr(out, "HV:XPROF:K=000000000000007B:N=00000000000001F4:C="));
    CHECK(strstr(out, "HV:XPROF:FAST:N=00000000000001F4:C="));
    CHECK(strstr(out, "HV:XPROF:END:ROWS=0000000000000002\r\n"));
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
    if (test_fast_path()) return 1;
    if (test_hooks()) return 1;
    puts("stock exit profile: PASS");
    return 0;
}
#endif
