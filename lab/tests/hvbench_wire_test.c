/* Host end-to-end test of the guest benchmark's hypervisor arm: the real
 * lab/guest/hvbench.c is compiled into this program and its three assembly
 * entry points are replaced by a simulated guest/hypervisor boundary that
 * drives the real wire dispatcher and the real exit-profile hooks (host
 * TSC). No VM, SVM or privileged instruction; CPUID and RDTSC "exits" are
 * simulated calls. Also covers the no-hypervisor arm and a session that
 * another client replaces mid-run. */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_hypercall.h" /* identical HV_WIRE_* redefinitions in hvbench.c must compile */
#define main hvbench_main
#include "../guest/hvbench.c"
#undef main
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

static StockHvStats stock_wire_stats; /* names used by the STOCK_XPROF_* hook macros */
static StockSwitchFast stock_switch_fast; /* the firmware's is in stock_switch.h */
static StockHvSession session;
static struct { UINT64 last_clock; } run_storage, *run = &run_storage;
static char serial[1 << 20];
static size_t serial_len;
static int hv_present, slot33_refused;
static UINT64 steal_at, refuse_from, wire_calls, last_count_rcx, accepted_receipts;
static UINT64 spoil_log_at;   /* wire request at which one write to the benchmark's log file fails */
static const char *bench_log; /* the running benchmark's log file */
static int retire_after_end;  /* at the retire request that file, read back from disk, already ended the run */
static char log_text[1 << 20];

static void stock_uart(const char *s)
{
    size_t n = strlen(s);
    if (serial_len + n < sizeof serial) { memcpy(serial + serial_len, s, n); serial_len += n; serial[serial_len] = 0; }
}
static void stock_uart_hex(UINT64 v)
{
    char b[17];
    snprintf(b, sizeof b, "%016llX", v);
    stock_uart(b);
}

/* One failed write on the benchmark's log: its descriptor is closed for the
 * length of one flush, so those bytes are lost, and then put back, so every
 * later write and the final flush succeed. The hole stays in the file. */
static void quiet_invalid_parameter(const wchar_t *e, const wchar_t *fn, const wchar_t *file, unsigned line, uintptr_t r)
{
    (void)e; (void)fn; (void)file; (void)line; (void)r;
}
static void lose_one_log_write(void)
{
    int fd = _fileno(g_log), keep;
    _invalid_parameter_handler previous;
    fflush(g_log);
    keep = _dup(fd);
    previous = _set_invalid_parameter_handler(quiet_invalid_parameter); /* the CRT reports the closed descriptor */
    _close(fd);
    fputs("HVBENCH lost-line\n", g_log);
    fflush(g_log);
    _set_invalid_parameter_handler(previous);
    _dup2(keep, fd);
    _close(keep);
}

/* one simulated #VMEXIT in run-loop order: the entry stub's report, counter,
 * EXIT hook, ... ENTER hook. Every seventh entry also "retires" three CR8
 * exits in the stub: a real TSC pair inside the ENTER..EXIT interval,
 * reported the way stock_switch.asm reports it (zeroed at entry). */
static UINT64 fast_entries, fast_retired;
static void exit_begin(UINT64 code)
{
    memset(&stock_switch_fast, 0, sizeof stock_switch_fast);
    if (++fast_entries % 7 == 0) {
        volatile unsigned spin;
        UINT64 begin = __rdtsc();
        for (spin = 0; spin < 20; ++spin) { }
        stock_switch_fast.cycles = __rdtsc() - begin;
        stock_switch_fast.retired = 3;
        fast_retired += 3;
    }
    ++stock_wire_stats.exits;
    STOCK_XPROF_EXIT(code);
    run->last_clock += 7;
}
static void exit_end(void) { STOCK_XPROF_ENTER(run); }

UINT64 hvb_wire(UINT64 rcx_packed, UINT64 rdx_operand, UINT64 r8_operand, UINT64 r11_tag, UINT64 *out_r10)
{
    UINT64 rax = 1, rcx = rcx_packed, rdx = rdx_operand, r8 = r8_operand, r10 = HV_WIRE_SENTINEL, r11 = r11_tag;
    if (hv_present) {
        if (rcx_packed == stock_wire_pack(HV_WIRE_SLOT_SESSION, 0, 1)) { /* the retire: the watcher's end marker */
            FILE *f = fopen(bench_log, "rb");
            size_t n = f ? fread(log_text, 1, sizeof log_text - 1, f) : 0;
            if (f) fclose(f);
            log_text[n] = 0;
            /* shows the order (END written and flushed, then retire), not that the bytes survive a
             * power cut: a second handle in this process reads through the same file cache */
            retire_after_end = strstr(log_text, "\nHVBENCH_END v=1 result=") != NULL;
        }
        if (++wire_calls == steal_at) { session.tag ^= 1; } /* another client took the single session */
        if (wire_calls == spoil_log_at) lose_one_log_write();
        exit_begin(0x72);
        if ((slot33_refused || (refuse_from && wire_calls >= refuse_from)) && rcx >> 58 == HV_WIRE_SLOT_EXIT_PROFILE) {
            /* a hypervisor built with HV_WITH_EXIT_PROFILE=0: consumed, REJECTED, nothing else changes */
            ++stock_wire_stats.wire_requests; r10 = HV_WIRE_REJECTED; rax = HV_WIRE_FAILURE;
        } else if (!stock_wire_dispatch(&rax, &rcx, &rdx, &r8, &r10, &r11, 3, &session, &stock_wire_stats))
            rax = 0x00020f32;
        if (r10 == HV_WIRE_ACCEPTED) {
            ++accepted_receipts;
            if (rcx_packed >> 58 == HV_WIRE_SLOT_DIAG) last_count_rcx = rcx_packed;
        }
        if (r10 != HV_WIRE_SENTINEL) { /* the run loop's receipt line (stock_uefi.h), same field order */
            stock_uart("HV:WIRE:RCX="); stock_uart_hex(rcx_packed);
            stock_uart(":R10="); stock_uart_hex(r10); stock_uart(":RAX="); stock_uart_hex(rax);
            stock_uart(":CPL="); stock_uart_hex(3); stock_uart(":CR3="); stock_uart_hex(0x1000); stock_uart("\r\n");
        }
        exit_end();
    } else rax = 0x00b40f40;
    *out_r10 = r10;
    return rax;
}
UINT64 hvb_cpuid_loop(UINT32 leaf, UINT64 count)
{
    UINT64 i;
    if (hv_present) for (i = 0; i < count; ++i) { exit_begin(0x72); exit_end(); }
    return count * (leaf + 6u);
}
UINT64 hvb_rdtsc_lfence_loop(UINT64 count)
{
    UINT64 i;
    if (hv_present) for (i = 0; i < count; ++i) { exit_begin(0x6e); exit_end(); }
    return 0;
}

static int run_bench(const char *log_path, int present, UINT64 steal, const char *mode)
{
    char *argv[] = { "hvbench", "--quick", "--target-ms", "1", (char *)log_path, (char *)mode, 0 };
    FILE *f;
    size_t n;
    int rc;
    memset(&stock_exit_profile, 0, sizeof stock_exit_profile);
    memset(&stock_wire_stats, 0, sizeof stock_wire_stats);
    memset(&session, 0, sizeof session);
    serial_len = 0; serial[0] = 0; hv_present = present; steal_at = steal; wire_calls = 0;
    last_count_rcx = 0; accepted_receipts = 0; fast_entries = 0; fast_retired = 0;
    g_log = NULL; g_seq = 0; g_requests = 0; g_wire = WIRE_NOHV; g_fail = 0; g_profile = 0; g_reestablished = 0;
    remove(log_path);
    bench_log = log_path; retire_after_end = 0;
    exit_end(); /* first guest entry */
    rc = hvbench_main(mode ? 6 : 5, argv);
    f = fopen(log_path, "rb");
    if (!f) return -1;
    n = fread(log_text, 1, sizeof log_text - 1, f);
    log_text[n] = 0;
    fclose(f);
    return rc;
}

static const char *line_of(const char *prefix)
{
    return strstr(log_text, prefix);
}
static int field(const char *line, const char *key, UINT64 *value)
{
    char pattern[64];
    const char *at, *end = line ? strchr(line, '\n') : 0;
    snprintf(pattern, sizeof pattern, " %s=", key);
    at = line ? strstr(line, pattern) : 0;
    if (!at || !end || at > end) return 0;
    *value = strtoull(at + strlen(pattern), 0, 0);
    return 1;
}
static unsigned count_of(const char *text, const char *needle)
{
    unsigned n = 0;
    for (text = strstr(text, needle); text; text = strstr(text + 1, needle)) ++n;
    return n;
}

/* Optional argument: a directory that receives the simulated logs, so the
 * result parser can be run on the real program's output:
 *   build\hvbench_wire_test.exe build\sim
 *   set HVBENCH_SIM_DIR=build\sim & python -m unittest test_hvbench_results
 * They hold this workstation's clocks and CPUID: keep them out of the
 * repository (the committed tests use invented records instead). */
static int save(const char *dir, const char *name, const char *text)
{
    static const char banner[] =
        "# SYNTHETIC: written by lab/tests/hvbench_wire_test.c (simulated exits on a workstation); not a measurement\n";
    char path[512];
    FILE *f;
    if (!dir) return 1;
    snprintf(path, sizeof path, "%s\\%s", dir, name);
    f = fopen(path, "wb");
    if (!f) return 0;
    fputs(banner, f); fputs(text, f);
    return fclose(f) == 0;
}

/* Ordinal of a wire request in a profile run, counted from the establish (1). A window read
 * is 1 LATCH + 3 per row + STOCK_XPROF_META_COUNT requests, so the ordinals follow the layout:
 * establish, count, MARK probe, __at_start__ read (1 row), then per workload MARK, read, NOTE. */
enum {
    REQ_FIRST_NOTE = 3 + (1 + 3 + STOCK_XPROF_META_COUNT) + 1 + (1 + STOCK_XPROF_META_COUNT) + 1, /* compute_splitmix: no rows */
    REQ_CPUID0_MARK = REQ_FIRST_NOTE + 1,
    REQ_CPUID1_MARK = REQ_CPUID0_MARK + 1 + (1 + 3 + STOCK_XPROF_META_COUNT) + 1,
    REQ_CPUID1_META_READ = REQ_CPUID1_MARK + 1 + 1 + 3 + 2 /* third meta READ of that window */
};

int main(int argc, char **argv)
{
    const char *log_path = "build\\hvbench_wire_test.log", *line, *fixtures = argc > 1 ? argv[1] : 0;
    UINT64 units, count, total, sum, rows, cycles, v, host, guest, ser, fast_count, fast_cycles, elapsed;

    /* ---- hypervisor arm ---- */
    CHECK(run_bench(log_path, 1, 0, 0) == 0);
    CHECK(save(fixtures, "hvbench-sim-hv.txt", log_text) && save(fixtures, "hvbench-sim-serial.txt", serial));
    CHECK(line_of("HVBENCH_RUN v=1 arm=hv wire=accepted profile=on "));
    CHECK(line_of("HVBENCH_END v=1 result=PASS arm=hv profile=on workloads=8 "));
    /* the serial end marker (retire) is not sent before the complete log is in the file */
    CHECK(retire_after_end && accepted_receipts == wire_calls);
    line = line_of("HVBENCH_END v=1 ");
    CHECK(field(line, "wire_requests", &v) && v == wire_calls); /* counts the retire that follows the line */
    /* the slot-32 exit counter at start and end brackets the run */
    line = line_of("HVBENCH_RUN v=1 ");
    CHECK(field(line, "hv_exits_start", &v) && v == 2); /* establish + this count */
    line = line_of("HVBENCH_END v=1 ");
    CHECK(field(line, "hv_exits_end", &v) && v == stock_wire_stats.exits - 1); /* the retire came after it */
    CHECK(count_of(log_text, "\nHVBENCH v=1 workload=") == 9); /* 8 workloads + wire_xprof_read */
    CHECK(count_of(log_text, "HVBENCH_XPROF v=1 ") == 10);     /* at_start, 8 deltas, at_end */
    CHECK(count_of(log_text, " status=ok ") == 10 && count_of(log_text, " sum=ok ") == 10 &&
          count_of(log_text, " tiling=ok ") == 10 && !strstr(log_text, "MISMATCH"));
    /* cpuid window: exactly the timed CPUIDs, the two wire requests excluded */
    line = line_of("HVBENCH v=1 workload=cpuid_leaf0 ");
    CHECK(field(line, "units", &units) && units >= 3 * 16);
    line = line_of("HVBENCH_XEXIT v=1 workload=cpuid_leaf0 window=delta exitcode=0x72 ");
    CHECK(field(line, "count", &count) && count == units && field(line, "cycles", &cycles) && cycles);
    line = line_of("HVBENCH_XPROF v=1 workload=cpuid_leaf0 window=delta ");
    CHECK(field(line, "total_exits", &total) && field(line, "sum_counts", &sum) && field(line, "rows", &rows));
    CHECK(total == units && sum == units && rows == 1);
    CHECK(field(line, "host_cycles", &v) && v == cycles);
    /* the stub's CR8 loop ran during this window too: its exits are in no row and not in the
     * total checked above, and the window tiles only with their cycles */
    CHECK(field(line, "fast_count", &fast_count) && fast_count >= 3 * (units / 7) && fast_count % 3 == 0);
    CHECK(field(line, "host_cycles", &host) && field(line, "guest_cycles", &guest) &&
          field(line, "serial_cycles", &ser) && field(line, "fast_cycles", &fast_cycles) &&
          field(line, "tsc_elapsed", &elapsed));
    CHECK(fast_cycles && host + guest + ser + fast_cycles == elapsed && host + guest + ser < elapsed);
    {   /* serial receipt of the guest's own line: M = index:8 | units:56, V = QPC ticks */
        char expect[80];
        line = line_of("HVBENCH v=1 workload=cpuid_leaf0 index=1 ");
        CHECK(field(line, "qpc_ticks", &v));
        snprintf(expect, sizeof expect, "HV:XPROF:NOTE:M=%016llX:V=%016llX\r\n", (1ull << 56) | units, v);
        CHECK(strstr(serial, expect));
    }
    /* rdtsc window: its own EXITCODE */
    line = line_of("HVBENCH v=1 workload=rdtsc_lfence ");
    CHECK(field(line, "units", &units) && units);
    line = line_of("HVBENCH_XEXIT v=1 workload=rdtsc_lfence window=delta exitcode=0x6e ");
    CHECK(field(line, "count", &count) && count == units);
    CHECK(!line_of("HVBENCH_XEXIT v=1 workload=rdtsc_lfence window=delta exitcode=0x72 "));
    /* a workload without exits has an empty window */
    line = line_of("HVBENCH_XPROF v=1 workload=compute_splitmix window=delta ");
    CHECK(field(line, "total_exits", &total) && total == 0 && field(line, "rows", &rows) && rows == 0);
    CHECK(!line_of("HVBENCH_XEXIT v=1 workload=compute_splitmix "));
    /* serial side: one NOTE per workload, one final dump whose SUM equals TOTAL */
    CHECK(count_of(serial, "HV:XPROF:NOTE:M=") == 8);
    CHECK(count_of(serial, "HV:XPROF:BEGIN:") == 1 && strstr(serial, ":MARK=0048564245454E44:"));
    line = strstr(serial, "HV:XPROF:BEGIN:");
    CHECK(sscanf(strstr(line, ":TOTAL="), ":TOTAL=%llx:SUM=%llx", &total, &sum) == 2 && total == sum && total);
    CHECK(strstr(serial, "HV:XPROF:K=000000000000006E:N=") && strstr(serial, "HV:XPROF:K=0000000000000072:N="));
    CHECK(strstr(serial, "HV:XPROF:OVF:N=0000000000000000:") && strstr(serial, "HV:XPROF:END:ROWS=0000000000000002\r\n"));
    /* the whole-run table has the fast row and tiles with it; it is newer than the guest's end window */
    {
        UINT64 at_end = 0;
        CHECK(sscanf(strstr(line, ":HOST="), ":HOST=%llx:GUEST=%llx:SERIAL=%llx:TSC=%llx", &host, &guest, &ser, &elapsed) == 4);
        line = strstr(serial, "HV:XPROF:FAST:N=");
        CHECK(line && sscanf(line, "HV:XPROF:FAST:N=%llx:C=%llx\r\n", &fast_count, &fast_cycles) == 2);
        CHECK(host + guest + ser + fast_cycles == elapsed && host + guest + ser < elapsed);
        CHECK(field(line_of("HVBENCH_XPROF v=1 workload=__at_end__ window=total "), "fast_count", &at_end));
        CHECK(at_end && at_end <= fast_count && fast_count <= fast_retired);
    }
    CHECK(!session.valid); /* retired */

    /* ---- the single session is replaced between two windows (at the first NOTE):
     *      one re-establish, one retry, run complete ---- */
    CHECK(run_bench(log_path, 1, REQ_FIRST_NOTE, 0) == 0);
    CHECK(line_of("HVBENCH_END v=1 result=PASS arm=hv profile=on workloads=8 "));
    CHECK(count_of(log_text, " status=ok ") == 10 && count_of(log_text, " sum=ok ") == 10);
    CHECK(stock_wire_stats.session_gen == 2 && g_reestablished == 1);

    /* ---- replaced inside a window (at a READ of the cpuid_leaf1 window): that window
     *      may hold another client's exits or latch, so it is not reported as ok and the run fails ---- */
    CHECK(run_bench(log_path, 1, REQ_CPUID1_META_READ, 0) == 1);
    CHECK(line_of("HVBENCH_XPROF v=1 workload=cpuid_leaf1 window=delta status=session_replaced "));
    CHECK(count_of(log_text, " status=ok ") == 9 && count_of(log_text, "status=session_replaced") == 1);
    CHECK(line_of("HVBENCH_END v=1 result=FAIL arm=hv profile=on workloads=8 "));

    /* ---- slot 33 starts refusing after the run began: failed windows are FAIL, never a silent PASS ---- */
    refuse_from = REQ_CPUID0_MARK;
    CHECK(run_bench(log_path, 1, 0, 0) == 1);
    refuse_from = 0;
    CHECK(count_of(log_text, "status=mark_failed") == 7 && line_of("workload=__at_end__ window=total status=rejected "));
    CHECK(line_of("HVBENCH_END v=1 result=FAIL arm=hv profile=on workloads=8 "));
    CHECK(count_of(log_text, "\nHVBENCH v=1 workload=") == 9); /* the timing lines are still all there */

    /* ---- timing pass under the hypervisor: no slot-33 request, no profile output, own end marker ---- */
    CHECK(run_bench(log_path, 1, 0, "--no-profile") == 0);
    CHECK(save(fixtures, "hvbench-sim-hv-timing.txt", log_text) && save(fixtures, "hvbench-sim-serial-timing.txt", serial));
    CHECK(line_of("HVBENCH_RUN v=1 arm=hv wire=accepted profile=off "));
    CHECK(line_of("HVBENCH_END v=1 result=PASS arm=hv profile=off workloads=8 wire_requests=4 "));
    CHECK(count_of(log_text, "\nHVBENCH v=1 workload=") == 8 && !strstr(log_text, "HVBENCH_X"));
    CHECK(!strstr(serial, "HV:XPROF") && count_of(serial, "HV:WIRE:RCX=") == 4);
    CHECK(strstr(serial, "HV:WIRE:RCX=8000002000000000:R10=4856523341435054:RAX="));
    CHECK(!stock_exit_profile.marked && !stock_exit_profile.latched && !stock_exit_profile.serial_request);
    CHECK(accepted_receipts == 4 && last_count_rcx == 0x8000002000000000ull && !session.valid);
    CHECK(retire_after_end);

    /* ---- slot 33 refused (profile compiled out below): falls back to a timing pass, same end marker ---- */
    slot33_refused = 1;
    CHECK(run_bench(log_path, 1, 0, 0) == 0);
    slot33_refused = 0;
    CHECK(line_of("HVBENCH_RUN v=1 arm=hv wire=accepted profile=unavailable "));
    CHECK(line_of("HVBENCH_END v=1 result=PASS arm=hv profile=unavailable workloads=8 wire_requests=5 "));
    CHECK(count_of(log_text, "\nHVBENCH v=1 workload=") == 8 && !strstr(log_text, "HVBENCH_X") && !strstr(serial, "HV:XPROF"));
    CHECK(accepted_receipts == 4 && last_count_rcx == 0x8000002000000000ull && stock_wire_stats.session_gen == 1);

    /* ---- a log that cannot be opened: FAIL before the first wire request, so no end marker
     *      can appear on the serial port for a run whose log does not exist ---- */
    {
        char *bad[] = { "hvbench", "--quick", "build\\hvbench-no-such-directory\\run.log", 0 };
        wire_calls = 0; serial_len = 0; serial[0] = 0; hv_present = 1; g_log = NULL;
        CHECK(hvbench_main(3, bad) == 1 && wire_calls == 0 && serial_len == 0);
    }

    /* ---- a write error on the log in mid-run, even if the last flush succeeds: FAIL and no
     *      retire, so the serial log never shows a completed run whose guest log has a hole ---- */
    spoil_log_at = REQ_FIRST_NOTE;
    CHECK(run_bench(log_path, 1, 0, 0) == 1);
    spoil_log_at = 0;
    CHECK(!retire_after_end && session.valid && !strstr(serial, "HV:WIRE:RCX=3000000000000001:"));
    CHECK(strstr(serial, "HV:XPROF:END:ROWS=")); /* the run itself got as far as its end dump */

    /* ---- no hypervisor: same workload lines, no profile lines ---- */
    CHECK(run_bench(log_path, 0, 0, 0) == 0);
    CHECK(save(fixtures, "hvbench-sim-nohv.txt", log_text));
    CHECK(line_of("HVBENCH_RUN v=1 arm=nohv wire=nohv profile=off "));
    CHECK(line_of("HVBENCH_END v=1 result=PASS arm=nohv profile=off workloads=8 "));
    CHECK(count_of(log_text, "\nHVBENCH v=1 workload=") == 8 && !strstr(log_text, "HVBENCH_X") && serial_len == 0);
    remove(log_path);
    puts("hvbench wire arm: PASS");
    return 0;
}
